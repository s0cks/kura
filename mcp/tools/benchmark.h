#ifndef KURA_MCP_TOOLS_BENCHMARK_H
#define KURA_MCP_TOOLS_BENCHMARK_H

#include <jansson.h>
#include <string_view>

#include "mcp/tools.h"

namespace kura::mcp::tools {
struct Benchmark : Tool {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"

  static const constexpr char kInputSchemaData[] = {
#if defined(__has_embed)
#embed "benchmark.json" if_empty()
#endif
  };
  static const constexpr std::string_view kInputSchema{kInputSchemaData, sizeof(kInputSchemaData)};

#pragma clang diagnostic pop

  static inline constexpr auto GetName() -> std::string_view {
    return "benchmark";
  }

  static inline constexpr auto GetTitle() -> std::string_view {
    return "Benchmark";
  }

  static inline constexpr auto GetDescription() -> std::string_view {
    return "Benchmark kura code";
  }

  static inline auto GetInputSchema() -> json_t* {
    return ParseInputSchema(kInputSchema);
  }

  static auto Execute(json_t* args) -> std::optional<ToolResult>;
};
}  // namespace kura::mcp::tools

#endif  // KURA_MCP_TOOLS_BENCHMARK_H
