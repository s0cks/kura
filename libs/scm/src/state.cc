#include <cassert>
#include <string>
#include <string_view>

#include "compiler/frontend/syntax/diagnostic.h"
#include "compiler/frontend/syntax/diagnostic_codes.h"
#include "reflector.h"
#include "scheme.h"

namespace scm {
SchemeState::SchemeState() :
  global_env_(persistent_arena_.New<Env>()) {
  RegisterBuiltins();
#define INIT_SYMBOL_FIELD(Name) sym_##Name##_ = Intern(#Name);
  FOR_EACH_BUILTIN_SCHEME_SYMBOL(INIT_SYMBOL_FIELD)
#undef INIT_SYMBOL_FIELD

  sym_unquote_splicing_ = Intern("unquote-splicing");
  sym_set_ = Intern("set!");
  sym_let_star_ = Intern("let*");
}

SchemeState::~SchemeState() {
  delete reflector_;
}

auto SchemeState::AppendLists(Value a, Value b) -> Value {
  if (a.IsNil())
    return b;
  return Cons(Car(a), AppendLists(Cdr(a), b));
}

void SchemeState::DefineBuiltin(std::string_view name, BuiltinFn fn) {
  Symbol sym = Intern(name);
  global_env_->Define(sym, Value::FromObj(persistent_arena_.New<Builtin>(sym, fn)));
}

auto SchemeState::Intern(std::string_view name) -> Symbol {
  if (auto it = sym_to_id_.find(name); it != sym_to_id_.end())
    return it->second;

  std::string_view owned = persistent_arena_.InternString(name);
  Symbol id = static_cast<Symbol>(id_to_sym_.size());
  id_to_sym_.push_back(owned);
  sym_to_id_.emplace(owned, id);
  return id;
}

auto SchemeState::ExpandQuasiquote(Value form, Env* env, int depth) -> Value {
  if (!form.IsPair())
    return form;

  Value head = Car(form);
  if (head.IsSymbol()) {
    Symbol s = head.AsSymbol();
    if (s == sym_unquote_ && depth == 0)
      return Eval(Car(Cdr(form)), env);

    if (s == sym_quasiquote_)
      return Cons(head, Cons(ExpandQuasiquote(Car(Cdr(form)), env, depth + 1), Value::Nil()));

    if (s == sym_unquote_)
      return Cons(head, Cons(ExpandQuasiquote(Car(Cdr(form)), env, depth - 1), Value::Nil()));
  }

  if (head.IsPair() && Car(head).IsSymbol() && Car(head).AsSymbol() == sym_unquote_splicing_ && depth == 0) {
    Value spliced = Eval(Car(Cdr(head)), env);
    Value rest = ExpandQuasiquote(Cdr(form), env, depth);
    return AppendLists(spliced, rest);
  }

  return Cons(ExpandQuasiquote(head, env, depth), ExpandQuasiquote(Cdr(form), env, depth));
}

namespace {
auto ParseDiagnosticCode(std::string_view code_name) -> kura::syntax::DiagnosticCode {
#define MATCH_CODE(Name, Code, Desc) \
  if (code_name == #Name)            \
    return kura::syntax::DiagnosticCodes::k##Name;

  FOR_EACH_SYNTAX_DIAGNOSTIC(MATCH_CODE)
#undef MATCH_CODE
  return 0;
}
}  // namespace

void SchemeState::RegisterDiagnosticBuiltins(kura::syntax::DiagnosticList& diagnostics) {
  // (fmt "template {} {}" arg1 arg2 ...)
  DefineBuiltin("fmt", [](SchemeState& s, std::span<const Value> args) -> Value {
    if (args.empty())
      return s.MakeString("");

    std::string_view templ = ExtractString(args[0]);
    std::string out;
    out.reserve(templ.size() + 32);

    size_t arg_idx = 1;
    size_t pos = 0;
    while (pos < templ.size()) {
      size_t brace = templ.find("{}", pos);
      if (brace == std::string_view::npos) {
        out.append(templ.substr(pos));
        break;
      }
      out.append(templ.substr(pos, brace - pos));
      if (arg_idx < args.size()) {
        Value v = args[arg_idx++];
        if (v.IsInt()) {
          out.append(std::to_string(v.AsInt()));
        } else if (v.IsSymbol()) {
          out.append(s.SymbolName(v.AsSymbol()));
        } else {
          out.append(ExtractString(v));
        }
      }
      pos = brace + 2;
    }
    return s.MakeString(out);
  });

  DefineBuiltin("node-children", [](scm::SchemeState& s, std::span<const scm::Value> args) -> scm::Value {
    if (args.empty() || !args[0].IsNode())
      return scm::Value::Nil();
    const auto* node =
        static_cast<const kura::syntax::Node*>(reinterpret_cast<const void*>(args[0].raw & ~scm::Value::kTagMask));
    std::vector<const kura::syntax::Node*> kids;
    node->ForEachChild([&kids](const kura::syntax::Node* child) {
      kids.push_back(child);
    });
    Value list = Value::Nil();
    for (size_t i = kids.size(); i > 0; --i) {
      list = s.Cons(Value::FromNode(kids[i - 1]), list);
    }
    return list;
  });

  // (emit-diag-impl! 'warning 'CalledTodoFn span msg label extras-alist)
  DefineBuiltin("emit-diag-impl!", [&diagnostics](SchemeState& s, std::span<const Value> args) -> Value {
    if (args.size() < 5 || !args[0].IsSymbol() || !args[1].IsSymbol())
      return Value::Void();

    std::string_view sev = s.SymbolName(args[0].AsSymbol());
    const auto code = ParseDiagnosticCode(s.SymbolName(args[1].AsSymbol()));
    const kura::Span span = ExtractSpan(args[2]);
    std::string msg(ExtractString(args[3]));
    std::string label(ExtractString(args[4]));

    auto& builder = (sev == "error") ? diagnostics.Error(code, span, std::move(msg), std::move(label))
                  : (sev == "style") ? diagnostics.Style(code, span, std::move(msg), std::move(label))
                                     : diagnostics.Warning(code, span, std::move(msg), std::move(label));

    if (args.size() >= 6) {
      const Symbol sym_label = s.Intern("label");
      const Symbol sym_help = s.Intern("help");
      const Symbol sym_fix = s.Intern("fix");

      for (Value cur = args[5]; cur.IsPair(); cur = Cdr(cur)) {
        Value entry = Car(cur);
        if (!entry.IsPair() || !Car(entry).IsSymbol())
          continue;

        const Symbol tag = Car(entry).AsSymbol();
        Value rest = Cdr(entry);

        if (tag == sym_label && rest.IsPair() && Cdr(rest).IsPair()) {
          builder.WithLabel(ExtractSpan(Car(rest)), std::string(ExtractString(Car(Cdr(rest)))));
        } else if (tag == sym_help && rest.IsPair()) {
          builder.WithHelp(std::string(ExtractString(Car(rest))));
        } else if (tag == sym_fix && rest.IsPair()) {
          Value edits = rest;
          if (Car(edits).GetTag() == Value::kTagObj &&
              reinterpret_cast<const HeapObj*>(Car(edits).raw)->kind == ObjKind::kString) {
            edits = Cdr(edits);
          }

          for (Value ed = edits; ed.IsPair(); ed = Cdr(ed)) {
            Value pair = Car(ed);
            if (pair.IsPair() && Cdr(pair).IsPair()) {
              builder.WithSuggestion(kura::syntax::TextEdit{
                  kura::syntax::TextEdit::Kind::kFix,
                  ExtractSpan(Car(pair)),
                  std::string(ExtractString(Car(Cdr(pair)))),
              });
            }
          }
        }
      }
    }
    return Value::Void();
  });
}

void SchemeState::RegisterPrelude(const std::string_view rhs) {
  Reader reader(*this, rhs);
  while (true) {
    Value form = reader.Read();
    if (form.IsEof())
      break;

    Eval(form, GlobalEnv());
  }
}
}  // namespace scm
