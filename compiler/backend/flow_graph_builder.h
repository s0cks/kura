#ifndef KURA_FLOW_GRAPH_BUILDER_H
#define KURA_FLOW_GRAPH_BUILDER_H

#include <ostream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "compiler/backend/flow_graph.h"
#include "compiler/backend/gir.h"
#include "compiler/backend/ir.h"
#include "compiler/dom/node.h"
#include "compiler/frontend/expr/expr.h"
#include "runtime/common.h"

namespace kura {
class Module;
class Function;
class LocalVariable;

template <class I>
concept HasBlockId = requires(I instr, const uint64_t id) {
  { instr.SetBlockId(id) } -> std::same_as<void>;
  { instr.GetBlockId() } -> std::same_as<BlockId>;
};

enum PaintPass : uint8_t {
  kAll,
  kBoxesOnly,
  kTextOnly,
};

// What `kurac --trace` asks for: a Tracy zone around every function (and the frame in `view`), emitted into the
// program itself. `file` is the source file the zones are attributed to.
struct TraceOptions {
  bool enabled = false;
  std::string file{};
};

class FreeLocals : public expr::ExprVisitor {
 public:
  std::unordered_set<LocalVariable*> uses{};
  std::unordered_set<LocalVariable*> defs{};
  std::vector<LocalVariable*> order{};

  inline void Use(LocalVariable* local) {
    if (uses.insert(local).second)
      order.push_back(local);
  }

  inline auto Walk(expr::Expr* expr) -> VisitResult {
    return expr ? expr->Accept(this) : VisitResult(VisitResult::kContinue);
  }

  auto VisitNewColor(expr::NewColorExpr* expr) -> VisitResult override {
    return Walk(expr->GetC0()) && Walk(expr->GetC1()) && Walk(expr->GetC2()) && Walk(expr->GetAlpha());
  }

  auto VisitPropagateError(expr::PropagateErrorExpr* expr) -> VisitResult override {
    return Walk(expr->GetValue());
  }

  auto VisitCoalesceError(expr::CoalesceErrorExpr* expr) -> VisitResult override {
    return Walk(expr->GetLeft()) && Walk(expr->GetRight());
  }

  auto VisitCastColor(expr::CastColorExpr* expr) -> VisitResult override {
    return Walk(expr->GetValue());
  }

  auto VisitMathCall(expr::MathCallExpr* expr) -> VisitResult override {
    for (const auto child : expr->GetArgs()) {
      if (!Walk(child))
        return false;
    }

    return true;
  }

  auto VisitPerform(expr::PerformExpr* expr) -> VisitResult override {
    for (const auto arg : expr->GetArgs()) {
      if (!Walk(arg))
        return false;
    }
    return true;
  }

  auto VisitSelectArm(expr::SelectArmExpr* expr) -> VisitResult override {
    return Walk(expr->GetChannel()) && Walk(expr->GetValue()) && Walk(expr->GetBody());
  }

  auto VisitSelect(expr::SelectExpr* expr) -> VisitResult override {
    for (const auto arm : expr->GetArms()) {
      if (!Walk(arm))
        return false;
    }

    return true;
  }

  auto VisitResume(expr::ResumeExpr* expr) -> VisitResult override {
    return Walk(expr->GetValue());
  }

  auto VisitChannelJoin(expr::ChannelJoinExpr* expr) -> VisitResult override {
    for (const auto ch : expr->GetChildren()) {
      if (!Walk(ch))
        return false;
    }

    return true;
  }

  auto VisitChannelMerge(expr::ChannelMergeExpr* expr) -> VisitResult override {
    for (const auto ch : expr->GetChildren()) {
      if (!Walk(ch))
        return false;
    }

    return true;
  }

  auto VisitStreamPipe(expr::StreamPipeExpr* expr) -> VisitResult override {
    return Walk(expr->GetSource()) && Walk(expr->GetTarget());
  }

  auto VisitStreamFork(expr::StreamForkExpr* expr) -> VisitResult override {
    return Walk(expr->GetSource()) && Walk(expr->GetOkTarget()) && Walk(expr->GetErrTarget());
  }

  auto VisitSend(expr::SendExpr* expr) -> VisitResult override {
    return Walk(expr->GetChannel()) && Walk(expr->GetValue());
  }

  auto VisitRecv(expr::RecvExpr* expr) -> VisitResult override {
    return Walk(expr->GetChannel());
  }

  auto VisitChanNew(expr::ChanNewExpr* expr) -> VisitResult override {
    return Walk(expr->GetCapacity());
  }

  auto VisitClone(expr::CloneExpr* expr) -> VisitResult override {
    return Walk(expr->GetValue());
  }

  auto VisitClose(expr::CloseExpr* expr) -> VisitResult override {
    return Walk(expr->GetTarget());
  }

  auto VisitWith(expr::WithExpr* expr) -> VisitResult override {
    if (!Walk(expr->GetHandler()) || !Walk(expr->GetBody()))
      return false;

    for (const auto& arm : expr->GetArms()) {
      FreeLocals inner{};
      for (auto* param : arm.params)
        inner.defs.insert(param);
      if (!inner.Walk(arm.body))
        return false;
      for (auto* local : inner.order) {
        if (!inner.defs.contains(local))
          Use(local);
      }
    }

    for (const auto& h : expr->GetHandlers()) {
      for (const auto& arm : h.arms) {
        FreeLocals inner{};
        for (auto* param : arm.params)
          inner.defs.insert(param);
        if (!inner.Walk(arm.body))
          return false;
        for (auto* local : inner.order) {
          if (!inner.defs.contains(local))
            Use(local);
        }
      }
    }

    return true;
  }

  auto VisitCancel(expr::CancelExpr*) -> VisitResult override {
    return true;
  }

  auto VisitLiteral(expr::LiteralExpr*) -> VisitResult override {
    return true;
  }

  auto VisitCast(expr::CastExpr* expr) -> VisitResult override {
    return Walk(expr->GetValue());
  }

  auto VisitSliceTuple(expr::SliceTupleExpr* expr) -> VisitResult override {
    return Walk(expr->GetValue());
  }

  auto VisitUnary(expr::UnaryExpr* expr) -> VisitResult override {
    return Walk(expr->GetValue());
  }

  auto VisitDefer(expr::DeferExpr* expr) -> VisitResult override {
    return Walk(expr->GetBody());
  }

  auto VisitAssert(expr::AssertExpr* expr) -> VisitResult override {
    return Walk(expr->GetCond()) && (expr->GetMessage() != nullptr ? ((bool)Walk(expr->GetMessage())) : true);
  }

  auto VisitBinary(expr::BinaryExpr* expr) -> VisitResult override {
    return Walk(expr->GetLeft()) && Walk(expr->GetRight());
  }

  auto VisitSeq(expr::SeqExpr* expr) -> VisitResult override {
    for (const auto child : expr->GetChildren()) {
      if (!Walk(child))
        return false;
    }

    return true;
  }

  auto VisitBenchmarkLoop(expr::BenchmarkLoopExpr* expr) -> VisitResult override {
    return Walk(expr->GetBody()) && Walk(expr->GetState());
  }

  auto VisitBenchmarkTimer(expr::BenchmarkTimerExpr* expr) -> VisitResult override {
    return Walk(expr->GetState());
  }

  auto VisitBenchmarkKeep(expr::BenchmarkKeepExpr* expr) -> VisitResult override {
    return Walk(expr->GetValue());
  }

  auto VisitTuple(expr::TupleExpr* expr) -> VisitResult override {
    return expr->VisitChildren(this);
  }

  auto VisitIf(expr::IfExpr* expr) -> VisitResult override {
    return Walk(expr->GetCondition()) && Walk(expr->GetThen()) && Walk(expr->GetElse());
  }

  auto VisitCase(expr::CaseExpr* expr) -> VisitResult override {
    return Walk(expr->GetPattern()) && Walk(expr->GetGuard()) && Walk(expr->GetBody());
  }

  auto VisitMatch(expr::MatchExpr* expr) -> VisitResult override {
    if (!Walk(expr->GetSubject()))
      return false;

    for (const auto c : expr->GetCases()) {
      if (!Walk(c))
        return false;
    }

    return Walk(expr->GetWildcard());
  }

  auto VisitNode(expr::NodeExpr* expr) -> VisitResult override {
    for (const auto prop : expr->GetProperties()) {
      if (!Walk(prop))
        return false;
    }

    for (const auto child : expr->GetChildren()) {
      if (expr->IsText())
        std::cout << "child: " << child->GetName() << std::endl;

      if (!Walk(child))
        return false;
    }

    return true;
  }

  auto VisitPipeline(expr::PipelineExpr* expr) -> VisitResult override {
    for (const auto child : expr->GetChildren()) {
      if (!Walk(child))
        return false;
    }

    return true;
  }

  auto VisitList(expr::ListExpr* expr) -> VisitResult override {
    for (const auto child : expr->GetChildren()) {
      if (!Walk(child))
        return false;
    }

    return true;
  }

  auto VisitListComprehension(expr::ListComprehensionExpr* expr) -> VisitResult override {
    if (expr->GetLocal() != nullptr)
      defs.insert(expr->GetLocal());
    if (expr->GetIndex() != nullptr)
      defs.insert(expr->GetIndex());
    return Walk(expr->GetIterable()) && Walk(expr->GetClause()) && Walk(expr->GetBody());
  }

  auto VisitRecord(expr::RecordExpr* expr) -> VisitResult override {
    for (const auto entry : expr->GetEntries()) {
      if (!Walk(entry))
        return false;
    }

    return true;
  }

  auto VisitSpread(expr::SpreadExpr* expr) -> VisitResult override {
    return Walk(expr->GetValue());
  }

  auto VisitLoadLocal(expr::LoadLocalExpr* expr) -> VisitResult override {
    Use(expr->GetLocal());
    return true;
  }

  auto VisitStoreLocal(expr::StoreLocalExpr* expr) -> VisitResult override {
    defs.insert(expr->GetLocal());
    return Walk(expr->GetValue());
  }

  auto VisitGetProperty(expr::GetPropertyExpr* expr) -> VisitResult override {
    return Walk(expr->GetInstance());
  }

  auto VisitIndex(expr::IndexExpr* expr) -> VisitResult override {
    return Walk(expr->GetObject()) && Walk(expr->GetIndex());
  }

  auto VisitStoreProperty(expr::StorePropertyExpr* expr) -> VisitResult override {
    return Walk(expr->GetValue());
  }

  auto VisitWildcardPattern(expr::WildcardPatternExpr*) -> VisitResult override {
    return true;
  }

  auto VisitTuplePattern(expr::TuplePatternExpr* expr) -> VisitResult override {
    if (expr->GetRestLocal() != nullptr)
      defs.insert(expr->GetRestLocal());
    return expr->VisitChildren(this);
  }

  auto VisitLiteralPattern(expr::LiteralPatternExpr*) -> VisitResult override {
    return true;
  }

  auto VisitBindingPattern(expr::BindingPatternExpr* expr) -> VisitResult override {
    defs.insert(expr->GetLocal());
    return true;
  }

  auto VisitVariantPattern(expr::VariantPatternExpr* expr) -> VisitResult override {
    return Walk(expr->GetPayload());
  }

  auto VisitRangePattern(expr::RangePatternExpr*) -> VisitResult override {
    return true;
  }

  auto VisitRecordPattern(expr::RecordPatternExpr* expr) -> VisitResult override {
    for (const auto& field : expr->GetFields()) {
      if (!Walk(field.pattern))
        return false;
    }
    return true;
  }

  auto VisitLambda(expr::LambdaExpr* expr) -> VisitResult override {
    FreeLocals inner{};
    for (const auto param : expr->GetParams())
      inner.defs.insert(param);

    if (!inner.Walk(expr->GetBody()))
      return false;

    for (const auto local : inner.order) {
      if (!inner.defs.contains(local))
        Use(local);
    }

    return true;
  }

  auto VisitFold(expr::FoldExpr* expr) -> VisitResult override {
    if (expr->GetBinding() != nullptr)
      defs.insert(expr->GetBinding());
    if (expr->GetIndex() != nullptr)
      defs.insert(expr->GetIndex());
    defs.insert(expr->GetAccumulator());
    return Walk(expr->GetIterable()) && Walk(expr->GetInitial()) && Walk(expr->GetClause()) && Walk(expr->GetBody());
  }

  auto VisitVariant(expr::VariantExpr* expr) -> VisitResult override {
    return Walk(expr->GetPayload());
  }

  auto VisitCall(expr::CallExpr* expr) -> VisitResult override {
    if (!Walk(expr->GetTarget()))
      return false;

    for (const auto arg : expr->GetArgs()) {
      if (!Walk(arg))
        return false;
    }

    return true;
  }
};

class FlowGraphBuilder {
  friend class EffectVisitor;
  friend class ValueVisitor;
  friend class NodeVisitor;
  friend class DomLowering;

 public:
  struct Context {
    ModuleGraph* graph = nullptr;
    std::unordered_map<std::string, Function*> functions{};
    uint64_t lambda_count = 0;
    std::vector<std::string> errors{};
    // where to dump the virtual DOM of each view; null: don't
    std::ostream* dump_dom = nullptr;
    // whether to emit Tracy zones into the program, and what to call the file they are in
    TraceOptions trace{};
    // the top-level `let`s, and which of them are constants, as far as it has been worked out (null: not one)
    std::vector<expr::StoreLocalExpr*> bindings{};
    std::unordered_map<LocalVariable*, Object*> constants{};
    std::unordered_set<LocalVariable*> folding{};
  };

 private:
  Context* ctx_;
  std::string name_;
  Function* function_;
  BlockId current_block_id_ = 0;
  GraphEntryInstr* entry_ = nullptr;
  TargetEntryInstr* target_ = nullptr;
  FlowGraph* graph_ = nullptr;

  EntryInstr* block_ = nullptr;
  Instruction* tail_ = nullptr;

  uint32_t next_suspend_step_ = 1;  // 0 is initial entry; 1..N are resume points
  bool in_tail_resumptive_arm_ = false;

  EntryInstr* tco_preheader_ = nullptr;
  JoinEntryInstr* tco_header_ = nullptr;
  std::vector<LocalVariable*> param_locals_{};
  std::vector<PhiInstr*> param_phis_{};
  bool in_tail_position_ = false;
  std::vector<expr::DeferExpr*> active_defers_{};

  struct TailScope {
    bool& flag;
    bool saved;

    TailScope(bool& f, const bool v) :
      flag(f),
      saved(v) {
      flag = saved;
    }
    TailScope(TailScope&&) = delete;
    TailScope(const TailScope&) = delete;
    ~TailScope() {
      flag = saved;
    }

    auto operator=(TailScope&&) -> TailScope& = delete;
    auto operator=(const TailScope&) -> TailScope& = delete;
  };

  std::unordered_map<LocalVariable*, Definition*> env_{};

  // Set while a dynamic hole of a DOM tree is being lowered: the slot of the plan that the nodes it makes go under,
  // and whether it is the pass that makes them or the one that draws them. See DomLowering.
  struct HoleScope {
    std::shared_ptr<LayoutPlan> plan{};
    layout::NodeId slot = layout::kNoNode;
    bool draw = false;
    PaintPass pass = PaintPass::kAll;
    Value* clip;
    EntryInstr* exit = nullptr;
    bool monotonic_forward = false;
  };
  const HoleScope* hole_ = nullptr;

  FlowGraphBuilder(Context* ctx, const std::string& name, Function* function);

  void Define(LocalVariable* local, Definition* defn) {
    env_[local] = defn;
  }

  auto Lookup(LocalVariable* local) const -> Definition*;
  auto FindFunction(LocalVariable* local) const -> Function*;

  // The constant `local` holds in this graph, or null if it isn't one.
  auto FoldableLocal(LocalVariable* local) const -> Object*;

  // Records that `value` has to have a type `def` accepts; the type analysis
  // checks it.
  void AddPropertyConstraint(Value* value, const dom::PropertyDef* def, const std::string& where);

  // Writes the virtual DOM under `root` to `Context::dump_dom`, if it is set.
  void DumpDom(dom::Node* root) const;

  // Whether the function being built gets a zone: when tracing is on, the functions the user wrote do, and the
  // lambdas, the tests (the runner times them) and the compiler's own functions do not.
  auto ShouldTrace() const -> bool;
  void BeginZone(const std::string& name);
  void EndZone(const std::string& name);

  auto BuildBody(expr::Expr* body) -> bool;
  auto BuildViewBody(expr::Expr* body) -> bool;
  auto BuildInit(const std::vector<expr::StoreLocalExpr*>& bindings) -> bool;
  auto Finish() -> FlowGraph*;

  void AddParameters(const std::vector<LocalVariable*>& params, const std::vector<LocalVariable*>& captures);

 public:
  ~FlowGraphBuilder() = default;

  auto GetGraph() const -> FlowGraph* {
    return graph_;
  }

  auto GetBlock() const -> EntryInstr* {
    return block_;
  }

  void Emit(Instruction* instr);
  void Terminate(Instruction* instr);
  void Enter(EntryInstr* block);
  auto Bind(Definition* defn) -> Value*;
  auto Fail(const std::string& message) -> VisitResult;

  auto NextSuspendStep() -> uint32_t {
    return next_suspend_step_++;
  }

  template <HasBlockId I = TargetEntryInstr>
  inline auto CreateNewBlock() -> I* {
    const auto entry = I::New();
    entry->SetBlockId(current_block_id_++);
    return entry;
  }

  inline auto NewTarget(const std::string& label) -> TargetEntryInstr* {
    const auto target = CreateNewBlock<TargetEntryInstr>();
    target->SetLabel(String::New(label + "." + std::to_string(target->GetBlockId())));
    return target;
  }

  inline auto NewJoin(const std::string& label) -> JoinEntryInstr* {
    const auto join = CreateNewBlock<JoinEntryInstr>();
    join->SetLabel(String::New(label + "." + std::to_string(join->GetBlockId())));
    return join;
  }

  inline auto IsClosed() const -> bool {
    return tail_ == nullptr;
  }

  static auto IsGlobal(LocalVariable* local) -> bool;
  static auto BuildLambda(Context* ctx, expr::LambdaExpr* lambda, const std::vector<LocalVariable*>& captures)
      -> FlowGraph*;
  static auto BuildArm(Context* ctx, const expr::WithExpr::Arm& arm, const std::vector<LocalVariable*>& captures)
      -> FlowGraph*;

 public:
  static auto BuildModuleGraph(Module* module, std::vector<std::string>* errors = nullptr,
                               std::ostream* dump_dom = nullptr, const TraceOptions& trace = {}) -> ModuleGraph*;

  static auto BuildFlowGraph(expr::SeqExpr* expr) -> FlowGraph*;
};

auto CollectCaptures(expr::LambdaExpr* lambda) -> std::vector<LocalVariable*>;
}  // namespace kura

#endif  // KURA_FLOW_GRAPH_BUILDER_H
