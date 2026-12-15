#ifndef KURA_DEDUPE_CONSTANTS_H
#define KURA_DEDUPE_CONSTANTS_H

#include "compiler/backend/pass.h"

namespace kura {
DECLARE_SIMPLE_PASS_TYPE(DedupeConstants);
static_assert(IsPass<DedupeConstants>);
}  // namespace kura

#endif  // KURA_DEDUPE_CONSTANTS_H
