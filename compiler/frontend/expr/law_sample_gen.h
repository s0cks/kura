#ifndef KURA_LAW_SAMPLE_GENERATOR_H
#define KURA_LAW_SAMPLE_GENERATOR_H

#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/expr/expr.h"
#include "compiler/frontend/expr/type_expr.h"

namespace kura::expr {
class ExprBuilder;
class LawSampleGenerator {
  using Depth = int;

 private:
  ExprBuilder* owner_;
  TypeExpr* type_;
  Depth depth_;

  void GenerateSamplesForTuple(const TupleTypeExpr* tuple, ExprList& results);
  void GenerateSamplesForUnion(const UnionTypeExpr* un, ExprList& results);
  void GenerateSamplesForVariant(const VariantTypeExpr* variant, ExprList& results);
  void GenerateSamplesForOptional(const NamedTypeExpr* named, ExprList& results);
  void GenerateSamplesForRecord(const RecordTypeExpr* rec, ExprList& results);
  void GenerateSamplesForSeq(const NamedTypeExpr* seq, ExprList& results);
  void GenerateSamplesForNamed(const NamedTypeExpr* named, ExprList& results);

 public:
  explicit LawSampleGenerator(ExprBuilder* owner, TypeExpr* type, const Depth depth = 0) :
    owner_(owner),
    type_(type),
    depth_(depth) {}
  LawSampleGenerator(LawSampleGenerator* owner, TypeExpr* type) :
    owner_(owner->GetOwner()),
    type_(type),
    depth_(owner->GetDepth() + 1) {}
  ~LawSampleGenerator() = default;

  auto GetOwner() const -> ExprBuilder* {
    return owner_;
  }

  auto GetTypeExpr() const -> TypeExpr* {
    return type_;
  }

  auto GetDepth() const -> Depth {
    return depth_;
  }

  void GenerateSamples(ExprList& results);

 public:
  static inline void Generate(ExprBuilder* owner, TypeExpr* type, ExprList& results, const Depth depth = 0) {
    LawSampleGenerator gen(owner, type, depth);
    return gen.GenerateSamples(results);
  }

  static inline void Generate(LawSampleGenerator* owner, TypeExpr* type, ExprList& results) {
    LawSampleGenerator gen(owner, type);
    return gen.GenerateSamples(results);
  }
};

}  // namespace kura::expr

#endif  // KURA_LAW_SAMPLE_GENERATOR_H
