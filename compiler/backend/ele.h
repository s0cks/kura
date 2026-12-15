#ifndef KURA_ELE_H
#define KURA_ELE_H

#include "compiler/backend/pass.h"

namespace kura {
DECLARE_SIMPLE_PASS_TYPE(EmptyLoopElimination);
static_assert(IsPass<EmptyLoopElimination>);
}  // namespace kura

#endif  // KURA_ELE_H
