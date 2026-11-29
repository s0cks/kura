#include "lsp/code_action.h"

#include "common.h"
#include "frontend/syntax/ast.h"
#include "frontend/syntax/diagnostic.h"
#include "log.h"

namespace kura::lsp {
void CodeAction::operator>>(json_t* doc) const {
  KASSERT(doc);
  json_object_set_new(doc, "title", json_string(title.c_str()));
  json_object_set_new(doc, "kind", json_string(kind.c_str()));
  if (isPreferred)
    json_object_set_new(doc, "isPreferred", json_true());

  json_t* edits_node = json_array();
  KASSERT(edits_node);
  for (const auto& edit : edits) {
    json_t* edit_node = json_object();
    KASSERT(edit_node);
    edit >> edit_node;
    json_array_append_new(edits_node, edit_node);
  }

  // WorkspaceEdit: { changes: { [uri]: TextEdit[] } }
  json_t* changes_node = json_object();
  KASSERT(changes_node);
  json_object_set_new(changes_node, uri.c_str(), edits_node);

  json_t* edit_node = json_object();
  KASSERT(edit_node);
  json_object_set_new(edit_node, "changes", changes_node);
  json_object_set_new(doc, "edit", edit_node);
}

namespace {
auto Overlaps(const Span& span, const Span& selection) -> bool {
  return span.Touches(selection.begin) || span.Touches(selection.end) || selection.Touches(span.begin);
}

static inline void AddElse(const Document& doc, const syntax::Diagnostic& diag, const Span& selection,
                           std::vector<CodeAction>& actions) {
  const auto* root = doc.GetRoot();
  if (!root)
    return;

  const syntax::IfExpr* expr = nullptr;
  root->ForEachChild([&](const syntax::Node* item) {
    const auto* if_expr = item->As<syntax::IfExpr>();
    log::info(std::format("node: {}", item->GetKindName()));
    log::info(std::format("diag span: {}, {}", diag.span.begin, diag.span.end));
    if (if_expr) {
      log::info(std::format("expr span: {}, {}", if_expr->span.begin, if_expr->span.end));
      if (if_expr->span.Touches(diag.span.begin - 1))
        expr = item->As<syntax::IfExpr>();
    }
  });

  if (!expr) {
    log::info("no expr found");
    return;
  }

  if (expr->else_branch) {
    log::info("else branch exists");
    return;
  }

  if (!Overlaps(Span(expr->span.begin, diag.span.end), selection)) {
    log::info("no overlaps");
    return;
  }

  actions.push_back(CodeAction{
      .title = "Add an else block",
      .isPreferred = true,
      .uri = doc.GetUri(),
      .edits = {TextEdit{
          .range = doc.ToRange(diag.span),
          .newText = "else { None }",
      }},
  });
}

// `fn name => ...` -> `fn name() => ...`
void AddEmptyParameterList(const Document& doc, const syntax::Diagnostic& diag, const Span& selection,
                           std::vector<CodeAction>& actions) {
  const auto* root = doc.GetRoot();
  if (!root)
    return;

  // the declaration the parser was in the middle of when it reported this
  const syntax::FnDecl* fn = nullptr;
  root->ForEachChild([&](const syntax::Node* item) {
    const auto* decl = item->As<syntax::FnDecl>();
    if (decl && decl->span.Touches(diag.span.begin))
      fn = decl;
  });

  if (!fn || !fn->params.empty())
    return;

  // from `fn` (or its directives) to the token that should have been `(`
  if (!Overlaps(Span(fn->span.begin, diag.span.end), selection))
    return;

  // `fn name` gets the parentheses right after the name; with no name at all
  // they go where the parser expected the `(`.
  const auto at = fn->name.missing ? diag.span.begin : fn->name.span.end;
  actions.push_back(CodeAction{
      .title = "Add an empty parameter list",
      .isPreferred = true,
      .uri = doc.GetUri(),
      .edits = {TextEdit{
          .range = doc.ToRange(Span(at, at)),
          .newText = "()",
      }},
  });
}

void AddSuggestions(const Document& doc, const syntax::Diagnostic& diag, const Span& selection,
                    std::vector<CodeAction>& actions) {
  if (diag.suggestions.empty() || !Overlaps(diag.span, selection))
    return;

  std::vector<TextEdit> fix_edits{};
  std::string fix_title{};

  for (const auto& edit : diag.suggestions) {
    if (edit.kind == syntax::TextEdit::Kind::kSuppress) {
      actions.push_back(CodeAction{
          .title = edit.title.empty()
                     ? std::format("Suppress {} with `kura-ignore-next-line`", syntax::ToString(diag.code))
                     : edit.title,
          .kind = "quickfix",
          .isPreferred = false,
          .uri = doc.GetUri(),
          .edits = {TextEdit{
              .range = doc.ToRange(edit.span),
              .newText = edit.replacement,
          }},
      });
      continue;
    }

    if (fix_title.empty() && !edit.title.empty())
      fix_title = edit.title;

    fix_edits.push_back(TextEdit{
        .range = doc.ToRange(edit.span),
        .newText = edit.replacement,
    });
  }

  if (!fix_edits.empty()) {
    if (fix_title.empty()) {
      if (diag.code == syntax::DiagnosticCodes::kButtonMissingOnClick)
        fix_title = "Add an `on-click` property";
      else if (!diag.help.empty() && diag.help.size() <= 72)
        fix_title = diag.help;
      else
        fix_title = std::format("Fix: {}", diag.message);
    }

    actions.push_back(CodeAction{
        .title = std::move(fix_title),
        .kind = "quickfix",
        .isPreferred = true,
        .uri = doc.GetUri(),
        .edits = std::move(fix_edits),
    });
  }
}
}  // namespace

auto GetCodeActions(const Document& doc, const Range& range) -> std::vector<CodeAction> {
  std::vector<CodeAction> actions{};
  if (!doc.IsTreeCurrent())
    return actions;

  const auto selection = Span(doc.ToOffset(range.start), doc.ToOffset(range.end));
  for (const auto& diag : doc.GetTree()->GetDiagnostics()) {
    if (diag.code == syntax::DiagnosticCodes::kFnWithoutParens)
      AddEmptyParameterList(doc, diag, selection, actions);
    else if (diag.code == syntax::DiagnosticCodes::kIfWithoutElse)
      AddElse(doc, diag, selection, actions);

    AddSuggestions(doc, diag, selection, actions);
  }

  return actions;
}
}  // namespace kura::lsp
