#include <algorithm>
#include <cctype>
#include <string_view>

#include "djot.h"
#include "emitter.h"
#include "runtime/common.h"

namespace djot {
namespace {
auto ToUpper(std::string_view s) -> std::string {
  std::string out(s);
  for (char& c : out)
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return out;
}

auto StripHiddenDoctestLines(std::string_view code) -> std::string {
  std::string out;
  out.reserve(code.size());

  size_t pos = 0;
  while (pos < code.size()) {
    const size_t nl = code.find('\n', pos);
    const std::string_view line = (nl == std::string_view::npos) ? code.substr(pos) : code.substr(pos, nl - pos);
    pos = (nl == std::string_view::npos) ? code.size() : nl + 1;

    if (line == "#" || line.starts_with("# "))
      continue;

    out.append(line);
    if (nl != std::string_view::npos)
      out.push_back('\n');
  }

  return out;
}

class MarkdownEmitter {
 public:
  explicit MarkdownEmitter(MarkdownOptions options) :
    indent_(std::string(options.base_indent_level * 2, ' ')),
    options_(std::move(options)) {}

  auto Emit(const Block& block) -> std::string {
    EmitBlocks({const_cast<Block*>(&block)});
    return CleanOut();
  }

  auto Emit(const DocumentPtr& doc) -> std::string {
    if (!doc)
      return {};

    EmitBlocks(doc->blocks);

    if (!doc->footnotes.empty()) {
      EnsureBlankLine();
      for (const auto* fn_node : doc->footnotes) {
        if (const auto* fn = fn_node->As<FootnoteDef>())
          EmitFootnoteDef(fn);
      }
    }

    if (!doc->link_defs.empty()) {
      EnsureBlankLine();
      for (const auto& [label, url] : doc->link_defs) {
        WriteLinePrefix();
        out_ += "[" + label + "]: " + url + "\n";
      }
    }

    return CleanOut();
  }

 private:
  MarkdownOptions options_;
  std::string indent_{};
  std::string out_{};
  std::vector<std::string> line_prefixes_{};  // e.g. "> " for blockquotes/callouts, "  " for nested lists
  bool at_line_start_ = true;

  inline auto CleanOut() -> std::string {
    while (out_.size() >= 2 && out_.back() == '\n' && out_[out_.size() - 2] == '\n')
      out_.pop_back();

    return out_;
  }

  void WriteLinePrefix() {
    if (!at_line_start_)
      return;

    out_.append(indent_);
    for (const auto& p : line_prefixes_)
      out_.append(p);

    at_line_start_ = false;
  }

  void WriteRaw(std::string_view s) {
    for (size_t i = 0; i < s.size(); ++i) {
      if (at_line_start_ && s[i] != '\n')
        WriteLinePrefix();

      out_.push_back(s[i]);
      if (s[i] == '\n')
        at_line_start_ = true;
    }
  }

  void EnsureBlankLine() {
    if (out_.empty())
      return;

    if (!at_line_start_) {
      out_.push_back('\n');
      at_line_start_ = true;
    }

    if (out_.size() >= 2 && out_[out_.size() - 2] != '\n') {
      WriteLinePrefix();
      out_.push_back('\n');
      at_line_start_ = true;
    }
  }

  void EmitBlocks(const std::vector<Block*>& blocks) {
    for (size_t i = 0; i < blocks.size(); ++i) {
      if (i > 0)
        EnsureBlankLine();

      EmitBlock(blocks[i]);
    }
  }

  void EmitBlockList(const std::vector<Block*>& blocks) {
    for (size_t i = 0; i < blocks.size(); ++i) {
      if (i > 0)
        EnsureBlankLine();

      EmitBlock(blocks[i]);
    }
  }

  void EmitBlock(const Node* node) {
    if (!node)
      return;

    switch (node->GetKind()) {
      case Node::kParagraph: {
        const auto* p = node->As<Paragraph>();
        EmitInlines(p->inlines);
        WriteRaw("\n");
        break;
      }

      case Node::kHeading: {
        const auto* h = node->As<Heading>();
        WriteLinePrefix();
        out_.append(std::clamp<size_t>(h->level, 1, 6), '#');
        out_.push_back(' ');
        EmitInlines(h->inlines);
        if (!h->attr.id.empty())
          out_ += " {#" + h->attr.id + "}";

        WriteRaw("\n");
        break;
      }

      case Node::kCodeBlock: {
        const auto* cb = node->As<CodeBlock>();
        std::string code = cb->code;
        if (options_.strip_doctest_boilerplate && cb->IsKura())
          code = StripHiddenDoctestLines(code);

        size_t max_ticks = 3;
        size_t cur_ticks = 0;
        for (char c : code) {
          if (c == '`') {
            cur_ticks++;
            max_ticks = std::max(max_ticks, cur_ticks + 1);
          } else {
            cur_ticks = 0;
          }
        }

        const std::string fence(max_ticks, '`');
        WriteRaw(fence);
        WriteRaw(cb->language);
        WriteRaw("\n");
        WriteRaw(code);
        if (!code.empty() && code.back() != '\n')
          WriteRaw("\n");

        WriteRaw(fence);
        WriteRaw("\n");
        break;
      }

      case Node::kRawBlock: {
        const auto* rb = node->As<RawBlock>();
        if (rb->format == "markdown" || rb->format == "md" || rb->format == "html") {
          WriteRaw(rb->content);
          if (!rb->content.empty() && rb->content.back() != '\n')
            WriteRaw("\n");
        }

        break;
      }

      case Node::kThematicBreak: {
        WriteRaw("---\n");
        break;
      }

      case Node::kBlockQuote: {
        const auto* bq = node->As<BlockQuote>();
        line_prefixes_.push_back("> ");
        EmitBlockList(bq->children);
        line_prefixes_.pop_back();
        break;
      }

      case Node::kDiv: {
        const auto* div = node->As<Div>();
        const std::string_view callout = div->attr.classes.empty() ? std::string_view{} : div->attr.classes.front();
        if (!callout.empty()) {
          if (options_.mdx_callouts) {
            WriteRaw("<Callout type=\"");
            WriteRaw(callout);
            WriteRaw("\">\n\n");
            EmitBlocks(div->children);
            EnsureBlankLine();
            WriteRaw("</Callout>\n");
          } else {
            line_prefixes_.push_back("> ");
            WriteRaw("[!");
            WriteRaw(ToUpper(callout));
            WriteRaw("]\n");
            EmitBlocks(div->children);
            line_prefixes_.pop_back();
          }
        } else {
          EmitBlocks(div->children);
        }

        break;
      }

      case Node::kBulletList: {
        const auto* list = node->As<BulletList>();
        EmitListItems(list->items, list->tight, /*ordered=*/false, /*task=*/false, 1, list->marker, '.');
        break;
      }

      case Node::kOrderedList: {
        const auto* list = node->As<OrderedList>();
        EmitListItems(list->items, list->tight, /*ordered=*/true, /*task=*/false, list->start, '-', list->style);
        break;
      }

      case Node::kTaskList: {
        const auto* list = node->As<TaskList>();
        EmitListItems(list->items, list->tight, /*ordered=*/false, /*task=*/true, 1, '-', '.');
        break;
      }

      case Node::kDefinitionList: {
        const auto* dl = node->As<DefinitionList>();
        for (size_t i = 0; i < dl->items.size(); ++i) {
          if (i > 0)
            EnsureBlankLine();

          const auto* item = dl->items[i];
          EmitInlines(item->term);
          WriteRaw("\n");
          for (const auto* def_block : item->definitions) {
            WriteRaw(": ");
            line_prefixes_.push_back("  ");
            EmitBlock(def_block);
            line_prefixes_.pop_back();
          }
        }

        break;
      }

      case Node::kTable: {
        EmitTable(node->As<Table>());
        break;
      }

      default:
        break;
    }
  }

  void EmitListItems(const std::vector<ListItem*>& items, bool tight, bool ordered, bool task, uint32_t start,
                     char bullet_marker, char ord_style) {
    for (size_t i = 0; i < items.size(); ++i) {
      if (i > 0 && !tight)
        EnsureBlankLine();

      const auto* item = items[i];
      std::string marker;
      if (ordered) {
        marker = std::to_string(start + i) + std::string(1, ord_style) + " ";
      } else if (task) {
        marker = item->checked ? "- [x] " : "- [ ] ";
      } else {
        marker = std::string(1, bullet_marker) + " ";
      }

      WriteRaw(marker);
      line_prefixes_.push_back(std::string(marker.size(), ' '));
      for (size_t c = 0; c < item->children.size(); ++c) {
        if (c > 0) {
          if (!tight)
            EnsureBlankLine();
        }

        EmitBlock(item->children[c]);
      }

      line_prefixes_.pop_back();
    }
  }

  void EmitTable(const Table* table) {
    if (!table || table->rows.empty())
      return;

    for (size_t r = 0; r < table->rows.size(); ++r) {
      const auto* row = table->rows[r];
      WriteRaw("|");
      for (const auto* cell : row->cells) {
        WriteRaw(" ");
        EmitInlines(cell->inlines);
        WriteRaw(" |");
      }

      WriteRaw("\n");

      if (r == 0) {
        WriteRaw("|");
        for (const auto* cell : row->cells) {
          switch (cell->align) {
            case TableCell::Align::kLeft:
              WriteRaw(" :--- |");
              break;

            case TableCell::Align::kCenter:
              WriteRaw(" :---: |");
              break;

            case TableCell::Align::kRight:
              WriteRaw(" ---: |");
              break;

            case TableCell::Align::kDefault:
              WriteRaw(" --- |");
              break;
          }
        }

        WriteRaw("\n");
      }
    }
  }

  void EmitFootnoteDef(const FootnoteDef* fn) {
    WriteRaw("[^" + fn->label + "]: ");
    line_prefixes_.push_back("    ");
    EmitBlockList(fn->children);
    line_prefixes_.pop_back();
  }

  template <typename T>
  void EmitInlines(const std::vector<T*>& inlines) {
    for (const auto* node : inlines)
      EmitInline(node);
  }

  void EmitEscapedText(std::string_view text) {
    for (char c : text) {
      if (c == '\\' || c == '*' || c == '\'' || c == '`' || c == '[' || c == ']' || c == '<' || c == '>')
        out_.push_back('\\');

      if (c == '\n') {
        WriteRaw("\n");
      } else {
        if (at_line_start_)
          WriteLinePrefix();

        out_.push_back(c);
      }
    }
  }

  void EmitInline(const Node* node) {
    if (!node)
      return;

    switch (node->GetKind()) {
      case Node::kText:
        EmitEscapedText(node->As<Text>()->text);
        break;

      case Node::kSoftBreak:
        WriteRaw("\n");
        break;

      case Node::kHardBreak:
        WriteRaw("  \n");
        break;

      case Node::kCodeSpan: {
        const auto& code = node->As<CodeSpan>()->code;
        size_t max_ticks = 1;
        size_t cur = 0;
        for (char c : code) {
          if (c == '`') {
            cur++;
            max_ticks = std::max(max_ticks, cur + 1);
          } else {
            cur = 0;
          }
        }

        const std::string fence(max_ticks, '`');
        WriteRaw(fence);
        if (!code.empty() && (code.front() == '`' || code.back() == '`')) {
          WriteRaw(" " + code + " ");
        } else {
          WriteRaw(code);
        }

        WriteRaw(fence);
        break;
      }

      case Node::kMathSpan: {
        const auto* m = node->As<MathSpan>();
        WriteRaw(m->display ? "$$" : "$");
        WriteRaw(m->latex);
        WriteRaw(m->display ? "$$" : "$");
        break;
      }

      case Node::kSymbol:
        WriteRaw(":" + node->As<Symbol>()->name + ":");
        break;

      case Node::kFootnoteRef:
        WriteRaw("[^" + node->As<FootnoteRef>()->label + "]");
        break;

      case Node::kRawInline: {
        const auto* ri = node->As<RawInline>();
        if (ri->format == "markdown" || ri->format == "md" || ri->format == "html")
          WriteRaw(ri->content);
        break;
      }

      case Node::kEmph:
        WriteRaw("");
        EmitInlines(node->As<Emph>()->children);
        WriteRaw("");
        break;

      case Node::kStrong:
        WriteRaw("");
        EmitInlines(node->As<Strong>()->children);
        WriteRaw("");
        break;

      case Node::kHighlight:
        WriteRaw("");
        EmitInlines(node->As<Highlight>()->children);
        WriteRaw("");
        break;

      case Node::kInsert:
        WriteRaw("");
        EmitInlines(node->As<Insert>()->children);
        WriteRaw("");
        break;

      case Node::kDelete:
        WriteRaw("");
        EmitInlines(node->As<Delete>()->children);
        WriteRaw("");
        break;

      case Node::kSubscript:
        WriteRaw("");
        EmitInlines(node->As<Subscript>()->children);
        WriteRaw("");
        break;

      case Node::kSuperscript:
        WriteRaw("");
        EmitInlines(node->As<Superscript>()->children);
        WriteRaw("");
        break;

      case Node::kSpan:
        EmitInlines(node->As<Span>()->children);
        break;

      case Node::kLink: {
        const auto* link = node->As<Link>();
        WriteRaw("[");
        EmitInlines(link->children);
        WriteRaw("]");
        if (!link->destination.empty()) {
          WriteRaw("(" + link->destination + ")");
        } else if (!link->reference_label.empty()) {
          WriteRaw("[" + link->reference_label + "]");
        } else {
          WriteRaw("[]");
        }

        break;
      }

      case Node::kImage: {
        const auto* img = node->As<Image>();
        WriteRaw("![");
        EmitInlines(img->children);
        WriteRaw("]");
        if (!img->src.empty()) {
          WriteRaw("(" + img->src + ")");
        } else {
          WriteRaw("[" + img->reference_label + "]");
        }

        break;
      }

      default:
        break;
    }
  }
};

}  // namespace

DEFINE_TO(Markdown);
}  // namespace djot
