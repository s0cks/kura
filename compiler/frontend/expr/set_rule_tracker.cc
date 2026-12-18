#include "compiler/frontend/expr/set_rule_tracker.h"

#include "compiler/frontend/expr/expr_builder.h"

namespace kura::expr {
SetScope::SetScope(SetRuleTracker* owner) :
  owner_(owner) {
  owner_->set_scopes_.emplace_back();
}

SetScope::~SetScope() {
  owner_->set_scopes_.pop_back();
}

auto SetRuleTracker::ActiveSetRules() const -> SetEntries {
  SetEntries rules{};
  for (const auto& scope : set_scopes_)
    rules.insert(rules.end(), scope.begin(), scope.end());
  return rules;
}

void SetRuleTracker::AddSetRule(const cst::SetRule* rule) {
  auto entries = BuildSetRule(rule);
  auto& scope = set_scopes_.back();
  scope.insert(scope.end(), entries.begin(), entries.end());
}

auto SetRuleTracker::BuildSetRule(const cst::SetRule* rule) -> SetEntries {
  const auto& tag = rule->tag.text;
  const auto kind = NodeExpr::ParseKind(tag);
  if (!kind)
    GetOwner()->Error(rule, "unknown UI element '#" + tag + "' in a `set` rule");

  SetEntries entries{};
  for (const auto* prop : rule->props) {
    const auto* arg = prop->As<cst::Arg>();
    if (arg->form != cst::Arg::kNamed && arg->form != cst::Arg::kPun)
      GetOwner()->Error(prop, "a `set` rule takes named properties, like `set " + tag + "(size: 12px)`");

    entries.push_back({*kind, arg->name.text, GetOwner()->Build(arg->value)});
  }

  return entries;
}

void SetRuleTracker::RejectViewRules(const cst::SetRule* rule, const std::string& where) {
  if (rule->tag.text == "view")
    GetOwner()->Error(
        rule, "`set view` can't be written in " + where +
                  ": the view is the same for all of `view`, so it is set at the top level of a file, or before "
                  "the body of `view`");
}
}  // namespace kura::expr
