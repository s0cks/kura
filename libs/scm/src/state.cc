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
  RegisterPrelude();
}

SchemeState::~SchemeState() {
  delete reflector_;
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

auto ExtractString(Value v) -> std::string_view {
  if (v.GetTag() == Value::kTagObj && v.raw != 0) {
    const auto* obj = reinterpret_cast<const HeapObj*>(v.raw);
    if (obj->kind == ObjKind::kString) {
      return static_cast<const StringObj*>(obj)->view;
    }
  }
  return "";
}

auto ExtractSpan(Value v) -> kura::Span {
  if (v.GetTag() == Value::kTagObj && v.raw != 0) {
    const auto* obj = reinterpret_cast<const HeapObj*>(v.raw);
    if (obj->kind == ObjKind::kSpan) {
      return static_cast<const SpanObj*>(obj)->span;
    }
  }
  return kura::Span{};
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
          for (Value ed = rest; ed.IsPair(); ed = Cdr(ed)) {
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

void SchemeState::RegisterPrelude() {
  static constexpr const auto kPreludeSource = R"(
    ;; ---- List & Set Helpers -------------------------------------------------
    (define (member item lst)
      (cond
        ((null? lst) #f)
        ((equal? item (car lst)) lst)
        (else (member item (cdr lst)))))

    (define (for-each fn lst)
      (unless (null? lst)
        (fn (car lst))
        (for-each fn (cdr lst))))

    (define (fold-left fn acc lst)
      (if (null? lst)
          acc
          (fold-left fn (fn acc (car lst)) (cdr lst))))

    ;; ---- AST & Diagnostic Helpers -------------------------------------------
    (define (node-is? node kind)
      (and node (eq? (node-kind node) kind)))

    (define (node-name node field)
      (node-field node field))

    (define (emit-warning! code span msg label . extras)
      (emit-diag-impl! 'warning code span msg label
                       (if (null? extras) '() (car extras))))

    (define (emit-error! code span msg label . extras)
      (emit-diag-impl! 'error code span msg label
                       (if (null? extras) '() (car extras))))

    (define (emit-style! code span msg label . extras)
      (emit-diag-impl! 'style code span msg label
                       (if (null? extras) '() (car extras))))

    ;; ---- Pattern Binding Extraction -----------------------------------------
    (define (collect-pattern-names pat acc)
      (if (not pat)
          acc
          (let* ((acc1
                  (case (node-kind pat)
                    ((BindingPattern)
                     (let ((n (node-name pat 'name)))
                       (if n (cons n acc) acc)))
                    ((FieldPattern)
                     (let ((n (node-name pat 'name)))
                       (if (and n (not (node-field pat 'pattern)))
                           (cons n acc)
                           acc)))
                    ((RecordPattern)
                     (let ((r (node-name pat 'rest)))
                       (if (and (node-field pat 'has_rest) r)
                           (cons r acc)
                           acc)))
                    ((TuplePattern)
                     (let ((r (node-name pat 'rest)))
                       (if (and (>= (node-field pat 'rest_index) 0) r)
                           (cons r acc)
                           acc)))
                    (else acc))))
            (fold-left (lambda (st child) (collect-pattern-names child st))
                       acc1
                       (node-children pat)))))

    ;; ---- Lexical Scope Walker -----------------------------------------------
    (define (walk-with-lexical-scopes root visitor)
      (define (step node shadowed)
        (when node
          (let ((recurse (lambda (child s) (step child s)))
                (recurse-children
                  (lambda (n s)
                    (for-each (lambda (c) (step c s)) (node-children n)))))
            (visitor node shadowed recurse recurse-children))))
      (step root '()))

    (define (propagate-lexical-scope node shadowed recurse recurse-children)
      (case (node-kind node)
        ((FnDecl)
         (let ((s1 (fold-left
                     (lambda (acc p)
                       (let* ((acc2 (collect-pattern-names (node-field p 'pattern) acc))
                              (pname (node-name p 'name)))
                         (if pname (cons pname acc2) acc2)))
                     shadowed
                     (node-field node 'params))))
           (recurse (node-field node 'body) s1)))

        ((Block)
         (let ((s1 (fold-left
                     (lambda (acc stmt)
                       (if (node-is? stmt 'Binding)
                           (begin
                             (recurse (node-field stmt 'value) acc)
                             (if (node-field stmt 'is_let)
                                 (let ((pat (node-field stmt 'pattern))
                                       (bname (node-name stmt 'name)))
                                   (cond
                                     (pat (collect-pattern-names pat acc))
                                     (bname (cons bname acc))
                                     (else acc)))
                                 acc))
                           (begin
                             (recurse stmt acc)
                             acc)))
                     shadowed
                     (node-field node 'statements))))
           (recurse (node-field node 'result) s1)))

        ((Lambda)
         (let* ((s1 (fold-left (lambda (acc n) (if n (cons n acc) acc))
                               shadowed
                               (node-field node 'params)))
                (s2 (fold-left (lambda (acc pat) (collect-pattern-names pat acc))
                               s1
                               (node-field node 'param_patterns))))
           (recurse (node-field node 'body) s2)))

        ((ForExpr)
         (recurse (node-field node 'iterable) shadowed)
         (let* ((first (node-name node 'first))
                (s1 (if (and first (not (equal? first "_"))) (cons first shadowed) shadowed))
                (s2 (collect-pattern-names (node-field node 'second) s1))
                (s3 (if (node-field node 'has_fold)
                        (begin
                          (recurse (node-field node 'initial) s2)
                          (let ((acc-name (node-name node 'accumulator)))
                            (if acc-name (cons acc-name s2) s2)))
                        s2)))
           (recurse (node-field node 'guard) s3)
           (recurse (node-field node 'body) s3)))

        ((MatchArm)
         (let ((s1 (collect-pattern-names (node-field node 'pattern) shadowed)))
           (recurse (node-field node 'guard) s1)
           (recurse (node-field node 'body) s1)))

        (else (recurse-children node shadowed))))
  )";

  Reader reader(*this, kPreludeSource);
  while (true) {
    Value form = reader.Read();
    if (form.IsEof())
      break;
    Eval(form, GlobalEnv());
  }
}

void SchemeState::RegisterBuiltins() {
  // ---- Arithmetic & Comparison ----
  DefineBuiltin("+", [](SchemeState&, std::span<const Value> args) -> Value {
    int64_t acc = 0;
    for (Value v : args)
      acc += v.AsInt();
    return Value::FromInt(acc);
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

  // ---- Hash Tables (used by collect-todo-fns & cross-node rules) ----
  DefineBuiltin("make-table", [](SchemeState& s, std::span<const Value>) -> Value {
    return Value::FromObj(s.GetActiveArena()->New<TableObj>());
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
