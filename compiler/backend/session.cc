#include "backend/session.h"

#include <algorithm>
#include <format>
#include <iostream>
#include <print>

#include "backend/runtime_abi.h"
#include "heap/heap.h"
#include "tracing/tracing.h"

namespace kura {
struct SessionScope {
  explicit SessionScope(Session* s) {
    kura_rt_session_enter(
        s,
        [](void* ptr) -> rt::KuraValue {
          return static_cast<Session*>(ptr)->GetState();
        },
        [](void* ptr, rt::KuraValue next) {
          static_cast<Session*>(ptr)->SetState(next);
        },
        [](void* ptr, rt::KuraValue msg) {
          std::string ignored;
          static_cast<Session*>(ptr)->Send(msg, &ignored);
        });
  }
  ~SessionScope() {
    kura_rt_session_leave();
  }
};

auto Session::Update(const double dt_seconds, std::string* error) -> bool {
  const rt::PhaseScope model(rt::Phase::kModel);
  SessionScope scope(this);
  kura_rt_coro_tick(dt_seconds);
  while (!queue_.empty()) {
    const auto next = queue_.front();
    queue_.pop_front();
    if (!Deliver(next, error)) {
      queue_.clear();
      return false;
    }
  }
  return true;
}

auto Session::Create(Program* program, std::string* error) -> std::unique_ptr<Session> {
  if (program == nullptr) {
    *error = "there is no program";
    return nullptr;
  }

  std::unique_ptr<Session> session(new Session(program));
  // the host's own calls (an event from the window) are about this view, as the program's are
  session->view_ = View::New();
  View::SetBase(session->view_);
  session->has_view_ = program->HasFunction("view");
  session->has_update_ = program->HasFunction("update");
  if (program->HasFunction("init")) {
    if (program->GetArity("init") != 0) {
      *error = "`init` takes no arguments, but it takes " + std::to_string(program->GetArity("init"));
      return nullptr;
    }

    if (!program->Call("init", {}, &session->state_, error, session->view_))
      return nullptr;
  }

  if (session->has_update_) {
    session->update_arity_ = program->GetArity("update");
    if (session->update_arity_ != 1 && session->update_arity_ != 2) {
      *error = "`update` takes (Message, State) or (Message), but it takes " + std::to_string(session->update_arity_) +
               " argument(s)";
      return nullptr;
    }
  }
  return session;
}

Session::~Session() {
  View::Destroy(view_);
  kura_rt_coro_reset();
}

auto Session::AddListener(Listener listener) -> ListenerId {
  const auto id = next_listener_++;
  listeners_.emplace_back(id, std::move(listener));
  return id;
}

auto Session::RemoveListener(const ListenerId id) -> bool {
  const auto it = std::find_if(listeners_.begin(), listeners_.end(), [id](const auto& entry) {
    return entry.first == id;
  });
  if (it == listeners_.end())
    return false;
  listeners_.erase(it);
  return true;
}

auto Session::Send(const rt::KuraValue& message, std::string* error) -> bool {
  // A Message from a click was made by `view`, in the frame's arena, and `update` may keep what is in it: it is
  // moved out of the frame before anything else sees it.
  const rt::PhaseScope model(rt::Phase::kModel);
  queue_.push_back(rt::MoveOutOfFrame(message));
  if (delivering_)
    return true;

  delivering_ = true;
  while (!queue_.empty()) {
    const auto next = queue_.front();
    queue_.pop_front();
    if (!Deliver(next, error)) {
      // what was queued behind it was sent in the belief that the one before it had been delivered
      queue_.clear();
      delivering_ = false;
      return false;
    }
  }
  delivering_ = false;
  return true;
}

auto Session::Deliver(const rt::KuraValue& message, std::string* error) -> bool {
  KURA_ZONE_C("session.deliver", kura::tracing::kColorHeap);
  const auto previous = state_;
  // A built-in message (see rt::IsBuiltinMessage) is sent to every UI, whether or not it asked for it, so one
  // that isn't in the program's Message type isn't an error: `update` can't take it, and never sees it. The
  // listeners still do, since the host is the one that knows what it sent.
  const auto wanted = !rt::IsBuiltinMessage(message) || program_->Accepts("update", 0, message);
  if (has_update_ && wanted) {
    kura_rt_coro_cancel_by_tag(static_cast<uint32_t>(message.tag & 0xFFFFFFFFULL));
    SessionScope session_scope(this);
    if (update_arity_ == 2) {
      rt::KuraValue next{};
      if (!program_->Call("update", {message, state_}, &next, error, view_))
        return false;
      state_ = next;
    } else {
      rt::KuraValue ignored{};
      if (!program_->Call("update", {message}, &ignored, error, view_))
        return false;
    }
  }

  // Listeners come after update. They are called from a copy of the list, so one that adds or removes
  // listeners doesn't disturb the walk; a listener removed before its turn isn't called.
  const auto snapshot = listeners_;
  for (const auto& [id, listener] : snapshot) {
    const auto live = std::any_of(listeners_.begin(), listeners_.end(), [id = id](const auto& entry) {
      return entry.first == id;
    });
    if (live)
      listener(Event{message, previous, state_});
  }
  return true;
}

auto Session::Resized(const double width, const double height, std::string* error) -> bool {
  return Send(rt::MakeResized(width, height), error);
}

auto Session::Focused(const bool focused, std::string* error) -> bool {
  return Send(rt::MakeFocused(focused), error);
}

auto Session::Render(std::string* error) -> bool {
  if (!has_view_) {
    *error = "there is no function `view`";
    return false;
  }
  // the places of the last frame mean nothing to this one, and neither does what it made: the frame's arena is reset
  KURA_ZONE_C("session.render", kura::tracing::kColorRender);
  kura_rt_events_clear();
  if (const auto heap = heap::Heap::Current()) {
    KURA_ZONE_C("heap.reset_frame", kura::tracing::kColorHeap);
    heap->ResetFrame();
  }

  std::vector<rt::KuraValue> args{};
  if (program_->GetArity("view") > 0)
    args.push_back(state_);
  rt::KuraValue ignored{};
  // everything `view` allocates is for this frame
  const rt::PhaseScope frame(rt::Phase::kFrame);
  bool ok = false;
  {
    KURA_ZONE_C("program.view", kura::tracing::kColorRender);
    ok = program_->Call("view", args, &ignored, error, view_);
  }
#ifndef NDEBUG
  // the model and the tenured space never point into the frame: a bug in what decides where things live shows up here
  if (const auto heap = heap::Heap::Current(); heap && !heap->Verify(&std::cerr)) {
    *error = "the heap is inconsistent after the frame (see above)";
    return false;
  }
#endif
  return ok;
}

void Session::PointerMoved(const double x, const double y) {
  kura_rt_pointer_moved(x, y);
}

void Session::PointerLeft() {
  kura_rt_pointer_left();
}

void Session::SetTime(const double seconds) {
  kura_rt_set_time(seconds);
}

auto Session::TooltipPending() const -> bool {
  return kura_rt_tooltip_pending() != 0;
}

void Session::SetTooltipStyle(const KuraTooltipStyle& style) {
  kura_rt_tooltip_configure(&style);
}

auto Session::GetTooltipStyle() const -> KuraTooltipStyle {
  return kura_rt_tooltip_style();
}

auto Session::Click(const double x, const double y, bool* handled, std::string* error) -> bool {
  kura_rt_tooltip_dismiss();
  // an input under the click has the keyboard, and one that isn't has lost it
  const auto focused = rt::input::Click(x, y);
  rt::KuraValue message{};
  const auto hit = kura_rt_event_hit(rt::kEventClick, x, y, &message) != 0;
  auto dismissed = false;
  if (handled != nullptr)
    *handled = hit || focused;
  if (hit && !Send(message, error))
    return false;

  // what is open and was clicked away from is told so, after what was clicked: a menu has its list under the click, and
  // an option that is picked is picked before the menu is closed
  for (uint64_t index = 0;; ++index) {
    rt::KuraValue outside{};
    const auto result = kura_rt_event_outside(x, y, index, &outside);
    if (result == 0)
      break;
    if (result == 1) {
      dismissed = true;
      if (!Send(outside, error))
        return false;
    }
  }
  if (handled != nullptr)
    *handled = hit || focused || dismissed;
  return true;
}

auto Session::TextInput(const std::string_view utf8, bool* handled, std::string* error) -> bool {
  rt::KuraValue message{};
  const auto result = rt::input::Text(utf8, &message);
  if (handled != nullptr)
    *handled = (result & rt::input::kHandled) != 0;
  return (result & rt::input::kMessage) == 0 || Send(message, error);
}

auto Session::KeyDown(const rt::input::Key key, const int mods, bool* handled, std::string* error) -> bool {
  rt::KuraValue message{};
  const auto result = rt::input::Press(key, mods, &message);
  if (handled != nullptr)
    *handled = (result & rt::input::kHandled) != 0;
  return (result & rt::input::kMessage) == 0 || Send(message, error);
}

auto Session::HasTextFocus() const -> bool {
  return rt::input::HasFocus();
}

auto Session::SelectedText() const -> std::string {
  return rt::input::SelectedText();
}

auto Session::InputBlinking() const -> bool {
  return rt::input::Blinking();
}

auto Session::Slide(const rt::SlidePhase phase, const double x, const double y, bool* handled, std::string* error)
    -> bool {
  rt::KuraValue message{};
  const auto result = kura_rt_event_slide(phase, x, y, &message);
  if (phase == rt::kSlidePress && (result & 1) != 0)
    kura_rt_tooltip_dismiss();
  if (handled != nullptr)
    *handled = (result & 1) != 0;
  return (result & 2) == 0 || Send(message, error);
}

auto Session::Scroll(const double x, const double y, const double dx, const double dy, bool* handled,
                     std::string* error) -> bool {
  rt::KuraValue message{};
  const auto result = kura_rt_event_scroll(x, y, dx, dy, &message);
  if ((result & 1) != 0)
    kura_rt_tooltip_dismiss();
  if (handled != nullptr)
    *handled = (result & 1) != 0;
  return (result & 2) == 0 || Send(message, error);
}
}  // namespace kura
