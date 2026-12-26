#ifndef KURA_TEXT_UTIL_H
#define KURA_TEXT_UTIL_H

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace kura::text {
constexpr float kMinSize = 1.0f;
constexpr float kMaxSize = 1024.0f;

static inline auto Lower(const std::string_view value) -> std::string {
  std::string out(value);
  std::transform(out.begin(), out.end(), out.begin(), [](const unsigned char c) {
    return std::tolower(c);
  });
  return out;
}

static inline auto Trim(std::string_view value) -> std::string_view {
  while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())))
    value.remove_prefix(1);

  while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
    value.remove_suffix(1);

  return value;
}

static inline auto SplitFamilies(const std::string_view list) -> std::vector<std::string> {
  std::vector<std::string> out{};
  size_t pos = 0;
  while (pos <= list.size()) {
    const auto end = std::min(list.find(',', pos), list.size());
    auto name = Trim(list.substr(pos, end - pos));
    if (name.size() >= 2 && (name.front() == '"' || name.front() == '\'') && name.back() == name.front())
      name = Trim(name.substr(1, name.size() - 2));
    if (!name.empty())
      out.emplace_back(name);
    pos = end + 1;
  }
  return out;
}

static inline auto IsGeneric(const std::string& rhs) -> bool {
  return rhs == "sans-serif" || rhs == "serif" || rhs == "monospace" || rhs == "system-ui" || rhs == "ui-sans-serif" ||
         rhs == "ui-serif" || rhs == "ui-monospace";
}

static inline auto ClampSize(const float size) -> float {
  return std::isfinite(size) ? std::clamp(size, kMinSize, kMaxSize) : 16.0f;
}
}  // namespace kura::text

#endif  // KURA_TEXT_UTIL_H
