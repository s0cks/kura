#ifndef KURA_DIAGNOSTIC_H
#define KURA_DIAGNOSTIC_H

#include <algorithm>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "compiler/diagnostic/diagnostic_codes.h"
#include "compiler/frontend/source.h"

namespace kura::cst {
enum class Severity : uint8_t {
  kNote,
  kStyle,
  kWarning,
  kError,
};

// clang-format off
enum DiagnosticCodes : uint64_t {
#define DEFINE_CODE(Name, Number, Summary) k##Name = Number,
  FOR_EACH_SYNTAX_DIAGNOSTIC(DEFINE_CODE)
#undef DEFINE_CODE
  kTotalNumberOfParserDiagnosticCodes,
};
// clang-format on

using DiagnosticCode = uint64_t;

// "E0007"
auto ToString(DiagnosticCode code) -> std::string;
// The one line summary of a code, empty for an unknown one.
auto GetSummary(DiagnosticCode code) -> std::string_view;
auto ToString(Severity severity) -> std::string_view;
auto ParseDiagnosticCode(const std::string_view rhs) -> std::optional<DiagnosticCode>;

struct TextEdit {
  enum class Kind : uint8_t {
    kFix,
    kSuppress,
  };

  Kind kind = Kind::kFix;
  Span span;                // Byte range [begin, end) in SourceFile to replace
  std::string replacement;  // Text to insert (empty = deletion, begin == end = insertion)
  std::string title{};
};

struct Diagnostic {
  Severity severity = Severity::kError;
  DiagnosticCode code = 0;
  std::string message;
  // The span the message is about. Editors underline this.
  Span span;
  // What the span itself should say, e.g. "expected `=>` here".
  std::string span_label;
  std::vector<Label> labels{};
  // A suggestion for how to fix it ("help: ...").
  std::string help;
  // Extra context ("note: ...").
  std::vector<std::string> notes{};
  std::vector<TextEdit> suggestions{};  // Machine-applicable edits (empty if manual fix only)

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

  auto WithSuggestion(const TextEdit rhs) -> Diagnostic& {
    suggestions.push_back(rhs);
    return *this;
  }
};

auto MakeAddIgnoreEdit(const SourceFile& source, const Diagnostic& d) -> TextEdit;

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
    d.severity = Severity::kWarning;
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

  // Orders by where in the file the diagnostics are; equal positions keep the
  // order they were reported in.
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

struct SuppressionRule {
  bool all = false;
  bool used = false;
  Span span{};
  std::vector<DiagnosticCode> codes{};

  auto Matches(const DiagnosticCode rhs) const -> bool {
    if (all)
      return true;

    return std::find(codes.begin(), codes.end(), rhs) != codes.end();
  }
};

using SuppressionRuleList = std::vector<SuppressionRule>;

struct SuppressionRange {
  uint32_t start = 0;
  uint32_t end = UINT32_MAX;
  Span span{};
  SuppressionRule rule{};
};

using SuppressionRangeList = std::vector<SuppressionRange>;

struct SuppressionSet {
  SuppressionRuleList file{};
  std::unordered_map<uint32_t, SuppressionRuleList> lines{};
  SuppressionRangeList ranges{};

  auto IsEmpty() const -> bool {
    return file.empty() && lines.empty() && ranges.empty();
  }

  auto IsSuppressed(const uint32_t line, const DiagnosticCode code) -> bool {
    for (auto& rule : file) {
      if (rule.Matches(code)) {
        rule.used = true;
        return true;
      }
    }

    if (const auto it = lines.find(line); it != lines.end()) {
      for (auto& rule : it->second) {
        if (rule.Matches(code)) {
          rule.used = true;
          return true;
        }
      }
    }

    for (auto& entry : ranges) {
      if (line >= entry.start && line <= entry.end && entry.rule.Matches(code)) {
        entry.rule.used = true;
        return true;
      }
    }

    return false;
  }

  void ReportUnused(const SourceFile& source, DiagnosticList& diagnostics) const;
};

void ApplySuppressions(const SourceFile& source, SuppressionSet& suppressions, DiagnosticList& diagnostics);

void ParseSuppressionRuleComments(const SourceFile& source, const std::vector<Span>& comments, SuppressionSet& rules,
                                  DiagnosticList& diagnostics);

struct RenderOptions {
  bool color = false;
  // How many source lines of context to show around a span is always one: the
  // line the span starts on. Multi line spans are drawn on their first line.
  uint32_t tab_width = 4;
  bool show_explain = true;
};

// Renders in the style of rustc, with Elm's habit of putting the advice in
// plain words:
//
//   error[E0009]: functions always need a parameter list
//    --> examples/foo.kui:3:7
//     |
//   3 | fn get-pos: Position => { x: 1, }
//     |            ^ expected `(` here
//     = help: write `fn get-pos(): Position => ...`
void Render(std::ostream& out, const SourceFile& source, const Diagnostic& diagnostic,
            const RenderOptions& options = {});
void Render(std::ostream& out, const SourceFile& source, const DiagnosticList& diagnostics,
            const RenderOptions& options = {});
auto RenderToString(const SourceFile& source, const DiagnosticList& diagnostics, const RenderOptions& options = {})
    -> std::string;
}  // namespace kura::cst

#endif  // KURA_DIAGNOSTIC_H
