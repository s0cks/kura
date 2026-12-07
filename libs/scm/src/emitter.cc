#include <llvm/IR/CFG.h>
#include <llvm/Support/CodeGen.h>

#include "scheme.h"

namespace scm {
namespace {
struct Layout {
  uint64_t kind_off;
  uint64_t car_off;
  uint64_t cdr_off;
};

auto ProbeLayout() -> Layout {
  Pair probe(Value::Nil(), Value::Nil());
  const auto* base = reinterpret_cast<const char*>(&probe);
  return Layout{static_cast<uint64_t>(reinterpret_cast<const char*>(&probe.kind) - base),
                static_cast<uint64_t>(reinterpret_cast<const char*>(&probe.car) - base),
                static_cast<uint64_t>(reinterpret_cast<const char*>(&probe.cdr) - base)};
}
}  // namespace

// BasicBlock::getTerminator() is not guaranteed to return nullptr for an empty
// block on every LLVM version (it does on 20, not on 22), so check explicitly.
auto HasTerminator(const llvm::BasicBlock* bb) -> bool {
  return !bb->empty() && bb->back().isTerminator();
}

SchemeLlvmEmitter::SchemeLlvmEmitter(SchemeState& state, llvm::LLVMContext& lctx, llvm::Module& mod,
                                     std::string unit_prefix) :
  state_(state),
  lctx_(lctx),
  mod_(mod),
  builder_(lctx),
  prefix_(std::move(unit_prefix)) {
  i64_ty_ = llvm::Type::getInt64Ty(lctx_);
  i32_ty_ = llvm::Type::getInt32Ty(lctx_);
  ptr_ty_ = llvm::PointerType::getUnqual(lctx_);
  auto* void_ty = llvm::Type::getVoidTy(lctx_);
  fn_ty_ = llvm::FunctionType::get(i64_ty_, {ptr_ty_, ptr_ty_, ptr_ty_, i32_ty_}, false);

  const auto decl = [&](llvm::StringRef name, llvm::FunctionType* ty) {
    auto callee = mod_.getOrInsertFunction(name, ty);
    if (auto* f = llvm::dyn_cast<llvm::Function>(callee.getCallee()))
      f->addFnAttr(llvm::Attribute::NoUnwind);
    return callee;
  };

  rt_make_closure_ =
      decl("djeme_rt_make_closure", llvm::FunctionType::get(i64_ty_, {ptr_ty_, ptr_ty_, ptr_ty_, i32_ty_}, false));
  rt_call_ = decl("djeme_rt_call", llvm::FunctionType::get(i64_ty_, {ptr_ty_, i64_ty_, ptr_ty_, i32_ty_}, false));
  rt_call_global_ =
      decl("djeme_rt_call_global", llvm::FunctionType::get(i64_ty_, {ptr_ty_, i32_ty_, ptr_ty_, i32_ty_}, false));
  rt_tail_call_ = decl("djeme_rt_tail_call", fn_ty_);
  rt_tail_buffer_ = decl("djeme_rt_tail_buffer", llvm::FunctionType::get(ptr_ty_, {ptr_ty_}, false));
  rt_global_get_ = decl("djeme_rt_global_get", llvm::FunctionType::get(i64_ty_, {ptr_ty_, i32_ty_}, false));
  rt_global_set_ = decl("djeme_rt_global_set", llvm::FunctionType::get(void_ty, {ptr_ty_, i32_ty_, i64_ty_}, false));
  rt_cons_ = decl("djeme_rt_cons", llvm::FunctionType::get(i64_ty_, {ptr_ty_, i64_ty_, i64_ty_}, false));
  rt_make_rest_ =
      decl("djeme_rt_make_rest", llvm::FunctionType::get(i64_ty_, {ptr_ty_, ptr_ty_, i32_ty_, i32_ty_}, false));
  rt_arity_error_ = decl("djeme_rt_arity_error",
                         llvm::FunctionType::get(i64_ty_, {ptr_ty_, ptr_ty_, i32_ty_, i32_ty_, i32_ty_}, false));
  rt_closure_patch_ =
      decl("djeme_rt_closure_patch", llvm::FunctionType::get(void_ty, {i64_ty_, i32_ty_, i64_ty_}, false));
}

void SchemeLlvmEmitter::CollectSymbols(const CoreExpr& e) {
  const auto add = [&](Symbol s) {
    if (sym_index_.emplace(s, static_cast<uint32_t>(unit_syms_.size())).second)
      unit_syms_.push_back(s);
  };

  if (const auto* r = std::get_if<RefExpr>(&e.node)) {
    if (r->var.kind == VarKind::kGlobal)
      add(r->var.sym);
  } else if (const auto* s = std::get_if<SetGlobExpr>(&e.node)) {
    add(s->sym);
    CollectSymbols(*s->val);
  } else if (const auto* i = std::get_if<IfExpr>(&e.node)) {
    CollectSymbols(*i->cond);
    CollectSymbols(*i->then_br);
    CollectSymbols(*i->else_br);
  } else if (const auto* b = std::get_if<BeginExpr>(&e.node)) {
    for (const auto& x : b->seq)
      CollectSymbols(*x);
  } else if (const auto* l = std::get_if<LetExpr>(&e.node)) {
    for (const auto& bd : l->bindings)
      CollectSymbols(*bd.init);
    CollectSymbols(*l->body);
  } else if (const auto* c = std::get_if<CaseExpr>(&e.node)) {
    CollectSymbols(*c->key);
    for (const auto& arm : c->arms)
      CollectSymbols(*arm.body);
  } else if (const auto* call = std::get_if<CallExpr>(&e.node)) {
    CollectSymbols(*call->callee);
    for (const auto& a : call->args)
      CollectSymbols(*a);
  }
}

auto SchemeLlvmEmitter::SymId(Symbol compile_sym) -> llvm::Value* {
  const auto idx = sym_index_.at(compile_sym);
  auto* gep = builder_.CreateConstInBoundsGEP2_32(symids_ty_, symids_gv_, 0, idx);
  return builder_.CreateLoad(i32_ty_, gep);
}

auto SchemeLlvmEmitter::LitValue(const LitExpr& lit) -> llvm::Value* {
  if (lit.lit_index < 0)
    return ConstI64(lit.raw_val);
  auto* gep = builder_.CreateConstInBoundsGEP2_32(lits_ty_, lits_gv_, 0, static_cast<uint32_t>(lit.lit_index));
  return builder_.CreateLoad(i64_ty_, gep);
}

auto SchemeLlvmEmitter::EntryAlloca(llvm::Type* ty, uint32_t count, const char* name) -> llvm::AllocaInst* {
  // Always in the entry block: allocas elsewhere are dynamic and would grow the
  // stack on every iteration of a self-tail-call loop.
  llvm::IRBuilder<> eb(&cur_fn_->getEntryBlock(), cur_fn_->getEntryBlock().begin());
  return eb.CreateAlloca(ty, count > 1 ? ConstI32(count) : nullptr, name);
}

auto SchemeLlvmEmitter::BoolValue(llvm::Value* i1) -> llvm::Value* {
  return builder_.CreateSelect(i1, ConstI64(Value::True().raw), ConstI64(Value::False().raw));
}

auto SchemeLlvmEmitter::EmitVarLoad(const VarRefInfo& var) -> llvm::Value* {
  switch (var.kind) {
    case VarKind::kParam:
      return builder_.CreateLoad(i64_ty_, param_slots_[var.index]);
    case VarKind::kLocal:
      return builder_.CreateLoad(i64_ty_, local_slots_[var.index]);
    case VarKind::kCapture: {
      auto* gep = builder_.CreateConstInBoundsGEP1_32(i64_ty_, arg_captures_, var.index);
      return builder_.CreateLoad(i64_ty_, gep);
    }
    case VarKind::kGlobal:
      return builder_.CreateCall(rt_global_get_, {arg_ctx_, SymId(var.sym)});
  }
  __builtin_unreachable();
}

auto SchemeLlvmEmitter::EmitArgBuffer(std::span<llvm::Value* const> args) -> llvm::Value* {
  if (args.empty())
    return llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_ty_));
  auto* buf = EntryAlloca(i64_ty_, static_cast<uint32_t>(args.size()), "args");
  for (uint32_t i = 0; i < args.size(); i++)
    builder_.CreateStore(args[i], builder_.CreateConstInBoundsGEP1_32(i64_ty_, buf, i));
  return buf;
}

auto SchemeLlvmEmitter::EmitTailCall(llvm::Value* callee, std::span<llvm::Value* const> args) -> llvm::Value* {
  const auto argc = static_cast<uint32_t>(args.size());
  if (argc > SchemeState::kMaxTailArgs) {
    auto* res = builder_.CreateCall(rt_call_, {arg_ctx_, callee, EmitArgBuffer(args), ConstI32(argc)});
    builder_.CreateRet(res);
    return llvm::UndefValue::get(i64_ty_);
  }

  // The arguments live in a state-owned buffer rather than this frame: a
  // musttail call discards the frame before the callee reads them. The callee
  // copies its params out on entry, so sharing one buffer is safe.
  auto* buf = builder_.CreateCall(rt_tail_buffer_, {arg_ctx_});
  for (uint32_t i = 0; i < argc; i++)
    builder_.CreateStore(args[i], builder_.CreateConstInBoundsGEP1_32(i64_ty_, buf, i));

  auto* callee_ptr = builder_.CreateIntToPtr(callee, ptr_ty_);
  auto* call = builder_.CreateCall(rt_tail_call_, {arg_ctx_, callee_ptr, buf, ConstI32(argc)});
  call->setTailCallKind(llvm::CallInst::TCK_MustTail);
  builder_.CreateRet(call);
  return llvm::UndefValue::get(i64_ty_);
}

auto SchemeLlvmEmitter::EmitPrimitive(std::string_view name, std::span<llvm::Value* const> a) -> llvm::Value* {
  static const Layout layout = ProbeLayout();
  const auto field = [&](llvm::Value* v, uint64_t off) -> llvm::Value* {
    auto* p = builder_.CreateIntToPtr(v, ptr_ty_);
    auto* gep = builder_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(lctx_), p, off);
    return builder_.CreateLoad(i64_ty_, gep);
  };

  if (a.size() == 1) {
    if (name == "car")
      return field(a[0], layout.car_off);
    if (name == "cdr")
      return field(a[0], layout.cdr_off);
    if (name == "null?")
      return BoolValue(builder_.CreateICmpEQ(a[0], ConstI64(Value::Nil().raw)));
    if (name == "not")
      return BoolValue(builder_.CreateICmpEQ(a[0], ConstI64(Value::False().raw)));
    if (name == "pair?") {
      auto* is_obj = builder_.CreateICmpEQ(builder_.CreateAnd(a[0], ConstI64(Value::kTagMask)), ConstI64(0));
      auto* non_null = builder_.CreateICmpNE(a[0], ConstI64(0));
      auto* maybe = builder_.CreateAnd(is_obj, non_null);
      auto* head = builder_.GetInsertBlock();
      auto* chk = llvm::BasicBlock::Create(lctx_, "pair.chk", cur_fn_);
      auto* mrg = llvm::BasicBlock::Create(lctx_, "pair.mrg", cur_fn_);
      builder_.CreateCondBr(maybe, chk, mrg);
      builder_.SetInsertPoint(chk);
      auto* p = builder_.CreateIntToPtr(a[0], ptr_ty_);
      auto* kptr = builder_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(lctx_), p, layout.kind_off);
      auto* kind = builder_.CreateLoad(llvm::Type::getInt8Ty(lctx_), kptr);
      auto* is_pair = builder_.CreateICmpEQ(
          kind, llvm::ConstantInt::get(llvm::Type::getInt8Ty(lctx_), static_cast<uint8_t>(ObjKind::kPair)));
      builder_.CreateBr(mrg);
      builder_.SetInsertPoint(mrg);
      auto* phi = builder_.CreatePHI(llvm::Type::getInt1Ty(lctx_), 2);
      phi->addIncoming(llvm::ConstantInt::getFalse(lctx_), head);
      phi->addIncoming(is_pair, chk);
      return BoolValue(phi);
    }
  } else if (a.size() == 2) {
    if (name == "eq?" || name == "=")
      return BoolValue(builder_.CreateICmpEQ(a[0], a[1]));
    if (name == "<")
      return BoolValue(builder_.CreateICmpSLT(a[0], a[1]));
    if (name == ">=")
      return BoolValue(builder_.CreateICmpSGE(a[0], a[1]));
    if (name == "cons")
      return builder_.CreateCall(rt_cons_, {arg_ctx_, a[0], a[1]});
    // fixnum = (n << 3) | 1
    if (name == "+")
      return builder_.CreateAdd(a[0], builder_.CreateSub(a[1], ConstI64(1)));
    if (name == "-")
      return builder_.CreateAdd(builder_.CreateSub(a[0], a[1]), ConstI64(1));
    if (name == "*") {
      auto* x = builder_.CreateAShr(a[0], ConstI64(3));
      auto* y = builder_.CreateAShr(a[1], ConstI64(3));
      return builder_.CreateOr(builder_.CreateShl(builder_.CreateMul(x, y), ConstI64(3)), ConstI64(1));
    }
  }

  return nullptr;
}

auto SchemeLlvmEmitter::EmitCall(const CallExpr& call) -> llvm::Value* {
  const RefExpr* gref = nullptr;
  if (const auto* r = std::get_if<RefExpr>(&call.callee->node); r != nullptr && r->var.kind == VarKind::kGlobal)
    gref = r;

  llvm::Value* callee_val = gref == nullptr ? EmitExpr(*call.callee) : nullptr;
  std::vector<llvm::Value*> args;
  args.reserve(call.args.size());
  for (const auto& a : call.args)
    args.push_back(EmitExpr(*a));
  const auto argc = static_cast<uint32_t>(args.size());

  if (call.self_tail) {
    for (uint32_t i = 0; i < argc; i++)
      builder_.CreateStore(args[i], param_slots_[i]);
    builder_.CreateBr(loop_bb_);
    return llvm::UndefValue::get(i64_ty_);
  }

  if (gref != nullptr) {
    const Symbol sym = gref->var.sym;
    if (auto it = prog_->known_fns.find(sym); it != prog_->known_fns.end()) {
      const auto& target = prog_->lambdas[it->second];
      const auto nparams = static_cast<uint32_t>(target.params.size());
      const bool arity_ok = target.rest_param == kInvalidSymbol ? argc == nparams : argc >= nparams;
      if (arity_ok) {
        auto* direct =
            builder_.CreateCall(fn_ty_, compiled_fns_[it->second],
                                {arg_ctx_, llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_ty_)),
                                 EmitArgBuffer(args), ConstI32(argc)});
        // Deliberately not marked `tail`: args live in this frame, and a `tail`
        // call may free the frame before the callee reads them.
        return direct;
      }
    } else if (!prog_->defined_globals.contains(sym)) {
      if (auto* prim = EmitPrimitive(state_.SymbolName(sym), args))
        return prim;
    }

    if (call.is_tail && prog_->defined_globals.contains(sym))
      return EmitTailCall(builder_.CreateCall(rt_global_get_, {arg_ctx_, SymId(sym)}), args);

    return builder_.CreateCall(rt_call_global_, {arg_ctx_, SymId(sym), EmitArgBuffer(args), ConstI32(argc)});
  }

  if (call.is_tail)
    return EmitTailCall(callee_val, args);
  return builder_.CreateCall(rt_call_, {arg_ctx_, callee_val, EmitArgBuffer(args), ConstI32(argc)});
}

auto SchemeLlvmEmitter::EmitExpr(const CoreExpr& expr) -> llvm::Value* {
  const auto undef = [&] {
    return static_cast<llvm::Value*>(llvm::UndefValue::get(i64_ty_));
  };
  const auto closed = [&] {
    return HasTerminator(builder_.GetInsertBlock());
  };

  if (const auto* lit = std::get_if<LitExpr>(&expr.node))
    return LitValue(*lit);

  if (const auto* ref = std::get_if<RefExpr>(&expr.node))
    return EmitVarLoad(ref->var);

  if (const auto* set = std::get_if<SetGlobExpr>(&expr.node)) {
    auto* v = EmitExpr(*set->val);
    builder_.CreateCall(rt_global_set_, {arg_ctx_, SymId(set->sym), v});
    return ConstI64(Value::Void().raw);
  }

  if (const auto* iff = std::get_if<IfExpr>(&expr.node)) {
    auto* c = EmitExpr(*iff->cond);
    auto* test = builder_.CreateICmpNE(c, ConstI64(Value::False().raw));
    auto* then_bb = llvm::BasicBlock::Create(lctx_, "if.then", cur_fn_);
    auto* else_bb = llvm::BasicBlock::Create(lctx_, "if.else", cur_fn_);
    auto* merge_bb = llvm::BasicBlock::Create(lctx_, "if.end", cur_fn_);
    builder_.CreateCondBr(test, then_bb, else_bb);

    builder_.SetInsertPoint(then_bb);
    auto* tv = EmitExpr(*iff->then_br);
    auto* then_end = builder_.GetInsertBlock();
    const bool then_open = !closed();
    if (then_open)
      builder_.CreateBr(merge_bb);

    builder_.SetInsertPoint(else_bb);
    auto* ev = EmitExpr(*iff->else_br);
    auto* else_end = builder_.GetInsertBlock();
    const bool else_open = !closed();
    if (else_open)
      builder_.CreateBr(merge_bb);

    builder_.SetInsertPoint(merge_bb);
    if (then_open && else_open) {
      auto* phi = builder_.CreatePHI(i64_ty_, 2);
      phi->addIncoming(tv, then_end);
      phi->addIncoming(ev, else_end);
      return phi;
    }
    if (then_open)
      return tv;
    if (else_open)
      return ev;
    return undef();
  }

  if (const auto* beg = std::get_if<BeginExpr>(&expr.node)) {
    llvm::Value* last = ConstI64(Value::Void().raw);
    for (const auto& e : beg->seq) {
      last = EmitExpr(*e);
      if (closed())
        break;
    }
    return last;
  }

  if (const auto* let = std::get_if<LetExpr>(&expr.node)) {
    if (let->recursive) {
      for (const auto& b : let->bindings)
        builder_.CreateStore(ConstI64(Value::Void().raw), local_slots_[b.slot]);
    }

    for (const auto& b : let->bindings)
      builder_.CreateStore(EmitExpr(*b.init), local_slots_[b.slot]);

    if (let->recursive) {
      // Closures were built before later siblings (or themselves) had a value;
      // patch those captures now that every slot is initialized.
      std::unordered_set<uint32_t> group;
      for (const auto& b : let->bindings)
        group.insert(b.slot);
      for (const auto& b : let->bindings) {
        const auto* clo = std::get_if<ClosureExpr>(&b.init->node);
        if (clo == nullptr)
          continue;
        for (uint32_t j = 0; j < clo->captures.size(); j++) {
          const auto& src = clo->captures[j];
          if (src.kind == VarKind::kLocal && group.contains(src.index)) {
            auto* closure = builder_.CreateLoad(i64_ty_, local_slots_[b.slot]);
            auto* val = builder_.CreateLoad(i64_ty_, local_slots_[src.index]);
            builder_.CreateCall(rt_closure_patch_, {closure, ConstI32(j), val});
          }
        }
      }
    }

    return EmitExpr(*let->body);
  }

  if (const auto* cs = std::get_if<CaseExpr>(&expr.node)) {
    auto* key = EmitExpr(*cs->key);
    auto* merge_bb = llvm::BasicBlock::Create(lctx_, "case.end", cur_fn_);
    std::vector<std::pair<llvm::BasicBlock*, llvm::Value*>> incoming;
    const CaseArm* else_arm = nullptr;

    // Datums are symbols/strings whose raw values only exist at load time, so
    // this is a compare chain against the literal table rather than a switch.
    for (const auto& arm : cs->arms) {
      if (arm.datums.empty()) {
        else_arm = &arm;
        continue;
      }

      llvm::Value* hit = nullptr;
      for (const auto& d : arm.datums) {
        auto* eq = builder_.CreateICmpEQ(key, LitValue(d));
        hit = hit == nullptr ? eq : builder_.CreateOr(hit, eq);
      }

      auto* body_bb = llvm::BasicBlock::Create(lctx_, "case.arm", cur_fn_);
      auto* next_bb = llvm::BasicBlock::Create(lctx_, "case.next", cur_fn_);
      builder_.CreateCondBr(hit, body_bb, next_bb);

      builder_.SetInsertPoint(body_bb);
      auto* v = EmitExpr(*arm.body);
      if (!closed()) {
        incoming.emplace_back(builder_.GetInsertBlock(), v);
        builder_.CreateBr(merge_bb);
      }
      builder_.SetInsertPoint(next_bb);
    }

    llvm::Value* dv = else_arm != nullptr ? EmitExpr(*else_arm->body) : ConstI64(Value::Void().raw);
    if (!closed()) {
      incoming.emplace_back(builder_.GetInsertBlock(), dv);
      builder_.CreateBr(merge_bb);
    }

    builder_.SetInsertPoint(merge_bb);
    if (incoming.empty())
      return undef();
    auto* phi = builder_.CreatePHI(i64_ty_, static_cast<unsigned>(incoming.size()));
    for (auto& [bb, v] : incoming)
      phi->addIncoming(v, bb);
    return phi;
  }

  if (const auto* call = std::get_if<CallExpr>(&expr.node))
    return EmitCall(*call);

  if (const auto* clo = std::get_if<ClosureExpr>(&expr.node)) {
    const auto n = static_cast<uint32_t>(clo->captures.size());
    std::vector<llvm::Value*> caps;
    for (const auto& c : clo->captures)
      caps.push_back(EmitVarLoad(c));
    return builder_.CreateCall(rt_make_closure_,
                               {arg_ctx_, compiled_fns_[clo->lambda_id], EmitArgBuffer(caps), ConstI32(n)});
  }

  return undef();
}

void SchemeLlvmEmitter::EmitLambda(const HoistedLambda& lam) {
  cur_lam_ = &lam;
  cur_fn_ = compiled_fns_[lam.id];

  auto it = cur_fn_->arg_begin();
  arg_ctx_ = &*it++;
  arg_captures_ = &*it++;
  arg_args_ = &*it++;
  arg_argc_ = &*it++;

  auto* entry = llvm::BasicBlock::Create(lctx_, "entry", cur_fn_);
  builder_.SetInsertPoint(entry);

  const auto nfixed = static_cast<uint32_t>(lam.params.size());
  const bool has_rest = lam.rest_param != kInvalidSymbol;
  param_slots_.clear();
  local_slots_.clear();
  for (uint32_t i = 0; i < nfixed + (has_rest ? 1 : 0); i++)
    param_slots_.push_back(EntryAlloca(i64_ty_, 1, "param"));
  for (uint32_t i = 0; i < lam.num_local_slots; i++)
    local_slots_.push_back(EntryAlloca(i64_ty_, 1, "local"));

  auto* body_bb = llvm::BasicBlock::Create(lctx_, "body", cur_fn_);
  loop_bb_ = body_bb;

  if (lam.id != 0) {
    auto* bad = has_rest ? builder_.CreateICmpULT(arg_argc_, ConstI32(nfixed))
                         : builder_.CreateICmpNE(arg_argc_, ConstI32(nfixed));
    auto* err_bb = llvm::BasicBlock::Create(lctx_, "arity.err", cur_fn_);
    auto* ok_bb = llvm::BasicBlock::Create(lctx_, "arity.ok", cur_fn_);
    builder_.CreateCondBr(bad, err_bb, ok_bb);

    builder_.SetInsertPoint(err_bb);
    const std::string name = lam.name == kInvalidSymbol ? "<lambda>" : std::string(state_.SymbolName(lam.name));
    auto* name_str = builder_.CreateGlobalString(name, "", 0, &mod_);
    auto* res = builder_.CreateCall(rt_arity_error_,
                                    {arg_ctx_, name_str, ConstI32(nfixed), arg_argc_, ConstI32(has_rest ? 1 : 0)});
    builder_.CreateRet(res);
    builder_.SetInsertPoint(ok_bb);
  }

  // Params are copied out of the args buffer immediately: it may be the
  // state's shared tail-call buffer.
  for (uint32_t i = 0; i < nfixed; i++) {
    auto* gep = builder_.CreateConstInBoundsGEP1_32(i64_ty_, arg_args_, i);
    builder_.CreateStore(builder_.CreateLoad(i64_ty_, gep), param_slots_[i]);
  }
  if (has_rest) {
    auto* rest = builder_.CreateCall(rt_make_rest_, {arg_ctx_, arg_args_, ConstI32(nfixed), arg_argc_});
    builder_.CreateStore(rest, param_slots_[nfixed]);
  }
  builder_.CreateBr(body_bb);
  builder_.SetInsertPoint(body_bb);

  auto* val = EmitExpr(*lam.body);

  // Terminate whatever is still open. This scans the function rather than
  // trusting the builder's current block: reachable open blocks return the
  // body's value, unreachable ones (e.g. the merge block after an `if` whose
  // branches both tail-called) just get `unreachable`.
  std::vector<llvm::BasicBlock*> open;
  for (auto& bb : *cur_fn_) {
    if (!HasTerminator(&bb))
      open.push_back(&bb);
  }

  bool returned = false;
  for (auto* bb : open) {
    llvm::IRBuilder<> b(bb);
    const bool reachable = bb == &cur_fn_->getEntryBlock() || !llvm::pred_empty(bb);
    if (reachable && !returned) {
      b.CreateRet(val);
      returned = true;
    } else if (reachable) {
      b.CreateRet(llvm::UndefValue::get(i64_ty_));
    } else {
      b.CreateUnreachable();
    }
  }
}

void SchemeLlvmEmitter::EmitProgram(const CoreProgram& program) {
  prog_ = &program;
  unit_syms_.clear();
  sym_index_.clear();
  for (const auto& lam : program.lambdas)
    if (lam.body)
      CollectSymbols(*lam.body);

  symids_ty_ = llvm::ArrayType::get(i32_ty_, std::max<size_t>(unit_syms_.size(), 1));
  symids_gv_ = new llvm::GlobalVariable(mod_, symids_ty_, false, llvm::GlobalValue::InternalLinkage,
                                        llvm::ConstantAggregateZero::get(symids_ty_), prefix_ + "_symids");
  lits_ty_ = llvm::ArrayType::get(i64_ty_, std::max<size_t>(program.literals.size(), 1));
  lits_gv_ = new llvm::GlobalVariable(mod_, lits_ty_, false, llvm::GlobalValue::InternalLinkage,
                                      llvm::ConstantAggregateZero::get(lits_ty_), prefix_ + "_lits");

  compiled_fns_.clear();
  for (const auto& lam : program.lambdas) {
    auto* fn = llvm::Function::Create(fn_ty_, llvm::GlobalValue::InternalLinkage, lam.symbol_name, &mod_);
    fn->addFnAttr(llvm::Attribute::NoUnwind);
    fn->setUWTableKind(llvm::UWTableKind::Default);
    compiled_fns_.push_back(fn);
  }

  for (const auto& lam : program.lambdas)
    EmitLambda(lam);

  // CompiledUnit descriptor
  const auto string_array = [&](const std::vector<std::string>& strs) -> llvm::Constant* {
    if (strs.empty())
      return llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_ty_));
    std::vector<llvm::Constant*> elems;
    for (size_t i = 0; i < strs.size(); i++) {
      elems.push_back(builder_.CreateGlobalString(strs[i], prefix_ + "_str", 0, &mod_));
    }
    auto* arr_ty = llvm::ArrayType::get(ptr_ty_, elems.size());
    return new llvm::GlobalVariable(mod_, arr_ty, true, llvm::GlobalValue::InternalLinkage,
                                    llvm::ConstantArray::get(arr_ty, elems), prefix_ + "_strtab");
  };

  std::vector<std::string> sym_names;
  for (Symbol s : unit_syms_)
    sym_names.emplace_back(state_.SymbolName(s));
  std::vector<std::string> lit_src;
  for (const Value& v : program.literals)
    lit_src.push_back(DatumToString(state_, v));

  auto* desc_ty =
      llvm::StructType::get(lctx_, {i32_ty_, i32_ty_, ptr_ty_, ptr_ty_, i32_ty_, ptr_ty_, ptr_ty_, ptr_ty_});
  auto* desc_init = llvm::ConstantStruct::get(
      desc_ty, {ConstI32(CompiledUnit::kAbiVersion), ConstI32(static_cast<uint32_t>(unit_syms_.size())),
                string_array(sym_names), symids_gv_, ConstI32(static_cast<uint32_t>(program.literals.size())),
                string_array(lit_src), lits_gv_, compiled_fns_[0]});
  new llvm::GlobalVariable(mod_, desc_ty, true, llvm::GlobalValue::ExternalLinkage, desc_init, prefix_ + "_unit");
}
}  // namespace scm
