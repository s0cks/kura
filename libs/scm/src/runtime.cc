#include <cstring>

#include "scheme.h"

namespace scm {}

using namespace scm;

extern "C" {
uint64_t kura_rt_make_closure(SchemeState* state, CompiledFn fn, const uint64_t* captures, uint32_t num_captures) {
  uint64_t* cap_copy = nullptr;
  if (num_captures > 0) {
    cap_copy =
        static_cast<uint64_t*>(state->GetActiveArena()->Allocate(sizeof(uint64_t) * num_captures, alignof(uint64_t)));
    std::memcpy(cap_copy, captures, sizeof(uint64_t) * num_captures);
  }
  auto* obj = state->GetActiveArena()->New<CompiledClosure>(fn, cap_copy, num_captures);
  return Value::FromObj(obj).raw;
}

uint64_t kura_rt_call(SchemeState* state, uint64_t callee_raw, const uint64_t* args, uint32_t argc) {
  Value callee{callee_raw};
  if (callee.GetTag() != Value::kTagObj || callee.raw == 0)
    return Value::Void().raw;

  auto* obj = reinterpret_cast<HeapObj*>(callee.raw);
  std::span<const Value> arg_span(reinterpret_cast<const Value*>(args), argc);

  if (obj->kind == ObjKind::kCompiledClosure) {
    auto* cc = static_cast<CompiledClosure*>(obj);
    return cc->fn(state, cc->captures, args, argc);
  }
  if (obj->kind == ObjKind::kBuiltin) {
    return static_cast<Builtin*>(obj)->fn(*state, arg_span).raw;
  }
  if (obj->kind == ObjKind::kClosure) {
    // Interop: compiled code can seamlessly call interpreted prelude closures
    auto* clo = static_cast<Closure*>(obj);
    Env* call_env = state->GetActiveArena()->New<Env>(clo->env);
    for (size_t i = 0; i < clo->params.size() && i < argc; ++i) {
      call_env->Define(clo->params[i], arg_span[i]);
    }
    if (clo->rest != kInvalidSymbol) {
      Value rest_list = Value::Nil();
      for (size_t i = argc; i > clo->params.size(); --i) {
        rest_list = state->Cons(arg_span[i - 1], rest_list);
      }
      call_env->Define(clo->rest, rest_list);
    }
    Value body_begin = state->Cons(Value::FromSymbol(state->Intern("begin")), clo->body);
    return state->Eval(body_begin, call_env).raw;
  }
  return Value::Void().raw;
}

uint64_t kura_rt_tail_call(SchemeState* state, const uint64_t* callee_box, const uint64_t* args, uint32_t argc) {
  Value callee{*callee_box};
  if (callee.GetTag() == Value::kTagObj && callee.raw != 0) {
    auto* obj = reinterpret_cast<HeapObj*>(callee.raw);
    if (obj->kind == ObjKind::kCompiledClosure) {
      auto* cc = static_cast<CompiledClosure*>(obj);
      [[clang::musttail]] return cc->fn(state, cc->captures, args, argc);
    }
  }
  return kura_rt_call(state, callee.raw, args, argc);
}

uint64_t kura_rt_global_get(SchemeState* state, uint32_t sym_id) {
  return state->GlobalEnv()->Lookup(sym_id).raw;
}

void kura_rt_global_set(SchemeState* state, uint32_t sym_id, uint64_t val) {
  state->GlobalEnv()->Define(sym_id, Value{val});
}
}  // extern "C"
