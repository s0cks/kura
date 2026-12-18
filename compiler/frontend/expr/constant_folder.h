#ifndef KURA_CONSTANT_FOLDER_H
#define KURA_CONSTANT_FOLDER_H

#include <cstdint>
#include <string>
#include <unordered_map>

#include "heap/color_storage.h"
#include "runtime/local_scope.h"

namespace kura::expr {
struct Constant {
  enum Kind { kBool, kInt, kFloat, kPct, kString, kColor };
  Kind kind = kBool;
  bool boolean = false;
  int64_t integer = 0;
  double real = 0.0;
  std::string text{};
  ColorModel color_model = ColorModel::kRgbaColor;
  ColorStorage color{};
};

class Expr;
class ExprBuilder;
class ConstantFolder {
 private:
  ExprBuilder* owner_;
  std::unordered_map<const LocalVariable*, Constant> constants_{};

 public:
  ConstantFolder(ExprBuilder* owner) :
    owner_(owner) {}
  ~ConstantFolder() = default;

  void Erase(const LocalVariable* rhs);
  void Bind(const LocalVariable* local, Constant rhs);
  auto Fold(Expr* expr) const -> std::optional<Constant>;
};
}  // namespace kura::expr

#endif  // KURA_CONSTANT_FOLDER_H
