#include <rang.hpp>

#include "compiler/diagnostic/diagnostic.h"
#include "compiler/diagnostic/severity.h"

namespace kura {

namespace {
auto Digits(uint32_t value) -> size_t {
  size_t digits = 1;
  while (value >= 10) {
    value /= 10;
    digits++;
  }
  return digits;
}

struct Line {
  std::string text{};
  std::vector<uint32_t> display_column{};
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

    if ((c & 0xC0) != 0x80)
      column++;
  }

  line.display_column.push_back(column);
  return line;
}
}  // namespace

static inline auto CodeToString(const DiagnosticCode code) -> std::string {
  char buffer[8];
  std::snprintf(buffer, sizeof(buffer), "K%04lu", code);
  return buffer;
}

auto ToString(const DiagnosticCode code) -> std::string {
  return CodeToString(code);
}

static inline auto CreateGutter(const SourceFile& source, const Diagnostic& d) -> std::string {
  auto last_line = source.GetPosition(d.span.begin).line + 1;
  for (const auto& label : d.labels)
    last_line = std::max(last_line, source.GetPosition(label.span.begin).line + 1);

  return std::string(Digits(last_line), ' ');
}

void DiagnosticRenderer::Render(const SourceFile& source, const Diagnostic& d) {
  gutter_ = CreateGutter(source, d);
  const auto begin = source.GetPosition(d.span.begin);

  Paint(d.severity, stream(), ToString(d.severity));
  stream() << "[" << CodeToString(d.code) << "] ";
  bold(d.message);
  stream() << "\n";

  magenta("--> ");
  stream() << source.GetName() << ":" << begin << "\n";

  stream() << gutter_;
  magenta(" |");
  stream() << "\n";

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
      stream() << gutter_;
      magenta(" |");
      stream() << (start.line > previous_line + 1 ? " ..." : "") << '\n';
    }

    const auto same_line = previous_line == start.line;
    previous_line = start.line;
    const auto line_span = source.GetLineSpan(start.line);
    const auto line = ExpandLine(source.GetText(line_span), opts_.tab_width);
    const auto number = std::to_string(start.line + 1);
    if (!same_line) {
      stream() << std::string(gutter_.size() - number.size(), ' ');
      magenta(number + " |");
      stream() << " " << line.text << "\n";
    }

    const auto first = std::min<size_t>(start.column, line.display_column.size() - 1);
    const auto end_offset = std::min(mark.span.end, line_span.end);
    const auto end_column = std::min<size_t>(end_offset - line_span.begin, line.display_column.size() - 1);
    const auto from = line.display_column[first];
    auto to = line.display_column[std::max(first, end_column)];
    if (to <= from)
      to = from + 1;

    const auto marker = std::string(to - from, mark.primary ? '^' : '-');
    stream() << gutter_;
    magenta(" |");
    stream() << ' ' << std::string(from, ' ');
    if (mark.primary) {
      Paint(d.severity, stream(), marker);
    } else {
      magenta(marker);
    }

    stream() << " ";
    if (!mark.text->empty()) {
      if (mark.primary) {
        Paint(d.severity, stream(), *mark.text);
      } else {
        magenta(*mark.text);
      }
    }

    stream() << '\n';
  }

  if (!d.help.empty())
    RenderHelp(d.help);

  RenderAllNotes(d.notes);
  if (opts_.show_explain)
    RenderExplain(d);
}

void DiagnosticRenderer::RenderHelp(const Diagnostic::Help& rhs) {
  stream() << gutter_;
  magenta(" = ");
  bold("help: ");
  stream() << rhs << "\n";
}

void DiagnosticRenderer::RenderNote(const Diagnostic::Note& rhs) {
  stream() << gutter_;
  magenta(" = ");
  bold("note: ");
  stream() << rhs << "\n";
}

void DiagnosticRenderer::RenderExplain(const Diagnostic& d) {
  stream() << gutter_;
  magenta(" = ");
  bold("note: ");
  stream() << "run `kura explain " << CodeToString(d.code) << "` or `kura explain --last` for more details" << "\n";
}
}  // namespace kura
