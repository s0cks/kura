#include "compiler/backend/stub.h"

#include <llvm/IR/MDBuilder.h>

#include "compiler/backend/runtime_abi.h"
#include "compiler/backend/stub.h"
#include "heap/header.h"
#include "heap/objects.h"
#include "runtime/unary_op.h"

namespace kura {
auto Stub::ValueType(llvm::LLVMContext& ctx) -> llvm::StructType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::StructType::get(ctx, {i64, i64});
}

auto Stub::Pack(llvm::IRBuilder<>& b, llvm::Value* tag, llvm::Value* bits) -> llvm::Value* {
  llvm::Value* res = llvm::PoisonValue::get(ValueType(b.getContext()));
  res = b.CreateInsertValue(res, tag, 0);
  return b.CreateInsertValue(res, bits, 1);
}

void Stub::EmitColdPanic(llvm::IRBuilder<>& b, llvm::Module& module, const char* symbol,
                         llvm::ArrayRef<llvm::Type*> arg_tys, llvm::ArrayRef<llvm::Value*> args) {
  auto* void_ty = llvm::Type::getVoidTy(b.getContext());
  auto callee = module.getOrInsertFunction(symbol, llvm::FunctionType::get(void_ty, arg_tys, false));
  if (auto* fn = llvm::dyn_cast<llvm::Function>(callee.getCallee())) {
    fn->setDoesNotThrow();
    fn->setDoesNotReturn();
    fn->addFnAttr(llvm::Attribute::Cold);
  }

  auto* call = b.CreateCall(callee, args);
  call->setDoesNotReturn();
  call->addFnAttr(llvm::Attribute::Cold);
  b.CreateUnreachable();
}

namespace {

llvm::Value* EmitAlloc(llvm::IRBuilder<>& b, llvm::Module& module, kura::heap::ObjKind kind, llvm::Value* payload) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  auto callee = module.getOrInsertFunction("kura_rt_alloc", llvm::FunctionType::get(ptr_ty, {i64, i64}, false));
  if (auto* fn = llvm::dyn_cast<llvm::Function>(callee.getCallee())) {
    fn->setDoesNotThrow();
    fn->setWillReturn();
  }
  return b.CreateCall(callee, {llvm::ConstantInt::get(i64, static_cast<uint64_t>(kind)), payload});
}

void EmitInitStackHeader(llvm::IRBuilder<>& b, llvm::Value* ptr, kura::heap::ObjKind kind, llvm::Value* payload_bytes) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);

  // total = (8 + payload + 15) & ~15
  llvm::Value* raw = b.CreateAdd(
      payload_bytes, llvm::ConstantInt::get(i64, sizeof(kura::heap::HeapObject) + kura::kObjectAlignment - 1));
  llvm::Value* total =
      b.CreateAnd(raw, llvm::ConstantInt::get(i64, ~static_cast<uint64_t>(kura::kObjectAlignment - 1)));

  b.CreateMemSet(ptr, llvm::ConstantInt::get(i8, 0), total, llvm::Align(kura::kObjectAlignment));

  // ObjectHeader::Make(kind, Space::kStatic, 0) sets kind, space, and sticky refcount (0x3FFF)
  const uint64_t base_hdr = kura::heap::ObjectHeader::Make(kind, kura::heap::Space::kStatic, 0).raw();
  llvm::Value* hdr_word =
      b.CreateOr(llvm::ConstantInt::get(i64, base_hdr), b.CreateShl(total, llvm::ConstantInt::get(i64, 32)));
  b.CreateStore(hdr_word, ptr);
}

// Shared helper: given a `RecordObj*` (or null) and `uint64_t hash`, returns `{i64, i64}` (`{kTagNone, 0}` if missing).
llvm::Value* EmitRecordFindValue(llvm::IRBuilder<>& b, llvm::Function* fn, llvm::Value* record,
                                 llvm::Value* target_hash) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i32 = llvm::Type::getInt32Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* val_ty = Stub::ValueType(ctx);

  auto* preheader = b.GetInsertBlock();
  auto* check_null = llvm::BasicBlock::Create(ctx, "rec.nonnull", fn);
  auto* loop_bb = llvm::BasicBlock::Create(ctx, "rec.loop", fn);
  auto* body_bb = llvm::BasicBlock::Create(ctx, "rec.body", fn);
  auto* found_bb = llvm::BasicBlock::Create(ctx, "rec.found", fn);
  auto* miss_bb = llvm::BasicBlock::Create(ctx, "rec.miss", fn);
  auto* merge_bb = llvm::BasicBlock::Create(ctx, "rec.merge", fn);

  b.CreateCondBr(b.CreateIsNull(record), miss_bb, check_null);

  b.SetInsertPoint(check_null);
  llvm::Value* count32 = b.CreateLoad(i32, b.CreateConstInBoundsGEP1_64(i8, record, 8));
  llvm::Value* count = b.CreateZExt(count32, i64);
  b.CreateBr(loop_bb);

  b.SetInsertPoint(loop_bb);
  llvm::PHINode* idx = b.CreatePHI(i64, 2, "rec.idx");
  idx->addIncoming(llvm::ConstantInt::get(i64, 0), check_null);
  b.CreateCondBr(b.CreateICmpULT(idx, count), body_bb, miss_bb);

  b.SetInsertPoint(body_bb);
  // Field offset = 16 + idx * 32
  llvm::Value* field_off =
      b.CreateAdd(llvm::ConstantInt::get(i64, 16), b.CreateShl(idx, llvm::ConstantInt::get(i64, 5)));
  llvm::Value* field_ptr = b.CreateInBoundsGEP(i8, record, field_off);
  llvm::Value* hash = b.CreateLoad(i64, field_ptr);
  llvm::Value* next_idx = b.CreateAdd(idx, llvm::ConstantInt::get(i64, 1));
  idx->addIncoming(next_idx, body_bb);
  b.CreateCondBr(b.CreateICmpEQ(hash, target_hash), found_bb, loop_bb);

  b.SetInsertPoint(found_bb);
  llvm::Value* found_val = b.CreateLoad(val_ty, b.CreateConstInBoundsGEP1_64(i8, field_ptr, 16));
  b.CreateBr(merge_bb);

  b.SetInsertPoint(miss_bb);
  llvm::Value* none_val = Stub::Pack(b, llvm::ConstantInt::get(i64, rt::kTagNone), llvm::ConstantInt::get(i64, 0));
  b.CreateBr(merge_bb);

  b.SetInsertPoint(merge_bb);
  llvm::PHINode* res = b.CreatePHI(val_ty, 2, "rec.res");
  res->addIncoming(found_val, found_bb);
  res->addIncoming(none_val, miss_bb);
  return res;
}

void EmitDivBody(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn, bool is_rem) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  llvm::MDBuilder md(ctx);

  auto* div_zero = llvm::BasicBlock::Create(ctx, "div.zero", fn);
  auto* non_zero = llvm::BasicBlock::Create(ctx, "div.nonzero", fn);
  auto* neg_one = llvm::BasicBlock::Create(ctx, "div.negone", fn);
  auto* normal = llvm::BasicBlock::Create(ctx, "div.normal", fn);

  llvm::Value* lhs = fn->getArg(0);
  llvm::Value* rhs = fn->getArg(1);
  llvm::Value* zero = llvm::ConstantInt::get(i64, 0);
  llvm::Value* minus_one = llvm::ConstantInt::get(i64, -1);

  b.CreateCondBr(b.CreateICmpEQ(rhs, zero), div_zero, non_zero, md.createBranchWeights(1, 2000));

  b.SetInsertPoint(div_zero);
  auto* msg = b.CreateGlobalString("division by zero", "kura.stub.div0", 0, &module);
  Stub::EmitColdPanic(b, module, "kura_rt_panic", {ptr_ty}, {msg});

  b.SetInsertPoint(non_zero);
  b.CreateCondBr(b.CreateICmpEQ(rhs, minus_one), neg_one, normal, md.createBranchWeights(1, 2000));

  b.SetInsertPoint(neg_one);
  b.CreateRet(is_rem ? zero : b.CreateSub(zero, lhs));

  b.SetInsertPoint(normal);
  b.CreateRet(is_rem ? b.CreateSRem(lhs, rhs) : b.CreateSDiv(lhs, rhs));
}
}  // namespace

auto SdivStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(i64, {i64, i64}, false);
}

void SdivStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setDoesNotAccessMemory();
}

void SdivStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  EmitDivBody(b, module, fn, false);
}

auto SremStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(i64, {i64, i64}, false);
}

void SremStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setDoesNotAccessMemory();
}

void SremStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  EmitDivBody(b, module, fn, true);
}

auto ExpectTagStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), {i64, i64}, false);
}

void ExpectTagStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setDoesNotAccessMemory();
}

void ExpectTagStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  llvm::MDBuilder md(ctx);

  auto* ok_bb = llvm::BasicBlock::Create(ctx, "tag.ok", fn);
  auto* fail_bb = llvm::BasicBlock::Create(ctx, "tag.fail", fn);

  b.CreateCondBr(b.CreateICmpEQ(fn->getArg(0), fn->getArg(1)), ok_bb, fail_bb, md.createBranchWeights(2000, 1));

  b.SetInsertPoint(fail_bb);
  EmitColdPanic(b, module, "kura_rt_panic_expected_tag", {i64, i64}, {fn->getArg(0), fn->getArg(1)});

  b.SetInsertPoint(ok_bb);
  b.CreateRetVoid();
}

auto UnopStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(ValueType(ctx), {i64, i64, i64}, false);
}

void UnopStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setDoesNotAccessMemory();
}

void UnopStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  llvm::MDBuilder md(ctx);

  llvm::Value* op = fn->getArg(0);
  llvm::Value* tag = fn->getArg(1);
  llvm::Value* bits = fn->getArg(2);

  auto* bang_bb = llvm::BasicBlock::Create(ctx, "op.bang", fn);
  auto* bang_ok = llvm::BasicBlock::Create(ctx, "op.bang.ok", fn);
  auto* plus_bb = llvm::BasicBlock::Create(ctx, "op.plus", fn);
  auto* plus_ok = llvm::BasicBlock::Create(ctx, "op.plus.ok", fn);
  auto* neg_bb = llvm::BasicBlock::Create(ctx, "op.neg", fn);
  auto* neg_int = llvm::BasicBlock::Create(ctx, "op.neg.int", fn);
  auto* neg_fp = llvm::BasicBlock::Create(ctx, "op.neg.fp", fn);
  auto* bad_bb = llvm::BasicBlock::Create(ctx, "op.bad", fn);

  auto* op_sw = b.CreateSwitch(op, neg_bb, 2);
  op_sw->addCase(llvm::ConstantInt::get(i64, static_cast<uint64_t>(UnaryOp::kBang)), bang_bb);
  op_sw->addCase(llvm::ConstantInt::get(i64, static_cast<uint64_t>(UnaryOp::kPlus)), plus_bb);

  b.SetInsertPoint(bang_bb);
  b.CreateCondBr(b.CreateICmpEQ(tag, llvm::ConstantInt::get(i64, rt::kTagBool)), bang_ok, bad_bb,
                 md.createBranchWeights(2000, 1));
  b.SetInsertPoint(bang_ok);
  b.CreateRet(Pack(b, llvm::ConstantInt::get(i64, rt::kTagBool),
                   b.CreateZExt(b.CreateICmpEQ(bits, llvm::ConstantInt::get(i64, 0)), i64)));

  b.SetInsertPoint(plus_bb);
  auto* plus_sw = b.CreateSwitch(tag, bad_bb, 5);
  for (uint64_t t : {rt::kTagInt, rt::kTagFloat, rt::kTagPx, rt::kTagPct, rt::kTagFr})
    plus_sw->addCase(llvm::ConstantInt::get(i64, t), plus_ok);
  b.SetInsertPoint(plus_ok);
  b.CreateRet(Pack(b, tag, bits));

  b.SetInsertPoint(neg_bb);
  auto* neg_sw = b.CreateSwitch(tag, bad_bb, 5);
  neg_sw->addCase(llvm::ConstantInt::get(i64, rt::kTagInt), neg_int);
  for (uint64_t t : {rt::kTagFloat, rt::kTagPx, rt::kTagPct, rt::kTagFr})
    neg_sw->addCase(llvm::ConstantInt::get(i64, t), neg_fp);

  b.SetInsertPoint(neg_int);
  b.CreateRet(Pack(b, llvm::ConstantInt::get(i64, rt::kTagInt), b.CreateSub(llvm::ConstantInt::get(i64, 0), bits)));

  b.SetInsertPoint(neg_fp);
  b.CreateRet(Pack(b, tag, b.CreateXor(bits, llvm::ConstantInt::get(i64, 1ULL << 63))));

  b.SetInsertPoint(bad_bb);
  EmitColdPanic(b, module, "kura_rt_panic_unop", {i64, i64}, {op, tag});
}

auto TupleGetStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(ValueType(ctx), {llvm::PointerType::get(ctx, 0), i64}, false);
}

void TupleGetStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setOnlyReadsMemory();
}

void TupleGetStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  llvm::MDBuilder md(ctx);

  llvm::Value* tuple = fn->getArg(0);
  llvm::Value* index = fn->getArg(1);

  auto* check_bounds = llvm::BasicBlock::Create(ctx, "tuple.bounds", fn);
  auto* ok_bb = llvm::BasicBlock::Create(ctx, "tuple.ok", fn);
  auto* fail_bb = llvm::BasicBlock::Create(ctx, "tuple.fail", fn);

  auto* entry_bb = b.GetInsertBlock();
  b.CreateCondBr(b.CreateIsNotNull(tuple), check_bounds, fail_bb, md.createBranchWeights(2000, 1));

  b.SetInsertPoint(check_bounds);
  llvm::Value* count = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, tuple, 8));
  b.CreateCondBr(b.CreateICmpULT(index, count), ok_bb, fail_bb, md.createBranchWeights(2000, 1));

  b.SetInsertPoint(fail_bb);
  llvm::PHINode* bad_count = b.CreatePHI(i64, 2);
  bad_count->addIncoming(llvm::ConstantInt::get(i64, -1), entry_bb);
  bad_count->addIncoming(count, check_bounds);
  Stub::EmitColdPanic(b, module, "kura_rt_panic_tuple_oob", {i64, i64}, {index, bad_count});

  b.SetInsertPoint(ok_bb);
  llvm::Value* offset =
      b.CreateAdd(llvm::ConstantInt::get(i64, 16), b.CreateShl(index, llvm::ConstantInt::get(i64, 4)));
  llvm::Value* slot = b.CreateInBoundsGEP(i8, tuple, offset);
  b.CreateRet(b.CreateLoad(ValueType(ctx), slot));
}

auto TupleSetStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), {llvm::PointerType::get(ctx, 0), i64, i64, i64}, false);
}

void TupleSetStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void TupleSetStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  llvm::MDBuilder md(ctx);

  llvm::Value* tuple = fn->getArg(0);
  llvm::Value* index = fn->getArg(1);

  auto* check_bounds = llvm::BasicBlock::Create(ctx, "tuple.bounds", fn);
  auto* ok_bb = llvm::BasicBlock::Create(ctx, "tuple.ok", fn);
  auto* fail_bb = llvm::BasicBlock::Create(ctx, "tuple.fail", fn);

  b.CreateCondBr(b.CreateIsNotNull(tuple), check_bounds, fail_bb, md.createBranchWeights(2000, 1));

  b.SetInsertPoint(check_bounds);
  llvm::Value* count = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, tuple, 8));
  b.CreateCondBr(b.CreateICmpULT(index, count), ok_bb, fail_bb, md.createBranchWeights(2000, 1));

  b.SetInsertPoint(fail_bb);
  auto* msg = b.CreateGlobalString("tuple index out of bounds", "kura.stub.tuple_oob", 0, &module);
  Stub::EmitColdPanic(b, module, "kura_rt_panic", {ptr_ty}, {msg});

  b.SetInsertPoint(ok_bb);
  llvm::Value* offset =
      b.CreateAdd(llvm::ConstantInt::get(i64, 16), b.CreateShl(index, llvm::ConstantInt::get(i64, 4)));
  llvm::Value* slot = b.CreateInBoundsGEP(i8, tuple, offset);
  b.CreateStore(Pack(b, fn->getArg(2), fn->getArg(3)), slot);
  b.CreateRetVoid();
}

auto SeqGetStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(ValueType(ctx), {llvm::PointerType::get(ctx, 0), i64}, false);
}

void SeqGetStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setOnlyReadsMemory();
}

void SeqGetStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  llvm::MDBuilder md(ctx);

  llvm::Value* seq = fn->getArg(0);
  llvm::Value* index = fn->getArg(1);

  llvm::Value* len = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, seq, 8));
  auto* ok_bb = llvm::BasicBlock::Create(ctx, "seq.ok", fn);
  auto* fail_bb = llvm::BasicBlock::Create(ctx, "seq.fail", fn);

  // Unsigned `index < len` simultaneously rejects `index < 0` and `index >= len`
  b.CreateCondBr(b.CreateICmpULT(index, len), ok_bb, fail_bb, md.createBranchWeights(2000, 1));

  b.SetInsertPoint(fail_bb);
  Stub::EmitColdPanic(b, module, "kura_rt_panic_seq_oob", {i64, i64}, {index, len});

  b.SetInsertPoint(ok_bb);
  llvm::Value* offset =
      b.CreateAdd(llvm::ConstantInt::get(i64, 24), b.CreateShl(index, llvm::ConstantInt::get(i64, 4)));
  llvm::Value* slot = b.CreateInBoundsGEP(i8, seq, offset);
  b.CreateRet(b.CreateLoad(ValueType(ctx), slot));
}

auto UnboxStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  return llvm::FunctionType::get(ValueType(ctx), {llvm::PointerType::get(ctx, 0)}, false);
}

void UnboxStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setOnlyReadsMemory();
}

void UnboxStub::Emit(llvm::IRBuilder<>& b, llvm::Module&, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);

  auto* null_bb = llvm::BasicBlock::Create(ctx, "unbox.null", fn);
  auto* ok_bb = llvm::BasicBlock::Create(ctx, "unbox.ok", fn);

  b.CreateCondBr(b.CreateIsNull(fn->getArg(0)), null_bb, ok_bb);

  b.SetInsertPoint(null_bb);
  b.CreateRet(Pack(b, llvm::ConstantInt::get(i64, rt::kTagNone), llvm::ConstantInt::get(i64, 0)));

  b.SetInsertPoint(ok_bb);
  llvm::Value* val_ptr = b.CreateConstInBoundsGEP1_64(i8, fn->getArg(0), 8);
  b.CreateRet(b.CreateLoad(ValueType(ctx), val_ptr));
}

auto ClosureFnStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  return llvm::FunctionType::get(ptr_ty, {ptr_ty, llvm::Type::getInt64Ty(ctx)}, false);
}

void ClosureFnStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setOnlyReadsMemory();
}

void ClosureFnStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  llvm::MDBuilder md(ctx);

  llvm::Value* closure = fn->getArg(0);
  llvm::Value* args = fn->getArg(1);

  llvm::Value* arity = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, closure, 16));
  auto* ok_bb = llvm::BasicBlock::Create(ctx, "closure.ok", fn);
  auto* fail_bb = llvm::BasicBlock::Create(ctx, "closure.fail", fn);

  b.CreateCondBr(b.CreateICmpEQ(arity, args), ok_bb, fail_bb, md.createBranchWeights(2000, 1));

  b.SetInsertPoint(fail_bb);
  Stub::EmitColdPanic(b, module, "kura_rt_panic_arity", {i64, i64}, {arity, args});

  b.SetInsertPoint(ok_bb);
  b.CreateRet(b.CreateLoad(ptr_ty, b.CreateConstInBoundsGEP1_64(i8, closure, 8)));
}

auto LenStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  return llvm::FunctionType::get(llvm::Type::getInt64Ty(ctx), {llvm::PointerType::get(ctx, 0)}, false);
}

void LenStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setOnlyReadsMemory();
}

void LenStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);

  llvm::Value* obj = fn->getArg(0);
  llvm::Value* hdr = b.CreateLoad(i64, obj);
  llvm::Value* kind = b.CreateAnd(hdr, llvm::ConstantInt::get(i64, 0xFF));

  auto* seq_bb = llvm::BasicBlock::Create(ctx, "len.seq", fn);
  auto* node_bb = llvm::BasicBlock::Create(ctx, "len.node", fn);
  auto* node_empty = llvm::BasicBlock::Create(ctx, "len.node.empty", fn);
  auto* node_some = llvm::BasicBlock::Create(ctx, "len.node.some", fn);
  auto* bad_bb = llvm::BasicBlock::Create(ctx, "len.bad", fn);

  auto* sw = b.CreateSwitch(kind, bad_bb, 2);
  sw->addCase(llvm::ConstantInt::get(i64, static_cast<uint64_t>(heap::ObjKind::kSeq)), seq_bb);
  sw->addCase(llvm::ConstantInt::get(i64, static_cast<uint64_t>(heap::ObjKind::kNode)), node_bb);

  b.SetInsertPoint(seq_bb);
  b.CreateRet(b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, obj, 8)));

  b.SetInsertPoint(node_bb);
  llvm::Value* children = b.CreateLoad(ptr_ty, b.CreateConstInBoundsGEP1_64(i8, obj, 24));
  b.CreateCondBr(b.CreateIsNull(children), node_empty, node_some);

  b.SetInsertPoint(node_empty);
  b.CreateRet(llvm::ConstantInt::get(i64, 0));

  b.SetInsertPoint(node_some);
  b.CreateRet(b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, children, 8)));

  b.SetInsertPoint(bad_bb);
  auto* msg = b.CreateGlobalString("can't take the length of this value", "kura.stub.bad_len", 0, &module);
  Stub::EmitColdPanic(b, module, "kura_rt_panic", {ptr_ty}, {msg});
}

auto StackTupleStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  return llvm::FunctionType::get(llvm::Type::getVoidTy(ctx),
                                 {llvm::PointerType::get(ctx, 0), llvm::Type::getInt64Ty(ctx)}, false);
}

void StackTupleStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void StackTupleStub::Emit(llvm::IRBuilder<>& b, llvm::Module&, llvm::Function* fn) {
  auto* i64 = llvm::Type::getInt64Ty(b.getContext());
  auto* i8 = llvm::Type::getInt8Ty(b.getContext());
  llvm::Value* mem = fn->getArg(0);
  llvm::Value* count = fn->getArg(1);
  llvm::Value* payload =
      b.CreateAdd(llvm::ConstantInt::get(i64, 8), b.CreateShl(count, llvm::ConstantInt::get(i64, 4)));
  EmitInitStackHeader(b, mem, heap::ObjKind::kTuple, payload);
  b.CreateStore(count, b.CreateConstInBoundsGEP1_64(i8, mem, 8));
  b.CreateRetVoid();
}

auto StackSeqStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  return llvm::FunctionType::get(llvm::Type::getVoidTy(ctx),
                                 {llvm::PointerType::get(ctx, 0), llvm::Type::getInt64Ty(ctx)}, false);
}

void StackSeqStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void StackSeqStub::Emit(llvm::IRBuilder<>& b, llvm::Module&, llvm::Function* fn) {
  auto* i64 = llvm::Type::getInt64Ty(b.getContext());
  auto* i8 = llvm::Type::getInt8Ty(b.getContext());
  llvm::Value* mem = fn->getArg(0);
  llvm::Value* cap = fn->getArg(1);
  llvm::Value* payload = b.CreateAdd(llvm::ConstantInt::get(i64, 16), b.CreateShl(cap, llvm::ConstantInt::get(i64, 4)));
  EmitInitStackHeader(b, mem, heap::ObjKind::kSeq, payload);
  b.CreateStore(cap, b.CreateConstInBoundsGEP1_64(i8, mem, 16));
  b.CreateRetVoid();
}

auto StackRecordStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  return llvm::FunctionType::get(llvm::Type::getVoidTy(ctx),
                                 {llvm::PointerType::get(ctx, 0), llvm::Type::getInt64Ty(ctx)}, false);
}

void StackRecordStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void StackRecordStub::Emit(llvm::IRBuilder<>& b, llvm::Module&, llvm::Function* fn) {
  auto* i64 = llvm::Type::getInt64Ty(b.getContext());
  auto* i32 = llvm::Type::getInt32Ty(b.getContext());
  auto* i8 = llvm::Type::getInt8Ty(b.getContext());
  llvm::Value* mem = fn->getArg(0);
  llvm::Value* cap = fn->getArg(1);
  llvm::Value* payload = b.CreateAdd(llvm::ConstantInt::get(i64, 8), b.CreateShl(cap, llvm::ConstantInt::get(i64, 5)));
  EmitInitStackHeader(b, mem, heap::ObjKind::kRecord, payload);
  b.CreateStore(b.CreateTrunc(cap, i32), b.CreateConstInBoundsGEP1_64(i8, mem, 12));
  b.CreateRetVoid();
}

auto StackClosureStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), {ptr_ty, ptr_ty, i64, i64}, false);
}

void StackClosureStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void StackClosureStub::Emit(llvm::IRBuilder<>& b, llvm::Module&, llvm::Function* fn) {
  auto* i64 = llvm::Type::getInt64Ty(b.getContext());
  auto* i8 = llvm::Type::getInt8Ty(b.getContext());
  llvm::Value* mem = fn->getArg(0);
  llvm::Value* count = fn->getArg(3);
  llvm::Value* payload =
      b.CreateAdd(llvm::ConstantInt::get(i64, 24), b.CreateShl(count, llvm::ConstantInt::get(i64, 4)));
  EmitInitStackHeader(b, mem, heap::ObjKind::kClosure, payload);
  b.CreateStore(fn->getArg(1), b.CreateConstInBoundsGEP1_64(i8, mem, 8));
  b.CreateStore(fn->getArg(2), b.CreateConstInBoundsGEP1_64(i8, mem, 16));
  b.CreateStore(count, b.CreateConstInBoundsGEP1_64(i8, mem, 24));
  b.CreateRetVoid();
}

auto StackBoxStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), {llvm::PointerType::get(ctx, 0), i64, i64}, false);
}

void StackBoxStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void StackBoxStub::Emit(llvm::IRBuilder<>& b, llvm::Module&, llvm::Function* fn) {
  auto* i64 = llvm::Type::getInt64Ty(b.getContext());
  auto* i8 = llvm::Type::getInt8Ty(b.getContext());
  llvm::Value* mem = fn->getArg(0);
  EmitInitStackHeader(b, mem, heap::ObjKind::kBox, llvm::ConstantInt::get(i64, 16));
  b.CreateStore(Pack(b, fn->getArg(1), fn->getArg(2)), b.CreateConstInBoundsGEP1_64(i8, mem, 8));
  b.CreateRetVoid();
}

auto ClosureCaptureStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), {llvm::PointerType::get(ctx, 0), i64, i64, i64}, false);
}

void ClosureCaptureStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void ClosureCaptureStub::Emit(llvm::IRBuilder<>& b, llvm::Module&, llvm::Function* fn) {
  auto* i64 = llvm::Type::getInt64Ty(b.getContext());
  auto* i8 = llvm::Type::getInt8Ty(b.getContext());
  llvm::Value* off =
      b.CreateAdd(llvm::ConstantInt::get(i64, 32), b.CreateShl(fn->getArg(1), llvm::ConstantInt::get(i64, 4)));
  b.CreateStore(Pack(b, fn->getArg(2), fn->getArg(3)), b.CreateInBoundsGEP(i8, fn->getArg(0), off));
  b.CreateRetVoid();
}

auto ClosureGetCaptureStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(ValueType(ctx), {llvm::PointerType::get(ctx, 0), i64}, false);
}

void ClosureGetCaptureStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setOnlyReadsMemory();
}

void ClosureGetCaptureStub::Emit(llvm::IRBuilder<>& b, llvm::Module&, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  llvm::Value* off =
      b.CreateAdd(llvm::ConstantInt::get(i64, 32), b.CreateShl(fn->getArg(1), llvm::ConstantInt::get(i64, 4)));
  b.CreateRet(b.CreateLoad(ValueType(ctx), b.CreateInBoundsGEP(i8, fn->getArg(0), off)));
}

auto RecordCountStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  return llvm::FunctionType::get(llvm::Type::getInt64Ty(ctx), {llvm::PointerType::get(ctx, 0)}, false);
}

void RecordCountStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setOnlyReadsMemory();
}

void RecordCountStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i32 = llvm::Type::getInt32Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);

  llvm::Value* obj = fn->getArg(0);
  llvm::Value* kind = b.CreateAnd(b.CreateLoad(i64, obj), llvm::ConstantInt::get(i64, 0xFF));

  auto* rec_bb = llvm::BasicBlock::Create(ctx, "count.rec", fn);
  auto* node_bb = llvm::BasicBlock::Create(ctx, "count.node", fn);
  auto* node_null = llvm::BasicBlock::Create(ctx, "count.node.null", fn);
  auto* node_some = llvm::BasicBlock::Create(ctx, "count.node.some", fn);
  auto* bad_bb = llvm::BasicBlock::Create(ctx, "count.bad", fn);

  auto* sw = b.CreateSwitch(kind, bad_bb, 2);
  sw->addCase(llvm::ConstantInt::get(i64, static_cast<uint64_t>(heap::ObjKind::kRecord)), rec_bb);
  sw->addCase(llvm::ConstantInt::get(i64, static_cast<uint64_t>(heap::ObjKind::kNode)), node_bb);

  b.SetInsertPoint(rec_bb);
  b.CreateRet(b.CreateZExt(b.CreateLoad(i32, b.CreateConstInBoundsGEP1_64(i8, obj, 8)), i64));

  b.SetInsertPoint(node_bb);
  llvm::Value* props = b.CreateLoad(ptr_ty, b.CreateConstInBoundsGEP1_64(i8, obj, 16));
  b.CreateCondBr(b.CreateIsNull(props), node_null, node_some);

  b.SetInsertPoint(node_null);
  b.CreateRet(llvm::ConstantInt::get(i64, 0));

  b.SetInsertPoint(node_some);
  b.CreateRet(b.CreateZExt(b.CreateLoad(i32, b.CreateConstInBoundsGEP1_64(i8, props, 8)), i64));

  b.SetInsertPoint(bad_bb);
  auto* msg = b.CreateGlobalString("this value has no properties", "kura.stub.no_props", 0, &module);
  Stub::EmitColdPanic(b, module, "kura_rt_panic", {ptr_ty}, {msg});
}

auto RecordGetStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(ValueType(ctx), {llvm::PointerType::get(ctx, 0), i64}, false);
}

void RecordGetStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setOnlyReadsMemory();
}

void RecordGetStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);

  llvm::Value* obj = fn->getArg(0);
  llvm::Value* hash = fn->getArg(1);
  llvm::Value* kind = b.CreateAnd(b.CreateLoad(i64, obj), llvm::ConstantInt::get(i64, 0xFF));

  auto* rec_bb = llvm::BasicBlock::Create(ctx, "get.rec", fn);
  auto* node_bb = llvm::BasicBlock::Create(ctx, "get.node", fn);
  auto* bad_bb = llvm::BasicBlock::Create(ctx, "get.bad", fn);

  auto* sw = b.CreateSwitch(kind, bad_bb, 2);
  sw->addCase(llvm::ConstantInt::get(i64, static_cast<uint64_t>(heap::ObjKind::kRecord)), rec_bb);
  sw->addCase(llvm::ConstantInt::get(i64, static_cast<uint64_t>(heap::ObjKind::kNode)), node_bb);

  b.SetInsertPoint(rec_bb);
  b.CreateRet(EmitRecordFindValue(b, fn, obj, hash));

  b.SetInsertPoint(node_bb);
  llvm::Value* props = b.CreateLoad(ptr_ty, b.CreateConstInBoundsGEP1_64(i8, obj, 16));
  b.CreateRet(EmitRecordFindValue(b, fn, props, hash));

  b.SetInsertPoint(bad_bb);
  auto* msg = b.CreateGlobalString("this value has no properties", "kura.stub.no_props", 0, &module);
  Stub::EmitColdPanic(b, module, "kura_rt_panic", {ptr_ty}, {msg});
}

auto GetDynStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(ValueType(ctx), {i64, i64, i64}, false);
}

void GetDynStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setOnlyReadsMemory();
}

void GetDynStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);

  llvm::Value* tag = fn->getArg(0);
  llvm::Value* bits = fn->getArg(1);
  llvm::Value* hash = fn->getArg(2);

  auto* ok_bb = llvm::BasicBlock::Create(ctx, "dyn.ok", fn);
  auto* none_bb = llvm::BasicBlock::Create(ctx, "dyn.none", fn);
  auto* bad_bb = llvm::BasicBlock::Create(ctx, "dyn.bad", fn);

  auto* sw = b.CreateSwitch(tag, bad_bb, 3);
  sw->addCase(llvm::ConstantInt::get(i64, rt::kTagRecord), ok_bb);
  sw->addCase(llvm::ConstantInt::get(i64, rt::kTagNode), ok_bb);
  sw->addCase(llvm::ConstantInt::get(i64, rt::kTagNone), none_bb);

  b.SetInsertPoint(ok_bb);
  llvm::Value* ptr = b.CreateIntToPtr(bits, ptr_ty);
  b.CreateRet(b.CreateCall(Stub::Get<RecordGetStub>(module), {ptr, hash}));

  b.SetInsertPoint(none_bb);
  auto* none_msg = b.CreateGlobalString("can't read a property of None; use `?.`", "kura.stub.get_none", 0, &module);
  Stub::EmitColdPanic(b, module, "kura_rt_panic", {ptr_ty}, {none_msg});

  b.SetInsertPoint(bad_bb);
  Stub::EmitColdPanic(b, module, "kura_rt_panic_bad_prop_tag", {i64}, {tag});
}

auto GetSafeStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(ValueType(ctx), {i64, i64, i64}, false);
}

void GetSafeStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setOnlyReadsMemory();
}

void GetSafeStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);

  auto* none_bb = llvm::BasicBlock::Create(ctx, "safe.none", fn);
  auto* dyn_bb = llvm::BasicBlock::Create(ctx, "safe.dyn", fn);

  b.CreateCondBr(b.CreateICmpEQ(fn->getArg(0), llvm::ConstantInt::get(i64, rt::kTagNone)), none_bb, dyn_bb);

  b.SetInsertPoint(none_bb);
  b.CreateRet(Pack(b, llvm::ConstantInt::get(i64, rt::kTagNone), llvm::ConstantInt::get(i64, 0)));

  b.SetInsertPoint(dyn_bb);
  b.CreateRet(b.CreateCall(Stub::Get<GetDynStub>(module), {fn->getArg(0), fn->getArg(1), fn->getArg(2)}));
}

auto ColorUnboxStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  return llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), {ptr_ty, llvm::Type::getInt64Ty(ctx), ptr_ty}, false);
}

void ColorUnboxStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void ColorUnboxStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i32 = llvm::Type::getInt32Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  auto* v4f32 = llvm::FixedVectorType::get(llvm::Type::getFloatTy(ctx), 4);
  llvm::MDBuilder md(ctx);

  llvm::Value* color_obj = fn->getArg(0);
  llvm::Value* target_model = fn->getArg(1);
  llvm::Value* out_ptr = fn->getArg(2);

  llvm::Value* src_model = b.CreateZExt(b.CreateLoad(i32, b.CreateConstInBoundsGEP1_64(i8, color_obj, 8)), i64);
  auto* fast_bb = llvm::BasicBlock::Create(ctx, "color.fast", fn);
  auto* slow_bb = llvm::BasicBlock::Create(ctx, "color.convert", fn);

  b.CreateCondBr(b.CreateICmpEQ(src_model, target_model), fast_bb, slow_bb, md.createBranchWeights(2000, 1));

  // Same color model: load <4 x float> at offset 12 and store to `out_ptr`
  b.SetInsertPoint(fast_bb);
  llvm::Value* vec = b.CreateAlignedLoad(v4f32, b.CreateConstInBoundsGEP1_64(i8, color_obj, 12), llvm::Align(4));
  b.CreateStore(vec, out_ptr);
  b.CreateRetVoid();

  // Different color model: call C++ FoldColorConvert fallback
  b.SetInsertPoint(slow_bb);
  auto callee = module.getOrInsertFunction(
      "kura_rt_color_unbox", llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), {ptr_ty, i64, ptr_ty}, false));
  b.CreateCall(callee, {color_obj, target_model, out_ptr});
  b.CreateRetVoid();
}

auto BoxNewStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(llvm::PointerType::get(ctx, 0), {i64, i64}, false);
}

void BoxNewStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void BoxNewStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  llvm::Value* box = EmitAlloc(b, module, heap::ObjKind::kBox, llvm::ConstantInt::get(i64, 16));
  b.CreateStore(Pack(b, fn->getArg(0), fn->getArg(1)), b.CreateConstInBoundsGEP1_64(i8, box, 8));
  b.CreateRet(box);
}

auto TupleNewStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(llvm::PointerType::get(ctx, 0), {i64}, false);
}

void TupleNewStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void TupleNewStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  llvm::Value* count = fn->getArg(0);
  llvm::Value* payload =
      b.CreateAdd(llvm::ConstantInt::get(i64, 8), b.CreateShl(count, llvm::ConstantInt::get(i64, 4)));
  llvm::Value* tuple = EmitAlloc(b, module, heap::ObjKind::kTuple, payload);
  b.CreateStore(count, b.CreateConstInBoundsGEP1_64(i8, tuple, 8));
  b.CreateRet(tuple);
}

auto SeqNewStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(llvm::PointerType::get(ctx, 0), {i64}, false);
}

void SeqNewStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void SeqNewStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  llvm::Value* cap = fn->getArg(0);
  llvm::Value* payload = b.CreateAdd(llvm::ConstantInt::get(i64, 16), b.CreateShl(cap, llvm::ConstantInt::get(i64, 4)));
  llvm::Value* seq = EmitAlloc(b, module, heap::ObjKind::kSeq, payload);
  b.CreateStore(cap, b.CreateConstInBoundsGEP1_64(i8, seq, 16));
  b.CreateRet(seq);
}

auto RecordNewStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(llvm::PointerType::get(ctx, 0), {i64}, false);
}

void RecordNewStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void RecordNewStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i32 = llvm::Type::getInt32Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  llvm::Value* cap = fn->getArg(0);
  llvm::Value* payload = b.CreateAdd(llvm::ConstantInt::get(i64, 8), b.CreateShl(cap, llvm::ConstantInt::get(i64, 5)));
  llvm::Value* rec = EmitAlloc(b, module, heap::ObjKind::kRecord, payload);
  b.CreateStore(b.CreateTrunc(cap, i32), b.CreateConstInBoundsGEP1_64(i8, rec, 12));
  b.CreateRet(rec);
}

auto ClosureNewStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(ptr_ty, {ptr_ty, i64, i64}, false);
}

void ClosureNewStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void ClosureNewStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  llvm::Value* captures = fn->getArg(2);
  llvm::Value* payload =
      b.CreateAdd(llvm::ConstantInt::get(i64, 24), b.CreateShl(captures, llvm::ConstantInt::get(i64, 4)));
  llvm::Value* closure = EmitAlloc(b, module, heap::ObjKind::kClosure, payload);
  b.CreateStore(fn->getArg(0), b.CreateConstInBoundsGEP1_64(i8, closure, 8));
  b.CreateStore(fn->getArg(1), b.CreateConstInBoundsGEP1_64(i8, closure, 16));
  b.CreateStore(captures, b.CreateConstInBoundsGEP1_64(i8, closure, 24));
  // Note: AllocateObject zeroes the payload, and kTagNone == 1, so initialize capture tags to kTagNone
  auto* loop_bb = llvm::BasicBlock::Create(ctx, "cap.loop", fn);
  auto* body_bb = llvm::BasicBlock::Create(ctx, "cap.body", fn);
  auto* done_bb = llvm::BasicBlock::Create(ctx, "cap.done", fn);
  auto* entry_bb = b.GetInsertBlock();
  b.CreateBr(loop_bb);

  b.SetInsertPoint(loop_bb);
  llvm::PHINode* idx = b.CreatePHI(i64, 2);
  idx->addIncoming(llvm::ConstantInt::get(i64, 0), entry_bb);
  b.CreateCondBr(b.CreateICmpULT(idx, captures), body_bb, done_bb);

  b.SetInsertPoint(body_bb);
  llvm::Value* off = b.CreateAdd(llvm::ConstantInt::get(i64, 32), b.CreateShl(idx, llvm::ConstantInt::get(i64, 4)));
  b.CreateStore(llvm::ConstantInt::get(i64, rt::kTagNone), b.CreateInBoundsGEP(i8, closure, off));
  idx->addIncoming(b.CreateAdd(idx, llvm::ConstantInt::get(i64, 1)), body_bb);
  b.CreateBr(loop_bb);

  b.SetInsertPoint(done_bb);
  b.CreateRet(closure);
}

auto NodeNewStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  return llvm::FunctionType::get(ptr_ty, {ptr_ty}, false);
}

void NodeNewStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void NodeNewStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  llvm::Value* node = EmitAlloc(b, module, heap::ObjKind::kNode, llvm::ConstantInt::get(i64, 24));
  b.CreateStore(fn->getArg(0), b.CreateConstInBoundsGEP1_64(i8, node, 8));
  b.CreateRet(node);
}

auto ColorNewStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  return llvm::FunctionType::get(ptr_ty, {ptr_ty, llvm::Type::getInt64Ty(ctx)}, false);
}

void ColorNewStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void ColorNewStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i32 = llvm::Type::getInt32Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* v4f32 = llvm::FixedVectorType::get(llvm::Type::getFloatTy(ctx), 4);
  llvm::Value* color = EmitAlloc(b, module, heap::ObjKind::kColor, llvm::ConstantInt::get(i64, 24));
  b.CreateStore(b.CreateTrunc(fn->getArg(1), i32), b.CreateConstInBoundsGEP1_64(i8, color, 8));
  llvm::Value* comps = b.CreateLoad(v4f32, fn->getArg(0));
  b.CreateAlignedStore(comps, b.CreateConstInBoundsGEP1_64(i8, color, 12), llvm::Align(4));
  b.CreateRet(color);
}

auto StringNewStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(ptr_ty, {ptr_ty, i64}, false);
}

void StringNewStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void StringNewStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  llvm::Value* src = fn->getArg(0);
  llvm::Value* len = fn->getArg(1);
  // PayloadSize(len) = 8 + len + 1
  llvm::Value* payload = b.CreateAdd(len, llvm::ConstantInt::get(i64, 9));
  llvm::Value* str = EmitAlloc(b, module, heap::ObjKind::kString, payload);
  b.CreateStore(len, b.CreateConstInBoundsGEP1_64(i8, str, 8));
  llvm::Value* dst = b.CreateConstInBoundsGEP1_64(i8, str, 16);
  b.CreateMemCpy(dst, llvm::Align(1), src, llvm::Align(1), len);
  b.CreateStore(llvm::ConstantInt::get(i8, 0), b.CreateInBoundsGEP(i8, dst, len));
  b.CreateRet(str);
}

auto StringConcatStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  return llvm::FunctionType::get(ptr_ty, {ptr_ty, ptr_ty}, false);
}

void StringConcatStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void StringConcatStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  llvm::Value* a = fn->getArg(0);
  llvm::Value* rhs = fn->getArg(1);

  llvm::Value* len_a = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, a, 8));
  llvm::Value* len_b = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, rhs, 8));

  llvm::Value* total = b.CreateAdd(len_a, len_b);
  llvm::Value* out = EmitAlloc(b, module, heap::ObjKind::kString, b.CreateAdd(total, llvm::ConstantInt::get(i64, 9)));
  b.CreateStore(total, b.CreateConstInBoundsGEP1_64(i8, out, 8));
  llvm::Value* dst = b.CreateConstInBoundsGEP1_64(i8, out, 16);
  b.CreateMemCpy(dst, llvm::Align(1), b.CreateConstInBoundsGEP1_64(i8, a, 16), llvm::Align(1), len_a);
  b.CreateMemCpy(b.CreateInBoundsGEP(i8, dst, len_a), llvm::Align(1), b.CreateConstInBoundsGEP1_64(i8, rhs, 16),
                 llvm::Align(1), len_b);
  b.CreateStore(llvm::ConstantInt::get(i8, 0), b.CreateInBoundsGEP(i8, dst, total));
  b.CreateRet(out);
}

auto SeqConcatStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  return llvm::FunctionType::get(ptr_ty, {ptr_ty, ptr_ty}, false);
}

void SeqConcatStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void SeqConcatStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  llvm::Value* a = fn->getArg(0);
  llvm::Value* rhs = fn->getArg(1);
  llvm::Value* len_a = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, a, 8));
  llvm::Value* len_b = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, rhs, 8));
  llvm::Value* total = b.CreateAdd(len_a, len_b);
  llvm::Value* out = b.CreateCall(Stub::Get<SeqNewStub>(module), {total});
  b.CreateStore(total, b.CreateConstInBoundsGEP1_64(i8, out, 8));
  llvm::Value* dst = b.CreateConstInBoundsGEP1_64(i8, out, 24);
  llvm::Value* bytes_a = b.CreateShl(len_a, llvm::ConstantInt::get(i64, 4));
  llvm::Value* bytes_b = b.CreateShl(len_b, llvm::ConstantInt::get(i64, 4));
  b.CreateMemCpy(dst, llvm::Align(8), b.CreateConstInBoundsGEP1_64(i8, a, 24), llvm::Align(8), bytes_a);
  b.CreateMemCpy(b.CreateInBoundsGEP(i8, dst, bytes_a), llvm::Align(8), b.CreateConstInBoundsGEP1_64(i8, rhs, 24),
                 llvm::Align(8), bytes_b);
  b.CreateRet(out);
}

auto SeqAppendStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(ptr_ty, {ptr_ty, i64, i64}, false);
}

void SeqAppendStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void SeqAppendStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  llvm::MDBuilder md(ctx);
  llvm::Value* seq = fn->getArg(0);
  llvm::Value* tag = fn->getArg(1);
  llvm::Value* bits = fn->getArg(2);
  auto* check_unique = llvm::BasicBlock::Create(ctx, "append.unique", fn);
  auto* check_cap = llvm::BasicBlock::Create(ctx, "append.cap", fn);
  auto* fast_bb = llvm::BasicBlock::Create(ctx, "append.fast", fn);
  auto* slow_bb = llvm::BasicBlock::Create(ctx, "append.slow", fn);
  b.CreateCondBr(b.CreateIsNotNull(seq), check_unique, slow_bb, md.createBranchWeights(2000, 1));
  b.SetInsertPoint(check_unique);
  llvm::Value* hdr = b.CreateLoad(i64, seq);
  llvm::Value* rc =
      b.CreateAnd(b.CreateLShr(hdr, llvm::ConstantInt::get(i64, 18)), llvm::ConstantInt::get(i64, 0x3FFF));
  b.CreateCondBr(b.CreateICmpEQ(rc, llvm::ConstantInt::get(i64, 1)), check_cap, slow_bb,
                 md.createBranchWeights(2000, 1));
  b.SetInsertPoint(check_cap);
  llvm::Value* len = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, seq, 8));
  llvm::Value* cap = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, seq, 16));
  b.CreateCondBr(b.CreateICmpULT(len, cap), fast_bb, slow_bb, md.createBranchWeights(2000, 1));
  // In-place push
  b.SetInsertPoint(fast_bb);
  llvm::Value* off = b.CreateAdd(llvm::ConstantInt::get(i64, 24), b.CreateShl(len, llvm::ConstantInt::get(i64, 4)));
  b.CreateStore(Pack(b, tag, bits), b.CreateInBoundsGEP(i8, seq, off));
  b.CreateStore(b.CreateAdd(len, llvm::ConstantInt::get(i64, 1)), b.CreateConstInBoundsGEP1_64(i8, seq, 8));
  b.CreateRet(seq);
  // Slow path: C++ growth / COW
  b.SetInsertPoint(slow_bb);
  auto callee =
      module.getOrInsertFunction("kura_rt_seq_append", llvm::FunctionType::get(ptr_ty, {ptr_ty, i64, i64}, false));
  b.CreateRet(b.CreateCall(callee, {seq, tag, bits}));
}

auto StringCmpStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  return llvm::FunctionType::get(llvm::Type::getInt64Ty(ctx), {ptr_ty, ptr_ty}, false);
}

void StringCmpStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
  fn->setOnlyReadsMemory();
}

void StringCmpStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i32 = llvm::Type::getInt32Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);

  llvm::Value* a = fn->getArg(0);
  llvm::Value* rhs = fn->getArg(1);

  llvm::Value* len_a = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, a, 8));
  llvm::Value* len_b = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, rhs, 8));
  llvm::Value* min_len = b.CreateIntrinsic(llvm::Intrinsic::umin, {i64}, {len_a, len_b});

  auto* entry_bb = b.GetInsertBlock();
  auto* memcmp_bb = llvm::BasicBlock::Create(ctx, "cmp.bytes", fn);
  auto* merge_bb = llvm::BasicBlock::Create(ctx, "cmp.merge", fn);
  auto* diff_bb = llvm::BasicBlock::Create(ctx, "cmp.diff", fn);
  auto* tie_bb = llvm::BasicBlock::Create(ctx, "cmp.tie", fn);

  b.CreateCondBr(b.CreateICmpNE(min_len, llvm::ConstantInt::get(i64, 0)), memcmp_bb, merge_bb);

  b.SetInsertPoint(memcmp_bb);
  auto memcmp_fn = module.getOrInsertFunction("memcmp", llvm::FunctionType::get(i32, {ptr_ty, ptr_ty, i64}, false));
  if (auto* mfn = llvm::dyn_cast<llvm::Function>(memcmp_fn.getCallee())) {
    mfn->setDoesNotThrow();
    mfn->setWillReturn();
    mfn->setOnlyReadsMemory();
  }
  llvm::Value* raw_cmp = b.CreateCall(
      memcmp_fn, {b.CreateConstInBoundsGEP1_64(i8, a, 16), b.CreateConstInBoundsGEP1_64(i8, rhs, 16), min_len});
  b.CreateBr(merge_bb);

  b.SetInsertPoint(merge_bb);
  llvm::PHINode* cmp = b.CreatePHI(i32, 2, "cmp.val");
  cmp->addIncoming(llvm::ConstantInt::get(i32, 0), entry_bb);
  cmp->addIncoming(raw_cmp, memcmp_bb);

  b.CreateCondBr(b.CreateICmpNE(cmp, llvm::ConstantInt::get(i32, 0)), diff_bb, tie_bb);

  // Prefix differed: return cmp < 0 ? -1 : 1
  b.SetInsertPoint(diff_bb);
  llvm::Value* is_neg = b.CreateICmpSLT(cmp, llvm::ConstantInt::get(i32, 0));
  b.CreateRet(b.CreateSelect(is_neg, llvm::ConstantInt::get(i64, -1), llvm::ConstantInt::get(i64, 1)));

  // Prefix matched: tie-break on length (len_a < len_b ? -1 : (len_a > len_b ? 1 : 0))
  b.SetInsertPoint(tie_bb);
  llvm::Value* lt = b.CreateICmpULT(len_a, len_b);
  llvm::Value* gt = b.CreateICmpUGT(len_a, len_b);
  llvm::Value* gt_val = b.CreateSelect(gt, llvm::ConstantInt::get(i64, 1), llvm::ConstantInt::get(i64, 0));
  b.CreateRet(b.CreateSelect(lt, llvm::ConstantInt::get(i64, -1), gt_val));
}

auto SeqSliceStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(ptr_ty, {ptr_ty, i64, i64}, false);
}

void SeqSliceStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void SeqSliceStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  llvm::MDBuilder md(ctx);

  llvm::Value* seq = fn->getArg(0);
  llvm::Value* begin = fn->getArg(1);
  llvm::Value* end_in = fn->getArg(2);

  llvm::Value* len = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, seq, 8));
  llvm::Value* is_sentinel = b.CreateICmpEQ(end_in, llvm::ConstantInt::get(i64, INT64_MIN));
  llvm::Value* end = b.CreateSelect(is_sentinel, len, end_in);

  // Bounds check: begin >= 0 && end >= begin && end <= len
  llvm::Value* ok_begin = b.CreateICmpSGE(begin, llvm::ConstantInt::get(i64, 0));
  llvm::Value* ok_order = b.CreateICmpSLE(begin, end);
  llvm::Value* ok_end = b.CreateICmpSLE(end, len);
  llvm::Value* in_range = b.CreateAnd(b.CreateAnd(ok_begin, ok_order), ok_end);

  auto* ok_bb = llvm::BasicBlock::Create(ctx, "slice.ok", fn);
  auto* fail_bb = llvm::BasicBlock::Create(ctx, "slice.fail", fn);

  b.CreateCondBr(in_range, ok_bb, fail_bb, md.createBranchWeights(2000, 1));

  b.SetInsertPoint(fail_bb);
  auto* msg = b.CreateGlobalString("slice is out of range", "kura.stub.slice_oob", 0, &module);
  Stub::EmitColdPanic(b, module, "kura_rt_panic", {ptr_ty}, {msg});

  b.SetInsertPoint(ok_bb);
  llvm::Value* count = b.CreateSub(end, begin);
  llvm::Value* out = b.CreateCall(Stub::Get<SeqNewStub>(module), {count});
  b.CreateStore(count, b.CreateConstInBoundsGEP1_64(i8, out, 8));

  llvm::Value* src_off =
      b.CreateAdd(llvm::ConstantInt::get(i64, 24), b.CreateShl(begin, llvm::ConstantInt::get(i64, 4)));
  llvm::Value* dst = b.CreateConstInBoundsGEP1_64(i8, out, 24);
  llvm::Value* src = b.CreateInBoundsGEP(i8, seq, src_off);
  llvm::Value* bytes = b.CreateShl(count, llvm::ConstantInt::get(i64, 4));
  b.CreateMemCpy(dst, llvm::Align(8), src, llvm::Align(8), bytes);
  b.CreateRet(out);
}

auto SeqFromVecStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(ptr_ty, {ptr_ty, i64}, false);
}

void SeqFromVecStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void SeqFromVecStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* f32 = llvm::Type::getFloatTy(ctx);
  auto* f64 = llvm::Type::getDoubleTy(ctx);

  llvm::Value* vals = fn->getArg(0);
  llvm::Value* lanes = fn->getArg(1);

  llvm::Value* seq = b.CreateCall(Stub::Get<SeqNewStub>(module), {lanes});
  b.CreateStore(lanes, b.CreateConstInBoundsGEP1_64(i8, seq, 8));

  auto* entry_bb = b.GetInsertBlock();
  auto* loop_bb = llvm::BasicBlock::Create(ctx, "vec2seq.loop", fn);
  auto* body_bb = llvm::BasicBlock::Create(ctx, "vec2seq.body", fn);
  auto* done_bb = llvm::BasicBlock::Create(ctx, "vec2seq.done", fn);
  b.CreateBr(loop_bb);

  b.SetInsertPoint(loop_bb);
  llvm::PHINode* idx = b.CreatePHI(i64, 2, "lane.idx");
  idx->addIncoming(llvm::ConstantInt::get(i64, 0), entry_bb);
  b.CreateCondBr(b.CreateICmpULT(idx, lanes), body_bb, done_bb);

  b.SetInsertPoint(body_bb);
  llvm::Value* f_val = b.CreateLoad(f32, b.CreateInBoundsGEP(f32, vals, idx));
  llvm::Value* d_val = b.CreateFPExt(f_val, f64);
  llvm::Value* bits = b.CreateBitCast(d_val, i64);
  llvm::Value* packed = Pack(b, llvm::ConstantInt::get(i64, rt::kTagFloat), bits);

  llvm::Value* off = b.CreateAdd(llvm::ConstantInt::get(i64, 24), b.CreateShl(idx, llvm::ConstantInt::get(i64, 4)));
  b.CreateStore(packed, b.CreateInBoundsGEP(i8, seq, off));

  idx->addIncoming(b.CreateAdd(idx, llvm::ConstantInt::get(i64, 1)), body_bb);
  b.CreateBr(loop_bb);

  b.SetInsertPoint(done_bb);
  b.CreateRet(seq);
}

auto StringJoinStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(ptr_ty, {ptr_ty, i64}, false);
}

void StringJoinStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void StringJoinStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);

  llvm::Value* parts = fn->getArg(0);
  llvm::Value* count = fn->getArg(1);

  auto* entry_bb = b.GetInsertBlock();
  auto* sum_loop = llvm::BasicBlock::Create(ctx, "join.sum.loop", fn);
  auto* sum_body = llvm::BasicBlock::Create(ctx, "join.sum.body", fn);
  auto* sum_add = llvm::BasicBlock::Create(ctx, "join.sum.add", fn);
  auto* sum_next = llvm::BasicBlock::Create(ctx, "join.sum.next", fn);
  auto* alloc_bb = llvm::BasicBlock::Create(ctx, "join.alloc", fn);
  auto* copy_loop = llvm::BasicBlock::Create(ctx, "join.copy.loop", fn);
  auto* copy_body = llvm::BasicBlock::Create(ctx, "join.copy.body", fn);
  auto* copy_do = llvm::BasicBlock::Create(ctx, "join.copy.do", fn);
  auto* copy_next = llvm::BasicBlock::Create(ctx, "join.copy.next", fn);
  auto* done_bb = llvm::BasicBlock::Create(ctx, "join.done", fn);

  b.CreateBr(sum_loop);

  // ── Pass 1: sum lengths of all non-null parts ─────────────────────────────
  b.SetInsertPoint(sum_loop);
  llvm::PHINode* i1 = b.CreatePHI(i64, 2, "sum.i");
  llvm::PHINode* total = b.CreatePHI(i64, 2, "sum.total");
  i1->addIncoming(llvm::ConstantInt::get(i64, 0), entry_bb);
  total->addIncoming(llvm::ConstantInt::get(i64, 0), entry_bb);
  b.CreateCondBr(b.CreateICmpULT(i1, count), sum_body, alloc_bb);

  b.SetInsertPoint(sum_body);
  llvm::Value* part1 = b.CreateLoad(ptr_ty, b.CreateInBoundsGEP(ptr_ty, parts, i1));
  b.CreateCondBr(b.CreateIsNotNull(part1), sum_add, sum_next);

  b.SetInsertPoint(sum_add);
  llvm::Value* len1 = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, part1, 8));
  llvm::Value* added_total = b.CreateAdd(total, len1);
  b.CreateBr(sum_next);

  b.SetInsertPoint(sum_next);
  llvm::PHINode* next_total = b.CreatePHI(i64, 2);
  next_total->addIncoming(total, sum_body);
  next_total->addIncoming(added_total, sum_add);
  llvm::Value* next_i1 = b.CreateAdd(i1, llvm::ConstantInt::get(i64, 1));
  i1->addIncoming(next_i1, sum_next);
  total->addIncoming(next_total, sum_next);
  b.CreateBr(sum_loop);

  // ── Allocate StringObj (PayloadSize = 8 + total + 1) ────────────────────
  b.SetInsertPoint(alloc_bb);
  llvm::Value* out = EmitAlloc(b, module, heap::ObjKind::kString, b.CreateAdd(total, llvm::ConstantInt::get(i64, 9)));
  b.CreateStore(total, b.CreateConstInBoundsGEP1_64(i8, out, 8));
  llvm::Value* dst_base = b.CreateConstInBoundsGEP1_64(i8, out, 16);
  b.CreateBr(copy_loop);

  // ── Pass 2: memcpy each non-empty string into `dst` ───────────────────────
  b.SetInsertPoint(copy_loop);
  llvm::PHINode* i2 = b.CreatePHI(i64, 2, "copy.i");
  llvm::PHINode* dst = b.CreatePHI(ptr_ty, 2, "copy.dst");
  i2->addIncoming(llvm::ConstantInt::get(i64, 0), alloc_bb);
  dst->addIncoming(dst_base, alloc_bb);
  b.CreateCondBr(b.CreateICmpULT(i2, count), copy_body, done_bb);

  b.SetInsertPoint(copy_body);
  llvm::Value* part2 = b.CreateLoad(ptr_ty, b.CreateInBoundsGEP(ptr_ty, parts, i2));
  b.CreateCondBr(b.CreateIsNotNull(part2), copy_do, copy_next);

  b.SetInsertPoint(copy_do);
  llvm::Value* len2 = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, part2, 8));
  llvm::Value* src2 = b.CreateConstInBoundsGEP1_64(i8, part2, 16);
  b.CreateMemCpy(dst, llvm::Align(1), src2, llvm::Align(1), len2);
  llvm::Value* bumped_dst = b.CreateInBoundsGEP(i8, dst, len2);
  b.CreateBr(copy_next);

  b.SetInsertPoint(copy_next);
  llvm::PHINode* next_dst = b.CreatePHI(ptr_ty, 2);
  next_dst->addIncoming(dst, copy_body);
  next_dst->addIncoming(bumped_dst, copy_do);
  llvm::Value* next_i2 = b.CreateAdd(i2, llvm::ConstantInt::get(i64, 1));
  i2->addIncoming(next_i2, copy_next);
  dst->addIncoming(next_dst, copy_next);
  b.CreateBr(copy_loop);

  // ── Null-terminate and return ─────────────────────────────────────────────
  b.SetInsertPoint(done_bb);
  b.CreateStore(llvm::ConstantInt::get(i8, 0), dst);
  b.CreateRet(out);
}

auto StoreIndexStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  return llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), {llvm::PointerType::get(ctx, 0), i64, i64, i64}, false);
}

void StoreIndexStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void StoreIndexStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  auto* void_ty = llvm::Type::getVoidTy(ctx);
  llvm::MDBuilder md(ctx);

  llvm::Value* obj = fn->getArg(0);
  llvm::Value* index = fn->getArg(1);
  llvm::Value* tag = fn->getArg(2);
  llvm::Value* bits = fn->getArg(3);

  llvm::Value* kind = b.CreateAnd(b.CreateLoad(i64, obj), llvm::ConstantInt::get(i64, 0xFF));

  auto* seq_bb = llvm::BasicBlock::Create(ctx, "store.seq", fn);
  auto* seq_push = llvm::BasicBlock::Create(ctx, "store.seq.push", fn);
  auto* seq_check_set = llvm::BasicBlock::Create(ctx, "store.seq.check_set", fn);
  auto* seq_write = llvm::BasicBlock::Create(ctx, "store.seq.write", fn);
  auto* seq_oob = llvm::BasicBlock::Create(ctx, "store.seq.oob", fn);
  auto* node_bb = llvm::BasicBlock::Create(ctx, "store.node", fn);
  auto* bad_bb = llvm::BasicBlock::Create(ctx, "store.bad", fn);

  auto* sw = b.CreateSwitch(kind, bad_bb, 2);
  sw->addCase(llvm::ConstantInt::get(i64, static_cast<uint64_t>(heap::ObjKind::kSeq)), seq_bb);
  sw->addCase(llvm::ConstantInt::get(i64, static_cast<uint64_t>(heap::ObjKind::kNode)), node_bb);

  // SeqObj: [8] length, [16] capacity, [24 + idx*16] items
  b.SetInsertPoint(seq_bb);
  llvm::Value* len = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, obj, 8));
  llvm::Value* cap = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, obj, 16));
  llvm::Value* is_append = b.CreateAnd(b.CreateICmpEQ(index, len), b.CreateICmpULT(len, cap));
  b.CreateCondBr(is_append, seq_push, seq_check_set);

  b.SetInsertPoint(seq_push);
  b.CreateStore(b.CreateAdd(len, llvm::ConstantInt::get(i64, 1)), b.CreateConstInBoundsGEP1_64(i8, obj, 8));
  b.CreateBr(seq_write);

  b.SetInsertPoint(seq_check_set);
  // Unsigned `index < len` checks `index >= 0 && index < length`
  b.CreateCondBr(b.CreateICmpULT(index, len), seq_write, seq_oob, md.createBranchWeights(2000, 1));

  b.SetInsertPoint(seq_write);
  llvm::Value* off = b.CreateAdd(llvm::ConstantInt::get(i64, 24), b.CreateShl(index, llvm::ConstantInt::get(i64, 4)));
  b.CreateStore(Pack(b, tag, bits), b.CreateInBoundsGEP(i8, obj, off));
  b.CreateRetVoid();

  b.SetInsertPoint(seq_oob);
  Stub::EmitColdPanic(b, module, "kura_rt_panic_store_oob", {i64, i64, i64}, {index, len, cap});

  b.SetInsertPoint(node_bb);
  auto node_fn = module.getOrInsertFunction("kura_rt_node_store_child",
                                            llvm::FunctionType::get(void_ty, {ptr_ty, i64, i64}, false));
  b.CreateCall(node_fn, {obj, tag, bits});
  b.CreateRetVoid();

  b.SetInsertPoint(bad_bb);
  auto* msg = b.CreateGlobalString("can't store into this value", "kura.stub.bad_store", 0, &module);
  Stub::EmitColdPanic(b, module, "kura_rt_panic", {ptr_ty}, {msg});
}

auto RecordSpreadStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  return llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), {ptr_ty, ptr_ty}, false);
}

void RecordSpreadStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void RecordSpreadStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  auto& ctx = b.getContext();
  auto* i64 = llvm::Type::getInt64Ty(ctx);
  auto* i32 = llvm::Type::getInt32Ty(ctx);
  auto* i8 = llvm::Type::getInt8Ty(ctx);
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  auto* void_ty = llvm::Type::getVoidTy(ctx);

  llvm::Value* dst = fn->getArg(0);
  llvm::Value* src = fn->getArg(1);

  llvm::Value* kind = b.CreateAnd(b.CreateLoad(i64, src), llvm::ConstantInt::get(i64, 0xFF));

  auto* rec_bb = llvm::BasicBlock::Create(ctx, "spread.rec", fn);
  auto* node_bb = llvm::BasicBlock::Create(ctx, "spread.node", fn);
  auto* bad_bb = llvm::BasicBlock::Create(ctx, "spread.bad", fn);
  auto* check_bb = llvm::BasicBlock::Create(ctx, "spread.check", fn);
  auto* loop_bb = llvm::BasicBlock::Create(ctx, "spread.loop", fn);
  auto* body_bb = llvm::BasicBlock::Create(ctx, "spread.body", fn);
  auto* done_bb = llvm::BasicBlock::Create(ctx, "spread.done", fn);

  auto* sw = b.CreateSwitch(kind, bad_bb, 2);
  sw->addCase(llvm::ConstantInt::get(i64, static_cast<uint64_t>(heap::ObjKind::kRecord)), rec_bb);
  sw->addCase(llvm::ConstantInt::get(i64, static_cast<uint64_t>(heap::ObjKind::kNode)), node_bb);

  b.SetInsertPoint(rec_bb);
  b.CreateBr(check_bb);

  b.SetInsertPoint(node_bb);
  llvm::Value* node_props = b.CreateLoad(ptr_ty, b.CreateConstInBoundsGEP1_64(i8, src, 16));
  b.CreateBr(check_bb);

  b.SetInsertPoint(bad_bb);
  auto* msg = b.CreateGlobalString("this value has no properties", "kura.stub.no_props", 0, &module);
  Stub::EmitColdPanic(b, module, "kura_rt_panic", {ptr_ty}, {msg});

  b.SetInsertPoint(check_bb);
  llvm::PHINode* from = b.CreatePHI(ptr_ty, 2, "spread.from");
  from->addIncoming(src, rec_bb);
  from->addIncoming(node_props, node_bb);
  b.CreateCondBr(b.CreateIsNull(from), done_bb, loop_bb);

  b.SetInsertPoint(loop_bb);
  llvm::Value* count32 = b.CreateLoad(i32, b.CreateConstInBoundsGEP1_64(i8, from, 8));
  llvm::Value* count = b.CreateZExt(count32, i64);
  b.CreateBr(body_bb);

  // Use a separate header block for the phi
  auto* iter_bb = llvm::BasicBlock::Create(ctx, "spread.iter", fn);
  body_bb->moveBefore(iter_bb);
  // Re-wire loop_bb -> iter_bb -> body_bb
  loop_bb->getTerminator()->eraseFromParent();
  b.SetInsertPoint(loop_bb);
  b.CreateBr(iter_bb);

  b.SetInsertPoint(iter_bb);
  llvm::PHINode* idx = b.CreatePHI(i64, 2, "spread.idx");
  idx->addIncoming(llvm::ConstantInt::get(i64, 0), loop_bb);
  b.CreateCondBr(b.CreateICmpULT(idx, count), body_bb, done_bb);

  b.SetInsertPoint(body_bb);
  // Field layout (32 bytes): [0] i64 hash, [8] ptr name, [16] i64 tag, [24] i64 bits
  llvm::Value* off = b.CreateAdd(llvm::ConstantInt::get(i64, 16), b.CreateShl(idx, llvm::ConstantInt::get(i64, 5)));
  llvm::Value* field_ptr = b.CreateInBoundsGEP(i8, from, off);
  llvm::Value* f_hash = b.CreateLoad(i64, field_ptr);
  llvm::Value* f_name = b.CreateLoad(ptr_ty, b.CreateConstInBoundsGEP1_64(i8, field_ptr, 8));
  llvm::Value* f_tag = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, field_ptr, 16));
  llvm::Value* f_bits = b.CreateLoad(i64, b.CreateConstInBoundsGEP1_64(i8, field_ptr, 24));

  auto set_fn = module.getOrInsertFunction("kura_rt_record_set",
                                           llvm::FunctionType::get(void_ty, {ptr_ty, i64, ptr_ty, i64, i64}, false));
  b.CreateCall(set_fn, {dst, f_hash, f_name, f_tag, f_bits});

  idx->addIncoming(b.CreateAdd(idx, llvm::ConstantInt::get(i64, 1)), body_bb);
  b.CreateBr(iter_bb);

  b.SetInsertPoint(done_bb);
  b.CreateRetVoid();
}

auto RecordMergeStub::Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType* {
  auto* ptr_ty = llvm::PointerType::get(ctx, 0);
  return llvm::FunctionType::get(ptr_ty, {ptr_ty, ptr_ty}, false);
}

void RecordMergeStub::Configure(llvm::Function* fn) {
  fn->setWillReturn();
}

void RecordMergeStub::Emit(llvm::IRBuilder<>& b, llvm::Module& module, llvm::Function* fn) {
  llvm::Value* a = fn->getArg(0);
  llvm::Value* rhs = fn->getArg(1);

  auto* count_fn = Stub::Get<RecordCountStub>(module);
  llvm::Value* cap = b.CreateAdd(b.CreateCall(count_fn, {a}), b.CreateCall(count_fn, {rhs}));
  llvm::Value* res = b.CreateCall(Stub::Get<RecordNewStub>(module), {cap});

  auto* spread_fn = Stub::Get<RecordSpreadStub>(module);
  b.CreateCall(spread_fn, {res, a});
  b.CreateCall(spread_fn, {res, rhs});
  b.CreateRet(res);
}
}  // namespace kura
