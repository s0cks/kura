#ifndef KURA_MCP_CACHE_SCOPE_H
#define KURA_MCP_CACHE_SCOPE_H

#include <optional>
#include <ostream>
#include <string_view>

namespace kura::mcp {

#define FOR_EACH_CACHE_SCOPE(V) \
  V(Public)                     \
  V(Private)

// clang-format off
enum class CacheScope {
#define DEFINE_KIND(Name) \
  k##Name##CacheScope,

  FOR_EACH_CACHE_SCOPE(DEFINE_KIND)
#undef DEFINE_KIND

  kTotalNumberOfCacheScopes,
  kDefaultCacheScope = kPublicCacheScope,
};
// clang-format on

auto ParseCacheScope(const std::string_view rhs) -> std::optional<CacheScope>;

static inline auto Name(const CacheScope& rhs) -> std::string_view {
  switch (rhs) {
    case CacheScope::kPublicCacheScope:
      return "public";
    case CacheScope::kPrivateCacheScope:
      return "private";
    default:
      return "unknown";
  }
}

static inline auto operator<<(std::ostream& stream, const CacheScope& rhs) -> std::ostream& {
  return stream << Name(rhs);
}

}  // namespace kura::mcp

#endif  // KURA_MCP_CACHE_SCOPE_H
