#include "compiler/diagnostic/diagnostic.h"

#include <algorithm>
#include <cstdio>
#include <ostream>
#include <rang.hpp>
#include <sstream>

#include "compiler/diagnostic/suppression.h"

namespace kura {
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

static inline auto PascalToKebabMatch(std::string_view pascal, std::string_view input) -> bool {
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

static inline auto Trim(std::string_view value) -> std::string_view {
  while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())))
    value.remove_prefix(1);
  while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
    value.remove_suffix(1);
  return value;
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

auto MakeAddIgnoreEdit(const SourceFile& source, const Diagnostic& d) -> kura::TextEdit {
  const auto pos = source.GetPosition(d.span.begin);
  const Span line_span = source.GetLineSpan(pos.line);
  const std::string code_str = ToString(d.code);

  if (pos.line > 0) {
    const Span prev_span = source.GetLineSpan(pos.line - 1);
    if (auto edit = TryAppendToExistingIgnore(source, prev_span, "kura-ignore-next-line", code_str))
      return *edit;
  }

  if (auto edit = TryAppendToExistingIgnore(source, line_span, "kura-ignore", code_str))
    return *edit;

  const std::string_view line_text = source.GetText(line_span);
  size_t indent_len = 0;
  while (indent_len < line_text.size() && (line_text[indent_len] == ' ' || line_text[indent_len] == '\t'))
    ++indent_len;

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
}  // namespace kura
