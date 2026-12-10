#ifndef KURA_MCP_TOOLS_EXPLAIN_H
#define KURA_MCP_TOOLS_EXPLAIN_H

#include <jansson.h>
#include <string_view>

#include "mcp/tools.h"

namespace kura::mcp::tools {
struct Explain : Tool {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"

  static const constexpr char kExplainData[] = {
#if defined(__has_embed)
#embed "explain.json" if_empty()
#endif
  };
  static const constexpr std::string_view kExplain{kExplainData, sizeof(kExplainData)};

#pragma clang diagnostic pop

  static inline constexpr auto GetName() -> std::string_view {
    return "explain";
  }

  static inline constexpr auto GetTitle() -> std::string_view {
    return "Explain";
  }

  static inline constexpr auto GetDescription() -> std::string_view {
    return "Explain an error code";
  }

  static inline auto GetInputSchema() -> json_t* {
    return ParseInputSchema(kExplain);
  }

  static auto Execute(json_t* args) -> std::optional<ToolResult>;
};
}  // namespace kura::mcp::tools

#endif  // KURA_MCP_TOOLS_EXPLAIN_H
