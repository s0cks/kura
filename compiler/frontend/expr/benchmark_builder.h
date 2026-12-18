#ifndef KURA_BENCHMARK_BUILDER_H
#define KURA_BENCHMARK_BUILDER_H

#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/expr/expr.h"
#include "compiler/frontend/span.h"
#include "runtime/benchmark.h"
#include "runtime/function.h"
#include "runtime/local_scope.h"

namespace kura::expr {
class ExprBuilder;
class BenchmarkBuilder {
  friend class BenchmarkScope;

 public:
  using Result = std::pair<kura::Benchmark, Function*>;

 private:
  ExprBuilder* owner_;
  bool in_benchmark_ = false;
  bool saw_benchmark_loop_ = false;
  LocalVariable* active_benchmark_state_ = nullptr;
  uint32_t active_benchmark_flags_ = 0;
  uint32_t num_benchmarks_ = 0;

  void BenchmarkOnly(const Span where, const std::string_view name);
  void InsufficientNumberOfArgs(const Span where, const std::string_view name, const uint64_t actual,
                                const uint64_t expected);

  inline void InsufficientNumberOfArgs(const cst::Node* where, const std::string_view name, const uint64_t actual,
                                       const uint64_t expected) {
    return InsufficientNumberOfArgs(where->span, name, actual, expected);
  }

  auto GetBenchmarkFlags(const cst::BenchmarkDecl& rhs) -> BenchmarkFlags;
  auto GetOrCreateBenchmarkStateParam(const cst::BenchmarkDecl& rhs) -> std::pair<const cst::Param*, LocalVariable*>;
  auto BuildBody(const cst::BenchmarkDecl& benchmark, const cst::Param* param, LocalVariable* state_local) -> SeqExpr*;
  void CheckBenchmarkLoop(const cst::BenchmarkDecl& benchmark, const cst::Param* param);

  inline auto CreateBenchmarkFunction() -> Function* {
    return Function::New(std::format("%benchmark.{}", num_benchmarks_++));
  }

  inline void BenchmarkOnly(const cst::Node* where, const std::string_view name) {
    return BenchmarkOnly(where->span, name);
  }

 public:
  explicit BenchmarkBuilder(ExprBuilder* owner) :
    owner_(owner) {}
  ~BenchmarkBuilder() = default;

  auto GetOwner() const -> ExprBuilder* {
    return owner_;
  }

  auto InBenchmark() const -> bool {
    return in_benchmark_;
  }

  auto GetActiveBenchmarkState() const -> LocalVariable* {
    return active_benchmark_state_;
  }

  void SetSawBenchmarkLoop(const bool rhs) {
    saw_benchmark_loop_ = rhs;
  }

  auto SawBenchmarkLoop() const -> bool {
    return saw_benchmark_loop_;
  }

  auto BuildBenchmarkBuiltin(const cst::Node* where, const std::string& name, ExprList args) -> Expr*;
  auto Build(const cst::BenchmarkDecl& benchmark) -> Result;

  auto operator()(const cst::BenchmarkDecl& rhs) -> Result {
    return Build(rhs);
  }
};
}  // namespace kura::expr

#endif  // KURA_BENCHMARK_BUILDER_H
