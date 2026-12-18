#include "compiler/frontend/expr/concept_resolver.h"

#include "compiler/frontend/expr/expr_builder.h"
#include "util/case.h"

namespace kura::expr {
void ConceptResolver::CheckConceptRefinements(const cst::Node* where, const cst::Node* concept_type_node,
                                              const Witness& witness) {
  std::vector<const cst::Node*> predicates{};
  const auto collect = [&](auto& self, const cst::Node* node) -> void {
    if (!node)
      return;
    if (const auto* named = node->As<cst::NamedType>()) {
      if (const auto it = GetOwner()->concepts_.find(GetOwner()->Qualify(named->name.text));
          it != GetOwner()->concepts_.end())
        predicates.insert(predicates.end(), it->second.predicates.begin(), it->second.predicates.end());
      else if (const auto it2 = GetOwner()->concepts_.find(named->name.text); it2 != GetOwner()->concepts_.end())
        predicates.insert(predicates.end(), it2->second.predicates.begin(), it2->second.predicates.end());
    } else if (const auto* qual = node->As<cst::QualifiedType>()) {
      const auto mod_it = GetOwner()->module_aliases_.find(qual->qualifier.text);
      if (mod_it != GetOwner()->module_aliases_.end()) {
        if (const auto c_it = mod_it->second->concepts.find(qual->member.GetValue());
            c_it != mod_it->second->concepts.end())
          predicates.insert(predicates.end(), c_it->second.predicates.begin(), c_it->second.predicates.end());
      }
    } else if (const auto* inter = node->As<cst::IntersectionType>()) {
      for (const auto* m : inter->members)
        self(self, m);
    }
  };

  collect(collect, concept_type_node);
  if (predicates.empty())
    return;

  const auto* saved_witness = GetOwner()->active_refined_witness_;
  GetOwner()->active_refined_witness_ = &witness;
  for (const auto* pred : predicates) {
    Expr* cond = GetOwner()->Build(pred);
    if (const auto folded = GetOwner()->constant_folder_.Fold(cond)) {
      if (folded->kind != Constant::kBool) {
        GetOwner()->active_refined_witness_ = saved_witness;
        GetOwner()->Error(pred, "concept `when` refinement condition must evaluate to a Bool");
      }
      if (!folded->boolean) {
        GetOwner()->active_refined_witness_ = saved_witness;
        GetOwner()->Error(where, "witness `" + witness.name + "` violates concept `when` refinement: `" +
                                     GetOwner()->TextOf(pred) + "`");
      }
    }
  }
  GetOwner()->active_refined_witness_ = saved_witness;
}

auto ConceptResolver::ResolveConceptMethods(const cst::Node* type_node,
                                            std::vector<std::pair<std::string, const cst::Node*>>& out,
                                            std::vector<const cst::LawDecl*>& out_laws) -> bool {
  if (!type_node)
    return false;

  if (const auto* named = type_node->As<cst::NamedType>()) {
    const auto it = GetOwner()->concepts_.find(named->name.text);
    if (it == GetOwner()->concepts_.end())
      return false;

    for (const auto& m : it->second.methods)
      out.push_back(m);

    for (const auto* law : it->second.laws)
      out_laws.push_back(law);

    return true;
  }

  if (const auto* inter = type_node->As<cst::IntersectionType>()) {
    for (const auto* m : inter->members) {
      if (!ResolveConceptMethods(m, out, out_laws))
        return false;
    }

    return true;
  }

  return false;
}

auto ConceptResolver::IsConceptTypeNode(const cst::Node* type_node) const -> bool {
  if (!type_node)
    return false;

  if (const auto* named = type_node->As<cst::NamedType>())
    return GetOwner()->concepts_.contains(named->name.text) ||
           GetOwner()->concepts_.contains(GetOwner()->Qualify(named->name.text));

  if (const auto* qual = type_node->As<cst::QualifiedType>()) {
    const auto m = GetOwner()->FindModuleAlias(qual->qualifier);
    if (m != nullptr)
      return m->concepts.contains(qual->member.GetValue());
  }

  if (const auto* inter = type_node->As<cst::IntersectionType>()) {
    return std::all_of(inter->members.begin(), inter->members.end(), [&](const cst::Node* m) {
      return IsConceptTypeNode(m);
    });
  }

  return false;
}

void ConceptResolver::BuildConcept(const cst::ConceptDecl& decl) {
  Concept c{};
  c.name = decl.name.text;
  c.is_sealed = decl.is_sealed;
  for (const auto& tp : decl.type_params)
    c.type_params.push_back(tp.text);

  // Flatten inherited bounds (`concept Ord<T>: Eq<T> { ... }`)
  for (const auto* bound : decl.bounds) {
    if (!ResolveConceptMethods(bound, c.methods, c.laws))
      GetOwner()->Error(bound, "unknown concept in bound");

    // Inherit predicates from parent bounds as well
    if (const auto* named = bound->As<cst::NamedType>()) {
      if (const auto it = GetOwner()->concepts_.find(named->name.text); it != GetOwner()->concepts_.end())
        c.predicates.insert(c.predicates.end(), it->second.predicates.begin(), it->second.predicates.end());
    }
  }

  if (decl.alias_type != nullptr) {
    if (IsConceptTypeNode(decl.alias_type)) {
      ResolveConceptMethods(decl.alias_type, c.methods, c.laws);
    } else if (decl.alias_type->Is<cst::FunctionType>()) {
      c.methods.emplace_back(PascalToKebab(c.name), decl.alias_type);
    } else {
      GetOwner()->Error(decl.alias_type,
                        "concept alias must be a function type `(A) => B` or a concept intersection `A & B`");
    }
  } else {
    for (const auto* member : decl.members) {
      if (const auto* field = member->As<cst::Field>()) {
        c.methods.emplace_back(field->name.text, field->type);
      } else if (const auto* law = member->As<cst::LawDecl>()) {
        c.laws.push_back(law);
      }
    }
  }

  if (decl.predicate != nullptr)
    c.predicates.push_back(decl.predicate);

  const auto qname = GetOwner()->Qualify(c.name);
  if (GetOwner()->concepts_.contains(qname))
    GetOwner()->Error(decl.span, "concept '" + c.name + "' is already defined");

  if (!GetOwner()->prefix_.empty() && GetOwner()->info_ != nullptr)
    GetOwner()->info_->concepts[c.name] = c;
  GetOwner()->concepts_[qname] = std::move(c);
}
}  // namespace kura::expr
