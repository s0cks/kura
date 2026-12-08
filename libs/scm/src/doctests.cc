#include "djot.h"
#include "scheme.h"

namespace scm {
static inline auto CollectHeadingText(const djot::Heading* h) -> std::string {
  std::string out;
  std::function<void(djot::Node*)> walk = [&](djot::Node* n) {
    if (!n)
      return;
    if (const auto* t = n->As<djot::Text>()) {
      out.append(t->text);
    } else if (const auto* cs = n->As<djot::CodeSpan>()) {
      out.append(cs->code);
    } else if (n->Is<djot::SoftBreak>() || n->Is<djot::HardBreak>()) {
      out.push_back(' ');
    } else {
      n->ForEachChild(walk);
    }
  };
  h->ForEachChild(walk);
  return out;
}

auto CollectDjemeDocTests(const djot::DocumentPtr& doc) -> std::vector<DocTest> {
  std::vector<DocTest> tests;
  if (!doc)
    return tests;

  std::string current_section = "<module>";

  std::function<void(djot::Node*)> visit = [&](djot::Node* node) {
    if (!node)
      return;

    if (const auto* h = node->As<djot::Heading>()) {
      std::string title = CollectHeadingText(h);
      if (!title.empty())
        current_section = std::move(title);

      return;
    }

    if (const auto* cb = node->As<djot::CodeBlock>()) {
      if ((cb->language == "djeme" || cb->language == "scheme") && !cb->IsShouldSkip())
        tests.push_back(DocTest{
            .name = current_section,
            .line = cb->source_line,
            .should_fail = cb->IsShouldFail(),
            .is_no_run = cb->IsNoRun(),
            .code = cb->code,
        });

      return;
    }

    node->ForEachChild(visit);
  };

  doc->ForEachChild(visit);
  return tests;
}

auto ExtractDjotDoc(std::string_view src) -> ExtractedDjot {
  ExtractedDjot out;
  bool in_doc_block = false;
  uint32_t src_line = 0;

  size_t pos = 0;
  while (pos <= src.size()) {
    ++src_line;
    const size_t nl = src.find('\n', pos);
    std::string_view line = (nl == std::string_view::npos) ? src.substr(pos) : src.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r')
      line.remove_suffix(1);

    size_t ws = 0;
    while (ws < line.size() && (line[ws] == ' ' || line[ws] == '\t'))
      ++ws;
    std::string_view trimmed = line.substr(ws);

    if (trimmed.starts_with(";;")) {
      trimmed.remove_prefix(2);
      if (!trimmed.empty() && trimmed.front() == ' ')
        trimmed.remove_prefix(1);

      out.text.append(trimmed);
      out.text.push_back('\n');
      out.line_map.push_back(src_line);
      in_doc_block = true;
    } else if (in_doc_block) {
      // Separate consecutive `;;` comment blocks with a blank line in Djot
      out.text.push_back('\n');
      out.line_map.push_back(src_line);
      in_doc_block = false;
    }

    if (nl == std::string_view::npos)
      break;
    pos = nl + 1;
  }

  return out;
}
}  // namespace scm
