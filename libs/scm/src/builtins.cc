#include <iostream>
#include <print>

#include "compiler/frontend/syntax/parser.h"
#include "reflector.h"
#include "scheme.h"

namespace {
auto FormatValue(const scm::SchemeState& s, scm::Value v, char spec) -> std::string {
  if (spec == 'd' || spec == 'i')
    return v.IsInt() ? std::to_string(v.AsInt()) : "0";

  if (spec == 'x')
    return v.IsInt() ? std::format("{:x}", v.AsInt()) : "0";

  if (spec == 'X')
    return v.IsInt() ? std::format("{:X}", v.AsInt()) : "0";

  if (spec == 'c')
    return v.IsInt() ? std::string(1, static_cast<char>(v.AsInt())) : "";

  if (v.GetTag() == scm::Value::kTagObj && v.raw != 0) {
    const auto* obj = reinterpret_cast<const scm::HeapObj*>(v.raw);
    if (obj->kind == scm::ObjKind::kString)
      return std::string(static_cast<const scm::StringObj*>(obj)->view);
  }

  if (v.IsInt())
    return std::to_string(v.AsInt());

  if (v.IsSymbol())
    return std::string(s.SymbolName(v.AsSymbol()));

  if (v == scm::Value::True())
    return "true";

  if (v == scm::Value::False())
    return "false";

  if (v.IsNil())
    return "()";

  return scm::DatumToString(s, v);
}

auto LookupNamedArg(scm::SchemeState& s, scm::Value container, std::string_view key) -> scm::Value {
  if (container.GetTag() == scm::Value::kTagObj && container.raw != 0) {
    const auto* obj = reinterpret_cast<const scm::HeapObj*>(container.raw);
    if (obj->kind == scm::ObjKind::kTable) {
      const auto* tbl = static_cast<const scm::TableObj*>(obj);
      const uint64_t h = std::hash<std::string_view>{}(key);
      if (auto it = tbl->data.find(h); it != tbl->data.end())
        return it->second;

      return scm::Value::Void();
    }
  }

  for (scm::Value cur = container; cur.IsPair(); cur = scm::Cdr(cur)) {
    scm::Value entry = scm::Car(cur);
    if (!entry.IsPair())
      continue;

    scm::Value k = scm::Car(entry);
    bool match = false;
    if (k.IsSymbol()) {
      match = (s.SymbolName(k.AsSymbol()) == key);
    } else if (k.GetTag() == scm::Value::kTagObj && k.raw != 0) {
      const auto* obj = reinterpret_cast<const scm::HeapObj*>(k.raw);
      if (obj->kind == scm::ObjKind::kString) {
        match = (static_cast<const scm::StringObj*>(obj)->view == key);
      }
    }

    if (match) {
      scm::Value rest = scm::Cdr(entry);
      return rest.IsPair() ? scm::Car(rest) : rest;
    }
  }

  return scm::Value::Void();
}
}  // namespace

namespace scm {
void SchemeState::RegisterBuiltins() {
  DefineBuiltin("assert", [](SchemeState& s, std::span<const Value> args) -> Value {
    if (args.empty() || !args[0].IsTruthy()) {
      std::string msg = "assertion failed";
      if (args.size() >= 2) {
        const std::string_view user_msg = ExtractString(args[1]);
        msg = user_msg.empty() ? DatumToString(s, args[1]) : std::string(user_msg);
      }

      throw AssertionError(msg);
    }

    return Value::True();
  });

  DefineBuiltin("+", [](SchemeState&, std::span<const Value> args) -> Value {
    int64_t acc = 0;
    for (Value v : args)
      acc += v.AsInt();
    return Value::FromInt(acc);
  });

  DefineBuiltin("%", [](SchemeState& s, std::span<const Value> args) -> Value {
    if (args.empty())
      return s.MakeString("");

    const std::string_view fmt = ExtractString(args[0]);
    if (args.size() < 2)
      return s.MakeString(fmt);

    const Value arg = args[1];
    std::string out;
    out.reserve(fmt.size() + 32);

    size_t pos_idx = 0;
    auto next_positional = [&]() -> Value {
      if (arg.IsPair()) {
        Value cur = arg;
        for (size_t i = 0; i < pos_idx && cur.IsPair(); ++i)
          cur = Cdr(cur);

        ++pos_idx;
        return cur.IsPair() ? Car(cur) : Value::Void();
      }

      return (pos_idx++ == 0) ? arg : Value::Void();
    };

    for (size_t i = 0; i < fmt.size(); ++i) {
      if (fmt[i] != '%' || i + 1 >= fmt.size()) {
        out.push_back(fmt[i]);
        continue;
      }

      ++i;
      if (fmt[i] == '%') {
        out.push_back('%');
        continue;
      }

      if (fmt[i] == '(') {
        const size_t close = fmt.find(')', i + 1);
        if (close != std::string_view::npos && close + 1 < fmt.size()) {
          const std::string_view key = fmt.substr(i + 1, close - (i + 1));
          const char spec = fmt[close + 1];
          const Value val = LookupNamedArg(s, arg, key);
          if (val != Value::Void())
            out += FormatValue(s, val, spec);

          i = close + 1;
          continue;
        }
      }

      const Value val = next_positional();
      if (val != Value::Void())
        out += FormatValue(s, val, fmt[i]);
    }

    return s.MakeString(out);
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
  DefineBuiltin("parse", [](SchemeState& s, std::span<const Value> args) -> Value {
    if (args.empty())
      return Value::False();

    const std::string_view src_text = ExtractString(args[0]);
    const std::string_view name = (args.size() >= 2) ? ExtractString(args[1]) : "<eval>";

    auto parsed = kura::syntax::ParseText(std::string(name), std::string(src_text));
    if (!parsed)
      return Value::False();

    auto* tree = s.GetActiveArena()->New<std::unique_ptr<kura::syntax::SyntaxTree>>(std::move(parsed));
    s.SetCurrentSource(&(*tree)->GetSource());
    return Value::FromNode((*tree)->GetRoot());
  });
}
}  // namespace scm
