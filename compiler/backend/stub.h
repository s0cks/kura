#ifndef KURA_COMPILER_STUB_H
#define KURA_COMPILER_STUB_H

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <string_view>

namespace kura {
class Stub {
 public:
  template <typename T>
  static auto Get(llvm::Module& module) -> llvm::Function* {
    if (auto* existing = module.getFunction(T::kName))
      return existing;

    auto& ctx = module.getContext();
    auto* fn = llvm::Function::Create(T::Signature(ctx), llvm::GlobalValue::InternalLinkage, T::kName, &module);
    fn->setDoesNotThrow();
    T::Configure(fn);

    llvm::IRBuilder<> builder(ctx);
    builder.SetInsertPoint(llvm::BasicBlock::Create(ctx, "entry", fn));
    T::Emit(builder, module, fn);
    return fn;
  }

  // TODO(@s0cks): reduce visibility
  static auto ValueType(llvm::LLVMContext& ctx) -> llvm::StructType*;
  static auto Pack(llvm::IRBuilder<>& b, llvm::Value* tag, llvm::Value* bits) -> llvm::Value*;
  static void EmitColdPanic(llvm::IRBuilder<>& b, llvm::Module& module, const char* symbol,
                            llvm::ArrayRef<llvm::Type*> arg_tys, llvm::ArrayRef<llvm::Value*> args);
};

#define DECLARE_STUB(Name, SymbolName)                                                      \
  struct Name##Stub : public Stub {                                                         \
    static constexpr std::string_view kName = SymbolName;                                   \
    static auto Signature(llvm::LLVMContext& ctx) -> llvm::FunctionType*;                   \
    static void Configure(llvm::Function* fn);                                              \
    static void Emit(llvm::IRBuilder<>& builder, llvm::Module& module, llvm::Function* fn); \
  };

DECLARE_STUB(Sdiv, "kura.stub.sdiv");
DECLARE_STUB(Srem, "kura.stub.srem");
DECLARE_STUB(Unop, "kura.stub.unop");
DECLARE_STUB(ExpectTag, "kura.stub.expect_tag");
DECLARE_STUB(TracyBeginZone, "kura.stub.tracy_begin");
DECLARE_STUB(TracyEndZone, "kura.stub.tracy_end");
DECLARE_STUB(TupleGet, "kura.stub.tuple_get");
DECLARE_STUB(TupleSet, "kura.stub.tuple_set");
DECLARE_STUB(SeqGet, "kura.stub.seq_get");
DECLARE_STUB(Unbox, "kura.stub.unbox");
DECLARE_STUB(ClosureFn, "kura.stub.closure_fn");
DECLARE_STUB(Len, "kura.stub.len");
DECLARE_STUB(StackTuple, "kura.stub.stack_tuple");
DECLARE_STUB(StackSeq, "kura.stub.stack_seq");
DECLARE_STUB(StackRecord, "kura.stub.stack_record");
DECLARE_STUB(StackClosure, "kura.stub.stack_closure");
DECLARE_STUB(StackBox, "kura.stub.stack_box");
DECLARE_STUB(ClosureCapture, "kura.stub.closure_capture");
DECLARE_STUB(ClosureGetCapture, "kura.stub.closure_get_capture");
DECLARE_STUB(RecordCount, "kura.stub.record_count");
DECLARE_STUB(RecordGet, "kura.stub.record_get");
DECLARE_STUB(GetDyn, "kura.stub.get_dyn");
DECLARE_STUB(GetSafe, "kura.stub.get_safe");
DECLARE_STUB(ColorUnbox, "kura.stub.color_unbox");
DECLARE_STUB(BoxNew, "kura.stub.box_new");
DECLARE_STUB(TupleNew, "kura.stub.tuple_new");
DECLARE_STUB(SeqNew, "kura.stub.seq_new");
DECLARE_STUB(RecordNew, "kura.stub.record_new");
DECLARE_STUB(ClosureNew, "kura.stub.closure_new");
DECLARE_STUB(NodeNew, "kura.stub.node_new");
DECLARE_STUB(ColorNew, "kura.stub.color_new");
DECLARE_STUB(StringNew, "kura.stub.string_new");
DECLARE_STUB(StringConcat, "kura.stub.string_concat");
DECLARE_STUB(StringCmp, "kura.stub.string_cmp");
DECLARE_STUB(SeqConcat, "kura.stub.seq_concat");
DECLARE_STUB(SeqSlice, "kura.stub.seq_slice");
DECLARE_STUB(SeqFromVec, "kura.stub.seq_from_vec");
DECLARE_STUB(SeqAppend, "kura.stub.seq_append");
DECLARE_STUB(StringJoin, "kura.stub.string_join");
DECLARE_STUB(StoreIndex, "kura.stub.store_index");
DECLARE_STUB(RecordSpread, "kura.stub.record_spread");
DECLARE_STUB(RecordMerge, "kura.stub.record_merge");

#undef DECLARE_STUB
}  // namespace kura

#endif  // KURA_COMPILER_STUB_H
