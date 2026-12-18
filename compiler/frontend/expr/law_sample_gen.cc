#include "compiler/frontend/expr/law_sample_gen.h"

#include "compiler/frontend/expr/expr_builder.h"
#include "runtime/module.h"

namespace kura::expr {
static inline auto Literal(Object* rhs) -> Expr* {
  return LiteralExpr::New(rhs);
}

static inline void LiteralNone(ExprList& results) {
  results.reserve(results.size() + 1);
  results.push_back(Literal(None::Get()));
}

void LawSampleGenerator::GenerateSamplesForSeq(const NamedTypeExpr* seq, ExprList& results) {
  ExprList elem_samples{};
  LawSampleGenerator::Generate(this, seq->GetArgs()[0], elem_samples);
  results.reserve(results.size() + 3);
  results.push_back(ListExpr::New({}));
  if (!elem_samples.empty())
    results.push_back(ListExpr::New({elem_samples[0]}));
  if (elem_samples.size() >= 2)
    results.push_back(ListExpr::New({elem_samples[0], elem_samples[1]}));
}

void LawSampleGenerator::GenerateSamplesForRecord(const RecordTypeExpr* rec, ExprList& results) {
  const auto& fields = rec->GetFields();
  if (fields.empty()) {
    results.reserve(results.size() + 1);
    results.push_back(RecordExpr::NewOrdered({}));
    return;
  }

  std::vector<ExprList> field_samples{};
  size_t max_samples = 1;
  for (const auto& f : fields) {
    ExprList s{};
    LawSampleGenerator::Generate(this, f.type, s);
    max_samples = std::max(max_samples, s.size());
    field_samples.push_back(std::move(s));
  }

  const size_t count = std::min<size_t>(max_samples, 4);
  results.reserve(results.size() + count);
  for (size_t k = 0; k < count; ++k) {
    ExprList entries{};
    for (size_t f_idx = 0; f_idx < fields.size(); ++f_idx) {
      const auto& samples = field_samples[f_idx];
      Expr* val = samples[k % samples.size()];
      const auto prop = Property::FindOrCreate(String::New(fields[f_idx].name), Type::NoneType());
      entries.push_back(StorePropertyExpr::New(prop, val));
    }

    results.push_back(RecordExpr::NewOrdered(std::move(entries)));
  }
}

void LawSampleGenerator::GenerateSamplesForVariant(const VariantTypeExpr* variant, ExprList& results) {
  ExprList payload{};
  LawSampleGenerator::Generate(this, variant->GetPayload(), payload);
  results.reserve(results.size() + payload.size());
  for (const auto& p : payload)
    results.push_back(VariantExpr::New(variant->GetTypeName(), p));
}

void LawSampleGenerator::GenerateSamplesForUnion(const UnionTypeExpr* un, ExprList& results) {
  for (auto* member : un->GetMembers()) {
    if (const auto* variant = member->AsVariant()) {
      ExprList variants{};
      LawSampleGenerator::Generate(this, variant->GetPayload(), variants);
      results.reserve(results.size() + variants.size());
      for (const auto& vp : variants)
        results.push_back(VariantExpr::New(variant->GetTypeName(), vp));
    } else if (const auto* named = member->AsNamed();
               named && named->GetArgs().empty() &&
               (GetOwner()->info_->variants.contains(named->GetTypeName()) ||
                (!GetOwner()->prefix_.empty() && named->GetTypeName().starts_with(GetOwner()->prefix_)))) {
      results.reserve(results.size() + 1);
      results.push_back(VariantExpr::New(named->GetTypeName()));
    } else {
      ExprList members{};
      LawSampleGenerator::Generate(this, member, members);
      results.reserve(results.size() + members.size());
      for (const auto& m : members)
        results.push_back(m);
    }
  }
}

void LawSampleGenerator::GenerateSamplesForOptional(const NamedTypeExpr* named, ExprList& results) {
  ExprList inner{};
  LawSampleGenerator::Generate(this, named->GetArgs()[0], inner);

  results.reserve(results.size() + (1 + inner.size()));
  results.push_back(Literal(None::Get()));
  for (const auto& i : inner)
    results.push_back(VariantExpr::New("Some", i));
}

void LawSampleGenerator::GenerateSamplesForTuple(const TupleTypeExpr* tuple, ExprList& results) {
  const auto& elems = tuple->GetElements();

  std::vector<ExprList> elem_samples{};
  size_t max_samples = 1;
  for (auto* e : elems) {
    ExprList samples{};
    LawSampleGenerator::Generate(this, e, samples);
    max_samples = std::max(max_samples, samples.size());
    elem_samples.push_back(std::move(samples));
  }

  const size_t count = std::min<size_t>(max_samples, 4);
  for (size_t k = 0; k < count; ++k) {
    ExprList items{};
    items.reserve(elems.size());
    for (size_t i = 0; i < elems.size(); ++i)
      items.push_back(elem_samples[i][k % elem_samples[i].size()]);
    results.push_back(TupleExpr::New(std::move(items)));
  }
}

static inline void GenerateIntSamples(ExprList& rhs) {
  rhs.reserve(rhs.size() + 4);
  rhs.push_back(Literal(Int::New(0)));
  rhs.push_back(Literal(Int::New(1)));
  rhs.push_back(Literal(Int::New(-1)));
  rhs.push_back(Literal(Int::New(42)));
}

static inline void GenerateFloatSamples(ExprList& rhs) {
  rhs.reserve(rhs.size() + 4);
  rhs.push_back(Literal(Float::New(0.0)));
  rhs.push_back(Literal(Float::New(1.0)));
  rhs.push_back(Literal(Float::New(-1.0)));
  rhs.push_back(Literal(Float::New(0.5)));
}

static inline void GenerateStringSamples(ExprList& rhs) {
  rhs.reserve(rhs.size() + 3);
  rhs.push_back(Literal(String::New("")));
  rhs.push_back(Literal(String::New("a")));
  rhs.push_back(Literal(String::New("kura")));
}

static inline void GenerateFrSamples(ExprList& rhs) {
  rhs.reserve(rhs.size() + 2);
  rhs.push_back(Literal(Fr::New(1.0)));
  rhs.push_back(Literal(Fr::New(2.0)));
}

static inline void GenerateBoolSamples(ExprList& rhs) {
  rhs.reserve(rhs.size() + 2);
  rhs.push_back(Literal(Bool::False()));
  rhs.push_back(Literal(Bool::True()));
}

static inline void GeneratePctSamples(ExprList& rhs) {
  rhs.reserve(rhs.size() + 3);
  rhs.push_back(Literal(Pct::New(0.0)));
  rhs.push_back(Literal(Pct::New(50.0)));
  rhs.push_back(Literal(Pct::New(100.0)));
}

static inline void GeneratePxSamples(ExprList& rhs) {
  rhs.reserve(rhs.size() + 3);
  rhs.push_back(Literal(Px::New(0.0)));
  rhs.push_back(Literal(Px::New(10.0)));
  rhs.push_back(Literal(Px::New(100.0)));
}

void LawSampleGenerator::GenerateSamplesForNamed(const NamedTypeExpr* named, ExprList& results) {
  const auto& name = named->GetTypeName();
  if (name == "Int")
    return GenerateIntSamples(results);
  else if (name == "Float")
    return GenerateFloatSamples(results);
  else if (name == "Bool")
    return GenerateBoolSamples(results);
  else if (name == "String")
    return GenerateStringSamples(results);
  else if (name == "Px")
    return GeneratePxSamples(results);
  else if (name == "Pct")
    return GeneratePctSamples(results);
  else if (name == "Fr")
    return GenerateFrSamples(results);
  else if (name == "Optional" && named->GetArgs().size() == 1)
    return GenerateSamplesForOptional(named, results);
  else if (name == "Seq" && named->GetArgs().size() == 1)
    return GenerateSamplesForSeq(named, results);
  else if (const auto decl = GetOwner()->module_->FindTypeDecl(name)) {
    std::unordered_map<std::string, TypeExpr*> sub{};
    const auto& tparams = decl->GetParams();
    const auto& targs = named->GetArgs();
    for (size_t i = 0; i < std::min(tparams.size(), targs.size()); ++i)
      sub[tparams[i]] = targs[i];

    return LawSampleGenerator::Generate(this, GetOwner()->SubstituteTypeParams(decl->GetDefinition(), sub), results);
  } else if (name == "None")
    return LiteralNone(results);

  return LiteralNone(results);
}

void LawSampleGenerator::GenerateSamples(ExprList& results) {
  if (!type_ || depth_ > 3)
    return LiteralNone(results);
  else if (const auto* named = type_->AsNamed())
    return GenerateSamplesForNamed(named, results);
  else if (const auto* rec = type_->AsRecord())
    return GenerateSamplesForRecord(rec, results);
  else if (const auto* tuple = type_->AsTuple())
    return GenerateSamplesForTuple(tuple, results);
  else if (const auto* un = type_->AsUnion())
    return GenerateSamplesForUnion(un, results);
  else if (const auto* variant = type_->AsVariant())
    return GenerateSamplesForVariant(variant, results);

  return LiteralNone(results);
}
}  // namespace kura::expr
