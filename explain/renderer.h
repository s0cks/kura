#ifndef KURA_EXPLAIN_RENDERER_H
#define KURA_EXPLAIN_RENDERER_H

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <jansson.h>
#include <ostream>
#include <rang.hpp>
#include <sstream>
#include <string>
#include <string_view>

#include "cli/cli.h"

#if defined(_WIN32)
#include <io.h>
#define isatty _isatty
#define fileno _fileno
#define popen  _popen
#define pclose _pclose
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

#include "djot.h"
#include "explain/index.h"

namespace kura::explain {
using namespace djot;

enum HyperlinkStyle {
  kPlainHyperlinks,
  kStyledHyperlinks,
  kOSC8Hyperlinks,

  kDefaultHyperlinkStyle = kOSC8Hyperlinks,
};

struct RenderOptions {
  rang::control color = rang::control::Auto;
  size_t max_width = cli::GetTerminalWidth();
  size_t tab_width = 2;
  size_t base_indent = 1;
  bool use_tabs = false;
  bool line_numbers = true;
  bool nerd_icons = false;
  HyperlinkStyle hyperlink_style = kDefaultHyperlinkStyle;
};

enum class ActiveStyle {
  None,
  Heading,
  SpanExpected,
  SpanFound,
  SpanHint,
  SpanNote,
  SpanDefault,
  SpanNotice,
  Link,
  LinkUrl,
  CodeInline,
  Strong,
  Emphasis,
  CodeBlock,
};

enum class CodeBlockKind {
  kDefaultCodeBlock,
  kGoodCodeBlock,
  kBadCodeBlock,
};

class TerminalRenderer {
 private:
  CodeBlockKind pending_code_kind_ = CodeBlockKind::kDefaultCodeBlock;
  CodeBlockKind code_kind_ = CodeBlockKind::kDefaultCodeBlock;
  json_t* saved_diag_ = nullptr;
  bool in_source_div_ = false;
  bool rendered_source_ = false;
  bool rendered_fix_ = false;
  std::ostream& out_;
  RenderOptions opts_;
  std::string code_lang_{};
  std::string code_line_{};

  bool in_div_ = false;
  bool in_callout_ = false;
  bool in_note_ = false;
  bool in_list_ = false;
  bool in_item_ = false;
  bool in_span_ = false;
  bool in_code_block_ = false;
  bool in_link_ = false;
  bool at_line_start_ = true;
  bool code_first_line_ = false;
  size_t code_line_num_ = 0;
  size_t col_ = 0;

  ActiveStyle active_style_ = ActiveStyle::None;
  std::string link_url_;
  std::string link_text_{};
  std::ostringstream word_buf_;
  size_t word_visible_len_ = 0;

  size_t current_indent_cols() const;
  void OnLinkBegin();
  void OnLinkEnd(const std::string_view rhs);
  void ApplyStyle(ActiveStyle style);
  void FlushCodeLine();
  void FlushWord(bool trailing_space);
  void OnEnter(DjotEvent* ev);
  void OnExit(DjotEvent* ev);
  void OnText(const char* text, size_t len);
  void PaintSeverity(std::string_view severity, std::string_view text);
  void RenderCalloutBottom();
  void RenderCalloutTop(std::string_view title = "Your Code");
  void RenderFixSnippet();
  void RenderNote(std::string_view title = "note");
  void RenderSourceSnippet();
  void ResetStyle();
  void WriteCalloutRail();
  void WriteCodeIndent();
  void WriteHighlightedKuraLine(std::string_view line);
  void WriteLineBreak();
  void WriteLinePrefix(bool is_first_item_line = false);
  void WriteSnippetIndent();
  void WriteSpaces(size_t count);

  inline void WriteIndent(const int num = 1) {
    if (opts_.use_tabs) {
      for (auto i = 0; i < num; i++)
        out_ << '\t';
    } else {
      WriteSpaces(opts_.tab_width * num);
    }
  }

  static inline void on_enter_cb(DjotEvent* ev, void* ud) {
    static_cast<TerminalRenderer*>(ud)->OnEnter(ev);
  }

  static inline void on_exit_cb(DjotEvent* ev, void* ud) {
    static_cast<TerminalRenderer*>(ud)->OnExit(ev);
  }

  static inline void on_text_cb(const char* t, size_t l, void* ud) {
    static_cast<TerminalRenderer*>(ud)->OnText(t, l);
  }

 public:
  explicit TerminalRenderer(std::ostream& out = std::cout, RenderOptions options = {}) :
    out_(out),
    opts_(options) {}

  void RenderSeparator();
  void RenderFragment(std::string_view djot, json_t* saved_diag = nullptr);

  void Render(std::string_view djot, json_t* saved_diag = nullptr) {
    rang::setControlMode(opts_.color);
    out_ << '\n';
    RenderFragment(djot, saved_diag);
    out_.flush();
  }
};

void RenderWithPager(std::string_view rendered, RenderOptions opts = {}, std::ostream& stream = std::cout);
void ListErrorCodes(RenderOptions opts = {}, std::span<const DocIndexEntry> index = detail::doc_index(),
                    std::ostream& stream = std::cout);
}  // namespace kura::explain

#endif  // KURA_EXPLAIN_RENDERER_H
