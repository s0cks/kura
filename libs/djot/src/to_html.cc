#include <algorithm>
#include <cctype>
#include <string_view>
#include <unordered_map>

#include "djot.h"
#include "emitter.h"

namespace djot {
void AppendEscapedHtml(std::string& out, std::string_view text, bool escape_quotes = false) {
  for (char c : text) {
    switch (c) {
      case '&':
        out.append("&amp;");
        break;
      case '<':
        out.append("&lt;");
        break;
      case '>':
        out.append("&gt;");
        break;
      case '"':
        out.append(escape_quotes ? "&quot;" : "\"");
        break;
      case '\'':
        out.append(escape_quotes ? "&#39;" : "'");
        break;
      default:
        out.push_back(c);
        break;
    }
  }
}

auto StripHiddenDoctestLines(std::string_view code) -> std::string {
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

void CollectPlainText(const std::vector<Inline*>& inlines, std::string& out) {
  for (const auto* node : inlines) {
    if (!node)
      continue;
    if (const auto* t = node->As<Text>()) {
      out.append(t->text);
    } else if (const auto* cs = node->As<CodeSpan>()) {
      out.append(cs->code);
    } else if (node->Is<SoftBreak>() || node->Is<HardBreak>()) {
      out.push_back(' ');
    } else if (node->Is<Emph>() || node->Is<Strong>() || node->Is<Highlight>() || node->Is<Insert>() ||
               node->Is<Delete>() || node->Is<Subscript>() || node->Is<Superscript>() || node->Is<Span>() ||
               node->Is<Link>() || node->Is<Image>()) {
      const auto* container = static_cast<const InlineContainer*>(node);
      for (const auto* child : container->children) {
        if (child && child->IsInline()) {
          std::vector<Inline*> single{static_cast<Inline*>(const_cast<Node*>(child))};
          CollectPlainText(single, out);
        }
      }
    }
  }
}

auto Slugify(std::string_view text) -> std::string {
  std::string slug;
  slug.reserve(text.size());
  bool last_dash = true;
  for (unsigned char c : text) {
    if (std::isalnum(c)) {
      slug.push_back(static_cast<char>(std::tolower(c)));
      last_dash = false;
    } else if (!last_dash) {
      slug.push_back('-');
      last_dash = true;
    }
  }
  while (!slug.empty() && slug.back() == '-') {
    slug.pop_back();
  }
  return slug.empty() ? "section" : slug;
}

class HtmlEmitter {
 public:
  explicit HtmlEmitter(const HtmlOptions& options) :
    options_(options) {}

  auto Emit(const Block& block) -> std::string {
    EmitBlocks({const_cast<Block*>(&block)});
    return out_;
  }

  auto Emit(const DocumentPtr& doc) -> std::string {
    if (!doc)
      return {};

    // Index explicit link definitions (`[ref]: url`) for reference links
    for (const auto& [label, url] : doc->link_defs) {
      link_defs_.emplace(label, url);
    }

    EmitBlocks(doc->blocks);

    if (options_.emit_footnotes && !doc->footnotes.empty()) {
      out_.append("<section class=\"footnotes\" role=\"doc-endnotes\">\n<hr>\n<ol>\n");
      for (const auto* fn_node : doc->footnotes) {
        if (const auto* fn = fn_node->As<FootnoteDef>()) {
          out_.append("<li id=\"fn-");
          AppendEscapedHtml(out_, fn->label, true);
          out_.append("\">\n");
          EmitBlocks(fn->children);
          out_.append("<a href=\"#fnref-");
          AppendEscapedHtml(out_, fn->label, true);
          out_.append("\" class=\"footnote-back\" role=\"doc-backlink\">&#8617;</a>\n</li>\n");
        }
      }
      out_.append("</ol>\n</section>\n");
    }

    return out_;
  }

 private:
  const HtmlOptions& options_;
  std::string out_{};
  std::unordered_map<std::string_view, std::string_view> link_defs_{};
  std::unordered_map<std::string, uint32_t> heading_slug_counts_{};

  void EmitAttrs(const Attr& attr, std::string_view extra_class = {}, std::string_view fallback_id = {}) {
    const std::string_view id = !attr.id.empty() ? std::string_view(attr.id) : fallback_id;
    if (!id.empty()) {
      out_.append(" id=\"");
      AppendEscapedHtml(out_, id, true);
      out_.push_back('"');
    }

    if (!attr.classes.empty() || !extra_class.empty()) {
      out_.append(" class=\"");
      bool first = true;
      if (!extra_class.empty()) {
        AppendEscapedHtml(out_, extra_class, true);
        first = false;
      }
      for (const auto& cls : attr.classes) {
        if (!first)
          out_.push_back(' ');
        AppendEscapedHtml(out_, cls, true);
        first = false;
      }
      out_.push_back('"');
    }

    for (const auto& [k, v] : attr.kv) {
      out_.push_back(' ');
      AppendEscapedHtml(out_, k, true);
      out_.append("=\"");
      AppendEscapedHtml(out_, v, true);
      out_.push_back('"');
    }
  }

  void EmitNodes(const std::vector<Node*>& nodes) {
    for (const auto* node : nodes) {
      EmitBlock(node);
    }
  }

  void EmitBlocks(const std::vector<Block*>& blocks) {
    for (const auto* block : blocks) {
      EmitBlock(block);
    }
  }

  void EmitBlock(const Node* node) {
    if (!node)
      return;

    switch (node->GetKind()) {
      case Node::kParagraph: {
        const auto* p = node->As<Paragraph>();
        out_.append("<p");
        EmitAttrs(p->attr);
        out_.push_back('>');
        EmitInlines(p->inlines);
        out_.append("</p>\n");
        break;
      }

      case Node::kHeading: {
        const auto* h = node->As<Heading>();
        const int lvl = std::clamp<int>(h->level, 1, 6);
        std::string auto_id;
        if (options_.auto_heading_ids && h->attr.id.empty()) {
          std::string plain;
          CollectPlainText(h->inlines, plain);
          auto base = Slugify(plain);
          const uint32_t count = heading_slug_counts_[base]++;
          auto_id = (count == 0) ? std::move(base) : (base + "-" + std::to_string(count));
        }
        out_.append("<h" + std::to_string(lvl));
        EmitAttrs(h->attr, {}, auto_id);
        out_.push_back('>');
        EmitInlines(h->inlines);
        out_.append("</h" + std::to_string(lvl) + ">\n");
        break;
      }

      case Node::kCodeBlock: {
        const auto* cb = node->As<CodeBlock>();
        std::string code = cb->code;
        if (options_.strip_doctest_boilerplate && cb->IsKura()) {
          code = StripHiddenDoctestLines(code);
        }
        out_.append("<pre");
        EmitAttrs(cb->attr);
        out_.append("><code");
        if (!cb->language.empty()) {
          out_.append(" class=\"language-");
          AppendEscapedHtml(out_, cb->language, true);
          out_.push_back('"');
        }
        out_.push_back('>');
        AppendEscapedHtml(out_, code);
        out_.append("</code></pre>\n");
        break;
      }

      case Node::kRawBlock: {
        const auto* rb = node->As<RawBlock>();
        if (rb->format == "html") {
          out_.append(rb->content);
          if (!rb->content.empty() && rb->content.back() != '\n') {
            out_.push_back('\n');
          }
        }
        break;
      }

      case Node::kThematicBreak: {
        out_.append("<hr");
        EmitAttrs(node->attr);
        out_.append(">\n");
        break;
      }

      case Node::kBlockQuote: {
        const auto* bq = node->As<BlockQuote>();
        out_.append("<blockquote");
        EmitAttrs(bq->attr);
        out_.append(">\n");
        EmitBlocks(bq->children);
        out_.append("</blockquote>\n");
        break;
      }

      case Node::kDiv: {
        const auto* div = node->As<Div>();
        if (!div->attr.classes.empty()) {
          out_.append("<aside");
          EmitAttrs(div->attr, "callout");
          out_.append(">\n");
          EmitBlocks(div->children);
          out_.append("</aside>\n");
        } else {
          out_.append("<div");
          EmitAttrs(div->attr);
          out_.append(">\n");
          EmitBlocks(div->children);
          out_.append("</div>\n");
        }
        break;
      }

      case Node::kBulletList: {
        const auto* list = node->As<BulletList>();
        out_.append("<ul");
        EmitAttrs(list->attr);
        out_.append(">\n");
        EmitListItems(list->items, list->tight, /*task=*/false);
        out_.append("</ul>\n");
        break;
      }

      case Node::kOrderedList: {
        const auto* list = node->As<OrderedList>();
        out_.append("<ol");
        if (list->start != 1) {
          out_.append(" start=\"" + std::to_string(list->start) + "\"");
        }
        if (list->numbering != '1') {
          out_.append(" type=\"");
          out_.push_back(list->numbering);
          out_.push_back('"');
        }
        EmitAttrs(list->attr);
        out_.append(">\n");
        EmitListItems(list->items, list->tight, /*task=*/false);
        out_.append("</ol>\n");
        break;
      }

      case Node::kTaskList: {
        const auto* list = node->As<TaskList>();
        out_.append("<ul");
        EmitAttrs(list->attr, "task-list");
        out_.append(">\n");
        EmitListItems(list->items, list->tight, /*task=*/true);
        out_.append("</ul>\n");
        break;
      }

      case Node::kDefinitionList: {
        const auto* dl = node->As<DefinitionList>();
        out_.append("<dl");
        EmitAttrs(dl->attr);
        out_.append(">\n");
        for (const auto* item : dl->items) {
          out_.append("<dt>");
          EmitInlines(item->term);
          out_.append("</dt>\n<dd>\n");
          EmitBlocks(item->definitions);
          out_.append("</dd>\n");
        }
        out_.append("</dl>\n");
        break;
      }

      case Node::kTable: {
        EmitTable(node->As<Table>());
      }
      default:
        break;
    }
  }

  void EmitListItems(const std::vector<ListItem*>& items, bool tight, bool task) {
    for (const auto* item : items) {
      out_.append("<li");
      EmitAttrs(item->attr);
      out_.push_back('>');
      if (task) {
        out_.append(item->checked ? "<input type=\"checkbox\" checked disabled> "
                                  : "<input type=\"checkbox\" disabled> ");
      }
      if (tight && item->children.size() == 1 && item->children[0]->Is<Paragraph>()) {
        EmitInlines(item->children[0]->As<Paragraph>()->inlines);
      } else {
        out_.push_back('\n');
        EmitBlocks(item->children);
      }
      out_.append("</li>\n");
    }
  }

  void EmitTable(const Table* table) {
    if (!table)
      return;
    out_.append("<table");
    EmitAttrs(table->attr);
    out_.append(">\n");
    if (!table->caption.empty()) {
      out_.append("<caption>");
      EmitInlines(table->caption);
      out_.append("</caption>\n");
    }
    size_t idx = 0;
    if (idx < table->rows.size() && table->rows[idx]->is_header) {
      out_.append("<thead>\n");
      while (idx < table->rows.size() && table->rows[idx]->is_header) {
        EmitTableRow(table->rows[idx++]);
      }
      out_.append("</thead>\n");
    }
    if (idx < table->rows.size()) {
      out_.append("<tbody>\n");
      while (idx < table->rows.size()) {
        EmitTableRow(table->rows[idx++]);
      }
      out_.append("</tbody>\n");
    }
    out_.append("</table>\n");
  }

  void EmitTableRow(const TableRow* row) {
    out_.append("<tr");
    EmitAttrs(row->attr);
    out_.append(">\n");
    for (const auto* cell : row->cells) {
      const char* tag = (row->is_header || cell->is_header) ? "th" : "td";
      out_.append("<");
      out_.append(tag);
      EmitAttrs(cell->attr);
      switch (cell->align) {
        case TableCell::Align::kLeft:
          out_.append(" style=\"text-align: left;\"");
          break;
        case TableCell::Align::kCenter:
          out_.append(" style=\"text-align: center;\"");
          break;
        case TableCell::Align::kRight:
          out_.append(" style=\"text-align: right;\"");
          break;
        case TableCell::Align::kDefault:
          break;
      }
      out_.push_back('>');
      EmitInlines(cell->inlines);
      out_.append("</");
      out_.append(tag);
      out_.append(">\n");
    }
    out_.append("</tr>\n");
  }

  template <typename T>
  void EmitInlines(const std::vector<T*>& inlines) {
    for (const auto* node : inlines) {
      EmitInline(node);
    }
  }

  void EmitInlineTag(std::string_view tag, const InlineContainer* node) {
    out_.push_back('<');
    out_.append(tag);
    EmitAttrs(node->attr);
    out_.push_back('>');
    EmitInlines(node->children);
    out_.append("</");
    out_.append(tag);
    out_.push_back('>');
  }

  void EmitInline(const Node* node) {
    if (!node)
      return;
    switch (node->GetKind()) {
      case Node::kText:
        AppendEscapedHtml(out_, node->As<Text>()->text);
        break;
      case Node::kSoftBreak:
        out_.push_back('\n');
        break;
      case Node::kHardBreak:
        out_.append("<br>\n");
        break;
      case Node::kCodeSpan: {
        const auto* cs = node->As<CodeSpan>();
        out_.append("<code");
        EmitAttrs(cs->attr);
        out_.push_back('>');
        AppendEscapedHtml(out_, cs->code);
        out_.append("</code>");
        break;
      }
      case Node::kMathSpan: {
        const auto* m = node->As<MathSpan>();
        out_.append(m->display ? "<span class=\"math display\">\\[" : "<span class=\"math inline\">\\(");
        AppendEscapedHtml(out_, m->latex);
        out_.append(m->display ? "\\]</span>" : "\\)</span>");
        break;
      }
      case Node::kSymbol: {
        const auto* sym = node->As<Symbol>();
        out_.append("<span class=\"symbol\" data-symbol=\"");
        AppendEscapedHtml(out_, sym->name, true);
        out_.append("\">:");
        AppendEscapedHtml(out_, sym->name);
        out_.append(":</span>");
        break;
      }
      case Node::kFootnoteRef: {
        const auto* fn = node->As<FootnoteRef>();
        out_.append("<a id=\"fnref-");
        AppendEscapedHtml(out_, fn->label, true);
        out_.append("\" href=\"#fn-");
        AppendEscapedHtml(out_, fn->label, true);
        out_.append("\" class=\"footnote-ref\" role=\"doc-noteref\"><sup>");
        AppendEscapedHtml(out_, fn->label);
        out_.append("</sup></a>");
        break;
      }
      case Node::kRawInline: {
        const auto* ri = node->As<RawInline>();
        if (ri->format == "html") {
          out_.append(ri->content);
        }
        break;
      }
      case Node::kEmph:
        EmitInlineTag("em", node->As<Emph>());
        break;
      case Node::kStrong:
        EmitInlineTag("strong", node->As<Strong>());
        break;
      case Node::kHighlight:
        EmitInlineTag("mark", node->As<Highlight>());
        break;
      case Node::kInsert:
        EmitInlineTag("ins", node->As<Insert>());
        break;
      case Node::kDelete:
        EmitInlineTag("del", node->As<Delete>());
        break;
      case Node::kSubscript:
        EmitInlineTag("sub", node->As<Subscript>());
        break;
      case Node::kSuperscript:
        EmitInlineTag("sup", node->As<Superscript>());
        break;
      case Node::kSpan:
        EmitInlineTag("span", node->As<Span>());
        break;
      case Node::kLink: {
        const auto* link = node->As<Link>();
        std::string_view href = link->destination;
        if (href.empty() && !link->reference_label.empty()) {
          if (auto it = link_defs_.find(link->reference_label); it != link_defs_.end()) {
            href = it->second;
          }
        }
        out_.append("<a");
        if (!href.empty()) {
          out_.append(" href=\"");
          AppendEscapedHtml(out_, href, true);
          out_.push_back('"');
        }
        EmitAttrs(link->attr, link->is_intra_doc ? "intra-doc" : std::string_view{});
        out_.push_back('>');
        EmitInlines(link->children);
        out_.append("</a>");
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
        std::string alt;
        for (const auto* child : img->children) {
          if (child && child->IsInline()) {
            std::vector<Inline*> single{static_cast<Inline*>(const_cast<Node*>(child))};
            CollectPlainText(single, alt);
          }
        }

        out_.append("<img src=\"");
        AppendEscapedHtml(out_, src, true);
        out_.append("\" alt=\"");
        AppendEscapedHtml(out_, alt, true);
        out_.push_back('"');
        EmitAttrs(img->attr);
        out_.append(">");
        break;
      }
      default:
        break;
    }
  }
};

DEFINE_TO(Html);
}  // namespace djot
