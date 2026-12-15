#include "compiler/backend/ele.h"

#include "backend/pass.h"
#include "compiler/backend/flow_graph.h"

namespace kura {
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

SIMPLE_PASS_FN(EmptyLoopElimination) {
  bool changed = false;

  for (const auto block : GetOwner()->GetReversePostorder()) {
    const auto header = block->AsJoinEntry();
    if (!header)
      continue;

    // 1. Find back-edge(s): predecessors dominated by `header`
    std::vector<EntryInstr*> back_edges{};
    for (uint64_t i = 0; i < header->GetNumberOfPredecessors(); i++) {
      EntryInstr* pred = header->GetPredecessorAt(i);
      if (GetOwner()->Dominates(header, pred)) {
        back_edges.push_back(pred);
      }
    }
    if (back_edges.empty())
      continue;

    // 2. Header must end in a conditional Branch(cond, then=body, else=exit)
    const auto branch = GetOwner()->GetTerminator(header)->AsBranch();
    if (!branch || !branch->HasElse())
      continue;

    EntryInstr* then_block = branch->GetThen();
    EntryInstr* else_block = branch->GetElse();

    // Collect all blocks in the natural loop via reverse DFS from back_edges to header
    std::unordered_set<EntryInstr*> loop_blocks{header};
    std::vector<EntryInstr*> worklist = back_edges;
    while (!worklist.empty()) {
      EntryInstr* curr = worklist.back();
      worklist.pop_back();
      if (loop_blocks.insert(curr).second) {
        for (uint64_t i = 0; i < curr->GetNumberOfPredecessors(); i++) {
          worklist.push_back(curr->GetPredecessorAt(i));
        }
      }
    }

    // Determine which branch target stays inside the loop vs. exits it
    EntryInstr* exit_block = nullptr;
    if (loop_blocks.contains(then_block) && !loop_blocks.contains(else_block)) {
      exit_block = else_block;
    } else if (loop_blocks.contains(else_block) && !loop_blocks.contains(then_block)) {
      exit_block = then_block;
    } else {
      continue;  // Complex multi-exit loop; skip
    }

    // 3. Verify no values defined inside the loop are used outside the loop,
    //    and no instructions inside the loop have side effects.
    bool is_empty = true;
    for (EntryInstr* lb : loop_blocks) {
      // Check Phis on blocks other than header
      if (lb != header) {
        if (const auto join = lb->AsJoinEntry(); join && !join->GetPhis().empty()) {
          is_empty = false;
          break;
        }
      }

      for (Instruction* instr = lb->GetNext(); instr != nullptr; instr = instr->GetNext()) {
        if (instr->IsPhi() || instr->IsGoto() || instr->IsBranch())
          continue;

        // Allow pure ops and LayoutSlotInstance (cursor advance only)
        if (!HasNoSideEffects(instr) && !instr->IsLayoutSlotInstance()) {
          is_empty = false;
          break;
        }
      }
      if (!is_empty)
        break;
    }

    if (!is_empty)
      continue;

    // 4. Verify no definition inside `loop_blocks` escapes to a block outside `loop_blocks`
    for (const auto outside : GetOwner()->GetReversePostorder()) {
      if (loop_blocks.contains(outside))
        continue;
      for (Instruction* instr = outside->GetNext(); instr != nullptr; instr = instr->GetNext()) {
        for (uint64_t i = 0; i < instr->GetNumberOfInputs(); i++) {
          if (const auto in = instr->GetInputAt(i); in && in->GetDefinition()) {
            // Check if definition lives in loop_blocks
            for (EntryInstr* lb : loop_blocks) {
              for (Instruction* li = lb; li != nullptr; li = li->GetNext()) {
                if (li == in->GetDefinition()) {
                  is_empty = false;
                  break;
                }
              }
            }
          }
        }
      }
    }

    if (!is_empty)
      continue;

    // 5. Bypass the loop: replace header's Branch with Goto(exit_block)
    Instruction* prev = branch->GetPrevious();
    Instruction::Unlink(branch);
    Instruction::Link(prev, GotoInstr::New(exit_block));
    changed = true;
  }

  return changed;
}
}  // namespace kura
