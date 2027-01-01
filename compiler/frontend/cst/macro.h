#ifndef KURA_MACRO_H
#define KURA_MACRO_H

#include "compiler/frontend/cst/token.h"
#include "compiler/frontend/span.h"

namespace kura {

#define FOR_EACH_FRAGMENT_KIND(V) \
  V(Ident)                        \
  V(Expr)                         \
  V(Type)                         \
  V(Stmt)                         \
  V(Block)                        \
  V(Pattern)                      \
  V(Literal)                      \
  V(Token)

// clang-format off
enum class FragmentKind {
#define K(Name) k##Name,
  FOR_EACH_FRAGMENT_KIND(K)
#undef K
  kTotalNumberOfKinds,
};
// clang-format on

static inline auto ToString(const FragmentKind& rhs) -> std::string_view {
  switch (rhs) {
#define TO_STRING(Name)       \
  case FragmentKind::k##Name: \
    return #Name;

    FOR_EACH_FRAGMENT_KIND(TO_STRING)
#undef TO_STRING
    default:
      return "Unknown FragmentKind";
  }
}

static inline auto operator<<(std::ostream& stream, const FragmentKind& rhs) -> std::ostream& {
  return stream << ToString(rhs);
}

struct TokenTree {
  enum Kind {
    kToken,
    kDelimited,
  };

  Kind kind = kToken;
  cst::Token token{};
  cst::Token::Kind open_delim = cst::Token::kInvalid;
  std::vector<TokenTree> children{};
  Span span{};
};

struct MacroPattern {
  enum Kind {
    kLiteral,
    kCapture,
    kDelimited,
    kRepeat,
    kOptional,
  };

  Kind kind = kLiteral;
  cst::Token literal{};
  std::string name{};
  FragmentKind fragment_kind = FragmentKind::kToken;
  cst::Token::Kind open_delim = cst::Token::kInvalid;
  std::vector<MacroPattern> subpatterns{};
  std::optional<cst::Token> separator{};
  bool allow_zero = true;
  Span span{};
};

struct MacroArm {
  std::vector<MacroPattern> patterns{};
  std::vector<TokenTree> body{};
  Span span{};
};
}  // namespace kura

#endif  // KURA_MACRO_H
