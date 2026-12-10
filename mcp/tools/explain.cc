#include "mcp/tools/explain.h"

#include "djot.h"
#include "explain/index.h"

namespace kura::mcp::tools {
TOOL_FN(Explain) {
  std::string code{};
  if (const auto* code_node = json_object_get(args, "code"))
    code = json_string_value(code_node);

  if (code.empty())
    return std::nullopt;

  const auto explanation = explain::load_explanation(code);
  if (!explanation)
    return ToolResult{
        .content =
            {
                TextContent{
                    std::format("code `{}` is not valid", code),
                },
            },
        .is_error = true,
    };

  const auto doc = djot::ParseToTree(explanation->text);
  const auto md = djot::ToMarkdown(doc);
  return ToolResult{
      .content =
          {
              EmbeddedResource{Resource{
                  .uri = std::format("kura://explain/{}", code),
                  .name = code,
                  .title = code,
                  .description = std::format("Explain docs for code `{}`", code),
                  .mime_type = "text/markdown",
                  .text = md,
                  .annotations = {ResourceAnnotation{}},
              }},
          },
  };
}
}  // namespace kura::mcp::tools
