#include "compiler/backend/dom_lowering.h"

#include "compiler/backend/node_visitor.h"
#include "compiler/backend/runtime_abi.h"
#include "runtime/color.h"
#include "runtime/object.h"
#include "runtime/type_id.h"

namespace kura {
auto DomLowering::Fail(const std::string& message) -> bool {
  host_->Fail(message);
  return false;
}

void DomLowering::EmitRenderCall(Definition* defn) {
#ifdef KURA_DEBUG
  host_->Emit(CheckRendererStatusInstr::New(host_->Bind(defn)));
#else
  host_->Emit(defn);
#endif  // KURA_DEBUG
}

auto DomLowering::ResolveProperties(dom::Node* node, Resolved* resolved) -> bool {
  for (const auto& property : node->GetProperties()) {
    // An event's value is a Message, evaluated like any other property's (`on-click: Increment` builds
    // `Increment`), and handed to the runtime where the node is drawn: see EmitEvents.
    if (property.IsConstant())
      continue;

    // `on-input: Typed` names the variant that the typed text goes in, so it has no payload here: the runtime gives
    // it one every time the text changes.
    Value* value = nullptr;
    const auto variant = (property.def->name == "on-input" || property.def->name == "on-change") && property.expr
                           ? property.expr->AsVariant()
                           : nullptr;
    if (variant && !variant->HasPayload())
      value = host_->Bind(NewVariantInstr::NewOpen(variant->GetVariantName()));
    else
      value = host_->Eval(property.expr);
    if (!value)
      return false;

    host_->GetOwner()->AddPropertyConstraint(
        value, property.def, "#" + std::string(node->GetTag()) + " '" + std::string(property.def->name) + "'");
    (*resolved)[property.def] = value;
  }
  return true;
}

// The layout properties whose value is only known at run time are patched into the layout's table every
// frame. The runtime only lays out again if one of them actually changed.
void DomLowering::EmitLayoutProperties(dom::Node* node, const Resolved& resolved) {
  const auto id = plan_->FindId(node);
  if (!id || drawing_hole_)
    return;
  // A scroll container is a viewport and the content in it (the next node): what makes it a container is the
  // content's, and what the viewport has is what makes it a box. The direction is both's.
  const auto scrolls = node->IsScroll() || node->IsList();
  for (const auto& [def, value] : resolved) {
    const auto property = LayoutPlan::PropertyOf(def->name);
    if (!property)
      continue;

    const std::string_view name = def->name;
    const auto container = name == "padding" || name == "gap" || name == "align" || name == "justify" || name == "wrap";
    if (scrolls && (container || name == "direction"))
      host_->Emit(LayoutSetPropertyInstr::New(plan_, *id + 1, *property, value));
    if (!scrolls || !container)
      host_->Emit(LayoutSetPropertyInstr::New(plan_, *id, *property, value));
  }
}

auto DomLowering::EmitPassRange(const size_t begin, const size_t end) -> bool {
  if (pass_ == PaintPass::kAll || pass_ == PaintPass::kBoxesOnly) {
    for (size_t i = begin; i < end; i++) {
      const auto& op = ops_[i];
      if (op.node->IsButton()) {
        if (!DrawButton(op.node))
          return false;
      } else if (op.node->IsBlock()) {
        if (!DrawBlock(op.node))
          return false;
      } else if (op.node->IsView()) {
        if (!DrawView(op.node))
          return false;
      } else if (op.node->IsLine()) {
        if (!DrawLine(*op.node))
          return false;
      } else if (op.node->IsInput()) {
        if (!DrawInputBox(op.node))
          return false;
      } else if (op.node->IsImage()) {
        if (!DrawImage(op.node))
          return false;
      } else if (op.node->IsList()) {
        if (!DrawBlock(op.node))
          return false;
      } else if (op.node->IsProgress()) {
        if (!DrawProgress(op.node))
          return false;
      } else if (op.node->IsToggle()) {
        if (!DrawToggle(op.node))
          return false;
      } else if (op.node->IsStack()) {
        if (!DrawBlock(op.node))
          return false;
      } else if (op.node->IsSlider()) {
        if (!DrawSlider(op.node))
          return false;
      } else if (op.node->IsSelect()) {
        if (!DrawSelect(op))
          return false;
      }
    }
  }

  // 2. Text (all labels in this clip section emit together)
  if (pass_ == PaintPass::kAll || pass_ == PaintPass::kTextOnly) {
    for (size_t i = begin; i < end; i++) {
      const auto& op = ops_[i];
      if (op.node->IsText()) {
        if (!DrawText(op))
          return false;
      } else if (op.node->IsInput()) {
        if (!DrawInputText(op))
          return false;
      }
    }
  }

  // 3. Dynamic holes (`for`, `if`, `match`)
  if (pass_ == PaintPass::kAll) {
    for (size_t i = begin; i < end; i++) {
      const auto& op = ops_[i];
      if (op.node->IsDynamic()) {
        if (!RunHole(op.node, true))
          return false;
      }
    }
  }

  return true;
}

auto DomLowering::Lower(dom::Node* root) -> bool {
  const auto owner = host_->GetOwner();
  // when this tree is what a hole makes, where: the hole's own scope must not reach what is lowered in here
  const auto hole = owner->hole_;
  hole_ = hole;
  struct Restore {
    FlowGraphBuilder* owner;
    const FlowGraphBuilder::HoleScope* hole;
    ~Restore() {
      owner->hole_ = hole;
    }
  } restore{owner, hole};
  owner->hole_ = nullptr;

  std::string error{};
  plan_ = hole ? LayoutPlan::BuildTemplate(root, &error) : LayoutPlan::Build(root, &error);
  if (!plan_)
    return Fail(error);

  if (hole) {
    drawing_hole_ = hole->draw;
    pass_ = hole->pass == 1 ? PaintPass::kBoxesOnly : hole->pass == 2 ? PaintPass::kTextOnly : PaintPass::kAll;
    if (hole->clip)
      clip_stack_.push_back(hole->clip);
    host_->Emit(LayoutSlotInstanceInstr::New(hole->plan, hole->slot, plan_));
  }

  if (!root->Accept(this))
    return false;

  if (hole && !hole->draw)
    return true;

  if (!hole)
    host_->Emit(LayoutRunInstr::New(plan_));

  // Flush each clip section in pass order (Boxes -> Text -> Holes)
  size_t section_start = 0;
  for (size_t i = 0; i < ops_.size(); i++) {
    const auto& op = ops_[i];
    // Each layer of a stack is painted whole, boxes and then text, before the next: a later layer is over the text of
    // an earlier one, which it wouldn't be if all the boxes came first.
    if (op.layer) {
      if (!EmitPassRange(section_start, i))
        return false;
      section_start = i + 1;
      continue;
    }
    if (op.node->IsScroll() || op.node->IsClip()) {
      if (!EmitPassRange(section_start, i))
        return false;
      if (!DrawScroll(op))
        return false;
      section_start = i + 1;
    }
  }

  const auto painted = drawing_hole_ && CurrentClip() != nullptr ? EmitClippedHoleBody(root, section_start, ops_.size())
                                                                 : EmitPassRange(section_start, ops_.size());
  if (!painted)
    return false;

  // a menu that is open is over everything: it is drawn after all of it, outside of the clips it is in
  if (pass_ == PaintPass::kAll) {
    for (const auto& overlay : overlays_) {
      if (!overlay())
        return false;
    }
  }
  return true;
}

auto DomLowering::EmitClippedHoleBody(dom::Node* root, const size_t begin, const size_t end) -> bool {
  dom::Node* target_node = (begin < end && ops_[begin].node) ? ops_[begin].node : root;
  Value* item_rect = BoxOf(target_node);
  if (!item_rect)
    return false;

  Value* visible = host_->Bind(RectIntersectsInstr::New(item_rect, CurrentClip()));

  const auto owner = host_->GetOwner();
  auto* then_entry = owner->NewTarget("clip.draw");
  auto* else_entry = owner->NewTarget("clip.skip");
  auto* join_entry = owner->NewJoin("clip.join");

  owner->Terminate(BranchInstr::New(visible, then_entry, else_entry, join_entry));

  // Then branch: item intersects the scroll clip rect -> emit draw calls
  owner->Enter(then_entry);
  if (!EmitPassRange(begin, end))
    return false;
  if (!owner->IsClosed())
    owner->Terminate(GotoInstr::New(join_entry));

  // Else branch: offscreen -> skip draw calls completely
  owner->Enter(else_entry);
  if (hole_ && hole_->monotonic_forward && hole_->exit != nullptr) {
    // axis = 1 for vertical column list (`item.y > clip.y + clip.height`), 0 for horizontal row
    Value* past_end = host_->Bind(RectPastClipInstr::New(item_rect, CurrentClip()));
    auto* break_entry = owner->NewTarget("clip.break");
    auto* cont_entry = owner->NewTarget("clip.continue");

    owner->Terminate(BranchInstr::New(past_end, break_entry, cont_entry, nullptr));

    // Past bottom/right of viewport -> jump directly out of the `for` loop!
    owner->Enter(break_entry);
    owner->Terminate(GotoInstr::New(hole_->exit));

    // Before top/left of viewport -> skip this item and keep scanning
    owner->Enter(cont_entry);
    owner->Terminate(GotoInstr::New(join_entry));
  } else {
    owner->Terminate(GotoInstr::New(join_entry));
  }

  // Continue lowering at the join block (graph_->Finalize() wires predecessor/successor edges)
  owner->Enter(join_entry);
  return true;
}

auto DomLowering::VisitImage(dom::Node* node) -> bool {
  if (!ResolveProperties(node, &resolved_[node]))
    return false;

  EmitLayoutProperties(node, resolved_[node]);
  ops_.push_back(Op{node, nullptr});
  return true;
}

auto DomLowering::VisitNode(dom::Node* node) -> bool {
  if (!ResolveProperties(node, &resolved_[node]))
    return false;

  EmitLayoutProperties(node, resolved_[node]);
  return VisitChildren(node);
}

auto DomLowering::VisitLine(dom::Node* node) -> bool {
  auto& resolved = resolved_[node];
  if (!ResolveProperties(node, &resolved))
    return false;

  EmitLayoutProperties(node, resolved);
  ops_.push_back(Op{node, nullptr, true});
  return true;
}

auto DomLowering::VisitBlock(dom::Node* node) -> bool {
  if (!ResolveProperties(node, &resolved_[node]))
    return false;

  EmitLayoutProperties(node, resolved_[node]);
  ops_.push_back(Op{node, nullptr});
  return VisitChildren(node);
}

auto DomLowering::VisitView(dom::Node* node) -> bool {
  if (!ResolveProperties(node, &resolved_[node]))
    return false;

  EmitLayoutProperties(node, resolved_[node]);
  ops_.push_back(Op{node, nullptr});
  return VisitChildren(node);
}

auto DomLowering::VisitScrollable(dom::Node* node) -> bool {
  if (!ResolveProperties(node, &resolved_[node]))
    return false;

  EmitLayoutProperties(node, resolved_[node]);
  ops_.push_back(Op{node, nullptr, false});
  if (!VisitChildren(node))
    return false;
  ops_.push_back(Op{node, nullptr, true});
  return true;
}

auto DomLowering::VisitScroll(dom::Node* node) -> bool {
  return VisitScrollable(node);
}

// A clip is a container that cuts off what is in it at its box, and does nothing else: it doesn't scroll. It is
// bracketed like a scroll container, and drawn like one (see DrawScroll), so it takes what a scroll's clip does.
auto DomLowering::VisitClip(dom::Node* node) -> bool {
  return VisitScrollable(node);
}

// A progress bar's value is what its two parts share the bar by, and it can change with every frame: the part that is
// done grows by the value, and the part that is left by what it lacks of 1. The sizes of the parts are patched into the
// layout as any other layout property is, and what is painted is their boxes (see DrawProgress).
auto DomLowering::VisitProgress(dom::Node* node) -> bool {
  auto& resolved = resolved_[node];
  if (!ResolveProperties(node, &resolved))
    return false;

  EmitLayoutProperties(node, resolved);
  const auto id = plan_->FindId(node);
  const auto grow = LayoutPlan::PropertyOf("grow");
  if (id && grow && !drawing_hole_) {
    Value* done = ResolvePropertyByName(node, "value", resolved);
    if (!done)
      done = host_->Bind(ConstantInstr::New(Float::New(0.0)));
    Value* one = host_->Bind(ConstantInstr::New(Float::New(1.0)));
    Value* left = host_->Bind(BinaryOpInstr::NewSubtract(one, done));
    host_->Emit(LayoutSetPropertyInstr::New(plan_, *id + 1, *grow, done));
    host_->Emit(LayoutSetPropertyInstr::New(plan_, *id + 2, *grow, left));
  }

  ops_.push_back(Op{node, nullptr});
  return true;
}

// A checkbox is a box, and a mark in it that is there when `value` is true. It keeps nothing of its own: what it shows
// is the view's `value`, and a click on it is the Message of its `on-click`, which changes the model that `value` is
// read from. A switch, or any other look, is drawn from the same two things, with `#image`s and the model's state.
auto DomLowering::VisitToggle(dom::Node* node) -> bool {
  if (!ResolveProperties(node, &resolved_[node]))
    return false;

  EmitLayoutProperties(node, resolved_[node]);
  ops_.push_back(Op{node, nullptr});
  return true;
}

// A slider's value is shared out as a progress bar's is, by the `grow` of the two parts of its track either side of the
// thumb. What it keeps is nothing: the value is the view's, and a press or a move on it is the Message of `on-change`,
// with where along the slider it was as its payload, which `update` makes the next `value` from.
auto DomLowering::VisitSlider(dom::Node* node) -> bool {
  auto& resolved = resolved_[node];
  if (!ResolveProperties(node, &resolved))
    return false;

  EmitLayoutProperties(node, resolved);
  const auto id = plan_->FindId(node);
  const auto grow = LayoutPlan::PropertyOf("grow");
  if (id && grow && !drawing_hole_) {
    Value* done = ResolvePropertyByName(node, "value", resolved);
    if (!done)
      done = host_->Bind(ConstantInstr::New(Float::New(0.0)));
    Value* one = host_->Bind(ConstantInstr::New(Float::New(1.0)));
    Value* left = host_->Bind(BinaryOpInstr::NewSubtract(one, done));
    host_->Emit(LayoutSetPropertyInstr::New(plan_, *id + 1, *grow, done));
    host_->Emit(LayoutSetPropertyInstr::New(plan_, *id + 3, *grow, left));
  }

  ops_.push_back(Op{node, nullptr});
  return true;
}

// A stack is a block whose children are layers: see `Op::layer`.
auto DomLowering::VisitStack(dom::Node* node) -> bool {
  if (!ResolveProperties(node, &resolved_[node]))
    return false;

  EmitLayoutProperties(node, resolved_[node]);
  ops_.push_back(Op{node, nullptr});
  for (const auto child : node->GetChildren()) {
    ops_.push_back(Op{node, nullptr, false, true});
    if (!child->Accept(this))
      return false;
  }
  return true;
}

auto DomLowering::VisitList(dom::Node* node) -> bool {
  if (!ResolveProperties(node, &resolved_[node]))
    return false;

  EmitLayoutProperties(node, resolved_[node]);
  ops_.push_back(Op{node, nullptr});
  return VisitChildren(node);
}

auto DomLowering::VisitButton(dom::Node* node) -> bool {
  if (!ResolveProperties(node, &resolved_[node]))
    return false;

  EmitLayoutProperties(node, resolved_[node]);
  ops_.push_back(Op{node, nullptr});
  return VisitChildren(node);
}

auto DomLowering::ResolvePropertyByName(dom::Node* node, const std::string name, Resolved& resolved) -> Value* {
  Value* value = nullptr;
  if (const auto property = node->FindProperty(name)) {
    if (property->IsConstant()) {
      value = host_->Bind(ConstantInstr::New(property->constant));
    } else {
      value = resolved[property->def];
    }
  }

  return value;
}

auto DomLowering::VisitText(dom::Node* node) -> bool {
  auto& resolved = resolved_[node];
  if (!ResolveProperties(node, &resolved))
    return false;

  EmitLayoutProperties(node, resolved);
  auto value = ResolvePropertyByName(node, "value", resolved);
  if (!value)
    value = host_->Bind(ConstantInstr::New(String::New("")));

  // Layout needs to know how big the text is going to be, so it has to be told before it runs.
  const auto id = plan_->FindId(node);
  if (id && !drawing_hole_)
    host_->Emit(LayoutSetTextInstr::New(plan_, *id, value, plan_->GetFontSize(*id), plan_->GetFontFamily(*id)));

  ops_.push_back(Op{node, value});
  return true;
}

// An input is a box, painted with the boxes, and its text, painted with the text over every box in the clip. Its
// value is what layout makes room for, as a text's is, and what the view says it is.
auto DomLowering::VisitInput(dom::Node* node) -> bool {
  auto& resolved = resolved_[node];
  if (!ResolveProperties(node, &resolved))
    return false;

  EmitLayoutProperties(node, resolved);
  auto value = ResolvePropertyByName(node, "value", resolved);
  if (!value)
    value = host_->Bind(ConstantInstr::New(String::New("")));

  const auto id = plan_->FindId(node);
  if (id && !drawing_hole_)
    host_->Emit(LayoutSetTextInstr::New(plan_, *id, value, plan_->GetFontSize(*id), plan_->GetFontFamily(*id)));

  ops_.push_back(Op{node, value});
  return true;
}

auto DomLowering::VisitDynamic(dom::Node* node) -> bool {
  ops_.push_back(Op{node, nullptr});
  // its instances are made now, before the layout; when they are drawn, they are there already
  if (drawing_hole_)
    return true;
  return RunHole(node, false);
}

auto DomLowering::VisitBind(dom::Node* node) -> bool {
  return host_->EvalForEffect(node->GetExpr());
}

auto DomLowering::BoxOf(dom::Node* node) -> Value* {
  const auto id = plan_->FindId(node);
  if (!id) {
    Fail("internal error: #" + std::string(node->GetTag()) + " has no place in the layout");
    return nullptr;
  }

  return host_->Bind(LayoutRectInstr::New(plan_, *id));
}

// What a click on the node means. The runtime keeps the node's box for the frame, with the Message, and the host
// looks up where a click landed. Nodes are drawn parents first, so the last box to hold a point is the topmost.
void DomLowering::EmitEvents(dom::Node* node) {
  const auto id = plan_->FindId(node);
  if (!id)
    return;
  const auto& resolved = resolved_[node];
  auto scroll_message = false;
  for (const auto& property : node->GetProperties()) {
    if (!property.def->event)
      continue;

    const std::string_view name = property.def->name;
    const auto kind = name == "on-click"                      ? rt::kEventClick
                    : name == "on-scroll"                     ? rt::kEventScroll
                    : name == "on-change" && node->IsSlider() ? rt::kEventSlide
                                                              : 0;
    if (kind == 0)
      continue;

    if (const auto it = resolved.find(property.def); it != resolved.end()) {
      host_->Emit(RegisterEventInstr::New(plan_, *id, kind, it->second));
      scroll_message |= kind == rt::kEventScroll;
    }
  }

  // a container scrolls with or without a Message for it
  if ((node->IsScroll() || node->IsList()) && !scroll_message)
    host_->Emit(RegisterEventInstr::New(plan_, *id, rt::kEventScroll, host_->Bind(ConstantInstr::New(None::Get()))));

  EmitTooltip(node);
}

// A node's `tooltip` is a place where the pointer has to be for it to show, the node's box with the text as what
// it means: the runtime keeps the places of a frame, and draws the one the pointer is over when the frame ends.
void DomLowering::EmitTooltip(dom::Node* node) {
  const auto id = plan_->FindId(node);
  if (!id)
    return;
  if (const auto text = ResolvePropertyByName(node, "tooltip", resolved_[node]))
    host_->Emit(RegisterEventInstr::New(plan_, *id, rt::kEventTooltip, text));
}

// Paints the box of a node: its `fill`, and what makes it more than a rectangle, which is `border-width`,
// `border-color`, `radius` and `opacity`. A box with none of those is the plain rectangle it always was. A box that
// isn't `always` painted, because it has no color of its own, paints nothing without them.
//
// A border takes its width and color from what the node says, and where only one is said: a color alone is a
// 1px border, and a width alone is black.
auto DomLowering::EmitBox(dom::Node* node, const bool always, Value* rect) -> bool {
  auto& resolved = resolved_[node];
  Value* fill = ResolvePropertyByName(node, "fill", resolved);
  Value* border_color = ResolvePropertyByName(node, "border-color", resolved);
  Value* border_width = ResolvePropertyByName(node, "border-width", resolved);
  Value* radius = ResolvePropertyByName(node, "radius", resolved);
  Value* opacity = ResolvePropertyByName(node, "opacity", resolved);
  const auto constant = [this](Object* value) {
    return host_->Bind(ConstantInstr::New(value));
  };

  if (!border_color && !border_width && !radius && !opacity) {
    if (!fill && !always)
      return true;
    if (!rect && !(rect = BoxOf(node)))
      return false;

    EmitRenderCall(FillRectInstr::New(rect, fill ? fill : constant(RgbaColor::New({0.0f, 0.0f, 0.0f, 0.0f}))));
    return true;
  }

  // Line 368:
  if (border_width && !border_color)
    border_color = constant(RgbaColor::New({0.0f, 0.0f, 0.0f, 1.0f}));
  if (border_color && !border_width)
    border_width = constant(Float::New(1.0));
  if (!rect && !(rect = BoxOf(node)))
    return false;
  EmitRenderCall(PaintBoxInstr::New(rect, fill ? fill : constant(RgbaColor::New({0.0f, 0.0f, 0.0f, 0.0f})),
                                    border_color ? border_color : constant(RgbaColor::New({0.0f, 0.0f, 0.0f, 0.0f})),
                                    border_width ? border_width : constant(Float::New(0.0)),
                                    radius ? radius : constant(Float::New(0.0)),
                                    opacity ? opacity : constant(Float::New(1.0))));
  return true;
}

auto DomLowering::DrawBlock(dom::Node* node) -> bool {
  if (!EmitBox(node, false))
    return false;
  EmitEvents(node);
  return true;
}

// The View is the window: it paints its `fill` over all of it, if it has one, and takes the clicks nothing in it does.
auto DomLowering::DrawView(dom::Node* node) -> bool {
  if (!EmitBox(node, false))
    return false;
  EmitEvents(node);
  return true;
}

// A line is a box that is thin along one axis (see LayoutPlan::ApplyLine), so it is painted as one: its `fill` is its
// color, and it takes `radius` and `opacity` as every box does.
auto DomLowering::DrawLine(dom::Node& node) -> bool {
  if (!EmitBox(&node, false))
    return false;

  EmitEvents(&node);
  return true;
}

// The bar is its box, and the part of it that is done is painted over it, in `color`, in the same corners.
auto DomLowering::DrawProgress(dom::Node* node) -> bool {
  const auto id = plan_->FindId(node);
  if (!id)
    return Fail("internal error: #progress has no place in the layout");

  if (!EmitBox(node, false))
    return false;

  auto& resolved = resolved_[node];
  const auto constant = [this](Object* value) {
    return host_->Bind(ConstantInstr::New(value));
  };
  Value* color = ResolvePropertyByName(node, "color", resolved);
  if (!color)
    color = constant(RgbaColor::New({0.0f, 0.0f, 0.0f, 1.0f}));

  Value* done = host_->Bind(LayoutRectInstr::New(plan_, *id + 1));
  Value* radius = ResolvePropertyByName(node, "radius", resolved);
  Value* opacity = ResolvePropertyByName(node, "opacity", resolved);
  if (!radius && !opacity) {
    EmitRenderCall(FillRectInstr::New(done, color));
  } else {
    EmitRenderCall(PaintBoxInstr::New(done, color, constant(RgbaColor::New({0.0f, 0.0f, 0.0f, 0.0f})),
                                      constant(Float::New(0.0)), radius ? radius : constant(Float::New(0.0)),
                                      opacity ? opacity : constant(Float::New(1.0))));
  }

  EmitEvents(node);
  return true;
}

// The box has a border unless it says otherwise (1px, black, with its corners a little round), so that a checkbox
// that is not checked is still there. The mark is painted over it, only when `value` is true: the one thing that the
// draw depends on is a branch, the one that the draws of a clipped item are skipped by.
auto DomLowering::DrawToggle(dom::Node* node) -> bool {
  const auto id = plan_->FindId(node);
  if (!id)
    return Fail("internal error: #toggle has no place in the layout");

  auto& resolved = resolved_[node];
  const auto constant = [this](Object* value) {
    return host_->Bind(ConstantInstr::New(value));
  };
  const auto or_else = [&](const char* name, Object* fallback) {
    Value* value = ResolvePropertyByName(node, name, resolved);
    return value ? value : constant(fallback);
  };

  Value* rect = BoxOf(node);
  if (!rect)
    return false;

  Value* fill = or_else("fill", RgbaColor::New({0.0f, 0.0f, 0.0f, 0.0f}));
  Value* border_color = or_else("border-color", RgbaColor::New({0.0f, 0.0f, 0.0f, 1.0f}));
  Value* border_width = or_else("border-width", Float::New(1.0));
  Value* radius = or_else("radius", Float::New(2.0));
  Value* opacity = or_else("opacity", Float::New(1.0));
  EmitRenderCall(PaintBoxInstr::New(rect, fill, border_color, border_width, radius, opacity));
  EmitEvents(node);

  Value* checked = or_else("value", Bool::False());
  Value* color = or_else("color", RgbaColor::New({0.0f, 0.0f, 0.0f, 1.0f}));
  const auto owner = host_->GetOwner();
  auto* then_entry = owner->NewTarget("toggle.checked");
  auto* else_entry = owner->NewTarget("toggle.unchecked");
  auto* join_entry = owner->NewJoin("toggle.join");
  owner->Terminate(BranchInstr::New(checked, then_entry, else_entry, join_entry));

  owner->Enter(then_entry);
  Value* mark = host_->Bind(LayoutRectInstr::New(plan_, *id + 1));
  EmitRenderCall(PaintBoxInstr::New(mark, color, constant(RgbaColor::New({0.0f, 0.0f, 0.0f, 0.0f})),
                                    constant(Float::New(0.0)), radius, opacity));
  if (!owner->IsClosed())
    owner->Terminate(GotoInstr::New(join_entry));

  owner->Enter(else_entry);
  owner->Terminate(GotoInstr::New(join_entry));

  owner->Enter(join_entry);
  return true;
}

// What is under `condition` is only drawn when it is true: a branch around it, the one that the mark of a checkbox is.
void DomLowering::EmitIf(Value* condition, const char* name, const std::function<void()>& then) {
  const auto owner = host_->GetOwner();
  auto* then_entry = owner->NewTarget(std::string(name) + ".then");
  auto* else_entry = owner->NewTarget(std::string(name) + ".else");
  auto* join_entry = owner->NewJoin(std::string(name) + ".join");
  owner->Terminate(BranchInstr::New(condition, then_entry, else_entry, join_entry));

  owner->Enter(then_entry);
  then();
  if (!owner->IsClosed())
    owner->Terminate(GotoInstr::New(join_entry));

  owner->Enter(else_entry);
  owner->Terminate(GotoInstr::New(join_entry));

  owner->Enter(join_entry);
}

// A select shows the option that `value` is the number of, and has its menu, a row for each of `options`, hang from it
// when `open` is true. It keeps nothing: what is chosen and whether the menu is open are the view's, a click on the
// header is the Message of `on-click`, a click on a row is the Message that `on-change` is, with the number of the
// row as its payload, and a click away from both is `on-dismiss`. `update` makes the next `value` and `open` of them.
auto DomLowering::VisitSelect(dom::Node* node) -> bool {
  auto& resolved = resolved_[node];
  if (!ResolveProperties(node, &resolved))
    return false;

  EmitLayoutProperties(node, resolved);
  const auto id = plan_->FindId(node);
  if (!id)
    return Fail("internal error: #select has no place in the layout");

  std::vector<std::string> options{};
  std::string error{};
  if (!LayoutPlan::OptionsOf(node, &options, &error))
    return Fail(error);
  if (options.empty())
    return Fail("#select needs at least one of 'options'");

  Value* seq = ResolvePropertyByName(node, "options", resolved);
  if (!seq)
    return Fail("internal error: #select has no options");
  Value* index = ResolvePropertyByName(node, "value", resolved);
  if (!index)
    index = host_->Bind(ConstantInstr::New(Int::New(0)));
  Value* label = host_->Bind(LoadIndexInstr::New(seq, index));

  // the label, the caret and the rows are measured as text is, and layout has to be told what they say before it runs
  if (!drawing_hole_) {
    const auto say = [&](const layout::NodeId node_id, Value* text) {
      host_->Emit(
          LayoutSetTextInstr::New(plan_, node_id, text, plan_->GetFontSize(node_id), plan_->GetFontFamily(node_id)));
    };
    say(*id + 1, label);
    say(*id + 2, host_->Bind(ConstantInstr::New(String::New("\xE2\x96\xBE"))));
    for (size_t i = 0; i < options.size(); i++)
      say(*id + 4 + i, host_->Bind(ConstantInstr::New(String::New(options[i]))));
  }

  ops_.push_back(Op{node, label});
  return true;
}

// The header is a box with the label and the caret in it. The menu is not drawn here: it is over everything, so it is
// left for when all the rest has been drawn (see `Lower`).
auto DomLowering::DrawSelect(const Op& op) -> bool {
  const auto node = op.node;
  const auto id = plan_->FindId(node);
  if (!id)
    return Fail("internal error: #select has no place in the layout");

  auto& resolved = resolved_[node];
  const auto constant = [this](Object* value) {
    return host_->Bind(ConstantInstr::New(value));
  };
  const auto or_else = [&](const char* name, Object* fallback) {
    Value* value = ResolvePropertyByName(node, name, resolved);
    return value ? value : constant(fallback);
  };

  Value* rect = BoxOf(node);
  if (!rect)
    return false;
  Value* color = or_else("color", RgbaColor::New({0.0f, 0.0f, 0.0f, 1.0f}));
  Value* opacity = or_else("opacity", Float::New(1.0));
  EmitRenderCall(PaintBoxInstr::New(rect, or_else("fill", RgbaColor::New({0.0f, 0.0f, 0.0f, 0.0f})),
                                    or_else("border-color", RgbaColor::New({0.0f, 0.0f, 0.0f, 1.0f})),
                                    or_else("border-width", Float::New(1.0)), or_else("radius", Float::New(4.0)),
                                    opacity));
  EmitRenderCall(DrawTextInstr::New(plan_, *id + 1, op.text, color, opacity, DrawTextInstr::kAlignStart));
  EmitRenderCall(DrawTextInstr::New(plan_, *id + 2, constant(String::New("\xE2\x96\xBE")), color, opacity,
                                    DrawTextInstr::kAlignStart));
  EmitEvents(node);

  overlays_.push_back([this, node] {
    return DrawSelectMenu(node);
  });
  return true;
}

// The menu: a panel, a row for each option with the chosen one marked, and the places that a click on them is a Message
// from. It is only there when `open` is true, and it is the last that is drawn, so the last that a click is looked
// up in: the topmost.
auto DomLowering::DrawSelectMenu(dom::Node* node) -> bool {
  const auto id = plan_->FindId(node);
  if (!id)
    return Fail("internal error: #select has no place in the layout");

  std::vector<std::string> options{};
  std::string error{};
  if (!LayoutPlan::OptionsOf(node, &options, &error))
    return Fail(error);

  auto& resolved = resolved_[node];
  const auto constant = [this](Object* value) {
    return host_->Bind(ConstantInstr::New(value));
  };
  const auto or_else = [&](const char* name, Object* fallback) {
    Value* value = ResolvePropertyByName(node, name, resolved);
    return value ? value : constant(fallback);
  };

  // a click on a row is `on-change` with the number of the row: the variant that it names, made with a payload
  const auto change = node->FindProperty("on-change");
  std::string variant{};
  if (change) {
    const auto made = change->expr ? change->expr->AsVariant() : nullptr;
    if (!made || made->HasPayload())
      return Fail(
          "#select 'on-change' has to be a variant of the message that takes the number of the row, written "
          "without it, as in on-change: Picked");
    variant = made->GetVariantName();
  }
  Value* dismiss = ResolvePropertyByName(node, "on-dismiss", resolved);

  Value* open = or_else("open", Bool::False());
  Value* chosen = or_else("value", Int::New(0));
  Value* color = or_else("color", RgbaColor::New({0.0f, 0.0f, 0.0f, 1.0f}));
  Value* opacity = or_else("opacity", Float::New(1.0));
  Value* none = constant(RgbaColor::New({0.0f, 0.0f, 0.0f, 0.0f}));
  Value* no_border = constant(Float::New(0.0));

  EmitIf(open, "select.open", [&] {
    Value* menu = host_->Bind(LayoutRectInstr::New(plan_, *id + 3));
    EmitRenderCall(PaintBoxInstr::New(menu, or_else("menu-fill", RgbaColor::New({1.0f, 1.0f, 1.0f, 1.0f})),
                                      or_else("border-color", RgbaColor::New({0.0f, 0.0f, 0.0f, 1.0f})),
                                      or_else("border-width", Float::New(1.0)), or_else("radius", Float::New(4.0)),
                                      opacity));
    for (size_t i = 0; i < options.size(); i++) {
      const auto row = static_cast<layout::NodeId>(*id + 4 + i);
      Value* rect = host_->Bind(LayoutRectInstr::New(plan_, row));
      Value* is_chosen = host_->Bind(BinaryOpInstr::NewEq(chosen, constant(Int::New(static_cast<int64_t>(i)))));
      EmitIf(is_chosen, "select.chosen", [&] {
        EmitRenderCall(PaintBoxInstr::New(rect, constant(RgbaColor::New({0.0f, 0.0f, 0.0f, 0.12f})), none, no_border,
                                          constant(Float::New(0.0)), opacity));
      });
      EmitRenderCall(DrawTextInstr::New(plan_, row, constant(String::New(options[i])), color, opacity,
                                        DrawTextInstr::kAlignStart));
      if (change) {
        Value* message = host_->Bind(NewVariantInstr::New(variant, constant(Int::New(static_cast<int64_t>(i)))));
        host_->Emit(RegisterEventInstr::New(plan_, row, rt::kEventClick, message));
      }
    }

    // a click that is on neither the header nor the menu is away from the select
    if (dismiss) {
      host_->Emit(RegisterEventInstr::New(plan_, *id, rt::kEventOutside, dismiss));
      host_->Emit(RegisterEventInstr::New(plan_, *id + 3, rt::kEventOutside, dismiss));
    }
  });
  return true;
}

// The track is `fill` where the value isn't and `color` where it is, and the thumb is a circle of `color` where they
// meet. They are the boxes of the three parts, painted with the box that any element is: the slider needs no more of
// the renderer than a box with rounded corners.
auto DomLowering::DrawSlider(dom::Node* node) -> bool {
  const auto id = plan_->FindId(node);
  if (!id)
    return Fail("internal error: #slider has no place in the layout");

  auto& resolved = resolved_[node];
  const auto constant = [this](Object* value) {
    return host_->Bind(ConstantInstr::New(value));
  };
  const auto or_else = [&](const char* name, Object* fallback) {
    Value* value = ResolvePropertyByName(node, name, resolved);
    return value ? value : constant(fallback);
  };

  Value* rest = or_else("fill", RgbaColor::New({0.85f, 0.85f, 0.85f, 1.0f}));
  Value* color = or_else("color", RgbaColor::New({0.0f, 0.0f, 0.0f, 1.0f}));
  Value* opacity = or_else("opacity", Float::New(1.0));
  Value* none = constant(RgbaColor::New({0.0f, 0.0f, 0.0f, 0.0f}));
  Value* no_border = constant(Float::New(0.0));
  const auto paint = [&](const layout::NodeId part, Value* fill, const double radius) {
    Value* rect = host_->Bind(LayoutRectInstr::New(plan_, part));
    EmitRenderCall(PaintBoxInstr::New(rect, fill, none, no_border, constant(Float::New(radius)), opacity));
  };

  paint(*id + 1, color, LayoutPlan::kSliderTrack / 2);
  paint(*id + 3, rest, LayoutPlan::kSliderTrack / 2);
  paint(*id + 2, color, LayoutPlan::kSliderThumb / 2);
  EmitEvents(node);
  return true;
}

// A scroll container paints its `fill`, says where the wheel and clicks mean something, and then clips what is in it
// to its box until the mark that ends it.
auto DomLowering::DrawScroll(const Op& op) -> bool {
  if (op.end) {
    EmitRenderCall(PopClipInstr::New());
    if (!clip_stack_.empty())
      clip_stack_.pop_back();
    return true;
  }

  Value* rect = BoxOf(op.node);
  if (!rect)
    return false;

  if (!EmitBox(op.node, false, rect))
    return false;

  EmitEvents(op.node);
  EmitRenderCall(PushClipInstr::New(rect));
  clip_stack_.push_back(rect);
  return true;
}

auto DomLowering::DrawButton(dom::Node* node) -> bool {
  if (!EmitBox(node, true))
    return false;
  EmitEvents(node);
  return true;
}

auto DomLowering::DrawText(const Op& op) -> bool {
  const auto id = plan_->FindId(op.node);
  if (!id)
    return Fail("internal error: #" + std::string(op.node->GetTag()) + " has no place in the layout");

  // Text is opaque black unless it says otherwise (0xRRGGBBAA).
  Value* color = ResolvePropertyByName(op.node, "color", resolved_[op.node]);
  if (!color)
    color = host_->Bind(ConstantInstr::New(RgbaColor::New({0.0f, 0.0f, 0.0f, 1.0f})));

  Value* opacity = ResolvePropertyByName(op.node, "opacity", resolved_[op.node]);
  if (!opacity)
    opacity = host_->Bind(ConstantInstr::New(Float::New(1.0)));

  // Where each line of the text is in its room is worked out when it is drawn, from a word that is known now.
  auto align = DrawTextInstr::kAlignStart;
  if (const auto property = op.node->FindProperty("text-align")) {
    if (!property->IsConstant())
      return Fail(
          "#text 'text-align' has to be a constant for now: it is a word like \"center\", not a value that changes");
    const auto word = static_cast<String*>(property->constant)->GetValue();
    align = word == "center" ? DrawTextInstr::kAlignCenter
          : word == "right"  ? DrawTextInstr::kAlignEnd
                             : DrawTextInstr::kAlignStart;
  }

  EmitRenderCall(DrawTextInstr::New(plan_, *id, op.text, color, opacity, align));
  EmitTooltip(op.node);
  return true;
}

// The box of an input: what it says is its `fill` and border, and a click on it is a click on its box like any
// other's. The text is drawn later, with the others'.
auto DomLowering::DrawInputBox(dom::Node* node) -> bool {
  if (!EmitBox(node, false))
    return false;

  EmitEvents(node);
  return true;
}

// An image is its box, and the picture in it. The picture is the one thing here that the renderer is asked for as
// pixels: what fills the box behind it, and what a click on it is, are those of any box. `fit` is what it is made to
// do to fit the box, so it has to be known now: a word, as `text-align` is.
auto DomLowering::DrawImage(dom::Node* node) -> bool {
  if (!EmitBox(node, false))
    return false;

  auto& resolved = resolved_[node];
  Value* source = ResolvePropertyByName(node, "source", resolved);
  if (!source)
    return Fail("#image needs a 'source': the file of the picture, as in #image(source: \"logo.png\")");

  uint64_t fit = DrawImageInstr::kFitFill;
  if (const auto property = node->FindProperty("fit")) {
    if (!property->IsConstant())
      return Fail("#image 'fit' has to be a constant for now: it is a word like \"cover\", not a value that changes");
    const auto word = static_cast<String*>(property->constant)->GetValue();
    fit = word == "cover"   ? DrawImageInstr::kFitCover
        : word == "fill"    ? DrawImageInstr::kFitFill
        : word == "none"    ? DrawImageInstr::kFitNone
        : word == "contain" ? DrawImageInstr::kFitContain
                            : DrawImageInstr::kFitFill;
  }

  Value* rect = BoxOf(node);
  if (!rect)
    return false;
  Value* opacity = ResolvePropertyByName(node, "opacity", resolved);
  if (!opacity)
    opacity = host_->Bind(ConstantInstr::New(Float::New(1.0)));

  EmitRenderCall(DrawImageInstr::New(rect, source, opacity, fit));
  EmitEvents(node);
  return true;
}

auto DomLowering::DrawInputText(const Op& op) -> bool {
  const auto id = plan_->FindId(op.node);
  if (!id)
    return Fail("internal error: #" + std::string(op.node->GetTag()) + " has no place in the layout");

  auto& resolved = resolved_[op.node];
  const auto constant = [this](Object* value) {
    return host_->Bind(ConstantInstr::New(value));
  };

  Value* color = ResolvePropertyByName(op.node, "color", resolved);
  if (!color)
    color = constant(RgbaColor::New({0.0f, 0.0f, 0.0f, 1.0f}));

  Value* opacity = ResolvePropertyByName(op.node, "opacity", resolved);
  if (!opacity)
    opacity = constant(Float::New(1.0));

  Value* placeholder = ResolvePropertyByName(op.node, "placeholder", resolved);
  if (!placeholder)
    placeholder = constant(String::New(""));

  Value* readonly = ResolvePropertyByName(op.node, "readonly", resolved);
  if (!readonly)
    readonly = constant(Bool::False());

  // what `on-input` is, or None: without it there is nowhere for what is typed to go, and the input only shows
  Value* message = nullptr;
  if (const auto property = op.node->FindProperty("on-input")) {
    if (const auto it = resolved.find(property->def); it != resolved.end())
      message = it->second;
  }

  if (!message)
    message = constant(None::Get());

  auto align = DrawTextInstr::kAlignStart;
  if (const auto property = op.node->FindProperty("text-align")) {
    if (!property->IsConstant())
      return Fail(
          "#input 'text-align' has to be a constant for now: it is a word like \"center\", not a value that changes");
    const auto word = static_cast<String*>(property->constant)->GetValue();
    align = word == "center" ? DrawTextInstr::kAlignCenter
          : word == "right"  ? DrawTextInstr::kAlignEnd
                             : DrawTextInstr::kAlignStart;
  }

  EmitRenderCall(DrawInputInstr::New(plan_, *id, op.text, color, opacity, placeholder, message, readonly, align));
  EmitTooltip(op.node);
  return true;
}

// Runs a dynamic hole: the first time, to make its instances under its slot, and the second, to draw them.
auto DomLowering::RunHole(dom::Node* node, const bool draw) -> bool {
  const auto id = plan_->FindId(node);
  if (!id)
    return Fail("internal error: a dynamic node has no place in the layout");

  const auto owner = host_->GetOwner();
  const auto outer = owner->hole_;

  bool monotonic_forward = false;
  const auto& nodes = plan_->GetNodes();
  if (*id < nodes.size() && nodes[*id].parent != layout::kNoNode) {
    const auto& parent_style = nodes[nodes[*id].parent].style;
    monotonic_forward = !parent_style.wrap && (parent_style.direction == layout::Direction::kRow ||
                                               parent_style.direction == layout::Direction::kColumn);
  }

  // When drawing a `for` comprehension, run two passes (all row boxes, then all row text)
  // so every row's background batches into 1 draw call and every row's text batches into 1 draw call.
  if (draw && node->GetExpr()->IsListComprehension()) {
    for (int pass : {1, 2}) {
      FlowGraphBuilder::HoleScope scope{
          plan_, *id, true, static_cast<PaintPass>(pass), CurrentClip(), nullptr, monotonic_forward};
      owner->hole_ = &scope;
      host_->Emit(LayoutSlotBeginInstr::New(plan_, *id));
      NodeVisitor for_expr(owner);
      const bool ok = node->GetExpr()->Accept(&for_expr);
      owner->hole_ = outer;
      if (!ok)
        return false;
    }
    return true;
  }

  FlowGraphBuilder::HoleScope scope{
      plan_, *id, draw, static_cast<PaintPass>(0), CurrentClip(), nullptr, monotonic_forward};
  owner->hole_ = &scope;
  host_->Emit(LayoutSlotBeginInstr::New(plan_, *id));
  NodeVisitor for_expr(owner);
  const auto ok = node->GetExpr()->Accept(&for_expr);
  owner->hole_ = outer;
  if (!ok)
    return false;

  if (!draw)
    host_->Emit(LayoutSlotEndInstr::New(plan_, *id));
  return true;
}
}  // namespace kura
