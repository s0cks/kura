#include "mcp/resources.h"

#include <atomic>
#include <jansson.h>

#include "explain/index.h"
#include "libs/djot/include/djot.h"
#include "mcp/collection.h"
#include "mcp/result_type.h"

namespace kura::mcp {
void ResourceTemplate::ToJson(json_t* doc) const {
  json_object_set_new(doc, "uriTemplate", json_string(uri.data()));
  json_object_set_new(doc, "name", json_string(name.data()));
  json_object_set_new(doc, "title", json_string(title.data()));
  json_object_set_new(doc, "description", json_string(description.data()));
  json_object_set_new(doc, "mimeType", json_string(mime_type.data()));
}

void ResourceTemplateList::ToJson(json_t* doc) const {
  if (auto* resources = json_array()) {
    for (const auto& resource : data) {
      if (auto* res = json_object()) {
        resource.ToJson(res);
        json_array_append_new(resources, res);
      }
    }

    json_object_set_new(doc, "resources", resources);
  }
}

void ResourceAnnotation::ToJson(json_t* doc) const {
  if (auto* audience_node = json_array()) {
    switch (audience) {
      case kUser:
        json_array_append_new(audience_node, json_string("user"));
        break;
      case kAssistant:
        json_array_append_new(audience_node, json_string("assistant"));
        break;
      case kBoth:
        json_array_append_new(audience_node, json_string("user"));
        json_array_append_new(audience_node, json_string("assistant"));
        break;
    }
    json_object_set_new(doc, "audience", audience_node);
  }
  json_object_set_new(doc, "priority", json_real(priority));
  json_object_set_new(doc, "lastModified", json_string(last_modified.data()));
}

void Resource::ToJson(json_t* doc) const {
  json_object_set_new(doc, "name", json_string(name.data()));
  json_object_set_new(doc, "uri", json_string(uri.data()));
  json_object_set_new(doc, "mimeType", json_string(mime_type.data()));
  json_object_set_new(doc, "title", json_string(title.data()));
  json_object_set_new(doc, "description", json_string(description.data()));
  if (size > 0)
    json_object_set_new(doc, "size", json_integer(size));
  json_object_set_new(doc, "text", json_string(text.data()));
  if (annotations) {
    if (auto* annotations_node = json_object()) {
      annotations->ToJson(annotations_node);
      json_object_set_new(doc, "annotations", annotations_node);
    }
  }
}

void ResourceList::ToJson(json_t* doc) const {
  json_object_set_new(doc, "ttlMs", json_integer(ttl_ms));
  json_object_set_new(doc, "cacheScope", json_string(Name(cache_scope).data()));
  json_object_set_new(doc, "resultType", json_string(Name(result_type).data()));
  if (next_cursor)
    json_object_set_new(doc, "nextCursor", json_string(next_cursor->data()));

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

static Collection<Resource> resources_{};
static std::vector<std::string> contents_{};

auto GetResources() -> const ResourceCollection& {
  return resources_;
}

static inline void RegisterResource(const ResourceDef def) {
  resources_.Add(std::move(def.info));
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

static constexpr const std::string_view kExplainPrefix = "kura://explain/";
void GetAvailableResourceTemplates(std::vector<ResourceTemplate>& resources) {
  resources.push_back({
      .uri = "kur://explain/{code}",
      .name = "explain",
      .title = "Explain Error Code",
      .description = "Lookup compiler diagnostic or lint explanation",
      .mime_type = "text/markdown",
  });
}

auto ReadResource(const std::string uri) -> std::optional<ReadResourceResult> {
  ReadResourceResult result{};
  for (auto idx = 0; idx < resources_.GetLength(); idx++) {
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

  if (uri.starts_with(kExplainPrefix)) {
    const auto code = uri.substr(kExplainPrefix.size());
    const auto explanation = kura::explain::load_explanation(code);
    if (!explanation)
      return std::nullopt;

    const auto doc = djot::ParseToTree(explanation->text);
    if (!doc)
      return std::nullopt;

    result.contents.push_back({
        uri,
        "text/markdown",
        djot::ToMarkdown(doc),
    });
  }

  if (result.contents.empty())
    return std::nullopt;

  return result;
}
}  // namespace kura::mcp
