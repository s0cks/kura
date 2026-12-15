#include "compiler/backend/flow_graph_optimizer.h"

#include "compiler/backend/constant_folding.h"
#include "compiler/backend/cse.h"
#include "compiler/backend/dbe.h"
#include "compiler/backend/dce.h"
#include "compiler/backend/dedupe_constants.h"
#include "compiler/backend/dedupe_lsb.h"
#include "compiler/backend/dpe.h"
#include "compiler/backend/ele.h"
#include "compiler/backend/flow_graph.h"
#include "compiler/backend/pass.h"
#include "compiler/backend/rce.h"

namespace kura {
auto FlowGraphOptimizer::Run() -> bool {
  RunPass<DedupeConstants>(GetOwner());
  RunPass<ConstantStringFolder>(GetOwner());
  RunPass<DeadPaintElimination>(GetOwner());

  bool changed = true;
  while (changed) {
    changed = false;
    if (RunPass<DeadBranchFolder>(GetOwner())) {
      GetOwner()->RebuildCFG();
      changed = true;
    }

    if (GetOwner()->SimplifyCFG()) {
      GetOwner()->RebuildCFG();
      changed = true;
    }

    if (RunPass<CommonSubexpressionElimination>(GetOwner()))
      changed = true;
    if (RunPass<RedundantClipElimination>(GetOwner()))
      changed = true;
    if (RunPass<DedupeLayoutSlotBegin>(GetOwner()))
      changed = true;
    if (RunPass<DeadCodeElimination>(GetOwner()))
      changed = true;

    if (RunPass<EmptyLoopElimination>(GetOwner())) {
      GetOwner()->RebuildCFG();
      changed = true;
    }
  }

  return true;
}
}  // namespace kura
