#include "mcp/tools/format.h"

#include <string_view>

#include "compiler/frontend/syntax/parser.h"
#include "formatter/formatter.h"
#include "mcp/content.h"

namespace kura::mcp::tools {
static inline auto GetArg(json_t* args, const std::string_view name) -> std::optional<std::string> {
  if (const auto* node = json_object_get(args, name.data()))
    return std::string(json_string_value(node));
  return std::nullopt;
}

TOOL_FN(Format) {
  const auto name = GetArg(args, "name");
  if (!name)
    return std::nullopt;

  const auto code = GetArg(args, "text");
  if (!code)
    return std::nullopt;

  const auto tree = syntax::ParseText(name.value(), code.value());

  std::stringstream ss{};
  fmt::Formatter::Format(ss, (*tree));
  return ToolResult{
      .content = {TextContent{ss.str()}},
  };
}
}  // namespace kura::mcp::tools
