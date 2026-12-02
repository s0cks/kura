#include <gtest/gtest.h>

#include "compiler/frontend/syntax/ast.h"
#include "compiler/frontend/syntax/parser.h"
#include "gtest/gtest.h"
#include "scheme.h"

namespace scm {
class SchemeTest : public ::testing::Test {
 protected:
  SchemeState state_{};

  static inline auto EvalWith(SchemeState& state, const std::string_view src) -> Value {
    Reader reader(state, src);
    Value last = Value::Void();
    while (true) {
      Value form = reader.Read();
      if (form.IsEof())
        break;

      last = state.Eval(form, state.GlobalEnv());
    }

    return last;
  }

  auto Eval(const std::string_view src) -> Value {
    return EvalWith(state_, src);
  }
};

static inline auto IsInt(const Value lhs, const int64_t rhs) -> ::testing::AssertionResult {
  if (!lhs.IsInt())
    return ::testing::AssertionFailure() << "expected lhs to be an int";
  if (lhs.AsInt() != rhs)
    return ::testing::AssertionFailure() << lhs.AsInt() << " != " << rhs;
  return ::testing::AssertionSuccess();
}

TEST_F(SchemeTest, Test_Define) {
  ASSERT_TRUE(IsInt(Eval("(begin (define x 10) x)"), 10));
}

TEST_F(SchemeTest, Test_If_True) {
  ASSERT_TRUE(IsInt(Eval("(if #t 42 99)"), 42));
}

TEST_F(SchemeTest, Test_If_False) {
  ASSERT_TRUE(IsInt(Eval("(if #f 42 99)"), 99));
}

TEST_F(SchemeTest, Test_If_Truthy0) {
  ASSERT_TRUE(IsInt(Eval("(if 0 42 99)"), 42));
}

TEST_F(SchemeTest, Test_FunctionShorthandAndClosures) {
  static constexpr const auto kSource = R"(
    (define (make-adder n)
      (lambda (x) (+ n x)))

    (define add10 (make-adder 10))
    (add10 25)
  )";

  ASSERT_TRUE(IsInt(Eval(kSource), 35));
}

TEST_F(SchemeTest, Test_VariadicRestParams) {
  static constexpr const auto kSource = R"(
    (define (count-extra first . rest)
      (if (null? rest) 0 (+ 1 (car rest))))

    (+ (count-extra 1) (count-extra 1 20 30))
  )";

  ASSERT_TRUE(IsInt(Eval(kSource), 21));
}

TEST_F(SchemeTest, Test_LetScopingAndShadowing) {
  static constexpr const auto kSource = R"(
    (define x 10)
    (let ((x (+ x 5))
          (y 2))
      (+ x y))
  )";

  ASSERT_TRUE(IsInt(Eval(kSource), 17));
}

TEST_F(SchemeTest, Test_CondAndCase) {
  static constexpr const auto kSource = R"(
    (define (classify sym)
      (case sym
        ((FnDecl ExternDecl) 1)
        ((Block IfExpr) 2)
        (else 99)))

    (+ (classify 'FnDecl)
       (classify 'IfExpr)
       (classify 'Other))
  )";

  ASSERT_TRUE(IsInt(Eval(kSource), 102));
}

TEST_F(SchemeTest, Test_QuasiquoteAndUnquoteSplicing) {
  static constexpr const auto kSource = R"(
    (let ((mid '(2 3)))
      (equal? `(1 ,@mid 4) '(1 2 3 4)))
  )";
  EXPECT_EQ(Eval(kSource), Value::True());
}

TEST_F(SchemeTest, Test_TailCallRecursionDepth) {
  static constexpr const auto kSource = R"(
    (define (countdown n acc)
      (if (= n 0)
          acc
          (countdown (- n 1) (+ acc 1))))

    (countdown 100000 0)
  )";
  ASSERT_TRUE(IsInt(Eval(kSource), 100000));
}

TEST_F(SchemeTest, Test_ScopedScratchArenaIsolation) {
  SchemeState state{};
  EvalWith(state, "(define (inc x) (+ x 1))");

  for (int i = 0; i < 50; ++i) {
    SchemeState::ScopedScratch scratch(state);
    ASSERT_TRUE(IsInt(EvalWith(state, "(inc (car (list 41 2 3)))"), 42));
  }
}

TEST_F(SchemeTest, Test_GetNodeKind) {
  kura::syntax::Node* node = new kura::syntax::Arg();

  state_.GlobalEnv()->Define(state_.Intern("node"), Value::FromNode(node));

  static constexpr const auto kSource = R"((node-kind node))";
  const auto result = Eval(kSource);
  ASSERT_TRUE(result.IsSymbol());
  ASSERT_EQ(result.AsSymbol(), state_.Intern("Arg"));
}

TEST_F(SchemeTest, Test_TodoRule) {
  struct RegisteredRule {
    Symbol name;
    std::vector<Symbol> node_kinds;
    Value proc;
  };
  std::vector<RegisteredRule> rules;

  state_.DefineBuiltin("make-rule!", [&](SchemeState&, std::span<const Value> args) -> Value {
    Symbol rule_name = args[0].AsSymbol();
    std::vector<Symbol> kinds;
    for (Value cur = args[1]; cur.IsPair(); cur = Cdr(cur)) {
      kinds.push_back(Car(cur).AsSymbol());
    }
    rules.push_back(RegisteredRule{rule_name, std::move(kinds), args[2]});
    return Value::Void();
  });

  kura::syntax::DiagnosticList diagnostics{};
  state_.RegisterDiagnosticBuiltins(diagnostics);

  // 3. Load the TodoRule script
  static constexpr std::string_view kTodoRuleScm = R"(
  (define (unwrap-paren node)
    (if (node-is? node 'Paren)
        (unwrap-paren (node-field node 'inner))
        node))

  (define (todo-body? node)
    (cond
      ((not node) #f)
      ((node-is? node 'TodoExpr) #t)
      ((node-is? node 'Block)
       (and (null? (node-field node 'statements))
            (node-is? (node-field node 'result) 'TodoExpr)))
      (else #f)))

  (define (collect-todo-fns mod)
    (let ((fns (make-table)))
      (for-each
        (lambda (item)
          (when (and (node-is? item 'FnDecl)
                     (not (node-missing? item 'name))
                     (todo-body? (node-field item 'body)))
            (table-set! fns (node-name item 'name) (node-name-span item 'name))))
        (node-field mod 'items))
      fns))

  (make-rule! 'called-todo-fn '(Module)
    (lambda (mod)
      (let ((todo-fns (collect-todo-fns mod)))
        (unless (table-empty? todo-fns)
          (walk-with-lexical-scopes mod
            (lambda (node shadowed recurse recurse-children)
              (define (check-ref ref span is-call?)
                (let ((name (and (node-is? ref 'VarRef)
                                 (not (node-missing? ref 'name))
                                 (node-name ref 'name))))
                  (when (and name (not (member name shadowed)) (table-has? todo-fns name))
                    (emit-warning!
                      'CalledTodoFn span
                      (if is-call?
                          (fmt "call to unimplemented function `{}`" name)
                          (fmt "reference to unimplemented function `{}`" name))
                      (if is-call? "this function body is `???`" "this function value is `???`")
                      `((label ,(table-ref todo-fns name) ,(fmt "`{}` is marked as `???` here" name))
                        (help ,(if is-call?
                                   (fmt "implement `{}` before calling it, or mark the caller with `???`" name)
                                   (fmt "implement `{}` before passing or referencing it" name))))))))

              (case (node-kind node)
                ((Call)
                 (let ((callee (unwrap-paren (node-field node 'callee))))
                   (if (node-is? callee 'VarRef)
                       (check-ref callee (node-span node) #t)
                       (recurse callee shadowed)))
                 (for-each (lambda (a) (recurse a shadowed)) (node-field node 'args)))

                ((Pipe)
                 (recurse (node-field node 'lhs) shadowed)
                 (let ((callee (unwrap-paren (node-field node 'callee))))
                   (if (node-is? callee 'VarRef)
                       (check-ref callee (node-span node) #t)
                       (recurse callee shadowed)))
                 (for-each (lambda (a) (recurse a shadowed)) (node-field node 'args))
                 (recurse (node-field node 'stage) shadowed))

                ((PipeBack)
                 (let ((fn (unwrap-paren (node-field node 'function))))
                   (if (node-is? fn 'VarRef)
                       (check-ref fn (node-span node) #t)
                       (recurse fn shadowed)))
                 (recurse (node-field node 'argument) shadowed))

                ((Arg)
                 (if (eq? (node-field node 'form) 'kPun)
                     (check-ref (node-field node 'value) (node-span node) #f)
                     (recurse (node-field node 'value) shadowed)))

                ((VarRef)
                 (check-ref node (node-span node) #f))

                (else (propagate-lexical-scope node shadowed recurse recurse-children)))))))))
  )";

  const auto result = Eval(kTodoRuleScm);
  ASSERT_EQ(rules.size(), 1u);

  // 4. Parse a Kura test snippet with:
  //    - unimplemented `helper` (`=> ???`)
  //    - `caller` calling `helper()` -> SHOULD warn
  //    - `shadowed-caller` binding `let helper = ...` -> SHOULD NOT warn
  static constexpr std::string_view kKuraCode = R"(
    fn helper(): Int => ???

    fn caller(): Int => {
      helper()
    }

    fn shadowed-caller(): Int => {
      let helper = () => 42
      helper()
    }
  )";

  auto tree = kura::syntax::ParseText("todo_test.kui", std::string(kKuraCode));
  ASSERT_NE(tree, nullptr);
  ASSERT_NE(tree->GetRoot(), nullptr);

  // Clear any diagnostics emitted during ParseText (such as its built-in TodoRule pass)
  // so we exclusively assert diagnostics produced by our Scheme rule.
  diagnostics.clear();

  // 5. Invoke the registered Scheme rule on `tree->GetRoot()`
  Value mod_val = Value::FromNode(tree->GetRoot());
  Value call_expr = state_.Cons(rules[0].proc, state_.Cons(mod_val, Value::Nil()));
  state_.Eval(call_expr, state_.GlobalEnv());

  // 6. Verify exactly one warning was emitted (for `caller`, not `shadowed-caller`)
  ASSERT_EQ(diagnostics.size(), 1u);
  const auto& d = diagnostics.at(0);
  EXPECT_EQ(d.code, kura::syntax::DiagnosticCodes::kCalledTodoFn);
  EXPECT_EQ(d.message, "call to unimplemented function `helper`");
  ASSERT_FALSE(d.labels.empty());
}
}  // namespace scm
