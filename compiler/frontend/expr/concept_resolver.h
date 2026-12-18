#ifndef KURA_CONCEPT_RESOLVER_H
#define KURA_CONCEPT_RESOLVER_H

#include <string>
#include <unordered_map>

#include "compiler/frontend/expr/concept.h"
#include "compiler/frontend/expr/witness.h"

namespace kura::expr {
struct GenericFn {
  const cst::FnDecl* decl = nullptr;
  std::vector<size_t> concept_param_indices{};
  std::vector<std::string> param_concept_names{};
};

class ExprBuilder;
class ConceptResolver {
 private:
  ExprBuilder* owner_;

 public:
  explicit ConceptResolver(ExprBuilder* owner) :
    owner_(owner) {}
  ~ConceptResolver() = default;

  auto GetOwner() const -> ExprBuilder* {
    return owner_;
  }

  auto ResolveConceptMethods(const cst::Node* type_node, std::vector<std::pair<std::string, const cst::Node*>>& out,
                             std::vector<const cst::LawDecl*>& out_laws) -> bool;
  auto IsConceptTypeNode(const cst::Node* type_node) const -> bool;

  void CheckConceptRefinements(const cst::Node* where, const cst::Node* concept_type_node, const Witness& witness);
  void BuildConcept(const cst::ConceptDecl& decl);
};
}  // namespace kura::expr

#endif  // KURA_CONCEPT_RESOLVER_H
