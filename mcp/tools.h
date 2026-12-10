#ifndef KURA_MCP_TOOLS_H
#define KURA_MCP_TOOLS_H

#include <jansson.h>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "jsonrpc.h"
#include "mcp/cache_scope.h"
#include "mcp/collection.h"
#include "mcp/content.h"
#include "mcp/result_type.h"

namespace kura::mcp {
namespace tools {
#define TOOL_FN(Name) auto Name::Execute(json_t* args) -> std::optional<ToolResult>

class Tool {
 protected:
  static inline auto ParseInputSchema(const std::string_view rhs) -> json_t* {
    return json_loads(rhs.data(), rhs.size(), 0);
  }
};
}  // namespace tools

struct ToolResult {
  ResultType result_type = ResultType::kDefaultResultType;
  ContentList content{};
  bool is_error = false;

  void ToJson(json_t* doc) const;
};

using ToolFn = std::function<std::optional<ToolResult>(json_t*)>;

struct Tool {
  std::string name{};
  std::string title{};
  std::string description{};
  json_t* input_scheme = nullptr;

  void ToJson(json_t* doc) const;
};

struct ToolsList : List<Tool> {
  void ToJson(json_t* doc) const;
};

using ToolsListResponse = jsonrpc::TemplateResponse<ToolsList>;

using ToolCollection = Collection<Tool>;

void InitTools();
auto GetTools() -> const Collection<Tool>&;
auto FindTool(const std::string_view rhs) -> const Tool*;
auto CallTool(const std::string_view rhs, json_t* args) -> std::optional<ToolResult>;
}  // namespace kura::mcp

#endif  //  KURA_MCP_TOOLS_H
