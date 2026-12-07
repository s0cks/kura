#include "scheme.h"

namespace {
auto StripBlockIndentation(std::string_view raw) -> std::string {
  size_t start = 0;
  while (start < raw.size() && (raw[start] == ' ' || raw[start] == '\t'))
    ++start;

  if (start < raw.size() && raw[start] == '\r')
    ++start;

  if (start < raw.size() && raw[start] == '\n') {
    ++start;
  } else {
    start = 0;
  }

  raw.remove_prefix(start);

  if (const size_t last_nl = raw.rfind('\n'); last_nl != std::string_view::npos) {
    bool only_ws = true;
    for (size_t i = last_nl + 1; i < raw.size(); ++i) {
      if (raw[i] != ' ' && raw[i] != '\t') {
        only_ws = false;
        break;
      }
    }

    if (only_ws)
      raw = raw.substr(0, last_nl + 1);
  }

  std::string_view indent{};
  for (size_t i = 0; i < raw.size();) {
    const size_t nl = raw.find('\n', i);
    const std::string_view line = (nl == std::string_view::npos) ? raw.substr(i) : raw.substr(i, nl - i);

    size_t ws = 0;
    while (ws < line.size() && (line[ws] == ' ' || line[ws] == '\t'))
      ++ws;

    if (ws < line.size() && line[ws] != '\r') {
      indent = line.substr(0, ws);
      break;
    }

    if (nl == std::string_view::npos)
      break;

    i = nl + 1;
  }

  std::string out{};
  out.reserve(raw.size());
  for (size_t i = 0; i < raw.size();) {
    const size_t nl = raw.find('\n', i);
    const std::string_view line = (nl == std::string_view::npos) ? raw.substr(i) : raw.substr(i, nl - i);

    size_t strip = 0;
    while (strip < indent.size() && strip < line.size() && line[strip] == indent[strip])
      ++strip;

    out.append(line.substr(strip));

    if (nl == std::string_view::npos)
      break;

    out.push_back('\n');
    i = nl + 1;
  }

  return out;
}
}  // namespace

namespace scm {
static inline auto IsDelimiter(char c) -> bool {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '(' || c == ')' || c == '[' || c == ']' || c == '"' ||
         c == ';' || c == '\'' || c == '`' || c == ',';
}

void Reader::SkipTrivia() {
  while (pos_ < src_.size()) {
    char c = src_[pos_];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      ++pos_;
    } else if (c == ';') {
      while (pos_ < src_.size() && src_[pos_] != '\n')
        ++pos_;
    } else {
      break;
    }
  }
}

auto Reader::ReadMultiString() -> Value {
  pos_ += 3;
  std::string buf{};

  while (pos_ < src_.size()) {
    if (pos_ + 3 <= src_.size() && src_[pos_] == '|' && src_[pos_ + 1] == '|' && src_[pos_ + 2] == '|') {
      pos_ += 3;
      return state_.MakeString(StripBlockIndentation(buf));
    }

    char c = src_[pos_++];
    if (c == '\\' && pos_ < src_.size()) {
      char esc = src_[pos_++];
      switch (esc) {
        case 'n':
          buf.push_back('\n');
          break;

        case 't':
          buf.push_back('\t');
          break;

        case 'r':
          buf.push_back('\r');
          break;

        case '\\':
          buf.push_back('\\');
          break;

        case '"':
          buf.push_back('"');
          break;

        default:
          buf.push_back(esc);
          break;
      }
    } else {
      buf.push_back(c);
    }
  }

  return state_.MakeString(StripBlockIndentation(buf));
}

auto Reader::ReadString() -> Value {
  ++pos_;  // skip opening '"'
  std::string buf{};
  while (pos_ < src_.size() && src_[pos_] != '"') {
    char c = src_[pos_++];
    if (c == '\\' && pos_ < src_.size()) {
      char esc = src_[pos_++];
      switch (esc) {
        case 'n':
          buf.push_back('\n');
          break;
        case 't':
          buf.push_back('\t');
          break;
        case 'r':
          buf.push_back('\r');
          break;
        case '\\':
          buf.push_back('\\');
          break;
        case '"':
          buf.push_back('"');
          break;
        default:
          buf.push_back(esc);
          break;
      }
    } else {
      buf.push_back(c);
    }
  }

  if (pos_ < src_.size())
    ++pos_;  // skip closing '"'

  return state_.MakeString(buf);
}

auto Reader::ReadList(char close_char) -> Value {
  ++pos_;  // skip '(' or '['
  SkipTrivia();
  if (pos_ < src_.size() && src_[pos_] == close_char) {
    ++pos_;
    return Value::Nil();
  }

  Value head = Value::Nil();
  Value tail = Value::Nil();

  while (pos_ < src_.size()) {
    SkipTrivia();
    if (pos_ >= src_.size())
      break;
    if (src_[pos_] == close_char) {
      ++pos_;
      return head;
    }

    // Dotted pair: (a b . rest)
    if (src_[pos_] == '.' && (pos_ + 1 >= src_.size() || IsDelimiter(src_[pos_ + 1]))) {
      ++pos_;
      Value cdr_val = Read();
      SkipTrivia();
      if (pos_ < src_.size() && src_[pos_] == close_char)
        ++pos_;

      if (!tail.IsNil())
        reinterpret_cast<Pair*>(tail.raw)->cdr = cdr_val;

      return head;
    }

    Value elem = Read();
    Value cell = state_.Cons(elem, Value::Nil());
    if (head.IsNil()) {
      head = tail = cell;
    } else {
      reinterpret_cast<Pair*>(tail.raw)->cdr = cell;
      tail = cell;
    }
  }

  return head;
}

auto Reader::ReadAtom() -> Value {
  size_t start = pos_;
  while (pos_ < src_.size() && !IsDelimiter(src_[pos_]))
    ++pos_;

  std::string_view tok = src_.substr(start, pos_ - start);
  if (tok == "#t" || tok == "#true")
    return Value::True();

  if (tok == "#f" || tok == "#false")
    return Value::False();

  if (!tok.empty() &&
      (std::isdigit(tok[0]) || ((tok[0] == '-' || tok[0] == '+') && tok.size() > 1 && std::isdigit(tok[1])))) {
    int64_t val = 0;
    auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), val);
    if (ec == std::errc() && ptr == tok.data() + tok.size()) {
      return Value::FromInt(val);
    }
  }

  return Value::FromSymbol(state_.Intern(tok));
}

auto Reader::Read() -> Value {
  SkipTrivia();
  if (pos_ >= src_.size())
    return Value::Eof();

  char c = src_[pos_];
  if (c == ')' || c == ']') {
    // stray closer: skip it instead of spinning on an empty atom forever
    ++pos_;
    return Read();
  }

  if (c == '(')
    return ReadList(')');
  else if (c == '[')
    return ReadList(']');
  else if (c == '"')
    return ReadString();
  else if (c == '|')
    return ReadMultiString();
  else if (c == '\'') {
    ++pos_;
    return WrapQuote("quote");
  } else if (c == '`') {
    ++pos_;
    return WrapQuote("quasiquote");
  } else if (c == ',') {
    ++pos_;
    if (pos_ < src_.size() && src_[pos_] == '@') {
      ++pos_;
      return WrapQuote("unquote-splicing");
    }

    return WrapQuote("unquote");
  }

  return ReadAtom();
}
}  // namespace scm
