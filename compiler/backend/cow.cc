#include "compiler/backend/cow.h"

#include <unordered_map>

#include "compiler/backend/flow_graph.h"
#include "compiler/backend/gir.h"
#include "compiler/backend/ir.h"

namespace kura {
SIMPLE_PASS_FN(CopyOnWriteOptimizer) {
  bool changed = false;

  // 1. Count definition uses (so we only fold single-use singleton lists)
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

  // 2. Walk blocks in reverse postorder and rewrite COW patterns
  for (const auto block : GetOwner()->GetReversePostorder()) {
    for (Instruction* instr = block->GetNext(); instr != nullptr;) {
      // Save `next` before replacing/removing `instr`
      Instruction* next = instr->GetNext();

      // Pattern A: BinaryOp(kAdd, seq, NewList(elem)) -> SeqAppend(seq, elem)
      if (const auto bin = instr->AsBinaryOp(); bin && bin->GetOp() == BinaryOp::kAdd) {
        Definition* lhs = bin->GetLeft()->GetDefinition();
        Definition* rhs = bin->GetRight()->GetDefinition();

        if (lhs && lhs->HasCompileType() && lhs->GetCompileType()->IsSeq()) {
          if (const auto list = rhs ? rhs->AsNewList() : nullptr;
              list && list->GetNumberOfInputs() == 1 && use_counts[list] == 1) {
            auto* elem = list->GetInputAt(0)->GetDefinition();
            auto* append = SeqAppendInstr::New(Value::New(lhs), Value::New(elem));
            append->SetCompileType(bin->GetCompileType());

            GetOwner()->SetHasCOWMutations(true);
            GetOwner()->ReplaceAllUsesWith(bin, append);
            GetOwner()->Replace(bin, append);
            Instruction::Unlink(list);
            changed = true;
          }
        }
      }

      // Pattern B: NewRecord(spread=%base) + Spread + StoreProperty... -> UpdateRecord
      else if (const auto rec = instr->AsNewRecord(); rec && rec->GetNumberOfInputs() == 1) {
        Definition* base = rec->GetInputAt(0)->GetDefinition();
        std::vector<UpdateRecordInstr::Entry> entries{};
        std::vector<Instruction*> to_remove{};

        // Scan forward in the same block for its Spread and StoreProperty initializers
        Instruction* scan = next;
        bool saw_spread = false;
        bool self_ref = false;
        while (scan != nullptr) {
          if (const auto spread = scan->AsSpread();
              spread && spread->GetInstance()->GetDefinition() == rec && spread->GetValue()->GetDefinition() == base) {
            saw_spread = true;
            to_remove.push_back(scan);
            scan = scan->GetNext();
            continue;
          }
          if (const auto store = scan->AsStoreProperty(); store && store->GetInstance()->GetDefinition() == rec) {
            if (store->GetValue()->GetDefinition() == rec) {
              self_ref = true;
              break;
            }

            entries.push_back({store->GetProperty(), Value::New(store->GetValue()->GetDefinition())});
            to_remove.push_back(scan);
            scan = scan->GetNext();
            continue;
          }
          break;
        }

        // Only fuse if we found the Spread + at least one StoreProperty and `rec` isn't used inside those values
        if (saw_spread && !self_ref && !entries.empty()) {
          auto* upd = UpdateRecordInstr::New(Value::New(base), std::move(entries));
          upd->SetCompileType(rec->GetCompileType());

          // Advance `next` past all removed Spread/StoreProperty instructions
          next = scan;

          GetOwner()->ReplaceAllUsesWith(rec, upd);
          GetOwner()->Replace(rec, upd);
          for (Instruction* dead : to_remove)
            Instruction::Unlink(dead);
          GetOwner()->SetHasCOWMutations(true);
          changed = true;
        }
      }

      instr = next;
    }
  }

  return changed;
}
}  // namespace kura
