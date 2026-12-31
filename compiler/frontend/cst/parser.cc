#include "compiler/frontend/cst/parser.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>

#include "compiler/diagnostic/diagnostic.h"
#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/cst/lexer.h"
#include "runtime/assert_op.h"

namespace kura::cst {
namespace {
static inline auto IsIgnoreDirectiveComment(std::string_view rhs) -> bool {
  if (rhs.starts_with("//"))
    rhs.remove_prefix(2);
  while (!rhs.empty() && (rhs.front() == ' ' || rhs.front() == '\t'))
    rhs.remove_prefix(1);
  return rhs.starts_with("kura-ignore") || rhs.starts_with("NOLINT") || rhs.starts_with("kura:build");
}

static inline auto GetNodeDoc(Node* rhs) -> DocComment* {
#define DEFINE_CASE(Name)        \
  if (auto* n = rhs->As<Name>()) \
    return &n->doc;

  FOR_EACH_DECL_NODE(DEFINE_CASE)
#undef DEFINE_CASE
  return nullptr;
}

void AttachDocComments(const SourceFile& source, const std::vector<Span>& comments, Module* m) {
  if (comments.empty()) {
    return;
  }

  struct CommentGroup {
    std::vector<Span> lines{};
    uint32_t start_line = 0;
    uint32_t end_line = 0;
  };

  std::vector<CommentGroup> groups;
  for (const auto& span : comments) {
    std::string_view raw = source.GetText(span);
    // Find the actual `//` start in case the lexer's comment span includes leading whitespace/newlines
    const size_t slash_pos = raw.find("//");
    if (slash_pos == std::string_view::npos) {
      continue;
    }
    const Span trimmed_span(span.begin + static_cast<uint32_t>(slash_pos), span.end);

    if (IsIgnoreDirectiveComment(source.GetText(trimmed_span))) {
      continue;
    }

    const uint32_t line = source.GetPosition(trimmed_span.begin).line;
    if (!groups.empty() && groups.back().end_line + 1 == line) {
      groups.back().lines.push_back(trimmed_span);
      groups.back().end_line = line;
    } else {
      groups.push_back(CommentGroup{.lines = {trimmed_span}, .start_line = line, .end_line = line});
    }
  }

  if (groups.empty())
    return;

  uint32_t first = UINT32_MAX;
  for (const auto* item : m->items) {
    if (!item->Is<Error>()) {
      first = source.GetPosition(item->span.begin).line;
      break;
    }
  }

  size_t gidx = 0;
  if (groups[0].end_line + 1 < first) {
    m->doc.lines = std::move(groups[0].lines);
    gidx = 1;
  }

  for (auto* item : m->items) {
    if (item->Is<Error>())
      continue;

    const uint32_t item_line = source.GetPosition(item->span.begin).line;
    while (gidx < groups.size() && groups[gidx].end_line + 1 < item_line)
      gidx++;

    if (gidx < groups.size() && groups[gidx].end_line + 1 == item_line) {
      if (auto* doc = GetNodeDoc(item))
        doc->lines = std::move(groups[gidx].lines);
      gidx++;
    }
  }
}

bool IsKebabCase(std::string_view str) {
  if (str.empty()) {
    return false;
  }

  if (str.front() == '-' || str.back() == '-') {
    return false;
  }

  bool last_was_hyphen = false;

  for (char ch : str) {
    if (ch == '-') {
      if (last_was_hyphen) {
        return false;
      }
      last_was_hyphen = true;
    } else if (std::islower(static_cast<unsigned char>(ch)) || std::isdigit(static_cast<unsigned char>(ch))) {
      last_was_hyphen = false;
    } else {
      return false;
    }
  }

  return true;
}

static inline auto ToKebabCase(std::string_view str) -> std::string {
  if (str.empty())
    return "";

  std::string result;
  result.reserve(str.size() + 4);

  result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(str[0]))));

  for (size_t i = 1; i < str.size(); ++i) {
    char current = str[i];
    if (std::isupper(static_cast<unsigned char>(current))) {
      char prev = str[i - 1];
      if (std::islower(static_cast<unsigned char>(prev)) || std::isdigit(static_cast<unsigned char>(prev))) {
        result.push_back('-');
      }
      result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(current))));
    } else {
      result.push_back(current);
    }
  }

  return result;
}

static inline auto ToPascalCase(const std::string& rhs) -> std::string {
  std::string result;
  result.reserve(rhs.length());  // Prevent mid-loop reallocations

  bool capitalizeNext = true;

  for (size_t i = 0; i < rhs.length(); ++i) {
    unsigned char ch = rhs[i];

    if (ch == ' ' || ch == '_' || ch == '-') {
      capitalizeNext = true;
      continue;
    }

    if (i > 0 && std::islower(static_cast<unsigned char>(rhs[i - 1])) && std::isupper(ch)) {
      capitalizeNext = true;
    }

    if (std::isalnum(ch)) {
      if (capitalizeNext) {
        result.push_back(static_cast<char>(std::toupper(ch)));
        capitalizeNext = false;
      } else {
        result.push_back(static_cast<char>(std::tolower(ch)));
      }
    }
  }

  return result;
}

static inline auto IsPascalCase(const std::string& str) -> bool {
  if (str.empty())
    return false;

  if (!std::isupper(static_cast<unsigned char>(str[0])))
    return false;

  for (size_t i = 1; i < str.length(); ++i) {
    unsigned char ch = str[i];

    if (!std::isalnum(ch))
      return false;

    if (std::isupper(ch) && std::isupper(static_cast<unsigned char>(str[i - 1]))) {
      return false;
    }
  }

  return true;
}

using K = Token;

#define BIND(Name) K::k##Name,
#define FOR_EACH_EXPRION_START(V) \
  V(ColorLit)                     \
  V(Ident)                        \
  V(UpperIdent)                   \
  V(LBrack)                       \
  V(LBrace)                       \
  V(If)                           \
  V(Match)                        \
  V(For)                          \
  V(Ghost)                        \
  V(Tilde)                        \
  V(Amp)                          \
  V(Given)                        \
  V(Co)                           \
  V(Number)                       \
  V(String)                       \
  V(True)                         \
  V(False)                        \
  V(None)                         \
  V(PxLit)                        \
  V(PctLit)                       \
  V(FrLit)                        \
  V(When)                         \
  V(Hash)                         \
  V(Directive)                    \
  V(LParen)                       \
  V(Minus)                        \
  V(Bang)                         \
  V(DotDot)                       \
  V(DotDotEq)                     \
  V(ArrayLeft)                    \
  V(TryArrayLeft)                 \
  V(Select)                       \
  V(Underscore)

const auto kExpressionStart = K::Set({FOR_EACH_EXPRION_START(BIND)});
#undef FOR_EACH_EXPRION_START

// Where parsing of a top level item can safely start again.
#define FOR_EACH_ITEM_START(V) \
  V(Benchmark)                 \
  V(Cmd)                       \
  V(Co)                        \
  V(Concept)                   \
  V(Directive)                 \
  V(Extern)                    \
  V(Fn)                        \
  V(Ghost)                     \
  V(Let)                       \
  V(Mount)                     \
  V(Pub)                       \
  V(Sealed)                    \
  V(StaticAssert)              \
  V(Test)                      \
  V(Tilde)                     \
  V(Type)                      \
  V(Use)

const auto kItemStart = K::Set({FOR_EACH_ITEM_START(BIND)});
#undef FOR_EACH_ITEM_START

// What can begin a match arm. Arms may be separated by a comma or just by starting the next one.
#define FOR_EACH_PATTERN_START(V) \
  V(ColorLit)                     \
  V(DotDot)                       \
  V(DotDotEq)                     \
  V(False)                        \
  V(FrLit)                        \
  V(Ident)                        \
  V(LBrace)                       \
  V(LParen)                       \
  V(Minus)                        \
  V(None)                         \
  V(Number)                       \
  V(PctLit)                       \
  V(PxLit)                        \
  V(String)                       \
  V(True)                         \
  V(Underscore)                   \
  V(UpperIdent)

const auto kPatternStart = K::Set({FOR_EACH_PATTERN_START(BIND)});

// What can stand as a child of a `#element { ... }` besides an element, a binding or a `set` rule.
#define FOR_EACH_CHILD_EXPRESSION_START(V) \
  V(For)                                   \
  V(FrLit)                                 \
  V(Ident)                                 \
  V(If)                                    \
  V(Match)                                 \
  V(PctLit)                                \
  V(PxLit)                                 \
  V(String)                                \
  V(When)

const auto kChildExpressionStart = K::Set({FOR_EACH_CHILD_EXPRESSION_START(BIND)});

#undef FOR_EACH_CHILD_EXPRESSION_START
#undef BIND

inline auto IsCloser(const Token::Kind kind) -> bool {
  return kind == K::kRParen || kind == K::kRBrace || kind == K::kRBrack;
}

inline auto IsOpener(const Token::Kind kind) -> bool {
  return kind == K::kLParen || kind == K::kLBrace || kind == K::kLBrack;
}

auto Unescape(const std::string_view raw) -> std::string {
  std::string out{};
  for (size_t idx = 1; idx < raw.size(); idx++) {
    const auto c = raw[idx];
    if (c == '"')
      break;

    if (c != '\\' || idx + 1 >= raw.size()) {
      out.push_back(c);
      continue;
    }

    const auto next = raw[++idx];
    switch (next) {
      case 'n':
        out.push_back('\n');
        break;

      case 't':
        out.push_back('\t');
        break;

      default:
        out.push_back(next);  // `\"`, `\\`, and (already diagnosed) unknown escapes
        break;
    }
  }

  return out;
}

auto SkipInterpolation(std::string_view raw, size_t at) -> size_t;

auto SkipString(const std::string_view raw, size_t at) -> size_t {
  at++;
  while (at < raw.size()) {
    const auto c = raw[at];
    if (c == '"')
      return at + 1;

    if (c == '\\') {
      at += 2;
    } else if (c == '{') {
      at = SkipInterpolation(raw, at);
    } else {
      at++;
    }
  }

  return raw.size();
}

auto SkipInterpolation(const std::string_view raw, size_t at) -> size_t {
  at++;
  size_t depth = 1;
  while (at < raw.size() && depth > 0) {
    const auto c = raw[at];
    if (c == '"') {
      at = SkipString(raw, at);
      continue;
    }

    if (c == '{')
      depth++;
    else if (c == '}')
      depth--;

    at++;
  }

  return at;
}

auto HasInterpolation(const std::string_view raw) -> bool {
  for (size_t idx = 1; idx < raw.size(); idx++) {
    if (raw[idx] == '"')
      return false;

    if (raw[idx] == '\\')
      idx++;
    else if (raw[idx] == '{')
      return true;
  }

  return false;
}

struct FlagScope {
  bool& flag;
  bool saved;
  FlagScope(bool& f, const bool value) :
    flag(f),
    saved(f) {
    flag = value;
  }
  ~FlagScope() {
    flag = saved;
  }
  FlagScope(const FlagScope&) = delete;
  FlagScope& operator=(const FlagScope&) = delete;
};

auto Capitalize(std::string text) -> std::string {
  if (!text.empty())
    text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
  return text;
}
}  // namespace

class TreeBuilder {
 private:
  SyntaxTree& tree_;
  const SourceFile& source_;
  const ParseOptions options_;
  std::vector<Token>& tokens_;
  DiagnosticList& diagnostics_;
  size_t index_ = 0;
  uint32_t prev_end_ = 0;
  uint32_t depth_ = 0;
  // Inside a `|>` stage, where `_` is the piped value.
  uint32_t pipe_depth_ = 0;
  uint32_t sink_depth_ = 0;
  uint32_t contract_ensures_depth_ = 0;
  // Parsing a guard (`pattern if guard -> ...`, `for ... if guard -> ...`): a `(...)` followed by `->` is the
  // arrow of the arm or loop, not a lambda.
  bool in_guard_ = false;
  bool in_contract_clause_ = false;
  bool in_test_ = false;
  bool in_fn_return_type_ = false;
  // Parsing the condition of an `if`, `when` or `match`, where a `{` after `x is Name` starts the block, not a
  // record pattern. Parentheses switch it off: `if (x is Point { x, y }) { ... }`.
  bool no_brace_pattern_ = false;
  // This builder parses the inside of a string's `{...}`.
  bool in_interpolation_ = false;
  int64_t last_error_index_ = -1;
  bool depth_reported_ = false;
  Diagnostic scratch_{};  // where a suppressed diagnostic goes to be ignored

  auto IsGhostModifier() const -> bool {
    return Is(K::kGhost) || Is(K::kTilde);
  }

  auto AcceptGhostModifier() -> bool {
    if (!IsGhostModifier())
      return false;

    Next();
    return true;
  }

  auto Peek(const size_t ahead = 0) const -> const Token& {
    const auto idx = std::min(index_ + ahead, tokens_.size() - 1);
    return tokens_[idx];
  }

  auto PeekKind(const size_t ahead = 0) const -> Token::Kind {
    return Peek(ahead).kind;
  }

  auto Is(const Token::Kind kind) const -> bool {
    return Peek().kind == kind;
  }

  auto AtEof() const -> bool {
    return Is(K::kEof);
  }

  auto Next() -> Token {
    const auto token = Peek();
    if (token.kind != K::kEof) {
      index_++;
      prev_end_ = token.span.end;
    }

    return token;
  }

  auto Accept(const Token::Kind kind) -> bool {
    if (!Is(kind))
      return false;

    Next();
    return true;
  }

  auto Text(const Span& span) const -> std::string {
    return std::string(source_.GetText(span));
  }

  // The start of the next token to be consumed: where a node begins.
  auto Here() const -> uint32_t {
    return Peek().span.begin;
  }

  // From `begin` to the end of the last consumed token.
  auto SpanFrom(const uint32_t begin) const -> Span {
    return Span(begin, std::max(begin, prev_end_));
  }

  template <typename T>
  auto New(const uint32_t begin) -> T* {
    return T::New(SpanFrom(begin));
  }

  auto NewError(const uint32_t begin) -> Error* {
    return New<Error>(begin);
  }

  // Stands in for something that should have been here and isn't. It sits
  // right after the last consumed token, which keeps it inside its parent.
  auto NewMissing() -> Error* {
    return Error::New(Span(prev_end_, prev_end_));
  }

  // ---- diagnostics ----------------------------------------------------------

  // How the token under the cursor reads in "found ...".
  auto Found(const Token& token) const -> std::string {
    switch (token.kind) {
      case K::kEof:
        return in_interpolation_ ? "the end of this interpolation" : "the end of the file";

      case K::kInvalid:
        return "an unexpected character";

      default:
        break;
    }

    auto text = Text(token.span);
    if (text.size() > 24)
      text = text.substr(0, 21) + "...";

    if (K::IsKeyword(token.kind))
      return "the keyword `" + text + "`";

    return "`" + text + "`";
  }

  auto ReportStyleHere(const DiagnosticCode code, std::string message, std::string label = {},
                       const bool anchor_to_previous = false) -> Diagnostic& {
    if (last_error_index_ == static_cast<int64_t>(index_))
      return scratch_ = Diagnostic{};

    // The lexer has already said what is wrong with an invalid character, and
    // with a string or backtick name it had to cut short; whatever the parser
    // trips over right there is the same problem seen again.
    if (Peek().kind == K::kInvalid || (index_ > 0 && tokens_[index_ - 1].malformed)) {
      last_error_index_ = static_cast<int64_t>(index_);
      return scratch_ = Diagnostic{};
    }

    last_error_index_ = static_cast<int64_t>(index_);
    auto span = Peek().span;
    if (AtEof() && span.begin > 0) {
      // point at the last character rather than past the end of the file
      span = Span(prev_end_ > 0 ? prev_end_ - 1 : 0, prev_end_);
    } else if (anchor_to_previous && index_ > 0 && AtLineStart() && prev_end_ > 0) {
      // Something is missing, and what comes next is on another line. The
      // mistake is at the end of the line it was missing from, not down there.
      span = Span(prev_end_ - 1, prev_end_);
    }

    return diagnostics_.Style(code, span, std::move(message), std::move(label));
  }

  // A diagnostic at the token under the cursor. Reporting twice without
  // consuming anything in between is almost always one mistake seen twice, so
  // the second report is dropped.
  auto ReportHere(const DiagnosticCode code, std::string message, std::string label = {},
                  const bool anchor_to_previous = false) -> Diagnostic& {
    if (last_error_index_ == static_cast<int64_t>(index_))
      return scratch_ = Diagnostic{};

    // The lexer has already said what is wrong with an invalid character, and
    // with a string or backtick name it had to cut short; whatever the parser
    // trips over right there is the same problem seen again.
    if (Peek().kind == K::kInvalid || (index_ > 0 && tokens_[index_ - 1].malformed)) {
      last_error_index_ = static_cast<int64_t>(index_);
      return scratch_ = Diagnostic{};
    }

    last_error_index_ = static_cast<int64_t>(index_);
    auto span = Peek().span;
    if (AtEof() && span.begin > 0) {
      // point at the last character rather than past the end of the file
      span = Span(prev_end_ > 0 ? prev_end_ - 1 : 0, prev_end_);
    } else if (anchor_to_previous && index_ > 0 && AtLineStart() && prev_end_ > 0) {
      // Something is missing, and what comes next is on another line. The
      // mistake is at the end of the line it was missing from, not down there.
      span = Span(prev_end_ - 1, prev_end_);
    }

    return diagnostics_.Error(code, span, std::move(message), std::move(label));
  }

  auto Report(const DiagnosticCode code, const Span& span, std::string message, std::string label = {}) -> Diagnostic& {
    return diagnostics_.Error(code, span, std::move(message), std::move(label));
  }

  auto Warn(const DiagnosticCode code, const Span& span, std::string message, std::string label = {}) -> Diagnostic& {
    return diagnostics_.Warning(code, span, std::move(message), std::move(label));
  }

  void ExpectedHere(const std::string& what) {
    auto& d = ReportHere(DiagnosticCodes::kUnexpectedToken, "expected " + what + ", found " + Found(Peek()),
                         "expected " + what + " here", true);
    // `a--b` and `a-` are not names; point at the likely cause
    const auto& token = Peek();
    if (token.kind == K::kMinus && index_ > 0) {
      const auto& prev = tokens_[index_ - 1];
      if ((prev.kind == K::kIdent || prev.kind == K::kUpperIdent) && prev.span.end == token.span.begin)
        d.WithHelp(
            "a `-` is only part of a name when a letter, digit or `_` follows it; to subtract, put spaces "
            "around the `-`");
    }
  }

  auto Expect(const Token::Kind kind) -> bool {
    if (Accept(kind))
      return true;

    ExpectedHere(K::Describe(kind));
    return false;
  }

  // Expect the closing half of a delimiter pair, pointing back at the opener
  // when it is missing.
  auto ExpectClosing(const Token::Kind kind, const Span& opener) -> bool {
    if (Accept(kind))
      return true;

    ExpectedHere(K::Describe(kind));
    if (last_error_index_ == static_cast<int64_t>(index_) && !diagnostics_.empty()) {
      auto& last = const_cast<Diagnostic&>(diagnostics_.at(diagnostics_.size() - 1));
      if (last.code == DiagnosticCodes::kUnexpectedToken) {
        last.code = DiagnosticCodes::kMissingClosingDelimiter;
        const auto has_label = std::any_of(last.labels.begin(), last.labels.end(), [&](const Label& label) {
          return label.span == opener;
        });

        if (has_label)
          last.labels.back().message = "this `" + Text(opener) + "` is never closed";
        else
          last.WithLabel(opener, "this `" + Text(opener) + "` is never closed");
      }
    }

    return false;
  }

  // ---- recovery -------------------------------------------------------------

  // Skips tokens until one in `stop` is found at the same nesting level as
  // where it started. A closer that has no opener in the skipped range ends the
  // skip too: it belongs to whoever is parsing the enclosing construct.
  void SkipUntil(const Token::KindSet& stop) {
    int depth = 0;
    while (!AtEof()) {
      const auto kind = PeekKind();
      if (depth == 0 && stop.test(kind))
        return;

      if (AtItemKeyword() && (depth == 0 || AtLineStart()))
        return;

      if (IsOpener(kind)) {
        depth++;
      } else if (IsCloser(kind)) {
        if (depth == 0)
          return;

        depth--;
      }

      Next();
    }
  }

  // After a broken top level item: skip to something that can start the next
  // one. A bare `name =` starts a redefinition.
  void RecoverToItem() {
    int depth = 0;
    while (!AtEof()) {
      const auto kind = PeekKind();
      if (depth == 0 && Peek().Test(kItemStart))
        return;

      if (AtItemKeyword() && AtLineStart())
        return;

      if (depth == 0 && kind == K::kIdent && PeekKind(1) == K::kAssign && AtLineStart())
        return;

      if (IsOpener(kind))
        depth++;
      else if (IsCloser(kind) && depth > 0)
        depth--;

      Next();
    }
  }

  auto ParseRefinementPredicate() -> Node* {
    if (!Accept(K::kWhen))
      return nullptr;

    ++contract_ensures_depth_;
    FlagScope contract_scope(in_contract_clause_, true);
    FlagScope condition_scope(no_brace_pattern_, true);
    auto* pred = ParseExpression();
    --contract_ensures_depth_;
    return pred;
  }

  // `fn`, `type`, `use` and `extern` only ever start a top level declaration (as
  // a member name after a `.` they are just names), so meeting one while in the
  // middle of something else means the something else was never finished.
  auto AtItemKeyword() const -> bool {
    const auto kind = PeekKind();

    if (kind == K::kPub || kind == K::kSealed)
      return !(index_ > 0 && tokens_[index_ - 1].kind == K::kDot);

    if (kind == K::kGhost || kind == K::kTilde) {
      const auto next = PeekKind(1);
      return next == K::kFn || next == K::kCo || next == K::kType || next == K::kLet || next == K::kLBrace ||
             next == K::kHash || next == K::kExtern || next == K::kSealed || next == K::kPub;
    }

    if (kind != K::kFn && kind != K::kConcept && kind != K::kType && kind != K::kUse && kind != K::kMount &&
        kind != K::kExtern && kind != K::kTest && kind != K::kCo && kind != K::kCmd)
      return false;

    return !(index_ > 0 && tokens_[index_ - 1].kind == K::kDot);
  }

  // True when nothing but whitespace separates the cursor from the previous
  // token's line: the cursor is the first token on its line.
  auto AtLineStart() const -> bool {
    if (index_ == 0)
      return true;

    const auto gap = source_.GetText(Span(tokens_[index_ - 1].span.end, Peek().span.begin));
    return gap.find('\n') != std::string_view::npos;
  }

  auto EnterNesting() -> bool {
    if (++depth_ <= options_.max_depth)
      return true;

    if (!depth_reported_) {
      depth_reported_ = true;
      ReportHere(DiagnosticCodes::kTooMuchNesting, "this is nested too deeply to parse",
                 "more than " + std::to_string(options_.max_depth) + " levels deep")
          .WithHelp("split the expression up with `let` bindings or helper functions");
    }

    // give up on the rest of the file: every caller unwinds on the end of it,
    // and everything up to there counts as consumed so spans stay nested
    index_ = tokens_.size() - 1;
    if (tokens_.size() >= 2)
      prev_end_ = tokens_[tokens_.size() - 2].span.end;

    return false;
  }

  void LeaveNesting() {
    depth_--;
  }

  struct NestingGuard {
    TreeBuilder& parser;
    bool ok;
    explicit NestingGuard(TreeBuilder& p) :
      parser(p),
      ok(p.EnterNesting()) {}
    ~NestingGuard() {
      parser.LeaveNesting();
    }
  };

  // ---- names ----------------------------------------------------------------

  static auto MakeName(const Span& span, std::string text) -> Name {
    Name name{};
    name.span = span;
    name.text = std::move(text);
    name.missing = false;
    return name;
  }

  auto MissingName() const -> Name {
    Name name{};
    name.span = Span(prev_end_, prev_end_);
    return name;
  }

  // A lowercase name that is being declared or bound. The things that look
  // like names but are not are diagnosed specifically, and then accepted as
  // the name so one mistake doesn't ripple through the rest of the file.
  auto ParseName(const std::string& what) -> Name {
    const auto token = Peek();
    switch (token.kind) {
      case K::kIdent:
        Next();
        return MakeName(token.span, Text(token.span));

      case K::kUnderscore:
        ReportHere(DiagnosticCodes::kWildcardAsName, "`_` can't be used as a name", "not a name")
            .WithHelp("`_` only works as a wildcard in `match` patterns; give this a real name instead");
        Next();
        return MakeName(token.span, "_");

      case K::kUpperIdent:
        ReportHere(DiagnosticCodes::kUnexpectedToken, "expected " + what + ", found " + Found(token),
                   "names start with a lowercase letter")
            .WithHelp("capitalized names are for types and variants; try `" + Text(token.span) + "` in lowercase");
        Next();
        return MakeName(token.span, Text(token.span));

      default:
        break;
    }

    if (K::IsKeyword(token.kind) || token.kind == K::kColorLit) {
      const auto text = Text(token.span);
      ReportHere(DiagnosticCodes::kKeywordAsName, "`" + text + "` can't be used as a name",
                 token.kind == K::kColorLit ? "this is a color" : "this is a keyword")
          .WithHelp("pick a different name, for example `my-" + text + "`");
      Next();
      return MakeName(token.span, text);
    }

    ExpectedHere(what);
    return MissingName();
  }

  // cName: names that may come from C, so raw names and capitalized names are
  // fine.
  auto ParseCName(const std::string& what) -> Name {
    const auto token = Peek();
    if (token.kind == K::kIdent || token.kind == K::kUpperIdent || token.kind == K::kRawIdent) {
      Next();
      return MakeName(token.span, Text(token.span));
    }

    return ParseName(what);
  }

  auto ParseDefer() -> Node* {
    const auto begin = Here();
    const auto defer_token = Next();  // `defer`
    auto* node = New<Defer>(begin);

    if (Is(K::kLBrace)) {
      node->desugared = false;
      node->body = ParseBlock(/*allow_set_rules=*/false, /*allow_assert=*/false);
    } else if (Peek().Test(kExpressionStart) && !Is(K::kDirective) && !Is(K::kHash)) {
      node->desugared = true;
      const auto expr_begin = Here();
      auto* expr = ParseExpression();
      if (DiagnoseAssignToExpression(expr))
        expr = NewError(expr->span.begin);

      auto* block = Block::New(SpanFrom(expr_begin));
      block->result = expr;
      node->body = block;
    } else {
      ReportHere(DiagnosticCodes::kUnexpectedToken,
                 "expected `{` or an expression after `defer`, found " + Found(Peek()),
                 "expected `{ ... }` or a call here", true)
          .WithLabel(defer_token.span, "in this `defer`")
          .WithHelp("write `defer cleanup()` or `defer { cleanup() }`");
      node->body = NewMissing();
    }

    node->span = SpanFrom(begin);
    return node;
  }

  // The name after a `.`: keywords and colors are allowed here.
  auto ParseMemberName() -> Name {
    const auto token = Peek();
    if (token.kind == K::kIdent || token.kind == K::kUpperIdent || token.kind == K::kRawIdent ||
        token.kind == K::kColorLit || K::IsKeyword(token.kind)) {
      Next();
      return MakeName(token.span, Text(token.span));
    }

    ExpectedHere("a property name");
    return MissingName();
  }

  // ---- directives -----------------------------------------------------------

  // `set` is a keyword only where a set rule can start: the name `set` followed by another name, as in
  // `set button(fill: black)`. Everywhere else it is an ordinary name, so `set(x)` and `let set = 1` still work.
  auto AtSetRule() const -> bool {
    return Is(K::kIdent) && Text(Peek().span) == "set" && PeekKind(1) == K::kIdent;
  }

  // `name:` with nothing after it, up to the `,` or the closing bracket that ends the entry: a pun, the name used as
  // both the property and its value (`width:` is `width: width`). `at` is where the token after the colon is.
  auto AtPun(const size_t at = 2) const -> bool {
    if (!Is(K::kIdent) || PeekKind(1) != K::kColon)
      return false;

    const auto after = PeekKind(at);
    return after == K::kComma || after == K::kRParen || after == K::kRBrace;
  }

  // The name of a pun, and the VarRef that reads it.
  auto ParsePun(Name& name) -> Node* {
    const auto token = Next();
    Next();  // ':'
    name = MakeName(token.span, Text(token.span));
    auto* ref = VarRef::New(token.span);
    ref->name = name;
    return ref;
  }

  void ReportInterpolationNotAllowed(const Token& token, const std::string& where) {
    Report(DiagnosticCodes::kBadInterpolation, token.span, "a string with `{...}` can't be used " + where,
           "interpolation isn't allowed here")
        .WithHelp("use `\\{` for a literal brace");
  }

  auto AtContractClause() const -> bool {
    return Is(K::kRequires) || Is(K::kEnsures) || Is(K::kStaticRequires) || Is(K::kStaticEnsures) || Is(K::kUses);
  }

  void ParseContractClauses(std::vector<ContractClause*>& clauses) {
    while (AtContractClause()) {
      const auto begin = Here();

      if (Accept(K::kUses)) {
        auto* uses = New<Uses>(begin);
        while (true) {
          uses->commands.push_back(ParseTypeMember());  // Parses `Timer` or `State<State>`
          if (Accept(K::kComma)) {
            if (AtContractClause() || Is(K::kArrow) || Is(K::kLBrace))
              break;

            continue;
          }

          break;
        }

        uses->span = SpanFrom(begin);
        clauses.push_back(uses);
        continue;
      }

      const auto kw = Next();
      const bool is_static = (kw.kind == K::kStaticEnsures || kw.kind == K::kStaticRequires);
      const bool is_ensures = (kw.kind == K::kEnsures || kw.kind == K::kStaticEnsures);

      ContractClause* clause = nullptr;
      if (is_ensures) {
        clause = New<Ensures>(begin);
        contract_ensures_depth_++;
      } else {
        clause = New<Requires>(begin);
      }

      clause->is_static = is_static;

      FlagScope contract_scope(in_contract_clause_, true);
      FlagScope condition_scope(no_brace_pattern_, true);
      clause->cond = ParseExpression();

      if (is_ensures)
        --contract_ensures_depth_;

      clause->span = SpanFrom(begin);
      clauses.push_back(clause);
    }
  }

  // `allow_pun`: whether `name:` is a pun. Directive arguments are plain values, so `@pure(sqrt, floor)`
  // lists two names.
  auto ParseUiArg(const bool allow_pun = true) -> Node* {
    const auto begin = Here();
    auto* arg = Arg::New(Span(begin, begin));
    if (allow_pun && AtPun()) {
      // `#button(width:)`: a name and a colon with nothing after is `width: width`
      arg->form = Arg::kPun;
      arg->value = ParsePun(arg->name);
    } else if (Is(K::kIdent) && PeekKind(1) == K::kColon) {
      const auto token = Next();
      Next();  // ':'
      arg->form = Arg::kNamed;
      arg->name = MakeName(token.span, Text(token.span));
      arg->value = ParseExpression();
    } else if (Accept(K::kSpread)) {
      arg->form = Arg::kSpread;
      arg->value = ParseExpression();
    } else {
      arg->form = Arg::kPositional;
      arg->value = ParseExpression();
    }

    arg->span = SpanFrom(begin);
    return arg;
  }

  auto ParseCmdDecl(std::vector<Directive*> directives, const bool is_extern, const bool is_pub = false,
                    const bool is_sealed = false) -> Node* {
    const auto begin = directives.empty() ? Here() : directives.front()->span.begin;
    auto* decl = CmdDecl::New(Span(begin, begin));
    decl->directives = std::move(directives);
    decl->is_pub = is_pub;
    decl->is_sealed = is_sealed;
    decl->is_extern = is_extern;
    Next();  // `cmd`

    if (Is(K::kUpperIdent)) {
      const auto name = Next();
      decl->name = MakeName(name.span, Text(name.span));
    } else {
      ExpectedHere("a capitalized command name");
      decl->name = MissingName();
    }

    if (Is(K::kLt)) {
      const auto open = Next();
      while (true) {
        if (Is(K::kUpperIdent)) {
          const auto param = Next();
          decl->type_params.push_back(MakeName(param.span, Text(param.span)));
        } else {
          ExpectedHere("a capitalized type parameter name");
          break;
        }

        if (!Accept(K::kComma))
          break;
      }

      ExpectClosing(K::kGt, open.span);
    }

    if (Accept(K::kAssign)) {
      decl->alias_type = ParseTypeExpr();
      decl->predicate = ParseRefinementPredicate();
      decl->span = SpanFrom(begin);
      return decl;
    }

    const auto open = Peek();
    if (!Expect(K::kLBrace)) {
      decl->span = SpanFrom(begin);
      return decl;
    }

    while (!Is(K::kRBrace) && !AtEof()) {
      const auto field_begin = Here();
      auto* field = Field::New(Span(field_begin, field_begin));
      field->name = ParseName("a command operation name");
      Expect(K::kColon);
      field->type = ParseTypeExpr();
      field->span = SpanFrom(field_begin);
      decl->ops.push_back(field);
      Accept(K::kComma);
    }

    ExpectClosing(K::kRBrace, open.span);
    decl->predicate = ParseRefinementPredicate();
    decl->span = SpanFrom(begin);
    return decl;
  }

  // `separator_optional`: when set, the next element may follow without a comma if the token under the
  // cursor is in it (match arms).
  template <typename F>
  void ParseDelimited(const Token::Kind close, const Span& opener, F&& parse_element,
                      const Token::KindSet* separator_optional = nullptr) {
    while (true) {
      if (Is(close)) {
        Next();
        return;
      }

      if (AtEof() || AtItemKeyword()) {
        ExpectClosing(close, opener);
        return;
      }

      const auto before = index_;
      parse_element();
      if (Accept(K::kComma))
        continue;

      if (Accept(close))
        return;

      if (separator_optional != nullptr && Peek().Test(*separator_optional) && index_ != before)
        continue;

      ExpectedHere("`,` or " + K::Describe(close));
      if (last_error_index_ == static_cast<int64_t>(index_) && !diagnostics_.empty()) {
        auto& last = const_cast<Diagnostic&>(diagnostics_.at(diagnostics_.size() - 1));
        last.WithLabel(opener, "the `" + Text(opener) + "` is opened here");
      }

      SkipUntil(K::Set({K::kComma, close}));
      if (Accept(K::kComma))
        continue;

      if (Accept(close))
        return;

      if (index_ == before && !AtEof() && !IsCloser(PeekKind()) && !AtItemKeyword())
        Next();  // always make progress

      if (AtEof() || IsCloser(PeekKind()) || AtItemKeyword()) {
        // a closer of another kind, or the next declaration, ends this list unclosed
        if (Is(close))
          continue;

        ExpectClosing(close, opener);
        return;
      }
    }
  }

  auto ParseDirective() -> Node* {
    const auto token = Next();
    auto* directive = Directive::New(token.span);
    directive->name =
        MakeName(Span(token.span.begin + 1, token.span.end), Text(Span(token.span.begin + 1, token.span.end)));
    if (Is(K::kLParen)) {
      const auto open = Next();
      directive->has_parens = true;
      ParseDelimited(K::kRParen, open.span, [&] {
        directive->args.push_back(ParseUiArg(false));
      });
    }

    directive->span = SpanFrom(token.span.begin);
    return directive;
  }

  auto ParseIntersectionType() -> Node* {
    const auto begin = Here();
    auto* first = ParseTypeMember();
    if (!Is(K::kAmp))
      return first;

    auto* inter = New<IntersectionType>(begin);
    inter->members.push_back(first);
    while (Accept(K::kAmp))
      inter->members.push_back(ParseTypeMember());

    inter->span = SpanFrom(begin);
    return inter;
  }

  auto ParseConceptDecl(std::vector<Directive*> directives, const bool is_pub = false, const bool is_sealed = false)
      -> Node* {
    const auto begin = directives.empty() ? Here() : directives.front()->span.begin;
    auto* decl = ConceptDecl::New(Span(begin, begin));
    decl->directives = std::move(directives);
    decl->is_pub = is_pub;
    decl->is_sealed = is_sealed;
    Next();  // `concept`
    if (Is(K::kUpperIdent)) {
      const auto name = Next();
      decl->name = MakeName(name.span, Text(name.span));
    } else {
      ExpectedHere("a capitalized concept name");
      decl->name = MissingName();
    }

    if (Is(K::kLt)) {
      const auto open = Next();
      while (true) {
        if (Is(K::kUpperIdent)) {
          const auto param = Next();
          decl->type_params.push_back(MakeName(param.span, Text(param.span)));
        } else {
          ExpectedHere("a capitalized type parameter name");
          break;
        }

        if (!Accept(K::kComma))
          break;
      }

      ExpectClosing(K::kGt, open.span);
    }

    if (Accept(K::kAssign)) {
      decl->alias_type = ParseTypeExpr();
      decl->predicate = ParseRefinementPredicate();
      decl->span = SpanFrom(begin);
      return decl;
    }

    if (Accept(K::kColon))
      decl->bounds.push_back(ParseIntersectionType());

    const auto open = Peek();
    if (!Expect(K::kLBrace)) {
      decl->span = SpanFrom(begin);
      return decl;
    }

    while (!Is(K::kRBrace) && !AtEof() && !AtItemKeyword()) {
      if (Is(K::kLaw)) {
        const auto law_begin = Here();
        Next();  // `law`
        auto* law = New<LawDecl>(law_begin);
        law->name = ParseName("a law name");
        if (Is(K::kLParen)) {
          const auto p_open = Next();
          ParseParams(law->params, p_open.span, nullptr);
        }

        Expect(K::kArrow);
        law->body = ParseExpression();
        law->span = SpanFrom(law_begin);
        decl->members.push_back(law);
        Accept(K::kComma);
        continue;
      }

      const auto field_begin = Here();
      auto* field = Field::New(Span(field_begin, field_begin));
      field->name = ParseName("a concept method name");
      Expect(K::kColon);
      field->type = ParseTypeExpr();
      field->span = SpanFrom(field_begin);
      decl->members.push_back(field);
      Accept(K::kComma);
    }

    ExpectClosing(K::kRBrace, open.span);
    decl->predicate = ParseRefinementPredicate();
    decl->span = SpanFrom(begin);
    return decl;
  }

  auto ParseDirectives() -> std::vector<Directive*> {
    std::vector<Directive*> directives{};
    while (Is(K::kDirective))
      directives.push_back(ParseDirective()->As<Directive>());

    return directives;
  }

  // ---- types ----------------------------------------------------------------

  auto ParseTypeArgs(std::vector<Node*>& args) -> void {
    if (!Is(K::kLt))
      return;

    const auto open = Next();
    while (true) {
      args.push_back(ParseTypeExpr());
      if (Accept(K::kComma))
        continue;

      break;
    }

    ExpectClosing(K::kGt, open.span);
  }

  auto ParseParenType() -> Node* {
    const bool allow_arrow = !in_fn_return_type_;
    FlagScope nested_type(in_fn_return_type_, false);

    const auto begin = Here();
    const auto open = Next();  // '('
    std::vector<Node*> items{};
    bool saw_comma = false;

    while (!Is(K::kRParen) && !AtEof() && !AtItemKeyword()) {
      items.push_back(ParseTypeExpr());
      if (Accept(K::kComma)) {
        saw_comma = true;
        continue;
      }

      break;
    }

    ExpectClosing(K::kRParen, open.span);

    if (allow_arrow && Accept(K::kArrow)) {
      auto* fn = New<FunctionType>(begin);
      fn->params = std::move(items);
      fn->result = ParseTypeExpr();
      fn->span = SpanFrom(begin);
      return fn;
    }

    if (items.empty()) {
      Report(DiagnosticCodes::kUnexpectedToken, SpanFrom(begin), "empty `()` is not a valid tuple type",
             "empty parentheses")
          .WithHelp("use `None` for no value, or add element types like `(Int, String)`");
      return NewError(begin);
    }

    if (items.size() == 1 && !saw_comma)
      return items[0];

    auto* tuple = New<TupleType>(begin);
    tuple->elements = std::move(items);
    tuple->span = SpanFrom(begin);
    return tuple;
  }

  auto ParseTypeMember() -> Node* {
    NestingGuard guard(*this);
    const auto begin = Here();
    if (!guard.ok)
      return NewError(begin);

    if (Accept(K::kAmp)) {
      auto* ref = New<RefType>(begin);
      ref->inner = ParseTypeMember();
      ref->span = SpanFrom(begin);
      return ref;
    }

    if (Accept(K::kArrayLeft)) {
      Expect(K::kChan);
      auto* chan = New<ChanType>(begin);
      chan->dir = ChanDir::kRecv;
      chan->inner = ParseTypeMember();
      chan->span = SpanFrom(begin);
      return chan;
    }

    if (Accept(K::kChan)) {
      auto* chan = New<ChanType>(begin);
      chan->dir = Accept(K::kArrayLeft) ? ChanDir::kSend : ChanDir::kBoth;
      chan->inner = ParseTypeMember();
      chan->span = SpanFrom(begin);
      return chan;
    }

    Node* type = nullptr;
    const auto token = Peek();
    switch (token.kind) {
      case K::kUpperIdent: {
        Next();
        const auto name = MakeName(token.span, Text(token.span));
        if (Is(K::kLParen)) {
          const auto open = Next();
          auto* variant = New<VariantType>(begin);
          variant->name = name;
          variant->payload = ParseTypeExpr();
          ExpectClosing(K::kRParen, open.span);
          variant->span = SpanFrom(begin);
          type = variant;
          break;
        }

        if (Is(K::kDot)) {
          type = ParseQualifiedType(begin, name);
          break;
        }

        auto* named = New<NamedType>(begin);
        named->name = name;
        ParseTypeArgs(named->args);
        named->span = SpanFrom(begin);
        type = named;
        break;
      }

      case K::kIdent: {
        if (PeekKind(1) == K::kDot) {
          Next();
          type = ParseQualifiedType(begin, MakeName(token.span, Text(token.span)));
          break;
        }

        ReportHere(DiagnosticCodes::kUnexpectedToken, "expected a type, found `" + Text(token.span) + "`",
                   "this is not a type")
            .WithHelp("type names are capitalized; did you mean `" + Capitalize(Text(token.span)) + "`?");
        Next();
        return NewError(begin);
      }

      case K::kNone:
        Next();
        type = New<NoneType>(begin);
        break;

      case K::kCo: {
        Next();  // `co`
        if (!Is(K::kLParen)) {
          ExpectedHere("`(` after `co` in command operation type");
          return NewError(begin);
        }

        auto* fn_node = ParseParenType();
        if (auto* fn_ty = fn_node->As<FunctionType>()) {
          fn_ty->is_co = true;
          fn_ty->span = SpanFrom(begin);
        }

        type = fn_node;
        break;
      }

      case K::kLBrace:
        type = ParseRecordType();
        break;

      case K::kLParen:
        type = ParseParenType();
        break;

      default:
        ExpectedHere("a type");
        return NewMissing();
    }

    while (Is(K::kStar) || Is(K::kQMark) || Is(K::kBang)) {
      if (Is(K::kStar)) {
        Next();
        auto* ptr = New<PtrType>(begin);
        ptr->inner = type;
        ptr->span = SpanFrom(begin);
        type = ptr;
      } else if (Is(K::kQMark)) {
        const auto qmark = Next();
        auto* opt = New<NamedType>(begin);
        opt->name = MakeName(qmark.span, "Optional");
        opt->args.push_back(type);
        opt->is_optional = true;
        opt->span = SpanFrom(begin);
        type = opt;
      } else {
        Next();
        auto* failible = New<FailibleType>(begin);
        failible->inner = type;
        failible->span = SpanFrom(begin);
        type = failible;
      }
    }

    return type;
  }

  auto ParseQualifiedType(const uint32_t begin, const Name& qualifier) -> Node* {
    auto* type = New<QualifiedType>(begin);
    type->qualifier = qualifier;
    Expect(K::kDot);
    type->member = ParseCName("a type name");
    ParseTypeArgs(type->args);
    type->span = SpanFrom(begin);
    return type;
  }

  auto ParseRecordType() -> Node* {
    const auto begin = Here();
    const auto open = Next();
    auto* record = New<RecordType>(begin);
    ParseDelimited(K::kRBrace, open.span, [&] {
      const auto field_begin = Here();
      auto* field = Field::New(Span(field_begin, field_begin));
      field->is_ghost = AcceptGhostModifier();
      field->name = ParseName("a field name");
      field->optional = Accept(K::kQMark);
      Expect(K::kColon);
      if (AcceptGhostModifier()) {
        if (field->is_ghost)
          Report(DiagnosticCodes::kUnexpectedToken, SpanFrom(field_begin),
                 "redundant `ghost` / `~` on an already ghost field", "remove one modifier");

        field->is_ghost = true;
      }

      field->type = ParseTypeExpr();
      field->span = SpanFrom(field_begin);
      record->fields.push_back(field);
    });

    record->span = SpanFrom(begin);
    return record;
  }

  auto ParseFunctionType() -> Node* {
    const auto begin = Here();
    const auto open = Next();
    auto* fn = New<FunctionType>(begin);
    ParseDelimited(K::kRParen, open.span, [&] {
      fn->params.push_back(ParseTypeExpr());
    });
    Expect(K::kArrow);
    fn->result = ParseTypeExpr();
    fn->span = SpanFrom(begin);
    return fn;
  }

  auto ParseTypeExpr() -> Node* {
    const auto begin = Here();
    auto* first = ParseIntersectionType();
    if (!Is(K::kBar))
      return first;

    auto* type = New<UnionType>(begin);
    type->members.push_back(first);
    while (Accept(K::kBar))
      type->members.push_back(ParseIntersectionType());

    type->span = SpanFrom(begin);
    return type;
  }

  // ---- patterns -------------------------------------------------------------

  auto MakeUnit(const Token& token) -> Node* {
    auto* unit = UnitLit::New(token.span);
    unit->text = Text(token.span);
    switch (token.kind) {
      case K::kPxLit:
        unit->unit = UnitLit::kPx;
        break;

      case K::kPctLit:
        unit->unit = UnitLit::kPct;
        break;

      case K::kFrLit:
        unit->unit = UnitLit::kFr;
        break;

      default:
        unit->unit = UnitLit::kColor;
        break;
    }

    return unit;
  }

  auto ParseLiteralPatternBody() -> Node* {
    const auto token = Next();
    switch (token.kind) {
      case K::kNumber: {
        auto* number = NumberLit::New(token.span);
        number->text = Text(token.span);
        return number;
      }

      case K::kString: {
        if (HasInterpolation(source_.GetText(token.span)))
          ReportInterpolationNotAllowed(token, "in a pattern");

        auto* string = StringLit::New(token.span);
        string->value = Unescape(source_.GetText(token.span));
        return string;
      }

      case K::kTrue:
      case K::kFalse: {
        auto* boolean = BoolLit::New(token.span);
        boolean->value = token.kind == K::kTrue;
        return boolean;
      }

      default:
        return MakeUnit(token);
    }
  }

  auto AtNumericPatternOperand() const -> bool {
    return Is(K::kNumber) || Is(K::kPxLit) || Is(K::kPctLit) || Is(K::kFrLit) || Is(K::kColorLit);
  }

  // `-1`, `10px`, `red`, and so on, as a LiteralPattern; used for the ends of a range pattern.
  auto ParseNumericPatternOperand() -> Node* {
    const auto begin = Here();
    auto* pattern = New<LiteralPattern>(begin);
    if (Accept(K::kMinus))
      pattern->negated = true;

    if (AtNumericPatternOperand()) {
      pattern->literal = ParseLiteralPatternBody();
    } else {
      ExpectedHere("a number");
      pattern->literal = NewMissing();
    }

    pattern->span = SpanFrom(begin);
    return pattern;
  }

  // Whether a range pattern's end follows: a number, a unit or a `-`.
  auto AtPatternRangeEnd() const -> bool {
    return AtNumericPatternOperand() || Is(K::kMinus);
  }

  // `{ x, y: 0, ...rest }`, with the type name already consumed when there is one.
  auto ParseRecordPattern(const uint32_t begin, const bool has_type, const Name& type_name) -> Node* {
    const auto open = Peek();
    auto* pattern = New<RecordPattern>(begin);
    pattern->has_type = has_type;
    pattern->type_name = type_name;
    if (!Expect(K::kLBrace)) {
      pattern->span = SpanFrom(begin);
      return pattern;
    }

    ParseDelimited(K::kRBrace, open.span, [&] {
      if (Is(K::kSpread)) {
        const auto spread = Next();
        if (pattern->has_rest) {
          Report(DiagnosticCodes::kUnexpectedToken, spread.span, "a record pattern can have only one `...`",
                 "second `...` here");
        }

        pattern->has_rest = true;
        if (Is(K::kIdent))
          pattern->rest = ParseName("a name for the remaining fields");

        return;
      }

      const auto field_begin = Here();
      auto* field = FieldPattern::New(Span(field_begin, field_begin));
      field->name = ParseName("a field name");
      if (Accept(K::kColon))
        field->pattern = ParsePattern();

      field->span = SpanFrom(field_begin);
      if (pattern->has_rest) {
        Report(DiagnosticCodes::kUnexpectedToken, field->span, "fields can't follow `...` in a record pattern",
               "this field is after the `...`")
            .WithHelp("put `...rest` last");
      }

      pattern->fields.push_back(field);
    });

    pattern->span = SpanFrom(begin);
    return pattern;
  }

  // `allow_record`: whether `Name {` starts a record pattern. It doesn't in the condition of an `if`, where
  // that `{` is the block.
  auto ParsePattern(const bool allow_record = true) -> Node* {
    NestingGuard guard(*this);
    const auto begin = Here();
    if (!guard.ok)
      return NewError(begin);

    const auto token = Peek();
    switch (token.kind) {
      case K::kUnderscore:
        Next();
        return New<WildcardPattern>(begin);

      case K::kIdent: {
        // `inv.Message`: a type from a module, not a name being bound.
        if (PeekKind(1) == K::kDot && PeekKind(2) == K::kUpperIdent) {
          Next();
          Next();
          const auto member = Next();
          auto* pattern = New<TypePattern>(begin);
          pattern->qualifier = MakeName(token.span, Text(token.span));
          pattern->member = MakeName(member.span, Text(member.span));
          pattern->span = SpanFrom(begin);
          return pattern;
        }

        Next();
        auto* pattern = New<BindingPattern>(begin);
        pattern->name = MakeName(token.span, Text(token.span));
        return pattern;
      }

      case K::kNone:
        Next();
        return New<NonePattern>(begin);

      case K::kLBrace:
        return ParseRecordPattern(begin, false, Name{});

      case K::kUpperIdent: {
        Next();
        const auto name = MakeName(token.span, Text(token.span));
        if (allow_record && Is(K::kLBrace))
          return ParseRecordPattern(begin, true, name);

        auto* pattern = New<VariantPattern>(begin);
        pattern->name = name;
        if (Is(K::kLParen)) {
          const auto open = Next();
          pattern->payload = ParsePattern();
          ExpectClosing(K::kRParen, open.span);
        }

        pattern->span = SpanFrom(begin);
        return pattern;
      }

      case K::kDotDot:
      case K::kDotDotEq: {
        // `..5`, `..=5`
        Next();
        auto* range = New<RangePattern>(begin);
        range->inclusive = token.kind == K::kDotDotEq;
        range->end = ParseNumericPatternOperand();
        range->span = SpanFrom(begin);
        return range;
      }

      case K::kMinus:
      case K::kNumber:
      case K::kString:
      case K::kTrue:
      case K::kFalse:
      case K::kPxLit:
      case K::kPctLit:
      case K::kFrLit:
      case K::kColorLit: {
        Node* first = nullptr;
        if (token.kind == K::kMinus || token.kind == K::kNumber || token.kind == K::kPxLit ||
            token.kind == K::kPctLit || token.kind == K::kFrLit || token.kind == K::kColorLit) {
          first = ParseNumericPatternOperand();
        } else {
          auto* literal = New<LiteralPattern>(begin);
          literal->literal = ParseLiteralPatternBody();
          literal->span = SpanFrom(begin);
          first = literal;
        }

        if (Is(K::kDotDot) || Is(K::kDotDotEq)) {
          const auto inclusive = Next().kind == K::kDotDotEq;
          auto* range = New<RangePattern>(begin);
          range->begin = first;
          range->inclusive = inclusive;
          if (AtPatternRangeEnd())
            range->end = ParseNumericPatternOperand();

          range->span = SpanFrom(begin);
          return range;
        }

        return first;
      }

      case K::kLParen:
        return ParseTuplePattern(begin);

      default:
        ExpectedHere("a pattern");
        return NewMissing();
    }
  }

  // ---- expressions ----------------------------------------------------------

  struct BinaryInfo {
    BinaryOp op;
    int precedence;
    bool right_associative = false;
  };

  // Loosest to tightest: `>>` `<<` (1), ranges (2, handled apart), `??` (3), `||` (4), `&&` (5), `is` (6,
  // handled apart), `==` `!=` (7), `<` `<=` `>` `>=` (8), `+` `-` (9), `*` `/` `%` (10). The pipes `|>` and `<|`
  // are looser than all of these and live in ParseExpression.
  static auto GetBinaryInfo(const Token::Kind kind, BinaryInfo* info) -> bool {
    switch (kind) {
#define DEFINE_CASE(Token, Op, Precedence, ...)                        \
  case K::k##Token:                                                    \
    *info = {BinaryOp::k##Op, (Precedence)__VA_OPT__(, ) __VA_ARGS__}; \
    return true;

      DEFINE_CASE(QQ, Coalesce, 3, true);
      DEFINE_CASE(Or, Or, 4);
      DEFINE_CASE(Implies, Implies, 4, true);
      DEFINE_CASE(And, And, 5);
      DEFINE_CASE(Eq, Eq, 7);
      DEFINE_CASE(Neq, Neq, 7);
      DEFINE_CASE(Lt, Lt, 8);
      DEFINE_CASE(Le, Le, 8);
      DEFINE_CASE(Gt, Gt, 8);
      DEFINE_CASE(Ge, Ge, 8);
      DEFINE_CASE(Plus, Add, 9);
      DEFINE_CASE(BinMinus, Sub, 9);
      DEFINE_CASE(Star, Mul, 10);
      DEFINE_CASE(Slash, Div, 10);
      DEFINE_CASE(Percent, Mod, 10);
      DEFINE_CASE(Amp, Intersect, 11);
#undef DEFINE_CASE
      default:
        return false;
    }
  }

  // An unspaced `-` right after an operand, on the same line, in front of
  // something that starts an operand: someone meant to subtract.
  auto LooksLikeBadSubtraction() const -> bool {
    if (!Is(K::kMinus) || index_ == 0)
      return false;

    const auto& prev = tokens_[index_ - 1];
    const auto& after = Peek(1);
    if (!after.Test(kExpressionStart) || after.kind == K::kMinus || after.kind == K::kBang)
      return false;

    const auto gap = source_.GetText(Span(prev.span.end, Peek().span.begin));
    return gap.find('\n') == std::string_view::npos;
  }

  // Two adjacent tokens: `>>` and `<<` are lexed as two `>` or two `<`, so `Seq<Seq<Int>>` can close both
  // lists, and are put back together here where an operator is expected.
  auto AtAdjacent(const Token::Kind first, const Token::Kind second) const -> bool {
    return Is(first) && PeekKind(1) == second && Peek().span.end == Peek(1).span.begin;
  }

  // Whether a range's end follows `..`: anything that starts an expression, except a `{`, so that
  // `when x in 1.. { ... }` still reads naturally.
  auto AtRangeEnd() const -> bool {
    return Peek().Test(kExpressionStart) && !Is(K::kLBrace);
  }

  // `begin..end`, `begin..=end`, `begin..`, `..end`: `lhs` is the start, or null for a range with none.
  auto ParseRange(const uint32_t begin, Node* lhs) -> Node* {
    const auto op = Next();
    auto* range = New<RangeExpr>(begin);
    range->begin = lhs;
    range->inclusive = op.kind == K::kDotDotEq;
    if (AtRangeEnd()) {
      range->end = ParseOperation(3);
    } else if (range->inclusive) {
      ExpectedHere("the end of the range");
      range->end = NewMissing();
    }

    range->span = SpanFrom(begin);
    return range;
  }

  auto ParseSelect() -> Node* {
    const auto begin = Here();
    const auto select_token = Next();  // `select`
    auto* node = New<Select>(begin);
    const auto open = Peek();
    if (!Expect(K::kLBrace)) {
      node->span = SpanFrom(begin);
      return node;
    }

    const auto kSelectArmStart = K::Set({K::kLet, K::kArrayLeft, K::kIdent, K::kUpperIdent, K::kLParen});
    ParseDelimited(
        K::kRBrace, open.span,
        [&] {
          const auto arm_begin = Here();
          auto* arm = SelectArm::New(Span(arm_begin, arm_begin));

          // `default -> body` (`default` is a contextual identifier)
          if (Is(K::kUnderscore) && PeekKind(1) == K::kArrow) {
            Next();  // consume `default`
            arm->mode = SelectArm::kDefault;
          } else if (Accept(K::kLet)) {
            // `let x = <-ch -> body` or `let res = ch <- val -> body`
            arm->binding = ParseName("a binding name");
            Expect(K::kAssign);
            auto* op_expr = ParseOperation(4);
            if (auto* recv = op_expr->As<ChannelRecv>(); recv && recv->is_blocking) {
              arm->mode = SelectArm::kRecv;
              arm->op = recv;
            } else if (auto* send = op_expr->As<ChannelSend>(); send && send->is_blocking) {
              arm->mode = SelectArm::kSend;
              arm->op = send;
            } else {
              Report(DiagnosticCodes::kUnexpectedToken, op_expr->span,
                     "expected a channel operation (`<-ch` or `ch <- val`) in `select` arm", "not a channel operation");
              arm->op = NewError(op_expr->span.begin);
            }
          } else {
            // Bare `<-ch -> body` or `ch <- val -> body`
            auto* op_expr = ParseOperation(4);
            if (auto* recv = op_expr->As<ChannelRecv>(); recv && recv->is_blocking) {
              arm->mode = SelectArm::kRecv;
              arm->op = recv;
            } else if (auto* send = op_expr->As<ChannelSend>(); send && send->is_blocking) {
              arm->mode = SelectArm::kSend;
              arm->op = send;
            } else {
              Report(DiagnosticCodes::kUnexpectedToken, op_expr->span,
                     "expected `let x = <-ch`, `<-ch`, `ch <- val`, or `default` in `select` arm",
                     "invalid `select` arm");
              arm->op = NewError(op_expr->span.begin);
            }
          }

          Expect(K::kArrow);
          arm->body = ParseExpression();
          arm->span = SpanFrom(arm_begin);
          node->arms.push_back(arm);
        },
        &kSelectArmStart);

    if (node->arms.empty())
      Report(DiagnosticCodes::kUnexpectedToken, select_token.span, "this `select` has no arms", "add at least one arm");

    node->span = SpanFrom(begin);
    return node;
  }

  auto ParseChannelCombinator() -> Node* {
    const auto begin = Here();
    auto* first = ParseOperation(1);

    // `a & b & c` -> ChannelJoin
    if (Is(K::kAmp)) {
      auto* join = New<ChannelJoin>(begin);
      join->channels.push_back(first);
      while (Accept(K::kAmp))
        join->channels.push_back(ParseOperation(1));

      join->span = SpanFrom(begin);
      first = join;
    }

    // `a | b | c` -> ChannelMerge (binds looser than `&`, tighter than `~>`)
    if (Is(K::kBar)) {
      auto* merge = New<ChannelMerge>(begin);
      merge->channels.push_back(first);
      while (Accept(K::kBar)) {
        const auto item_begin = Here();
        auto* item = ParseOperation(1);
        if (Is(K::kAmp)) {
          auto* join = New<ChannelJoin>(item_begin);
          join->channels.push_back(item);
          while (Accept(K::kAmp))
            join->channels.push_back(ParseOperation(1));

          join->span = SpanFrom(item_begin);
          item = join;
        }

        merge->channels.push_back(item);
      }

      merge->span = SpanFrom(begin);
      return merge;
    }

    return first;
  }

  static auto IsForwardStreamToken(const Token::Kind kind) -> bool {
    return kind == K::kStream || kind == K::kStreamOk || kind == K::kStreamErr || kind == K::kStreamSpill;
  }

  static auto IsBackwardStreamToken(const Token::Kind kind) -> bool {
    return kind == K::kStreamBack || kind == K::kStreamOkBack || kind == K::kStreamErrBack ||
           kind == K::kStreamSpillBack;
  }

  static auto ToStreamPipeOp(const Token::Kind kind) -> StreamPipeOp {
    switch (kind) {
      case K::kStream:
        return StreamPipeOp::kForward;
      case K::kStreamBack:
        return StreamPipeOp::kBackward;
      case K::kStreamOk:
        return StreamPipeOp::kForwardOk;
      case K::kStreamOkBack:
        return StreamPipeOp::kBackwardOk;
      case K::kStreamErr:
        return StreamPipeOp::kForwardErr;
      case K::kStreamErrBack:
        return StreamPipeOp::kBackwardErr;
      case K::kStreamSpill:
        return StreamPipeOp::kSpill;
      case K::kStreamSpillBack:
        return StreamPipeOp::kSpillBack;
      default:
        return StreamPipeOp::kDefault;
    }
  }

  static auto IsForwardPipeToken(const Token::Kind kind) -> bool {
    return kind == K::kPipe || kind == K::kPipeOk || kind == K::kPipeErr;
  }

  static auto IsBackwardPipeToken(const Token::Kind kind) -> bool {
    return kind == K::kPipeBack || kind == K::kPipeOkBack || kind == K::kPipeErrBack;
  }

  static auto ToPipeMode(const Token::Kind kind) -> PipeMode {
    switch (kind) {
      case K::kPipeOk:
      case K::kPipeOkBack:
        return PipeMode::kOk;

      case K::kPipeErr:
      case K::kPipeErrBack:
        return PipeMode::kErr;

      default:
        return PipeMode::kPlain;
    }
  }

  auto ParseEagerPipeStage() -> Node* {
    const auto begin = Here();
    auto* lhs = ParseStreamStage();
    bool forward = false;
    bool backward = false;

    while (IsForwardPipeToken(PeekKind()) || IsBackwardPipeToken(PeekKind())) {
      const auto kind = PeekKind();
      const bool is_forward = IsForwardPipeToken(kind);
      if ((is_forward && backward) || (!is_forward && forward)) {
        ReportHere(DiagnosticCodes::kMixedPipes, "forward and reverse pipes can't be mixed in one chain",
                   "this pipe points the other way")
            .WithHelp("put one of the chains in parentheses");
      }

      if (is_forward) {
        forward = true;
        lhs = ParsePipe(begin, lhs, ToPipeMode(kind));
      } else {
        backward = true;
        lhs = ParsePipeBack(begin, lhs, ToPipeMode(kind));
      }
    }

    return lhs;
  }

  class SinkDepthScope {
   private:
    TreeBuilder* owner_;

   public:
    explicit SinkDepthScope(TreeBuilder* owner) :
      owner_(owner) {
      owner_->sink_depth_++;
    }
    SinkDepthScope(SinkDepthScope&& rhs) = delete;
    SinkDepthScope(const SinkDepthScope& rhs) = delete;
    ~SinkDepthScope() {
      owner_->sink_depth_--;
    }

    auto Get() const -> uint32_t {
      return owner_->sink_depth_;
    }

    operator uint32_t() const {
      return owner_->sink_depth_;
    }

    auto operator=(SinkDepthScope&& rhs) = delete;
    auto operator=(const SinkDepthScope& rhs) = delete;
  };

  inline auto ParseStreamSink() -> Node* {
    SinkDepthScope sink_depth(this);
    return ParseChannelCombinator();
  }

  auto ParseStreamStage() -> Node* {
    const auto begin = Here();
    auto* lhs = ParseChannelCombinator();
    bool forward = false;

    while (IsForwardStreamToken(PeekKind()) || IsBackwardStreamToken(PeekKind())) {
      const auto kind = PeekKind();
      if (IsBackwardStreamToken(kind)) {
        if (forward) {
          ReportHere(DiagnosticCodes::kMixedPipes, "forward and reverse stream operators can't be mixed in one chain",
                     "this stream arrow points the other way")
              .WithHelp("put one of the stream chains in parentheses");
        }

        if (auto* ph = lhs->As<Placeholder>())
          lhs = BlackholeSink::New(ph->span);

        return ParseStreamBackTail(begin, lhs);
      }

      forward = true;
      Next();  // consume forward stream operator
      auto* node = New<StreamPipe>(begin);
      node->op = ToStreamPipeOp(kind);
      node->lhs = lhs;
      node->rhs = ParseStreamSink();
      node->span = SpanFrom(begin);
      lhs = node;
    }

    return lhs;
  }

  auto ParseOperation(const int min_precedence) -> Node* {
    // no NestingGuard: each recursive call here has a higher precedence, so
    // this can't nest deeper than the number of precedence levels
    const auto begin = Here();
    Node* lhs = nullptr;
    if ((Is(K::kDotDot) || Is(K::kDotDotEq)) && min_precedence <= 2)
      lhs = ParseRange(begin, nullptr);
    else
      lhs = ParseUnary();

    auto had_range = lhs->Is<RangeExpr>();
    while (true) {
      if (Is(K::kIs) && min_precedence <= 6) {
        Next();
        auto* is = New<IsExpr>(begin);
        is->value = lhs;
        is->pattern = ParsePattern(!no_brace_pattern_);
        is->span = SpanFrom(begin);
        lhs = is;
        continue;
      }

      // a range's `..` stays on the line of its start, so a match arm starting with `..5 ->` isn't taken
      // for the end of the previous arm's body
      if ((Is(K::kDotDot) || Is(K::kDotDotEq)) && min_precedence <= 2 && !had_range && !AtLineStart()) {
        lhs = ParseRange(begin, lhs);
        had_range = true;
        continue;
      }

      if ((Is(K::kArrayLeft) || Is(K::kTryArrayLeft)) && min_precedence <= 4 && !AtLineStart()) {
        const auto op = Next();  // consume `<-` or `<?-`
        auto* send = New<ChannelSend>(begin);
        send->channel = lhs;
        send->is_blocking = (op.kind == K::kArrayLeft);
        send->value = ParseOperation(5);
        send->span = SpanFrom(begin);
        lhs = send;
        continue;
      }

      if (Is(K::kBangBang) && min_precedence <= 3) {
        Next();
        auto* coalesce = New<ErrorCoalesce>(begin);
        coalesce->lhs = lhs;
        coalesce->rhs = ParseOperation(3);
        coalesce->span = SpanFrom(begin);
        lhs = coalesce;
        continue;
      }

      BinaryInfo info{};
      auto width = 1;
      if (AtAdjacent(K::kGt, K::kGt)) {
        info = {BinaryOp::kCompose, 1};
        width = 2;
      } else if (AtAdjacent(K::kLt, K::kLt)) {
        info = {BinaryOp::kComposeBack, 1};
        width = 2;
      } else if (Is(K::kComposeOk)) {
        info = {BinaryOp::kComposeOk, 1};
      } else if (Is(K::kComposeOkBack)) {
        info = {BinaryOp::kComposeOkBack, 1, true};
      } else if (Is(K::kComposeErr)) {
        info = {BinaryOp::kComposeErr, 1};
      } else if (Is(K::kComposeErrBack)) {
        info = {BinaryOp::kComposeErrBack, 1, true};
      } else if (!GetBinaryInfo(PeekKind(), &info)) {
        if (!LooksLikeBadSubtraction())
          break;

        const auto operand = Text(Peek(1).span);
        ReportHere(DiagnosticCodes::kBinaryMinusSpacing, "binary `-` needs whitespace on both sides",
                   "add a space before and after the `-`")
            .WithHelp("did you mean `" + Text(lhs->span) + " - " + operand +
                      "`? `a - b` subtracts, `-b` negates, and `a-b` is a single name");
        info = {BinaryOp::kSub, 9};
      }

      if (info.precedence < min_precedence)
        break;

      const auto op = Next();
      if (width == 2)
        Next();

      auto* binary = New<Binary>(begin);
      binary->op = info.op;
      binary->op_span = Span(op.span.begin, prev_end_);
      binary->lhs = lhs;
      binary->rhs = ParseOperation(info.right_associative ? info.precedence : info.precedence + 1);
      binary->span = SpanFrom(begin);
      lhs = binary;
    }

    return lhs;
  }

  auto ParseUnary() -> Node* {
    NestingGuard guard(*this);
    const auto begin = Here();
    if (!guard.ok)
      return NewError(begin);

    if (Is(K::kMinus) || Is(K::kBang) || Is(K::kAmp)) {
      const auto op = Next();
      auto* unary = New<Unary>(begin);
      unary->op = op.kind == K::kMinus ? Unary::kNeg : (op.kind == K::kBang ? Unary::kNot : Unary::kAddrOf);
      unary->op_span = op.span;
      unary->operand = ParseUnary();
      unary->span = SpanFrom(begin);
      return unary;
    } else if (Is(K::kArrayLeft)) {
      Next();
      auto* recv = New<ChannelRecv>(begin);
      recv->value = ParseUnary();
      recv->is_blocking = true;
      return recv;
    } else if (Is(K::kTryArrayLeft)) {
      Next();
      auto* recv = New<ChannelRecv>(begin);
      recv->value = ParseUnary();
      recv->is_blocking = false;
      return recv;
    }

    return ParsePostfix();
  }

  // The arguments of a call, up to and including the `)`. A bare `_` is a placeholder: `add(_, 10)`.
  void ParseArguments(std::vector<Node*>& args, const Span& opener) {
    FlagScope no_guard(in_guard_, false);
    FlagScope no_contract(in_contract_clause_, false);
    FlagScope no_condition(no_brace_pattern_, false);
    ParseDelimited(K::kRParen, opener, [&] {
      if (Is(K::kUnderscore) && (PeekKind(1) == K::kComma || PeekKind(1) == K::kRParen)) {
        const auto token = Next();
        args.push_back(Placeholder::New(token.span));
        return;
      }

      args.push_back(ParseExpression());
    });
  }

  auto ParsePostfix() -> Node* {
    const auto begin = Here();
    auto* expr = ParsePrimary();
    while (true) {
      if (Is(K::kDot)) {
        Next();
        auto* member = New<Member>(begin);
        member->object = expr;
        member->member = ParseMemberName();
        member->span = SpanFrom(begin);
        expr = member;
      } else if (Is(K::kQDot)) {
        // `a?.b`, `a?.(args)`, `a?.[index]`
        Next();
        if (Is(K::kLParen)) {
          const auto open = Next();
          auto* call = New<Call>(begin);
          call->callee = expr;
          call->optional = true;
          ParseArguments(call->args, open.span);
          call->span = SpanFrom(begin);
          expr = call;
        } else if (Is(K::kLBrack)) {
          expr = ParseIndex(begin, expr, true);
        } else {
          auto* member = New<Member>(begin);
          member->object = expr;
          member->optional = true;
          member->member = ParseMemberName();
          member->span = SpanFrom(begin);
          expr = member;
        }
      } else if (Is(K::kLParen) && !AtLineStart()) {
        const auto open = Next();
        auto* call = New<Call>(begin);
        call->callee = expr;
        ParseArguments(call->args, open.span);
        call->span = SpanFrom(begin);
        expr = call;
      } else if (Is(K::kLBrack) && !AtLineStart()) {
        // not at the start of a line: a Seq on a line of its own is a new expression, not an index
        expr = ParseIndex(begin, expr, false);
      } else if (Is(K::kBang) && !AtLineStart()) {
        Next();
        auto* prop = New<PropagateError>(begin);
        prop->target = expr;
        prop->span = SpanFrom(begin);
        expr = prop;
      } else {
        break;
      }
    }

    return expr;
  }

  auto ParseIndex(const uint32_t begin, Node* object, const bool optional) -> Node* {
    const auto open = Next();  // `[`
    auto* index = New<Index>(begin);
    index->object = object;
    index->optional = optional;

    {
      FlagScope no_guard(in_guard_, false);
      FlagScope no_contract(in_contract_clause_, false);
      FlagScope no_condition(no_brace_pattern_, false);
      index->index = ParseExpression();
    }

    ExpectClosing(K::kRBrack, open.span);
    index->span = SpanFrom(begin);
    return index;
  }

  auto ParseExpression() -> Node* {
    NestingGuard guard(*this);
    const auto begin = Here();
    if (!guard.ok)
      return NewError(begin);

    auto* expr = ParseEagerPipeStage();
    if (Is(K::kPipeFork) || Is(K::kComposeFork) || Is(K::kStreamFork)) {
      const auto tok = Next();
      auto* fork = New<PipeFork>(begin);
      if (tok.kind == K::kPipeFork)
        fork->fork_kind = PipeForkKind::kEager;
      else if (tok.kind == K::kComposeFork)
        fork->fork_kind = PipeForkKind::kLazy;
      else
        fork->fork_kind = PipeForkKind::kStream;

      fork->input = expr;
      if (fork->IsStream())
        ++sink_depth_;

      fork->ok_branch = ParseEagerPipeStage();
      Expect(K::kColon);
      fork->err_branch = ParseExpression();  // right-associative for chained forks
      if (fork->IsStream())
        --sink_depth_;

      fork->span = SpanFrom(begin);
      return fork;
    }

    return expr;
  }

  static auto ContainsPlaceholder(const Node* root) -> bool {
    std::vector<const Node*> stack{root};
    while (!stack.empty()) {
      const auto* node = stack.back();
      stack.pop_back();
      if (node->Is<Placeholder>())
        return true;

      node->ForEachChild([&](const Node* child) {
        stack.push_back(child);
      });
    }

    return false;
  }

  // `name`, `Name` or `name.member.member`
  static auto IsNameChain(const Node* node) -> bool {
    if (node->Is<VarRef>() || node->Is<VariantRef>())
      return true;

    if (const auto* member = node->As<Member>(); member != nullptr && !member->optional)
      return IsNameChain(member->object);

    return false;
  }

  auto ParsePipeBack(const uint32_t begin, Node* function, const PipeMode mode) -> Node* {
    Next();
    auto* node = New<PipeBack>(begin);
    node->mode = mode;
    node->function = function;
    const auto arg_begin = Here();
    auto* argument = ParseStreamStage();
    if (IsBackwardPipeToken(PeekKind()))
      argument = ParsePipeBack(arg_begin, argument, ToPipeMode(PeekKind()));

    node->argument = argument;
    node->span = SpanFrom(begin);
    return node;
  }

  class PipeDepthScope {
   private:
    TreeBuilder* owner_;

   public:
    explicit PipeDepthScope(TreeBuilder* owner) :
      owner_(owner) {
      owner_->pipe_depth_++;
    }

    ~PipeDepthScope() {
      owner_->pipe_depth_--;
    }
  };

  inline auto ParsePipeStage() -> Node* {
    PipeDepthScope pipe_depth(this);
    return ParseStreamStage();
  }

  auto ParsePipe(const uint32_t begin, Node* lhs, const PipeMode mode) -> Node* {
    const auto pipe = Next();
    auto* node = New<Pipe>(begin);
    node->mode = mode;
    node->lhs = lhs;

    auto stage = ParsePipeStage();
    if (ContainsPlaceholder(stage)) {
      node->stage = stage;
    } else if (const auto* call = stage->As<Call>();
               call != nullptr && !call->optional && (IsNameChain(call->callee) || call->callee->Is<Paren>())) {
      node->callee = call->callee;
      node->args = call->args;
    } else if (auto* cast = stage->As<Cast>()) {
      if (!cast->value->Is<Error>()) {
        Report(DiagnosticCodes::kPipeTargetNotCall, stage->span, "the right side of `|>` already has an argument",
               "remove this argument or use `_`")
            .WithLabel(pipe.span, "this pipes the value on its left into the cast");
      }

      node->stage = cast;
    } else {
      if (!stage->Is<Error>()) {
        if (IsNameChain(stage)) {
          Report(DiagnosticCodes::kPipeTargetNotCall, stage->span,
                 "the right side of `|>` must be a call, but `" + Text(stage->span) + "` has no argument list",
                 "add `()` here")
              .WithLabel(pipe.span, "this pipes the value on its left into a call")
              .WithHelp("write `|> " + Text(stage->span) + "()`; the value on the left becomes the first argument");
        } else {
          Report(DiagnosticCodes::kPipeTargetNotCall, stage->span,
                 "the right side of `|>` must be a call, found `" + Text(stage->span) + "`",
                 "expected a function name and arguments here")
              .WithLabel(pipe.span, "this pipes the value on its left into a call")
              .WithHelp(
                  "write it like `value |> name(other, args)`, where the value becomes the first argument, or "
                  "use `_` for the value: `value |> add(_, 1)`");
        }
      }

      node->callee = NewMissing();
    }

    node->span = SpanFrom(begin);
    return node;
  }

  // `( ident, ident ) ->`, or any parenthesized group that is followed by `->`.
  auto LooksLikeLambda() const -> bool {
    int depth = 0;
    for (size_t ahead = 0; ahead < 256; ahead++) {
      const auto kind = PeekKind(ahead);
      if (kind == K::kEof)
        return false;

      if (IsOpener(kind)) {
        depth++;
      } else if (IsCloser(kind)) {
        depth--;
        if (depth == 0)
          return kind == K::kRParen && PeekKind(ahead + 1) == K::kArrow;
      }
    }

    return false;
  }

  auto ParseLambda(const bool is_co = false) -> Node* {
    const auto begin = Here();
    const auto open = Next();
    auto* lambda = New<Lambda>(begin);
    lambda->is_co = is_co;
    ParseDelimited(K::kRParen, open.span, [&] {
      if (Is(K::kLParen)) {
        lambda->params.push_back(MissingName());
        lambda->param_patterns.push_back(ParseTuplePattern(Here()));
      } else if (Is(K::kLBrace)) {
        lambda->params.push_back(MissingName());
        lambda->param_patterns.push_back(ParseRecordPattern(Here(), false, Name{}));
      } else {
        lambda->params.push_back(ParseName("a parameter name"));
        lambda->param_patterns.push_back(nullptr);
      }

      if (Accept(K::kColon))
        lambda->param_types.push_back(ParseTypeExpr());
      else
        lambda->param_types.push_back(nullptr);
    });

    Expect(K::kArrow);
    lambda->body = ParseExpression();
    lambda->span = SpanFrom(begin);
    return lambda;
  }

  // `[a, b]`, or a comprehension: `[ body for x in xs if guard ]`.
  auto ParseSeqLiteral() -> Node* {
    const auto begin = Here();
    const auto open = Next();
    FlagScope no_guard(in_guard_, false);
    FlagScope no_contract(in_contract_clause_, false);
    FlagScope no_condition(no_brace_pattern_, false);
    auto* seq = New<SeqLit>(begin);
    ForExpr* comprehension = nullptr;
    ParseDelimited(K::kRBrack, open.span, [&] {
      auto* element = ParseExpression();
      if (seq->elements.empty() && comprehension == nullptr && Is(K::kFor)) {
        comprehension = ParseComprehensionTail(element);
        return;
      }

      seq->elements.push_back(element);
    });

    if (comprehension != nullptr) {
      if (!seq->elements.empty()) {
        Report(DiagnosticCodes::kUnexpectedToken, seq->elements.front()->span,
               "a comprehension is the only thing between its brackets", "this can't follow a `for`")
            .WithLabel(comprehension->span, "this comprehension");
      }

      comprehension->span = SpanFrom(begin);
      return comprehension;
    }

    seq->span = SpanFrom(begin);
    return seq;
  }

  // The `for x in xs if guard` after the body of `[ body for x in xs if guard ]`.
  auto ParseComprehensionTail(Node* element) -> ForExpr* {
    const auto begin = element->span.begin;
    Next();  // `for`
    auto* node = ForExpr::New(Span(begin, begin));
    node->bracketed = true;
    node->body = element;
    ParseForHead(*node);
    if (Is(K::kFold)) {
      ReportHere(DiagnosticCodes::kUnexpectedToken, "`fold` can't be used in a `[...]` comprehension",
                 "a comprehension builds a Seq, not one value")
          .WithHelp("write the fold as a loop: `for _, x in xs fold total = 0 -> total + x`");
      SkipUntil(K::Set({K::kRBrack}));
    }

    node->span = SpanFrom(begin);
    return node;
  }

  // `{` starts a record when it is `{}`, `{ ...` or `{ name: `; a record update when it is `{ base | `; otherwise a
  // block. `{ x }` is a block, and `{ x: }` is a record with a punned entry.
  auto AtRecordStart() const -> bool {
    const auto next = PeekKind(1);
    if (next == K::kRBrace || next == K::kSpread)
      return true;

    return next == K::kIdent && PeekKind(2) == K::kColon;
  }

  // `{ name.member.member |`
  auto AtRecordUpdateStart() const -> bool {
    size_t at = 1;
    if (PeekKind(at) != K::kIdent)
      return false;

    at++;
    while (PeekKind(at) == K::kDot) {
      at++;
      const auto kind = PeekKind(at);
      if (kind != K::kIdent && kind != K::kUpperIdent && kind != K::kRawIdent)
        return false;

      at++;
    }

    return PeekKind(at) == K::kBar;
  }

  auto ParseBraced() -> Node* {
    FlagScope no_guard(in_guard_, false);
    FlagScope no_contract(in_contract_clause_, false);
    FlagScope no_condition(no_brace_pattern_, false);
    if (AtRecordStart())
      return ParseRecordLiteral();

    if (AtRecordUpdateStart())
      return ParseRecordUpdate();

    return ParseBlock();
  }

  auto ParseRecordLiteral() -> Node* {
    const auto begin = Here();
    const auto open = Next();
    auto* record = New<RecordLit>(begin);
    ParseDelimited(K::kRBrace, open.span, [&] {
      const auto entry_begin = Here();
      auto* entry = Arg::New(Span(entry_begin, entry_begin));
      if (AtPun()) {
        // `{ width: }`: the same as `{ width: width }`
        entry->form = Arg::kPun;
        entry->value = ParsePun(entry->name);
      } else if (Is(K::kIdent) && PeekKind(1) == K::kColon) {
        const auto name = Next();
        Next();  // ':'
        entry->form = Arg::kNamed;
        entry->name = MakeName(name.span, Text(name.span));
        entry->value = ParseExpression();
      } else if (Accept(K::kSpread)) {
        entry->form = Arg::kSpread;
        entry->value = ParseExpression();
      } else {
        // `{ a: 1, 2 }`: not an entry. Say what an entry looks like and skip it.
        ReportHere(DiagnosticCodes::kBadRecordEntry,
                   "expected `name: value`, `name:` or `...spread` in this record, found " + Found(Peek()),
                   "not a record entry")
            .WithLabel(open.span, "this `{` starts a record")
            .WithHelp(
                "every entry in a record needs a name, like `{ x: 1, y: 2 }`, or is a name and a colon on its own, "
                "like `{ x:, y: }`; to copy another record's entries use `...other`");
        SkipUntil(K::Set({K::kComma}));
        entry->form = Arg::kPositional;
        entry->value = NewError(entry_begin);
      }
      entry->span = SpanFrom(entry_begin);
      record->entries.push_back(entry);
    });

    record->span = SpanFrom(begin);
    return record;
  }

  // `{ base | x: 1, pos.y += 2 }`
  auto ParseRecordUpdate() -> Node* {
    const auto begin = Here();
    const auto open = Next();
    auto* update = New<RecordUpdate>(begin);
    const auto base_begin = Here();
    const auto first = Next();
    auto* ref = VarRef::New(first.span);
    ref->name = MakeName(first.span, Text(first.span));
    Node* base = ref;
    while (Is(K::kDot)) {
      Next();
      auto* member = New<Member>(base_begin);
      member->object = base;
      member->member = ParseMemberName();
      member->span = SpanFrom(base_begin);
      base = member;
    }

    update->base = base;
    Expect(K::kBar);
    ParseDelimited(K::kRBrace, open.span, [&] {
      const auto entry_begin = Here();
      auto* entry = UpdateEntry::New(Span(entry_begin, entry_begin));
      entry->path.push_back(ParseName("a field name"));
      while (Accept(K::kDot))
        entry->path.push_back(ParseMemberName());

      const auto op = Peek();
      switch (op.kind) {
        case K::kColon:
          entry->op = UpdateEntry::kSet;
          break;

        case K::kPlusEq:
          entry->op = UpdateEntry::kAdd;
          break;

        case K::kMinusEq:
          entry->op = UpdateEntry::kSub;
          break;

        case K::kStarEq:
          entry->op = UpdateEntry::kMul;
          break;

        case K::kSlashEq:
          entry->op = UpdateEntry::kDiv;
          break;

        case K::kPercentEq:
          entry->op = UpdateEntry::kMod;
          break;

        default:
          ReportHere(DiagnosticCodes::kBadRecordUpdate,
                     "expected `:` or an operator like `+=` after the field name, found " + Found(Peek()),
                     "expected `:` here")
              .WithLabel(open.span, "this `{` starts a record update")
              .WithHelp("an update entry is `x: value`, or `x += value` to change the field in place");
          SkipUntil(K::Set({K::kComma}));
          entry->value = NewMissing();
          entry->span = SpanFrom(entry_begin);
          update->entries.push_back(entry);
          return;
      }

      Next();
      entry->op_span = op.span;
      entry->value = ParseExpression();
      entry->span = SpanFrom(entry_begin);
      update->entries.push_back(entry);
    });

    update->span = SpanFrom(begin);
    if (update->entries.empty()) {
      Report(DiagnosticCodes::kBadRecordUpdate, update->span, "this record update changes nothing",
             "no fields after the `|`")
          .WithHelp("list the fields to change, like `{ p | x: 1 }`");
    }

    return update;
  }

  // A `x.y = ...` where a statement was expected: records are immutable.
  auto DiagnoseAssignToExpression(Node* target) -> bool {
    if (!Is(K::kAssign))
      return false;

    const auto eq = Next();
    auto& d = Report(DiagnosticCodes::kAssignToProperty, Span(target->span.begin, eq.span.end),
                     "`" + Text(target->span) + "` can't be assigned to", "can't assign here");
    if (const auto* member = target->As<Member>(); member != nullptr && member->member.IsRaw() == false) {
      d.WithHelp("records are immutable; build a new one instead: `" + Text(member->object->span) + " = { ..." +
                 Text(member->object->span) + ", " + member->member.text + ": ... }`");
    } else {
      d.WithHelp("only a plain name can be assigned to, like `count = count + 1`");
    }

    ParseExpression();  // parse and drop the right hand side so it isn't reported again
    return true;
  }

  auto ParseBinding(std::vector<Directive*> directives) -> Node* {
    const auto begin = directives.empty() ? Here() : directives.front()->span.begin;
    auto* binding = Binding::New(Span(begin, begin));
    binding->directives = std::move(directives);
    binding->is_let = Is(K::kLet);
    if (binding->is_let)
      Next();

    bool is_upper = false;
    if (binding->is_let && Is(K::kLBrace)) {
      binding->pattern = ParseRecordPattern(Here(), false, Name{});
    } else if (binding->is_let && Is(K::kLParen)) {
      binding->pattern = ParseTuplePattern(Here());
    } else if (binding->is_let && Is(K::kUpperIdent)) {
      is_upper = true;
      const auto tok = Next();
      binding->name = MakeName(tok.span, Text(tok.span));
    } else {
      binding->name = ParseName("a name");
    }

    if (binding->is_let && Accept(K::kColon))
      binding->annotation = ParseTypeExpr();

    if (!Expect(K::kAssign)) {
      binding->value = NewMissing();
    } else {
      binding->value = ParseExpression();
    }

    if (is_upper && binding->annotation == nullptr) {
      const auto* bin = binding->value ? binding->value->As<Binary>() : nullptr;
      const bool is_witness_intersect = (bin != nullptr && bin->op == BinaryOp::kIntersect);
      if (!is_witness_intersect) {
        Report(DiagnosticCodes::kUnexpectedToken, binding->name.span,
               "capitalized names are only allowed for concept witnesses", "names start with a lowercase letter")
            .WithHelp("use lowercase `" + ToKebabCase(binding->name.text) +
                      "` for regular variables, or add a concept annotation like `let " + binding->name.text +
                      ": MyConcept<T> = ...`");
      }
    }

    binding->span = SpanFrom(begin);
    return binding;
  }

  auto AtBindingStart() const -> bool {
    return Is(K::kLet) || (Is(K::kIdent) && PeekKind(1) == K::kAssign);
  }

  auto ParseAssert(const bool allow_assert) -> Node* {
    const auto begin = Here();
    const auto kw = Next();  // `assert`
    if (!allow_assert && !in_test_) {
      Report(DiagnosticCodes::kAssertOutsideTest, kw.span, "`assert` can only be used inside a `test` block",
             "not inside a `test`")
          .WithHelp(
              "move this into a `test \"...\" { ... }` block, or use `static-assert(...)` for compile-time checks");
    }

    auto* node = New<Assert>(begin);

    const auto open = Peek();
    if (!Expect(K::kLParen)) {
      node->cond = NewMissing();
      node->span = SpanFrom(begin);
      return node;
    }

    node->cond = ParseExpression();
    if (Accept(K::kComma) && !Is(K::kRParen)) {
      node->message = ParseExpression();
      if (!node->message->Is<StringLit>() && !node->message->Is<StringTemplate>() && !node->message->Is<Error>()) {
        Report(DiagnosticCodes::kBadAssert, node->message->span, "the message of an `assert` must be a string",
               "not a string");
      }
    }

    ExpectClosing(K::kRParen, open.span);
    node->span = SpanFrom(begin);
    return node;
  }

  void ParseBlockItems(Block* block, const Span& open, const bool allow_set_rules, const bool allow_assert) {
    const auto flush_prev_expr = [&] {
      if (block->result != nullptr) {
        block->statements.push_back(block->result);
        block->result = nullptr;
      }
    };

    while (!Is(K::kRBrace) && !AtEof() && !AtItemKeyword()) {
      const auto before = index_;
      auto directives = ParseDirectives();
      if (AtBindingStart()) {
        flush_prev_expr();
        block->statements.push_back(ParseBinding(std::move(directives)));
      } else if (directives.empty() && Is(K::kAssert)) {
        flush_prev_expr();
        block->statements.push_back(ParseAssert(allow_assert));
      } else if (directives.empty() && Is(K::kDefer)) {
        block->statements.push_back(ParseDefer());
      } else if (directives.empty() && AtSetRule()) {
        flush_prev_expr();
        if (!allow_set_rules) {
          // TODO(@s0cks): implement disallowing set rules
        }

        block->statements.push_back(ParseSetRule());
      } else if (directives.empty() && Is(K::kStaticAssert)) {
        flush_prev_expr();
        block->statements.push_back(ParseStaticAssert());
      } else if (!directives.empty() ? Is(K::kHash) : Peek().Test(kExpressionStart)) {
        flush_prev_expr();
        auto* expr = directives.empty() ? ParseExpression() : ParseUiElement(std::move(directives));
        if (DiagnoseAssignToExpression(expr))
          expr = NewError(expr->span.begin);

        // Koka-style statement `with handler { ... }`: wraps the remainder of this block!
        if (auto* given_expr = expr->As<GivenExpr>(); given_expr && given_expr->body == nullptr) {
          given_expr->has_braces = false;
          const auto tail_begin = Here();
          auto* tail_block = Block::New(Span(tail_begin, tail_begin));
          ParseBlockItems(tail_block, open, allow_set_rules, allow_assert);
          tail_block->span = SpanFrom(tail_begin);
          given_expr->body = tail_block;
          given_expr->span = given_expr->span.Join(tail_block->span);
          block->result = given_expr;
          return;
        }

        if (Is(K::kComma) && block->statements.empty()) {
          ReportHere(DiagnosticCodes::kBadRecordEntry,
                     "`{ ... }` with `" + Text(expr->span) + "` in it is a block, not a record",
                     "a `,` doesn't belong here")
              .WithLabel(open, "this `{` starts a block because its first entry has no name")
              .WithHelp("records need a name for every entry, like `{ value: " + Text(expr->span) +
                        " }`; a block is `{ ... }` holding expressions, with no commas");
          SkipUntil(K::Set({K::kRBrace}));
        }

        block->result = expr;
      } else if (IsGhostModifier()) {
        flush_prev_expr();
        const auto ghost_begin = Here();
        Next();  // consume `ghost` or `~`
        if (Is(K::kLBrace)) {
          auto* gb = static_cast<Block*>(ParseBlock(allow_set_rules, allow_assert));
          gb->is_ghost = true;
          gb->span = SpanFrom(ghost_begin);
          block->statements.push_back(gb);
        } else if (AtBindingStart()) {
          auto* bind = static_cast<Binding*>(ParseBinding(std::move(directives)));
          bind->is_ghost = true;
          bind->span = SpanFrom(ghost_begin);
          block->statements.push_back(bind);
        } else {
          ReportHere(DiagnosticCodes::kUnexpectedToken,
                     "expected `{` or `let` after `ghost` / `~`, found " + Found(Peek()),
                     "expected a ghost block or binding here");
        }
      } else {
        ReportHere(DiagnosticCodes::kUnexpectedToken,
                   "expected a `let` binding, a `set` rule, `defer`, an expression or `}`, found " + Found(Peek()),
                   "not allowed here");
        SkipUntil(K::Set({K::kRBrace, K::kLet, K::kDefer}));
        if (index_ == before && !AtEof() && !Is(K::kRBrace) && !AtItemKeyword())
          Next();
      }
    }
  }

  auto ParseBlock(const bool allow_set_rules = true, const bool allow_assert = false) -> Node* {
    const auto begin = Here();
    auto* block = New<Block>(begin);
    const auto open = Peek();
    if (!Expect(K::kLBrace)) {
      block->span = Span(prev_end_, prev_end_);
      return block;
    }

    ParseBlockItems(block, open.span, allow_set_rules, allow_assert);
    ExpectClosing(K::kRBrace, open.span);
    block->span = SpanFrom(begin);
    return block;
  }

  // The condition of an `if`, `when` or `match`: a `{` after it is the block, never a record pattern.
  auto ParseCondition() -> Node* {
    FlagScope condition(no_brace_pattern_, true);
    return ParseExpression();
  }

  auto ParseIf() -> Node* {
    NestingGuard guard(*this);
    const auto begin = Here();
    if (!guard.ok)
      return NewError(begin);

    const auto if_token = Next();
    auto* node = New<IfExpr>(begin);
    node->condition = ParseCondition();
    node->then_branch = ParseBlock();
    if (Accept(K::kElse)) {
      node->else_branch = Is(K::kIf) ? ParseIf() : ParseBlock();
    } else {
      ReportHere(DiagnosticCodes::kIfWithoutElse, "this `if` has no `else`, found " + Found(Peek()) + " instead",
                 "expected `else` here", true)
          .WithLabel(if_token.span, "this `if` is an expression, so it must produce a value either way")
          .WithHelp("add an `else` branch: `if cond { a } else { b }`, or use `when cond { a }` for None");
    }

    node->span = SpanFrom(begin);
    return node;
  }

  // `when cond { body }`: an `if` with an implicit `else None`.
  auto ParseWhen() -> Node* {
    NestingGuard guard(*this);
    const auto begin = Here();
    if (!guard.ok)
      return NewError(begin);

    const auto when_token = Next();
    auto* node = New<WhenExpr>(begin);
    node->condition = ParseCondition();
    node->body = ParseBlock();
    if (Is(K::kElse)) {
      ReportHere(DiagnosticCodes::kWhenWithElse, "a `when` can't have an `else`", "unexpected `else`")
          .WithLabel(when_token.span, "this `when` is None when its condition is false")
          .WithHelp("use `if cond { a } else { b }` when both cases have a value");
      Next();
      if (Is(K::kIf))
        ParseIf();
      else if (Is(K::kLBrace))
        ParseBlock();
    }

    node->span = SpanFrom(begin);
    return node;
  }

  auto ParseMatch() -> Node* {
    const auto begin = Here();
    const auto match_token = Next();
    auto* node = New<MatchExpr>(begin);
    node->scrutinee = ParseCondition();
    const auto open = Peek();
    if (!Expect(K::kLBrace)) {
      node->span = SpanFrom(begin);
      return node;
    }

    ParseDelimited(
        K::kRBrace, open.span,
        [&] {
          const auto arm_begin = Here();
          auto* arm = MatchArm::New(Span(arm_begin, arm_begin));
          arm->pattern = ParsePattern();
          if (Accept(K::kIf)) {
            FlagScope guard(in_guard_, true);
            arm->guard = ParseExpression();
          }

          Expect(K::kArrow);
          arm->body = ParseExpression();
          arm->span = SpanFrom(arm_begin);
          node->arms.push_back(arm);
        },
        &kPatternStart);

    if (node->arms.empty()) {
      Report(DiagnosticCodes::kEmptyMatch, match_token.span, "this `match` has no arms", "nothing to match against")
          .WithHelp("add at least one arm, like `_ -> value`");
    }

    node->span = SpanFrom(begin);
    return node;
  }

  // `i in xs if guard`, `i, x in xs if guard`, `_, x in xs`: the part of a loop up to its `->`. Like Go,
  // one name is the index and two are the index and the element.
  void ParseForHead(ForExpr& node) {
    if (Is(K::kUnderscore)) {
      const auto token = Next();
      node.first = MakeName(token.span, "_");
    } else {
      node.first = ParseName("a loop variable name");
    }

    if (Accept(K::kComma))
      node.second = ParsePattern();

    if (Is(K::kComma)) {
      ReportHere(DiagnosticCodes::kBadForBinding, "a `for` binds at most two names, found a third", "no third binding")
          .WithHelp("the first name is the index and the second is the element: `for i, x in xs`");
      SkipUntil(K::Set({K::kIn, K::kArrow}));
    }

    Expect(K::kIn);
    node.iterable = ParseExpression();
    if (Accept(K::kIf)) {
      FlagScope guard(in_guard_, true);
      node.guard = ParseExpression();
    }
  }

  auto ParseFor() -> Node* {
    const auto begin = Here();
    const auto for_token = Next();
    auto* node = New<ForExpr>(begin);
    ParseForHead(*node);
    if (Accept(K::kFold)) {
      node->has_fold = true;
      node->accumulator = ParseName("an accumulator name");
      Expect(K::kAssign);
      node->initial = ParseExpression();
    }

    if (!Accept(K::kArrow)) {
      ReportHere(DiagnosticCodes::kForWithoutArrow,
                 "expected `->` before the body of this loop, found " + Found(Peek()), "expected `->` here")
          .WithLabel(for_token.span, "this loop")
          .WithHelp("a loop reads `for _, item in items -> body`, or `for _, item in items fold acc = start -> body`");
    }

    node->body = ParseExpression();
    node->span = SpanFrom(begin);
    return node;
  }

  // `:name` in the arguments of an element: the element's id. It has to be the first argument, and an element
  // has one; a second, or one after other arguments, is reported and skipped.
  void ParseUiId(UiElement& element) {
    const auto colon = Next();  // ':'
    if (!Is(K::kIdent)) {
      ReportHere(DiagnosticCodes::kBadElementId, "expected a name after `:`, found " + Found(Peek()),
                 "an id is `:` and a name")
          .WithHelp("write the id as `:name`, like `#button(:my-button, fill: red)`");
      return;
    }

    const auto token = Next();
    const auto name = MakeName(token.span, Text(token.span));
    if (element.has_id) {
      Report(DiagnosticCodes::kBadElementId, SpanFrom(colon.span.begin), "an element has one id", "remove this id")
          .WithLabel(element.id.span, "the id is already given here");
      return;
    }

    if (!element.props.empty()) {
      Report(DiagnosticCodes::kBadElementId, SpanFrom(colon.span.begin), "the id comes first",
             "move the id before the other arguments")
          .WithHelp("the id is the first argument of an element: `#button(:my-button, fill: red)`");
    }

    element.has_id = true;
    element.id = name;
  }

  auto ParseUiElement(std::vector<Directive*> directives) -> Node* {
    NestingGuard guard(*this);
    if (!guard.ok)
      return NewMissing();

    const auto begin = directives.empty() ? Here() : directives.front()->span.begin;
    auto* element = UiElement::New(Span(begin, begin));
    element->directives = std::move(directives);
    if (!Expect(K::kHash)) {
      element->span = SpanFrom(begin);
      return element;
    }

    bool seen_positional = false;
    bool seen_on_click = false;
    std::optional<Span> lparen_span{};
    std::optional<Span> rparen_span{};
    std::optional<uint32_t> first_positional{};
    if (Is(K::kIdent)) {
      const auto tag = Next();
      element->tag = MakeName(tag.span, Text(tag.span));
    } else {
      ExpectedHere("an element name after `#`");
      element->tag = MissingName();
    }

    if (Is(K::kLParen)) {
      const auto open = Next();
      lparen_span = open.span;
      element->has_props = true;
      ParseDelimited(K::kRParen, open.span, [&] {
        // `#button(:my-button, fill: red)`: the id is first, and there is one
        if (Is(K::kColon)) {
          ParseUiId(*element);
          return;
        }

        element->props.push_back(ParseUiArg());
      });

      if (prev_end_ > open.span.end && source_.GetText(Span(prev_end_ - 1, prev_end_)) == ")")
        rparen_span = Span(prev_end_ - 1, prev_end_);

      // positional arguments come last, like in Typst
      for (const auto* prop : element->props) {
        const auto* arg = prop->As<Arg>();
        if (arg->name.text == "on-click") {
          seen_on_click = true;
        } else if (arg->form == Arg::kPositional) {
          if (!first_positional)
            first_positional = arg->span.begin;

          seen_positional = true;
        } else if (seen_positional) {
          Report(DiagnosticCodes::kPositionalNotLast, arg->span, "this argument comes after a positional one",
                 "move it before the positional argument")
              .WithHelp("positional arguments go last, like `#text(fill: red, \"hi\")`");
          break;
        }
      }
    }

    ParseContractClauses(element->contracts);

    if (Is(K::kLBrace)) {
      const auto open = Next();
      element->has_children = true;
      ParseUiChildren(*element, open.span);
    }

    element->span = SpanFrom(begin);

    if (element->tag.text == "text" && !seen_positional) {
      auto& diag = Warn(DiagnosticCodes::kEmptyTextNode, element->span, "#text is missing value", "add some text")
                       .WithHelp("#text elements should have a value, e.g. #text(\"Hello World\")");
      const bool has_any_arg = element->has_id || !element->props.empty();
      if (!has_any_arg) {
        diag.WithSuggestion({
            TextEdit::Kind::kFix,
            Span{rparen_span->begin, rparen_span->begin},
            "\"My Text\"",
        });
      } else {
        diag.WithSuggestion({
            TextEdit::Kind::kFix,
            Span{rparen_span->begin, rparen_span->begin},
            ", \"My Text\"",
        });
      }
    } else if (element->tag.text == "button" && !seen_on_click) {
      auto& diag =
          Warn(DiagnosticCodes::kButtonMissingOnClick, element->span, "#button is missing on-click",
               "add an on-click property")
              .WithHelp("#button elements should have an on-click property, like: #button(on-click: MyMessage)");
      if (lparen_span && rparen_span) {
        const bool has_any_arg = element->has_id || !element->props.empty();
        if (!has_any_arg) {
          diag.WithSuggestion({
              TextEdit::Kind::kFix,
              Span{rparen_span->begin, rparen_span->begin},
              "on-click: MyMessage",
          });
        } else if (first_positional) {
          diag.WithSuggestion({TextEdit::Kind::kFix,
                               Span{
                                   *first_positional,
                                   *first_positional,
                               },
                               "on-click: MyMessage, "});
        } else {
          diag.WithSuggestion({TextEdit::Kind::kFix,
                               Span{
                                   rparen_span->begin,
                                   rparen_span->begin,
                               },
                               ", on-click: MyMessage"});
        }
      } else if (!lparen_span) {
        diag.WithSuggestion({
            TextEdit::Kind::kFix,
            Span{
                element->tag.span.end,
                element->tag.span.end,
            },
            "(on-click: MyMessage)",
        });
      }
    }

    return element;
  }

  void ParseUiChildren(UiElement& element, const Span& open) {
    while (!Is(K::kRBrace) && !AtEof() && !AtItemKeyword()) {
      const auto before = index_;
      auto directives = ParseDirectives();
      if (Is(K::kHash)) {
        element.children.push_back(ParseUiElement(std::move(directives)));
      } else if (AtBindingStart()) {
        element.children.push_back(ParseBinding(std::move(directives)));
      } else if (directives.empty() && AtSetRule()) {
        element.children.push_back(ParseSetRule());
      } else if (directives.empty() && Peek().Test(kChildExpressionStart)) {
        // a string is a text node, `1fr` a spacer, and `when`, `if`, `for`, `match` and calls produce nodes
        element.children.push_back(ParseExpression());
      } else if (IsGhostModifier()) {
        const auto ghost_begin = Here();
        Next();  // consume `ghost` or `~`
        if (Is(K::kLBrace)) {
          if (!directives.empty()) {
            ReportHere(DiagnosticCodes::kUnexpectedToken, "ghost blocks cannot have directives",
                       "remove the ghost modifier or the directive");
          }

          auto* gb = static_cast<Block*>(ParseBlock());
          gb->is_ghost = true;
          gb->span = SpanFrom(ghost_begin);
          element.children.push_back(gb);
        } else if (AtBindingStart()) {
          auto* bind = static_cast<Binding*>(ParseBinding(std::move(directives)));
          bind->is_ghost = true;
          bind->span = SpanFrom(ghost_begin);
          element.children.push_back(bind);
        } else if (Is(K::kHash)) {
          auto* ui = static_cast<UiElement*>(ParseUiElement(std::move(directives)));
          ui->is_ghost = true;
          ui->span = SpanFrom(ghost_begin);
          element.children.push_back(ui);
        } else {
          ReportHere(DiagnosticCodes::kUnexpectedToken,
                     "expected `{` or `let` or #element after `ghost` / `~`, found " + Found(Peek()),
                     "expected a ghost block or binding here");
        }
      } else {
        ReportHere(
            DiagnosticCodes::kUnexpectedToken,
            "expected a child `#element`, a string, a `let` binding, a `set` rule or `}`, found " + Found(Peek()),
            "not allowed here")
            .WithLabel(open, "inside the children of this element")
            .WithHelp(
                "children are `#elements`, strings (which become text), spacers like `1fr`, `when`/`if`/`for` "
                "expressions, calls, `let` bindings and `set` rules");
        SkipUntil(K::Set({K::kGhost, K::kTilde, K::kRBrace, K::kHash, K::kLet}));
        if (index_ == before && !AtEof() && !Is(K::kRBrace) && !AtItemKeyword())
          Next();
      }
    }

    ExpectClosing(K::kRBrace, open);
  }

  auto ParseStreamBackTail(const uint32_t begin, Node* target) -> Node* {
    const auto op = Next();  // consume `<~`, `<?~`, `<!~`, or `<=~`
    auto* node = New<StreamPipe>(begin);
    node->op = ToStreamPipeOp(op.kind);
    node->lhs = target;

    const auto src_begin = Here();
    auto* src = ParseChannelCombinator();

    if (IsBackwardStreamToken(PeekKind()))
      src = ParseStreamBackTail(src_begin, src);
    else if (IsForwardStreamToken(PeekKind()))
      ReportHere(DiagnosticCodes::kMixedPipes, "forward and reverse stream operators can't be mixed in one chain",
                 "this stream arrow points the other way")
          .WithHelp("put one of the stream chains in parentheses");

    node->rhs = src;
    node->span = SpanFrom(begin);
    return node;
  }

  auto ParsePrimary() -> Node* {
    const auto begin = Here();
    const auto token = Peek();
    switch (token.kind) {
      case K::kNumber: {
        Next();
        auto* number = New<NumberLit>(begin);
        number->text = Text(token.span);
        return number;
      }

      case K::kGiven:
        return ParseGiven();

      case K::kString:
        return ParseStringExpr();

      case K::kUnderscore: {
        Next();
        if (sink_depth_ > 0 || IsBackwardStreamToken(PeekKind()))
          return New<BlackholeSink>(begin);

        if (pipe_depth_ == 0 && contract_ensures_depth_ == 0) {
          Report(DiagnosticCodes::kPlaceholderOutsideCall, token.span,
                 "`_` can only be used as a whole argument of a call, inside a `|>` stage, or as a stream sink",
                 "not allowed here")
              .WithHelp(
                  "`add(_, 10)` is a function waiting for its first argument, and `rx ~> _` discards stream items");
        }

        return New<Placeholder>(begin);
      }

      case K::kTrue:
      case K::kFalse: {
        Next();
        auto* boolean = New<BoolLit>(begin);
        boolean->value = token.kind == K::kTrue;
        return boolean;
      }

      case K::kGhost:
      case K::kTilde: {
        Next();  // consume `ghost` or `~`
        if (Is(K::kHash)) {
          auto* ui = static_cast<UiElement*>(ParseUiElement({}));
          ui->is_ghost = true;
          ui->span = SpanFrom(begin);
          return ui;
        } else if (Is(K::kLBrace)) {
          auto* gb = static_cast<Block*>(ParseBlock());
          gb->is_ghost = true;
          gb->span = SpanFrom(begin);
          return gb;
        } else if (Is(K::kLParen)) {
          const auto open = Next();
          auto* paren = New<Paren>(begin);
          paren->is_ghost = true;
          paren->inner = ParseExpression();
          ExpectClosing(K::kRParen, open.span);
          paren->span = SpanFrom(begin);
          return paren;
        }

        ReportHere(DiagnosticCodes::kUnexpectedToken, "expected `(` or `{` after `ghost` / `~`, found " + Found(Peek()),
                   "expected `(...)` or `{ ... }` here");
        return NewError(begin);
      }

      case K::kNone:
        Next();
        return New<NoneLit>(begin);

      case K::kPxLit:
      case K::kPctLit:
      case K::kFrLit:
      case K::kColorLit:
        Next();
        return MakeUnit(token);

      case K::kIdent: {
        Next();
        auto* ref = New<VarRef>(begin);
        ref->name = MakeName(token.span, Text(token.span));
        return ref;
      }

      case K::kUpperIdent: {
        const auto name_text = Text(token.span);
        if (IsCastTarget(name_text) && PeekKind(1) == K::kLParen) {
          Next();                    // consume target type name (`String`, `Int`, `Float`, `Bool`)
          const auto open = Next();  // consume `(`
          auto* cast = New<Cast>(begin);
          cast->target = MakeName(token.span, name_text);

          FlagScope no_guard(in_guard_, false);
          FlagScope no_condition(no_brace_pattern_, false);
          if (Is(K::kRParen)) {
            if (pipe_depth_ == 0) {
              ReportHere(DiagnosticCodes::kUnexpectedToken, "`" + name_text + "()` requires 1 argument",
                         "expected an expression here");
            }

            cast->value = NewMissing();
          } else {
            cast->value = ParseExpression();
            if (Is(K::kComma)) {
              ReportHere(DiagnosticCodes::kUnexpectedToken, "`" + name_text + "()` takes only 1 argument",
                         "unexpected extra argument");
              SkipUntil(K::Set({K::kRParen}));
            }
          }

          ExpectClosing(K::kRParen, open.span);
          cast->span = SpanFrom(begin);
          return cast;
        }

        Next();
        auto* ref = New<VariantRef>(begin);
        ref->name = MakeName(token.span, name_text);
        return ref;
      }

      case K::kLBrack:
        return ParseSeqLiteral();

      case K::kLBrace:
        return ParseBraced();

      case K::kIf:
        return ParseIf();

      case K::kWhen:
        return ParseWhen();

      case K::kMatch:
        return ParseMatch();

      case K::kFor:
        return ParseFor();

      case K::kDirective: {
        auto directives = ParseDirectives();
        if (!Is(K::kHash)) {
          ReportHere(DiagnosticCodes::kUnexpectedToken,
                     "expected a `#element` after this directive, found " + Found(Peek()), "expected `#` here")
              .WithLabel(directives.back()->span, "directives in an expression apply to the element after them");
          return NewError(begin);
        }

        return ParseUiElement(std::move(directives));
      }

      case K::kHash:
        return ParseUiElement({});

      case K::kLParen: {
        if (!in_guard_ && !in_contract_clause_ && LooksLikeLambda())
          return ParseLambda();

        const auto open = Next();
        FlagScope no_guard(in_guard_, false);
        FlagScope no_condition(no_brace_pattern_, false);

        if (Accept(K::kRParen)) {
          Report(DiagnosticCodes::kUnexpectedToken, SpanFrom(begin), "empty `()` is not a valid expression",
                 "empty parentheses")
              .WithHelp("use `None` for no value, or write a tuple like `(1, 2)`");
          return NewError(begin);
        }

        const auto parse_tuple_elem = [&]() -> Node* {
          if (Is(K::kSpread)) {
            const auto spread_tok = Next();
            auto* arg = Arg::New(spread_tok.span);
            arg->form = Arg::kSpread;
            arg->value = ParseExpression();
            arg->span = SpanFrom(spread_tok.span.begin);
            return arg;
          }

          return ParseExpression();
        };

        auto* first = parse_tuple_elem();
        if (!Accept(K::kComma)) {
          if (const auto* arg = first->As<Arg>(); arg && arg->form == Arg::kSpread) {
            Report(DiagnosticCodes::kUnexpectedToken, arg->span,
                   "spread `...` is only valid inside a tuple, record, list, or call", "unexpected `...`");
            return NewError(begin);
          }

          auto* paren = New<Paren>(begin);
          paren->inner = first;
          ExpectClosing(K::kRParen, open.span);
          paren->span = SpanFrom(begin);
          return paren;
        }

        auto* tuple = New<TupleLit>(begin);
        tuple->elements.push_back(first);
        ParseDelimited(K::kRParen, open.span, [&] {
          tuple->elements.push_back(parse_tuple_elem());
        });
        tuple->span = SpanFrom(begin);
        return tuple;
      }

      case K::kElse:
        ReportHere(DiagnosticCodes::kDuplicateElse, "this `else` has no `if` to belong to", "no matching `if`")
            .WithHelp("an `else` must directly follow the closing `}` of an `if` block");
        return NewMissing();

      case K::kBinMinus:
        ReportHere(DiagnosticCodes::kUnexpectedToken, "expected an expression, found `-`",
                   "expected an expression here")
            .WithHelp("a negative number is written without a space, like `-1`");
        return NewMissing();

      case K::kCo: {
        Next();  // `co`
        if (!Is(K::kLParen) || !LooksLikeLambda()) {
          ReportHere(DiagnosticCodes::kUnexpectedToken, "expected `(params) -> ...` after `co`",
                     "expected a coroutine lambda here");
          return NewError(begin);
        }

        auto* lam = static_cast<Lambda*>(ParseLambda(/*is_co=*/true));
        lam->span = SpanFrom(begin);
        return lam;
      }

      case K::kSelect:
        return ParseSelect();

      default:
        ExpectedHere("an expression");
        return NewMissing();
    }
  }

  auto ParseTupleElement() -> Node* {
    if (Accept(K::kSpread)) {
      const auto begin = prev_end_ - 3;
      auto* spread = New<Arg>(begin);  // or reuse Expr Spread / Arg::kSpread
      spread->form = Arg::kSpread;
      spread->value = ParseExpression();
      spread->span = SpanFrom(begin);
      return spread;
    }

    return ParseExpression();
  }

  auto ParseTuplePattern(const uint32_t begin) -> Node* {
    const auto open = Next();  // '('
    auto* pattern = New<TuplePattern>(begin);
    ParseDelimited(K::kRParen, open.span, [&] {
      if (Is(K::kSpread)) {
        const auto spread = Next();
        if (pattern->rest_index >= 0) {
          Report(DiagnosticCodes::kUnexpectedToken, spread.span, "a tuple pattern can have only one `...`",
                 "second `...` here");
        }

        pattern->rest_index = pattern->elements.size();
        if (Is(K::kIdent))
          pattern->rest = ParseName("a name for the remaining elements");

        return;
      }

      pattern->elements.push_back(ParsePattern());
    });

    pattern->span = SpanFrom(begin);
    return pattern;
  }

  // ---- strings --------------------------------------------------------------

  // The expression inside one `{...}` of a string, parsed on its own from its slice of the file.
  auto ParseInterpolation(const uint32_t inner_begin, const uint32_t inner_end, const uint32_t open,
                          const uint32_t close) -> Node* {
    auto lexed = LexRange(source_, inner_begin, inner_end, diagnostics_);
    if (lexed.tokens.size() == 1) {
      Report(DiagnosticCodes::kBadInterpolation, Span(open, close), "this interpolation is empty",
             "nothing between the braces")
          .WithHelp("put an expression in the braces, like `{count}`, or write `\\{` for a literal brace");
      return Error::New(Span(open, close));
    }

    TreeBuilder inner(tree_, options_, lexed.tokens);
    inner.depth_ = depth_;
    inner.prev_end_ = inner_begin;
    inner.in_interpolation_ = true;
    auto* expr = inner.ParseExpression();
    if (!inner.AtEof()) {
      auto& d = inner.ReportHere(DiagnosticCodes::kBadInterpolation,
                                 "unexpected " + inner.Found(inner.Peek()) + " in this interpolation",
                                 "an interpolation holds one expression");
      if (inner.Is(K::kColon))
        d.WithHelp("format specifiers like `{x:.2}` are not supported yet");
    }

    return expr;
  }

  // A string token: a StringLit, or a StringTemplate when it has `{...}` in it.
  auto ParseStringExpr() -> Node* {
    const auto token = Next();
    const auto raw = source_.GetText(token.span);
    if (token.malformed || !HasInterpolation(raw)) {
      auto* string = StringLit::New(token.span);
      string->value = Unescape(raw);
      return string;
    }

    auto* tmpl = StringTemplate::New(token.span);
    std::string text{};
    size_t at = 1;  // after the opening quote
    while (at < raw.size()) {
      const auto c = raw[at];
      if (c == '"')
        break;

      if (c == '\\' && at + 1 < raw.size()) {
        const auto next = raw[at + 1];
        text.push_back(next == 'n' ? '\n' : next == 't' ? '\t' : next);
        at += 2;
        continue;
      }

      if (c == '{') {
        const auto stop = SkipInterpolation(raw, at);
        if (stop <= at + 1 || stop > raw.size() || raw[stop - 1] != '}')
          break;  // the lexer has already reported it

        tmpl->texts.push_back(std::move(text));
        text.clear();
        const auto base = token.span.begin;
        tmpl->exprs.push_back(ParseInterpolation(base + static_cast<uint32_t>(at) + 1,
                                                 base + static_cast<uint32_t>(stop) - 1,
                                                 base + static_cast<uint32_t>(at), base + static_cast<uint32_t>(stop)));
        at = stop;
        continue;
      }

      text.push_back(c);
      at++;
    }

    tmpl->texts.push_back(std::move(text));
    return tmpl;
  }

  // ---- `set` and `static-assert` --------------------------------------------

  // `set button(fill: black)`
  auto ParseSetRule() -> Node* {
    const auto begin = Here();
    Next();  // `set`
    auto* rule = New<SetRule>(begin);
    if (Is(K::kIdent)) {
      const auto tag = Next();
      rule->tag = MakeName(tag.span, Text(tag.span));
    } else {
      ExpectedHere("an element name after `set`");
      rule->tag = MissingName();
    }

    if (Is(K::kLParen)) {
      const auto open = Next();
      rule->has_props = true;
      ParseDelimited(K::kRParen, open.span, [&] {
        rule->props.push_back(ParseUiArg());
      });
    } else {
      ReportHere(DiagnosticCodes::kUnexpectedToken, "expected `(` and the properties to set, found " + Found(Peek()),
                 "expected `(` here")
          .WithHelp("a set rule looks like `set button(fill: black)`");
    }

    rule->span = SpanFrom(begin);
    return rule;
  }

  // `static-assert(condition, "message")`
  auto ParseStaticAssert() -> Node* {
    const auto begin = Here();
    Next();  // `static-assert`
    auto* node = New<StaticAssert>(begin);
    const auto open = Peek();
    if (!Expect(K::kLParen)) {
      node->condition = NewMissing();
      node->span = SpanFrom(begin);
      return node;
    }

    node->condition = ParseExpression();
    if (Accept(K::kComma) && !Is(K::kRParen)) {
      node->message = ParseExpression();
      if (!node->message->Is<StringLit>() && !node->message->Is<StringTemplate>() && !node->message->Is<Error>()) {
        Report(DiagnosticCodes::kBadStaticAssert, node->message->span,
               "the message of a `static-assert` must be a string", "not a string");
      }
    }

    ExpectClosing(K::kRParen, open.span);
    node->span = SpanFrom(begin);
    return node;
  }

  auto ParseTypeDecl(std::vector<Directive*> directives, const bool is_pub = false, const bool is_sealed = false)
      -> Node* {
    const auto begin = directives.empty() ? Here() : directives.front()->span.begin;
    auto* decl = TypeDecl::New(Span(begin, begin));
    decl->directives = std::move(directives);
    decl->is_pub = is_pub;
    decl->is_sealed = is_sealed;
    Next();  // `type`
    if (Is(K::kUpperIdent)) {
      const auto name = Next();
      decl->name = MakeName(name.span, Text(name.span));
    } else {
      ExpectedHere("a capitalized type name");
      if (Is(K::kIdent)) {
        const auto name = Next();
        decl->name = MakeName(name.span, Text(name.span));
      } else {
        decl->name = MissingName();
      }
    }

    if (Is(K::kLt)) {
      const auto open = Next();
      while (true) {
        if (Is(K::kUpperIdent)) {
          const auto param = Next();
          decl->type_params.push_back(MakeName(param.span, Text(param.span)));
        } else {
          ExpectedHere("a capitalized type parameter name");
          break;
        }

        if (!Accept(K::kComma))
          break;
      }

      ExpectClosing(K::kGt, open.span);
    }

    if (!Expect(K::kAssign)) {
      decl->type = NewMissing();
    } else {
      decl->is_distinct = Accept(K::kDistinct);
      decl->type = ParseTypeExpr();
    }

    decl->predicate = ParseRefinementPredicate();
    decl->span = SpanFrom(begin);
    return decl;
  }

  auto ParseTopLevelGhostBlock() -> Node* {
    const auto begin = Here();
    Next();  // `ghost` or `~`
    auto* block = New<Block>(begin);
    block->is_ghost = true;
    block->is_toplevel = true;
    const auto open = Peek();
    if (!Expect(K::kLBrace)) {
      block->span = SpanFrom(begin);
      return block;
    }

    while (!Is(K::kRBrace) && !AtEof()) {
      const auto before = index_;
      auto directives = ParseDirectives();
      if (Is(K::kFn)) {
        auto* fn = static_cast<FnDecl*>(ParseFnDecl(std::move(directives)));
        fn->is_ghost = true;
        block->statements.push_back(fn);
      } else if (Is(K::kLet) || (Is(K::kIdent) && PeekKind(1) == K::kAssign)) {
        auto* bind = static_cast<Binding*>(ParseBinding(std::move(directives)));
        bind->is_ghost = true;
        block->statements.push_back(bind);
      } else if (Is(K::kType)) {
        auto* td = static_cast<TypeDecl*>(ParseTypeDecl(std::move(directives)));
        td->is_ghost = true;
        block->statements.push_back(td);
      } else if (directives.empty() && Is(K::kStaticAssert)) {
        block->statements.push_back(ParseStaticAssert());
      } else if (directives.empty() && IsGhostModifier() && PeekKind(1) == K::kLBrace) {
        block->statements.push_back(ParseTopLevelGhostBlock());
      } else if (Is(K::kExtern)) {
        auto* ext = static_cast<ExternDecl*>(ParseExternDecl(std::move(directives)));
        ext->is_ghost = true;
        block->statements.push_back(ext);
      } else {
        ReportHere(DiagnosticCodes::kUnexpectedToken,
                   "expected `fn`, `let`, `type`, or `static-assert` inside a top-level ghost block",
                   "not allowed in top-level ghost block");
        SkipUntil(K::Set({K::kRBrace, K::kExtern, K::kFn, K::kLet, K::kType, K::kStaticAssert}));
        if (index_ == before && !AtEof() && !Is(K::kRBrace))
          Next();
      }
    }

    ExpectClosing(K::kRBrace, open.span);
    block->span = SpanFrom(begin);
    return block;
  }

  // Parameters up to and including the `)`. `variadic` is set for a trailing
  // `...` when the caller allows one.
  void ParseParams(std::vector<Node*>& params, const Span& open, bool* variadic) {
    enum class ParamPhase : uint8_t { kPositional = 0, kDefaulted = 1, kGhosted = 2, kVariadic = 3 };
    ParamPhase phase = ParamPhase::kPositional;

    while (true) {
      if (Accept(K::kRParen))
        return;

      if (AtEof() || AtItemKeyword()) {
        ExpectClosing(K::kRParen, open);
        return;
      }

      const auto before = index_;
      if (Is(K::kSpread) && variadic != nullptr) {
        Next();
        *variadic = true;
        phase = ParamPhase::kVariadic;
        Accept(K::kComma);
        ExpectClosing(K::kRParen, open);
        return;
      }

      const auto begin = Here();
      auto* param = Param::New(Span(begin, begin));
      param->is_ghost = AcceptGhostModifier();

      if (Is(K::kLParen))
        param->pattern = ParseTuplePattern(Here());
      else if (Is(K::kLBrace))
        param->pattern = ParseRecordPattern(Here(), false, Name{});
      else
        param->name = ParseName("a parameter name");

      if (Expect(K::kColon)) {
        if (AcceptGhostModifier()) {
          if (param->is_ghost) {
            Report(DiagnosticCodes::kUnexpectedToken, SpanFrom(begin),
                   "redundant `ghost` / `~` on an already ghost parameter", "remove one modifier");
          }

          param->is_ghost = true;
        }

        param->type = ParseTypeExpr();
      } else {
        param->type = NewMissing();
      }

      if (Accept(K::kAssign))
        param->default_value = ParseExpression();

      param->span = SpanFrom(begin);

      const ParamPhase current =
          param->is_ghost ? ParamPhase::kGhosted
                          : (param->default_value != nullptr ? ParamPhase::kDefaulted : ParamPhase::kPositional);

      if (current < phase) {
        if (phase == ParamPhase::kGhosted) {
          Report(DiagnosticCodes::kUnexpectedToken, param->span, "non-ghost parameters cannot follow ghost parameters",
                 "move this parameter before any `ghost` / `~` parameters");
        } else if (phase == ParamPhase::kDefaulted) {
          Report(DiagnosticCodes::kUnexpectedToken, param->span,
                 "required positional parameters cannot follow defaulted parameters",
                 "move this parameter before defaulted parameters, or give it a default value");
        }
      } else {
        phase = current;
      }

      params.push_back(param);
      if (Accept(K::kComma))
        continue;

      if (Accept(K::kRParen))
        return;

      ExpectedHere("`,` or `)`");
      SkipUntil(K::Set({K::kComma, K::kRParen}));
      if (Accept(K::kComma))
        continue;

      if (Accept(K::kRParen))
        return;

      if (index_ == before && !AtEof() && !IsCloser(PeekKind()) && !AtItemKeyword())
        Next();

      if (AtEof() || IsCloser(PeekKind()) || AtItemKeyword()) {
        ExpectClosing(K::kRParen, open);
        return;
      }
    }
  }

  auto ParseBenchmarkDecl(std::vector<Directive*> directives) -> Node* {
    const auto begin = directives.empty() ? Here() : directives.front()->span.begin;
    auto* decl = BenchmarkDecl::New(Span(begin, begin));
    decl->directives = std::move(directives);
    const auto bench_token = Next();  // `bench`

    if (Is(K::kString)) {
      const auto name = Next();
      if (HasInterpolation(source_.GetText(name.span)))
        ReportInterpolationNotAllowed(name, "as a benchmark name");

      decl->name = Unescape(source_.GetText(name.span));
    } else {
      ReportHere(DiagnosticCodes::kBenchmarkWithoutName, "`bench` needs a name in quotes, found " + Found(Peek()),
                 "expected a string like \"my bench\" here")
          .WithLabel(bench_token.span, "in this `bench`");
    }

    if (Is(K::kLParen)) {
      const auto open = Next();
      if (!Is(K::kRParen)) {
        const auto p_begin = Here();
        auto* param = Param::New(Span(p_begin, p_begin));
        param->name = ParseName("a benchmark state parameter name");
        if (Accept(K::kColon)) {
          param->type = ParseTypeExpr();
        } else {
          // Optional convenience: default to BenchState if `: BenchState` is omitted
          param->type = nullptr;
        }

        param->span = SpanFrom(p_begin);
        decl->param = param;
      }
      ExpectClosing(K::kRParen, open.span);
    }

    decl->body = ParseBlock(/*allow_set_rules=*/false, /*allow_assert=*/false);
    decl->span = SpanFrom(begin);
    return decl;
  }

  auto ParseTestDecl(std::vector<Directive*> directives) -> Node* {
    const auto begin = directives.empty() ? Here() : directives.front()->span.begin;
    auto* decl = TestDecl::New(Span(begin, begin));
    decl->directives = std::move(directives);
    const auto use_token = Next();
    if (Is(K::kString)) {
      const auto name = Next();
      if (HasInterpolation(source_.GetText(name.span)))
        ReportInterpolationNotAllowed(name, "as a test name");

      decl->name = Unescape(source_.GetText(name.span));
    } else {
      ReportHere(DiagnosticCodes::kTestWithoutName, "`test` needs a name in quotes, found " + Found(Peek()),
                 "expected a string like \"my test\" here")
          .WithLabel(use_token.span, "in this `test`");
    }

    FlagScope test_scope(in_test_, true);
    decl->body = ParseBlock(false, true);
    decl->span = SpanFrom(begin);
    return decl;
  }

  auto ParseFnDecl(std::vector<Directive*> directives) -> Node* {
    const auto begin = directives.empty() ? Here() : directives.front()->span.begin;
    auto* decl = FnDecl::New(Span(begin, begin));
    decl->directives = std::move(directives);
    const auto fn_token = Next();
    decl->name = ParseName("a function name");
    if (!IsKebabCase(decl->name.text)) {
      diagnostics_
          .Style(DiagnosticCodes::kFnNameNotKebabCase, decl->name.span,
                 std::format("function name `{}` should be kebab-case", decl->name.text), "this function")
          .WithHelp(std::format("did you mean `{}`?", ToKebabCase(decl->name.text)));
    }

    if (Is(K::kLt)) {
      const auto open = Next();
      while (true) {
        if (Is(K::kUpperIdent)) {
          const auto param = Next();
          decl->type_params.push_back(MakeName(param.span, Text(param.span)));
        } else {
          ExpectedHere("a capitalized type parameter name");
          break;
        }

        if (!Accept(K::kComma))
          break;
      }

      ExpectClosing(K::kGt, open.span);
    }

    if (Is(K::kLParen)) {
      const auto open = Next();
      ParseParams(decl->params, open.span, nullptr);
    } else {
      ReportHere(DiagnosticCodes::kFnWithoutParens, "a function needs a parameter list, found " + Found(Peek()),
                 "expected `(` here")
          .WithLabel(fn_token.span, "in this function")
          .WithHelp("functions always have parentheses, even with no parameters: `fn " +
                    (decl->name.missing ? std::string("name") : decl->name.text) + "() -> ...`");
    }

    if (Accept(K::kColon)) {
      FlagScope ret_type(in_fn_return_type_, true);
      decl->result = ParseTypeExpr();
    }

    ParseContractClauses(decl->contracts);

    bool is_todo = false;
    if (!Expect(K::kArrow)) {
      decl->body = NewMissing();
    } else {
      const auto todo_begin = Here();
      if (Accept(K::kTODO)) {
        is_todo = true;
        decl->body = New<TodoExpr>(todo_begin);
      } else {
        // an unbraced body may start with `set` rules: `fn view() -> set button(...) #block { ... }`
        while (AtSetRule())
          decl->set_rules.push_back(ParseSetRule());

        decl->body = ParseExpression();
      }
    }

    if (!decl->result && !is_todo) {
      Warn(DiagnosticCodes::kFnMissingResultType, decl->name.span,
           std::format("function `{}` is missing a return type", decl->name.text), "this function")
          .WithHelp(std::format("add a return type to the function (e.g. fn {}(): String)", decl->name.text));
    }

    decl->span = SpanFrom(begin);
    return decl;
  }

  auto ParseExternDecl(std::vector<Directive*> directives) -> Node* {
    const auto begin = directives.empty() ? Here() : directives.front()->span.begin;
    auto* decl = ExternDecl::New(Span(begin, begin));
    decl->directives = std::move(directives);
    const auto extern_token = Next();
    if (Is(K::kString)) {
      const auto symbol = Next();
      if (HasInterpolation(source_.GetText(symbol.span)))
        ReportInterpolationNotAllowed(symbol, "as a symbol name");

      decl->has_symbol = true;
      decl->symbol_span = symbol.span;
      decl->symbol = Unescape(source_.GetText(symbol.span));
    }

    if (Is(K::kCmd))
      return ParseCmdDecl(std::move(directives), true);

    decl->is_co = Accept(K::kCo);
    Expect(K::kFn);
    decl->c_name = ParseCName("a function name");
    if (Is(K::kLParen)) {
      const auto open = Next();
      ParseParams(decl->params, open.span, &decl->variadic);
    } else {
      ExpectedHere("`(`");
    }

    if (Accept(K::kColon)) {
      FlagScope ret_type(in_fn_return_type_, true);
      decl->result = ParseTypeExpr();
    } else {
      ReportHere(DiagnosticCodes::kExternWithoutReturnType,
                 "this extern function has no return type, found " + Found(Peek()),
                 "expected `:` and a return type here")
          .WithLabel(extern_token.span, "in this declaration")
          .WithHelp("say what the C function returns, like `extern fn sqrt(x: Float): Float`");
      decl->result = NewMissing();
    }

    ParseContractClauses(decl->contracts);

    if (Accept(K::kArrow))
      decl->body = ParseExpression();

    decl->span = SpanFrom(begin);
    return decl;
  }

  auto ParseUseDecl(std::vector<Directive*> directives) -> Node* {
    const auto begin = directives.empty() ? Here() : directives.front()->span.begin;
    auto* decl = UseDecl::New(Span(begin, begin));
    decl->directives = std::move(directives);
    const auto use_token = Next();
    if (Is(K::kString)) {
      const auto header = Next();
      if (HasInterpolation(source_.GetText(header.span)))
        ReportInterpolationNotAllowed(header, "as a header name");

      decl->has_header = true;
      decl->header_span = header.span;
      decl->header = Unescape(source_.GetText(header.span));
    } else {
      ReportHere(DiagnosticCodes::kUseWithoutHeader, "`use` needs a header in quotes, found " + Found(Peek()),
                 "expected a string like \"math.h\" here")
          .WithLabel(use_token.span, "in this `use`");
    }

    if (Accept(K::kAs)) {
      decl->has_alias = true;
      if (Is(K::kIdent) || Is(K::kUpperIdent)) {
        const auto alias = Next();
        decl->alias = MakeName(alias.span, Text(alias.span));
      } else {
        ExpectedHere("a name for the alias");
        decl->alias = MissingName();
      }
    }

    decl->span = SpanFrom(begin);
    return decl;
  }

  auto ParseMountDecl(std::vector<Directive*> directives) -> Node* {
    const auto begin = directives.empty() ? Here() : directives.front()->span.begin;
    auto* decl = MountDecl::New(Span(begin, begin));
    decl->directives = std::move(directives);
    const auto mount_token = Next();
    if (Is(K::kIdent) || Is(K::kUpperIdent)) {
      const auto alias = Next();
      decl->alias = MakeName(alias.span, Text(alias.span));
    } else {
      ReportHere(DiagnosticCodes::kMountWithoutAlias,
                 "`mount` needs the name of an imported module, found " + Found(Peek()),
                 "expected the name given to a module with `use ... as`")
          .WithLabel(mount_token.span, "in this `mount`")
          .WithHelp("write `mount name`, where `use \"name.kui\"` or `use \"x.kui\" as name` came before it");
      decl->alias = MissingName();
    }

    decl->span = SpanFrom(begin);
    return decl;
  }

  auto ParseItem() -> Node* {
    const auto begin = Here();
    auto directives = ParseDirectives();

    bool is_pub = false;
    Span pub_span{};
    if (Is(K::kPub)) {
      is_pub = true;
      pub_span = Next().span;
    }

    bool is_sealed = false;
    Span sealed_span{};
    if (Is(K::kSealed)) {
      is_sealed = true;
      sealed_span = Next().span;
    }

    const auto reject_sealed = [&](const std::string_view what) {
      if (is_sealed) {
        Report(DiagnosticCodes::kUnexpectedToken, sealed_span, std::format("`sealed` cannot be applied to {}", what),
               "remove `sealed`");
      }
    };

    const auto reject_pub = [&](const std::string_view what) {
      if (is_pub) {
        Report(DiagnosticCodes::kUnexpectedToken, pub_span, std::format("`pub` cannot be applied to {}", what),
               "remove `pub`");
      }
    };

    switch (PeekKind()) {
      case K::kType: {
        auto* td = static_cast<TypeDecl*>(ParseTypeDecl(std::move(directives), is_pub, is_sealed));
        td->span = SpanFrom(begin);
        return td;
      }

      case K::kFn: {
        reject_sealed("a function");
        auto* fn = static_cast<FnDecl*>(ParseFnDecl(std::move(directives)));
        fn->is_pub = is_pub;
        fn->span = SpanFrom(begin);
        return fn;
      }

      case K::kTest: {
        reject_pub("a `test` block");
        reject_sealed("a `test` block");
        return ParseTestDecl(std::move(directives));
      }

      case K::kBenchmark: {
        reject_pub("a `benchmark` block");
        reject_sealed("a `benchmark` block");
        return ParseBenchmarkDecl(std::move(directives));
      }

      case K::kExtern: {
        reject_sealed("an `extern` declaration");
        auto* node = ParseExternDecl(std::move(directives));
        if (auto* ext = node->As<ExternDecl>())
          ext->is_pub = is_pub;
        else if (auto* cmd = node->As<CmdDecl>())
          cmd->is_pub = is_pub;

        node->span = SpanFrom(begin);
        return node;
      }

      case K::kUse: {
        reject_pub("a `use` declaration");
        reject_sealed("a `use` declaration");
        return ParseUseDecl(std::move(directives));
      }

      case K::kMount: {
        reject_pub("a `mount` declaration");
        reject_sealed("a `mount` declaration");
        return ParseMountDecl(std::move(directives));
      }

      case K::kLet: {
        reject_sealed("a `let` binding");
        auto* bind = static_cast<Binding*>(ParseBinding(std::move(directives)));
        bind->is_pub = is_pub;
        bind->span = SpanFrom(begin);
        return bind;
      }

      case K::kConcept: {
        auto* cd = static_cast<ConceptDecl*>(ParseConceptDecl(std::move(directives), is_pub, is_sealed));
        cd->span = SpanFrom(begin);
        return cd;
      }

      case K::kCmd: {
        auto* cmd = static_cast<CmdDecl*>(ParseCmdDecl(std::move(directives), false, is_pub, is_sealed));
        cmd->span = SpanFrom(begin);
        return cmd;
      }

      case K::kCo: {
        reject_sealed("a `co fn` declaration");
        Next();
        if (!Is(K::kFn)) {
          ReportHere(DiagnosticCodes::kUnexpectedToken, "expected `fn` after `co`, found " + Found(Peek()),
                     "expected `fn` here");
          return NewError(begin);
        }

        auto* fn = static_cast<FnDecl*>(ParseFnDecl(std::move(directives)));
        fn->is_pub = is_pub;
        fn->is_co = true;
        fn->span = SpanFrom(begin);
        return fn;
      }

      case K::kStaticAssert:
        if (directives.empty() && !is_pub && !is_sealed)
          return ParseStaticAssert();

        break;

      default:
        break;
    }

    if (directives.empty() && !is_pub && !is_sealed && IsGhostModifier() && PeekKind(1) == K::kLBrace)
      return ParseTopLevelGhostBlock();

    if (IsGhostModifier()) {
      Next();  // consume `ghost` or `~`
      switch (PeekKind()) {
        case K::kFn: {
          reject_sealed("a ghost function");
          auto* fn = static_cast<FnDecl*>(ParseFnDecl(std::move(directives)));
          fn->is_pub = is_pub;
          fn->is_ghost = true;
          fn->span = SpanFrom(begin);
          return fn;
        }

        case K::kCo: {
          reject_sealed("a ghost coroutine function");
          Next();
          if (!Is(K::kFn)) {
            ReportHere(DiagnosticCodes::kUnexpectedToken,
                       std::format("expected `fn` after `ghost co`, found: {}", Found(Peek())), "expected `fn` here");
            return NewError(begin);
          }

          auto* fn = static_cast<FnDecl*>(ParseFnDecl(std::move(directives)));
          fn->is_pub = is_pub;
          fn->is_ghost = true;
          fn->is_co = true;
          fn->span = SpanFrom(begin);
          return fn;
        }

        case K::kLet: {
          reject_sealed("a ghost binding");
          auto* bind = static_cast<Binding*>(ParseBinding(std::move(directives)));
          bind->is_pub = is_pub;
          bind->is_ghost = true;
          bind->span = SpanFrom(begin);
          return bind;
        }

        case K::kType: {
          auto* td = static_cast<TypeDecl*>(ParseTypeDecl(std::move(directives), is_pub, is_sealed));
          td->is_ghost = true;
          td->span = SpanFrom(begin);
          return td;
        }

        default:
          ReportHere(
              DiagnosticCodes::kUnexpectedToken,
              "expected `fn`, `co fn`, `extern`, `let`, `type`, or `{` after `ghost` / `~`, found " + Found(Peek()),
              "expected a ghost declaration or block here");
          return NewError(begin);
      }
    }

    if (Is(K::kIdent) && PeekKind(1) == K::kAssign) {
      reject_pub("a redefinition");
      reject_sealed("a redefinition");
      return ParseBinding(std::move(directives));
    }

    if (directives.empty() && !is_pub && !is_sealed && Peek().Test(kExpressionStart) && !Is(K::kDirective)) {
      auto* expr = ParseExpression();
      if (!DiagnoseAssignToExpression(expr)) {
        Report(DiagnosticCodes::kTopLevelExpression, expr->span,
               "an expression can't stand on its own at the top level", "not a declaration")
            .WithHelp("give it a name with `let name = ...`, or put it in a function body");
      }

      return NewError(begin);
    }

    if (is_sealed) {
      ReportHere(DiagnosticCodes::kExpectedItem,
                 "expected `cmd`, `type`, or `concept` after `sealed`, found " + Found(Peek()),
                 "expected a sealable declaration here");
      return NewError(begin);
    }

    if (is_pub) {
      ReportHere(DiagnosticCodes::kExpectedItem,
                 "expected `fn`, `type`, `cmd`, `concept`, `let`, or `extern` after `pub`, found " + Found(Peek()),
                 "expected a declaration here");
      return NewError(begin);
    }

    ReportHere(DiagnosticCodes::kExpectedItem, "expected a declaration, found " + Found(Peek()),
               "expected `fn`, `type`, `let`, `set`, `static-assert`, `use` or `extern`");
    return NewError(begin);
  }

  auto ParseGiven() -> Node* {
    NestingGuard guard(*this);
    const auto begin = Here();
    if (!guard.ok)
      return NewError(begin);

    Next();  // `given`
    auto* node = New<GivenExpr>(begin);
    node->handler = ParseCondition();

    if (Is(K::kLBrace) && AtRecordStart())
      node->inline_record = ParseRecordLiteral();

    if (Is(K::kLBrace))
      node->body = ParseBlock();

    node->span = SpanFrom(begin);
    return node;
  }

 public:
  TreeBuilder(SyntaxTree& tree, const ParseOptions& options) :
    TreeBuilder(tree, options, tree.tokens_) {}

  // Parses another token stream into the same tree: the inside of a string's `{...}`.
  TreeBuilder(SyntaxTree& tree, const ParseOptions& options, std::vector<Token>& tokens) :
    tree_(tree),
    source_(tree.GetSource()),
    options_(options),
    tokens_(tokens),
    diagnostics_(tree.diagnostics_) {}

  void Run() {
    auto* module = Module::New(Span(0, source_.GetSize()));
    while (!AtEof()) {
      const auto before = index_;
      if (IsCloser(PeekKind())) {
        ReportHere(DiagnosticCodes::kUnexpectedToken, "unmatched " + Found(Peek()), "nothing to close")
            .WithHelp("remove it, or add the opening delimiter it belongs to");
        Next();
        continue;
      }

      const auto reported = diagnostics_.size();
      auto* item = ParseItem();
      module->items.push_back(item);
      // Whatever follows a broken item is likely a leftover of it. Skip to the
      // next thing that looks like a declaration rather than report the
      // leftovers as errors of their own.
      if (item->Is<Error>() || diagnostics_.size() != reported)
        RecoverToItem();

      if (index_ == before && !AtEof())
        Next();  // always make progress
    }

    CheckDeclarationOrder(module);
    tree_.root_ = module;
  }

  // `use` lines come first, then `mount` lines, then everything else. A `mount`
  // is part of the file's imports: it names a module a `use` brought in, and
  // everything after it may rely on what it adds.
  void CheckDeclarationOrder(const Module* module) {
    const Node* first_other = nullptr;
    const Node* first_mount = nullptr;
    for (const auto* item : module->items) {
      if (item->Is<UseDecl>()) {
        if (first_mount) {
          Report(DiagnosticCodes::kUseAfterMount, item->span, "`use` must come before any `mount`", "this `use`")
              .WithLabel(first_mount->span, "this `mount` is above it")
              .WithHelp("move the `use` up with the others, above the first `mount`");
        } else if (first_other) {
          // Not new: `use` after a declaration was always accepted.
        }
      } else if (item->Is<MountDecl>()) {
        if (!first_mount)
          first_mount = item;

        if (first_other) {
          Report(DiagnosticCodes::kMountNotAfterUse, item->span, "`mount` must come right after the `use` lines",
                 "this `mount`")
              .WithLabel(first_other->span, "a declaration comes before it")
              .WithHelp("move the `mount` up, below the last `use` and above this declaration");
        }
      } else if (!item->Is<Error>() && !first_other) {
        first_other = item;
      }
    }
  }

  // Widens every node to cover its children. Spans are set where each node is
  // built, which is exact for a well formed file; around an ErrorNode (an empty
  // placeholder sitting between two tokens) a parent can end up a hair short of
  // it. Tools rely on "a node contains its children", so that is made true here,
  // in one place, after the fact. Iterative: a chain like `a + a + a + ...` is
  // as deep as it is long.
  static void CoverChildren(Node* root) {
    struct Frame {
      Node* node;
      bool expanded;
    };

    std::vector<Frame> stack{{root, false}};
    while (!stack.empty()) {
      auto frame = stack.back();
      stack.pop_back();
      if (!frame.expanded) {
        stack.push_back({frame.node, true});
        frame.node->ForEachChild([&](const Node* child) {
          stack.push_back({const_cast<Node*>(child), false});
        });
        continue;
      }

      frame.node->ForEachChild([&](const Node* child) {
        frame.node->span = frame.node->span.Join(child->span);
      });
    }
  }

  static auto Build(std::shared_ptr<const SourceFile> source, const ParseOptions& options)
      -> std::unique_ptr<SyntaxTree> {
    auto tree = std::make_unique<SyntaxTree>(std::move(source));
    auto lexed = Lex(tree->GetSource(), tree->diagnostics_);
    tree->tokens_ = std::move(lexed.tokens);
    tree->comments_ = std::move(lexed.comments);
    TreeBuilder(*tree, options).Run();
    CoverChildren(const_cast<Module*>(tree->root_));
    AttachDocComments(tree->GetSource(), tree->GetComments(), const_cast<Module*>(tree->root_));

    SuppressionSet suppressions{};
    ParseSuppressionRuleComments(tree->GetSource(), tree->GetComments(), suppressions, tree->diagnostics_);
    if (!suppressions.IsEmpty()) {
      tree->diagnostics_.RemoveIf([&](const Diagnostic& d) {
        if (d.severity == Severity::kError)
          return false;

        const auto line = tree->GetSource().GetPosition(d.span.begin).line;
        return suppressions.IsSuppressed(line, d.code);
      });

      suppressions.ReportUnused(tree->GetSource(), tree->diagnostics_);
    }

    for (auto& d : tree->diagnostics_.mutable_data()) {
      if (d.severity == Severity::kError)
        continue;

      if (d.code == DiagnosticCodes::kUnclosedIgnoreBlock || d.code == DiagnosticCodes::kUnusedIgnoreComment)
        continue;

      d.WithSuggestion(MakeAddIgnoreEdit(tree->GetSource(), d));
    }

    tree->diagnostics_.SortBySpan();
    return tree;
  }
};

auto Parse(std::shared_ptr<const SourceFile> source, const ParseOptions& options) -> std::unique_ptr<SyntaxTree> {
  return TreeBuilder::Build(std::move(source), options);
}

auto ParseText(std::string name, std::string text, const ParseOptions& options) -> std::unique_ptr<SyntaxTree> {
  return Parse(std::make_shared<const SourceFile>(std::move(name), std::move(text)), options);
}
}  // namespace kura::cst
