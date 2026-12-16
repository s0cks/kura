#include "lsp/inlay_hints.h"

#include "lsp/describe.h"

namespace kura::lsp {
namespace {
auto IsLiteral(const cst::Node* node) -> bool {
  if (!node)
    return false;
  switch (node->GetKind()) {
    case cst::Node::kNumberLit:
    case cst::Node::kUnitLit:
    case cst::Node::kStringLit:
    case cst::Node::kBoolLit:
    case cst::Node::kNoneLit:
      return true;
    default:
      return false;
  }
}

void CollectCalls(Document& doc, const Bindings& bindings, const cst::Node* node, const Range& range,
                  std::vector<InlayHint>& hints) {
  if (!node)
    return;

  if (const auto* call = node->As<cst::Call>()) {
    const auto* callee = call->callee ? call->callee->As<cst::VarRef>() : nullptr;
    const auto* occurrence = callee ? bindings.FindOccurrenceAt(callee->name.span.begin) : nullptr;
    const auto* fn = occurrence && bindings.GetDecl(occurrence->decl).node
                         ? bindings.GetDecl(occurrence->decl).node->As<cst::FnDecl>()
                         : nullptr;
    if (fn) {
      for (size_t i = 0; i < call->args.size() && i < fn->params.size(); i++) {
        const auto* param = fn->params[i]->As<cst::Param>();
        // Only a literal says nothing about what it is for; a name usually does.
        if (!param || !IsLiteral(call->args[i]))
          continue;
        const auto position = doc.ToPosition(call->args[i]->span.begin);
        if (position.line < range.start.line || position.line > range.end.line)
          continue;
        hints.push_back(InlayHint{.position = position,
                                  .label = param->name.text + ":",
                                  .kind = InlayHint::kParameter,
                                  .padding_right = true});
      }
    }
  }

  node->ForEachChild([&](const cst::Node* child) { CollectCalls(doc, bindings, child, range, hints); });
}
}  // namespace

auto GetInlayHints(Document& doc, const Range& range) -> std::vector<InlayHint> {
  std::vector<InlayHint> hints{};
  const auto* bindings = doc.GetBindings();
  if (!bindings)
    return hints;

  for (const auto& decl : bindings->GetDecls()) {
    const bool inferable = decl.kind == DeclKind::kLet || decl.kind == DeclKind::kPatternBinding ||
                           decl.kind == DeclKind::kForElement;
    if (!inferable)
      continue;

    const auto* type = bindings->GetDeclType(decl.id);
    if (!type)
      continue;

    // A `let` written with its type already says it.
    if (const auto* b = decl.node ? decl.node->As<cst::Binding>() : nullptr; b && b->annotation)
      continue;

    const auto position = doc.ToPosition(decl.name_span.end);
    if (position.line < range.start.line || position.line > range.end.line)
      continue;
    hints.push_back(InlayHint{.position = position, .label = ": " + TypeToString(type), .kind = InlayHint::kType});
  }

  CollectCalls(doc, *bindings, doc.GetRoot(), range, hints);
  return hints;
}
}  // namespace kura::lsp
