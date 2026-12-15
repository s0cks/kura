#ifndef KURA_CONSTANT_FOLDING_H
#define KURA_CONSTANT_FOLDING_H

#include "compiler/backend/pass.h"

namespace kura {
DECLARE_SIMPLE_PASS_TYPE(ConstantStringFolder);
static_assert(IsPass<ConstantStringFolder>);
}  // namespace kura

#endif  // KURA_CONSTANT_FOLDING_H
