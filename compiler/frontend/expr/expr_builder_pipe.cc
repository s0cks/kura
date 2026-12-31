#include "compiler/frontend/expr/expr_builder.h"
#include "compiler/frontend/expr/locals_scope.h"

namespace kura::expr {
using cst::Node;

static inline auto HasPlaceholder(const cst::Node* root) -> bool {
  std::vector<const cst::Node*> stack{root};
  while (!stack.empty()) {
    const auto* node = stack.back();
    stack.pop_back();
    if (node->Is<cst::Placeholder>())
      return true;

    node->ForEachChild([&](const cst::Node* child) {
      stack.push_back(child);
    });
  }

  return false;
}

static auto IsStageCallee(const cst::Node* node) -> bool {
  if (node->Is<cst::Paren>() || node->Is<cst::VarRef>() || node->Is<cst::VariantRef>())
    return true;

  if (const auto* member = node->As<cst::Member>())
    return !member->optional && IsStageCallee(member->object) && !member->object->Is<cst::Paren>();

  return false;
}

auto ExprBuilder::ApplyPipeMode(Expr* lhs, const PipeMode mode, const Span& where,
                                const std::function<Expr*(Expr*)>& apply) -> Expr* {
  if (mode == PipeMode::kPlain)
    return apply(lhs);

  const auto match = MatchExpr::New(lhs)->AsMatch();
  const auto err_type = QualifyType("Error");

  if (mode == PipeMode::kOk) {
    {
      LocalsScope err_scope(this);
      const auto err_name = "%pipe_err" + std::to_string(pipe_count_++);
      const auto err_local = CreateLocal(where, err_name);
      const auto pat = VariantPatternExpr::New(err_type, BindingPatternExpr::New(err_local));
      match->AppendCase(CaseExpr::New(pat, ToSeq(LoadLocalExpr::New(err_local)))->AsCase());
    }

    {
      LocalsScope ok_scope(this);
      const auto ok_name = "%pipe_ok" + std::to_string(pipe_count_++);
      const auto ok_local = CreateLocal(where, ok_name);
      const auto pat = BindingPatternExpr::New(ok_local);
      Expr* unwrapped = PropagateErrorExpr::New(LoadLocalExpr::New(ok_local));
      match->AppendCase(CaseExpr::New(pat, ToSeq(apply(unwrapped)))->AsCase());
    }

    return match;
  }

  // PipeMode::kErr: invoke stage on Error(e), pass non-errors straight through
  {
    LocalsScope err_scope(this);
    const auto err_name = "%pipe_err" + std::to_string(pipe_count_++);
    const auto err_local = CreateLocal(where, err_name);
    const auto pat = VariantPatternExpr::New(err_type, BindingPatternExpr::New(err_local));
    match->AppendCase(CaseExpr::New(pat, ToSeq(apply(LoadLocalExpr::New(err_local))))->AsCase());
  }

  {
    LocalsScope ok_scope(this);
    const auto ok_name = "%pipe_ok" + std::to_string(pipe_count_++);
    const auto ok_local = CreateLocal(where, ok_name);
    const auto pat = BindingPatternExpr::New(ok_local);
    match->AppendCase(CaseExpr::New(pat, ToSeq(LoadLocalExpr::New(ok_local)))->AsCase());
  }

  return match;
}

auto ExprBuilder::BuildPipedStage(const cst::Node* value_node, const cst::Node* stage, const Span& where) -> Expr* {
  return BuildStageWith(Build(value_node), stage, where);
}

auto ExprBuilder::BuildStageWith(Expr* value, const cst::Node* stage, const Span& where) -> Expr* {
  LocalsScope pipe_scope(this);
  const auto name = "%pipe" + std::to_string(pipe_count_++);
  const auto store = StoreLocalExpr::New(DeclareLocal(where, name), value);
  pipe_locals_.push_back(name);
  const auto built = Build(stage);
  pipe_locals_.pop_back();
  return SeqExpr::New(ExprList{store, built});
}

auto ExprBuilder::BuildStagedPipe(const cst::Pipe* pipe) -> Expr* {
  return ApplyPipeMode(Build(pipe->lhs), pipe->mode, pipe->span, [&](Expr* v) {
    return BuildStageWith(v, pipe->stage, pipe->span);
  });
}

auto ExprBuilder::BuildPipeBack(const cst::PipeBack* back) -> Expr* {
  return ApplyPipeMode(Build(back->argument), back->mode, back->span, [&](Expr* arg_val) -> Expr* {
    if (HasPlaceholder(back->function))
      return BuildStageWith(arg_val, back->function, back->span);

    if (const auto* var = back->function->As<cst::VarRef>()) {
      const auto qname = Qualify(var->name.text);
      if (generic_functions_.contains(qname)) {
        // Bind arg_val to a temporary local if needed, or pass directly
        return BuildCall(LoadName(back->function, var->name.text), ExprList{arg_val});
      }
    }

    if (const auto* variant = back->function->As<cst::VariantRef>()) {
      const auto& name = variant->name.text;
      const auto qtype = QualifyType(name);
      if (distinct_types_.contains(qtype)) {
        Expr* checked = type_refiner_.EnforceRefinementByName(back->argument, qtype, arg_val);
        return CastExpr::New(qtype, checked);
      }

      if (IsCastTargetName(name))
        return CastExpr::New(name, arg_val);

      return VariantExpr::New(QualifyVariant(name), arg_val);
    }

    const auto target = Build(back->function);
    return BuildCall(target, ExprList{arg_val});
  });
}

auto ExprBuilder::BuildPartial(const cst::Call* call) -> Expr* {
  LocalsScope lambda_scope(this);
  LambdaExpr::ParamList params{};
  std::vector<const cst::Node*> placeholders{};
  for (const auto* arg : call->args) {
    if (!arg->Is<cst::Placeholder>())
      continue;

    const auto name = "%arg" + std::to_string(pipe_count_++);
    params.push_back(CreateLocal(arg->span, name));
    placeholder_names_[arg] = name;
    placeholders.push_back(arg);
  }

  partial_ = call;
  const auto body = BuildCallExpr(call);
  partial_ = nullptr;
  for (const auto* placeholder : placeholders)
    placeholder_names_.erase(placeholder);

  return LambdaExpr::New(std::move(params), ToSeq(body));
}

auto ExprBuilder::ApplyStage(Expr* value, const cst::Node* stage, const Span& where) -> Expr* {
  if (HasPlaceholder(stage))
    return BuildStageWith(value, stage, where);

  if (const auto* cast = stage->As<cst::Cast>())
    return CastExpr::New(cast->target.text, value);

  if (const auto* call = stage->As<cst::Call>(); call != nullptr && !call->optional && IsStageCallee(call->callee))
    return PipeInto(value, call->callee, call->args);

  if (const auto* variant = stage->As<cst::VariantRef>()) {
    if (IsCastTargetName(variant->name.text))
      return CastExpr::New(variant->name.text, value);

    return VariantExpr::New(QualifyVariant(variant->name.text), value);
  }

  return BuildCall(Build(stage), ExprList{value});
}

auto ExprBuilder::BuildPipe(const cst::Pipe* pipe) -> Expr* {
  return ApplyPipeMode(Build(pipe->lhs), pipe->mode, pipe->span, [&](Expr* lhs_val) -> Expr* {
    if (pipe->stage != nullptr) {
      if (const auto* cast = pipe->stage->As<cst::Cast>())
        return CastExpr::New(cast->target.text, lhs_val);

      return BuildStageWith(lhs_val, pipe->stage, pipe->span);
    }

    return PipeInto(lhs_val, pipe->callee, pipe->args);
  });
}

auto ExprBuilder::PipeInto(Expr* lhs, const cst::Node* callee, const std::vector<cst::Node*>& pipe_args) -> Expr* {
  Expr* target = nullptr;
  if (const auto* paren = callee->As<cst::Paren>()) {
    target = Build(paren->inner);
  } else {
    std::vector<const cst::Member*> members{};
    const Node* head = callee;
    while (const auto* member = head->As<cst::Member>()) {
      members.push_back(member);
      head = member->object;
    }

    std::reverse(members.begin(), members.end());
    if (head->Is<cst::VariantRef>() && members.empty()) {
      const auto& name = head->As<cst::VariantRef>()->name.text;
      const auto qtype = QualifyType(name);
      if (distinct_types_.contains(qtype)) {
        if (!pipe_args.empty())
          Error(callee, "distinct type constructor '" + name + "' takes no further arguments");

        Expr* checked = type_refiner_.EnforceRefinementByName(callee, qtype, lhs);
        return CastExpr::New(qtype, checked);
      }

      if (!pipe_args.empty())
        Error(callee, "a piped variant takes no further arguments");

      return VariantExpr::New(QualifyVariant(name), lhs);
    }

    const auto head_name =
        head->Is<cst::VarRef>() ? head->As<cst::VarRef>()->name.text : head->As<cst::VariantRef>()->name.text;

    if (members.empty() && (head_name == "keep" || head_name == "pause" || head_name == "resume")) {
      ExprList args{lhs};
      for (const auto arg : BuildArgs(pipe_args))
        args.push_back(arg);

      return benchmark_builder_.BuildBenchmarkBuiltin(callee, head_name, std::move(args));
    }

    size_t first = 0;
    if (use_aliases_.contains(head_name) && !members.empty()) {
      target = ResolveImport(callee, head_name, members.front()->member.GetValue());
      first = 1;
    } else if (members.empty() && !use_aliases_.contains(head_name)) {
      const auto qname = Qualify(head_name);
      if (generic_functions_.contains(qname))
        return call_specializer_.SpecializeGenericCall(callee, qname, pipe_args, lhs);

      target = LoadName(callee, head_name);
    } else {
      target = LoadName(callee, head_name);
    }

    for (size_t idx = first; idx < members.size(); idx++) {
      const auto property = Property::FindOrCreate(String::New(members[idx]->member.GetValue()), Type::NoneType());
      target = GetPropertyExpr::New(target, property);
    }
  }

  ExprList args{lhs};
  for (const auto arg : BuildArgs(pipe_args))
    args.push_back(arg);

  return BuildCall(target, std::move(args));
}
}  // namespace kura::expr
