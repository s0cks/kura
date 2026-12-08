#ifndef KURA_MCP_RESULT_TYPE_H
#define KURA_MCP_RESULT_TYPE_H

#include <optional>
#include <ostream>
#include <string_view>

namespace kura::mcp {

#define FOR_EACH_RESULT_TYPE(V) V(Complete)

// clang-format off
enum class ResultType {
#define DEFINE_KIND(Name) \
  k##Name##Result,

  FOR_EACH_RESULT_TYPE(DEFINE_KIND)
#undef DEFINE_KIND

  kTotalNumberOfResultTypes,
  kDefaultResultType = kCompleteResult,
};
// clang-format on

auto ParseResultType(const std::string_view rhs) -> std::optional<ResultType>;

static inline auto Name(const ResultType& rhs) -> std::string_view {
  switch (rhs) {
    case ResultType::kCompleteResult:
      return "complete";
    default:
      return "unknown";
  }
}

static inline auto operator<<(std::ostream& stream, const ResultType& rhs) -> std::ostream& {
  return stream << Name(rhs);
}
}  // namespace kura::mcp

#endif  // KURA_MCP_RESULT_TYPE_H
