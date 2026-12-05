#include <iostream>
#include <print>

#include "reflector.h"
#include "scheme.h"

namespace scm {
void SchemeState::RegisterBuiltins() {
  // ---- Arithmetic & Comparison ----
  DefineBuiltin("+", [](SchemeState&, std::span<const Value> args) -> Value {
    int64_t acc = 0;
    for (Value v : args)
      acc += v.AsInt();
    return Value::FromInt(acc);
  });
  DefineBuiltin("print!", [](SchemeState&, std::span<const Value> args) -> Value {
    const std::string_view message = static_cast<StringObj*>(reinterpret_cast<HeapObj*>(args[0].raw))->view;
    std::cout << message << std::endl;
    return Value::Nil();
  });
  DefineBuiltin("span-text", [](SchemeState& s, std::span<const Value> args) -> Value {
    if (args.empty() || s.current_source_ == nullptr)
      return s.MakeString("");
    const kura::Span sp = ExtractSpan(args[0]);
    return s.MakeString(s.current_source_->GetText(sp));
  });

  DefineBuiltin("-", [](SchemeState&, std::span<const Value> args) -> Value {
    if (args.empty())
      return Value::FromInt(0);
    if (args.size() == 1)
      return Value::FromInt(-args[0].AsInt());
    int64_t acc = args[0].AsInt();
    for (size_t i = 1; i < args.size(); ++i)
      acc -= args[i].AsInt();
    return Value::FromInt(acc);
  });

  DefineBuiltin("*", [](SchemeState&, std::span<const Value> args) -> Value {
    int64_t acc = 1;
    for (Value v : args)
      acc *= v.AsInt();
    return Value::FromInt(acc);
  });

  DefineBuiltin("=", [](SchemeState&, std::span<const Value> args) -> Value {
    return Value::Bool(args.size() >= 2 && args[0].AsInt() == args[1].AsInt());
  });

  DefineBuiltin("<", [](SchemeState&, std::span<const Value> args) -> Value {
    return Value::Bool(args.size() >= 2 && args[0].AsInt() < args[1].AsInt());
  });

  DefineBuiltin(">=", [](SchemeState&, std::span<const Value> args) -> Value {
    return Value::Bool(args.size() >= 2 && args[0].AsInt() >= args[1].AsInt());
  });

  // ---- Equivalence & Predicates ----
  DefineBuiltin("eq?", [](SchemeState&, std::span<const Value> args) -> Value {
    return Value::Bool(args.size() >= 2 && args[0] == args[1]);
  });

  DefineBuiltin("equal?", [](SchemeState&, std::span<const Value> args) -> Value {
    return Value::Bool(args.size() >= 2 && EqualValues(args[0], args[1]));
  });

  DefineBuiltin("null?", [](SchemeState&, std::span<const Value> args) -> Value {
    return Value::Bool(!args.empty() && args[0].IsNil());
  });

  DefineBuiltin("pair?", [](SchemeState&, std::span<const Value> args) -> Value {
    return Value::Bool(!args.empty() && args[0].IsPair());
  });

  DefineBuiltin("not", [](SchemeState&, std::span<const Value> args) -> Value {
    return Value::Bool(!args.empty() && !args[0].IsTruthy());
  });

  // ---- Pairs & Lists ----
  DefineBuiltin("cons", [](SchemeState& s, std::span<const Value> args) -> Value {
    return s.Cons(args[0], args[1]);
  });

  DefineBuiltin("car", [](SchemeState&, std::span<const Value> args) -> Value {
    return Car(args[0]);
  });

  DefineBuiltin("cdr", [](SchemeState&, std::span<const Value> args) -> Value {
    return Cdr(args[0]);
  });

  DefineBuiltin("list", [](SchemeState& s, std::span<const Value> args) -> Value {
    Value out = Value::Nil();
    for (size_t i = args.size(); i > 0; --i) {
      out = s.Cons(args[i - 1], out);
    }
    return out;
  });

  DefineBuiltin("append", [](SchemeState& s, std::span<const Value> args) -> Value {
    if (args.empty())
      return Value::Nil();
    Value out = args.back();
    for (size_t i = args.size() - 1; i > 0; --i)
      out = s.AppendLists(args[i - 1], out);
    return out;
  });

  // ---- Hash Tables (used by collect-todo-fns & cross-node rules) ----
  DefineBuiltin("make-table", [](SchemeState& s, std::span<const Value>) -> Value {
    return s.MakeTable();
  });

  DefineBuiltin("table-set!", [](SchemeState&, std::span<const Value> args) -> Value {
    auto* tbl = reinterpret_cast<TableObj*>(args[0].raw);
    // Hash strings by content so distinct StringObj allocations with identical text match
    uint64_t key = args[1].raw;
    if (args[1].GetTag() == Value::kTagObj && reinterpret_cast<HeapObj*>(args[1].raw)->kind == ObjKind::kString) {
      key = std::hash<std::string_view>{}(static_cast<StringObj*>(reinterpret_cast<HeapObj*>(args[1].raw))->view);
    }
    tbl->data[key] = args[2];
    return Value::Void();
  });

  DefineBuiltin("table-ref", [](SchemeState&, std::span<const Value> args) -> Value {
    auto* tbl = reinterpret_cast<TableObj*>(args[0].raw);
    uint64_t key = args[1].raw;
    if (args[1].GetTag() == Value::kTagObj && reinterpret_cast<HeapObj*>(args[1].raw)->kind == ObjKind::kString) {
      key = std::hash<std::string_view>{}(static_cast<StringObj*>(reinterpret_cast<HeapObj*>(args[1].raw))->view);
    }
    auto it = tbl->data.find(key);
    return it != tbl->data.end() ? it->second : Value::False();
  });

  DefineBuiltin("table-has?", [](SchemeState&, std::span<const Value> args) -> Value {
    auto* tbl = reinterpret_cast<TableObj*>(args[0].raw);
    uint64_t key = args[1].raw;
    if (args[1].GetTag() == Value::kTagObj && reinterpret_cast<HeapObj*>(args[1].raw)->kind == ObjKind::kString) {
      key = std::hash<std::string_view>{}(static_cast<StringObj*>(reinterpret_cast<HeapObj*>(args[1].raw))->view);
    }
    return Value::Bool(tbl->data.contains(key));
  });

  DefineBuiltin("table-empty?", [](SchemeState&, std::span<const Value> args) -> Value {
    return Value::Bool(reinterpret_cast<TableObj*>(args[0].raw)->data.empty());
  });

  reflector_ = new AstReflector(this);
  DefineBuiltin("node-kind", [](scm::SchemeState& s, std::span<const scm::Value> args) -> scm::Value {
    if (args.empty() || !args[0].IsNode())
      return scm::Value::False();
    const auto* node =
        static_cast<const kura::syntax::Node*>(reinterpret_cast<const void*>(args[0].raw & ~scm::Value::kTagMask));
    return scm::Value::FromSymbol(s.Intern(node->GetKindName()));
  });

  DefineBuiltin("node-field", [](scm::SchemeState& s, std::span<const scm::Value> args) -> scm::Value {
    if (args.size() < 2 || !args[0].IsNode() || !args[1].IsSymbol())
      return scm::Value::False();
    const auto* node =
        static_cast<const kura::syntax::Node*>(reinterpret_cast<const void*>(args[0].raw & ~scm::Value::kTagMask));
    return s.reflector_->GetField(node, args[1].AsSymbol());
  });

  DefineBuiltin("node-name-span", [](scm::SchemeState& s, std::span<const scm::Value> args) -> scm::Value {
    if (args.size() < 2 || !args[0].IsNode() || !args[1].IsSymbol())
      return scm::Value::False();
    const auto* node =
        static_cast<const kura::syntax::Node*>(reinterpret_cast<const void*>(args[0].raw & ~scm::Value::kTagMask));
    return s.reflector_->GetNameSpan(node, args[1].AsSymbol());
  });

  DefineBuiltin("node-missing?", [](scm::SchemeState& s, std::span<const scm::Value> args) -> scm::Value {
    if (args.size() < 2 || !args[0].IsNode() || !args[1].IsSymbol())
      return scm::Value::True();
    const auto* node =
        static_cast<const kura::syntax::Node*>(reinterpret_cast<const void*>(args[0].raw & ~scm::Value::kTagMask));
    return s.reflector_->IsNameMissing(node, args[1].AsSymbol());
  });

  DefineBuiltin("node-span", [](SchemeState& s, std::span<const Value> args) -> Value {
    if (args.empty() || !args[0].IsNode())
      return Value::False();
    const auto* node =
        static_cast<const kura::syntax::Node*>(reinterpret_cast<const void*>(args[0].raw & ~Value::kTagMask));
    return s.MakeSpan(node->span);
  });
}
}  // namespace scm
