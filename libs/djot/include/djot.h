// : vim set filetype=cpp :
#ifndef DJOT_H
#define DJOT_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace djot {
#define FOR_EACH_DJOT_EVENT(V) \
  V(Document)                  \
  V(Heading)                   \
  V(Break)                     \
  V(Paragraph)                 \
  V(List)                      \
  V(ListItem)                  \
  V(CodeBlock)                 \
  V(CodeInline)                \
  V(Div)                       \
  V(SoftBreak)                 \
  V(HardBreak)                 \
  V(Span)                      \
  V(Link)                      \
  V(Strong)                    \
  V(Emphasis)

typedef enum {
#define DEFINE_KIND(Name) kDjot##Name,
  FOR_EACH_DJOT_EVENT(DEFINE_KIND)
#undef DEFINE_KIND
} DjotEventKind;

typedef struct {
  DjotEventKind kind;
  int level;
  const char* arg;
  size_t arg_len;
  size_t line;
} DjotEvent;

typedef struct {
  void (*on_enter)(DjotEvent* event, void* data);
  void (*on_exit)(DjotEvent* event, void* data);
  void (*on_text)(const char* text, size_t len, void* data);
} DjotParserConfig;

bool DjotParse(const char* doc, const size_t doc_len, const DjotParserConfig* config, void* data);

struct Attr {
  std::string id{};
  std::vector<std::string> classes{};
  std::vector<std::pair<std::string, std::string>> kv{};

  [[nodiscard]] auto HasClass(std::string_view cls) const -> bool {
    for (const auto& c : classes) {
      if (c == cls)
        return true;
    }
    return false;
  }

  [[nodiscard]] auto GetAttr(std::string_view key) const -> std::string_view {
    for (const auto& [k, v] : kv) {
      if (k == key)
        return v;
    }
    return {};
  }

  [[nodiscard]] auto Empty() const -> bool {
    return id.empty() && classes.empty() && kv.empty();
  }
};

// clang-format off
#define FOR_EACH_DJOT_NODE(V)      \
  /* Document & Containers */ \
  V(Document)                 \
  V(Div)                      \
  V(BlockQuote)               \
  V(FootnoteDef)              \
  /* Leaf & Text Blocks */    \
  V(Paragraph)                \
  V(Heading)                  \
  V(CodeBlock)                \
  V(RawBlock)                 \
  V(ThematicBreak)            \
  /* Lists */                 \
  V(BulletList)               \
  V(OrderedList)              \
  V(TaskList)                 \
  V(ListItem)                 \
  V(DefinitionList)           \
  V(DefinitionItem)           \
  /* Tables */                \
  V(Table)                    \
  V(TableRow)                 \
  V(TableCell)                \
  /* Leaf Inlines */          \
  V(Text)                     \
  V(SoftBreak)                \
  V(HardBreak)                \
  V(CodeSpan)                 \
  V(MathSpan)                 \
  V(Symbol)                   \
  V(FootnoteRef)              \
  V(RawInline)                \
  /* Container Inlines */     \
  V(Emph)                     \
  V(Strong)                   \
  V(Highlight)                \
  V(Insert)                   \
  V(Delete)                   \
  V(Subscript)                \
  V(Superscript)              \
  V(Span)                     \
  V(Link)                     \
  V(Image)
// clang-format on

class Node;
using NodeFn = std::function<void(Node*)>;

#define FORWARD_DECLARE(Name) class Name;
FOR_EACH_DJOT_NODE(FORWARD_DECLARE)
#undef FORWARD_DECLARE

class Node {
 public:
  enum Kind : uint8_t {
#define DEFINE_KIND(Name) k##Name,
    FOR_EACH_DJOT_NODE(DEFINE_KIND)
#undef DEFINE_KIND
  };

 private:
  Kind kind_;

 protected:
  explicit Node(Kind kind) :
    kind_(kind) {}

 public:
  Attr attr{};
  uint32_t source_line = 0;  // 1-based original .kura line (0 if unmapped)

  Node(const Node&) = delete;
  Node& operator=(const Node&) = delete;
  virtual ~Node() = default;

  [[nodiscard]] virtual auto IsInline() const -> bool {
    return false;
  }

  [[nodiscard]] virtual auto IsBlock() const -> bool {
    return false;
  }

  [[nodiscard]] auto GetKind() const -> Kind {
    return kind_;
  }

  template <typename T>
  [[nodiscard]] auto Is() const -> bool {
    return kind_ == T::kKind;
  }

  template <typename T>
  [[nodiscard]] auto As() -> T* {
    return Is<T>() ? static_cast<T*>(this) : nullptr;
  }

  template <typename T>
  [[nodiscard]] auto As() const -> const T* {
    return Is<T>() ? static_cast<const T*>(this) : nullptr;
  }

  virtual void ForEachChild(const NodeFn&) const {}
};

static inline auto Name(const Node::Kind rhs) -> std::string_view {
  switch (rhs) {
#define DEFINE_CASE(Name) \
  case Node::k##Name:     \
    return #Name;

    FOR_EACH_DJOT_NODE(DEFINE_CASE)
#undef DEFINE_CASE
  }

  return "Unknown";
}

struct Block : Node {
 protected:
  Block(const Node::Kind kind) :
    Node(kind) {}

 public:
  [[nodiscard]] virtual auto IsBlock() const -> bool {
    return true;
  }
};

struct Inline : Node {
 protected:
  Inline(const Node::Kind kind) :
    Node(kind) {}

 public:
  [[nodiscard]] virtual auto IsInline() const -> bool {
    return true;
  }
};

static inline void Visit(const NodeFn& fn, Node* node) {
  if (node != nullptr)
    fn(node);
}

template <typename T>
static inline void VisitAll(const NodeFn& fn, const std::vector<T*>& nodes) {
  for (const auto& node : nodes)
    Visit(fn, node);
}

#define DEFINE_NODE(Name, Base)                       \
  static constexpr Kind kKind = Node::k##Name;        \
  Name() :                                            \
    Base(kKind) {}                                    \
  static auto New(const uint32_t line = 0) -> Name* { \
    auto* n = new Name();                             \
    n->source_line = line;                            \
    return n;                                         \
  }

struct Div : Block {
  DEFINE_NODE(Div, Block);
  std::vector<Block*> children{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, children);
  }
};

struct BlockQuote : Block {
  DEFINE_NODE(BlockQuote, Block)
  std::vector<Block*> children{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, children);
  }
};

struct FootnoteDef : Block {
  DEFINE_NODE(FootnoteDef, Block)
  std::string label{};
  std::vector<Block*> children{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, children);
  }
};

struct Paragraph : Block {
  DEFINE_NODE(Paragraph, Block)
  std::vector<Inline*> inlines{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, inlines);
  }
};

struct Heading : Block {
  DEFINE_NODE(Heading, Block)
  uint8_t level = 1;  // 1..6
  std::vector<Inline*> inlines{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, inlines);
  }
};

struct CodeBlock : Block {
  DEFINE_NODE(CodeBlock, Block)
  std::string language{};
  std::string code{};

  [[nodiscard]] auto IsKura() const -> bool {
    return language.empty() || language == "kura";
  }

  [[nodiscard]] auto IsShouldFail() const -> bool {
    return attr.HasClass("should-fail");
  }

  [[nodiscard]] auto IsCompileFail() const -> bool {
    return attr.HasClass("compile-fail");
  }

  [[nodiscard]] auto IsNoRun() const -> bool {
    return attr.HasClass("no-run");
  }

  [[nodiscard]] auto IsShouldPanic() const -> bool {
    return attr.HasClass("should-panic");
  }

  [[nodiscard]] auto IsShouldSkip() const -> bool {
    return attr.HasClass("skip");
  }
};

struct RawBlock : Block {
  DEFINE_NODE(RawBlock, Block);
  std::string format{};
  std::string content{};
};

struct ThematicBreak : Block {
  DEFINE_NODE(ThematicBreak, Block)
};

struct ListItem : Block {
  DEFINE_NODE(ListItem, Block)
  bool checked = false;
  std::vector<Block*> children{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, children);
  }
};

struct BulletList : Block {
  DEFINE_NODE(BulletList, Block)
  char marker = '-';  // '-', '*', '+'
  bool tight = true;
  std::vector<ListItem*> items{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, items);
  }
};

struct OrderedList : Block {
  DEFINE_NODE(OrderedList, Block)
  uint32_t start = 1;
  char style = '.';      // '.', ')'
  char numbering = '1';  // '1', 'a', 'A', 'i', 'I'
  bool tight = true;
  std::vector<ListItem*> items{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, items);
  }
};

struct TaskList : Block {
  DEFINE_NODE(TaskList, Block)
  bool tight = true;
  std::vector<ListItem*> items{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, items);
  }
};

struct DefinitionItem : Block {
  DEFINE_NODE(DefinitionItem, Block)
  std::vector<Inline*> term{};
  std::vector<Block*> definitions{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, term);
    VisitAll(fn, definitions);
  }
};

struct DefinitionList : Block {
  DEFINE_NODE(DefinitionList, Block)
  std::vector<DefinitionItem*> items{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, items);
  }
};

struct TableCell : Block {
  enum class Align : uint8_t { kDefault, kLeft, kCenter, kRight };
  DEFINE_NODE(TableCell, Block)
  Align align = Align::kDefault;
  bool is_header = false;
  std::vector<Inline*> inlines{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, inlines);
  }
};

struct TableRow : Block {
  DEFINE_NODE(TableRow, Block)
  bool is_header = false;
  std::vector<TableCell*> cells{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, cells);
  }
};

struct Table : Block {
  DEFINE_NODE(Table, Block)
  std::vector<Inline*> caption{};
  std::vector<TableRow*> rows{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, caption);
    VisitAll(fn, rows);
  }
};

struct Text : Inline {
  DEFINE_NODE(Text, Inline)
  std::string text{};
};

struct SoftBreak : Inline {
  DEFINE_NODE(SoftBreak, Inline)
};

struct HardBreak : Inline {
  DEFINE_NODE(HardBreak, Inline)
};

struct CodeSpan : Inline {
  DEFINE_NODE(CodeSpan, Inline)
  std::string code{};
};

struct MathSpan : Inline {
  DEFINE_NODE(MathSpan, Inline)
  bool display = false;
  std::string latex{};
};

struct Symbol : Inline {
  DEFINE_NODE(Symbol, Inline)
  std::string name{};  // e.g. "warning" for `:warning:`
};

struct FootnoteRef : Inline {
  DEFINE_NODE(FootnoteRef, Inline)
  std::string label{};
};

struct RawInline : Inline {
  DEFINE_NODE(RawInline, Inline)
  std::string format{};
  std::string content{};
};

struct InlineContainer : Inline {
 protected:
  InlineContainer(Kind kind) :
    Inline(kind) {}

 public:
  std::vector<Node*> children{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, children);
  }
};

#define DEFINE_INLINE_WRAPPER(Name) DEFINE_NODE(Name, InlineContainer)

struct Emph : InlineContainer {
  DEFINE_INLINE_WRAPPER(Emph)
};

struct Strong : InlineContainer {
  DEFINE_INLINE_WRAPPER(Strong)
};

struct Highlight : InlineContainer {
  DEFINE_INLINE_WRAPPER(Highlight)
};

struct Insert : InlineContainer {
  DEFINE_INLINE_WRAPPER(Insert)
};

struct Delete : InlineContainer {
  DEFINE_INLINE_WRAPPER(Delete)
};

struct Subscript : InlineContainer {
  DEFINE_INLINE_WRAPPER(Subscript)
};

struct Superscript : InlineContainer {
  DEFINE_INLINE_WRAPPER(Superscript)
};

struct Span : InlineContainer {
  DEFINE_INLINE_WRAPPER(Span)
};

#undef DEFINE_INLINE_WRAPPER

struct Link : InlineContainer {
  DEFINE_NODE(Link, InlineContainer);
  std::string destination{};      // URL or resolved symbol anchor
  std::string reference_label{};  // Non-empty for [label][ref] or [ref][]
  bool is_intra_doc = false;      // Resolved against Kura symbol table
  std::string resolved_symbol{};  // e.g. "MyRecord" or "std::math::safe-div"
};

struct Image : InlineContainer {
  DEFINE_NODE(Image, InlineContainer);
  std::string src{};
  std::string reference_label{};
};

struct Document : Node {
  DEFINE_NODE(Document, Node);
  std::vector<Block*> blocks{};
  std::vector<Node*> footnotes{};
  std::vector<std::pair<std::string, std::string>> link_defs{};

  void ForEachChild(const NodeFn& fn) const override {
    VisitAll(fn, blocks);
    VisitAll(fn, footnotes);
  }
};

using DocumentPtr = std::unique_ptr<Document>;

#undef DEFINE_NODE

auto ParseToTree(std::string_view code, const std::vector<uint32_t>& lines = {}) -> DocumentPtr;

struct DjotOptions {
  bool strip_doctest_boilerplate = false;
  bool emit_link_defs = true;
  bool emit_footnotes = true;
  int base_indent_level = 0;
};

[[nodiscard]] auto ToDjot(const Block& doc, const DjotOptions opts = {}) -> std::string;
[[nodiscard]] auto ToDjot(const DocumentPtr& doc, const DjotOptions opts = {}) -> std::string;

struct MarkdownOptions {
  bool strip_doctest_boilerplate = true;
  bool mdx_callouts = true;
  int base_indent_level = 0;
};

[[nodiscard]] auto ToMarkdown(const Block& doc, const MarkdownOptions options = {}) -> std::string;
[[nodiscard]] auto ToMarkdown(const DocumentPtr& doc, const MarkdownOptions options = {}) -> std::string;

struct HtmlOptions {
  bool strip_doctest_boilerplate = true;
  bool auto_heading_ids = true;
  bool emit_footnotes = true;
  int base_indent_level = 0;
};

[[nodiscard]] auto ToHtml(const Block& doc, const HtmlOptions opts = {}) -> std::string;
[[nodiscard]] auto ToHtml(const DocumentPtr& doc, const HtmlOptions opts = {}) -> std::string;

struct TypstOptions {
  bool strip_doctest_boilerplate = true;
  bool use_callout_macro = false;
  uint8_t heading_offset = 0;
  int base_indent_level = 0;
};

[[nodiscard]] auto ToTypst(const Block& node, const TypstOptions options = {}) -> std::string;
[[nodiscard]] auto ToTypst(const DocumentPtr& doc, const TypstOptions options = {}) -> std::string;
}  // namespace djot

#endif  // DJOT_H
