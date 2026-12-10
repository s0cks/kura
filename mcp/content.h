#ifndef KURA_MCP_CONTENT_H
#define KURA_MCP_CONTENT_H

#include <concepts>
#include <jansson.h>
#include <string>
#include <variant>

#include "mcp/resources.h"

namespace kura::mcp {
struct TextContent {
  std::string value{};

  void ToJson(json_t* doc) const;
};

struct ResourceLink {
  std::string uri{};
  std::string name{};
  std::string description{};
  std::string mime_type{};

  void ToJson(json_t* doc) const;
};

struct EmbeddedResource {
  Resource resource{};

  void ToJson(json_t* doc) const;
};

template <typename T>
concept IsContent = std::convertible_to<T, TextContent> || std::convertible_to<T, ResourceLink> ||
                    std::convertible_to<T, EmbeddedResource>;

using Content = std::variant<TextContent, EmbeddedResource, ResourceLink>;

using ContentList = std::vector<Content>;
}  // namespace kura::mcp

#endif  // KURA_MCP_CONTENT_H
