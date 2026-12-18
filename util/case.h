#ifndef KURA_UTIL_CASE_H
#define KURA_UTIL_CASE_H

#include <cctype>
#include <string>
#include <string_view>

namespace kura {
static inline auto PascalToKebab(std::string_view name) -> std::string {
  std::string out;
  for (size_t i = 0; i < name.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(name[i]);
    if (std::isupper(c)) {
      if (i > 0 && std::islower(static_cast<unsigned char>(name[i - 1])))
        out.push_back('-');

      out.push_back(static_cast<char>(std::tolower(c)));
    } else {
      out.push_back(static_cast<char>(c));
    }
  }

  return out;
}

}  // namespace kura

#endif  // KURA_UTIL_CASE_H
