#ifndef KURA_TEXT_EDIT_H
#define KURA_TEXT_EDIT_H

#include <cstdint>

#include "compiler/frontend/span.h"

namespace kura {
struct TextEdit {
  enum class Kind : uint8_t {
    kFix,
    kSuppress,
  };

  Kind kind = Kind::kFix;
  Span span;
  std::string replacement;
  std::string title{};
};
}  // namespace kura

#endif  // KURA_TEXT_EDIT_H
