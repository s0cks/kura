#ifndef KURA_EXPR_GHOST_H
#define KURA_EXPR_GHOST_H

#include <unordered_map>
#include <unordered_set>

#include "runtime/local_scope.h"

namespace kura {
class GhostTracker {
 private:
  uint32_t ghost_depth_ = 0;

  std::unordered_set<std::string> functions_{};
  std::unordered_set<const LocalVariable*> locals_{};
  std::unordered_set<std::string> types_{};
  std::unordered_map<std::string, std::unordered_set<std::string>> record_fields_{};

 public:
  GhostTracker() = default;
  ~GhostTracker() = default;

  auto InGhostContext() const -> bool {
    return ghost_depth_ > 0;
  }
};

struct GhostScope {
  uint32_t& depth;
  bool active;

  GhostScope(uint32_t& d, bool is_active) :
    depth(d),
    active(is_active) {
    if (active)
      depth++;
  }
  GhostScope(GhostScope&&) = delete;
  GhostScope(const GhostScope&) = delete;
  ~GhostScope() {
    if (active)
      depth--;
  }

  auto operator=(GhostScope&&) = delete;
  auto operator=(const GhostScope&) = delete;
};
}  // namespace kura

#endif  // KURA_EXPR_GHOST_H
