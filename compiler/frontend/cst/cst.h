#ifndef KURA_SYNTAX_AST_H
#define KURA_SYNTAX_AST_H

#include <cstdint>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "compiler/diagnostic/diagnostic.h"
#include "compiler/frontend/cst/macro.h"
#include "compiler/frontend/cst/token.h"
#include "compiler/frontend/source.h"
#include "runtime/assert_op.h"
#include "runtime/binary_op.h"
#include "runtime/channel.h"
#include "runtime/pipe.h"

namespace kura::cst {
// The syntax tree is *only* syntax: it mirrors what was written, keeps a Span
// on everything, and knows nothing about scopes, types or C headers. Name
// resolution and the rest of the meaning live in the ExprBuilder, which walks
// this tree. That split is what lets the LSP get a tree (with ErrorNodes in the
// broken places) out of a file that doesn't compile.
//
// clang-format off
#define FOR_EACH_DECL_NODE(V) \
  V(Module)                   \
  V(Binding)                  \
  V(TypeDecl)                 \
  V(TestDecl)                 \
  V(BenchmarkDecl)            \
  V(FnDecl)                   \
  V(ExternDecl)               \
  V(UseDecl)                  \
  V(ConceptDecl)              \
  V(MountDecl)                \
  V(CmdDecl)                  \
  V(MacroDecl)

#define FOR_EACH_NODE(V) \
  FOR_EACH_DECL_NODE(V)  \
  V(Error)               \
  V(Directive)           \
  V(Arg)                 \
  V(Param)               \
  V(Field)               \
  V(NamedType)           \
  V(VariantType)         \
  V(QualifiedType)       \
  V(FailibleType)        \
  V(NoneType)            \
  V(RecordType)          \
  V(FunctionType)        \
  V(UnionType)           \
  V(IntersectionType)    \
  V(ChanType)            \
  V(NumberLit)           \
  V(StringLit)           \
  V(BoolLit)             \
  V(NoneLit)             \
  V(UnitLit)             \
  V(VarRef)              \
  V(VariantRef)          \
  V(SeqLit)              \
  V(RefType)             \
  V(PtrType)             \
  V(TupleType)           \
  V(TupleLit)            \
  V(TuplePattern)        \
  V(RecordLit)           \
  V(Block)               \
  V(IfExpr)              \
  V(MatchExpr)           \
  V(MatchArm)            \
  V(ForExpr)             \
  V(TodoExpr)            \
  V(Lambda)              \
  V(UiElement)           \
  V(Paren)               \
  V(Unary)               \
  V(Binary)              \
  V(Member)              \
  V(MacroCall)           \
  V(Call)                \
  V(Pipe)                \
  V(PipeBack)            \
  V(PipeFork)            \
  V(StreamPipe)          \
  V(ChannelMerge)        \
  V(ChannelJoin)         \
  V(ChannelSend)         \
  V(ChannelRecv)         \
  V(BlackholeSink)       \
  V(SelectArm)           \
  V(Select)              \
  V(WildcardPattern)     \
  V(BindingPattern)      \
  V(NonePattern)         \
  V(VariantPattern)      \
  V(TypePattern)         \
  V(LiteralPattern)      \
  V(Placeholder)         \
  V(StringTemplate)      \
  V(RangeExpr)           \
  V(IsExpr)              \
  V(WhenExpr)            \
  V(Index)               \
  V(Cast)                \
  V(PropagateError)      \
  V(ErrorCoalesce)       \
  V(RecordUpdate)        \
  V(UpdateEntry)         \
  V(SetRule)             \
  V(Assert)              \
  V(StaticAssert)        \
  V(RecordPattern)       \
  V(FieldPattern)        \
  V(RangePattern)        \
  V(DocComment)          \
  V(Requires)            \
  V(Ensures)             \
  V(Uses)                \
  V(GivenExpr)           \
  V(LawDecl)             \
  V(Defer)
// clang-format on

class Node;
using NodeFn = std::function<void(const Node*)>;

class Node {
 public:
  enum Kind : uint8_t {
#define DEFINE_KIND(Name) k##Name,
    FOR_EACH_NODE(DEFINE_KIND)
#undef DEFINE_KIND
  };

 private:
  Kind kind_;

 protected:
  explicit Node(const Kind kind) :
    kind_(kind) {}

 public:
  Span span{};
  Span expanded_from{};

  Node(const Node&) = delete;
  Node& operator=(const Node&) = delete;
  virtual ~Node() = default;

  auto GetKind() const -> Kind {
    return kind_;
  }

  auto GetKindName() const -> const char*;

  template <typename T>
  auto Is() const -> bool {
    return kind_ == T::kKind;
  }

  template <typename T>
  auto As() -> T* {
    return Is<T>() ? static_cast<T*>(this) : nullptr;
  }

  template <typename T>
  auto As() const -> const T* {
    return Is<T>() ? static_cast<const T*>(this) : nullptr;
  }

  // Calls `fn` on each direct child, in source order. Never with nullptr.
  virtual void ForEachChild(const NodeFn&) const {}
};

// An identifier as written, with the span of just the identifier. `missing`
// is set when the parser needed a name and there wasn't one; the text is then
// empty and the span is an empty span where the name should have been.
struct Name {
  Span span{};
  std::string text{};
  bool missing = true;
  uint32_t syntax_context = 0;

  auto IsRaw() const -> bool {
    return !text.empty() && text.front() == '`';
  }

  // The name without the backticks of a raw name.
  auto GetValue() const -> std::string {
    if (IsRaw() && text.size() >= 2 && text.back() == '`')
      return text.substr(1, text.size() - 2);

    if (IsRaw())
      return text.substr(1);

    return text;
  }

  operator std::string_view() const {
    return text;
  }
};

#ifdef KURA_ENABLE_HEAP

#define DEFINE_NODE(Name_)                            \
  static constexpr Kind kKind = k##Name_;             \
  Name_() :                                           \
    Node(kKind) {}                                    \
  auto operator new(const size_t sz)->void*;          \
  void operator delete(void* ptr) {}                  \
  static inline auto New(const Span span) -> Name_* { \
    Name_* value = new Name_();                       \
    value->span = std::move(span);                    \
    return value;                                     \
  }

#else

#define _DEFINE_NODE(Name_, Base_)                    \
  static constexpr Kind kKind = k##Name_;             \
  Name_() :                                           \
    Base_(kKind) {}                                   \
  static inline auto New(const Span span) -> Name_* { \
    Name_* value = new Name_();                       \
    value->span = std::move(span);                    \
    return value;                                     \
  }
#define DEFINE_NODE(Name_) _DEFINE_NODE(Name_, Node)

#endif  // KURA_ENABLE_HEAP

namespace detail {
inline void Visit(const NodeFn& fn, const Node* node) {
  if (node != nullptr)
    fn(node);
}

template <typename T>
void VisitAll(const NodeFn& fn, const std::vector<T*>& nodes) {
  for (const Node* node : nodes)
    Visit(fn, node);
}
}  // namespace detail

struct DocComment : Node {
  DEFINE_NODE(DocComment);
  std::vector<Span> lines{};

  [[nodiscard]] auto IsEmpty() const -> bool {
    return lines.empty();
  }

  [[nodiscard]] auto GetText(const SourceFile& source) const -> std::string {
    std::stringstream ss{};
    for (const auto& span : lines) {
      std::string_view line = source.GetText(span);
      if (line.starts_with("//"))
        line.remove_prefix(2);
      if (line.starts_with(' '))
        line.remove_prefix(1);
      if (line.empty())
        continue;

      ss << line << '\n';
    }

    return ss.str();
  }

  [[nodiscard]] auto GetTextWithLineMap(const SourceFile& source, std::vector<uint32_t>& line_map) const
      -> std::string {
    std::string out;
    line_map.clear();
    line_map.push_back(0);
    for (const auto& span : lines) {
      std::string_view line = source.GetText(span);
      if (line.starts_with("//")) {
        line.remove_prefix(2);
        if (!line.empty() && line.front() == ' ') {
          line.remove_prefix(1);
        }
      }

      out.append(line);
      out.push_back('\n');
      line_map.push_back(source.GetPosition(span.begin).line);
    }

    return out;
  }
};

template <typename N>
concept HasName = requires(N node) {
  { node.name } -> std::convertible_to<std::string_view>;
};

template <typename N>
concept HasBody = requires(N node) {
  { node.body } -> std::convertible_to<Node*>;
};

template <typename N>
concept IsGhostable = requires(N node) {
  { node.is_ghost } -> std::convertible_to<bool>;
};

template <typename N>
concept IsResumable = requires(N node) {
  { node.is_co } -> std::convertible_to<bool>;
};

template <typename N>
concept IsExternable = requires(N node) {
  { node.is_extern } -> std::convertible_to<bool>;
};

template <typename N>
concept IsPublishable = requires(N node) {
  { node.is_pub } -> std::convertible_to<bool>;
};

template <typename N>
concept IsSealable = requires(N node) {
  { node.is_sealed } -> std::convertible_to<bool>;
};

#define DEFINE_DECL_NODE(Name) \
  DEFINE_NODE(Name)            \
  DocComment doc{};

// A stand-in for something that did not parse: an item, a type, an expression
// or a pattern. It covers the tokens that were skipped.
struct Error : Node {
  DEFINE_NODE(Error)
};

struct ContractClause : Node {
 protected:
  explicit ContractClause(Node::Kind kind) :
    Node(kind) {}

 public:
  bool is_static = false;
  Node* cond = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, cond);
  }
};

template <typename N>
concept HasContracts = requires(N node) {
  { node.contracts } -> std::convertible_to<std::vector<ContractClause*>>;
};

struct Ensures : ContractClause {
  _DEFINE_NODE(Ensures, ContractClause);
};

struct Requires : ContractClause {
  _DEFINE_NODE(Requires, ContractClause);
};

struct Uses : ContractClause {
  _DEFINE_NODE(Uses, ContractClause);
  std::vector<Node*> commands{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, commands);
  }
};

// `@name` or `@name(args)`
struct Directive : Node {
  DEFINE_NODE(Directive)
  Name name{};
  bool has_parens = false;
  std::vector<Node*> args{};  // Arg

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, args);
  }
};
static_assert(HasName<Directive>);

template <typename N>
concept HasDirectives = requires(N node) {
  { node.directives } -> std::convertible_to<std::vector<Directive*>>;
};

// An argument of a directive or of a `#element(...)`, or an entry of a record
// literal: `name: value`, `...value`, just `value`, or a pun, `name:` with no value, which
// stands for `name: name` (the value is then a VarRef the parser made up).
struct Arg : Node {
  enum Form : uint8_t { kNamed, kSpread, kPositional, kPun };
  DEFINE_NODE(Arg)
  Form form = kPositional;
  Name name{};  // for kNamed and kPun
  Node* value = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, value);
  }
};
static_assert(HasName<Arg>);

// `name: Type` in a function or extern signature.
struct Param : Node {
  DEFINE_NODE(Param);
  bool is_ghost = false;
  Name name{};
  Node* type = nullptr;
  Node* pattern = nullptr;
  Node* default_value = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, type);
    detail::Visit(fn, pattern);
    detail::Visit(fn, default_value);
  }
};
static_assert(HasName<Param>);
static_assert(IsGhostable<Param>);

// `name: Type` or `name?: Type` in a record type.
struct Field : Node {
  DEFINE_NODE(Field);
  Name name{};
  Node* type = nullptr;
  bool optional = false;
  bool is_ghost = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, type);
  }
};
static_assert(HasName<Field>);
static_assert(IsGhostable<Field>);

struct Module : Node {
  DEFINE_DECL_NODE(Module);
  std::vector<Node*> items{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, items);
  }
};

struct CmdDecl : Node {
  DEFINE_DECL_NODE(CmdDecl);
  std::vector<Directive*> directives{};
  bool is_pub = false;
  bool is_extern = false;
  bool is_sealed = false;
  Name name{};
  std::vector<Name> type_params{};
  std::vector<Field*> ops{};
  Node* alias_type = nullptr;
  Node* predicate = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, directives);
    detail::VisitAll(fn, ops);
    detail::Visit(fn, alias_type);
    detail::Visit(fn, predicate);
  }
};
static_assert(HasName<CmdDecl>);
static_assert(IsPublishable<CmdDecl>);
static_assert(IsSealable<CmdDecl>);
static_assert(IsExternable<CmdDecl>);
static_assert(HasDirectives<CmdDecl>);

// `type Name<T, U> = ...`
struct TypeDecl : Node {  // TODO(@s0cks): allow extern types
  DEFINE_DECL_NODE(TypeDecl);
  std::vector<Directive*> directives{};
  Name name{};
  std::vector<Name> type_params{};
  Node* type = nullptr;
  bool is_pub = false;
  bool is_sealed = false;
  bool is_distinct = false;
  bool is_ghost = false;
  Node* predicate = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, directives);
    detail::Visit(fn, type);
    detail::Visit(fn, predicate);
  }
};
static_assert(IsPublishable<TypeDecl>);
static_assert(IsSealable<TypeDecl>);
static_assert(HasDirectives<TypeDecl>);
static_assert(HasName<TypeDecl>);
static_assert(IsGhostable<TypeDecl>);

// `fn name(params): Result => set rules... body`
//
// A body written without braces may start with any number of `set` rules and
// ends with one expression; a `let` needs a braced body.
// TODO(@s0cks): need pub fn support
struct FnDecl : Node {
  DEFINE_DECL_NODE(FnDecl);
  std::vector<Directive*> directives{};
  Name name{};
  std::vector<Node*> params{};     // Param
  Node* result = nullptr;          // optional
  std::vector<Node*> set_rules{};  // SetRule, before an unbraced body
  std::vector<ContractClause*> contracts{};
  Node* body = nullptr;
  std::vector<Name> type_params{};
  bool is_ghost = false;
  bool is_co = false;
  bool is_pub = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, directives);
    detail::VisitAll(fn, params);
    detail::Visit(fn, result);
    detail::VisitAll(fn, contracts);
    detail::VisitAll(fn, set_rules);
    detail::Visit(fn, body);
  }
};
static_assert(HasDirectives<FnDecl>);
static_assert(HasName<FnDecl>);
static_assert(HasContracts<FnDecl>);
static_assert(IsPublishable<FnDecl>);
static_assert(IsGhostable<FnDecl>);
static_assert(IsResumable<FnDecl>);

struct BenchmarkDecl : Node {
  DEFINE_DECL_NODE(BenchmarkDecl);
  std::vector<Directive*> directives{};
  std::string name{};
  Node* param = nullptr;
  Node* body = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, param);
    detail::Visit(fn, body);
  }
};
static_assert(HasName<BenchmarkDecl>);
static_assert(HasDirectives<BenchmarkDecl>);
static_assert(HasBody<BenchmarkDecl>);

struct TestDecl : Node {
  DEFINE_DECL_NODE(TestDecl);
  std::vector<Directive*> directives{};
  std::string name{};
  Node* body = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, directives);
    detail::Visit(fn, body);
  }
};
static_assert(HasName<TestDecl>);
static_assert(HasDirectives<TestDecl>);
static_assert(HasBody<TestDecl>);

struct Assert : Node {
  DEFINE_NODE(Assert);
  kura::AssertOp op = kura::AssertOp::kAssertDefault;
  Node* cond = nullptr;
  Node* message = nullptr;

#define DEFINE_OP_CHECK(Name)                   \
  inline auto IsAssert##Name() const -> bool {  \
    return op == kura::AssertOp::kAssert##Name; \
  }

  FOR_EACH_ASSERT_OP(DEFINE_OP_CHECK)
#undef DEFINE_OP_CHECK

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, cond);
    detail::Visit(fn, message);
  }
};

// `extern "symbol" fn name(params, ...): Result => body`
struct ExternDecl : Node {
  DEFINE_DECL_NODE(ExternDecl);
  std::vector<Directive*> directives{};
  bool has_symbol = false;
  Span symbol_span{};
  std::string symbol{};  // unescaped, without quotes
  Name c_name{};
  std::vector<Node*> params{};  // Param
  bool variadic = false;
  std::vector<ContractClause*> contracts{};
  Node* result = nullptr;
  Node* body = nullptr;  // optional
  bool is_pub = false;
  bool is_ghost = false;
  bool is_co = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, directives);
    detail::VisitAll(fn, params);
    detail::VisitAll(fn, contracts);
    detail::Visit(fn, result);
    detail::Visit(fn, body);
  }
};
// TODO(@s0cks): static_assert(HasName<ExternDecl>);
static_assert(HasDirectives<ExternDecl>);
static_assert(HasBody<ExternDecl>);
static_assert(HasContracts<ExternDecl>);
static_assert(HasBody<ExternDecl>);
static_assert(IsGhostable<ExternDecl>);
static_assert(IsResumable<ExternDecl>);
static_assert(IsPublishable<ExternDecl>);

// `use "header.h" as alias`
struct UseDecl : Node {
  DEFINE_DECL_NODE(UseDecl);
  std::vector<Directive*> directives{};
  bool has_header = false;
  Span header_span{};
  std::string header{};  // unescaped, without quotes
  bool has_alias = false;
  Name alias{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, directives);
  }
};
static_assert(HasDirectives<UseDecl>);

// `mount name`: the module imported as `name` is part of this UI. It must come
// right after the `use` lines. The mounted module's State, Message, init, update
// and view are folded into this file's own (see module/mount.h); until that
// happens, this declaration is all there is.
struct MountDecl : Node {
  DEFINE_NODE(MountDecl)
  std::vector<Directive*> directives{};
  Name alias{};
  bool has_alias = false;
  DocComment doc;

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, directives);
  }
};
static_assert(HasDirectives<MountDecl>);

// `let name: Type = value` (is_let) or `name = value`. Used both as a
// top-level item and as a statement in a block or a `#element { ... }`.
// `let { a, b: c, ...rest } = value` destructures: `pattern` is then a
// RecordPattern and `name` is missing.
struct Binding : Node {
  DEFINE_DECL_NODE(Binding);
  std::vector<Directive*> directives{};
  bool is_let = true;
  bool is_pub = false;
  bool is_ghost = false;
  Name name{};
  Node* pattern = nullptr;     // optional, instead of `name`
  Node* annotation = nullptr;  // optional
  Node* value = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, directives);
    detail::Visit(fn, pattern);
    detail::Visit(fn, annotation);
    detail::Visit(fn, value);
  }
};
static_assert(IsPublishable<Binding>);
static_assert(HasDirectives<Binding>);
static_assert(IsGhostable<Binding>);
static_assert(HasName<Binding>);

// `set button(fill: black)`: default properties for the elements after it in
// the enclosing scope. Allowed as an item, in a block, in the children of an
// element and at the start of an unbraced function body.
struct SetRule : Node {
  DEFINE_NODE(SetRule)
  Name tag{};
  bool has_props = false;
  std::vector<Node*> props{};  // Arg

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, props);
  }
};

// `static-assert(condition, "message")`, checked at compile time.
struct StaticAssert : Node {
  DEFINE_NODE(StaticAssert)
  Node* condition = nullptr;
  Node* message = nullptr;  // optional; a StringLit or StringTemplate

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, condition);
    detail::Visit(fn, message);
  }
};

// ---- types ------------------------------------------------------------------

// `Name` or `Name<A, B>`
struct NamedType : Node {
  DEFINE_NODE(NamedType)
  Name name{};
  std::vector<Node*> args{};
  bool is_optional = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, args);
  }
};
static_assert(HasName<NamedType>);

// `Some(T)`: a variant carrying a payload
struct VariantType : Node {
  DEFINE_NODE(VariantType)
  Name name{};
  Node* payload = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, payload);
  }
};
static_assert(HasName<VariantType>);

// `alias.Name<A>`: a type that comes from a `use`d header
struct QualifiedType : Node {
  DEFINE_NODE(QualifiedType)
  Name qualifier{};
  Name member{};
  std::vector<Node*> args{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, args);
  }
};

struct NoneType : Node {
  DEFINE_NODE(NoneType)
};

struct RecordType : Node {
  DEFINE_NODE(RecordType)
  std::vector<Node*> fields{};  // Field

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, fields);
  }
};

// `(A, B) => R`
struct FunctionType : Node {
  DEFINE_NODE(FunctionType)
  std::vector<Node*> params{};
  Node* result = nullptr;
  bool is_co = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, params);
    detail::Visit(fn, result);
  }
};
static_assert(IsResumable<FunctionType>);

// `A | B | C`, only built for two or more members
struct UnionType : Node {
  DEFINE_NODE(UnionType)
  std::vector<Node*> members{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, members);
  }
};

struct IntersectionType : Node {
  DEFINE_NODE(IntersectionType);
  std::vector<Node*> members{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, members);
  }
};

// ---- literals ---------------------------------------------------------------

struct NumberLit : Node {
  DEFINE_NODE(NumberLit)
  std::string text{};
};

struct StringLit : Node {
  DEFINE_NODE(StringLit)
  std::string value{};  // unescaped, without quotes
};

// `"x is {pos.x}"`: text with expressions in `{...}`. There is always one more
// piece of text than there are expressions (the text may be empty):
// texts[0] exprs[0] texts[1] ... exprs[n-1] texts[n].
struct StringTemplate : Node {
  DEFINE_NODE(StringTemplate)
  std::vector<std::string> texts{};  // unescaped
  std::vector<Node*> exprs{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, exprs);
  }
};

struct BoolLit : Node {
  DEFINE_NODE(BoolLit)
  bool value = false;
};

struct NoneLit : Node {
  DEFINE_NODE(NoneLit)
};

// `10px`, `50%`, `1fr`, `red`
struct UnitLit : Node {
  enum Unit : uint8_t { kPx, kPct, kFr, kColor };
  DEFINE_NODE(UnitLit)
  Unit unit = kPx;
  std::string text{};  // as written, with the suffix
};

// ---- expressions ------------------------------------------------------------

// `name`
struct VarRef : Node {
  DEFINE_NODE(VarRef)
  Name name{};
};
static_assert(HasName<VarRef>);

// `Name`: a variant constructor used as a value or a callee
struct VariantRef : Node {
  DEFINE_NODE(VariantRef)
  Name name{};
};
static_assert(HasName<VariantRef>);

struct SeqLit : Node {
  DEFINE_NODE(SeqLit)
  std::vector<Node*> elements{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, elements);
  }
};

struct TupleType : Node {
  DEFINE_NODE(TupleType);
  std::vector<Node*> elements{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, elements);
  }
};

struct TupleLit : Node {
  DEFINE_NODE(TupleLit);
  std::vector<Node*> elements{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, elements);
  }
};

struct TuplePattern : Node {
  DEFINE_NODE(TuplePattern);
  std::vector<Node*> elements{};
  int64_t rest_index = -1;
  Name rest{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, elements);
  }
};

// `{ name: value, ...rest }`; the entries are named or spread Args
struct RecordLit : Node {
  DEFINE_NODE(RecordLit)
  std::vector<Node*> entries{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, entries);
  }
};

// One entry of a record update: `x: value`, `x += value` (also `-=` `*=` `/=`
// `%=`), with a nested path like `pos.x` allowed on the left.
struct UpdateEntry : Node {
  enum Op : uint8_t { kSet, kAdd, kSub, kMul, kDiv, kMod };
  DEFINE_NODE(UpdateEntry)
  std::vector<Name> path{};
  Op op = kSet;
  Span op_span{};
  Node* value = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, value);
  }
};

// `{ base | x: 1, y += 2 }`: a copy of `base` with some fields changed. Only
// the listed fields change, which is what tells the compiler exactly which
// parts of the model an `update` touched.
struct RecordUpdate : Node {
  DEFINE_NODE(RecordUpdate)
  Node* base = nullptr;
  std::vector<Node*> entries{};  // UpdateEntry

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, base);
    detail::VisitAll(fn, entries);
  }
};

// `{ let a = 1 a + 1 }`
struct Block : Node {
  DEFINE_NODE(Block)
  std::vector<Node*> statements{};  // Binding, SetRule or StaticAssert
  Node* result = nullptr;           // optional
  bool is_ghost = false;
  bool is_toplevel = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, statements);
    detail::Visit(fn, result);
  }
};
static_assert(IsGhostable<Block>);

struct GivenExpr : Node {
  DEFINE_NODE(GivenExpr);
  Node* handler = nullptr;
  Node* inline_record = nullptr;
  Node* body = nullptr;
  bool has_braces = true;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, handler);
    detail::Visit(fn, inline_record);
    detail::Visit(fn, body);
  }
};
static_assert(HasBody<GivenExpr>);

struct IfExpr : Node {
  DEFINE_NODE(IfExpr)
  Node* condition = nullptr;
  Node* then_branch = nullptr;  // Block
  Node* else_branch = nullptr;  // Block or IfExpr

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, condition);
    detail::Visit(fn, then_branch);
    detail::Visit(fn, else_branch);
  }
};

// `when condition { body }`: the body's value if the condition holds, and
// None if it doesn't (an `if` whose `else` is implicitly None).
struct WhenExpr : Node {
  DEFINE_NODE(WhenExpr)
  Node* condition = nullptr;
  Node* body = nullptr;  // Block

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, condition);
    detail::Visit(fn, body);
  }
};
static_assert(HasBody<WhenExpr>);

// `pattern => body`, or `pattern if guard => body`
struct MatchArm : Node {
  DEFINE_NODE(MatchArm)
  Node* pattern = nullptr;
  Node* guard = nullptr;  // optional
  Node* body = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, pattern);
    detail::Visit(fn, guard);
    detail::Visit(fn, body);
  }
};
static_assert(HasBody<MatchArm>);

struct MatchExpr : Node {
  DEFINE_NODE(MatchExpr)
  Node* scrutinee = nullptr;
  std::vector<Node*> arms{};  // MatchArm

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, scrutinee);
    detail::VisitAll(fn, arms);
  }
};

struct TodoExpr : Node {
  DEFINE_NODE(TodoExpr);
};

// `for x in xs if guard fold acc = init => body`, or in brackets, as a
// comprehension: `[ body for x in xs if guard ]`.
//
// The bindings follow Go: with one name, `for i in xs`, the name is the
// INDEX; with two, `for i, x in xs`, they are the index and the element. A `_`
// skips one (`for _, x in xs`). The element may be a pattern, `for _, { a, b } in xs`.
struct ForExpr : Node {
  DEFINE_NODE(ForExpr)
  Name first{};            // the index; `_` when it is skipped
  Node* second = nullptr;  // optional: a pattern for the element
  bool bracketed = false;  // `[ body for ... ]`; has no fold
  Node* iterable = nullptr;
  Node* guard = nullptr;  // optional
  bool has_fold = false;
  Name accumulator{};
  Node* initial = nullptr;
  Node* body = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, second);
    detail::Visit(fn, iterable);
    detail::Visit(fn, guard);
    detail::Visit(fn, initial);
    detail::Visit(fn, body);
  }
};
static_assert(HasBody<ForExpr>);

// `(a, b) => body`
struct Lambda : Node {
  DEFINE_NODE(Lambda)
  std::vector<Name> params{};
  std::vector<Node*> param_types{};
  std::vector<Node*> param_patterns{};
  Node* body = nullptr;
  bool is_co = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, body);
    detail::VisitAll(fn, param_types);
    detail::VisitAll(fn, param_patterns);
  }
};
static_assert(HasBody<Lambda>);
static_assert(IsResumable<Lambda>);

// `#tag(:id, props) { children }`
struct UiElement : Node {
  DEFINE_NODE(UiElement)
  std::vector<Directive*> directives{};
  Name tag{};
  // `#button(:my-button, fill: red)`: a name for the element, first in its arguments, written with a colon.
  bool has_id = false;
  Name id{};
  bool has_props = false;
  std::vector<Node*> props{};  // Arg
  std::vector<ContractClause*> contracts{};
  bool has_children = false;
  bool is_ghost = false;
  // UiElement, Binding or SetRule, and expressions that stand for content: a
  // string (a text node), a `10px`/`50%`/`1fr` spacer, `when`, `if`, `for`,
  // `match`, or a call to a helper that returns a node.
  std::vector<Node*> children{};
  // Set by `mount`: this element stands for that expression (`inv.view(state.inv)`
  // for `#inv`). A parsed tree never has one.
  Node* expansion = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, directives);
    detail::VisitAll(fn, props);
    detail::VisitAll(fn, children);
    detail::VisitAll(fn, contracts);
    detail::Visit(fn, expansion);
  }
};
static_assert(HasDirectives<UiElement>);
static_assert(IsGhostable<UiElement>);
static_assert(HasContracts<UiElement>);

// `( expr )`, kept so tools can see the parentheses
struct Paren : Node {
  DEFINE_NODE(Paren)
  Node* inner = nullptr;
  bool is_ghost = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, inner);
  }
};
static_assert(IsGhostable<Paren>);

struct Unary : Node {
  enum Op : uint8_t { kNeg, kNot, kAddrOf };
  DEFINE_NODE(Unary)
  Op op = kNeg;
  Span op_span{};
  Node* operand = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, operand);
  }
};

struct Binary : Node {
  DEFINE_NODE(Binary)
  BinaryOp op = BinaryOp::kAdd;
  Span op_span{};
  Node* lhs = nullptr;
  Node* rhs = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, lhs);
    detail::Visit(fn, rhs);
  }
};

struct Cast : Node {
  DEFINE_NODE(Cast);
  Name target{};
  Node* value = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, value);
  }
};

// `object.member`, or `object?.member` when `optional` (None if `object` is)
struct Member : Node {
  DEFINE_NODE(Member)
  Node* object = nullptr;
  Name member{};
  bool optional = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, object);
  }
};

// `callee(args)`, or `callee?.(args)` when `optional`. An argument may be a
// Placeholder: `add(_, 10)` is a function still waiting for its first argument.
struct Call : Node {
  DEFINE_NODE(Call)
  Node* callee = nullptr;
  bool optional = false;
  std::vector<Node*> args{};
  std::vector<Node*> type_args{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, callee);
    detail::VisitAll(fn, args);
    detail::VisitAll(fn, type_args);
  }

  auto HasPlaceholder() const -> bool;
};

// `lhs |> stage`. Two forms:
//  - a call without any `_`, `x |> f(y)`: the value becomes the first
//    argument, so it is `f(x, y)`. `callee` and `args` hold the call.
//  - a stage with `_` in it, `x |> add(_, 10)` or `x |> _ + 1`: every `_` is the
//    value. `stage` holds the whole expression, and `callee` is null.
struct Pipe : Node {
  DEFINE_NODE(Pipe)
  PipeMode mode = PipeMode::kDefault;
  Node* lhs = nullptr;
  Node* callee = nullptr;  // VarRef, VariantRef, Member chain, or Paren
  std::vector<Node*> args{};
  Node* stage = nullptr;  // set instead of callee/args when the stage uses `_`

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, lhs);
    detail::Visit(fn, callee);
    detail::VisitAll(fn, args);
    detail::Visit(fn, stage);
  }
};
static_assert(HasPipeMode<Pipe>);

// `f <| x`: apply the function on the left to the value on the right.
// Right associative, so `f <| g <| x` is `f(g(x))`.
struct PipeBack : Node {
  DEFINE_NODE(PipeBack)
  PipeMode mode = PipeMode::kDefault;
  Node* function = nullptr;
  Node* argument = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, function);
    detail::Visit(fn, argument);
  }
};
static_assert(HasPipeMode<PipeBack>);

#define FOR_EACH_PIPE_FORK_KIND(V) \
  V(Eager)                         \
  V(Lazy)                          \
  V(Stream)

// clang-format off
enum class PipeForkKind : uint8_t {
#define KIND(Name) k##Name,
  FOR_EACH_PIPE_FORK_KIND(KIND)
#undef KIND
  kTotalNumberOfPipeForkKinds,
  kDefault = kEager,
};
// clang-format on

static inline auto ToString(const PipeForkKind rhs) -> std::string_view {
  switch (rhs) {
#define TO_STRING(Name)       \
  case PipeForkKind::k##Name: \
    return #Name;
    FOR_EACH_PIPE_FORK_KIND(TO_STRING)

#undef TO_STRING
    default:
      return "Unknown PipeForkKind";
  }
}

static inline auto operator<<(std::ostream& stream, const PipeForkKind& rhs) -> std::ostream& {
  return stream << ToString(rhs);
}

struct PipeFork : Node {
  DEFINE_NODE(PipeFork);
  PipeForkKind fork_kind = PipeForkKind::kEager;
  Node* input = nullptr;
  Node* ok_branch = nullptr;
  Node* err_branch = nullptr;

#define KIND_CHECK(Name)                       \
  inline auto Is##Name() const -> bool {       \
    return fork_kind == PipeForkKind::k##Name; \
  }

  FOR_EACH_PIPE_FORK_KIND(KIND_CHECK)
#undef KIND_CHECK

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, input);
    detail::Visit(fn, ok_branch);
    detail::Visit(fn, err_branch);
  }
};

struct StreamPipe : Node {
  DEFINE_NODE(StreamPipe);
  StreamPipeOp op = StreamPipeOp::kDefault;
  Node* lhs = nullptr;
  Node* rhs = nullptr;

#define CHECK(Name)                      \
  inline auto Is##Name() const -> bool { \
    return op == StreamPipeOp::k##Name;  \
  }

  FOR_EACH_STREAM_OP(CHECK)
#undef CHECK

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, lhs);
    detail::Visit(fn, rhs);
  }
};

struct BlackholeSink : Node {
  DEFINE_NODE(BlackholeSink)
};

struct ChannelOpNode : Node {
 protected:
  explicit ChannelOpNode(const Node::Kind kind) :
    Node(kind) {}

 public:
  std::vector<Node*> channels{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, channels);
  }
};

struct ChannelJoin : ChannelOpNode {
  _DEFINE_NODE(ChannelJoin, ChannelOpNode);
};

struct ChannelMerge : ChannelOpNode {
  _DEFINE_NODE(ChannelMerge, ChannelOpNode);
};

// `_` in an expression: the value of the enclosing `|>`, or the missing
// argument of a partial application.
struct Placeholder : Node {
  DEFINE_NODE(Placeholder)
};

// `a..b`, `a..=b`, `a..`, `..b`: a range of integers. `..` leaves out the
// end, `..=` includes it; a missing side is open.
struct RangeExpr : Node {
  DEFINE_NODE(RangeExpr)
  Node* begin = nullptr;  // optional
  Node* end = nullptr;    // optional
  bool inclusive = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, begin);
    detail::Visit(fn, end);
  }
};

// `value is pattern`: whether the value has that shape, and (in an `if`) a
// way to use what it matched.
struct IsExpr : Node {
  DEFINE_NODE(IsExpr)
  Node* value = nullptr;
  Node* pattern = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, value);
    detail::Visit(fn, pattern);
  }
};

// `object[index]`, or `object?.[index]` when `optional`. The index may be a
// RangeExpr, which makes it a slice: `s[1..3]`, `s[0..-1]`.
struct Index : Node {
  DEFINE_NODE(Index)
  Node* object = nullptr;
  Node* index = nullptr;
  bool optional = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, object);
    detail::Visit(fn, index);
  }
};

// ---- patterns ---------------------------------------------------------------

struct WildcardPattern : Node {
  DEFINE_NODE(WildcardPattern)
};

struct BindingPattern : Node {
  DEFINE_NODE(BindingPattern)
  Name name{};
};

struct NonePattern : Node {
  DEFINE_NODE(NonePattern)
};

// `Some(x)` or just `Circle`
struct VariantPattern : Node {
  DEFINE_NODE(VariantPattern)
  Name name{};
  Node* payload = nullptr;  // optional

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, payload);
  }
};

// `alias.Type` in a pattern: matches a message (or any value) that is of that
// type, whatever its variant. It is what `mount` uses to hand a mounted
// module's messages to that module's `update`.
struct TypePattern : Node {
  DEFINE_NODE(TypePattern)
  Name qualifier{};
  Name member{};
};

// `-1`, `10px`, `"x"`, `true`
struct LiteralPattern : Node {
  DEFINE_NODE(LiteralPattern)
  bool negated = false;
  Node* literal = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, literal);
  }
};

// `Point { x, y: 0, ...rest }` or `{ x, y }`: a record with some of its fields
// matched. A field with no `:` binds a name of its own name (a pun).
struct RecordPattern : Node {
  DEFINE_NODE(RecordPattern)
  bool has_type = false;
  Name type_name{};
  std::vector<Node*> fields{};  // FieldPattern
  bool has_rest = false;        // `...rest`, or a bare `...`
  Name rest{};                  // missing for a bare `...`

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, fields);
  }
};

// `name` or `name: pattern` inside a RecordPattern
struct FieldPattern : Node {
  DEFINE_NODE(FieldPattern)
  Name name{};
  Node* pattern = nullptr;  // null for a pun

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, pattern);
  }
};
static_assert(HasName<FieldPattern>);

// `0..10`, `0..=9`, `..0`, `100..`: a range of numbers or units; each end is a
// LiteralPattern.
struct RangePattern : Node {
  DEFINE_NODE(RangePattern)
  Node* begin = nullptr;  // optional
  Node* end = nullptr;    // optional
  bool inclusive = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, begin);
    detail::Visit(fn, end);
  }
};

struct LawDecl : Node {
  DEFINE_NODE(LawDecl);
  bool is_static = false;
  Name name{};
  std::vector<Node*> params{};
  Node* body = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, params);
    detail::Visit(fn, body);
  }
};
static_assert(HasName<LawDecl>);
static_assert(HasBody<LawDecl>);

struct ConceptDecl : Node {
  DEFINE_DECL_NODE(ConceptDecl);
  Name name{};
  std::vector<Directive*> directives{};
  std::vector<Name> type_params{};
  std::vector<Node*> bounds{};
  std::vector<Node*> members{};
  Node* alias_type = nullptr;
  Node* predicate = nullptr;
  bool is_pub = false;
  bool is_sealed = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, directives);
    detail::VisitAll(fn, bounds);
    detail::VisitAll(fn, members);
    detail::Visit(fn, alias_type);
  }
};
static_assert(HasName<ConceptDecl>);
static_assert(HasDirectives<ConceptDecl>);
static_assert(IsPublishable<ConceptDecl>);
static_assert(IsSealable<ConceptDecl>);

struct Defer : Node {
  DEFINE_NODE(Defer);
  Node* body = nullptr;
  bool desugared = false;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, body);
  }
};
static_assert(HasBody<Defer>);

struct RefType : Node {
  DEFINE_NODE(RefType);
  Node* inner = nullptr;
};

struct PtrType : Node {
  DEFINE_NODE(PtrType);
  Node* inner = nullptr;
};

struct PropagateError : Node {
  DEFINE_NODE(PropagateError);
  Node* target = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, target);
  }
};

struct ErrorCoalesce : Node {
  DEFINE_NODE(ErrorCoalesce);
  Node* lhs;
  Node* rhs;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, lhs);
    detail::Visit(fn, rhs);
  }
};

struct FailibleType : Node {
  DEFINE_NODE(FailibleType);
  Node* inner = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, inner);
  }
};

struct ChanType : Node {
  DEFINE_NODE(ChanType);
  ChanDir dir = ChanDir::kBoth;
  Node* inner = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, inner);
  }
};

struct ChannelSend : Node {
  DEFINE_NODE(ChannelSend);
  Node* channel = nullptr;
  Node* value = nullptr;
  bool is_blocking = true;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, channel);
    detail::Visit(fn, value);
  }
};

struct ChannelRecv : Node {
  DEFINE_NODE(ChannelRecv);
  Node* value = nullptr;
  bool is_blocking = true;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, value);
  }
};

struct SelectArm : Node {
  enum Mode : uint8_t {
    kDefault,
    kRecv,
    kSend,
  };

  DEFINE_NODE(SelectArm);
  Mode mode = kRecv;
  Name binding{};
  bool has_binding = false;
  Node* op = nullptr;
  Node* body = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, op);
    detail::Visit(fn, body);
  }
};
static_assert(HasBody<SelectArm>);

struct Select : Node {
  DEFINE_NODE(Select);
  std::vector<Node*> arms{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, arms);
  }
};

struct MacroDecl : Node {
  DEFINE_DECL_NODE(MacroDecl);
  std::vector<Directive*> directives{};
  bool is_pub = false;
  Name name{};
  std::vector<MacroArm> arms{};

  void ForEachChild(const NodeFn& fn) const override {
    detail::VisitAll(fn, directives);
  }
};
static_assert(IsPublishable<MacroDecl>);

struct MacroCall : Node {
  DEFINE_NODE(MacroCall);
  Name qualifier{};
  Name name{};
  Token::Kind open_delim = Token::kLParen;
  std::vector<TokenTree> args{};
  std::optional<TokenTree> body{};
  Node* expanded = nullptr;

  void ForEachChild(const NodeFn& fn) const override {
    detail::Visit(fn, expanded);
  }
};

#undef DEFINE_NODE
#undef DEFINE_DECL_NODE

inline auto Node::GetKindName() const -> const char* {
  switch (kind_) {
#define DEFINE_CASE(Name_) \
  case k##Name_:           \
    return #Name_;
    FOR_EACH_NODE(DEFINE_CASE)
#undef DEFINE_CASE
  }
  return "Unknown";
}

// The deepest node whose span touches `offset`; what an editor wants for
// hover, go to definition and completion. Null when the offset is outside
// the root. A tie between a parent and a child goes to the child.
auto FindNodeAt(const Node* root, uint32_t offset) -> const Node*;

// The chain of nodes from `root` down to FindNodeAt(root, offset).
auto FindPathAt(const Node* root, uint32_t offset) -> std::vector<const Node*>;
}  // namespace kura::cst

#endif  // KURA_SYNTAX_AST_H
