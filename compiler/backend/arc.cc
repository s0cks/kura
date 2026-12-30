#include "compiler/backend/arc.h"

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "compiler/backend/ir.h"
#include "runtime/function.h"
#include "runtime/property.h"

namespace kura::arc {

auto Inserter::ParameterCanBorrow(ModuleGraph* module, FlowGraph* graph, ParameterInstr* param) -> bool {
  DefSet tracked{param};
  bool added = true;
  while (added) {
    added = false;
    for (EntryInstr* block : graph->GetReversePostorder()) {
      if (graph->IsDead(block))
        continue;

      if (const auto join = block->AsJoinEntry()) {
        for (PhiInstr* phi : join->GetPhis()) {
          if (tracked.contains(phi))
            continue;

          for (const auto& in : phi->GetIncoming()) {
            if (in.value && tracked.contains(in.value->GetDefinition())) {
              tracked.insert(phi);
              added = true;
              break;
            }
          }
        }
      }

      for (Instruction* instr = block->GetNext(); instr != nullptr; instr = instr->GetNext()) {
        if (instr->IsUnwrapError() || instr->IsDecayError() || instr->IsLoadVariantPayload()) {
          auto* def = static_cast<Definition*>(instr);
          if (!tracked.contains(def) && instr->GetInputAt(0) &&
              tracked.contains(instr->GetInputAt(0)->GetDefinition())) {
            tracked.insert(def);
            added = true;
          }
        }
      }
    }
  }

  for (EntryInstr* block : graph->GetReversePostorder()) {
    if (graph->IsDead(block))
      continue;
    for (Instruction* instr = block->GetNext(); instr != nullptr; instr = instr->GetNext()) {
      if (instr->IsPhi())
        continue;

      for (uint64_t idx = 0; idx < instr->GetNumberOfInputs(); idx++) {
        Value* input = instr->GetInputAt(idx);
        if (!input || !tracked.contains(input->GetDefinition()))
          continue;

        if (const auto call = instr->AsCall()) {
          // Calling a closure via a parameter borrows the closure pointer itself
          if (call->GetTarget() && input == call->GetTarget()) {
            continue;
          }

          uint64_t arg_idx = idx;
          if (call->GetTarget() && instr->GetNumberOfInputs() > call->GetArgs().size()) {
            arg_idx = idx - 1;
          }

          const auto load = call->GetTarget() ? call->GetTarget()->GetDefinition()->AsLoadFunction() : nullptr;
          if (!load || !module)
            return false;

          FlowGraph* target_graph = module->GetGraphFor(load->GetFunction());
          if (!target_graph || arg_idx >= target_graph->GetParameters().size() ||
              !target_graph->GetParameters()[arg_idx]->IsBorrowed()) {
            return false;
          }
        } else if (instr->IsStoreProperty()) {
          if (idx == StorePropertyInstr::kValuePos)
            return false;
        } else if (instr->IsStoreIndex()) {
          if (idx == StoreIndexInstr::kValuePos)
            return false;
        } else if (instr->IsReturn() || instr->IsSeqAppend() || instr->IsUpdateRecord() || instr->IsNewList() ||
                   instr->IsNewRecord() || instr->IsNewVariant() || instr->IsNewClosure() || instr->IsStoreLocal() ||
                   instr->IsRegisterEvent() || instr->IsNewTuple() || instr->IsPerform() || instr->IsSuspend() ||
                   instr->IsResume()) {
          return false;
        }
      }
    }
  }

  return true;
}

void Inserter::Run(FlowGraph* graph, ModuleGraph* module) {
  Inserter pass(graph, module);
  pass.Execute();
}

void Inserter::Execute() {
  SplitCriticalEdges();
  MarkDestructivePropertyMoves();
  CollectBorrowedDefinitions();
  ComputeLiveness();
  InsertRetainsAndReleases();
  graph_->BuildCoroLayout();
}

void Inserter::Run(ModuleGraph* module) {
  if (!module)
    return;

  InferBorrowedParameters(module);

  for (FlowGraph* graph : module->GetGraphs()) {
    if (graph && !graph->IsExtern()) {
      Run(graph, module);
    }
  }
}

void Inserter::InferBorrowedParameters(ModuleGraph* module) {
  for (FlowGraph* graph : module->GetGraphs()) {
    if (!graph || graph->IsExtern())
      continue;
    if (graph->GetName() == "view" && !graph->GetParameters().empty()) {
      graph->GetParameters()[0]->SetBorrowed(true);
    }
  }

  bool changed = true;
  while (changed) {
    changed = false;
    for (FlowGraph* graph : module->GetGraphs()) {
      if (!graph || graph->IsExtern() || graph->IsCoroutine())
        continue;

      for (ParameterInstr* param : graph->GetParameters()) {
        if (param->IsBorrowed() || !TypeNeedsARC(param->GetCompileType()))
          continue;
        if (ParameterCanBorrow(module, graph, param)) {
          param->SetBorrowed(true);
          changed = true;
        }
      }
    }
  }
}

void Inserter::SplitCriticalEdges() {
  bool split_any = false;

  for (EntryInstr* block : graph_->GetReversePostorder()) {
    if (graph_->IsDead(block) || block->GetNumberOfSuccessors() <= 1)
      continue;

    auto* branch = FlowGraph::GetTerminator(block)->AsBranch();
    if (!branch)
      continue;

    const auto split_edge = [&](EntryInstr* target) -> TargetEntryInstr* {
      if (!target || target->GetNumberOfPredecessors() <= 1)
        return nullptr;

      auto* trampoline = TargetEntryInstr::New();
      Instruction::Link(trampoline, GotoInstr::New(target));

      if (auto* join = target->AsJoinEntry()) {
        for (PhiInstr* phi : join->GetPhis()) {
          for (auto& in : phi->GetIncoming()) {
            if (in.predecessor == block) {
              in.predecessor = trampoline;
            }
          }
        }
      }

      split_any = true;
      return trampoline;
    };

    if (auto* t = split_edge(branch->GetThen())) {
      branch->SetThen(t);
    }

    if (branch->HasElse()) {
      if (auto* e = split_edge(branch->GetElse())) {
        branch->SetElse(e);
      }
    } else if (auto* j = split_edge(branch->GetJoin())) {
      branch->SetElse(j);
    }
  }

  if (split_any) {
    graph_->RebuildCFG();
  }
}

void Inserter::MarkDestructivePropertyMoves() {
  DefSet used_later{};

  for (EntryInstr* block : graph_->GetPostorder()) {
    if (graph_->IsDead(block))
      continue;

    for (uint64_t i = 0; i < block->GetNumberOfSuccessors(); i++) {
      if (const auto join = block->GetSuccessorAt(i) ? block->GetSuccessorAt(i)->AsJoinEntry() : nullptr) {
        for (PhiInstr* phi : join->GetPhis()) {
          for (const auto& in : phi->GetIncoming()) {
            if (in.predecessor == block && in.value && in.value->GetDefinition()) {
              used_later.insert(in.value->GetDefinition());
            }
          }
        }
      }
    }
  }

  for (EntryInstr* block : graph_->GetPostorder()) {
    if (graph_->IsDead(block))
      continue;

    std::unordered_map<Definition*, std::unordered_set<Property*>> destructive_overwrites{};

    for (Instruction* instr = FlowGraph::GetTerminator(block); instr != nullptr && instr != block;
         instr = instr->GetPrevious()) {
      if (instr->IsPhi())
        continue;

      if (const auto upd = instr->AsUpdateRecord()) {
        Definition* base = upd->GetBase()->GetDefinition();
        const bool base_is_param_borrowed = base && base->IsParameter() && base->AsParameter()->IsBorrowed();
        if (base && !base_is_param_borrowed && !base->IsStackAllocated() && !used_later.contains(base)) {
          upd->SetMoveBase(true);
          for (const auto& entry : upd->GetEntries()) {
            destructive_overwrites[base].insert(entry.property);
          }
        }
      } else if (const auto load = instr->AsLoadProperty()) {
        Definition* base = load->GetInstance()->GetDefinition();
        if (auto it = destructive_overwrites.find(base);
            it != destructive_overwrites.end() && it->second.contains(load->GetProperty())) {
          load->SetMove(true);
          it->second.erase(load->GetProperty());
        }
      }

      for (uint64_t idx = 0; idx < instr->GetNumberOfInputs(); idx++) {
        if (Value* in = instr->GetInputAt(idx); in && in->GetDefinition()) {
          used_later.insert(in->GetDefinition());
        }
      }
    }
  }
}

void Inserter::CollectBorrowedDefinitions() {
  borrowed_.clear();

  for (ParameterInstr* param : graph_->GetParameters()) {
    if (param->IsBorrowed()) {
      borrowed_.insert(param);
    }
  }

  // Non-moving projections (`LoadProperty` with `!IsMove()`, `LoadPropertySafely`, `LoadIndex`)
  // borrow from their parent container rather than retaining on load.
  for (EntryInstr* block : graph_->GetReversePostorder()) {
    if (graph_->IsDead(block))
      continue;

    for (Instruction* instr = block->GetNext(); instr != nullptr; instr = instr->GetNext()) {
      if (const auto load = instr->AsLoadProperty()) {
        if (!load->IsMove()) {
          borrowed_.insert(load);
        }
      } else if (const auto load = instr->AsLoadPropertySafely()) {
        borrowed_.insert(load);
      } else if (const auto load = instr->AsLoadIndex()) {
        borrowed_.insert(load);
      } else if (const auto u = instr->AsUnwrapError()) {
        borrowed_.insert(u);
      } else if (const auto d = instr->AsDecayError()) {
        borrowed_.insert(d);
      } else if (const auto payload = instr->AsLoadVariantPayload(); payload && payload->GetVariantName() == "Error") {
        borrowed_.insert(payload);
      }
    }
  }
}

auto Inserter::IsOwnedARC(Definition* def) const -> bool {
  if (!def || def->IsStackAllocated() || def->IsConstant() || def->IsLoadFunction() || def->IsReturn())
    return false;
  if (borrowed_.contains(def))
    return false;
  return TypeNeedsARC(def->GetCompileType());
}

auto Inserter::InputIsConsumed(Instruction* instr, uint64_t idx) const -> bool {
  if (const auto call = instr->AsCall()) {
    if (call->GetTarget() && instr->GetInputAt(idx) == call->GetTarget()) {
      return false;
    }

    uint64_t arg_idx = idx;
    if (call->GetTarget() && instr->GetNumberOfInputs() > call->GetArgs().size()) {
      arg_idx = idx - 1;
    }

    if (module_ && call->GetTarget()) {
      if (const auto load = call->GetTarget()->GetDefinition()->AsLoadFunction()) {
        if (FlowGraph* target_graph = module_->GetGraphFor(load->GetFunction())) {
          const auto& params = target_graph->GetParameters();
          if (arg_idx < params.size() && params[arg_idx]->IsBorrowed()) {
            return false;  // Callee borrows this argument -> caller keeps ownership without Retain
          }
        }
      }
    }
    return true;
  }

  if (const auto l = instr->AsLoadVariantPayload()) {
    if (l->GetVariantName() == "Error")
      return true;
  }

  if (instr->IsReturn() || instr->IsSeqAppend() || instr->IsUpdateRecord() || instr->IsNewList() ||
      instr->IsNewRecord() || instr->IsNewVariant() || instr->IsNewClosure() || instr->IsStoreLocal() ||
      instr->IsRegisterEvent() || instr->IsNewTuple() || instr->IsPerform() || instr->IsSuspend() ||
      instr->IsResume() || instr->IsUnwrapError() || instr->IsDecayError() || instr->IsTrySend() ||
      instr->IsSuspendChan() || instr->IsSelect()) {
    return true;
  }

  if (instr->IsTrySend())
    return idx == TrySendInstr::kValuePos;

  if (const auto* sc = instr->AsSuspendChan())
    return sc->IsSend() && idx == 1;

  if (const auto* sel = instr->AsSelect()) {
    for (const auto& c : sel->GetCases()) {
      if (c.is_send && c.val_input_idx == idx)
        return true;
    }
    return false;
  }

  if (instr->IsStoreProperty())
    return idx == StorePropertyInstr::kValuePos;

  if (instr->IsStoreIndex())
    return idx == StoreIndexInstr::kValuePos;

  return false;
}

auto Inserter::GetConcatRoot(Instruction* instr) -> Instruction* {
  auto* bin = instr->AsBinaryOp();
  if (!bin || bin->GetOp() != BinaryOp::kAdd || !bin->GetCompileType() || !bin->GetCompileType()->IsString())
    return instr;

  Instruction* curr = bin;
  while (curr->GetNext()) {
    auto* next_bin = curr->GetNext()->AsBinaryOp();
    if (next_bin && next_bin->GetOp() == BinaryOp::kAdd && next_bin->GetCompileType() &&
        next_bin->GetCompileType()->IsString() &&
        (next_bin->GetLeft()->GetDefinition() == curr || next_bin->GetRight()->GetDefinition() == curr)) {
      curr = next_bin;
    } else {
      break;
    }
  }

  return curr;
}

void Inserter::InsertAtBlockStart(EntryInstr* entry_block, Instruction* new_instr) {
  Instruction* anchor = entry_block;
  while (anchor->GetNext() && anchor->GetNext()->IsPhi()) {
    anchor = anchor->GetNext();
  }

  Instruction::InsertAfter(anchor, new_instr);
}

void Inserter::ComputeLiveness() {
  live_in_.clear();
  live_out_.clear();
  bool changed = true;
  while (changed) {
    changed = false;
    for (EntryInstr* block : graph_->GetPostorder()) {
      if (graph_->IsDead(block))
        continue;

      DefSet out{};
      for (uint64_t i = 0; i < block->GetNumberOfSuccessors(); i++) {
        EntryInstr* succ = block->GetSuccessorAt(i);
        if (!succ || graph_->IsDead(succ))
          continue;

        out.insert(live_in_[succ].begin(), live_in_[succ].end());
        if (const auto join = succ->AsJoinEntry()) {
          for (PhiInstr* phi : join->GetPhis()) {
            out.erase(phi);
            for (const auto& in : phi->GetIncoming()) {
              if (in.predecessor == block && in.value) {
                if (Definition* def = in.value->GetDefinition(); IsOwnedARC(def)) {
                  out.insert(def);
                }
              }
            }
          }
        }
      }

      DefSet live = out;
      for (Instruction* instr = FlowGraph::GetTerminator(block); instr != nullptr && instr != block;
           instr = instr->GetPrevious()) {
        if (instr->IsPhi())
          continue;

        if (instr->IsDefinition() && !instr->IsReturn()) {
          live.erase(static_cast<Definition*>(instr));
        }

        for (uint64_t idx = 0; idx < instr->GetNumberOfInputs(); idx++) {
          if (Value* input = instr->GetInputAt(idx)) {
            if (Definition* def = input->GetDefinition(); IsOwnedARC(def)) {
              live.insert(def);
            }
          }
        }
      }

      if (out != live_out_[block] || live != live_in_[block]) {
        live_out_[block] = std::move(out);
        live_in_[block] = std::move(live);
        changed = true;
      }
    }
  }
}

void Inserter::InsertRetainsAndReleases() {
  for (EntryInstr* block : graph_->GetReversePostorder()) {
    if (graph_->IsDead(block))
      continue;

    DefSet live = live_out_[block];
    // Record phi uses on outgoing edges as live at the end of block
    for (uint64_t i = 0; i < block->GetNumberOfSuccessors(); i++) {
      EntryInstr* succ = block->GetSuccessorAt(i);
      if (const auto join = succ ? succ->AsJoinEntry() : nullptr) {
        for (PhiInstr* phi : join->GetPhis()) {
          for (const auto& in : phi->GetIncoming()) {
            if (in.predecessor == block && in.value) {
              if (Definition* def = in.value->GetDefinition(); IsOwnedARC(def)) {
                live.insert(def);
              }
            }
          }
        }
      }
    }

    // Walk backward through block
    for (Instruction* instr = FlowGraph::GetTerminator(block); instr != nullptr && instr != block;) {
      Instruction* prev = instr->GetPrevious();
      if (instr->IsPhi() || instr->IsRelease() || instr->IsRetain()) {
        instr = prev;
        continue;
      }

      // Drop owned definitions that are dead immediately after creation (excluding ReturnInstr)
      if (instr->IsDefinition() && !instr->IsReturn()) {
        auto* def = static_cast<Definition*>(instr);
        if (IsOwnedARC(def) && !live.contains(def)) {
          Instruction::InsertAfter(def, ReleaseInstr::New(Value::New(def)));
        }

        live.erase(def);
      }

      const auto load_prop = instr->AsLoadProperty();
      const bool is_destructive_take = load_prop && load_prop->IsMove();
      // Process inputs of instr
      DefSet retained_this_instr{};
      for (uint64_t idx = 0; idx < instr->GetNumberOfInputs(); idx++) {
        Value* input = instr->GetInputAt(idx);
        if (!input)
          continue;

        Definition* def = input->GetDefinition();
        if (!def)
          continue;

        const bool consumes = InputIsConsumed(instr, idx);
        // Case A: Borrowed value passed to a consuming instruction -> Retain to create an owned reference
        if (borrowed_.contains(def) && TypeNeedsARC(def->GetCompileType())) {
          if (consumes && retained_this_instr.insert(def).second) {
            Instruction::InsertBefore(instr, RetainInstr::New(Value::New(def)));
          }

          continue;
        }

        // Case B: Owned ARC value
        if (!IsOwnedARC(def))
          continue;

        // Destructive TakeProperty borrows base without keeping base alive or bumping its refcount
        if (is_destructive_take && idx == LoadPropertyInstr::kInstancePos) {
          continue;
        }

        const bool is_last_use = !live.contains(def);
        if (consumes) {
          if (is_last_use) {
            live.insert(def);
          } else if (retained_this_instr.insert(def).second) {
            Instruction::InsertBefore(instr, RetainInstr::New(Value::New(def)));
          }
        } else {
          if (is_last_use) {
            live.insert(def);
            if (!live_out_[block].contains(def)) {
              Instruction::InsertAfter(GetConcatRoot(instr), ReleaseInstr::New(Value::New(def)));
            }
          }
        }
      }

      // At a conditional Branch, drop owned values live on one arm but dead on the other
      if (const auto branch = instr->AsBranch()) {
        EntryInstr* then_bb = branch->GetThen();
        EntryInstr* else_bb = branch->HasElse() ? static_cast<EntryInstr*>(branch->GetElse())
                                                : static_cast<EntryInstr*>(branch->GetJoin());
        if (then_bb && else_bb && then_bb != else_bb) {
          DefSet dropped_then{};
          DefSet dropped_else{};
          for (Definition* v : live_out_[block]) {
            const bool in_then = live_in_[then_bb].contains(v);
            const bool in_else = live_in_[else_bb].contains(v);
            if (in_then && !in_else && dropped_else.insert(v).second) {
              InsertAtBlockStart(else_bb, ReleaseInstr::New(Value::New(v)));
            } else if (in_else && !in_then && dropped_then.insert(v).second) {
              InsertAtBlockStart(then_bb, ReleaseInstr::New(Value::New(v)));
            }
          }
        }
      }
      instr = prev;
    }
  }
}

}  // namespace kura::arc
