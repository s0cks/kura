#include "compiler/frontend/expr/unused_tracker.h"

namespace kura {
void UnusedTracker::TrackDeclaration(const LocalVariable* local, const std::string& name, const Span& span,
                                     SymbolRole role, bool is_ghost, bool is_exported) {
  if (!local || name == "_" || name.starts_with('%') || is_ghost || is_exported)
    return;
  tracked_symbols_[local] = TrackedSymbol{
      .name = name,
      .span = span,
      .role = role,
      .read_count = 0,
      .is_ghost = is_ghost,
      .is_exported = is_exported,
  };

  if (!scope_tracked_.empty())
    scope_tracked_.back().push_back(local);
}
}  // namespace kura
