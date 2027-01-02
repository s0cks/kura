#ifndef KURA_TREE_BUILDER_H
#define KURA_TREE_BUILDER_H

#include "compiler/frontend/cst/parser.h"

namespace kura::cst {
struct BinaryInfo {
  BinaryOp op;
  int precedence;
  bool right_associative = false;
};

class TreeBuilder {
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

  auto Next() -> Token;
  auto IsGhostModifier() const -> bool;
  auto AtEof() const -> bool;
  auto AtContractClause() const -> bool;
  void ParseContractClauses(std::vector<ContractClause*>& clauses);
  auto ParseUiArg(const bool allow_pun = true) -> Node*;
  auto ParseCmdDecl(std::vector<Directive*> directives, const bool is_extern, const bool is_pub = false,
                    const bool is_sealed = false) -> Node*;
  auto Found(const Token& token) const -> std::string;
  auto ReportStyleHere(const DiagnosticCode code, std::string message, std::string label = {},
                       const bool anchor_to_previous = false) -> Diagnostic&;
  auto ReportHere(const DiagnosticCode code, std::string message, std::string label = {},
                  const bool anchor_to_previous = false) -> Diagnostic&;
  void ExpectedHere(const std::string& what);
  auto Expect(const Token::Kind kind) -> bool;
  auto ExpectClosing(const Token::Kind kind, const Span& opener) -> bool;
  void SkipUntil(const Token::KindSet& stop);
  void RecoverToItem();
  auto ParseRefinementPredicate() -> Node*;
  auto AtItemKeyword() const -> bool;
  auto ParseName(const std::string& what) -> Name;
  auto ParseCName(const std::string& what) -> Name;
  auto ParseDefer() -> Node*;
  auto ParseMemberName() -> Name;
  auto AtSetRule() const -> bool;
  auto AtPun(const size_t at = 2) const -> bool;
  auto ParseDirective() -> Node*;
  auto ParseIntersectionType() -> Node*;
  auto ParseConceptDecl(std::vector<Directive*> directives, const bool is_pub = false, const bool is_sealed = false)
      -> Node*;
  auto ParseDirectives() -> std::vector<Directive*>;
  auto ParseTypeArgs(std::vector<Node*>& args) -> void;
  auto ParseParenType() -> Node*;
  auto ParseTypeMember() -> Node*;
  auto ParseQualifiedType(const uint32_t begin, const Name& qualifier) -> Node*;
  auto ParseRecordType() -> Node*;
  auto ParseFunctionType() -> Node*;
  auto ParseTypeExpr() -> Node*;
  auto MakeUnit(const Token& token) -> Node*;
  auto ParseLiteralPatternBody() -> Node*;
  auto AtNumericPatternOperand() const -> bool;
  auto ParsePipeBack(const uint32_t begin, Node* function, const PipeMode mode) -> Node*;
  auto ParseNumericPatternOperand() -> Node*;
  auto AtPatternRangeEnd() const -> bool;
  auto ParseRecordPattern(const uint32_t begin, const bool has_type, const Name& type_name) -> Node*;
  auto ParsePattern(const bool allow_record = true) -> Node*;
  auto LooksLikeBadSubtraction() const -> bool;
  auto AtAdjacent(const Token::Kind first, const Token::Kind second) const -> bool;
  auto AtRangeEnd() const -> bool;
  auto ParseRange(const uint32_t begin, Node* lhs) -> Node*;
  auto ParseSelect() -> Node*;
  auto ParseChannelCombinator() -> Node*;
  auto ParseEagerPipeStage() -> Node*;
  auto ParseStreamStage() -> Node*;
  auto ParseOperation(const int min_precedence) -> Node*;
  auto ParseUnary() -> Node*;
  void ParseArguments(std::vector<Node*>& args, const Span& opener);
  auto ParsePostfix() -> Node*;
  auto ParseIndex(const uint32_t begin, Node* object, const bool optional) -> Node*;
  auto ParseExpression() -> Node*;
  auto ParseRecordLiteral() -> Node*;
  auto ParseRecordUpdate() -> Node*;
  auto DiagnoseAssignToExpression(Node* target) -> bool;
  auto ParseBinding(std::vector<Directive*> directives) -> Node*;
  auto AtBindingStart() const -> bool;
  auto ParseAssert(const bool allow_assert) -> Node*;
  void ParseBlockItems(Block* block, const Span& open, const bool allow_set_rules, const bool allow_assert);
  auto ParseBlock(const bool allow_set_rules = true, const bool allow_assert = false) -> Node*;
  auto ParseIf() -> Node*;
  auto ParseWhen() -> Node*;
  auto ParseMatch() -> Node*;
  void ParseForHead(ForExpr& node);
  auto ParseFor() -> Node*;
  void ParseUiId(UiElement& element);
  auto ParseUiElement(std::vector<Directive*> directives) -> Node*;
  void ParseUiChildren(UiElement& element, const Span& open);
  auto ParseStreamBackTail(const uint32_t begin, Node* target) -> Node*;
  auto ParsePrimary() -> Node*;
  auto ParseTupleElement() -> Node*;
  auto ParseTuplePattern(const uint32_t begin) -> Node*;
  auto ParseStringExpr() -> Node*;
  auto ParseSetRule() -> Node*;
  auto ParseStaticAssert() -> Node*;
  auto ParseTypeDecl(std::vector<Directive*> directives, const bool is_pub = false, const bool is_sealed = false)
      -> Node*;
  auto ParseTopLevelGhostBlock() -> Node*;
  void ParseParams(std::vector<Node*>& params, const Span& open, bool* variadic);
  auto ParseTokenTree() -> TokenTree;
  auto ParseFragmentKind() -> FragmentKind;
  auto ParseMacroPatternAtom(const Token::Kind stop_token) -> MacroPattern;
  auto ParseMacroArm(const bool in_braced_block) -> MacroArm;
  auto ParseMacroDecl(std::vector<Directive*> directives, const bool is_pub = false) -> MacroDecl*;
  auto AtMacroCall() const -> bool;
  auto ParseMacroCall() -> Node*;
  auto ParseBenchmarkDecl(std::vector<Directive*> directives) -> Node*;
  auto ParseTestDecl(std::vector<Directive*> directives) -> Node*;
  auto ParseFnDecl(std::vector<Directive*> directives) -> Node*;
  auto ParseExternDecl(std::vector<Directive*> directives) -> Node*;
  auto ParseUseDecl(std::vector<Directive*> directives) -> Node*;
  auto ParseMountDecl(std::vector<Directive*> directives) -> Node*;
  auto ParseItem() -> Node*;
  auto ParseGiven() -> Node*;
  auto ParseInterpolation(const uint32_t inner_begin, const uint32_t inner_end, const uint32_t open,
                          const uint32_t close) -> Node*;
  auto LooksLikeLambda() const -> bool;
  auto ParseLambda(const bool is_co = false) -> Node*;
  auto ParseSeqLiteral() -> Node*;
  auto ParseComprehensionTail(Node* element) -> ForExpr*;
  auto AtRecordStart() const -> bool;
  auto AtRecordUpdateStart() const -> bool;
  auto AtTypedRecordLit() const -> bool;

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

  auto Accept(const Token::Kind kind) -> bool {
    if (!Is(kind))
      return false;

    Next();
    return true;
  }

  auto Text(const Span& span) const -> std::string {
    return std::string(source_.GetText(span));
  }

  auto Text(const Token& tok) const -> std::string {
    const auto& src = tok.source != nullptr ? *tok.source : source_;
    return std::string(src.GetText(tok.span));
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

  auto NewMissing() -> Error* {
    return Error::New(Span(prev_end_, prev_end_));
  }

  auto Report(const DiagnosticCode code, const Span& span, std::string message, std::string label = {}) -> Diagnostic& {
    return diagnostics_.Error(code, span, std::move(message), std::move(label));
  }

  auto Warn(const DiagnosticCode code, const Span& span, std::string message, std::string label = {}) -> Diagnostic& {
    return diagnostics_.Warning(code, span, std::move(message), std::move(label));
  }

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

    index_ = tokens_.size() - 1;
    if (tokens_.size() >= 2)
      prev_end_ = tokens_[tokens_.size() - 2].span.end;

    return false;
  }

  void LeaveNesting() {
    depth_--;
  }

  static auto MakeName(const Span& span, std::string text) -> Name {
    Name name{};
    name.span = span;
    name.text = std::move(text);
    name.missing = false;
    return name;
  }

  static auto MakeName(const Token& token, std::string text) -> Name {
    Name name{};
    name.span = token.span;
    name.text = std::move(text);
    name.missing = false;
    name.syntax_context = token.syntax_context;
    return name;
  }

  auto MissingName() const -> Name {
    Name name{};
    name.span = Span(prev_end_, prev_end_);
    return name;
  }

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
      if (Accept(Token::kComma))
        continue;

      if (Accept(close))
        return;

      if (separator_optional != nullptr && Peek().Test(*separator_optional) && index_ != before)
        continue;

      ExpectedHere("`,` or " + Token::Describe(close));
      if (last_error_index_ == static_cast<int64_t>(index_) && !diagnostics_.empty()) {
        auto& last = const_cast<Diagnostic&>(diagnostics_.at(diagnostics_.size() - 1));
        last.WithLabel(opener, "the `" + Text(opener) + "` is opened here");
      }

      SkipUntil(Token::Set({Token::kComma, close}));
      if (Accept(Token::kComma))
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

  inline auto ParseStreamSink() -> Node* {
    SinkDepthScope sink_depth(this);
    return ParseChannelCombinator();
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

  auto ParseCondition() -> Node* {
    FlagScope condition(no_brace_pattern_, true);
    return ParseExpression();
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

  auto ParseFragment(const FragmentKind kind) -> Node*;

  auto GetCursorIndex() const -> size_t {
    return index_;
  }

  auto ParseExpandedTokens() -> Node* {
    auto* block = Block::New(Span(Here(), Here()));
    ParseBlockItems(block, Span(Here(), Here()), /*allow_set_rules=*/true, /*allow_assert=*/true);
    if (block->statements.size() == 1 && block->result == nullptr)
      return block->statements[0];

    if (block->statements.empty() && block->result != nullptr)
      return block->result;

    block->span = SpanFrom(block->span.begin);
    return block;
  }

  void Run();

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
      -> std::unique_ptr<SyntaxTree>;
};
}  // namespace kura::cst

#endif  // KURA_TREE_BUILDER_H
