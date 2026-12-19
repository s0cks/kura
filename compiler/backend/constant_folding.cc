#include "compiler/backend/constant_folding.h"

#include "compiler/backend/dce.h"
#include "compiler/backend/dedupe_constants.h"
#include "compiler/backend/flow_graph.h"
#include "compiler/backend/pass.h"

namespace kura {
static inline auto StringifyConstantObject(Object* val) -> std::optional<std::string> {
  if (!val)
    return std::nullopt;
  if (val->GetType() == BuiltinTypes::kStringType)
    return static_cast<String*>(val)->GetValue();

  if (val->GetType() == BuiltinTypes::kIntType)
    return std::to_string(static_cast<Int*>(val)->GetValue());

  if (val->GetType() == BuiltinTypes::kBoolType)
    return static_cast<Bool*>(val)->GetValue() ? "true" : "false";

  if (val->GetType() == BuiltinTypes::kFloatType)
    return std::to_string(static_cast<Float*>(val)->GetValue());

  return std::nullopt;
}

static inline auto AsStringConstant(Definition* def) -> String* {
  const auto c = def ? def->AsConstant() : nullptr;
  if (!c || !c->GetValue() || c->GetValue()->GetType() != BuiltinTypes::kStringType)
    return nullptr;

  return static_cast<String*>(c->GetValue());
}

SIMPLE_PASS_FN(ConstantStringFolder) {
  bool any_changed = false;
  bool changed = true;
  while (changed) {
    changed = false;

    for (const auto block : GetOwner()->GetReversePostorder()) {
      for (Instruction* instr = block->GetNext(); instr != nullptr;) {
        Instruction* next = instr->GetNext();

        if (const auto cast = instr->AsCast(); cast && cast->GetToType() == BuiltinTypes::kStringType) {
          Definition* operand = cast->GetValue()->GetDefinition();
          if (const auto c = operand ? operand->AsConstant() : nullptr) {
            if (auto str = StringifyConstantObject(c->GetValue())) {
              auto* new_const = ConstantInstr::New(String::New(*str));
              GetOwner()->ReplaceAllUsesWith(cast, new_const);
              GetOwner()->Replace(cast, new_const);
              changed = true;
              any_changed = true;
            }
          }
        }

        // 1. Fold UnaryOp(Stringify, Constant) -> Constant(String)
        if (const auto unary = instr->AsUnaryOp(); unary && unary->GetOp() == UnaryOp::kStringify) {
          Definition* operand = unary->GetInputAt(0)->GetDefinition();
          if (const auto c = operand ? operand->AsConstant() : nullptr) {
            if (auto str = StringifyConstantObject(c->GetValue())) {
              auto* new_const = ConstantInstr::New(String::New(*str));
              GetOwner()->ReplaceAllUsesWith(unary, new_const);
              GetOwner()->Replace(unary, new_const);  // <--- Use Replace(unary, new_const) instead of Link + Remove!
              changed = true;
              any_changed = true;
            }
          }
        }

        // 2. Fold BinaryOp(Add, ...) on Strings
        else if (const auto bin = instr->AsBinaryOp(); bin && bin->GetOp() == BinaryOp::kAdd) {
          Definition* lhs = bin->GetInputAt(0)->GetDefinition();
          Definition* rhs = bin->GetInputAt(1)->GetDefinition();
          String* lhs_str = AsStringConstant(lhs);
          String* rhs_str = AsStringConstant(rhs);

          // Case A: Constant(String) + Constant(String) -> Constant(String)
          if (lhs_str && rhs_str) {
            auto* merged = ConstantInstr::New(String::New(lhs_str->GetValue() + rhs_str->GetValue()));
            GetOwner()->ReplaceAllUsesWith(bin, merged);
            GetOwner()->Replace(bin, merged);  // <--- Remove the two Instruction::Link lines right above this!
            changed = true;
            any_changed = true;
          }
          // Case B: Identity elimination ("" + X -> X, or X + "" -> X when X is known String)
          else if (lhs_str && lhs_str->GetValue().empty() && rhs) {
            GetOwner()->ReplaceAllUsesWith(bin, rhs);
            Instruction::Unlink(bin);
            changed = true;
            any_changed = true;
          } else if (rhs_str && rhs_str->GetValue().empty() && lhs) {
            GetOwner()->ReplaceAllUsesWith(bin, lhs);
            Instruction::Unlink(bin);
            changed = true;
            any_changed = true;
          }
          // Case C: Re-associate ((X + C1) + C2) -> (X + (C1 + C2)) when C1 and C2 are String constants
          else if (rhs_str) {
            if (const auto lhs_bin = lhs ? lhs->AsBinaryOp() : nullptr; lhs_bin && lhs_bin->GetOp() == BinaryOp::kAdd) {
              Definition* inner_lhs = lhs_bin->GetInputAt(0)->GetDefinition();
              Definition* inner_rhs = lhs_bin->GetInputAt(1)->GetDefinition();
              if (String* c1 = AsStringConstant(inner_rhs)) {
                auto* merged_c = ConstantInstr::New(String::New(c1->GetValue() + rhs_str->GetValue()));
                auto* new_add = BinaryOpInstr::New(BinaryOp::kAdd, Value::New(inner_lhs), Value::New(merged_c));

                Instruction* prev = bin->GetPrevious();
                GetOwner()->ReplaceAllUsesWith(bin, new_add);
                Instruction::Unlink(bin);  // Unlink `bin` FIRST!
                Instruction::Link(prev, merged_c);
                Instruction::Link(merged_c, new_add);
                Instruction::Link(new_add, next);
                changed = true;
                any_changed = true;
              }
            }
          }
        }

        instr = next;
      }
    }

    if (changed) {
      RunPass<DedupeConstants>(GetOwner());
      RunPass<DeadCodeElimination>(GetOwner());
    }
  }

  return any_changed;
}
}  // namespace kura
