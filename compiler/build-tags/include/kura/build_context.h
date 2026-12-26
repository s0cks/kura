#ifndef KURA_BUILD_CONTEXT_H
#define KURA_BUILD_CONTEXT_H

#include <filesystem>
#include <llvm/TargetParser/Host.h>

#include "compiler/diagnostic/diagnostic.h"

#include "kura/build_tags.h"

namespace kura {
namespace fs = std::filesystem;

struct BuildContext {
  struct EvalResult {
    bool included = true;
    std::optional<Diagnostic> error = std::nullopt;
  };

  BuildTagSet tags{};
  bool include_tests = false;
  bool include_benchmarks = false;

  BuildContext() = default;
  BuildContext(const llvm::Triple triple, const bool tests = false, const bool benchmarks = false,
               BuildTagSet extras = {}) :
    tags(std::move(extras)),
    include_tests(tests),
    include_benchmarks(benchmarks) {
    GetBuildTags(triple, tags);
    if (include_tests)
      AddTag("test");
    if (include_benchmarks)
      AddTag("benchmark");
  }
  BuildContext(const bool tests, const bool benchmarks, BuildTagSet extras = {}) :
    BuildContext(llvm::sys::getDefaultTargetTriple(), tests, benchmarks, std::move(extras)) {}
  BuildContext(const std::string triple, const bool tests = false, const bool benchmarks = false,
               BuildTagSet extras = {}) :
    BuildContext(llvm::Triple(triple), tests, benchmarks, std::move(extras)) {}
  BuildContext(BuildContext&& rhs) = default;
  BuildContext(const BuildContext& rhs) = default;
  ~BuildContext() = default;

  auto AddTag(const BuildTag rhs) -> BuildContext& {
    tags.insert(rhs);
    return *this;
  }

  auto HasTag(const BuildTag rhs) const -> bool {
    return tags.find(rhs) != tags.end();
  }

  auto Matches(const fs::path& rhs) const -> bool;
  auto EvalHeaderConstraints(const std::string_view source) const -> EvalResult;

  inline auto EvalFileConstraints(const fs::path& rhs, const std::string_view source) const -> EvalResult {
    if (!Matches(rhs))
      return EvalResult{.included = false, .error = std::nullopt};

    return EvalHeaderConstraints(source);
  }

  auto operator=(BuildContext&& rhs) -> BuildContext& = default;
  auto operator=(const BuildContext& rhs) -> BuildContext& = default;
};
}  // namespace kura

#endif  // KURA_BUILD_CONTEXT_H
