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

auto ClosureConverter::Convert(Value expr, LexicalScope* scope, bool is_tail) -> CoreExprPtr {
  if (expr.IsSymbol())
    return std::make_unique<CoreExpr>(CoreExpr{RefExpr{scope->Resolve(expr.AsSymbol())}});

  if (!expr.IsPair())
    return std::make_unique<CoreExpr>(CoreExpr{LitExpr{expr.raw}});

  Value op = Car(expr);
  Value args = Cdr(expr);
  std::string_view op_name = op.IsSymbol() ? vm_.SymbolName(op.AsSymbol()) : "";

  if (op_name == "quote") {
    return std::make_unique<CoreExpr>(CoreExpr{LitExpr{Car(args).raw}});
  }

  if (op_name == "if") {
    auto cond = Convert(Car(args), scope, false);
    Value rest = Cdr(args);
    auto then_br = Convert(Car(rest), scope, is_tail);
    auto else_br = Cdr(rest).IsNil() ? std::make_unique<CoreExpr>(CoreExpr{LitExpr{Value::Void().raw}})
                                     : Convert(Car(Cdr(rest)), scope, is_tail);
    return std::make_unique<CoreExpr>(CoreExpr{IfExpr{std::move(cond), std::move(then_br), std::move(else_br)}});
  }

  if (op_name == "begin") {
    std::vector<CoreExprPtr> seq;
    for (Value cur = args; cur.IsPair(); cur = Cdr(cur)) {
      bool last = Cdr(cur).IsNil();
      seq.push_back(Convert(Car(cur), scope, is_tail && last));
    }

    return std::make_unique<CoreExpr>(CoreExpr{BeginExpr{std::move(seq)}});
  }

  if (op_name == "when" || op_name == "unless") {
    auto cond = Convert(Car(args), scope, false);
    auto body = ConvertBegin(Cdr(args), scope, is_tail);
    auto void_expr = std::make_unique<CoreExpr>(CoreExpr{LitExpr{Value::Void().raw}});
    if (op_name == "when") {
      return std::make_unique<CoreExpr>(CoreExpr{IfExpr{std::move(cond), std::move(body), std::move(void_expr)}});
    }
    return std::make_unique<CoreExpr>(CoreExpr{IfExpr{std::move(cond), std::move(void_expr), std::move(body)}});
  }

  // 2. (and e1 e2 ...) / (or e1 e2 ...) -> nested `if`s
  if (op_name == "and") {
    if (args.IsNil())
      return std::make_unique<CoreExpr>(CoreExpr{LitExpr{Value::True().raw}});
    if (Cdr(args).IsNil())
      return Convert(Car(args), scope, is_tail);
    auto first = Convert(Car(args), scope, false);
    Value rest_form = vm_.Cons(Value::FromSymbol(vm_.Intern("and")), Cdr(args));
    auto rest = Convert(rest_form, scope, is_tail);
    auto false_expr = std::make_unique<CoreExpr>(CoreExpr{LitExpr{Value::False().raw}});
    return std::make_unique<CoreExpr>(CoreExpr{IfExpr{std::move(first), std::move(rest), std::move(false_expr)}});
  }

  if (op_name == "or") {
    if (args.IsNil())
      return std::make_unique<CoreExpr>(CoreExpr{LitExpr{Value::False().raw}});

    if (Cdr(args).IsNil())
      return Convert(Car(args), scope, is_tail);

    Symbol tmp = vm_.Intern("__or_tmp_" + std::to_string(tmp_counter_++));
    uint32_t slot = scope->next_slot++;
    auto init = Convert(Car(args), scope, false);
    scope->locals[tmp] = slot;
    auto ref1 = std::make_unique<CoreExpr>(CoreExpr{RefExpr{VarRefInfo{VarKind::kLocal, slot, tmp}}});
    auto ref2 = std::make_unique<CoreExpr>(CoreExpr{RefExpr{VarRefInfo{VarKind::kLocal, slot, tmp}}});
    Value rest_form = vm_.Cons(Value::FromSymbol(vm_.Intern("or")), Cdr(args));
    auto rest = Convert(rest_form, scope, is_tail);
    auto body = std::make_unique<CoreExpr>(CoreExpr{IfExpr{std::move(ref1), std::move(ref2), std::move(rest)}});
    std::vector<LetBinding> binds;
    binds.push_back(LetBinding{tmp, slot, std::move(init)});
    return std::make_unique<CoreExpr>(CoreExpr{LetExpr{std::move(binds), std::move(body)}});
  }

  if (op_name == "cond") {
    if (args.IsNil())
      return std::make_unique<CoreExpr>(CoreExpr{LitExpr{Value::Void().raw}});

    Value clause = Car(args);
    Value test = Car(clause);
    if (test.IsSymbol() && vm_.SymbolName(test.AsSymbol()) == "else")
      return ConvertBegin(Cdr(clause), scope, is_tail);

    auto test_expr = Convert(test, scope, false);
    auto then_expr = ConvertBegin(Cdr(clause), scope, is_tail);
    Value rest_form = vm_.Cons(Value::FromSymbol(vm_.Intern("cond")), Cdr(args));
    auto else_expr = Convert(rest_form, scope, is_tail);
    return std::make_unique<CoreExpr>(
        CoreExpr{IfExpr{std::move(test_expr), std::move(then_expr), std::move(else_expr)}});
  }

  if (op_name == "let*") {
    Value bindings = Car(args);
    if (bindings.IsNil())
      return ConvertBegin(Cdr(args), scope, is_tail);

    Value first_bind = vm_.Cons(Car(bindings), Value::Nil());
    Value inner = Cdr(bindings).IsNil()
                    ? vm_.Cons(Value::FromSymbol(vm_.Intern("begin")), Cdr(args))
                    : vm_.Cons(Value::FromSymbol(vm_.Intern("let*")), vm_.Cons(Cdr(bindings), Cdr(args)));
    Value let_form =
        vm_.Cons(Value::FromSymbol(vm_.Intern("let")), vm_.Cons(first_bind, vm_.Cons(inner, Value::Nil())));
    return Convert(let_form, scope, is_tail);
  }

  if (op_name == "quasiquote")
    return ConvertQuasiquote(Car(args), scope, 0);

  if (op_name == "let") {
    LexicalScope let_scope = *scope;
    std::vector<LetBinding> bindings;
    for (Value b = Car(args); b.IsPair(); b = Cdr(b)) {
      Value pair = Car(b);
      Symbol name = Car(pair).AsSymbol();
      auto init = Convert(Car(Cdr(pair)), scope, false);
      uint32_t slot = let_scope.next_slot++;
      let_scope.locals[name] = slot;
      bindings.push_back(LetBinding{name, slot, std::move(init)});
    }

    auto body = ConvertBegin(Cdr(args), &let_scope, is_tail);
    scope->next_slot = std::max(scope->next_slot, let_scope.next_slot);
    // Propagate any newly discovered outer captures back up
    for (Symbol cap : let_scope.captures) {
      if (!scope->capture_idx.contains(cap))
        scope->Resolve(cap);
    }

    return std::make_unique<CoreExpr>(CoreExpr{LetExpr{std::move(bindings), std::move(body)}});
  }

  if (op_name == "case") {
    auto key = Convert(Car(args), scope, false);
    std::vector<CaseArm> arms;
    for (Value cur = Cdr(args); cur.IsPair(); cur = Cdr(cur)) {
      Value arm = Car(cur);
      Value datums_val = Car(arm);
      std::vector<uint64_t> datums;
      if (!(datums_val.IsSymbol() && vm_.SymbolName(datums_val.AsSymbol()) == "else")) {
        for (Value d = datums_val; d.IsPair(); d = Cdr(d))
          datums.push_back(Car(d).raw);
      }

      arms.push_back(CaseArm{std::move(datums), ConvertBegin(Cdr(arm), scope, is_tail)});
    }

    return std::make_unique<CoreExpr>(CoreExpr{CaseExpr{std::move(key), std::move(arms)}});
  }

  if (op_name == "define") {
    Value target = Car(args);
    if (target.IsPair()) {
      Symbol fn_name = Car(target).AsSymbol();
      Value lam = vm_.Cons(Value::FromSymbol(vm_.Intern("lambda")), vm_.Cons(Cdr(target), Cdr(args)));
      return std::make_unique<CoreExpr>(CoreExpr{SetGlobExpr{fn_name, Convert(lam, scope, false)}});
    }

    return std::make_unique<CoreExpr>(CoreExpr{SetGlobExpr{target.AsSymbol(), Convert(Car(Cdr(args)), scope, false)}});
  }

  if (op_name == "lambda") {
    uint32_t id = static_cast<uint32_t>(lambdas_.size());
    lambdas_.push_back(HoistedLambda{id, "kura_lint_fn_" + std::to_string(id)});

    LexicalScope fn_scope;
    fn_scope.parent = scope;
    fn_scope.lambda_id = id;

    uint32_t p_idx = 0;
    Value p = Car(args);
    while (p.IsPair()) {
      Symbol psym = Car(p).AsSymbol();
      fn_scope.params[psym] = p_idx++;
      lambdas_[id].params.push_back(psym);
      p = Cdr(p);
    }

    if (p.IsSymbol()) {
      lambdas_[id].rest_param = p.AsSymbol();
      fn_scope.params[p.AsSymbol()] = p_idx++;
    }

    auto body = ConvertBegin(Cdr(args), &fn_scope, /*is_tail=*/true);

    // Resolve each captured variable in the *enclosing* scope so the closure
    // creation site knows where to load each capture from.
    std::vector<VarRefInfo> parent_sources;
    parent_sources.reserve(fn_scope.captures.size());
    for (Symbol cap : fn_scope.captures)
      parent_sources.push_back(scope->Resolve(cap));

    lambdas_[id].captures = std::move(fn_scope.captures);
    lambdas_[id].num_local_slots = fn_scope.next_slot;
    lambdas_[id].body = std::move(body);

    return std::make_unique<CoreExpr>(CoreExpr{ClosureExpr{id, std::move(parent_sources)}});
  }

  // Procedure call (tail position preserved!)
  auto callee = Convert(op, scope, false);
  std::vector<CoreExprPtr> call_args;
  for (Value a = args; a.IsPair(); a = Cdr(a))
    call_args.push_back(Convert(Car(a), scope, false));

  return std::make_unique<CoreExpr>(CoreExpr{CallExpr{std::move(callee), std::move(call_args), is_tail}});
}

auto ClosureConverter::ConvertBegin(Value forms, LexicalScope* scope, bool is_tail) -> CoreExprPtr {
  // Pre-allocate local slots for any internal (define ...) forms in this block (letrec* semantics)
  std::vector<LetBinding> internal_defs;
  std::vector<Value> remaining;
  for (Value cur = forms; cur.IsPair(); cur = Cdr(cur)) {
    Value item = Car(cur);
    if (scope->parent != nullptr && item.IsPair() && Car(item).IsSymbol() &&
        vm_.SymbolName(Car(item).AsSymbol()) == "define") {
      Value target = Car(Cdr(item));
      Symbol name = target.IsPair() ? Car(target).AsSymbol() : target.AsSymbol();
      uint32_t slot = scope->next_slot++;
      scope->locals[name] = slot;
      internal_defs.push_back(LetBinding{name, slot, nullptr});
      remaining.push_back(item);
    } else {
      remaining.push_back(item);
    }
  }

  std::vector<CoreExprPtr> seq;
  size_t def_idx = 0;
  for (size_t i = 0; i < remaining.size(); ++i) {
    bool last = (i + 1 == remaining.size());
    Value item = remaining[i];
    if (scope->parent != nullptr && item.IsPair() && Car(item).IsSymbol() &&
        vm_.SymbolName(Car(item).AsSymbol()) == "define") {
      Value target = Car(Cdr(item));
      Value rhs = target.IsPair()
                    ? vm_.Cons(Value::FromSymbol(vm_.Intern("lambda")), vm_.Cons(Cdr(target), Cdr(Cdr(item))))
                    : Car(Cdr(Cdr(item)));
      internal_defs[def_idx++].init = Convert(rhs, scope, false);
    } else {
      seq.push_back(Convert(item, scope, is_tail && last));
    }
  }

  CoreExprPtr body =
      (seq.size() == 1) ? std::move(seq[0]) : std::make_unique<CoreExpr>(CoreExpr{BeginExpr{std::move(seq)}});
  if (!internal_defs.empty())
    return std::make_unique<CoreExpr>(CoreExpr{LetExpr{std::move(internal_defs), std::move(body)}});
  return body;
}

static inline auto MakeLit(const Value v) -> CoreExprPtr {
  return std::make_unique<CoreExpr>(CoreExpr{LitExpr{v.raw}});
}

auto ClosureConverter::ConvertQuasiquote(const Value form, LexicalScope* scope, const int depth) -> CoreExprPtr {
  if (!form.IsPair())
    return MakeLit(form);

  const Value head = Car(form);
  if (head.IsSymbol()) {
    const std::string_view s = vm_.SymbolName(head.AsSymbol());
    if (s == "unquote" && depth == 0)
      return Convert(Car(Cdr(form)), scope, /*is_tail=*/false);

    if (s == "quasiquote") {
      std::vector<CoreExprPtr> inner_args;
      inner_args.push_back(ConvertQuasiquote(Car(Cdr(form)), scope, depth + 1));
      inner_args.push_back(MakeLit(Value::Nil()));

      std::vector<CoreExprPtr> outer_args;
      outer_args.push_back(MakeLit(head));
      outer_args.push_back(MakeGlobalCall("cons", std::move(inner_args), false));
      return MakeGlobalCall("cons", std::move(outer_args), false);
    }

    if (s == "unquote") {
      std::vector<CoreExprPtr> inner_args;
      inner_args.push_back(ConvertQuasiquote(Car(Cdr(form)), scope, depth - 1));
      inner_args.push_back(MakeLit(Value::Nil()));

      std::vector<CoreExprPtr> outer_args;
      outer_args.push_back(MakeLit(head));
      outer_args.push_back(MakeGlobalCall("cons", std::move(inner_args), false));
      return MakeGlobalCall("cons", std::move(outer_args), false);
    }
  }

  if (head.IsPair() && Car(head).IsSymbol() && vm_.SymbolName(Car(head).AsSymbol()) == "unquote-splicing" &&
      depth == 0) {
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
  if (forms.empty()) {
    return MakeLit(Value::Void());
  }
  if (forms.size() == 1) {
    return Convert(forms[0], scope, is_tail);
  }
  std::vector<CoreExprPtr> seq;
  seq.reserve(forms.size());
  for (size_t i = 0; i < forms.size(); ++i) {
    const bool last = (i + 1 == forms.size());
    seq.push_back(Convert(forms[i], scope, is_tail && last));
  }
  return std::make_unique<CoreExpr>(CoreExpr{BeginExpr{std::move(seq)}});
}

auto ClosureConverter::CompileTopLevel(std::span<const Value> top_forms, const std::string_view entry_name)
    -> std::vector<HoistedLambda> {
  lambdas_.clear();
  const uint32_t entry_id = static_cast<uint32_t>(lambdas_.size());
  lambdas_.push_back(HoistedLambda{entry_id, std::string(entry_name)});

  LexicalScope root_scope;
  root_scope.lambda_id = entry_id;

  auto body = ConvertSequence(top_forms, &root_scope, /*is_tail=*/true);
  lambdas_[entry_id].num_local_slots = root_scope.next_slot;
  lambdas_[entry_id].body = std::move(body);
  return std::move(lambdas_);
}
}  // namespace scm
