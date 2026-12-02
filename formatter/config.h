#ifndef KURA_FMT_CONFIG_H
#define KURA_FMT_CONFIG_H

#include <iostream>
#include <string>

namespace kura::fmt {
#define FOR_EACH_INDENT_STYLE(V) \
  V(Space)                       \
  V(Tab)

enum IndentStyle {
#define DEFINE_STYLE(Name) k##Name,
  FOR_EACH_INDENT_STYLE(DEFINE_STYLE)
#undef DEFINE_STYLE
};

static inline auto operator<<(std::ostream& stream, const IndentStyle& rhs) -> std::ostream& {
  switch (rhs) {
#define DEFINE_TOSTRING(Name) \
  case IndentStyle::k##Name:  \
    return stream << #Name;

    FOR_EACH_INDENT_STYLE(DEFINE_TOSTRING)
#undef DEFINE_TOSTRING
    default:
      return stream << "Unknown";
  }
}

static inline auto ParseIndentStyle(std::string rhs) -> std::optional<IndentStyle> {
  std::transform(rhs.begin(), rhs.end(), rhs.begin(), [](const char c) {
    return std::tolower(c);
  });

  if (rhs == "tab")
    return IndentStyle::kTab;
  else if (rhs == "space")
    return IndentStyle::kSpace;
  return std::nullopt;
}

struct Config {
  static constexpr const auto kKeyIndentStyle = "indent_style";
  static constexpr const auto kKeyMaxWidth = "max_width";
  static constexpr const auto kKeyIndentSize = "indent_size";
  static constexpr const auto kKeyTypesFirst = "types_first";
  static constexpr const auto kKeyInsertFinalNewline = "insert_final_newline";
  static constexpr const auto kKeyCharset = "charset";

  static constexpr const auto kDefaultIndentStyle = kSpace;
  static constexpr const auto kDefaultMaxWidth = 80;
  static constexpr const auto kDefaultIndentSize = 2;
  static constexpr const auto kDefaultTypesFirst = true;
  static constexpr const auto kDefaultInsertFinalNewline = true;
  static constexpr const auto kDefaultCharset = "utf-8";

  IndentStyle indent_style = kDefaultIndentStyle;
  int max_width = kDefaultMaxWidth;
  int indent_size = kDefaultIndentSize;
  bool types_first = kDefaultTypesFirst;
  bool insert_final_newline = kDefaultInsertFinalNewline;
  std::string charset = kDefaultCharset;

  friend auto operator<<(std::ostream& stream, const Config& rhs) -> std::ostream& {
    stream << "Config{";
    stream << kKeyIndentStyle << "=" << rhs.indent_style << ", ";
    stream << kKeyMaxWidth << "=" << rhs.max_width << ", ";
    stream << kKeyIndentSize << "=" << rhs.indent_size << ", ";
    stream << kKeyTypesFirst << "=" << rhs.types_first << ", ";
    stream << kKeyInsertFinalNewline << "=" << rhs.insert_final_newline << ", ";
    stream << kKeyCharset << "=" << rhs.charset;
    stream << "}";
    return stream;
  }
};

auto ParseConfig(Config& config) -> bool;
auto ParseConfigYaml(const std::string_view data, Config& config) -> bool;
auto ParseConfigJson(const std::string_view data, Config& config) -> bool;
}  // namespace kura::fmt

#endif  // KURA_FMT_CONFIG_H
