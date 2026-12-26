#include "explain/renderer.h"

#include "explain/kura_highlighter.h"

namespace kura::explain {
struct OSCLink {
  std::string_view text{};
  std::string_view link{};

  OSCLink(std::string_view t, std::string_view l) :
    text(t),
    link(l) {}
  explicit OSCLink(std::string_view l) :
    text(l),
    link(l) {}

  friend auto operator<<(std::ostream& stream, const OSCLink& rhs) -> std::ostream& {
    stream << rang::style::italic << rang::style::underline << rang::fgB::cyan;
    stream << "\033]8;;" << rhs.link << "\033\\" << rhs.text << "\033]8;;\033\\";
    stream << rang::style::reset << rang::fg::reset;
    return stream;
  }
};

void TerminalRenderer::RenderFragment(std::string_view djot, json_t* saved_diag) {
  rang::setControlMode(opts_.color);
  saved_diag_ = saved_diag;
  rendered_source_ = false;
  at_line_start_ = true;
  col_ = 0;

  DjotParserConfig handler{&TerminalRenderer::on_enter_cb, &TerminalRenderer::on_exit_cb,
                           &TerminalRenderer::on_text_cb};
  DjotParse(djot.data(), djot.size(), &handler, this);

  if (saved_diag_ && !rendered_source_)
    RenderSourceSnippet();
  saved_diag_ = nullptr;
}

static constexpr std::string_view trim_ws(std::string_view sv) {
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r'))
    sv.remove_prefix(1);

  while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r'))
    sv.remove_suffix(1);

  return sv;
}

static inline auto ParseCodeBlockKind(const std::string_view rhs) -> CodeBlockKind {
  if (rhs.find("bad") != std::string_view::npos)
    return CodeBlockKind::kBadCodeBlock;
  else if (rhs.find("good") != std::string_view::npos)
    return CodeBlockKind::kGoodCodeBlock;

  return CodeBlockKind::kDefaultCodeBlock;
}

static inline ActiveStyle GetSpanStyle(std::string_view cls) {
  if (cls == ".expected" || cls == ".ok")
    return ActiveStyle::SpanExpected;
  else if (cls == ".found" || cls == ".err")
    return ActiveStyle::SpanFound;
  else if (cls == ".hint")
    return ActiveStyle::SpanHint;
  else if (cls == ".note")
    return ActiveStyle::SpanNote;
  else if (cls == ".notice")
    return ActiveStyle::SpanNotice;

  return ActiveStyle::SpanDefault;
}

static inline void EmitStyle(std::ostream& os, ActiveStyle style) {
  switch (style) {
    case ActiveStyle::None:
      break;

    case ActiveStyle::Heading:
      os << rang::style::bold << rang::fgB::gray;
      break;

    case ActiveStyle::SpanExpected:
      os << rang::style::bold << rang::fg::green;
      break;

    case ActiveStyle::SpanFound:
      os << rang::style::bold << rang::fg::red;
      break;

    case ActiveStyle::SpanHint:
      os << rang::style::bold << rang::fg::yellow;
      break;

    case ActiveStyle::SpanNote:
      os << rang::style::bold << rang::fg::cyan;
      break;

    case ActiveStyle::SpanNotice:
      os << rang::style::bold << rang::fg::yellow;
      break;

    case ActiveStyle::SpanDefault:
      os << rang::fg::cyan;
      break;

    case ActiveStyle::Link:
      os << rang::style::underline << rang::fg::cyan;
      break;

    case ActiveStyle::LinkUrl:
      os << rang::style::dim;
      break;

    case ActiveStyle::CodeInline:
      os << rang::fg::cyan;
      break;

    case ActiveStyle::Strong:
      os << rang::style::bold;
      break;

    case ActiveStyle::Emphasis:
      os << rang::style::italic;
      break;

    case ActiveStyle::CodeBlock:
      os << rang::fg::gray;
      break;
  }
}

static void EmitReset(std::ostream& os) {
  os << rang::style::reset << rang::fg::reset;
}

void TerminalRenderer::RenderSeparator() {
  WriteIndent(opts_.base_indent);
  const size_t rule_len =
      (opts_.max_width > opts_.base_indent + 2) ? std::min<size_t>(opts_.max_width - opts_.base_indent - 2, 72) : 40;
  out_ << rang::style::dim;
  for (size_t i = 0; i < rule_len; ++i) {
    out_ << "─";
  }
  out_ << rang::style::reset << "\n\n";
  at_line_start_ = true;
  col_ = 0;
}

void TerminalRenderer::WriteCodeIndent() {
  return WriteIndent();
}

void TerminalRenderer::WriteLineBreak() {
  FlushWord(false);
  out_ << '\n';
  at_line_start_ = true;
  col_ = 0;
}

void TerminalRenderer::WriteHighlightedKuraLine(std::string_view rhs) {
  return KuraHighlighter::Render(out_, rhs);
}

void TerminalRenderer::PaintSeverity(std::string_view severity, std::string_view text) {
  if (severity == "WARNING") {
    out_ << rang::style::bold << rang::fg::yellow << text << rang::style::reset << rang::fg::reset;
  } else if (severity == "NOTE" || severity == "HELP") {
    out_ << rang::style::bold << rang::fg::cyan << text << rang::style::reset << rang::fg::reset;
  } else {
    out_ << rang::style::bold << rang::fg::red << text << rang::style::reset << rang::fg::reset;
  }
}

void TerminalRenderer::WriteCalloutRail() {
  WriteIndent(opts_.base_indent);
  out_ << rang::style::dim << "│ " << rang::style::reset;
}

void TerminalRenderer::RenderNote(std::string_view title) {
  WriteIndent(opts_.base_indent);
  out_ << rang::style::bold << rang::fg::cyan << "│ ";
  if (opts_.nerd_icons)
    out_ << " ";
  out_ << title << ':' << rang::style::reset << rang::fg::reset << '\n';
  at_line_start_ = true;
  col_ = 0;
}

void TerminalRenderer::RenderCalloutTop(std::string_view title) {
  WriteIndent(opts_.base_indent);
  const size_t total_w =
      (opts_.max_width > opts_.base_indent + 2) ? std::min<size_t>(opts_.max_width - opts_.base_indent - 2, 72) : 40;
  // "╭─ " (3) + title + " " (1)
  const size_t used = 4 + title.size();
  const size_t fill = (total_w > used) ? (total_w - used) : 4;

  out_ << rang::style::dim << "╭─ " << rang::style::reset << rang::style::bold << title << rang::style::reset
       << rang::style::dim << ' ';
  for (size_t i = 0; i < fill; ++i)
    out_ << "─";
  out_ << rang::style::reset << '\n';
}

void TerminalRenderer::RenderCalloutBottom() {
  WriteIndent(opts_.base_indent);
  const size_t total_w =
      (opts_.max_width > opts_.base_indent + 2) ? std::min<size_t>(opts_.max_width - opts_.base_indent - 2, 72) : 40;

  out_ << rang::style::dim << "╰";
  for (size_t i = 1; i < total_w; ++i)
    out_ << "─";
  out_ << rang::style::reset << "\n\n";
  at_line_start_ = true;
  col_ = 0;
}

void TerminalRenderer::WriteSnippetIndent() {
  if (in_callout_) {
    WriteCalloutRail();
  } else {
    WriteIndent(opts_.base_indent);
  }
}

void TerminalRenderer::RenderFixSnippet() {
  rendered_fix_ = true;
  if (!saved_diag_)
    return;

  json_t* j_fix_lines = json_object_get(saved_diag_, "fix_lines");
  if (!j_fix_lines || !json_is_array(j_fix_lines) || json_array_size(j_fix_lines) == 0)
    return;

  const size_t gutter_width = static_cast<size_t>(json_integer_value(json_object_get(saved_diag_, "gutter_width")));
  const std::string gutter(gutter_width, ' ');

  WriteSnippetIndent();
  out_ << rang::style::bold << rang::fg::green << "Fix:" << rang::style::reset << rang::fg::reset << '\n';
  WriteSnippetIndent();
  out_ << '\n';

  size_t idx = 0;
  json_t* j_fline = nullptr;
  json_array_foreach(j_fix_lines, idx, j_fline) {
    const std::string number = json_string_value(json_object_get(j_fline, "number"));
    const char* text = json_string_value(json_object_get(j_fline, "text"));

    WriteSnippetIndent();
    WriteSpaces(gutter.size() - number.size());
    out_ << rang::fg::green << number << " +" << rang::fg::reset << ' ';
    if (text) {
      WriteHighlightedKuraLine(text);
    }
    out_ << '\n';
  }

  at_line_start_ = true;
  col_ = 0;
}

void TerminalRenderer::RenderSourceSnippet() {
  rendered_source_ = true;
  if (!saved_diag_)
    return;

  const char* sev_c = json_string_value(json_object_get(saved_diag_, "severity"));
  const char* code = json_string_value(json_object_get(saved_diag_, "code"));
  const char* file = json_string_value(json_object_get(saved_diag_, "filename"));
  const char* message = json_string_value(json_object_get(saved_diag_, "message"));
  const char* help = json_string_value(json_object_get(saved_diag_, "help"));
  const auto header_line = json_integer_value(json_object_get(saved_diag_, "line"));
  const auto header_col = json_integer_value(json_object_get(saved_diag_, "character"));
  const size_t gutter_width = static_cast<size_t>(json_integer_value(json_object_get(saved_diag_, "gutter_width")));

  const std::string_view severity = sev_c ? sev_c : "ERROR";
  const std::string gutter(gutter_width, ' ');

  WriteSnippetIndent();
  PaintSeverity(severity, std::string(severity) + "[" + (code ? code : "") + "]");
  out_ << ' ' << rang::style::bold << (message ? message : "") << rang::style::reset << '\n';

  // Location: --> examples/counter.kui:89:9
  WriteSnippetIndent();
  if (gutter_width >= 2)
    WriteSpaces(gutter_width - 2);
  out_ << rang::fg::magenta << "--> " << rang::fg::reset << (file ? file : "<unknown>") << ':' << header_line << ':'
       << header_col << '\n';

  WriteSnippetIndent();
  out_ << gutter << rang::fg::magenta << " |" << rang::fg::reset << '\n';

  // Pre-sorted marks & carets
  size_t idx = 0;
  json_t* j_mark = nullptr;
  json_array_foreach(json_object_get(saved_diag_, "marks"), idx, j_mark) {
    if (json_is_true(json_object_get(j_mark, "has_gap"))) {
      WriteSnippetIndent();
      out_ << gutter << rang::fg::magenta << " |" << rang::fg::reset
           << (json_is_true(json_object_get(j_mark, "skipped_lines")) ? " ..." : "") << '\n';
    }

    if (!json_is_true(json_object_get(j_mark, "same_line"))) {
      const std::string number = json_string_value(json_object_get(j_mark, "number"));
      const char* line_text = json_string_value(json_object_get(j_mark, "line_text"));
      WriteSnippetIndent();
      WriteSpaces(gutter.size() - number.size());
      out_ << rang::fg::magenta << number << " |" << rang::fg::reset << ' ';
      if (line_text) {
        WriteHighlightedKuraLine(line_text);
      }
      out_ << '\n';
    }

    const size_t from = static_cast<size_t>(json_integer_value(json_object_get(j_mark, "from")));
    const char* marker = json_string_value(json_object_get(j_mark, "marker"));
    const char* text = json_string_value(json_object_get(j_mark, "text"));
    const bool primary = json_is_true(json_object_get(j_mark, "primary"));

    WriteSnippetIndent();
    out_ << gutter << rang::fg::magenta << " |" << rang::fg::reset << ' ' << std::string(from, ' ');

    if (primary) {
      PaintSeverity(severity, marker ? marker : "^");
    } else {
      out_ << rang::fg::magenta << (marker ? marker : "-") << rang::fg::reset;
    }

    if (text && text[0] != '\0') {
      out_ << ' ';
      if (primary) {
        PaintSeverity(severity, text);
      } else {
        out_ << rang::fg::magenta << text << rang::fg::reset;
      }
    }
    out_ << '\n';
  }

  if (help && help[0] != '\0') {
    WriteSnippetIndent();
    out_ << gutter << rang::fg::magenta << " = " << rang::fg::reset << rang::style::bold << "help" << rang::style::reset
         << ": " << help << '\n';
  }

  WriteSnippetIndent();
  out_ << '\n';
  at_line_start_ = true;
  col_ = 0;
}

void TerminalRenderer::OnLinkBegin() {
  switch (opts_.hyperlink_style) {
    case kStyledHyperlinks:
      ApplyStyle(ActiveStyle::Link);
      break;

    case kOSC8Hyperlinks:
    case kPlainHyperlinks:
    default:
      break;
  }
}

void TerminalRenderer::OnLinkEnd(const std::string_view rhs) {
  if (rhs.empty())
    return;

  switch (opts_.hyperlink_style) {
    case kStyledHyperlinks:
      ResetStyle();
      OnText(" ( ", 3);
      ApplyStyle(ActiveStyle::LinkUrl);
      OnText(rhs.data(), rhs.size());
      ResetStyle();
      OnText(" )", 2);
      return;

    case kOSC8Hyperlinks:
      out_ << OSCLink(rhs) << " ";
      break;

    default:
      break;
  }
}

void TerminalRenderer::ApplyStyle(ActiveStyle style) {
  active_style_ = style;
  if (in_code_block_) {
    EmitStyle(out_, style);
  } else {
    EmitStyle(word_buf_, style);
  }
}

void TerminalRenderer::ResetStyle() {
  active_style_ = ActiveStyle::None;
  if (in_code_block_) {
    EmitReset(out_);
  } else {
    EmitReset(word_buf_);
  }
}

void TerminalRenderer::WriteSpaces(size_t count) {
  for (size_t i = 0; i < count; ++i) {
    out_ << ' ';
  }
}

size_t TerminalRenderer::current_indent_cols() const {
  size_t cols = opts_.base_indent;
  if (in_div_) {
    cols += opts_.tab_width + 2;
  }
  if (in_code_block_) {
    cols += opts_.tab_width + (code_kind_ != CodeBlockKind::kDefaultCodeBlock ? opts_.tab_width * 2 : opts_.tab_width);
  } else if (in_item_) {
    cols += opts_.tab_width * 2;
  }
  return cols;
}

struct Glyph {
  std::string_view nerdfont;
  std::string_view ascii;

  auto operator[](const bool nf) const -> const std::string_view& {
    return nf ? nerdfont : ascii;
  }
};

static const Glyph kBadGlyph = {
    .nerdfont = "",
    .ascii = "-",
};
static const Glyph kGoodGlyph = {
    .nerdfont = "",
    .ascii = "+",
};
static const Glyph kNoGlyph = {
    .nerdfont = " ",
    .ascii = " ",
};

void TerminalRenderer::WriteLinePrefix(bool is_first_item_line) {
resume_code_block:
  WriteIndent(opts_.base_indent);
  size_t prefix_cols = opts_.base_indent;

  if (in_note_) {
    out_ << rang::style::bold << rang::fg::cyan << "│" << rang::style::reset << rang::fg::reset << ' ';
    prefix_cols += opts_.tab_width + 2;
  } else if (in_div_) {
    WriteIndent(1);
    out_ << rang::style::bold << rang::fg::gray << "│" << rang::style::reset << rang::fg::reset << ' ';
    prefix_cols += opts_.tab_width + 2;
  }

  if (in_code_block_) {
    WriteIndent(1);

    if (opts_.line_numbers) {
      if (code_first_line_)
        code_line_num_ = 0;
      out_ << rang::style::dim << rang::fg::gray << std::format("{:>3}", (code_line_num_ + 1)) << rang::fg::reset
           << rang::style::reset << " ";
    }

    if (code_kind_ == CodeBlockKind::kBadCodeBlock) {
      out_ << rang::style::bold << rang::fg::red;
    } else if (code_kind_ == CodeBlockKind::kGoodCodeBlock) {
      out_ << rang::style::bold << rang::fg::green;
    }
    out_ << "│" << rang::style::reset << rang::fg::reset << ' ';

    if (code_first_line_) {
      out_ << rang::style::dim << rang::fg::gray;
      out_ << "//";
      out_ << rang::fg::reset << rang::style::reset << " ";

      if (code_kind_ == CodeBlockKind::kBadCodeBlock) {
        out_ << rang::style::bold << rang::fg::red;
        out_ << kBadGlyph[opts_.nerd_icons];
      } else if (code_kind_ == CodeBlockKind::kGoodCodeBlock) {
        out_ << rang::style::bold << rang::fg::green;
        out_ << kGoodGlyph[opts_.nerd_icons];
      }

      out_ << rang::style::reset << rang::fg::reset << ' ';
      out_ << rang::style::dim << rang::fg::gray;

      if (code_kind_ == CodeBlockKind::kBadCodeBlock) {
        out_ << "don't do this";
      } else if (code_kind_ == CodeBlockKind::kGoodCodeBlock) {
        out_ << "do this";
      }

      out_ << rang::fg::reset << rang::style::reset << " ";
      out_ << rang::style::reset << rang::fg::reset << ' ';

      code_first_line_ = false;
      code_line_num_++;
      prefix_cols += opts_.tab_width * 2;
      out_ << "\n";
      goto resume_code_block;
    }

    code_first_line_ = false;
    prefix_cols += opts_.tab_width * 2;
    code_line_num_++;
  }

  col_ = prefix_cols;
  at_line_start_ = false;
}

void TerminalRenderer::FlushWord(bool trailing_space) {
  const std::string word_str = word_buf_.str();
  if (word_str.empty() && word_visible_len_ == 0 && !trailing_space)
    return;

  if (at_line_start_) {
    WriteLinePrefix(false);
  }

  const size_t min_wrap_col = current_indent_cols() + 1;
  if (col_ > min_wrap_col && (col_ + word_visible_len_ > opts_.max_width)) {
    out_ << '\n';
    WriteLinePrefix(false);
    if (active_style_ != ActiveStyle::None) {
      EmitStyle(out_, active_style_);
    }
  }

  if (!word_str.empty()) {
    out_ << word_str;
    col_ += word_visible_len_;
    word_buf_.str("");
    word_buf_.clear();
    word_visible_len_ = 0;
  }

  if (trailing_space && !at_line_start_) {
    if (col_ + 1 <= opts_.max_width) {
      out_ << ' ';
      col_ += 1;
    } else {
      out_ << '\n';
      at_line_start_ = true;
      col_ = 0;
    }
  }
}

void TerminalRenderer::OnEnter(DjotEvent* ev) {
  switch (ev->kind) {
    case kDjotHeading:
      ApplyStyle(ActiveStyle::Heading);
      break;

    case kDjotHardBreak:
      WriteLineBreak();
      break;

    case kDjotSoftBreak:
      if (in_div_ || in_note_) {
        WriteLineBreak();
      } else {
        FlushWord(true);
      }
      break;

    case kDjotBreak:
      RenderSeparator();
      break;

    case kDjotSpan:
      in_span_ = true;
      ApplyStyle(GetSpanStyle({ev->arg, ev->arg_len}));
      break;

    case kDjotLink: {
      OnLinkBegin();
      break;
    }

    case kDjotCodeInline:
      if (!in_span_)
        ApplyStyle(ActiveStyle::CodeInline);
      break;

    case kDjotStrong:
      ApplyStyle(ActiveStyle::Strong);
      break;

    case kDjotEmphasis:
      ApplyStyle(ActiveStyle::Emphasis);
      break;

    case kDjotDiv: {
      std::string_view div_cls(ev->arg, ev->arg_len);
      if (div_cls == "callout") {
        in_callout_ = true;
        if (saved_diag_) {
          RenderCalloutTop();
        }
        break;
      }

      if (div_cls == "note") {
        in_note_ = true;
        RenderNote();
        break;
      }

      if (div_cls == "source") {
        in_source_div_ = true;
        RenderSourceSnippet();
        break;
      }

      if (div_cls == "fix") {
        in_source_div_ = true;
        RenderFixSnippet();
        break;
      }

      in_div_ = true;
      if (ev->arg_len > 0) {
        WriteIndent(opts_.base_indent);
        out_ << rang::style::bold << rang::fg::gray << "│ ";
        if (opts_.nerd_icons && div_cls == "tip")
          out_ << " ";

        out_ << div_cls << ':' << rang::style::reset << rang::fg::reset << '\n';
      }

      at_line_start_ = true;
      break;
    }

    case kDjotList:
      in_list_ = true;
      break;

    case kDjotListItem:
      in_item_ = true;
      WriteLinePrefix(true);
      break;

    case kDjotCodeBlock: {
      std::string_view arg = trim_ws({ev->arg, ev->arg_len});
      if (auto pos = arg.find_first_of(" \t{"); pos != std::string_view::npos) {
        code_lang_ = std::string(trim_ws(arg.substr(0, pos)));
        auto inline_kind = ParseCodeBlockKind(arg.substr(pos));
        code_kind_ = (inline_kind != CodeBlockKind::kDefaultCodeBlock) ? inline_kind : pending_code_kind_;
      } else {
        code_lang_ = std::string(arg);
        code_kind_ = pending_code_kind_;
      }
      pending_code_kind_ = CodeBlockKind::kDefaultCodeBlock;
      code_line_.clear();
      in_code_block_ = true;
      at_line_start_ = true;
      code_first_line_ = true;
      break;
    }

    default:
      break;
  }
}

void TerminalRenderer::OnExit(DjotEvent* ev) {
  switch (ev->kind) {
    case kDjotHeading:
    case kDjotParagraph:
      FlushWord(false);
      ResetStyle();
      out_ << '\n';
      if (in_div_)
        WriteLinePrefix(false);  // keeps the `│` rail on blank lines between paragraphs!
      out_ << '\n';
      at_line_start_ = true;
      pending_code_kind_ = CodeBlockKind::kDefaultCodeBlock;
      col_ = 0;
      break;

    case kDjotListItem:
      FlushWord(false);
      ResetStyle();
      out_ << '\n';
      in_item_ = false;
      at_line_start_ = true;
      col_ = 0;
      break;

    case kDjotList:
      in_list_ = false;
      out_ << '\n';
      break;

    case kDjotSpan:
      in_span_ = false;
      ResetStyle();
      break;

    case kDjotLink:
      OnLinkEnd(std::string_view(ev->arg, ev->arg_len));
      break;

    case kDjotCodeInline:
      if (!in_span_)
        ResetStyle();
      break;

    case kDjotStrong:
    case kDjotEmphasis:
      ResetStyle();
      break;

    case kDjotDiv:
      if (in_source_div_) {
        in_source_div_ = false;
        break;
      }

      if (in_callout_) {
        in_callout_ = false;
        if (saved_diag_) {
          RenderCalloutBottom();
        }
        break;
      }

      if (in_note_) {
        in_note_ = false;
        out_ << "\n";
        at_line_start_ = true;
        col_ = 0;
        break;
      }

      in_div_ = false;
      out_ << '\n';
      at_line_start_ = true;
      break;

    case kDjotCodeBlock:
      if (!code_line_.empty())
        FlushCodeLine();

      in_code_block_ = false;
      code_kind_ = CodeBlockKind::kDefaultCodeBlock;
      active_style_ = ActiveStyle::None;
      ResetStyle();
      code_lang_.clear();
      out_ << '\n';
      at_line_start_ = true;
      col_ = 0;
      break;

    default:
      break;
  }
}

void TerminalRenderer::FlushCodeLine() {
  WriteLinePrefix(false);
  if (code_lang_ == "kura") {
    WriteHighlightedKuraLine(code_line_);
  } else {
    EmitStyle(out_, ActiveStyle::CodeBlock);
    out_ << code_line_;
    EmitReset(out_);
  }

  out_ << '\n';
  code_line_.clear();
  at_line_start_ = true;
}

void TerminalRenderer::OnText(const char* text, size_t len) {
  if (in_code_block_) {
    for (size_t i = 0; i < len; ++i) {
      if (text[i] == '\r') {
        continue;
      } else if (text[i] == '\t') {
        if (opts_.use_tabs) {
          code_line_ += '\t';
        } else {
          code_line_.append(opts_.tab_width, ' ');
        }
      } else if (text[i] == '\n') {
        FlushCodeLine();
      } else {
        code_line_ += text[i];
      }
    }

    return;
  }

  for (size_t i = 0; i < len; ++i) {
    char ch = text[i];
    if (ch == '\r') {
      continue;
    } else if (ch == '\n') {
      WriteLineBreak();
      FlushWord(false);
      out_ << '\n';
      at_line_start_ = true;
    } else if (ch == ' ' || ch == '\t') {
      FlushWord(true);
    } else {
      word_buf_ << ch;
      if ((static_cast<uint8_t>(ch) & 0xC0) != 0x80) {
        word_visible_len_++;
      }
    }
  }
}

static inline auto GetPagerCommand() -> std::optional<std::string> {
  const char* pager_env = std::getenv("PAGER");
  if (pager_env && pager_env[0] == '\0')
    return std::nullopt;

#if defined(_WIN32)

  std::string pager_cmd = pager_env ? pager_env : "more";

#else

  if (!std::getenv("LESSUTFCHARDEF"))
    setenv("LESSUTFCHARDEF", "E000-F8FF:p,F0000-FFFFD:p,100000-10FFFD:p", 0);

  std::string pager_cmd = pager_env ? pager_env : "less -FRX";
  if (pager_env && std::string_view(pager_env) == "less" && !std::getenv("LESS"))
    pager_cmd = "less -FRX";

#endif

  return pager_cmd;
}

static inline auto RenderToPager(const std::string_view rhs) -> bool {
  const auto pager_cmd = GetPagerCommand();
  if (!pager_cmd)
    return false;

  FILE* pipe = popen(pager_cmd->c_str(), "w");
  if (!pipe)
    return false;

  std::fwrite(rhs.data(), 1, rhs.size(), pipe);
  pclose(pipe);
  return true;
}

void RenderWithPager(std::string_view rendered, RenderOptions opts, std::ostream& os) {
  const bool is_tty = cli::IsTty();
  const size_t line_count = static_cast<size_t>(std::count(rendered.begin(), rendered.end(), '\n'));
  const size_t term_height = cli::GetTerminalHeight();

  if (!is_tty || line_count + 2 < term_height) {
    os << rendered << std::endl;
    return;
  }

  if (!RenderToPager(rendered)) {
    os << rendered << std::endl;
    return;
  }
}

void ListErrorCodes(RenderOptions opts, std::span<const DocIndexEntry> index, std::ostream& os) {
  const bool is_tty = cli::IsTty();
  if (opts.color == rang::control::Auto)
    opts.color = is_tty ? rang::control::Force : rang::control::Off;
  rang::setControlMode(opts.color);

  if (index.empty()) {
    os << "\n No error codes available.\n\n";
    return;
  }

  size_t max_code_len = 0;
  size_t max_title_len = 0;
  for (const auto& entry : index) {
    max_code_len = std::max(max_code_len, entry.code.size());
    max_title_len = std::max(max_title_len, entry.title.size());
  }

  std::ostringstream buf{};
  buf << '\n';

  for (const auto& entry : index) {
    for (size_t i = 0; i < opts.base_indent; ++i) {
      buf << ' ';
    }

    buf << rang::style::bold << rang::fg::magenta << entry.code << rang::style::reset << rang::fg::reset;

    {
      // Pad column to align titles
      const size_t pad = (max_code_len - entry.code.size()) + opts.tab_width;
      for (size_t i = 0; i < pad; ++i) {
        buf << ' ';
      }
    }

    buf << rang::style::bold << entry.title << rang::style::reset << rang::fg::reset;

    {
      // Pad column to align titles
      const size_t pad = (max_title_len - entry.title.size()) + opts.tab_width;
      for (size_t i = 0; i < pad; ++i) {
        buf << ' ';
      }
    }

    buf << rang::fg::gray << entry.desc << rang::fg::reset << '\n';
  }

  buf << '\n';

  const std::string rendered = buf.str();
  return RenderWithPager(rendered, opts, os);
}
}  // namespace kura::explain
