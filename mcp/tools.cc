#include "mcp/tools.h"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"

static const constexpr char kExplainData[] = {
#if defined(__has_embed)
#embed "tools/explain.json" if_empty()
#endif
};
static const constexpr std::string_view kExplain{kExplainData, sizeof(kExplainData)};

static const constexpr char kFormatData[] = {
#if defined(__has_embed)
#embed "tools/format.json" if_empty()
#endif
};
static const constexpr std::string_view kFormat{kFormatData, sizeof(kFormatData)};

static const constexpr char kTestData[] = {
#if defined(__has_embed)
#embed "tools/test.json" if_empty()
#endif
};
static const constexpr std::string_view kTest{kTestData, sizeof(kTestData)};

static const constexpr char kLintData[] = {
#if defined(__has_embed)
#embed "tools/lint.json" if_empty()
#endif
};
static const constexpr std::string_view kLint{kLintData, sizeof(kLintData)};

static const constexpr char kBenchmarkData[] = {
#if defined(__has_embed)
#embed "tools/benchmark.json" if_empty()
#endif
};
static const constexpr std::string_view kBenchmark{kBenchmarkData, sizeof(kBenchmarkData)};

#pragma clang diagnostic pop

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

static inline auto ParseInputSchema(const std::string_view rhs) -> json_t* {
  return json_loads(rhs.data(), rhs.size(), 0);
}

void InitTools() {
  all_tools.push_back({
      "explain",
      "explain",
      "Explain an error code",
      ParseInputSchema(kExplain),
  });
  all_tools.push_back({
      "format",
      "format",
      "Format a kura source file",
      ParseInputSchema(kFormat),
  });
  all_tools.push_back({
      "test",
      "test",
      "Run tests against a kura source file",
      ParseInputSchema(kTest),
  });
  all_tools.push_back({
      "benchmark",
      "benchmark",
      "Run kura benchmarks",
      ParseInputSchema(kBenchmark),
  });
  all_tools.push_back({
      "lint",
      "lint",
      "Lint a kura source file",
      ParseInputSchema(kLint),
  });
}

void GetAvailableTools(ToolsList& rhs) {
  rhs.tools.append_range(all_tools);
}
}  // namespace kura::mcp
