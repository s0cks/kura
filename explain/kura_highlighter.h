#ifndef KURA_HIGHLIGHTER_H
#define KURA_HIGHLIGHTER_H

#include <string>

namespace kura {
class KuraHighlighter {
 private:
  std::ostream& stream_;
  std::string_view line_;
  size_t length_;
  size_t idx_ = 0;

  inline auto out() const -> std::ostream& {
    return stream_;
  }

  inline auto chomp(const size_t start) const -> std::string_view {
    return line_.substr(start, idx_ - start);
  }

 public:
  explicit KuraHighlighter(std::ostream& stream, std::string_view line) :
    stream_(stream),
    line_(line),
    length_(line.size()) {}
  ~KuraHighlighter() = default;

  void RenderLine();
  void RenderStringLiteral();
  void RenderLineComment();
  void RenderIdentifierOrKeyword();
  void RenderNumberOrUnitLiteral();
  void RenderElementId();
  void RenderElementTag();

 public:
  static inline void Render(std::ostream& out, std::string_view rhs) {
    KuraHighlighter highlighter(out, rhs);
    return highlighter.RenderLine();
  }
};
}  // namespace kura

#endif  // KURA_HIGHLIGHTER_H
