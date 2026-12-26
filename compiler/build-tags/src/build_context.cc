#include "kura/build_context.h"

#include "parser.h"

namespace kura {
static inline auto IsKnownOS(std::string_view tok) -> bool {
  static const std::unordered_set<std::string_view> kOS = {"linux",   "darwin", "macos",   "windows", "freebsd",
                                                           "openbsd", "netbsd", "android", "ios",     "wasm32",
                                                           "wasi",    "unix",   "posix"};
  return kOS.contains(tok);
}

static inline auto IsKnownArch(std::string_view tok) -> bool {
  static const std::unordered_set<std::string_view> kArch = {"x86_64", "amd64",   "aarch64", "arm64", "x86",
                                                             "i386",   "riscv64", "wasm32",  "wasm64"};
  return kArch.contains(tok);
}

auto BuildContext::Matches(const fs::path& rhs) const -> bool {
  const std::string stem = rhs.stem().string();
  std::vector<std::string_view> parts{};
  size_t pos = 0;
  while (pos <= stem.size()) {
    const size_t next = stem.find('_', pos);
    if (next == std::string::npos) {
      parts.push_back(std::string_view(stem).substr(pos));
      break;
    }

    parts.push_back(std::string_view(stem).substr(pos, next - pos));
    pos = next + 1;
  }

  if (parts.size() <= 1)
    return true;

  size_t idx = parts.size() - 1;

  if (parts[idx] == "test") {
    if (!include_tests)
      return false;

    if (--idx == 0)
      return true;
  } else if (parts[idx] == "bench") {
    if (!include_benchmarks)
      return false;

    if (--idx == 0)
      return true;
  }

  if (IsKnownArch(parts[idx])) {
    if (!tags.contains(BuildTag(parts[idx])))
      return false;

    if (--idx == 0)
      return true;
  }

  if (IsKnownOS(parts[idx])) {
    if (!tags.contains(BuildTag(parts[idx])))
      return false;
  }

  return true;
}

auto BuildContext::EvalHeaderConstraints(const std::string_view source) const -> EvalResult {
  constexpr std::string_view kDirective = "//kura:build";
  size_t line_start = 0;

  while (line_start < source.size()) {
    const size_t line_end = source.find('\n', line_start);
    const size_t end = (line_end == std::string_view::npos) ? source.size() : line_end;
    const std::string_view line = source.substr(line_start, end - line_start);

    size_t first = 0;
    while (first < line.size() && (line[first] == ' ' || line[first] == '\t' || line[first] == '\r'))
      ++first;

    if (first < line.size()) {
      const std::string_view trimmed = line.substr(first);
      if (trimmed.starts_with(kDirective) && (trimmed.size() == kDirective.size() ||
                                              std::isspace(static_cast<unsigned char>(trimmed[kDirective.size()])))) {
        const size_t expr_offset = line_start + first + kDirective.size();
        const std::string_view expr = trimmed.substr(kDirective.size());
        EvalResult res{};
        res.included = TagExprParser(expr, static_cast<uint32_t>(expr_offset), tags, res.error).Eval();
        if (res.error)
          res.included = false;

        return res;
      }

      if (!trimmed.starts_with("//"))
        break;
    }

    if (line_end == std::string_view::npos)
      break;

    line_start = line_end + 1;
  }

  return EvalResult{.included = true, .error = std::nullopt};
}
}  // namespace kura
