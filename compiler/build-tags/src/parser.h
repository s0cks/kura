#ifndef KURA_BUILD_TAGS_PARSER_H
#define KURA_BUILD_TAGS_PARSER_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>

#include "compiler/diagnostic/diagnostic.h"

namespace kura {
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
}  // namespace kura

#endif  // KURA_BUILD_TAGS_PARSER_H
