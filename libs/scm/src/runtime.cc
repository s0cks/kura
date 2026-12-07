#include <cstdio>
#include <cstring>

#include "scheme.h"

using namespace scm;

namespace {
// Kept out of line: djeme_rt_tail_call must be able to musttail without any
// stack objects in its own frame.
[[gnu::noinline]] auto SlowTailCall(SchemeState* state, uint64_t callee, const uint64_t* args, uint32_t argc)
    -> uint64_t {
  uint64_t local[SchemeState::kMaxTailArgs];
  std::memcpy(local, args, sizeof(uint64_t) * argc);
  return djeme_rt_call(state, callee, local, argc);
}
}  // namespace

extern "C" {
uint64_t djeme_rt_make_closure(SchemeState* state, CompiledFn fn, const uint64_t* captures, uint32_t num_captures) {
  uint64_t* cap_copy = nullptr;
  if (num_captures > 0) {
    cap_copy =
        static_cast<uint64_t*>(state->GetActiveArena()->Allocate(sizeof(uint64_t) * num_captures, alignof(uint64_t)));
    std::memcpy(cap_copy, captures, sizeof(uint64_t) * num_captures);
  }
  auto* obj = state->GetActiveArena()->New<CompiledClosure>(fn, cap_copy, num_captures);
  return Value::FromObj(obj).raw;
}

void djeme_rt_closure_patch(uint64_t closure, uint32_t idx, uint64_t val) {
  static_cast<CompiledClosure*>(reinterpret_cast<HeapObj*>(closure))->captures[idx] = val;
}

uint64_t djeme_rt_call(SchemeState* state, uint64_t callee_raw, const uint64_t* args, uint32_t argc) {
  const Value callee{callee_raw};
  if (callee.GetTag() == Value::kTagObj && callee.raw != 0) {
    auto* obj = reinterpret_cast<HeapObj*>(callee.raw);
    if (obj->kind == ObjKind::kCompiledClosure) {
      auto* cc = static_cast<CompiledClosure*>(obj);
      return cc->fn(state, cc->captures, args, argc);
    }
  }
  return state->Apply(callee, std::span<const Value>(reinterpret_cast<const Value*>(args), argc)).raw;
}

uint64_t djeme_rt_call_global(SchemeState* state, uint32_t sym_id, const uint64_t* args, uint32_t argc) {
  return djeme_rt_call(state, state->GlobalEnv()->Lookup(sym_id).raw, args, argc);
}

uint64_t* djeme_rt_tail_buffer(SchemeState* state) {
  return state->TailBuffer();
}

// `callee_box` is the callee Value smuggled through a pointer-typed parameter:
// musttail needs this function's prototype to match the caller's exactly.
uint64_t djeme_rt_tail_call(SchemeState* state, const uint64_t* callee_box, const uint64_t* args, uint32_t argc) {
  const Value callee{reinterpret_cast<uint64_t>(callee_box)};
  if (callee.GetTag() == Value::kTagObj && callee.raw != 0) {
    auto* obj = reinterpret_cast<HeapObj*>(callee.raw);
    if (obj->kind == ObjKind::kCompiledClosure) {
      auto* cc = static_cast<CompiledClosure*>(obj);
      [[clang::musttail]] return cc->fn(state, cc->captures, args, argc);
    }
  }
  return SlowTailCall(state, callee.raw, args, argc);
}

uint64_t djeme_rt_cons(SchemeState* state, uint64_t car, uint64_t cdr) {
  return state->Cons(Value{car}, Value{cdr}).raw;
}

uint64_t djeme_rt_make_rest(SchemeState* state, const uint64_t* args, uint32_t nfixed, uint32_t argc) {
  Value rest = Value::Nil();
  for (uint32_t i = argc; i > nfixed; --i)
    rest = state->Cons(Value{args[i - 1]}, rest);
  return rest.raw;
}

uint64_t djeme_rt_arity_error(SchemeState*, const char* name, uint32_t expected, uint32_t got, uint32_t has_rest) {
  throw std::runtime_error(std::format("scheme: {} expects {}{} argument(s), got {}\n", name,
                                       has_rest != 0 ? "at least " : "", expected, got));
}

uint64_t djeme_rt_global_get(SchemeState* state, uint32_t sym_id) {
  return state->GlobalEnv()->Lookup(sym_id).raw;
}

void djeme_rt_global_set(SchemeState* state, uint32_t sym_id, uint64_t val) {
  state->GlobalEnv()->Define(sym_id, Value{val});
}
}  // extern "C"
