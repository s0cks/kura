#ifndef KURA_DIAGNOSTIC_SEVERITY_H
#define KURA_DIAGNOSTIC_SEVERITY_H

#include <concepts>
#include <cstdint>
#include <ostream>
#include <rang.hpp>
#include <string_view>

namespace kura {
#define FOR_EACH_SEVERITY_LEVEL(V) \
  V(Debug)                         \
  V(Note)                          \
  V(Style)                         \
  V(Warn)                          \
  V(Error)

enum Severity : uint8_t {
#define DEFINE_KIND(Name) k##Name,
  FOR_EACH_SEVERITY_LEVEL(DEFINE_KIND)
#undef DEFINE_KIND
};

static inline auto ToString(const Severity& rhs) -> std::string_view {
  switch (rhs) {
#define DEFINE_TOSTRING(Name) \
  case Severity::k##Name:     \
    return #Name;

    FOR_EACH_SEVERITY_LEVEL(DEFINE_TOSTRING)
#undef DEFINE_TOSTRING
    default:
      return "Unknown";
  }
}

template <typename Stream>
static inline auto Paint(const Severity severity, Stream& stream, std::string_view rhs, const bool bold = true)
    -> Stream& {
  if (bold)
    stream << rang::style::bold;

  switch (severity) {
    case Severity::kDebug:
      stream << rang::fg::blue;
      break;
    case Severity::kNote:
      stream << rang::fg::gray;
      break;
    case Severity::kStyle:
      stream << rang::fg::cyan;
      break;
    case Severity::kWarn:
      stream << rang::fg::yellow;
      break;
    case Severity::kError:
      stream << rang::fg::red;
      break;
  }

  stream << rhs;
  return stream << rang::style::reset << rang::fg::reset;
}

template <const Severity S, typename Stream>
static inline auto Paint(Stream& stream, std::string_view rhs, const bool bold = true) -> Stream& {
  if (bold)
    stream << rang::style::bold;

  switch (S) {
    case Severity::kDebug:
      stream << rang::fg::blue;
      break;
    case Severity::kNote:
      stream << rang::fg::gray;
      break;
    case Severity::kStyle:
      stream << rang::fg::cyan;
      break;
    case Severity::kWarn:
      stream << rang::fg::yellow;
      break;
    case Severity::kError:
      stream << rang::fg::red;
      break;
  }

  stream << rhs;
  return stream << rang::style::reset << rang::fg::reset;
}

static inline auto operator<<(std::ostream& stream, const Severity& rhs) -> std::ostream& {
  return stream << ToString(rhs);
}

}  // namespace kura

#endif  // KURA_DIAGNOSTIC_SEVERITY_H
