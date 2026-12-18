#ifndef KURA_MODULE_H
#define KURA_MODULE_H

#include <functional>
#include <string>

#include "compiler/frontend/expr/c_decl.h"
#include "compiler/frontend/expr/expr.h"
#include "runtime/benchmark.h"
#include "runtime/function.h"
#include "runtime/test_suite.h"
#include "runtime/view.h"

namespace kura {
namespace expr {
class ExprBuilder;
class CallSpecializer;
class ComptimeWitnessEvaluator;
}  // namespace expr

struct Module {
  friend class expr::ExprBuilder;
  friend class expr::CallSpecializer;
  friend class expr::ComptimeWitnessEvaluator;

  std::string name{};
  std::vector<Function*> functions{};
  std::vector<expr::TypeDecl*> types{};
  std::vector<expr::UseDecl*> uses{};
  std::vector<TestCase> tests{};
  std::vector<Benchmark> benchmarks{};
  std::vector<expr::CommandSpec> commands{};
  // Top-level `let` / redefinition, in source order.
  std::vector<expr::StoreLocalExpr*> bindings{};
  View* view = nullptr;

  Function* main_func_;
  bool main_returns_int_ = false;

  Module() = delete;
  Module(const std::string n) :
    name(std::move(n)) {}
  ~Module() = delete;

  inline auto HasView() const -> bool {
    return view != nullptr;
  }

  auto FindTypeDecl(const std::string_view rhs) const -> expr::TypeDecl*;

  auto ToString() const -> std::string;
  auto VisitFunctions(const std::function<bool(Function*)> vis) -> bool;

 private:
  inline void AddFunction(Function* func) {
    functions.push_back(func);
  }

  inline void AddType(expr::TypeDecl* decl) {
    types.push_back(decl);
  }

  inline void AddUse(expr::UseDecl* decl) {
    uses.push_back(decl);
  }

  inline void AddBinding(expr::StoreLocalExpr* binding) {
    bindings.push_back(binding);
  }

  inline void AddFunctions(const std::vector<Function*>& funcs) {
    functions.insert(std::end(functions), std::begin(funcs), std::end(funcs));
  }

 public:
  static inline auto New(const std::string name) -> Module* {
    return new Module(std::move(name));
  }
};
}  // namespace kura

#endif  // KURA_MODULE_H
