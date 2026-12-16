#ifndef KURA_DIAGNOSTIC_H
#define KURA_DIAGNOSTIC_H

#include <algorithm>
#include <cstdint>
#include <iosfwd>
#include <rang.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "compiler/diagnostic/diagnostic_code.h"
#include "compiler/diagnostic/diagnostic_codes.h"
#include "compiler/diagnostic/severity.h"
#include "compiler/frontend/source.h"
#include "compiler/frontend/text_edit.h"

namespace kura {
using cst::SourceFile;

// clang-format off
enum DiagnosticCodes : DiagnosticCode {
#define DEFINE_CODE(Name, Number, Summary) k##Name = Number,
  FOR_EACH_SYNTAX_DIAGNOSTIC(DEFINE_CODE)
#undef DEFINE_CODE
  kTotalNumberOfParserDiagnosticCodes,
};
// clang-format on

struct Diagnostic {
  using Note = std::string;
  using Help = std::string;

  Severity severity = Severity::kError;
  DiagnosticCode code = 0;
  std::string message;
  Span span;
  std::string span_label;
  std::vector<Label> labels{};
  Help help;
  std::vector<Note> notes{};
  std::vector<kura::TextEdit> suggestions{};

  auto WithLabel(const Span& s, std::string text) -> Diagnostic& {
    labels.push_back({s, std::move(text)});
    return *this;
  }

  auto WithHelp(std::string text) -> Diagnostic& {
    help = std::move(text);
    return *this;
  }

  auto WithNote(std::string text) -> Diagnostic& {
    notes.push_back(std::move(text));
    return *this;
  }

  auto IsError() const -> bool {
    return severity == Severity::kError;
  }

  auto WithSuggestion(const kura::TextEdit rhs) -> Diagnostic& {
    suggestions.push_back(rhs);
    return *this;
  }
};

auto MakeAddIgnoreEdit(const SourceFile& source, const Diagnostic& d) -> kura::TextEdit;

class DiagnosticList {
 private:
  std::vector<Diagnostic> diagnostics_{};

 public:
  DiagnosticList() = default;
  ~DiagnosticList() = default;

  auto Add(Diagnostic diagnostic) -> Diagnostic& {
    diagnostics_.push_back(std::move(diagnostic));
    return diagnostics_.back();
  }

  auto Style(const DiagnosticCode code, const Span& span, std::string message, std::string span_label = {})
      -> Diagnostic& {
    Diagnostic d{};
    d.severity = Severity::kStyle;
    d.code = code;
    d.message = std::move(message);
    d.span = span;
    d.span_label = std::move(span_label);
    return Add(std::move(d));
  }

  auto Warning(const DiagnosticCode code, const Span& span, std::string message, std::string span_label = {})
      -> Diagnostic& {
    Diagnostic d{};
    d.severity = Severity::kWarn;
    d.code = code;
    d.message = std::move(message);
    d.span = span;
    d.span_label = std::move(span_label);
    return Add(std::move(d));
  }

  auto Error(const DiagnosticCode code, const Span& span, std::string message, std::string span_label = {})
      -> Diagnostic& {
    Diagnostic d{};
    d.severity = Severity::kError;
    d.code = code;
    d.message = std::move(message);
    d.span = span;
    d.span_label = std::move(span_label);
    return Add(std::move(d));
  }

  auto mutable_data() -> std::vector<Diagnostic>& {
    return diagnostics_;
  }

  void SortBySpan() {
    std::stable_sort(diagnostics_.begin(), diagnostics_.end(), [](const Diagnostic& a, const Diagnostic& b) {
      return a.span.begin < b.span.begin;
    });
  }

  auto empty() const -> bool {
    return diagnostics_.empty();
  }

  auto size() const -> size_t {
    return diagnostics_.size();
  }

  auto HasErrors() const -> bool {
    for (const auto& d : diagnostics_) {
      if (d.IsError())
        return true;
    }
    return false;
  }

  auto at(const size_t idx) const -> const Diagnostic& {
    return diagnostics_.at(idx);
  }

  auto begin() const {
    return diagnostics_.begin();
  }

  auto end() const {
    return diagnostics_.end();
  }

  auto data() const -> const std::vector<Diagnostic>& {
    return diagnostics_;
  }

  void clear() {
    return diagnostics_.clear();
  }

  void Append(const std::vector<Diagnostic>& rhs) {
    diagnostics_.append_range(rhs);
  }

  inline void Append(const DiagnosticList& rhs) {
    return Append(rhs.diagnostics_);
  }

  template <typename Predicate>
  void RemoveIf(Predicate&& fn) {
    diagnostics_.erase(std::remove_if(diagnostics_.begin(), diagnostics_.end(), std::forward<Predicate>(fn)),
                       diagnostics_.end());
  }
};

struct RenderOptions {
  bool color = false;

  uint32_t tab_width = 4;
  bool show_explain = true;
};

class DiagnosticRenderer {
  std::ostream& stream_;
  const RenderOptions& opts_;
  std::string gutter_{};

  inline auto stream() -> std::ostream& {
    return stream_;
  }

  inline auto colorize() const -> bool {
    return opts_.color;
  }

#define DEFINE_PAINT_COLOR(Color)                                                 \
  inline auto Color(const std::string_view rhs) -> DiagnosticRenderer& {          \
    if (colorize()) {                                                             \
      stream() << rang::fg::Color << rhs << rang::fg::reset;                      \
    } else {                                                                      \
      stream() << rhs;                                                            \
    }                                                                             \
    return *this;                                                                 \
  }                                                                               \
  inline auto bold_##Color(const std::string_view rhs) -> DiagnosticRenderer& {   \
    if (colorize()) {                                                             \
      stream() << rang::style::bold << rang::fg::Color << rhs << rang::fg::reset; \
    } else {                                                                      \
      stream() << rhs;                                                            \
    }                                                                             \
    return *this;                                                                 \
  }

  DEFINE_PAINT_COLOR(red);
  DEFINE_PAINT_COLOR(blue);
  DEFINE_PAINT_COLOR(green);
  DEFINE_PAINT_COLOR(yellow);
  DEFINE_PAINT_COLOR(cyan);
  DEFINE_PAINT_COLOR(magenta);
  DEFINE_PAINT_COLOR(gray);
#undef DEFINE_PAINT_COLOR

  inline auto bold(std::string_view rhs) -> DiagnosticRenderer& {
    if (colorize()) {
      stream() << rang::style::bold << rhs << rang::style::reset;
    } else {
      stream() << rhs;
    }
    return *this;
  }

  void RenderExplain(const Diagnostic& d);

  void RenderNote(const Diagnostic::Note& rhs);

  inline void RenderAllNotes(const std::vector<Diagnostic::Note>& rhs) {
    for (const auto& note : rhs)
      RenderNote(note);
  }

  void RenderHelp(const Diagnostic::Help& rhs);

 public:
  explicit DiagnosticRenderer(std::ostream& stream, const RenderOptions& opts) :
    stream_(stream),
    opts_(opts) {}
  ~DiagnosticRenderer() = default;

  void Render(const SourceFile& source, const Diagnostic& d);
};

auto ToString(const DiagnosticCode code) -> std::string;

void Render(std::ostream& out, const SourceFile& source, const Diagnostic& diagnostic,
            const RenderOptions& options = {});
void Render(std::ostream& out, const SourceFile& source, const DiagnosticList& diagnostics,
            const RenderOptions& options = {});
auto RenderToString(const SourceFile& source, const DiagnosticList& diagnostics, const RenderOptions& options = {})
    -> std::string;
}  // namespace kura

#endif
