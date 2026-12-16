// The layout side of the runtime ABI: what compiled code calls to lay a view out. See runtime_abi.h.
//
// Each DOM tree the compiler lowers gets a constant table of layout nodes. The first time a table
// is used on a thread it is copied into a Context, which then keeps the tree's text, its boxes and
// whether they are out of date. A frame only runs the layout kernel again when a text changed or
// the viewport did, so an update that doesn't touch layout costs a handful of comparisons.
//
// A dynamic hole (`for`, `if`, `match`, a helper called in a view) is a `slot` node of its table, and the nodes it
// makes are instances of other tables (templates), each kept in a Context of its own under the slot. A layout
// copies the tree and all the instances under it into one table, runs the kernel once over it, and hands every
// instance back its boxes, so that what a hole makes lays out as part of the tree around it. A template's table
// means the instance that was made last from it (see `kura_rt_layout_slot_instance`).
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "compiler/backend/runtime_abi.h"
#include "compiler/backend/runtime_input.h"
#include "compiler/backend/runtime_text.h"
#include "layout/layout.h"
#include "runtime/object.h"
#include "runtime/view.h"
#include "tracing/tracing.h"

namespace {
namespace lay = kura::layout;

constexpr float kDefaultFontSize = 16.0f;

struct Context;

// What a slot of a table holds: the instances that its hole made, in order.
struct Slot {
  std::vector<std::unique_ptr<Context>> instances{};
  size_t cursor = 0;
};

// How far a scroll container is scrolled, and how far it can be as of the last layout.
struct ScrollState {
  float x = 0;
  float y = 0;
  float max_x = 0;
  float max_y = 0;
};

struct Flat {
  std::vector<lay::Node> nodes{};
  std::vector<lay::Box> boxes{};
  std::vector<std::string_view> texts{};
  std::vector<float> sizes{};
  std::vector<std::string_view> families{};

  void Clear() {
    nodes.clear();
    boxes.clear();
    texts.clear();
    sizes.clear();
    families.clear();
  }
};

// One line of a text that has been wrapped, and how big it is.
struct Line {
  std::string text{};
  float width = 0;
  float height = 0;
};

// A text node's text as it was wrapped the last time it was drawn, and the room it was wrapped to. Drawing wraps it
// again only when the text or the room has changed, which on most frames is never.
struct WrappedText {
  bool valid = false;
  float room = 0;
  std::vector<Line> lines{};
};

struct Context {
  const void* table = nullptr;
  // by the id of the viewport node
  std::unordered_map<uint64_t, ScrollState> scrolls{};
  std::vector<lay::Node> nodes{};
  std::vector<lay::Box> boxes{};
  std::vector<std::string> texts{};
  std::vector<float> sizes{};
  std::vector<std::string> families{};
  std::vector<WrappedText> wrapped{};
  std::unordered_map<uint64_t, Slot> slots{};
  // the context this one is an instance in, or null for the tree's own
  Context* owner = nullptr;
  // where this context's nodes start in the table that is laid out, as of the last layout
  size_t base = 0;
  lay::Engine engine{};
  lay::Size viewport{lay::kUndefined, lay::kUndefined};
  bool dirty = true;
  Flat flat{};
};

// The scroll containers drawn this frame, in drawing order, with where they are on the screen.
struct Scroller {
  Context* context;
  uint64_t node;
  lay::Box box;
  kura::rt::KuraValue message;
};

// What the layout of one view is: it is kept in the view, and so is each view's own.
struct LayoutState : kura::View::ViewState {
  std::unordered_map<const void*, std::unique_ptr<Context>> contexts{};
  // The template tables that mean an instance right now.
  std::unordered_map<const void*, Context*> bindings{};
  std::vector<Scroller> scrollers{};
  // how many times a text had to be wrapped, for the trace's plot: it should stop rising once a UI settles
  [[maybe_unused]] uint64_t wrap_misses = 0;
};

inline auto Layout() -> LayoutState& {
  return kura::View::Current().GetState<LayoutState>();
}

auto NewContext(const void* table, const uint64_t count) -> std::unique_ptr<Context> {
  auto context = std::make_unique<Context>();
  context->table = table;
  context->nodes.resize(count);
  if (count > 0)
    std::memcpy(context->nodes.data(), table, count * sizeof(lay::Node));
  context->boxes.resize(count);
  context->texts.resize(count);
  context->sizes.assign(count, kDefaultFontSize);
  context->families.resize(count);
  context->wrapped.resize(count);
  return context;
}

auto ContextFor(const void* table, const uint64_t count) -> Context& {
  if (const auto bound = Layout().bindings.find(table); bound != Layout().bindings.end())
    return *bound->second;
  auto& slot = Layout().contexts[table];
  if (slot && slot->nodes.size() == count)
    return *slot;
  slot = NewContext(table, count);
  return *slot;
}

// Something in the context changed in a way that needs a layout: so does every tree it is part of.
void Touch(Context* context) {
  for (; context != nullptr; context = context->owner)
    context->dirty = true;
}

// Forgets what a context that is going away was bound to.
void Forget(Context* context) {
  for (auto it = Layout().bindings.begin(); it != Layout().bindings.end();) {
    if (it->second == context)
      it = Layout().bindings.erase(it);
    else
      ++it;
  }
  for (auto& [id, slot] : context->slots) {
    for (const auto& instance : slot.instances)
      Forget(instance.get());
  }
}

auto Equal(const lay::Length& a, const lay::Length& b) -> bool {
  return a.value == b.value && a.unit == b.unit;
}

auto Equal(const lay::Edges& a, const lay::Edges& b) -> bool {
  return Equal(a.top, b.top) && Equal(a.right, b.right) && Equal(a.bottom, b.bottom) && Equal(a.left, b.left);
}

auto Equal(const lay::Style& a, const lay::Style& b) -> bool {
  return Equal(a.width, b.width) && Equal(a.height, b.height) && Equal(a.min_width, b.min_width) &&
         Equal(a.min_height, b.min_height) && Equal(a.max_width, b.max_width) && Equal(a.max_height, b.max_height) &&
         Equal(a.basis, b.basis) && Equal(a.padding, b.padding) && Equal(a.margin, b.margin) && Equal(a.gap, b.gap) &&
         a.grow == b.grow && a.shrink == b.shrink && a.direction == b.direction && a.align == b.align &&
         a.align_self == b.align_self && a.justify == b.justify && a.wrap == b.wrap && a.display == b.display &&
         a.overflow == b.overflow && a.single_line == b.single_line;
}

// Whether an instance was made from this table: tables are constant, so the same shape is the same values. They
// are compared by value, not bytes (the padding of a struct isn't set), and not by address, because the same
// template is a table of its own in each pass that runs the hole.
auto Matches(const Context& instance, const void* table, const uint64_t count) -> bool {
  if (instance.nodes.size() != count)
    return false;
  if (instance.table == table)
    return true;

  const auto a = static_cast<const lay::Node*>(instance.table);
  const auto b = static_cast<const lay::Node*>(table);
  for (uint64_t i = 0; i < count; i++) {
    if (a[i].parent != b[i].parent || a[i].first_child != b[i].first_child || a[i].next_sibling != b[i].next_sibling ||
        a[i].measured != b[i].measured || !Equal(a[i].style, b[i].style))
      return false;
  }
  return true;
}

// The tree and its instances as one table for the kernel.
void Flatten(Context* context, Flat* flat) {
  const auto base = flat->nodes.size();
  context->base = base;
  const auto shift = [base](const lay::NodeId id) {
    return id == lay::kNoNode ? id : id + base;
  };
  for (size_t i = 0; i < context->nodes.size(); i++) {
    auto node = context->nodes[i];
    node.parent = shift(node.parent);
    node.first_child = shift(node.first_child);
    node.next_sibling = shift(node.next_sibling);
    flat->nodes.push_back(node);
    flat->texts.push_back(context->texts[i]);
    flat->sizes.push_back(context->sizes[i]);
    flat->families.push_back(context->families[i]);
  }

  // an instance's root is the next child of the slot it is in
  for (auto& [slot_id, slot] : context->slots) {
    const auto slot_flat = base + slot_id;
    lay::NodeId last = lay::kNoNode;
    for (const auto& instance : slot.instances) {
      Flatten(instance.get(), flat);
      const auto root = static_cast<lay::NodeId>(instance->base);
      flat->nodes[root].parent = slot_flat;
      if (last == lay::kNoNode)
        flat->nodes[slot_flat].first_child = root;
      else
        flat->nodes[last].next_sibling = root;
      last = root;
    }
  }
}

void Translate(Flat* flat, const lay::NodeId root, const float dx, const float dy) {
  if (dx == 0 && dy == 0)
    return;

  std::vector<lay::NodeId> pending{root};
  while (!pending.empty()) {
    const auto id = pending.back();
    pending.pop_back();
    flat->boxes[id].x += dx;
    flat->boxes[id].y += dy;
    for (auto child = flat->nodes[id].first_child; child != lay::kNoNode; child = flat->nodes[child].next_sibling)
      pending.push_back(child);
  }
}

// A scroll container's content was laid out at its own size, from the viewport's corner. Now that the viewport's size
// is known, say how far it can scroll, keep the offset in that, and move the content by it: the boxes everything
// below it is drawn and hit at are the ones it has been scrolled to. A container inside another is moved by the
// outer one first, which is the order the nodes are in.
void ApplyScroll(Context* context, Flat* flat) {
  for (size_t i = 0; i < context->nodes.size(); i++) {
    if (context->nodes[i].style.overflow != lay::Overflow::kScroll)
      continue;

    const auto viewport = flat->boxes[context->base + i];
    const auto content = flat->boxes[context->base + i + 1];
    auto& scroll = context->scrolls[i];
    scroll.max_x = std::max(0.0f, content.width - viewport.width);
    scroll.max_y = std::max(0.0f, content.height - viewport.height);
    scroll.x = std::clamp(scroll.x, 0.0f, scroll.max_x);
    scroll.y = std::clamp(scroll.y, 0.0f, scroll.max_y);
    Translate(flat, static_cast<lay::NodeId>(context->base + i + 1), -scroll.x, -scroll.y);
  }
  for (auto& [slot_id, slot] : context->slots) {
    for (const auto& instance : slot.instances)
      ApplyScroll(instance.get(), flat);
  }
}

void Scatter(Context* context, const Flat& flat) {
  for (size_t i = 0; i < context->boxes.size(); i++)
    context->boxes[i] = flat.boxes[context->base + i];
  for (auto& [slot_id, slot] : context->slots) {
    for (const auto& instance : slot.instances)
      Scatter(instance.get(), flat);
  }
}

// What the renderer can't tell us, when there is no renderer to ask: enough to keep layout working.
auto MeasureLine(const std::string_view text, const float size, const std::string_view family) -> lay::Size {
  float width = 0;
  float height = 0;
  if (kura_rt_measure_text(text.data(), text.size(), size, family.empty() ? nullptr : family.data(), family.size(),
                           &width, &height) != 0)
    return lay::Size{static_cast<float>(text.size()) * size * 0.5f, size * 1.2f};
  return lay::Size{width, height};
}

auto Wrap(const std::string_view text, const float size, const std::string_view family, const lay::Scalar max_width)
    -> std::vector<Line> {
  const auto whole = MeasureLine(text, size, family);
  if (!lay::IsDefined(max_width) || whole.width <= max_width)
    return {Line{std::string(text), whole.width, whole.height}};

  std::vector<Line> lines{};
  Line line{};
  size_t pos = 0;
  while (pos <= text.size()) {
    const auto end = std::min(text.find(' ', pos), text.size());
    const auto word = text.substr(pos, end - pos);
    pos = end + 1;
    const auto candidate = line.text.empty() ? std::string(word) : line.text + " " + std::string(word);
    const auto measured = MeasureLine(candidate, size, family);
    if (line.text.empty() || measured.width <= max_width) {
      line = Line{std::move(candidate), measured.width, measured.height};
    } else {
      lines.push_back(std::move(line));
      const auto alone = MeasureLine(word, size, family);
      line = Line{std::string(word), alone.width, alone.height};
    }
  }
  lines.push_back(std::move(line));
  return lines;
}

// The size of a text node's content, wrapped at word boundaries to `max_width` when it is given.
auto Measure(void* user, const lay::NodeId id, const lay::Scalar max_width) -> lay::Size {
  const auto& flat = *static_cast<Flat*>(user);
  lay::Size size{};
  if (flat.nodes[id].style.single_line) {
    // an input is a line tall, whatever is in it (and when there is nothing, a line of what it would hold)
    const auto& text = flat.texts[id];
    size.height = MeasureLine(text.empty() ? "Mg" : text, flat.sizes[id], flat.families[id]).height;
    return size;
  }
  for (const auto& line : Wrap(flat.texts[id], flat.sizes[id], flat.families[id], max_width)) {
    size.width = std::max(size.width, line.width);
    size.height += line.height;
  }
  return size;
}

auto AsDouble(const uint64_t bits) -> double {
  double value;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

// A length from a tagged value: `Px`, `Pct`, `Auto` (the string), or a bare number, which is pixels.
auto ToLength(const uint64_t tag, const uint64_t bits, lay::Length* out) -> bool {
  switch (tag) {
    case kura::rt::kTagPx:
      *out = lay::Length::Px(static_cast<float>(AsDouble(bits)));
      return true;
    case kura::rt::kTagPct:
      *out = lay::Length::Pct(static_cast<float>(AsDouble(bits)));
      return true;
    case kura::rt::kTagFloat:
      *out = lay::Length::Px(static_cast<float>(AsDouble(bits)));
      return true;
    case kura::rt::kTagInt:
      *out = lay::Length::Px(static_cast<float>(static_cast<int64_t>(bits)));
      return true;
    case kura::rt::kTagString:
      if (kura::rt::StringView(bits) != "auto")
        return false;
      *out = lay::Length::Auto();
      return true;
    default:
      return false;
  }
}

auto ToNumber(const uint64_t tag, const uint64_t bits, float* out) -> bool {
  if (tag == kura::rt::kTagInt)
    *out = static_cast<float>(static_cast<int64_t>(bits));
  else if (tag == kura::rt::kTagFloat || tag == kura::rt::kTagPx)
    *out = static_cast<float>(AsDouble(bits));
  else
    return false;
  return true;
}

auto ToAlign(const std::string& name, lay::Align* out) -> bool {
  if (name == "start")
    *out = lay::Align::kStart;
  else if (name == "center")
    *out = lay::Align::kCenter;
  else if (name == "end")
    *out = lay::Align::kEnd;
  else if (name == "stretch")
    *out = lay::Align::kStretch;
  else
    return false;
  return true;
}

template <typename T>
auto Assign(T* field, const T& value) -> bool {
  if (std::memcmp(field, &value, sizeof(T)) == 0)
    return false;
  *field = value;
  return true;
}

// Applies a value to the property of a style. Returns whether the style changed; `ok` says whether the
// value was one the property takes.
auto Apply(lay::Style* style, const lay::Property property, const uint64_t tag, const uint64_t bits, bool* ok) -> bool {
  *ok = true;
  lay::Length length{};
  float number = 0;
  std::string name{};
  if (tag == kura::rt::kTagString)
    name = std::string(kura::rt::StringView(bits));

  switch (property) {
    case lay::Property::kWidth:
    case lay::Property::kHeight:
    case lay::Property::kBasis: {
      auto& target = property == lay::Property::kWidth  ? style->width
                   : property == lay::Property::kHeight ? style->height
                                                        : style->basis;
      if (tag == kura::rt::kTagFr) {
        // `1fr` is a share of the free space: it grows from nothing.
        number = static_cast<float>(AsDouble(bits));
        auto changed = Assign(&style->grow, number);
        changed |= Assign(&style->basis, lay::Length::Px(0));
        return changed;
      }
      if (!ToLength(tag, bits, &length))
        break;
      return Assign(&target, length);
    }
    case lay::Property::kMinWidth:
    case lay::Property::kMinHeight:
    case lay::Property::kMaxWidth:
    case lay::Property::kMaxHeight: {
      auto& target = property == lay::Property::kMinWidth  ? style->min_width
                   : property == lay::Property::kMinHeight ? style->min_height
                   : property == lay::Property::kMaxWidth  ? style->max_width
                                                           : style->max_height;
      if (!ToLength(tag, bits, &length))
        break;
      return Assign(&target, length);
    }
    case lay::Property::kPadding:
      if (!ToLength(tag, bits, &length))
        break;
      return Assign(&style->padding, lay::Edges::All(length));
    case lay::Property::kMargin:
      if (!ToLength(tag, bits, &length))
        break;
      return Assign(&style->margin, lay::Edges::All(length));
    case lay::Property::kGap:
      if (!ToLength(tag, bits, &length))
        break;
      return Assign(&style->gap, length);
    case lay::Property::kGrow:
    case lay::Property::kShrink:
      if (!ToNumber(tag, bits, &number))
        break;
      return Assign(property == lay::Property::kGrow ? &style->grow : &style->shrink, number);
    case lay::Property::kDirection: {
      lay::Direction direction;
      if (name == "row")
        direction = lay::Direction::kRow;
      else if (name == "column")
        direction = lay::Direction::kColumn;
      else if (name == "row-reverse")
        direction = lay::Direction::kRowReverse;
      else if (name == "column-reverse")
        direction = lay::Direction::kColumnReverse;
      else
        break;
      return Assign(&style->direction, direction);
    }
    case lay::Property::kAlign:
    case lay::Property::kAlignSelf: {
      lay::Align align;
      if (!ToAlign(name, &align))
        break;
      return Assign(property == lay::Property::kAlign ? &style->align : &style->align_self, align);
    }
    case lay::Property::kJustify: {
      lay::Justify justify;
      if (name == "start")
        justify = lay::Justify::kStart;
      else if (name == "center")
        justify = lay::Justify::kCenter;
      else if (name == "end")
        justify = lay::Justify::kEnd;
      else if (name == "space-between")
        justify = lay::Justify::kSpaceBetween;
      else if (name == "space-around")
        justify = lay::Justify::kSpaceAround;
      else if (name == "space-evenly")
        justify = lay::Justify::kSpaceEvenly;
      else
        break;
      return Assign(&style->justify, justify);
    }
    case lay::Property::kWrap:
      if (tag != kura::rt::kTagBool)
        break;
      return Assign(&style->wrap, bits != 0);
  }
  *ok = false;
  return false;
}
}  // namespace

namespace kura::rt {
auto WrapText(const std::string& text, const float size, const std::string& family, const float max_width)
    -> std::vector<TextLine> {
  std::vector<TextLine> lines{};
  for (const auto& line : Wrap(text, size, family, max_width))
    lines.push_back(TextLine{line.text, line.width, line.height});
  return lines;
}
}  // namespace kura::rt

extern "C" {
void kura_rt_layout_set(const void* table, const uint64_t count, const uint64_t node, const uint64_t property,
                        const uint64_t tag, const uint64_t bits) {
  auto& context = ContextFor(table, count);
  if (node >= count)
    return;
  auto ok = false;
  if (Apply(&context.nodes[node].style, static_cast<lay::Property>(property), tag, bits, &ok))
    Touch(&context);
  if (!ok)
    kura_rt_panic("a layout property was given a value it doesn't take");
}

void kura_rt_layout_set_text(const void* table, const uint64_t count, const uint64_t node, void* text,
                             const double size, const char* family, const uint64_t family_length) {
  auto& context = ContextFor(table, count);
  if (node >= count)
    return;
  const std::string_view value = kura::rt::StringView(reinterpret_cast<uint64_t>(text));
  const auto font_size = static_cast<float>(size);
  const std::string_view font_family =
      family == nullptr ? std::string_view{} : std::string_view(family, static_cast<size_t>(family_length));
  if (context.texts[node] == value && context.sizes[node] == font_size && context.families[node] == font_family)
    return;
  KURA_ZONE_C("layout.set_text", kura::tracing::kColorLayout);
  context.wrapped[node].valid = false;
  context.texts[node].assign(value.data(), value.size());
  context.sizes[node] = font_size;
  context.families[node].assign(font_family.data(), font_family.size());
  Touch(&context);
}

void kura_rt_draw_text(const void* table, const uint64_t count, const uint64_t node, const KuraColor* color,
                       const uint64_t opacity_bits, const uint64_t align) {
  KURA_ZONE_C("draw_text", kura::tracing::kColorText);
  auto& context = ContextFor(table, count);
  if (node >= count)
    return;
  const auto& text = context.texts[node];
  if (text.empty())
    return;

  // The text starts inside its padding. (A percentage padding is left out: it resolves against a width that
  // the box doesn't keep.)
  const auto& padding = context.nodes[node].style.padding;
  const auto pixels = [](const lay::Length& length) {
    return length.unit == lay::Unit::kPx ? std::max(length.value, 0.0f) : 0.0f;
  };
  const auto& box = context.boxes[node];
  const auto left = pixels(padding.left);
  const auto top = pixels(padding.top);
  // a hair of slack, so that a box that is exactly as wide as its text doesn't wrap it for rounding
  const auto room = box.width - left - pixels(padding.right) + 0.01f;

  // `opacity` is how much of the color's alpha is kept
  double opacity = 1.0;
  std::memcpy(&opacity, &opacity_bits, sizeof(opacity));
  opacity = std::clamp(opacity, 0.0, 1.0);
  KuraColor faded = *color;
  faded.a *= static_cast<float>(opacity);

  const auto& family = context.families[node];
  // wrapped when the text or the room changed, and kept: the lines of a text that didn't change are the same ones
  auto& wrapped = context.wrapped[node];
  if (!wrapped.valid || wrapped.room != room) {
    KURA_ZONE_C("text.wrap", kura::tracing::kColorText);
    wrapped.lines = Wrap(text, context.sizes[node], family, room);
    wrapped.room = room;
    wrapped.valid = true;
    KURA_PLOT("text.wrap_misses", ++Layout().wrap_misses);
  }

  auto y = box.y + top;
  for (const auto& line : wrapped.lines) {
    if (!line.text.empty()) {
      // each line is by itself in the room the text has: at its start, in the middle or at its end
      const auto slack = std::max(0.0f, room - 0.01f - line.width);
      const auto shift = align == 1 ? slack / 2 : align == 2 ? slack : 0.0f;
      kura_rt_render_text(box.x + left + shift, y, line.text.data(), line.text.size(), context.sizes[node],
                          family.empty() ? nullptr : family.data(), family.size(), &faded);
    }
    y += line.height;
  }
}

void kura_rt_draw_input(const void* table, const uint64_t count, const uint64_t node, const KuraColor* color,
                        const uint64_t opacity_bits, const uint64_t align, const uint64_t placeholder_tag,
                        const uint64_t placeholder_bits, const uint64_t message_tag, const uint64_t message_bits,
                        const uint64_t readonly_tag, const uint64_t readonly_bits) {
  auto& context = ContextFor(table, count);
  if (node >= count)
    return;

  // The text starts inside its padding, like a text's does. (A percentage padding is left out.)
  const auto& padding = context.nodes[node].style.padding;
  const auto pixels = [](const lay::Length& length) {
    return length.unit == lay::Unit::kPx ? std::max(length.value, 0.0f) : 0.0f;
  };
  const auto& box = context.boxes[node];

  double opacity = 1.0;
  std::memcpy(&opacity, &opacity_bits, sizeof(opacity));
  opacity = std::clamp(opacity, 0.0, 1.0);

  KuraColor faded = color ? *color : KuraColor{0.0f, 0.0f, 0.0f, 1.0f};
  faded.a *= static_cast<float>(opacity);

  kura::rt::input::Field field{};
  // the context stands for the input among the others, and not the table: what a hole makes from one table has many
  field.owner = &context;
  field.node = node;
  field.box = KuraRect{box.x, box.y, box.width, box.height};
  field.padding_left = pixels(padding.left);
  field.padding_right = pixels(padding.right);
  field.text = context.texts[node];
  field.size = context.sizes[node];
  field.family = context.families[node];
  field.color = faded;
  field.align = static_cast<int>(align);
  if (placeholder_tag == kura::rt::kTagString && placeholder_bits != 0)
    field.placeholder = std::string(kura::rt::StringView(placeholder_bits));
  field.message = KuraValue{message_tag, message_bits};
  field.readonly = readonly_tag == kura::rt::kTagBool && readonly_bits != 0;
  kura::rt::input::Draw(field);
}

void kura_rt_layout_run(const void* table, const uint64_t count) {
  auto& context = ContextFor(table, count);
  const lay::Size viewport{static_cast<float>(kura_rt_viewport_width()), static_cast<float>(kura_rt_viewport_height())};
  if (!context.dirty && viewport.width == context.viewport.width && viewport.height == context.viewport.height)
    return;

  // only a layout that is really done is a zone: on most frames it isn't, and the trace shouldn't say it was
  KURA_ZONE_C("layout.run", kura::tracing::kColorLayout);
  {
    KURA_ZONE_C("layout.flatten", kura::tracing::kColorLayout);
    context.flat.Clear();
    Flatten(&context, &context.flat);
    context.flat.boxes.resize(context.flat.nodes.size());
  }
  KURA_PLOT("layout.nodes", context.flat.nodes.size());
  {
    KURA_ZONE_C("layout.engine", kura::tracing::kColorLayout);
    context.engine.Run(context.flat.nodes, 0, viewport, context.flat.boxes, &Measure, &context.flat);
  }
  ApplyScroll(&context, &context.flat);
  Scatter(&context, context.flat);
  context.viewport = viewport;
  context.dirty = false;
}

void kura_rt_layout_slot_begin(const void* table, const uint64_t count, const uint64_t slot) {
  auto& context = ContextFor(table, count);
  if (slot >= count)
    return;
  context.slots[slot].cursor = 0;
}

void kura_rt_layout_slot_instance(const void* table, const uint64_t count, const uint64_t slot, const void* instance,
                                  const uint64_t instance_count) {
  auto& context = ContextFor(table, count);
  if (slot >= count)
    return;
  auto& target = context.slots[slot];
  const auto index = target.cursor++;
  if (index >= target.instances.size() || !Matches(*target.instances[index], instance, instance_count)) {
    auto made = NewContext(instance, instance_count);
    made->owner = &context;
    if (index < target.instances.size()) {
      Forget(target.instances[index].get());
      target.instances[index] = std::move(made);
    } else {
      target.instances.push_back(std::move(made));
    }
    Touch(&context);
  }
  Layout().bindings[instance] = target.instances[index].get();
}

void kura_rt_layout_slot_end(const void* table, const uint64_t count, const uint64_t slot) {
  auto& context = ContextFor(table, count);
  if (slot >= count)
    return;
  auto& target = context.slots[slot];
  if (target.instances.size() <= target.cursor)
    return;
  for (size_t i = target.cursor; i < target.instances.size(); i++)
    Forget(target.instances[i].get());
  target.instances.resize(target.cursor);
  Touch(&context);
}

void kura_rt_layout_rect(const void* table, const uint64_t count, const uint64_t node, KuraRect* out) {
  auto& context = ContextFor(table, count);
  if (node >= count) {
    *out = KuraRect{0, 0, 0, 0};
    return;
  }
  const auto& box = context.boxes[node];
  *out = KuraRect{box.x, box.y, box.width, box.height};
}

void kura_rt_register_event(const void* table, const uint64_t count, const uint64_t node, const uint64_t kind,
                            const uint64_t tag, const uint64_t bits) {
  auto& context = ContextFor(table, count);
  if (node >= count)
    return;
  // the place is the node's box as laid out this frame, which is what was just drawn
  const auto& box = context.boxes[node];
  kura_rt_event_add(box.x, box.y, box.width, box.height, kind, tag, bits);
  if (kind == kura::rt::kEventScroll)
    Layout().scrollers.push_back(Scroller{&context, node, {box.x, box.y, box.width, box.height}, {tag, bits}});
}

void kura_rt_layout_reset() {
  kura::rt::input::Reset();
  Layout().scrollers.clear();
  Layout().bindings.clear();
  Layout().contexts.clear();
}

void kura_rt_scrollers_clear() {
  Layout().scrollers.clear();
}

int kura_rt_event_scroll(const double x, const double y, const double dx, const double dy, KuraValue* message) {
  // the last registered is the topmost, and the one inside is registered after the one it is in
  for (auto it = Layout().scrollers.rbegin(); it != Layout().scrollers.rend(); ++it) {
    const auto& box = it->box;
    if (x < box.x || x >= box.x + box.width || y < box.y || y >= box.y + box.height)
      continue;

    auto& scroll = it->context->scrolls[it->node];
    const auto to_x = std::clamp(scroll.x + static_cast<float>(dx), 0.0f, scroll.max_x);
    const auto to_y = std::clamp(scroll.y + static_cast<float>(dy), 0.0f, scroll.max_y);
    if (to_x == scroll.x && to_y == scroll.y)
      continue;  // it is as far as it goes that way: the one it is in gets the wheel

    scroll.x = to_x;
    scroll.y = to_y;
    Touch(it->context);
    if (it->message.tag == kura::rt::kTagNone || message == nullptr)
      return 1;
    *message = it->message;
    return 3;
  }
  return 0;
}
}
