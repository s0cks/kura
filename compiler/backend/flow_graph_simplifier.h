#ifndef KURA_FLOW_GRAPH_SIMPLIFIER_H
#define KURA_FLOW_GRAPH_SIMPLIFIER_H

namespace kura {

class FlowGraph;
class FlowGraphSimplifier {
 private:
  FlowGraph* owner_;

 public:
  explicit FlowGraphSimplifier(FlowGraph* owner) :
    owner_(owner) {}
  ~FlowGraphSimplifier() = default;

  auto GetOwner() const -> FlowGraph* {
    return owner_;
  }

  auto Run() -> bool;

 public:
  static inline auto Execute(FlowGraph* rhs) -> bool {
    FlowGraphSimplifier simplifier(rhs);
    return simplifier.Run();
  }
};
}  // namespace kura

#endif  // KURA_FLOW_GRAPH_SIMPLIFIER_H
