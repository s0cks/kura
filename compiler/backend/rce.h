#ifndef KURA_RCE_H
#define KURA_RCE_H

#include "compiler/backend/pass.h"

namespace kura {
DECLARE_SIMPLE_PASS_TYPE(RedundantClipElimination);
static_assert(IsPass<RedundantClipElimination>);
}  // namespace kura

#endif  // KURA_RCE_H
