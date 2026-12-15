#ifndef KURA_COW_H
#define KURA_COW_H

#include "backend/pass.h"

namespace kura {
DECLARE_SIMPLE_PASS_TYPE(CopyOnWriteOptimizer);
static_assert(IsPass<CopyOnWriteOptimizer>);
}  // namespace kura

#endif  // KURA_COW_H
