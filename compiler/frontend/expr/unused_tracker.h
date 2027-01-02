#ifndef KURA_UNUSED_EXPR_TRACKER_H
#define KURA_UNUSED_EXPR_TRACKER_H

#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/span.h"
#include "runtime/local_scope.h"

namespace kura {
#define FOR_EACH_SYMBOL_ROLE(V) \
  V(Local)                      \
  V(Param)                      \
  V(Function)

enum class SymbolRole : uint8_t {
#define DEFINE_KIND(Name) k##Name,
  FOR_EACH_SYMBOL_ROLE(DEFINE_KIND)
#undef DEFINE_KIND
};

struct TrackedSymbol {
  std::string name{};
  Span span{};
  SymbolRole role = SymbolRole::kLocal;
  uint32_t read_count = 0;
  bool is_ghost = false;
  bool is_exported = false;
  bool is_toplevel = false;
};

class UnusedTracker {
 public:
  using ScopeTracked = std::vector<std::vector<const LocalVariable*>>;
  using TrackedSymbols = std::unordered_map<const LocalVariable*, TrackedSymbol>;

  class FnScope {
   private:
    const LocalVariable** current_;

   public:
    FnScope(UnusedTracker& owner, LocalVariable* local) :
      current_(&owner.current_function_local_) {
      SetCurrent(local);
    }
    ~FnScope() {
      SetCurrent(nullptr);
    }

    inline auto GetCurrent() const -> const LocalVariable* {
      return (*current_);
    }

    inline void SetCurrent(const LocalVariable* rhs) {
      (*current_) = rhs;
    }

    inline void ClearCurrent() {
      return SetCurrent(nullptr);
    }
  };

 private:
  const LocalVariable* current_function_local_ = nullptr;
  TrackedSymbols tracked_symbols_{};
  ScopeTracked scope_tracked_{};

 public:
  UnusedTracker() = default;
  ~UnusedTracker() = default;

  auto GetCurrentFunctionLocal() const -> const LocalVariable* {
    return current_function_local_;
  }

  auto GetTrackedSymbols() const -> const TrackedSymbols& {
    return tracked_symbols_;
  }

  auto GetTrackedSymbols() -> TrackedSymbols& {
    return tracked_symbols_;
  }

  auto GetScopeTracked() const -> const ScopeTracked& {
    return scope_tracked_;
  }

  auto GetScopeTracked() -> ScopeTracked& {
    return scope_tracked_;
  }

  void TrackDeclaration(const LocalVariable* local, const std::string& name, const Span& span, SymbolRole role,
                        bool is_ghost = false, bool is_exported = false, bool is_toplevel = false);

#define DEFINE_TRACK(_Name)                                                                               \
  inline void Track##_Name(const LocalVariable* local, const std::string& name, const Span& span,         \
                           bool is_ghost = false, bool is_exported = false, bool is_toplevel = false) {   \
    return TrackDeclaration(local, name, span, SymbolRole::k##_Name, is_ghost, is_exported, is_toplevel); \
  }                                                                                                       \
  inline void Track##_Name(const LocalVariable* local, const cst::Name& name, bool is_ghost = false,      \
                           bool is_exported = false, bool is_toplevel = false) {                          \
    return Track##_Name(local, name.text, name.span, is_ghost, is_exported, is_toplevel);                 \
  }

  FOR_EACH_SYMBOL_ROLE(DEFINE_TRACK);
#undef DEFINE_TRACK
};

}  // namespace kura

#endif  // KURA_UNUSED_EXPR_TRACKER_H
