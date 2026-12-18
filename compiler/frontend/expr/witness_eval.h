#ifndef KURA_WITNESS_EVALUATOR_H
#define KURA_WITNESS_EVALUATOR_H

#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/expr/witness.h"

namespace kura::expr {
class ExprBuilder;
class ComptimeWitnessEvaluator {
 private:
  ExprBuilder* owner_;

  auto LiftWitnessCallable(const cst::Node* expr_node, const std::string& hint_name) -> Function*;

 public:
  explicit ComptimeWitnessEvaluator(ExprBuilder* owner) :
    owner_(owner) {}
  ~ComptimeWitnessEvaluator() = default;

  auto GetOwner() const -> ExprBuilder* {
    return owner_;
  }

  auto EvalComptimeWitness(const cst::Node* expr_node, const cst::Node* expected_type, const std::string& hint_name)
      -> Witness;
};
}  // namespace kura::expr

#endif  // KURA_WITNESS_EVALUATOR_H
