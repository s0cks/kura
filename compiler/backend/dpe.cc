#include "compiler/backend/dpe.h"

#include "backend/dce.h"
#include "backend/pass.h"
#include "compiler/backend/flow_graph.h"
#include "compiler/backend/gir.h"
#include "compiler/backend/ir.h"

namespace kura {
static inline auto IsZeroAlphaConstant(Definition* def) -> bool {
  const auto c = def ? def->AsConstant() : nullptr;
  if (!c)
    return false;

  Object* val = c->GetValue();
  if (!val)
    return true;

  if (val->GetType() == BuiltinTypes::kIntType) {
    const int64_t rgba = static_cast<Int*>(val)->GetValue();
    return rgba == 0 || (rgba & 0xFF) == 0;
  }

#define DEFINE_CHECK(Name)                           \
  if (val->GetType() == BuiltinTypes::k##Name##Type) \
    return static_cast<Name*>(val)->IsTransparent();

  FOR_EACH_COLOR_MODEL(DEFINE_CHECK)
#undef DEFINE_CHECK

  return false;
}

static inline auto IsZeroFloatConstant(Definition* def) -> bool {
  const auto c = def ? def->AsConstant() : nullptr;
  if (!c)
    return false;
  Object* val = c->GetValue();
  if (!val)
    return false;

  if (val->GetType() == BuiltinTypes::kFloatType)
    return static_cast<Float*>(val)->GetValue() <= 0.0f;

  if (val->GetType() == BuiltinTypes::kIntType)
    return static_cast<Int*>(val)->GetValue() <= 0;

  return false;
}

SIMPLE_PASS_FN(DeadPaintElimination) {
  std::unordered_set<Definition*> dead_paints{};

  for (const auto block : GetOwner()->GetReversePostorder()) {
    for (Instruction* instr = block->GetNext(); instr != nullptr;) {
      Instruction* next = instr->GetNext();

      bool is_dead = false;
      if (const auto fill = instr->AsFillRect()) {
        Definition* color = fill->GetInputAt(1)->GetDefinition();
        is_dead = IsZeroAlphaConstant(color);
      } else if (const auto box = instr->AsPaintBox()) {
        Definition* fill = box->GetInputAt(1)->GetDefinition();
        Definition* border_color = box->GetInputAt(2)->GetDefinition();
        Definition* border_width = box->GetInputAt(3)->GetDefinition();
        Definition* opacity = box->GetInputAt(5)->GetDefinition();

        const bool transparent_opacity = IsZeroFloatConstant(opacity);
        const bool no_fill = IsZeroAlphaConstant(fill);
        const bool no_border = IsZeroFloatConstant(border_width) || IsZeroAlphaConstant(border_color);
        is_dead = transparent_opacity || (no_fill && no_border);
      } else if (const auto check = instr->AsCheckRendererStatus()) {
        Definition* target = check->GetValue()->GetDefinition();
        is_dead = dead_paints.contains(target);
      }

      if (is_dead) {
        if (instr->IsDefinition())
          dead_paints.insert(dynamic_cast<Definition*>(instr));

        Instruction::Unlink(instr);
      }

      instr = next;
    }
  }

  return true;
}
}  // namespace kura
