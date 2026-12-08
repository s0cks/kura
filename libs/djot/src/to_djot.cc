#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "djot.h"
#include "emitter.h"

namespace djot {
namespace {
static inline void AppendEscapedDjotText(std::string& out, std::string_view text) {
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    switch (c) {
      case '\\':
      case '`':
      case '*':
      case '_':
      case '{':
      case '}':
      case '[':
      case ']':
      case '$':
      case '^':
      case '~':
      case ':':
      case '<':
      case '>':
      case '|':
        out.push_back('\\');
        out.push_back(c);
        break;
      case '#':
      case '-':
      case '+':
      case '.':
        if (i == 0)
          out.push_back('\\');

        out.push_back(c);
        break;
      default:
        out.push_back(c);
        break;
    }
  }
}

void AppendEscapedAttrValue(std::string& out, std::string_view val) {
  for (char c : val) {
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
      default:
        out.push_back(c);
        break;
    }
  }
}

auto NeedsQuotes(std::string_view val) -> bool {
  if (val.empty())
    return true;

  for (char c : val) {
    const auto uc = static_cast<unsigned char>(c);
    if (!std::isalnum(uc) && c != '-' && c != '_' && c != '.')
      return true;
  }

  return false;
}

static inline auto StripHiddenDoctestLines(std::string_view code) -> std::string {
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

static inline auto ComputeDivFenceLen(const Div* div) -> size_t {
  size_t max_child_fence = 2;
  for (const auto* child : div->children) {
    if (const auto* sub = child->As<Div>())
      max_child_fence = std::max(max_child_fence, ComputeDivFenceLen(sub));
  }

  return max_child_fence + 1;
}
}  // namespace

class DjotEmitter {
 public:
  explicit DjotEmitter(const DjotOptions& options = {}) :
    options_(options) {
    if (options_.base_indent_level > 0)
      line_prefixes_.emplace_back(static_cast<size_t>(options_.base_indent_level) * 2, ' ');
  }

  auto Emit(const Block& rhs) -> std::string {
    EmitBlocks({const_cast<Block*>(&rhs)});
    return CleanOut();
  }

  auto Emit(const DocumentPtr& doc) -> std::string {
    if (!doc)
      return {};

    EmitBlocks(doc->blocks);

    if (options_.emit_link_defs && !doc->link_defs.empty()) {
      EnsureBlankLine();
      for (const auto& [label, url] : doc->link_defs) {
        WriteRaw("[");
        WriteRaw(label);
        WriteRaw("]: ");
        WriteRaw(url);
        WriteRaw("\n");
      }
    }

    if (options_.emit_footnotes && !doc->footnotes.empty()) {
      for (const auto* fn_node : doc->footnotes) {
        if (const auto* fn = fn_node->As<FootnoteDef>()) {
          EnsureBlankLine();
          WriteRaw("[^");
          WriteRaw(fn->label);
          WriteRaw("]: ");
          line_prefixes_.push_back("  ");
          EmitBlocks(fn->children);
          line_prefixes_.pop_back();
        }
      }
    }

    return CleanOut();
  }

  void EmitBlocks(const std::vector<Block*>& blocks) {
    for (size_t i = 0; i < blocks.size(); ++i) {
      if (i > 0 || !out_.empty())
        EnsureBlankLine();

      EmitBlock(blocks[i]);
    }
  }

  auto TakeOutput() -> std::string {
    std::string chunk = std::move(out_);
    out_.clear();
    return chunk;
  }

 private:
  const DjotOptions options_;
  std::string out_{};
  std::vector<std::string> line_prefixes_{};
  bool at_line_start_ = true;

  inline auto CleanOut() -> std::string {
    while (out_.size() >= 2 && out_.back() == '\n' && out_[out_.size() - 2] == '\n')
      out_.pop_back();
    return out_;
  }

  void WriteLinePrefix() {
    if (!at_line_start_)
      return;

    for (const auto& p : line_prefixes_)
      out_.append(p);

    at_line_start_ = false;
  }

  void WriteRaw(std::string_view s) {
    for (char c : s) {
      if (at_line_start_ && c != '\n')
        WriteLinePrefix();

      out_.push_back(c);
      if (c == '\n')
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

  void WriteAttr(const Attr& attr, bool leading_space = true) {
    if (attr.Empty())
      return;

    if (leading_space)
      WriteRaw(" ");

    WriteRaw("{");
    bool first = true;

    if (!attr.id.empty()) {
      WriteRaw("#");
      WriteRaw(attr.id);
      first = false;
    }

    for (const auto& cls : attr.classes) {
      if (!first)
        WriteRaw(" ");

      WriteRaw(".");
      WriteRaw(cls);
      first = false;
    }

    for (const auto& [k, v] : attr.kv) {
      if (!first)
        WriteRaw(" ");

      WriteRaw(k);
      WriteRaw("=");
      if (NeedsQuotes(v)) {
        WriteRaw("\"");
        AppendEscapedAttrValue(out_, v);
        WriteRaw("\"");
      } else {
        WriteRaw(v);
      }

      first = false;
    }

    WriteRaw("}");
  }

  void EmitBlock(const Node* node) {
    if (!node)
      return;

    switch (node->GetKind()) {
      case Node::kParagraph: {
        const auto* p = node->As<Paragraph>();
        if (!p->attr.Empty()) {
          WriteAttr(p->attr, /*leading_space=*/false);
          WriteRaw("\n");
        }

        EmitInlines(p->inlines);
        WriteRaw("\n");
        break;
      }

      case Node::kHeading: {
        const auto* h = node->As<Heading>();
        const size_t lvl = std::clamp<size_t>(h->level, 1, 6);
        WriteLinePrefix();
        out_.append(lvl, '#');
        out_.push_back(' ');
        EmitInlines(h->inlines);
        WriteAttr(h->attr, /*leading_space=*/true);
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
            ++cur_ticks;
            max_ticks = std::max(max_ticks, cur_ticks + 1);
          } else {
            cur_ticks = 0;
          }
        }

        const std::string fence(max_ticks, '`');
        WriteRaw(fence);
        if (!cb->language.empty()) {
          WriteRaw(" ");
          WriteRaw(cb->language);
        }

        WriteAttr(cb->attr, /*leading_space=*/true);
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
        WriteRaw("``` =");
        WriteRaw(rb->format);
        WriteRaw("\n");
        WriteRaw(rb->content);
        if (!rb->content.empty() && rb->content.back() != '\n') {
          WriteRaw("\n");
        }
        WriteRaw("```\n");
        break;
      }

      case Node::kThematicBreak: {
        WriteRaw("---\n");
        break;
      }

      case Node::kBlockQuote: {
        const auto* bq = node->As<BlockQuote>();
        if (!bq->attr.Empty()) {
          WriteAttr(bq->attr, /*leading_space=*/false);
          WriteRaw("\n");
        }
        line_prefixes_.push_back("> ");
        for (size_t i = 0; i < bq->children.size(); ++i) {
          if (i > 0)
            EnsureBlankLine();
          EmitBlock(bq->children[i]);
        }

        line_prefixes_.pop_back();
        break;
      }

      case Node::kDiv: {
        const auto* div = node->As<Div>();
        const size_t fence_len = ComputeDivFenceLen(div);
        const std::string fence(fence_len, ':');

        WriteRaw(fence);
        if (div->attr.id.empty() && div->attr.kv.empty() && div->attr.classes.size() == 1) {
          WriteRaw(" ");
          WriteRaw(div->attr.classes.front());
        } else if (!div->attr.Empty()) {
          WriteAttr(div->attr, /*leading_space=*/true);
        }

        WriteRaw("\n");

        for (size_t i = 0; i < div->children.size(); ++i) {
          if (i > 0)
            EnsureBlankLine();

          EmitBlock(div->children[i]);
        }

        if (!at_line_start_)
          WriteRaw("\n");

        WriteRaw(fence);
        WriteRaw("\n");
        break;
      }

      case Node::kBulletList: {
        const auto* list = node->As<BulletList>();
        if (!list->attr.Empty()) {
          WriteAttr(list->attr, /*leading_space=*/false);
          WriteRaw("\n");
        }

        EmitListItems(list->items, list->tight, /*ordered=*/false, /*task=*/false, list->marker, 1);
        break;
      }

      case Node::kOrderedList: {
        const auto* list = node->As<OrderedList>();
        if (!list->attr.Empty()) {
          WriteAttr(list->attr, /*leading_space=*/false);
          WriteRaw("\n");
        }

        EmitListItems(list->items, list->tight, /*ordered=*/true, /*task=*/false, list->style, list->start);
        break;
      }

      case Node::kTaskList: {
        const auto* list = node->As<TaskList>();
        if (!list->attr.Empty()) {
          WriteAttr(list->attr, /*leading_space=*/false);
          WriteRaw("\n");
        }

        EmitListItems(list->items, list->tight, /*ordered=*/false, /*task=*/true, '-', 1);
        break;
      }

      case Node::kDefinitionList: {
        const auto* dl = node->As<DefinitionList>();
        for (size_t i = 0; i < dl->items.size(); ++i) {
          if (i > 0)
            EnsureBlankLine();

          const auto* item = dl->items[i];
          WriteRaw(": ");
          EmitInlines(item->term);
          WriteRaw("\n\n");
          line_prefixes_.push_back("  ");
          for (size_t d = 0; d < item->definitions.size(); ++d) {
            if (d > 0)
              EnsureBlankLine();

            EmitBlock(item->definitions[d]);
          }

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

  void EmitListItems(const std::vector<ListItem*>& items, bool tight, bool ordered, bool task, char marker_char,
                     uint32_t start) {
    for (size_t i = 0; i < items.size(); ++i) {
      if (i > 0 && !tight)
        EnsureBlankLine();

      const auto* item = items[i];
      if (!item->attr.Empty()) {
        WriteAttr(item->attr, false);
        WriteRaw("\n");
      }

      std::string marker;
      if (ordered) {
        marker = std::to_string(start + static_cast<uint32_t>(i)) + std::string(1, marker_char) + " ";
      } else if (task) {
        marker = item->checked ? "- [x] " : "- [ ] ";
      } else {
        marker = std::string(1, marker_char) + " ";
      }

      WriteRaw(marker);
      line_prefixes_.push_back(std::string(marker.size(), ' '));
      for (size_t c = 0; c < item->children.size(); ++c) {
        if (c > 0 && !tight)
          EnsureBlankLine();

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

    for (size_t r = 0; r < table->rows.size(); ++r) {
      const auto* row = table->rows[r];
      WriteRaw("|");
      for (size_t c = 0; c < cols; ++c) {
        WriteRaw(" ");
        if (c < row->cells.size())
          EmitInlines(row->cells[c]->inlines);

        WriteRaw(" |");
      }

      WriteRaw("\n");
      if (row->is_header) {
        WriteRaw("|");
        for (size_t c = 0; c < cols; ++c) {
          const auto align = (c < row->cells.size()) ? row->cells[c]->align : TableCell::Align::kDefault;
          switch (align) {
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

    if (!table->caption.empty()) {
      WriteRaw("^ ");
      EmitInlines(table->caption);
      WriteRaw("\n");
    }
  }

  template <typename T>
  void EmitInlines(const std::vector<T*>& inlines) {
    for (const auto* node : inlines)
      EmitInline(node);
  }

  void EmitInline(const Node* node) {
    if (!node)
      return;

    switch (node->GetKind()) {
      case Node::kText:
        AppendEscapedDjotText(out_, node->As<Text>()->text);
        break;

      case Node::kSoftBreak:
        WriteRaw("\n");
        break;

      case Node::kHardBreak:
        WriteRaw("\\n");
        break;

      case Node::kCodeSpan: {
        const auto* cs = node->As<CodeSpan>();
        const auto& code = cs->code;
        size_t max_ticks = 1;
        size_t cur = 0;
        for (char c : code) {
          if (c == '`') {
            ++cur;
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
        WriteAttr(cs->attr, false);
        break;
      }

      case Node::kMathSpan: {
        const auto* m = node->As<MathSpan>();
        WriteRaw(m->display ? "$$" : "$");
        WriteRaw(m->latex);
        WriteRaw("");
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
        WriteRaw("" + ri->content + "`{=" + ri->format + "}");
        break;
      }

      case Node::kEmph: {
        const auto* e = node->As<Emph>();
        WriteRaw("");
        EmitInlines(e->children);
        WriteRaw("");
        WriteAttr(e->attr, false);
        break;
      }

      case Node::kStrong: {
        const auto* s = node->As<Strong>();
        WriteRaw("");
        EmitInlines(s->children);
        WriteRaw("");
        WriteAttr(s->attr, false);
        break;
      }

      case Node::kHighlight: {
        const auto* h = node->As<Highlight>();
        WriteRaw("{=");
        EmitInlines(h->children);
        WriteRaw("=}");
        WriteAttr(h->attr, false);
        break;
      }

      case Node::kInsert: {
        const auto* ins = node->As<Insert>();
        WriteRaw("{+");
        EmitInlines(ins->children);
        WriteRaw("+}");
        WriteAttr(ins->attr, false);
        break;
      }

      case Node::kDelete: {
        const auto* del = node->As<Delete>();
        WriteRaw("{-");
        EmitInlines(del->children);
        WriteRaw("-}");
        WriteAttr(del->attr, false);
        break;
      }

      case Node::kSubscript: {
        const auto* sub = node->As<Subscript>();
        WriteRaw("{~");
        EmitInlines(sub->children);
        WriteRaw("~}");
        WriteAttr(sub->attr, false);
        break;
      }

      case Node::kSuperscript: {
        const auto* sup = node->As<Superscript>();
        WriteRaw("{^");
        EmitInlines(sup->children);
        WriteRaw("^}");
        WriteAttr(sup->attr, false);
        break;
      }

      case Node::kSpan: {
        const auto* sp = node->As<Span>();
        WriteRaw("[");
        EmitInlines(sp->children);
        WriteRaw("]");
        WriteAttr(sp->attr, false);
        break;
      }

      case Node::kLink: {
        const auto* link = node->As<Link>();
        WriteRaw("[");
        EmitInlines(link->children);
        WriteRaw("]");
        if (!link->reference_label.empty()) {
          WriteRaw("[" + link->reference_label + "]");
        } else {
          WriteRaw("(" + link->destination + ")");
        }

        WriteAttr(link->attr, false);
        break;
      }

      case Node::kImage: {
        const auto* img = node->As<Image>();
        WriteRaw("![");
        EmitInlines(img->children);
        WriteRaw("]");
        if (!img->reference_label.empty()) {
          WriteRaw("[" + img->reference_label + "]");
        } else {
          WriteRaw("(" + img->src + ")");
        }

        WriteAttr(img->attr, false);
        break;
      }

      default:
        break;
    }
  }
};

DEFINE_TO(Djot);
}  // namespace djot
