#include "compiler/backend/dbe.h"

#include "compiler/backend/flow_graph.h"
#include "compiler/backend/gir.h"
#include "compiler/backend/ir.h"

namespace kura {
static inline auto IsEmptyJumpBlock(EntryInstr* block, EntryInstr* target) -> bool {
  if (!block || block->IsJoinEntry())
    return false;

  Instruction* first = block->GetNext();
  if (!first || !first->IsGoto())
    return false;

  return first->AsGoto()->GetTarget() == target;
}

SIMPLE_PASS_FN(DeadBranchFolder) {
  bool changed = false;

  for (const auto block : GetOwner()->GetReversePostorder()) {
    if (block->IsGraphEntry())
      continue;

    Instruction* term = GetOwner()->GetTerminator(block);
    const auto branch = term ? term->AsBranch() : nullptr;
    if (!branch)
      continue;

    EntryInstr* then_block = branch->GetThen();
    EntryInstr* else_block =
        branch->HasElse() ? static_cast<EntryInstr*>(branch->GetElse()) : static_cast<EntryInstr*>(branch->GetJoin());
    EntryInstr* join_block = branch->GetJoin();

    // Case 1: Both arms are empty jumps to the exact same join block
    if (join_block && IsEmptyJumpBlock(then_block, join_block) && IsEmptyJumpBlock(else_block, join_block)) {
      // Ensure join_block has no Phis distinguishing between then_block and else_block
      if (const auto join = join_block->AsJoinEntry(); !join || join->GetPhis().empty()) {
        Instruction* prev = branch->GetPrevious();
        Instruction::Unlink(branch);
        Instruction::Link(prev, GotoInstr::New(join_block));
        changed = true;
      }
    }

    // Case 2: Constant boolean condition (e.g., Branch(true, ...))
    else if (const auto cond = branch->GetCondition()->GetDefinition()->AsConstant()) {
      if (cond->GetValue() && cond->GetValue()->GetType() == BuiltinTypes::kBoolType) {
        const bool is_true = static_cast<Bool*>(cond->GetValue())->GetValue();
        EntryInstr* taken = is_true ? then_block : else_block;
        if (taken) {
          Instruction* prev = branch->GetPrevious();
          Instruction::Unlink(branch);
          Instruction::Link(prev, GotoInstr::New(taken));
          changed = true;
        }
      }
    }
  }

  return changed;
}
}  // namespace kura
