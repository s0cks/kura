#ifndef KURA_MCP_CAPABILITIES_H
#define KURA_MCP_CAPABILITIES_H

#include <jansson.h>

namespace kura::mcp {
struct Caps {
  bool list_changed = false;

  void ToJson(json_t* doc) const;
};

struct PromptCaps : Caps {
  void ToJson(json_t* doc) const;
};

struct ResourceCaps : Caps {
  bool subscribe = false;

  void ToJson(json_t* doc) const;
};

struct ToolsCaps : Caps {
  void ToJson(json_t* doc) const;
};

struct Capabilities {
  ToolsCaps tools{};
  ResourceCaps resources{};
  PromptCaps prompts{};

  void ToJson(json_t* doc) const;
};
}  // namespace kura::mcp

#endif  // KURA_MCP_CAPABILITIES_H
