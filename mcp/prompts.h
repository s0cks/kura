#ifndef KURA_MCP_PROMPTS_H
#define KURA_MCP_PROMPTS_H

#include <jansson.h>
#include <string>
#include <vector>

#include "jsonrpc.h"
#include "mcp/cache_scope.h"
#include "mcp/result_type.h"

namespace kura::mcp {
struct PromptArgument {
  std::string name{};
  std::string description{};
  bool required = false;

  void ToJson(json_t* doc) const;
};

using PromptArgumentList = std::vector<PromptArgument>;

struct PromptInfo {
  std::string name{};
  std::string title{};
  std::string description{};
  PromptArgumentList arguments{};

  void ToJson(json_t* doc) const;
};

struct PromptInfoList {
  std::vector<PromptInfo> prompts{};
  ResultType result_type = ResultType::kCompleteResult;
  uint64_t ttl_ms = 60000;
  CacheScope cache_scope = CacheScope::kPublicCacheScope;

  void ToJson(json_t* doc) const;
};

using PromptInfoListResponse = jsonrpc::TemplateResponse<PromptInfoList>;

struct PromptMessage {
  enum Role {
    kUser,
    kAssistant,
  };

  Role role = kUser;
  std::string text{};

  void ToJson(json_t* doc) const;
};

using PromptMessageList = std::vector<PromptMessage>;

struct PromptGetResult {
  std::string description{};
  PromptMessageList messages{};

  void ToJson(json_t* doc) const;
};

void InitPrompts();
void GetAvailablePrompts(std::vector<PromptInfo>& rhs);

static inline void GetAvailablePrompts(PromptInfoList& rhs) {
  return GetAvailablePrompts(rhs.prompts);
}
}  // namespace kura::mcp

#endif  // KURA_MCP_PROMPTS_H
