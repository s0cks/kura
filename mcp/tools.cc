#include "mcp/tools.h"

namespace kura::mcp {
void Tool::ToJson(json_t* doc) const {
  json_object_set(doc, "name", json_string(name.data()));
  json_object_set(doc, "title", json_string(title.data()));
  json_object_set(doc, "description", json_string(description.data()));
  if (input_scheme)
    json_object_set(doc, "inputSchema", input_scheme);
}

void ToolsList::ToJson(json_t* doc) const {
  json_object_set(doc, "resultType", json_string(result_type.data()));
  json_object_set(doc, "ttlMs", json_integer(ttl));
  json_object_set(doc, "cacheScope", json_string(cache_scope.data()));

  json_t* tools_node = json_array();
  if (!tools_node)
    return;

  for (const auto& tool : tools) {
    json_t* tool_node = json_object();
    if (!tool_node)
      return;

    tool.ToJson(tool_node);
    json_array_append_new(tools_node, tool_node);
  }
  json_object_set(doc, "tools", tools_node);
}

static std::vector<Tool> all_tools{};

static inline auto CreateExplainToolInputSchema() -> json_t* {
  json_t* input_scheme = json_object();
  if (input_scheme) {
    json_object_set(input_scheme, "type", json_string("object"));

    json_t* required = json_array();
    if (required) {
      json_array_append(required, json_string("code"));
      json_object_set(input_scheme, "required", required);
    }

    json_t* properties = json_object();
    if (properties) {
      json_t* code = json_object();
      if (code) {
        json_object_set(code, "type", json_string("string"));
        json_object_set(code, "description", json_string("The code to explain"));
        json_object_set(properties, "code", code);
      }
      json_object_set(input_scheme, "properties", properties);
    }
  }
  return input_scheme;
}

void InitTools() {
  all_tools.push_back({
      "explain",
      "explain",
      "Explain an error code",
      CreateExplainToolInputSchema(),
  });
}

void GetAvailableTools(ToolsList& rhs) {
  rhs.tools.append_range(all_tools);
}
}  // namespace kura::mcp
