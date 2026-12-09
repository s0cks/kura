#ifndef KURA_MCP_TOOLS_H
#define KURA_MCP_TOOLS_H

#include <jansson.h>
#include <memory>
#include <string>
#include <vector>

#include "jsonrpc.h"
#include "mcp/cache_scope.h"
#include "mcp/collection.h"
#include "mcp/result_type.h"

namespace kura::mcp {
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
}  // namespace kura::mcp

#endif  //  KURA_MCP_TOOLS_H
