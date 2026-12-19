#include "compiler/frontend/expr/type_refiner.h"

#include "compiler/frontend/expr/expr_builder.h"
#include "compiler/frontend/expr/locals_scope.h"

namespace kura::expr {
auto TypeRefiner::EnforceRefinementByName(const cst::Node* where, const std::string& qname, Expr* value_expr) -> Expr* {
  const auto it = refined_types_.find(qname);
  if (it == refined_types_.end() || it->second.predicates.empty())
    return value_expr;

  const auto& spec = it->second;

  // For `distinct` types, predicates are checked once at construction (`UserId(raw_val)`).
  // Any value that already has the distinct type (e.g., `CastExpr("UserId", ...)` or a variable/call
  // returning `UserId`) already satisfies its refinement invariant.
  if (spec.is_distinct) {
    if (const auto* cast = value_expr->AsCast(); cast && cast->GetTarget() == qname)
      return value_expr;

    if (!value_expr->IsLiteral() && !value_expr->IsBinary() && !value_expr->IsUnary())
      return value_expr;
  }

  const auto folded_val = GetOwner()->constant_folder_.Fold(value_expr);

  LocalsScope refine_scope(GetOwner());
  const auto local_name = "%refined" + std::to_string(GetOwner()->pipe_count_++);
  auto* local = GetOwner()->CreateLocal(where ? where->span : Span{}, local_name);
  if (folded_val)
    GetOwner()->constant_folder_.Bind(local, *folded_val);

  ExprList runtime_checks{};
  GetOwner()->pipe_locals_.push_back(local_name);

  for (const auto* pred : spec.predicates) {
    Expr* cond = GetOwner()->Build(pred);
    if (const auto folded_cond = GetOwner()->constant_folder_.Fold(cond)) {
      if (folded_cond->kind != Constant::kBool) {
        GetOwner()->pipe_locals_.pop_back();
        if (folded_val)
          GetOwner()->constant_folder_.Erase(local);

        GetOwner()->Error(pred, "type refinement `when` condition must evaluate to a Bool");
      }

      if (!folded_cond->boolean) {
        GetOwner()->pipe_locals_.pop_back();
        if (folded_val)
          GetOwner()->constant_folder_.Erase(local);

        GetOwner()->Error(
            where, "value violates refinement constraint on `" + spec.name + "`: `" + GetOwner()->TextOf(pred) + "`");
      }

      continue;
    }

    // Dynamic runtime value: emit `if cond { None } else { panic("...") }`
    // TODO(@s0cks): elide out during release builds
    const auto pos = GetOwner()->tree_.GetSource().GetPosition(where ? where->span.begin : pred->span.begin);
    const auto msg = std::format("{}:{}:{}: refinement `{}` failed: `{}`", GetOwner()->tree_.GetSource().GetName(),
                                 pos.line + 1, pos.column, spec.name, GetOwner()->TextOf(pred));
    auto* panic_call =
        CallExpr::New(GetOwner()->ResolveBuiltin(pred->span, "panic"), {GetOwner()->Literal(String::New(msg))});
    runtime_checks.push_back(
        IfExpr::New(cond, GetOwner()->ToSeq(GetOwner()->Literal(None::Get())), GetOwner()->ToSeq(panic_call)));
  }

  GetOwner()->pipe_locals_.pop_back();
  if (folded_val)
    GetOwner()->constant_folder_.Erase(local);

  if (runtime_checks.empty())
    return value_expr;

  ExprList seq{};
  seq.push_back(StoreLocalExpr::New(local, value_expr));
  for (auto* chk : runtime_checks)
    seq.push_back(chk);

  seq.push_back(LoadLocalExpr::New(local));
  return SeqExpr::New(std::move(seq));
}

auto TypeRefiner::EnforceRefinement(const cst::Node* where, const cst::Node* type_node, Expr* value_expr) -> Expr* {
  if (!type_node)
    return value_expr;

  if (const auto* named = type_node->As<cst::NamedType>()) {
    const auto qname = GetOwner()->QualifyType(named->name.text);

    // Handle `Seq<NonEmptyStr>` element-level refinement validation on list literals!
    if (named->name.text == "Seq" && named->args.size() == 1 && value_expr->IsList()) {
      auto* list = value_expr->AsList();
      ExprList checked_elems{};
      for (Expr* elem : list->GetChildren())
        checked_elems.push_back(EnforceRefinement(where, named->args[0], elem));

      return ListExpr::New(std::move(checked_elems));
    }

    return EnforceRefinementByName(where, qname, value_expr);
  }

  if (const auto* tuple = type_node->As<cst::TupleType>(); tuple && value_expr->IsTuple()) {
    auto* tup = value_expr->AsTuple();
    const auto& elems = tup->GetChildren();
    if (elems.size() == tuple->elements.size()) {
      ExprList checked{};
      for (size_t i = 0; i < elems.size(); ++i)
        checked.push_back(EnforceRefinement(where, tuple->elements[i], elems[i]));

      return TupleExpr::New(std::move(checked));
    }
  }

  return value_expr;
}
}  // namespace kura::expr
