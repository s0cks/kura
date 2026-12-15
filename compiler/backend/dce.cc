#include "compiler/backend/dce.h"

#include "backend/pass.h"
#include "compiler/backend/flow_graph.h"
#include "compiler/backend/gir.h"
#include "compiler/backend/ir.h"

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

SIMPLE_PASS_FN(DeadCodeElimination) {
  bool any_changed = false;
  bool changed = true;

  while (changed) {
    changed = false;

    // 1. Count uses of every Definition across all reachable blocks
    std::unordered_map<Definition*, uint32_t> use_counts{};
    for (const auto block : GetOwner()->GetReversePostorder()) {
      if (const auto join = block->AsJoinEntry()) {
        for (const auto phi : join->GetPhis()) {
          for (const auto& in : phi->GetIncoming()) {
            if (in.value && in.value->GetDefinition())
              use_counts[in.value->GetDefinition()]++;
          }
        }
      }

      for (Instruction* instr = block->GetNext(); instr != nullptr; instr = instr->GetNext()) {
        if (instr->IsPhi())
          continue;
        for (uint64_t i = 0; i < instr->GetNumberOfInputs(); i++) {
          if (const auto input = instr->GetInputAt(i); input && input->GetDefinition())
            use_counts[input->GetDefinition()]++;
        }
      }
    }

    // 2. Sweep unused pure definitions in reverse order
    auto& postorder = GetOwner()->GetPostorder();
    for (auto it = postorder.begin(); it != postorder.end(); ++it) {
      EntryInstr* block = *it;
      for (Instruction* instr = GetOwner()->GetTerminator(block); instr != nullptr && instr != block;) {
        Instruction* prev = instr->GetPrevious();
        if (instr->IsDefinition()) {
          auto* defn = dynamic_cast<Definition*>(instr);
          if (use_counts[defn] == 0 && HasNoSideEffects(instr)) {
            Instruction::Unlink(instr);
            changed = true;
            any_changed = true;
          }
        }
        instr = prev;
      }
    }
  }

  return any_changed;
}
}  // namespace kura
