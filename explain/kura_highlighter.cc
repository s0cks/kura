#include "explain/kura_highlighter.h"

#include <rang.hpp>

namespace kura {
static inline auto IsKuraKeyword(std::string_view word) -> bool {
  static constexpr std::string_view kKeywords[] = {
      "fn",   "let",   "type",      "use", "extern", "set",  "test", "assert", "static-assert", "if",    "else",
      "when", "match", "benchmark", "for", "in",     "fold", "is",   "as",     "true",          "false", "none"};

  for (auto kw : kKeywords) {
    if (word == kw)
      return true;
  }

  return false;
}

static inline auto IsIndentChar(char c) -> bool {
  unsigned char uc = static_cast<unsigned char>(c);
  return std::isalnum(uc) || c == '_' || c == '-';
}

static inline auto IsLineComment(const std::string_view line, const size_t idx) -> bool {
  return line[idx] == '/' && idx + 1 < line.size() && line[idx + 1] == '/';
}

static inline auto IsStringLiteral(const std::string_view line, const size_t idx) -> bool {
  return line[idx] == '"';
}

static inline auto IsElementTag(const std::string_view line, const size_t idx) -> bool {
  return line[idx] == '#' && idx + 1 < line.size() && std::isalpha(static_cast<unsigned char>(line[idx + 1]));
}

static inline auto IsElementId(const std::string_view line, const size_t idx) -> bool {
  return line[idx] == ':' && (idx == 0 || !IsIndentChar(line[idx - 1])) && idx + 1 < line.size() &&
         std::isalpha(static_cast<unsigned char>(line[idx + 1]));
}

static inline auto IsNumberOrUnitLiteral(const std::string_view line, const size_t idx) -> bool {
  return std::isdigit(static_cast<unsigned char>(line[idx]));
}

static inline auto IsIdentifierOrKeyword(const std::string_view line, const size_t idx) -> bool {
  return std::isalpha(static_cast<unsigned char>(line[idx])) || line[idx] == '_';
}

void KuraHighlighter::RenderLineComment() {
  out() << rang::style::dim << rang::fg::gray << line_.substr(idx_) << rang::style::reset << rang::fg::reset;
}

void KuraHighlighter::RenderStringLiteral() {
  size_t start = idx_++;
  while (idx_ < length_) {
    if (line_[idx_] == '\\' && idx_ + 1 < length_) {
      idx_ += 2;
    } else if (line_[idx_] == '"') {
      idx_++;
      break;
    } else {
      idx_++;
    }
  }

  out() << rang::fg::green << chomp(start) << rang::fg::reset;
}

void KuraHighlighter::RenderIdentifierOrKeyword() {
  size_t start = idx_++;
  while (idx_ < length_ && IsIndentChar(line_[idx_]))
    idx_++;

  std::string_view word = chomp(start);

  if (idx_ < length_ && line_[idx_] == ':') {
    // Property key (e.g. `on-click:`)
    out() << rang::fgB::gray << word << rang::fg::reset;
  } else if (IsKuraKeyword(word)) {
    out() << rang::fg::magenta << word << rang::fg::reset;
  } else if (std::isupper(static_cast<unsigned char>(word[0]))) {
    // PascalCase type or variant (e.g. `MyMessage`, `String`)
    out() << rang::fg::cyan << word << rang::fg::reset;
  } else {
    out() << word;
  }
}

void KuraHighlighter::RenderNumberOrUnitLiteral() {
  size_t start = idx_++;
  while (idx_ < length_ &&
         (std::isalnum(static_cast<unsigned char>(line_[idx_])) || line_[idx_] == '.' || line_[idx_] == '%'))
    idx_++;

  out() << rang::fg::yellow << chomp(start) << rang::fg::reset;
}

void KuraHighlighter::RenderElementId() {
  size_t start = idx_++;
  while (idx_ < length_ && IsIndentChar(line_[idx_]))
    idx_++;

  out() << rang::fg::yellow << chomp(start) << rang::fg::reset;
}

void KuraHighlighter::RenderElementTag() {
  size_t start = idx_++;
  while (idx_ < length_ && IsIndentChar(line_[idx_]))
    idx_++;

  out() << rang::style::bold << rang::fg::blue << chomp(start) << rang::style::reset << rang::fg::reset;
}

void KuraHighlighter::RenderLine() {
  while (idx_ < length_) {
    if (IsLineComment(line_, idx_)) {
      RenderLineComment();
      break;
    } else if (IsStringLiteral(line_, idx_)) {
      RenderStringLiteral();
      continue;
    } else if (IsElementTag(line_, idx_)) {
      RenderElementTag();
      continue;
    } else if (IsElementId(line_, idx_)) {
      RenderElementId();
      continue;
    } else if (IsNumberOrUnitLiteral(line_, idx_)) {
      RenderNumberOrUnitLiteral();
      continue;
    } else if (IsIdentifierOrKeyword(line_, idx_)) {
      RenderIdentifierOrKeyword();
      continue;
    }

    out() << line_[idx_++];
  }
}
}  // namespace kura
