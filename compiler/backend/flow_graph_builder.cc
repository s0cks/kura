#include "backend/flow_graph_builder.h"

#include <iostream>
#include <sstream>
#include <unordered_set>

#include "backend/effect_visitor.h"
#include "backend/flow_graph.h"
#include "backend/ir.h"
#include "backend/value_visitor.h"
#include "common.h"
#include "dom/builder.h"
#include "dom/printer.h"
#include "frontend/expr.h"
#include "function.h"
#include "gir.h"
#include "local_scope.h"
#include "module.h"
#include "node_visitor.h"

namespace kura {
FlowGraphBuilder::FlowGraphBuilder(Context* ctx, const std::string& name, Function* function) :
  ctx_(ctx),
  name_(name),
  function_(function) {
  target_ = NewTarget("entry");
  entry_ = GraphEntryInstr::New(target_);
  entry_->SetBlockId(current_block_id_++);
  graph_ = FlowGraph::New(name, function, entry_);
  Enter(target_);
}

void FlowGraphBuilder::Emit(Instruction* instr) {
  if (!tail_)
    return;

  Instruction::Link(tail_, instr);
  tail_ = instr;
}

auto FlowGraphBuilder::Bind(Definition* defn) -> Value* {
  Emit(defn);
  return Value::New(defn);
}

void FlowGraphBuilder::Terminate(Instruction* instr) {
  Emit(instr);
  tail_ = nullptr;
}

void FlowGraphBuilder::Enter(EntryInstr* block) {
  block_ = block;
  tail_ = block;
}

auto FlowGraphBuilder::Lookup(LocalVariable* local) const -> Definition* {
  const auto it = env_.find(local);
  return it == env_.end() ? nullptr : it->second;
}

auto FlowGraphBuilder::IsGlobal(LocalVariable* local) -> bool {
  return local->HasOwner() && local->GetOwner()->IsRoot();
}

auto FlowGraphBuilder::FindFunction(LocalVariable* local) const -> Function* {
  if (!IsGlobal(local))
    return nullptr;

  const auto it = ctx_->functions.find(std::string(local->GetName()->GetData()));
  return it == ctx_->functions.end() ? nullptr : it->second;
}

auto FlowGraphBuilder::Fail(const std::string& message) -> VisitResult {
  ctx_->errors.push_back(name_ + ": " + message);
  return VisitResult::kStop;
}

void FlowGraphBuilder::AddParameters(const std::vector<LocalVariable*>& params,
                                     const std::vector<LocalVariable*>& captures) {
  uint64_t index = 0;
  for (const auto local : params) {
    const auto param = ParameterInstr::New(local, index++);
    graph_->AddParameter(param);
    Define(local, param);
    Emit(param);
  }

  for (const auto local : captures) {
    const auto param = ParameterInstr::New(local, index++, true);
    graph_->AddParameter(param);
    Define(local, param);
    Emit(param);
  }

  graph_->SetCaptures(captures);
}

auto FlowGraphBuilder::FoldableLocal(LocalVariable* local) const -> Object* {
  if (const auto defn = Lookup(local)) {
    const auto constant = defn->AsConstant();
    return constant ? constant->GetValue() : nullptr;
  }

  // A top-level `let` isn't in a function's own definitions: it is a constant if it is made of constants, such
  // as `let size = a + 4px`, which is what lets a `set` rule use it and text be measured before the view runs.
  if (const auto found = ctx_->constants.find(local); found != ctx_->constants.end())
    return found->second;

  const auto binding =
      std::find_if(ctx_->bindings.begin(), ctx_->bindings.end(), [local](const expr::StoreLocalExpr* store) {
        return store->GetLocal() == local;
      });
  if (binding == ctx_->bindings.end() || (*binding)->GetAnnotation() || !ctx_->folding.insert(local).second)
    return nullptr;

  dom::Tree tree{};
  dom::Builder builder(&tree, [this](LocalVariable* other) {
    return FoldableLocal(other);
  });
  const auto value = builder.FoldConstant((*binding)->GetValue());
  ctx_->folding.erase(local);
  ctx_->constants[local] = value;
  return value;
}

void FlowGraphBuilder::AddPropertyConstraint(Value* value, const dom::PropertyDef* def, const std::string& where) {
  PropertyConstraint constraint{};
  constraint.value = value;
  constraint.def = def;
  constraint.where = where;
  graph_->AddPropertyConstraint(std::move(constraint));
}

void FlowGraphBuilder::DumpDom(dom::Node* root) const {
  if (!ctx_->dump_dom)
    return;
  *ctx_->dump_dom << "dom of " << name_ << ":" << std::endl;
  dom::Printer::Print(*ctx_->dump_dom, root, Indent{1});
}

auto FlowGraphBuilder::ShouldTrace() const -> bool {
  if (!ctx_->trace.enabled || function_ == nullptr)
    return false;
  // `%test.0` and the like are the compiler's; the test runner opens a zone for each test
  return !name_.empty() && name_.front() != '%';
}

void FlowGraphBuilder::BeginZone(const std::string& name) {
  ZoneInfo zone{};
  zone.name = name;
  zone.function = name_;
  zone.file = ctx_->trace.file;
  Emit(TracyBeginZoneInstr::New(std::move(zone)));
}

void FlowGraphBuilder::EndZone(const std::string& name) {
  Emit(TracyEndZoneInstr::New(name));
}

auto FlowGraphBuilder::BuildViewBody(expr::Expr* body) -> bool {
  {
    const auto defn = BeginFrameInstr::New();
#ifdef KURA_DEBUG
    Emit(CheckRendererStatusInstr::New(Bind(defn)));
#else
    Emit(defn);
#endif  // KURA_DEBUG
    if (ShouldTrace())
      BeginZone("view");
  }

  NodeVisitor for_body(this);
  if (!body->Accept(&for_body))
    return false;

  {
    const auto defn = EndFrameInstr::New();
#ifdef KURA_DEBUG
    Emit(CheckRendererStatusInstr::New(Bind(defn)));
#else
    Emit(defn);
#endif  // KURA_DEBUG
    if (ShouldTrace())
      EndZone("view");
  }

  Terminate(ReturnInstr::New());
  return true;
}

auto FlowGraphBuilder::BuildBody(expr::Expr* body) -> bool {
  if (name_ == "view")
    return BuildViewBody(body);

  const auto traced = ShouldTrace();
  if (traced)
    BeginZone(name_);

  ValueVisitor for_body(this);
  if (!body->Accept(&for_body))
    return false;

  Value* value = for_body.GetValue();
  if (!value)
    value = Bind(ConstantInstr::New(None::Get()));

  // the body has one way out, the return below, so this is the only place a zone has to end
  if (traced)
    EndZone(name_);

  Terminate(ReturnInstr::New(value));
  return true;
}

auto FlowGraphBuilder::BuildInit(const std::vector<expr::StoreLocalExpr*>& bindings) -> bool {
  for (const auto binding : bindings) {
    EffectVisitor for_binding(this);
    if (!binding->Accept(&for_binding))
      return false;
  }

  Terminate(ReturnInstr::New(Bind(ConstantInstr::New(None::Get()))));
  return true;
}

auto FlowGraphBuilder::Finish() -> FlowGraph* {
  graph_->Finalize();
  std::string error;
  if (!graph_->Verify(&error))
    ctx_->errors.push_back("internal error: " + error);
  return graph_;
}

auto FlowGraphBuilder::BuildLambda(Context* ctx, expr::LambdaExpr* lambda, const std::vector<LocalVariable*>& captures)
    -> FlowGraph* {
  const auto name = "lambda." + std::to_string(ctx->lambda_count++);
  FlowGraphBuilder builder(ctx, name, nullptr);
  builder.graph_->is_lambda_ = true;
  builder.AddParameters(lambda->GetParams(), captures);
  if (!builder.BuildBody(lambda->GetBody()))
    return nullptr;

  const auto graph = builder.Finish();
  ctx->graph->Add(graph);
  return ctx->errors.empty() ? graph : nullptr;
}

auto FlowGraphBuilder::BuildModuleGraph(Module* module, std::vector<std::string>* errors, std::ostream* dump_dom,
                                        const TraceOptions& trace) -> ModuleGraph* {
  Context ctx{};
  ctx.graph = new ModuleGraph();
  ctx.dump_dom = dump_dom;
  ctx.trace = trace;
  ctx.bindings = module->bindings;
  for (const auto func : module->functions)
    ctx.functions[std::string(func->GetName()->GetData())] = func;

  const auto report = [&]() -> ModuleGraph* {
    if (errors)
      errors->insert(errors->end(), ctx.errors.begin(), ctx.errors.end());

    return nullptr;
  };

  {
    FlowGraphBuilder builder(&ctx, "init", nullptr);
    if (!builder.BuildInit(module->bindings))
      return report();

    ctx.graph->SetInit(builder.Finish());
  }

  for (const auto func : module->functions) {
    if (func->IsExtern()) {
      ctx.graph->Add(FlowGraph::New(std::string(func->GetName()->GetData()), func, nullptr));
      continue;
    }

    if (!func->HasBody())
      continue;

    FlowGraphBuilder builder(&ctx, std::string(func->GetName()->GetData()), func);
    std::vector<LocalVariable*> params{};
    for (const auto& param : func->GetParameters())
      params.push_back(param.local);

    builder.AddParameters(params, {});
    if (!builder.BuildBody(func->GetBody()))
      return report();

    ctx.graph->Add(builder.Finish());
  }

  if (!ctx.errors.empty())
    return report();

  return ctx.graph;
}

auto FlowGraphBuilder::BuildFlowGraph(expr::SeqExpr* expr) -> FlowGraph* {
  if (!expr)
    return nullptr;

  Context ctx{};
  ctx.graph = new ModuleGraph();
  FlowGraphBuilder builder(&ctx, "anonymous", nullptr);
  if (!builder.BuildBody(expr)) {
    for (const auto& error : ctx.errors)
      std::cerr << error << std::endl;

    return nullptr;
  }

  const auto graph = builder.Finish();
  for (const auto& error : ctx.errors)
    std::cerr << error << std::endl;

  return ctx.errors.empty() ? graph : nullptr;
}

auto CollectCaptures(expr::LambdaExpr* lambda) -> std::vector<LocalVariable*> {
  FreeLocals free{};
  for (const auto param : lambda->GetParams())
    free.defs.insert(param);

  free.Walk(lambda->GetBody());
  std::vector<LocalVariable*> captures{};
  for (const auto local : free.order) {
    if (free.defs.contains(local) || FlowGraphBuilder::IsGlobal(local))
      continue;

    captures.push_back(local);
  }

  return captures;
}
}  // namespace kura
