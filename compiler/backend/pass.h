#ifndef KURA_COMPILER_PASS_H
#define KURA_COMPILER_PASS_H

#include <concepts>
#include <string_view>

namespace kura {
#define DECLARE_PASS_TYPE(Name)                                    \
 public:                                                           \
  auto Run() -> bool override;                                     \
  static inline constexpr auto GetPassName() -> std::string_view { \
    return #Name;                                                  \
  }

#define DECLARE_SIMPLE_PASS_TYPE(Name)                   \
  class Name : Pass {                                    \
   public:                                               \
    explicit Name(FlowGraph* owner) :                    \
      Pass(owner) {}                                     \
    ~Name() = default;                                   \
                                                         \
    DECLARE_PASS_TYPE(Name);                             \
                                                         \
   public:                                               \
    static inline auto Execute(FlowGraph* rhs) -> bool { \
      Name cse(rhs);                                     \
      return cse.Run();                                  \
    }                                                    \
  };

#define SIMPLE_PASS_FN(Name) auto Name::Run() -> bool

class FlowGraph;
class Pass {
 protected:
  FlowGraph* owner_;

  explicit Pass(FlowGraph* owner) :
    owner_(owner) {}

 public:
  virtual ~Pass() = default;

  auto GetOwner() const -> FlowGraph* {
    return owner_;
  }

  virtual auto Run() -> bool = 0;
};

template <typename P>
concept IsPass = requires(P pass) {
  { P::GetPassName() } -> std::convertible_to<std::string_view>;
  { pass.Run() } -> std::convertible_to<bool>;
};

template <IsPass P>
static inline auto RunPass(FlowGraph* owner, const bool default_value = true) -> bool {
  if (owner)
    return P::Execute(owner);

  return default_value;
}
}  // namespace kura

#endif  // KURA_COMPILER_PASS_H
