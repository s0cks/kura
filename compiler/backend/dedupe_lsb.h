#ifndef KURA_DEDUPE_LSB_H
#define KURA_DEDUPE_LSB_H

#include "compiler/backend/pass.h"

namespace kura {
DECLARE_SIMPLE_PASS_TYPE(DedupeLayoutSlotBegin);
static_assert(IsPass<DedupeLayoutSlotBegin>);
}  // namespace kura

#endif  // KURA_DEDUPE_LSB_H
