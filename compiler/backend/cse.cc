#include "compiler/backend/cse.h"

#include "backend/pass.h"
#include "compiler/backend/flow_graph.h"
#include "compiler/backend/gir.h"
#include "compiler/backend/ir.h"

namespace kura {
static inline auto Name(const Value* value) -> std::string {
  if (!value || !value->GetDefinition())
    return "<none>";

  return "%" + std::to_string(value->GetDefinition()->GetId());
}

static inline auto GetCSEKey(Instruction* instr) -> std::optional<std::string> {
  if (!instr->IsDefinition())
    return std::nullopt;

  // Format input definition IDs cleanly
  const auto inputs_key = [&]() {
    std::string s = "(";
    for (uint64_t i = 0; i < instr->GetNumberOfInputs(); i++) {
      if (i > 0)
        s += ",";
      const auto in = instr->GetInputAt(i);
      s += in && in->GetDefinition() ? std::to_string(in->GetDefinition()->GetId()) : "null";
    }
    s += ")";
    return s;
  };

  if (const auto prop = instr->AsLoadProperty()) {
    if (!prop->GetProperty() || !prop->GetProperty()->GetPropertyName())
      return std::nullopt;
    return "LoadProperty:" + std::string{prop->GetProperty()->GetPropertyName()->GetData()} + inputs_key();
  }

  if (instr->IsLoadLength())
    return "LoadLength" + inputs_key();

  if (instr->IsLoadIndex())
    return "LoadIndex" + inputs_key();

  if (const auto mc = instr->AsMathCall())
    return "MathCall:" + std::to_string(static_cast<int>(mc->GetOp())) + inputs_key();

  if (const auto bin = instr->AsBinaryOp())
    return "BinaryOp:" + std::to_string(static_cast<int>(bin->GetOp())) + inputs_key();

  if (const auto un = instr->AsUnaryOp())
    return "UnaryOp:" + std::to_string(static_cast<int>(un->GetOp())) + inputs_key();

  if (const auto rect = instr->AsLayoutRect()) {
    if (rect->GetPlan()->GetIndex() == 0)
      return "LayoutRect:0:" + std::to_string(rect->GetNode());

    return std::nullopt;
  }

  if (const auto c = instr->AsCast())
    return std::format("Cast:{}:{}:{}", static_cast<int>(c->GetToType()), static_cast<int>(c->GetFromType()),
                       Name(c->GetValue()));

  if (const auto nc = instr->AsNewColor())
    return "NewColor:" + std::to_string(static_cast<int>(nc->GetModel())) + inputs_key();

  if (const auto cc = instr->AsCastColor())
    return "CastColor:" + std::to_string(static_cast<int>(cc->GetTarget())) + inputs_key();

  return std::nullopt;
}

SIMPLE_PASS_FN(CommonSubexpressionElimination) {
  bool changed = false;

  // 1. Build dominator tree children from idom_
  std::unordered_map<EntryInstr*, std::vector<EntryInstr*>> dom_children{};
  for (const auto block : GetOwner()->GetPreorder()) {
    if (EntryInstr* parent = GetOwner()->GetImmediateDominator(block)) {
      dom_children[parent].push_back(block);
    }
  }

  // 2. Scoped expression table: key -> dominating Definition*
  std::unordered_map<std::string, Definition*> available{};

  const auto visit = [&](auto& self, EntryInstr* block) -> void {
    std::vector<std::string> added_keys{};

    for (Instruction* instr = block->GetNext(); instr != nullptr;) {
      Instruction* next = instr->GetNext();

      if (auto key = GetCSEKey(instr)) {
        auto [it, inserted] = available.try_emplace(*key, dynamic_cast<Definition*>(instr));
        if (!inserted) {
          // Dominated duplicate found -> replace all uses and remove!
          GetOwner()->ReplaceAllUsesWith(dynamic_cast<Definition*>(instr), it->second);
          Instruction::Unlink(instr);
          changed = true;
        } else {
          added_keys.push_back(std::move(*key));
        }
      }

      instr = next;
    }

    // Recurse into blocks dominated by `block`
    for (EntryInstr* child : dom_children[block]) {
      self(self, child);
    }

    // Pop expressions defined in this block when leaving its dominance scope
    for (const auto& key : added_keys) {
      available.erase(key);
    }
  };

  visit(visit, GetOwner()->GetEntry());
  return changed;
}
}  // namespace kura
