#ifndef KURA_CALL_SPECIALIZER_H
#define KURA_CALL_SPECIALIZER_H

#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/expr/record_spec.h"

namespace kura::expr {
class Expr;
class ExprBuilder;
class CallSpecializer {
  struct InferredRecordShape {
    std::vector<std::string> field_names{};
    const RecordSpec* spec = nullptr;
  };

 private:
  ExprBuilder* owner_;

  auto InferArgRecordShape(ExprBuilder* owner, Expr* arg_expr) -> std::optional<InferredRecordShape>;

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
