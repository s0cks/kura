#include "compiler/backend/rce.h"

#include <unordered_set>

#include "backend/pass.h"
#include "compiler/backend/flow_graph.h"
#include "compiler/backend/gir.h"
#include "compiler/backend/ir.h"

namespace kura {
SIMPLE_PASS_FN(RedundantClipElimination) {
  bool changed = false;
  std::unordered_set<Definition*> dead_clips{};

  for (const auto block : GetOwner()->GetReversePostorder()) {
    struct ClipFrame {
      PushClipInstr* push = nullptr;
      Definition* rect = nullptr;
      bool redundant = false;
      bool drew_anything = false;
    };
    std::vector<ClipFrame> stack{};

    for (Instruction* instr = block->GetNext(); instr != nullptr;) {
      Instruction* next = instr->GetNext();

      if (const auto push = instr->AsPushClip()) {
        Definition* rect = push->GetRect()->GetDefinition();
        const bool same_as_current = !stack.empty() && stack.back().rect == rect;

        if (!stack.empty())
          stack.back().drew_anything = true;

        stack.push_back(ClipFrame{push, rect, same_as_current, false});
        if (same_as_current) {
          dead_clips.insert(push);
          Instruction::Unlink(push);
          changed = true;
        }
      } else if (const auto pop = instr->AsPopClip()) {
        if (!stack.empty()) {
          ClipFrame top = stack.back();
          stack.pop_back();

          if (top.redundant) {
            dead_clips.insert(pop);
            Instruction::Unlink(pop);
            changed = true;
          } else if (!top.drew_anything) {
            dead_clips.insert(top.push);
            dead_clips.insert(pop);
            Instruction::Unlink(top.push);
            Instruction::Unlink(pop);
            changed = true;
          }
        }
      } else if (const auto check = instr->AsCheckRendererStatus()) {
        Definition* target = check->GetValue() ? check->GetValue()->GetDefinition() : nullptr;
        if (target && dead_clips.contains(target)) {
          Instruction::Unlink(check);
          changed = true;
        }
      } else if (instr->IsGraphicsInstr() && !instr->IsLayoutRect()) {
        if (!stack.empty())
          stack.back().drew_anything = true;
      }

      instr = next;
    }
  }

  return changed;
}
}  // namespace kura
