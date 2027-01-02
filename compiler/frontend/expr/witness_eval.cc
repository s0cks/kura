#include "compiler/frontend/expr/witness_eval.h"

#include "compiler/frontend/expr/expr_builder.h"
#include "compiler/frontend/expr/locals_scope.h"
#include "runtime/module.h"

namespace kura::expr {
auto ComptimeWitnessEvaluator::LiftWitnessCallable(const cst::Node* expr_node, const std::string& hint_name)
    -> Function* {
  if (const auto* ref = expr_node->As<cst::VarRef>()) {
    const auto qname = GetOwner()->Qualify(ref->name.text);
    if (const auto* local = GetOwner()->module_scope_->GetLocal(qname)) {
      GetOwner()->MarkSymbolRead(local);
      if (GetOwner()->function_names_.contains(qname)) {
        // Look up the Function* in module_->functions
        for (auto* fn : GetOwner()->module_->functions) {
          if (fn->GetName()->GetData() == qname)
            return fn;
        }
      }
    }

    GetOwner()->Error(expr_node,
                      "'" + ref->name.text + "' in witness must be a compile-time function or non-capturing lambda");
  }

  // Case 2: Non-capturing lambda (`(a, b) => compare-int(a.age, b.age)`) -> lift to static Function*
  if (const auto* lam = expr_node->As<cst::Lambda>()) {
    const auto lifted_name = "%witness." + hint_name + "." + std::to_string(GetOwner()->witness_lift_count_++);
    auto* fn = Function::New(lifted_name);
    if (!GetOwner()->module_scope_->CreateLocal(lifted_name))
      GetOwner()->Error(expr_node, "failed to declare lifted witness function '" + lifted_name + "'");

    GetOwner()->function_names_.insert(lifted_name);

    LocalsScope fn_scope(GetOwner());
    Function::ParameterList params{};
    for (size_t i = 0; i < lam->params.size(); ++i) {
      auto* p_local = GetOwner()->CreateLocal(lam->params[i].span, lam->params[i].text);
      params.push_back({p_local, new NamedTypeExpr("Any")});
    }

    fn->SetParameters(std::move(params));
    fn->SetReturnType(new NamedTypeExpr("Any"));

    const auto saved_fn_name = GetOwner()->current_function_name_;
    GetOwner()->current_function_name_ = lifted_name;
    GetOwner()->PushEffectScope(ExprBuilder::EffectScope{});

    fn->SetBody(GetOwner()->BuildSeq(lam->body));

    ExprBuilder::EffectScope completed_eff = std::move(GetOwner()->effect_scopes_.back());
    GetOwner()->PopEffectScope();
    GetOwner()->current_function_name_ = saved_fn_name;
    GetOwner()->fn_used_cmds_[lifted_name].insert_range(completed_eff.observed_cmds);

    GetOwner()->module_->AddFunction(fn);
    return fn;
  }

  GetOwner()->Error(expr_node, "witness entry must be a function name or a lambda");
}

auto ComptimeWitnessEvaluator::EvalComptimeWitness(const cst::Node* expr_node, const cst::Node* expected_type,
                                                   const std::string& hint_name) -> Witness {
  if (const auto* ref = expr_node->As<cst::VariantRef>()) {
    const auto it = GetOwner()->witnesses_.find(ref->name.text);
    if (it == GetOwner()->witnesses_.end())
      GetOwner()->Error(expr_node, "undefined witness '" + ref->name.text + "'");

    return it->second;
  }

  if (const auto* ref = expr_node->As<cst::VarRef>()) {
    const auto it = GetOwner()->witnesses_.find(ref->name.text);
    if (it != GetOwner()->witnesses_.end())
      return it->second;
  }

  if (const auto* member = expr_node->As<cst::Member>()) {
    const auto* head = member->object ? member->object->As<cst::VarRef>() : nullptr;
    if (head != nullptr) {
      const auto mod_it = GetOwner()->module_aliases_.find(head->name.text);
      if (mod_it != GetOwner()->module_aliases_.end()) {
        const auto w_it = mod_it->second->witnesses.find(member->member.text);
        if (w_it == mod_it->second->witnesses.end())
          GetOwner()->Error(expr_node,
                            "module '" + head->name.text + "' has no witness named '" + member->member.text + "'");

        const bool bypass_vis = GetOwner()->InTest();
        if (!bypass_vis && !mod_it->second->pub_witnesses.contains(member->member.text))
          GetOwner()->Error(expr_node,
                            "witness '" + member->member.text + "' is private to module '" + head->name.text + "'");

        return w_it->second;
      }
    }
  }

  if (const auto* bin = expr_node->As<cst::Binary>(); bin && bin->op == BinaryOp::kIntersect) {
    Witness lhs = EvalComptimeWitness(bin->lhs, nullptr, hint_name + ".lhs");
    Witness rhs = EvalComptimeWitness(bin->rhs, nullptr, hint_name + ".rhs");
    Witness merged{.name = lhs.name + "_" + rhs.name, .methods = lhs.methods};
    for (const auto& [m_name, fn_ptr] : rhs.methods) {
      if (const auto existing = merged.methods.find(m_name); existing != merged.methods.end()) {
        if (existing->second != fn_ptr)
          GetOwner()->Error(expr_node,
                            "conflicting implementation for method '" + m_name + "' in witness intersection");
      } else {
        merged.methods[m_name] = fn_ptr;
      }
    }

    return merged;
  }

  // 3. Record literal (`{ compare: ..., ...Base }`)
  if (const auto* rec = expr_node->As<cst::RecordLit>()) {
    Witness w{.name = hint_name};
    for (const auto* entry_node : rec->entries) {
      const auto* entry = entry_node->As<cst::Arg>();
      if (entry->form == cst::Arg::kSpread) {
        Witness base = EvalComptimeWitness(entry->value, nullptr, hint_name + ".base");
        for (const auto& [k, v] : base.methods)
          w.methods[k] = v;
      } else if (entry->form == cst::Arg::kNamed || entry->form == cst::Arg::kPun) {
        w.methods[entry->name.text] = LiftWitnessCallable(entry->value, hint_name + "." + entry->name.text);
      }
    }

    return w;
  }

  // 4. Single-method concept shorthand (`let UserEq: Eq<User> = (a, b) => ...` or inline lambda at call site)
  if (expected_type != nullptr) {
    std::vector<std::pair<std::string, const cst::Node*>> expected_methods{};
    std::vector<const cst::LawDecl*> expected_laws{};
    if (GetOwner()->concept_resolver_.ResolveConceptMethods(expected_type, expected_methods, expected_laws) &&
        expected_methods.size() == 1) {
      const auto& method_name = expected_methods[0].first;
      Witness w{.name = hint_name};
      w.methods[method_name] = LiftWitnessCallable(expr_node, hint_name + "." + method_name);
      return w;
    }
  }

  GetOwner()->Error(expr_node, "expected a compile-time concept witness");
}
}  // namespace kura::expr
