#ifndef KURA_CORO_H
#define KURA_CORO_H

#include "compiler/backend/flow_graph.h"
#include "compiler/backend/pass.h"

namespace kura {
class CoroLayout;
class CoroLayoutBuilder : Pass {
 private:
  CoroLayout result_{};

 public:
  explicit CoroLayoutBuilder(FlowGraph* owner) :
    kura::Pass(owner) {}
  ~CoroLayoutBuilder() = default;

  auto GetResult() const -> const CoroLayout& {
    return result_;
  }

  DECLARE_PASS_TYPE(CoroLayoutBuilder);
};
static_assert(IsPass<CoroLayoutBuilder>);
}  // namespace kura

#endif  // KURA_CORO_H
