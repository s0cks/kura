#ifndef KURA_CSE_H
#define KURA_CSE_H

#include "compiler/backend/pass.h"

namespace kura {
DECLARE_SIMPLE_PASS_TYPE(CommonSubexpressionElimination);
static_assert(IsPass<CommonSubexpressionElimination>);
}  // namespace kura

#endif  // KURA_CSE_H
