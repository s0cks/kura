#include "compiler/frontend/expr/call_specializer.h"

#include "compiler/frontend/expr/expr.h"
#include "compiler/frontend/expr/expr_builder.h"
#include "compiler/frontend/expr/locals_scope.h"
#include "compiler/frontend/expr/witness.h"
#include "frontend/cst/cst.h"
#include "runtime/module.h"

namespace kura::expr {
void CallSpecializer::ProcessWitnesses(const cst::FnDecl* fn, const BoundWitnesses& bound_witnesses,
                                       ExprList& body_stmts) {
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
}

void CallSpecializer::ProcessEnsuresClauses(const cst::FnDecl* fn, ExprList& body_stmts) {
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
    raw_body = GetOwner()->type_refiner_.EnforceRefinement(fn->body, fn->result, raw_body);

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
}

auto CallSpecializer::InferArgRecordShape(ExprBuilder* owner, Expr* arg_expr) -> std::optional<InferredRecordShape> {
  if (!arg_expr)
    return std::nullopt;

  if (const auto* load = arg_expr->AsLoadLocal()) {
    const auto it = GetOwner()->local_record_types_.find(load->GetLocal());
    if (it != GetOwner()->local_record_types_.end()) {
      if (const auto rec_it = GetOwner()->records_.find(it->second); rec_it != GetOwner()->records_.end()) {
        InferredRecordShape shape{.spec = &rec_it->second};
        for (const auto& f : rec_it->second.direct_fields)
          shape.field_names.push_back(f.name);
        return shape;
      }
    }
  }

  if (const auto* rec = arg_expr->AsRecord()) {
    InferredRecordShape shape{};
    std::unordered_set<std::string> seen{};
    for (auto* entry : rec->GetEntries()) {
      if (const auto* prop = entry->AsStoreProperty()) {
        const auto name = std::string(prop->GetProperty()->GetPropertyName()->GetData());
        if (seen.insert(name).second)
          shape.field_names.push_back(name);
      } else if (const auto* spread = entry->AsSpread()) {
        if (auto inner = InferArgRecordShape(owner, spread->GetValue())) {
          for (const auto& name : inner->field_names) {
            if (seen.insert(name).second)
              shape.field_names.push_back(name);
          }
        }
      }
    }

    return shape;
  }

  return std::nullopt;
}

void CallSpecializer::ProcessParamPatterns(const ParamPatterns& param_patterns, ExprList& body_stmts) {
  for (const auto& [pat, hidden] : param_patterns) {
    std::vector<StoreLocalExpr*> stores{};
    GetOwner()->Destructure(pat, hidden, stores);
    for (auto* s : stores)
      body_stmts.push_back(s);
  }
}

void CallSpecializer::ProcessRawArgs(const cst::FnDecl* decl, const std::vector<cst::Node*>& raw_args,
                                     std::vector<const cst::Node*>& positional,
                                     std::unordered_map<std::string, const cst::Node*>& named) {
  bool saw_named = false;
  for (const auto* arg_node : raw_args) {
    if (const auto* arg = arg_node->As<cst::Arg>()) {
      if (arg->form == cst::Arg::kNamed || arg->form == cst::Arg::kPun) {
        saw_named = true;
        if (!named.emplace(arg->name.text, arg->value).second)
          GetOwner()->Error(arg_node,
                            "duplicate named argument '" + arg->name.text + "' in call to '" + decl->name.text + "'");
        continue;
      }
    }

    if (saw_named)
      GetOwner()->Error(arg_node, "positional arguments cannot follow named arguments");

    positional.push_back(arg_node);
  }
}

void CallSpecializer::ProcessWitnessParam(const cst::Node* call_site, const cst::FnDecl* fn, const cst::Param* param,
                                          const bool is_omitted_first_pipe, size_t& pos_cursor, size_t idx,
                                          const std::vector<const cst::Node*>& positional,
                                          std::unordered_map<std::string, const cst::Node*>& named,
                                          BoundWitnesses& bound_witnesses, std::string& mangled) {
  if (is_omitted_first_pipe)
    GetOwner()->Error(call_site, "cannot pipe a runtime value into a compile-time concept parameter");

  const cst::Node* arg_node = nullptr;
  if (pos_cursor < positional.size()) {
    arg_node = positional[pos_cursor++];
  } else if (!param->name.missing && named.contains(param->name.text)) {
    arg_node = named.at(param->name.text);
    named.erase(param->name.text);
  } else {
    arg_node = param->default_value;
  }

  if (!arg_node)
    GetOwner()->Error(call_site, "missing required concept witness argument for parameter '" + param->name.text + "'");

  if (!GetOwner()->InTest() && GetOwner()->IsSealedConceptNode(param->type)) {
    const bool is_existing_ref =
        arg_node->Is<cst::Member>() || arg_node->Is<cst::VariantRef>() || arg_node->Is<cst::VarRef>();
    if (!is_existing_ref)
      GetOwner()->Error(arg_node, "cannot pass an inline witness for `sealed concept` outside its defining module");
  }

  Witness w =
      GetOwner()->witness_eval_.EvalComptimeWitness(arg_node, param->type, fn->name.text + "." + std::to_string(idx));
  mangled += "." + w.name;
  bound_witnesses.emplace_back(idx, std::move(w));
}

void CallSpecializer::ProcessRecordSpreadParam(const cst::Node* call_site, const cst::Param* param,
                                               const bool is_omitted_first_pipe, const RecordSpec* param_rec,
                                               Expr* first_piped_arg, const std::vector<const cst::Node*>& positional,
                                               size_t& pos_cursor, size_t idx,
                                               std::unordered_map<std::string, const cst::Node*>& named,
                                               ExprList& runtime_args,
                                               std::unordered_map<size_t, const RecordSpec*>& param_record_specs) {
  if (!param_rec)
    GetOwner()->Error(param, "spread parameter '" + param->name.text + "' must have a record type");

  if (is_omitted_first_pipe) {
    runtime_args.push_back(first_piped_arg);
  } else if (pos_cursor < positional.size()) {
    if (!named.empty())
      GetOwner()->Error(call_site,
                        "cannot mix positional record argument with spread fields for '" + param->name.text + "'");

    const RecordSpec* saved = GetOwner()->expected_record_spec_;
    GetOwner()->expected_record_spec_ = param_rec;
    runtime_args.push_back(GetOwner()->Build(positional[pos_cursor++]));
    GetOwner()->expected_record_spec_ = saved;
  } else {
    std::unordered_map<std::string, Expr*> spread_values{};
    for (auto it = named.begin(); it != named.end();) {
      const auto& key = it->first;
      if (param_rec->resolved_fields.contains(key) || param_rec->ambiguous_fields.contains(key)) {
        const auto& fspec = param_rec->resolved_fields.at(key);
        const RecordSpec* saved = GetOwner()->expected_record_spec_;
        GetOwner()->expected_record_spec_ = GetOwner()->ResolveRecordSpec(fspec.type_node);
        spread_values[key] = GetOwner()->Build(it->second);
        GetOwner()->expected_record_spec_ = saved;
        it = named.erase(it);
      } else {
        ++it;
      }
    }

    runtime_args.push_back(GetOwner()->BuildRecordFromValues(call_site, param_rec, spread_values));
  }

  param_record_specs[idx] = param_rec;
}

auto CallSpecializer::BuildArg(const bool is_omitted_first_pipe, Expr* first_piped_arg, const cst::Node* call_site,
                               const cst::FnDecl* fn, const cst::Param* param,
                               const std::vector<const cst::Node*>& positional,
                               std::unordered_map<size_t, const RecordSpec*>& param_record_specs,
                               const RecordSpec* param_rec, std::unordered_map<std::string, const cst::Node*>& named,
                               std::unordered_map<std::string, TypeExpr*>& type_sub, size_t& pos_cursor, size_t idx,
                               std::string& mangled) -> Expr* {
  Expr* built_arg = nullptr;
  const auto build_with_expected = [&](const cst::Node* expr_node) -> Expr* {
    const RecordSpec* saved = GetOwner()->expected_record_spec_;
    GetOwner()->expected_record_spec_ = param_rec;
    Expr* built = GetOwner()->Build(expr_node);
    GetOwner()->expected_record_spec_ = saved;
    return built;
  };

  if (is_omitted_first_pipe) {
    built_arg = first_piped_arg;
  } else if (pos_cursor < positional.size()) {
    if (!param->name.missing && named.contains(param->name.text))
      GetOwner()->Error(call_site, "argument '" + param->name.text + "' passed both positionally and by name");
    built_arg = build_with_expected(positional[pos_cursor++]);
  } else if (!param->name.missing && named.contains(param->name.text)) {
    built_arg = build_with_expected(named.at(param->name.text));
    named.erase(param->name.text);
  } else if (param->default_value != nullptr) {
    built_arg = build_with_expected(param->default_value);
  } else {
    GetOwner()->Error(call_site,
                      "missing required argument '" + param->name.text + "' in call to '" + fn->name.text + "'");
  }

  if (const auto* open_rec = param && param->type ? param->type->As<cst::RecordType>() : nullptr;
      open_rec && open_rec->is_open) {
    auto shape = InferArgRecordShape(GetOwner(), built_arg);
    if (shape) {
      if (shape->spec != nullptr)
        param_record_specs[idx] = shape->spec;

      std::unordered_set<std::string> available{};
      if (shape->spec != nullptr) {
        for (const auto& [k, _] : shape->spec->resolved_fields)
          available.insert(k);
      }

      for (const auto& f : shape->field_names)
        available.insert(f);

      std::unordered_set<std::string> required{};
      for (const auto* fnode : open_rec->fields) {
        const auto* f = fnode->As<cst::Field>();
        if (!f)
          continue;

        required.insert(f->name.text);
        if (!available.contains(f->name.text)) {
          GetOwner()->Error(call_site, "record argument for '" + param->name.text + "' is missing required field '" +
                                           f->name.text + "'");
        }
      }

      std::vector<RecordTypeExpr::Field> residual_fields{};
      mangled += ".$row";
      for (const auto& fname : shape->field_names) {
        mangled += "_" + fname;
        if (!required.contains(fname)) {
          TypeExpr* ftype = new NamedTypeExpr("Any");
          if (shape->spec != nullptr) {
            if (const auto fit = shape->spec->resolved_fields.find(fname); fit != shape->spec->resolved_fields.end())
              ftype = fit->second.type;
          }

          residual_fields.push_back({fname, ftype, false});
        }
      }

      if (!open_rec->row_name.text.empty())
        type_sub[open_rec->row_name.text] = new RecordTypeExpr(std::move(residual_fields), /*is_open=*/false);
    }
  }

  return built_arg;
}

auto CallSpecializer::SpecializeGenericCall(const cst::Node* call_site, const std::string& qname,
                                            const std::vector<cst::Node*>& raw_args, Expr* first_piped_arg) -> Expr* {
  const auto& spec = GetOwner()->generic_functions_.at(qname);
  const auto* fn = spec.decl;

  std::vector<const cst::Node*> positional{};
  std::unordered_map<std::string, const cst::Node*> named{};
  ProcessRawArgs(fn, raw_args, positional, named);

  ExprList runtime_args{};
  BoundWitnesses bound_witnesses{};
  std::unordered_map<std::string, TypeExpr*> type_sub{};
  std::unordered_map<size_t, const RecordSpec*> param_record_specs{};
  std::string mangled = qname + "$spec";

  size_t pos_cursor = 0;
  for (size_t i = 0; i < fn->params.size(); ++i) {
    const auto* param = fn->params[i]->As<cst::Param>();
    const bool is_concept = param && GetOwner()->concept_resolver_.IsConceptTypeNode(param->type);
    const bool is_omitted_first_pipe = (i == 0 && first_piped_arg != nullptr);
    if (is_concept) {
      ProcessWitnessParam(call_site, fn, param, is_omitted_first_pipe, pos_cursor, i, positional, named,
                          bound_witnesses, mangled);
      continue;
    }

    const RecordSpec* param_rec = param ? GetOwner()->ResolveRecordSpec(param->type) : nullptr;
    if (param && param->is_spread) {
      ProcessRecordSpreadParam(call_site, param, is_omitted_first_pipe, param_rec, first_piped_arg, positional,
                               pos_cursor, i, named, runtime_args, param_record_specs);
      continue;
    }

    runtime_args.push_back(BuildArg(is_omitted_first_pipe, first_piped_arg, call_site, fn, param, positional,
                                    param_record_specs, param_rec, named, type_sub, pos_cursor, i, mangled));
  }

  if (pos_cursor < positional.size())
    GetOwner()->Error(call_site, "function '" + fn->name.text + "' received too many positional arguments");

  if (!named.empty())
    GetOwner()->Error(call_site, "unknown argument '" + named.begin()->first + "' in call to '" + fn->name.text + "'");

  auto it = GetOwner()->specializations_.find(mangled);
  if (it == GetOwner()->specializations_.end()) {
    auto* spec_fn = Function::New(mangled);
    if (!GetOwner()->module_scope_->CreateLocal(mangled))
      GetOwner()->Error(call_site, "failed to declare specialized function '" + mangled + "'");

    GetOwner()->function_names_.insert(mangled);
    GetOwner()->specializations_[mangled] = spec_fn;
    GetOwner()->fn_decls_[mangled] = fn;

    LocalsScope func_scope(GetOwner());
    Function::ParameterList parameters{};
    ParamPatterns param_patterns{};

    const auto saved_type_params = GetOwner()->active_type_params_;
    for (const auto& tp : fn->type_params)
      GetOwner()->active_type_params_.insert(tp.text);

    for (size_t i = 0; i < fn->params.size(); ++i) {
      const auto* param = fn->params[i]->As<cst::Param>();
      if (param && GetOwner()->concept_resolver_.IsConceptTypeNode(param->type))
        continue;

      TypeExpr* ptype = GetOwner()->SubstituteTypeParams(GetOwner()->BuildType(param->type), type_sub);
      if (param->pattern != nullptr) {
        const auto hidden = "%param" + std::to_string(i);
        const auto local = GetOwner()->CreateLocal(param->span, hidden);
        parameters.push_back({local, ptype});
        param_patterns.emplace_back(param->pattern, hidden);
      } else {
        const auto local = GetOwner()->CreateLocal(param->span, param->name.text);
        GetOwner()->unused_tracker_.TrackParam(local, param->name, param->is_ghost);
        if (const auto rspec_it = param_record_specs.find(i); rspec_it != param_record_specs.end())
          GetOwner()->local_record_types_[local] = rspec_it->second->qualified_name;

        parameters.push_back({local, ptype});
      }
    }

    spec_fn->SetParameters(std::move(parameters));
    if (fn->result)
      spec_fn->SetReturnType(GetOwner()->SubstituteTypeParams(GetOwner()->BuildType(fn->result), type_sub));

    spec_fn->SetDirectives(GetOwner()->BuildDirectives(fn->directives));

    LocalsScope body_scope(GetOwner());
    const auto saved_fn_name = GetOwner()->current_function_name_;
    const auto saved_witnesses = GetOwner()->witnesses_;
    GetOwner()->current_function_name_ = mangled;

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
        GetOwner()->witnesses_[param->name.text] = w;
      }
    }

    ExprList body_stmts{};
    ProcessWitnesses(fn, bound_witnesses, body_stmts);
    ProcessParamPatterns(param_patterns, body_stmts);
    ProcessEnsuresClauses(fn, body_stmts);

    spec_fn->SetBody(SeqExpr::New(std::move(body_stmts)));
    GetOwner()->module_->AddFunction(spec_fn);
    GetOwner()->witnesses_ = saved_witnesses;
    GetOwner()->current_function_name_ = saved_fn_name;
    GetOwner()->active_type_params_ = saved_type_params;
  }

  return GetOwner()->BuildCall(GetOwner()->LoadExactName(call_site, mangled), std::move(runtime_args), call_site);
}

}  // namespace kura::expr
