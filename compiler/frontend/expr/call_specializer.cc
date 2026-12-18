#include "compiler/frontend/expr/call_specializer.h"

#include "compiler/frontend/expr/expr.h"
#include "compiler/frontend/expr/expr_builder.h"
#include "compiler/frontend/expr/witness.h"
#include "runtime/module.h"

namespace kura::expr {
auto CallSpecializer::SpecializeGenericCall(const cst::Node* call_site, const std::string& qname,
                                            const std::vector<cst::Node*>& raw_args, Expr* first_piped_arg) -> Expr* {
  const auto& spec = GetOwner()->generic_functions_.at(qname);
  const auto* fn = spec.decl;
  size_t min_required = fn->params.size();
  while (min_required > 0) {
    const auto* p = fn->params[min_required - 1]->As<cst::Param>();
    if (!p || p->default_value == nullptr)
      break;
    --min_required;
  }

  const size_t total_passed = raw_args.size() + (first_piped_arg != nullptr ? 1 : 0);
  if (total_passed < min_required || total_passed > fn->params.size()) {
    GetOwner()->Error(call_site, "function '" + fn->name.text + "' expects " +
                                     (min_required == fn->params.size()
                                          ? std::to_string(fn->params.size())
                                          : std::to_string(min_required) + ".." + std::to_string(fn->params.size())) +
                                     " argument(s), got " + std::to_string(total_passed));
  }

  ExprList runtime_args{};
  std::vector<std::pair<size_t, Witness>> bound_witnesses{};
  std::string mangled = qname + "$spec";

  for (size_t i = 0; i < fn->params.size(); ++i) {
    const auto* param = fn->params[i]->As<cst::Param>();
    const bool is_concept = param && GetOwner()->concept_resolver_.IsConceptTypeNode(param->type);

    const size_t raw_idx = first_piped_arg != nullptr ? i - 1 : i;
    const bool is_omitted_first_pipe = (i == 0 && first_piped_arg != nullptr);

    if (is_concept) {
      if (is_omitted_first_pipe)
        GetOwner()->Error(call_site, "cannot pipe a runtime value into a compile-time concept parameter");

      const cst::Node* arg_node = (raw_idx < raw_args.size()) ? raw_args[raw_idx] : param->default_value;
      if (!arg_node)
        GetOwner()->Error(call_site,
                          "missing required concept witness argument for parameter " + std::to_string(i + 1));

      if (!GetOwner()->InTest() && GetOwner()->IsSealedConceptNode(param->type)) {
        const bool is_existing_ref =
            arg_node->Is<cst::Member>() || arg_node->Is<cst::VariantRef>() || arg_node->Is<cst::VarRef>();
        if (!is_existing_ref)
          GetOwner()->Error(arg_node, "cannot pass an inline witness for `sealed concept` outside its defining module");
      }

      Witness w =
          GetOwner()->witness_eval_.EvalComptimeWitness(arg_node, param->type, fn->name.text + "." + std::to_string(i));
      mangled += "." + w.name;
      bound_witnesses.emplace_back(i, std::move(w));
    } else {
      if (i == 0 && first_piped_arg != nullptr) {
        runtime_args.push_back(first_piped_arg);
      } else {
        runtime_args.push_back(GetOwner()->Build(raw_args[first_piped_arg != nullptr ? i - 1 : i]));
      }
    }
  }

  // 2. Specialize on demand if not already cached
  auto it = GetOwner()->specializations_.find(mangled);
  if (it == GetOwner()->specializations_.end()) {
    auto* spec_fn = Function::New(mangled);
    if (!GetOwner()->module_scope_->CreateLocal(mangled))
      GetOwner()->Error(call_site, "failed to declare specialized function '" + mangled + "'");
    GetOwner()->function_names_.insert(mangled);
    GetOwner()->specializations_[mangled] = spec_fn;
    GetOwner()->fn_decls_[mangled] = fn;

    ExprBuilder::LocalsScope func_scope(GetOwner()->GetOwner(), GetOwner());
    Function::ParameterList parameters{};
    std::vector<std::pair<const cst::Node*, std::string>> param_patterns{};

    const auto saved_type_params = GetOwner()->active_type_params_;
    for (const auto& tp : fn->type_params)
      GetOwner()->active_type_params_.insert(tp.text);

    // Build ONLY runtime parameters (concept parameters are completely elided!)
    for (size_t i = 0; i < fn->params.size(); ++i) {
      const auto* param = fn->params[i]->As<cst::Param>();
      if (param && GetOwner()->concept_resolver_.IsConceptTypeNode(param->type))
        continue;

      // Replace generic type params (`T`) with `Any` in the lowered TypeExpr
      TypeExpr* ptype = GetOwner()->BuildType(param->type);
      if (param->pattern != nullptr) {
        const auto hidden = "%param" + std::to_string(i);
        const auto local = GetOwner()->CreateLocal(param->span, hidden);
        parameters.push_back({local, ptype});
        param_patterns.emplace_back(param->pattern, hidden);
      } else {
        const auto local = GetOwner()->CreateLocal(param->span, param->name.text);
        GetOwner()->unused_tracker_.TrackParam(local, param->name, param->is_ghost);
        parameters.push_back({local, ptype});
      }
    }

    spec_fn->SetParameters(std::move(parameters));
    if (fn->result)
      spec_fn->SetReturnType(GetOwner()->BuildType(fn->result));
    spec_fn->SetDirectives(GetOwner()->BuildDirectives(fn->directives));

    ExprBuilder::LocalsScope body_scope(GetOwner()->GetOwner(), GetOwner());
    const auto saved_fn_name = GetOwner()->current_function_name_;
    const auto saved_witnesses = GetOwner()->witnesses_;
    GetOwner()->current_function_name_ = mangled;

    // Bind destructured or named concept witness methods directly to their static Function*s!
    for (const auto& [param_idx, w] : bound_witnesses) {
      const auto* param = fn->params[param_idx]->As<cst::Param>();
      if (param->pattern != nullptr) {
        if (const auto* rec_pat = param->pattern->As<cst::RecordPattern>()) {
          for (const auto* field_node : rec_pat->fields) {
            const auto* fp = field_node->As<cst::FieldPattern>();
            const auto& method_name = fp->name.text;
            const std::string local_name = (fp->pattern && fp->pattern->Is<cst::BindingPattern>())
                                             ? fp->pattern->As<cst::BindingPattern>()->name.text
                                             : method_name;
            const auto m_it = w.methods.find(method_name);
            if (m_it == w.methods.end())
              GetOwner()->Error(fp, "concept does not provide method '" + method_name + "'");
            auto* alias_local = GetOwner()->CreateLocal(fp->span, local_name);
          }
        }
      } else if (!param->name.missing) {
        // Named concept param (e.g. `eq: Eq<T>` or `ord: Ord<T>`):
        // Register in `witnesses_` so it can be forwarded to inner generic calls (`partition(xs, ord)`),
        // AND if single-method (`eq: Eq<T>`), also bind `eq` as a callable function!
        GetOwner()->witnesses_[param->name.text] = w;
      }
    }

    ExprList body_stmts{};

    // Emit local aliases for concept methods (resolved to direct LoadFunctionInstr by FlowGraphBuilder)
    for (const auto& [param_idx, w] : bound_witnesses) {
      const auto* param = fn->params[param_idx]->As<cst::Param>();
      if (param->pattern != nullptr) {
        if (const auto* rec_pat = param->pattern->As<cst::RecordPattern>()) {
          for (const auto* field_node : rec_pat->fields) {
            const auto* fp = field_node->As<cst::FieldPattern>();
            const auto& method_name = fp->name.text;
            const std::string local_name = (fp->pattern && fp->pattern->Is<cst::BindingPattern>())
                                             ? fp->pattern->As<cst::BindingPattern>()->name.text
                                             : method_name;
            auto* alias_local = GetOwner()->GetScope()->GetLocal(local_name);
            auto* fn_ref = GetOwner()->LoadExactName(fp, std::string(w.methods.at(method_name)->GetName()->GetData()));
            body_stmts.push_back(StoreLocalExpr::New(alias_local, fn_ref));
          }
        }
      } else if (!param->name.missing && w.methods.size() == 1) {
        auto* alias_local = GetOwner()->CreateLocal(param->span, param->name.text);
        GetOwner()->unused_tracker_.TrackParam(alias_local, param->name, param->is_ghost);
        auto* fn_ref = GetOwner()->LoadExactName(param, std::string(w.methods.begin()->second->GetName()->GetData()));
        body_stmts.push_back(StoreLocalExpr::New(alias_local, fn_ref));
      }
    }

    // Destructure runtime tuple/record parameters
    for (const auto& [pat, hidden] : param_patterns) {
      std::vector<StoreLocalExpr*> stores{};
      GetOwner()->Destructure(pat, hidden, stores);
      for (auto* s : stores)
        body_stmts.push_back(s);
    }

    // Emit `requires` / `static-requires`
    std::vector<const cst::ContractClause*> ensures_clauses{};
    for (const auto* clause : fn->contracts) {
      if (clause->Is<cst::Uses>())
        continue;
      if (clause->Is<cst::Ensures>()) {
        ensures_clauses.push_back(clause);
        continue;
      }
      if (auto* check = GetOwner()->BuildContractCheck(clause, /*is_ensures=*/false))
        body_stmts.push_back(check);
    }

    Expr* raw_body = GetOwner()->Build(fn->body);
    if (fn->result != nullptr)
      raw_body = GetOwner()->EnforceRefinement(fn->body, fn->result, raw_body);

    if (!ensures_clauses.empty()) {
      const auto res_name = "%result" + std::to_string(GetOwner()->pipe_count_++);
      const auto res_local = GetOwner()->CreateLocal(fn->span, res_name);
      body_stmts.push_back(StoreLocalExpr::New(res_local, raw_body));
      for (const auto* clause : ensures_clauses) {
        if (auto* check = GetOwner()->BuildContractCheck(clause, /*is_ensures=*/true, res_name))
          body_stmts.push_back(check);
      }

      body_stmts.push_back(LoadLocalExpr::New(res_local));
    } else {
      body_stmts.push_back(raw_body);
    }

    spec_fn->SetBody(SeqExpr::New(std::move(body_stmts)));
    GetOwner()->module_->AddFunction(spec_fn);

    GetOwner()->witnesses_ = saved_witnesses;
    GetOwner()->current_function_name_ = saved_fn_name;
    GetOwner()->active_type_params_ = saved_type_params;
  }

  return GetOwner()->BuildCall(GetOwner()->LoadExactName(call_site, mangled), std::move(runtime_args), call_site);
}

}  // namespace kura::expr
