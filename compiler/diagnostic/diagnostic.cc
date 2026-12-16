#include "compiler/diagnostic/diagnostic.h"

#include <algorithm>
#include <cstdio>
#include <ostream>
#include <rang.hpp>
#include <sstream>

namespace kura::cst {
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

static inline auto Trim(std::string_view rhs) -> std::string_view {
  while (!rhs.empty() && std::isspace(static_cast<unsigned char>(rhs.front())))
    rhs.remove_prefix(1);
  while (!rhs.empty() && std::isspace(static_cast<unsigned char>(rhs.back())))
    rhs.remove_suffix(1);
  return rhs;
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

static inline auto CodeToString(const DiagnosticCode code) -> std::string {
  char buffer[8];
  std::snprintf(buffer, sizeof(buffer), "K%04lu", code);
  return buffer;
}

auto ToString(const DiagnosticCode code) -> std::string {
  return CodeToString(code);
}

auto GetSummary(const DiagnosticCode code) -> std::string_view {
  switch (code) {
#define DEFINE_CASE(Name, Number, Summary) \
  case DiagnosticCodes::k##Name:           \
    return Summary;
    FOR_EACH_SYNTAX_DIAGNOSTIC(DEFINE_CASE)
#undef DEFINE_CASE
    default:
      return {};
  }
}

auto ToString(const Severity severity) -> std::string_view {
  switch (severity) {
    case Severity::kError:
      return "ERROR";
    case Severity::kWarning:
      return "WARNING";
    case Severity::kNote:
      return "NOTE";
    case Severity::kStyle:
      return "STYLE";
  }

  return "error";
}

static auto TryAppendToExistingIgnore(const SourceFile& source, const Span& line_span, std::string_view directive,
                                      std::string_view code_str) -> std::optional<TextEdit> {
  const std::string_view line_text = source.GetText(line_span);
  const size_t dir_pos = line_text.find(directive);
  if (dir_pos == std::string_view::npos)
    return std::nullopt;

  // Verify it's inside a `//` comment
  const size_t comment_pos = line_text.rfind("//", dir_pos);
  if (comment_pos == std::string_view::npos)
    return std::nullopt;

  const size_t open_paren = dir_pos + directive.size();
  if (open_paren >= line_text.size() || line_text[open_paren] != '(')
    return std::nullopt;

  const size_t close_paren = line_text.find(')', open_paren + 1);
  if (close_paren == std::string_view::npos)
    return std::nullopt;

  const std::string_view inner = Trim(line_text.substr(open_paren + 1, close_paren - open_paren - 1));
  const uint32_t insert_offset = line_span.begin + static_cast<uint32_t>(close_paren);

  std::string replacement = inner.empty() ? std::string(code_str) : ", " + std::string(code_str);
  return TextEdit{
      .kind = TextEdit::Kind::kSuppress,
      .span = Span(insert_offset, insert_offset),
      .replacement = std::move(replacement),
      .title = "Suppress " + std::string(code_str) + " on this line",
  };
}

auto MakeAddIgnoreEdit(const SourceFile& source, const Diagnostic& d) -> TextEdit {
  const auto pos = source.GetPosition(d.span.begin);
  const Span line_span = source.GetLineSpan(pos.line);
  const std::string code_str = CodeToString(d.code);

  // 1. Check for an existing `// kura-ignore-next-line(...)` on the line above
  if (pos.line > 0) {
    const Span prev_span = source.GetLineSpan(pos.line - 1);
    if (auto edit = TryAppendToExistingIgnore(source, prev_span, "kura-ignore-next-line", code_str)) {
      return *edit;
    }
  }

  // 2. Check for an existing inline `// kura-ignore(...)` on the current line
  if (auto edit = TryAppendToExistingIgnore(source, line_span, "kura-ignore", code_str)) {
    return *edit;
  }

  // 3. Otherwise, insert a new indented `// kura-ignore-next-line(K00xx)` line above
  const std::string_view line_text = source.GetText(line_span);
  size_t indent_len = 0;
  while (indent_len < line_text.size() && (line_text[indent_len] == ' ' || line_text[indent_len] == '\t')) {
    ++indent_len;
  }

  std::string replacement;
  replacement.reserve(indent_len + 32);
  replacement.append(line_text.substr(0, indent_len));
  replacement.append("// kura-ignore-next-line(");
  replacement.append(code_str);
  replacement.append(")\n");

  return TextEdit{
      .kind = TextEdit::Kind::kSuppress,
      .span = Span(line_span.begin, line_span.begin),
      .replacement = std::move(replacement),
      .title = "Suppress " + code_str + " with `kura-ignore-next-line`",
  };
}

namespace {
// Expands tabs so the carets line up with what the terminal shows, and maps a
// byte column on the line to a display column.
struct Line {
  std::string text{};
  std::vector<uint32_t> display_column{};  // by byte column, plus one past the end
};

static inline auto ExpandLine(std::string_view raw, const uint32_t tab_width) -> Line {
  Line line{};
  uint32_t column = 0;
  for (size_t idx = 0; idx < raw.size(); idx++) {
    line.display_column.push_back(column);
    const auto c = static_cast<unsigned char>(raw[idx]);
    if (c == '\t') {
      const auto spaces = tab_width - (column % tab_width);
      line.text.append(spaces, ' ');
      column += spaces;
      continue;
    }
    line.text.push_back(static_cast<char>(c));
    // continuation bytes of a UTF-8 sequence take no extra column
    if ((c & 0xC0) != 0x80)
      column++;
  }
  line.display_column.push_back(column);
  return line;
}

auto Digits(uint32_t value) -> size_t {
  size_t digits = 1;
  while (value >= 10) {
    value /= 10;
    digits++;
  }
  return digits;
}
}  // namespace

class DiagnosticRenderer {
  std::ostream& stream_;
  const RenderOptions& opts_;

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

  inline auto paint(const Severity level, const std::string_view rhs) -> DiagnosticRenderer& {
    switch (level) {
      case kura::cst::Severity::kNote:
        return gray(rhs);
      case kura::cst::Severity::kError:
        return red(rhs);
      case kura::cst::Severity::kWarning:
        return yellow(rhs);
      case kura::cst::Severity::kStyle:
        return cyan(rhs);
    }
  }

  inline auto bold(std::string_view rhs) -> DiagnosticRenderer& {
    if (colorize()) {
      stream() << rang::style::bold << rhs << rang::style::reset;
    } else {
      stream() << rhs;
    }
    return *this;
  }

 public:
  explicit DiagnosticRenderer(std::ostream& stream, const RenderOptions& opts) :
    stream_(stream),
    opts_(opts) {}
  ~DiagnosticRenderer() = default;

  void Render(const SourceFile& source, const Diagnostic& d) {
    auto last_line = source.GetPosition(d.span.begin).line + 1;
    for (const auto& label : d.labels)
      last_line = std::max(last_line, source.GetPosition(label.span.begin).line + 1);
    const auto gutter = std::string(Digits(last_line), ' ');

    const auto begin = source.GetPosition(d.span.begin);

    paint(d.severity, ToString(d.severity));
    stream() << "[" << CodeToString(d.code) << "] ";
    bold(d.message);
    stream() << "\n";

    magenta("--> ");
    stream() << source.GetName() << ":" << begin << "\n";

    stream() << gutter;
    magenta(" |");
    stream() << "\n";

    // The primary span and every label, ordered by line.
    struct Mark {
      Span span;
      const std::string* text;
      bool primary;
    };

    std::vector<Mark> marks{{d.span, &d.span_label, true}};
    for (const auto& label : d.labels)
      marks.push_back({label.span, &label.message, false});

    std::stable_sort(marks.begin(), marks.end(), [](const Mark& a, const Mark& b) {
      return a.span.begin < b.span.begin;
    });

    uint32_t previous_line = UINT32_MAX;
    for (const auto& mark : marks) {
      const auto start = source.GetPosition(mark.span.begin);
      if (previous_line != UINT32_MAX && start.line != previous_line) {
        stream() << gutter;
        magenta(" |");
        stream() << (start.line > previous_line + 1 ? " ..." : "") << '\n';
      }

      const auto same_line = previous_line == start.line;
      previous_line = start.line;
      const auto line_span = source.GetLineSpan(start.line);
      const auto line = ExpandLine(source.GetText(line_span), opts_.tab_width);
      const auto number = std::to_string(start.line + 1);
      if (!same_line) {
        stream() << std::string(gutter.size() - number.size(), ' ');
        magenta(number + " |");
        stream() << " " << line.text << "\n";
      }

      // The carets cover the span on this line; a span that runs on past the
      // end of the line is drawn up to the end of it.
      const auto first = std::min<size_t>(start.column, line.display_column.size() - 1);
      const auto end_offset = std::min(mark.span.end, line_span.end);
      const auto end_column = std::min<size_t>(end_offset - line_span.begin, line.display_column.size() - 1);
      const auto from = line.display_column[first];
      auto to = line.display_column[std::max(first, end_column)];
      if (to <= from)
        to = from + 1;

      const auto marker = std::string(to - from, mark.primary ? '^' : '-');
      stream() << gutter;
      magenta(" |");
      stream() << ' ' << std::string(from, ' ');
      if (mark.primary) {
        paint(d.severity, marker);
      } else {
        magenta(marker);
      }
      stream() << " ";
      if (!mark.text->empty()) {
        if (mark.primary) {
          paint(d.severity, *mark.text);
        } else {
          magenta(*mark.text);
        }
      }
      stream() << '\n';
    }

    if (!d.help.empty()) {
      stream() << gutter;
      magenta(" = ");
      bold("help: ");
      stream() << d.help << "\n";
    }

    if (opts_.show_explain) {
      stream() << gutter;
      magenta(" = ");
      bold("note: ");
      stream() << "run `kura explain " << CodeToString(d.code) << "` or `kura explain --last` for more details" << "\n";
    }

    for (const auto& note : d.notes) {
      stream() << gutter;
      magenta(" = ");
      bold("note: ");
      stream() << note << "\n";
    }
  }
};

static auto PascalToKebabMatch(std::string_view pascal, std::string_view input) -> bool {
  size_t i = 0;  // index in pascal
  size_t j = 0;  // index in input

  while (i < pascal.size() && j < input.size()) {
    const auto p = static_cast<unsigned char>(pascal[i]);
    const auto c = static_cast<unsigned char>(input[j]);

    if (std::isupper(p)) {
      if (i > 0) {
        if (input[j] != '-')
          return false;
        ++j;
        if (j >= input.size())
          return false;
      }
      if (static_cast<char>(std::tolower(p)) != static_cast<char>(std::tolower(static_cast<unsigned char>(input[j]))))
        return false;
    } else {
      if (static_cast<char>(p) != static_cast<char>(std::tolower(c)))
        return false;
    }
    ++i;
    ++j;
  }

  return i == pascal.size() && j == input.size();
}

auto ParseDiagnosticCode(const std::string_view rhs) -> std::optional<DiagnosticCode> {
  // 1. Numeric form: "K0001" .. "K0056"
  if (rhs.size() == 5 && (rhs[0] == 'K' || rhs[0] == 'k')) {
    uint64_t val = 0;
    for (size_t i = 1; i < 5; ++i) {
      if (rhs[i] < '0' || rhs[i] > '9')
        return std::nullopt;
      val = val * 10 + (rhs[i] - '0');
    }

    if (val > 0 && val < kTotalNumberOfParserDiagnosticCodes)
      return static_cast<DiagnosticCode>(val);

    return std::nullopt;
  }

  // 2. Kebab-case name form: e.g. "fn-name-not-kebab-case"
#define MATCH_NAME(Name, Number, Summary) \
  if (PascalToKebabMatch(#Name, rhs))     \
    return DiagnosticCodes::k##Name;
  FOR_EACH_SYNTAX_DIAGNOSTIC(MATCH_NAME)
#undef MATCH_NAME

  return std::nullopt;
}

void Render(std::ostream& out, const SourceFile& source, const Diagnostic& d, const RenderOptions& options) {
  DiagnosticRenderer renderer(out, options);
  renderer.Render(source, d);
}

void Render(std::ostream& out, const SourceFile& source, const DiagnosticList& diagnostics,
            const RenderOptions& options) {
  for (const auto& d : diagnostics) {
    Render(out, source, d, options);
    out << '\n';
  }
}

auto RenderToString(const SourceFile& source, const DiagnosticList& diagnostics, const RenderOptions& options)
    -> std::string {
  std::stringstream ss{};
  Render(ss, source, diagnostics, options);
  return ss.str();
}

static auto ParseRuleArgs(std::string_view rest, const Span& comment_span, SuppressionRule& out_rule) -> bool {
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
}  // namespace kura::cst
