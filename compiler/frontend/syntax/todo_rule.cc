#include "todo_rule.h"

#include <format>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace kura::syntax {
namespace {

auto IsTodoBody(const Node* body) -> bool {
  if (body == nullptr)
    return false;

  if (body->Is<TodoExpr>())
    return true;

  if (const auto* block = body->As<Block>())
    return block->statements.empty() && block->result != nullptr && block->result->Is<TodoExpr>();

  return false;
}

class TodoReferenceVisitor {
  struct ScopedShadow {
    std::unordered_map<std::string, size_t>& counts;
    const std::unordered_set<std::string>& names;

    ScopedShadow(std::unordered_map<std::string, size_t>& c, const std::unordered_set<std::string>& n) :
      counts(c),
      names(n) {
      for (const auto name : names)
        ++counts[name];
    }

    ~ScopedShadow() {
      for (const auto name : names) {
        if (--counts[name] == 0)
          counts.erase(name);
      }
    }
  };

  static inline auto UnwrapVarRef(const Node* node) -> const VarRef* {
    while (node != nullptr) {
      if (const auto* paren = node->As<Paren>()) {
        node = paren->inner;
        continue;
      }
      return node->As<VarRef>();
    }
    return nullptr;
  }

  static inline void CollectPatternNames(const Node* pattern, std::unordered_set<std::string>& out) {
    if (pattern == nullptr)
      return;
    if (const auto* bp = pattern->As<BindingPattern>(); bp && !bp->name.missing) {
      out.insert(bp->name.GetValue());
    } else if (const auto* fp = pattern->As<FieldPattern>(); fp && fp->pattern == nullptr && !fp->name.missing) {
      out.insert(fp->name.GetValue());
    } else if (const auto* rp = pattern->As<RecordPattern>(); rp && rp->has_rest && !rp->rest.missing) {
      out.insert(rp->rest.GetValue());
    } else if (const auto* tp = pattern->As<TuplePattern>(); tp && tp->rest_index >= 0 && !tp->rest.missing) {
      out.insert(tp->rest.GetValue());
    }
    pattern->ForEachChild([&out](const Node* child) {
      CollectPatternNames(child, out);
    });
  }

 private:
  const std::unordered_map<std::string, Span>& todo_fns_;
  DiagnosticList& diagnostics_;
  std::unordered_map<std::string, size_t> shadowed_{};

  void CheckCallee(const Node* callee, const Span& call_span) {
    if (callee == nullptr)
      return;

    // Unwrap parentheses like `(my-todo)()`
    while (const auto* paren = callee->As<Paren>())
      callee = paren->inner;

    const auto* ref = callee->As<VarRef>();
    if (ref == nullptr || ref->name.missing)
      return;

    const std::string name = ref->name.GetValue();
    if (shadowed_.contains(name))
      return;

    if (const auto it = todo_fns_.find(name); it != todo_fns_.end()) {
      diagnostics_
          .Warning(DiagnosticCodes::kCalledTodoFn, call_span, std::format("call to unimplemented function `{}`", name),
                   "this function body is `???`")
          .WithLabel(it->second, std::format("`{}` is marked as `???` here", name))
          .WithHelp(std::format("implement `{}` before calling it, or mark the caller with `???`", name));
    }
  }

  void CheckVarRef(const VarRef* ref, const Span& highlight_span, const bool is_call) {
    if (ref == nullptr || ref->name.missing)
      return;

    const std::string name = ref->name.GetValue();
    if (shadowed_.contains(name))
      return;

    if (const auto it = todo_fns_.find(name); it != todo_fns_.end()) {
      const auto msg = is_call ? std::format("call to unimplemented function `{}`", name)
                               : std::format("reference to unimplemented function `{}`", name);
      const auto label = is_call ? "this function body is `???`" : "this function value is `???`";
      const auto help = is_call ? std::format("implement `{}` before calling it, or mark the caller with `???`", name)
                                : std::format("implement `{}` before passing or referencing it", name);

      diagnostics_.Warning(DiagnosticCodes::kCalledTodoFn, highlight_span, msg, label)
          .WithLabel(it->second, std::format("`{}` is marked as `???` here", name))
          .WithHelp(help);
    }
  }

 public:
  TodoReferenceVisitor(const std::unordered_map<std::string, Span>& todo_fns, DiagnosticList& diagnostics) :
    todo_fns_(todo_fns),
    diagnostics_(diagnostics) {}
  ~TodoReferenceVisitor() = default;

  void Visit(const Node* node) {
    if (node == nullptr)
      return;

    switch (node->GetKind()) {
      case Node::kFnDecl: {
        const auto* fn = node->As<FnDecl>();
        std::unordered_set<std::string> local_shadows{};
        for (const auto* p : fn->params) {
          if (const auto* param = p->As<Param>()) {
            CollectPatternNames(param->pattern, local_shadows);
            if (!param->name.missing)
              local_shadows.insert(param->name.GetValue());
          }
        }
        ScopedShadow guard(shadowed_, local_shadows);
        Visit(fn->body);
        return;
      }

      case Node::kBlock: {
        const auto* block = node->As<Block>();
        std::unordered_set<std::string> local_shadows{};
        for (const auto* stmt : block->statements) {
          if (const auto* binding = stmt->As<Binding>()) {
            // Visit RHS before registering the binding name so `let f = f` flags `f`
            Visit(binding->value);
            if (binding->is_let) {
              if (binding->pattern != nullptr) {
                CollectPatternNames(binding->pattern, local_shadows);
              } else if (!binding->name.missing) {
                local_shadows.insert(binding->name.GetValue());
              }
            }
          } else {
            Visit(stmt);
          }
        }
        ScopedShadow guard(shadowed_, local_shadows);
        Visit(block->result);
        return;
      }

      case Node::kLambda: {
        const auto* lambda = node->As<Lambda>();
        std::unordered_set<std::string> local_shadows{};
        for (const auto& name : lambda->params) {
          if (!name.missing)
            local_shadows.insert(name.GetValue());
        }
        for (const auto* pat : lambda->param_patterns) {
          CollectPatternNames(pat, local_shadows);
        }
        ScopedShadow guard(shadowed_, local_shadows);
        Visit(lambda->body);
        return;
      }

      case Node::kForExpr: {
        const auto* loop = node->As<ForExpr>();
        Visit(loop->iterable);
        std::unordered_set<std::string> local_shadows{};
        if (!loop->first.missing && loop->first.GetValue() != "_")
          local_shadows.insert(loop->first.GetValue());
        CollectPatternNames(loop->second, local_shadows);
        if (loop->has_fold) {
          Visit(loop->initial);
          if (!loop->accumulator.missing)
            local_shadows.insert(loop->accumulator.GetValue());
        }
        ScopedShadow guard(shadowed_, local_shadows);
        Visit(loop->guard);
        Visit(loop->body);
        return;
      }

      case Node::kMatchArm: {
        const auto* arm = node->As<MatchArm>();
        std::unordered_set<std::string> local_shadows{};
        CollectPatternNames(arm->pattern, local_shadows);
        ScopedShadow guard(shadowed_, local_shadows);
        Visit(arm->guard);
        Visit(arm->body);
        return;
      }

      case Node::kArg: {
        const auto* arg = node->As<Arg>();
        // A pun `{ my-todo: }` synthesizes a VarRef with the same span as `arg->name`.
        // Only check `arg->value` when it's a real value expression, or check the punned value ref directly.
        if (arg->form == Arg::kPun) {
          CheckVarRef(arg->value->As<VarRef>(), arg->span, /*is_call=*/false);
          return;
        }
        Visit(arg->value);
        return;
      }

      case Node::kCall: {
        const auto* call = node->As<Call>();
        if (const auto* ref = UnwrapVarRef(call->callee)) {
          CheckVarRef(ref, call->span, /*is_call=*/true);
        } else {
          Visit(call->callee);
        }
        for (const auto* arg : call->args)
          Visit(arg);
        return;
      }

      case Node::kPipe: {
        const auto* pipe = node->As<Pipe>();
        Visit(pipe->lhs);
        if (const auto* ref = UnwrapVarRef(pipe->callee)) {
          CheckVarRef(ref, pipe->span, /*is_call=*/true);
        } else {
          Visit(pipe->callee);
        }
        for (const auto* arg : pipe->args)
          Visit(arg);
        Visit(pipe->stage);
        return;
      }

      case Node::kPipeBack: {
        const auto* pipe = node->As<PipeBack>();
        if (const auto* ref = UnwrapVarRef(pipe->function)) {
          CheckVarRef(ref, pipe->span, /*is_call=*/true);
        } else {
          Visit(pipe->function);
        }
        Visit(pipe->argument);
        return;
      }

      case Node::kVarRef: {
        CheckVarRef(node->As<VarRef>(), node->span, /*is_call=*/false);
        return;
      }

      default:
        break;
    }

    node->ForEachChild([this](const Node* child) {
      Visit(child);
    });
  }
};
}  // namespace

void TodoRule::operator()(const Module* rhs) const {
  if (rhs == nullptr)
    return;

  std::unordered_map<std::string, Span> todo_fns{};
  for (const auto* item : rhs->items) {
    if (const auto* fn = item->As<FnDecl>(); fn != nullptr && !fn->name.missing && IsTodoBody(fn->body)) {
      todo_fns.emplace(fn->name.GetValue(), fn->name.span);
    }
  }

  if (todo_fns.empty())
    return;

  TodoReferenceVisitor visitor(todo_fns, diagnostics);
  visitor.Visit(rhs);
}
}  // namespace kura::syntax
