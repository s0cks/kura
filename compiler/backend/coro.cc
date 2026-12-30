#include "compiler/backend/coro.h"

#include "compiler/backend/arc.h"
#include "compiler/backend/flow_graph.h"

namespace kura {
using DefSet = std::unordered_set<Definition*>;

SIMPLE_PASS_FN(CoroLayoutBuilder) {
  struct SuspendPoint {
    EntryInstr* block;
    Instruction* instr;
    TargetEntryInstr* target;
    uint32_t step;
  };

  std::vector<SuspendPoint> suspends{};
  for (EntryInstr* blk : GetOwner()->GetReversePostorder()) {
    if (GetOwner()->IsDead(blk))
      continue;

    Instruction* last = GetOwner()->GetTerminator(blk);
    if (!last)
      continue;

    if (const auto* s = last->AsSuspend())
      suspends.push_back({blk, last, s->GetTarget(), s->GetStep()});
    else if (const auto* sc = last->AsSuspendChan())
      suspends.push_back({blk, last, sc->GetTarget(), sc->GetStep()});
    else if (const auto* sel = last->AsSelect(); sel && sel->IsBlocking())
      suspends.push_back({blk, last, sel->GetTarget(), sel->GetStep()});
  }

  if (suspends.empty())
    return false;

  std::unordered_map<EntryInstr*, DefSet> live_in{};
  std::unordered_map<EntryInstr*, DefSet> live_out{};

  bool changed = true;
  while (changed) {
    changed = false;
    for (EntryInstr* block : GetOwner()->GetPostorder()) {
      if (GetOwner()->IsDead(block))
        continue;

      DefSet out{};
      for (uint64_t i = 0; i < block->GetNumberOfSuccessors(); i++) {
        EntryInstr* succ = block->GetSuccessorAt(i);
        if (!succ || GetOwner()->IsDead(succ))
          continue;

        out.insert(live_in[succ].begin(), live_in[succ].end());

        if (const auto join = succ->AsJoinEntry()) {
          for (PhiInstr* phi : join->GetPhis()) {
            out.erase(phi);
            for (const auto& in : phi->GetIncoming()) {
              if (in.predecessor == block && in.value) {
                if (Definition* def = in.value->GetDefinition()) {
                  if (!def->IsConstant() && !def->IsLoadFunction() && !def->IsParameter())
                    out.insert(def);
                }
              }
            }
          }
        }
      }

      DefSet live = out;
      for (Instruction* instr = GetOwner()->GetTerminator(block); instr != nullptr && instr != block;
           instr = instr->GetPrevious()) {
        if (instr->IsPhi())
          continue;

        if (instr->IsDefinition() && !instr->IsReturn())
          live.erase(static_cast<Definition*>(instr));

        for (uint64_t idx = 0; idx < instr->GetNumberOfInputs(); idx++) {
          if (Value* input = instr->GetInputAt(idx)) {
            if (Definition* def = input->GetDefinition()) {
              if (!def->IsConstant() && !def->IsLoadFunction() && !def->IsParameter())
                live.insert(def);
            }
          }
        }
      }

      if (out != live_out[block] || live != live_in[block]) {
        live_out[block] = std::move(out);
        live_in[block] = std::move(live);
        changed = true;
      }
    }
  }

  // 3. Track active DeferInstrs per block so each step knows what to unwind on cancel
  std::unordered_map<EntryInstr*, std::vector<Value*>> active_defers_at_end{};
  for (EntryInstr* blk : GetOwner()->GetReversePostorder()) {
    if (GetOwner()->IsDead(blk))
      continue;

    std::vector<Value*> defers{};
    if (EntryInstr* idom = GetOwner()->GetImmediateDominator(blk); idom && idom != blk)
      defers = active_defers_at_end[idom];

    for (Instruction* instr = blk->GetNext(); instr != nullptr; instr = instr->GetNext()) {
      if (const auto def = instr->AsDefer())
        defers.push_back(def->GetResult());
    }

    active_defers_at_end[blk] = std::move(defers);
  }

  // 4. Assign spill slots and insert StoreFrame / LoadFrame around each SuspendInstr
  std::unordered_map<Definition*, uint32_t> def_to_slot{};

  const auto get_or_create_slot = [&](Definition* def) -> uint32_t {
    if (const auto it = def_to_slot.find(def); it != def_to_slot.end())
      return it->second;

    const uint32_t slot_idx = static_cast<uint32_t>(result_.slots.size());
    CompileType* ty = def->GetCompileType();
    result_.slots.push_back(CoroSpillSlot{
        .slot_index = slot_idx,
        .type = ty,
        .needs_arc = arc::TypeNeedsARC(ty),
    });
    def_to_slot[def] = slot_idx;
    return slot_idx;
  };

  // Right before `for (const auto& sp : suspends)` in coro.cc:
  std::unordered_map<Definition*, Definition*> active_def{};

  for (const auto& sp : suspends) {
    TargetEntryInstr* resume_blk = sp.target;
    const uint32_t step = sp.step;

    // Locate ResumeValueInstr at the top of resume_blk
    ResumeValueInstr* resume_val = nullptr;
    for (Instruction* instr = resume_blk->GetNext(); instr != nullptr; instr = instr->GetNext()) {
      if (auto* rv = instr->AsResumeValue()) {
        resume_val = rv;
        break;
      }
    }

    Instruction* reload_anchor = resume_val ? static_cast<Instruction*>(resume_val) : resume_blk;

    CoroStepInfo step_info{
        .step = step,
        .resume_block = resume_blk,
        .resume_value = resume_val,
        .active_defers = active_defers_at_end[sp.block],
    };

    // Sort live_in definitions by InstructionId for deterministic frame layout
    std::vector<Definition*> spilled_defs(live_in[resume_blk].begin(), live_in[resume_blk].end());
    std::sort(spilled_defs.begin(), spilled_defs.end(), [](Definition* a, Definition* b) {
      return a->GetId() < b->GetId();
    });

    for (Definition* orig_def : spilled_defs) {
      if (orig_def == resume_val)
        continue;

      Definition* def = active_def.contains(orig_def) ? active_def[orig_def] : orig_def;
      const uint32_t slot = get_or_create_slot(orig_def);
      if (result_.slots[slot].needs_arc)
        step_info.live_arc_slots.push_back(slot);

      // Spill `def` (which may be a reload from an earlier step!) right before `sp.instr`
      Instruction::InsertBefore(sp.instr, StoreFrameInstr::New(slot, Value::New(def)));

      // Reload at start of resume_blk
      auto* reload = LoadFrameInstr::New(slot);
      reload->SetCompileType(orig_def->GetCompileType());
      Instruction::InsertAfter(reload_anchor, reload);
      reload_anchor = reload;

      // Rewrite uses of `def` in blocks dominated by `resume_blk` (excluding the spill itself)
      for (EntryInstr* use_blk : GetOwner()->GetReversePostorder()) {
        if (GetOwner()->IsDead(use_blk))
          continue;

        if (GetOwner()->Dominates(resume_blk, use_blk)) {
          for (Instruction* instr = use_blk->GetNext(); instr != nullptr; instr = instr->GetNext()) {
            if (instr == reload)
              continue;
            for (uint64_t i = 0; i < instr->GetNumberOfInputs(); i++) {
              if (Value* in = instr->GetInputAt(i); in && in->GetDefinition() == def)
                instr->SetInputAt(i, Value::New(reload));
            }
          }
        }

        // Also rewrite Phi incoming values coming from predecessors dominated by `resume_blk`
        if (auto* join = use_blk->AsJoinEntry()) {
          for (PhiInstr* phi : join->GetPhis()) {
            for (auto& in : phi->GetIncoming()) {
              if (in.value && in.value->GetDefinition() == def && GetOwner()->Dominates(resume_blk, in.predecessor))
                in.value = Value::New(reload);
            }
          }
        }
      }

      active_def[orig_def] = reload;
    }

    result_.steps.push_back(std::move(step_info));
  }

  return true;
}
}  // namespace kura
