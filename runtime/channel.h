#ifndef KURA_CHANNEL_H
#define KURA_CHANNEL_H

#include <iostream>
#include <string_view>

namespace kura {

#define FOR_EACH_CHAN_DIR(V) \
  V(Both)                    \
  V(Send)                    \
  V(Recv)

// clang-format off
enum class ChanDir {
#define DEFINE_DIR(Name) k##Name,

  FOR_EACH_CHAN_DIR(DEFINE_DIR)
#undef DEFINE_DIR
  kTotalNumberOfChanDirections,
  kDefault = kBoth,
};
// clang-format on

static inline auto ToString(const ChanDir rhs) -> std::string_view {
  switch (rhs) {
#define TO_STRING(Name)  \
  case ChanDir::k##Name: \
    return #Name;

    FOR_EACH_CHAN_DIR(TO_STRING)
#undef TO_STRING
    default:
      return "Unknown ChanDir";
  }
}

static inline auto operator<<(std::ostream& stream, const ChanDir& rhs) -> std::ostream& {
  return stream << ToString(rhs);
}

}  // namespace kura

#endif  // KURA_CHANNEL_H
