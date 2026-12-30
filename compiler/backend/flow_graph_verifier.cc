#include "compiler/backend/flow_graph_verifier.h"

#include <unordered_map>

#include "compiler/backend/flow_graph.h"
#include "compiler/backend/gir.h"
#include "compiler/backend/ir.h"

namespace kura {
static inline auto IsTerminator(Instruction* rhs) -> bool {
  return rhs->IsBranch() || rhs->IsGoto() || rhs->IsReturn() || rhs->IsSuspend() || rhs->IsCancel() ||
         rhs->IsSuspendChan() || (rhs->IsSelect() && rhs->AsSelect()->IsBlocking());
}

auto FlowGraphVerifier::Run() -> bool {
  const auto fail = [this](const std::string& message) {
    error_ = GetOwner()->GetName() + ": " + message;
    return false;
  };

  // where each instruction lives
  std::unordered_map<Instruction*, std::pair<EntryInstr*, uint64_t>> where{};
  for (const auto block : GetOwner()->GetPreorder()) {
    uint64_t position = 0;
    for (Instruction* instr = block; instr != nullptr; instr = instr->GetNext())
      where[instr] = {block, position++};
  }

  for (const auto block : GetOwner()->GetPreorder()) {
    if (block->IsGraphEntry())
      continue;
    const auto last = GetOwner()->GetTerminator(block);
    if (!IsTerminator(last))
      return fail("B" + std::to_string(block->GetBlockId()) + " does not end in a terminator");
    for (Instruction* instr = block->GetNext(); instr != last; instr = instr->GetNext()) {
      if (IsTerminator(instr))
        return fail("B" + std::to_string(block->GetBlockId()) + " has a terminator before its end");
    }
  }

  const auto dominates_use = [&, this](Definition* def, EntryInstr* use_block, uint64_t use_position,
                                       const bool at_end) -> bool {
    const auto found = where.find(def);
    if (found == where.end())
      return false;
    const auto& [def_block, def_position] = found->second;
    if (def_block == use_block)
      return at_end || def_position < use_position;
    return GetOwner()->Dominates(def_block, use_block);
  };

  for (const auto block : GetOwner()->GetPreorder()) {
    if (const auto join = block->AsJoinEntry()) {
      for (const auto phi : join->GetPhis()) {
        if (phi->GetNumberOfIncoming() != block->GetNumberOfPredecessors())
          return fail("phi %" + std::to_string(phi->GetId()) + " has " + std::to_string(phi->GetNumberOfIncoming()) +
                      " incoming values for " + std::to_string(block->GetNumberOfPredecessors()) + " predecessors");
        for (const auto& in : phi->GetIncoming()) {
          bool is_pred = false;
          for (uint64_t idx = 0; idx < block->GetNumberOfPredecessors(); idx++)
            is_pred |= block->GetPredecessorAt(idx) == in.predecessor;
          if (!is_pred)
            return fail("phi %" + std::to_string(phi->GetId()) + " has an incoming value from B" +
                        std::to_string(in.predecessor->GetBlockId()) + ", which is not a predecessor");
          if (!in.value || !in.value->GetDefinition())
            return fail("phi %" + std::to_string(phi->GetId()) + " has a missing incoming value");
          if (!dominates_use(in.value->GetDefinition(), in.predecessor, 0, true))
            return fail("phi %" + std::to_string(phi->GetId()) + " uses %" +
                        std::to_string(in.value->GetDefinition()->GetId()) + " which does not dominate B" +
                        std::to_string(in.predecessor->GetBlockId()));
        }
      }
    }

    for (Instruction* instr = block; instr != nullptr; instr = instr->GetNext()) {
      if (instr->IsPhi())
        continue;
      for (uint64_t idx = 0; idx < instr->GetNumberOfInputs(); idx++) {
        const auto input = instr->GetInputAt(idx);
        if (!input) {
          // optional inputs (a variant's payload, a branch without else) are fine
          if (instr->IsNewVariant())
            continue;
          return fail("%" + std::to_string(instr->GetId()) + " has a missing input " + std::to_string(idx));
        }
        if (!input->GetDefinition() || !dominates_use(input->GetDefinition(), block, where[instr].second, false))
          return fail("%" + std::to_string(instr->GetId()) + " uses a value that does not dominate it");
      }
    }
  }
  return true;
}
}  // namespace kura
