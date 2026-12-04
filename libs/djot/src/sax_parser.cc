#include "djot.h"

namespace djot {
static inline bool djot_is_block_attr(const char* line, size_t len, const char** inner, size_t* inner_len) {
  while (len > 0 && (*line == ' ' || *line == '\t')) {
    line++;
    len--;
  }

  while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t')) {
    len--;
  }

  if (len >= 3 && line[0] == '{' && line[len - 1] == '}') {
    if (memchr(line + 1, '{', len - 2) != NULL || memchr(line + 1, '}', len - 2) != NULL) {
      return false;
    }

    *inner = line + 1;
    *inner_len = len - 2;
    return true;
  }

  return false;
}

static inline bool djot_is_thematic_break(const char* line, size_t len) {
  char marker = 0;
  size_t count = 0;
  for (size_t i = 0; i < len; ++i) {
    char c = line[i];
    if (c == ' ' || c == '\t') {
      continue;
    }
    if (c == '-' || c == '*' || c == '_') {
      if (marker == 0) {
        marker = c;
      } else if (c != marker) {
        return false;
      }
      count++;
    } else {
      return false;
    }
  }
  return count >= 3;
}

static inline void djot_emit_text(const DjotParserConfig* h, const char* s, size_t len, void* data) {
  if (len > 0 && h->on_text) {
    h->on_text(s, len, data);
  }
}

static inline void djot_parse_inline(const DjotParserConfig* h, const char* s, size_t len, void* data) {
  size_t i = 0;
  size_t text_start = 0;

  while (i < len) {
    // 1. Backslash escape
    if (s[i] == '\\' && i + 1 < len) {
      djot_emit_text(h, s + text_start, i - text_start, data);
      djot_emit_text(h, s + i + 1, 1, data);
      i += 2;
      text_start = i;
      continue;
    }

    // 2. Bracketed constructs: [content]{.class} OR [label](url)
    if (s[i] == '[') {
      const char* close_b = (const char*)memchr(s + i + 1, ']', len - (i + 1));
      if (close_b && (size_t)(close_b - s + 1) < len) {
        char next_ch = close_b[1];  // <-- [1] index after ']'

        // 2a. Semantic Span: [content]{.class}
        if (next_ch == '{') {
          const char* attr = close_b + 2;
          const char* close_brace = (const char*)memchr(attr, '}', len - (size_t)(attr - s));
          if (close_brace) {
            djot_emit_text(h, s + text_start, i - text_start, data);
            DjotEvent ev = {.kind = kDjotSpan, .level = 0, .arg = attr, .arg_len = (size_t)(close_brace - attr)};
            if (h->on_enter)
              h->on_enter(&ev, data);
            djot_parse_inline(h, s + i + 1, (size_t)(close_b - (s + i + 1)), data);
            if (h->on_exit)
              h->on_exit(&ev, data);

            i = (size_t)(close_brace - s) + 1;
            text_start = i;
            continue;
          }
        }

        // 2b. Link: [label](url) OR [label][ref] / [ref][]
        if (next_ch == '(' || next_ch == '[') {
          const char close_delim = (next_ch == '(') ? ')' : ']';
          const char* target = close_b + 2;
          const char* close_target = (const char*)memchr(target, close_delim, len - (size_t)(target - s));
          if (close_target) {
            djot_emit_text(h, s + text_start, i - text_start, data);
            // Prefix reference targets with '\x01' (or check `next_ch == '['`) so `OnEnter` sets `reference_label`
            DjotEvent ev = {
                .kind = kDjotLink,
                .level = (next_ch == '[') ? 1 : 0,  // level == 1 signals reference/intra-doc link!
                .arg = target,
                .arg_len = (size_t)(close_target - target),
            };
            if (h->on_enter)
              h->on_enter(&ev, data);
            djot_parse_inline(h, s + i + 1, (size_t)(close_b - (s + i + 1)), data);
            if (h->on_exit)
              h->on_exit(&ev, data);

            i = (size_t)(close_target - s) + 1;
            text_start = i;
            continue;
          }
        }
      }
    }

    // 3. Inline Verbatim Code: `code`
    if (s[i] == '`') {
      const char* end = (const char*)memchr(s + i + 1, '`', len - (i + 1));
      if (end) {
        djot_emit_text(h, s + text_start, i - text_start, data);
        DjotEvent ev = {.kind = kDjotCodeInline};
        if (h->on_enter)
          h->on_enter(&ev, data);
        djot_emit_text(h, s + i + 1, (size_t)(end - (s + i + 1)), data);
        if (h->on_exit)
          h->on_exit(&ev, data);

        i = (size_t)(end - s) + 1;
        text_start = i;
        continue;
      }
    }

    // 4. Strong (*text*) & Emphasis (_text_)
    if ((s[i] == '*' || s[i] == '_') && i + 1 < len && s[i + 1] != ' ') {
      char delim = s[i];
      const char* end = (const char*)memchr(s + i + 1, delim, len - (i + 1));
      if (end && end > s + i + 1 && end[-1] != ' ') {
        djot_emit_text(h, s + text_start, i - text_start, data);
        DjotEvent ev = {.kind = (delim == '*') ? kDjotStrong : kDjotEmphasis};
        if (h->on_enter)
          h->on_enter(&ev, data);
        djot_parse_inline(h, s + i + 1, (size_t)(end - (s + i + 1)), data);
        if (h->on_exit)
          h->on_exit(&ev, data);

        i = (size_t)(end - s) + 1;
        text_start = i;
        continue;
      }
    }

    i++;
  }

  djot_emit_text(h, s + text_start, len - text_start, data);
}

static inline void djot_close_inline_blocks(const DjotParserConfig* h, bool* in_para, bool* in_item, bool* in_list,
                                            void* data) {
  DjotEvent para_ev = {.kind = kDjotParagraph};
  DjotEvent item_ev = {.kind = kDjotListItem};
  DjotEvent list_ev = {.kind = kDjotList};

  if (*in_para) {
    if (h->on_exit)
      h->on_exit(&para_ev, data);

    *in_para = false;
  }
  if (*in_item) {
    if (h->on_exit)
      h->on_exit(&item_ev, data);

    *in_item = false;
  }
  if (*in_list) {
    if (h->on_exit)
      h->on_exit(&list_ev, data);

    *in_list = false;
  }
}

bool DjotParse(const char* doc, const size_t doc_len, const DjotParserConfig* h, void* data) {
  size_t line_num = 1;
  DjotEvent doc_ev = {.kind = kDjotDocument};
  DjotEvent code_ev = {.kind = kDjotCodeBlock};
  DjotEvent div_ev = {.kind = kDjotDiv};
  DjotEvent para_ev = {.kind = kDjotParagraph};
  DjotEvent list_ev = {.kind = kDjotList};
  DjotEvent item_ev = {.kind = kDjotListItem};

  if (h->on_enter)
    h->on_enter(&doc_ev, data);

  bool in_code = false;
  size_t div_colons[8] = {0};
  size_t div_depth = 0;
  bool in_para = false;
  bool in_list = false;
  bool in_item = false;

  const char* pending_attr = NULL;
  size_t pending_attr_len = 0;
  char code_arg_buf[256];

  size_t pos = 0;
  while (pos < doc_len) {
    const char* line = doc + pos;
    const char* nl = (const char*)memchr(line, '\n', doc_len - pos);
    size_t len = nl ? (size_t)(nl - line) : (doc_len - pos);
    pos += nl ? (len + 1) : len;

    const size_t curr_line = line_num;
    if (nl)
      line_num++;

    if (len > 0 && line[len - 1] == '\r')
      len--;

    // 0. Block Attribute Line: `{.bad}` or `{.good}` before a block
    if (!in_code && !in_item && !in_list) {
      const char* attr_inner = NULL;
      size_t attr_inner_len = 0;
      if (djot_is_block_attr(line, len, &attr_inner, &attr_inner_len)) {
        djot_close_inline_blocks(h, &in_para, &in_item, &in_list, data);
        pending_attr = attr_inner;
        pending_attr_len = attr_inner_len;
        continue;
      }
    }

    // 1. Fenced Code Block (```lang)
    if (len >= 3 && strncmp(line, "```", 3) == 0) {
      djot_close_inline_blocks(h, &in_para, &in_item, &in_list, data);
      if (!in_code) {
        in_code = true;
        const char* lang = line + 3;
        size_t lang_len = len - 3;
        while (lang_len > 0 && (*lang == ' ' || *lang == '\t')) {
          lang++;
          lang_len--;
        }
        while (lang_len > 0 && (lang[lang_len - 1] == ' ' || lang[lang_len - 1] == '\t')) {
          lang_len--;
        }

        if (pending_attr && pending_attr_len > 0 && (lang_len + pending_attr_len + 3) < sizeof(code_arg_buf)) {
          memcpy(code_arg_buf, lang, lang_len);
          code_arg_buf[lang_len] = '{';
          memcpy(code_arg_buf + lang_len + 1, pending_attr, pending_attr_len);
          code_arg_buf[lang_len + 1 + pending_attr_len] = '}';
          code_ev.arg = code_arg_buf;
          code_ev.arg_len = lang_len + pending_attr_len + 2;
        } else {
          code_ev.arg = lang;
          code_ev.arg_len = lang_len;
        }
        pending_attr = NULL;
        pending_attr_len = 0;

        code_ev.level = curr_line;
        if (h->on_enter)
          h->on_enter(&code_ev, data);
      } else {
        in_code = false;
        if (h->on_exit)
          h->on_exit(&code_ev, data);
      }

      continue;
    }

    if (in_code) {
      djot_emit_text(h, line, len, data);
      djot_emit_text(h, "\n", 1, data);
      continue;
    }

    // If a pending `{...}` line was NOT followed by a code block (e.g. blank line or text),
    // flush it as a normal paragraph line so standalone `{...}` text isn't swallowed.
    if (pending_attr != NULL) {
      const char* raw_brace_line = pending_attr - 1;
      size_t raw_brace_len = pending_attr_len + 2;
      pending_attr = NULL;
      pending_attr_len = 0;

      in_para = true;
      if (h->on_enter)
        h->on_enter(&para_ev, data);
      djot_parse_inline(h, raw_brace_line, raw_brace_len, data);

      if (len == 0) {
        djot_close_inline_blocks(h, &in_para, &in_item, &in_list, data);
        continue;
      }
    }

    // 2. Div Block (::: note / :::: callout)
    if (len >= 3 && strncmp(line, ":::", 3) == 0) {
      djot_close_inline_blocks(h, &in_para, &in_item, &in_list, data);

      size_t colons = 0;
      while (colons < len && line[colons] == ':')
        colons++;

      const char* cls = line + colons;
      size_t cls_len = len - colons;
      while (cls_len > 0 && (*cls == ' ' || *cls == '\t')) {
        cls++;
        cls_len--;
      }
      while (cls_len > 0 && (cls[cls_len - 1] == ' ' || cls[cls_len - 1] == '\t')) {
        cls_len--;
      }

      // Closing fence: no class label and matches (or exceeds) the top open div's colon count
      if (cls_len == 0 && div_depth > 0 && colons >= div_colons[div_depth - 1]) {
        div_depth--;
        div_ev.arg = NULL;
        div_ev.arg_len = 0;
        if (h->on_exit)
          h->on_exit(&div_ev, data);
      } else if (div_depth < 8) {
        div_colons[div_depth++] = colons;
        div_ev.arg = cls;
        div_ev.arg_len = cls_len;
        if (h->on_enter)
          h->on_enter(&div_ev, data);
      }

      continue;
    }

    // 3. Blank line closes active paragraph / list
    if (len == 0) {
      djot_close_inline_blocks(h, &in_para, &in_item, &in_list, data);
      continue;
    }

    // 3b. Thematic Break (---, ***, ___)
    if (djot_is_thematic_break(line, len)) {
      djot_close_inline_blocks(h, &in_para, &in_item, &in_list, data);
      DjotEvent hr_ev = {.kind = kDjotBreak};
      if (h->on_enter)
        h->on_enter(&hr_ev, data);
      if (h->on_exit)
        h->on_exit(&hr_ev, data);
      continue;
    }

    // 4. Heading (# Title)
    if (line[0] == '#') {
      size_t lvl = 0;
      while (lvl < len && line[lvl] == '#')
        lvl++;
      if (lvl <= 6 && lvl < len && line[lvl] == ' ') {
        djot_close_inline_blocks(h, &in_para, &in_item, &in_list, data);
        DjotEvent head_ev = {.kind = kDjotHeading, .level = (int)lvl};
        if (h->on_enter)
          h->on_enter(&head_ev, data);
        djot_parse_inline(h, line + lvl + 1, len - lvl - 1, data);
        if (h->on_exit)
          h->on_exit(&head_ev, data);
        continue;
      }
    }

    // 5. Bullet List Item (- item or * item)
    if (len >= 2 && (line[0] == '-' || line[0] == '*') && line[1] == ' ') {
      if (in_para) {
        if (h->on_exit)
          h->on_exit(&para_ev, data);
        in_para = false;
      }
      if (in_item) {
        if (h->on_exit)
          h->on_exit(&item_ev, data);
        in_item = false;
      }
      if (!in_list) {
        in_list = true;
        if (h->on_enter)
          h->on_enter(&list_ev, data);
      }
      in_item = true;
      if (h->on_enter)
        h->on_enter(&item_ev, data);
      djot_parse_inline(h, line + 2, len - 2, data);
      continue;
    }

    // 6. List item continuation line (indented by 2+ spaces while in_item)
    if (in_item && len >= 2 && line[0] == ' ' && line[1] == ' ') {
      const char* trimmed = line;
      size_t trimmed_len = len;
      while (trimmed_len > 0 && *trimmed == ' ') {
        trimmed++;
        trimmed_len--;
      }
      djot_emit_text(h, " ", 1, data);
      djot_parse_inline(h, trimmed, trimmed_len, data);
      continue;
    }

    // 7. Regular Paragraph Line
    if (in_item || in_list)
      djot_close_inline_blocks(h, &in_para, &in_item, &in_list, data);

    if (!in_para) {
      in_para = true;
      if (h->on_enter)
        h->on_enter(&para_ev, data);
    } else {
      DjotEvent sb_ev = {.kind = kDjotSoftBreak};
      if (h->on_enter)
        h->on_enter(&sb_ev, data);
      if (h->on_exit)
        h->on_exit(&sb_ev, data);
    }

    // Check for trailing backslash (hard break) at the end of the line
    bool has_hard_break = false;
    if (len > 0 && line[len - 1] == '\\') {
      // Make sure the backslash itself isn't escaped (e.g. `\\`)
      size_t slashes = 0;
      while (slashes < len && line[len - 1 - slashes] == '\\') {
        slashes++;
      }
      if (slashes % 2 == 1) {
        has_hard_break = true;
        len--;  // Strip the trailing `\` before parsing inline content
      }
    }

    djot_parse_inline(h, line, len, data);

    if (has_hard_break) {
      DjotEvent hb_ev = {.kind = kDjotHardBreak};
      if (h->on_enter)
        h->on_enter(&hb_ev, data);
      if (h->on_exit)
        h->on_exit(&hb_ev, data);
    }
  }

  djot_close_inline_blocks(h, &in_para, &in_item, &in_list, data);
  if (in_code && h->on_exit)
    h->on_exit(&code_ev, data);

  while (div_depth > 0) {
    div_depth--;
    if (h->on_exit)
      h->on_exit(&div_ev, data);
  }

  if (h->on_exit)
    h->on_exit(&doc_ev, data);

  return true;
}
}  // namespace djot
