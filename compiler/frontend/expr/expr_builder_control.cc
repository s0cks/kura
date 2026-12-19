#include "compiler/frontend/expr/expr_builder.h"
#include "compiler/frontend/expr/locals_scope.h"
#include "runtime/module.h"

namespace kura::expr {
void ExprBuilder::BuildTypeArms(MatchExpr* expr, const cst::MatchArm* arm, const cst::TypePattern* type,
                                LocalVariable* subject) {
  const auto alias = module_aliases_.find(type->qualifier.text);
  if (alias == module_aliases_.end())
    Error(type, "'" + type->qualifier.text + "' is not an imported module");

  const auto member = type->member.GetValue();
  const auto full = alias->second->prefix + member;
  const auto& decls = module_->types;
  const auto found = std::find_if(decls.begin(), decls.end(), [&](const auto* decl) {
    return decl->GetName() == full;
  });
  if (found == decls.end())
    Error(type, "the module '" + type->qualifier.text + "' has no type named '" + member + "'");

  // what each variant is called in the program, and whether it carries something
  struct Variant {
    std::string name;
    bool has_payload;
  };
  std::vector<Variant> variants{};
  const auto add = [&](TypeExpr* part) {
    if (const auto variant = part->AsVariant())
      variants.push_back({variant->GetTypeName(), variant->GetPayload() != nullptr});
    else if (const auto named = part->AsNamed();
             named && named->GetArgs().empty() &&
             alias->second->variants.contains(named->GetTypeName().substr(alias->second->prefix.size())))
      variants.push_back({named->GetTypeName(), false});
  };
  const auto definition = (*found)->GetDefinition();
  if (const auto onion = definition->AsUnion()) {
    for (auto* part : onion->GetMembers())
      add(part);
  } else {
    add(definition);
  }
  if (variants.empty())
    Error(type, "'" + type->qualifier.text + "." + member + "' has no variants to match");

  for (const auto& variant : variants) {
    LocalsScope arm_scope(this);
    PatternExpr* pattern = nullptr;
    std::function<Expr*()> again;
    if (variant.has_payload) {
      const auto payload = CreateLocal(arm->span, "%payload" + std::to_string(pipe_count_++));
      pattern = VariantPatternExpr::New(variant.name, BindingPatternExpr::New(payload));
      again = [name = variant.name, payload]() -> Expr* {
        return VariantExpr::New(name, LoadLocalExpr::New(payload));
      };
    } else {
      pattern = VariantPatternExpr::New(variant.name, nullptr);
      again = [name = variant.name]() -> Expr* {
        return VariantExpr::New(name);
      };
    }

    // in the arm, the subject is this variant
    const auto outer_local = narrowed_local_;
    const auto outer_again = narrowed_again_;
    narrowed_local_ = subject;
    narrowed_again_ = again;
    Expr* guard = arm->guard != nullptr ? Build(arm->guard) : nullptr;
    const auto body = BuildSeq(arm->body);
    narrowed_local_ = outer_local;
    narrowed_again_ = outer_again;

    expr->AppendCase(CaseExpr::New(pattern, body, guard)->AsCase());
  }
}

auto ExprBuilder::BuildIf(const cst::IfExpr* ctx) -> Expr* {
  const auto condition = Build(ctx->condition);
  const auto then_expr = BuildSeq(ctx->then_branch);
  // else-if chains arrive as a nested IfExpr; wrap it so Else is always a Seq.
  const auto else_expr = BuildSeq(ctx->else_branch);
  return IfExpr::New(condition, then_expr, else_expr);
}

auto ExprBuilder::BuildMatch(const cst::MatchExpr* ctx) -> Expr* {
  const auto scrutinee = Build(ctx->scrutinee);
  const auto expr = MatchExpr::New(scrutinee)->AsMatch();
  // the variable the arms are about, when there is one: what a `inv.Message` arm makes narrower
  LocalVariable* subject = scrutinee->IsLoadLocal() ? scrutinee->AsLoadLocal()->GetLocal() : nullptr;
  for (const auto* arm_node : ctx->arms) {
    const auto* arm = arm_node->As<cst::MatchArm>();
    if (const auto* type = arm->pattern ? arm->pattern->As<cst::TypePattern>() : nullptr) {
      BuildTypeArms(expr, arm, type, subject);
      continue;
    }
    // Names bound by the pattern are visible in the guard and the arm body only.
    LocalsScope arm_scope(this);
    const auto pattern = BuildPattern(arm->pattern);
    Expr* guard = arm->guard != nullptr ? Build(arm->guard) : nullptr;
    const auto body = BuildSeq(arm->body);
    // a wildcard with a guard still has to be tried in its place
    if (pattern->IsWildcardPattern() && guard == nullptr) {
      if (expr->HasWildcard())
        Error(arm, "match already has a wildcard arm");
      expr->SetWildcard(body);
      continue;
    }
    expr->AppendCase(CaseExpr::New(pattern, body, guard)->AsCase());
  }
  return static_cast<Expr*>(expr);
}

auto ExprBuilder::BuildFor(const cst::ForExpr* ctx) -> Expr* {
  if (const auto* member = ctx->iterable->As<cst::Member>()) {
    if (!member->optional && member->member.GetValue() == "iterations") {
      if (const auto* var = member->object->As<cst::VarRef>()) {
        const auto local = GetScope()->GetLocalRecursive(var->name.text);
        if (local != nullptr && local == benchmark_builder_.GetActiveBenchmarkState()) {
          if (ctx->has_fold)
            Error(ctx, "`fold` cannot be used with `BenchmarkState.iterations`");
          if (ctx->guard != nullptr)
            Error(ctx, "`if` guard cannot be used with `BenchmarkState.iterations`");
          if (ctx->second != nullptr)
            Error(ctx, "`BenchmarkState.iterations` only yields the iteration index `i`");

          LocalsScope loop_scope(this);
          const auto& index_name = ctx->first.text;
          LocalVariable* index_local = index_name != "_" ? CreateLocal(ctx->first.span, index_name) : nullptr;
          if (index_local != nullptr)
            unused_tracker_.TrackLocal(index_local, ctx->first, ghost_.InGhostContext());

          benchmark_builder_.SetSawBenchmarkLoop(true);
          return BenchmarkLoopExpr::New(LoadLocalExpr::New(benchmark_builder_.GetActiveBenchmarkState()), index_local,
                                        BuildSeq(ctx->body));
        }
      }
    }
  }

  const auto iterable = Build(ctx->iterable);
  // The initial value is evaluated outside the loop: neither the loop variable
  // nor the accumulator is visible to it.
  Expr* initial = ctx->has_fold ? Build(ctx->initial) : nullptr;

  // Like Go, `for i, x in xs` binds the index and the element, a lone name, `for i in xs`, is the index, and a
  // `_` skips one of them.
  const auto& index_name = ctx->first.text;
  const auto has_index = index_name != "_";
  const cst::BindingPattern* element = nullptr;
  const bool has_destructure =
      ctx->second != nullptr && (ctx->second->Is<cst::TuplePattern>() || ctx->second->Is<cst::RecordPattern>());

  if (ctx->second != nullptr && !ctx->second->Is<cst::WildcardPattern>() && !has_destructure) {
    element = ctx->second->As<cst::BindingPattern>();
    if (element == nullptr)
      Unsupported(ctx->second, "a pattern for the loop element");
  }

  LocalsScope loop_scope(this);
  const std::string binding = element != nullptr ? element->name.text
                            : has_destructure    ? ("%loop_elem" + std::to_string(pipe_count_++))
                                                 : "_";
  if (has_index && element != nullptr && index_name == binding)
    Error(ctx, "the index and the element of this loop are both named '" + binding + "'");
  const auto binding_local = (element != nullptr || has_destructure) ? CreateLocal(ctx->span, binding) : nullptr;
  if (element != nullptr && binding_local != nullptr)
    unused_tracker_.TrackLocal(binding_local, element->name, ghost_.InGhostContext());

  const auto index_local = has_index ? CreateLocal(ctx->span, index_name) : nullptr;
  if (index_local != nullptr)
    unused_tracker_.TrackLocal(index_local, ctx->first, ghost_.InGhostContext());

  std::vector<StoreLocalExpr*> destructure_stores{};
  if (has_destructure)
    Destructure(ctx->second, binding, destructure_stores);

  LocalVariable* accumulator_local = nullptr;
  if (ctx->has_fold) {
    const auto& accumulator = ctx->accumulator.text;
    if (accumulator == binding || (has_index && accumulator == index_name))
      Error(ctx, "the fold accumulator and the loop variable are both named '" + accumulator + "'");
    accumulator_local = CreateLocal(ctx->span, accumulator);
    unused_tracker_.TrackLocal(accumulator_local, ctx->accumulator, ghost_.InGhostContext());
  }

  Expr* guard = ctx->guard ? Build(ctx->guard) : nullptr;
  Expr* body = Build(ctx->body);
  if (!destructure_stores.empty()) {
    if (guard != nullptr) {
      ExprList guard_seq{};
      for (auto* store : destructure_stores)
        guard_seq.push_back(store);
      guard_seq.push_back(guard);
      guard = SeqExpr::New(std::move(guard_seq));
    } else {
      ExprList body_seq{};
      for (auto* store : destructure_stores)
        body_seq.push_back(store);
      body_seq.push_back(body);
      body = SeqExpr::New(std::move(body_seq));
    }
  }

  if (!ctx->has_fold)
    return ListComprehensionExpr::New(iterable, body, binding_local, binding, guard, index_local);

  return FoldExpr::New(iterable, binding_local, accumulator_local, initial, body, guard, index_local);
}
}  // namespace kura::expr
