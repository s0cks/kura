#include "compiler/backend/type_analysis.h"

#include <algorithm>
#include <functional>
#include <map>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include "backend/ir.h"
#include "compiler/backend/swizzle.h"
#include "compiler/frontend/expr/builtins.h"
#include "compiler/frontend/expr/expr.h"
#include "compiler/frontend/expr/type_expr.h"
#include "heap/color_model.h"
#include "runtime/c_type.h"
#include "runtime/function.h"
#include "runtime/local_scope.h"
#include "runtime/module.h"
#include "runtime/object.h"
#include "runtime/property.h"

namespace kura {
static inline auto CompileTypeToTypeId(CompileType* rhs) -> TypeId {
  switch (rhs->GetKind()) {
#define DEFINE_CASE(Name)    \
  case CompileType::k##Name: \
    return BuiltinTypes::k##Name##Type;

    DEFINE_CASE(Any);
    DEFINE_CASE(String);
    DEFINE_CASE(None);
    DEFINE_CASE(Float);
    DEFINE_CASE(Int);
    DEFINE_CASE(Bool);
    DEFINE_CASE(Number);
    DEFINE_CASE(Tuple);
    DEFINE_CASE(Seq);
    DEFINE_CASE(Record);
    DEFINE_CASE(Vec2);
    DEFINE_CASE(Vec3);
    DEFINE_CASE(Rect);
#undef DEFINE_CASE
    default:
      return BuiltinTypes::kInvalidType;
  }
}

namespace {
using Params = std::unordered_map<std::string, CompileType*>;

class Analyzer {
 private:
  struct Signature {
    std::vector<CompileType*> params{};
    CompileType* declared = nullptr;
    CompileType* result = nullptr;
  };

  struct Context {
    FlowGraph* graph;
    std::unordered_map<Definition*, std::vector<Instruction*>> users{};
    bool report = false;
    CompileType* result = nullptr;
    std::unordered_set<EntryInstr*> dead{};
  };

  struct LambdaState {
    bool reported = false;
    CompileType* result = nullptr;
  };

  Module* module_;
  ModuleGraph* graphs_;
  std::vector<std::string>* errors_;
  bool failed_ = false;

  struct CmdOpSig {
    std::string cmd_name{};
    std::vector<CompileType*> params{};
    CompileType* result = nullptr;
  };
  std::unordered_map<std::string, CmdOpSig> cmd_ops_{};

  std::unordered_map<std::string, expr::TypeDecl*> decls_{};
  std::unordered_set<std::string> resolving_{};
  std::unordered_map<std::string, CompileType*> declared_variants_{};
  std::unordered_map<std::string, CompileType*> distinct_compile_types_{};
  std::unordered_map<LocalVariable*, expr::TypeExpr*> annotations_{};
  std::unordered_map<LocalVariable*, CompileType*> globals_{};

  std::unordered_map<Function*, Signature> signatures_{};
  std::unordered_set<Function*> analyzed_{};
  std::unordered_set<Function*> in_progress_{};
  std::unordered_map<FlowGraph*, LambdaState> lambdas_{};
  std::unordered_set<NewClosureInstr*> analyzed_closures_{};
  std::vector<Context*> stack_{};

  inline auto GetOrCreateDistinctType(const std::string name, CompileType* underlying) -> CompileType* {
    if (const auto it = distinct_compile_types_.find(name); it != distinct_compile_types_.end())
      return it->second;
    auto* dt = CompileType::Distinct(name, underlying);
    distinct_compile_types_[name] = dt;
    return dt;
  }

  void Error(const std::string& message) {
    failed_ = true;
    if (errors_)
      errors_->push_back(message);
  }

  void Report(Instruction* instr, const std::string& message) {
    if (!stack_.empty() && !stack_.back()->report)
      return;
    std::stringstream ss{};
    if (!stack_.empty())
      ss << stack_.back()->graph->GetName() << ": ";
    if (instr) {
      if (instr->IsDefinition())
        ss << "%" << instr->GetId() << " = ";
      ss << instr->ToString() << ": ";
    }
    ss << message;
    Error(ss.str());
  }

  auto Resolve(expr::TypeExpr* te, const Params& params, const std::string& where, const bool in_union = false)
      -> CompileType* {
    if (!te)
      return CompileType::Any();

    if (const auto named = te->AsNamed()) {
      const auto& name = named->GetTypeName();
      const auto& args = named->GetArgs();
      if (args.empty()) {
        if (const auto it = params.find(name); it != params.end())
          return it->second;
      }

      if (name.starts_with("c.")) {
        if (const auto c = CType::FromName(name))
          return c->ToKuraType();
      }

      const auto simple = [&](CompileType* type) -> CompileType* {
        if (!args.empty())
          Error(where + ": type `" + name + "` takes no type arguments");
        return type;
      };

      if (name == "Bool")
        return simple(CompileType::Bool());
      if (name == "None")
        return simple(CompileType::None());
      if (name == "Int")
        return simple(CompileType::Int());
      if (name == "Float")
        return simple(CompileType::Float());
      if (name == "Number")
        return simple(CompileType::Number());
      if (name == "String")
        return simple(CompileType::String());
      if (name == "Error")
        return simple(GetOrCreateDistinctType("Error", CompileType::String()));

      if (name == "Color" || name == "Rgba")
        return simple(CompileType::RgbaColor());
      if (name == "Hsla")
        return simple(CompileType::HslaColor());
      if (name == "Hsba" || name == "Hsva")
        return simple(CompileType::HsbaColor());

      if (name == "Vec2")
        return simple(CompileType::Vec2());
      if (name == "Vec3")
        return simple(CompileType::Vec3());
      if (name == "Rect")
        return simple(CompileType::Rect());
      if (name == "Px")
        return simple(CompileType::Px());
      if (name == "Pct")
        return simple(CompileType::Pct());
      if (name == "Fr")
        return simple(CompileType::Fr());
      if (name == "Node")
        return simple(CompileType::Node());
      if (name == "Seq" || name == "Optional") {
        if (args.size() != 1) {
          Error(where + ": `" + name + "` takes one type argument");
          return CompileType::Any();
        }

        const auto arg = Resolve(args[0], params, where);
        return name == "Seq" ? CompileType::Seq(arg) : CompileType::Union({arg, CompileType::None()});
      }
      if (name == "Scoped") {
        if (args.size() != 1) {
          Error(where + ": `Scoped` takes one type argument");
          return CompileType::Any();
        }

        return Resolve(args[0], params, where);
      }

      if (const auto decl = decls_.find(name); decl != decls_.end()) {
        const auto& formal = decl->second->GetParams();
        if (formal.size() != args.size()) {
          Error(where + ": type `" + name + "` takes " + std::to_string(formal.size()) + " type argument(s)");
          return CompileType::Any();
        }

        if (!resolving_.insert(name).second) {
          Error(where + ": type `" + name + "` is recursive, which isn't supported yet");
          return CompileType::Any();
        }

        Params inner{};
        for (size_t idx = 0; idx < formal.size(); idx++)
          inner[formal[idx]] = Resolve(args[idx], params, where);

        const auto result = Resolve(decl->second->GetDefinition(), inner, "type " + name);
        resolving_.erase(name);
        if (decl->second->IsDistinct())
          return GetOrCreateDistinctType(name, result);
        return result;
      }

      if (in_union && args.empty())
        return CompileType::Variant(name);

      if (name != "Any")
        Error(where + ": unknown type `" + name + "`");
      return CompileType::Any();
    }

    if (const auto chan = te->AsChan()) {
      const auto elem = Resolve(chan->GetElement(), params, where);
      return CompileType::Chan(chan->GetDirection(), elem);
    }

    if (const auto variant = te->AsVariant())
      return CompileType::Variant(variant->GetTypeName(), Resolve(variant->GetPayload(), params, where));

    if (const auto tuple = te->AsTuple()) {
      std::vector<CompileType*> elements{};
      for (auto* elem : tuple->GetElements())
        elements.push_back(Resolve(elem, params, where));
      return CompileType::Tuple(std::move(elements));
    }

    if (const auto record = te->AsRecord()) {
      std::vector<CompileType::Field> fields{};
      for (const auto& field : record->GetFields())
        fields.push_back({field.name, Resolve(field.type, params, where), field.optional});

      return CompileType::Record(fields);
    }

    if (const auto function = te->AsFunction()) {
      std::vector<CompileType*> parameters{};
      for (const auto param : function->GetParams())
        parameters.push_back(Resolve(param, params, where));

      return CompileType::Function(parameters, Resolve(function->GetResult(), params, where));
    }

    if (const auto onion = te->AsUnion()) {
      std::vector<CompileType*> members{};
      for (const auto member : onion->GetMembers())
        members.push_back(Resolve(member, params, where, true));

      return CompileType::Union(members);
    }

    return CompileType::Any();
  }

  // The built-in messages (see builtins.h), by name, as the built-in declarations gave them.
  std::unordered_map<std::string, CompileType*> builtin_variants_{};

  static auto PayloadString(CompileType* variant) -> std::string {
    return variant->GetPayload() ? variant->GetPayload()->ToString() : "";
  }

  void CollectVariants(CompileType* type, const bool builtin = false) {
    for (const auto alt : type->GetAlternatives()) {
      if (!alt->IsVariant())
        continue;
      const auto& name = alt->GetVariantName();
      if (builtin) {
        builtin_variants_[name] = alt;
      } else if (const auto it = builtin_variants_.find(name);
                 it != builtin_variants_.end() && PayloadString(it->second) != PayloadString(alt)) {
        // The host builds a built-in message with its payload, so a program that reads another would read it wrongly.
        std::string expected = "no payload";
        for (const auto& known : BuiltinMessages()) {
          if (known.name == name)
            expected = "a " + std::string(known.payload);
        }
        const auto given = PayloadString(alt);
        Error("`" + name + "` is a built-in message, which carries " + expected + ", not " +
              (given.empty() ? std::string("no payload") : "a " + given));
      }
      declared_variants_[name] = alt;
    }
  }

  auto GetSignature(Function* function) -> Signature& {
    auto [it, inserted] = signatures_.try_emplace(function);
    auto& sig = it->second;
    if (!inserted)
      return sig;

    const std::string name(function->GetName()->GetData());
    if (const auto c = function->IsExtern() ? function->GetCSignature() : nullptr) {
      sig.params = c->KuraParams();
      sig.declared = sig.result = c->KuraResult();
      return sig;
    }

    for (const auto& param : function->GetParameters())
      sig.params.push_back(Resolve(param.type, {}, "fn " + name));

    if (function->GetReturnType()) {
      sig.declared = Resolve(function->GetReturnType(), {}, "fn " + name);
      sig.result = sig.declared;
    }

    return sig;
  }

  auto FunctionType(Function* function) -> CompileType* {
    EnsureAnalyzed(function);
    const auto& sig = GetSignature(function);
    return CompileType::Function(sig.params, sig.result ? sig.result : CompileType::Any());
  }

  void EnsureAnalyzed(Function* function) {
    const auto graph = graphs_->GetGraphFor(function);
    if (!graph || analyzed_.contains(function))
      return;

    auto& sig = GetSignature(function);
    if (function->IsExtern()) {
      analyzed_.insert(function);
      graph->SetSignature(sig.params, sig.result);
      return;
    }

    if (in_progress_.contains(function)) {
      if (!sig.declared)
        Error("fn " + std::string(function->GetName()->GetData()) +
              ": recursion needs a declared return type, or the result can't be inferred");
      return;
    }

    in_progress_.insert(function);
    const auto inferred = Analyze(graph, sig.params, true);
    in_progress_.erase(function);
    analyzed_.insert(function);

    if (sig.declared && function->GetName()->GetValue() != "view") {
      if (CanImplicitlyCast(inferred, sig.declared)) {
        for (const auto block : graph->GetReversePostorder()) {
          for (Instruction* instr = block; instr != nullptr; instr = instr->GetNext()) {
            if (const auto ret = instr->AsReturn(); ret && ret->HasValue()) {
              const auto ret_ty = TypeOf(ret->GetValue());
              if (CanImplicitlyCast(ret_ty, sig.declared)) {
                InsertImplicitCastBefore(ret, ReturnInstr::kValuePos, ret_ty, sig.declared);
              }
            }
          }
        }
      } else if (!CompileType::IsAssignable(inferred, sig.declared)) {
        Error("fn " + std::string(function->GetName()->GetData()) + ": returns " + inferred->ToString() +
              " but is declared to return " + sig.declared->ToString() + GeometryHint(inferred, sig.declared));
      } else if (Lanes(sig.declared) != 0) {
        // a list that is written out in a return has to have the numbers for what is declared
        for (const auto block : graph->GetReversePostorder()) {
          for (Instruction* instr = block; instr != nullptr; instr = instr->GetNext()) {
            const auto ret = instr->AsReturn();
            const auto problem = ret ? ShapeProblem(ret->GetValue(), sig.declared) : std::string{};
            if (!problem.empty())
              Error("fn " + std::string(function->GetName()->GetData()) + ": " + problem);
          }
        }
      }
    } else {
      if (function->GetName()->GetValue() == "view") {
        sig.result = CompileType::Node();
      } else {
        sig.result = inferred;
      }
    }

    graph->SetSignature(sig.params, sig.result);
  }

  using Remaining = std::unordered_map<Definition*, std::vector<CompileType*>>;

  auto ComputeDeadBlocks(Context& ctx) -> std::unordered_set<EntryInstr*> {
    std::unordered_set<EntryInstr*> dead{};
    struct State {
      bool reachable = false;
      Remaining remaining{};
    };
    std::unordered_map<EntryInstr*, State> states{};

    const auto subject_alternatives = [&](Definition* subject, const Remaining& remaining) {
      const auto it = remaining.find(subject);
      if (it != remaining.end())
        return it->second;

      return subject->HasCompileType() ? subject->GetCompileType()->GetAlternatives() : std::vector<CompileType*>{};
    };

    for (const auto block : ctx.graph->GetReversePostorder()) {
      auto& state = states[block];
      if (block->IsGraphEntry()) {
        state.reachable = true;
        continue;
      }

      bool first = true;
      Remaining merged{};
      for (uint64_t idx = 0; idx < block->GetNumberOfPredecessors(); idx++) {
        const auto pred = block->GetPredecessorAt(idx);
        const auto found = states.find(pred);
        const auto processed = found != states.end();
        if (processed && !found->second.reachable)
          continue;

        Remaining edge = processed ? found->second.remaining : Remaining{};
        bool feasible = true;
        if (processed && !pred->IsGraphEntry()) {
          const auto branch = FlowGraph::GetTerminator(pred)->AsBranch();
          const auto cond = branch && branch->GetCondition() ? branch->GetCondition()->GetDefinition() : nullptr;

          Definition* subject = nullptr;
          std::function<bool(CompileType*)> accepts{};
          if (const auto test = cond ? cond->AsTestVariant() : nullptr) {
            subject = test->GetValue()->GetDefinition();
            if (test->GetVariantName() == "Some") {
              accepts = [](CompileType* alt) {
                return !alt->IsNone();
              };
            } else {
              const auto name = test->GetVariantName();
              accepts = [name](CompileType* alt) {
                return alt->IsVariant() && alt->GetVariantName() == name;
              };
            }
          } else if (const auto eq = cond ? cond->AsBinaryOp() : nullptr; eq && eq->GetOp() == BinaryOp::kEq) {
            const auto is_none = [](Value* v) {
              const auto c = v && v->GetDefinition() ? v->GetDefinition()->AsConstant() : nullptr;
              return c && c->GetValue()->GetType() == kNoneType;
            };

            if (is_none(eq->GetRight()))
              subject = eq->GetLeft()->GetDefinition();
            else if (is_none(eq->GetLeft()))
              subject = eq->GetRight()->GetDefinition();

            accepts = [](CompileType* alt) {
              return alt->IsNone();
            };
          }

          if (const auto test = cond ? cond->AsTestVariant() : nullptr) {
            subject = test->GetValue()->GetDefinition();
            if (test->GetVariantName() == "Some") {
              accepts = [](CompileType* alt) {
                return !alt->IsNone();
              };
            } else if (test->GetVariantName() == "Error") {
              accepts = [](CompileType* alt) {
                return alt->IsError();
              };
            } else {
              const auto name = test->GetVariantName();
              accepts = [name](CompileType* alt) {
                return alt->IsVariant() && alt->GetVariantName() == name;
              };
            }
          }

          const auto type = subject && subject->HasCompileType() ? subject->GetCompileType() : nullptr;
          if (type && !type->IsAny() && !type->IsNever() && branch->GetThen() != branch->GetElse()) {
            auto alts = subject_alternatives(subject, edge);
            if (block == branch->GetThen())
              std::erase_if(alts, [&](CompileType* alt) {
                return !accepts(alt);
              });
            else
              std::erase_if(alts, [&](CompileType* alt) {
                return accepts(alt);
              });

            feasible = !alts.empty();
            edge[subject] = alts;
          }
        }

        if (!feasible)
          continue;

        state.reachable = true;
        if (first) {
          merged = edge;
          first = false;
          continue;
        }

        Remaining joined{};
        for (auto& [subject, alts] : merged) {
          const auto other = edge.find(subject);
          if (other == edge.end())
            continue;

          auto all = alts;
          all.insert(all.end(), other->second.begin(), other->second.end());
          std::sort(all.begin(), all.end());
          all.erase(std::unique(all.begin(), all.end()), all.end());
          joined[subject] = all;
        }

        merged = std::move(joined);
      }

      state.remaining = std::move(merged);
      if (!state.reachable)
        dead.insert(block);
    }

    return dead;
  }

  auto Analyze(FlowGraph* graph, const std::vector<CompileType*>& params, const bool report) -> CompileType* {
    Context ctx{};
    ctx.graph = graph;
    ctx.report = false;
    for (const auto block : graph->GetReversePostorder()) {
      for (Instruction* instr = block; instr != nullptr; instr = instr->GetNext()) {
        for (uint64_t idx = 0; idx < instr->GetNumberOfInputs(); idx++) {
          if (const auto input = instr->GetInputAt(idx); input && input->GetDefinition())
            ctx.users[input->GetDefinition()].push_back(instr);
        }

        if (const auto phi = instr->AsPhi()) {
          for (const auto& in : phi->GetIncoming()) {
            if (in.value && in.value->GetDefinition())
              ctx.users[in.value->GetDefinition()].push_back(instr);
          }
        }
      }
    }

    stack_.push_back(&ctx);
    for (auto round = 0; round < 8; round++) {
      for (const auto block : graph->GetReversePostorder()) {
        for (Instruction* instr = block; instr != nullptr; instr = instr->GetNext()) {
          if (instr->IsDefinition())
            static_cast<Definition*>(instr)->SetCompileType(nullptr);
        }
      }

      for (auto iteration = 0; iteration < 64; iteration++) {
        ctx.result = nullptr;
        bool changed = false;
        for (const auto block : graph->GetReversePostorder()) {
          if (ctx.dead.contains(block))
            continue;

          for (Instruction* instr = block; instr != nullptr; instr = instr->GetNext())
            changed |= Transfer(instr, params);
        }

        if (!changed)
          break;
      }

      auto dead = ComputeDeadBlocks(ctx);
      if (dead == ctx.dead)
        break;

      ctx.dead = std::move(dead);
    }
    graph->SetDeadBlocks(ctx.dead);
    if (report) {
      ctx.report = true;
      ctx.result = nullptr;
      for (const auto block : graph->GetReversePostorder()) {
        if (ctx.dead.contains(block))
          continue;

        for (Instruction* instr = block; instr != nullptr; instr = instr->GetNext())
          Transfer(instr, params);
      }

      for (const auto& constraint : graph->GetPropertyConstraints()) {
        const auto defn = constraint.value ? constraint.value->GetDefinition() : nullptr;
        if (!defn || !defn->HasCompileType())
          continue;
        if (const auto problem = dom::CheckType(*constraint.def, TypeOf(constraint.value)))
          Report(nullptr, constraint.where + ": " + *problem);
      }

      for (const auto block : graph->GetReversePostorder()) {
        if (ctx.dead.contains(block))
          continue;

        for (Instruction* instr = block; instr != nullptr; instr = instr->GetNext()) {
          if (const auto closure = instr->AsNewClosure(); closure && !analyzed_closures_.contains(closure)) {
            std::vector<CompileType*> arm_params(ClosureArity(closure), CompileType::Any());
            const auto& target_name = closure->GetTarget()->GetName();
            if (target_name.starts_with("handler.")) {
              const auto second_dot = target_name.find('.', 8);
              const auto op_name = target_name.substr(8, second_dot - 8);
              if (const auto it = cmd_ops_.find(op_name);
                  it != cmd_ops_.end() && it->second.params.size() == arm_params.size())
                arm_params = it->second.params;
            }

            AnalyzeClosure(closure, std::move(arm_params));
          }
        }
      }
    }

    stack_.pop_back();
    return ctx.result ? ctx.result : CompileType::Never();
  }

  static auto ClosureArity(NewClosureInstr* closure) -> uint64_t {
    return closure->GetTarget()->GetNumberOfParameters() - closure->GetTarget()->GetCaptures().size();
  }

  auto AnalyzeClosure(NewClosureInstr* closure, std::vector<CompileType*> params) -> CompileType* {
    const auto graph = closure->GetTarget();
    const auto report = !stack_.empty() && stack_.back()->report;
    auto& state = lambdas_[graph];
    if (!(report && state.reported)) {
      std::vector<CompileType*> all = params;
      for (const auto capture : closure->GetCaptures())
        all.push_back(TypeOf(capture));

      state.result = Analyze(graph, all, report);
      state.reported = report;
      graph->SetSignature(all, state.result);
    }

    if (report)
      analyzed_closures_.insert(closure);

    const auto type = CompileType::Function(params, state.result ? state.result : CompileType::Never());
    Set(closure, type);
    return type;
  }

  auto IsPendingClosure(Value* value) -> NewClosureInstr* {
    if (!value || !value->GetDefinition())
      return nullptr;

    const auto closure = value->GetDefinition()->AsNewClosure();
    return closure && !analyzed_closures_.contains(closure) ? closure : nullptr;
  }

  auto TypeOf(Value* value) -> CompileType* {
    if (!value || !value->GetDefinition())
      return CompileType::Never();

    const auto def = value->GetDefinition();
    if (const auto closure = def->AsNewClosure(); closure && !closure->HasCompileType())
      return AnalyzeClosure(closure, std::vector<CompileType*>(ClosureArity(closure), CompileType::Any()));

    return def->HasCompileType() ? def->GetCompileType() : CompileType::Never();
  }

  auto Set(Definition* def, CompileType* type) -> bool {
    const auto old = def->GetCompileType();
    def->SetCompileType(type);
    return type != old;
  }

  static auto Mixed(CompileType* a, CompileType* b) -> std::string {
    return "can't mix " + a->ToString() + " and " + b->ToString() + "; convert one of them explicitly";
  }

  auto Arithmetic(BinaryOp op, CompileType* a, CompileType* b, Instruction* at) -> CompileType* {
    // Vec2/Vec3 component-wise +, -, *, /
    if ((a->IsVec2() && b->IsVec2()) || (a->IsVec3() && b->IsVec3())) {
      if (op == BinaryOp::kAdd || op == BinaryOp::kSub || op == BinaryOp::kMul || op == BinaryOp::kDiv)
        return a;
    }

    // Vec2/Vec3 scalar scaling: `v * s`, `s * v`, `v / s`
    if ((a->IsVec2() || a->IsVec3()) && b->IsNumeric() && (op == BinaryOp::kMul || op == BinaryOp::kDiv))
      return a;
    if (a->IsNumeric() && (b->IsVec2() || b->IsVec3()) && op == BinaryOp::kMul)
      return b;

    // Rect translation by Vec2: `rect + offset`, `rect - offset`
    if (a->IsRect() && b->IsVec2() && (op == BinaryOp::kAdd || op == BinaryOp::kSub))
      return a;

    // Color alpha scaling: `color * opacity` or `opacity * color`
    if (a->IsColor() && (b->IsNumeric() || b->IsPct()) && op == BinaryOp::kMul)
      return a;
    if ((a->IsNumeric() || a->IsPct()) && b->IsColor() && op == BinaryOp::kMul)
      return b;

    if (a->IsNumeric() && b->IsNumeric()) {
      if (a == b)
        return a;

      if (a->IsInt() && b->IsFloat()) {
        CoerceIfNeeded(at, BinaryOpInstr::kLeftPos, a, b);
        return b;
      }

      if (a->IsFloat() && b->IsInt()) {
        CoerceIfNeeded(at, BinaryOpInstr::kRightPos, b, a);
        return a;
      }

      if (a->IsNumber() || b->IsNumber())
        return CompileType::Number();

      Report(at, Mixed(a, b));
      return CompileType::Any();
    }

    if (a->IsUnit() || b->IsUnit()) {
      if (a == b) {
        switch (op) {
          case BinaryOp::kAdd:
          case BinaryOp::kSub:
          case BinaryOp::kMod:
            return a;
          case BinaryOp::kDiv:
            return CompileType::Float();
          default:
            break;
        }
      } else if (a->IsUnit() && b->IsNumeric() && (op == BinaryOp::kMul || op == BinaryOp::kDiv)) {
        return a;
      } else if (a->IsNumeric() && b->IsUnit() && op == BinaryOp::kMul) {
        return b;
      }
    }

    Report(at, std::string("can't apply `") + std::string(ToString(op)) + "` to " + a->ToString() + " and " +
                   b->ToString());
    return CompileType::Any();
  }

  auto Comparable(CompileType* a, CompileType* b) -> bool {
    if (a->IsAny() || b->IsAny())
      return true;

    if (a->IsUnion() || b->IsUnion()) {
      for (const auto x : a->GetAlternatives()) {
        for (const auto y : b->GetAlternatives()) {
          if (Comparable(x, y))
            return true;
        }
      }

      return false;
    }

    if (a->IsVariant() && b->IsVariant())
      return true;

    if (a->IsNumeric() && b->IsNumeric())
      return a == b || a->IsNumber() || b->IsNumber();

    return CompileType::IsAssignable(a, b) || CompileType::IsAssignable(b, a);
  }

  auto BinaryResult(BinaryOpInstr* instr) -> CompileType* {
    const auto a = TypeOf(instr->GetLeft());
    const auto b = TypeOf(instr->GetRight());
    if (a->IsNever() || b->IsNever())
      return CompileType::Never();

    const auto op = instr->GetOp();
    switch (op) {
      case BinaryOp::kEq:
      case BinaryOp::kNeq:
        if (!Comparable(a, b))
          Report(instr, "can't compare " + a->ToString() + " with " + b->ToString());

        return CompileType::Bool();
      case BinaryOp::kLt:
      case BinaryOp::kLe:
      case BinaryOp::kGt:
      case BinaryOp::kGe:
        if (a->IsAny() || b->IsAny())
          return CompileType::Bool();

        if (a->IsString() && b->IsString())
          return CompileType::Bool();

        if ((a->IsNumeric() && b->IsNumeric()) || (a->IsUnit() && a == b)) {
          Arithmetic(BinaryOp::kAdd, a, b, instr);  // reports an Int/Float mix
          return CompileType::Bool();
        }

        Report(instr, "can't order " + a->ToString() + " and " + b->ToString());
        return CompileType::Bool();
      case BinaryOp::kAnd:
      case BinaryOp::kOr:
        if (!(a->IsBool() || a->IsAny()) || !(b->IsBool() || b->IsAny()))
          Report(instr, "`&&` and `||` need Bool operands, not " + a->ToString() + " and " + b->ToString());

        return CompileType::Bool();
      case BinaryOp::kAdd:
        if (a->IsAny() || b->IsAny())
          return CompileType::Any();

        if (a->IsString() && b->IsString())
          return CompileType::String();

        if (a->IsSeq() && b->IsSeq())
          return CompileType::Seq(CompileType::Join(a->GetElementType(), b->GetElementType()));

        if (a->IsRecord() && b->IsRecord()) {
          std::map<std::string, CompileType::Field> merged{};
          for (const auto& f : a->GetFields())
            merged[f.name] = f;

          for (const auto& f : b->GetFields())
            merged[f.name] = f;

          std::vector<CompileType::Field> fields{};
          for (const auto& [name, field] : merged)
            fields.push_back(field);

          return CompileType::Record(fields);
        }

        return Arithmetic(op, a, b, instr);
      default:
        if (a->IsAny() || b->IsAny())
          return CompileType::Any();

        return Arithmetic(op, a, b, instr);
    }
  }

  auto UnaryResult(UnaryOpInstr* instr) -> CompileType* {
    const auto a = TypeOf(instr->GetValue());
    if (a->IsNever() || a->IsAny())
      return a;

    switch (instr->GetOp()) {
      case UnaryOp::kStringify:
        // the string is made when the program runs, so it is as tagged as what makes it
        return CompileType::String();
      case UnaryOp::kBang:
        if (!a->IsBool())
          Report(instr, "`!` needs a Bool, not " + a->ToString());

        return CompileType::Bool();
      default:
        if (a->IsNumeric() || a->IsUnit())
          return a;

        Report(instr, "can't negate " + a->ToString());
        return CompileType::Any();
    }
  }

  auto ConstantType(Object* value) -> CompileType* {
    switch (value->GetType()) {
      case kNoneType:
        return CompileType::None();
      case kBoolType:
        return CompileType::Bool();
      case kIntType:
        return CompileType::Int();
      case kFloatType:
        return CompileType::Float();
      case kNumberType:
        return CompileType::Number();
      case kStringType:
        return CompileType::String();
#define DEFINE_CASE(Name) \
  case k##Name##Type:     \
    return CompileType::Name();
        FOR_EACH_COLOR_MODEL(DEFINE_CASE)
#undef DEFINE_CASE
      case kVec2Type:
        return CompileType::Vec2();
      case kVec3Type:
        return CompileType::Vec3();
      case kRectType:
        return CompileType::Rect();
      case kPxType:
        return CompileType::Px();
      case kPctType:
        return CompileType::Pct();
      case kFrType:
        return CompileType::Fr();
      default:
        return CompileType::Any();
    }
  }

  auto PropertyName(Property* property) -> std::string {
    return std::string(property->GetPropertyName()->GetData());
  }

  static auto CanImplicitlyCast(CompileType* from, CompileType* to) -> bool {
    if (!from || !to || from == to || from->IsNever())
      return false;

    if (from->IsInt() && to->IsFloat())
      return true;

    if (from->CanFail() && !to->CanFail() && to->IsNullable())
      return CompileType::IsAssignable(from->WithoutError(), to);

    return false;
  }

  void CoerceIfNeeded(Instruction* user, uint64_t input_idx, CompileType* from, CompileType* to) {
    if (!stack_.empty() && stack_.back()->report && CanImplicitlyCast(from, to)) {
      InsertImplicitCastBefore(user, input_idx, from, to);
    }
  }

  void InsertImplicitCastBefore(Instruction* user, uint64_t input_idx, CompileType* from, CompileType* to) {
    Value* orig = user->GetInputAt(input_idx);

    if (from->CanFail() && !to->CanFail() && to->IsNullable()) {
      auto* decay = DecayErrorInstr::New(orig);
      decay->SetCompileType(to);

      Instruction* prev = user->GetPrevious();
      Instruction::Link(prev, decay);
      Instruction::Link(decay, user);

      user->SetInputAt(input_idx, Value::New(decay));
      return;
    }

    auto* cast = CastInstr::New(CompileTypeToTypeId(from), CompileTypeToTypeId(to), orig);
    cast->SetCompileType(to);

    Instruction* prev = user->GetPrevious();
    Instruction::Link(prev, cast);
    Instruction::Link(cast, user);

    user->SetInputAt(input_idx, Value::New(cast));
  }

  auto LoadPropertyType(Instruction* at, Value* instance, Property* property, const bool safe) -> CompileType* {
    auto type = TypeOf(instance);
    if (type->IsNever())
      return type;

    if (type->IsAny() || type->IsNode())
      return CompileType::Any();

    const auto name = PropertyName(property);
    const auto nullable = type->IsNullable();
    if (nullable) {
      if (!safe)
        Report(at, "`" + type->ToString() + "` may be None; use `?.` to access `" + name + "`");

      type = type->WithoutNone();
    }

    const auto wrap_nullable = [&](CompileType* t) -> CompileType* {
      return (safe && nullable) ? CompileType::Union({t, CompileType::None()}) : t;
    };

    if (type->CanFail()) {
      Report(at, std::format("{} may be an Error, handle it with ! or !! first, or decay to T?", type->ToString()));
      return CompileType::Never();
    }

    if (type->IsColor() || type->IsVec2() || type->IsVec3() || type->IsRect()) {
      if (VectorPropertyLane(type, name))
        return wrap_nullable(CompileType::Float());

      if (const auto swizzle = ParseSwizzle(type, name)) {
        CompileType* out_ty = swizzle->indices.size() == 2 ? CompileType::Vec2()
                            : swizzle->indices.size() == 3 ? CompileType::Vec3()
                                                           : (swizzle->is_color ? type : CompileType::Rect());
        return wrap_nullable(out_ty);
      }

      Report(at, type->ToString() + " has no property `" + name + "`");
      return CompileType::Never();
    }

    if (!type->IsRecord()) {
      Report(at, "can't read property `" + name + "` of " + type->ToString());
      return CompileType::Any();
    }

    const auto field = type->FindField(name);
    if (!field) {
      Report(at, type->ToString() + " has no property `" + name + "`");
      return CompileType::Any();
    }

    auto result = field->type;
    if (field->optional || (safe && nullable))
      result = CompileType::Union({result, CompileType::None()});

    return result;
  }

  auto RecordType(NewRecordInstr* record, Context& ctx) -> CompileType* {
    std::map<std::string, CompileType::Field> fields{};
    const auto it = ctx.users.find(record);
    if (it != ctx.users.end()) {
      for (const auto user : it->second) {
        if (const auto store = user->AsStoreProperty()) {
          if (store->GetInstance()->GetDefinition() != record)
            continue;

          const auto name = PropertyName(store->GetProperty());
          fields[name] = {name, TypeOf(store->GetValue()), false};
        } else if (const auto spread = user->AsSpread()) {
          if (spread->GetInstance()->GetDefinition() != record)
            continue;

          const auto source = TypeOf(spread->GetValue());
          if (source->IsNever())
            continue;

          if (source->IsAny())
            return CompileType::Any();

          if (!source->IsRecord()) {
            Report(spread, "can only spread a record, not " + source->ToString());
            return CompileType::Any();
          }

          for (const auto& field : source->GetFields())
            fields[field.name] = field;
        }
      }
    }

    std::vector<CompileType::Field> list{};
    for (const auto& [name, field] : fields)
      list.push_back(field);

    return CompileType::Record(list);
  }

  // ── geometry from a list ─────────────────────────────────────────────────
  // A list of numbers can be used where a Vec2, a Vec3 or a Rect is wanted (see CompileType::IsAssignable). A list that
  // is written out is known to have so many numbers, so it can be told now that it has the wrong number. One that is
  // not is checked when it is converted.
  static auto Lanes(CompileType* type) -> size_t {
    return type->IsVec2() ? 2 : type->IsVec3() ? 3 : type->IsRect() ? 4 : 0;
  }

  static auto ShapeProblem(Value* value, CompileType* to) -> std::string {
    const auto lanes = Lanes(to);
    const auto def = value != nullptr ? value->GetDefinition() : nullptr;
    const auto list = lanes != 0 && def != nullptr ? def->AsNewList() : nullptr;
    if (list == nullptr || list->GetInputs().size() == lanes)
      return {};

    return "a " + to->ToString() + " takes " + std::to_string(lanes) + " numbers, but this list has " +
           std::to_string(list->GetInputs().size());
  }

  // What to add to "X but Y is expected" when X is a list that is not what makes Y.
  static auto GeometryHint(CompileType* from, CompileType* to) -> std::string {
    if (Lanes(to) == 0 || !from->IsSeq())
      return {};

    return " (a list becomes a " + to->ToString() + " when it is " + std::to_string(Lanes(to)) +
           " numbers that are all Int or all Float)";
  }

  auto ListType(NewListInstr* list, Context& ctx) -> CompileType* {
    auto element = CompileType::Never();
    for (const auto input : list->GetInputs())
      element = CompileType::Join(element, TypeOf(input));

    if (const auto it = ctx.users.find(list); it != ctx.users.end()) {
      for (const auto user : it->second) {
        if (const auto store = user->AsStoreIndex(); store && store->GetInstance()->GetDefinition() == list)
          element = CompileType::Join(element, TypeOf(store->GetValue()));
      }
    }

    return CompileType::Seq(element);
  }

  auto CallResult(CallInstr* call) -> CompileType* {
    const auto target_value = call->GetTarget();
    const auto& args = call->GetArgs();

    if (const auto closure = IsPendingClosure(target_value)) {
      std::vector<CompileType*> params{};
      for (const auto arg : args)
        params.push_back(IsPendingClosure(arg) ? CompileType::Any() : TypeOf(arg));

      if (params.size() == ClosureArity(closure))
        AnalyzeClosure(closure, params);
    }

    const auto target = TypeOf(target_value);
    if (target->IsNever())
      return target;

    if (target->IsAny()) {
      for (const auto arg : args)
        TypeOf(arg);

      return CompileType::Any();
    }

    if (!target->IsFunction()) {
      Report(call, "can't call " + target->ToString());
      return CompileType::Any();
    }

    const auto& params = target->GetParameters();
    const auto direct = target_value->GetDefinition()->AsLoadFunction();
    if (direct && direct->GetFunction()->IsExtern()) {
      size_t position = 0;
      for (const auto& param : direct->GetFunction()->GetCSignature()->params) {
        if (param.kind == CType::kOut)
          continue;

        if (param.kind == CType::kCallback && position < args.size()) {
          const auto given = args[position]->GetDefinition()->AsLoadFunction();
          if (!given || given->GetFunction()->IsExtern())
            Report(call, "argument " + std::to_string(position + 1) +
                             ": a callback must be the name of a function written in Kura, not a closure or a value");
        }

        position++;
      }
    }

    const auto variadic =
        direct && direct->GetFunction()->IsExtern() && direct->GetFunction()->GetCSignature()->variadic;
    if (variadic ? args.size() < params.size() : params.size() != args.size()) {
      Report(call, std::string("expected ") + (variadic ? "at least " : "") + std::to_string(params.size()) +
                       " argument(s) but got " + std::to_string(args.size()));
      return target->GetResult();
    }

    for (size_t idx = 0; idx < args.size(); idx++) {
      if (idx >= params.size()) {
        const auto extra = TypeOf(args[idx]);
        if (!(extra->IsInt() || extra->IsFloat() || extra->IsBool() || extra->IsString() || extra->IsHandle()))
          Report(call,
                 "argument " + std::to_string(idx + 1) + " is " + extra->ToString() +
                     ", which can't be passed to a variadic C function (use an Int, Float, Bool, String or handle)");
        continue;
      }

      if (const auto closure = IsPendingClosure(args[idx])) {
        std::vector<CompileType*> expected(ClosureArity(closure), CompileType::Any());
        if (params[idx]->IsFunction() && params[idx]->GetParameters().size() == expected.size())
          expected = params[idx]->GetParameters();

        AnalyzeClosure(closure, expected);
      }

      const auto arg = TypeOf(args[idx]);
      if (CanImplicitlyCast(arg, params[idx])) {
        CoerceIfNeeded(call, idx + 1, arg, params[idx]);
      } else if (!CompileType::IsAssignable(arg, params[idx])) {
        Report(call, "argument " + std::to_string(idx + 1) + " is " + arg->ToString() + " but " +
                         params[idx]->ToString() + " is expected" + GeometryHint(arg, params[idx]));
      } else if (const auto problem = ShapeProblem(args[idx], params[idx]); !problem.empty()) {
        Report(call, "argument " + std::to_string(idx + 1) + ": " + problem);
      }
    }

    return target->GetResult();
  }

  auto Transfer(Instruction* instr, const std::vector<CompileType*>& params) -> bool {
    if (instr->IsPushHandler() || instr->IsPopHandler())
      return false;

    auto& ctx = *stack_.back();

    if (const auto sc = instr->AsSuspendChan()) {
      const auto ch_ty = TypeOf(sc->GetChannel());
      if (ch_ty->IsNever())
        return false;

      if (!ch_ty->IsChan() && !ch_ty->IsAny()) {
        Report(instr, "expected a channel (`chan T`), got " + ch_ty->ToString());
        return false;
      }

      if (sc->IsSend()) {
        if (ch_ty->IsChan() && ch_ty->GetChanDir() == ChanDir::kRecv)
          Report(instr, "cannot send on a receive-only channel `" + ch_ty->ToString() + "`");

        const auto val_ty = TypeOf(sc->GetValue());
        const auto elem_ty = ch_ty->IsChan() ? ch_ty->GetElementType() : CompileType::Any();
        if (CanImplicitlyCast(val_ty, elem_ty)) {
          CoerceIfNeeded(const_cast<SuspendChanInstr*>(sc), 1, val_ty, elem_ty);
        } else if (!CompileType::IsAssignable(val_ty, elem_ty)) {
          Report(instr, "cannot send " + val_ty->ToString() + " on `" + ch_ty->ToString() + "`");
        }
      } else {
        if (ch_ty->IsChan() && ch_ty->GetChanDir() == ChanDir::kSend)
          Report(instr, "cannot receive from a send-only channel `" + ch_ty->ToString() + "`");
      }

      return false;
    }

    if (const auto branch = instr->AsBranch()) {
      const auto condition = TypeOf(branch->GetCondition());
      if (!(condition->IsBool() || condition->IsAny() || condition->IsNever()))
        Report(instr, "the condition is " + condition->ToString() + ", not Bool");

      return false;
    }

    if (const auto ret = instr->AsReturn()) {
      const auto type = TypeOf(ret->GetValue());
      ctx.result = ctx.result ? CompileType::Join(ctx.result, type) : type;
      return Set(ret, type);
    }

    if (const auto keep = instr->AsBenchmarkKeep()) {
      TypeOf(keep->GetValue());
      return false;
    }

    if (const auto defer = instr->AsDefer()) {
      const auto res_ty = TypeOf(defer->GetResult());
      if (!res_ty->IsNone() && !res_ty->IsAny() && !res_ty->IsNever()) {
        Report(instr, "deferred expression returns `" + res_ty->ToString() +
                          "`, which is ignored; wrap in `{ ... }` or return `None`");
      }

      return false;
    }

    if (const auto timer = instr->AsBenchmarkTimer()) {
      const auto state = TypeOf(timer->GetState());
      const auto expected = decls_.contains("BenchmarkState")
                              ? Resolve(decls_["BenchmarkState"]->GetDefinition(), {}, "BenchmarkState")
                              : CompileType::Any();
      if (!CompileType::IsAssignable(state, expected))
        Report(instr, "`pause`/`resume` requires a `BenchmarkState`, not " + state->ToString());
      return false;
    }

    if (instr->IsBenchmarkStart() || instr->IsBenchmarkStop())
      return false;

    if (const auto store = instr->AsStoreLocal()) {
      const auto type = TypeOf(store->GetValue());
      auto declared = type;
      if (const auto it = annotations_.find(store->GetLocal()); it != annotations_.end()) {
        declared = Resolve(it->second, {}, "let " + std::string(store->GetLocal()->GetName()->GetData()));
        if (CanImplicitlyCast(type, declared)) {
          CoerceIfNeeded(store, StoreLocalInstr::kValuePos, type, declared);
        } else if (!CompileType::IsAssignable(type, declared)) {
          Report(instr, "`" + std::string(store->GetLocal()->GetName()->GetData()) + "` is declared " +
                            declared->ToString() + " but its value is " + type->ToString() +
                            GeometryHint(type, declared));
        } else if (const auto problem = ShapeProblem(store->GetValue(), declared); !problem.empty()) {
          Report(instr, "`" + std::string(store->GetLocal()->GetName()->GetData()) + "`: " + problem);
        }
      }

      const auto before = globals_.find(store->GetLocal());
      const auto changed = before == globals_.end() || before->second != declared;
      globals_[store->GetLocal()] = declared;
      return changed;
    }

    if (const auto store = instr->AsStoreIndex()) {
      const auto type = TypeOf(store->GetInstance());
      if (!(type->IsSeq() || type->IsNode() || type->IsAny() || type->IsNever()))
        Report(instr, "can't store into " + type->ToString());

      return false;
    }

    if (instr->IsStoreProperty() || instr->IsSpread() || instr->IsGoto() || instr->IsLabel() || instr->IsGraphEntry() ||
        instr->IsTargetEntry() || instr->IsJoinEntry())
      return false;

    const auto def = instr->IsDefinition() ? static_cast<Definition*>(instr) : nullptr;
    if (!def)
      return false;

    if (const auto lf = instr->AsLoadFrame()) {
      const auto& slots = ctx.graph->GetCoroLayout().slots;
      CompileType* slot_ty =
          (lf->GetSlot() < slots.size() && slots[lf->GetSlot()].type) ? slots[lf->GetSlot()].type : CompileType::Any();
      return Set(def, slot_ty);
    }

    if (const auto ts = instr->AsTrySend()) {
      const auto ch_ty = TypeOf(ts->GetTarget());
      const auto val_ty = TypeOf(ts->GetValue());
      if (ch_ty->IsNever() || val_ty->IsNever())
        return Set(def, CompileType::Never());

      if (!ch_ty->IsChan() && !ch_ty->IsAny()) {
        Report(instr, "expected a channel (`chan T`), got " + ch_ty->ToString());
        return Set(def, CompileType::Union({CompileType::Bool(), ErrorCompileType()}));
      }

      if (ch_ty->IsChan() && ch_ty->GetChanDir() == ChanDir::kRecv)
        Report(instr, "cannot send on a receive-only channel `" + ch_ty->ToString() + "`");

      const auto elem_ty = ch_ty->IsChan() ? ch_ty->GetElementType() : CompileType::Any();
      if (CanImplicitlyCast(val_ty, elem_ty)) {
        CoerceIfNeeded(const_cast<TrySendInstr*>(ts), TrySendInstr::kValuePos, val_ty, elem_ty);
      } else if (!CompileType::IsAssignable(val_ty, elem_ty)) {
        Report(instr, "cannot send " + val_ty->ToString() + " on `" + ch_ty->ToString() + "`");
      }

      return Set(def, CompileType::Union({CompileType::Bool(), ErrorCompileType()}));
    }

    if (const auto cl = instr->AsClone()) {
      const auto val_ty = TypeOf(cl->GetValue());
      if (val_ty->IsNever())
        return Set(def, CompileType::Never());

      const auto contains_chan = [](auto& self, CompileType* t) -> bool {
        if (!t)
          return false;

        if (t->IsChan())
          return true;

        if (t->IsDistinct())
          return self(self, t->GetUnderlying());

        if (t->IsSeq())
          return self(self, t->GetElementType());

        if (t->IsTuple()) {
          for (auto* m : t->GetMembers())
            if (self(self, m))
              return true;
        }

        if (t->IsRecord()) {
          for (const auto& f : t->GetFields())
            if (self(self, f.type))
              return true;
        }

        if (t->IsUnion()) {
          for (auto* alt : t->GetAlternatives())
            if (self(self, alt))
              return true;
        }

        return false;
      };

      if (contains_chan(contains_chan, val_ty))
        Report(instr, "cannot clone `" + val_ty->ToString() + "` because channels cannot be duplicated");

      return Set(def, val_ty);
    }

    if (const auto tr = instr->AsTryRecv()) {
      const auto ch_ty = TypeOf(tr->GetTarget());
      if (ch_ty->IsNever())
        return Set(def, CompileType::Never());

      if (!ch_ty->IsChan() && !ch_ty->IsAny()) {
        Report(instr, "expected a channel (`chan T`), got " + ch_ty->ToString());
        return Set(def, CompileType::Any());
      }

      if (ch_ty->IsChan() && ch_ty->GetChanDir() == ChanDir::kSend)
        Report(instr, "cannot receive from a send-only channel `" + ch_ty->ToString() + "`");

      const auto elem_ty = ch_ty->IsChan() ? ch_ty->GetElementType() : CompileType::Any();
      return Set(def, CompileType::Union({elem_ty, CompileType::None(), ErrorCompileType()}));
    }

    if (const auto cl = instr->AsClose()) {
      const auto ch_ty = TypeOf(cl->GetTarget());
      if (ch_ty->IsNever())
        return Set(def, CompileType::Never());

      if (!ch_ty->IsChan() && !ch_ty->IsAny()) {
        Report(instr, "`close` expects a channel (`chan T`), got " + ch_ty->ToString());
        return Set(def, CompileType::Union({CompileType::None(), ErrorCompileType()}));
      }

      if (ch_ty->IsChan() && ch_ty->GetChanDir() == ChanDir::kRecv)
        Report(instr, "cannot close a receive-only channel `" + ch_ty->ToString() + "`");

      return Set(def, CompileType::Union({CompileType::None(), ErrorCompileType()}));
    }

    if (const auto sel = instr->AsSelect()) {
      for (const auto& c : sel->GetCases()) {
        const auto ch_ty = TypeOf(sel->GetInputAt(c.chan_input_idx));
        if (!ch_ty->IsChan() && !ch_ty->IsAny() && !ch_ty->IsNever()) {
          Report(instr, "`select` case expects a channel, got " + ch_ty->ToString());
          continue;
        }
        if (c.is_send) {
          if (ch_ty->IsChan() && ch_ty->GetChanDir() == ChanDir::kRecv)
            Report(instr, "cannot send on a receive-only channel `" + ch_ty->ToString() + "`");
          const auto val_ty = TypeOf(sel->GetInputAt(c.val_input_idx));
          const auto elem_ty = ch_ty->IsChan() ? ch_ty->GetElementType() : CompileType::Any();
          if (CanImplicitlyCast(val_ty, elem_ty)) {
            CoerceIfNeeded(const_cast<SelectInstr*>(sel), c.val_input_idx, val_ty, elem_ty);
          } else if (!CompileType::IsAssignable(val_ty, elem_ty)) {
            Report(instr, "cannot send " + val_ty->ToString() + " on `" + ch_ty->ToString() + "`");
          }
        } else if (ch_ty->IsChan() && ch_ty->GetChanDir() == ChanDir::kSend) {
          Report(instr, "cannot receive from a send-only channel `" + ch_ty->ToString() + "`");
        }
      }
      return Set(def, CompileType::Tuple({CompileType::Int(), CompileType::Any()}));
    }

    if (const auto nc = instr->AsNewChan()) {
      const auto cap_ty = TypeOf(nc->GetCapacity());
      if (!(cap_ty->IsInt() || cap_ty->IsAny() || cap_ty->IsNever()))
        Report(instr, "channel capacity must be an Int, not " + cap_ty->ToString());

      const auto elem_ty = Resolve(nc->GetElement(), {}, "channel");
      return Set(def, CompileType::Chan(ChanDir::kBoth, elem_ty));
    }

    if (const auto* u = instr->AsUnwrapError()) {
      const auto src = TypeOf(u->GetValue());
      if (src->IsNever() || src->IsAny())
        return Set(def, src);

      if (!src->CanFail()) {
        Report(instr, std::format("`!` can only be used on a failible type `T!`, not {}", src->ToString()));
        return Set(def, src);
      }

      return Set(def, src->WithoutError());
    }

    if (const auto* decay = instr->AsDecayError()) {
      const auto src = TypeOf(decay->GetValue());
      if (src->IsNever() || src->IsAny())
        return Set(def, src);
      return Set(def, CompileType::Union({
                          src->WithoutError(),
                          CompileType::None(),
                      }));
    }

    if (const auto perf = instr->AsPerform()) {
      const auto it = cmd_ops_.find(perf->GetOpName());
      if (it == cmd_ops_.end())
        return Set(def, CompileType::Any());

      const auto& sig = it->second;
      const auto& args = perf->GetArgs();
      for (size_t i = 0; i < std::min(args.size(), sig.params.size()); i++) {
        const auto arg_ty = TypeOf(args[i]);
        if (CanImplicitlyCast(arg_ty, sig.params[i])) {
          CoerceIfNeeded(perf, i, arg_ty, sig.params[i]);
        } else if (!CompileType::IsAssignable(arg_ty, sig.params[i])) {
          Report(perf, "argument " + std::to_string(i + 1) + " of `" + perf->GetOpName() + "` is " +
                           arg_ty->ToString() + " but " + sig.params[i]->ToString() + " is expected");
        }
      }

      return Set(def, sig.result);
    }

    if (const auto rv = instr->AsResumeValue()) {
      for (const auto blk : ctx.graph->GetReversePostorder()) {
        const auto last = FlowGraph::GetTerminator(blk);
        if (!last)
          continue;

        if (const auto* susp = last->AsSuspend(); susp && susp->GetStep() == rv->GetStep()) {
          if (susp->GetStep() == rv->GetStep()) {
            // Also type-check the arguments passed to `SuspendInstr`!
            const auto it = cmd_ops_.find(susp->GetOpName());
            if (it != cmd_ops_.end()) {
              const auto& sig = it->second;
              const auto& args = susp->GetArgs();
              for (size_t i = 0; i < std::min(args.size(), sig.params.size()); i++) {
                const auto arg_ty = TypeOf(args[i]);
                if (CanImplicitlyCast(arg_ty, sig.params[i])) {
                  CoerceIfNeeded(const_cast<SuspendInstr*>(susp), i, arg_ty, sig.params[i]);
                } else if (!CompileType::IsAssignable(arg_ty, sig.params[i])) {
                  Report(const_cast<SuspendInstr*>(susp), "argument " + std::to_string(i + 1) + " of `" +
                                                              susp->GetOpName() + "` is " + arg_ty->ToString() +
                                                              " but " + sig.params[i]->ToString() + " is expected");
                }
              }
              return Set(def, sig.result);
            }
          }
        }

        if (const auto* sc = last->AsSuspendChan(); sc && sc->GetStep() == rv->GetStep()) {
          if (sc->IsSend())
            return Set(def, CompileType::Union({CompileType::None(), ErrorCompileType()}));

          const auto ch_ty = TypeOf(sc->GetChannel());
          const auto elem_ty = ch_ty->IsChan() ? ch_ty->GetElementType() : CompileType::Any();
          return Set(def, CompileType::Union({elem_ty, ErrorCompileType()}));
        }

        if (const auto* sel = last->AsSelect(); sel && sel->IsBlocking() && sel->GetStep() == rv->GetStep()) {
          return Set(def, CompileType::Tuple({CompileType::Int(), CompileType::Any()}));
        }
      }

      return Set(def, CompileType::Any());
    }

    if (const auto res = instr->AsResume()) {
      TypeOf(res->GetValue());
      return Set(def, CompileType::Any());
    }

    if (const auto t = instr->AsNewTuple()) {
      std::vector<CompileType*> elements{};
      for (uint64_t idx = 0; idx < t->GetNumberOfInputs(); idx++) {
        CompileType* elem_ty = TypeOf(t->GetInputAt(idx));
        if (t->IsSpreadAt(idx)) {
          if (elem_ty->IsNever())
            return Set(def, CompileType::Never());

          if (!elem_ty->IsTuple()) {
            Report(instr, "can only spread a tuple into a tuple, not " + elem_ty->ToString());
            return Set(def, CompileType::Any());
          }

          for (CompileType* inner : elem_ty->GetMembers())
            elements.push_back(inner);
        } else {
          elements.push_back(elem_ty);
        }
      }

      return Set(def, CompileType::Tuple(std::move(elements)));
    }

    if (const auto* native = instr->AsCallNative()) {
      for (const auto arg : native->GetArgs())
        TypeOf(arg);

      return Set(def, native->GetReturnType());
    }

    if (const auto s = instr->AsSliceTuple()) {
      const auto src = TypeOf(s->GetValue());
      if (src->IsNever())
        return Set(def, CompileType::Never());

      if (!src->IsTuple()) {
        Report(instr, "can only destructure a tuple with `...`, not " + src->ToString());
        return Set(def, CompileType::Any());
      }

      const auto& elems = src->GetMembers();
      const uint64_t min_len = s->GetPrefix() + s->GetSuffix();
      if (elems.size() < min_len) {
        Report(instr, "tuple of size " + std::to_string(elems.size()) +
                          " has too few elements for pattern requiring at least " + std::to_string(min_len));
        return Set(def, CompileType::Any());
      }

      std::vector<CompileType*> sub(elems.begin() + s->GetPrefix(), elems.end() - s->GetSuffix());
      return Set(def, CompileType::Tuple(std::move(sub)));
    }

    if (const auto t = instr->AsRectIntersects())
      return Set(def, CompileType::Bool());

    if (const auto c = instr->AsConstant())
      return Set(def, ConstantType(c->GetValue()));

    if (instr->IsLayoutRect())
      return Set(def, CompileType::Rect());

    if (const auto p = instr->AsParameter())
      return Set(def, p->GetIndex() < params.size() ? params[p->GetIndex()] : CompileType::Any());

    if (const auto f = instr->AsLoadFunction())
      return Set(def, FunctionType(f->GetFunction()));

    if (const auto nc = instr->AsNewColor()) {
      for (uint64_t i = 0; i < 4; i++) {
        const auto comp = TypeOf(nc->GetInputAt(i));
        const bool allow_pct = !(i == 0 && nc->GetModel() != ColorModel::kRgbaColor);
        if (!(comp->IsNumeric() || (allow_pct && comp->IsPct()) || comp->IsAny() || comp->IsNever()))
          Report(instr, "color component must be a Number" + std::string(allow_pct ? " or Pct" : "") + ", not " +
                            comp->ToString());
      }
      return Set(def, CompileType::Color(nc->GetModel()));
    }

    if (const auto cc = instr->AsCastColor()) {
      const auto src = TypeOf(cc->GetValue());
      if (!(src->IsColor() || src->IsAny() || src->IsNever()))
        Report(instr, "can't convert " + src->ToString() + " to color");

      return Set(def, CompileType::Color(cc->GetTarget()));
    }

    if (const auto mc = instr->AsMathCall()) {
      const auto op = mc->GetOp();
      auto* a = TypeOf(mc->GetInputAt(0));

      if (op == MathOp::kLength || op == MathOp::kNormalize) {
        if (!(a->IsVec2() || a->IsVec3() || a->IsAny() || a->IsNever()))
          Report(instr, "expected Vec2 or Vec3, got " + a->ToString());
        return Set(def, op == MathOp::kLength ? CompileType::Float() : a);
      }

      auto* b = TypeOf(mc->GetInputAt(1));
      if (op == MathOp::kDot) {
        if (!((a->IsVec2() && b->IsVec2()) || (a->IsVec3() && b->IsVec3()) || a->IsAny() || b->IsAny()))
          Report(instr, "dot() requires matching Vec2 or Vec3 operands");
        return Set(def, CompileType::Float());
      }

      auto* c = TypeOf(mc->GetInputAt(2));
      const bool is_lerp_type =
          a->IsNumeric() || a->IsUnit() || a->IsVec2() || a->IsVec3() || a->IsRect() || a->IsColor();
      if (!is_lerp_type && !a->IsAny() && !a->IsNever())
        Report(instr, "unsupported type for math op: " + a->ToString());

      if (op == MathOp::kLerp) {
        if (!(c->IsNumeric() || c->IsPct() || c->IsAny() || c->IsNever()))
          Report(instr, "lerp() factor `t` must be numeric or Pct, got " + c->ToString());
        return Set(def, CompileType::Join(a, b));
      }

      // kClamp(x, min, max)
      return Set(def, CompileType::Join(a, CompileType::Join(b, c)));
    }

    if (const auto l = instr->AsLoadLocal()) {
      const auto it = globals_.find(l->GetLocal());
      return Set(def, it == globals_.end() ? CompileType::Any() : it->second);
    }

    if (const auto b = instr->AsBinaryOp())
      return Set(def, BinaryResult(b));

    if (const auto u = instr->AsUnaryOp())
      return Set(def, UnaryResult(u));

    if (const auto r = instr->AsNewRecord())
      return Set(def, RecordType(r, ctx));

    if (const auto l = instr->AsNewList())
      return Set(def, ListType(l, ctx));

    if (const auto a = instr->AsSeqAppend()) {
      const auto seq_ty = TypeOf(a->GetSeq());
      const auto item_ty = TypeOf(a->GetItem());
      if (seq_ty->IsNever())
        return Set(def, CompileType::Never());
      if (seq_ty->IsSeq())
        return Set(def, CompileType::Seq(CompileType::Join(seq_ty->GetElementType(), item_ty)));
      return Set(def, CompileType::Any());
    }

    if (const auto c = instr->AsCast()) {
      const auto src = TypeOf(c->GetValue());
      if (src->IsNever())
        return Set(def, CompileType::Never());

      c->SetFromType(CompileTypeToTypeId(src));

      if (!c->GetTargetName().empty()) {
        const auto decl_it = decls_.find(c->GetTargetName());
        if (decl_it == decls_.end() || !decl_it->second->IsDistinct()) {
          Report(instr, "unknown distinct type `" + c->GetTargetName() + "`");
          return Set(def, CompileType::Any());
        }
        CompileType* base = Resolve(decl_it->second->GetDefinition(), {}, "type " + c->GetTargetName());
        CompileType* dst = GetOrCreateDistinctType(c->GetTargetName(), base);
        if (!CompileType::IsAssignable(src, base)) {
          Report(instr, std::format("can't construct `{}` from {}: expected {}", dst->ToString(), src->ToString(),
                                    base->ToString()));
        }
        return Set(def, dst);
      }

      CompileType* eff_src = src->IsDistinct() ? src->GetUnderlying() : src;

      switch (c->GetToType()) {
        case BuiltinTypes::kStringType:
          return Set(def, CompileType::String());

        case BuiltinTypes::kBoolType:
          return Set(def, CompileType::Bool());

        case BuiltinTypes::kIntType:
          if (!(eff_src->IsNumeric() || eff_src->IsBool() || eff_src->IsString() || eff_src->IsAny()))
            Report(instr, std::format("can't cast {} to Int", src->ToString()));
          return Set(def, CompileType::Int());

        case BuiltinTypes::kFloatType:
          if (!(eff_src->IsNumeric() || eff_src->IsBool() || eff_src->IsString() || eff_src->IsAny()))
            Report(instr, std::format("can't cast {} to Float", src->ToString()));
          return Set(def, CompileType::Float());

        default:
          return Set(def, CompileType::Any());
      }
    }

    if (instr->IsNewNode())
      return Set(def, CompileType::Node());

    if (const auto l = instr->AsLoadProperty())
      return Set(def, LoadPropertyType(instr, l->GetInstance(), l->GetProperty(), false));

    if (const auto l = instr->AsLoadPropertySafely())
      return Set(def, LoadPropertyType(instr, l->GetInstance(), l->GetProperty(), true));

    if (const auto l = instr->AsLoadIndex()) {
      const auto type = TypeOf(l->GetInstance());
      const auto index = TypeOf(l->GetIndex());
      if (!(index->IsInt() || index->IsNumber() || index->IsAny() || index->IsNever()))
        Report(instr, "an index must be an Int, not " + index->ToString());

      if (type->IsTuple()) {
        const auto c_instr = l->GetIndex()->GetDefinition() ? l->GetIndex()->GetDefinition()->AsConstant() : nullptr;
        const auto c = c_instr ? c_instr->AsConstantInt() : nullptr;
        if (!c) {
          Report(instr, "tuple index must be a constant integer literal");
          return Set(def, CompileType::Any());
        }

        const int64_t idx = c->GetValue();
        const auto& elems = type->GetMembers();
        const int64_t real_idx = idx < 0 ? static_cast<int64_t>(elems.size()) + idx : idx;
        if (real_idx < 0 || static_cast<size_t>(real_idx) >= elems.size()) {
          Report(instr, "tuple index " + std::to_string(idx) + " out of bounds for tuple of size " +
                            std::to_string(elems.size()));
          return Set(def, CompileType::Any());
        }

        return Set(def, elems[static_cast<size_t>(real_idx)]);
      }

      if (type->IsSeq())
        return Set(def, type->GetElementType());

      if (!(type->IsAny() || type->IsNode() || type->IsNever()))
        Report(instr, "can't index " + type->ToString());

      return Set(def, type->IsNever() ? type : CompileType::Any());
    }

    if (const auto l = instr->AsLoadLength()) {
      const auto type = TypeOf(l->GetInstance());
      if (!(type->IsSeq() || type->IsNode() || type->IsAny() || type->IsNever()))
        Report(instr, "can't iterate over " + type->ToString());

      return Set(def, CompileType::Int());
    }

    if (const auto v = instr->AsNewVariant()) {
      const auto payload = v->HasPayload() ? TypeOf(v->GetPayload()) : nullptr;
      if (v->GetVariantName() == "Some") {
        if (!payload) {
          Report(instr, "`Some` needs a value");
          return Set(def, CompileType::Any());
        }

        return Set(def, payload);
      }

      const auto declared = declared_variants_.find(v->GetVariantName());
      if (declared == declared_variants_.end()) {
        Report(instr, "unknown variant `" + v->GetVariantName() + "`");
        return Set(def, CompileType::Any());
      }

      const auto expected = declared->second->GetPayload();
      if (v->IsOpen()) {
        // TODO(@s0cks): implement
      } else if (!expected != !payload) {
        Report(instr, expected ? "`" + v->GetVariantName() + "` needs a payload"
                               : "`" + v->GetVariantName() + "` takes no payload");
      } else if (expected && !payload->IsNever() && !CompileType::IsAssignable(payload, expected)) {
        Report(instr,
               "`" + v->GetVariantName() + "` carries " + expected->ToString() + " but got " + payload->ToString());
      }

      return Set(def, declared->second);
    }

    if (const auto t = instr->IsRectPastClip())
      return Set(def, CompileType::Bool());

    if (const auto t = instr->AsTestVariant()) {
      const auto subject = TypeOf(t->GetValue());
      if (t->GetVariantName() == "Error") {
        if (!subject->IsAny() && !subject->IsNever() && !subject->CanFail())
          Report(instr, "`" + t->GetVariantName() + "` can never match a " + subject->ToString());

        return Set(def, CompileType::Bool());
      }

      if (!(subject->IsAny() || subject->IsNever() || t->GetVariantName() == "Some") &&
          !subject->FindVariant(t->GetVariantName()))
        Report(instr, "`" + t->GetVariantName() + "` can never match a " + subject->ToString());

      return Set(def, CompileType::Bool());
    }

    if (const auto p = instr->AsLoadVariantPayload()) {
      if (p->GetVariantName() == "Error")
        return Set(def, GetOrCreateDistinctType("Error", CompileType::String()));

      const auto subject = TypeOf(p->GetValue());
      if (subject->IsNever() || subject->IsAny())
        return Set(def, subject);

      if (p->GetVariantName() == "Some")
        return Set(def, subject->WithoutNone());

      const auto variant = subject->FindVariant(p->GetVariantName());
      if (!variant || !variant->GetPayload())
        return Set(def, CompileType::None());

      return Set(def, variant->GetPayload());
    }

    if (const auto c = instr->AsCall())
      return Set(def, CallResult(c));

    if (instr->IsNewClosure())
      return false;

    if (const auto phi = instr->AsPhi()) {
      auto type = CompileType::Never();
      for (const auto& in : phi->GetIncoming()) {
        if (!ctx.dead.contains(in.predecessor))
          type = CompileType::Join(type, TypeOf(in.value));
      }

      const auto label = phi->GetJoin()->HasLabel() ? std::string(phi->GetJoin()->GetLabel()->GetData()) : "";
      if (label.starts_with("sc.join") && !type->IsBool() && !type->IsAny() && !type->IsNever())
        Report(instr, "`&&` and `||` need Bool operands, not " + type->ToString());

      return Set(def, type);
    }

    return false;
  }

  inline auto ErrorCompileType() -> CompileType* {
    return GetOrCreateDistinctType("Error", CompileType::String());
  }

 public:
  Analyzer(Module* module, ModuleGraph* graphs, std::vector<std::string>* errors) :
    module_(module),
    graphs_(graphs),
    errors_(errors) {}

  auto Run() -> bool {
    distinct_compile_types_["Error"] = CompileType::Distinct("Error", CompileType::String());

    const auto& builtins = BuiltinTypeDecls();
    for (const auto decl : builtins)
      decls_[decl->GetName()] = decl;
    for (const auto decl : module_->types) {
      if (std::find_if(builtins.begin(), builtins.end(), [&](const auto* builtin) {
            return builtin->GetName() == decl->GetName();
          }) != builtins.end()) {
        Error("type " + decl->GetName() + ": `" + decl->GetName() +
              "` is a built-in type, so a program can't declare one of its own");
        continue;
      }
      decls_[decl->GetName()] = decl;
    }

    for (const auto binding : module_->bindings) {
      if (binding->GetAnnotation())
        annotations_[binding->GetLocal()] = binding->GetAnnotation();
    }

    for (const auto decl : builtins) {
      resolving_.insert(decl->GetName());
      const auto type = Resolve(decl->GetDefinition(), {}, "type " + decl->GetName());
      resolving_.erase(decl->GetName());
      CollectVariants(type, true);
    }

    for (const auto decl : module_->types) {
      if (!decl->GetParams().empty())
        continue;
      if (decls_[decl->GetName()] != decl)
        continue;  // it took a built-in's name, which was reported above

      resolving_.insert(decl->GetName());
      const auto type = Resolve(decl->GetDefinition(), {}, "type " + decl->GetName());
      resolving_.erase(decl->GetName());
      CollectVariants(type);
    }

    const auto register_cmd_ops = [&](const expr::CommandSpec& cmd) {
      Params cmd_params{};
      for (const auto& tp : cmd.type_params)
        cmd_params[tp] = CompileType::Any();

      for (const auto& [op_name, op] : cmd.ops) {
        CmdOpSig sig{
            .cmd_name = cmd.name,
            .result = Resolve(op.result_type, cmd_params, "cmd " + cmd.name + "." + op_name),
        };
        for (expr::TypeExpr* param_te : op.param_types)
          sig.params.push_back(Resolve(param_te, cmd_params, "cmd " + cmd.name + "." + op_name));
        cmd_ops_[op_name] = std::move(sig);
      }
    };

    for (const auto& cmd : BuiltinCommandSpecs())
      register_cmd_ops(cmd);
    for (const auto& cmd : module_->commands)
      register_cmd_ops(cmd);

    if (const auto init = graphs_->GetInit()) {
      Analyze(init, {}, true);
      init->SetSignature({}, CompileType::None());
    }

    for (const auto function : module_->functions) {
      if (function->HasBody() || function->IsExtern())
        EnsureAnalyzed(function);
    }

    for (const auto& [local, type] : globals_)
      graphs_->SetGlobalType(local, type);

    return !failed_;
  }
};
}  // namespace

auto TypeAnalysis::Run(Module* module, ModuleGraph* graphs, std::vector<std::string>* errors) -> bool {
  Analyzer analyzer(module, graphs, errors);
  return analyzer.Run();
}
}  // namespace kura
