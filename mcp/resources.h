#ifndef KURA_MCP_RESOURCES_H
#define KURA_MCP_RESOURCES_H

#include <atomic>
#include <jansson.h>
#include <string>
#include <vector>

#include "jsonrpc.h"
#include "mcp/cache_scope.h"
#include "mcp/collection.h"
#include "mcp/result_type.h"

namespace kura::mcp {
struct ResourceTemplate {
  std::string uri{};
  std::string name{};
  std::string title{};
  std::string description{};
  std::string mime_type{};

  void ToJson(json_t* doc) const;
};

struct ResourceTemplateList {
  std::vector<ResourceTemplate> data{};

  void ToJson(json_t* doc) const;
};

using ResourceTemplateListResponse = jsonrpc::TemplateResponse<ResourceTemplateList>;

struct ResourceAnnotation {
  enum Audience {
    kUser,
    kAssistant,
    kBoth,
  };

  Audience audience = kBoth;
  float priority = 0.5;
  std::string last_modified{};

  void ToJson(json_t* doc) const;
};

struct Resource {
  std::string uri{};
  std::string name{};
  std::string title{};
  std::string description{};
  std::string mime_type{};
  std::string text{};
  uint64_t size = 0;
  std::optional<ResourceAnnotation> annotations{};

  void ToJson(json_t* doc) const;
};

struct ResourceList {
  uint64_t ttl_ms = 60000;
  ResultType result_type = ResultType::kDefaultResultType;
  CacheScope cache_scope = CacheScope::kDefaultCacheScope;
  std::vector<Resource> data{};
  std::optional<std::string> next_cursor{};

  void ToJson(json_t* doc) const;
};

using ResourceListResponse = jsonrpc::TemplateResponse<ResourceList>;

struct ReadResourceParams {
  std::string uri{};

  void ToJson(json_t* doc) const;
};

struct ResourceContent {
  std::string uri{};
  std::string mime_type{};
  std::string text{};

  void ToJson(json_t* doc) const;
};

struct ReadResourceResult {
  std::vector<ResourceContent> contents{};

  void ToJson(json_t* doc) const;
};

using ReadResourceResponse = jsonrpc::TemplateResponse<ReadResourceResult>;
using ResourceCollection = Collection<Resource>;

void InitResources();
auto GetResources() -> const ResourceCollection&;
void GetAvailableResources(std::vector<Resource>& resources);
void GetAvailableResourceTemplates(std::vector<ResourceTemplate>& resources);
auto ReadResource(const std::string uri) -> std::optional<ReadResourceResult>;

static inline auto ReadResource(const ReadResourceParams& params) -> std::optional<ReadResourceResult> {
  return ReadResource(params.uri);
}

static inline void GetAvailableResources(ResourceList& rhs) {
  return GetAvailableResources(rhs.data);
}

static inline void GetAvailableResourceTemplates(ResourceTemplateList& rhs) {
  return GetAvailableResourceTemplates(rhs.data);
}
}  // namespace kura::mcp

#endif  // KURA_MCP_RESOURCES_H
