#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "compiler/backend/runtime_abi.h"
#include "compiler/backend/runtime_input.h"
#include "compiler/backend/session.h"
#include "runtime/view.h"

namespace {
struct ActiveSessionHooks {
  void* session = nullptr;
  KuraSessionGetStateFn get_fn = nullptr;
  KuraSessionSetStateFn set_fn = nullptr;
  KuraSessionDispatchFn dispatch_fn = nullptr;
};
thread_local std::vector<ActiveSessionHooks> g_session_stack{};

struct CoroSlot {
  KuraFrameHeader* frame = nullptr;
  uint32_t generation = 1;
  bool active = false;
  uint64_t pending_cmd_hash = 0;
  uint64_t pending_op_hash = 0;
  double sleep_remaining_ms = 0.0;
  bool is_sleeping = false;
  ActiveSessionHooks hooks{};
};

struct HandlerArmEntry {
  uint64_t op_hash = 0;
  void* closure = nullptr;
  bool is_co = false;
  bool is_tail_resumptive = false;
};

struct HandlerFrame {
  bool is_inline = true;
  uint64_t cmd_hash = 0;
  std::vector<HandlerArmEntry> arms{};
  uint32_t prev_cancel_tag = 0;
};

struct ExternCmdSyncEntry {
  KuraExternCmdSyncFn fn = nullptr;
  void* user_data = nullptr;
};

struct ExternCmdAsyncEntry {
  KuraExternCmdAsyncFn fn = nullptr;
  KuraExternCmdCancelFn on_cancel = nullptr;
  void* user_data = nullptr;
};

constexpr uint64_t kTimerCmdHash = kura::rt::HashName("Timer");
constexpr uint64_t kSleepOpHash = kura::rt::HashName("sleep");

thread_local std::vector<CoroSlot> g_slots{};
thread_local std::vector<HandlerFrame> g_handlers{};
thread_local std::vector<KuraContinuation> g_active_cont_stack{};
thread_local uint32_t g_current_cancel_tag = 0;
thread_local std::deque<KuraContinuation> g_yield_queue{};

static inline void DrainYieldQueue() {
  const size_t count = g_yield_queue.size();
  for (size_t i = 0; i < count; ++i) {
    KuraContinuation cont = g_yield_queue.front();
    g_yield_queue.pop_front();
    kura_rt_coro_resume(cont, KuraValue{kura::rt::kTagNone, 0});
  }
}

std::unordered_map<uint64_t, ExternCmdSyncEntry> g_extern_sync{};
std::unordered_map<uint64_t, ExternCmdAsyncEntry> g_extern_async{};

auto OpKey(uint64_t cmd_hash, uint64_t op_hash) -> uint64_t {
  return cmd_hash ^ (op_hash * 0x9e3779b97f4a7c15ULL);
}

// Invokes a Kura closure thunk `(closure, arg0_tag, arg0_bits, ...) -> KuraValue` for 0..4 args
auto InvokeClosure(void* closure, const KuraValue* args, uint64_t count) -> KuraValue {
  void* fn_ptr = kura_rt_closure_fn(closure, count);
  switch (count) {
    case 0:
      return reinterpret_cast<KuraValue (*)(void*)>(fn_ptr)(closure);
    case 1:
      return reinterpret_cast<KuraValue (*)(void*, uint64_t, uint64_t)>(fn_ptr)(closure, args[0].tag, args[0].bits);
    case 2:
      return reinterpret_cast<KuraValue (*)(void*, uint64_t, uint64_t, uint64_t, uint64_t)>(fn_ptr)(
          closure, args[0].tag, args[0].bits, args[1].tag, args[1].bits);
    case 3:
      return reinterpret_cast<KuraValue (*)(void*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(fn_ptr)(
          closure, args[0].tag, args[0].bits, args[1].tag, args[1].bits, args[2].tag, args[2].bits);
    case 4:
      return reinterpret_cast<KuraValue (*)(void*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t)>(fn_ptr)(closure, args[0].tag, args[0].bits, args[1].tag,
                                                               args[1].bits, args[2].tag, args[2].bits, args[3].tag,
                                                               args[3].bits);
    default:
      kura_rt_panic("command operation exceeds maximum supported argument count (4)");
  }
}

auto FindInlineArm(uint64_t cmd_hash, uint64_t op_hash) -> const HandlerArmEntry* {
  for (auto it = g_handlers.rbegin(); it != g_handlers.rend(); ++it) {
    if (!it->is_inline || it->cmd_hash != cmd_hash)
      continue;
    for (const auto& arm : it->arms) {
      if (arm.op_hash == op_hash)
        return &arm;
    }
  }
  return nullptr;
}
}  // namespace

extern "C" {
void kura_rt_coro_spawn(void* closure) {
  kura::rt::PhaseScope model_phase(kura::rt::Phase::kModel);
  void* fn_ptr = kura_rt_closure_fn(closure, 0);
  reinterpret_cast<KuraValue (*)(void*)>(fn_ptr)(closure);
}

void kura_rt_coro_yield(void* frame_ptr) {
  auto* hdr = static_cast<KuraFrameHeader*>(frame_ptr);
  g_yield_queue.push_back(KuraContinuation{nullptr, hdr->slot_index, hdr->generation});
}

void kura_rt_session_enter(void* session, KuraSessionGetStateFn get_fn, KuraSessionSetStateFn set_fn,
                           KuraSessionDispatchFn dispatch_fn) {
  g_session_stack.push_back(ActiveSessionHooks{session, get_fn, set_fn, dispatch_fn});
}

void kura_rt_session_leave() {
  if (!g_session_stack.empty())
    g_session_stack.pop_back();
}

void kura_rt_register_extern_cmd_sync(uint64_t cmd_hash, uint64_t op_hash, KuraExternCmdSyncFn fn, void* user_data) {
  g_extern_sync[OpKey(cmd_hash, op_hash)] = ExternCmdSyncEntry{fn, user_data};
}

void kura_rt_register_extern_cmd_async(uint64_t cmd_hash, uint64_t op_hash, KuraExternCmdAsyncFn fn,
                                       KuraExternCmdCancelFn on_cancel, void* user_data) {
  g_extern_async[OpKey(cmd_hash, op_hash)] = ExternCmdAsyncEntry{fn, on_cancel, user_data};
}

void* kura_rt_coro_alloc(uint64_t size, KuraResumeFn resume_fn, KuraDropFn drop_fn) {
  auto* hdr = static_cast<KuraFrameHeader*>(std::calloc(1, size));
  hdr->resume_fn = resume_fn;
  hdr->drop_fn = drop_fn;
  hdr->cancel_tag = g_current_cancel_tag;

  uint32_t idx = 0;
  for (; idx < g_slots.size(); ++idx) {
    if (!g_slots[idx].active)
      break;
  }
  if (idx == g_slots.size())
    g_slots.emplace_back();

  auto& slot = g_slots[idx];
  slot.frame = hdr;
  slot.active = true;
  slot.is_sleeping = false;
  hdr->slot_index = idx;
  hdr->generation = slot.generation;
  if (!g_session_stack.empty())
    slot.hooks = g_session_stack.back();
  return hdr;
}

void kura_rt_coro_free(void* frame_ptr) {
  auto* hdr = static_cast<KuraFrameHeader*>(frame_ptr);
  if (hdr->slot_index < g_slots.size() && g_slots[hdr->slot_index].frame == hdr) {
    auto& slot = g_slots[hdr->slot_index];
    slot.active = false;
    slot.is_sleeping = false;
    slot.frame = nullptr;
    slot.generation++;
  }
  std::free(hdr);
}

void kura_rt_coro_complete(void* frame_ptr, uint64_t ret_tag, uint64_t ret_bits) {
  auto* hdr = static_cast<KuraFrameHeader*>(frame_ptr);
  KuraValue res{ret_tag, ret_bits};
  if (hdr->out_slot != nullptr) {
    *static_cast<KuraValue*>(hdr->out_slot) = res;
  }

  if (hdr->parent != nullptr) {
    KuraFrameHeader* parent = hdr->parent;
    kura_rt_coro_free(hdr);
    parent->resume_fn(parent, &res);
  } else {
    kura_rt_coro_free(hdr);
  }
}

static constexpr uint64_t kStateCmdHash = kura::rt::HashName("State");
static constexpr uint64_t kGetOpHash = kura::rt::HashName("get");
static constexpr uint64_t kModifyOpHash = kura::rt::HashName("modify");
static constexpr uint64_t kHostCmdHash = kura::rt::HashName("Host");
static constexpr uint64_t kDispatchOpHash = kura::rt::HashName("dispatch");

KuraValue kura_rt_cmd_perform(uint64_t cmd_hash, uint64_t op_hash, bool is_extern, const KuraValue* args,
                              uint64_t arg_count) {
  kura::rt::PhaseScope model_phase(kura::rt::Phase::kModel);
  if (const auto* arm = FindInlineArm(cmd_hash, op_hash))
    return InvokeClosure(arm->closure, args, arg_count);

  if (cmd_hash == kStateCmdHash && !g_session_stack.empty()) {
    const auto& hook = g_session_stack.back();
    if (op_hash == kGetOpHash) {
      return hook.get_fn(hook.session);
    }

    if (op_hash == kModifyOpHash && arg_count >= 1) {
      KuraValue cur = hook.get_fn(hook.session);
      void* closure = reinterpret_cast<void*>(args[0].bits);
      KuraValue next = InvokeClosure(closure, &cur, 1);
      hook.set_fn(hook.session, next);
      return KuraValue{kura::rt::kTagNone, 0};
    }
  }

  if (cmd_hash == kHostCmdHash && op_hash == kDispatchOpHash && arg_count >= 1 && !g_session_stack.empty()) {
    const auto& hook = g_session_stack.back();
    hook.dispatch_fn(hook.session, args[0]);
    return KuraValue{kura::rt::kTagNone, 0};
  }

  kura_rt_panic("unhandled synchronous command operation");
}

void kura_rt_coro_suspend(void* frame_ptr, uint64_t cmd_hash, uint64_t op_hash, bool is_extern, const KuraValue* args,
                          uint64_t arg_count) {
  kura::rt::PhaseScope model_phase(kura::rt::Phase::kModel);
  auto* hdr = static_cast<KuraFrameHeader*>(frame_ptr);
  auto& slot = g_slots[hdr->slot_index];
  slot.pending_cmd_hash = cmd_hash;
  slot.pending_op_hash = op_hash;

  KuraContinuation cont{nullptr, hdr->slot_index, hdr->generation};

  // 1. Check inline `with handler` stack first (allows mocking extern commands in tests!)
  if (const auto* arm = FindInlineArm(cmd_hash, op_hash)) {
    g_active_cont_stack.push_back(cont);
    KuraValue res = InvokeClosure(arm->closure, args, arg_count);
    g_active_cont_stack.pop_back();
    if (arm->is_tail_resumptive) {
      hdr->resume_fn(hdr, &res);
    }
    return;
  }

  // 2. Built-in `Timer.sleep(ms)` handled directly by `kura_rt_coro_tick(dt)`
  if (cmd_hash == kTimerCmdHash && op_hash == kSleepOpHash && arg_count >= 1) {
    hdr->out_slot = nullptr;
    double ms = 0.0;
    std::memcpy(&ms, &args[0].bits, sizeof(double));
    slot.is_sleeping = true;
    slot.sleep_remaining_ms = ms;
    return;
  }

  // 3. Dispatch to registered `extern cmd` host callback
  if (is_extern) {
    const auto it = g_extern_async.find(OpKey(cmd_hash, op_hash));
    if (it != g_extern_async.end() && it->second.fn != nullptr) {
      hdr->out_slot = nullptr;
      it->second.fn(it->second.user_data, args, arg_count, cont);
      return;
    }
  }

  kura_rt_panic("unhandled coroutine command operation");
}

void kura_rt_coro_cancel_active() {
  if (g_active_cont_stack.empty())
    return;

  KuraContinuation cont = g_active_cont_stack.back();
  g_active_cont_stack.pop_back();
  kura_rt_coro_cancel(cont);
}

KuraValue kura_rt_coro_resume_active(uint64_t val_tag, uint64_t val_bits) {
  if (g_active_cont_stack.empty())
    kura_rt_panic("resume() called with no active continuation");

  KuraContinuation cont = g_active_cont_stack.back();
  kura_rt_coro_resume(cont, KuraValue{val_tag, val_bits});
  return KuraValue{kura::rt::kTagNone, 0};
}

void kura_rt_coro_resume(KuraContinuation cont, KuraValue result) {
  if (cont.slot_index >= g_slots.size())
    return;

  auto& slot = g_slots[cont.slot_index];
  if (!slot.active || slot.generation != cont.generation || slot.frame == nullptr)
    return;

  kura::rt::PhaseScope model_phase(kura::rt::Phase::kModel);
  const bool pushed_session = slot.hooks.session != nullptr;
  if (pushed_session)
    g_session_stack.push_back(slot.hooks);

  slot.is_sleeping = false;
  slot.frame->resume_fn(slot.frame, &result);

  if (pushed_session && !g_session_stack.empty())
    g_session_stack.pop_back();
}

void kura_rt_coro_cancel(KuraContinuation cont) {
  if (cont.slot_index >= g_slots.size())
    return;
  auto& slot = g_slots[cont.slot_index];
  if (!slot.active || slot.generation != cont.generation || slot.frame == nullptr)
    return;

  if (const auto it = g_extern_async.find(OpKey(slot.pending_cmd_hash, slot.pending_op_hash));
      it != g_extern_async.end() && it->second.on_cancel != nullptr) {
    it->second.on_cancel(it->second.user_data, cont);
  }

  slot.generation++;
  slot.active = false;
  slot.is_sleeping = false;
  KuraFrameHeader* frame = slot.frame;
  slot.frame = nullptr;
  frame->drop_fn(frame);
}

void kura_rt_coro_cancel_by_tag(uint32_t cancel_tag) {
  for (uint32_t i = 0; i < g_slots.size(); ++i) {
    if (g_slots[i].active && g_slots[i].frame && g_slots[i].frame->cancel_tag == cancel_tag) {
      kura_rt_coro_cancel(KuraContinuation{nullptr, i, g_slots[i].generation});
    }
  }
}

void kura_rt_coro_tick(double dt_seconds) {
  DrainYieldQueue();
  const double dt_ms = dt_seconds * 1000.0;
  for (uint32_t i = 0; i < g_slots.size(); ++i) {
    auto& slot = g_slots[i];
    if (!slot.active || !slot.is_sleeping)
      continue;
    slot.sleep_remaining_ms -= dt_ms;
    if (slot.sleep_remaining_ms <= 0.0) {
      kura_rt_coro_resume(KuraContinuation{nullptr, i, slot.generation}, KuraValue{kura::rt::kTagNone, 0});
    }
  }
}

void kura_rt_coro_reset() {
  for (uint32_t i = 0; i < g_slots.size(); ++i) {
    if (g_slots[i].active)
      kura_rt_coro_cancel(KuraContinuation{nullptr, i, g_slots[i].generation});
  }
  g_yield_queue.clear();
  g_handlers.clear();
  g_active_cont_stack.clear();
  g_current_cancel_tag = 0;
}

void kura_rt_handler_push(uint64_t cmd_hash, uint64_t arm_count) {
  HandlerFrame hf{};
  hf.is_inline = true;
  hf.cmd_hash = cmd_hash;
  hf.arms.resize(arm_count);
  g_handlers.push_back(std::move(hf));
}

void kura_rt_handler_set_arm(uint64_t idx, uint64_t op_hash, void* closure, bool is_co, bool is_tail_resumptive) {
  if (!g_handlers.empty() && idx < g_handlers.back().arms.size())
    g_handlers.back().arms[idx] = HandlerArmEntry{op_hash, closure, is_co, is_tail_resumptive};
}

void kura_rt_handler_push_scope(uint64_t tag, uint64_t bits) {
  HandlerFrame hf{};
  hf.is_inline = false;
  hf.prev_cancel_tag = g_current_cancel_tag;
  g_current_cancel_tag = static_cast<uint32_t>(tag & 0xFFFFFFFFULL);
  g_handlers.push_back(std::move(hf));
}

void kura_rt_handler_pop(bool is_inline) {
  if (g_handlers.empty())
    return;
  if (!is_inline)
    g_current_cancel_tag = g_handlers.back().prev_cancel_tag;
  g_handlers.pop_back();
}
}  // extern "C"
