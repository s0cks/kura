#ifndef KURA_DBE_H
#define KURA_DBE_H

#include "compiler/backend/pass.h"

namespace kura {
DECLARE_SIMPLE_PASS_TYPE(DeadBranchFolder);
static_assert(IsPass<DeadBranchFolder>);
}  // namespace kura

#endif  // KURA_DBE_H
