#include "mcp/content.h"

#include <jansson.h>

namespace kura::mcp {
void TextContent::ToJson(json_t* doc) const {
  json_object_set_new(doc, "type", json_string("text"));
  json_object_set_new(doc, "text", json_string(value.data()));
}

void EmbeddedResource::ToJson(json_t* doc) const {
  json_object_set_new(doc, "type", json_string("resource"));
  if (auto* resource_node = json_object()) {
    resource.ToJson(resource_node);
    json_object_set_new(doc, "resource", resource_node);
  }
}

void ResourceLink::ToJson(json_t* doc) const {}
}  // namespace kura::mcp
