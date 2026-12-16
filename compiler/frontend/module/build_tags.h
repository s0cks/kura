#ifndef KURA_MODULE_BUILD_TAGS_H
#define KURA_MODULE_BUILD_TAGS_H

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>

#include "compiler/diagnostic/diagnostic.h"

namespace kura::module {

struct BuildContext {
  std::unordered_set<std::string> active_tags{};
  bool include_tests = false;
  bool include_benchmarks = false;

  static auto FromTargetTriple(std::string_view triple) -> BuildContext;
};

struct BuildEvalResult {
  bool included = true;
  std::optional<cst::Diagnostic> error{};
};

auto MatchesFilenameConstraints(const std::filesystem::path& path, const BuildContext& ctx) -> bool;
auto EvaluateHeaderBuildConstraint(std::string_view source_text, const BuildContext& ctx) -> BuildEvalResult;
auto EvaluateFileBuildConstraints(const std::filesystem::path& path, std::string_view source_text,
                                  const BuildContext& ctx) -> BuildEvalResult;

}  // namespace kura::module

#endif  // KURA_MODULE_BUILD_TAGS_H
