#include "djot.h"

namespace djot {
auto ParseAttrString(std::string_view raw) -> Attr {
  Attr attr{};
  size_t i = 0;
  while (i < raw.size()) {
    while (i < raw.size() && (raw[i] == ' ' || raw[i] == '\t'))
      i++;
    if (i >= raw.size())
      break;

    if (raw[i] == '#') {
      i++;
      const size_t start = i;
      while (i < raw.size() && raw[i] != ' ' && raw[i] != '\t' && raw[i] != '.')
        i++;
      attr.id = std::string(raw.substr(start, i - start));
    } else if (raw[i] == '.') {
      i++;
      const size_t start = i;
      while (i < raw.size() && raw[i] != ' ' && raw[i] != '\t' && raw[i] != '.' && raw[i] != '#')
        i++;
      if (i > start) {
        attr.classes.emplace_back(raw.substr(start, i - start));
      }
    } else {
      const size_t key_start = i;
      while (i < raw.size() && raw[i] != '=' && raw[i] != ' ' && raw[i] != '\t')
        i++;
      const auto key = raw.substr(key_start, i - key_start);
      if (i < raw.size() && raw[i] == '=') {
        i++;  // skip '='
        std::string val;
        if (i < raw.size() && (raw[i] == '"' || raw[i] == '\'')) {
          const char quote = raw[i++];
          const size_t val_start = i;
          while (i < raw.size() && raw[i] != quote)
            i++;
          val = std::string(raw.substr(val_start, i - val_start));
          if (i < raw.size() && raw[i] == quote)
            i++;
        } else {
          const size_t val_start = i;
          while (i < raw.size() && raw[i] != ' ' && raw[i] != '\t')
            i++;
          val = std::string(raw.substr(val_start, i - val_start));
        }
        if (!key.empty()) {
          attr.kv.emplace_back(std::string(key), std::move(val));
        }
      } else if (!key.empty()) {
        // Bare word (e.g. `::: note` passes `"note"` as a class name)
        attr.classes.emplace_back(key);
      }
    }
  }
  return attr;
}

struct AstBuilderState {
  Document* root = nullptr;
  std::vector<Node*> stack{};
  Paragraph* implicit_list_para = nullptr;  // Holds inline nodes emitted directly inside a ListItem
  const std::vector<uint32_t>& lines;

  void CloseImplicitPara() {
    if (implicit_list_para != nullptr) {
      if (!stack.empty() && stack.back() == implicit_list_para) {
        stack.pop_back();
      }
      implicit_list_para = nullptr;
    }
  }

  // Ensures an inline container (`Paragraph`, `Heading`, `InlineContainer`, or implicit `ListItem` para) is on top.
  auto EnsureInlineTarget() -> Node* {
    if (stack.empty())
      return nullptr;
    Node* top = stack.back();
    if (top->Is<ListItem>()) {
      auto* para = Paragraph::New(top->source_line);
      top->As<ListItem>()->children.push_back(para);
      stack.push_back(para);
      implicit_list_para = para;
      return para;
    }
    return top;
  }

  void AppendBlock(Block* block) {
    CloseImplicitPara();
    if (stack.empty())
      return;
    Node* parent = stack.back();

    if (auto* doc = parent->As<Document>()) {
      doc->blocks.push_back(block);
    } else if (auto* div = parent->As<Div>()) {
      div->children.push_back(block);
    } else if (auto* bq = parent->As<BlockQuote>()) {
      bq->children.push_back(block);
    } else if (auto* fn = parent->As<FootnoteDef>()) {
      fn->children.push_back(block);
    } else if (auto* li = parent->As<ListItem>()) {
      li->children.push_back(block);
    } else if (auto* list = parent->As<BulletList>()) {
      if (auto* item = block->As<ListItem>()) {
        list->items.push_back(item);
      }
    }
    stack.push_back(block);
  }

  void AppendInline(Inline* node, bool push_to_stack) {
    Node* parent = EnsureInlineTarget();
    if (!parent)
      return;

    if (auto* para = parent->As<Paragraph>()) {
      para->inlines.push_back(node);
    } else if (auto* head = parent->As<Heading>()) {
      head->inlines.push_back(node);
    } else if (auto* cell = parent->As<TableCell>()) {
      cell->inlines.push_back(node);
    } else if (parent->Is<Emph>() || parent->Is<Strong>() || parent->Is<Highlight>() || parent->Is<Insert>() ||
               parent->Is<Delete>() || parent->Is<Subscript>() || parent->Is<Superscript>() || parent->Is<Span>() ||
               parent->Is<Link>() || parent->Is<Image>()) {
      static_cast<InlineContainer*>(parent)->children.push_back(node);
    }

    if (push_to_stack) {
      stack.push_back(node);
    }
  }

  static void OnEnter(DjotEvent* ev, void* data) {
    auto* self = static_cast<AstBuilderState*>(data);
    const std::string_view arg(ev->arg ? ev->arg : "", ev->arg_len);

    switch (ev->kind) {
      case kDjotDocument:
        self->root = Document::New();
        self->stack.push_back(self->root);
        break;

      case kDjotHeading: {
        auto* h = Heading::New();
        h->level = static_cast<uint8_t>(ev->level > 0 ? ev->level : 1);
        self->AppendBlock(h);
        break;
      }

      case kDjotParagraph:
        self->AppendBlock(Paragraph::New());
        break;

      case kDjotBreak:
        self->AppendBlock(ThematicBreak::New());
        break;

      case kDjotList:
        self->AppendBlock(BulletList::New());
        break;

      case kDjotListItem:
        self->AppendBlock(ListItem::New());
        break;

      case kDjotCodeBlock: {
        uint32_t mapped_line = static_cast<uint32_t>(ev->line);
        if (ev->level > 0 && ev->level < self->lines.size())
          mapped_line = self->lines[ev->level];

        auto* cb = CodeBlock::New(mapped_line);
        const size_t brace = arg.find('{');
        if (brace != std::string_view::npos && arg.ends_with('}')) {
          cb->language = std::string(arg.substr(0, brace));
          cb->attr = ParseAttrString(arg.substr(brace + 1, arg.size() - brace - 2));
        } else {
          cb->language = std::string(arg);
        }
        self->AppendBlock(cb);
        break;
      }

      case kDjotDiv: {
        auto* div = Div::New();
        div->attr = ParseAttrString(arg);
        self->AppendBlock(div);
        break;
      }

      case kDjotCodeInline:
        self->AppendInline(CodeSpan::New(), /*push_to_stack=*/true);
        break;

      case kDjotSoftBreak:
        self->AppendInline(SoftBreak::New(), /*push_to_stack=*/true);
        break;

      case kDjotHardBreak:
        self->AppendInline(HardBreak::New(), /*push_to_stack=*/true);
        break;

      case kDjotSpan: {
        auto* sp = Span::New();
        sp->attr = ParseAttrString(arg);
        self->AppendInline(sp, /*push_to_stack=*/true);
        break;
      }

      case kDjotLink: {
        auto* link = Link::New();
        if (ev->level == 1) {
          link->reference_label = std::string(arg);  // empty if `[MyType][]`, resolved from child text
        } else {
          link->destination = std::string(arg);
        }
        link->destination = std::string(arg);
        self->AppendInline(link, /*push_to_stack=*/true);
        break;
      }

      case kDjotStrong:
        self->AppendInline(Strong::New(), /*push_to_stack=*/true);
        break;

      case kDjotEmphasis:
        self->AppendInline(Emph::New(), /*push_to_stack=*/true);
        break;
    }
  }

  static void OnExit(DjotEvent* ev, void* data) {
    auto* self = static_cast<AstBuilderState*>(data);
    if (ev->kind == kDjotListItem || ev->kind == kDjotList || ev->kind == kDjotDiv || ev->kind == kDjotDocument) {
      self->CloseImplicitPara();
    }
    if (!self->stack.empty()) {
      self->stack.pop_back();
    }
  }

  static void OnText(const char* text, size_t len, void* data) {
    auto* self = static_cast<AstBuilderState*>(data);
    if (self->stack.empty() || len == 0)
      return;

    const std::string_view sv(text, len);
    Node* top = self->stack.back();

    // Leaf nodes that accumulate raw text directly
    if (auto* cb = top->As<CodeBlock>()) {
      cb->code.append(sv);
      return;
    }
    if (auto* cs = top->As<CodeSpan>()) {
      cs->code.append(sv);
      return;
    }

    // Coalesce adjacent `Text` leaves (e.g. from backslash escapes `\*`)
    auto append_or_coalesce = [&](auto& vec) {
      if (!vec.empty() && vec.back()->template Is<Text>()) {
        vec.back()->template As<Text>()->text.append(sv);
      } else {
        auto* t = Text::New();
        t->text = std::string(sv);
        vec.push_back(t);
      }
    };

    Node* target = self->EnsureInlineTarget();
    if (auto* para = target->As<Paragraph>()) {
      append_or_coalesce(para->inlines);
    } else if (auto* head = target->As<Heading>()) {
      append_or_coalesce(head->inlines);
    } else if (target->Is<Emph>() || target->Is<Strong>() || target->Is<Highlight>() || target->Is<Insert>() ||
               target->Is<Delete>() || target->Is<Subscript>() || target->Is<Superscript>() || target->Is<Span>() ||
               target->Is<Link>() || target->Is<Image>()) {
      append_or_coalesce(static_cast<InlineContainer*>(target)->children);
    }
  }
};

auto ParseToTree(std::string_view doc, const std::vector<uint32_t>& lines) -> DocumentPtr {
  AstBuilderState state{.lines = lines};
  DjotParserConfig config{
      .on_enter = &AstBuilderState::OnEnter,
      .on_exit = &AstBuilderState::OnExit,
      .on_text = &AstBuilderState::OnText,
  };
  DjotParse(doc.data(), doc.size(), &config, &state);
  return std::unique_ptr<Document>(state.root);
}
}  // namespace djot
