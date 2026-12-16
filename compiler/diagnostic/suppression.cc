#include "compiler/diagnostic/suppression.h"

namespace kura {
static inline auto Trim(std::string_view value) -> std::string_view {
  while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())))
    value.remove_prefix(1);
  while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
    value.remove_suffix(1);
  return value;
}

static inline auto ParseRuleArgs(std::string_view rest, const Span& comment_span, SuppressionRule& out_rule) -> bool {
  rest = Trim(rest);
  out_rule.span = comment_span;

  if (rest.starts_with('(')) {
    const size_t close = rest.find(')');
    if (close == std::string::npos)
      return false;

    std::string_view list = rest.substr(1, close - 1);
    while (!list.empty()) {
      const size_t comma = list.find(',');
      const auto item = Trim(list.substr(0, comma));
      if (auto code = ParseDiagnosticCode(item))
        out_rule.codes.push_back(*code);

      if (comma == std::string_view::npos)
        break;

      list.remove_prefix(comma + 1);
    }

    std::sort(out_rule.codes.begin(), out_rule.codes.end());
    out_rule.codes.erase(std::unique(out_rule.codes.begin(), out_rule.codes.end()), out_rule.codes.end());
    return !out_rule.codes.empty();
  }

  out_rule.all = true;
  return true;
}

void ParseSuppressionRuleComments(const SourceFile& source, const std::vector<Span>& comments,
                                  SuppressionSet& suppressions, DiagnosticList& diagnostics) {
  std::vector<SuppressionRange> open_ranges{};

  for (const Span& span : comments) {
    std::string_view text = source.GetText(span);
    if (text.starts_with("//"))
      text.remove_prefix(2);
    text = Trim(text);

    const uint32_t comment_line = source.GetPosition(span.begin).line;

    enum class Kind { kFile, kLine, kNextLine, kBegin, kEnd };
    Kind kind;
    std::string_view rest{};

    auto match_prefix = [&](std::string_view prefix, Kind k) -> bool {
      if (!text.starts_with(prefix))
        return false;

      const auto tail = text.substr(prefix.size());
      if (!tail.empty() && tail.front() != '(' && !std::isspace(static_cast<unsigned char>(tail.front())))
        return false;

      kind = k;
      rest = tail;
      return true;
    };

    if (!match_prefix("kura-ignore-file", Kind::kFile) && !match_prefix("kura-ignore-next-line", Kind::kNextLine) &&
        !match_prefix("kura-ignore-begin", Kind::kBegin) && !match_prefix("kura-ignore-end", Kind::kEnd) &&
        !match_prefix("kura-ignore", Kind::kLine) && !match_prefix("NOLINTNEXTLINE", Kind::kNextLine) &&
        !match_prefix("NOLINTBEGIN", Kind::kBegin) && !match_prefix("NOLINTEND", Kind::kEnd) &&
        !match_prefix("NOLINT", Kind::kLine)) {
      continue;
    }

    SuppressionRule rule{};
    if (!ParseRuleArgs(rest, span, rule))
      continue;

    switch (kind) {
      case Kind::kFile:
        suppressions.file.push_back(std::move(rule));
        break;

      case Kind::kLine:
        suppressions.lines[comment_line].push_back(std::move(rule));
        break;

      case Kind::kNextLine:
        suppressions.lines[comment_line + 1].push_back(std::move(rule));
        break;

      case Kind::kBegin:
        open_ranges.push_back(SuppressionRange{
            .start = comment_line,
            .end = UINT32_MAX,
            .rule = std::move(rule),
        });
        break;

      case Kind::kEnd: {
        bool matched = false;
        for (auto it = open_ranges.rbegin(); it != open_ranges.rend(); ++it) {
          if (rule.all || (it->rule.all == rule.all && it->rule.codes == rule.codes)) {
            it->end = comment_line;
            it->span = span;
            suppressions.ranges.push_back(std::move(*it));
            open_ranges.erase(std::next(it).base());
            matched = true;
            break;
          }
        }

        if (!matched) {
          diagnostics
              .Warning(DiagnosticCodes::kUnclosedIgnoreBlock, span,
                       "unmatched `kura-ignore-end` with no matching `kura-ignore-begin`",
                       "no matching `kura-ignore-begin`")
              .WithHelp("remove this comment or add a matching `// kura-ignore-begin` above it");
        }

        break;
      }
    }
  }

  for (auto& dangling : open_ranges) {
    diagnostics
        .Warning(DiagnosticCodes::kUnclosedIgnoreBlock, dangling.rule.span, "unclosed `kura-ignore-begin` block",
                 "never closed")
        .WithHelp("add a matching `// kura-ignore-end` below the suppressed code");
    suppressions.ranges.push_back(std::move(dangling));
  }
}

static inline auto MakeDeleteCommentEdit(const SourceFile& source, const Span& comment_span) -> TextEdit {
  const auto pos = source.GetPosition(comment_span.begin);
  const Span line_span = source.GetLineSpan(pos.line);
  const std::string_view line_text = source.GetText(line_span);
  const std::string_view full_text = source.GetText(Span(0, source.GetSize()));

  // Check if everything before the comment on this line is whitespace
  const size_t comment_col = comment_span.begin - line_span.begin;
  bool standalone_line = true;
  for (size_t i = 0; i < comment_col; ++i) {
    if (line_text[i] != ' ' && line_text[i] != '\t') {
      standalone_line = false;
      break;
    }
  }

  if (standalone_line) {
    uint32_t delete_end = line_span.end;
    if (delete_end < full_text.size() && full_text[delete_end] == '\r')
      ++delete_end;
    if (delete_end < full_text.size() && full_text[delete_end] == '\n')
      ++delete_end;

    return TextEdit{
        .span = Span(line_span.begin, delete_end),
        .replacement = "",
    };
  }

  uint32_t delete_begin = comment_span.begin;
  while (delete_begin > line_span.begin &&
         (full_text[delete_begin - 1] == ' ' || full_text[delete_begin - 1] == '\t')) {
    --delete_begin;
  }

  return TextEdit{
      .span = Span(delete_begin, comment_span.end),
      .replacement = "",
  };
}

void SuppressionSet::ReportUnused(const SourceFile& source, DiagnosticList& diagnostics) const {
  auto warn_unused = [&](const SuppressionRule& rule, const Span& extra_span = {}) {
    if (rule.used)
      return;

    auto& diag =
        diagnostics
            .Warning(DiagnosticCodes::kUnusedIgnoreComment, rule.span,
                     "this ignore comment does not suppress any warning or style diagnostic", "unused ignore comment")
            .WithHelp("remove this comment if the issue has already been fixed")
            .WithSuggestion(MakeDeleteCommentEdit(source, rule.span));

    if (extra_span.end > extra_span.begin) {
      diag.WithLabel(extra_span, "matching `kura-ignore-end` here")
          .WithSuggestion(MakeDeleteCommentEdit(source, extra_span));
    }
  };

  for (const auto& rule : file) {
    warn_unused(rule);
  }

  for (const auto& [line, rules] : lines) {
    for (const auto& rule : rules)
      warn_unused(rule);
  }

  for (const auto& range : ranges)
    warn_unused(range.rule, range.span);
}

void ApplySuppressions(const SourceFile& source, SuppressionSet& suppressions, DiagnosticList& diagnostics) {
  if (!suppressions.IsEmpty()) {
    diagnostics.RemoveIf([&](const Diagnostic& d) {
      if (d.severity == Severity::kError)
        return false;

      const auto line = source.GetPosition(d.span.begin).line;
      return suppressions.IsSuppressed(line, d.code);
    });
  }

  for (auto& d : diagnostics.mutable_data()) {
    if (d.severity == Severity::kError)
      continue;

    if (d.code == DiagnosticCodes::kUnclosedIgnoreBlock || d.code == DiagnosticCodes::kUnusedIgnoreComment)
      continue;

    const bool has_suppress = std::any_of(d.suggestions.begin(), d.suggestions.end(), [](const TextEdit& e) {
      return e.kind == TextEdit::Kind::kSuppress;
    });

    if (!has_suppress)
      d.WithSuggestion(MakeAddIgnoreEdit(source, d));
  }
}
}  // namespace kura
