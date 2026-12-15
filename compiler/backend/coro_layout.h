#ifndef KURA_CORO_LAYOUT_H
#define KURA_CORO_LAYOUT_H

#include <cstdint>
#include <vector>

#include "compiler/backend/compile_type.h"
#include "compiler/backend/ir.h"

namespace kura {
struct CoroSpillSlot {
  uint32_t slot_index = 0;
  CompileType* type = nullptr;
  bool needs_arc = false;
};

struct CoroStepInfo {
  uint32_t step = 0;
  TargetEntryInstr* resume_block = nullptr;
  ResumeValueInstr* resume_value = nullptr;
  std::vector<uint32_t> live_arc_slots{};  // Released by `foo_drop` if cancelled at `step`
  std::vector<Value*> active_defers{};     // Run in reverse order by `foo_drop` if cancelled at `step`
};

struct CoroLayout {
  std::vector<CoroSpillSlot> slots{};
  std::vector<CoroStepInfo> steps{};
};
}  // namespace kura

#endif  // KURA_CORO_LAYOUT_H
