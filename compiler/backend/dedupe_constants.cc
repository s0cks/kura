#include "compiler/backend/dedupe_constants.h"

#include "compiler/backend/flow_graph.h"
#include "compiler/backend/pass.h"

namespace kura {
SIMPLE_PASS_FN(DedupeConstants) {
  std::unordered_map<std::string, ConstantInstr*> pool{};

  EntryInstr* entry_block = nullptr;
  for (EntryInstr* b : GetOwner()->GetReversePostorder()) {
    if (!b->IsGraphEntry() && b->GetNext() != nullptr) {
      entry_block = b;
      break;
    }
  }

  if (!entry_block)
    return false;

  for (const auto block : GetOwner()->GetReversePostorder()) {
    for (Instruction* instr = block->GetNext(); instr != nullptr;) {
      Instruction* next = instr->GetNext();
      if (const auto c = instr->AsConstant()) {
        const std::string key = c->GetCanonicalKey();
        auto [it, inserted] = pool.try_emplace(key, c);
        if (!inserted) {
          GetOwner()->ReplaceAllUsesWith(c, it->second);
          Instruction::Unlink(c);
        } else if (block != entry_block) {
          Instruction::Unlink(c);
          Instruction* insert_after = entry_block;
          while (insert_after->GetNext() != nullptr && insert_after->GetNext()->IsParameter())
            insert_after = insert_after->GetNext();

          Instruction* after = insert_after->GetNext();
          Instruction::Link(insert_after, c);
          Instruction::Link(c, after);
        }
      }
      instr = next;
    }
  }

  return true;
}

}  // namespace kura
