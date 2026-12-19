#ifndef KURA_LOCALS_SCOPE_H
#define KURA_LOCALS_SCOPE_H

#include "compiler/frontend/expr/unused_tracker.h"

namespace kura::expr {
class ExprBuilder;
class ModuleBuilder;
class LocalsScope {
 private:
  ModuleBuilder* owner_;
  ExprBuilder* builder_ = nullptr;

  auto scope() -> UnusedTracker::ScopeTracked&;
  auto symbols() -> UnusedTracker::TrackedSymbols&;

 public:
  explicit LocalsScope(ModuleBuilder* owner, ExprBuilder* builder = nullptr);
  explicit LocalsScope(ExprBuilder* owner);
  ~LocalsScope();

  auto GetOwner() const -> ModuleBuilder* {
    return owner_;
  }
};
}  // namespace kura::expr

#endif  // KURA_LOCALS_SCOPE_H
