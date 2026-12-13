#include "frontend/module/build_tags.h"

#include <cctype>
#include <vector>

#include "llvm/TargetParser/Triple.h"

namespace kura::module {
namespace {

using syntax::Diagnostic;
using syntax::DiagnosticCodes;
using syntax::Severity;

auto IsKnownOS(std::string_view tok) -> bool {
  static const std::unordered_set<std::string_view> kOS = {"linux",   "darwin", "macos",   "windows", "freebsd",
                                                           "openbsd", "netbsd", "android", "ios",     "wasm32",
                                                           "wasi",    "unix",   "posix"};
  return kOS.contains(tok);
}

auto IsKnownArch(std::string_view tok) -> bool {
  static const std::unordered_set<std::string_view> kArch = {"x86_64", "amd64",   "aarch64", "arm64", "x86",
                                                             "i386",   "riscv64", "wasm32",  "wasm64"};
  return kArch.contains(tok);
}

class TagExprParser {
 private:
  std::string_view src_;
  uint32_t base_offset_;
  size_t pos_ = 0;
  const std::unordered_set<std::string>& tags_;
  std::optional<Diagnostic>& error_;

  void SkipWs() {
    while (pos_ < src_.size() && (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r'))
      ++pos_;
  }

  void Fail(size_t at, size_t len, std::string msg, std::string label) {
    if (error_)
      return;
    Diagnostic d{};
    d.code = DiagnosticCodes::kUnexpectedToken;
    d.severity = Severity::kError;
    d.span =
        Span(base_offset_ + static_cast<uint32_t>(at), base_offset_ + static_cast<uint32_t>(at + (len == 0 ? 1 : len)));
    d.message = std::move(msg);
    d.span_label = std::move(label);
    error_ = std::move(d);
  }

  auto Match(std::string_view tok) -> bool {
    SkipWs();
    if (src_.substr(pos_, tok.size()) == tok) {
      pos_ += tok.size();
      return true;
    }
    return false;
  }

  auto ParseOr() -> bool {
    bool lhs = ParseAnd();
    while (!error_ && Match("||")) {
      bool rhs = ParseAnd();
      lhs = lhs || rhs;
    }
    return lhs;
  }

  auto ParseAnd() -> bool {
    bool lhs = ParseUnary();
    while (!error_ && Match("&&")) {
      bool rhs = ParseUnary();
      lhs = lhs && rhs;
    }
    return lhs;
  }

  auto ParseUnary() -> bool {
    if (Match("!"))
      return !ParseUnary();

    SkipWs();
    if (pos_ < src_.size() && src_[pos_] == '(') {
      const size_t open = pos_++;
      bool val = ParseOr();
      if (!error_ && !Match(")")) {
        Fail(open, 1, "unclosed `(` in `//kura:build` expression", "expected matching `)`");
        return false;
      }
      return val;
    }

    const size_t start = pos_;
    while (pos_ < src_.size() &&
           (std::isalnum(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '_' || src_[pos_] == '-')) {
      ++pos_;
    }

    if (pos_ == start) {
      Fail(pos_, 1, "expected a build tag name or `(` in `//kura:build` expression", "unexpected token");
      return false;
    }

    std::string tag(src_.substr(start, pos_ - start));
    return tags_.contains(tag);
  }

 public:
  TagExprParser(std::string_view expr, uint32_t base_offset, const std::unordered_set<std::string>& tags,
                std::optional<Diagnostic>& error) :
    src_(expr),
    base_offset_(base_offset),
    tags_(tags),
    error_(error) {}

  auto Eval() -> bool {
    bool result = ParseOr();
    SkipWs();
    if (!error_ && pos_ < src_.size()) {
      Fail(pos_, src_.size() - pos_, "unexpected trailing tokens in `//kura:build` expression",
           "expected `&&`, `||`, or end of line");
      return false;
    }
    return result;
  }
};

}  // namespace

auto BuildContext::FromTargetTriple(std::string_view triple_str) -> BuildContext {
  BuildContext ctx{};
  llvm::Triple triple(triple_str);

  switch (triple.getOS()) {
    case llvm::Triple::Linux:
      ctx.active_tags.insert({"linux", "unix", "posix"});
      break;
    case llvm::Triple::Darwin:
    case llvm::Triple::MacOSX:
      ctx.active_tags.insert({"darwin", "macos", "unix", "posix"});
      break;
    case llvm::Triple::Win32:
      ctx.active_tags.insert("windows");
      break;
    case llvm::Triple::FreeBSD:
      ctx.active_tags.insert({"freebsd", "unix", "posix"});
      break;
    case llvm::Triple::WASI:
      ctx.active_tags.insert({"wasi", "wasm32"});
      break;
    default:
      break;
  }

  switch (triple.getArch()) {
    case llvm::Triple::x86_64:
      ctx.active_tags.insert({"x86_64", "amd64"});
      break;
    case llvm::Triple::aarch64:
      ctx.active_tags.insert({"aarch64", "arm64"});
      break;
    case llvm::Triple::wasm32:
      ctx.active_tags.insert("wasm32");
      break;
    case llvm::Triple::wasm64:
      ctx.active_tags.insert("wasm64");
      break;
    default:
      break;
  }

  return ctx;
}

auto MatchesFilenameConstraints(const std::filesystem::path& path, const BuildContext& ctx) -> bool {
  const std::string stem = path.stem().string();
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

  // `linux.kui` or `test.kui` without a base name prefix is treated as a normal module name.
  if (parts.size() <= 1)
    return true;

  size_t idx = parts.size() - 1;

  // 1. Optional rightmost `_test` or `_bench`
  if (parts[idx] == "test") {
    if (!ctx.include_tests)
      return false;
    if (--idx == 0)
      return true;
  } else if (parts[idx] == "bench") {
    if (!ctx.include_benchmarks)
      return false;
    if (--idx == 0)
      return true;
  }

  // 2. Optional `_<arch>`
  if (IsKnownArch(parts[idx])) {
    if (!ctx.active_tags.contains(std::string(parts[idx])))
      return false;
    if (--idx == 0)
      return true;
  }

  // 3. Optional `_<os>`
  if (IsKnownOS(parts[idx])) {
    if (!ctx.active_tags.contains(std::string(parts[idx])))
      return false;
  }

  return true;
}

auto EvaluateHeaderBuildConstraint(std::string_view source_text, const BuildContext& ctx) -> BuildEvalResult {
  constexpr std::string_view kDirective = "//kura:build";
  size_t line_start = 0;

  while (line_start < source_text.size()) {
    const size_t line_end = source_text.find('\n', line_start);
    const size_t end = (line_end == std::string_view::npos) ? source_text.size() : line_end;
    const std::string_view line = source_text.substr(line_start, end - line_start);

    size_t first = 0;
    while (first < line.size() && (line[first] == ' ' || line[first] == '\t' || line[first] == '\r'))
      ++first;

    if (first < line.size()) {
      const std::string_view trimmed = line.substr(first);
      if (trimmed.starts_with(kDirective) && (trimmed.size() == kDirective.size() ||
                                              std::isspace(static_cast<unsigned char>(trimmed[kDirective.size()])))) {
        const size_t expr_offset = line_start + first + kDirective.size();
        const std::string_view expr = trimmed.substr(kDirective.size());
        BuildEvalResult res{};
        res.included = TagExprParser(expr, static_cast<uint32_t>(expr_offset), ctx.active_tags, res.error).Eval();
        if (res.error)
          res.included = false;
        return res;
      }

      // Stop scanning once we hit any non-comment code line.
      if (!trimmed.starts_with("//"))
        break;
    }

    if (line_end == std::string_view::npos)
      break;
    line_start = line_end + 1;
  }

  return BuildEvalResult{.included = true, .error = std::nullopt};
}

auto EvaluateFileBuildConstraints(const std::filesystem::path& path, std::string_view source_text,
                                  const BuildContext& ctx) -> BuildEvalResult {
  if (!MatchesFilenameConstraints(path, ctx))
    return BuildEvalResult{.included = false, .error = std::nullopt};
  return EvaluateHeaderBuildConstraint(source_text, ctx);
}

}  // namespace kura::module
