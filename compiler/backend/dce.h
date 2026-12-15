#ifndef KURA_DCE_H
#define KURA_DCE_H

#include "compiler/backend/pass.h"

namespace kura {
DECLARE_SIMPLE_PASS_TYPE(DeadCodeElimination);
static_assert(IsPass<DeadCodeElimination>);
}  // namespace kura

#endif  // KURA_DCE_H
