#include "compiler/frontend/expr/benchmark_builder.h"

#include "compiler/frontend/expr/expr_builder.h"
#include "compiler/frontend/expr/locals_scope.h"
#include "runtime/benchmark.h"

namespace kura::expr {
class BenchmarkScope {
 private:
  BenchmarkBuilder* owner_;

 public:
  BenchmarkScope(BenchmarkBuilder* owner, LocalVariable* state_local) :
    owner_(owner) {
    GetOwner()->in_benchmark_ = true;
    GetOwner()->active_benchmark_state_ = state_local;
    GetOwner()->saw_benchmark_loop_ = false;
  }
  ~BenchmarkScope() {
    GetOwner()->in_benchmark_ = false;
    GetOwner()->active_benchmark_state_ = nullptr;
  }

  auto GetOwner() const -> BenchmarkBuilder* {
    return owner_;
  }
};

static inline auto LiteralNone() -> Expr* {
  return LiteralExpr::New(None::Get());
}

void BenchmarkBuilder::InsufficientNumberOfArgs(const Span where, const std::string_view name, const uint64_t actual,
                                                const uint64_t expected) {
  GetOwner()->Error(where, std::format("'{}' takes exactly {} argument, got {}", name, expected, actual));
}

void BenchmarkBuilder::BenchmarkOnly(const Span where, const std::string_view name) {
  return GetOwner()->Error(where, std::format("`{}` can only be used inside a `benchmark` block", name));
}

auto BenchmarkBuilder::BuildBenchmarkBuiltin(const cst::Node* where, const std::string& name, ExprList args) -> Expr* {
  if (name == "keep") {
    if (!in_benchmark_)
      BenchmarkOnly(where, name);

    if (args.size() != 1)
      InsufficientNumberOfArgs(where, "keep", args.size(), 1);

    return BenchmarkKeepExpr::New(args[0]);
  }

  if (name == "pause" || name == "resume") {
    if (!in_benchmark_)
      BenchmarkOnly(where, name);

    if (args.size() != 1)
      InsufficientNumberOfArgs(where, name, args.size(), 1);

    return BenchmarkTimerExpr::New(args[0], name == "pause");
  }

  return nullptr;
}

auto BenchmarkBuilder::BuildBody(const cst::BenchmarkDecl& benchmark, const cst::Param* param,
                                 LocalVariable* state_local) -> SeqExpr* {
  Expr* body = GetOwner()->BuildSeq(benchmark.body);
  if (param == nullptr)
    body = BenchmarkLoopExpr::New(LoadLocalExpr::New(state_local), nullptr,
                                  GetOwner()->ToSeq(BenchmarkKeepExpr::New(body)));

  return SeqExpr::New({
      body,
      LiteralNone(),
  });
}

auto BenchmarkBuilder::GetBenchmarkFlags(const cst::BenchmarkDecl& rhs) -> BenchmarkFlags {
  BenchmarkFlags flags = kNoBenchmarkFlags;
  for (const auto* dir_node : rhs.directives) {
    const auto* dir = dir_node->As<cst::Directive>();
    if (dir->name.text == "skip")
      flags |= AllBenchmarkFlags::kSkipBenchmark;
    else
      GetOwner()->Error(dir, "unknown benchmark directive @" + dir->name.text);
  }

  return flags;
}

void BenchmarkBuilder::CheckBenchmarkLoop(const cst::BenchmarkDecl& benchmark, const cst::Param* param) {
  if (!saw_benchmark_loop_ && param) {
    GetOwner()->Error(benchmark.span, "benchmark declares `" + param->name.text + "` but never iterates over `" +
                                          param->name.text + ".iterations`; add `for _ in " + param->name.text +
                                          ".iterations => ...` or omit the parameter to auto-loop");
  }
}

auto BenchmarkBuilder::GetOrCreateBenchmarkStateParam(const cst::BenchmarkDecl& rhs)
    -> std::pair<const cst::Param*, LocalVariable*> {
  const auto* param = rhs.param ? rhs.param->As<cst::Param>() : nullptr;
  if (param != nullptr && param->type != nullptr) {
    const auto ty = GetOwner()->BuildType(param->type);
    const auto* named = ty->AsNamed();
    if (!named || named->GetTypeName() != "BenchmarkState" || !named->GetArgs().empty())
      GetOwner()->Error(param->type, "benchmark parameter must have type `BenchmarkState`");
  }

  const std::string param_name = param != nullptr ? param->name.text : "%bench_state";
  return {param, GetOwner()->CreateLocal(param ? param->span : rhs.span, param_name)};
}

auto BenchmarkBuilder::Build(const cst::BenchmarkDecl& benchmark) -> Result {
  const auto flags = GetBenchmarkFlags(benchmark);
  LocalsScope scope(GetOwner());
  const auto fn = CreateBenchmarkFunction();
  const auto [param, state_local] = GetOrCreateBenchmarkStateParam(benchmark);
  fn->SetDirectives(GetOwner()->BuildDirectives(benchmark.directives));
  fn->SetParameters({{state_local, new NamedTypeExpr("BenchmarkState")}});
  fn->SetReturnType(new NamedTypeExpr("None"));

  {
    BenchmarkScope benchmark_scope(this, state_local);
    SeqExpr* body = BuildBody(benchmark, param, state_local);
    CheckBenchmarkLoop(benchmark, param);
    fn->SetBody(body);
  }

  return {{
              benchmark.name,
              fn,
              flags,
          },
          fn};
}
}  // namespace kura::expr
