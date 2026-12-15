#include "frontend/module/mount.h"

#include <algorithm>
#include <format>
#include <functional>
#include <optional>

namespace kura::module {
using syntax::Diagnostic;
using syntax::DiagnosticCode;
using syntax::DiagnosticCodes;
using syntax::Node;
using syntax::Severity;

namespace {
// Reports a problem with `where`, which `mount` needs to be different. The
// reason goes in the message; what to do about it in the help.
void Fail(Module& module, const DiagnosticCode code, const Span where, std::string message, std::string label,
          std::string help, const std::optional<Span> mount = std::nullopt, std::vector<std::string> notes = {}) {
  Diagnostic d{};
  d.code = code;
  d.severity = Severity::kError;
  d.span = where;
  d.message = std::move(message);
  d.span_label = std::move(label);
  d.help = std::move(help);
  d.notes = std::move(notes);
  if (mount && !(mount->begin == where.begin && mount->end == where.end))
    d.WithLabel(*mount, "needed by this `mount`");
  module.AddDiagnostic(std::move(d));
}

// What a function body evaluates to: through a block's last expression, and parentheses.
auto Tail(Node* body) -> Node* {
  while (body) {
    if (auto* block = body->As<syntax::Block>()) {
      body = block->result;
    } else if (auto* paren = body->As<syntax::Paren>()) {
      body = paren->inner;
    } else {
      break;
    }
  }
  return body;
}

auto TypeName(const Node* type) -> std::string {
  const auto* named = type ? type->As<syntax::NamedType>() : nullptr;
  return named ? named->name.GetValue() : std::string{};
}

auto ParamName(const Node* param) -> std::string {
  const auto* p = param ? param->As<syntax::Param>() : nullptr;
  return p ? p->name.GetValue() : std::string{};
}

auto ParamTypeName(const Node* param) -> std::string {
  const auto* p = param ? param->As<syntax::Param>() : nullptr;
  return p ? TypeName(p->type) : std::string{};
}

struct Parts {
  syntax::TypeDecl* state = nullptr;
  syntax::TypeDecl* message = nullptr;
  syntax::FnDecl* init = nullptr;
  syntax::FnDecl* update = nullptr;
  syntax::FnDecl* view = nullptr;
};

auto FindParts(syntax::Module* root) -> Parts {
  Parts parts{};
  for (auto* item : root->items) {
    if (auto* type = item->As<syntax::TypeDecl>()) {
      if (type->name.text == "State")
        parts.state = type;
      else if (type->name.text == "Message")
        parts.message = type;
    } else if (auto* fn = item->As<syntax::FnDecl>()) {
      if (fn->name.text == "init")
        parts.init = fn;
      else if (fn->name.text == "update")
        parts.update = fn;
      else if (fn->name.text == "view")
        parts.view = fn;
    }
  }
  return parts;
}

constexpr auto kContract =
    "a module that can be mounted exports the same five parts as a program:\n"
    "  pub type State = ...\n"
    "  pub type Message = ...\n"
    "  pub fn init(): State => ...\n"
    "  pub fn update(msg: Message, state: State): State => ...\n"
    "  pub fn view(state: State): Node => ...";

auto CheckTarget(Module& parent, const MountPlan& plan, Module& target) -> bool {
  const auto span = plan.decl->alias.span;
  const auto parts = FindParts(target.GetRoot());
  std::vector<std::string> problems{};

  if (!parts.state) {
    problems.emplace_back("`pub type State`");
  } else if (!parts.state->is_pub) {
    problems.emplace_back("`pub` on `type State` (it is private)");
  }

  if (!parts.message) {
    problems.emplace_back("`pub type Message`");
  } else if (!parts.message->is_pub) {
    problems.emplace_back("`pub` on `type Message` (it is private)");
  }

  if (!parts.init) {
    problems.emplace_back("`pub fn init(): State`");
  } else if (!parts.init->params.empty()) {
    problems.emplace_back("`init` without parameters (it has some)");
  } else if (!parts.init->is_pub) {
    problems.emplace_back("`pub` on `fn init` (it is private)");
  }

  if (!parts.update) {
    problems.emplace_back("`pub fn update(msg: Message, state: State): State`");
  } else {
    const auto& p = parts.update->params;
    if (p.size() != 2 || ParamTypeName(p[0]) != "Message" || ParamTypeName(p[1]) != "State" ||
        TypeName(parts.update->result) != "State") {
      problems.emplace_back("`update` as `pub fn update(msg: Message, state: State): State`");
    } else if (!parts.update->is_pub) {
      problems.emplace_back("`pub` on `fn update` (it is private)");
    }
  }

  if (!parts.view) {
    problems.emplace_back("`pub fn view(state: State): Node`");
  } else if (parts.view->params.size() != 1 || ParamTypeName(parts.view->params[0]) != "State") {
    problems.emplace_back("`view` as `pub fn view(state: State): Node`");
  } else if (!parts.view->is_pub) {
    problems.emplace_back("`pub` on `fn view` (it is private)");
  }

  if (problems.empty())
    return true;

  std::string list{};
  for (size_t i = 0; i < problems.size(); i++)
    list += (i ? ", " : "") + problems[i];

  Fail(parent, syntax::DiagnosticCodes::kMountMissingMember, span,
       std::format("`{}` can't be mounted: {} is missing or private in {}", plan.alias, list,
                   target.GetPath().filename().string()),
       "this module doesn't follow the public mount contract",
       "mark the required items `pub` in that module, or write the composition by hand instead of mounting it",
       std::nullopt, {kContract});
  return false;
}

struct SiteFinder {
  std::string alias;
  std::vector<MountPlan::ViewSite>& sites;
  Module& module;
  const syntax::FnDecl* current = nullptr;
  bool bad = false;

  void Walk(Node* node) {
    if (!node)
      return;

    const auto* previous = current;
    if (auto* fn = node->As<syntax::FnDecl>())
      current = fn;

    if (auto* element = node->As<syntax::UiElement>(); element && element->tag.GetValue() == alias) {
      std::string state_param{};
      if (current) {
        for (const auto* p : current->params) {
          if (ParamTypeName(p) == "State") {
            state_param = ParamName(p);
            break;
          }
        }
      }

      if (element->has_props || element->has_children || element->has_id || !element->directives.empty()) {
        Fail(module, DiagnosticCodes::kMountCannotExpand, element->span,
             std::format("`#{}` is a mounted view and can't take properties or children", alias),
             "remove what is inside",
             std::format("a mounted view is whole: `#{}` on its own, as `{}.view(state.{})`", alias, alias, alias));
        bad = true;
      } else if (state_param.empty()) {
        Fail(module, DiagnosticCodes::kMountCannotExpand, element->span,
             std::format("`#{}` has no State to show: the function around it takes none", alias),
             "no `State` parameter here",
             std::format("use `#{}` inside a function that takes the program's State, like `view(state: State)`",
                         alias));
        bad = true;
      } else {
        sites.push_back({element, state_param});
      }
    }

    node->ForEachChild([&](const Node* child) {
      Walk(const_cast<Node*>(child));
    });
    current = previous;
  }
};
}  // namespace

auto PlanMounts(Module& module) -> std::vector<MountPlan> {
  std::vector<MountPlan> plans{};
  auto* root = module.GetRoot();

  std::vector<syntax::MountDecl*> mounts{};
  for (auto* item : root->items) {
    if (auto* mount = item->As<syntax::MountDecl>())
      mounts.push_back(mount);
  }
  if (mounts.empty())
    return plans;

  const auto parts = FindParts(root);
  for (auto* mount : mounts) {
    MountPlan plan{};
    plan.decl = mount;
    plan.alias = mount->alias.GetValue();
    if (mount->alias.missing)
      continue;  // the parser said what is wrong

    const auto span = mount->alias.span;

    // Mounted twice.
    const auto first = std::find_if(plans.begin(), plans.end(), [&](const MountPlan& p) {
      return p.alias == plan.alias;
    });
    if (first != plans.end()) {
      Fail(module, DiagnosticCodes::kDuplicateMount, mount->span, std::format("`{}` is already mounted", plan.alias),
           "mounted twice", "remove one of them: a module is mounted once, as one field and one part of the UI");
      plans.push_back(std::move(plan));
      continue;
    }

    const auto* import = module.FindImport(plan.alias);
    if (!import) {
      Fail(module, DiagnosticCodes::kMountUnknownAlias, span,
           std::format("`{}` is not the name of an import", plan.alias), "no `use` gives this name",
           std::format("add `use \"{}.kui\" as {}` above, or mount the name an existing `use` has", plan.alias,
                       plan.alias));
      plans.push_back(std::move(plan));
      continue;
    }
    if (!import->is_module) {
      Fail(module, DiagnosticCodes::kMountNotModule, span, std::format("`{}` is a C header, not a module", plan.alias),
           "only `.kui` files can be mounted",
           "a mount is for a UI in another `.kui` file; C headers are used by calling what they declare");
      plans.push_back(std::move(plan));
      continue;
    }
    if (!import->module) {
      // The import has its own error (missing file, cycle); one problem is one report.
      plans.push_back(std::move(plan));
      continue;
    }
    plan.target = import->module;

    bool ok = CheckTarget(module, plan, *import->module);

    // ---- what this file has to have for the mount to be written into it ----
    const auto mount_span = mount->span;
    const auto cannot = [&](const Span where, std::string message, std::string label, std::string help) {
      Fail(module, DiagnosticCodes::kMountCannotExpand, where, std::move(message), std::move(label), std::move(help),
           mount_span);
      ok = false;
    };
    const auto manual =
        std::format("add it yourself, or leave `mount {}` out and write the composition by hand", plan.alias);

    // State: a record that doesn't have the field.
    if (!parts.state || !parts.state->type || !parts.state->type->Is<syntax::RecordType>()) {
      cannot(parts.state ? parts.state->span : mount_span,
             std::format("`mount {}` needs `State` to be a record, to add the field `{}: {}.State` to", plan.alias,
                         plan.alias, plan.alias),
             parts.state ? "this isn't a record type" : "this file has no `State`",
             parts.state ? "write `type State = { ... }` as a record" : "add `type State = { ... }`");
    } else {
      plan.state = parts.state;
      plan.state_record = parts.state->type->As<syntax::RecordType>();
      for (const auto* f : plan.state_record->fields) {
        const auto* field = f->As<syntax::Field>();
        if (field && field->name.GetValue() == plan.alias) {
          cannot(field->span, std::format("`State` already has a field called `{}`", plan.alias), "the name is taken",
                 std::format("rename that field, or mount `{}` under another name with `use ... as`", plan.alias));
          break;
        }
      }
    }

    // Message: a union or one variant, which can be given one more member.
    if (!parts.message || !parts.message->type ||
        !(parts.message->type->Is<syntax::UnionType>() || parts.message->type->Is<syntax::VariantType>() ||
          parts.message->type->Is<syntax::NamedType>())) {
      cannot(parts.message ? parts.message->span : mount_span,
             std::format("`mount {}` needs `Message` to be a union of variants, to add `{}.Message` to", plan.alias,
                         plan.alias),
             parts.message ? "this isn't a union" : "this file has no `Message`",
             parts.message ? "write `type Message = A | B | ...`" : "add `type Message = ...`");
    } else {
      plan.message = parts.message;
      const auto contains = [&](const Node* member) {
        const auto* q = member->As<syntax::QualifiedType>();
        return q && q->qualifier.GetValue() == plan.alias && q->member.GetValue() == "Message";
      };
      const auto* onion = parts.message->type->As<syntax::UnionType>();
      const bool has =
          onion ? std::any_of(onion->members.begin(), onion->members.end(), contains) : contains(parts.message->type);
      if (has) {
        cannot(parts.message->span, std::format("`Message` already includes `{}.Message`", plan.alias),
               "`mount` adds this member itself", "remove it from `Message`: the mount adds it");
      }
    }

    // init: returns a record literal that doesn't have the entry.
    if (!parts.init || !parts.init->params.empty()) {
      cannot(parts.init ? parts.init->span : mount_span,
             std::format("`mount {}` needs `fn init(): State` to add `{}: {}.init()` to", plan.alias, plan.alias,
                         plan.alias),
             "this file has no usable `init`", "add `fn init(): State => { ... }`");
    } else if (auto* record = Tail(parts.init->body) ? Tail(parts.init->body)->As<syntax::RecordLit>() : nullptr) {
      plan.init_record = record;
      for (const auto* e : record->entries) {
        const auto* entry = e->As<syntax::Arg>();
        if (entry && (entry->form == syntax::Arg::kNamed || entry->form == syntax::Arg::kPun) &&
            entry->name.GetValue() == plan.alias) {
          cannot(entry->span, std::format("`init` already sets `{}`", plan.alias), "the mount sets it",
                 std::format("remove `{}: ...` from `init`: the mount adds `{}: {}.init()`", plan.alias, plan.alias,
                             plan.alias));
          break;
        }
      }
    } else {
      cannot(parts.init->body ? parts.init->body->span : parts.init->span,
             std::format("`init` doesn't end in a record literal, so `{}: {}.init()` can't be added to it", plan.alias,
                         plan.alias),
             "this isn't `{ ... }`", manual);
    }

    // update: a `match msg { ... }` that gets an arm.
    if (!parts.update || parts.update->params.size() != 2) {
      cannot(
          parts.update ? parts.update->span : mount_span,
          std::format("`mount {}` needs `fn update(msg: Message, state: State): State` to add an arm to", plan.alias),
          "this file has no usable `update`",
          "add `fn update(msg: Message, state: State): State => match msg { ... }`");
    } else {
      plan.update_msg = ParamName(parts.update->params[0]);
      plan.update_state = ParamName(parts.update->params[1]);
      auto* match = Tail(parts.update->body) ? Tail(parts.update->body)->As<syntax::MatchExpr>() : nullptr;
      const auto* scrutinee = match && match->scrutinee ? match->scrutinee->As<syntax::VarRef>() : nullptr;
      if (!match || !scrutinee || scrutinee->name.GetValue() != plan.update_msg) {
        cannot(parts.update->body ? parts.update->body->span : parts.update->span,
               std::format("`update` isn't a `match {}`, so an arm for `{}.Message` can't be added to it",
                           plan.update_msg, plan.alias),
               "this isn't `match msg { ... }`", manual);
      } else {
        plan.update_match = match;
        for (const auto* a : match->arms) {
          const auto* arm = a->As<syntax::MatchArm>();
          const auto* type = arm && arm->pattern ? arm->pattern->As<syntax::TypePattern>() : nullptr;
          if (type && type->qualifier.GetValue() == plan.alias) {
            cannot(arm->span, std::format("`update` already has an arm for `{}.Message`", plan.alias),
                   "the mount adds this arm",
                   "remove it: the mount adds the arm that calls `" + plan.alias + ".update`");
            break;
          }
        }
      }
    }

    // view: where `#alias` is.
    SiteFinder finder{plan.alias, plan.view_sites, module, nullptr, false};
    for (auto* item : root->items)
      finder.Walk(item);
    if (finder.bad)
      ok = false;
    if (plan.view_sites.empty() && !finder.bad) {
      Diagnostic d{};
      d.code = DiagnosticCodes::kMountNeverShown;
      d.severity = Severity::kWarning;
      d.span = span;
      d.message =
          std::format("`{}` is mounted but `#{}` is never used, so its view is never shown", plan.alias, plan.alias);
      d.span_label = "never shown";
      d.help = std::format("put `#{}` where the view should go, for instance in `view`", plan.alias);
      module.AddDiagnostic(std::move(d));
    }

    plan.ok = ok;
    plans.push_back(std::move(plan));
  }
  return plans;
}

namespace {
auto Name(const std::string& text, const Span span) -> syntax::Name {
  syntax::Name name{};
  name.span = span;
  name.text = text;
  name.missing = false;
  return name;
}

auto Ref(const std::string& name, const Span span) -> Node* {
  auto* ref = syntax::VarRef::New(span);
  ref->name = Name(name, span);
  return ref;
}

auto MemberOf(Node* object, const std::string& member, const Span span) -> Node* {
  auto* m = syntax::Member::New(span);
  m->object = object;
  m->member = Name(member, span);
  return m;
}

auto CallOf(Node* callee, std::vector<Node*> args, const Span span) -> Node* {
  auto* call = syntax::Call::New(span);
  call->callee = callee;
  call->args = std::move(args);
  return call;
}

auto QualifiedOf(const std::string& alias, const std::string& member, const Span span) -> Node* {
  auto* type = syntax::QualifiedType::New(span);
  type->qualifier = Name(alias, span);
  type->member = Name(member, span);
  return type;
}
}  // namespace

void ApplyMounts(Module& module, const std::vector<MountPlan>& plans) {
  (void)module;
  for (const auto& plan : plans) {
    if (!plan.ok)
      continue;

    // Everything made here is "at" the mount: that is where an error in it is shown.
    const auto at = plan.decl->span;
    const auto& alias = plan.alias;

    // type State = { ..., inv: inv.State }
    auto* field = syntax::Field::New(at);
    field->name = Name(alias, at);
    field->type = QualifiedOf(alias, "State", at);
    plan.state_record->fields.push_back(field);

    // type Message = ... | inv.Message
    auto* message_type = QualifiedOf(alias, "Message", at);
    if (auto* onion = plan.message->type->As<syntax::UnionType>()) {
      onion->members.push_back(message_type);
    } else {
      auto* made = syntax::UnionType::New(plan.message->type->span);
      made->members = {plan.message->type, message_type};
      plan.message->type = made;
    }

    // fn init(): State => { ..., inv: inv.init() }
    auto* init_entry = syntax::Arg::New(at);
    init_entry->form = syntax::Arg::kNamed;
    init_entry->name = Name(alias, at);
    init_entry->value = CallOf(MemberOf(Ref(alias, at), "init", at), {}, at);
    plan.init_record->entries.push_back(init_entry);

    // inv.Message => { state | inv: inv.update(msg, state.inv) }
    auto* pattern = syntax::TypePattern::New(at);
    pattern->qualifier = Name(alias, at);
    pattern->member = Name("Message", at);

    auto* entry = syntax::UpdateEntry::New(at);
    entry->path = {Name(alias, at)};
    entry->op = syntax::UpdateEntry::kSet;
    entry->op_span = at;
    entry->value = CallOf(MemberOf(Ref(alias, at), "update", at),
                          {Ref(plan.update_msg, at), MemberOf(Ref(plan.update_state, at), alias, at)}, at);
    auto* update = syntax::RecordUpdate::New(at);
    update->base = Ref(plan.update_state, at);
    update->entries = {entry};

    auto* arm = syntax::MatchArm::New(at);
    arm->pattern = pattern;
    arm->body = update;
    // First, so an arm that catches everything further down can't hide it.
    plan.update_match->arms.insert(plan.update_match->arms.begin(), arm);

    // #inv  =>  inv.view(state.inv)
    for (const auto& site : plan.view_sites) {
      site.element->expansion =
          CallOf(MemberOf(Ref(alias, at), "view", at), {MemberOf(Ref(site.state_param, at), alias, at)}, at);
    }
  }
}

auto ExpandMounts(Module& module) -> bool {
  const auto plans = PlanMounts(module);
  ApplyMounts(module, plans);
  return std::all_of(plans.begin(), plans.end(), [](const MountPlan& p) {
    return p.ok;
  });
}
}  // namespace kura::module
