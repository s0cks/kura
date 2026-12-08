#include "mcp/resources.h"

#include <jansson.h>

#include "mcp/result_type.h"

namespace kura::mcp {

void Resource::ToJson(json_t* doc) const {
  json_object_set_new(doc, "name", json_string(name.data()));
  json_object_set_new(doc, "uri", json_string(uri.data()));
  json_object_set_new(doc, "mimeType", json_string(mime_type.data()));
  json_object_set_new(doc, "title", json_string(title.data()));
  json_object_set_new(doc, "description", json_string(description.data()));
  if (size > 0)
    json_object_set_new(doc, "size", json_integer(size));
}

void ResourceList::ToJson(json_t* doc) const {
  json_object_set_new(doc, "ttlMs", json_integer(ttl_ms));
  json_object_set_new(doc, "cacheScope", json_string(Name(cache_scope).data()));
  json_object_set_new(doc, "resultType", json_string(Name(result_type).data()));

  json_t* resources = json_array();
  if (!resources)
    return;

  for (const auto& resource : data) {
    json_t* res = json_object();
    if (!res)
      continue;

    resource.ToJson(res);
    json_array_append_new(resources, res);
  }
  json_object_set_new(doc, "resources", resources);
}

void ResourceContent::ToJson(json_t* doc) const {
  json_object_set_new(doc, "uri", json_string(uri.data()));
  json_object_set_new(doc, "mimeType", json_string(mime_type.data()));
  json_object_set_new(doc, "text", json_string(text.data()));
}

void ReadResourceResult::ToJson(json_t* doc) const {
  if (auto* contents_node = json_array()) {
    for (const auto& content : contents) {
      if (auto* content_node = json_object()) {
        content.ToJson(content_node);
        json_array_append_new(contents_node, content_node);
      }
    }
    json_object_set_new(doc, "contents", contents_node);
  }
}

struct ResourceDef {
  Resource info{};
  std::string content{};
};

static std::vector<Resource> resources_{};
static std::vector<std::string> contents_{};

static inline void RegisterResource(const ResourceDef def) {
  resources_.push_back(std::move(def.info));
  contents_.push_back(std::move(def.content));
}

static inline void InitStaticResources() {
  RegisterResource({
      {
          .uri = "file:///skill.md",
          .name = "Skills.md",
          .mime_type = "text/markdown",
      },
      "# Hello World",
  });
}

void InitResources() {
  InitStaticResources();
}

void GetAvailableResources(std::vector<Resource>& resources) {
  resources.append_range(resources_);
}

auto ReadResource(const std::string uri) -> std::optional<ReadResourceResult> {
  ReadResourceResult result{};
  for (auto idx = 0; idx < resources_.size(); idx++) {
    const auto& info = resources_[idx];
    if (info.uri != uri)
      continue;

    const auto& content = contents_[idx];
    result.contents.push_back({
        info.uri,
        info.mime_type,
        content,
    });
  }

  if (result.contents.empty())
    return std::nullopt;
  return result;
}
}  // namespace kura::mcp
