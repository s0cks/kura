
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <random>
#include <vector>

#include "compiler/backend/runtime_abi.h"
#include "heap/heap.h"
#include "heap/objects.h"

namespace kura::rt {
namespace {
using heap::ChanObj;
using heap::HeapObject;
using heap::ObjKind;

struct SelectToken {
  bool committed = false;
  uint32_t open_recv_arms = 0;
};

struct SendWaiter {
  KuraContinuation cont{};
  KuraValue value{};
  bool is_select = false;
  int64_t select_case_idx = 0;
  std::shared_ptr<SelectToken> token = nullptr;
};

struct RecvWaiter {
  KuraContinuation cont{};
  bool is_select = false;
  int64_t select_case_idx = 0;
  std::shared_ptr<SelectToken> token = nullptr;
};

struct ChannelState {
  uint64_t capacity = 0;
  bool closed = false;
  std::deque<KuraValue> buffer{};
  std::deque<SendWaiter> send_waiters{};
  std::deque<RecvWaiter> recv_waiters{};
};

inline auto StateOf(void* chan_ptr) -> ChannelState* {
  if (!chan_ptr)
    kura_rt_panic("null channel handle");
  return static_cast<ChannelState*>(static_cast<ChanObj*>(chan_ptr)->state);
}

inline auto MakeClosedError() -> KuraValue {
  KuraValue str = MakeString("closed");
  return KuraValue{VariantTag("Error"), str.bits};
}

inline void RetainValue(const KuraValue& val) {
  if (heap::TagMayHoldHeapPointer(val.tag) && val.bits != 0)
    reinterpret_cast<HeapObject*>(val.bits)->retain();
}

void ReleaseValue(const KuraValue& val) {
  if (!heap::TagMayHoldHeapPointer(val.tag) || val.bits == 0)
    return;

  auto* obj = reinterpret_cast<HeapObject*>(val.bits);
  if (!obj->release())
    return;

  heap::VisitPointerSlots(obj, [](uint64_t* slot) {
    if (*slot != 0) {
      auto* child = reinterpret_cast<HeapObject*>(*slot);
      if (child->release()) {
        // Recursive release handled by ReleaseValue
        ReleaseValue(KuraValue{heap::tag::kRecord, *slot});
      }

      *slot = 0;
    }
  });
}

auto MakeSelectTuple(int64_t case_idx, const KuraValue& payload) -> KuraValue {
  auto* heap = heap::Heap::Current();
  if (!heap)
    kura_rt_panic("no active heap");

  auto* tuple = heap::NewTuple(*heap, heap::Space::kModel, 2);
  tuple->count = 2;
  tuple->items()[0] = heap::Value{kTagInt, static_cast<uint64_t>(case_idx)};
  tuple->items()[1] = heap::Value{payload.tag, payload.bits};
  return KuraValue{kTagTuple, reinterpret_cast<uint64_t>(tuple)};
}

auto PopLiveReceiver(ChannelState* st, RecvWaiter* out) -> bool {
  while (!st->recv_waiters.empty()) {
    RecvWaiter w = std::move(st->recv_waiters.front());
    st->recv_waiters.pop_front();
    if (w.is_select && w.token && w.token->committed)
      continue;

    if (w.is_select && w.token)
      w.token->committed = true;

    *out = std::move(w);
    return true;
  }

  return false;
}

auto PopLiveSender(ChannelState* st, SendWaiter* out) -> bool {
  while (!st->send_waiters.empty()) {
    SendWaiter w = std::move(st->send_waiters.front());
    st->send_waiters.pop_front();
    if (w.is_select && w.token && w.token->committed) {
      ReleaseValue(w.value);
      continue;
    }

    if (w.is_select && w.token)
      w.token->committed = true;

    *out = std::move(w);
    return true;
  }

  return false;
}

void ResumeReceiver(const RecvWaiter& w, const KuraValue& payload) {
  if (w.is_select) {
    kura_rt_coro_resume(w.cont, MakeSelectTuple(w.select_case_idx, payload));
  } else {
    kura_rt_coro_resume(w.cont, payload);
  }
}

void ResumeSender(const SendWaiter& w, const KuraValue& result) {
  if (w.is_select) {
    kura_rt_coro_resume(w.cont, MakeSelectTuple(w.select_case_idx, result));
  } else {
    kura_rt_coro_resume(w.cont, result);
  }
}

auto TrySendInternal(ChannelState* st, const KuraValue& val) -> int64_t {
  if (st->closed)
    return 2;

  RecvWaiter recv_w{};
  if (PopLiveReceiver(st, &recv_w)) {
    ResumeReceiver(recv_w, val);
    return 0;
  }

  if (st->buffer.size() < st->capacity) {
    st->buffer.push_back(val);
    return 0;
  }

  return 1;
}

auto TryRecvInternal(ChannelState* st, KuraValue* out_val) -> int64_t {
  if (!st->buffer.empty()) {
    *out_val = st->buffer.front();
    st->buffer.pop_front();

    SendWaiter send_w{};
    if (PopLiveSender(st, &send_w)) {
      st->buffer.push_back(send_w.value);
      ResumeSender(send_w, KuraValue{kTagNone, 0});
    }

    return 0;
  }

  SendWaiter send_w{};
  if (PopLiveSender(st, &send_w)) {
    *out_val = send_w.value;
    ResumeSender(send_w, KuraValue{kTagNone, 0});
    return 0;
  }

  if (st->closed)
    return 2;

  return 1;
}

auto Rng() -> std::mt19937_64& {
  static thread_local std::mt19937_64 rng{0x9e3779b97f4a7c15ULL};
  return rng;
}
}  // namespace

void DestroyChannelObj(void* chan_ptr) {
  auto* obj = static_cast<ChanObj*>(chan_ptr);
  auto* st = static_cast<ChannelState*>(obj->state);
  if (!st)
    return;

  for (const auto& item : st->buffer)
    ReleaseValue(item);

  for (const auto& w : st->send_waiters)
    ReleaseValue(w.value);

  delete st;
  obj->state = nullptr;
}
}  // namespace kura::rt

using namespace kura::rt;

extern "C" {
void* kura_rt_chan_new(int64_t capacity) {
  if (capacity < 0)
    kura_rt_panic("channel capacity cannot be negative");

  auto* heap = kura::heap::Heap::Current();
  if (!heap)
    kura_rt_panic("no active heap");

  auto* obj = static_cast<ChanObj*>(
      heap->AllocateObject(kura::heap::Space::kModel, kura::heap::ObjKind::kChan, ChanObj::PayloadSize()));
  auto* state = new ChannelState();
  state->capacity = static_cast<uint64_t>(capacity);
  obj->state = state;
  return obj;
}

int64_t kura_rt_chan_try_send(void* chan, uint64_t tag, uint64_t bits) {
  kura::rt::PhaseScope model_phase(kura::rt::Phase::kModel);
  auto* st = StateOf(chan);
  KuraValue val{tag, bits};
  const int64_t status = TrySendInternal(st, val);
  if (status != 0)
    ReleaseValue(val);

  return status;
}

int64_t kura_rt_chan_try_recv(void* chan, KuraValue* out_val) {
  kura::rt::PhaseScope model_phase(kura::rt::Phase::kModel);
  auto* st = StateOf(chan);
  return TryRecvInternal(st, out_val);
}

bool kura_rt_chan_close(void* chan) {
  kura::rt::PhaseScope model_phase(kura::rt::Phase::kModel);
  auto* st = StateOf(chan);
  if (st->closed)
    return false;

  st->closed = true;
  KuraValue err = MakeClosedError();

  while (!st->recv_waiters.empty()) {
    RecvWaiter w = std::move(st->recv_waiters.front());
    st->recv_waiters.pop_front();
    if (w.is_select && w.token) {
      if (w.token->committed)
        continue;
      if (w.token->open_recv_arms > 1) {
        w.token->open_recv_arms--;
        continue;  // Other arms in this `select` are still open; keep waiting!
      }
      w.token->open_recv_arms = 0;
      w.token->committed = true;
      kura_rt_coro_resume(w.cont, MakeSelectTuple(-2, MakeClosedError()));
      continue;
    }

    RetainValue(err);
    ResumeReceiver(w, err);
  }

  SendWaiter send_w{};
  while (PopLiveSender(st, &send_w)) {
    ReleaseValue(send_w.value);
    RetainValue(err);
    ResumeSender(send_w, err);
  }

  ReleaseValue(err);
  return true;
}

void kura_rt_chan_send_suspend(void* frame_ptr, void* chan, uint64_t tag, uint64_t bits) {
  kura::rt::PhaseScope model_phase(kura::rt::Phase::kModel);
  auto* hdr = static_cast<KuraFrameHeader*>(frame_ptr);
  auto* st = StateOf(chan);
  KuraValue val{tag, bits};

  const int64_t status = TrySendInternal(st, val);
  if (status == 0) {
    KuraValue ok{kTagNone, 0};
    hdr->resume_fn(hdr, &ok);
    return;
  }

  if (status == 2) {
    ReleaseValue(val);
    KuraValue err = MakeClosedError();
    hdr->resume_fn(hdr, &err);
    return;
  }

  st->send_waiters.push_back(SendWaiter{
      .cont = KuraContinuation{nullptr, hdr->slot_index, hdr->generation},
      .value = val,
      .is_select = false,
  });
}

void kura_rt_chan_recv_suspend(void* frame_ptr, void* chan) {
  kura::rt::PhaseScope model_phase(kura::rt::Phase::kModel);
  auto* hdr = static_cast<KuraFrameHeader*>(frame_ptr);
  auto* st = StateOf(chan);

  KuraValue received{};
  const int64_t status = TryRecvInternal(st, &received);
  if (status == 0) {
    hdr->resume_fn(hdr, &received);
    return;
  }

  if (status == 2) {
    KuraValue err = MakeClosedError();
    hdr->resume_fn(hdr, &err);
    return;
  }

  st->recv_waiters.push_back(RecvWaiter{
      .cont = KuraContinuation{nullptr, hdr->slot_index, hdr->generation},
      .is_select = false,
  });
}

int64_t kura_rt_chan_select_poll(const KuraSelectCase* cases, uint64_t count, KuraValue* out_payload) {
  kura::rt::PhaseScope model_phase(kura::rt::Phase::kModel);
  if (count == 0) {
    *out_payload = KuraValue{kTagNone, 0};
    return -1;
  }

  std::vector<uint64_t> order(count);
  for (uint64_t i = 0; i < count; ++i)
    order[i] = i;

  std::shuffle(order.begin(), order.end(), Rng());

  int64_t winner = -1;
  bool any_open = false;

  for (uint64_t idx : order) {
    const auto& c = cases[idx];
    auto* st = StateOf(c.chan);
    if (c.is_send) {
      any_open = true;
      const int64_t status = TrySendInternal(st, c.value);
      if (status == 0) {
        *out_payload = KuraValue{kTagNone, 0};
        winner = static_cast<int64_t>(idx);
        break;
      }

      if (status == 2) {
        *out_payload = MakeClosedError();
        winner = static_cast<int64_t>(idx);
        break;
      }
    } else {
      KuraValue val{};
      const int64_t status = TryRecvInternal(st, &val);
      if (status == 0) {
        any_open = true;
        *out_payload = val;
        winner = static_cast<int64_t>(idx);
        break;
      }

      if (status == 1) {
        any_open = true;
      }

      // status == 2 (closed & drained): skip this receive arm!
    }
  }

  for (uint64_t i = 0; i < count; ++i) {
    if (cases[i].is_send && static_cast<int64_t>(i) != winner)
      ReleaseValue(cases[i].value);
  }

  // If no arm was ready and ALL arms are closed receive channels, signal Closed (-2)
  if (winner < 0 && !any_open) {
    *out_payload = MakeClosedError();
    return -2;
  }

  return winner;
}

void kura_rt_chan_select_suspend(void* frame_ptr, const KuraSelectCase* cases, uint64_t count) {
  kura::rt::PhaseScope model_phase(kura::rt::Phase::kModel);
  auto* hdr = static_cast<KuraFrameHeader*>(frame_ptr);
  KuraValue payload{};
  const int64_t winner = kura_rt_chan_select_poll(cases, count, &payload);
  if (winner >= 0 || winner == -2) {
    KuraValue res = MakeSelectTuple(winner, payload);
    hdr->resume_fn(hdr, &res);
    return;
  }

  auto token = std::make_shared<SelectToken>();
  KuraContinuation cont{nullptr, hdr->slot_index, hdr->generation};
  for (uint64_t i = 0; i < count; ++i) {
    const auto& c = cases[i];
    auto* st = StateOf(c.chan);
    if (c.is_send) {
      RetainValue(c.value);
      st->send_waiters.push_back(SendWaiter{
          .cont = cont,
          .value = c.value,
          .is_select = true,
          .select_case_idx = static_cast<int64_t>(i),
          .token = token,
      });
    } else if (!st->closed) {
      token->open_recv_arms++;
      st->recv_waiters.push_back(RecvWaiter{
          .cont = cont,
          .is_select = true,
          .select_case_idx = static_cast<int64_t>(i),
          .token = token,
      });
    }
  }
}

bool kura_rt_chan_is_closed(void* chan) {
  auto* st = StateOf(chan);
  return st->closed && st->buffer.empty() && st->send_waiters.empty();
}
}  // extern "C"
