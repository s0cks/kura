#ifndef KURA_FLOW_GRAPH_OPTIMIZER_H
#define KURA_FLOW_GRAPH_OPTIMIZER_H

namespace kura {
class FlowGraph;
class FlowGraphOptimizer {
 private:
  FlowGraph* owner_;

 public:
  explicit FlowGraphOptimizer(FlowGraph* owner) :
    owner_(owner) {}
  ~FlowGraphOptimizer() = default;

  auto GetOwner() const -> FlowGraph* {
    return owner_;
  }

  auto Run() -> bool;

 public:
  static inline auto Optimize(FlowGraph* rhs) -> bool {
    FlowGraphOptimizer optimizer(rhs);
    return optimizer.Run();
  }
};
}  // namespace kura

#endif  // KURA_FLOW_GRAPH_OPTIMIZER_H
