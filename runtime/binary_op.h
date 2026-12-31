#ifndef KURA_BINARY_OP_H
#define KURA_BINARY_OP_H

#include <ostream>
#include <string_view>

#include "runtime/pipe.h"

namespace kura {
#define FOR_EACH_BINARY_OP(V) \
  V(Add)                      \
  V(Sub)                      \
  V(Mul)                      \
  V(Div)                      \
  V(Lt)                       \
  V(Le)                       \
  V(Gt)                       \
  V(Ge)                       \
  V(Eq)                       \
  V(Neq)                      \
  V(And)                      \
  V(Or)                       \
  V(Mod)                      \
  V(Pipe)                     \
  V(Coalesce)                 \
  V(Compose)                  \
  V(ComposeBack)              \
  V(ComposeOk)                \
  V(ComposeOkBack)            \
  V(ComposeErr)               \
  V(ComposeErrBack)           \
  V(Implies)                  \
  V(Intersect)

// clang-format off
enum class BinaryOp : uint8_t {
#define OP(Name) k##Name,
  FOR_EACH_BINARY_OP(OP)

#undef OP 
  kTotalNumberOfOps,
};
// clang-format on

static inline auto ToGlyph(const BinaryOp& rhs) -> std::string_view {
  switch (rhs) {
    case BinaryOp::kAdd:
      return "+";
    case BinaryOp::kSub:
      return "-";
    case BinaryOp::kMul:
      return "*";
    case BinaryOp::kDiv:
      return "/";
    case BinaryOp::kLt:
      return "<";
    case BinaryOp::kLe:
      return "<=";
    case BinaryOp::kGt:
      return ">";
    case BinaryOp::kGe:
      return ">=";
    case BinaryOp::kEq:
      return "==";
    case BinaryOp::kNeq:
      return "!=";
    case BinaryOp::kAnd:
      return "&&";
    case BinaryOp::kOr:
      return "||";
    case BinaryOp::kMod:
      return "%";
    case BinaryOp::kCoalesce:
      return "??";
    case BinaryOp::kCompose:
      return ">>";
    case BinaryOp::kComposeBack:
      return "<<";
    default:
      return "?";
  }
}

static inline constexpr auto IsComposeOp(const BinaryOp& rhs) -> bool {
  return rhs == BinaryOp::kCompose || rhs == BinaryOp::kComposeBack || rhs == BinaryOp::kComposeOk ||
         rhs == BinaryOp::kComposeOkBack || rhs == BinaryOp::kComposeErr || rhs == BinaryOp::kComposeErrBack;
}

static inline constexpr auto IsForwardOp(const BinaryOp& rhs) -> bool {
  return rhs == BinaryOp::kCompose || rhs == BinaryOp::kComposeOk || rhs == BinaryOp::kComposeErr;
}

static inline constexpr auto ToPipeMode(const BinaryOp& rhs) -> PipeMode {
  if (rhs == BinaryOp::kComposeOk || rhs == BinaryOp::kComposeOkBack)
    return PipeMode::kOk;
  else if (rhs == BinaryOp::kComposeErr || rhs == BinaryOp::kComposeErrBack)
    return PipeMode::kErr;

  return PipeMode::kPlain;
}

static inline auto ToString(const BinaryOp rhs) -> std::string_view {
  switch (rhs) {
#define TO_STRING(Name)   \
  case BinaryOp::k##Name: \
    return #Name;

    FOR_EACH_BINARY_OP(TO_STRING)
#undef TO_STRING
    default:
      return "Unknown BinaryOp";
  }
}

static inline auto operator<<(std::ostream& stream, const BinaryOp rhs) -> std::ostream& {
  return stream << ToString(rhs);
}
}  // namespace kura

#endif  // KURA_BINARY_OP_H
