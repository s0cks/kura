#ifndef KURA_MODULE_BUILDER_H
#define KURA_MODULE_BUILDER_H

#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/cst/parser.h"
#include "compiler/frontend/expr/concept.h"
#include "compiler/frontend/expr/expr.h"
#include "compiler/frontend/expr/record_spec.h"
#include "compiler/frontend/expr/witness.h"
#include "runtime/local_scope.h"

namespace kura {
class Module;

namespace module {
struct Module;
}

namespace expr {

struct ModuleInfo {
  std::string prefix{};  // `inv.`, or nothing for the program's own file
  std::unordered_set<std::string> functions{};
  std::unordered_set<std::string> bindings{};
  std::unordered_set<std::string> types{};
  std::unordered_set<std::string> variants{};

  std::unordered_set<std::string> pub_functions{};
  std::unordered_set<std::string> pub_bindings{};
  std::unordered_set<std::string> pub_types{};
  std::unordered_set<std::string> pub_variants{};
  std::unordered_set<std::string> pub_commands{};
  std::unordered_set<std::string> pub_concepts{};
  std::unordered_set<std::string> pub_witnesses{};
  std::unordered_set<std::string> pub_handlers{};

  std::unordered_set<std::string> sealed_types{};

  std::unordered_map<std::string, std::vector<std::string>> type_variants{};
  std::unordered_map<std::string, std::vector<WithExpr::CommandHandler>> handlers{};
  std::unordered_map<std::string, CommandSpec> commands{};
  std::unordered_map<std::string, Concept> concepts{};
  std::unordered_map<std::string, Witness> witnesses{};

  std::unordered_set<std::string> ghost_functions{};
  std::unordered_set<std::string> ghost_bindings{};
  std::unordered_set<std::string> ghost_types{};
  std::unordered_map<std::string, std::unordered_set<std::string>> ghost_record_fields{};

  std::unordered_map<std::string, RecordSpec> records{};
};

struct ModuleBuildContext {
  std::unordered_map<std::string, std::unique_ptr<ModuleInfo>> infos{};
  std::set<std::filesystem::path> header_paths{};

  auto GetImportedHeaders() const -> const std::set<std::filesystem::path>& {
    return header_paths;
  }
};

class ExprBuilder;
class ModuleBuilder {
  friend class ExprBuilder;
  friend class LocalsScope;
  DEFINE_NON_COPYABLE_TYPE(ModuleBuilder);

 private:
  bool include_tests_ = false;
  bool include_benchmarks_ = false;
  LocalScope* scope_;

  inline auto PushScope() -> LocalScope* {
    const auto new_scope = LocalScope::New(scope_);
    scope_ = new_scope;
    return new_scope;
  }

  inline auto PopScope() -> LocalScope* {
    if (scope_->IsRoot())
      return nullptr;
    const auto old_scope = scope_;
    scope_ = old_scope->GetParent();
    return old_scope;
  }

 public:
  explicit ModuleBuilder(LocalScope* scope, const bool include_tests = false, const bool include_benchmarks = false) :
    scope_(scope),
    include_tests_(include_tests),
    include_benchmarks_(include_benchmarks) {}
  ~ModuleBuilder() = default;

  auto GetScope() const -> LocalScope* {
    return scope_;
  }

  void SetIncludeTests(const bool rhs) {
    include_tests_ = rhs;
  }

  auto ShouldIncludeTests() const -> bool {
    return include_tests_;
  }

  // `tree` must be valid (no syntax errors). Throws BuildError.
  auto Build(const cst::SyntaxTree& tree) -> Module*;

  // A program of several files: `root` and the modules it imports, loaded and checked (see frontend/module).
  // Everything is built into one Module, the imported modules' names under the names they were imported as.
  auto Build(module::Module& root, ModuleBuildContext* ctx) -> Module*;

  auto operator()(const cst::SyntaxTree& tree) -> Module* {
    return Build(tree);
  }
};
}  // namespace expr
}  // namespace kura

#endif  // KURA_MODULE_BUILDER_H
