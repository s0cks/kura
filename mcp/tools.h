#ifndef KURA_MCP_TOOLS_H
#define KURA_MCP_TOOLS_H

#include <jansson.h>
#include <memory>
#include <string>
#include <vector>

#include "jsonrpc.h"

namespace kura::mcp {
struct Tool {
  std::string name{};
  std::string title{};
  std::string description{};
  json_t* input_scheme = nullptr;

  void ToJson(json_t* doc) const;
};

struct ToolsList {
  std::string result_type = "complete";
  uint64_t ttl = 300000;
  std::string cache_scope = "public";
  std::vector<Tool> tools{};

  void ToJson(json_t* doc) const;
};

using ToolsListResponse = jsonrpc::TemplateResponse<ToolsList>;

void InitTools();
void GetAvailableTools(ToolsList& tools);
}  // namespace kura::mcp

#endif  //  KURA_MCP_TOOLS_H
