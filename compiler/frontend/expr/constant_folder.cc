#include "compiler/frontend/expr/constant_folder.h"

#include "compiler/frontend/expr/expr.h"
#include "heap/color_model.h"
#include "heap/color_storage.h"
#include "heap/objects.h"
#include "runtime/color.h"

namespace kura::expr {
void ConstantFolder::Bind(const LocalVariable* local, Constant rhs) {
  constants_[local] = std::move(rhs);
}

void ConstantFolder::Erase(const LocalVariable* rhs) {
  constants_.erase(rhs);
}

auto ConstantFolder::Fold(Expr* expr) const -> std::optional<Constant> {
  if (expr == nullptr)
    return std::nullopt;

  Constant result{};
  if (expr->IsLiteral()) {
    auto* value = expr->AsLiteral()->GetValue();
    if (const auto* b = dynamic_cast<Bool*>(value)) {
      result.kind = Constant::kBool;
      result.boolean = b->GetValue();
    } else if (const auto* i = dynamic_cast<Int*>(value)) {
      result.kind = Constant::kInt;
      result.integer = i->GetValue();
    } else if (const auto* f = dynamic_cast<Float*>(value)) {
      result.kind = Constant::kFloat;
      result.real = f->GetValue();
    } else if (const auto* str = dynamic_cast<String*>(value)) {
      result.kind = Constant::kString;
      result.text = str->GetValue();
    } else if (const auto* pct = dynamic_cast<Pct*>(value)) {
      result.kind = Constant::kPct;
      result.real = pct->GetValue();
#define DEFINE_COLOR_LIT(Name)                           \
  }                                                      \
  else if (const auto* c = dynamic_cast<Name*>(value)) { \
    result.kind = Constant::kColor;                      \
    result.color_model = ColorModel::k##Name;            \
    result.color = c->GetStorage();
      FOR_EACH_COLOR_MODEL(DEFINE_COLOR_LIT)
#undef DEFINE_COLOR_LIT
    } else {
      return std::nullopt;
    }

    return result;
  }

  if (expr->IsLoadLocal()) {
    const auto found = constants_.find(expr->AsLoadLocal()->GetLocal());
    if (found == constants_.end())
      return std::nullopt;

    return found->second;
  }

  if (const auto* prop = expr->AsGetProperty()) {
    const auto& name = prop->GetProperty()->GetPropertyName()->GetValue();
    if (const auto* lit = prop->GetInstance()->AsLiteral()) {
      if (const auto* v2 = dynamic_cast<Vec2*>(lit->GetValue())) {
        if (name == "x") {
          result.kind = Constant::kFloat;
          result.real = v2->GetValue().x;
          return result;
        }

        if (name == "y") {
          result.kind = Constant::kFloat;
          result.real = v2->GetValue().y;
          return result;
        }
      } else if (const auto* v3 = dynamic_cast<Vec3*>(lit->GetValue())) {
        if (name == "x") {
          result.kind = Constant::kFloat;
          result.real = v3->GetValue().x;
          return result;
        }

        if (name == "y") {
          result.kind = Constant::kFloat;
          result.real = v3->GetValue().y;
          return result;
        }

        if (name == "z") {
          result.kind = Constant::kFloat;
          result.real = v3->GetValue().z;
          return result;
        }
      } else if (const auto* r = dynamic_cast<Rect*>(lit->GetValue())) {
        if (name == "x") {
          result.kind = Constant::kFloat;
          result.real = r->GetValue().x;
          return result;
        }

        if (name == "y") {
          result.kind = Constant::kFloat;
          result.real = r->GetValue().y;
          return result;
        }

        if (name == "w" || name == "width") {
          result.kind = Constant::kFloat;
          result.real = r->GetValue().width;
          return result;
        }

        if (name == "h" || name == "height") {
          result.kind = Constant::kFloat;
          result.real = r->GetValue().height;
          return result;
        }
      }
    }

    if (const auto obj = Fold(prop->GetInstance()); obj && obj->kind == Constant::kColor) {
      result.kind = Constant::kFloat;
      if (name == "a" || name == "alpha") {
        result.real = obj->color.a;
        return result;
      }

      if (obj->color_model == ColorModel::kRgbaColor || obj->color_model == ColorModel::kSrgbaColor) {
        if (name == "r" || name == "red") {
          result.real = obj->color.c0;
          return result;
        }

        if (name == "g" || name == "green") {
          result.real = obj->color.c1;
          return result;
        }

        if (name == "b" || name == "blue") {
          result.real = obj->color.c2;
          return result;
        }
      } else if (obj->color_model == ColorModel::kHslaColor) {
        if (name == "h" || name == "hue") {
          result.real = obj->color.c0;
          return result;
        }

        if (name == "s" || name == "saturation") {
          result.real = obj->color.c1;
          return result;
        }

        if (name == "l" || name == "lightness") {
          result.real = obj->color.c2;
          return result;
        }
      } else if (obj->color_model == ColorModel::kHsbaColor) {
        if (name == "h" || name == "hue") {
          result.real = obj->color.c0;
          return result;
        }

        if (name == "s" || name == "saturation") {
          result.real = obj->color.c1;
          return result;
        }

        if (name == "v" || name == "value" || name == "b" || name == "brightness") {
          result.real = obj->color.c2;
          return result;
        }
      }
    }
  }

  if (const auto* nc = expr->AsNewColor()) {
    const auto normalize = [&](Expr* comp, const int lane) -> std::optional<float> {
      const auto val = Fold(comp);
      if (!val)
        return std::nullopt;

      if (val->kind == Constant::kPct && !(lane == 0 && nc->GetModel() != ColorModel::kRgbaColor))
        return static_cast<float>(val->real / 100.0);

      if (val->kind == Constant::kInt) {
        if (nc->GetModel() == ColorModel::kRgbaColor && lane < 3)
          return static_cast<float>(static_cast<double>(val->integer) / 255.0);

        return static_cast<float>(val->integer);
      }

      if (val->kind == Constant::kFloat)
        return static_cast<float>(val->real);

      return std::nullopt;
    };

    const auto c0 = normalize(nc->GetC0(), 0);
    const auto c1 = normalize(nc->GetC1(), 1);
    const auto c2 = normalize(nc->GetC2(), 2);
    const auto a = normalize(nc->GetAlpha(), 3);
    if (!c0 || !c1 || !c2 || !a)
      return std::nullopt;

    result.kind = Constant::kColor;
    result.color_model = nc->GetModel();
    result.color = ColorStorage{*c0, *c1, *c2, *a};
    return result;
  }

  if (const auto* cc = expr->AsCastColor()) {
    const auto src = Fold(cc->GetValue());
    if (!src || src->kind != Constant::kColor)
      return std::nullopt;

    result.kind = Constant::kColor;
    result.color_model = cc->GetTarget();
    result.color = FoldColorConvert(src->color, src->color_model, cc->GetTarget());
    return result;
  }

  const auto numeric = [](const Constant& c) {
    return c.kind == Constant::kInt || c.kind == Constant::kFloat;
  };

  const auto as_real = [](const Constant& c) {
    return c.kind == Constant::kInt ? static_cast<double>(c.integer) : c.real;
  };

  if (expr->IsUnary()) {
    const auto* unary = expr->AsUnary();
    const auto operand = Fold(unary->GetValue());
    if (!operand)
      return std::nullopt;

    if (unary->IsBang() && operand->kind == Constant::kBool) {
      result.kind = Constant::kBool;
      result.boolean = !operand->boolean;
      return result;
    }

    if (unary->IsMinus() && numeric(*operand)) {
      result = *operand;
      result.integer = -result.integer;
      result.real = -result.real;
      return result;
    }

    if (unary->IsPlus() && numeric(*operand))
      return operand;

    return std::nullopt;
  }

  if (expr->IsBinary()) {
    const auto* binary = expr->AsBinary();
    const auto lhs = Fold(binary->GetLeft());
    if (lhs && lhs->kind == Constant::kBool) {
      if (binary->IsBinaryOr() && lhs->boolean)
        return Constant{.kind = Constant::kBool, .boolean = true};

      if (binary->IsBinaryAnd() && !lhs->boolean)
        return Constant{.kind = Constant::kBool, .boolean = false};
    }

    const auto rhs = Fold(binary->GetRight());
    if (!lhs || !rhs)
      return std::nullopt;

    if (lhs->kind == Constant::kBool && rhs->kind == Constant::kBool) {
      result.kind = Constant::kBool;
      if (binary->IsBinaryAnd())
        result.boolean = lhs->boolean && rhs->boolean;
      else if (binary->IsBinaryOr())
        result.boolean = lhs->boolean || rhs->boolean;
      else if (binary->IsImplies())
        result.boolean = !lhs->boolean || rhs->boolean;
      else if (binary->IsEq())
        result.boolean = lhs->boolean == rhs->boolean;
      else if (binary->IsNeq())
        result.boolean = lhs->boolean != rhs->boolean;
      else
        return std::nullopt;

      return result;
    }

    if (lhs->kind == Constant::kColor && rhs->kind == Constant::kColor) {
      const bool same = lhs->color_model == rhs->color_model && lhs->color.c0 == rhs->color.c0 &&
                        lhs->color.c1 == rhs->color.c1 && lhs->color.c2 == rhs->color.c2 &&
                        lhs->color.a == rhs->color.a;
      result.kind = Constant::kBool;
      if (binary->IsEq())
        result.boolean = same;
      else if (binary->IsNeq())
        result.boolean = !same;
      else
        return std::nullopt;

      return result;
    }

    if (lhs->kind == Constant::kString && rhs->kind == Constant::kString) {
      result.kind = Constant::kBool;
      if (binary->IsEq())
        result.boolean = lhs->text == rhs->text;
      else if (binary->IsNeq())
        result.boolean = lhs->text != rhs->text;
      else
        return std::nullopt;

      return result;
    }

    if (!numeric(*lhs) || !numeric(*rhs))
      return std::nullopt;

    const auto both_int = lhs->kind == Constant::kInt && rhs->kind == Constant::kInt;
    const auto l = as_real(*lhs);
    const auto r = as_real(*rhs);
    const auto compare = [&](const bool value) {
      result.kind = Constant::kBool;
      result.boolean = value;
      return result;
    };
    if (binary->IsEq())
      return compare(both_int ? lhs->integer == rhs->integer : l == r);

    if (binary->IsNeq())
      return compare(both_int ? lhs->integer != rhs->integer : l != r);

    if (binary->IsLessThan())
      return compare(both_int ? lhs->integer < rhs->integer : l < r);

    if (binary->IsLessThanEqual())
      return compare(both_int ? lhs->integer <= rhs->integer : l <= r);

    if (binary->IsGreaterThan())
      return compare(both_int ? lhs->integer > rhs->integer : l > r);

    if (binary->IsGreaterThanEqual())
      return compare(both_int ? lhs->integer >= rhs->integer : l >= r);

    if (both_int) {
      result.kind = Constant::kInt;
      if (binary->IsAdd())
        result.integer = lhs->integer + rhs->integer;
      else if (binary->IsSubtract())
        result.integer = lhs->integer - rhs->integer;
      else if (binary->IsMultiply())
        result.integer = lhs->integer * rhs->integer;
      else if (binary->IsDivide() && rhs->integer != 0)
        result.integer = lhs->integer / rhs->integer;
      else if (binary->IsModulus() && rhs->integer != 0)
        result.integer = lhs->integer % rhs->integer;
      else
        return std::nullopt;

      return result;
    }

    result.kind = Constant::kFloat;
    if (binary->IsAdd())
      result.real = l + r;
    else if (binary->IsSubtract())
      result.real = l - r;
    else if (binary->IsMultiply())
      result.real = l * r;
    else if (binary->IsDivide() && r != 0.0)
      result.real = l / r;
    else
      return std::nullopt;

    return result;
  }

  return std::nullopt;
}
}  // namespace kura::expr
