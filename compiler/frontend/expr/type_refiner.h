#ifndef KURA_TYPE_REFINER_H
#define KURA_TYPE_REFINER_H

#include <string>
#include <vector>

#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/expr/expr.h"

namespace kura::expr {
struct RefinedType {
  std::string name{};
  bool is_distinct = false;
  const cst::Node* base_type_node = nullptr;
  std::vector<const cst::Node*> predicates{};
};

class ExprBuilder;
class TypeRefiner {
  using Storage = std::unordered_map<std::string, RefinedType>;

 private:
  ExprBuilder* owner_;
  Storage refined_types_{};

 public:
  explicit TypeRefiner(ExprBuilder* owner) :
    owner_(owner) {}
  ~TypeRefiner() = default;

  auto GetOwner() const -> ExprBuilder* {
    return owner_;
  }

  auto begin() const -> Storage::const_iterator {
    return refined_types_.begin();
  }

  auto begin() -> Storage::iterator {
    return refined_types_.begin();
  }

  auto end() const -> Storage::const_iterator {
    return refined_types_.end();
  }

  auto end() -> Storage::iterator {
    return refined_types_.end();
  }

  auto Find(const std::string& rhs) -> const Storage::iterator {
    return refined_types_.find(rhs);
  }

  auto Find(const std::string& rhs) const -> const Storage::const_iterator {
    return refined_types_.find(rhs);
  }

  auto operator[](const std::string& k) -> RefinedType& {
    return refined_types_[k];
  }

  auto EnforceRefinement(const cst::Node* where, const cst::Node* type_node, Expr* value_expr) -> Expr*;
  auto EnforceRefinementByName(const cst::Node* where, const std::string& qname, Expr* value_expr) -> Expr*;
};

}  // namespace kura::expr

#endif  // KURA_TYPE_REFINER_H
