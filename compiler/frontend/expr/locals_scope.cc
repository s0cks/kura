#include "compiler/frontend/expr/locals_scope.h"

#include "compiler/frontend/expr/expr_builder.h"

namespace kura::expr {
LocalsScope::LocalsScope(ModuleBuilder* owner, ExprBuilder* builder) :
  owner_(owner),
  builder_(builder) {
  GetOwner()->PushScope();
  if (builder_)
    scope().emplace_back();
}

LocalsScope::LocalsScope(ExprBuilder* owner) {
  KASSERT(owner);
  owner_ = owner->GetOwner();
  GetOwner()->PushScope();
  builder_ = owner;
  scope().emplace_back();
}

LocalsScope::~LocalsScope() {
  if (builder_ && !scope().empty()) {
    for (const auto* local : scope().back()) {
      if (const auto it = symbols().find(local); it != symbols().end()) {
        if (it->second.read_count == 0 && !it->second.is_ghost)
          builder_->EmitUnusedWarning(it->second);
        symbols().erase(it);
      }
    }
    scope().pop_back();
  }

  GetOwner()->PopScope();
}

auto LocalsScope::scope() -> UnusedTracker::ScopeTracked& {
  return builder_->unused_tracker_.GetScopeTracked();
}

auto LocalsScope::symbols() -> UnusedTracker::TrackedSymbols& {
  return builder_->unused_tracker_.GetTrackedSymbols();
}
}  // namespace kura::expr
