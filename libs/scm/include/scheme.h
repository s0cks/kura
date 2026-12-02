#ifndef SCHEME_H
#define SCHEME_H

#include <algorithm>
#include <cassert>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "compiler/frontend/span.h"
#include "compiler/frontend/syntax/ast.h"

namespace scm {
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

  size_t block_size_ = kDefaultBlockSize;
  std::vector<Block> blocks_{};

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
    return new (ptr) T(std::forward<Args>(args)...);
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
};

enum class ObjKind : uint8_t {
  kPair,
  kString,
  kClosure,
  kBuiltin,
  kTable,
  kSpan,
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

  struct Binding {
    Symbol name;
    Value value;
  };

  std::vector<Binding> bindings{};

  explicit Env(Env* p = nullptr) :
    parent(p) {}
  ~Env() = default;

  void Define(Symbol sym, Value val) {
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
      for (const auto& b : e->bindings) {
        if (b.name == sym)
          return b.value;
      }
    }

    return Value::Void();
  }

  auto Set(Symbol sym, Value val) -> bool {
    for (Env* e = this; e != nullptr; e = e->parent) {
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

class SchemeState {
  friend class SchemeTest;

  Arena persistent_arena_{};
  Arena scratch_arena_{};
  Arena* active_arena_ = &persistent_arena_;

  std::unordered_map<std::string_view, Symbol> sym_to_id_{};
  std::vector<std::string_view> id_to_sym_{};
  Env* global_env_ = nullptr;
  AstReflector* reflector_ = nullptr;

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
  void RegisterPrelude();

 public:
  SchemeState();
  ~SchemeState();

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

  auto GetActiveArena() const -> Arena* {
    return active_arena_;
  }

  void DefineBuiltin(std::string_view name, BuiltinFn fn) {
    Symbol sym = Intern(name);
    global_env_->Define(sym, Value::FromObj(persistent_arena_.New<Builtin>(sym, fn)));
  }

  auto Intern(std::string_view name) -> Symbol {
    if (auto it = sym_to_id_.find(name); it != sym_to_id_.end())
      return it->second;

    std::string_view owned = persistent_arena_.InternString(name);
    Symbol id = static_cast<Symbol>(id_to_sym_.size());
    id_to_sym_.push_back(owned);
    sym_to_id_.emplace(owned, id);
    return id;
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

  auto AppendLists(Value a, Value b) -> Value {
    if (a.IsNil())
      return b;
    return Cons(Car(a), AppendLists(Cdr(a), b));
  }

  auto ExpandQuasiquote(Value form, Env* env, int depth) -> Value {
    if (!form.IsPair())
      return form;

    Value head = Car(form);
    if (head.IsSymbol()) {
      Symbol s = head.AsSymbol();
      if (s == sym_unquote_ && depth == 0)
        return Eval(Car(Cdr(form)), env);

      if (s == sym_quasiquote_)
        return Cons(head, Cons(ExpandQuasiquote(Car(Cdr(form)), env, depth + 1), Value::Nil()));

      if (s == sym_unquote_)
        return Cons(head, Cons(ExpandQuasiquote(Car(Cdr(form)), env, depth - 1), Value::Nil()));
    }

    if (head.IsPair() && Car(head).IsSymbol() && Car(head).AsSymbol() == sym_unquote_splicing_ && depth == 0) {
      Value spliced = Eval(Car(Cdr(head)), env);
      Value rest = ExpandQuasiquote(Cdr(form), env, depth);
      return AppendLists(spliced, rest);
    }

    return Cons(ExpandQuasiquote(head, env, depth), ExpandQuasiquote(Cdr(form), env, depth));
  }

  void RegisterDiagnosticBuiltins(kura::syntax::DiagnosticList& diagnostics);
  auto GlobalEnv() const -> Env* {
    return global_env_;
  }

  auto Eval(Value expr, Env* env) -> Value {
    while (true) {
      if (expr.IsSymbol())
        return env->Lookup(expr.AsSymbol());

      if (!expr.IsPair())
        return expr;

      Value op = Car(expr);
      Value args = Cdr(expr);

      if (op.IsSymbol()) {
        Symbol sym = op.AsSymbol();

        if (sym == sym_quote_)
          return Car(args);

        if (sym == sym_let_star_) {
          Env* cur_env = env;
          for (Value b = Car(args); b.IsPair(); b = Cdr(b)) {
            Value pair = Car(b);
            Env* next_env = active_arena_->New<Env>(cur_env);
            next_env->Define(Car(pair).AsSymbol(), Eval(Car(Cdr(pair)), cur_env));
            cur_env = next_env;
          }
          env = cur_env;
          expr = Cons(Value::FromSymbol(sym_begin_), Cdr(args));
          continue;
        }

        if (sym == sym_quasiquote_)
          return ExpandQuasiquote(Car(args), env, 0);

        if (sym == sym_if_) {
          Value cond = Eval(Car(args), env);
          Value branch = Cdr(args);
          if (cond.IsTruthy()) {
            expr = Car(branch);
            continue;
          }

          Value else_part = Cdr(branch);
          if (else_part.IsNil())
            return Value::Void();

          expr = Car(else_part);
          continue;
        }

        if (sym == sym_when_ || sym == sym_unless_) {
          bool take = Eval(Car(args), env).IsTruthy();
          if (sym == sym_unless_)
            take = !take;

          if (!take)
            return Value::Void();

          expr = Cons(Value::FromSymbol(sym_begin_), Cdr(args));
          continue;
        }

        if (sym == sym_and_) {
          if (args.IsNil())
            return Value::True();

          while (!Cdr(args).IsNil()) {
            Value v = Eval(Car(args), env);
            if (!v.IsTruthy())
              return v;

            args = Cdr(args);
          }

          expr = Car(args);
          continue;
        }

        if (sym == sym_or_) {
          if (args.IsNil())
            return Value::False();

          while (!Cdr(args).IsNil()) {
            Value v = Eval(Car(args), env);
            if (v.IsTruthy())
              return v;

            args = Cdr(args);
          }

          expr = Car(args);
          continue;
        }

        if (sym == sym_begin_) {
          if (args.IsNil())
            return Value::Void();

          while (!Cdr(args).IsNil()) {
            Eval(Car(args), env);
            args = Cdr(args);
          }

          expr = Car(args);
          continue;
        }

        if (sym == sym_cond_) {
          bool matched = false;
          for (Value clause = args; clause.IsPair(); clause = Cdr(clause)) {
            Value c = Car(clause);
            Value test = Car(c);
            if ((test.IsSymbol() && test.AsSymbol() == sym_else_) || Eval(test, env).IsTruthy()) {
              expr = Cons(Value::FromSymbol(sym_begin_), Cdr(c));
              matched = true;
              break;
            }
          }

          if (matched)
            continue;

          return Value::Void();
        }

        if (sym == sym_case_) {
          Value key = Eval(Car(args), env);
          bool matched = false;
          for (Value clause = Cdr(args); clause.IsPair(); clause = Cdr(clause)) {
            Value c = Car(clause);
            Value datums = Car(c);
            if (datums.IsSymbol() && datums.AsSymbol() == sym_else_) {
              expr = Cons(Value::FromSymbol(sym_begin_), Cdr(c));
              matched = true;
              break;
            }

            for (Value d = datums; d.IsPair(); d = Cdr(d)) {
              if (Car(d) == key) {
                expr = Cons(Value::FromSymbol(sym_begin_), Cdr(c));
                matched = true;
                break;
              }
            }

            if (matched)
              break;
          }

          if (matched)
            continue;

          return Value::Void();
        }

        if (sym == sym_let_) {
          Env* inner = active_arena_->New<Env>(env);
          for (Value b = Car(args); b.IsPair(); b = Cdr(b)) {
            Value pair = Car(b);
            inner->Define(Car(pair).AsSymbol(), Eval(Car(Cdr(pair)), env));
          }

          env = inner;
          expr = Cons(Value::FromSymbol(sym_begin_), Cdr(args));
          continue;
        }

        if (sym == sym_define_) {
          Value target = Car(args);
          if (target.IsPair()) {
            Symbol fn_name = Car(target).AsSymbol();
            Value lam = Cons(Value::FromSymbol(sym_lambda_), Cons(Cdr(target), Cdr(args)));
            env->Define(fn_name, Eval(lam, env));
          } else {
            env->Define(target.AsSymbol(), Eval(Car(Cdr(args)), env));
          }

          return Value::Void();
        }

        if (sym == sym_set_) {
          env->Set(Car(args).AsSymbol(), Eval(Car(Cdr(args)), env));
          return Value::Void();
        }

        if (sym == sym_lambda_) {
          std::vector<Symbol> params;
          Symbol rest = kInvalidSymbol;
          Value p = Car(args);
          while (p.IsPair()) {
            params.push_back(Car(p).AsSymbol());
            p = Cdr(p);
          }

          if (p.IsSymbol())
            rest = p.AsSymbol();

          return Value::FromObj(active_arena_->New<Closure>(std::move(params), rest, Cdr(args), env));
        }
      }

      Value proc = Eval(op, env);
      std::vector<Value> eval_args;
      for (Value a = args; a.IsPair(); a = Cdr(a)) {
        eval_args.push_back(Eval(Car(a), env));
      }

      if (proc.GetTag() == Value::kTagObj) {
        auto* obj = reinterpret_cast<HeapObj*>(proc.raw);
        if (obj->kind == ObjKind::kBuiltin) {
          return static_cast<Builtin*>(obj)->fn(*this, eval_args);
        }

        if (obj->kind == ObjKind::kClosure) {
          auto* clo = static_cast<Closure*>(obj);
          Env* call_env = active_arena_->New<Env>(clo->env);
          size_t fixed = clo->params.size();
          for (size_t i = 0; i < fixed && i < eval_args.size(); ++i) {
            call_env->Define(clo->params[i], eval_args[i]);
          }

          if (clo->rest != kInvalidSymbol) {
            Value rest_list = Value::Nil();
            for (size_t i = eval_args.size(); i > fixed; --i) {
              rest_list = Cons(eval_args[i - 1], rest_list);
            }

            call_env->Define(clo->rest, rest_list);
          }

          env = call_env;
          expr = Cons(Value::FromSymbol(sym_begin_), clo->body);
          continue;
        }
      }

      return Value::Void();
    }
  }
};

class Reader {
  SchemeState& state_;
  std::string_view src_;
  size_t pos_ = 0;

  void SkipTrivia() {
    while (pos_ < src_.size()) {
      char c = src_[pos_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        ++pos_;
      } else if (c == ';') {
        while (pos_ < src_.size() && src_[pos_] != '\n')
          ++pos_;
      } else {
        break;
      }
    }
  }

  static inline auto IsDelimiter(char c) -> bool {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '(' || c == ')' || c == '[' || c == ']' ||
           c == '"' || c == ';' || c == '\'' || c == '`' || c == ',';
  }

  auto ReadString() -> Value {
    ++pos_;  // skip opening '"'
    std::string buf{};
    while (pos_ < src_.size() && src_[pos_] != '"') {
      char c = src_[pos_++];
      if (c == '\\' && pos_ < src_.size()) {
        char esc = src_[pos_++];
        switch (esc) {
          case 'n':
            buf.push_back('\n');
            break;
          case 't':
            buf.push_back('\t');
            break;
          case 'r':
            buf.push_back('\r');
            break;
          case '\\':
            buf.push_back('\\');
            break;
          case '"':
            buf.push_back('"');
            break;
          default:
            buf.push_back(esc);
            break;
        }
      } else {
        buf.push_back(c);
      }
    }

    if (pos_ < src_.size())
      ++pos_;  // skip closing '"'

    return state_.MakeString(buf);
  }

  auto ReadList(char close_char) -> Value {
    ++pos_;  // skip '(' or '['
    SkipTrivia();
    if (pos_ < src_.size() && src_[pos_] == close_char) {
      ++pos_;
      return Value::Nil();
    }

    Value head = Value::Nil();
    Value tail = Value::Nil();

    while (pos_ < src_.size()) {
      SkipTrivia();
      if (pos_ >= src_.size())
        break;
      if (src_[pos_] == close_char) {
        ++pos_;
        return head;
      }

      // Dotted pair: (a b . rest)
      if (src_[pos_] == '.' && (pos_ + 1 >= src_.size() || IsDelimiter(src_[pos_ + 1]))) {
        ++pos_;
        Value cdr_val = Read();
        SkipTrivia();
        if (pos_ < src_.size() && src_[pos_] == close_char)
          ++pos_;

        if (!tail.IsNil())
          reinterpret_cast<Pair*>(tail.raw)->cdr = cdr_val;

        return head;
      }

      Value elem = Read();
      Value cell = state_.Cons(elem, Value::Nil());
      if (head.IsNil()) {
        head = tail = cell;
      } else {
        reinterpret_cast<Pair*>(tail.raw)->cdr = cell;
        tail = cell;
      }
    }

    return head;
  }

  auto ReadAtom() -> Value {
    size_t start = pos_;
    while (pos_ < src_.size() && !IsDelimiter(src_[pos_]))
      ++pos_;

    std::string_view tok = src_.substr(start, pos_ - start);
    if (tok == "#t" || tok == "#true")
      return Value::True();

    if (tok == "#f" || tok == "#false")
      return Value::False();

    if (!tok.empty() &&
        (std::isdigit(tok[0]) || ((tok[0] == '-' || tok[0] == '+') && tok.size() > 1 && std::isdigit(tok[1])))) {
      int64_t val = 0;
      auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), val);
      if (ec == std::errc() && ptr == tok.data() + tok.size()) {
        return Value::FromInt(val);
      }
    }

    return Value::FromSymbol(state_.Intern(tok));
  }

  auto WrapQuote(std::string_view sym_name) -> Value {
    Value datum = Read();
    return state_.Cons(Value::FromSymbol(state_.Intern(sym_name)), state_.Cons(datum, Value::Nil()));
  }

 public:
  Reader(SchemeState& vm, std::string_view src) :
    state_(vm),
    src_(src) {}

  auto Read() -> Value {
    SkipTrivia();
    if (pos_ >= src_.size())
      return Value::Eof();

    char c = src_[pos_];
    if (c == '(')
      return ReadList(')');
    else if (c == '[')
      return ReadList(']');
    else if (c == '"')
      return ReadString();
    else if (c == '\'') {
      ++pos_;
      return WrapQuote("quote");
    } else if (c == '`') {
      ++pos_;
      return WrapQuote("quasiquote");
    } else if (c == ',') {
      ++pos_;
      if (pos_ < src_.size() && src_[pos_] == '@') {
        ++pos_;
        return WrapQuote("unquote-splicing");
      }

      return WrapQuote("unquote");
    }

    return ReadAtom();
  }
};
}  // namespace scm

#endif  // SCHEME_H
