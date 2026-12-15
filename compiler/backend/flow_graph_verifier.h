#ifndef KURA_FLOW_GRAPH_VERIFIER_H
#define KURA_FLOW_GRAPH_VERIFIER_H

#include <string>

namespace kura {

class FlowGraph;
class FlowGraphVerifier {
 private:
  const FlowGraph* owner_;
  std::string error_{};

 public:
  explicit FlowGraphVerifier(const FlowGraph* owner) :
    owner_(owner) {}
  ~FlowGraphVerifier() = default;

  auto GetOwner() const -> const FlowGraph* {
    return owner_;
  }

  auto GetError() const -> const std::string_view {
    return error_;
  }

  auto HasError() const -> bool {
    return !error_.empty();
  }

  auto Run() -> bool;

 public:
  static inline auto Execute(const FlowGraph* rhs, std::string* error) -> bool {
    FlowGraphVerifier verifier(rhs);
    const auto status = verifier.Run();
    if (!status && verifier.HasError())
      (*error) = verifier.GetError();
    return status;
  }
};

}  // namespace kura

#endif  // KURA_FLOW_GRAPH_VERIFIER_H
