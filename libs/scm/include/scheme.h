#ifndef SCHEME_H
#define SCHEME_H

#include <algorithm>
#include <cassert>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/ExecutionEngine/Orc/ThreadSafeModule.h>
#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/Error.h>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include "compiler/frontend/span.h"
#include "compiler/frontend/syntax/ast.h"
#include "compiler/frontend/syntax/parser.h"
#include "djot.h"

#define DJEME_VERSION "0.0.0"

namespace scm {
class DjemeError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

using Symbol = uint32_t;
static constexpr const auto kInvalidSymbol = UINT32_MAX;

class Arena {
 public:
  static constexpr const size_t kDefaultBlockSize = 1024 * 64;
  static constexpr const size_t kDefaultAlignment = 8;

 private:
  struct Block {
    uint8_t* data = nullptr;
    size_t capacity = 0;
    size_t used = 0;
  };

  struct Finalizer {
    void* obj;
    void (*fn)(void*);
  };

  size_t block_size_ = kDefaultBlockSize;
  std::vector<Block> blocks_{};
  std::vector<Finalizer> finalizers_{};

  void RunFinalizers();

 public:
  explicit Arena(const size_t block_size = kDefaultBlockSize);
  Arena(Arena&& rhs) = delete;
  Arena(const Arena& rhs) = delete;
  ~Arena();

  void Reset();
  auto Allocate(const size_t sz, const size_t align = kDefaultAlignment) -> void*;

  template <typename T, typename... Args>
  auto New(Args&&... args) -> T* {
    void* ptr = Allocate(sizeof(T), alignof(T));
    T* obj = new (ptr) T(std::forward<Args>(args)...);
    if constexpr (!std::is_trivially_destructible_v<T>) {
      finalizers_.push_back({obj, [](void* p) {
                               static_cast<T*>(p)->~T();
                             }});
    }
    return obj;
  }

  auto InternString(std::string_view rhs) -> std::string_view {
    auto data = static_cast<char*>(Allocate(rhs.size() + 1, 1));
    std::memcpy(data, rhs.data(), rhs.size());
    data[rhs.size()] = '\0';
    return {data, rhs.size()};
  }

  auto operator=(Arena&& rhs) -> Arena& = delete;
  auto operator=(const Arena& rhs) -> Arena& = delete;
};

using RawValue = uint64_t;

struct Value {
  RawValue raw = 0;

  // clang-format off
  enum Tag : uint64_t {
    kTagObj    = 0b000,
    kTagFixnum = 0b001,
    kTagSymbol = 0b010,
    kTagImm    = 0b011,
    kTagNode   = 0b100,
    kTagSpan   = 0b101,
    kTagMask   = 0b111,
  };
  // clang-format on

  static inline constexpr auto Raw(const uint64_t raw, const Tag tag) noexcept -> RawValue {
    return (raw << 3) | tag;
  }

  enum Imm : RawValue {
#define IMM(Name, Value) k##Name = (Value##ULL << 3) | kTagImm

    IMM(False, 0),
    IMM(True, 1),
    IMM(Nil, 2),
    IMM(Eof, 3),
    IMM(Void, 4),
    IMM(Unbound, 5),
#undef IMM
  };

#define DEFINE_NEW(Name)                         \
  static inline constexpr auto Name() -> Value { \
    return {k##Name};                            \
  }

  DEFINE_NEW(False);
  DEFINE_NEW(True);
  DEFINE_NEW(Nil);
  DEFINE_NEW(Eof);
  DEFINE_NEW(Void);
  DEFINE_NEW(Unbound);
#undef DEFINE_NEW

  static inline constexpr auto Bool(const bool rhs) -> Value {
    return rhs ? True() : False();
  }

  static inline constexpr auto FromInt(const int64_t rhs) -> Value {
    return {(static_cast<uint64_t>(rhs) << 3) | kTagFixnum};
  }

  static inline constexpr auto FromSymbol(const Symbol rhs) -> Value {
    return {(static_cast<RawValue>(rhs) << 32) | kTagSymbol};
  }

  static inline constexpr auto FromNode(const kura::syntax::Node* p) -> Value {
    if (p == nullptr)
      return False();
    return {reinterpret_cast<uint64_t>(p) | kTagNode};
  }

  static inline constexpr auto FromObj(const void* p) -> Value {
    if (p == nullptr)
      return Nil();
    return {reinterpret_cast<uint64_t>(p)};
  }

  constexpr auto GetTag() const -> Tag {
    return static_cast<Tag>(raw & kTagMask);
  }

  constexpr auto IsTruthy() const -> bool {
    return raw != kFalse;
  }

  constexpr auto IsNil() const -> bool {
    return raw == kNil;
  }

  constexpr auto IsEof() const -> bool {
    return raw == kEof;
  }

  constexpr auto IsPair() const -> bool;

  constexpr auto IsInt() const -> bool {
    return GetTag() == kTagFixnum;
  }

  constexpr auto IsSymbol() const -> bool {
    return GetTag() == kTagSymbol;
  }

  constexpr auto IsNode() const -> bool {
    return GetTag() == kTagNode;
  }

  constexpr auto AsInt() const -> int64_t {
    return static_cast<int64_t>(raw) >> 3;
  }

  constexpr auto AsSymbol() const -> Symbol {
    return static_cast<Symbol>(raw >> 32);
  }

  inline auto AsNode() -> void* {
    return IsNode() ? reinterpret_cast<void*>(raw & ~kTagMask) : nullptr;
  }

  friend constexpr auto operator==(const Value& lhs, const Value& rhs) -> bool {
    return lhs.raw == rhs.raw;
  }

  friend constexpr auto operator!=(const Value& lhs, const Value& rhs) -> bool {
    return lhs.raw != rhs.raw;
  }
};

enum class ObjKind : uint8_t {
  kPair,
  kString,
  kClosure,
  kBuiltin,
  kTable,
  kSpan,
  kCompiledClosure,
};

struct HeapObj {
  ObjKind kind;

  explicit HeapObj(const ObjKind k) :
    kind(k) {}
  ~HeapObj() = default;
};

struct SpanObj : HeapObj {
  kura::Span span;

  explicit SpanObj(const kura::Span s) :
    HeapObj(ObjKind::kSpan),
    span(s) {}
  ~SpanObj() = default;
};

struct Pair : HeapObj {
  Value car;
  Value cdr;

  Pair(const Value first, const Value second) :
    HeapObj(ObjKind::kPair),
    car(first),
    cdr(second) {}
  ~Pair() = default;
};

struct StringObj : HeapObj {
  std::string_view view;

  explicit StringObj(const std::string_view v) :
    HeapObj(ObjKind::kString),
    view(v) {}
  ~StringObj() = default;
};

struct Env {
  Env* parent = nullptr;
  // The global env is a dense table indexed by Symbol, so global lookups (the
  // hot path for compiled code) are O(1).
  bool is_global = false;

  struct Binding {
    Symbol name;
    Value value;
  };

  std::vector<Binding> bindings{};
  std::vector<Value> dense{};

  explicit Env(Env* p = nullptr) :
    parent(p) {}
  ~Env() = default;

  void Define(Symbol sym, Value val) {
    if (is_global) {
      if (sym >= dense.size())
        dense.resize(static_cast<size_t>(sym) + 1, Value::Unbound());
      dense[sym] = val;
      return;
    }

    for (auto& b : bindings) {
      if (b.name == sym) {
        b.value = val;
        return;
      }
    }

    bindings.push_back({sym, val});
  }

  auto Lookup(Symbol sym) const -> Value {
    for (const Env* e = this; e != nullptr; e = e->parent) {
      if (e->is_global) {
        if (sym < e->dense.size() && e->dense[sym] != Value::Unbound())
          return e->dense[sym];
        continue;
      }

      for (const auto& b : e->bindings) {
        if (b.name == sym)
          return b.value;
      }
    }

    return Value::Void();
  }

  auto Set(Symbol sym, Value val) -> bool {
    for (Env* e = this; e != nullptr; e = e->parent) {
      if (e->is_global) {
        if (sym < e->dense.size() && e->dense[sym] != Value::Unbound()) {
          e->dense[sym] = val;
          return true;
        }
        continue;
      }

      for (auto& b : e->bindings) {
        if (b.name == sym) {
          b.value = val;
          return true;
        }
      }
    }

    return false;
  }
};

struct Closure : HeapObj {
  std::vector<Symbol> params{};
  Symbol rest = kInvalidSymbol;
  Value body;
  Env* env;

  Closure(std::vector<Symbol> p, Symbol r, Value b, Env* e) :
    HeapObj(ObjKind::kClosure),
    params(std::move(p)),
    rest(r),
    body(b),
    env(e) {}
  ~Closure() = default;
};

class AstReflector;
class SchemeState;
using BuiltinFn = std::function<Value(SchemeState&, std::span<const Value>)>;

struct Builtin : HeapObj {
  Symbol name;
  BuiltinFn fn;

  Builtin(Symbol n, BuiltinFn f) :
    HeapObj(ObjKind::kBuiltin),
    name(n),
    fn(f) {}
  ~Builtin() = default;
};

struct TableObj : HeapObj {
  std::unordered_map<uint64_t, Value> data{};

  TableObj() :
    HeapObj(ObjKind::kTable) {}
  ~TableObj() = default;
};

inline constexpr auto Value::IsPair() const -> bool {
  return GetTag() == kTagObj && raw != 0 && reinterpret_cast<const HeapObj*>(raw)->kind == ObjKind::kPair;
}

static inline auto Car(const Value rhs) -> Value {
  assert(reinterpret_cast<Pair*>(rhs.raw));
  return reinterpret_cast<Pair*>(rhs.raw)->car;
}

static inline auto Cdr(const Value rhs) -> Value {
  return reinterpret_cast<Pair*>(rhs.raw)->cdr;
}

#define FOR_EACH_BUILTIN_SCHEME_SYMBOL(V) \
  V(quote)                                \
  V(quasiquote)                           \
  V(unquote)                              \
  V(unquote_splicing)                     \
  V(if)                                   \
  V(when)                                 \
  V(unless)                               \
  V(cond)                                 \
  V(else)                                 \
  V(case)                                 \
  V(and)                                  \
  V(or)                                   \
  V(begin)                                \
  V(define)                               \
  V(set)                                  \
  V(lambda)                               \
  V(let)                                  \
  V(let_star)

static inline auto ExtractString(Value v) -> std::string_view {
  if (v.GetTag() == Value::kTagObj && v.raw != 0) {
    const auto* obj = reinterpret_cast<const HeapObj*>(v.raw);
    if (obj->kind == ObjKind::kString) {
      return static_cast<const StringObj*>(obj)->view;
    }
  }
  return "";
}

static inline auto ExtractSpan(Value v) -> kura::Span {
  if (v.GetTag() == Value::kTagObj && v.raw != 0) {
    const auto* obj = reinterpret_cast<const HeapObj*>(v.raw);
    if (obj->kind == ObjKind::kSpan) {
      return static_cast<const SpanObj*>(obj)->span;
    }
  }
  return kura::Span{};
}

struct AssertionError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

using CompiledFn = uint64_t (*)(SchemeState* state, const uint64_t* captures, const uint64_t* args, uint32_t argc);

// Descriptor emitted by kura-scmc into the object file (one per unit). The
// compiled code never bakes in Symbol ids or heap pointers: instead it reads
// them from `symbol_ids` / `literals`, which LoadUnit() fills in at load time.
struct CompiledUnit {
  static constexpr uint32_t kAbiVersion = 1;

  uint32_t abi_version;
  uint32_t num_symbols;
  const char* const* symbol_names;
  uint32_t* symbol_ids;
  uint32_t num_literals;
  const char* const* literal_src;
  uint64_t* literals;
  CompiledFn init;
};

class SchemeState {
  friend class SchemeTest;

  Arena persistent_arena_{};
  Arena scratch_arena_{};
  Arena* active_arena_ = &persistent_arena_;
  const kura::syntax::SourceFile* current_source_ = nullptr;

  std::unordered_map<std::string_view, Symbol> sym_to_id_{};
  std::vector<std::string_view> id_to_sym_{};
  Env* global_env_ = nullptr;
  AstReflector* reflector_ = nullptr;
  uint64_t tail_args_[32] = {};

#define DEFINE_SYMBOL_FIELD(Name) Symbol sym_##Name##_;

  FOR_EACH_BUILTIN_SCHEME_SYMBOL(DEFINE_SYMBOL_FIELD)
#undef DEFINE_SYMBOL_FIELD

  static inline auto EqualValues(Value a, Value b) -> bool {
    if (a.raw == b.raw)
      return true;
    if (a.IsPair() && b.IsPair())
      return EqualValues(Car(a), Car(b)) && EqualValues(Cdr(a), Cdr(b));
    if (a.GetTag() == Value::kTagObj && b.GetTag() == Value::kTagObj) {
      const auto* oa = reinterpret_cast<const HeapObj*>(a.raw);
      const auto* ob = reinterpret_cast<const HeapObj*>(b.raw);
      if (oa->kind == ObjKind::kString && ob->kind == ObjKind::kString) {
        return static_cast<const StringObj*>(oa)->view == static_cast<const StringObj*>(ob)->view;
      }
    }
    return false;
  }

  void RegisterBuiltins();

 public:
  struct ScopedScratch {
    SchemeState& vm;
    Arena* prev;
    explicit ScopedScratch(SchemeState& v) :
      vm(v),
      prev(v.active_arena_) {
      vm.scratch_arena_.Reset();
      vm.active_arena_ = &vm.scratch_arena_;
    }
    ~ScopedScratch() {
      vm.active_arena_ = prev;
    }
  };

 public:
  SchemeState();
  ~SchemeState();

  void SetCurrentSource(const kura::syntax::SourceFile* rhs) {
    current_source_ = rhs;
  }

  auto GlobalEnv() const -> Env* {
    return global_env_;
  }

  auto GetActiveArena() const -> Arena* {
    return active_arena_;
  }

  auto SymbolName(Symbol id) const -> std::string_view {
    return id_to_sym_[id];
  }

  auto Cons(Value a, Value d) -> Value {
    return Value::FromObj(active_arena_->New<Pair>(a, d));
  }

  auto MakeString(std::string_view sv) -> Value {
    return Value::FromObj(active_arena_->New<StringObj>(active_arena_->InternString(sv)));
  }

  auto MakeSpan(const kura::Span s) -> Value {
    return Value::FromObj(active_arena_->New<SpanObj>(s));
  }

  static constexpr uint32_t kMaxTailArgs = 32;

  // Scratch space for compiled tail calls: args are written here (never to the
  // caller's stack frame, which is gone by the time the callee runs) and the
  // callee copies its params out on entry.
  auto TailBuffer() -> uint64_t* {
    return tail_args_;
  }

  auto MakeTable() -> Value;

  // Calls any callable value (builtin, interpreted closure, compiled closure).
  auto Apply(Value proc, std::span<const Value> args) -> Value;

  // Resolves the unit's symbols and literals against this state, then runs its
  // top-level code (which defines the unit's globals).
  auto LoadUnit(const CompiledUnit& unit) -> Value;

  auto AppendLists(Value a, Value b) -> Value;
  void DefineBuiltin(std::string_view name, BuiltinFn fn);
  auto Intern(std::string_view name) -> Symbol;
  auto ExpandQuasiquote(Value form, Env* env, int depth) -> Value;
  auto Eval(Value expr, Env* env) -> Value;
  void RegisterPrelude(const std::string_view rhs);
  void RegisterDiagnosticBuiltins(kura::syntax::DiagnosticList& diagnostics);
};

struct DocTest {
  std::string name{};
  size_t line = 0;
  bool should_fail = false;
  bool is_no_run = false;
  std::string code{};
};

struct ExtractedDjot {
  std::string text;
  std::vector<uint32_t> line_map{0};  // 1-indexed: line_map[1] -> 1-based .djtss line
};

auto ExtractDjotDoc(std::string_view src) -> ExtractedDjot;
auto CollectDjemeDocTests(const djot::DocumentPtr& doc) -> std::vector<DocTest>;

class Reader {
  SchemeState& state_;
  std::string_view src_;
  size_t pos_ = 0;

  void SkipTrivia();
  auto ReadAtom() -> Value;
  auto ReadString() -> Value;
  auto ReadMultiString() -> Value;
  auto ReadList(char close_char) -> Value;

  auto WrapQuote(std::string_view sym_name) -> Value {
    Value datum = Read();
    return state_.Cons(Value::FromSymbol(state_.Intern(sym_name)), state_.Cons(datum, Value::Nil()));
  }

  inline auto IsEndOfMultiString() const -> bool {
    return pos_ < (src_.size() - 2) && !(src_[pos_ + 0] == '|' && src_[pos_ + 1] == '|' && src_[pos_ + 2] == '|');
  }

 public:
  Reader(SchemeState& vm, std::string_view src) :
    state_(vm),
    src_(src) {}
  ~Reader() = default;

  auto Read() -> Value;
};

class SchemeJit {
 private:
  scm::SchemeState state_{};
  std::unique_ptr<llvm::orc::LLJIT> jit_{};
  size_t eval_counter_ = 0;

 public:
  SchemeJit();
  ~SchemeJit() = default;

  auto State() -> scm::SchemeState& {
    return state_;
  }

  auto State() const -> const scm::SchemeState& {
    return state_;
  }

  void LoadPrelude(const std::string_view rhs);
  auto EvalSource(const std::string_view rhs) -> scm::Value;
};

// Thrown by ClosureConverter for malformed or unsupported source forms.
class ConvertError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Renders a datum as text that Reader can read back (used to serialize quoted
// literals into the object file).
auto DatumToString(const SchemeState& state, Value v) -> std::string;

enum class VarKind : uint8_t { kParam, kLocal, kCapture, kGlobal };

struct VarRefInfo {
  VarKind kind;
  uint32_t index;  // param index, alloca slot, capture index, or global Symbol
  Symbol sym;
};

struct CoreExpr;
using CoreExprPtr = std::unique_ptr<CoreExpr>;

// Either an immediate (lit_index < 0, `raw_val` is position independent) or an
// index into the unit's literal table.
struct LitExpr {
  uint64_t raw_val = 0;
  int32_t lit_index = -1;
};

struct RefExpr {
  VarRefInfo var;
};

struct SetGlobExpr {
  Symbol sym;
  CoreExprPtr val;
};

struct IfExpr {
  CoreExprPtr cond, then_br, else_br;
};

struct BeginExpr {
  std::vector<CoreExprPtr> seq;
};

struct LetBinding {
  Symbol name;
  uint32_t slot;
  CoreExprPtr init;
};
struct LetExpr {
  std::vector<LetBinding> bindings;
  CoreExprPtr body;
  bool recursive = false;  // internal defines: closures may refer to the group
};

struct CaseArm {
  std::vector<LitExpr> datums;
  CoreExprPtr body;
};  // empty datums = else

struct CaseExpr {
  CoreExprPtr key;
  std::vector<CaseArm> arms;
};

struct CallExpr {
  CoreExprPtr callee;
  std::vector<CoreExprPtr> args;
  bool is_tail = false;
  bool self_tail = false;  // tail call to the enclosing lambda: becomes a loop
};

struct ClosureExpr {
  uint32_t lambda_id;
  std::vector<VarRefInfo> captures;
};

struct CoreExpr {
  std::variant<LitExpr, RefExpr, SetGlobExpr, IfExpr, BeginExpr, LetExpr, CaseExpr, CallExpr, ClosureExpr> node;
};

struct HoistedLambda {
  uint32_t id = 0;
  std::string symbol_name;
  Symbol name = kInvalidSymbol;  // the `define`d name, if any
  std::vector<Symbol> params;
  Symbol rest_param = kInvalidSymbol;
  std::vector<Symbol> captures;
  uint32_t num_local_slots = 0;
  CoreExprPtr body;
};

struct CoreProgram {
  std::vector<HoistedLambda> lambdas{};
  std::vector<Value> literals{};
  // Top-level `(define (f ...) ...)` that is defined exactly once: calls to it
  // can be direct (and inlined by LLVM). Maps global name -> lambda id.
  std::unordered_map<Symbol, uint32_t> known_fns{};
  // Every global name the unit defines; builtin-primitive inlining is disabled
  // for these.
  std::unordered_set<Symbol> defined_globals{};
};

class ClosureConverter {
  SchemeState& vm_;
  CoreProgram prog_{};
  uint64_t tmp_counter_ = 0;
  std::unordered_map<Symbol, uint32_t> def_count_{};
  std::unordered_map<uint64_t, int32_t> literal_idx_{};

  struct LexicalScope {
    LexicalScope* parent = nullptr;
    uint32_t lambda_id = 0;
    Symbol self_name = kInvalidSymbol;
    bool global_self = false;  // self_name is a once-defined top-level fn
    std::unordered_map<Symbol, uint32_t> params{};
    std::unordered_map<Symbol, uint32_t> locals{};
    std::vector<Symbol> captures{};
    std::unordered_map<Symbol, uint32_t> capture_idx{};
    uint32_t next_slot = 0;

    auto Resolve(Symbol sym) -> VarRefInfo;
  };

  auto MakeGlobalCall(const std::string_view fn_name, std::vector<CoreExprPtr> args, const bool is_tail)
      -> CoreExprPtr {
    const Symbol sym = vm_.Intern(fn_name);
    auto callee = std::make_unique<CoreExpr>(CoreExpr{RefExpr{VarRefInfo{VarKind::kGlobal, sym, sym}}});
    return std::make_unique<CoreExpr>(CoreExpr{CallExpr{std::move(callee), std::move(args), is_tail}});
  }

  [[noreturn]] void Fail(const std::string& msg, Value form) const;
  auto MakeLit(Value v) -> LitExpr;
  void CountDefines(Value form);
  auto ConvertLambda(Value params, Value body, LexicalScope* scope, Symbol name) -> CoreExprPtr;
  auto ConvertLet(Value args, LexicalScope* scope, bool is_tail, bool sequential) -> CoreExprPtr;
  auto ConvertQuasiquote(const Value form, LexicalScope* scope, const int depth) -> CoreExprPtr;

 public:
  explicit ClosureConverter(SchemeState& vm) :
    vm_(vm) {}

  auto Convert(Value expr, LexicalScope* scope, bool is_tail) -> CoreExprPtr;
  auto ConvertBegin(Value forms, LexicalScope* scope, bool is_tail) -> CoreExprPtr;
  auto ConvertSequence(std::span<const Value> forms, LexicalScope* scope, const bool is_tail) -> CoreExprPtr;
  auto CompileTopLevel(std::span<const Value> top_forms, const std::string_view entry_name = "kura_lint_rules_init")
      -> CoreProgram;
};

class SchemeLlvmEmitter {
  SchemeState& state_;

  llvm::LLVMContext& lctx_;
  llvm::Module& mod_;
  llvm::IRBuilder<> builder_;
  std::string prefix_;

  llvm::Type* i64_ty_;
  llvm::Type* i32_ty_;
  llvm::Type* ptr_ty_;
  llvm::FunctionType* fn_ty_;

  // Runtime function declarations
  llvm::FunctionCallee rt_make_closure_;
  llvm::FunctionCallee rt_call_;
  llvm::FunctionCallee rt_call_global_;
  llvm::FunctionCallee rt_tail_call_;
  llvm::FunctionCallee rt_tail_buffer_;
  llvm::FunctionCallee rt_global_get_;
  llvm::FunctionCallee rt_global_set_;
  llvm::FunctionCallee rt_cons_;
  llvm::FunctionCallee rt_make_rest_;
  llvm::FunctionCallee rt_arity_error_;
  llvm::FunctionCallee rt_closure_patch_;

  // Per-unit tables (filled at load time by SchemeState::LoadUnit)
  const CoreProgram* prog_ = nullptr;
  std::vector<Symbol> unit_syms_{};
  std::unordered_map<Symbol, uint32_t> sym_index_{};
  llvm::ArrayType* symids_ty_ = nullptr;
  llvm::GlobalVariable* symids_gv_ = nullptr;
  llvm::ArrayType* lits_ty_ = nullptr;
  llvm::GlobalVariable* lits_gv_ = nullptr;

  // Per-function emission state
  const HoistedLambda* cur_lam_ = nullptr;
  llvm::Function* cur_fn_ = nullptr;
  llvm::BasicBlock* loop_bb_ = nullptr;
  llvm::Value* arg_ctx_ = nullptr;
  llvm::Value* arg_captures_ = nullptr;
  llvm::Value* arg_args_ = nullptr;
  llvm::Value* arg_argc_ = nullptr;
  std::vector<llvm::AllocaInst*> param_slots_{};
  std::vector<llvm::AllocaInst*> local_slots_{};
  std::vector<llvm::Function*> compiled_fns_{};

  auto ConstI64(uint64_t v) -> llvm::Constant* {
    return llvm::ConstantInt::get(i64_ty_, v);
  }

  auto ConstI32(uint32_t v) -> llvm::Constant* {
    return llvm::ConstantInt::get(i32_ty_, v);
  }

  void CollectSymbols(const CoreExpr& e);
  auto SymId(Symbol compile_sym) -> llvm::Value*;
  auto LitValue(const LitExpr& lit) -> llvm::Value*;
  auto EntryAlloca(llvm::Type* ty, uint32_t count, const char* name) -> llvm::AllocaInst*;
  auto BoolValue(llvm::Value* i1) -> llvm::Value*;
  auto EmitVarLoad(const VarRefInfo& var) -> llvm::Value*;
  auto EmitCall(const CallExpr& call) -> llvm::Value*;
  auto EmitPrimitive(std::string_view name, std::span<llvm::Value* const> args) -> llvm::Value*;
  auto EmitArgBuffer(std::span<llvm::Value* const> args) -> llvm::Value*;
  auto EmitTailCall(llvm::Value* callee, std::span<llvm::Value* const> args) -> llvm::Value*;

 public:
  SchemeLlvmEmitter(SchemeState& state, llvm::LLVMContext& lctx, llvm::Module& mod,
                    std::string unit_prefix = "kura_lint_rules");
  ~SchemeLlvmEmitter() = default;

  // Emits every lambda plus the `<prefix>_unit` descriptor (a CompiledUnit).
  void EmitProgram(const CoreProgram& program);
  void EmitLambda(const HoistedLambda& lam);
  auto EmitExpr(const CoreExpr& expr) -> llvm::Value*;
};

struct CompiledClosure : HeapObj {
  CompiledFn fn;
  uint64_t* captures;
  uint32_t num_captures;

  CompiledClosure(CompiledFn f, uint64_t* caps, uint32_t n) :
    HeapObj(ObjKind::kCompiledClosure),
    fn(f),
    captures(caps),
    num_captures(n) {}
};
}  // namespace scm

extern "C" {
uint64_t djeme_rt_make_closure(scm::SchemeState* state, scm::CompiledFn fn, const uint64_t* captures,
                               uint32_t num_captures);
uint64_t djeme_rt_call(scm::SchemeState* state, uint64_t callee, const uint64_t* args, uint32_t argc);
uint64_t djeme_rt_tail_call(scm::SchemeState* state, const uint64_t* callee_box, const uint64_t* args, uint32_t argc);
uint64_t djeme_rt_call_global(scm::SchemeState* state, uint32_t sym_id, const uint64_t* args, uint32_t argc);
uint64_t* djeme_rt_tail_buffer(scm::SchemeState* state);
uint64_t djeme_rt_cons(scm::SchemeState* state, uint64_t car, uint64_t cdr);
uint64_t djeme_rt_make_rest(scm::SchemeState* state, const uint64_t* args, uint32_t nfixed, uint32_t argc);
uint64_t djeme_rt_arity_error(scm::SchemeState* state, const char* name, uint32_t expected, uint32_t got,
                              uint32_t has_rest);
void djeme_rt_closure_patch(uint64_t closure, uint32_t idx, uint64_t val);
uint64_t djeme_rt_global_get(scm::SchemeState* state, uint32_t sym_id);
void djeme_rt_global_set(scm::SchemeState* state, uint32_t sym_id, uint64_t val);
}  // extern "C"

#endif  // SCHEME_H
