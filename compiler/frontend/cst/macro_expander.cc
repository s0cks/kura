#include "compiler/frontend/cst/macro_expander.h"

#include <string>
#include <unordered_map>
#include <vector>

#include "compiler/frontend/cst/tree_builder.h"

namespace kura::cst {
namespace {

using K = Token;

void FlattenTrees(const std::vector<TokenTree>& trees, size_t start_idx, std::vector<Token>& out) {
  for (size_t i = start_idx; i < trees.size(); ++i) {
    const auto& tt = trees[i];
    if (tt.kind == TokenTree::kToken) {
      out.push_back(tt.token);
    } else {
      out.push_back(Token{tt.open_delim, Span(tt.span.begin, tt.span.begin + 1)});
      FlattenTrees(tt.children, 0, out);
      const auto close = (tt.open_delim == K::kLParen) ? K::kRParen
                       : (tt.open_delim == K::kLBrack) ? K::kRBrack
                                                       : K::kRBrace;
      out.push_back(Token{close, Span(tt.span.end - 1, tt.span.end)});
    }
  }
}

auto CountFlatTokens(const TokenTree& tt) -> size_t {
  if (tt.kind == TokenTree::kToken)
    return 1;

  size_t total = 2;
  for (const auto& child : tt.children)
    total += CountFlatTokens(child);

  return total;
}

struct BindingValue {
  bool is_repeated = false;
  std::vector<Token> single_tokens{};
  std::vector<std::unordered_map<std::string, BindingValue>> repeated_envs{};
};

using MatchEnv = std::unordered_map<std::string, BindingValue>;

struct MacroEntry {
  const MacroDecl* decl = nullptr;
  const SourceFile* source = nullptr;
};

using MacroTable = std::unordered_map<std::string, MacroEntry>;

class Expander {
 private:
  SyntaxTree& tree_;
  const ImportedTrees& imports_;
  const ParseOptions& options_;
  uint32_t depth_ = 0;
  static constexpr uint32_t kMaxExpansionDepth = 64;
  uint32_t next_syntax_context_ = 0;
  MacroTable local_macros_{};
  std::unordered_map<std::string, MacroTable> imported_macros_{};
  const MacroTable* active_macro_scope_ = &local_macros_;

  void StampExpansionSpan(Node* node, const Span& call_span) {
    if (node == nullptr)
      return;

    if (node->expanded_from.begin == 0 && node->expanded_from.end == 0)
      node->expanded_from = call_span;

    node->ForEachChild([&](const Node* child) {
      StampExpansionSpan(const_cast<Node*>(child), call_span);
    });
  }

  auto TokenText(const Token& tok, const SourceFile* fallback_source = nullptr) const -> std::string_view {
    const auto& src = tok.source != nullptr      ? *tok.source
                    : fallback_source != nullptr ? *fallback_source
                                                 : tree_.GetSource();
    return src.GetText(tok.span);
  }

  auto TokensEqual(const Token& a, const Token& b) const -> bool {
    if (a.kind != b.kind)
      return false;

    if (a.kind == K::kIdent || a.kind == K::kUpperIdent || a.kind == K::kNumber || a.kind == K::kString)
      return TokenText(a) == TokenText(b);

    return true;
  }

  auto MatchSequence(const std::vector<MacroPattern>& patterns, const std::vector<TokenTree>& input, size_t& cursor,
                     MatchEnv& env) -> bool {
    for (size_t p_idx = 0; p_idx < patterns.size(); ++p_idx) {
      const auto& pat = patterns[p_idx];

      switch (pat.kind) {
        case MacroPattern::kLiteral: {
          if (cursor >= input.size() || input[cursor].kind != TokenTree::kToken)
            return false;

          if (!TokensEqual(pat.literal, input[cursor].token))
            return false;

          cursor++;
          break;
        }

        case MacroPattern::kDelimited: {
          if (cursor >= input.size() || input[cursor].kind != TokenTree::kDelimited)
            return false;

          if (input[cursor].open_delim != pat.open_delim)
            return false;

          // Special case: `{ $body:block }` matches the entire `{ ... }` TokenTree as a Block fragment
          if (pat.open_delim == K::kLBrace && pat.subpatterns.size() == 1 &&
              pat.subpatterns[0].kind == MacroPattern::kCapture &&
              pat.subpatterns[0].fragment_kind == FragmentKind::kBlock) {
            std::vector<Token> captured{};
            FlattenTrees({input[cursor]}, 0, captured);
            env[pat.subpatterns[0].name] = BindingValue{.is_repeated = false, .single_tokens = std::move(captured)};
            cursor++;
            break;
          }

          size_t inner_cursor = 0;
          if (!MatchSequence(pat.subpatterns, input[cursor].children, inner_cursor, env))
            return false;

          if (inner_cursor != input[cursor].children.size())
            return false;

          cursor++;
          break;
        }

        case MacroPattern::kCapture: {
          if (cursor >= input.size())
            return false;

          if (pat.fragment_kind == FragmentKind::kToken) {
            std::vector<Token> captured{};
            FlattenTrees({input[cursor]}, 0, captured);
            env[pat.name] = BindingValue{.is_repeated = false, .single_tokens = std::move(captured)};
            cursor++;
            break;
          }

          std::vector<Token> flat{};
          FlattenTrees(input, cursor, flat);
          const auto eof_pos = flat.empty() ? 0 : flat.back().span.end;
          flat.push_back(Token{K::kEof, Span(eof_pos, eof_pos)});

          DiagnosticList temp_diags{};
          SyntaxTree temp_tree(
              std::make_shared<SourceFile>(tree_.GetSource().GetName(), std::string(tree_.GetSource().GetText())));
          TreeBuilder sub_parser(temp_tree, options_, flat);
          Node* parsed = sub_parser.ParseFragment(pat.fragment_kind);
          const size_t consumed = sub_parser.GetCursorIndex();

          if (parsed == nullptr || parsed->Is<Error>() || consumed == 0 || !temp_diags.empty())
            return false;

          size_t flat_seen = 0;
          size_t trees_consumed = 0;
          while (cursor + trees_consumed < input.size() && flat_seen < consumed) {
            flat_seen += CountFlatTokens(input[cursor + trees_consumed]);
            trees_consumed++;
          }

          if (flat_seen != consumed)
            return false;

          std::vector<Token> captured_slice(flat.begin(), flat.begin() + static_cast<ptrdiff_t>(consumed));
          env[pat.name] = BindingValue{.is_repeated = false, .single_tokens = std::move(captured_slice)};
          cursor += trees_consumed;
          break;
        }

        case MacroPattern::kOptional: {
          size_t try_cursor = cursor;
          MatchEnv try_env = env;
          if (MatchSequence(pat.subpatterns, input, try_cursor, try_env)) {
            cursor = try_cursor;
            env = std::move(try_env);
          } else {
            for (const auto& sub : pat.subpatterns) {
              if (sub.kind == MacroPattern::kCapture)
                env[sub.name] = BindingValue{.is_repeated = false, .single_tokens = {}};
            }
          }

          break;
        }

        case MacroPattern::kRepeat: {
          std::vector<MatchEnv> iterations{};
          while (cursor < input.size()) {
            size_t iter_cursor = cursor;
            MatchEnv iter_env{};
            if (!MatchSequence(pat.subpatterns, input, iter_cursor, iter_env))
              break;

            iterations.push_back(std::move(iter_env));
            cursor = iter_cursor;

            if (pat.separator.has_value()) {
              if (cursor < input.size() && input[cursor].kind == TokenTree::kToken &&
                  TokensEqual(*pat.separator, input[cursor].token)) {
                cursor++;
                if (cursor == input.size())
                  break;
              } else {
                break;
              }
            }
          }

          if (!pat.allow_zero && iterations.empty())
            return false;

          for (const auto& sub : pat.subpatterns) {
            if (sub.kind == MacroPattern::kCapture)
              env[sub.name] = BindingValue{.is_repeated = true, .repeated_envs = iterations};
          }

          break;
        }
      }
    }

    return true;
  }

  void Transcribe(const std::vector<TokenTree>& body, const MatchEnv& env, uint32_t expansion_ctx,
                  const SourceFile* def_source, std::vector<Token>& out) {
    for (size_t i = 0; i < body.size(); ++i) {
      const auto& tt = body[i];

      if (tt.kind == TokenTree::kToken && tt.token.kind == K::kDollar && i + 1 < body.size()) {
        const auto& next = body[i + 1];

        if (next.kind == TokenTree::kToken && (next.token.kind == K::kIdent || next.token.kind == K::kType)) {
          const std::string var_name(TokenText(next.token, def_source));
          if (const auto it = env.find(var_name); it != env.end() && !it->second.is_repeated)
            out.insert(out.end(), it->second.single_tokens.begin(), it->second.single_tokens.end());

          i += 1;
          continue;
        }

        if (next.kind == TokenTree::kDelimited && next.open_delim == K::kLParen) {
          i += 1;
          std::optional<Token> sep{};
          bool is_opt = false;

          if (i + 1 < body.size() && body[i + 1].kind == TokenTree::kToken && body[i + 1].token.kind == K::kQMark) {
            is_opt = true;
            i += 1;
          } else if (i + 2 < body.size() && body[i + 1].kind == TokenTree::kToken &&
                     body[i + 2].kind == TokenTree::kToken &&
                     (body[i + 2].token.kind == K::kStar || body[i + 2].token.kind == K::kPlus)) {
            sep = body[i + 1].token;
            i += 2;
          } else if (i + 1 < body.size() && body[i + 1].kind == TokenTree::kToken &&
                     (body[i + 1].token.kind == K::kStar || body[i + 1].token.kind == K::kPlus)) {
            i += 1;
          }

          if (is_opt) {
            Transcribe(next.children, env, expansion_ctx, def_source, out);
          } else {
            const BindingValue* rep_binding = nullptr;
            for (const auto& [name, val] : env) {
              if (val.is_repeated) {
                rep_binding = &val;
                break;
              }
            }

            if (rep_binding != nullptr) {
              for (size_t iter = 0; iter < rep_binding->repeated_envs.size(); ++iter) {
                if (iter > 0 && sep.has_value()) {
                  Token stamped_sep = *sep;
                  stamped_sep.syntax_context = expansion_ctx;
                  stamped_sep.source = def_source;
                  out.push_back(stamped_sep);
                }

                Transcribe(next.children, rep_binding->repeated_envs[iter], expansion_ctx, def_source, out);
              }
            }
          }

          continue;
        }
      }

      if (tt.kind == TokenTree::kToken) {
        Token stamped = tt.token;
        if (stamped.kind == K::kIdent || stamped.kind == K::kUpperIdent)
          stamped.syntax_context = expansion_ctx;

        stamped.source = def_source;
        out.push_back(stamped);
      } else {
        out.push_back(Token{tt.open_delim, Span(tt.span.begin, tt.span.begin + 1), false, 0, def_source});
        Transcribe(tt.children, env, expansion_ctx, def_source, out);
        const auto close = (tt.open_delim == K::kLParen) ? K::kRParen
                         : (tt.open_delim == K::kLBrack) ? K::kRBrack
                                                         : K::kRBrace;
        out.push_back(Token{close, Span(tt.span.end - 1, tt.span.end), false, 0, def_source});
      }
    }
  }

  void ExpandCall(MacroCall* call) {
    if (call->expanded != nullptr)
      return;

    const MacroEntry* entry = nullptr;
    const MacroTable* callee_scope = active_macro_scope_;
    if (!call->qualifier.missing && !call->qualifier.text.empty()) {
      const auto mod_it = imported_macros_.find(call->qualifier.text);
      if (mod_it == imported_macros_.end()) {
        if (imports_.empty())
          return;

        tree_.GetDiagnostics().Error(DiagnosticCodes::kUnexpectedToken, call->qualifier.span,
                                     "unknown module " + call->qualifier.text + "");
        return;
      }

      const auto m_it = mod_it->second.find(call->name.text);
      if (m_it == mod_it->second.end()) {
        tree_.GetDiagnostics().Error(DiagnosticCodes::kUnexpectedToken, call->name.span,
                                     "module " + call->qualifier.text + " has no macro named " + call->name.text + "");
        return;
      }

      if (!m_it->second.decl->is_pub) {
        tree_.GetDiagnostics().Error(DiagnosticCodes::kUnexpectedToken, call->name.span,
                                     "macro " + call->name.text + " is private to module " + call->qualifier.text +
                                         " (mark it pub macro to export)");
        return;
      }

      entry = &m_it->second;
      callee_scope = &mod_it->second;
    } else {
      const auto it = active_macro_scope_->find(call->name.text);
      if (it == active_macro_scope_->end()) {
        if (imports_.empty())
          return;

        tree_.GetDiagnostics().Error(DiagnosticCodes::kUnexpectedToken, call->name.span,
                                     "unknown macro " + call->name.text + "", "no macro with this name");
        return;
      }

      entry = &it->second;
    }

    const size_t diag_start = tree_.GetDiagnostics().size();
    if (depth_ >= kMaxExpansionDepth) {
      tree_.GetDiagnostics().Error(
          DiagnosticCodes::kTooMuchNesting, call->span,
          "macro expansion exceeded maximum recursion depth (" + std::to_string(kMaxExpansionDepth) + ")");
      return;
    }

    std::vector full_args = call->args;
    if (call->body.has_value())
      full_args.push_back(*call->body);

    const MacroDecl* decl = entry->decl;
    for (const auto& arm : decl->arms) {
      size_t cursor = 0;
      MatchEnv env{};
      if (MatchSequence(arm.patterns, full_args, cursor, env) && cursor == full_args.size()) {
        std::vector<Token> expanded_tokens{};
        const uint32_t expansion_ctx = ++next_syntax_context_;
        Transcribe(arm.body, env, expansion_ctx, entry->source, expanded_tokens);
        expanded_tokens.push_back(Token{K::kEof, Span(call->span.end, call->span.end)});
        const auto* prev_scope = active_macro_scope_;
        active_macro_scope_ = callee_scope;
        depth_++;
        TreeBuilder parser(tree_, options_, expanded_tokens);
        call->expanded = parser.ParseExpandedTokens();
        if (call->expanded != nullptr) {
          Walk(call->expanded);
          StampExpansionSpan(call->expanded, call->span);
        }

        depth_--;
        active_macro_scope_ = prev_scope;
        auto& diags = tree_.GetDiagnostics().mutable_data();
        for (size_t d_idx = diag_start; d_idx < diags.size(); ++d_idx)
          diags[d_idx].WithLabel(call->span, "in this expansion of " + call->name.text + "!");

        return;
      }
    }

    tree_.GetDiagnostics().Error(DiagnosticCodes::kUnexpectedToken, call->span,
                                 "no arm of macro " + call->name.text + " matched the provided arguments",
                                 "macro invocation failed to match");
  }

 public:
  Expander(SyntaxTree& tree, const ImportedTrees& imports, const ParseOptions& options) :
    tree_(tree),
    imports_(imports),
    options_(options) {}

  void Run() {
    auto* mod = const_cast<Module*>(tree_.GetRoot());
    if (mod == nullptr)
      return;

    for (const auto& [alias, imp_tree] : imports_) {
      if (imp_tree == nullptr || imp_tree->GetRoot() == nullptr)
        continue;

      auto& table = imported_macros_[alias];
      for (const auto* item : imp_tree->GetRoot()->items) {
        if (const auto* macro = item->As<MacroDecl>())
          table[macro->name.text] = MacroEntry{macro, &imp_tree->GetSource()};
      }
    }

    for (const auto* item : mod->items) {
      if (const auto* macro = item->As<MacroDecl>())
        local_macros_[macro->name.text] = MacroEntry{macro, &tree_.GetSource()};
    }

    if (local_macros_.empty() && imported_macros_.empty())
      return;

    active_macro_scope_ = &local_macros_;
    Walk(mod);
  }

  void Walk(Node* node) {
    if (node == nullptr)
      return;

    if (auto* call = node->As<MacroCall>()) {
      ExpandCall(call);
      return;
    }

    node->ForEachChild([&](const Node* child) {
      Walk(const_cast<Node*>(child));
    });
  }
};
}  // namespace

void ExpandMacros(SyntaxTree& tree, const ParseOptions& options) {
  static const ImportedTrees kEmptyImports{};
  Expander(tree, kEmptyImports, options).Run();
}

void ExpandMacros(SyntaxTree& tree, const ImportedTrees& imports, const ParseOptions& options) {
  Expander(tree, imports, options).Run();
}
}  // namespace kura::cst
