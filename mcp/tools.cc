#include "mcp/tools.h"

#include <iostream>
#include <jansson.h>

#include "djot.h"
#include "explain/index.h"
#include "mcp/content.h"
#include "mcp/tools/benchmark.h"
#include "mcp/tools/explain.h"
#include "mcp/tools/format.h"
#include "mcp/tools/lint.h"
#include "mcp/tools/test.h"

namespace kura::mcp {
void ToolResult::ToJson(json_t* doc) const {
  json_object_set_new(doc, "resultType", json_string(Name(result_type).data()));
  json_object_set_new(doc, "isError", json_boolean(is_error));

  if (auto* content_node = json_array()) {
    for (const auto& c : content) {
      if (auto* c_node = json_object()) {
        if (const auto* text = std::get_if<TextContent>(&c)) {
          text->ToJson(c_node);
        } else if (const auto* link = std::get_if<ResourceLink>(&c)) {
          link->ToJson(c_node);
        } else if (const auto* embedded = std::get_if<EmbeddedResource>(&c)) {
          embedded->ToJson(c_node);
        } else {
          continue;
        }

        json_array_append_new(content_node, c_node);
      }
    }
    json_object_set_new(doc, "content", content_node);
  }
}

void Tool::ToJson(json_t* doc) const {
  json_object_set(doc, "name", json_string(name.data()));
  json_object_set(doc, "title", json_string(title.data()));
  json_object_set(doc, "description", json_string(description.data()));
  if (input_scheme)
    json_object_set(doc, "inputSchema", input_scheme);
}

void ToolsList::ToJson(json_t* doc) const {
  json_object_set(doc, "ttlMs", json_integer(ttl_ms));
  json_object_set_new(doc, "cacheScope", json_string(Name(cache_scope).data()));
  json_object_set_new(doc, "resultType", json_string(Name(result_type).data()));

  json_t* tools_node = json_array();
  if (!tools_node)
    return;

  for (const auto& tool : data) {
    json_t* tool_node = json_object();
    if (!tool_node)
      return;

    tool.ToJson(tool_node);
    json_array_append_new(tools_node, tool_node);
  }
  json_object_set(doc, "tools", tools_node);
}

struct ToolDef {
  Tool info{};
  ToolFn fn{};
};

static Collection<Tool> tools_{};
static std::vector<ToolFn> fns_{};

static inline auto ParseInputSchema(const std::string_view rhs) -> json_t* {
  return json_loads(rhs.data(), rhs.size(), 0);
}

auto CallTool(const std::string_view name, json_t* args) -> std::optional<ToolResult> {
  for (auto idx = 0; idx < tools_.GetLength(); idx++) {
    if (tools_[idx].name == name)
      return fns_[idx](args);
  }

  return std::nullopt;
}

template <typename T>
concept ToolDesc = requires(json_t* args) {
  { T::GetName() } -> std::convertible_to<std::string_view>;
  { T::GetTitle() } -> std::convertible_to<std::string_view>;
  { T::GetDescription() } -> std::convertible_to<std::string_view>;
  { T::GetInputSchema() } -> std::convertible_to<json_t*>;
  { T::Execute(args) } -> std::convertible_to<std::optional<ToolResult>>;
};

template <ToolDesc T>
static inline void Register() {
  tools_.Add(Tool{
      .name = std::string(T::GetName()),
      .title = std::string(T::GetTitle()),
      .description = std::string(T::GetDescription()),
      .input_scheme = T::GetInputSchema(),
  });
  fns_.push_back(&T::Execute);
}

void InitTools() {
  Register<tools::Explain>();
  Register<tools::Format>();
  Register<tools::Lint>();
  Register<tools::Benchmark>();
  Register<tools::Test>();
}

auto GetTools() -> const ToolCollection& {
  return tools_;
}
}  // namespace kura::mcp
