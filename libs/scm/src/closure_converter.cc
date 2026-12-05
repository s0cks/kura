#include "scheme.h"

namespace scm {
auto ClosureConverter::LexicalScope::Resolve(Symbol sym) -> VarRefInfo {
  if (auto it = locals.find(sym); it != locals.end())
    return {VarKind::kLocal, it->second, sym};

  if (auto it = params.find(sym); it != params.end())
    return {VarKind::kParam, it->second, sym};

  if (auto it = capture_idx.find(sym); it != capture_idx.end())
    return {VarKind::kCapture, it->second, sym};

  if (parent != nullptr) {
    VarRefInfo up = parent->Resolve(sym);
    if (up.kind != VarKind::kGlobal) {
      uint32_t idx = static_cast<uint32_t>(captures.size());
      captures.push_back(sym);
      capture_idx.emplace(sym, idx);
      return {VarKind::kCapture, idx, sym};
    }
  }

  return {VarKind::kGlobal, sym, sym};
}

namespace {
auto Node(CoreExpr e) -> CoreExprPtr {
  return std::make_unique<CoreExpr>(std::move(e));
}

auto Sym(const SchemeState& vm, Value v) -> std::string_view {
  return v.IsSymbol() ? vm.SymbolName(v.AsSymbol()) : std::string_view{};
}

auto ListLength(Value v) -> size_t {
  size_t n = 0;
  for (; v.IsPair(); v = Cdr(v))
    n++;
  return n;
}

// Saves the previous binding of each name so a nested scope (let body, block
// with internal defines) can be unwound without copying the whole scope.
struct LocalsGuard {
  std::unordered_map<Symbol, uint32_t>& locals;
  std::vector<std::pair<Symbol, std::optional<uint32_t>>> saved{};

  explicit LocalsGuard(std::unordered_map<Symbol, uint32_t>& l) :
    locals(l) {}

  void Bind(Symbol name, uint32_t slot) {
    if (auto it = locals.find(name); it != locals.end())
      saved.emplace_back(name, it->second);
    else
      saved.emplace_back(name, std::nullopt);
    locals[name] = slot;
  }

  ~LocalsGuard() {
    for (auto it = saved.rbegin(); it != saved.rend(); ++it) {
      if (it->second)
        locals[it->first] = *it->second;
      else
        locals.erase(it->first);
    }
  }
};
}  // namespace

void ClosureConverter::Fail(const std::string& msg, Value form) const {
  throw ConvertError(msg + ": " + DatumToString(vm_, form));
}

auto ClosureConverter::MakeLit(Value v) -> LitExpr {
  const auto tag = v.GetTag();
  if (tag == Value::kTagFixnum || tag == Value::kTagImm)
    return LitExpr{v.raw, -1};

  // Symbols and heap objects are not position independent: they go in the
  // unit's literal table and are rebuilt at load time.
  if (auto it = literal_idx_.find(v.raw); it != literal_idx_.end())
    return LitExpr{0, it->second};

  const auto idx = static_cast<int32_t>(prog_.literals.size());
  prog_.literals.push_back(v);
  literal_idx_.emplace(v.raw, idx);
  return LitExpr{0, idx};
}

void ClosureConverter::CountDefines(Value form) {
  while (form.IsPair()) {
    const Value head = Car(form);
    if (head.IsSymbol()) {
      const auto name = Sym(vm_, head);
      if (name == "quote")
        return;
      if (name == "define" && Cdr(form).IsPair()) {
        const Value target = Car(Cdr(form));
        const Value nm = target.IsPair() ? Car(target) : target;
        if (nm.IsSymbol())
          def_count_[nm.AsSymbol()]++;
      }
    }

    if (head.IsPair())
      CountDefines(head);
    form = Cdr(form);
  }
}

auto ClosureConverter::ConvertLambda(Value params, Value body, LexicalScope* scope, Symbol name) -> CoreExprPtr {
  const uint32_t id = static_cast<uint32_t>(prog_.lambdas.size());
  prog_.lambdas.push_back(HoistedLambda{id, "kura_lint_fn_" + std::to_string(id)});
  prog_.lambdas[id].name = name;

  LexicalScope fn_scope;
  fn_scope.parent = scope;
  fn_scope.lambda_id = id;
  fn_scope.self_name = name;
  fn_scope.global_self =
      name != kInvalidSymbol && scope->parent == nullptr && def_count_[name] == 1 && !scope->locals.contains(name);

  uint32_t p_idx = 0;
  Value p = params;
  for (; p.IsPair(); p = Cdr(p)) {
    if (!Car(p).IsSymbol())
      Fail("lambda parameter must be a symbol", params);
    const Symbol psym = Car(p).AsSymbol();
    fn_scope.params[psym] = p_idx++;
    prog_.lambdas[id].params.push_back(psym);
  }

  if (p.IsSymbol()) {
    prog_.lambdas[id].rest_param = p.AsSymbol();
    fn_scope.params[p.AsSymbol()] = p_idx++;
  } else if (!p.IsNil()) {
    Fail("malformed lambda parameter list", params);
  }

  auto converted = ConvertBegin(body, &fn_scope, /*is_tail=*/true);

  // Resolve each captured variable in the *enclosing* scope so the closure
  // creation site knows where to load each capture from.
  std::vector<VarRefInfo> parent_sources;
  parent_sources.reserve(fn_scope.captures.size());
  for (Symbol cap : fn_scope.captures)
    parent_sources.push_back(scope->Resolve(cap));

  prog_.lambdas[id].captures = std::move(fn_scope.captures);
  prog_.lambdas[id].num_local_slots = fn_scope.next_slot;
  prog_.lambdas[id].body = std::move(converted);

  return Node(CoreExpr{ClosureExpr{id, std::move(parent_sources)}});
}

auto ClosureConverter::ConvertLet(Value args, LexicalScope* scope, bool is_tail, bool sequential) -> CoreExprPtr {
  if (!args.IsPair() || !(Car(args).IsPair() || Car(args).IsNil()))
    Fail(Car(args).IsSymbol() ? "named let is not supported" : "malformed let", args);

  LocalsGuard guard(scope->locals);
  std::vector<LetBinding> bindings;
  std::vector<std::pair<Symbol, uint32_t>> pending;

  for (Value b = Car(args); b.IsPair(); b = Cdr(b)) {
    const Value pair = Car(b);
    if (!pair.IsPair() || !Car(pair).IsSymbol() || !Cdr(pair).IsPair())
      Fail("malformed let binding", pair);

    const Symbol name = Car(pair).AsSymbol();
    // `let` inits can't see the group; `let*` inits see earlier bindings.
    auto init = Convert(Car(Cdr(pair)), scope, false);
    const uint32_t slot = scope->next_slot++;
    bindings.push_back(LetBinding{name, slot, std::move(init)});
    if (sequential)
      guard.Bind(name, slot);
    else
      pending.emplace_back(name, slot);
  }

  for (auto& [name, slot] : pending)
    guard.Bind(name, slot);

  auto body = ConvertBegin(Cdr(args), scope, is_tail);
  return Node(CoreExpr{LetExpr{std::move(bindings), std::move(body), false}});
}

auto ClosureConverter::Convert(Value expr, LexicalScope* scope, bool is_tail) -> CoreExprPtr {
  if (expr.IsSymbol())
    return Node(CoreExpr{RefExpr{scope->Resolve(expr.AsSymbol())}});

  if (!expr.IsPair())
    return Node(CoreExpr{MakeLit(expr)});

  Value op = Car(expr);
  Value args = Cdr(expr);
  const std::string_view op_name = Sym(vm_, op);
  const auto void_expr = [] {
    return Node(CoreExpr{LitExpr{Value::Void().raw, -1}});
  };
  const auto imm = [](Value v) {
    return Node(CoreExpr{LitExpr{v.raw, -1}});
  };

  if (op_name == "set!" || op_name == "do" || op_name == "delay" || op_name == "define-syntax")
    Fail("`" + std::string(op_name) + "` is not supported by the rule compiler", expr);

  if (op_name == "quote") {
    if (!args.IsPair())
      Fail("malformed quote", expr);
    return Node(CoreExpr{MakeLit(Car(args))});
  }

  if (op_name == "if") {
    const auto n = ListLength(args);
    if (n < 2 || n > 3)
      Fail("`if` takes 2 or 3 operands", expr);
    auto cond = Convert(Car(args), scope, false);
    Value rest = Cdr(args);
    auto then_br = Convert(Car(rest), scope, is_tail);
    auto else_br = Cdr(rest).IsNil() ? void_expr() : Convert(Car(Cdr(rest)), scope, is_tail);
    return Node(CoreExpr{IfExpr{std::move(cond), std::move(then_br), std::move(else_br)}});
  }

  if (op_name == "begin") {
    std::vector<CoreExprPtr> seq;
    for (Value cur = args; cur.IsPair(); cur = Cdr(cur)) {
      bool last = Cdr(cur).IsNil();
      seq.push_back(Convert(Car(cur), scope, is_tail && last));
    }

    return Node(CoreExpr{BeginExpr{std::move(seq)}});
  }

  if (op_name == "when" || op_name == "unless") {
    if (!args.IsPair())
      Fail("malformed " + std::string(op_name), expr);
    auto cond = Convert(Car(args), scope, false);
    auto body = ConvertBegin(Cdr(args), scope, is_tail);
    if (op_name == "when")
      return Node(CoreExpr{IfExpr{std::move(cond), std::move(body), void_expr()}});
    return Node(CoreExpr{IfExpr{std::move(cond), void_expr(), std::move(body)}});
  }

  if (op_name == "and") {
    if (args.IsNil())
      return imm(Value::True());
    if (Cdr(args).IsNil())
      return Convert(Car(args), scope, is_tail);
    auto first = Convert(Car(args), scope, false);
    Value rest_form = vm_.Cons(Value::FromSymbol(vm_.Intern("and")), Cdr(args));
    auto rest = Convert(rest_form, scope, is_tail);
    return Node(CoreExpr{IfExpr{std::move(first), std::move(rest), imm(Value::False())}});
  }

  if (op_name == "or") {
    if (args.IsNil())
      return imm(Value::False());

    if (Cdr(args).IsNil())
      return Convert(Car(args), scope, is_tail);

    Symbol tmp = vm_.Intern("__or_tmp_" + std::to_string(tmp_counter_++));
    auto init = Convert(Car(args), scope, false);
    uint32_t slot = scope->next_slot++;
    LocalsGuard guard(scope->locals);
    guard.Bind(tmp, slot);
    auto ref1 = Node(CoreExpr{RefExpr{VarRefInfo{VarKind::kLocal, slot, tmp}}});
    auto ref2 = Node(CoreExpr{RefExpr{VarRefInfo{VarKind::kLocal, slot, tmp}}});
    Value rest_form = vm_.Cons(Value::FromSymbol(vm_.Intern("or")), Cdr(args));
    auto rest = Convert(rest_form, scope, is_tail);
    auto body = Node(CoreExpr{IfExpr{std::move(ref1), std::move(ref2), std::move(rest)}});
    std::vector<LetBinding> binds;
    binds.push_back(LetBinding{tmp, slot, std::move(init)});
    return Node(CoreExpr{LetExpr{std::move(binds), std::move(body), false}});
  }

  if (op_name == "cond") {
    if (args.IsNil())
      return void_expr();

    Value clause = Car(args);
    if (!clause.IsPair())
      Fail("malformed cond clause", clause);
    Value test = Car(clause);
    if (Sym(vm_, test) == "else")
      return ConvertBegin(Cdr(clause), scope, is_tail);

    Value rest_form = vm_.Cons(Value::FromSymbol(vm_.Intern("cond")), Cdr(args));
    if (Cdr(clause).IsNil()) {
      // (cond (test) ...) yields the test's value when it is truthy
      Value or_form = vm_.Cons(Value::FromSymbol(vm_.Intern("or")), vm_.Cons(test, vm_.Cons(rest_form, Value::Nil())));
      return Convert(or_form, scope, is_tail);
    }

    auto test_expr = Convert(test, scope, false);
    auto then_expr = ConvertBegin(Cdr(clause), scope, is_tail);
    auto else_expr = Convert(rest_form, scope, is_tail);
    return Node(CoreExpr{IfExpr{std::move(test_expr), std::move(then_expr), std::move(else_expr)}});
  }

  if (op_name == "let")
    return ConvertLet(args, scope, is_tail, false);

  if (op_name == "let*")
    return ConvertLet(args, scope, is_tail, true);

  if (op_name == "quasiquote") {
    if (!args.IsPair())
      Fail("malformed quasiquote", expr);
    return ConvertQuasiquote(Car(args), scope, 0);
  }

  if (op_name == "case") {
    if (!args.IsPair())
      Fail("malformed case", expr);
    auto key = Convert(Car(args), scope, false);
    std::vector<CaseArm> arms;
    for (Value cur = Cdr(args); cur.IsPair(); cur = Cdr(cur)) {
      Value arm = Car(cur);
      if (!arm.IsPair())
        Fail("malformed case clause", arm);
      Value datums_val = Car(arm);
      std::vector<LitExpr> datums;
      const bool is_else = Sym(vm_, datums_val) == "else";
      if (!is_else) {
        for (Value d = datums_val; d.IsPair(); d = Cdr(d))
          datums.push_back(MakeLit(Car(d)));
      }

      CaseArm out{std::move(datums), ConvertBegin(Cdr(arm), scope, is_tail)};
      arms.push_back(std::move(out));
    }

    return Node(CoreExpr{CaseExpr{std::move(key), std::move(arms)}});
  }

  if (op_name == "define") {
    if (!args.IsPair())
      Fail("malformed define", expr);
    Value target = Car(args);
    Symbol name;
    CoreExprPtr val;
    if (target.IsPair()) {
      if (!Car(target).IsSymbol())
        Fail("malformed define", expr);
      name = Car(target).AsSymbol();
      val = ConvertLambda(Cdr(target), Cdr(args), scope, name);
    } else if (target.IsSymbol()) {
      name = target.AsSymbol();
      if (!Cdr(args).IsPair())
        Fail("malformed define", expr);
      Value rhs = Car(Cdr(args));
      if (rhs.IsPair() && Sym(vm_, Car(rhs)) == "lambda" && Cdr(rhs).IsPair())
        val = ConvertLambda(Car(Cdr(rhs)), Cdr(Cdr(rhs)), scope, name);
      else
        val = Convert(rhs, scope, false);
    } else {
      Fail("malformed define", expr);
    }

    prog_.defined_globals.insert(name);
    if (scope->parent == nullptr && def_count_[name] == 1) {
      if (const auto* clo = std::get_if<ClosureExpr>(&val->node); clo != nullptr && clo->captures.empty())
        prog_.known_fns[name] = clo->lambda_id;
    }

    return Node(CoreExpr{SetGlobExpr{name, std::move(val)}});
  }

  if (op_name == "lambda") {
    if (!args.IsPair())
      Fail("malformed lambda", expr);
    return ConvertLambda(Car(args), Cdr(args), scope, kInvalidSymbol);
  }

  // Procedure call (tail position preserved!)
  auto callee = Convert(op, scope, false);
  std::vector<CoreExprPtr> call_args;
  for (Value a = args; a.IsPair(); a = Cdr(a))
    call_args.push_back(Convert(Car(a), scope, false));

  CallExpr call{std::move(callee), std::move(call_args), is_tail, false};
  if (is_tail && op.IsSymbol() && scope->self_name == op.AsSymbol()) {
    const auto info = scope->Resolve(op.AsSymbol());
    const auto& lam = prog_.lambdas[scope->lambda_id];
    const bool resolves_to_self =
        info.kind == VarKind::kCapture || (info.kind == VarKind::kGlobal && scope->global_self);
    if (resolves_to_self && lam.rest_param == kInvalidSymbol && lam.params.size() == call.args.size())
      call.self_tail = true;
  }

  return Node(CoreExpr{std::move(call)});
}

auto ClosureConverter::ConvertBegin(Value forms, LexicalScope* scope, bool is_tail) -> CoreExprPtr {
  // Internal (define ...) forms get local slots up front (letrec* semantics)
  const auto is_define = [&](Value item) {
    return scope->parent != nullptr && item.IsPair() && Sym(vm_, Car(item)) == "define";
  };

  LocalsGuard guard(scope->locals);
  std::vector<LetBinding> internal_defs;
  std::vector<Value> items;
  for (Value cur = forms; cur.IsPair(); cur = Cdr(cur)) {
    Value item = Car(cur);
    items.push_back(item);
    if (is_define(item)) {
      if (!Cdr(item).IsPair())
        Fail("malformed define", item);
      Value target = Car(Cdr(item));
      Value nm = target.IsPair() ? Car(target) : target;
      if (!nm.IsSymbol())
        Fail("malformed define", item);
      const uint32_t slot = scope->next_slot++;
      guard.Bind(nm.AsSymbol(), slot);
      internal_defs.push_back(LetBinding{nm.AsSymbol(), slot, nullptr});
    }
  }

  std::vector<CoreExprPtr> seq;
  size_t def_idx = 0;
  for (size_t i = 0; i < items.size(); ++i) {
    const bool last = (i + 1 == items.size());
    Value item = items[i];
    if (is_define(item)) {
      Value target = Car(Cdr(item));
      auto& def = internal_defs[def_idx++];
      if (target.IsPair()) {
        def.init = ConvertLambda(Cdr(target), Cdr(Cdr(item)), scope, def.name);
      } else {
        if (!Cdr(Cdr(item)).IsPair())
          Fail("malformed define", item);
        Value rhs = Car(Cdr(Cdr(item)));
        if (rhs.IsPair() && Sym(vm_, Car(rhs)) == "lambda" && Cdr(rhs).IsPair())
          def.init = ConvertLambda(Car(Cdr(rhs)), Cdr(Cdr(rhs)), scope, def.name);
        else
          def.init = Convert(rhs, scope, false);
      }
    } else {
      seq.push_back(Convert(item, scope, is_tail && last));
    }
  }

  CoreExprPtr body;
  if (seq.size() == 1)
    body = std::move(seq[0]);
  else
    body = Node(CoreExpr{BeginExpr{std::move(seq)}});

  if (!internal_defs.empty())
    return Node(CoreExpr{LetExpr{std::move(internal_defs), std::move(body), true}});
  return body;
}

auto ClosureConverter::ConvertQuasiquote(const Value form, LexicalScope* scope, const int depth) -> CoreExprPtr {
  const auto lit = [this](Value v) {
    return Node(CoreExpr{MakeLit(v)});
  };

  if (!form.IsPair())
    return lit(form);

  const Value head = Car(form);
  if (head.IsSymbol()) {
    const std::string_view s = vm_.SymbolName(head.AsSymbol());
    if (s == "unquote" && depth == 0)
      return Convert(Car(Cdr(form)), scope, /*is_tail=*/false);

    if (s == "quasiquote" || s == "unquote") {
      std::vector<CoreExprPtr> inner_args;
      inner_args.push_back(ConvertQuasiquote(Car(Cdr(form)), scope, s == "unquote" ? depth - 1 : depth + 1));
      inner_args.push_back(lit(Value::Nil()));

      std::vector<CoreExprPtr> outer_args;
      outer_args.push_back(lit(head));
      outer_args.push_back(MakeGlobalCall("cons", std::move(inner_args), false));
      return MakeGlobalCall("cons", std::move(outer_args), false);
    }
  }

  if (head.IsPair() && Sym(vm_, Car(head)) == "unquote-splicing" && depth == 0) {
    std::vector<CoreExprPtr> args;
    args.push_back(Convert(Car(Cdr(head)), scope, /*is_tail=*/false));
    args.push_back(ConvertQuasiquote(Cdr(form), scope, depth));
    return MakeGlobalCall("append", std::move(args), false);
  }

  std::vector<CoreExprPtr> args;
  args.push_back(ConvertQuasiquote(head, scope, depth));
  args.push_back(ConvertQuasiquote(Cdr(form), scope, depth));
  return MakeGlobalCall("cons", std::move(args), false);
}

auto ClosureConverter::ConvertSequence(std::span<const Value> forms, LexicalScope* scope, const bool is_tail)
    -> CoreExprPtr {
  if (forms.empty())
    return Node(CoreExpr{LitExpr{Value::Void().raw, -1}});
  if (forms.size() == 1)
    return Convert(forms[0], scope, is_tail);

  std::vector<CoreExprPtr> seq;
  seq.reserve(forms.size());
  for (size_t i = 0; i < forms.size(); ++i) {
    const bool last = (i + 1 == forms.size());
    seq.push_back(Convert(forms[i], scope, is_tail && last));
  }
  return Node(CoreExpr{BeginExpr{std::move(seq)}});
}

auto ClosureConverter::CompileTopLevel(std::span<const Value> top_forms, const std::string_view entry_name)
    -> CoreProgram {
  prog_ = CoreProgram{};
  def_count_.clear();
  literal_idx_.clear();
  for (const auto& form : top_forms)
    CountDefines(Value{form.raw});

  const uint32_t entry_id = static_cast<uint32_t>(prog_.lambdas.size());
  prog_.lambdas.push_back(HoistedLambda{entry_id, std::string(entry_name)});

  LexicalScope root_scope;
  root_scope.lambda_id = entry_id;

  auto body = ConvertSequence(top_forms, &root_scope, /*is_tail=*/true);
  prog_.lambdas[entry_id].num_local_slots = root_scope.next_slot;
  prog_.lambdas[entry_id].body = std::move(body);
  return std::move(prog_);
}
}  // namespace scm
