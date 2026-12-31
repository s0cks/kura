#ifndef KURA_PIPE_H
#define KURA_PIPE_H

#include <cstdint>
#include <string_view>

namespace kura {
#define FOR_EACH_PIPE_MODE(V) \
  V(Plain)                    \
  V(Ok)                       \
  V(Err)

// clang-format off
enum class PipeMode : uint8_t  {
#define MODE(Name) k##Name,
  FOR_EACH_PIPE_MODE(MODE)

#undef MODE
  kTotalNumberOfPipeModes,
  kDefault = kPlain,
};
// clang-format on

static inline auto ToString(const PipeMode rhs) -> std::string_view {
  switch (rhs) {
#define TO_STRING(Name)   \
  case PipeMode::k##Name: \
    return #Name;

    FOR_EACH_PIPE_MODE(TO_STRING)
#undef TO_STRING
    default:
      return "Unknown Pipe Mode";
  }
}

static inline auto operator<<(std::ostream& stream, const PipeMode& rhs) -> std::ostream& {
  return stream << ToString(rhs);
}

template <typename T>
concept HasPipeMode = requires(T value) {
  { value.mode } -> std::convertible_to<PipeMode>;
};

#define DEFINE_MODE_CHECK(Name)                             \
  template <HasPipeMode P>                                  \
  static inline auto Is##Name##Pipe(const P& rhs) -> bool { \
    return rhs.mode == PipeMode::k##Name;                   \
  }

FOR_EACH_PIPE_MODE(DEFINE_MODE_CHECK)
#undef DEFINE_MODE_CHECK

#define FOR_EACH_STREAM_OP(V) \
  V(Forward)                  \
  V(Backward)                 \
  V(ForwardOk)                \
  V(BackwardOk)               \
  V(ForwardErr)               \
  V(BackwardErr)              \
  V(Spill)                    \
  V(SpillBack)

// clang-format off
enum class StreamPipeOp : uint8_t {
#define OP(Name) k##Name,
  FOR_EACH_STREAM_OP(OP)
#undef OP
  kTotalNumberOfOps,
  kDefault = kForward,
};
// clang-format on

static inline auto ToString(const StreamPipeOp& rhs) -> std::string_view {
  switch (rhs) {
#define TO_STRING(Name)       \
  case StreamPipeOp::k##Name: \
    return #Name;

    FOR_EACH_STREAM_OP(TO_STRING)
#undef TO_STRING
    default:
      return "Unknown StreamPipeOp";
  }
}

static inline auto operator<<(std::ostream& stream, const StreamPipeOp& rhs) -> std::ostream& {
  return stream << ToString(rhs);
}

static inline constexpr auto IsBackward(const StreamPipeOp& rhs) -> bool {
  return rhs == StreamPipeOp::kBackward || rhs == StreamPipeOp::kBackwardOk || rhs == StreamPipeOp::kBackwardErr ||
         rhs == StreamPipeOp::kSpillBack;
}

static inline constexpr auto IsSpill(const StreamPipeOp& rhs) -> bool {
  return rhs == StreamPipeOp::kSpill || rhs == StreamPipeOp::kSpillBack;
}

static inline constexpr auto ToPipeMode(const StreamPipeOp& rhs) -> PipeMode {
  switch (rhs) {
    case StreamPipeOp::kForwardOk:
    case StreamPipeOp::kBackwardOk:
      return PipeMode::kOk;
    case StreamPipeOp::kForwardErr:
    case StreamPipeOp::kBackwardErr:
      return PipeMode::kErr;
    default:
      return PipeMode::kOk;
  }
}
}  // namespace kura

#endif  // KURA_PIPE_H
