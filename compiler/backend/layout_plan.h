#ifndef KURA_BACKEND_LAYOUT_PLAN_H
#define KURA_BACKEND_LAYOUT_PLAN_H

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "compiler/dom/node.h"
#include "layout/layout.h"

namespace kura {
// The layout of one DOM tree, worked out at compile time as far as it can be: every element gets a node
// id (its pre-order index) and a row in a table of layout nodes, built from the properties that are
// constant. The table is emitted as constant data; the runtime copies it and runs the layout kernel
// over it (see runtime_layout.cc), so what is left for run time is only what depends on run time: the
// size of the viewport and the size of the text.
//
// `#fragment`s are in the table too, as `display: contents` nodes, so ids stay one-to-one with
// elements. So is each dynamic hole (`for`/`if`/`match`), as a `display: contents` slot: what the hole
// makes when the view runs are instances of other plans (templates), which the runtime puts under the
// slot before it lays the tree out, so they take part in this tree's layout. Bind nodes are not in the table.
class LayoutPlan {
 private:
  uint64_t index_;
  std::vector<layout::Node> nodes_{};
  std::unordered_map<const dom::Node*, layout::NodeId> ids_{};
  std::unordered_map<layout::NodeId, double> font_sizes_{};
  std::unordered_map<layout::NodeId, std::string> font_families_{};

  explicit LayoutPlan(const uint64_t index) :
    index_(index) {}

  bool template_ = false;

  auto Add(dom::Node* node, dom::Node* root, layout::NodeId parent, std::string* error) -> bool;
  auto Convert(dom::Node* node, layout::Style* style, layout::NodeId id, std::string* error) -> bool;
  static auto ApplyLine(dom::Node* node, layout::Style* style, std::string* error) -> bool;

 public:
  // The words of a #select's `options`, which are written out in its source: its menu has a row for each, and they are
  // laid out before the view runs.
  static auto OptionsOf(dom::Node* node, std::vector<std::string>* options, std::string* error) -> bool;

 private:
 public:
  static constexpr double kDefaultFontSize = 16.0;
  // What an input is when it isn't told: 200px wide, with 4px around its text.
  static constexpr float kDefaultInputWidth = 200.0f;
  static constexpr float kDefaultInputPadding = 4.0f;
  // What a progress bar is when it isn't told: 200px by 8px.
  static constexpr float kDefaultProgressWidth = 200.0f;
  static constexpr float kDefaultProgressHeight = 8.0f;
  // What a checkbox is when it isn't told: 16px square, with 3px between its edge and its mark.
  static constexpr float kDefaultToggleSize = 16.0f;
  static constexpr float kDefaultTogglePadding = 3.0f;
  // What a slider is when it isn't told: 200px wide, with a 16px thumb on a 4px track. The thumb is half of
  // `rt::kSliderInset` on each side of its middle, which is how the runtime tells where along the slider a pointer is.
  static constexpr float kDefaultSliderWidth = 200.0f;
  static constexpr float kSliderThumb = 16.0f;
  static constexpr float kSliderTrack = 4.0f;
  // What a select is when it isn't told: 160px wide, with 6px between the edges of its header and of each row and what
  // is in them. Its menu has the row for each option after the header, the caret and the menu: see `Add`.
  static constexpr float kDefaultSelectWidth = 160.0f;
  static constexpr float kSelectPadding = 6.0f;

  // Builds the plan for the tree under `root`. Returns null, and says why in `error`, when a layout
  // property can't be made into a constant.
  // The layout property a DOM property is, if it is one: `width`, `gap`, `justify`...
  static auto PropertyOf(std::string_view name) -> std::optional<layout::Property>;

  static auto Build(dom::Node* root, std::string* error) -> std::shared_ptr<LayoutPlan>;

  // The plan of what a dynamic hole makes once. It is never laid out on its own: the runtime puts a copy of it
  // under the hole's slot in the plan that holds the hole. A `#fragment` at its root takes no box, like any other.
  static auto BuildTemplate(dom::Node* root, std::string* error) -> std::shared_ptr<LayoutPlan>;

  // A number that's unique to this plan in the process: it names the plan's table in generated code.
  inline auto GetIndex() const -> uint64_t {
    return index_;
  }

  inline auto GetNumberOfNodes() const -> uint64_t {
    return nodes_.size();
  }

  inline auto GetNodes() const -> const std::vector<layout::Node>& {
    return nodes_;
  }

  // The table as the bytes that go into the generated code.
  auto GetBytes() const -> std::vector<uint8_t>;

  inline auto FindId(const dom::Node* node) const -> std::optional<layout::NodeId> {
    const auto it = ids_.find(node);
    return it == ids_.end() ? std::nullopt : std::optional<layout::NodeId>(it->second);
  }

  // The `font-family` of a text, or empty for the default font.
  inline auto GetFontFamily(const layout::NodeId id) const -> const std::string& {
    static const std::string kNone{};
    const auto it = font_families_.find(id);
    return it == font_families_.end() ? kNone : it->second;
  }

  inline auto GetFontSize(const layout::NodeId id) const -> double {
    const auto it = font_sizes_.find(id);
    return it == font_sizes_.end() ? kDefaultFontSize : it->second;
  }
};
}  // namespace kura

#endif  // KURA_BACKEND_LAYOUT_PLAN_H
