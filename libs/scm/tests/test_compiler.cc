// Compiles Scheme source with the real converter + emitter and runs it in-process
// with ORC. This exercises the same code kura-scmc uses, minus object emission.
#include <gtest/gtest.h>
#include <llvm/ExecutionEngine/Orc/Core.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/ExecutionEngine/Orc/ThreadSafeModule.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/TargetSelect.h>

#include "scheme.h"

namespace scm {
namespace {
class CompilerTest : public ::testing::Test {
 protected:
  SchemeState state_{};
  std::unique_ptr<llvm::orc::LLJIT> jit_;
  int unit_counter_ = 0;

  void SetUp() override {
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();
    jit_ = llvm::cantFail(llvm::orc::LLJITBuilder().create());

    llvm::orc::SymbolMap syms;
    const auto add = [&](const char* name, auto* fn) {
      syms[jit_->mangleAndIntern(name)] = {llvm::orc::ExecutorAddr(reinterpret_cast<uint64_t>(fn)),
                                           llvm::JITSymbolFlags::Exported};
    };
    add("kura_rt_make_closure", &kura_rt_make_closure);
    add("kura_rt_call", &kura_rt_call);
    add("kura_rt_call_global", &kura_rt_call_global);
    add("kura_rt_tail_call", &kura_rt_tail_call);
    add("kura_rt_tail_buffer", &kura_rt_tail_buffer);
    add("kura_rt_global_get", &kura_rt_global_get);
    add("kura_rt_global_set", &kura_rt_global_set);
    add("kura_rt_cons", &kura_rt_cons);
    add("kura_rt_make_rest", &kura_rt_make_rest);
    add("kura_rt_arity_error", &kura_rt_arity_error);
    add("kura_rt_closure_patch", &kura_rt_closure_patch);
    llvm::cantFail(jit_->getMainJITDylib().define(llvm::orc::absoluteSymbols(std::move(syms))));
  }

  // Compiles `src` as one unit, loads it, and returns the value of its last form.
  auto Run(std::string_view src) -> Value {
    Reader reader(state_, src);
    std::vector<Value> forms;
    while (true) {
      Value form = reader.Read();
      if (form.IsEof())
        break;
      forms.push_back(form);
    }

    const std::string prefix = "unit" + std::to_string(unit_counter_++);
    ClosureConverter cc(state_);
    CoreProgram program = cc.CompileTopLevel(forms, prefix + "_init");

    auto ctx = std::make_unique<llvm::LLVMContext>();
    auto mod = std::make_unique<llvm::Module>(prefix, *ctx);
    mod->setDataLayout(jit_->getDataLayout());
    SchemeLlvmEmitter emitter(state_, *ctx, *mod, prefix);
    emitter.EmitProgram(program);

    std::string verify_err;
    llvm::raw_string_ostream os(verify_err);
    mod->print(llvm::errs(), nullptr);
    EXPECT_FALSE(llvm::verifyModule(*mod, &os)) << verify_err;

    llvm::cantFail(jit_->addIRModule(llvm::orc::ThreadSafeModule(std::move(mod), std::move(ctx))));
    auto addr = llvm::cantFail(jit_->lookup(prefix + "_unit"));
    return state_.LoadUnit(*addr.toPtr<const CompiledUnit*>());
  }

  auto Read(std::string_view src) -> Value {
    return Reader(state_, src).Read();
  }

  auto Equal(Value v, std::string_view expected) -> ::testing::AssertionResult {
    const auto got = DatumToString(state_, v);
    const auto want = DatumToString(state_, Read(expected));
    if (got == want)
      return ::testing::AssertionSuccess();
    return ::testing::AssertionFailure() << got << " != " << want;
  }

  auto IsInt(Value v, int64_t n) -> ::testing::AssertionResult {
    if (!v.IsInt())
      return ::testing::AssertionFailure() << "not an int: " << DatumToString(state_, v);
    if (v.AsInt() != n)
      return ::testing::AssertionFailure() << v.AsInt() << " != " << n;
    return ::testing::AssertionSuccess();
  }
};

TEST_F(CompilerTest, ArithmeticAndPrimitives) {
  EXPECT_TRUE(IsInt(Run("(+ 1 (* 2 3))"), 7));
  EXPECT_TRUE(IsInt(Run("(- 10 4)"), 6));
  EXPECT_TRUE(IsInt(Run("(- 4 10)"), -6));
  EXPECT_TRUE(IsInt(Run("(* -3 4)"), -12));
  EXPECT_EQ(Run("(< 1 2)"), Value::True());
  EXPECT_EQ(Run("(>= 1 2)"), Value::False());
  EXPECT_EQ(Run("(= 5 5)"), Value::True());
  EXPECT_EQ(Run("(null? '())"), Value::True());
  EXPECT_EQ(Run("(null? '(1))"), Value::False());
  EXPECT_EQ(Run("(pair? '(1))"), Value::True());
  EXPECT_EQ(Run("(pair? 5)"), Value::False());
  EXPECT_EQ(Run("(pair? '())"), Value::False());
  EXPECT_EQ(Run("(pair? \"s\")"), Value::False());
  EXPECT_EQ(Run("(not #f)"), Value::True());
  EXPECT_TRUE(IsInt(Run("(car (cdr '(1 2 3)))"), 2));
  EXPECT_TRUE(Equal(Run("(cons 1 (cons 2 '()))"), "(1 2)"));
}

TEST_F(CompilerTest, ClosuresCapture) {
  EXPECT_TRUE(IsInt(Run("((lambda (x) ((lambda (y) (+ x y)) 2)) 1)"), 3));
  EXPECT_TRUE(IsInt(Run("(define (adder n) (lambda (x) (+ x n))) ((adder 10) 5)"), 15));
}

TEST_F(CompilerTest, LetDoesNotClobberSlots) {
  EXPECT_TRUE(IsInt(Run("(let ((a 1) (b (let ((t 5)) t))) a)"), 1));
  EXPECT_TRUE(IsInt(Run("(let* ((a 1) (b (+ a 1))) (* a b))"), 2));
  EXPECT_TRUE(IsInt(Run("(let ((x 1)) (let ((x 2)) x))"), 2));
  EXPECT_TRUE(IsInt(Run("(let ((x 1)) (let ((y (let ((x 5)) x))) (+ x y)))"), 6));
}

TEST_F(CompilerTest, InternalDefineSelfRecursion) {
  // `fib` captures itself: needs the letrec fix-up
  EXPECT_TRUE(IsInt(Run(R"(
    (define (run n)
      (define (fib k) (if (< k 2) k (+ (fib (- k 1)) (fib (- k 2)))))
      (fib n))
    (run 15))"),
                    610));
}

TEST_F(CompilerTest, InternalDefineMutualRecursion) {
  EXPECT_EQ(Run(R"(
    (define (run n)
      (define (ev? k) (if (= k 0) #t (od? (- k 1))))
      (define (od? k) (if (= k 0) #f (ev? (- k 1))))
      (ev? n))
    (run 10))"),
            Value::True());
}

TEST_F(CompilerTest, RestArgs) {
  EXPECT_TRUE(Equal(Run("(define (f a . r) r) (f 1 2 3)"), "(2 3)"));
  EXPECT_TRUE(Equal(Run("(f 1)"), "()"));
  EXPECT_TRUE(Equal(Run("(define (g . all) all) (g)"), "()"));
  EXPECT_TRUE(IsInt(Run("(define (h a b . r) (+ a b)) (h 1 2 3 4)"), 3));
}

TEST_F(CompilerTest, ArityMismatchIsNotFatal) {
  testing::internal::CaptureStderr();
  const Value v = Run("(define (two a b) a) (two 1)");
  const auto err = testing::internal::GetCapturedStderr();
  EXPECT_EQ(v, Value::Void());
  EXPECT_NE(err.find("two expects 2"), std::string::npos) << err;
}

TEST_F(CompilerTest, Quasiquote) {
  EXPECT_TRUE(Equal(Run("`(a ,(+ 1 1) ,@(list 3 4) b)"), "(a 2 3 4 b)"));
  EXPECT_TRUE(Equal(Run("(let ((x 5)) `((label ,x) (help \"hi\")))"), "((label 5) (help \"hi\"))"));
}

TEST_F(CompilerTest, SymbolAndStringLiterals) {
  // These are baked as table entries rebuilt at load time, not raw pointers.
  EXPECT_EQ(Run("(eq? 'foo 'foo)"), Value::True());
  EXPECT_EQ(Run("(equal? \"a\\\"b\\n\" \"a\\\"b\\n\")"), Value::True());
  EXPECT_TRUE(Equal(Run("'(a (b . c) \"s\" 4 #t ())"), "(a (b . c) \"s\" 4 #t ())"));
}

TEST_F(CompilerTest, CaseOnSymbols) {
  const char* def = "(define (f x) (case x ((a b) 1) ((c) 2) (else 3)))";
  Run(def);
  EXPECT_TRUE(IsInt(Run("(f 'a)"), 1));
  EXPECT_TRUE(IsInt(Run("(f 'b)"), 1));
  EXPECT_TRUE(IsInt(Run("(f 'c)"), 2));
  EXPECT_TRUE(IsInt(Run("(f 'zzz)"), 3));
  EXPECT_TRUE(IsInt(Run("(case 7 ((7) 70) (else 0))"), 70));
}

TEST_F(CompilerTest, AndOrCond) {
  EXPECT_TRUE(IsInt(Run("(or #f #f 3)"), 3));
  EXPECT_EQ(Run("(and 1 #f 3)"), Value::False());
  EXPECT_TRUE(IsInt(Run("(and 1 2 3)"), 3));
  EXPECT_TRUE(IsInt(Run("(cond (#f 1) ((+ 1 1)) (else 9))"), 2));
  EXPECT_TRUE(IsInt(Run("(cond (#f 1) (else 9))"), 9));
  EXPECT_TRUE(IsInt(Run("(let ((a (or #f 4)) (b (or #f 5))) (+ a b))"), 9));
}

TEST_F(CompilerTest, SelfTailCallBecomesLoop) {
  EXPECT_TRUE(IsInt(Run(R"(
    (define (loop i acc) (if (= i 0) acc (loop (- i 1) (+ acc 1))))
    (loop 20000000 0))"),
                    20000000));
  // internal self-tail-call through a captured binding
  EXPECT_TRUE(IsInt(Run(R"(
    (define (outer n)
      (define (go i acc) (if (= i 0) acc (go (- i 1) (+ acc 2))))
      (go n 0))
    (outer 5000000))"),
                    10000000));
}

TEST_F(CompilerTest, SelfTailLoopWithClosuresAndLets) {
  // each iteration captures the loop variable; slots must not leak across iterations
  EXPECT_TRUE(IsInt(Run(R"(
    (define (collect i acc)
      (if (= i 0) acc
          (let ((k (lambda () i))) (collect (- i 1) (+ acc (k))))))
    (collect 100 0))"),
                    5050));
}

TEST_F(CompilerTest, GeneralTailCallsAreGuaranteed) {
  // callee is a parameter, so these are real musttail calls through the runtime
  EXPECT_TRUE(Equal(Run(R"(
    (define (a n f) (if (= n 0) 'done (f (- n 1) a)))
    (define (b n f) (if (= n 0) 'done (f (- n 1) b)))
    (a 5000000 b))"),
                    "done"));
}

TEST_F(CompilerTest, NonTailRecursion) {
  EXPECT_TRUE(IsInt(Run("(define (sum n) (if (= n 0) 0 (+ n (sum (- n 1))))) (sum 1000)"), 500500));
}

TEST_F(CompilerTest, KnownFunctionsAndHigherOrder) {
  EXPECT_TRUE(IsInt(Run(R"(
    (define (fold-left f init lst)
      (if (null? lst) init (fold-left f (f init (car lst)) (cdr lst))))
    (fold-left (lambda (a x) (+ a x)) 0 (list 1 2 3 4)))"),
                    10));
}

TEST_F(CompilerTest, BuiltinsAndTables) {
  EXPECT_TRUE(IsInt(Run(R"(
    (let ((t (make-table)))
      (table-set! t 'k 42)
      (table-ref t 'k))
    )"),
                    42));
  EXPECT_TRUE(Equal(Run("(append '(1 2) '(3))"), "(1 2 3)"));
}

TEST_F(CompilerTest, CompiledCodeCallableFromInterpreter) {
  Run("(define (twice x) (* x 2))");
  Reader reader(state_, "(twice 21)");
  EXPECT_TRUE(IsInt(state_.Eval(reader.Read(), state_.GlobalEnv()), 42));
}

TEST_F(CompilerTest, CompiledCodeCallsInterpretedClosures) {
  Reader reader(state_, "(define (inc x) (+ x 1))");
  state_.Eval(reader.Read(), state_.GlobalEnv());
  EXPECT_TRUE(IsInt(Run("(inc 41)"), 42));
}

TEST_F(CompilerTest, RedefinedPrimitiveIsNotInlined) {
  EXPECT_TRUE(IsInt(Run("(define (car x) 99) (car '(1 2))"), 99));
}

TEST_F(CompilerTest, UnsupportedFormsAreErrors) {
  ClosureConverter cc(state_);
  Reader reader(state_, "(define (f) (set! x 1))");
  std::vector<Value> forms{reader.Read()};
  EXPECT_THROW(cc.CompileTopLevel(forms), ConvertError);

  ClosureConverter cc2(state_);
  Reader r2(state_, "(let loop ((i 0)) i)");
  std::vector<Value> f2{r2.Read()};
  EXPECT_THROW(cc2.CompileTopLevel(f2), ConvertError);
}

TEST_F(CompilerTest, ScratchArenaReleasesTables) {
  Run("(define (mk) (let ((t (make-table))) (table-set! t 'a 1) 1))");
  Reader reader(state_, "(mk)");
  const Value form = reader.Read();
  for (int i = 0; i < 1000; i++) {
    SchemeState::ScopedScratch scratch(state_);
    EXPECT_TRUE(IsInt(state_.Eval(form, state_.GlobalEnv()), 1));
  }
}
}  // namespace
}  // namespace scm
