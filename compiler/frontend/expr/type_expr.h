#ifndef KURA_TYPE_EXPR_H
#define KURA_TYPE_EXPR_H

#include <sstream>
#include <string>
#include <vector>

#include "runtime/channel.h"
#include "runtime/common.h"

namespace kura::expr {
class Expr;
class StorePropertyExpr;

// ╭───────────────────╮
// │ Type annotations  │
// ╰───────────────────╯
// The *syntax* of a type, exactly as written (`Seq<Px>`, `Click(Position) | Tick`,
// `{ x: Number, z?: Number }`, `(Number) => Number`). Resolving names to
// kura::Type is a later pass; nothing here is checked.
#define FOR_EACH_TYPE_EXPR(V) \
  V(Named)                    \
  V(Variant)                  \
  V(Record)                   \
  V(Function)                 \
  V(Union)                    \
  V(Tuple)                    \
  V(Chan)

#define FORWARD_DECLARE(Name) class Name##TypeExpr;
FOR_EACH_TYPE_EXPR(FORWARD_DECLARE)
#undef FORWARD_DECLARE

class TypeExpr {
 public:
  virtual ~TypeExpr() = default;
  virtual auto GetName() const -> std::string_view = 0;
  virtual auto ToString() const -> std::string = 0;

#define DEFINE_AS(Name)                        \
  virtual auto As##Name() -> Name##TypeExpr* { \
    return nullptr;                            \
  }                                            \
  inline auto Is##Name() -> bool {             \
    return As##Name() != nullptr;              \
  }
  FOR_EACH_TYPE_EXPR(DEFINE_AS)
#undef DEFINE_AS
};

#define DECLARE_TYPE_EXPR(Name)                       \
 public:                                              \
  auto GetName() const -> std::string_view override { \
    return #Name;                                     \
  }                                                   \
  auto As##Name() -> Name##TypeExpr* override {       \
    return this;                                      \
  }

// `Number`, `Seq<Px>`, `None`, `Optional<Node>`
class NamedTypeExpr : public TypeExpr {
 private:
  std::string name_;
  std::vector<TypeExpr*> args_;

 public:
  NamedTypeExpr(const std::string name, const std::vector<TypeExpr*> args = {}) :
    name_(std::move(name)),
    args_(std::move(args)) {}
  ~NamedTypeExpr() override = default;

  auto GetTypeName() const -> const std::string& {
    return name_;
  }

  auto GetArgs() const -> const std::vector<TypeExpr*>& {
    return args_;
  }

  auto ToString() const -> std::string override {
    std::stringstream ss{};
    ss << name_;
    if (!args_.empty()) {
      ss << '<';
      for (size_t i = 0; i < args_.size(); i++)
        ss << (i ? ", " : "") << args_[i]->ToString();
      ss << '>';
    }
    return ss.str();
  }

  DECLARE_TYPE_EXPR(Named);

 public:
  static inline auto None() -> NamedTypeExpr* {
    return new NamedTypeExpr("None");
  }
};

// `Click(Position)`. A member of a union that carries a payload. A payload-free
// variant (`Tick`) is written, and parsed, as a NamedTypeExpr: telling the two
// apart needs name resolution.
class VariantTypeExpr : public TypeExpr {
 private:
  std::string name_;
  TypeExpr* payload_;

 public:
  VariantTypeExpr(const std::string name, TypeExpr* payload) :
    name_(std::move(name)),
    payload_(payload) {}
  ~VariantTypeExpr() override = default;

  auto GetTypeName() const -> const std::string& {
    return name_;
  }

  auto GetPayload() const -> TypeExpr* {
    return payload_;
  }

  auto ToString() const -> std::string override {
    return name_ + "(" + payload_->ToString() + ")";
  }

  DECLARE_TYPE_EXPR(Variant);
};

// `{ x: Number, z?: Number }`. `z?: T` is shorthand for `z: Optional<T>`.
class RecordTypeExpr : public TypeExpr {
 public:
  struct Field {
    std::string name;
    TypeExpr* type;
    bool optional;
  };

 private:
  std::vector<Field> fields_;
  bool is_open_ = false;
  std::string row_name_{};

 public:
  explicit RecordTypeExpr(const std::vector<Field> fields, bool is_open = false, std::string row_name = {}) :
    fields_(std::move(fields)),
    is_open_(is_open),
    row_name_(std::move(row_name)) {}
  ~RecordTypeExpr() override = default;

  auto GetFields() const -> const std::vector<Field>& {
    return fields_;
  }

  auto IsOpen() const -> bool {
    return is_open_;
  }

  auto GetRowVar() const -> const std::string& {
    return row_name_;
  }

  auto ToString() const -> std::string override {
    std::stringstream ss{};
    ss << "{ ";
    for (size_t i = 0; i < fields_.size(); i++)
      ss << (i ? ", " : "") << fields_[i].name << (fields_[i].optional ? "?" : "") << ": "
         << fields_[i].type->ToString();

    if (is_open_) {
      if (!fields_.empty())
        ss << ", ";

      ss << ".." << row_name_;
    }

    ss << " }";
    return ss.str();
  }

  DECLARE_TYPE_EXPR(Record);
};

// `(Number, Number) => Number`
class FunctionTypeExpr : public TypeExpr {
 private:
  std::vector<TypeExpr*> params_;
  TypeExpr* result_;

 public:
  FunctionTypeExpr(const std::vector<TypeExpr*> params, TypeExpr* result) :
    params_(std::move(params)),
    result_(result) {}
  ~FunctionTypeExpr() override = default;

  auto GetParams() const -> const std::vector<TypeExpr*>& {
    return params_;
  }

  auto GetResult() const -> TypeExpr* {
    return result_;
  }

  auto ToString() const -> std::string override {
    std::stringstream ss{};
    ss << '(';
    for (size_t i = 0; i < params_.size(); i++)
      ss << (i ? ", " : "") << params_[i]->ToString();
    ss << ") => " << result_->ToString();
    return ss.str();
  }

  DECLARE_TYPE_EXPR(Function);
};

class TupleTypeExpr : public TypeExpr {
 private:
  std::vector<TypeExpr*> elements_{};

 public:
  explicit TupleTypeExpr(std::vector<TypeExpr*> elements) :
    elements_(std::move(elements)) {}
  ~TupleTypeExpr() override = default;

  auto GetElements() const -> const std::vector<TypeExpr*>& {
    return elements_;
  }

  auto ToString() const -> std::string override {
    std::string out = "(";
    for (size_t i = 0; i < elements_.size(); i++) {
      if (i > 0)
        out += ", ";
      out += elements_[i]->ToString();
    }
    if (elements_.size() == 1)
      out += ",";
    out += ")";
    return out;
  }

  DECLARE_TYPE_EXPR(Tuple);

 public:
  static inline auto New(std::vector<TypeExpr*> elements) -> TupleTypeExpr* {
    return new TupleTypeExpr(std::move(elements));
  }
};

// `Node | None`, `Click(Position) | Tick`
class UnionTypeExpr : public TypeExpr {
 private:
  std::vector<TypeExpr*> members_;

 public:
  explicit UnionTypeExpr(const std::vector<TypeExpr*> members) :
    members_(std::move(members)) {}
  ~UnionTypeExpr() override = default;

  auto GetMembers() const -> const std::vector<TypeExpr*>& {
    return members_;
  }

  auto ToString() const -> std::string override {
    std::stringstream ss{};
    for (size_t i = 0; i < members_.size(); i++)
      ss << (i ? " | " : "") << members_[i]->ToString();
    return ss.str();
  }

  DECLARE_TYPE_EXPR(Union);
};

class ChanTypeExpr : public TypeExpr {
 private:
  ChanDir dir_;
  TypeExpr* element_;

 public:
  ChanTypeExpr(const ChanDir dir, TypeExpr* element) :
    dir_(dir),
    element_(element) {}
  ~ChanTypeExpr() override = default;

  auto GetDirection() const -> ChanDir {
    return dir_;
  }

#define DIR_CHECK(Name)                        \
  inline auto Is##Name() const -> bool {       \
    return GetDirection() == ChanDir::k##Name; \
  }

  FOR_EACH_CHAN_DIR(DIR_CHECK)
#undef DIR_CHECK

  auto GetElement() const -> TypeExpr* {
    return element_;
  }

  auto ToString() const -> std::string override {
    switch (dir_) {
      case ChanDir::kSend:
        return std::format("chan<- {}", element_->ToString());

      case ChanDir::kRecv:
        return std::format("<-chan {}", element_->ToString());

      case ChanDir::kBoth:
      default:
        return std::format("chan {}", element_->ToString());
    }
  }

  DECLARE_TYPE_EXPR(Chan);

 public:
  static inline auto New(const ChanDir dir, TypeExpr* element) -> ChanTypeExpr* {
    return new ChanTypeExpr(dir, element);
  }

#define DEFINE_NEW(Name)                                             \
  static inline auto New##Name(TypeExpr* element) -> ChanTypeExpr* { \
    return New(ChanDir::k##Name, element);                           \
  }

  FOR_EACH_CHAN_DIR(DEFINE_NEW)
#undef DEFINE_NEW
};

#undef DECLARE_TYPE_EXPR

// `type Optional<T> = Some(T) | None`
class TypeDecl;

// ╭────────────╮
// │ Directives │
// ╰────────────╯
// `@vec`, `@meta(tags: [ Button, User ])`. Hints only: the compiler may ignore
// them, so they never change program meaning. Arguments are kept as
// `name: value` (a positional argument is stored under the name `value`).
struct Directive {
  std::string name;
  std::vector<StorePropertyExpr*> args;
};
using DirectiveList = std::vector<Directive*>;

class TypeDecl {
 private:
  std::string name_;
  std::vector<std::string> params_;
  TypeExpr* definition_;
  DirectiveList directives_;
  bool is_distinct_ = false;

 public:
  TypeDecl(const std::string name, const std::vector<std::string> params, TypeExpr* definition,
           const DirectiveList directives = {}) :
    name_(std::move(name)),
    params_(std::move(params)),
    definition_(definition),
    directives_(std::move(directives)) {}
  ~TypeDecl() = default;

  auto GetName() const -> const std::string& {
    return name_;
  }

  auto GetParams() const -> const std::vector<std::string>& {
    return params_;
  }

  auto GetDefinition() const -> TypeExpr* {
    return definition_;
  }

  auto GetDirectives() const -> const DirectiveList& {
    return directives_;
  }

  auto IsDistinct() const -> bool {
    return is_distinct_;
  }

  void SetDistinct(const bool rhs) {
    is_distinct_ = rhs;
  }

  auto ToString() const -> std::string {
    std::stringstream ss{};
    ss << "type " << name_;
    if (!params_.empty()) {
      ss << '<';
      for (size_t i = 0; i < params_.size(); i++)
        ss << (i ? ", " : "") << params_[i];
      ss << '>';
    }
    ss << " = " << definition_->ToString();
    return ss.str();
  }
};
}  // namespace kura::expr

#endif  // KURA_TYPE_EXPR_H
