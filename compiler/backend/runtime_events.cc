#include <algorithm>
#include <iostream>
#include <vector>

#include "compiler/backend/runtime_abi.h"
#include "compiler/backend/runtime_input.h"
#include "runtime/view.h"

namespace {
struct Region {
  double x = 0;
  double y = 0;
  double width = 0;
  double height = 0;
  uint64_t kind = 0;
  kura::rt::KuraValue message{};

  friend auto operator<<(std::ostream& stream, const Region& rhs) -> std::ostream& {
    stream << "Region{";
    stream << "x=" << rhs.x << ", ";
    stream << "y=" << rhs.y << ", ";
    stream << "width=" << rhs.width << ", ";
    stream << "height=" << rhs.height << ", ";
    stream << "kind=" << rhs.kind;
    stream << "}";
    return stream;
  }
};

// The places of a view are in the view.
struct Events : kura::View::ViewState {
  std::vector<Region> regions{};
  // What is drawn inside a clip can only be hit inside it: a row of a scrolled list that is out of sight isn't there.
  std::vector<Region> clips{};
  // The slider that has the pointer, from its press until it is let go. It is the place it had when it was pressed:
  // the frames in between are laid out again, and the slider stays where it was grabbed.
  bool sliding = false;
  Region slider{};
};

inline auto Places() -> Events& {
  return kura::View::Current().GetState<Events>();
}
}  // namespace

extern "C" {
void kura_rt_event_add(const double x, const double y, const double width, const double height, const uint64_t kind,
                       const uint64_t tag, const uint64_t bits) {
  Region region{x, y, width, height, kind, {tag, bits}};
  if (!Places().clips.empty()) {
    const auto& clip = Places().clips.back();
    const auto left = std::max(region.x, clip.x);
    const auto top = std::max(region.y, clip.y);
    const auto right = std::min(region.x + region.width, clip.x + clip.width);
    const auto bottom = std::min(region.y + region.height, clip.y + clip.height);
    region.x = left;
    region.y = top;
    region.width = std::max(0.0, right - left);
    region.height = std::max(0.0, bottom - top);
  }
  Places().regions.push_back(region);
}

void kura_rt_event_clip_push(const double x, const double y, const double width, const double height) {
  Region clip{x, y, width, height, 0, {}};
  if (!Places().clips.empty()) {
    const auto& outer = Places().clips.back();
    const auto left = std::max(clip.x, outer.x);
    const auto top = std::max(clip.y, outer.y);
    const auto right = std::min(clip.x + clip.width, outer.x + outer.width);
    const auto bottom = std::min(clip.y + clip.height, outer.y + outer.height);
    clip = Region{left, top, std::max(0.0, right - left), std::max(0.0, bottom - top), 0, {}};
  }
  Places().clips.push_back(clip);
}

void kura_rt_event_clip_pop() {
  if (!Places().clips.empty())
    Places().clips.pop_back();
}

int kura_rt_event_topmost(const uint64_t kind, const double x, const double y, KuraRect* box, KuraValue* message) {
  // what was drawn last is on top
  for (auto it = Places().regions.rbegin(); it != Places().regions.rend(); ++it) {
    if (it->kind != kind || x < it->x || x >= it->x + it->width || y < it->y || y >= it->y + it->height)
      continue;
    if (box != nullptr)
      *box = KuraRect{static_cast<float>(it->x), static_cast<float>(it->y), static_cast<float>(it->width),
                      static_cast<float>(it->height)};
    if (message != nullptr)
      *message = it->message;
    return 1;
  }
  return 0;
}

void kura_rt_events_clear() {
  // the inputs' places are indexed by the events that point at them
  kura::rt::input::ClearPlaces();
  Places().regions.clear();
  Places().clips.clear();
  kura_rt_scrollers_clear();
}

int kura_rt_event_outside(const double x, const double y, const uint64_t index, KuraValue* message) {
  const auto& regions = Places().regions;
  std::vector<uint64_t> tags{};
  for (const auto& region : regions) {
    if (region.kind == kura::rt::kEventOutside && std::find(tags.begin(), tags.end(), region.message.tag) == tags.end())
      tags.push_back(region.message.tag);
  }
  if (index >= tags.size())
    return 0;

  const KuraValue* found = nullptr;
  for (const auto& region : regions) {
    if (region.kind != kura::rt::kEventOutside || region.message.tag != tags[index])
      continue;
    if (x >= region.x && x < region.x + region.width && y >= region.y && y < region.y + region.height)
      return 2;
    if (found == nullptr)
      found = &region.message;
  }
  if (message != nullptr && found != nullptr)
    *message = *found;
  return 1;
}

int kura_rt_event_slide(const int phase, const double x, const double y, KuraValue* message) {
  auto& places = Places();
  if (phase == kura::rt::kSlidePress) {
    KuraRect box{};
    KuraValue found{};
    if (kura_rt_event_topmost(kura::rt::kEventSlide, x, y, &box, &found) == 0)
      return 0;
    places.sliding = true;
    places.slider = Region{box.x, box.y, box.width, box.height, kura::rt::kEventSlide, found};
  } else if (!places.sliding) {
    return 0;
  }

  if (phase == kura::rt::kSlideRelease) {
    places.sliding = false;
    return 1;
  }

  // the value is where the pointer is between the places that the middle of the thumb goes to
  const auto& slider = places.slider;
  const auto inset = std::min(kura::rt::kSliderInset, slider.width / 2);
  const auto span = slider.width - 2 * inset;
  const auto fraction = span > 0 ? std::clamp((x - slider.x - inset) / span, 0.0, 1.0) : 0.0;
  if (message == nullptr || slider.message.tag == kura::rt::kTagNone)
    return 1;

  // made in the model space, with what update will take: nothing in a frame
  const kura::rt::PhaseScope phase_scope(kura::rt::Phase::kModel);
  const auto payload = kura::rt::MakeFloat(fraction);
  *message = kura::rt::MakeVariantWithTag(slider.message.tag, payload);
  return 3;
}

uint64_t kura_rt_event_count() {
  return Places().regions.size();
}

int kura_rt_event_hit(const uint64_t kind, const double x, const double y, kura::rt::KuraValue* message) {
  if (message == nullptr)
    return 0;

  // the last drawn is the one on top
  for (auto it = Places().regions.rbegin(); it != Places().regions.rend(); ++it) {
    if (it->kind != kind)
      continue;
    if (x >= it->x && x < it->x + it->width && y >= it->y && y < it->y + it->height) {
      *message = it->message;
      return 1;
    }
  }
  return 0;
}
}
