#ifndef KURA_EXPR_H
#define KURA_EXPR_H

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "compiler/dom/kind.h"
#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/expr/math_op.h"
#include "compiler/frontend/expr/type_expr.h"
#include "heap/color_model.h"
#include "runtime/binary_op.h"
#include "runtime/common.h"
#include "runtime/object.h"
#include "runtime/property.h"
#include "runtime/unary_op.h"

namespace kura {
class Function;
class LocalVariable;  // TODO(@s0cks): remove
}  // namespace kura

namespace kura::expr {
#define FOR_EACH_EXPR(V) \
  V(Literal)             \
  V(Unary)               \
  V(Binary)              \
  V(Seq)                 \
  V(If)                  \
  V(Case)                \
  V(Match)               \
  V(Node)                \
  V(Pipeline)            \
  V(List)                \
  V(PropagateError)      \
  V(CoalesceError)       \
  V(ListComprehension)   \
  V(Record)              \
  V(Spread)              \
  V(LoadLocal)           \
  V(StoreLocal)          \
  V(GetProperty)         \
  V(Index)               \
  V(Clone)               \
  V(StoreProperty)       \
  V(WildcardPattern)     \
  V(LiteralPattern)      \
  V(BindingPattern)      \
  V(VariantPattern)      \
  V(RangePattern)        \
  V(RecordPattern)       \
  V(Lambda)              \
  V(Fold)                \
  V(Perform)             \
  V(Resume)              \
  V(Cancel)              \
  V(With)                \
  V(Variant)             \
  V(Call)                \
  V(MathCall)            \
  V(CastColor)           \
  V(Cast)                \
  V(NewColor)            \
  V(Tuple)               \
  V(TuplePattern)        \
  V(SliceTuple)          \
  V(Assert)              \
  V(Defer)               \
  V(BenchmarkKeep)       \
  V(BenchmarkLoop)       \
  V(BenchmarkTimer)      \
  V(ChanNew)             \
  V(Send)                \
  V(Recv)                \
  V(Close)               \
  V(Select)              \
  V(SelectArm)           \
  V(StreamPipe)          \
  V(StreamFork)          \
  V(ChannelJoin)         \
  V(ChannelMerge)

class Expr;
// clang-format off
#define DECLARE_EXPR(Name) \
  class Name##Expr;
FOR_EACH_EXPR(DECLARE_EXPR)
#undef DECLARE_EXPR
// clang-format on

class ExprVisitor {
 protected:
  static inline constexpr auto Continue() -> VisitResult {
    return VisitResult::kContinue;
  }

  static inline constexpr auto Stop() -> VisitResult {
    return VisitResult::kStop;
  }

 public:
  ExprVisitor() = default;
  virtual ~ExprVisitor() = default;

  // clang-format off
#define DEFINE_VISIT(Name) \
  virtual auto Visit##Name(Name##Expr*) -> VisitResult = 0;
  FOR_EACH_EXPR(DEFINE_VISIT)
#undef DEFINE_VISIT
  // clang-format on
};

class BaseExprVisitor : public ExprVisitor {
 protected:
  BaseExprVisitor() = default;

 public:
  ~BaseExprVisitor() override = default;

  // clang-format off
#define DEFINE_VISIT(Name) \
   auto Visit##Name(Name##Expr*) -> VisitResult override { return Continue(); }

  FOR_EACH_EXPR(DEFINE_VISIT)
#undef DEFINE_VISIT
  // clang-format on
};

#define DECLARE_EXPR_TYPE(Name)                          \
 public:                                                 \
  auto GetName() const -> std::string_view override {    \
    return #Name;                                        \
  }                                                      \
  auto Accept(ExprVisitor* vis) -> VisitResult override; \
  auto As##Name() -> Name##Expr* override {              \
    return this;                                         \
  }

class Expr {
 protected:
  Expr() = default;

  virtual void SetChildAt(const uint64_t idx, Expr* value) {
    // do nothing
  }

 public:
  virtual ~Expr() = default;
  virtual auto GetName() const -> std::string_view = 0;

  virtual auto GetNumberOfChildren() const -> uint64_t {
    return 0;
  }

  virtual auto GetChildAt(const uint64_t idx) const -> Expr* {
    return nullptr;
  }

  virtual auto HasChildAt(const uint64_t idx) const -> bool {
    return false;
  }

  virtual auto HasChildren() const -> bool {
    return false;
  }

  virtual auto VisitChildren(ExprVisitor* vis) -> VisitResult {
    return VisitResult::kContinue;
  }

  virtual auto VisitChildren(const std::function<VisitResult(Expr*)> vis) -> VisitResult {
    return VisitResult::kContinue;
  }

  virtual auto Accept(ExprVisitor* vis) -> VisitResult = 0;
#define DEFINE_TYPE_CHECK(Name)            \
  virtual auto As##Name() -> Name##Expr* { \
    return nullptr;                        \
  }                                        \
  auto Is##Name() -> bool {                \
    return As##Name() != nullptr;          \
  }
  FOR_EACH_EXPR(DEFINE_TYPE_CHECK)
#undef DEFINE_TYPE_CHECK
};

using ExprList = std::vector<Expr*>;

template <const size_t NumberOfChildren>
class TemplateExpr : public Expr {
 private:
  std::array<Expr*, NumberOfChildren> children_{};

 protected:
  TemplateExpr() = default;

  void SetChildAt(const uint64_t idx, Expr* value) override {
    children_.at(idx) = value;
  }

 public:
  ~TemplateExpr() override = default;

  auto GetChildAt(const uint64_t idx) const -> Expr* override {
    if (idx >= children_.size())
      return nullptr;
    return children_.at(idx);
  }

  auto HasChildAt(const uint64_t idx) const -> bool override {
    return GetChildAt(idx) != nullptr;
  }

  auto HasChildren() const -> bool override {
    for (auto idx = 0; idx < NumberOfChildren; idx++) {
      if (HasChildAt(idx))
        return true;
    }
    return false;
  }

  auto GetNumberOfChildren() const -> uint64_t override {
    return NumberOfChildren;
  }

  auto VisitChildren(ExprVisitor* vis) -> VisitResult override {
    for (auto idx = 0; idx < NumberOfChildren; idx++) {
      const auto child = GetChildAt(idx);
      if (!child)
        continue;
      if (!children_[idx]->Accept(vis))
        return VisitResult::kStop;
    }
    return VisitResult::kContinue;
  }

  auto VisitChildren(const std::function<VisitResult(Expr*)> vis) -> VisitResult override {
    for (auto idx = 0; idx < NumberOfChildren; idx++) {
      if (!children_[idx])
        continue;
      if (!vis(children_[idx]))
        return VisitResult::kStop;
    }
    return VisitResult::kContinue;
  }
};

#define _HAS_NAMED_INPUT_LIST(Name, MultiName, Type, Member)    \
 public:                                                        \
  using Name##List = std::vector<Type*>;                        \
                                                                \
 private:                                                       \
  Name##List Member{};                                          \
                                                                \
 protected:                                                     \
  void Append##Name(Type* rhs) {                                \
    Member.push_back(rhs);                                      \
  }                                                             \
                                                                \
 public:                                                        \
  auto Get##MultiName() const -> const Name##List& {            \
    return Member;                                              \
  }                                                             \
  auto GetNumberOf##MultiName() const -> uint64_t {             \
    return Member.size();                                       \
  }                                                             \
  auto Has##MultiName() const -> bool {                         \
    return !Member.empty();                                     \
  }                                                             \
  auto Get##Name##At(const uint64_t idx) const -> Type* {       \
    if (idx >= Member.size())                                   \
      return nullptr;                                           \
    return Member.at(idx);                                      \
  }                                                             \
  inline auto Has##Name##At(const uint64_t idx) const -> bool { \
    return Get##Name##At(idx) != nullptr;                       \
  }                                                             \
  auto VisitAll##Name##s(ExprVisitor* vis) -> VisitResult {     \
    for (auto idx = 0; idx < Member.size(); idx++) {            \
      const auto child = Member.at(idx);                        \
      if (!child)                                               \
        continue;                                               \
      if (!child->Accept(vis))                                  \
        return false;                                           \
    }                                                           \
    return true;                                                \
  }

class DynamicTemplateExpr : public Expr {
  friend class ExprBuilder;

 private:
  ExprList children_{};

 protected:
  explicit DynamicTemplateExpr(const ExprList children = {}) :
    children_(std::move(children)) {}

  void Append(Expr* child) {
    children_.push_back(child);
  }

 public:
  ~DynamicTemplateExpr() override = default;

  auto GetChildren() const -> const ExprList& {
    return children_;
  }

  auto HasChildren() const -> bool override {
    return !children_.empty();
  }

  auto GetNumberOfChildren() -> const uint64_t {
    return children_.size();
  }

  auto GetChildAt(const uint64_t idx) const -> Expr* override {
    return children_[idx];
  }

  auto HasChildAt(const uint64_t idx) const -> bool override {
    return idx <= children_.size() && children_[idx] != nullptr;
  }

  auto GetLast() const -> Expr* {
    return children_.back();
  }

  auto VisitChildren(ExprVisitor* vis) -> VisitResult override {
    for (const auto& child : children_) {
      if (!child->Accept(vis))
        return VisitResult::kStop;
    }
    return VisitResult::kContinue;
  }

  auto VisitChildren(const std::function<VisitResult(Expr*)> vis) -> VisitResult override {
    for (const auto& child : children_) {
      if (!vis(child))
        return VisitResult::kStop;
    }
    return VisitResult::kContinue;
  }
};

#define _HAS_NAMED_INPUT(Name, Type, Position)                \
  static constexpr const auto k##Name##Pos = (Position);      \
                                                              \
 private:                                                     \
  inline void Set##Name(Type* rhs) {                          \
    return SetChildAt(k##Name##Pos, rhs);                     \
  }                                                           \
                                                              \
 public:                                                      \
  inline auto Get##Name() const -> Type* {                    \
    return reinterpret_cast<Type*>(GetChildAt(k##Name##Pos)); \
  }                                                           \
  inline auto Has##Name() const -> bool {                     \
    return Get##Name() != nullptr;                            \
  }

#define HAS_NAMED_INPUT(Name, Position)       _HAS_NAMED_INPUT(Name, Expr, Position)

#define HAS_NAMED_TYPED_INPUT(Name, Position) _HAS_NAMED_INPUT(Name, Name##Expr, Position)

class SeqExpr : public DynamicTemplateExpr {
 public:
  explicit SeqExpr(const ExprList children = {}) :
    DynamicTemplateExpr(std::move(children)) {}
  ~SeqExpr() override = default;

  DECLARE_EXPR_TYPE(Seq);

 public:
  static inline auto New(const ExprList children = {}) -> SeqExpr* {
    return new SeqExpr(std::move(children));
  }

  static inline auto New(Expr* child) -> SeqExpr* {
    return New(ExprList{child});
  }
};

class LiteralExpr : public Expr {
 private:
  Object* value_;

 public:
  explicit LiteralExpr(Object* value) :
    value_(value) {}
  ~LiteralExpr() override = default;

  auto GetValue() const -> Object* {
    return value_;
  }

  DECLARE_EXPR_TYPE(Literal);

 public:
  static inline auto New(Object* value) -> Expr* {
    return new LiteralExpr(value);
  }
};

class StorePropertyExpr : public TemplateExpr<1> {
 private:
  Property* property_;
  bool from_set_ = false;

  void SetProperty(Property* rhs) {
    property_ = rhs;
  }

 public:
  explicit StorePropertyExpr(Property* property, Expr* value = nullptr) {
    SetProperty(property);
    SetValue(value);
  }
  ~StorePropertyExpr() override = default;

  auto GetProperty() const -> Property* {
    return property_;
  }

  // Whether the value is a default that a `set` rule gave, not something written on the element.
  inline auto IsFromSet() const -> bool {
    return from_set_;
  }

  inline void SetFromSet() {
    from_set_ = true;
  }

  HAS_NAMED_INPUT(Value, 0);
  DECLARE_EXPR_TYPE(StoreProperty);

 public:
  static inline auto New(Property* property, Expr* value) -> StorePropertyExpr* {
    return new StorePropertyExpr(property, value);
  }
};

// `object[index]`: the element of a Seq. An index that is out of range panics when the program runs.
class IndexExpr : public TemplateExpr<2> {
 public:
  IndexExpr(Expr* object, Expr* index) {
    SetObject(object);
    SetIndex(index);
  }
  ~IndexExpr() override = default;

  HAS_NAMED_INPUT(Object, 0);
  HAS_NAMED_INPUT(Index, 1);
  DECLARE_EXPR_TYPE(Index);

 public:
  static inline auto New(Expr* object, Expr* index) -> Expr* {
    return new IndexExpr(object, index);
  }
};

class GetPropertyExpr : public TemplateExpr<1> {
  static constexpr const auto kInstancePos = 0;

 private:
  Property* property_;
  bool safe_access_;

  inline void SetInstance(Expr* rhs) {
    return SetChildAt(kInstancePos, rhs);
  }

 public:
  GetPropertyExpr(Expr* instance, Property* property, const bool safe_access) :
    property_(property),
    safe_access_(safe_access) {
    SetInstance(instance);
  }
  ~GetPropertyExpr() override = default;

  auto GetProperty() const -> Property* {
    return property_;
  }

  inline auto GetInstance() const -> Expr* {
    return GetChildAt(kInstancePos);
  }

  auto IsSafeAccess() const -> bool {
    return safe_access_;
  }

  DECLARE_EXPR_TYPE(GetProperty);

 public:
  static inline auto New(Expr* instance, Property* property, const bool safe_access = false) -> Expr* {
    return new GetPropertyExpr(instance, property, safe_access);
  }
};

class LoadLocalExpr : public Expr {
 private:
  LocalVariable* local_;

 public:
  LoadLocalExpr(LocalVariable* local) :
    local_(local) {}
  ~LoadLocalExpr() override = default;

  auto GetLocal() const -> LocalVariable* {
    return local_;
  }

  DECLARE_EXPR_TYPE(LoadLocal);

 public:
  static inline auto New(LocalVariable* local) -> Expr* {
    return new LoadLocalExpr(local);
  }
};

class StoreLocalExpr : public TemplateExpr<1> {
 private:
  LocalVariable* local_;
  TypeExpr* annotation_ = nullptr;  // `let x: Number = ...`
  DirectiveList directives_{};

  inline void SetLocal(LocalVariable* local) {
    local_ = local;
  }

 public:
  StoreLocalExpr(LocalVariable* local, Expr* value) {
    SetLocal(local);
    SetValue(value);
  }
  ~StoreLocalExpr() override = default;

  auto GetLocal() const -> LocalVariable* {
    return local_;
  }

  auto GetAnnotation() const -> TypeExpr* {
    return annotation_;
  }

  void SetAnnotation(TypeExpr* rhs) {
    annotation_ = rhs;
  }

  auto GetDirectives() const -> const DirectiveList& {
    return directives_;
  }

  void SetDirectives(const DirectiveList rhs) {
    directives_ = std::move(rhs);
  }

  HAS_NAMED_INPUT(Value, 0);
  DECLARE_EXPR_TYPE(StoreLocal);

 public:
  static inline auto New(LocalVariable* local, Expr* value) -> StoreLocalExpr* {
    return new StoreLocalExpr(local, value);
  }
};

class UnaryExpr : public TemplateExpr<1> {
 private:
  UnaryOp op_;

 public:
  UnaryExpr(const UnaryOp op, Expr* value) :
    op_(op) {
    SetChildAt(kValuePos, value);
  }
  ~UnaryExpr() override = default;

  auto GetOp() const -> UnaryOp {
    return op_;
  }

#define DEFINE_OP_CHECK(Name)            \
  inline auto Is##Name() const -> bool { \
    return GetOp() == UnaryOp::k##Name;  \
  }
  FOR_EACH_UNARY_OP(DEFINE_OP_CHECK)
#undef DEFINE_OP_CHECK

  HAS_NAMED_INPUT(Value, 0);
  DECLARE_EXPR_TYPE(Unary);

 public:
  static inline auto New(const UnaryOp op, Expr* value) -> Expr* {
    return new UnaryExpr(op, value);
  }

#define DEFINE_NEW(Name)                               \
  static inline auto New##Name(Expr* value) -> Expr* { \
    return New(UnaryOp::k##Name, value);               \
  }
  FOR_EACH_UNARY_OP(DEFINE_NEW)
#undef DEFINE_NEW
};

class BinaryExpr : public TemplateExpr<2> {
 private:
  BinaryOp op_;

 public:
  BinaryExpr(const BinaryOp op, Expr* left, Expr* right) :
    op_(op) {
    SetLeft(left);
    SetRight(right);
  }
  ~BinaryExpr() override = default;

  auto GetOp() const -> BinaryOp {
    return op_;
  }

#define DEFINE_OP_CHECK(Name)            \
  inline auto Is##Name() const -> bool { \
    return GetOp() == BinaryOp::k##Name; \
  }

  FOR_EACH_BINARY_OP(DEFINE_OP_CHECK)
#undef DEFINE_OP_CHECK

  HAS_NAMED_INPUT(Left, 0);
  HAS_NAMED_INPUT(Right, 1);
  DECLARE_EXPR_TYPE(Binary);

 public:
  static inline auto New(const BinaryOp op, Expr* lhs, Expr* rhs) -> Expr* {
    return new BinaryExpr(op, lhs, rhs);
  }

#define DEFINE_NEW(Name)                                        \
  static inline auto New##Name(Expr* lhs, Expr* rhs) -> Expr* { \
    return New(BinaryOp::k##Name, lhs, rhs);                    \
  }
  FOR_EACH_BINARY_OP(DEFINE_NEW)
#undef DEFINE_NEW
};

class SpreadExpr : public TemplateExpr<1> {
 public:
  explicit SpreadExpr(Expr* value) {
    SetValue(value);
  }
  ~SpreadExpr() override = default;

  HAS_NAMED_INPUT(Value, 0);
  DECLARE_EXPR_TYPE(Spread);

 public:
  static inline auto New(Expr* value) -> Expr* {
    return new SpreadExpr(value);
  }
};

class IfExpr : public TemplateExpr<3> {
 public:
  IfExpr(Expr* condition, Expr* then_expr, Expr* else_expr) {
    SetCondition(condition);
    SetThen(then_expr);
    SetElse(else_expr);
  }
  ~IfExpr() override = default;

  HAS_NAMED_INPUT(Condition, 0);
  HAS_NAMED_INPUT(Then, 1);  // TODO(@s0cks): convert to SeqExpr
  HAS_NAMED_INPUT(Else, 2);  // TODO(@s0cks): convert to SeqExpr
  DECLARE_EXPR_TYPE(If);

 public:
  static inline auto New(Expr* condition, Expr* then_expr, Expr* else_expr = nullptr) -> Expr* {
    return new IfExpr(condition, then_expr, else_expr);
  }
};

class CastColorExpr : public TemplateExpr<1> {
 private:
  ColorModel target_;

 public:
  CastColorExpr(const ColorModel target, Expr* value) :
    target_(target) {
    SetValue(value);
  }
  ~CastColorExpr() override = default;

  auto GetTarget() const -> ColorModel {
    return target_;
  }

  HAS_NAMED_INPUT(Value, 0);
  DECLARE_EXPR_TYPE(CastColor);

 public:
  static inline auto New(const ColorModel target, Expr* value) -> CastColorExpr* {
    return new CastColorExpr(target, value);
  }
};

class NewColorExpr : public TemplateExpr<4> {
 private:
  ColorModel model_;

 public:
  NewColorExpr(const ColorModel model, Expr* c0, Expr* c1, Expr* c2, Expr* alpha) :
    model_(model) {
    SetC0(c0);
    SetC1(c1);
    SetC2(c2);
    SetAlpha(alpha);
  }
  ~NewColorExpr() override = default;

  auto GetModel() const -> ColorModel {
    return model_;
  }

#define DEFINE_MODEL_CHECK(Name)              \
  inline auto Is##Name() const -> bool {      \
    return GetModel() == ColorModel::k##Name; \
  }

  FOR_EACH_COLOR_MODEL(DEFINE_MODEL_CHECK);
#undef DEFINE_MODEL_CHECK

  HAS_NAMED_INPUT(C0, 0);
  HAS_NAMED_INPUT(C1, 1);
  HAS_NAMED_INPUT(C2, 2);
  HAS_NAMED_INPUT(Alpha, 3);
  DECLARE_EXPR_TYPE(NewColor);

 public:
  static inline auto New(const ColorModel model, Expr* c0, Expr* c1, Expr* c2, Expr* alpha = nullptr) -> NewColorExpr* {
    return new NewColorExpr(model, c0, c1, c2, alpha);
  }
};

class PipelineExpr : public DynamicTemplateExpr {
 public:
  PipelineExpr(const ExprList children) :
    DynamicTemplateExpr(std::move(children)) {}
  ~PipelineExpr() override = default;

  DECLARE_EXPR_TYPE(Pipeline);
};

class PatternExpr : public Expr {
 protected:
  PatternExpr() = default;

 public:
  ~PatternExpr() override = default;
};

template <const uint64_t NumberOfChildren>
class TemplatePatternExpr : public PatternExpr {
 private:
  Expr* children_[NumberOfChildren];

 protected:
  TemplatePatternExpr() = default;

  void SetChildAt(const uint64_t idx, Expr* value) override {
    children_[idx] = value;
  }

 public:
  ~TemplatePatternExpr() override = default;

  auto GetChildAt(const uint64_t idx) const -> Expr* override {
    return children_[idx];
  }

  auto HasChildAt(const uint64_t idx) const -> bool override {
    return children_[idx] != nullptr;
  }

  auto HasChildren() const -> bool override {
    for (auto idx = 0; idx < NumberOfChildren; idx++) {
      if (HasChildAt(idx))
        return true;
    }
    return false;
  }

  auto GetNumberOfChildren() const -> uint64_t override {
    return NumberOfChildren;
  }

  auto VisitChildren(ExprVisitor* vis) -> VisitResult override {
    for (auto idx = 0; idx < NumberOfChildren; idx++) {
      if (!children_[idx])
        continue;

      if (!children_[idx]->Accept(vis))
        return false;
    }

    return true;
  }

  auto VisitChildren(const std::function<VisitResult(Expr*)> vis) -> VisitResult override {
    for (auto idx = 0; idx < NumberOfChildren; idx++) {
      if (!children_[idx])
        continue;

      if (!vis(children_[idx]))
        return false;
    }

    return true;
  }
};

class WildcardPatternExpr : public PatternExpr {
 public:
  WildcardPatternExpr() = default;
  ~WildcardPatternExpr() override = default;

  DECLARE_EXPR_TYPE(WildcardPattern);

 public:
  static inline auto New() -> PatternExpr* {
    return new WildcardPatternExpr();
  }
};

class LiteralPatternExpr : public TemplatePatternExpr<1> {
 public:
  explicit LiteralPatternExpr(LiteralExpr* value) {
    SetLiteral(value);
  }
  ~LiteralPatternExpr() override = default;

  HAS_NAMED_TYPED_INPUT(Literal, 0);
  DECLARE_EXPR_TYPE(LiteralPattern);

 public:
  static inline auto New(LiteralExpr* value) -> PatternExpr* {
    return new LiteralPatternExpr(value);
  }
};

// `name` in a match arm: matches anything and binds it for the arm body.
class BindingPatternExpr : public PatternExpr {
 private:
  LocalVariable* local_;

 public:
  explicit BindingPatternExpr(LocalVariable* local) :
    local_(local) {}
  ~BindingPatternExpr() override = default;

  auto GetLocal() const -> LocalVariable* {
    return local_;
  }

  DECLARE_EXPR_TYPE(BindingPattern);

 public:
  static inline auto New(LocalVariable* local) -> PatternExpr* {
    return new BindingPatternExpr(local);
  }
};

// `Click(position)`, `Tick`, `Some(Pair(a, b))`. The payload pattern is optional.
class VariantPatternExpr : public TemplatePatternExpr<1> {
 private:
  std::string name_;

 public:
  VariantPatternExpr(const std::string name, PatternExpr* payload) :
    name_(std::move(name)) {
    SetPayload(payload);
  }
  ~VariantPatternExpr() override = default;

  auto GetVariantName() const -> const std::string& {
    return name_;
  }

  _HAS_NAMED_INPUT(Payload, PatternExpr, 0);
  DECLARE_EXPR_TYPE(VariantPattern);

 public:
  static inline auto New(const std::string name, PatternExpr* payload = nullptr) -> PatternExpr* {
    return new VariantPatternExpr(std::move(name), payload);
  }
};

// `0..10`, `0..=9`, `..0`, `100..`: matches a number between the ends. Either end can be left open.
class RangePatternExpr : public TemplatePatternExpr<2> {
 private:
  bool inclusive_;

 public:
  RangePatternExpr(LiteralExpr* begin, LiteralExpr* end, const bool inclusive) :
    inclusive_(inclusive) {
    SetBegin(begin);
    SetEnd(end);
  }
  ~RangePatternExpr() override = default;

  // whether the end itself matches
  auto IsInclusive() const -> bool {
    return inclusive_;
  }

  _HAS_NAMED_INPUT(Begin, LiteralExpr, 0);
  _HAS_NAMED_INPUT(End, LiteralExpr, 1);
  DECLARE_EXPR_TYPE(RangePattern);

 public:
  static inline auto New(LiteralExpr* begin, LiteralExpr* end, const bool inclusive) -> PatternExpr* {
    return new RangePatternExpr(begin, end, inclusive);
  }
};

// `{ x, y: 0 }`: matches a record whose fields match the patterns. Other fields are ignored.
class RecordPatternExpr : public PatternExpr {
 public:
  struct Field {
    Property* property;
    PatternExpr* pattern;
  };
  using FieldList = std::vector<Field>;

 private:
  FieldList fields_;

 public:
  explicit RecordPatternExpr(FieldList fields) :
    fields_(std::move(fields)) {}
  ~RecordPatternExpr() override = default;

  auto GetFields() const -> const FieldList& {
    return fields_;
  }

  // the patterns of the fields are the children
  auto GetNumberOfChildren() const -> uint64_t override {
    return fields_.size();
  }

  auto GetChildAt(const uint64_t idx) const -> Expr* override {
    return fields_[idx].pattern;
  }

  auto HasChildAt(const uint64_t idx) const -> bool override {
    return idx < fields_.size() && fields_[idx].pattern != nullptr;
  }

  auto HasChildren() const -> bool override {
    return !fields_.empty();
  }

  auto VisitChildren(ExprVisitor* vis) -> VisitResult override {
    for (const auto& field : fields_) {
      if (!field.pattern->Accept(vis))
        return false;
    }
    return true;
  }

  auto VisitChildren(const std::function<VisitResult(Expr*)> vis) -> VisitResult override {
    for (const auto& field : fields_) {
      if (!vis(field.pattern))
        return false;
    }
    return true;
  }

  DECLARE_EXPR_TYPE(RecordPattern);

 public:
  static inline auto New(FieldList fields) -> PatternExpr* {
    return new RecordPatternExpr(std::move(fields));
  }
};

// `pattern => body`, or `pattern if guard => body`: the arm is only taken when the guard holds.
class CaseExpr : public TemplateExpr<3> {
 public:
  CaseExpr(PatternExpr* pattern, Expr* body, Expr* guard = nullptr) {
    SetPattern(pattern);
    SetBody(body);
    SetGuard(guard);
  }
  ~CaseExpr() override = default;

  HAS_NAMED_TYPED_INPUT(Pattern, 0);
  HAS_NAMED_INPUT(Body, 1);
  HAS_NAMED_INPUT(Guard, 2);
  DECLARE_EXPR_TYPE(Case);

 public:
  static inline auto New(PatternExpr* pattern, Expr* body, Expr* guard = nullptr) -> Expr* {
    return new CaseExpr(pattern, body, guard);
  }
};

using CaseList = std::vector<CaseExpr*>;

class MatchExpr : public TemplateExpr<2> {
  friend class ExprBuilder;
  friend class MatchExprBuilder;

 public:
  explicit MatchExpr(Expr* subject) {
    SetSubject(subject);
  }
  explicit MatchExpr(Expr* subject, const CaseList cases) :
    cases_(std::move(cases)) {
    SetSubject(subject);
  }
  ~MatchExpr() override = default;

  HAS_NAMED_INPUT(Subject, 0);
  HAS_NAMED_INPUT(Wildcard, 1);
  _HAS_NAMED_INPUT_LIST(Case, Cases, CaseExpr, cases_);
  DECLARE_EXPR_TYPE(Match);

 public:
  static inline auto New(Expr* subject) -> Expr* {
    return new MatchExpr(subject);
  }

  static inline auto New(Expr* subject, const CaseList cases) -> Expr* {
    return new MatchExpr(subject, std::move(cases));
  }
};

class ListExpr : public DynamicTemplateExpr {
 public:
  explicit ListExpr(const ExprList children) :
    DynamicTemplateExpr(std::move(children)) {}
  ~ListExpr() override = default;

  DECLARE_EXPR_TYPE(List);

 public:
  static inline auto New(const ExprList children) -> Expr* {
    return new ListExpr(std::move(children));
  }
};

class ListComprehensionExpr : public TemplateExpr<3> {
 private:
  LocalVariable* local_;
  LocalVariable* index_;
  std::string binding_{};

  inline void SetBinding(const std::string value) {
    binding_ = std::move(value);
  }

 public:
  // `local` is the loop variable: it is visible to the clause and the body. It is null when the loop skips
  // the element (`for i in xs`). `index`, when there is one, is the position of the element.
  ListComprehensionExpr(Expr* iterable, Expr* body, LocalVariable* local, const std::string binding,
                        Expr* clause = nullptr, LocalVariable* index = nullptr) :
    local_(local),
    index_(index) {
    SetIterable(iterable);
    SetBinding(std::move(binding));
    SetBody(body);
    SetClause(clause);
  }
  ~ListComprehensionExpr() override = default;

  auto GetLocal() const -> LocalVariable* {
    return local_;
  }

  auto GetIndex() const -> LocalVariable* {
    return index_;
  }

  auto GetBinding() const -> const std::string& {
    return binding_;
  }

  HAS_NAMED_INPUT(Iterable, 0);
  HAS_NAMED_INPUT(Body, 1);
  HAS_NAMED_INPUT(Clause, 2);
  DECLARE_EXPR_TYPE(ListComprehension);

 public:
  static inline auto New(Expr* iterable, Expr* body, LocalVariable* local, const std::string binding,
                         Expr* clause = nullptr, LocalVariable* index = nullptr) -> Expr* {
    return new ListComprehensionExpr(iterable, body, local, std::move(binding), clause, index);
  }
};

// `(x, y) => x + y`
class LambdaExpr : public TemplateExpr<1> {
 public:
  using ParamList = std::vector<LocalVariable*>;

 private:
  ParamList params_;

 public:
  LambdaExpr(const ParamList params, Expr* body) :
    params_(std::move(params)) {
    SetBody(body);
  }
  ~LambdaExpr() override = default;

  auto GetParams() const -> const ParamList& {
    return params_;
  }

  auto GetNumberOfParams() const -> uint64_t {
    return params_.size();
  }

  HAS_NAMED_INPUT(Body, 0);
  DECLARE_EXPR_TYPE(Lambda);

 public:
  static inline auto New(const ParamList params, Expr* body) -> Expr* {
    return new LambdaExpr(std::move(params), body);
  }
};

// `for item in items [if guard] fold acc = initial => body`
class FoldExpr : public TemplateExpr<4> {
 private:
  LocalVariable* binding_;
  LocalVariable* accumulator_;
  LocalVariable* index_;

 public:
  // `binding` is null when the loop skips the element; `index`, when there is one, is its position.
  FoldExpr(Expr* iterable, LocalVariable* binding, LocalVariable* accumulator, Expr* initial, Expr* body,
           Expr* clause = nullptr, LocalVariable* index = nullptr) :
    binding_(binding),
    accumulator_(accumulator),
    index_(index) {
    SetIterable(iterable);
    SetInitial(initial);
    SetBody(body);
    SetClause(clause);
  }
  ~FoldExpr() override = default;

  auto GetBinding() const -> LocalVariable* {
    return binding_;
  }

  auto GetAccumulator() const -> LocalVariable* {
    return accumulator_;
  }

  auto GetIndex() const -> LocalVariable* {
    return index_;
  }

  HAS_NAMED_INPUT(Iterable, 0);
  HAS_NAMED_INPUT(Initial, 1);
  HAS_NAMED_INPUT(Body, 2);
  HAS_NAMED_INPUT(Clause, 3);
  DECLARE_EXPR_TYPE(Fold);

 public:
  static inline auto New(Expr* iterable, LocalVariable* binding, LocalVariable* accumulator, Expr* initial, Expr* body,
                         Expr* clause = nullptr, LocalVariable* index = nullptr) -> Expr* {
    return new FoldExpr(iterable, binding, accumulator, initial, body, clause, index);
  }
};

// Constructs a variant: `Tick`, or `Click({ x: 1, y: 2, })` with a payload.
class VariantExpr : public TemplateExpr<1> {
 private:
  std::string name_;

 public:
  VariantExpr(const std::string name, Expr* payload) :
    name_(std::move(name)) {
    SetPayload(payload);
  }
  ~VariantExpr() override = default;

  auto GetVariantName() const -> const std::string& {
    return name_;
  }

  HAS_NAMED_INPUT(Payload, 0);
  DECLARE_EXPR_TYPE(Variant);

 public:
  static inline auto New(const std::string name, Expr* payload = nullptr) -> Expr* {
    return new VariantExpr(std::move(name), payload);
  }
};

class NodeExpr : public DynamicTemplateExpr {
  _HAS_NAMED_INPUT_LIST(Property, Properties, StorePropertyExpr, properties_);

 public:
  enum Kind {
#define DEFINE_KIND(Name, Tag) k##Name,
    FOR_EACH_ELEMENT_NODE(DEFINE_KIND)
#undef DEFINE_KIND
  };

  static inline auto ToString(const Kind& rhs) -> std::string_view {
    switch (rhs) {
#define DEFINE_CHECK(Name, Tag) \
  case Kind::k##Name:           \
    return #Name;
      FOR_EACH_ELEMENT_NODE(DEFINE_CHECK)
#undef DEFINE_CHECK
      default:
        return "Unknown";
    }
  }

  friend auto operator<<(std::ostream& stream, const Kind rhs) -> std::ostream& {
    return stream << ToString(rhs);
  }

 private:
  Kind kind_;
  DirectiveList directives_{};
  // `#button(:my-button)`: what the element is called, or empty
  std::string id_{};

 public:
  explicit NodeExpr(const Kind kind, const PropertyList properties) :
    DynamicTemplateExpr(),
    kind_(kind),
    properties_(std::move(properties)) {
    PropertyList props;
  }
  ~NodeExpr() override = default;

  auto GetKind() const -> Kind {
    return kind_;
  }

  auto GetDirectives() const -> const DirectiveList& {
    return directives_;
  }

  void SetDirectives(const DirectiveList rhs) {
    directives_ = std::move(rhs);
  }

  auto GetId() const -> const std::string& {
    return id_;
  }

  auto HasId() const -> bool {
    return !id_.empty();
  }

  void SetId(std::string rhs) {
    id_ = std::move(rhs);
  }

#define DEFINE_TYPE_CHECK(Name, Tag)     \
  inline auto Is##Name() const -> bool { \
    return GetKind() == Kind::k##Name;   \
  }
  FOR_EACH_ELEMENT_NODE(DEFINE_TYPE_CHECK)
#undef DEFINE_TYPE_CHECK

  DECLARE_EXPR_TYPE(Node);

 public:
  static inline auto New(const Kind kind, const PropertyList properties = {}) -> Expr* {
    return new NodeExpr(kind, std::move(properties));
  }

#define DEFINE_NEW(Name, Tag)                                                 \
  static inline auto New##Name(const PropertyList properties = {}) -> Expr* { \
    return New(Kind::k##Name, std::move(properties));                         \
  }
  FOR_EACH_ELEMENT_NODE(DEFINE_NEW)
#undef DEFINE_NEW

  static inline auto ParseKind(const std::string& rhs) -> std::optional<Kind> {
    const auto kind = dom::FindKind(rhs);
    if (!kind || !dom::IsElement(*kind))
      return std::nullopt;

    switch (*kind) {
#define DEFINE_CASE(Name, Tag) \
  case dom::Kind::k##Name:     \
    return NodeExpr::Kind::k##Name;
      FOR_EACH_ELEMENT_NODE(DEFINE_CASE)
#undef DEFINE_CASE
      default:
        return std::nullopt;
    }
  }
};

class RecordExpr : public Expr {
  _HAS_NAMED_INPUT_LIST(Property, Properties, StorePropertyExpr, properties_);

 public:
  using SpreadList = std::vector<SpreadExpr*>;

 private:
  SpreadList spreads_{};
  ExprList entries_{};  // spreads and properties in source order

  inline void SetSpreadAt(const uint64_t idx, SpreadExpr* value) {
    spreads_[idx] = value;
  }

 public:
  RecordExpr(const SpreadList spreads, const PropertyList properties) :
    Expr(),
    spreads_(std::move(spreads)),
    properties_(std::move(properties)) {}
  ~RecordExpr() override = default;

  auto GetSpreads() const -> const SpreadList& {
    return spreads_;
  }

  // Spreads and properties interleaved as written. Later entries override
  // earlier ones, so the order is meaningful: `{ ...a, x: 1 }` != `{ x: 1, ...a }`.
  auto GetEntries() const -> const ExprList& {
    return entries_;
  }

  auto GetNumberOfSpreads() const -> uint64_t {
    return spreads_.size();
  }

  auto GetSpreadAt(const uint64_t idx) const -> SpreadExpr* {
    return spreads_[idx];
  }

  auto HasSpreadAt(const uint64_t idx) const -> bool {
    return idx < spreads_.size() && spreads_[idx] != nullptr;
  }

  auto GetNumberOfChildren() const -> uint64_t override {
    return GetNumberOfSpreads() + GetNumberOfProperties();
  }

  auto GetChildAt(const uint64_t idx) const -> Expr* override {
    if (idx > GetNumberOfSpreads())
      return GetPropertyAt(idx - GetNumberOfSpreads());
    return GetSpreadAt(idx);
  }

  auto HasChildren() const -> bool override {
    return !spreads_.empty() && !properties_.empty();
  }

  auto HasChildAt(const uint64_t idx) const -> bool override {
    return GetChildAt(idx) != nullptr;
  }

  auto VisitSpreads(ExprVisitor* vis) -> bool;
  auto VisitSpreads(const std::function<bool(Expr*)> vis) -> bool;
  auto VisitProperties(const std::function<bool(Expr*)> vis) -> bool;
  auto VisitChildren(ExprVisitor* vis) -> VisitResult override;
  auto VisitChildren(const std::function<VisitResult(Expr*)> vis) -> VisitResult override;

  DECLARE_EXPR_TYPE(Record);

 public:
  static inline auto New(const SpreadList spreads, const PropertyList properties) -> Expr* {
    return new RecordExpr(std::move(spreads), std::move(properties));
  }

  static inline auto NewOrdered(const ExprList entries) -> Expr* {
    SpreadList spreads{};
    PropertyList properties{};
    for (const auto entry : entries) {
      if (const auto spread = entry->AsSpread())
        spreads.push_back(spread);
      else if (const auto property = entry->AsStoreProperty())
        properties.push_back(property);
    }
    const auto result = new RecordExpr(std::move(spreads), std::move(properties));
    result->entries_ = std::move(entries);
    return result;
  }
};

// What one entry of a `set` rule says: every #element of this kind that doesn't give `property` has `value`.
struct SetRuleEntry {
  NodeExpr::Kind kind;
  std::string property;
  Expr* value;
};
using SetRuleEntries = std::vector<SetRuleEntry>;

class CallExpr : public TemplateExpr<1> {
 private:
  ExprList args_{};
  // The `set` rules in force where this is called, outermost first. A helper that returns a node is built where it
  // is called, and these cascade into it: they are defaults for its elements, below what they and the helper's own
  // rules give.
  SetRuleEntries inherited_rules_{};

  inline void SetArgAt(const uint64_t idx, Expr* value) {
    args_.at(idx) = value;
  }

 public:
  explicit CallExpr(Expr* target, const ExprList args) :
    args_(std::move(args)) {
    SetTarget(target);
  }
  ~CallExpr() override = default;

  auto GetArgs() const -> const ExprList& {
    return args_;
  }

  auto GetNumberOfArgs() const -> uint64_t {
    return args_.size();
  }

  auto GetInheritedRules() const -> const SetRuleEntries& {
    return inherited_rules_;
  }

  void SetInheritedRules(SetRuleEntries rules) {
    inherited_rules_ = std::move(rules);
  }

  auto GetArgAt(const uint64_t idx) const -> Expr* {
    return args_.at(idx);
  }

  auto HasArgAt(const uint64_t idx) const -> bool {
    return GetArgAt(idx) != nullptr;
  }

  auto GetNumberOfChildren() const -> uint64_t override {
    return 1 + GetNumberOfArgs();
  }

  auto GetChildAt(const uint64_t idx) const -> Expr* override {
    if (idx == 0)
      return TemplateExpr<1>::GetChildAt(0);
    return GetArgAt(idx - 1);
  }

  auto VisitChildren(ExprVisitor* vis) -> VisitResult override;

  HAS_NAMED_INPUT(Target, 0);
  DECLARE_EXPR_TYPE(Call);

 public:
  static inline auto New(Expr* target, const ExprList args = {}) -> Expr* {
    return new CallExpr(target, std::move(args));
  }
};

class MathCallExpr : public TemplateExpr<1> {
 private:
  MathOp op_;
  ExprList args_{};

  inline void SetArgAt(const uint64_t idx, Expr* value) {
    args_.at(idx) = value;
  }

 public:
  explicit MathCallExpr(MathOp op, const ExprList args) :
    op_(op),
    args_(std::move(args)) {}
  ~MathCallExpr() override = default;

  auto GetOp() const -> MathOp {
    return op_;
  }

  auto GetArgs() const -> const ExprList& {
    return args_;
  }

  auto GetNumberOfArgs() const -> uint64_t {
    return args_.size();
  }

  auto GetArgAt(const uint64_t idx) const -> Expr* {
    return args_.at(idx);
  }

  auto HasArgAt(const uint64_t idx) const -> bool {
    return GetArgAt(idx) != nullptr;
  }

  auto GetNumberOfChildren() const -> uint64_t override {
    return GetNumberOfArgs();
  }

  auto GetChildAt(const uint64_t idx) const -> Expr* override {
    return GetArgAt(idx);
  }

  auto VisitChildren(ExprVisitor* vis) -> VisitResult override;

  HAS_NAMED_INPUT(Target, 0);
  DECLARE_EXPR_TYPE(MathCall);

 public:
  static inline auto New(MathOp op, const ExprList args = {}) -> Expr* {
    return new MathCallExpr(op, std::move(args));
  }
};

class AssertExpr : public TemplateExpr<2> {
 private:
  std::string file_;
  uint32_t line_;
  uint32_t column_;
  uint32_t length_ = 0;
  bool fail_fast_;

 public:
  AssertExpr(Expr* cond, Expr* message) {
    SetCond(cond);
    if (message)
      SetMessage(message);
  }
  ~AssertExpr() override = default;

  auto GetFile() const -> std::string_view {
    return file_;
  }

  auto SetFile(const std::string rhs) {
    file_ = rhs;
  }

  auto GetLine() const -> uint32_t {
    return line_;
  }

  void SetLine(const uint32_t rhs) {
    line_ = rhs;
  }

  auto GetColumn() const -> uint32_t {
    return column_;
  }

  // how many bytes of source the assertion is, `assert(` to `)`, for what is underlined when it fails
  auto GetLength() const -> uint32_t {
    return length_;
  }

  void SetLength(const uint32_t rhs) {
    length_ = rhs;
  }

  void SetColumn(const uint32_t rhs) {
    column_ = rhs;
  }

  auto ShouldFailFast() const -> bool {
    return fail_fast_;
  }

  void SetFailFast(const bool rhs) {
    fail_fast_ = rhs;
  }

  HAS_NAMED_INPUT(Cond, 0);
  HAS_NAMED_INPUT(Message, 1);
  DECLARE_EXPR_TYPE(Assert);

 public:
  static inline auto New(Expr* cond, Expr* message) -> AssertExpr* {
    return new AssertExpr(cond, message);
  }
};

class TupleExpr : public DynamicTemplateExpr {
 public:
  explicit TupleExpr(const ExprList children) :
    DynamicTemplateExpr(std::move(children)) {}
  ~TupleExpr() override = default;

  DECLARE_EXPR_TYPE(Tuple);

 public:
  static inline auto New(const ExprList children) -> Expr* {
    return new TupleExpr(std::move(children));
  }
};

class TuplePatternExpr : public PatternExpr {
 public:
  using ElementList = std::vector<PatternExpr*>;

 private:
  ElementList elements_{};
  int64_t rest_index_ = -1;
  LocalVariable* rest_ = nullptr;

 public:
  explicit TuplePatternExpr(ElementList elements) :
    elements_(std::move(elements)) {}
  ~TuplePatternExpr() override = default;

  void SetRest(int64_t idx, LocalVariable* local) {
    rest_index_ = idx;
    rest_ = local;
  }

  auto GetRestIndex() const -> uint64_t {
    return rest_index_;
  }

  auto GetRestLocal() const -> LocalVariable* {
    return rest_;
  }

  auto GetElements() const -> const ElementList& {
    return elements_;
  }

  auto GetNumberOfChildren() const -> uint64_t override {
    return elements_.size();
  }

  auto GetChildAt(const uint64_t idx) const -> Expr* override {
    return elements_[idx];
  }

  auto HasChildAt(const uint64_t idx) const -> bool override {
    return idx < elements_.size() && elements_[idx] != nullptr;
  }

  auto HasChildren() const -> bool override {
    return !elements_.empty();
  }

  auto VisitChildren(ExprVisitor* vis) -> VisitResult override {
    for (const auto& elem : elements_) {
      if (!elem->Accept(vis))
        return VisitResult::kStop;
    }
    return VisitResult::kContinue;
  }

  auto VisitChildren(const std::function<VisitResult(Expr*)> vis) -> VisitResult override {
    for (const auto& elem : elements_) {
      if (!vis(elem))
        return VisitResult::kStop;
    }

    return VisitResult::kContinue;
  }

  DECLARE_EXPR_TYPE(TuplePattern);

 public:
  static inline auto New(ElementList elements) -> PatternExpr* {
    return new TuplePatternExpr(std::move(elements));
  }
};

class SliceTupleExpr : public TemplateExpr<1> {
 private:
  uint64_t prefix_;
  uint64_t suffix_;

 public:
  SliceTupleExpr(Expr* value, const uint64_t prefix, const uint64_t suffix) :
    prefix_(prefix),
    suffix_(suffix) {
    SetValue(value);
  }
  ~SliceTupleExpr() override = default;

  auto GetPrefix() const -> uint64_t {
    return prefix_;
  }

  auto GetSuffix() const -> uint64_t {
    return suffix_;
  }

  HAS_NAMED_INPUT(Value, 0);
  DECLARE_EXPR_TYPE(SliceTuple);

 public:
  static inline auto New(Expr* value, const uint64_t prefix, const uint64_t suffix) -> SliceTupleExpr* {
    return new SliceTupleExpr(value, prefix, suffix);
  }
};

class BenchmarkKeepExpr : public TemplateExpr<1> {
 public:
  BenchmarkKeepExpr(Expr* value) {
    SetValue(value);
  }
  ~BenchmarkKeepExpr() override = default;

  HAS_NAMED_INPUT(Value, 0);
  DECLARE_EXPR_TYPE(BenchmarkKeep);

 public:
  static inline auto New(Expr* value) -> BenchmarkKeepExpr* {
    return new BenchmarkKeepExpr(value);
  }
};

class BenchmarkLoopExpr : public TemplateExpr<2> {
 private:
  LocalVariable* local_;

 public:
  BenchmarkLoopExpr(Expr* state, LocalVariable* local, Expr* body) :
    local_(local) {
    SetState(state);
    SetBody(body);
  }
  ~BenchmarkLoopExpr() override = default;

  auto GetLocal() const -> LocalVariable* {
    return local_;
  }

  inline auto HasLocal() const -> bool {
    return GetLocal() != nullptr;
  }

  void SetLocal(LocalVariable* rhs) {
    local_ = rhs;
  }

  HAS_NAMED_INPUT(State, 0);
  HAS_NAMED_INPUT(Body, 1);
  DECLARE_EXPR_TYPE(BenchmarkLoop);

 public:
  static inline auto New(Expr* state, LocalVariable* local, Expr* body) -> BenchmarkLoopExpr* {
    return new BenchmarkLoopExpr(state, local, body);
  }
};

class BenchmarkTimerExpr : public TemplateExpr<1> {
 private:
  bool pause_;

 public:
  BenchmarkTimerExpr(Expr* state, bool pause) :
    pause_(pause) {
    SetState(state);
  }
  ~BenchmarkTimerExpr() override = default;

  auto IsPause() const -> bool {
    return pause_;
  }

  HAS_NAMED_INPUT(State, 0);
  DECLARE_EXPR_TYPE(BenchmarkTimer);

 public:
  static inline auto New(Expr* state, const bool pause) -> BenchmarkTimerExpr* {
    return new BenchmarkTimerExpr(state, pause);
  }
};

class CastExpr : public TemplateExpr<1> {
 private:
  std::string target_{};

 public:
  CastExpr(std::string target, Expr* value) :
    target_(std::move(target)) {
    SetValue(value);
  }
  ~CastExpr() override = default;

  auto GetTarget() const -> const std::string& {
    return target_;
  }

  void SetTarget(const std::string rhs) {
    target_ = std::move(rhs);
  }

  HAS_NAMED_INPUT(Value, 0);
  DECLARE_EXPR_TYPE(Cast);

 public:
  static inline auto New(std::string target, Expr* value) -> CastExpr* {
    return new CastExpr(std::move(target), value);
  }
};

class DeferExpr : public TemplateExpr<1> {
 private:
  Span span_{};
  bool desugared_ = false;

 public:
  DeferExpr(Expr* body, const Span span = {}, const bool desugared = false) :
    span_(std::move(span)),
    desugared_(desugared) {
    SetBody(body);
  }
  ~DeferExpr() override = default;

  auto GetSpan() const -> const Span& {
    return span_;
  }

  auto IsDesugared() const -> bool {
    return desugared_;
  }

  HAS_NAMED_INPUT(Body, 0);
  DECLARE_EXPR_TYPE(Defer);

 public:
  static inline auto New(Expr* body, const Span span = {}, const bool desugared = false) -> DeferExpr* {
    return new DeferExpr(body, std::move(span), desugared);
  }
};

// Command metadata stored on Module / ExprBuilder (just like Concept / Witness)
struct CommandOpSpec {
  std::string cmd_name{};
  std::string op_name{};
  bool is_co = false;
  bool is_extern = false;
  std::vector<TypeExpr*> param_types{};
  TypeExpr* result_type = nullptr;
};

struct CommandSpec {
  std::string name{};
  bool is_extern = false;
  bool is_sealed = false;
  std::vector<std::string> type_params{};
  std::unordered_map<std::string, CommandOpSpec> ops{};
  std::vector<const cst::Node*> predicates{};
};

// 1. Performing a command operation: `sleep(150.0)`
class PerformExpr : public Expr {
 private:
  std::string cmd_name_{};
  std::string op_name_{};
  bool is_co_ = false;
  bool is_extern_ = false;
  ExprList args_{};

 public:
  PerformExpr(std::string cmd_name, std::string op_name, bool is_co, bool is_extern, ExprList args) :
    cmd_name_(std::move(cmd_name)),
    op_name_(std::move(op_name)),
    is_co_(is_co),
    is_extern_(is_extern),
    args_(std::move(args)) {}

  auto GetCmdName() const -> const std::string& {
    return cmd_name_;
  }

  auto GetOpName() const -> const std::string& {
    return op_name_;
  }

  auto IsCo() const -> bool {
    return is_co_;
  }

  auto IsExtern() const -> bool {
    return is_extern_;
  }

  auto GetArgs() const -> const ExprList& {
    return args_;
  }

  auto GetNumberOfChildren() const -> uint64_t override {
    return args_.size();
  }

  auto GetChildAt(uint64_t idx) const -> Expr* override {
    return args_.at(idx);
  }

  auto HasChildAt(uint64_t idx) const -> bool override {
    return idx < args_.size() && args_[idx] != nullptr;
  }

  auto HasChildren() const -> bool override {
    return !args_.empty();
  }

  auto VisitChildren(ExprVisitor* vis) -> VisitResult override {
    for (auto idx = 0; idx < args_.size(); idx++) {
      if (!args_[idx])
        continue;

      if (!args_[idx]->Accept(vis))
        return false;
    }

    return true;
  }

  auto VisitChildren(const std::function<VisitResult(Expr*)> vis) -> VisitResult override {
    for (auto idx = 0; idx < args_.size(); idx++) {
      if (!args_[idx])
        continue;

      if (!vis(args_[idx]))
        return false;
    }

    return true;
  }

  DECLARE_EXPR_TYPE(Perform);

 public:
  static inline auto New(std::string cmd, std::string op, bool is_co, bool is_extern, ExprList args) -> PerformExpr* {
    return new PerformExpr(std::move(cmd), std::move(op), is_co, is_extern, std::move(args));
  }
};

// 2. `resume(value)` inside a `WithArm`
class ResumeExpr : public TemplateExpr<1> {
 public:
  explicit ResumeExpr(Expr* value) {
    SetValue(value);
  }

  HAS_NAMED_INPUT(Value, 0);
  DECLARE_EXPR_TYPE(Resume);

 public:
  static inline auto New(Expr* value) -> ResumeExpr* {
    return new ResumeExpr(value);
  }
};

// 3. `with handler { ... } { body }` or `with cancel-on(Reset) { body }`
class WithExpr : public TemplateExpr<2> {
 public:
  struct Arm {
    std::string op_name{};
    bool is_co = false;
    bool is_tail_resumptive = false;
    std::vector<LocalVariable*> params{};
    Expr* body = nullptr;
  };

  struct CommandHandler {
    std::string cmd_name{};
    std::vector<Arm> arms{};
  };

 private:
  bool is_inline_ = false;
  std::string handled_cmd_{};
  std::vector<Arm> arms_{};
  std::vector<CommandHandler> handlers_{};

 public:
  WithExpr(bool is_inline, std::string handled_cmd, std::vector<Arm> arms, Expr* handler_val, Expr* body,
           const std::vector<CommandHandler> handlers) :
    is_inline_(is_inline),
    handled_cmd_(std::move(handled_cmd)),
    arms_(std::move(arms)),
    handlers_(std::move(handlers)) {
    SetHandler(handler_val);
    SetBody(body);
  }

  auto IsInline() const -> bool {
    return is_inline_;
  }

  auto GetHandledCmd() const -> const std::string& {
    return handled_cmd_;
  }

  auto GetArms() const -> const std::vector<Arm>& {
    return arms_;
  }

  auto GetHandlers() const -> const std::vector<CommandHandler>& {
    return handlers_;
  }

  auto VisitChildren(ExprVisitor* vis) -> VisitResult override {
    if (GetChildAt(0) && !GetChildAt(0)->Accept(vis))
      return false;

    if (GetChildAt(1) && !GetChildAt(1)->Accept(vis))
      return false;

    for (const auto& arm : arms_) {
      if (arm.body && !arm.body->Accept(vis))
        return false;
    }

    for (const auto& h : handlers_) {
      for (const auto& arm : h.arms) {
        if (arm.body && !arm.body->Accept(vis))
          return false;
      }
    }

    return true;
  }

  auto VisitChildren(const std::function<VisitResult(Expr*)> vis) -> VisitResult override {
    if (GetChildAt(0) && !vis(GetChildAt(0)))
      return false;

    if (GetChildAt(1) && !vis(GetChildAt(1)))
      return false;

    for (const auto& arm : arms_) {
      if (arm.body && !vis(arm.body))
        return false;
    }

    for (const auto& h : handlers_) {
      for (const auto& arm : h.arms) {
        if (arm.body && !vis(arm.body))
          return false;
      }
    }

    return true;
  }

  HAS_NAMED_INPUT(Handler, 0);  // Used when !is_inline_ (e.g., `cancel-on(Reset)`)
  HAS_NAMED_INPUT(Body, 1);     // SeqExpr
  DECLARE_EXPR_TYPE(With);

 public:
  static inline auto New(bool is_inline, std::string handled_cmd, std::vector<Arm> arms, Expr* handler, Expr* body,
                         const std::vector<CommandHandler> handlers) -> WithExpr* {
    return new WithExpr(is_inline, handled_cmd, std::move(arms), handler, body, std::move(handlers));
  }
};

class CancelExpr : public Expr {
 public:
  CancelExpr() = default;
  ~CancelExpr() override = default;

  DECLARE_EXPR_TYPE(Cancel);

 public:
  static inline auto New() -> CancelExpr* {
    return new CancelExpr();
  }
};

class PropagateErrorExpr : public TemplateExpr<1> {
 public:
  explicit PropagateErrorExpr(Expr* value) {
    SetValue(value);
  }
  ~PropagateErrorExpr() override = default;

  HAS_NAMED_INPUT(Value, 0);
  DECLARE_EXPR_TYPE(PropagateError);

 public:
  static inline auto New(Expr* value) -> PropagateErrorExpr* {
    return new PropagateErrorExpr(value);
  }
};

class CoalesceErrorExpr : public TemplateExpr<2> {
 private:
  bool pass_;

 public:
  CoalesceErrorExpr(Expr* lhs, Expr* rhs, const bool pass) :
    pass_(pass) {
    SetLeft(lhs);
    SetRight(rhs);
  }
  ~CoalesceErrorExpr() override = default;

  auto ShouldPass() const -> bool {
    return pass_;
  }

  void SetPass(const bool rhs) {
    pass_ = rhs;
  }

  HAS_NAMED_INPUT(Left, 0);
  HAS_NAMED_INPUT(Right, 1);
  DECLARE_EXPR_TYPE(CoalesceError);

 public:
  static inline auto New(Expr* lhs, Expr* rhs, const bool pass) -> CoalesceErrorExpr* {
    return new CoalesceErrorExpr(lhs, rhs, pass);
  }
};

class ChanNewExpr : public TemplateExpr<1> {
 private:
  TypeExpr* element_;

 public:
  ChanNewExpr(TypeExpr* element, Expr* capacity) :
    element_(element) {
    SetCapacity(capacity);
  }
  ~ChanNewExpr() override = default;

  auto GetElement() const -> TypeExpr* {
    return element_;
  }

  auto SetElement(TypeExpr* rhs) {
    element_ = rhs;
  }

  HAS_NAMED_INPUT(Capacity, 0);
  DECLARE_EXPR_TYPE(ChanNew);

 public:
  static inline auto New(TypeExpr* element, Expr* capacity) -> ChanNewExpr* {
    return new ChanNewExpr(element, capacity);
  }
};

class SendExpr : public TemplateExpr<2> {
 private:
  bool is_blocking_;

 public:
  SendExpr(Expr* channel, Expr* value, const bool is_blocking) :
    is_blocking_(is_blocking) {
    SetChannel(channel);
    SetValue(value);
  }
  ~SendExpr() override = default;

  auto IsBlocking() const -> bool {
    return is_blocking_;
  }

  void SetBlocking(const bool rhs) {
    is_blocking_ = rhs;
  }

  HAS_NAMED_INPUT(Channel, 0);
  HAS_NAMED_INPUT(Value, 1);
  DECLARE_EXPR_TYPE(Send);

 public:
  static inline auto New(Expr* channel, Expr* value, const bool is_blocking) -> SendExpr* {
    return new SendExpr(channel, value, is_blocking);
  }

  static inline auto NewUnblocking(Expr* channel, Expr* value) -> SendExpr* {
    return New(channel, value, false);
  }

  static inline auto NewBlocking(Expr* channel, Expr* value) -> SendExpr* {
    return New(channel, value, true);
  }
};

class RecvExpr : public TemplateExpr<1> {
 private:
  bool is_blocking_;

 public:
  RecvExpr(Expr* channel, const bool is_blocking) :
    is_blocking_(is_blocking) {
    SetChannel(channel);
  }
  ~RecvExpr() override = default;

  auto IsBlocking() const -> bool {
    return is_blocking_;
  }

  void SetBlocking(const bool rhs) {
    is_blocking_ = rhs;
  }

  HAS_NAMED_INPUT(Channel, 0);
  DECLARE_EXPR_TYPE(Recv);

 public:
  static inline auto New(Expr* channel, const bool is_blocking) -> RecvExpr* {
    return new RecvExpr(channel, is_blocking);
  }

  static inline auto NewUnblocking(Expr* channel) -> RecvExpr* {
    return New(channel, false);
  }

  static inline auto NewBlocking(Expr* channel) -> RecvExpr* {
    return New(channel, true);
  }
};

class CloseExpr : public TemplateExpr<1> {
 public:
  explicit CloseExpr(Expr* target) {
    SetTarget(target);
  }
  ~CloseExpr() override = default;

  HAS_NAMED_INPUT(Target, 0);
  DECLARE_EXPR_TYPE(Close);

 public:
  static inline auto New(Expr* target) -> CloseExpr* {
    return new CloseExpr(target);
  }
};

class SelectArmExpr : public TemplateExpr<3> {
 public:
  enum Kind : uint8_t {
    kRecv,
    kSend,
    kDefault,
  };

 private:
  Kind kind_;
  LocalVariable* binding_;

 public:
  SelectArmExpr(Kind kind, LocalVariable* binding, Expr* channel, Expr* value, Expr* body) :
    kind_(kind),
    binding_(binding) {
    SetChannel(channel);
    SetValue(value);
    SetBody(body);
  }
  ~SelectArmExpr() override = default;

  auto GetBinding() const -> LocalVariable* {
    return binding_;
  }

  void SetBinding(LocalVariable* rhs) {
    binding_ = rhs;
  }

  void SetKind(Kind rhs) {
    kind_ = rhs;
  }

  inline void SetRecv() {
    return SetKind(kRecv);
  }

  inline void SetSend() {
    return SetKind(kSend);
  }

  inline void SetDefault() {
    return SetKind(kDefault);
  }

  auto GetKind() const -> Kind {
    return kind_;
  }

  inline auto IsRecv() const -> bool {
    return kind_ == kRecv;
  }

  inline auto IsSend() const -> bool {
    return kind_ == kSend;
  }

  inline auto IsDefault() const -> bool {
    return kind_ == kDefault;
  }

  HAS_NAMED_INPUT(Channel, 0);
  HAS_NAMED_INPUT(Value, 1);
  HAS_NAMED_INPUT(Body, 2);
  DECLARE_EXPR_TYPE(SelectArm);

 public:
  static inline auto New(Kind kind, LocalVariable* binding, Expr* channel, Expr* value, Expr* body) -> SelectArmExpr* {
    return new SelectArmExpr(kind, binding, channel, value, body);
  }

  static inline auto NewDefault(LocalVariable* binding, Expr* channel, Expr* value, Expr* body) -> SelectArmExpr* {
    return New(kDefault, binding, channel, value, body);
  }

  static inline auto NewSend(LocalVariable* binding, Expr* channel, Expr* value, Expr* body) -> SelectArmExpr* {
    return New(kSend, binding, channel, value, body);
  }

  static inline auto NewRecv(LocalVariable* binding, Expr* channel, Expr* value, Expr* body) -> SelectArmExpr* {
    return New(kRecv, binding, channel, value, body);
  }
};

using SelectArmList = std::vector<SelectArmExpr*>;

class SelectExpr : public Expr {
 public:
  explicit SelectExpr(SelectArmList arms) :
    arms_(std::move(arms)) {}
  ~SelectExpr() override = default;

  void AddArm(SelectArmExpr* rhs) {
    arms_.push_back(rhs);
  }

  auto HasDefault() const -> bool {
    for (const auto& arm : arms_) {
      if (arm->IsDefault())
        return true;
    }

    return false;
  }

  auto GetNumberOfChildren() const -> uint64_t override {
    return GetNumberOfArms();
  }

  auto GetChildAt(const uint64_t idx) const -> Expr* override {
    return GetArmAt(idx);
  }

  auto HasChildren() const -> bool override {
    return !arms_.empty();
  }

  auto HasChildAt(const uint64_t idx) const -> bool override {
    return GetChildAt(idx) != nullptr;
  }

  auto VisitChildren(ExprVisitor* vis) -> VisitResult override {
    if (!vis)
      return false;

    for (const auto& arm : arms_) {
      if (!arm->Accept(vis))
        return false;
    }

    return true;
  }

  auto VisitChildren(std::function<VisitResult(Expr*)> vis) -> VisitResult override {
    for (const auto& arm : arms_) {
      if (!vis(arm))
        return false;
    }

    return true;
  }

  _HAS_NAMED_INPUT_LIST(Arm, Arms, SelectArmExpr, arms_);
  DECLARE_EXPR_TYPE(Select);

 public:
  static inline auto New(ArmList arms) -> SelectExpr* {
    return new SelectExpr(std::move(arms));
  }
};

class ChannelJoinExpr : public DynamicTemplateExpr {
 public:
  explicit ChannelJoinExpr(ExprList channels) :
    DynamicTemplateExpr(std::move(channels)) {}
  ~ChannelJoinExpr() override = default;

  DECLARE_EXPR_TYPE(ChannelJoin);

 public:
  static inline auto New(ExprList channels) -> ChannelJoinExpr* {
    return new ChannelJoinExpr(std::move(channels));
  }
};

class ChannelMergeExpr : public DynamicTemplateExpr {
 public:
  explicit ChannelMergeExpr(ExprList channels) :
    DynamicTemplateExpr(std::move(channels)) {}
  ~ChannelMergeExpr() override = default;

  DECLARE_EXPR_TYPE(ChannelMerge);

 public:
  static inline auto New(ExprList channels) -> ChannelMergeExpr* {
    return new ChannelMergeExpr(std::move(channels));
  }
};

class StreamPipeExpr : public TemplateExpr<2> {
 private:
  PipeMode mode_ = PipeMode::kPlain;
  bool is_spill_ = false;
  bool returns_channel_ = false;

 public:
  StreamPipeExpr(Expr* source, Expr* target, const PipeMode mode, const bool is_spill, const bool returns_channel) :
    mode_(mode),
    is_spill_(is_spill),
    returns_channel_(returns_channel) {
    SetSource(source);
    SetTarget(target);
  }
  ~StreamPipeExpr() override = default;

  auto GetMode() const -> PipeMode {
    return mode_;
  }

  auto IsSpill() const -> bool {
    return is_spill_;
  }

  auto ReturnsChannel() const -> bool {
    return returns_channel_;
  }

  HAS_NAMED_INPUT(Source, 0);
  HAS_NAMED_INPUT(Target, 1);
  DECLARE_EXPR_TYPE(StreamPipe);

 public:
  static inline auto New(Expr* source, Expr* target, const PipeMode mode, const bool is_spill,
                         const bool returns_channel) -> StreamPipeExpr* {
    return new StreamPipeExpr(source, target, mode, is_spill, returns_channel);
  }
};

class StreamForkExpr : public TemplateExpr<3> {
 public:
  StreamForkExpr(Expr* source, Expr* ok_target, Expr* err_target) {
    SetSource(source);
    SetOkTarget(ok_target);
    SetErrTarget(err_target);
  }
  ~StreamForkExpr() override = default;

  HAS_NAMED_INPUT(Source, 0);
  HAS_NAMED_INPUT(OkTarget, 1);
  HAS_NAMED_INPUT(ErrTarget, 2);
  DECLARE_EXPR_TYPE(StreamFork);

 public:
  static inline auto New(Expr* source, Expr* ok_target, Expr* err_target) -> StreamForkExpr* {
    return new StreamForkExpr(source, ok_target, err_target);
  }
};

class CloneExpr : public TemplateExpr<1> {
 public:
  CloneExpr(Expr* value) {
    SetValue(value);
  }
  ~CloneExpr() override = default;

  HAS_NAMED_INPUT(Value, 0);
  DECLARE_EXPR_TYPE(Clone);

 public:
  static inline auto New(Expr* value) -> CloneExpr* {
    return new CloneExpr(value);
  }
};

#undef HAS_NAMED_INPUT
#undef HAS_INPUT_LIST
}  // namespace kura::expr

#endif  // KURA_EXPR_H
