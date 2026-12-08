#include <algorithm>
#include <cctype>
#include <string_view>
#include <unordered_map>

#include "djot.h"
#include "emitter.h"

namespace djot {
void AppendEscapedTypstText(std::string& out, std::string_view text) {
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    switch (c) {
      case '\\':
      case '#':
      case '$':
      case '@':
      case '*':
      case '_':
      case '`':
      case '<':
      case '>':
      case '[':
      case ']':
        out.push_back('\\');
        out.push_back(c);
        break;
      case '/':
        // Escape `//` and `/*` so Typst doesn't treat them as comments
        if (i + 1 < text.size() && (text[i + 1] == '/' || text[i + 1] == '*')) {
          out.push_back('\\');
        }
        out.push_back(c);
        break;
      default:
        out.push_back(c);
        break;
    }
  }
}

void AppendEscapedTypstString(std::string& out, std::string_view text) {
  for (char c : text) {
    switch (c) {
      case '\\':
        out.append("\\\\");
        break;
      case '"':
        out.append("\\\"");
        break;
      case '\n':
        out.append("\\n");
        break;
      case '\t':
        out.append("\\t");
        break;
      default:
        out.push_back(c);
        break;
    }
  }
}

static inline auto StripHiddenDoctestLines(std::string_view code) -> std::string {
  std::string out;
  out.reserve(code.size());

  size_t pos = 0;
  while (pos < code.size()) {
    const size_t nl = code.find('\n', pos);
    const std::string_view line = (nl == std::string_view::npos) ? code.substr(pos) : code.substr(pos, nl - pos);
    pos = (nl == std::string_view::npos) ? code.size() : nl + 1;

    if (line == "#" || line.starts_with("# ")) {
      continue;
    }
    out.append(line);
    if (nl != std::string_view::npos) {
      out.push_back('\n');
    }
  }
  return out;
}

auto CapitalizeWord(std::string_view s) -> std::string {
  std::string out(s);
  if (!out.empty()) {
    out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
  }
  return out;
}

class TypstEmitter {
 public:
  explicit TypstEmitter(const TypstOptions& options) :
    options_(options) {}

  auto Emit(const Block& block) -> std::string {
    EmitBlocks({const_cast<Block*>(&block)});
    return CleanOut();
  }

  auto Emit(const DocumentPtr& doc) -> std::string {
    if (!doc)
      return {};

    for (const auto& [label, url] : doc->link_defs) {
      link_defs_.emplace(label, url);
    }

    for (const auto* fn_node : doc->footnotes) {
      if (const auto* fn = fn_node->As<FootnoteDef>()) {
        footnotes_.emplace(fn->label, fn);
      }
    }

    EmitBlocks(doc->blocks);
    return CleanOut();
  }

 private:
  const TypstOptions& options_;
  std::string out_{};
  std::vector<std::string> line_prefixes_{};
  bool at_line_start_ = true;
  std::unordered_map<std::string_view, std::string_view> link_defs_{};
  std::unordered_map<std::string_view, const FootnoteDef*> footnotes_{};

  auto CleanOut() -> std::string {
    while (out_.size() >= 2 && out_.back() == '\n' && out_[out_.size() - 2] == '\n')
      out_.pop_back();

    return out_;
  }

  void WriteLinePrefix() {
    if (!at_line_start_)
      return;
    for (const auto& p : line_prefixes_) {
      out_.append(p);
    }
    at_line_start_ = false;
  }

  void WriteRaw(std::string_view s) {
    for (char c : s) {
      if (at_line_start_ && c != '\n') {
        WriteLinePrefix();
      }
      out_.push_back(c);
      if (c == '\n') {
        at_line_start_ = true;
      }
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

  void EmitNodes(const std::vector<Node*>& nodes) {
    for (size_t i = 0; i < nodes.size(); ++i) {
      if (i > 0)
        EnsureBlankLine();
      EmitBlock(nodes[i]);
    }
  }

  void EmitBlocks(const std::vector<Block*>& blocks) {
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
        if (!p->attr.id.empty()) {
          WriteRaw(" <" + p->attr.id + ">");
        }
        WriteRaw("\n");
        break;
      }

      case Node::kHeading: {
        const auto* h = node->As<Heading>();
        const size_t lvl = std::clamp<size_t>(static_cast<size_t>(h->level) + options_.heading_offset, 1, 6);
        WriteLinePrefix();
        out_.append(lvl, '=');
        out_.push_back(' ');
        EmitInlines(h->inlines);
        if (!h->attr.id.empty()) {
          out_.append(" <" + h->attr.id + ">");
        }
        WriteRaw("\n");
        break;
      }

      case Node::kCodeBlock: {
        const auto* cb = node->As<CodeBlock>();
        std::string code = cb->code;
        if (options_.strip_doctest_boilerplate && cb->IsKura()) {
          code = StripHiddenDoctestLines(code);
        }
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
        if (!code.empty() && code.back() != '\n') {
          WriteRaw("\n");
        }
        WriteRaw(fence);
        WriteRaw("\n");
        break;
      }

      case Node::kRawBlock: {
        const auto* rb = node->As<RawBlock>();
        if (rb->format == "typst" || rb->format == "typ") {
          WriteRaw(rb->content);
          if (!rb->content.empty() && rb->content.back() != '\n') {
            WriteRaw("\n");
          }
        }
        break;
      }

      case Node::kThematicBreak: {
        WriteRaw("#line(length: 100%, stroke: 0.5pt + luma(200))\n");
        break;
      }

      case Node::kBlockQuote: {
        const auto* bq = node->As<BlockQuote>();
        WriteRaw("#quote(block: true)[\n");
        line_prefixes_.push_back("  ");
        EmitBlocks(bq->children);
        line_prefixes_.pop_back();
        if (!at_line_start_)
          WriteRaw("\n");
        WriteRaw("]\n");
        break;
      }

      case Node::kDiv: {
        const auto* div = node->As<Div>();
        const std::string_view callout = div->attr.classes.empty() ? std::string_view{} : div->attr.classes.front();
        if (!callout.empty()) {
          if (options_.use_callout_macro) {
            WriteRaw("#callout(\"");
            AppendEscapedTypstString(out_, callout);
            WriteRaw("\")[\n");
          } else {
            const auto colors = CalloutColors(callout);
            WriteRaw("#block(width: 100%, inset: 10pt, radius: 4pt, fill: rgb(\"" + std::string(colors.fill) +
                     "\"), stroke: (left: 3pt + rgb(\"" + std::string(colors.stroke) + "\")))[\n");
            line_prefixes_.push_back("  ");
            WriteRaw("*" + CapitalizeWord(callout) + "*\\ ");
            line_prefixes_.pop_back();
          }
          line_prefixes_.push_back("  ");
          EmitBlocks(div->children);
          line_prefixes_.pop_back();
          if (!at_line_start_)
            WriteRaw("\n");
          WriteRaw("]\n");
        } else {
          EmitBlocks(div->children);
        }
        break;
      }

      case Node::kBulletList: {
        const auto* list = node->As<BulletList>();
        EmitListItems(list->items, list->tight, /*ordered=*/false, /*task=*/false, 1);
        break;
      }

      case Node::kOrderedList: {
        const auto* list = node->As<OrderedList>();
        if (list->start != 1 || list->numbering != '1') {
          WriteRaw("#set enum(start: " + std::to_string(list->start));
          if (list->numbering != '1') {
            WriteRaw(", numbering: \"");
            out_.push_back(list->numbering);
            out_.push_back(list->style);
            WriteRaw("\"");
          }
          WriteRaw(")\n");
        }
        EmitListItems(list->items, list->tight, /*ordered=*/true, /*task=*/false, list->start);
        break;
      }

      case Node::kTaskList: {
        const auto* list = node->As<TaskList>();
        EmitListItems(list->items, list->tight, /*ordered=*/false, /*task=*/true, 1);
        break;
      }

      case Node::kDefinitionList: {
        const auto* dl = node->As<DefinitionList>();
        for (size_t i = 0; i < dl->items.size(); ++i) {
          if (i > 0)
            EnsureBlankLine();
          const auto* item = dl->items[i];
          WriteRaw("/ ");
          EmitInlines(item->term);
          WriteRaw(": ");
          line_prefixes_.push_back("  ");
          EmitBlocks(item->definitions);
          line_prefixes_.pop_back();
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

  struct CalloutStyle {
    std::string_view fill;
    std::string_view stroke;
  };

  static inline auto CalloutColors(std::string_view kind) -> CalloutStyle {
    if (kind == "warning" || kind == "caution") {
      return {"#fef9c3", "#eab308"};
    }
    if (kind == "danger" || kind == "safety" || kind == "important") {
      return {"#fee2e2", "#ef4444"};
    }
    if (kind == "tip") {
      return {"#dcfce7", "#22c55e"};
    }
    return {"#eff6ff", "#3b82f6"};  // default: note / info
  }

  void EmitListItems(const std::vector<ListItem*>& items, bool tight, bool ordered, bool task, uint32_t start) {
    for (size_t i = 0; i < items.size(); ++i) {
      if (i > 0 && !tight) {
        EnsureBlankLine();
      }
      const auto* item = items[i];
      std::string marker;
      if (ordered) {
        marker = (i == 0 && start != 1) ? (std::to_string(start) + ". ") : "+ ";
      } else if (task) {
        marker = item->checked ? "- [x] " : "- [ ] ";
      } else {
        marker = "- ";
      }
      WriteRaw(marker);
      line_prefixes_.push_back(std::string(marker.size(), ' '));
      for (size_t c = 0; c < item->children.size(); ++c) {
        if (c > 0 && !tight) {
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
    const size_t cols = table->rows.front()->cells.size();
    if (cols == 0)
      return;
    if (!table->caption.empty()) {
      WriteRaw("#figure(\n  caption: [");
      EmitInlines(table->caption);
      WriteRaw("],\n");
    }
    WriteRaw("#table(\n");
    WriteRaw("  columns: " + std::to_string(cols) + ",\n");
    // Column alignments from first row
    WriteRaw("  align: (");
    for (size_t c = 0; c < cols; ++c) {
      if (c > 0)
        WriteRaw(", ");
      switch (table->rows.front()->cells[c]->align) {
        case TableCell::Align::kLeft:
          WriteRaw("left");
          break;
        case TableCell::Align::kCenter:
          WriteRaw("center");
          break;
        case TableCell::Align::kRight:
          WriteRaw("right");
          break;
        case TableCell::Align::kDefault:
          WriteRaw("auto");
          break;
      }
    }
    WriteRaw("),\n");
    for (const auto* row : table->rows) {
      const bool hdr = row->is_header;
      if (hdr)
        WriteRaw("  table.header(\n");
      for (const auto* cell : row->cells) {
        WriteRaw(hdr ? "    [" : "  [");
        if (hdr || cell->is_header)
          WriteRaw("");
        EmitInlines(cell->inlines);
        if (hdr || cell->is_header)
          WriteRaw("");
        WriteRaw("],\n");
      }
      if (hdr)
        WriteRaw("  ),\n");
    }
    WriteRaw(")\n");
    if (!table->caption.empty()) {
      WriteRaw(")\n");
    }
  }

  template <typename T>
  void EmitInlines(const std::vector<T*>& inlines) {
    for (const auto* node : inlines) {
      EmitInline(node);
    }
  }

  void EmitInline(const Node* node) {
    if (!node)
      return;
    switch (node->GetKind()) {
      case Node::kText:
        AppendEscapedTypstText(out_, node->As<Text>()->text);
        break;
      case Node::kSoftBreak:
        WriteRaw("\n");
        break;
      case Node::kHardBreak:
        WriteRaw(" \\n");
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
        WriteRaw(m->display ? "$ " : "$");
        WriteRaw(m->latex);
        WriteRaw(m->display ? " $" : "$");
        break;
      }
      case Node::kSymbol:
        WriteRaw("#emoji." + node->As<Symbol>()->name);
        break;
      case Node::kFootnoteRef: {
        const auto* fn_ref = node->As<FootnoteRef>();
        if (auto it = footnotes_.find(fn_ref->label); it != footnotes_.end()) {
          WriteRaw("#footnote[\n");
          line_prefixes_.push_back("  ");
          EmitBlocks(it->second->children);
          line_prefixes_.pop_back();
          if (!at_line_start_)
            WriteRaw("\n");
          WriteRaw("]");
        } else {
          WriteRaw("#footnote[" + fn_ref->label + "]");
        }
        break;
      }
      case Node::kRawInline: {
        const auto* ri = node->As<RawInline>();
        if (ri->format == "typst" || ri->format == "typ") {
          WriteRaw(ri->content);
        }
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
        WriteRaw("#highlight[");
        EmitInlines(node->As<Highlight>()->children);
        WriteRaw("]");
        break;
      case Node::kInsert:
        WriteRaw("#underline[");
        EmitInlines(node->As<Insert>()->children);
        WriteRaw("]");
        break;
      case Node::kDelete:
        WriteRaw("#strike[");
        EmitInlines(node->As<Delete>()->children);
        WriteRaw("]");
        break;
      case Node::kSubscript:
        WriteRaw("#sub[");
        EmitInlines(node->As<Subscript>()->children);
        WriteRaw("]");
        break;
      case Node::kSuperscript:
        WriteRaw("#super[");
        EmitInlines(node->As<Superscript>()->children);
        WriteRaw("]");
        break;
      case Node::kSpan:
        EmitInlines(node->As<Span>()->children);
        break;
      case Node::kLink: {
        const auto* link = node->As<Link>();
        std::string_view dest = link->destination;
        if (dest.empty() && !link->reference_label.empty()) {
          if (auto it = link_defs_.find(link->reference_label); it != link_defs_.end()) {
            dest = it->second;
          }
        }
        if (link->is_intra_doc && !link->resolved_symbol.empty()) {
          // Link to internal Typst label <symbol-name>
          WriteRaw("#link(<" + link->resolved_symbol + ">)[");
          EmitInlines(link->children);
          WriteRaw("]");
        } else if (!dest.empty()) {
          if (dest.starts_with('#')) {
            WriteRaw("#link(<" + std::string(dest.substr(1)) + ">)[");
          } else {
            WriteRaw("#link(\"");
            AppendEscapedTypstString(out_, dest);
            WriteRaw("\")[");
          }
          EmitInlines(link->children);
          WriteRaw("]");
        } else {
          EmitInlines(link->children);
        }
        break;
      }
      case Node::kImage: {
        const auto* img = node->As<Image>();
        std::string_view src = img->src;
        if (src.empty() && !img->reference_label.empty()) {
          if (auto it = link_defs_.find(img->reference_label); it != link_defs_.end()) {
            src = it->second;
          }
        }
        WriteRaw("#image(\"");
        AppendEscapedTypstString(out_, src);
        WriteRaw("\")");
        break;
      }
      default:
        break;
    }
  }
};

DEFINE_TO(Typst);
}  // namespace djot
