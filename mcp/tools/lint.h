#ifndef KURA_MCP_TOOLS_LINT_H
#define KURA_MCP_TOOLS_LINT_H

#include <jansson.h>
#include <string_view>

#include "mcp/tools.h"

namespace kura::mcp::tools {
struct Lint : Tool {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"

  static const constexpr char kInputSchemaData[] = {
#if defined(__has_embed)
#embed "lint.json" if_empty()
#endif
  };
  static const constexpr std::string_view kInputSchema{kInputSchemaData, sizeof(kInputSchemaData)};

#pragma clang diagnostic pop

  static inline constexpr auto GetName() -> std::string_view {
    return "lint";
  }

  static inline constexpr auto GetTitle() -> std::string_view {
    return "Lint";
  }

  static inline constexpr auto GetDescription() -> std::string_view {
    return "Lint kura code";
  }

  static inline auto GetInputSchema() -> json_t* {
    return ParseInputSchema(kInputSchema);
  }

  static auto Execute(json_t* args) -> std::optional<ToolResult>;
};
}  // namespace kura::mcp::tools

#endif  // KURA_MCP_TOOLS_LINT_H
