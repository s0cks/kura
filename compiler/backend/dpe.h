#ifndef KURA_DPE_H
#define KURA_DPE_H

#include "compiler/backend/pass.h"

namespace kura {
DECLARE_SIMPLE_PASS_TYPE(DeadPaintElimination);
static_assert(IsPass<DeadPaintElimination>);
}  // namespace kura

#endif  // KURA_DPE_H
