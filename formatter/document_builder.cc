#include "formatter/document_builder.h"

#include <iostream>
#include <rang.hpp>

#include "channel.h"
#include "compiler/frontend/cst/cst.h"
#include "formatter/config.h"
#include "formatter/document.h"
#include "pipe.h"

namespace kura::fmt {
using Name = cst::Name;

static inline auto FormatName(const Name& rhs) -> NodePtr {
  return NewText(!rhs.missing ? rhs.text : "");
}

static inline bool IsBracedBlock(const cst::Node* node) {
  return node && (node->Is<cst::Block>() || node->Is<cst::RecordType>() || node->Is<cst::RecordLit>() ||
                  node->Is<cst::RecordUpdate>() || node->Is<cst::MatchExpr>());
}

struct Parts {
  NodeList nodes{};

  auto front() const -> const NodeList::value_type& {
    return nodes.front();
  }

  auto begin() -> NodeList::iterator {
    return nodes.begin();
  }

  auto begin() const -> NodeList::const_iterator {
    return nodes.begin();
  }

  auto end() -> NodeList::iterator {
    return nodes.end();
  }

  auto end() const -> NodeList::const_iterator {
    return nodes.end();
  }

  auto empty() const -> bool {
    return nodes.empty();
  }

  inline void reserve(const NodeList::size_type rhs) {
    nodes.reserve(rhs);
  }

  inline void push_back(const NodeList::value_type& rhs) {
    nodes.push_back(rhs);
  }

  inline void push_back(NodeList::value_type&& rhs) {
    nodes.push_back(std::forward<NodeList::value_type&&>(rhs));
  }

  inline void push_back(const std::string_view rhs) {
    nodes.push_back(NewText(rhs));
  }

  inline void push_back(const Name& rhs) {
    nodes.push_back(FormatName(rhs));
  }

  operator NodePtr() const {
    if (nodes.empty())
      return NewEmpty();

    return NewGroup(std::move(nodes));
  }

  operator NodeList&() {
    return nodes;
  }

  operator const NodeList&() const {
    return nodes;
  }
};

auto FragmentKindToString(const FragmentKind kind) -> std::string_view {
  switch (kind) {
    case FragmentKind::kIdent:
      return "ident";
    case FragmentKind::kExpr:
      return "expr";
    case FragmentKind::kType:
      return "type";
    case FragmentKind::kStmt:
      return "stmt";
    case FragmentKind::kBlock:
      return "block";
    case FragmentKind::kPattern:
      return "pat";
    case FragmentKind::kLiteral:
      return "lit";
    case FragmentKind::kToken:
      return "tt";
    default:
      return "tt";
  }
}

auto DelimPair(const cst::Token::Kind open_delim) -> std::pair<std::string_view, std::string_view> {
  if (open_delim == cst::Token::kLBrack)
    return {"[", "]"};
  if (open_delim == cst::Token::kLBrace)
    return {"{", "}"};
  return {"(", ")"};
}

// Determines whether a space is needed between two adjacent tokens inside a TokenTree / MacroPattern.
auto NeedsSpaceBetween(const cst::Token::Kind prev, const cst::Token::Kind next) -> bool {
  using K = cst::Token;
  if (prev == K::kInvalid || next == K::kInvalid)
    return false;
  if (prev == K::kDollar || prev == K::kHash || prev == K::kDirective || prev == K::kDot || prev == K::kQDot)
    return false;
  if (next == K::kComma || next == K::kColon || next == K::kDot || next == K::kQDot || next == K::kBang ||
      next == K::kQMark || next == K::kRParen || next == K::kRBrack || next == K::kRBrace)
    return false;
  if (prev == K::kLParen || prev == K::kLBrack)
    return false;
  if ((prev == K::kIdent || prev == K::kUpperIdent) && (next == K::kLParen || next == K::kLBrack))
    return false;
  return true;
}

auto FormatTokenTreeSlice(const SourceFile& source, const std::vector<TokenTree>& trees, uint32_t tab_width)
    -> NodePtr {
  Parts parts{};
  cst::Token::Kind prev_kind = cst::Token::kInvalid;

  for (size_t i = 0; i < trees.size(); ++i) {
    const auto& tt = trees[i];
    if (tt.kind == TokenTree::kToken) {
      if (NeedsSpaceBetween(prev_kind, tt.token.kind))
        parts.push_back(" ");

      const auto& src = tt.token.source != nullptr ? *tt.token.source : source;
      parts.push_back(std::string(src.GetText(tt.token.span)));
      prev_kind = tt.token.kind;
    } else {
      const auto [open_str, close_str] = DelimPair(tt.open_delim);
      if (NeedsSpaceBetween(prev_kind, tt.open_delim))
        parts.push_back(" ");

      if (tt.children.empty()) {
        parts.push_back(open_str);
        parts.push_back(close_str);
      } else if (tt.open_delim == cst::Token::kLBrace) {
        // Multi-line braced block inside macro body or trailing `$body`
        // Group children by source line so multi-statement macro blocks format cleanly
        std::vector<NodePtr> lines{};
        std::vector<TokenTree> current_line{};
        uint32_t last_line = source.GetPosition(tt.children.front().span.begin).line;

        for (const auto& child : tt.children) {
          const uint32_t line = source.GetPosition(child.span.begin).line;
          if (!current_line.empty() && line > last_line) {
            lines.push_back(FormatTokenTreeSlice(source, current_line, tab_width));
            current_line.clear();
          }
          current_line.push_back(child);
          last_line = source.GetPosition(child.span.end).line;
        }
        if (!current_line.empty())
          lines.push_back(FormatTokenTreeSlice(source, current_line, tab_width));

        parts.push_back(NewConcat({
            NewText("{"),
            NewIndent(tab_width, NewConcat({
                                     NewHardLine(),
                                     Punctuate(NewHardLine(), lines),
                                 })),
            NewHardLine(),
            NewText("}"),
        }));
      } else {
        parts.push_back(open_str);
        parts.push_back(FormatTokenTreeSlice(source, tt.children, tab_width));
        parts.push_back(close_str);
      }

      prev_kind = (tt.open_delim == cst::Token::kLParen) ? cst::Token::kRParen
                : (tt.open_delim == cst::Token::kLBrack) ? cst::Token::kRBrack
                                                         : cst::Token::kRBrace;
    }
  }

  return NewConcat(std::move(parts.nodes));
}

auto FormatMacroPatternList(const SourceFile& source, const std::vector<MacroPattern>& patterns, uint32_t tab_width)
    -> NodePtr {
  Parts parts{};
  cst::Token::Kind prev_kind = cst::Token::kInvalid;

  for (size_t i = 0; i < patterns.size(); ++i) {
    const auto& pat = patterns[i];
    switch (pat.kind) {
      case MacroPattern::kLiteral: {
        if (NeedsSpaceBetween(prev_kind, pat.literal.kind))
          parts.push_back(" ");

        const auto& src = pat.literal.source != nullptr ? *pat.literal.source : source;
        parts.push_back(std::string(src.GetText(pat.literal.span)));
        prev_kind = pat.literal.kind;
        break;
      }

      case MacroPattern::kCapture: {
        if (NeedsSpaceBetween(prev_kind, cst::Token::kDollar))
          parts.push_back(" ");

        parts.push_back("$");
        parts.push_back(pat.name);
        parts.push_back(":");
        parts.push_back(FragmentKindToString(pat.fragment_kind));
        prev_kind = cst::Token::kIdent;
        break;
      }

      case MacroPattern::kDelimited: {
        const auto [open_str, close_str] = DelimPair(pat.open_delim);
        if (NeedsSpaceBetween(prev_kind, pat.open_delim))
          parts.push_back(" ");

        parts.push_back(open_str);
        if (!pat.subpatterns.empty()) {
          if (pat.open_delim == cst::Token::kLBrace)
            parts.push_back(" ");
          parts.push_back(FormatMacroPatternList(source, pat.subpatterns, tab_width));
          if (pat.open_delim == cst::Token::kLBrace)
            parts.push_back(" ");
        }
        parts.push_back(close_str);
        prev_kind = (pat.open_delim == cst::Token::kLParen) ? cst::Token::kRParen
                  : (pat.open_delim == cst::Token::kLBrack) ? cst::Token::kRBrack
                                                            : cst::Token::kRBrace;
        break;
      }

      case MacroPattern::kOptional: {
        if (NeedsSpaceBetween(prev_kind, cst::Token::kDollar))
          parts.push_back(" ");

        parts.push_back("$(");
        parts.push_back(FormatMacroPatternList(source, pat.subpatterns, tab_width));
        parts.push_back(")?");
        prev_kind = cst::Token::kQMark;
        break;
      }

      case MacroPattern::kRepeat: {
        if (NeedsSpaceBetween(prev_kind, cst::Token::kDollar))
          parts.push_back(" ");

        parts.push_back("$(");
        parts.push_back(FormatMacroPatternList(source, pat.subpatterns, tab_width));
        parts.push_back(")");
        if (pat.separator.has_value()) {
          const auto& src = pat.separator->source != nullptr ? *pat.separator->source : source;
          parts.push_back(std::string(src.GetText(pat.separator->span)));
        }
        parts.push_back(pat.allow_zero ? "*" : "+");
        prev_kind = pat.allow_zero ? cst::Token::kStar : cst::Token::kPlus;
        break;
      }
    }
  }

  return NewConcat(std::move(parts.nodes));
}

static inline auto FormatTypeParams(const std::vector<Name>& type_params) -> NodePtr {
  Parts parts{};
  for (const auto& type : type_params)
    parts.push_back(type);

  if (parts.empty())
    return NewEmpty();

  return Enclose("<", ">",
                 Punctuate(NewConcat({
                               NewText(", "),
                           }),
                           parts),
                 0, false);
}

template <typename T>
concept HasTypeParams = requires(const T value) {
  { value.type_params } -> std::convertible_to<const std::vector<Name>>;
};

template <HasTypeParams T>
static inline auto FormatTypeParams(const T& rhs) -> NodePtr {
  return FormatTypeParams(rhs.type_params);
}

#define LOWER_FN(N) auto DocumentBuilder::Lower##N(const cst::N& rhs)->NodePtr

LOWER_FN(PtrType) {
  Parts parts{};
  // TODO(@s0cks): implement
  return parts;
}

LOWER_FN(RefType) {
  Parts parts{};
  // TODO(@s0cks): implement
  return parts;
}

static inline auto GetSymbol(const StreamPipeOp& rhs) -> std::string_view {
  switch (rhs) {
    case StreamPipeOp::kForwardOk:
      return "-?>";

    case StreamPipeOp::kBackwardOk:
      return "<?-";

    case StreamPipeOp::kForwardErr:
      return "-!>";

    case StreamPipeOp::kBackwardErr:
      return "<!-";

    case StreamPipeOp::kBackward:
      return "<-";

    case StreamPipeOp::kForward:
      return "->";

    case StreamPipeOp::kSpill:
      return "-=>";

    case StreamPipeOp::kSpillBack:
      return "<=-";

    default:
      return "Unknown StreamPipeOp";
  }
}

LOWER_FN(StreamPipe) {
  Parts parts{};
  parts.push_back(Lower(*rhs.lhs));
  parts.push_back(" ");
  parts.push_back(GetSymbol(rhs.op));
  parts.push_back(" ");
  parts.push_back(Lower(*rhs.rhs));
  return parts;
}

LOWER_FN(MacroCall) {
  Parts parts{};
  if (!rhs.qualifier.missing && !rhs.qualifier.text.empty()) {
    parts.push_back(rhs.qualifier);
    parts.push_back(".");
  }

  parts.push_back(rhs.name);
  parts.push_back("!");

  const auto [open_str, close_str] = DelimPair(rhs.open_delim);
  parts.push_back(open_str);
  if (!rhs.args.empty()) {
    if (rhs.open_delim == cst::Token::kLBrace)
      parts.push_back(" ");

    parts.push_back(FormatTokenTreeSlice(source_, rhs.args, GetTabWidth()));
    if (rhs.open_delim == cst::Token::kLBrace)
      parts.push_back(" ");
  }

  parts.push_back(close_str);

  if (rhs.body.has_value()) {
    parts.push_back(" ");
    parts.push_back(FormatTokenTreeSlice(source_, {*rhs.body}, GetTabWidth()));
  }

  return parts;
}

LOWER_FN(MacroDecl) {
  Parts parts{};
  LowerDocCommentIfExists(parts, rhs);
  LowerDirectivesIfExists(parts, rhs);

  if (rhs.is_pub)
    parts.push_back("pub ");

  parts.push_back("macro ");
  parts.push_back(rhs.name);

  const auto format_arm = [&](const MacroArm& arm, bool wrap_pattern_parens) -> NodePtr {
    Parts arm_parts{};
    arm_parts.push_back(" ");
    if (wrap_pattern_parens)
      arm_parts.push_back("(");

    arm_parts.push_back(FormatMacroPatternList(source_, arm.patterns, GetTabWidth()));
    if (wrap_pattern_parens)
      arm_parts.push_back(")");

    arm_parts.push_back(" -> ");
    arm_parts.push_back(FormatTokenTreeSlice(source_, arm.body, GetTabWidth()));
    return NewConcat(std::move(arm_parts.nodes));
  };

  if (rhs.arms.size() == 1) {
    const auto& arm = rhs.arms[0];
    const bool has_trailing_opt = arm.patterns.size() >= 2 && arm.patterns.back().kind == MacroPattern::kOptional;
    if (has_trailing_opt) {
      std::vector<MacroPattern> head(arm.patterns.begin(), arm.patterns.end() - 1);
      std::vector<MacroPattern> tail{arm.patterns.back()};
      parts.push_back(" (");
      parts.push_back(FormatMacroPatternList(source_, head, GetTabWidth()));
      parts.push_back(") ");
      parts.push_back(FormatMacroPatternList(source_, tail, GetTabWidth()));
      parts.push_back(" -> ");
      parts.push_back(FormatTokenTreeSlice(source_, arm.body, GetTabWidth()));
    } else {
      parts.push_back(format_arm(arm, /*wrap_pattern_parens=*/true));
    }
  } else if (!rhs.arms.empty()) {
    Parts formatted_arms{};
    for (const auto& arm : rhs.arms) {
      Parts arm_parts{};
      arm_parts.push_back("(");
      arm_parts.push_back(FormatMacroPatternList(source_, arm.patterns, GetTabWidth()));
      arm_parts.push_back(") -> ");
      arm_parts.push_back(FormatTokenTreeSlice(source_, arm.body, GetTabWidth()));
      formatted_arms.push_back(NewConcat(std::move(arm_parts.nodes)));
    }

    parts.push_back(" {");
    parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                                 NewHardLine(),
                                                 Punctuate(NewHardLine(), formatted_arms),
                                             })));
    parts.push_back(NewHardLine());
    parts.push_back("}");
  }

  return parts;
}

LOWER_FN(BlackholeSink) {
  return NewText("_");
}

LOWER_FN(ChannelJoin) {
  Parts parts{};
  for (const auto& ch : rhs.channels)
    parts.push_back(Lower(*ch));

  return NewGroup(Punctuate(NewConcat({NewText(" & ")}), parts));
}

LOWER_FN(ChannelMerge) {
  Parts parts{};
  for (const auto& ch : rhs.channels)
    parts.push_back(Lower(*ch));

  return NewGroup(Punctuate(NewConcat({NewText(" | ")}), parts));
}

static inline auto GetSymbol(const cst::PipeForkKind rhs) -> std::string_view {
  switch (rhs) {
    case cst::PipeForkKind::kEager:
      return "|:>";

    case cst::PipeForkKind::kLazy:
      return ":>";

    case cst::PipeForkKind::kStream:
      return "~:>";

    default:
      return "Unknown cst::PipeForkKind";
  }
}

LOWER_FN(PipeFork) {
  Parts parts{};
  parts.push_back(Lower(*rhs.input));
  parts.push_back(" ");
  parts.push_back(GetSymbol(rhs.fork_kind));
  parts.push_back(" ");
  parts.push_back(Lower(*rhs.ok_branch));
  parts.push_back(" : ");
  parts.push_back(Lower(*rhs.err_branch));
  return parts;
}

LOWER_FN(ErrorCoalesce) {
  Parts parts{};
  parts.push_back(Lower(*rhs.lhs));
  parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                               NewLine(),
                                               NewText("!!"),
                                               NewText(" "),
                                               Lower(*rhs.rhs),
                                           })));
  return parts;
}

LOWER_FN(PropagateError) {
  Parts parts{};
  parts.push_back(Lower(*rhs.target));
  parts.push_back("!");
  return parts;
}

LOWER_FN(FailibleType) {
  Parts parts{};
  parts.push_back(Lower(*rhs.inner));
  parts.push_back("!");
  return parts;
}

LOWER_FN(SelectArm) {
  Parts parts{};

  if (rhs.mode == cst::SelectArm::kDefault)
    parts.push_back("_");

  if (rhs.has_binding) {
    parts.push_back("let ");
    parts.push_back(rhs.binding);
    parts.push_back(" = ");
  }

  if (rhs.op)
    parts.push_back(Lower(*rhs.op));

  parts.push_back(" -> ");
  parts.push_back(Lower(*rhs.body));
  return parts;
}

LOWER_FN(Select) {
  if (rhs.arms.empty())
    return NewConcat({NewText("select "), NewText(" {}")});

  Parts arms{};
  for (const auto& arm : rhs.arms)
    arms.push_back(Lower(*arm));

  return NewConcat({
      NewText("select "),
      NewText("{"),
      NewIndent(GetTabWidth(), NewConcat({
                                   NewHardLine(),
                                   Punctuate(NewConcat({NewText(","), NewHardLine()}), arms),
                                   NewText(","),
                               })),
      NewHardLine(),
      NewText("}"),
  });
}

LOWER_FN(ChanType) {
  Parts parts{};
  switch (rhs.dir) {
    case kura::ChanDir::kRecv: {
      parts.push_back("<-chan");
      break;
    }
    case kura::ChanDir::kSend: {
      parts.push_back("chan<-");
      break;
    }
    case kura::ChanDir::kBoth:
    default:
      parts.push_back("chan");
      break;
  }
  parts.push_back(" ");
  parts.push_back(Lower(*rhs.inner));
  return parts;
}

LOWER_FN(ChannelSend) {
  Parts parts{};
  parts.push_back(Lower(*rhs.channel));
  parts.push_back(" <- ");
  parts.push_back(Lower(*rhs.value));
  return parts;
}

LOWER_FN(ChannelRecv) {
  Parts parts{};
  if (rhs.is_blocking) {
    parts.push_back("<-");
  } else {
    parts.push_back("<?-");
  }
  parts.push_back(Lower(*rhs.value));
  return parts;
}

LOWER_FN(LawDecl) {
  Parts parts{};
  parts.push_back(rhs.is_static ? "static-law " : "law ");
  parts.push_back(rhs.name);
  parts.push_back(FormatParams(rhs));
  parts.push_back(" =>");
  parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                               NewHardLine(),
                                               Lower(*rhs.body),
                                           })));
  return parts;
}

LOWER_FN(ConceptDecl) {
  Parts parts{};
  LowerDocCommentIfExists(parts, rhs);
  LowerDirectivesIfExists(parts, rhs);

  parts.push_back("concept ");
  parts.push_back(rhs.name);
  parts.push_back(FormatTypeParams(rhs));

  if (rhs.alias_type) {
    parts.push_back(" = ");
    parts.push_back(Lower(*rhs.alias_type));
  } else {
    parts.push_back(" {");

    std::vector<cst::Node*> fields{};
    std::vector<cst::Node*> laws{};
    for (const auto& member : rhs.members) {
      if (auto* fn = member->As<cst::Field>())
        fields.push_back(fn);
      else
        laws.push_back(member);
    }

    if (!fields.empty())
      parts.push_back(FormatMembers(fields, /*enclose=*/false, /*separate=*/false, /*force_multiline=*/true));

    if (!fields.empty() && !laws.empty()) {
      parts.push_back(",");
      parts.push_back(NewHardLine());
    }

    if (!laws.empty()) {
      parts.push_back(FormatMembers(laws, /*enclose=*/false, /*separate=*/true, /*force_multiline=*/true));
    }

    parts.push_back(NewHardLine());
    parts.push_back("}");
  }

  return parts;
}

LOWER_FN(IntersectionType) {
  Parts parts{};

  Parts members{};
  for (const auto& member : rhs.members)
    members.push_back(Lower(*member));

  parts.push_back(Punctuate(NewText(" & "), members));

  return parts;
}

LOWER_FN(Cast) {
  Parts parts{};
  parts.push_back(rhs.target.text);
  parts.push_back("(");
  if (rhs.value) {
    parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                                 NewBreakIf(NewEmpty(), NewEmpty()),
                                                 Lower(*rhs.value),
                                             })));
    parts.push_back(NewBreakIf(NewEmpty(), NewEmpty()));
  }
  parts.push_back(")");
  return parts;
}

LOWER_FN(Assert) {
  Parts parts{};
  parts.push_back("assert(");

  std::vector<NodePtr> args{};
  if (rhs.cond)
    args.push_back(Lower(*rhs.cond));

  if (rhs.message) {
    args.push_back(NewText(","));
    args.push_back(NewBreakIf(NewEmpty(), NewText(" ")));
    args.push_back(Lower(*rhs.message));
  }

  parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                               NewBreakIf(NewEmpty(), NewEmpty()),
                                               NewConcat(std::move(args)),
                                           })));
  parts.push_back(NewBreakIf(NewEmpty(), NewEmpty()));
  parts.push_back(")");
  return parts;
}

LOWER_FN(TuplePattern) {
  Parts parts{};
  parts.push_back("(");

  std::vector<NodePtr> items{};
  const size_t total = rhs.elements.size() + (rhs.rest_index >= 0 ? 1 : 0);
  size_t emitted = 0;

  auto append_sep = [&]() {
    if (++emitted < total) {
      items.push_back(NewText(","));
      items.push_back(NewBreakIf(NewEmpty(), NewText(" ")));
    }
  };

  for (size_t i = 0; i < rhs.elements.size(); ++i) {
    if (rhs.rest_index >= 0 && static_cast<size_t>(rhs.rest_index) == i) {
      items.push_back(rhs.rest.missing ? NewText("...") : NewText("..." + rhs.rest.text));
      append_sep();
    }
    items.push_back(Lower(*rhs.elements[i]));
    append_sep();
  }

  if (rhs.rest_index >= 0 && static_cast<size_t>(rhs.rest_index) >= rhs.elements.size()) {
    items.push_back(rhs.rest.missing ? NewText("...") : NewText("..." + rhs.rest.text));
  }

  parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                               NewBreakIf(NewEmpty(), NewEmpty()),
                                               NewConcat(std::move(items)),
                                           })));
  parts.push_back(NewBreakIf(NewEmpty(), NewEmpty()));
  parts.push_back(")");
  return parts;
}

LOWER_FN(Error) {
  Parts parts{};
  parts.push_back("error");
  parts.push_back("(");
  parts.push_back(std::string(source_.GetText(rhs.span)));
  parts.push_back(")");
  return parts;
}

LOWER_FN(TupleLit) {
  Parts parts{};
  parts.push_back("(");

  std::vector<NodePtr> items{};
  for (size_t i = 0; i < rhs.elements.size(); ++i) {
    if (i > 0) {
      items.push_back(NewText(","));
      items.push_back(NewBreakIf(NewEmpty(), NewText(" ")));
    }

    items.push_back(Lower(*rhs.elements[i]));
  }

  if (rhs.elements.size() == 1)
    items.push_back(NewText(","));

  parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                               NewBreakIf(NewEmpty(), NewEmpty()),
                                               NewConcat(std::move(items)),
                                           })));
  parts.push_back(NewBreakIf(NewEmpty(), NewEmpty()));
  parts.push_back(")");
  return parts;
}

LOWER_FN(TupleType) {
  Parts parts{};
  parts.push_back("(");

  std::vector<NodePtr> items{};
  for (size_t i = 0; i < rhs.elements.size(); ++i) {
    if (i > 0) {
      items.push_back(NewText(","));
      items.push_back(NewBreakIf(NewEmpty(), NewText(" ")));
    }

    items.push_back(Lower(*rhs.elements[i]));
  }

  if (rhs.elements.size() == 1)
    items.push_back(NewText(","));

  parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                               NewBreakIf(NewEmpty(), NewEmpty()),
                                               NewConcat(std::move(items)),
                                           })));
  parts.push_back(NewBreakIf(NewEmpty(), NewEmpty()));
  parts.push_back(")");
  return parts;
}

LOWER_FN(BenchmarkDecl) {
  Parts parts{};
  LowerDocCommentIfExists(parts, rhs);
  LowerDirectivesIfExists(parts, rhs);

  parts.push_back("benchmark \"");
  parts.push_back(rhs.name);
  parts.push_back("\"");

  parts.push_back("(");
  if (rhs.param)
    parts.push_back(Lower(*rhs.param));
  parts.push_back(")");

  if (rhs.body) {
    parts.push_back(" ");
    parts.push_back(Lower(*rhs.body));
  }

  return parts;
}

LOWER_FN(PipeBack) {
  Parts parts{};
  if (rhs.function)
    parts.push_back(Lower(*rhs.function));

  parts.push_back(NewBreakIf(NewEmpty(), NewText(" ")));
  parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                               NewSoftLine(),
                                               NewText("<| "),
                                               rhs.argument ? Lower(*rhs.argument) : NewEmpty(),
                                           })));
  return parts;
}

LOWER_FN(TodoExpr) {
  return NewText("???");
}

LOWER_FN(DocComment) {
  if (rhs.lines.empty())
    return NewEmpty();

  Parts parts{};
  parts.reserve(rhs.lines.size() * 2);

  for (size_t i = 0; i < rhs.lines.size(); ++i) {
    if (i > 0) {
      parts.push_back(NewHardLine());  // or your unconditional newline builder (e.g. NewLine())
    }

    std::string_view raw = source_.GetText(rhs.lines[i]);
    // Trim trailing spaces/tabs/CR
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r')) {
      raw.remove_suffix(1);
    }

    if (raw == "//") {
      parts.push_back("//");
    } else if (raw.starts_with("//") && raw.size() > 2 && raw[2] != ' ' && raw[2] != '/' && raw[2] != '!') {
      // Normalize `//foo` -> `// foo` while preserving `// foo`
      std::string normalized = "// ";
      normalized.append(raw.substr(2));
      parts.push_back(std::move(normalized));
    } else {
      parts.push_back(std::string(raw));
    }
  }

  return parts;
}

LOWER_FN(MatchArm) {
  Parts parts{};
  parts.push_back(Lower(*rhs.pattern));

  if (rhs.guard) {
    parts.push_back(" if ");
    parts.push_back(Lower(*rhs.guard));
  }

  parts.push_back(" =>");

  if (IsBracedBlock(rhs.body)) {
    parts.push_back(" ");
    parts.push_back(Lower(*rhs.body));
  } else {
    parts.push_back(NewBreakIf(NewEmpty(), NewText(" ")));
    parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                                 NewSoftLine(),
                                                 Lower(*rhs.body),
                                             })));
  }

  return parts;
}

LOWER_FN(MatchExpr) {
  if (rhs.arms.empty())
    return NewConcat({NewText("match "), Lower(*rhs.scrutinee), NewText(" {}")});

  std::vector<NodePtr> arms{};
  for (const auto& arm : rhs.arms)
    arms.push_back(Lower(*arm));

  return NewConcat({
      NewText("match "),
      Lower(*rhs.scrutinee),
      NewText(" {"),
      NewIndent(GetTabWidth(), NewConcat({
                                   NewHardLine(),
                                   Punctuate(NewConcat({NewText(","), NewHardLine()}), arms),
                                   NewText(","),
                               })),
      NewHardLine(),
      NewText("}"),
  });
}

LOWER_FN(UiElement) {
  Parts parts{};
  LowerDirectivesIfExists(parts, rhs);

  parts.push_back("#");
  parts.push_back(rhs.tag);

  if (rhs.has_props) {
    std::vector<NodePtr> props{};
    if (rhs.has_id)
      props.push_back(NewConcat({NewText(":"), FormatName(rhs.id)}));
    for (const auto& prop : rhs.props)
      props.push_back(Lower(*prop));

    if (props.empty()) {
      parts.push_back("()");
    } else {
      parts.push_back(NewGroup(NewConcat({
          NewText("("),
          NewIndent(GetTabWidth(), NewConcat({
                                       NewSoftLine(),
                                       Punctuate(NewConcat({NewText(","), NewLine()}), props),
                                       NewBreakIf(NewText(","), NewEmpty()),
                                   })),
          NewSoftLine(),
          NewText(")"),
      })));
    }
  }

  if (rhs.has_children) {
    std::vector<NodePtr> children{};
    for (const auto& child : rhs.children)
      children.push_back(Lower(*child));

    if (children.empty()) {
      parts.push_back(" {}");
    } else {
      parts.push_back(NewConcat({
          NewText(" {"),
          NewIndent(GetTabWidth(), NewConcat({
                                       NewHardLine(),
                                       Punctuate(NewConcat({
                                                     NewHardLine(),
                                                     NewHardLine(),
                                                 }),
                                                 children),
                                   })),
          NewHardLine(),
          NewText("}"),
      }));
    }
  }

  return parts;
}

LOWER_FN(RecordType) {
  if (rhs.fields.empty())
    return NewText("{}");

  Parts parts{};
  for (const auto& field : rhs.fields)
    parts.push_back(Lower(*field));

  return NewConcat({
      NewText("{"),
      NewIndent(GetTabWidth(), NewConcat({
                                   NewHardLine(),
                                   Punctuate(NewConcat({NewText(","), NewHardLine()}), parts.nodes),
                                   NewText(","),
                               })),
      NewHardLine(),
      NewText("}"),
  });
}

LOWER_FN(FnDecl) {
  Parts parts{};
  LowerDocCommentIfExists(parts, rhs);
  LowerDirectivesIfExists(parts, rhs);

  parts.push_back("fn ");
  parts.push_back(rhs.name);
  parts.push_back(FormatParams(rhs));

  if (rhs.result) {
    parts.push_back(": ");
    parts.push_back(Lower(*rhs.result));
  }

  if (!rhs.contracts.empty()) {
    Parts contract_parts{};
    for (const auto* contract : rhs.contracts) {
      contract_parts.push_back(NewHardLine());
      contract_parts.push_back(Lower(*contract));
    }
    contract_parts.push_back(NewHardLine());
    contract_parts.push_back("=>");

    parts.push_back(NewIndent(GetTabWidth(), NewConcat(std::move(contract_parts))));
  } else {
    parts.push_back(" =>");
  }

  if (IsBracedBlock(rhs.body)) {
    parts.push_back(" ");
    parts.push_back(Lower(*rhs.body));
  } else {
    parts.push_back(NewBreakIf(NewEmpty(), NewText(" ")));
    parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                                 NewHardLine(),
                                                 Lower(*rhs.body),
                                             })));
  }

  return parts;
}

LOWER_FN(Defer) {
  Parts parts{};
  parts.push_back("defer ");

  if (const auto* block = rhs.body ? rhs.body->As<cst::Block>() : nullptr;
      block && block->statements.empty() && block->result && !IsBracedBlock(block->result)) {
    parts.push_back(Lower(*block->result));
    return parts;
  }

  if (rhs.body)
    parts.push_back(Lower(*rhs.body));
  return parts;
}

LOWER_FN(SeqLit) {
  Parts parts{};

  for (const auto& val : rhs.elements)
    parts.push_back(Lower(*val));

  return Enclose("[", "]",
                 Punctuate(NewConcat({
                               NewText(","),
                               NewLine(),
                           }),
                           parts.nodes));
}

LOWER_FN(UnitLit) {
  return NewText(rhs.text);
}

LOWER_FN(NumberLit) {
  return NewText(rhs.text);
}

LOWER_FN(Directive) {
  Parts parts{};
  parts.push_back("@");
  parts.push_back(rhs.name);

  if (rhs.has_parens) {
    std::vector<NodePtr> args{};
    for (auto* arg : rhs.args)
      args.push_back(Lower(*arg));

    parts.push_back(Enclose("(", ")",
                            Punctuate(NewConcat({
                                          NewText(","),
                                          NewLine(),
                                      }),
                                      args)));
  }

  return NewConcat(parts.nodes);
}

LOWER_FN(Module) {
  Parts parts{};
  LowerDocCommentIfExists(parts, rhs);
  if (!rhs.doc.IsEmpty())
    parts.push_back(NewHardLine());

  // use expressions first, then the mounts that follow them
  std::vector<NodePtr> use{};
  LowerAllOfType<cst::UseDecl>(use, rhs.items);
  LowerAllOfType<cst::MountDecl>(use, rhs.items);
  const auto use_node = use.empty() ? NewEmpty()
                                    : NewConcat({
                                          Punctuate(NewLine(true, true), use),
                                          NewLine(true, true),
                                          NewLine(true, true),
                                      });
  parts.push_back(use_node);

  std::vector<NodePtr> items{};
  if (config_.types_first) {
    for (const auto* item : rhs.items) {
      if (item->Is<cst::UseDecl>() || item->Is<cst::MountDecl>())
        continue;
      else if (const auto* type_node = item->As<cst::TypeDecl>())
        items.push_back(Lower(*item));
    }

    for (const auto* item : rhs.items) {
      if (item->Is<cst::UseDecl>() || item->Is<cst::MountDecl>())
        continue;
      else if (const auto* type_node = item->As<cst::TypeDecl>())
        continue;

      items.push_back(Lower(*item));
    }
  } else {
    for (const auto* item : rhs.items) {
      if (item->Is<cst::UseDecl>() || item->Is<cst::MountDecl>())
        continue;

      items.push_back(Lower(*item));
    }
  }
  parts.push_back(Punctuate(NewConcat({
                                NewHardLine(),
                                NewHardLine(),
                            }),
                            items));

  return NewConcat(parts);
}

LOWER_FN(Binding) {
  Parts parts{};
  LowerDocCommentIfExists(parts, rhs);
  LowerDirectivesIfExists(parts, rhs);

  if (rhs.is_let)
    parts.push_back("let ");

  // `let { a, b } = r` destructures: there is a pattern where the name would be.
  if (rhs.pattern)
    parts.push_back(Lower(*rhs.pattern));
  else
    parts.push_back(rhs.name);

  if (rhs.annotation) {
    parts.push_back(": ");
    parts.push_back(Lower(*rhs.annotation));
  }

  if (rhs.value) {
    parts.push_back(" =");
    parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                                 NewLine(),
                                                 Lower(*rhs.value),
                                             })));
  }

  return parts;
}

LOWER_FN(Member) {
  Parts parts{};

  if (rhs.object) {
    parts.push_back(Lower(*rhs.object));
    parts.push_back(".");
  }

  parts.push_back(rhs.member);

  return parts;
}

LOWER_FN(Call) {
  std::vector<NodePtr> args{};
  for (const auto& arg : rhs.args)
    args.push_back(Lower(*arg));

  return NewGroup(NewConcat({
      Lower(*rhs.callee),
      NewText("("),
      NewIndent(GetTabWidth(), NewConcat({
                                   NewSoftLine(),
                                   Punctuate(NewConcat({
                                                 NewText(","),
                                                 NewLine(),
                                             }),
                                             args),
                               })),
      NewSoftLine(),
      NewText(")"),
  }));
}

LOWER_FN(Unary) {
  Parts parts{};

  switch (rhs.op) {
    case cst::Unary::kNeg:
      parts.push_back("-");
      break;
    case kura::cst::Unary::kNot:
      parts.push_back("!");
      break;
    case kura::cst::Unary::kAddrOf:
      parts.push_back("&");
      break;
  }
  parts.push_back(Lower(*rhs.operand));

  return NewConcat(parts.nodes);
}

LOWER_FN(Binary) {
  std::string op_str;
  switch (rhs.op) {
    case kura::BinaryOp::kAdd:
      op_str = "+";
      break;
    case kura::BinaryOp::kSub:
      op_str = "-";
      break;
    case kura::BinaryOp::kMul:
      op_str = "*";
      break;
    case kura::BinaryOp::kDiv:
      op_str = "/";
      break;
    case kura::BinaryOp::kEq:
      op_str = "==";
      break;
    case kura::BinaryOp::kNeq:
      op_str = "!=";
      break;
    case kura::BinaryOp::kAnd:
      op_str = "&&";
      break;
    case kura::BinaryOp::kOr:
      op_str = "||";
      break;
    case kura::BinaryOp::kMod:
      op_str = "%";
      break;
    case kura::BinaryOp::kCoalesce:
      op_str = "??";
      break;
    case kura::BinaryOp::kCompose:
      op_str = ">>";
      break;
    case kura::BinaryOp::kComposeBack:
      op_str = "<<";
      break;
    case kura::BinaryOp::kLt:
      op_str = "<";
      break;
    case kura::BinaryOp::kLe:
      op_str = "=<";
      break;
    case kura::BinaryOp::kGt:
      op_str = ">";
      break;
    case kura::BinaryOp::kGe:
      op_str = ">=";
      break;
    case kura::BinaryOp::kImplies:
      op_str = "implies";
      break;
    case kura::BinaryOp::kIntersect:
      op_str = "&";
      break;
    default:
      std::cerr << "invalid binary op: " << rhs.op << std::endl;
      break;
  }

  if (rhs.op == kura::BinaryOp::kImplies) {
    return NewGroup(NewConcat({
        Lower(*rhs.lhs),
        NewText(" implies"),
        NewIndent(GetTabWidth(), NewConcat({
                                     NewLine(),
                                     Lower(*rhs.rhs),
                                 })),
    }));
  }

  return NewGroup(NewConcat({
      Lower(*rhs.lhs),
      NewIndent(GetTabWidth(), NewConcat({
                                   NewLine(),
                                   NewText(op_str),
                                   NewText(" "),
                                   Lower(*rhs.rhs),
                               })),
  }));
}

LOWER_FN(NonePattern) {
  return NewText("None");
}

LOWER_FN(WildcardPattern) {
  return NewText("_");
}

LOWER_FN(GivenExpr) {
  Parts parts{};
  parts.push_back("given ");
  parts.push_back(Lower(*rhs.handler));

  if (rhs.has_braces) {
    parts.push_back(Lower(*rhs.body));
  } else {
    parts.push_back(NewHardLine());
    if (const auto* block = rhs.body->As<cst::Block>()) {
      for (const auto& expr : block->statements)
        parts.push_back(Lower(*expr));
      if (block->result)
        parts.push_back(Lower(*block->result));
    } else {
      parts.push_back(Lower(*rhs.body));
    }
  }

  return parts;
}

LOWER_FN(CmdDecl) {
  Parts parts{};
  LowerDirectivesIfExists(parts, rhs);
  if (rhs.is_extern)
    parts.push_back("extern ");
  parts.push_back("cmd ");
  parts.push_back(rhs.name);
  parts.push_back(FormatTypeParams(rhs.type_params));
  parts.push_back(" ");

  if (rhs.alias_type) {
    parts.push_back(Lower(*rhs.alias_type));
  } else {
    Parts body{};
    for (const auto& op : rhs.ops)
      body.push_back(Lower(*op));
    parts.push_back(Enclose("{", "}", Punctuate(NewConcat({NewText(","), NewLine()}), body)));
  }

  return parts;
}

LOWER_FN(Uses) {
  Parts parts{};
  parts.push_back("uses ");
  Parts commands{};
  for (const auto& cmd : rhs.commands)
    commands.push_back(Lower(*cmd));
  parts.push_back(Punctuate(NewConcat({NewText(","), NewLine()}), commands));
  return parts;
}

LOWER_FN(LiteralPattern) {
  Parts parts{};
  if (rhs.negated)
    parts.push_back("-");
  parts.push_back(Lower(*rhs.literal));
  return NewConcat(parts.nodes);
}

LOWER_FN(RecordLit) {
  if (rhs.entries.empty())
    return NewText("{}");

  std::vector<NodePtr> fields{};
  for (const auto& prop : rhs.entries)
    fields.push_back(Lower(*prop));

  return NewGroup(NewConcat({
      NewText("{"),
      NewBreakIf(NewEmpty(), NewText(" ")),
      NewIndent(GetTabWidth(), NewConcat({
                                   NewSoftLine(),
                                   Punctuate(NewConcat({NewText(","), NewLine()}), fields),
                                   NewBreakIf(NewText(","), NewEmpty()),
                               })),
      NewSoftLine(),
      NewBreakIf(NewEmpty(), NewText(" ")),
      NewText("}"),
  }));
}

LOWER_FN(Arg) {
  Parts parts{};

  switch (rhs.form) {
    case kura::cst::Arg::kSpread:
      parts.push_back("...");
      break;
    case kura::cst::Arg::kNamed:
      parts.push_back(rhs.name);
      if (rhs.value) {
        parts.push_back(": ");
        parts.push_back(Lower(*rhs.value));
      }
      break;
    case kura::cst::Arg::kPun:
      // `width:`, the name and nothing after: the value is the one the parser made up
      parts.push_back(rhs.name);
      parts.push_back(":");
      break;
    case kura::cst::Arg::kPositional:
      parts.push_back(Lower(*rhs.value));
      break;
  }

  return parts;
}

LOWER_FN(Param) {
  Parts parts{};

  if (rhs.is_ghost)
    parts.push_back("ghost ");

  if (rhs.pattern) {
    parts.push_back(Lower(*rhs.pattern));
  } else {
    parts.push_back(rhs.name);
  }

  parts.push_back(": ");
  parts.push_back(Lower(*rhs.type));

  if (rhs.default_value) {
    parts.push_back(" = ");
    parts.push_back(Lower(*rhs.default_value));
  }

  return parts;
}

LOWER_FN(VarRef) {
  return FormatName(rhs.name);
}

LOWER_FN(Placeholder) {
  return NewText("_");
}

LOWER_FN(Pipe) {
  Parts parts{};

  if (rhs.lhs)
    parts.push_back(Lower(*rhs.lhs));

  if (rhs.stage)
    parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                                 NewLine(),
                                                 NewText("|>"),
                                                 NewText(" "),
                                                 Lower(*rhs.stage),
                                             })));

  return parts;
}

LOWER_FN(BoolLit) {
  return NewText(rhs.value ? "true" : "false");
}

LOWER_FN(Index) {
  return NewConcat({
      rhs.object ? Lower(*rhs.object) : NewEmpty(),
      NewText(rhs.optional ? "?[" : "["),
      rhs.index ? Lower(*rhs.index) : NewEmpty(),
      NewText("]"),
  });
}

LOWER_FN(RangeExpr) {
  return NewConcat({
      rhs.begin ? Lower(*rhs.begin) : NewEmpty(),
      NewText(rhs.inclusive ? "..=" : ".."),
      rhs.end ? Lower(*rhs.end) : NewEmpty(),
  });
}

LOWER_FN(RangePattern) {
  return NewConcat({
      rhs.begin ? Lower(*rhs.begin) : NewEmpty(),
      NewText(rhs.inclusive ? "..=" : ".."),
      rhs.end ? Lower(*rhs.end) : NewEmpty(),
  });
}

LOWER_FN(FieldPattern) {
  if (!rhs.pattern)
    return FormatName(rhs.name);
  return NewConcat({FormatName(rhs.name), NewText(": "), Lower(*rhs.pattern)});
}

LOWER_FN(RecordPattern) {
  std::vector<NodePtr> items{};
  for (const auto* field : rhs.fields)
    items.push_back(Lower(*field));
  if (rhs.has_rest)
    items.push_back(NewText(rhs.rest.missing ? "..." : "..." + rhs.rest.text));

  Parts parts{};
  if (rhs.has_type) {
    parts.push_back(rhs.type_name);
    parts.push_back(" ");
  }
  parts.push_back(Enclose("{", "}", Punctuate(NewConcat({NewText(","), NewLine()}), items)));
  return parts;
}

LOWER_FN(QualifiedType) {
  Parts parts{};
  parts.push_back(rhs.qualifier);
  parts.push_back(".");
  parts.push_back(rhs.member);
  if (!rhs.args.empty()) {
    std::vector<NodePtr> args{};
    for (const auto* arg : rhs.args)
      args.push_back(Lower(*arg));
    parts.push_back("<");
    parts.push_back(Punctuate(NewText(", "), args));
    parts.push_back(">");
  }
  return NewConcat(parts);
}

LOWER_FN(StaticAssert) {
  Parts parts{};
  parts.push_back("static-assert(");
  if (rhs.condition)
    parts.push_back(Lower(*rhs.condition));
  if (rhs.message) {
    parts.push_back(", ");
    parts.push_back(Lower(*rhs.message));
  }
  parts.push_back(")");
  return NewConcat(parts);
}

static inline auto EscapeString(const std::string& text) -> std::string {
  std::string out{};
  for (const auto c : text) {
    switch (c) {
      case '\\':
        out += "\\\\";
        break;
      case '"':
        out += "\\\"";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        out += c;
        break;
    }
  }
  return out;
}

LOWER_FN(TestDecl) {
  Parts parts{};
  LowerDocCommentIfExists(parts, rhs);
  LowerDirectivesIfExists(parts, rhs);

  parts.push_back("test \"" + EscapeString(rhs.name) + "\" ");
  if (rhs.body)
    parts.push_back(Lower(*rhs.body));

  return parts;
}

LOWER_FN(ExternDecl) {
  Parts parts{};
  LowerDocCommentIfExists(parts, rhs);
  LowerDirectivesIfExists(parts, rhs);

  parts.push_back("extern ");
  if (rhs.has_symbol)
    parts.push_back("\"" + EscapeString(rhs.symbol) + "\" ");
  parts.push_back("fn ");
  parts.push_back(rhs.c_name);

  std::vector<NodePtr> args{};
  for (const auto* param : rhs.params)
    args.push_back(Lower(*param));
  if (rhs.variadic)
    args.push_back(NewText("..."));
  parts.push_back(Enclose("(", ")", Punctuate(NewText(", "), args)));

  if (rhs.result) {
    parts.push_back(": ");
    parts.push_back(Lower(*rhs.result));
  }

  for (const auto* contract : rhs.contracts) {
    parts.push_back(NewHardLine());
    parts.push_back(NewIndent(GetTabWidth(), Lower(*contract)));
  }

  if (rhs.body) {
    parts.push_back(" =>");
    if (IsBracedBlock(rhs.body)) {
      parts.push_back(" ");
      parts.push_back(Lower(*rhs.body));
    } else {
      parts.push_back(" ");
      parts.push_back(Lower(*rhs.body));
    }
  }

  return parts;
}

LOWER_FN(Paren) {
  return NewConcat({
      NewText("("),
      rhs.inner ? Lower(*rhs.inner) : NewEmpty(),
      NewText(")"),
  });
}

LOWER_FN(IsExpr) {
  Parts parts{};
  if (rhs.value)
    parts.push_back(Lower(*rhs.value));
  parts.push_back(" is ");
  if (rhs.pattern)
    parts.push_back(Lower(*rhs.pattern));
  return parts;
}

LOWER_FN(ForExpr) {
  Parts parts{};
  // `for i in xs` has only the index; `for i, x in xs` has the element too.
  const auto head = [&]() {
    parts.push_back(rhs.first);
    if (rhs.second) {
      parts.push_back(", ");
      parts.push_back(Lower(*rhs.second));
    }

    parts.push_back(" in ");
    parts.push_back(Lower(*rhs.iterable));
    if (rhs.guard) {
      parts.push_back(" if ");
      parts.push_back(Lower(*rhs.guard));
    }
  };

  // `[ body for _, x in xs ]` is a comprehension: the body comes first and there is no `=>`.
  if (rhs.bracketed) {
    parts.push_back("[ ");
    parts.push_back(Lower(*rhs.body));
    parts.push_back(" for ");
    head();
    parts.push_back(" ]");
    return parts;
  }

  parts.push_back("for ");
  head();

  if (rhs.has_fold) {
    parts.push_back(" fold ");
    parts.push_back(rhs.accumulator);
    parts.push_back(" = ");
    parts.push_back(Lower(*rhs.initial));
  }

  parts.push_back(" =>");
  parts.push_back(NewBreakIf(NewEmpty(), NewText(" ")));
  parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                               NewSoftLine(),
                                               Lower(*rhs.body),
                                           })));

  return parts;
}

LOWER_FN(VariantPattern) {
  Parts parts{};
  parts.push_back(rhs.name);

  if (rhs.payload) {
    parts.push_back(NewConcat({
        NewText("("),
        Lower(*rhs.payload),
        NewText(")"),
    }));
  }

  return parts;
}

LOWER_FN(VariantRef) {
  return FormatName(rhs.name);
}

LOWER_FN(Lambda) {
  Parts parts{};

  std::vector<NodePtr> args{};
  for (const auto& arg : rhs.params)
    args.push_back(FormatName(arg));

  if (args.empty()) {
    parts.push_back("()");
  } else {
    parts.push_back(NewGroup(NewConcat({
        NewText("("),
        NewIndent(GetTabWidth(), NewConcat({
                                     NewSoftLine(),
                                     Punctuate(NewConcat({NewText(","), NewLine()}), args),
                                     NewBreakIf(NewText(","), NewEmpty()),
                                 })),
        NewSoftLine(),
        NewText(")"),
    })));
  }

  parts.push_back(" =>");

  if (rhs.body && IsBracedBlock(rhs.body)) {
    parts.push_back(" ");
    parts.push_back(Lower(*rhs.body));
  } else if (rhs.body) {
    parts.push_back(NewBreakIf(NewEmpty(), NewText(" ")));
    parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                                 NewSoftLine(),
                                                 Lower(*rhs.body),
                                             })));
  }

  return parts;
}

LOWER_FN(Block) {
  Parts parts{};

  uint64_t num_sets = 0;
  for (const auto& stmt : rhs.statements) {
    if (const auto* set = stmt->As<cst::SetRule>()) {
      parts.push_back(Lower(*stmt));
      num_sets++;
    }

    continue;
  }

  if (num_sets > 0)
    parts.push_back(NewEmpty());

  for (const auto& stmt : rhs.statements) {
    if (const auto* set = stmt->As<cst::SetRule>())
      continue;

    parts.push_back(Lower(*stmt));
  }

  if (rhs.result)
    parts.push_back(Lower(*rhs.result));

  if (parts.empty())
    return NewText("{}");

  return NewGroup(NewConcat({
      NewText("{"),
      NewIndent(GetTabWidth(), NewConcat({
                                   NewHardLine(),
                                   Punctuate(NewConcat({
                                                 NewHardLine(),
                                             }),
                                             parts),
                               })),
      NewHardLine(),
      NewText("}"),
  }));
}

LOWER_FN(Requires) {
  Parts parts{};
  parts.push_back(rhs.is_static ? "static-requires " : "requires ");
  parts.push_back(Lower(*rhs.cond));
  return parts;
}

LOWER_FN(Ensures) {
  Parts parts{};
  parts.push_back(rhs.is_static ? "static-ensures " : "ensures ");
  parts.push_back(Lower(*rhs.cond));
  return parts;
}

LOWER_FN(UseDecl) {
  Parts parts{};
  LowerDocCommentIfExists(parts, rhs);
  LowerDirectivesIfExists(parts, rhs);

  parts.push_back("use");
  parts.push_back(NewLine());
  parts.push_back(DoubleQuote(NewText(rhs.header)));

  if (rhs.has_alias) {
    parts.push_back(NewLine());
    parts.push_back("as");
    parts.push_back(NewLine());
    parts.push_back(rhs.alias);
  }

  return parts;
}

LOWER_FN(MountDecl) {
  Parts parts{};
  LowerDocCommentIfExists(parts, rhs);
  LowerDirectivesIfExists(parts, rhs);
  parts.push_back("mount ");
  parts.push_back(rhs.alias);
  return NewConcat(parts);
}

LOWER_FN(TypePattern) {
  return NewConcat({FormatName(rhs.qualifier), NewText("."), FormatName(rhs.member)});
}

LOWER_FN(NamedType) {
  if (rhs.args.empty())
    return FormatName(rhs.name);

  Parts type_params{};
  for (const auto& type : rhs.args)
    type_params.push_back(Lower(*type));
  if (rhs.is_optional) {
    return NewConcat({
        type_params.front(),
        NewText("?"),
    });
  } else {
    return NewGroup(NewConcat({
        FormatName(rhs.name),
        Enclose("<", ">",
                Punctuate(NewConcat({
                              NewText(", "),
                          }),
                          type_params),
                0, false),
    }));
  }
}

LOWER_FN(NoneType) {
  return NewText("None");
}

LOWER_FN(NoneLit) {
  return NewText("None");
}

LOWER_FN(StringLit) {
  return DoubleQuote(NewText(rhs.value));
}

LOWER_FN(VariantType) {
  Parts parts{};
  parts.push_back(rhs.name);

  if (rhs.payload)
    parts.push_back(Enclose("(", ")", Lower(*rhs.payload), 0, false));

  return parts;
}

LOWER_FN(UnionType) {
  Parts parts{};
  for (const auto& type : rhs.members)
    parts.push_back(Lower(*type));

  return NewGroup(Punctuate(NewConcat({NewLine(), NewIndent(GetTabWidth(), NewText(" | "))}), parts));
}

LOWER_FN(FunctionType) {
  Parts parts{};

  std::vector<NodePtr> params{};
  for (const auto& param : rhs.params) {
    params.push_back(Lower(*param));
  }

  parts.push_back(Enclose("(", ")", Punctuate(NewConcat({NewText(","), NewLine()}), params), 0, false));
  parts.push_back(NewLine());
  parts.push_back("=>");
  parts.push_back(NewLine());
  parts.push_back(Lower(*rhs.result));

  return parts;
}

LOWER_FN(Field) {
  Parts parts{};
  parts.push_back(rhs.name);
  if (rhs.optional)
    parts.push_back("?");
  parts.push_back(": ");
  parts.push_back(Lower(*rhs.type));
  return parts;
}

LOWER_FN(TypeDecl) {
  Parts parts{};
  LowerDocCommentIfExists(parts, rhs);

  parts.push_back("type ");
  parts.push_back(rhs.name);
  parts.push_back(FormatTypeParams(rhs));
  parts.push_back(" = ");

  if (rhs.type)
    parts.push_back(Lower(*rhs.type));

  return parts;
}

LOWER_FN(WhenExpr) {
  Parts parts{};
  parts.push_back("when ");

  if (rhs.condition)
    parts.push_back(Lower(*rhs.condition));

  if (rhs.body) {
    if (IsBracedBlock(rhs.body)) {
      parts.push_back(" ");
      parts.push_back(Lower(*rhs.body));
    } else {
      parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                                   NewSoftLine(),
                                                   Lower(*rhs.body),
                                               })));
    }
  }

  return parts;
}

LOWER_FN(IfExpr) {
  Parts parts{};

  parts.push_back("if ");
  parts.push_back(Lower(*rhs.condition));

  if (rhs.then_branch) {
    if (IsBracedBlock(rhs.then_branch)) {
      parts.push_back(" ");
      parts.push_back(Lower(*rhs.then_branch));
    } else {
      parts.push_back(" ");
      parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                                   NewSoftLine(),
                                                   Lower(*rhs.then_branch),
                                               })));
    }
  }

  if (rhs.else_branch) {
    if (IsBracedBlock(rhs.then_branch)) {
      parts.push_back(" else");
    } else {
      parts.push_back(NewSoftLine());
      parts.push_back("else");
    }

    if (rhs.else_branch->Is<cst::IfExpr>()) {
      parts.push_back(" ");
      parts.push_back(Lower(*rhs.else_branch));
    } else if (IsBracedBlock(rhs.else_branch)) {
      parts.push_back(" ");
      parts.push_back(Lower(*rhs.else_branch));
    } else {
      parts.push_back(" ");
      parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                                   NewSoftLine(),
                                                   Lower(*rhs.else_branch),
                                               })));
    }
  }

  return parts;
}

LOWER_FN(StringTemplate) {
  Parts parts{};

  for (auto i = 0; i < rhs.texts.size(); i++) {
    const auto& text = rhs.texts[i];
    parts.push_back(text);
    if (i < rhs.exprs.size()) {
      parts.push_back(NewConcat({
          NewText("{"),
          Lower(*rhs.exprs[i]),
          NewText("}"),
      }));
    }
  }

  return NewGroup(DoubleQuote(NewConcat(parts)));
}

LOWER_FN(BindingPattern) {
  return FormatName(rhs.name);
}

LOWER_FN(RecordUpdate) {
  std::vector<NodePtr> entries{};
  for (const auto& e : rhs.entries)
    entries.push_back(Lower(*e));

  return NewGroup(NewConcat({
      NewText("{"),
      NewBreakIf(NewEmpty(), NewText(" ")),
      NewIndent(GetTabWidth(), NewConcat({
                                   NewSoftLine(),
                                   Lower(*rhs.base),
                                   NewText(" |"),
                                   NewLine(),
                                   Punctuate(NewConcat({NewText(","), NewLine()}), entries),
                                   NewBreakIf(NewText(","), NewEmpty()),
                               })),
      NewSoftLine(),
      NewBreakIf(NewEmpty(), NewText(" ")),
      NewText("}"),
  }));
}

LOWER_FN(SetRule) {
  std::vector<NodePtr> props{};
  for (const auto& p : rhs.props)
    props.push_back(Lower(*p));

  return NewGroup(NewConcat({
      NewText("set "),
      FormatName(rhs.tag),
      NewGroup(NewConcat({
          NewText("("),
          NewIndent(GetTabWidth(), NewConcat({
                                       NewSoftLine(),
                                       Punctuate(NewConcat({NewText(","), NewLine()}), props),
                                       NewBreakIf(NewText(","), NewEmpty()),
                                   })),
          NewSoftLine(),
          NewText(")"),
      })),
  }));
}

LOWER_FN(UpdateEntry) {
  Parts parts{};

  for (size_t i = 0; i < rhs.path.size(); ++i) {
    parts.push_back(rhs.path[i]);
    if (i + 1 < rhs.path.size())
      parts.push_back(".");
  }

  switch (rhs.op) {
    case cst::UpdateEntry::Op::kAdd:
      parts.push_back(" +=");
      break;
    case cst::UpdateEntry::Op::kDiv:
      parts.push_back(" /=");
      break;
    case cst::UpdateEntry::Op::kMod:
      parts.push_back(" %=");
      break;
    case cst::UpdateEntry::Op::kMul:
      parts.push_back(" *=");
      break;
    case cst::UpdateEntry::Op::kSub:
      parts.push_back(" -=");
      break;
    case cst::UpdateEntry::Op::kSet:
      parts.push_back(":");
      break;
  }

  parts.push_back(NewIndent(GetTabWidth(), NewConcat({
                                               NewLine(),
                                               Lower(*rhs.value),
                                           })));

  return parts;
}

auto DocumentBuilder::Lower(const cst::Node& node) -> NodePtr {
  switch (node.GetKind()) {
#define LOWER(Name)        \
  case cst::Node::k##Name: \
    return Lower##Name(*node.As<cst::Name>());

    FOR_EACH_NODE(LOWER)

#undef LOWER
    default:
      std::cerr << rang::style::bold << rang::fg::red << "[error]" << rang::style::reset << " ";
      std::cerr << "invalid node kind: " << node.GetKindName();
      std::cerr << std::endl;
      return NewEmpty();
  }
}

#undef LOWER_FN
}  // namespace kura::fmt
