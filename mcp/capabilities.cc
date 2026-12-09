#include "mcp/capabilities.h"

#include <jansson.h>

namespace kura::mcp {
void Caps::ToJson(json_t* doc) const {
  json_object_set_new(doc, "listChanged", json_boolean(list_changed));
}

void PromptCaps::ToJson(json_t* doc) const {
  Caps::ToJson(doc);
}

void ResourceCaps::ToJson(json_t* doc) const {
  Caps::ToJson(doc);
  json_object_set_new(doc, "subscribe", json_boolean(subscribe));
}

void ToolsCaps::ToJson(json_t* doc) const {
  Caps::ToJson(doc);
}

void Capabilities::ToJson(json_t* doc) const {
  if (auto* tools_node = json_object()) {
    tools.ToJson(tools_node);
    json_object_set_new(doc, "tools", tools_node);
  }

  if (auto* resources_node = json_object()) {
    resources.ToJson(resources_node);
    json_object_set_new(doc, "resources", resources_node);
  }

  if (auto* prompts_node = json_object()) {
    prompts.ToJson(prompts_node);
    json_object_set_new(doc, "prompts", prompts_node);
  }
}
}  // namespace kura::mcp
