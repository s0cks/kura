#include "compiler/frontend/doc/doctest_builder.h"

#include "djot.h"

namespace kura {
namespace {

auto Trim(std::string_view s) -> std::string_view {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
    s.remove_prefix(1);

  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
    s.remove_suffix(1);

  return s;
}

void EmitLine(SynthesizedDocTests& out, std::string_view line, uint32_t orig_line) {
  out.source.append(line);
  out.source.push_back('\n');
  out.lines.push_back(orig_line);
}

void EmitCodeBlockAsTest(SynthesizedDocTests& out, std::string_view symbol_name, size_t index,
                         const djot::CodeBlock* cb) {
  const uint32_t fence_line = cb->source_line > 0 ? cb->source_line : 1;

  if (cb->IsCompileFail()) {
    out.fail_cases++;
    return;
  }

  out.total_cases++;

  if (cb->IsShouldSkip())
    EmitLine(out, "@skip", fence_line);

  if (cb->IsShouldPanic())
    EmitLine(out, "@should-panic", fence_line);

  if (cb->IsShouldFail())
    EmitLine(out, "@should-fail", fence_line);

  EmitLine(out, "test \"doctest::" + std::string(symbol_name) + "::" + std::to_string(index) + "\" {", fence_line);

  uint32_t cur_line = fence_line + 1;
  size_t pos = 0;
  const std::string_view code = cb->code;

  while (pos < code.size()) {
    const size_t nl = code.find('\n', pos);
    std::string_view line = (nl == std::string_view::npos) ? code.substr(pos) : code.substr(pos, nl - pos);
    pos = (nl == std::string_view::npos) ? code.size() : nl + 1;

    if (!line.empty() && line.back() == '\r')
      line.remove_suffix(1);

    // Unhide `# ` setup lines so they compile while staying stripped in rendered docs
    if (line.starts_with("# ")) {
      line.remove_prefix(2);
    } else if (line == "#") {
      line = "";
    }

    EmitLine(out, line, cur_line);
    cur_line++;
  }

  EmitLine(out, "}", cur_line > fence_line + 1 ? cur_line - 1 : fence_line);
  EmitLine(out, "", fence_line);
}

void ExtractDocCommentTests(const syntax::SourceFile& source, const syntax::DocComment& doc,
                            std::string_view symbol_name, SynthesizedDocTests& out) {
  if (doc.IsEmpty())
    return;

  std::vector<uint32_t> doc_line_map;
  const std::string djot_src = doc.GetTextWithLineMap(source, doc_line_map);
  const auto* djot_doc = djot::ParseToTree(djot_src, doc_line_map);
  if (!djot_doc)
    return;

  size_t idx = 0;
  std::function<void(const djot::Node*)> walk = [&](const djot::Node* node) {
    if (!node)
      return;

    if (const auto* cb = node->As<djot::CodeBlock>()) {
      if (cb->IsKura())
        EmitCodeBlockAsTest(out, symbol_name, idx++, cb);

      return;
    }

    node->ForEachChild(walk);
  };

  for (const auto* blk : djot_doc->blocks)
    walk(blk);
}
}  // namespace

auto BuildSynthesizedDocTests(const syntax::SyntaxTree& tree, std::string_view filter) -> SynthesizedDocTests {
  const auto& source = tree.GetSource();
  const auto* root = tree.GetRoot();

  SynthesizedDocTests out;
  out.lines.push_back(0);
  if (!root)
    return out;

  for (const auto* item : root->items) {
    if (!item || item->Is<syntax::Error>() || item->Is<syntax::TestDecl>() || item->Is<syntax::BenchmarkDecl>())
      continue;

    const uint32_t start_line = source.GetPosition(item->span.begin).line;
    std::string_view text = source.GetText(item->span);
    uint32_t line_no = start_line;
    size_t pos = 0;
    while (pos < text.size()) {
      const size_t nl = text.find('\n', pos);
      std::string_view line = (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
      pos = (nl == std::string_view::npos) ? text.size() : nl + 1;
      EmitLine(out, line, line_no++);
    }

    EmitLine(out, "", line_no);
  }

  auto matches = [&](std::string_view name) {
    return filter.empty() || name.find(filter) != std::string_view::npos;
  };

  if (matches("<module>"))
    ExtractDocCommentTests(source, root->doc, "<module>", out);

  for (const auto* item : root->items) {
    if (!item || item->Is<syntax::Error>())
      continue;
    if (const auto* fn = item->As<syntax::FnDecl>(); fn && matches(fn->name.text)) {
      ExtractDocCommentTests(source, fn->doc, fn->name.text, out);
    } else if (const auto* ty = item->As<syntax::TypeDecl>(); ty && matches(ty->name.text)) {
      ExtractDocCommentTests(source, ty->doc, ty->name.text, out);
    } else if (const auto* ext = item->As<syntax::ExternDecl>(); ext && matches(ext->c_name.text)) {
      ExtractDocCommentTests(source, ext->doc, ext->c_name.text, out);
    } else if (const auto* bind = item->As<syntax::Binding>();
               bind && !bind->name.missing && matches(bind->name.text)) {
      ExtractDocCommentTests(source, bind->doc, bind->name.text, out);
    }
  }

  return out;
}

}  // namespace kura
