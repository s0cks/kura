#include "mcp/cache_scope.h"

namespace kura::mcp {
auto ParseCacheScope(const std::string_view rhs) -> std::optional<CacheScope> {
  // TODO(@s0cks): ignore case here
  if (rhs == "public")
    return CacheScope::kPublicCacheScope;
  else if (rhs == "private")
    return CacheScope::kPrivateCacheScope;

  return std::nullopt;
}
}  // namespace kura::mcp
