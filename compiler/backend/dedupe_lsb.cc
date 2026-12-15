#include "compiler/backend/dedupe_lsb.h"

#include "compiler/backend/flow_graph.h"
#include "compiler/backend/gir.h"
#include "compiler/backend/ir.h"
#include "compiler/backend/pass.h"

namespace kura {
SIMPLE_PASS_FN(DedupeLayoutSlotBegin) {
  bool changed = false;

  std::unordered_map<EntryInstr*, std::vector<EntryInstr*>> dom_children{};
  for (const auto block : GetOwner()->GetPreorder()) {
    if (EntryInstr* parent = GetOwner()->GetImmediateDominator(block)) {
      dom_children[parent].push_back(block);
    }
  }

  const auto visit = [&](auto& self, EntryInstr* block, LayoutSlotBeginInstr* pending_begin) -> void {
    if (block != GetOwner()->GetEntry() && block->GetNumberOfPredecessors() != 1)
      pending_begin = nullptr;

    for (Instruction* instr = block->GetNext(); instr != nullptr;) {
      Instruction* next = instr->GetNext();

      if (const auto begin = instr->AsLayoutSlotBegin()) {
        if (pending_begin && pending_begin->GetPlan() == begin->GetPlan() &&
            pending_begin->GetSlot() == begin->GetSlot()) {
          Instruction::Unlink(pending_begin);
          changed = true;
        }
        pending_begin = begin;
      } else if (instr->IsLayoutSlotInstance() || instr->IsLayoutSlotEnd() || instr->IsCall()) {
        pending_begin = nullptr;
      }

      instr = next;
    }

    for (EntryInstr* child : dom_children[block])
      self(self, child, pending_begin);
  };

  visit(visit, GetOwner()->GetEntry(), nullptr);
  return changed;
}
}  // namespace kura
