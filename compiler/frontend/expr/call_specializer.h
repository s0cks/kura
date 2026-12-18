#ifndef KURA_CALL_SPECIALIZER_H
#define KURA_CALL_SPECIALIZER_H

#include "compiler/frontend/cst/cst.h"

namespace kura::expr {
class Expr;
class ExprBuilder;
class CallSpecializer {
 private:
  ExprBuilder* owner_;

 public:
  CallSpecializer(ExprBuilder* owner) :
    owner_(owner) {}
  ~CallSpecializer() = default;

  auto GetOwner() const -> ExprBuilder* {
    return owner_;
  }

  auto SpecializeGenericCall(const cst::Node* call_site, const std::string& qname,
                             const std::vector<cst::Node*>& raw_args, Expr* first_piped_arg = nullptr) -> Expr*;
};
}  // namespace kura::expr

#endif  // KURA_CALL_SPECIALIZER_H
