#ifndef KURA_MODULE_MOUNT_H
#define KURA_MODULE_MOUNT_H

#include <string>
#include <vector>

#include "frontend/module/module.h"

// `mount inv` folds a module that follows the UI contract into this one:
//
//   use "inventory.kui" as inv
//   mount inv
//
// becomes, as if it had been written out by hand:
//
//   type Message = ... | inv.Message                     (a member of the union)
//   type State = { ..., inv: inv.State }                 (a field)
//   fn init(): State => { ..., inv: inv.init() }         (an entry in the record)
//   fn update(msg, state) => match msg {                 (an arm, first)
//     inv.Message => { state | inv: inv.update(msg, state.inv) }
//     ...
//   fn view(state) => ... #inv ...                       (#inv is inv.view(state.inv))
//
// Only a file where that is what the code already looks like is expanded:
// where it is anything else, `mount` says what to change, or to write the
// composition by hand. It never guesses.
namespace kura::module {
struct MountPlan {
  // The `mount` this is about.
  syntax::MountDecl* decl = nullptr;
  std::string alias{};
  Module* target = nullptr;

  // Every part was found and has the shape the expansion needs.
  bool ok = false;

  syntax::TypeDecl* state = nullptr;
  syntax::RecordType* state_record = nullptr;
  syntax::TypeDecl* message = nullptr;
  syntax::RecordLit* init_record = nullptr;
  syntax::MatchExpr* update_match = nullptr;
  std::string update_msg{};
  std::string update_state{};

  struct ViewSite {
    syntax::UiElement* element = nullptr;
    // The parameter of the enclosing function that is the State.
    std::string state_param{};
  };
  std::vector<ViewSite> view_sites{};
};

// Checks every `mount` of `module` against the module it names and against
// the shape of `module` itself. What is wrong is added to the module's
// diagnostics, each with the reason and what to do about it. Nothing is changed.
auto PlanMounts(Module& module) -> std::vector<MountPlan>;

// Carries out the plans that are ok, in the tree of `module`. This changes the
// tree: do it on a tree that is only going to be compiled, never on one that
// is shown to a person (the language server's), because the nodes it adds
// have no place in the text; their spans are the span of the `mount`.
void ApplyMounts(Module& module, const std::vector<MountPlan>& plans);

// Both. True when every `mount` was expanded.
auto ExpandMounts(Module& module) -> bool;
}  // namespace kura::module

#endif  // KURA_MODULE_MOUNT_H
