#include "scheme.h"

namespace scm {
auto SchemeState::Eval(Value expr, Env* env) -> Value {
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

      if (obj->kind == ObjKind::kCompiledClosure)
        return Apply(proc, eval_args);
    }

    return Value::Void();
  }
}
}  // namespace scm
