#ifndef KURA_SCHEME_REFLECTOR_H
#define KURA_SCHEME_REFLECTOR_H

#include <cstddef>
#include <unordered_map>
#include <vector>

#include "compiler/frontend/syntax/ast.h"
#include "scheme.h"

namespace scm {
enum class FieldKind : uint8_t {
  kNodePtr,    // Node*
  kNodeVec,    // std::vector<Node*>
  kName,       // Name
  kNameVec,    // std::vector<Name>
  kBool,       // bool
  kString,     // std::string
  kStringVec,  // std::vector<std::string>
  kSpan,       // Span
  kArgForm,    // Arg::Form
  kUnit,       // UnitLit::Unit
  kUnaryOp,    // Unary::Op
  kBinaryOp,   // Binary::Op
  kUpdateOp,   // UpdateEntry::Op
  kAssertOp,   // kura::AssertOp
  kInt64,      // int64_t
};

struct FieldDesc {
  size_t offset;
  FieldKind kind;
};

// Counted from the node list itself so adding a node kind can't leave the
// field table too small (it used to be sized by the then-last kind).
#define SCM_COUNT_NODE_KIND(Name) +1
inline constexpr size_t kNumNodeKinds = 0 FOR_EACH_NODE(SCM_COUNT_NODE_KIND);
#undef SCM_COUNT_NODE_KIND

class AstReflector {
  SchemeState* vm_;
  // Indexed by static_cast<size_t>(Node::Kind)
  std::vector<std::unordered_map<Symbol, FieldDesc>> table_;

  void Register(kura::syntax::Node::Kind kind, std::string_view field_name, size_t offset, FieldKind fkind) {
    table_[static_cast<size_t>(kind)].emplace(vm_->Intern(field_name), FieldDesc{offset, fkind});
  }

  template <typename EnumT>
  auto EnumToSymbol(EnumT val) -> Value {
    // Map enum values to interned Scheme symbols matching C++ names
    return Value::FromSymbol(vm_->Intern(EnumName(val)));
  }

 public:
  explicit AstReflector(SchemeState* vm) :
    vm_(vm),
    table_(kNumNodeKinds) {
#define FIELD(Struct, Member, Kind) \
  Register(kura::syntax::Struct::kKind, #Member, offsetof(kura::syntax::Struct, Member), FieldKind::Kind)

    // TODO(@s0cks): remove this diagnostics push/pop
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
    FIELD(Directive, name, kName);
    FIELD(Directive, has_parens, kBool);
    FIELD(Directive, args, kNodeVec);

    FIELD(Arg, form, kArgForm);
    FIELD(Arg, name, kName);
    FIELD(Arg, value, kNodePtr);

    FIELD(Param, name, kName);
    FIELD(Param, type, kNodePtr);
    FIELD(Param, pattern, kNodePtr);

    FIELD(Field, name, kName);
    FIELD(Field, optional, kBool);
    FIELD(Field, type, kNodePtr);

    FIELD(Module, items, kNodeVec);

    FIELD(TypeDecl, directives, kNodeVec);
    FIELD(TypeDecl, name, kName);
    FIELD(TypeDecl, type_params, kNameVec);
    FIELD(TypeDecl, type, kNodePtr);

    FIELD(FnDecl, directives, kNodeVec);
    FIELD(FnDecl, name, kName);
    FIELD(FnDecl, params, kNodeVec);
    FIELD(FnDecl, result, kNodePtr);
    FIELD(FnDecl, set_rules, kNodeVec);
    FIELD(FnDecl, body, kNodePtr);

    FIELD(BenchmarkDecl, directives, kNodeVec);
    FIELD(BenchmarkDecl, name, kString);
    FIELD(BenchmarkDecl, param, kNodePtr);
    FIELD(BenchmarkDecl, body, kNodePtr);

    FIELD(TestDecl, directives, kNodeVec);
    FIELD(TestDecl, name, kString);
    FIELD(TestDecl, body, kNodePtr);

    FIELD(Assert, op, kAssertOp);
    FIELD(Assert, cond, kNodePtr);
    FIELD(Assert, message, kNodePtr);

    FIELD(ExternDecl, directives, kNodeVec);
    FIELD(ExternDecl, has_symbol, kBool);
    FIELD(ExternDecl, symbol_span, kSpan);
    FIELD(ExternDecl, symbol, kString);
    FIELD(ExternDecl, c_name, kName);
    FIELD(ExternDecl, params, kNodeVec);
    FIELD(ExternDecl, variadic, kBool);
    FIELD(ExternDecl, result, kNodePtr);
    FIELD(ExternDecl, body, kNodePtr);

    FIELD(UseDecl, directives, kNodeVec);
    FIELD(UseDecl, has_header, kBool);
    FIELD(UseDecl, header_span, kSpan);
    FIELD(UseDecl, header, kString);
    FIELD(UseDecl, has_alias, kBool);
    FIELD(UseDecl, alias, kName);

    FIELD(MountDecl, directives, kNodeVec);
    FIELD(MountDecl, alias, kName);

    FIELD(Binding, directives, kNodeVec);
    FIELD(Binding, is_let, kBool);
    FIELD(Binding, name, kName);
    FIELD(Binding, pattern, kNodePtr);
    FIELD(Binding, annotation, kNodePtr);
    FIELD(Binding, value, kNodePtr);

    FIELD(SetRule, tag, kName);
    FIELD(SetRule, has_props, kBool);
    FIELD(SetRule, props, kNodeVec);

    FIELD(StaticAssert, condition, kNodePtr);
    FIELD(StaticAssert, message, kNodePtr);

    // Types
    FIELD(NamedType, name, kName);
    FIELD(NamedType, args, kNodeVec);
    FIELD(NamedType, is_optional, kBool);

    FIELD(VariantType, name, kName);
    FIELD(VariantType, payload, kNodePtr);

    FIELD(QualifiedType, qualifier, kName);
    FIELD(QualifiedType, member, kName);
    FIELD(QualifiedType, args, kNodeVec);

    FIELD(RecordType, fields, kNodeVec);

    FIELD(FunctionType, params, kNodeVec);
    FIELD(FunctionType, result, kNodePtr);

    FIELD(UnionType, members, kNodeVec);

    // Literals
    FIELD(NumberLit, text, kString);
    FIELD(StringLit, value, kString);
    FIELD(StringTemplate, texts, kStringVec);
    FIELD(StringTemplate, exprs, kNodeVec);
    FIELD(BoolLit, value, kBool);
    FIELD(UnitLit, unit, kUnit);
    FIELD(UnitLit, text, kString);

    // Expressions
    FIELD(VarRef, name, kName);
    FIELD(VariantRef, name, kName);
    FIELD(SeqLit, elements, kNodeVec);
    FIELD(TupleType, elements, kNodeVec);
    FIELD(TupleLit, elements, kNodeVec);
    FIELD(TuplePattern, elements, kNodeVec);
    FIELD(TuplePattern, rest_index, kInt64);
    FIELD(TuplePattern, rest, kName);
    FIELD(RecordLit, entries, kNodeVec);

    FIELD(UpdateEntry, path, kNameVec);
    FIELD(UpdateEntry, op, kUpdateOp);
    FIELD(UpdateEntry, op_span, kSpan);
    FIELD(UpdateEntry, value, kNodePtr);

    FIELD(RecordUpdate, base, kNodePtr);
    FIELD(RecordUpdate, entries, kNodeVec);

    FIELD(Block, statements, kNodeVec);
    FIELD(Block, result, kNodePtr);

    FIELD(IfExpr, condition, kNodePtr);
    FIELD(IfExpr, then_branch, kNodePtr);
    FIELD(IfExpr, else_branch, kNodePtr);

    FIELD(WhenExpr, condition, kNodePtr);
    FIELD(WhenExpr, body, kNodePtr);

    FIELD(MatchArm, pattern, kNodePtr);
    FIELD(MatchArm, guard, kNodePtr);
    FIELD(MatchArm, body, kNodePtr);

    FIELD(MatchExpr, scrutinee, kNodePtr);
    FIELD(MatchExpr, arms, kNodeVec);

    FIELD(ForExpr, first, kName);
    FIELD(ForExpr, second, kNodePtr);
    FIELD(ForExpr, bracketed, kBool);
    FIELD(ForExpr, iterable, kNodePtr);
    FIELD(ForExpr, guard, kNodePtr);
    FIELD(ForExpr, has_fold, kBool);
    FIELD(ForExpr, accumulator, kName);
    FIELD(ForExpr, initial, kNodePtr);
    FIELD(ForExpr, body, kNodePtr);

    FIELD(Lambda, params, kNameVec);
    FIELD(Lambda, param_patterns, kNodeVec);
    FIELD(Lambda, body, kNodePtr);

    FIELD(UiElement, directives, kNodeVec);
    FIELD(UiElement, tag, kName);
    FIELD(UiElement, has_id, kBool);
    FIELD(UiElement, id, kName);
    FIELD(UiElement, has_props, kBool);
    FIELD(UiElement, props, kNodeVec);
    FIELD(UiElement, has_children, kBool);
    FIELD(UiElement, children, kNodeVec);
    FIELD(UiElement, expansion, kNodePtr);

    FIELD(Paren, inner, kNodePtr);
    FIELD(Unary, op, kUnaryOp);
    FIELD(Unary, op_span, kSpan);
    FIELD(Unary, operand, kNodePtr);

    FIELD(Binary, op, kBinaryOp);
    FIELD(Binary, op_span, kSpan);
    FIELD(Binary, lhs, kNodePtr);
    FIELD(Binary, rhs, kNodePtr);

    FIELD(Cast, target, kName);
    FIELD(Cast, value, kNodePtr);

    FIELD(Member, object, kNodePtr);
    FIELD(Member, member, kName);
    FIELD(Member, optional, kBool);

    FIELD(Call, callee, kNodePtr);
    FIELD(Call, optional, kBool);
    FIELD(Call, args, kNodeVec);

    FIELD(Pipe, lhs, kNodePtr);
    FIELD(Pipe, callee, kNodePtr);
    FIELD(Pipe, args, kNodeVec);
    FIELD(Pipe, stage, kNodePtr);

    FIELD(PipeBack, function, kNodePtr);
    FIELD(PipeBack, argument, kNodePtr);

    FIELD(RangeExpr, begin, kNodePtr);
    FIELD(RangeExpr, end, kNodePtr);
    FIELD(RangeExpr, inclusive, kBool);

    FIELD(IsExpr, value, kNodePtr);
    FIELD(IsExpr, pattern, kNodePtr);

    FIELD(Index, object, kNodePtr);
    FIELD(Index, index, kNodePtr);
    FIELD(Index, optional, kBool);

    // TODO(@s0cks): add back when Slices exist
    //  FIELD(Slice, value, kNodePtr);
    //  FIELD(Slice, start, kNodePtr);
    //  FIELD(Slice, end, kNodePtr);
    //  FIELD(Slice, optional, kBool);

    // Patterns
    FIELD(BindingPattern, name, kName);
    FIELD(VariantPattern, name, kName);
    FIELD(VariantPattern, payload, kNodePtr);
    FIELD(TypePattern, qualifier, kName);
    FIELD(TypePattern, member, kName);
    FIELD(LiteralPattern, negated, kBool);
    FIELD(LiteralPattern, literal, kNodePtr);

    FIELD(RecordPattern, has_type, kBool);
    FIELD(RecordPattern, type_name, kName);
    FIELD(RecordPattern, fields, kNodeVec);
    FIELD(RecordPattern, has_rest, kBool);
    FIELD(RecordPattern, rest, kName);

    FIELD(FieldPattern, name, kName);
    FIELD(FieldPattern, pattern, kNodePtr);

    FIELD(RangePattern, begin, kNodePtr);
    FIELD(RangePattern, end, kNodePtr);
    FIELD(RangePattern, inclusive, kBool);

#undef FIELD
#pragma clang diagnostic pop
  }

  auto Find(const kura::syntax::Node* node, Symbol field) const -> const FieldDesc* {
    if (node == nullptr)
      return nullptr;

    const auto kind_idx = static_cast<size_t>(node->GetKind());
    if (kind_idx >= table_.size())
      return nullptr;
    const auto& map = table_[kind_idx];
    auto it = map.find(field);
    return it != map.end() ? &it->second : nullptr;
  }

  // (node-field node 'field)
  auto GetField(const kura::syntax::Node* node, Symbol field) -> Value {
    const FieldDesc* desc = Find(node, field);
    if (desc == nullptr)
      return Value::False();

    const auto* base = reinterpret_cast<const char*>(node) + desc->offset;

    switch (desc->kind) {
      case FieldKind::kNodePtr:
        return Value::FromNode(*reinterpret_cast<kura::syntax::Node* const*>(base));

      case FieldKind::kNodeVec: {
        const auto& vec = *reinterpret_cast<const std::vector<kura::syntax::Node*>*>(base);
        Value list = Value::Nil();
        for (size_t i = vec.size(); i > 0; --i) {
          list = vm_->Cons(Value::FromNode(vec[i - 1]), list);
        }

        return list;
      }

      case FieldKind::kName: {
        const auto& n = *reinterpret_cast<const kura::syntax::Name*>(base);
        return n.missing ? Value::False() : vm_->MakeString(n.GetValue());
      }

      case FieldKind::kNameVec: {
        const auto& vec = *reinterpret_cast<const std::vector<kura::syntax::Name>*>(base);
        Value list = Value::Nil();
        for (size_t i = vec.size(); i > 0; --i) {
          Value item = vec[i - 1].missing ? Value::False() : vm_->MakeString(vec[i - 1].GetValue());
          list = vm_->Cons(item, list);
        }

        return list;
      }
      case FieldKind::kBool:
        return Value::Bool(*reinterpret_cast<const bool*>(base));

      case FieldKind::kString:
        return vm_->MakeString(*reinterpret_cast<const std::string*>(base));

      case FieldKind::kStringVec: {
        const auto& vec = *reinterpret_cast<const std::vector<std::string>*>(base);
        Value list = Value::Nil();
        for (size_t i = vec.size(); i > 0; --i) {
          list = vm_->Cons(vm_->MakeString(vec[i - 1]), list);
        }

        return list;
      }

      case FieldKind::kSpan:
        return vm_->MakeSpan(*reinterpret_cast<const kura::Span*>(base));

      case FieldKind::kInt64:
        return Value::FromInt(*reinterpret_cast<const int64_t*>(base));

      case FieldKind::kArgForm: {
        auto f = *reinterpret_cast<const kura::syntax::Arg::Form*>(base);
        switch (f) {
          case kura::syntax::Arg::kNamed:
            return Value::FromSymbol(vm_->Intern("kNamed"));
          case kura::syntax::Arg::kSpread:
            return Value::FromSymbol(vm_->Intern("kSpread"));
          case kura::syntax::Arg::kPositional:
            return Value::FromSymbol(vm_->Intern("kPositional"));
          case kura::syntax::Arg::kPun:
            return Value::FromSymbol(vm_->Intern("kPun"));
        }

        return Value::False();
      }

      // (kUnit, kUnaryOp, kBinaryOp, kUpdateOp, kAssertOp follow the exact same switch pattern)
      default:
        return Value::False();
    }
  }

  // (node-name-span node 'field) -> returns Name::span
  auto GetNameSpan(const kura::syntax::Node* node, Symbol field) -> Value {
    const FieldDesc* desc = Find(node, field);
    if (desc == nullptr || desc->kind != FieldKind::kName)
      return Value::False();
    const auto& n = *reinterpret_cast<const kura::syntax::Name*>(reinterpret_cast<uintptr_t>(node) + desc->offset);
    return vm_->MakeSpan(n.span);
  }

  // (node-missing? node 'field) -> returns Name::missing
  auto IsNameMissing(const kura::syntax::Node* node, Symbol field) -> Value {
    const FieldDesc* desc = Find(node, field);
    if (desc == nullptr || desc->kind != FieldKind::kName)
      return Value::True();
    const auto& n = *reinterpret_cast<const kura::syntax::Name*>(reinterpret_cast<uintptr_t>(node) + desc->offset);
    return Value::Bool(n.missing);
  }
};

}  // namespace scm

#endif  // KURA_SCHEME_REFLECTOR_H
