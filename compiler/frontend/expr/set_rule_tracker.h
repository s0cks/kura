#ifndef KURA_SET_RULE_TRACKER_H
#define KURA_SET_RULE_TRACKER_H

#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/expr/expr.h"

namespace kura::expr {
class SetRuleTracker;
class SetScope {
 private:
  SetRuleTracker* owner_;

 public:
  explicit SetScope(SetRuleTracker* owner);
  ~SetScope();
};

using SetEntry = SetRuleEntry;
using SetEntries = SetRuleEntries;

using SetEntriesList = std::vector<SetEntries>;

class ExprBuilder;
class SetRuleTracker {
  friend class SetScope;

 private:
  ExprBuilder* owner_;
  SetEntriesList set_scopes_{};

 public:
  explicit SetRuleTracker(ExprBuilder* owner) :
    owner_(owner) {}
  ~SetRuleTracker() = default;

  auto GetOwner() const -> ExprBuilder* {
    return owner_;
  }

  auto ActiveSetRules() const -> SetEntries;
  auto BuildSetRule(const cst::SetRule* rule) -> SetEntries;
  void AddSetRule(const cst::SetRule* rule);
  void RejectViewRules(const cst::SetRule* rule, const std::string& where);

  auto begin() -> SetEntriesList::iterator {
    return set_scopes_.begin();
  }

  auto begin() const -> SetEntriesList::const_iterator {
    return set_scopes_.begin();
  }

  auto rbegin() -> SetEntriesList::reverse_iterator {
    return set_scopes_.rbegin();
  }

  auto rbegin() const -> SetEntriesList::const_reverse_iterator {
    return set_scopes_.rbegin();
  }

  auto end() -> SetEntriesList::iterator {
    return set_scopes_.end();
  }

  auto end() const -> SetEntriesList::const_iterator {
    return set_scopes_.end();
  }

  auto rend() -> SetEntriesList::reverse_iterator {
    return set_scopes_.rend();
  }

  auto rend() const -> SetEntriesList::const_reverse_iterator {
    return set_scopes_.rend();
  }

  auto back() -> SetEntries& {
    return set_scopes_.back();
  }

  auto back() const -> const SetEntries& {
    return set_scopes_.back();
  }
};
}  // namespace kura::expr

#endif  // KURA_SET_RULE_TRACKER_H
