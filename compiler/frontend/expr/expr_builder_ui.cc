#include "compiler/frontend/expr/expr_builder.h"
#include "compiler/frontend/expr/locals_scope.h"

namespace kura::expr {
auto ExprBuilder::BuildUi(const cst::UiElement* ctx) -> Expr* {
  // `#inv` where `inv` is mounted stands for `inv.view(state.inv)`: see `mount`
  if (ctx->expansion != nullptr)
    return Build(ctx->expansion);

  const auto& tag = ctx->tag.text;
  const auto kind = NodeExpr::ParseKind(tag);
  if (!kind)
    Error(ctx, "unknown UI element '#" + tag + "'");

  if (*kind == NodeExpr::Kind::kView)
    Error(ctx,
          "#view can't be written: the view is made by Kura, and is the root of every view. Style it with a "
          "`set view(...)` rule at the top level of the file or before the body of `view`");

  NodeExpr::PropertyList properties{};
  for (const auto* arg_node : ctx->props) {
    const auto* arg = arg_node->As<cst::Arg>();
    switch (arg->form) {
      case cst::Arg::kNamed:
      case cst::Arg::kPun: {
        const auto property = Property::FindOrCreate(String::New(arg->name.text), Type::NoneType());
        properties.push_back(StorePropertyExpr::New(property, Build(arg->value)));
        break;
      }
      case cst::Arg::kPositional: {
        // Views are not specified yet: a positional argument, as in
        // `#text(model.message)`, is stored as the `value` property. The space is the exception, as in Typst:
        // `#h(8px)` is 8px of width, `#v(1fr)` a share of the height, and `#image("logo.png")` is the file of the
        // picture.
        const auto name = *kind == NodeExpr::Kind::kH     ? "width"
                        : *kind == NodeExpr::Kind::kV     ? "height"
                        : *kind == NodeExpr::Kind::kImage ? "source"
                                                          : "value";
        const auto property = Property::FindOrCreate(String::New(name), Type::NoneType());
        properties.push_back(StorePropertyExpr::New(property, Build(arg->value)));
        break;
      }
      default:
        Unsupported(arg_node, "spread in UI element arguments");
    }
  }

  // the defaults the rules in force give, for what the element didn't set: the innermost, latest rule wins
  std::unordered_set<std::string> given{};
  for (const auto store : properties)
    given.insert(store->GetProperty()->GetPropertyName()->GetValue());
  for (auto scope = set_rule_tracker_.rbegin(); scope != set_rule_tracker_.rend(); ++scope) {
    for (auto entry = scope->rbegin(); entry != scope->rend(); ++entry) {
      if (entry->kind != *kind || !given.insert(entry->property).second)
        continue;
      const auto property = Property::FindOrCreate(String::New(entry->property), Type::NoneType());
      const auto store = StorePropertyExpr::New(property, entry->value);
      store->SetFromSet();
      properties.push_back(store);
    }
  }

  const auto node = NodeExpr::New(*kind, std::move(properties))->AsNode();
  node->SetDirectives(BuildDirectives(ctx->directives));
  if (ctx->has_id)
    node->SetId(ctx->id.text);
  if (ctx->has_children)
    BuildUiChildren(node, ctx);
  return static_cast<Expr*>(node);
}

auto ExprBuilder::BuildUiChildren(NodeExpr* node, const cst::UiElement* ctx) -> void {
  LocalsScope children_scope(this);
  SetScope children_rules(&set_rule_tracker_);
  for (const auto* child : ctx->children) {
    if (const auto* element = child->As<cst::UiElement>()) {
      node->Append(BuildUi(element));
    } else if (const auto* binding = child->As<cst::Binding>()) {
      for (const auto store : BuildBindings(binding))
        node->Append(store);
    } else if (child->Is<cst::StringLit>() || child->Is<cst::StringTemplate>()) {
      node->Append(BuildImplicitText(child));
    } else if (const auto* rule = child->As<cst::SetRule>()) {
      set_rule_tracker_.RejectViewRules(rule, "the children of an element");
      set_rule_tracker_.AddSetRule(rule);
    } else if (child->Is<cst::Call>() || child->Is<cst::IfExpr>() || child->Is<cst::MatchExpr>() ||
               child->Is<cst::ForExpr>() || child->Is<cst::WhenExpr>()) {
      // Content that is worked out when the view runs: a call to a helper that returns a node, and the
      // control flow that picks or repeats nodes. What it evaluates to is what the node holds there.
      node->Append(Build(child));
    } else if (const auto* macro_call = child->As<cst::MacroCall>()) {
      if (macro_call->expanded == nullptr)
        Error(macro_call, "macro `" + macro_call->name.text + "!` failed to expand");

      ExpansionScope exp_scope(this, macro_call->span, macro_call->name.text);
      if (const auto* expanded_bind = macro_call->expanded->As<cst::Binding>()) {
        for (const auto store : BuildBindings(expanded_bind))
          node->Append(store);
      } else {
        node->Append(Build(macro_call->expanded));
      }
    } else {
      Unsupported(child, "a spacer");
    }
  }
}

auto ExprBuilder::BuildImplicitText(const cst::Node* value) -> Expr* {
  const auto kind = NodeExpr::ParseKind("text");
  if (!kind)
    Error(value, "there is no `#text` element to make this string into");

  const auto property = Property::FindOrCreate(String::New("value"), Type::NoneType());
  NodeExpr::PropertyList properties{};
  properties.push_back(StorePropertyExpr::New(property, Build(value)));
  return static_cast<Expr*>(NodeExpr::New(*kind, std::move(properties))->AsNode());
}
}  // namespace kura::expr
