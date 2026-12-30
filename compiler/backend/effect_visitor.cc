#include "compiler/backend/effect_visitor.h"

#include <print>

#include "compiler/backend/c_compile.h"
#include "compiler/backend/value_visitor.h"
#include "runtime/function.h"
#include "runtime/local_scope.h"

namespace {
static inline auto LookupBuiltinCastTarget(std::string_view name, kura::TypeId* out_type) {
#define DEFINE_CHECK(Name)                         \
  if (name == #Name) {                             \
    *out_type = kura::BuiltinTypes::k##Name##Type; \
    return true;                                   \
  }

  DEFINE_CHECK(String);
  DEFINE_CHECK(Int);
  DEFINE_CHECK(Float);
  DEFINE_CHECK(Bool);
#undef DEFINE_CHECK

  return false;
}
}  // namespace

namespace kura {
auto EffectVisitor::VisitPerform(expr::PerformExpr* expr) -> VisitResult {
  ValueList args{};
  if (!EvalList(expr->GetArgs(), &args))
    return false;

  if (!expr->IsCo()) {
    ReturnDefinition(PerformInstr::New(expr->GetCmdName(), expr->GetOpName(), expr->IsExtern(), std::move(args)));
    return true;
  }

  const uint32_t step = owner_->NextSuspendStep();
  const auto resume_target = owner_->NewTarget("co.resume." + std::to_string(step));
  owner_->Terminate(
      SuspendInstr::New(expr->GetCmdName(), expr->GetOpName(), expr->IsExtern(), std::move(args), resume_target, step));
  owner_->Enter(resume_target);
  ReturnDefinition(ResumeValueInstr::New(step));
  return true;
}

auto EffectVisitor::VisitResume(expr::ResumeExpr* expr) -> VisitResult {
  const auto val = Eval(expr->GetValue());
  if (!val)
    return false;

  if (owner_->in_tail_resumptive_arm_) {
    ReturnValue(val);
    return true;
  }

  ReturnDefinition(ResumeInstr::New(val));
  return true;
}

auto FlowGraphBuilder::BuildArm(Context* ctx, const expr::WithExpr::Arm& arm,
                                const std::vector<LocalVariable*>& captures) -> FlowGraph* {
  const auto name = "handler." + arm.op_name + "." + std::to_string(ctx->lambda_count++);
  FlowGraphBuilder builder(ctx, name, nullptr);
  builder.graph_->is_lambda_ = true;
  builder.in_tail_resumptive_arm_ = arm.is_tail_resumptive;
  builder.AddParameters(arm.params, captures);
  if (!builder.BuildBody(arm.body))
    return nullptr;

  const auto graph = builder.Finish();
  ctx->graph->Add(graph);
  return ctx->errors.empty() ? graph : nullptr;
}

auto CollectCapturesForArm(const expr::WithExpr::Arm& arm) -> std::vector<LocalVariable*> {
  FreeLocals free{};
  for (auto* param : arm.params)
    free.defs.insert(param);

  free.Walk(arm.body);
  std::vector<LocalVariable*> captures{};
  for (auto* local : free.order) {
    if (free.defs.contains(local) || FlowGraphBuilder::IsGlobal(local))
      continue;

    captures.push_back(local);
  }

  return captures;
}

auto EffectVisitor::VisitCancel(expr::CancelExpr*) -> VisitResult {
  owner_->Terminate(CancelInstr::New());
  return true;
}

auto EffectVisitor::VisitWith(expr::WithExpr* expr) -> VisitResult {
  if (!expr->IsInline()) {
    const auto handler_val = Eval(expr->GetHandler());
    if (!handler_val)
      return false;

    Emit(PushHandlerInstr::NewScoped(handler_val));
    Value* result = nullptr;
    if (!EvalArm(expr->GetBody(), &result))
      return false;
    Emit(PopHandlerInstr::New(false));

    if (WantsValue())
      ReturnValue(result);
    return true;
  }

  const auto& handlers = expr->GetHandlers();
  for (const auto& h : handlers) {
    std::vector<PushHandlerInstr::ArmEntry> arm_entries{};
    for (const auto& arm : h.arms) {
      const auto captures = CollectCapturesForArm(arm);
      ValueList cap_vals{};
      for (auto* local : captures) {
        const auto defn = owner_->Lookup(local);
        if (!defn)
          return Fail("handler arm captures unbound local `" + std::string(local->GetName()->GetData()) + "`");
        cap_vals.push_back(Value::New(defn));
      }

      const auto graph = FlowGraphBuilder::BuildArm(owner_->ctx_, arm, captures);
      if (!graph)
        return false;

      const auto closure = Bind(NewClosureInstr::New(graph, std::move(cap_vals)));
      arm_entries.push_back(PushHandlerInstr::ArmEntry{
          .op_name = arm.op_name,
          .is_co = arm.is_co,
          .is_tail_resumptive = arm.is_tail_resumptive,
          .closure = closure,
      });
    }

    Emit(PushHandlerInstr::NewInline(h.cmd_name, std::move(arm_entries)));
  }

  Value* result = nullptr;
  if (!EvalArm(expr->GetBody(), &result))
    return false;

  for (auto it = handlers.rbegin(); it != handlers.rend(); ++it)
    Emit(PopHandlerInstr::New(true, it->cmd_name));

  if (WantsValue())
    ReturnValue(result);
  return true;
}

auto EffectVisitor::CoerceToBool(Value* val) -> Value* {
  auto* def = val->GetDefinition();
  if (def->IsConstant() && def->AsConstant()->IsConstantBool() ||
      (def->HasCompileType() && def->GetCompileType()->IsBool()))
    return val;

  TypeId from = BuiltinTypes::kNoneType;
  if (const auto* c = def->AsConstant(); c && c->GetValue())
    from = c->GetValue()->GetType();

  auto* cast = CastInstr::New(from, kBoolType, val);
  cast->SetCompileType(CompileType::Bool());
  return Bind(cast);
}

void EffectVisitor::ReturnDefinition(Definition* defn) {
  if (WantsValue()) {
    ReturnValue(Bind(defn));
  } else if (!defn->IsConstant()) {
    Emit(defn);
  }
}

namespace {
auto IsComparison(const BinaryOp op) -> bool {
  switch (op) {
    case BinaryOp::kEq:
    case BinaryOp::kNeq:
    case BinaryOp::kGreaterThan:
    case BinaryOp::kGreaterThanEqual:
    case BinaryOp::kLessThan:
    case BinaryOp::kLessThanEqual:
      return true;
    default:
      return false;
  }
}
}  // namespace

auto EffectVisitor::VisitDefer(expr::DeferExpr* expr) -> VisitResult {
  const auto result = Eval(expr->GetBody());
  if (!result)
    return false;

  Emit(DeferInstr::New(result));
  if (WantsValue())
    ReturnNone();
  return true;
}

auto EffectVisitor::VisitChanNew(expr::ChanNewExpr* expr) -> VisitResult {
  const auto cap = Eval(expr->GetCapacity());
  if (!cap)
    return false;

  ReturnDefinition(NewChanInstr::New(expr->GetElement(), cap));
  return true;
}

auto EffectVisitor::VisitSelectArm(expr::SelectArmExpr* expr) -> VisitResult {
  return false;
}

auto EffectVisitor::VisitSelect(expr::SelectExpr* expr) -> VisitResult {
  const auto& arms = expr->GetArms();
  const bool has_default = expr->HasDefault();

  ValueList inputs{};
  std::vector<SelectInstr::CaseMeta> cases{};
  std::vector<size_t> arm_to_case_idx(arms.size(), SIZE_MAX);

  for (size_t i = 0; i < arms.size(); i++) {
    const auto* arm = arms[i];
    if (arm->IsDefault())
      continue;

    const auto ch = Eval(arm->GetChannel());
    if (!ch)
      return false;

    const uint32_t chan_idx = static_cast<uint32_t>(inputs.size());
    inputs.push_back(ch);

    uint32_t val_idx = UINT32_MAX;
    if (arm->IsSend()) {
      const auto val = Eval(arm->GetValue());
      if (!val)
        return false;
      val_idx = static_cast<uint32_t>(inputs.size());
      inputs.push_back(val);
    }

    arm_to_case_idx[i] = cases.size();
    cases.push_back(SelectInstr::CaseMeta{
        .is_send = arm->IsSend(),
        .chan_input_idx = chan_idx,
        .val_input_idx = val_idx,
    });
  }

  // `select_res` is a 2-tuple `(winning_case_index: Int, payload: Any)`
  Value* select_res = nullptr;
  if (has_default) {
    select_res = Bind(SelectInstr::New(std::move(inputs), std::move(cases), /*has_default=*/true));
  } else {
    const uint32_t step = owner_->NextSuspendStep();
    const auto resume_target = owner_->NewTarget("select.resume." + std::to_string(step));
    owner_->Terminate(
        SelectInstr::New(std::move(inputs), std::move(cases), /*has_default=*/false, resume_target, step));
    owner_->Enter(resume_target);
    select_res = Bind(ResumeValueInstr::New(step));
  }

  const auto zero = Bind(ConstantInstr::New(Int::New(0)));
  const auto one = Bind(ConstantInstr::New(Int::New(1)));
  const auto win_idx = Bind(LoadIndexInstr::New(select_res, zero));
  const auto raw_payload = Bind(LoadIndexInstr::New(select_res, one));

  struct Incoming {
    EntryInstr* block;
    Value* value;
  };
  std::vector<Incoming> incoming{};
  const auto join = owner_->NewJoin("select.join");

  size_t default_arm_idx = SIZE_MAX;
  for (size_t i = 0; i < arms.size(); i++) {
    if (arms[i]->IsDefault()) {
      default_arm_idx = i;
      continue;
    }

    const auto arm_bb = owner_->NewTarget("select.arm." + std::to_string(i));
    const auto next_bb = owner_->NewTarget("select.next." + std::to_string(i));
    const auto case_const = Bind(ConstantInstr::New(Int::New(static_cast<int64_t>(arm_to_case_idx[i]))));
    const auto matches = Bind(BinaryOpInstr::New(BinaryOp::kEq, win_idx, case_const));
    owner_->Terminate(BranchInstr::New(matches, arm_bb, next_bb, nullptr));

    owner_->Enter(arm_bb);
    if (LocalVariable* binding = arms[i]->GetBinding()) {
      // Narrow `raw_payload` (`Any`) to `T!` (for recv) or `None!` (for send) via `CastInstr` or `UnwrapSelect`
      owner_->Define(binding, raw_payload->GetDefinition());
    }

    Value* arm_val = nullptr;
    if (!EvalArm(arms[i]->GetBody(), &arm_val))
      return false;

    incoming.push_back({owner_->block_, arm_val});
    owner_->Terminate(GotoInstr::New(join));
    owner_->Enter(next_bb);
  }

  // Fallback / default block (reached when `win_idx == -1` if `has_default`, or unreachable if `!has_default`)
  if (default_arm_idx != SIZE_MAX) {
    Value* def_val = nullptr;
    if (!EvalArm(arms[default_arm_idx]->GetBody(), &def_val))
      return false;
    incoming.push_back({owner_->block_, def_val});
    owner_->Terminate(GotoInstr::New(join));
  } else {
    // All cases covered; jump to join with `None` on unreachable fallthrough
    incoming.push_back({owner_->block_, WantsValue() ? NoneValue() : nullptr});
    owner_->Terminate(GotoInstr::New(join));
  }

  owner_->Enter(join);
  if (WantsValue()) {
    const auto phi = join->NewPhi();
    for (const auto& in : incoming)
      phi->AddIncoming(in.block, in.value);
    ReturnValue(Bind(phi));
  }

  return true;
}

auto EffectVisitor::VisitSend(expr::SendExpr* expr) -> VisitResult {
  const auto ch = Eval(expr->GetChannel());
  if (!ch)
    return false;

  const auto val = Eval(expr->GetValue());
  if (!val)
    return false;

  if (!expr->IsBlocking()) {
    ReturnDefinition(TrySendInstr::New(ch, val));
    return true;
  }

  const uint32_t step = owner_->NextSuspendStep();
  const auto resume_target = owner_->NewTarget("chan.send.resume." + std::to_string(step));
  owner_->Terminate(SuspendChanInstr::New(/*is_send=*/true, ch, val, resume_target, step));
  owner_->Enter(resume_target);
  ReturnDefinition(ResumeValueInstr::New(step));
  return true;
}

auto EffectVisitor::VisitRecv(expr::RecvExpr* expr) -> VisitResult {
  const auto ch = Eval(expr->GetChannel());
  if (!ch)
    return false;

  if (!expr->IsBlocking()) {
    ReturnDefinition(TryRecvInstr::New(ch));
    return true;
  }

  const uint32_t step = owner_->NextSuspendStep();
  const auto resume_target = owner_->NewTarget("chan.recv.resume." + std::to_string(step));
  owner_->Terminate(SuspendChanInstr::New(/*is_send=*/false, ch, nullptr, resume_target, step));
  owner_->Enter(resume_target);
  ReturnDefinition(ResumeValueInstr::New(step));
  return true;
}

auto EffectVisitor::VisitClose(expr::CloseExpr* expr) -> VisitResult {
  const auto ch = Eval(expr->GetTarget());
  if (!ch)
    return false;

  ReturnDefinition(CloseInstr::New(ch));
  return true;
}

auto EffectVisitor::VisitAssert(expr::AssertExpr* expr) -> VisitResult {
  Value* cond = nullptr;
  Value* left = nullptr;
  Value* right = nullptr;
  auto op = BinaryOp::kEq;
  if (const auto binary = expr->GetCond() != nullptr ? expr->GetCond()->AsBinary() : nullptr;
      binary != nullptr && IsComparison(binary->GetOp())) {
    // Each side is evaluated once, here, and the comparison is made of them: a failure can say what they were
    // without the assertion having evaluated either of them twice.
    left = Eval(binary->GetLeft());
    if (!left)
      return false;
    right = Eval(binary->GetRight());
    if (!right)
      return false;
    op = binary->GetOp();
    cond = Bind(BinaryOpInstr::New(op, left, right));
  } else {
    cond = Eval(expr->GetCond());
  }
  if (!cond)
    return false;
  const auto msg = Eval(expr->GetMessage());
  if (!msg)
    return false;

  const auto a = AssertInstr::New(CoerceToBool(cond), msg);
  if (left != nullptr)
    a->SetOperands(op, left, right);
  a->SetFile(expr->GetFile());
  a->SetLine(expr->GetLine());
  a->SetColumn(expr->GetColumn());
  a->SetLength(expr->GetLength());
  a->SetFailFast(expr->ShouldFailFast());

  Emit(a);
  if (WantsValue())
    ReturnValue(NoneValue());
  return true;
}

auto EffectVisitor::Eval(expr::Expr* expr) -> Value* {
  if (!expr) {
    Fail("missing expression");
    return nullptr;
  }

  ValueVisitor for_expr(owner_);
  if (!expr->Accept(&for_expr))
    return nullptr;

  if (!for_expr.HasValue()) {
    Fail(std::string("expression produced no value: ") + std::string(expr->GetName()));
    return nullptr;
  }

  return for_expr.GetValue();
}

auto EffectVisitor::EvalForEffect(expr::Expr* expr) -> bool {
  if (!expr)
    return true;

  EffectVisitor for_expr(owner_);
  return expr->Accept(&for_expr);
}

auto EffectVisitor::EvalArm(expr::Expr* expr, Value** value) -> bool {
  *value = nullptr;
  if (!WantsValue())
    return EvalForEffect(expr);

  if (!expr) {
    *value = NoneValue();
    return true;
  }

  *value = Eval(expr);
  return *value != nullptr;
}

auto EffectVisitor::EvalList(const expr::ExprList& exprs, ValueList* values) -> bool {
  for (const auto expr : exprs) {
    const auto value = Eval(expr);
    if (!value)
      return false;

    values->push_back(value);
  }

  return true;
}

auto EffectVisitor::VisitLiteral(expr::LiteralExpr* expr) -> VisitResult {
  ReturnDefinition(ConstantInstr::New(expr->GetValue()));
  return true;
}

auto EffectVisitor::VisitUnary(expr::UnaryExpr* expr) -> VisitResult {
  const auto value = Eval(expr->GetValue());
  if (!value)
    return false;

  const auto op = expr->GetOp();
  switch (op) {
    case UnaryOp::kBang:
      ReturnDefinition(UnaryOpInstr::New(op, CoerceToBool(value)));
      break;
    default:
      ReturnDefinition(UnaryOpInstr::New(op, value));
      break;
  }

  return true;
}

auto EffectVisitor::VisitSliceTuple(expr::SliceTupleExpr* expr) -> VisitResult {
  const auto value = Eval(expr->GetValue());
  if (!value)
    return false;

  ReturnDefinition(SliceTupleInstr::New(value, expr->GetPrefix(), expr->GetSuffix()));
  return true;
}

auto EffectVisitor::VisitPropagateError(expr::PropagateErrorExpr* expr) -> VisitResult {
  const auto val = Eval(expr->GetValue());
  if (!val)
    return false;

  const auto is_err = Bind(TestVariantInstr::New(val, "Error"));
  const auto err_block = owner_->NewTarget("propagate.err");
  const auto ok_block = owner_->NewTarget("propagate.ok");
  owner_->Terminate(BranchInstr::New(is_err, err_block, ok_block, nullptr));

  // Error branch: extract `Error` and early-return it from the enclosing function
  owner_->Enter(err_block);
  const auto err_val = Bind(LoadVariantPayloadInstr::New(val, "Error"));
  owner_->Terminate(ReturnInstr::New(err_val));

  // Ok branch: continue with `val` (narrowed to `WithoutError()` in TypeAnalysis)
  owner_->Enter(ok_block);
  if (WantsValue())
    ReturnDefinition(UnwrapErrorInstr::New(val));

  return true;
}

auto EffectVisitor::VisitCoalesceError(expr::CoalesceErrorExpr* expr) -> VisitResult {
  const auto val = Eval(expr->GetLeft());
  if (!val) {
    std::println("no value");
    return false;
  }

  const auto is_err = Bind(TestVariantInstr::New(val, "Error"));
  const auto err_block = owner_->NewTarget("err_coalesce.err");
  const auto ok_block = owner_->NewTarget("err_coalesce.ok");
  const auto join = owner_->NewJoin("err_coalesce.join");
  owner_->Terminate(BranchInstr::New(is_err, err_block, ok_block, join));

  owner_->Enter(err_block);
  Value* err_result = nullptr;
  if (expr->ShouldPass()) {
    const auto err_val = Bind(LoadVariantPayloadInstr::New(val, "Error"));
    const auto handler_fn = Eval(expr->GetRight());
    if (!handler_fn) {
      std::println("no handler fn");
      return false;
    }

    const auto call = Bind(CallInstr::New(handler_fn, ValueList{err_val}));
    err_result = WantsValue() ? call : nullptr;
  } else {
    if (!EvalArm(expr->GetRight(), &err_result)) {
      std::println("failed to build arm");
      return false;
    }
  }

  const auto err_end = owner_->block_;
  owner_->Terminate(GotoInstr::New(join));

  // Ok branch: unwrap non-Error value
  owner_->Enter(ok_block);
  Value* ok_result = nullptr;
  if (WantsValue())
    ok_result = Bind(UnwrapErrorInstr::New(val));

  const auto ok_end = owner_->block_;
  owner_->Terminate(GotoInstr::New(join));

  owner_->Enter(join);
  if (WantsValue()) {
    const auto phi = join->NewPhi();
    phi->AddIncoming(err_end, err_result);
    phi->AddIncoming(ok_end, ok_result);
    ReturnValue(Bind(phi));
  }

  return true;
}

auto EffectVisitor::LowerShortCircuit(expr::BinaryExpr* expr) -> VisitResult {
  const auto left = Eval(expr->GetLeft());
  if (!left)
    return false;

  const auto then_block = owner_->NewTarget("sc.then");
  const auto else_block = owner_->NewTarget("sc.else");
  const auto join = owner_->NewJoin("sc.join");
  owner_->Terminate(BranchInstr::New(CoerceToBool(left), then_block, else_block, join));

  const auto is_and = expr->IsBinaryAnd();
  Value* then_value = nullptr;
  Value* else_value = nullptr;

  owner_->Enter(then_block);
  if (is_and) {
    if (!(then_value = Eval(expr->GetRight())))
      return false;
  } else {
    then_value = left;
  }

  const auto then_end = owner_->block_;
  owner_->Terminate(GotoInstr::New(join));

  owner_->Enter(else_block);
  if (is_and) {
    else_value = left;
  } else {
    if (!(else_value = Eval(expr->GetRight())))
      return false;
  }

  const auto else_end = owner_->block_;
  owner_->Terminate(GotoInstr::New(join));

  owner_->Enter(join);
  const auto phi = join->NewPhi();
  phi->AddIncoming(then_end, then_value);
  phi->AddIncoming(else_end, else_value);
  ReturnValue(Bind(phi));
  return true;
}

auto EffectVisitor::VisitBinary(expr::BinaryExpr* expr) -> VisitResult {
  if (expr->IsBinaryAnd() || expr->IsBinaryOr())
    return LowerShortCircuit(expr);

  if (expr->IsPipe())
    return Fail("a pipe should have been lowered to a call by the frontend");

  const auto left = Eval(expr->GetLeft());
  if (!left)
    return false;

  const auto right = Eval(expr->GetRight());
  if (!right)
    return false;

  const auto op = expr->GetOp();
  switch (expr->GetOp()) {
    case BinaryOp::kBinaryAnd:
      ReturnDefinition(BinaryOpInstr::New(op, CoerceToBool(left), CoerceToBool(right)));
      break;
    case BinaryOp::kBinaryOr:
      ReturnDefinition(BinaryOpInstr::New(op, CoerceToBool(left), CoerceToBool(right)));
      break;
    default:
      ReturnDefinition(BinaryOpInstr::New(op, left, right));
      break;
  }

  return true;
}

auto EffectVisitor::VisitMathCall(expr::MathCallExpr* expr) -> VisitResult {
  ValueList args{};
  if (!EvalList(expr->GetArgs(), &args))
    return false;

  ReturnDefinition(MathCallInstr::New(expr->GetOp(), std::move(args)));
  return true;
}

auto EffectVisitor::VisitSeq(expr::SeqExpr* expr) -> VisitResult {
  const auto& children = expr->GetChildren();
  if (children.empty()) {
    if (WantsValue())
      ReturnValue(NoneValue());

    return true;
  }

  for (auto idx = 0; idx < children.size() - 1; idx++) {
    if (!EvalForEffect(children[idx]))
      return false;
  }

  const auto last = children.back();
  if (!WantsValue())
    return EvalForEffect(last);

  const auto value = Eval(last);
  if (!value)
    return false;

  ReturnValue(value);
  return true;
}

auto EffectVisitor::VisitIf(expr::IfExpr* expr) -> VisitResult {
  const auto condition = Eval(expr->GetCondition());
  if (!condition)
    return false;

  const auto has_else = expr->HasElse();
  const auto then_block = owner_->NewTarget("if.then");
  const auto else_block = (has_else || WantsValue()) ? owner_->NewTarget("if.else") : nullptr;
  const auto join = owner_->NewJoin("if.join");
  owner_->Terminate(BranchInstr::New(CoerceToBool(condition), then_block, else_block, join));

  owner_->Enter(then_block);
  Value* then_value = nullptr;
  if (!EvalArm(expr->GetThen(), &then_value))
    return false;

  const auto then_end = owner_->block_;
  owner_->Terminate(GotoInstr::New(join));

  Value* else_value = nullptr;
  EntryInstr* else_end = nullptr;
  if (else_block) {
    owner_->Enter(else_block);
    if (!EvalArm(expr->GetElse(), &else_value))
      return false;

    else_end = owner_->block_;
    owner_->Terminate(GotoInstr::New(join));
  }

  owner_->Enter(join);
  if (WantsValue()) {
    const auto phi = join->NewPhi();
    phi->AddIncoming(then_end, then_value);
    phi->AddIncoming(else_end, else_value);
    ReturnValue(Bind(phi));
  }

  return true;
}

auto EffectVisitor::VisitNewColor(expr::NewColorExpr* expr) -> VisitResult {
  const auto c0 = Eval(expr->GetC0());
  if (!c0)
    return false;

  const auto c1 = Eval(expr->GetC1());
  if (!c1)
    return false;

  const auto c2 = Eval(expr->GetC2());
  if (!c2)
    return false;

  const auto a = Eval(expr->GetAlpha());
  if (!a)
    return false;

  ReturnDefinition(NewColorInstr::New(expr->GetModel(), c0, c1, c2, a));
  return true;
}

auto EffectVisitor::VisitCastColor(expr::CastColorExpr* expr) -> VisitResult {
  const auto val = Eval(expr->GetValue());
  if (!val)
    return false;

  ReturnDefinition(CastColorInstr::New(expr->GetTarget(), val));
  return true;
}

auto EffectVisitor::VisitCase(expr::CaseExpr*) -> VisitResult {
  return Fail("a case can only appear in a match");
}

auto EffectVisitor::LowerPattern(expr::PatternExpr* pattern, Value* subject, TargetEntryInstr* fail, bool* irrefutable)
    -> bool {
  *irrefutable = false;
  if (pattern->IsWildcardPattern()) {
    *irrefutable = true;
    return true;
  }

  if (const auto binding = pattern->AsBindingPattern()) {
    owner_->Define(binding->GetLocal(), subject->GetDefinition());
    *irrefutable = true;
    return true;
  }

  if (const auto literal = pattern->AsLiteralPattern()) {
    const auto value = Bind(ConstantInstr::New(literal->GetLiteral()->GetValue()));
    const auto matches = Bind(BinaryOpInstr::New(BinaryOp::kEq, subject, value));
    const auto next = owner_->NewTarget("pattern.next");
    owner_->Terminate(BranchInstr::New(matches, next, fail, nullptr));
    owner_->Enter(next);
    return true;
  }

  if (const auto variant = pattern->AsVariantPattern()) {
    const auto matches = Bind(TestVariantInstr::New(subject, variant->GetVariantName()));
    const auto next = owner_->NewTarget("pattern.next");
    owner_->Terminate(BranchInstr::New(matches, next, fail, nullptr));
    owner_->Enter(next);
    if (variant->HasPayload()) {
      const auto payload = Bind(LoadVariantPayloadInstr::New(subject, variant->GetVariantName()));
      bool payload_irrefutable = false;
      return LowerPattern(variant->GetPayload(), payload, fail, &payload_irrefutable);
    }

    return true;
  }

  if (const auto range = pattern->AsRangePattern()) {
    // `lo..hi` matches when `lo <= subject` and `subject < hi` (`<=` for `..=`); a missing end isn't tested
    const auto test = [&](const BinaryOp op, expr::LiteralExpr* end) {
      const auto bound = Bind(ConstantInstr::New(end->GetValue()));
      const auto holds = Bind(BinaryOpInstr::New(op, subject, bound));
      const auto next = owner_->NewTarget("range.next");
      owner_->Terminate(BranchInstr::New(holds, next, fail, nullptr));
      owner_->Enter(next);
    };
    if (range->HasBegin())
      test(BinaryOp::kGreaterThanEqual, range->GetBegin());
    if (range->HasEnd())
      test(range->IsInclusive() ? BinaryOp::kLessThanEqual : BinaryOp::kLessThan, range->GetEnd());
    return true;
  }

  if (const auto record = pattern->AsRecordPattern()) {
    // every field is read from the subject and matched in turn; it is irrefutable when all of them are
    auto all_irrefutable = true;
    for (const auto& field : record->GetFields()) {
      const auto value = Bind(LoadPropertyInstr::New(subject, field.property));
      auto field_irrefutable = false;
      if (!LowerPattern(field.pattern, value, fail, &field_irrefutable))
        return false;
      all_irrefutable = all_irrefutable && field_irrefutable;
    }
    *irrefutable = all_irrefutable;
    return true;
  }

  if (const auto tuple = pattern->AsTuplePattern()) {
    auto all_irrefutable = true;
    const auto& elements = tuple->GetElements();
    const int64_t rest_index = tuple->GetRestIndex();

    if (rest_index < 0) {
      for (size_t idx = 0; idx < elements.size(); idx++) {
        const auto at = Bind(ConstantInstr::New(Int::New(static_cast<int64_t>(idx))));
        const auto value = Bind(LoadIndexInstr::New(subject, at));
        auto elem_irrefutable = false;
        if (!LowerPattern(elements[idx], value, fail, &elem_irrefutable))
          return false;

        all_irrefutable = all_irrefutable && elem_irrefutable;
      }
      *irrefutable = all_irrefutable;
      return true;
    }

    const size_t prefix = static_cast<size_t>(rest_index);
    const size_t suffix = elements.size() - prefix;

    // 1. Prefix elements [0 .. prefix - 1]
    for (size_t idx = 0; idx < prefix; idx++) {
      const auto at = Bind(ConstantInstr::New(Int::New(static_cast<int64_t>(idx))));
      const auto value = Bind(LoadIndexInstr::New(subject, at));
      auto elem_irrefutable = false;
      if (!LowerPattern(elements[idx], value, fail, &elem_irrefutable))
        return false;

      all_irrefutable = all_irrefutable && elem_irrefutable;
    }

    // 2. Named `...rest` slice
    if (LocalVariable* rest_local = tuple->GetRestLocal()) {
      auto* slice = SliceTupleInstr::New(subject, prefix, suffix);
      owner_->Define(rest_local, slice);
      Bind(slice);
    }

    // 3. Suffix elements via negative index `-(suffix - j)`
    for (size_t j = 0; j < suffix; j++) {
      const int64_t neg_idx = -static_cast<int64_t>(suffix - j);
      const auto at = Bind(ConstantInstr::New(Int::New(neg_idx)));
      const auto value = Bind(LoadIndexInstr::New(subject, at));
      auto elem_irrefutable = false;
      if (!LowerPattern(elements[prefix + j], value, fail, &elem_irrefutable))
        return false;

      all_irrefutable = all_irrefutable && elem_irrefutable;
    }

    *irrefutable = all_irrefutable;
    return true;
  }

  Fail("unsupported pattern");
  return false;
}

auto EffectVisitor::VisitTuplePattern(expr::TuplePatternExpr* expr) -> VisitResult {
  return Fail("a pattern can only appear in a match");
}

auto EffectVisitor::VisitTuple(expr::TupleExpr* expr) -> VisitResult {
  ValueList values{};
  std::vector<bool> spreads{};
  for (const auto child : expr->GetChildren()) {
    if (const auto spread = child->AsSpread()) {
      const auto val = Eval(spread->GetValue());
      if (!val)
        return false;

      values.push_back(val);
      spreads.push_back(true);
    } else {
      const auto val = Eval(child);
      if (!val)
        return false;

      values.push_back(val);
      spreads.push_back(false);
    }
  }

  ReturnDefinition(NewTupleInstr::New(std::move(values), std::move(spreads)));
  return true;
}

auto EffectVisitor::VisitMatch(expr::MatchExpr* expr) -> VisitResult {
  const auto subject = Eval(expr->GetSubject());
  if (!subject)
    return false;

  struct Incoming {
    EntryInstr* block;
    Value* value;
  };
  std::vector<Incoming> incoming{};
  const auto join = owner_->NewJoin("match.join");

  bool exhausted = false;
  for (const auto c : expr->GetCases()) {
    const auto fail = owner_->NewTarget("match.next");
    bool irrefutable = false;
    if (!LowerPattern(c->GetPattern(), subject, fail, &irrefutable))
      return false;

    // `pattern if guard =>`: when the guard doesn't hold the next arm is tried, even if the pattern can't fail
    if (c->HasGuard()) {
      const auto condition = Eval(c->GetGuard());
      if (!condition)
        return false;

      const auto keep = owner_->NewTarget("guard.keep");
      owner_->Terminate(BranchInstr::New(CoerceToBool(condition), keep, fail, nullptr));
      owner_->Enter(keep);
      irrefutable = false;
    }

    Value* value = nullptr;
    if (!EvalArm(c->GetBody(), &value))
      return false;

    incoming.push_back({owner_->block_, value});
    owner_->Terminate(GotoInstr::New(join));

    if (irrefutable) {
      exhausted = true;
      break;
    }

    owner_->Enter(fail);
  }

  if (!exhausted) {
    Value* value = nullptr;
    if (expr->HasWildcard()) {
      if (!EvalArm(expr->GetWildcard(), &value))
        return false;
    } else if (WantsValue()) {
      value = NoneValue();
    }

    incoming.push_back({owner_->block_, value});
    owner_->Terminate(GotoInstr::New(join));
  }

  owner_->Enter(join);
  if (WantsValue()) {
    const auto phi = join->NewPhi();
    for (const auto& in : incoming)
      phi->AddIncoming(in.block, in.value);

    ReturnValue(Bind(phi));
  }

  return true;
}

auto EffectVisitor::VisitNode(expr::NodeExpr* expr) -> VisitResult {
  if (expr->GetKind() == expr::NodeExpr::kText) {
    std::cout << "compiling text node" << std::endl;
  }

  const auto node = Bind(NewNodeInstr::New(static_cast<NewNodeInstr::Kind>(expr->GetKind())));
  for (const auto property : expr->GetProperties()) {
    const auto value = Eval(property->GetValue());
    if (!value)
      return false;

    Emit(StorePropertyInstr::New(node, property->GetProperty(), value));
  }

  int64_t index = 0;
  for (const auto child : expr->GetChildren()) {
    if (child->IsStoreLocal()) {
      if (!EvalForEffect(child))
        return false;

      continue;
    }

    const auto value = Eval(child);
    if (!value)
      return false;

    const auto at = Bind(ConstantInstr::New(Int::New(index++)));
    Emit(StoreIndexInstr::New(node, at, value));
  }

  if (WantsValue())
    ReturnValue(node);

  return true;
}

auto EffectVisitor::VisitBenchmarkKeep(expr::BenchmarkKeepExpr* expr) -> VisitResult {
  const auto value = Eval(expr->GetValue());
  if (!value)
    return false;

  Emit(BenchmarkKeepInstr::New(value));
  if (WantsValue())
    ReturnNone();
  return true;
}

auto EffectVisitor::VisitBenchmarkTimer(expr::BenchmarkTimerExpr* expr) -> VisitResult {
  const auto state = Eval(expr->GetState());
  if (!state)
    return false;

  Emit(BenchmarkTimerInstr::New(state, expr->IsPause()));
  if (WantsValue())
    ReturnNone();
  return true;
}

auto EffectVisitor::VisitCast(expr::CastExpr* expr) -> VisitResult {
  const auto value = Eval(expr->GetValue());
  if (!value)
    return false;

  TypeId target = BuiltinTypes::kInvalidType;
  const auto& name = expr->GetTarget();
  if (LookupBuiltinCastTarget(name, &target)) {
    ReturnCast(BuiltinTypes::kAnyType, target, value);
    return true;
  }

  auto* cast = CastInstr::New(BuiltinTypes::kAnyType, BuiltinTypes::kAnyType, value);
  cast->SetTargetName(name);
  ReturnDefinition(cast);
  return true;
}

auto EffectVisitor::VisitBenchmarkLoop(expr::BenchmarkLoopExpr* expr) -> VisitResult {
  const auto state = Eval(expr->GetState());
  if (!state)
    return false;

  const auto iter_prop = Property::FindOrCreate(String::New("iterations"), Type::NoneType());
  const auto count = Bind(LoadPropertyInstr::New(state, iter_prop));
  const auto zero = Bind(ConstantInstr::New(Int::New(0)));

  Emit(BenchmarkStartInstr::New(state));

  const auto preheader = owner_->block_;
  const auto header = owner_->NewJoin("bench.header");
  const auto body = owner_->NewTarget("bench.body");
  const auto exit = owner_->NewTarget("bench.exit");
  owner_->Terminate(GotoInstr::New(header));

  owner_->Enter(header);
  const auto index = header->NewPhi();
  index->AddIncoming(preheader, zero);
  const auto idx_val = Bind(index);
  const auto in_range = Bind(BinaryOpInstr::New(BinaryOp::kLessThan, idx_val, count));
  owner_->Terminate(BranchInstr::New(in_range, body, exit, nullptr));

  owner_->Enter(body);
  if (expr->HasLocal())
    owner_->Define(expr->GetLocal(), index);

  if (!EvalForEffect(expr->GetBody()))
    return false;

  const auto one = Bind(ConstantInstr::New(Int::New(1)));
  const auto next = Bind(BinaryOpInstr::New(BinaryOp::kAdd, Value::New(index), one));
  index->AddIncoming(owner_->block_, next);
  owner_->Terminate(GotoInstr::New(header));

  owner_->Enter(exit);
  Emit(BenchmarkStopInstr::New(state));

  if (WantsValue())
    ReturnNone();
  return true;
}

auto EffectVisitor::VisitPipeline(expr::PipelineExpr* expr) -> VisitResult {
  const auto& children = expr->GetChildren();
  if (children.empty())
    return Fail("empty pipeline");

  auto value = Eval(children.front());
  if (!value)
    return false;

  for (auto idx = 1; idx < children.size(); idx++) {
    ValueList args{value};
    Value* target = nullptr;
    if (const auto call = children[idx]->AsCall()) {
      if (!(target = Eval(call->GetTarget())))
        return false;

      if (!EvalList(call->GetArgs(), &args))
        return false;
    } else if (!(target = Eval(children[idx]))) {
      return false;
    }

    value = Bind(CallInstr::New(target, args));
  }

  ReturnValue(value);
  return true;
}

auto EffectVisitor::VisitList(expr::ListExpr* expr) -> VisitResult {
  ValueList values{};
  if (!EvalList(expr->GetChildren(), &values))
    return false;

  ReturnDefinition(NewListInstr::New(values));
  return true;
}

auto EffectVisitor::BeginLoop(Value* iterable, Loop* loop) -> bool {
  loop->iterable = iterable;
  loop->length = Bind(LoadLengthInstr::New(iterable));
  const auto zero = Bind(ConstantInstr::New(Int::New(0)));
  loop->preheader = owner_->block_;
  loop->header = owner_->NewJoin("loop.header");
  loop->exit = owner_->NewTarget("loop.exit");
  const auto body = owner_->NewTarget("loop.body");
  owner_->Terminate(GotoInstr::New(loop->header));

  owner_->Enter(loop->header);
  loop->index = loop->header->NewPhi();
  loop->index->AddIncoming(loop->preheader, zero);
  const auto index = Bind(loop->index);
  const auto in_range = Bind(BinaryOpInstr::New(BinaryOp::kLessThan, index, loop->length));
  owner_->Terminate(BranchInstr::New(in_range, body, loop->exit, nullptr));

  owner_->Enter(body);
  loop->item = Bind(LoadIndexInstr::New(iterable, Value::New(loop->index)));
  return true;
}

void EffectVisitor::EndLoop(Loop* loop) {
  const auto one = Bind(ConstantInstr::New(Int::New(1)));
  const auto next = Bind(BinaryOpInstr::New(BinaryOp::kAdd, Value::New(loop->index), one));
  loop->index->AddIncoming(owner_->block_, next);
  owner_->Terminate(GotoInstr::New(loop->header));
  owner_->Enter(loop->exit);
}

auto EffectVisitor::VisitListComprehension(expr::ListComprehensionExpr* expr) -> VisitResult {
  const auto iterable = Eval(expr->GetIterable());
  if (!iterable)
    return false;

  const auto initial_list = Bind(NewListInstr::New({}));

  Loop loop{};
  if (!BeginLoop(iterable, &loop))
    return false;

  const auto list_phi = loop.header->NewPhi();
  list_phi->AddIncoming(loop.preheader, initial_list);
  {
    Instruction* first = loop.index;
    Instruction::Link(loop.header, list_phi);
    Instruction::Link(list_phi, first);
  }

  if (expr->GetLocal() != nullptr)
    owner_->Define(expr->GetLocal(), loop.item->GetDefinition());
  if (expr->GetIndex() != nullptr)
    owner_->Define(expr->GetIndex(), loop.index);

  Value* next_list = nullptr;
  if (expr->HasClause()) {
    const auto condition = Eval(expr->GetClause());
    if (!condition)
      return false;

    const auto keep = owner_->NewTarget("guard.keep");
    const auto skip = owner_->NewTarget("guard.skip");
    const auto latch = owner_->NewJoin("guard.latch");
    owner_->Terminate(BranchInstr::New(CoerceToBool(condition), keep, skip, latch));

    owner_->Enter(keep);
    const auto value = Eval(expr->GetBody());
    if (!value)
      return false;
    const auto appended = Bind(SeqAppendInstr::New(Value::New(list_phi), value));
    const auto keep_end = owner_->block_;
    owner_->Terminate(GotoInstr::New(latch));

    owner_->Enter(skip);
    const auto skip_end = owner_->block_;
    owner_->Terminate(GotoInstr::New(latch));

    owner_->Enter(latch);
    const auto phi = latch->NewPhi();
    phi->AddIncoming(keep_end, appended);
    phi->AddIncoming(skip_end, Value::New(list_phi));
    next_list = Bind(phi);
  } else {
    const auto value = Eval(expr->GetBody());
    if (!value)
      return false;
    next_list = Bind(SeqAppendInstr::New(Value::New(list_phi), value));
  }

  list_phi->AddIncoming(owner_->block_, next_list);
  EndLoop(&loop);
  if (WantsValue())
    ReturnValue(Value::New(list_phi));

  return true;
}

auto EffectVisitor::VisitFold(expr::FoldExpr* expr) -> VisitResult {
  const auto iterable = Eval(expr->GetIterable());
  if (!iterable)
    return false;

  const auto initial = Eval(expr->GetInitial());
  if (!initial)
    return false;

  Loop loop{};
  if (!BeginLoop(iterable, &loop))
    return false;

  const auto accumulator = loop.header->NewPhi();
  accumulator->AddIncoming(loop.preheader, initial);
  {
    Instruction* first = loop.index;
    Instruction::Link(loop.header, accumulator);
    Instruction::Link(accumulator, first);
  }
  if (expr->GetBinding() != nullptr)
    owner_->Define(expr->GetBinding(), loop.item->GetDefinition());
  if (expr->GetIndex() != nullptr)
    owner_->Define(expr->GetIndex(), loop.index);
  owner_->Define(expr->GetAccumulator(), accumulator);

  Value* next = nullptr;
  if (expr->HasClause()) {
    const auto condition = Eval(expr->GetClause());
    if (!condition)
      return false;

    const auto keep = owner_->NewTarget("guard.keep");
    const auto skip = owner_->NewTarget("guard.skip");
    const auto latch = owner_->NewJoin("guard.latch");
    owner_->Terminate(BranchInstr::New(condition, keep, skip, latch));

    owner_->Enter(keep);
    const auto value = Eval(expr->GetBody());
    if (!value)
      return false;

    const auto keep_end = owner_->block_;
    owner_->Terminate(GotoInstr::New(latch));

    owner_->Enter(skip);
    const auto skip_end = owner_->block_;
    owner_->Terminate(GotoInstr::New(latch));

    owner_->Enter(latch);
    const auto phi = latch->NewPhi();
    phi->AddIncoming(keep_end, value);
    phi->AddIncoming(skip_end, Value::New(accumulator));
    next = Bind(phi);
  } else {
    next = Eval(expr->GetBody());
    if (!next)
      return false;
  }

  accumulator->AddIncoming(owner_->block_, next);
  EndLoop(&loop);
  if (WantsValue())
    ReturnValue(Value::New(accumulator));

  return true;
}

auto EffectVisitor::VisitRecord(expr::RecordExpr* expr) -> VisitResult {
  // What goes in the record is worked out first: its room has to be known when it is made.
  std::vector<std::pair<expr::Expr*, Value*>> entries{};
  ValueList spreads{};
  uint64_t properties = 0;
  for (const auto entry : expr->GetEntries()) {
    if (const auto spread = entry->AsSpread()) {
      const auto value = Eval(spread->GetValue());
      if (!value)
        return false;

      entries.emplace_back(entry, value);
      spreads.push_back(Value::New(value->GetDefinition()));
    } else if (const auto property = entry->AsStoreProperty()) {
      const auto value = Eval(property->GetValue());
      if (!value)
        return false;

      entries.emplace_back(entry, value);
      properties++;
    } else {
      return Fail("unexpected record entry");
    }
  }

  const auto record = Bind(NewRecordInstr::New(properties, std::move(spreads)));
  for (const auto& [entry, value] : entries) {
    if (entry->AsSpread())
      Emit(SpreadInstr::New(record, value));
    else
      Emit(StorePropertyInstr::New(record, entry->AsStoreProperty()->GetProperty(), value));
  }

  if (WantsValue())
    ReturnValue(record);

  return true;
}

auto EffectVisitor::VisitSpread(expr::SpreadExpr*) -> VisitResult {
  return Fail("a spread can only appear in a record");
}

auto EffectVisitor::VisitStoreProperty(expr::StorePropertyExpr*) -> VisitResult {
  return Fail("a property can only be set in a record or node");
}

auto EffectVisitor::VisitLoadLocal(expr::LoadLocalExpr* expr) -> VisitResult {
  const auto local = expr->GetLocal();
  if (FlowGraphBuilder::IsGlobal(local)) {
    if (const auto function = owner_->FindFunction(local)) {
      ReturnDefinition(LoadFunctionInstr::New(function));
    } else {
      ReturnDefinition(LoadLocalInstr::New(local));
    }

    return true;
  }

  const auto defn = owner_->Lookup(local);
  if (!defn)
    return Fail("use of unbound local `" + std::string(local->GetName()->GetData()) + "`");

  ReturnValue(Value::New(defn));
  return true;
}

auto EffectVisitor::VisitStoreLocal(expr::StoreLocalExpr* expr) -> VisitResult {
  const auto value = Eval(expr->GetValue());
  if (!value)
    return false;

  const auto local = expr->GetLocal();
  if (FlowGraphBuilder::IsGlobal(local)) {
    Emit(StoreLocalInstr::New(local, value));
  } else {
    owner_->Define(local, value->GetDefinition());
  }

  if (WantsValue())
    ReturnValue(NoneValue());

  return true;
}

auto EffectVisitor::VisitIndex(expr::IndexExpr* expr) -> VisitResult {
  const auto object = Eval(expr->GetObject());
  if (!object)
    return false;

  const auto index = Eval(expr->GetIndex());
  if (!index)
    return false;

  ReturnDefinition(LoadIndexInstr::New(object, index));
  return true;
}

auto EffectVisitor::VisitGetProperty(expr::GetPropertyExpr* expr) -> VisitResult {
  const auto instance = Eval(expr->GetInstance());
  if (!instance)
    return false;

  if (expr->IsSafeAccess()) {
    ReturnDefinition(LoadPropertySafelyInstr::New(instance, expr->GetProperty()));
  } else {
    ReturnDefinition(LoadPropertyInstr::New(instance, expr->GetProperty()));
  }

  return true;
}

auto EffectVisitor::VisitWildcardPattern(expr::WildcardPatternExpr*) -> VisitResult {
  return Fail("a pattern can only appear in a match");
}

auto EffectVisitor::VisitLiteralPattern(expr::LiteralPatternExpr*) -> VisitResult {
  return Fail("a pattern can only appear in a match");
}

auto EffectVisitor::VisitBindingPattern(expr::BindingPatternExpr*) -> VisitResult {
  return Fail("a pattern can only appear in a match");
}

auto EffectVisitor::VisitVariantPattern(expr::VariantPatternExpr*) -> VisitResult {
  return Fail("a pattern can only appear in a match");
}

auto EffectVisitor::VisitRangePattern(expr::RangePatternExpr*) -> VisitResult {
  return Fail("a pattern can only appear in a match");
}

auto EffectVisitor::VisitRecordPattern(expr::RecordPatternExpr*) -> VisitResult {
  return Fail("a pattern can only appear in a match");
}

auto EffectVisitor::VisitLambda(expr::LambdaExpr* expr) -> VisitResult {
  const auto captures = CollectCaptures(expr);
  ValueList values{};
  for (const auto local : captures) {
    const auto defn = owner_->Lookup(local);
    if (!defn)
      return Fail("lambda captures unbound local `" + std::string(local->GetName()->GetData()) + "`");

    values.push_back(Value::New(defn));
  }

  const auto graph = FlowGraphBuilder::BuildLambda(owner_->ctx_, expr, captures);
  if (!graph)
    return false;

  ReturnDefinition(NewClosureInstr::New(graph, values));
  return true;
}

auto EffectVisitor::VisitVariant(expr::VariantExpr* expr) -> VisitResult {
  Value* payload = nullptr;
  if (expr->HasPayload() && !(payload = Eval(expr->GetPayload())))
    return false;

  ReturnDefinition(NewVariantInstr::New(expr->GetVariantName(), payload));
  return true;
}

auto EffectVisitor::VisitCall(expr::CallExpr* expr) -> VisitResult {
  if (const auto load = expr->GetTarget()->AsLoadLocal()) {
    const auto name = load->GetLocal()->GetName()->GetData();
    if (name == "panic") {
      ValueList args{};
      if (!EvalList(expr->GetArgs(), &args))
        return false;

      Emit(new PanicInstr(args[0]));
      ReturnDefinition(ConstantInstr::New(None::Get()));
      return true;
    } else if (name == "spawn") {
      ValueList args{};
      if (!EvalList(expr->GetArgs(), &args))
        return false;

      ReturnDefinition(CallNativeInstr::New("kura_rt_coro_spawn", std::move(args), CompileType::None()));
      return true;
    }

    TypeId target_type = BuiltinTypes::kNoneType;
    if (LookupBuiltinCastTarget(name, &target_type)) {
      if (expr->GetArgs().size() != 1)
        return Fail(std::format("{}() expects exactly 1 argument", name));

      const auto value = Eval(expr->GetArgs()[0]);
      if (!value)
        return false;

      ReturnCast(BuiltinTypes::kAnyType, target_type, value);
      return true;
    }
  }

  const auto target = Eval(expr->GetTarget());
  if (!target)
    return false;

  ValueList args{};
  if (!EvalList(expr->GetArgs(), &args))
    return false;

  ReturnDefinition(CallInstr::New(target, args));
  return true;
}
}  // namespace kura
