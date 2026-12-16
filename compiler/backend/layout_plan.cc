#include "compiler/backend/layout_plan.h"

#include <atomic>
#include <cstring>

#include "compiler/frontend/expr/expr.h"
#include "runtime/object.h"

namespace kura {
namespace {
std::atomic<uint64_t> next_index{0};

auto NumberOf(Object* value, double* out) -> bool {
  switch (value->GetType()) {
    case kIntType:
      *out = static_cast<double>(static_cast<Int*>(value)->GetValue());
      return true;
    case kFloatType:
      *out = static_cast<Float*>(value)->GetValue();
      return true;
    case kNumberType:
      *out = static_cast<Number*>(value)->GetValue();
      return true;
    default:
      return false;
  }
}

// A length: `12px`, `50%`, `auto`, or a bare number, which is pixels.
auto LengthOf(Object* value, layout::Length* out) -> bool {
  double number = 0;
  switch (value->GetType()) {
    case kPxType:
      *out = layout::Length::Px(static_cast<float>(static_cast<Px*>(value)->GetValue()));
      return true;
    case kPctType:
      *out = layout::Length::Pct(static_cast<float>(static_cast<Pct*>(value)->GetValue()));
      return true;
    case kStringType:
      if (static_cast<String*>(value)->GetValue() != "auto")
        return false;
      *out = layout::Length::Auto();
      return true;
    default:
      if (!NumberOf(value, &number))
        return false;
      *out = layout::Length::Px(static_cast<float>(number));
      return true;
  }
}

auto StringOf(Object* value) -> std::string {
  return value->GetType() == kStringType ? static_cast<String*>(value)->GetValue() : std::string{};
}

auto AlignOf(const std::string& name, layout::Align* out) -> bool {
  if (name == "start")
    *out = layout::Align::kStart;
  else if (name == "center")
    *out = layout::Align::kCenter;
  else if (name == "end")
    *out = layout::Align::kEnd;
  else if (name == "stretch")
    *out = layout::Align::kStretch;
  else
    return false;
  return true;
}

}  // namespace

auto LayoutPlan::PropertyOf(const std::string_view name) -> std::optional<layout::Property> {
  using P = layout::Property;
  static constexpr std::pair<std::string_view, P> kProperties[] = {
      {"width", P::kWidth},
      {"height", P::kHeight},
      {"min-width", P::kMinWidth},
      {"min-height", P::kMinHeight},
      {"max-width", P::kMaxWidth},
      {"max-height", P::kMaxHeight},
      {"basis", P::kBasis},
      {"padding", P::kPadding},
      {"margin", P::kMargin},
      {"gap", P::kGap},
      {"direction", P::kDirection},
      {"align", P::kAlign},
      {"align-self", P::kAlignSelf},
      {"justify", P::kJustify},
      {"wrap", P::kWrap},
      {"grow", P::kGrow},
      {"shrink", P::kShrink},
  };
  for (const auto& [candidate, property] : kProperties) {
    if (candidate == name)
      return property;
  }
  return std::nullopt;
}

auto LayoutPlan::Convert(dom::Node* node, layout::Style* style, const layout::NodeId id, std::string* error) -> bool {
  const auto tag = "#" + std::string(node->GetTag());
  for (const auto& property : node->GetProperties()) {
    if (property.def->event)
      continue;

    const std::string name(property.def->name);
    if (name == "size" && (node->IsText() || node->IsInput())) {
      double size = 0;
      if (!property.IsConstant() || !NumberOf(property.constant, &size)) {
        if (property.IsConstant() && property.constant->GetType() == kPxType) {
          font_sizes_[id] = static_cast<Px*>(property.constant)->GetValue();
          continue;
        }
        *error = tag + " 'size' has to be a constant for now: text is measured before the view runs";
        return false;
      }
      font_sizes_[id] = size;
      continue;
    }

    if (name == "font-family" && (node->IsText() || node->IsInput())) {
      // Like `size`, it has to be known when the text is measured, which is before the view runs.
      if (!property.IsConstant() || property.constant->GetType() != kStringType) {
        *error = tag + " 'font-family' has to be a constant string for now: text is measured before the view runs";
        return false;
      }
      font_families_[id] = StringOf(property.constant);
      continue;
    }

    // A line's `direction` and `length` say which way it runs: see `ApplyLine`. They aren't the flex layout's.
    if (node->IsLine() && (name == "direction" || name == "length"))
      continue;

    if (!PropertyOf(name))
      continue;

    // A value that's only known at run time is patched into the table before every layout; the table
    // starts with the default.
    if (!property.IsConstant())
      continue;

    const auto value = property.constant;
    const auto reject = [&]() {
      *error = tag + " '" + name + "' can't be laid out: it is " + value->ToString();
      return false;
    };
    layout::Length length{};
    double number = 0;

    if (name == "width" || name == "height" || name == "basis") {
      if (value->GetType() == kFrType) {
        // `1fr` is a share of the free space: it grows from nothing.
        style->grow = static_cast<float>(static_cast<Fr*>(value)->GetValue());
        style->basis = layout::Length::Px(0);
        continue;
      }
      if (!LengthOf(value, &length))
        return reject();
      (name == "width" ? style->width : name == "height" ? style->height : style->basis) = length;
    } else if (name == "min-width" || name == "min-height" || name == "max-width" || name == "max-height") {
      if (!LengthOf(value, &length))
        return reject();
      (name == "min-width"    ? style->min_width
       : name == "min-height" ? style->min_height
       : name == "max-width"  ? style->max_width
                              : style->max_height) = length;
    } else if (name == "padding") {
      if (!LengthOf(value, &length))
        return reject();
      style->padding = layout::Edges::All(length);
    } else if (name == "margin") {
      if (!LengthOf(value, &length))
        return reject();
      style->margin = layout::Edges::All(length);
    } else if (name == "gap") {
      if (!LengthOf(value, &length))
        return reject();
      style->gap = length;
    } else if (name == "grow" || name == "shrink") {
      if (!NumberOf(value, &number))
        return reject();
      (name == "grow" ? style->grow : style->shrink) = static_cast<float>(number);
    } else if (name == "direction") {
      const auto direction = StringOf(value);
      if (direction == "row")
        style->direction = layout::Direction::kRow;
      else if (direction == "column")
        style->direction = layout::Direction::kColumn;
      else if (direction == "row-reverse")
        style->direction = layout::Direction::kRowReverse;
      else if (direction == "column-reverse")
        style->direction = layout::Direction::kColumnReverse;
      else
        return reject();
    } else if (name == "align") {
      if (!AlignOf(StringOf(value), &style->align))
        return reject();
    } else if (name == "align-self") {
      if (!AlignOf(StringOf(value), &style->align_self))
        return reject();
    } else if (name == "justify") {
      const auto justify = StringOf(value);
      if (justify == "start")
        style->justify = layout::Justify::kStart;
      else if (justify == "center")
        style->justify = layout::Justify::kCenter;
      else if (justify == "end")
        style->justify = layout::Justify::kEnd;
      else if (justify == "space-between")
        style->justify = layout::Justify::kSpaceBetween;
      else if (justify == "space-around")
        style->justify = layout::Justify::kSpaceAround;
      else if (justify == "space-evenly")
        style->justify = layout::Justify::kSpaceEvenly;
      else
        return reject();
    } else if (name == "wrap") {
      if (value->GetType() != kBoolType)
        return reject();
      style->wrap = static_cast<Bool*>(value)->GetValue();
    }
  }
  return true;
}

// A line is a thin rectangle that runs along one axis: `direction: "horizontal"` (the default) makes it as tall as
// it is thick, and `"vertical"` as wide. `length` is how far it runs, and `width` or `height` on the other axis is
// how thick: 1px if it isn't said. What it paints is its box, so a line is drawn as any other box is.
auto LayoutPlan::ApplyLine(dom::Node* node, layout::Style* style, std::string* error) -> bool {
  auto vertical = false;
  if (const auto property = node->FindProperty("direction")) {
    if (!property->IsConstant() || property->constant->GetType() != kStringType) {
      *error =
          "#line 'direction' has to be a constant for now: it is \"horizontal\" or \"vertical\", and decides how the "
          "line is laid out";
      return false;
    }
    vertical = StringOf(property->constant) == "vertical";
  }

  auto& along = vertical ? style->height : style->width;
  auto& across = vertical ? style->width : style->height;
  if (const auto property = node->FindProperty("length")) {
    if (!property->IsConstant()) {
      *error = "#line 'length' has to be a constant for now: it is laid out before the view runs";
      return false;
    }
    const auto value = property->constant;
    layout::Length length{};
    if (value->GetType() == kFrType) {
      // `1fr` is a share of the free space: it grows from nothing.
      style->grow = static_cast<float>(static_cast<Fr*>(value)->GetValue());
      style->basis = layout::Length::Px(0);
    } else if (LengthOf(value, &length)) {
      along = length;
    } else {
      *error = "#line 'length' can't be laid out: it is " + value->ToString();
      return false;
    }
  }

  const auto thickness = vertical ? "width" : "height";
  if (across.IsAuto() && !node->HasProperty(thickness))
    across = layout::Length::Px(1);
  return true;
}

auto LayoutPlan::OptionsOf(dom::Node* node, std::vector<std::string>* options, std::string* error) -> bool {
  const auto property = node->FindProperty("options");
  if (!property || !property->expr) {
    *error = "#select needs 'options': the words in its menu, as in options: [\"Easy\", \"Hard\"]";
    return false;
  }

  const auto seq = property->expr->AsSeq();
  if (!seq) {
    *error =
        "#select 'options' has to be written out, as in [\"Easy\", \"Hard\"], for now: its menu is laid out before "
        "the view runs";
    return false;
  }

  for (const auto child : seq->GetChildren()) {
    const auto literal = child ? child->AsLiteral() : nullptr;
    if (!literal || !literal->GetValue() || literal->GetValue()->GetType() != kStringType) {
      *error =
          "#select 'options' has to be strings that are written out for now: its menu is laid out before the view "
          "runs";
      return false;
    }
    options->push_back(StringOf(literal->GetValue()));
  }
  return true;
}

auto LayoutPlan::Add(dom::Node* node, dom::Node* root, const layout::NodeId parent, std::string* error) -> bool {
  // a dynamic hole is a slot: a box-less node that the nodes it makes at run time go under
  if (node->IsDynamic()) {
    const auto id = static_cast<layout::NodeId>(nodes_.size());
    layout::Style style{};
    style.display = layout::Display::kContents;
    layout::AddNode(&nodes_, parent, style, false);
    ids_[node] = id;
    return true;
  }

  if (!node->IsElement())
    return true;

  const auto id = static_cast<layout::NodeId>(nodes_.size());
  layout::Style style{};
  style.display =
      node->IsFragment() && (node != root || template_) ? layout::Display::kContents : layout::Display::kFlex;
  // a stack's children are one over the next in its box
  if (node->IsStack())
    style.display = layout::Display::kStack;
  // a list goes down the page unless it says otherwise
  if (node->IsList())
    style.direction = layout::Direction::kColumn;
  if (!Convert(node, &style, id, error))
    return false;

  if (node->IsScroll()) {
    // The viewport is the box the node's own properties are about, and what it scrolls is a node in it: that is
    // laid out as large as its children want, never smaller, and it takes what makes the node a container. The
    // viewport's own direction is the content's, so that the content goes the way the node does.
    layout::Style content = style;
    content.width = layout::Length::Auto();
    content.height = layout::Length::Auto();
    content.min_width = content.min_height = content.max_width = content.max_height = layout::Length::Auto();
    content.basis = layout::Length::Auto();
    content.margin = layout::Edges{};
    content.grow = 0;
    content.shrink = 0;
    content.align_self = layout::Align::kAuto;
    content.overflow = layout::Overflow::kVisible;

    style.padding = layout::Edges{};
    style.gap = layout::Length::Px(0);
    style.align = layout::Align::kStretch;
    style.justify = layout::Justify::kStart;
    style.wrap = false;
    style.overflow = layout::Overflow::kScroll;

    layout::AddNode(&nodes_, parent, style, false);
    ids_[node] = id;
    layout::AddNode(&nodes_, id, content, false);
    for (const auto child : node->GetChildren()) {
      if (!Add(child, root, id + 1, error))
        return false;
    }
    return true;
  }

  if (node->IsLine() && !ApplyLine(node, &style, error))
    return false;

  if (node->IsProgress()) {
    // A progress bar is a row of two boxes: the part that is done, and the part that is left. They share the bar by
    // their `grow`, which is the value and what it lacks of 1: those are what the runtime patches (see
    // `DomLowering::VisitProgress`), and what is known now is here.
    style.direction = layout::Direction::kRow;
    style.align = layout::Align::kStretch;
    if (style.width.IsAuto() && style.basis.IsAuto() && style.grow == 0 && !node->HasProperty("width"))
      style.width = layout::Length::Px(kDefaultProgressWidth);
    if (style.height.IsAuto() && !node->HasProperty("height"))
      style.height = layout::Length::Px(kDefaultProgressHeight);

    double done = 0;
    if (const auto property = node->FindProperty("value"); property && property->IsConstant())
      NumberOf(property->constant, &done);

    layout::AddNode(&nodes_, parent, style, false);
    ids_[node] = id;
    layout::Style part{};
    part.display = layout::Display::kFlex;
    part.basis = layout::Length::Px(0);
    part.shrink = 0;
    part.grow = static_cast<float>(done);
    layout::AddNode(&nodes_, id, part, false);
    part.grow = static_cast<float>(1.0 - done);
    layout::AddNode(&nodes_, id, part, false);
    return true;
  }

  if (node->IsSelect()) {
    // A select is a header, a row of the label (which takes what the caret leaves) and the caret, with its menu hanging
    // from it: an overlay, a column of a row for each option. They are the nodes after the select, in this order: the
    // label, the caret, the menu, and then the rows. What the label and the rows say is set when the view runs.
    std::vector<std::string> options{};
    if (!OptionsOf(node, &options, error))
      return false;

    style.direction = layout::Direction::kRow;
    style.align = layout::Align::kCenter;
    if (style.width.IsAuto() && style.basis.IsAuto() && style.grow == 0 && !node->HasProperty("width"))
      style.width = layout::Length::Px(kDefaultSelectWidth);
    if (!node->HasProperty("padding"))
      style.padding = layout::Edges::All(layout::Length::Px(kSelectPadding));

    layout::AddNode(&nodes_, parent, style, false);
    ids_[node] = id;

    layout::Style label{};
    label.display = layout::Display::kFlex;
    label.grow = 1;
    layout::AddNode(&nodes_, id, label, true);
    layout::Style caret{};
    caret.display = layout::Display::kFlex;
    caret.shrink = 0;
    caret.margin.left = layout::Length::Px(kSelectPadding);
    layout::AddNode(&nodes_, id, caret, true);
    layout::Style menu{};
    menu.display = layout::Display::kOverlay;
    menu.direction = layout::Direction::kColumn;
    const auto menu_id = layout::AddNode(&nodes_, id, menu, false);
    for (size_t i = 0; i < options.size(); i++) {
      layout::Style row{};
      row.display = layout::Display::kFlex;
      row.padding = layout::Edges::All(layout::Length::Px(kSelectPadding));
      layout::AddNode(&nodes_, menu_id, row, true);
    }

    // all of its text is the same: the size and the family that the select was given
    double size = kDefaultFontSize;
    if (const auto property = node->FindProperty("size"); property && property->IsConstant()) {
      if (property->constant->GetType() == kPxType)
        size = static_cast<Px*>(property->constant)->GetValue();
      else
        NumberOf(property->constant, &size);
    }
    std::string family{};
    if (const auto property = node->FindProperty("font-family");
        property && property->IsConstant() && property->constant->GetType() == kStringType)
      family = StringOf(property->constant);
    for (size_t i = 0; i < options.size() + 3; i++) {
      font_sizes_[id + 1 + i] = size;
      if (!family.empty())
        font_families_[id + 1 + i] = family;
    }
    return true;
  }

  if (node->IsSlider()) {
    // A slider is a row of three: the part of the track that is done, the thumb, and the part that is left. The
    // two parts share what the thumb leaves by their `grow`, the value and what it lacks of 1, which the runtime
    // patches (see `DomLowering::VisitSlider`); what is known now is here.
    style.direction = layout::Direction::kRow;
    style.align = layout::Align::kCenter;
    if (style.width.IsAuto() && style.basis.IsAuto() && style.grow == 0 && !node->HasProperty("width"))
      style.width = layout::Length::Px(kDefaultSliderWidth);
    if (style.height.IsAuto() && !node->HasProperty("height"))
      style.height = layout::Length::Px(kSliderThumb);

    double done = 0;
    if (const auto property = node->FindProperty("value"); property && property->IsConstant())
      NumberOf(property->constant, &done);

    layout::AddNode(&nodes_, parent, style, false);
    ids_[node] = id;
    layout::Style part{};
    part.display = layout::Display::kFlex;
    part.basis = layout::Length::Px(0);
    part.shrink = 0;
    part.height = layout::Length::Px(kSliderTrack);
    part.grow = static_cast<float>(done);
    layout::AddNode(&nodes_, id, part, false);
    layout::Style thumb{};
    thumb.display = layout::Display::kFlex;
    thumb.width = layout::Length::Px(kSliderThumb);
    thumb.height = layout::Length::Px(kSliderThumb);
    thumb.shrink = 0;
    layout::AddNode(&nodes_, id, thumb, false);
    part.grow = static_cast<float>(1.0 - done);
    layout::AddNode(&nodes_, id, part, false);
    return true;
  }

  if (node->IsToggle()) {
    // A checkbox is a box with its mark in it, as large as the box leaves room for. The mark is always laid out; what
    // the value says is whether it is painted (see `DomLowering::DrawToggle`).
    style.direction = layout::Direction::kRow;
    style.align = layout::Align::kStretch;
    if (style.width.IsAuto() && style.basis.IsAuto() && style.grow == 0 && !node->HasProperty("width"))
      style.width = layout::Length::Px(kDefaultToggleSize);
    if (style.height.IsAuto() && !node->HasProperty("height"))
      style.height = layout::Length::Px(kDefaultToggleSize);
    if (!node->HasProperty("padding"))
      style.padding = layout::Edges::All(layout::Length::Px(kDefaultTogglePadding));

    layout::AddNode(&nodes_, parent, style, false);
    ids_[node] = id;
    layout::Style mark{};
    mark.display = layout::Display::kFlex;
    mark.grow = 1;
    layout::AddNode(&nodes_, id, mark, false);
    return true;
  }

  if (node->IsInput()) {
    // One line, as wide as it is told to be: the text in it doesn't decide that, so it has a width of its own
    // unless it grows or is given one, and room around the text unless it is given padding.
    style.single_line = true;
    if (style.width.IsAuto() && style.basis.IsAuto() && style.grow == 0 && !node->HasProperty("width"))
      style.width = layout::Length::Px(kDefaultInputWidth);
    if (!node->HasProperty("padding"))
      style.padding = layout::Edges::All(layout::Length::Px(kDefaultInputPadding));
  }
  layout::AddNode(&nodes_, parent, style, node->IsText() || node->IsInput());
  ids_[node] = id;
  for (const auto child : node->GetChildren()) {
    if (!Add(child, root, id, error))
      return false;
  }
  return true;
}

auto LayoutPlan::Build(dom::Node* root, std::string* error) -> std::shared_ptr<LayoutPlan> {
  std::shared_ptr<LayoutPlan> plan(new LayoutPlan(next_index++));
  if (!plan->Add(root, root, layout::kNoNode, error))
    return nullptr;
  return plan;
}

auto LayoutPlan::BuildTemplate(dom::Node* root, std::string* error) -> std::shared_ptr<LayoutPlan> {
  std::shared_ptr<LayoutPlan> plan(new LayoutPlan(next_index++));
  plan->template_ = true;
  if (!plan->Add(root, root, layout::kNoNode, error))
    return nullptr;
  return plan;
}

auto LayoutPlan::GetBytes() const -> std::vector<uint8_t> {
  std::vector<uint8_t> bytes(nodes_.size() * sizeof(layout::Node), 0);
  if (!nodes_.empty())
    std::memcpy(bytes.data(), nodes_.data(), bytes.size());
  return bytes;
}
}  // namespace kura
