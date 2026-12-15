#include "compiler/backend/cow.h"

#include <unordered_map>

#include "compiler/backend/flow_graph.h"
#include "compiler/backend/gir.h"
#include "compiler/backend/ir.h"

namespace kura {
SIMPLE_PASS_FN(CopyOnWriteOptimizer) {
  bool changed = false;

  std::unordered_map<Definition*, uint32_t> use_counts{};
  for (const auto block : GetOwner()->GetReversePostorder()) {
    if (const auto join = block->AsJoinEntry()) {
      PhiListIterator phi_iter(join);
      while (phi_iter.HasNext()) {
        const auto phi = phi_iter.Next();
        for (const auto& in : phi->GetIncoming()) {
          if (in.value && in.value->GetDefinition())
            use_counts[in.value->GetDefinition()]++;
        }
      }
    }

    for (Instruction* instr = block->GetNext(); instr != nullptr; instr = instr->GetNext()) {
      if (instr->IsPhi())
        continue;

      InputIterator inputs(instr);
      while (inputs.HasNext())
        use_counts[inputs.GetNextDefinition()]++;
    }
  }

  for (const auto block : GetOwner()->GetReversePostorder()) {
    for (Instruction* instr = block->GetNext(); instr != nullptr;) {
      Instruction* next = instr->GetNext();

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

      else if (const auto rec = instr->AsNewRecord(); rec && rec->GetNumberOfInputs() == 1) {
        Definition* base = rec->GetInputAt(0)->GetDefinition();
        std::vector<UpdateRecordInstr::Entry> entries{};
        std::vector<Instruction*> to_remove{};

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

        if (saw_spread && !self_ref && !entries.empty()) {
          auto* upd = UpdateRecordInstr::New(Value::New(base), std::move(entries));
          upd->SetCompileType(rec->GetCompileType());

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
