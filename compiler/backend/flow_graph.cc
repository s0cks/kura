#include "compiler/backend/flow_graph.h"

#include <algorithm>
#include <unordered_set>
#include <vector>

#include "color.h"
#include "compiler/backend/arc.h"
#include "compiler/backend/constant_folding.h"
#include "compiler/backend/coro.h"
#include "compiler/backend/cow.h"
#include "compiler/backend/cse.h"
#include "compiler/backend/dbe.h"
#include "compiler/backend/dce.h"
#include "compiler/backend/dedupe_constants.h"
#include "compiler/backend/dedupe_lsb.h"
#include "compiler/backend/dpe.h"
#include "compiler/backend/ele.h"
#include "compiler/backend/flow_graph_optimizer.h"
#include "compiler/backend/flow_graph_simplifier.h"
#include "compiler/backend/flow_graph_verifier.h"
#include "compiler/backend/gir.h"
#include "compiler/backend/ir.h"
#include "compiler/backend/rce.h"
#include "function.h"
#include "heap/color_model.h"
#include "type_id.h"

namespace kura {

static inline auto Name(const Value* value) -> std::string {
  if (!value || !value->GetDefinition())
    return "<none>";

  return "%" + std::to_string(value->GetDefinition()->GetId());
}

static inline auto HasNoSideEffects(Instruction* instr) -> bool {
  if (!instr->IsDefinition())
    return false;

  // Never delete parameters, phis, or stateful layout/render operations
  if (instr->IsParameter() || instr->IsPhi())
    return false;

  return instr->IsConstant() || instr->IsBinaryOp() || instr->IsUnaryOp() || instr->IsLoadProperty() ||
         instr->IsLoadIndex() || instr->IsLoadLength() || instr->IsLoadVariantPayload() || instr->IsTestVariant() ||
         instr->IsNewVariant() || instr->IsNewList() || instr->IsNewRecord() || instr->IsLayoutRect() ||
         instr->IsRectIntersects() || instr->IsRectPastClip() || instr->IsNewColor() || instr->IsCastColor() ||
         instr->IsMathCall() || instr->IsLoadFunction() || instr->IsCast() || instr->IsNewTuple() ||
         instr->IsSliceTuple();
}

static inline auto StringifyConstantObject(Object* val) -> std::optional<std::string> {
  if (!val)
    return std::nullopt;
  if (val->GetType() == BuiltinTypes::kStringType)
    return static_cast<String*>(val)->GetValue();

  if (val->GetType() == BuiltinTypes::kIntType)
    return std::to_string(static_cast<Int*>(val)->GetValue());

  if (val->GetType() == BuiltinTypes::kBoolType)
    return static_cast<Bool*>(val)->GetValue() ? "true" : "false";

  if (val->GetType() == BuiltinTypes::kFloatType)
    return std::to_string(static_cast<Float*>(val)->GetValue());

  return std::nullopt;
}

auto FlowGraph::FoldConstantStrings() -> bool {
  return ConstantStringFolder::Execute(this);
}

auto FlowGraph::EliminateCommonSubexpressions() -> bool {
  return CommonSubexpressionElimination::Execute(this);
}

void FlowGraph::Replace(Instruction* old_instr, Instruction* new_instr) {
  Instruction* prev = old_instr->GetPrevious();
  Instruction* next = old_instr->GetNext();
  Instruction::Unlink(old_instr);
  if (prev)
    Instruction::Link(prev, new_instr);
  if (new_instr)
    Instruction::Link(new_instr, next);
}

auto FlowGraph::EliminateEmptyLoops() -> bool {
  return EmptyLoopElimination::Execute(this);
}

auto FlowGraph::EliminateRedundantClips() -> bool {
  return RedundantClipElimination::Execute(this);
}

auto FlowGraph::SimplifyCFG() -> bool {
  return FlowGraphSimplifier::Execute(this);
}

using DefSet = std::unordered_set<Definition*>;

void FlowGraph::BuildCoroLayout() {
  CoroLayoutBuilder builder(this);
  if (builder.Run())
    coro_ = builder.GetResult();
}

// Returns true if operand `idx` of `instr` transfers ownership into `instr`.
auto InputIsConsumed(Instruction* instr, uint64_t idx) -> bool {
  if (instr->IsReturn() || instr->IsSeqAppend() || instr->IsUpdateRecord() || instr->IsNewList() ||
      instr->IsNewRecord() || instr->IsNewVariant() || instr->IsNewClosure() || instr->IsStoreLocal() ||
      instr->IsRegisterEvent() || instr->IsNewTuple() || instr->IsPerform() || instr->IsSuspend() ||
      instr->IsResume()) {
    return true;
  }

  if (instr->IsStoreProperty())
    return idx == StorePropertyInstr::kValuePos;  // Consumes value (1), borrows instance (0)

  if (instr->IsStoreIndex())
    return idx == StoreIndexInstr::kValuePos;

  return false;
}

void FlowGraph::InsertARC(ModuleGraph* mgraph) {
  return arc::Inserter::Run(this, mgraph);
}

auto FlowGraph::OptimizeCOWUpdates() -> bool {
  return CopyOnWriteOptimizer::Execute(this);
}

auto FlowGraph::DedupeLayoutSlotBegins() -> bool {
  return DedupeLayoutSlotBegin::Execute(this);
}

auto FlowGraph::EliminateDeadCode() -> bool {
  return DeadCodeElimination::Execute(this);
}

auto FlowGraph::FoldEmptyBranches() -> bool {
  return DeadBranchFolder::Execute(this);
}

auto FlowGraph::IsExtern() const -> bool {
  return function_ && function_->IsExtern();
}

auto FlowGraph::GetTerminator(EntryInstr* block) -> Instruction* {
  Instruction* last = block;
  while (last->HasNext())
    last = last->GetNext();
  return last;
}

auto FlowGraph::EliminateDeadPaints() -> bool {
  return DeadPaintElimination::Execute(this);
}

auto FlowGraph::DedupeConstants() -> bool {
  return DedupeConstants::Execute(this);
}

void FlowGraph::Finalize() {
  preorder_.clear();
  postorder_.clear();
  reverse_postorder_.clear();

  std::unordered_set<EntryInstr*> visited{};
  struct Frame {
    EntryInstr* block;
    std::vector<EntryInstr*> successors;
    uint64_t next;
  };

  const auto successors_of = [](EntryInstr* block) {
    std::vector<EntryInstr*> result{};
    if (const auto graph = block->AsGraphEntry()) {
      if (graph->HasTarget())
        result.push_back(graph->GetTarget());
      return result;
    }
    const auto last = GetTerminator(block);
    if (const auto branch = last->AsBranch()) {
      result.push_back(branch->GetThen());
      result.push_back(branch->HasElse() ? static_cast<EntryInstr*>(branch->GetElse())
                                         : static_cast<EntryInstr*>(branch->GetJoin()));
    } else if (const auto go = last->AsGoto()) {
      result.push_back(go->GetTarget());
    } else if (const auto suspend = last->AsSuspend()) {
      result.push_back(suspend->GetTarget());
    }
    return result;
  };

  // iterative DFS so deeply nested programs can't overflow the stack
  std::vector<Frame> stack{};
  visited.insert(entry_);
  preorder_.push_back(entry_);
  stack.push_back({entry_, successors_of(entry_), 0});
  while (!stack.empty()) {
    auto& frame = stack.back();
    if (frame.next < frame.successors.size()) {
      const auto succ = frame.successors[frame.next++];
      if (!succ)
        continue;
      frame.block->AddSuccessor(succ);
      succ->AddPredecessor(frame.block);
      if (visited.insert(succ).second) {
        preorder_.push_back(succ);
        stack.push_back({succ, successors_of(succ), 0});
      }
    } else {
      postorder_.push_back(frame.block);
      stack.pop_back();
    }
  }
  reverse_postorder_.assign(postorder_.rbegin(), postorder_.rend());
  ComputeDominators();

  if (!FlowGraphOptimizer::Optimize(this)) {
    std::cerr << "failed to optimize FlowGraph" << std::endl;
    return;
  }
}

void FlowGraph::RebuildCFG() {
  for (const auto block : preorder_) {
    block->ClearSuccessors();
    block->ClearPredecessors();
  }

  preorder_.clear();
  postorder_.clear();
  reverse_postorder_.clear();

  std::unordered_set<EntryInstr*> visited{};
  struct Frame {
    EntryInstr* block;
    std::vector<EntryInstr*> successors;
    uint64_t next;
  };

  const auto successors_of = [](EntryInstr* block) {
    std::vector<EntryInstr*> result{};
    if (const auto graph = block->AsGraphEntry()) {
      if (graph->HasTarget())
        result.push_back(graph->GetTarget());
      return result;
    }
    const auto last = GetTerminator(block);
    if (const auto branch = last->AsBranch()) {
      result.push_back(branch->GetThen());
      result.push_back(branch->HasElse() ? static_cast<EntryInstr*>(branch->GetElse())
                                         : static_cast<EntryInstr*>(branch->GetJoin()));
    } else if (const auto go = last->AsGoto()) {
      result.push_back(go->GetTarget());
    } else if (const auto suspend = last->AsSuspend()) {
      result.push_back(suspend->GetTarget());
    }
    return result;
  };

  // iterative DFS so deeply nested programs can't overflow the stack
  std::vector<Frame> stack{};
  visited.insert(entry_);
  preorder_.push_back(entry_);
  stack.push_back({entry_, successors_of(entry_), 0});
  while (!stack.empty()) {
    auto& frame = stack.back();
    if (frame.next < frame.successors.size()) {
      const auto succ = frame.successors[frame.next++];
      if (!succ)
        continue;
      frame.block->AddSuccessor(succ);
      succ->AddPredecessor(frame.block);
      if (visited.insert(succ).second) {
        preorder_.push_back(succ);
        stack.push_back({succ, successors_of(succ), 0});
      }
    } else {
      postorder_.push_back(frame.block);
      stack.pop_back();
    }
  }

  reverse_postorder_.assign(postorder_.rbegin(), postorder_.rend());
  ComputeDominators();

  for (const auto block : preorder_) {
    if (const auto join = block->AsJoinEntry()) {
      for (const auto phi : join->GetPhis()) {
        auto& incoming = phi->GetIncoming();
        std::erase_if(incoming, [&](const auto& in) {
          return !visited.contains(in.predecessor);
        });
      }
    }
  }
}

void FlowGraph::ComputeDominators() {
  idom_.clear();
  std::unordered_map<EntryInstr*, uint64_t> order{};  // postorder number
  for (uint64_t idx = 0; idx < postorder_.size(); idx++)
    order[postorder_[idx]] = idx;

  idom_[entry_] = entry_;
  const auto intersect = [&](EntryInstr* a, EntryInstr* b) {
    while (a != b) {
      while (order[a] < order[b])
        a = idom_[a];
      while (order[b] < order[a])
        b = idom_[b];
    }
    return a;
  };

  bool changed = true;
  while (changed) {
    changed = false;
    for (const auto block : reverse_postorder_) {
      if (block == entry_)
        continue;
      EntryInstr* new_idom = nullptr;
      for (uint64_t idx = 0; idx < block->GetNumberOfPredecessors(); idx++) {
        const auto pred = block->GetPredecessorAt(idx);
        if (!idom_.contains(pred))
          continue;
        new_idom = new_idom ? intersect(pred, new_idom) : pred;
      }
      if (new_idom && idom_[block] != new_idom) {
        idom_[block] = new_idom;
        changed = true;
      }
    }
  }
}

auto FlowGraph::GetImmediateDominator(EntryInstr* block) const -> EntryInstr* {
  if (block == entry_)
    return nullptr;
  const auto it = idom_.find(block);
  return it == idom_.end() ? nullptr : it->second;
}

auto FlowGraph::Dominates(EntryInstr* a, EntryInstr* b) const -> bool {
  for (auto block = b; block != nullptr; block = GetImmediateDominator(block)) {
    if (block == a)
      return true;
  }
  return false;
}

auto FlowGraph::Verify(std::string* error) const -> bool {
  return FlowGraphVerifier::Execute(this, error);
}

void FlowGraph::ReplaceAllUsesWith(Definition* from, Definition* to) {
  for (const auto block : GetReversePostorder()) {
    for (Instruction* instr = block; instr != nullptr; instr = instr->GetNext()) {
      for (uint64_t i = 0; i < instr->GetNumberOfInputs(); i++) {
        if (const auto input = instr->GetInputAt(i); input && input->GetDefinition() == from) {
          instr->SetInputAt(i, Value::New(to));  // TODO(@s0cks): probably need to free the old input
        }
      }

      if (auto phi = instr->AsPhi()) {
        for (auto& in : phi->GetIncoming()) {
          if (in.value && in.value->GetDefinition() == from) {
            in.value = Value::New(to);
          }
        }
      }
    }
  }
}
}  // namespace kura
