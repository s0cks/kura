#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/PassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Target/TargetOptions.h>
#include <llvm/TargetParser/Host.h>

#include "scheme.h"

namespace scm {
SchemeLlvmEmitter::SchemeLlvmEmitter(SchemeState& state, llvm::LLVMContext& lctx, llvm::Module& mod) :
  state_(state),
  lctx_(lctx),
  mod_(mod),
  builder_(lctx) {
  i64_ty_ = llvm::Type::getInt64Ty(lctx_);
  i32_ty_ = llvm::Type::getInt32Ty(lctx_);
  ptr_ty_ = llvm::PointerType::getUnqual(lctx_);

  fn_ty_ = llvm::FunctionType::get(i64_ty_, {ptr_ty_, ptr_ty_, ptr_ty_, i32_ty_}, false);

  rt_make_closure_ = mod_.getOrInsertFunction(
      "kura_rt_make_closure", llvm::FunctionType::get(i64_ty_, {ptr_ty_, ptr_ty_, ptr_ty_, i32_ty_}, false));

  rt_call_ = mod_.getOrInsertFunction("kura_rt_call",
                                      llvm::FunctionType::get(i64_ty_, {ptr_ty_, i64_ty_, ptr_ty_, i32_ty_}, false));

  rt_tail_call_ = mod_.getOrInsertFunction("kura_rt_tail_call", fn_ty_);

  rt_global_get_ =
      mod_.getOrInsertFunction("kura_rt_global_get", llvm::FunctionType::get(i64_ty_, {ptr_ty_, i32_ty_}, false));

  rt_global_set_ = mod_.getOrInsertFunction(
      "kura_rt_global_set", llvm::FunctionType::get(llvm::Type::getVoidTy(lctx_), {ptr_ty_, i32_ty_, i64_ty_}, false));
}

auto SchemeLlvmEmitter::EmitVarLoad(const VarRefInfo& var) -> llvm::Value* {
  switch (var.kind) {
    case VarKind::kParam: {
      llvm::Value* slot_ptr = builder_.CreateGEP(i64_ty_, arg_args_, ConstI32(var.index));
      return builder_.CreateLoad(i64_ty_, slot_ptr);
    }
    case VarKind::kLocal: {
      return builder_.CreateLoad(i64_ty_, local_slots_[var.index]);
    }
    case VarKind::kCapture: {
      llvm::Value* cap_ptr = builder_.CreateGEP(i64_ty_, arg_captures_, ConstI32(var.index));
      return builder_.CreateLoad(i64_ty_, cap_ptr);
    }
    case VarKind::kGlobal: {
      return builder_.CreateCall(rt_global_get_, {arg_ctx_, ConstI32(var.index)});
    }
  }

  return ConstI64(Value::Void().raw);
}

void SchemeLlvmEmitter::EmitAll(std::span<const HoistedLambda> lambdas) {
  compiled_fns_.resize(lambdas.size(), nullptr);
  for (const auto& lam : lambdas)
    compiled_fns_[lam.id] = llvm::Function::Create(fn_ty_, llvm::GlobalValue::ExternalLinkage, lam.symbol_name, mod_);

  for (const auto& lam : lambdas)
    EmitLambda(lam);
}

void SchemeLlvmEmitter::EmitLambda(const HoistedLambda& lam) {
  cur_fn_ = compiled_fns_[lam.id];
  auto* entry = llvm::BasicBlock::Create(lctx_, "entry", cur_fn_);
  builder_.SetInsertPoint(entry);

  arg_ctx_ = cur_fn_->getArg(0);
  arg_captures_ = cur_fn_->getArg(1);
  arg_args_ = cur_fn_->getArg(2);
  arg_argc_ = cur_fn_->getArg(3);

  local_slots_.clear();
  for (uint32_t i = 0; i < lam.num_local_slots; ++i)
    local_slots_.push_back(builder_.CreateAlloca(i64_ty_, nullptr, "let.slot"));

  llvm::Value* result = EmitExpr(*lam.body);
  llvm::BasicBlock* end_bb = builder_.GetInsertBlock();
  if (end_bb && !end_bb->getTerminator()) {
    if (end_bb != &cur_fn_->getEntryBlock() && llvm::pred_empty(end_bb)) {
      end_bb->eraseFromParent();
    } else {
      builder_.CreateRet(result);
    }
  }
}

auto SchemeLlvmEmitter::EmitExpr(const CoreExpr& expr) -> llvm::Value* {
  return std::visit(
      [&](const auto& node) -> llvm::Value* {
        using T = std::decay_t<decltype(node)>;

        if constexpr (std::is_same_v<T, LitExpr>) {
          return ConstI64(node.raw_val);
        } else if constexpr (std::is_same_v<T, RefExpr>) {
          return EmitVarLoad(node.var);
        } else if constexpr (std::is_same_v<T, SetGlobExpr>) {
          llvm::Value* val = EmitExpr(*node.val);
          builder_.CreateCall(rt_global_set_, {arg_ctx_, ConstI32(node.sym), val});
          return ConstI64(Value::Void().raw);
        } else if constexpr (std::is_same_v<T, IfExpr>) {
          llvm::Value* cond_val = EmitExpr(*node.cond);
          llvm::Value* is_truthy = builder_.CreateICmpNE(cond_val, ConstI64(Value::kFalse));

          auto* then_bb = llvm::BasicBlock::Create(lctx_, "if.then", cur_fn_);
          auto* else_bb = llvm::BasicBlock::Create(lctx_, "if.else", cur_fn_);
          auto* merge_bb = llvm::BasicBlock::Create(lctx_, "if.merge", cur_fn_);
          builder_.CreateCondBr(is_truthy, then_bb, else_bb);

          builder_.SetInsertPoint(then_bb);
          llvm::Value* then_val = EmitExpr(*node.then_br);
          llvm::BasicBlock* then_end = builder_.GetInsertBlock();
          bool then_open = then_end && !then_end->getTerminator();
          if (then_open)
            builder_.CreateBr(merge_bb);

          builder_.SetInsertPoint(else_bb);
          llvm::Value* else_val = EmitExpr(*node.else_br);
          llvm::BasicBlock* else_end = builder_.GetInsertBlock();
          bool else_open = else_end && !else_end->getTerminator();
          if (else_open)
            builder_.CreateBr(merge_bb);

          builder_.SetInsertPoint(merge_bb);
          if (!then_open && !else_open) {
            return llvm::UndefValue::get(i64_ty_);
          }

          auto* phi = builder_.CreatePHI(i64_ty_, 2, "if.res");
          if (then_open)
            phi->addIncoming(then_val, then_end);
          if (else_open)
            phi->addIncoming(else_val, else_end);

          return phi;

        } else if constexpr (std::is_same_v<T, BeginExpr>) {
          if (node.seq.empty())
            return ConstI64(Value::Void().raw);
          llvm::Value* last = ConstI64(Value::Void().raw);
          for (const auto& step : node.seq) {
            if (builder_.GetInsertBlock()->getTerminator())
              break;
            last = EmitExpr(*step);
          }
          return last;

        } else if constexpr (std::is_same_v<T, LetExpr>) {
          for (const auto& b : node.bindings) {
            llvm::Value* init_val = EmitExpr(*b.init);
            builder_.CreateStore(init_val, local_slots_[b.slot]);
          }
          return EmitExpr(*node.body);

        } else if constexpr (std::is_same_v<T, CaseExpr>) {
          llvm::Value* key_val = EmitExpr(*node.key);
          auto* merge_bb = llvm::BasicBlock::Create(lctx_, "case.merge", cur_fn_);
          auto* default_bb = llvm::BasicBlock::Create(lctx_, "case.default", cur_fn_);

          const CaseArm* else_arm = nullptr;
          uint32_t total_cases = 0;
          for (const auto& arm : node.arms) {
            if (arm.datums.empty())
              else_arm = &arm;
            else
              total_cases += static_cast<uint32_t>(arm.datums.size());
          }

          auto* sw = builder_.CreateSwitch(key_val, default_bb, total_cases);
          std::vector<std::pair<llvm::Value*, llvm::BasicBlock*>> incoming;

          for (const auto& arm : node.arms) {
            if (arm.datums.empty())
              continue;

            auto* arm_bb = llvm::BasicBlock::Create(lctx_, "case.arm", cur_fn_);
            for (uint64_t datum : arm.datums)
              sw->addCase(builder_.getInt64(datum), arm_bb);

            builder_.SetInsertPoint(arm_bb);
            llvm::Value* arm_val = EmitExpr(*arm.body);
            llvm::BasicBlock* end_bb = builder_.GetInsertBlock();
            if (end_bb && !end_bb->getTerminator()) {
              builder_.CreateBr(merge_bb);
              incoming.emplace_back(arm_val, end_bb);
            }
          }

          builder_.SetInsertPoint(default_bb);
          llvm::Value* def_val = else_arm ? EmitExpr(*else_arm->body) : ConstI64(Value::Void().raw);
          llvm::BasicBlock* def_end = builder_.GetInsertBlock();
          if (def_end && !def_end->getTerminator()) {
            builder_.CreateBr(merge_bb);
            incoming.emplace_back(def_val, def_end);
          }

          builder_.SetInsertPoint(merge_bb);
          if (incoming.empty()) {
            return llvm::UndefValue::get(i64_ty_);
          }

          auto* phi = builder_.CreatePHI(i64_ty_, static_cast<unsigned>(incoming.size()), "case.res");
          for (auto& [val, bb] : incoming)
            phi->addIncoming(val, bb);

          return phi;
        } else if constexpr (std::is_same_v<T, ClosureExpr>) {
          llvm::Function* target_fn = compiled_fns_[node.lambda_id];
          uint32_t n = static_cast<uint32_t>(node.captures.size());
          if (n == 0) {
            llvm::Value* null_ptr = llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_ty_));
            return builder_.CreateCall(rt_make_closure_, {arg_ctx_, target_fn, null_ptr, ConstI32(0)});
          }

          auto* cap_buf = builder_.CreateAlloca(i64_ty_, ConstI32(n), "cap.tmp");
          for (uint32_t i = 0; i < n; ++i) {
            llvm::Value* v = EmitVarLoad(node.captures[i]);
            llvm::Value* dst = builder_.CreateGEP(i64_ty_, cap_buf, ConstI32(i));
            builder_.CreateStore(v, dst);
          }

          return builder_.CreateCall(rt_make_closure_, {arg_ctx_, target_fn, cap_buf, ConstI32(n)});
        } else if constexpr (std::is_same_v<T, CallExpr>) {
          llvm::Value* callee_val = EmitExpr(*node.callee);
          uint32_t argc = static_cast<uint32_t>(node.args.size());
          llvm::Value* args_ptr = nullptr;
          if (argc == 0) {
            args_ptr = llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_ty_));
          } else {
            auto* arg_buf = builder_.CreateAlloca(i64_ty_, ConstI32(argc), "call.args");
            for (uint32_t i = 0; i < argc; ++i) {
              llvm::Value* av = EmitExpr(*node.args[i]);
              llvm::Value* dst = builder_.CreateGEP(i64_ty_, arg_buf, ConstI32(i));
              builder_.CreateStore(av, dst);
            }

            args_ptr = arg_buf;
          }

          if (node.is_tail) {
            // Pass callee inside %captures slot (or dedicated tail helper with identical signature)
            // so LLVM emits a guaranteed musttail jump with zero stack growth.
            llvm::Value* callee_slot = builder_.CreateAlloca(i64_ty_, nullptr, "tail.callee");
            builder_.CreateStore(callee_val, callee_slot);
            auto* call = builder_.CreateCall(rt_tail_call_, {arg_ctx_, callee_slot, args_ptr, ConstI32(argc)});
            call->setTailCallKind(llvm::CallInst::TCK_MustTail);
            builder_.CreateRet(call);
            return call;
          }

          return builder_.CreateCall(rt_call_, {arg_ctx_, callee_val, args_ptr, ConstI32(argc)});
        }
      },
      expr.node);
}
}  // namespace scm
