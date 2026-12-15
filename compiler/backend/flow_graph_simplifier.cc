#include "compiler/backend/flow_graph_simplifier.h"

#include "compiler/backend/flow_graph.h"
#include "compiler/backend/gir.h"
#include "compiler/backend/ir.h"

namespace kura {
auto FlowGraphSimplifier::Run() -> bool {
  bool changed = false;

  // 1. Collapse trivial Phis (1 incoming value, or all incoming values identical)
  for (const auto block : GetOwner()->GetReversePostorder()) {
    const auto join = block->AsJoinEntry();
    if (!join)
      continue;

    auto& phis = join->GetPhis();  // If GetPhis() is const, add a mutable GetPhis() or RemovePhi() on JoinEntryInstr
    std::erase_if(phis, [&](PhiInstr* phi) {
      if (phi->GetNumberOfIncoming() == 0)
        return false;

      Definition* same_def = phi->GetIncomingAt(0).value ? phi->GetIncomingAt(0).value->GetDefinition() : nullptr;
      if (!same_def || same_def == phi)
        return false;

      for (uint64_t i = 1; i < phi->GetNumberOfIncoming(); i++) {
        Definition* d = phi->GetIncomingAt(i).value ? phi->GetIncomingAt(i).value->GetDefinition() : nullptr;
        if (d != same_def)
          return false;
      }

      GetOwner()->ReplaceAllUsesWith(phi, same_def);
      changed = true;
      return true;
    });
  }

  // 2. Merge linear Goto chains: if A ends in Goto(B) and B has only 1 predecessor (A) and no Phis,
  //    splice B's instructions onto A and remove the intermediate Goto.
  for (const auto block : GetOwner()->GetReversePostorder()) {
    if (block->IsGraphEntry())
      continue;

    Instruction* term = GetOwner()->GetTerminator(block);
    const auto go = term ? term->AsGoto() : nullptr;
    if (!go)
      continue;

    EntryInstr* target = go->GetTarget();
    if (!target || target == GetOwner()->GetEntry() || target->GetNumberOfPredecessors() != 1)
      continue;

    if (const auto join = target->AsJoinEntry(); join && !join->GetPhis().empty())
      continue;

    // Splice target's instruction chain onto block right before `go`, then remove `go`
    Instruction* prev = go->GetPrevious();
    Instruction* first_in_target = target->GetNext();
    Instruction::Unlink(go);

    if (first_in_target) {
      Instruction::Link(prev, first_in_target);
      target->SetNext(nullptr);
    }

    // Update any Phi incoming references that pointed to `target` so they now point to `block`
    for (const auto succ_block : GetOwner()->GetReversePostorder()) {
      if (const auto join = succ_block->AsJoinEntry()) {
        for (const auto phi : join->GetPhis()) {
          for (auto& in : phi->GetIncoming()) {
            if (in.predecessor == target)
              in.predecessor = block;
          }
        }
      }
    }

    changed = true;
    break;
  }

  const auto can_thread = [&](EntryInstr* from, EntryInstr* via) -> EntryInstr* {
    if (!via || via == GetOwner()->GetEntry() || via->IsJoinEntry())
      return nullptr;
    Instruction* first = via->GetNext();
    if (!first || !first->IsGoto())
      return nullptr;
    EntryInstr* dest = first->AsGoto()->GetTarget();
    if (!dest || dest == via)
      return nullptr;

    if (const auto join = dest->AsJoinEntry(); join && !join->GetPhis().empty()) {
      if (via->GetNumberOfPredecessors() != 1)
        return nullptr;
      for (uint64_t i = 0; i < dest->GetNumberOfPredecessors(); i++) {
        if (dest->GetPredecessorAt(i) == from)
          return nullptr;
      }
    }
    return dest;
  };

  const auto rewrite_phi_pred = [](EntryInstr* dest, EntryInstr* old_pred, EntryInstr* new_pred) {
    if (const auto join = dest->AsJoinEntry()) {
      for (const auto phi : join->GetPhis()) {
        for (auto& in : phi->GetIncoming()) {
          if (in.predecessor == old_pred)
            in.predecessor = new_pred;
        }
      }
    }
  };

  for (const auto block : GetOwner()->GetReversePostorder()) {
    if (block->IsGraphEntry())
      continue;
    const auto branch = GetOwner()->GetTerminator(block)->AsBranch();
    if (!branch)
      continue;

    EntryInstr* old_then = branch->GetThen();
    if (EntryInstr* dest = can_thread(block, old_then)) {
      if (auto* target = dest->AsTargetEntry()) {
        rewrite_phi_pred(dest, old_then, block);
        branch->SetThen(target);
        changed = true;
      }
    }

    if (branch->HasElse()) {
      EntryInstr* old_else = branch->GetElse();
      if (EntryInstr* dest = can_thread(block, old_else)) {
        if (auto* target = dest->AsTargetEntry()) {
          rewrite_phi_pred(dest, old_else, block);
          branch->SetElse(target);
          changed = true;
        }
      }
    } else {
      EntryInstr* old_join = branch->GetJoin();
      if (EntryInstr* dest = can_thread(block, old_join)) {
        if (auto* join = dest->AsJoinEntry()) {
          rewrite_phi_pred(dest, old_join, block);
          branch->SetJoin(join);
          changed = true;
        }
      }
    }
  }

  return changed;
}
}  // namespace kura
