#ifndef KURA_EXPR_BUILDER_H
#define KURA_EXPR_BUILDER_H

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/cst/parser.h"
#include "compiler/frontend/expr/benchmark_builder.h"
#include "compiler/frontend/expr/builtins.h"
#include "compiler/frontend/expr/c_decl.h"
#include "compiler/frontend/expr/call_specializer.h"
#include "compiler/frontend/expr/concept_resolver.h"
#include "compiler/frontend/expr/constant_folder.h"
#include "compiler/frontend/expr/expr.h"
#include "compiler/frontend/expr/ghost.h"
#include "compiler/frontend/expr/module_builder.h"
#include "compiler/frontend/expr/record_spec.h"
#include "compiler/frontend/expr/set_rule_tracker.h"
#include "compiler/frontend/expr/test_builder.h"
#include "compiler/frontend/expr/type_refiner.h"
#include "compiler/frontend/expr/unused_tracker.h"
#include "compiler/frontend/expr/witness.h"
#include "compiler/frontend/expr/witness_eval.h"
#include "heap/color_storage.h"
#include "runtime/c_import.h"
#include "runtime/c_type.h"
#include "runtime/function.h"
#include "runtime/local_scope.h"
#include "runtime/object.h"
#include "runtime/property.h"

namespace kura::expr {
static inline auto IsCastTargetName(std::string_view name) -> bool {
  return name == "String" || name == "Int" || name == "Float" || name == "Bool";
}

struct ScopedSymbol {
  std::string name;
  uint32_t syntax_context = 0;

  auto operator==(const ScopedSymbol& other) const -> bool {
    return syntax_context == other.syntax_context && name == other.name;
  }
};

struct ScopedSymbolHash {
  auto operator()(const ScopedSymbol& s) const noexcept -> size_t {
    const size_t h1 = std::hash<std::string>{}(s.name);
    const size_t h2 = std::hash<uint32_t>{}(s.syntax_context);
    return h1 ^ (h2 + 0x9e3779b9 + (h1 << 6) + (h1 >> 2));
  }
};

class BuildError : public std::runtime_error {
 private:
  size_t line_;
  size_t column_;
  Span span_;
  // The file the problem is in, when it is not the one being compiled: a module that file imports.
  std::string file_{};

 public:
  BuildError(const size_t line, const size_t column, const std::string& message, const Span& span = {}) :
    std::runtime_error(message),
    line_(line),
    column_(column),
    span_(span) {}
  ~BuildError() override = default;

  auto GetLine() const -> size_t {
    return line_;
  }

  auto GetColumn() const -> size_t {
    return column_;
  }

  auto GetFile() const -> const std::string& {
    return file_;
  }

  void SetFile(std::string file) {
    file_ = std::move(file);
  }

  // Where in the source the problem is, for tools that want to underline it.
  auto GetSpan() const -> const Span& {
    return span_;
  }

  auto ToString() const -> std::string {
    return std::to_string(line_) + ":" + std::to_string(column_) + ": " + what();
  }
};

// Turns the v1 syntax tree into Expr nodes. This is where names are resolved,
// C headers are imported and the semantic rules of the language are checked;
// the syntax tree itself knows none of that.
class ExprBuilder {
  friend class LocalsScope;
  friend class ExpansionScope;
  friend class ModuleBuilder;
  friend class GhostTracker;
  friend class TestBuilder;
  friend class ConceptResolver;
  friend class ComptimeWitnessEvaluator;
  friend class SetRuleTracker;
  friend class CallSpecializer;
  friend class LawSampleGenerator;
  friend class BenchmarkBuilder;
  friend class BenchmarkScope;
  friend class TypeRefiner;
  friend class CallSpecializer;

 private:
  ModuleBuilder* owner_;
  const cst::SyntaxTree& tree_;
  LocalScope* module_scope_ = nullptr;
  UnusedTracker unused_tracker_{};
  GhostTracker ghost_{};
  ConceptResolver concept_resolver_;
  ComptimeWitnessEvaluator witness_eval_;
  ConstantFolder constant_folder_;
  SetRuleTracker set_rule_tracker_;
  CallSpecializer call_specializer_;
  TypeRefiner type_refiner_;
  std::unordered_map<std::string, RecordSpec> records_{};
  std::unordered_map<const LocalVariable*, std::string> local_record_types_{};
  const RecordSpec* expected_record_spec_ = nullptr;
  std::unordered_set<std::string> external_sealed_types_{};
  std::unordered_set<std::string> function_names_{};
  std::unordered_set<std::string> use_aliases_{};
  std::unordered_map<std::string, std::shared_ptr<CHeader>> headers_{};
  std::unordered_set<std::string> imported_{};
  std::unordered_set<std::string> pure_headers_{};
  std::unordered_set<std::string> builtins_{};
  std::unordered_map<std::string, std::unordered_set<std::string>> pure_names_{};
  std::unordered_set<std::string> active_type_params_{};
  uint32_t witness_lift_count_ = 0;
  std::unordered_map<std::string, Concept> concepts_{};
  std::unordered_map<std::string, Witness> witnesses_{};
  std::unordered_map<std::string, GenericFn> generic_functions_{};
  std::unordered_map<std::string, Function*> specializations_{};
  Module* module_ = nullptr;
  std::vector<std::string> pipe_locals_{};
  LocalVariable* narrowed_local_ = nullptr;
  std::function<Expr*()> narrowed_again_{};
  std::unordered_map<const cst::Node*, std::string> placeholder_names_{};
  const cst::Call* partial_ = nullptr;
  std::string_view current_function_name_{};
  uint32_t pipe_count_ = 0;
  bool include_tests_ = false;
  bool include_benchmarks_ = false;
  TestBuilder test_builder_;
  BenchmarkBuilder benchmark_builder_;
  std::vector<PendingLawCheck> pending_law_checks_{};
  Span active_expansion_span_{};
  std::string active_macro_name_{};
  std::unordered_map<const LocalVariable*, std::string>
      local_soa_types_{};  // local -> qualified element RecordSpec name
  const RecordSpec* expected_soa_spec_ = nullptr;
  std::unordered_map<std::string, std::string> soa_aliases_{};  // e.g. "MyRecordSoA" -> "MyRecord"
  std::unordered_set<const LocalVariable*> scoped_locals_{};

  static inline auto ScopedName(const cst::Name& rhs) -> std::string {
    if (rhs.syntax_context == 0)
      return rhs.text;

    return std::format("%m{}.{}", rhs.syntax_context, rhs.text);
  }

  struct FlagScope {
    bool& flag;
    bool saved;

    FlagScope(bool& f, const bool value) :
      flag(f),
      saved(f) {
      flag = value;
    }
    FlagScope(FlagScope&&) = delete;
    FlagScope(const FlagScope&) = delete;
    ~FlagScope() {
      flag = saved;
    }

    auto operator=(FlagScope&&) -> FlagScope& = delete;
    auto operator=(const FlagScope&) -> FlagScope& = delete;
  };

  void MarkSymbolRead(const LocalVariable* local);
  void EmitUnusedWarning(const TrackedSymbol& sym);

  auto ResolveSoaRecordSpec(const cst::Node* type_node) const -> const RecordSpec*;
  auto BuildRecordFromValues(const cst::Node* where, const RecordSpec* spec,
                             const std::unordered_map<std::string, Expr*>& provided) -> Expr*;

  std::unordered_set<std::string> distinct_types_{};
  std::unordered_map<std::string, const cst::FnDecl*> fn_decls_{};

  auto SubstituteTypeParams(TypeExpr* type, const std::unordered_map<std::string, TypeExpr*>& sub) -> TypeExpr*;
  void EmitLawAssertions(const cst::LawDecl* law, const std::vector<ExprList>& param_samples, size_t idx,
                         const cst::Position& pos, Expr* msg, ExprList& out_body);
  auto ResolveCommandName(const cst::Node* type_node) const -> std::optional<std::string>;

  struct FnContractSpec {
    const cst::Node* decl = nullptr;
    const std::vector<cst::Node*>* params = nullptr;
    const std::vector<cst::ContractClause*>* contracts = nullptr;
  };

  std::unordered_map<std::string, FnContractSpec> fn_contracts_{};
  std::unordered_map<std::string, CommandSpec> commands_{};
  std::unordered_map<std::string, CommandOpSpec> command_ops_{};

  struct EffectScope {
    bool is_co = false;
    bool in_defer = false;
    bool has_explicit_uses = false;
    std::unordered_set<std::string> allowed_cmds{};   // From `uses Timer, AssetLoader`
    std::unordered_set<std::string> observed_cmds{};  // Collected during Build()
  };
  std::vector<EffectScope> effect_scopes_{};
  std::unordered_map<std::string, std::unordered_set<std::string>> fn_used_cmds_{};
  std::unordered_map<std::string, std::vector<WithExpr::CommandHandler>> handlers_{};
  bool in_with_arm_ = false;
  bool saw_resume_in_arm_ = false;

  const Witness* active_refined_witness_ = nullptr;
  const WithExpr::CommandHandler* active_refined_handler_ = nullptr;

  struct StreamEndpoint {
    enum Kind {
      kChannel,
      kBlackhole,
      kJoin,
      kMerge,
      kCallable,
    };

    Kind kind;
    Expr* expr = nullptr;
    const cst::Node* node = nullptr;
    std::vector<StreamEndpoint> children{};
  };

  inline auto PushEffectScope(EffectScope rhs) {
    effect_scopes_.push_back(std::move(rhs));
  }

  inline auto PopEffectScope() {
    effect_scopes_.pop_back();
  }

  module::Module* graph_module_ = nullptr;
  ModuleBuildContext* context_ = nullptr;
  // What to put in front of what this file declares: `inv.` for a module imported as `inv`, nothing for the
  // program's own file.
  std::string prefix_{};
  ModuleInfo own_info_{};
  ModuleInfo* info_ = &own_info_;
  // the modules this file imported, by the name it gave them
  std::unordered_map<std::string, ModuleInfo*> module_aliases_{};
  // the imports that are mounted: each is a copy of its own, with its own state and messages
  std::unordered_set<std::string> mounted_aliases_{};

  auto Qualify(const std::string& name) const -> std::string {
    return prefix_ + name;
  }

  auto FindModuleAlias(const std::string rhs) -> ModuleInfo* {
    const auto pos = module_aliases_.find(rhs);
    if (pos == module_aliases_.end())
      return nullptr;
    return pos->second;
  }

  inline auto FindModuleAlias(const cst::Name& rhs) -> ModuleInfo* {
    return FindModuleAlias(rhs.text);
  }

  // `State` in a module imported as `inv` is the program's `inv.State`, if the module declares a type by that
  // name; a name it doesn't declare (`Int`, a type parameter) is left as it is.
  auto QualifyType(const std::string& name) const -> std::string;
  // The same for `Reset`, `Add(1)`: a variant the module declares is its own, anything else (`Some`) is not.
  auto QualifyVariant(const std::string& name) const -> std::string;

  // Fills `info_` from the declarations of this file, before anything is built.
  void CollectDeclaredNames();
  auto BuildItems() -> void;
  // `use "x.kui" as alias`: builds that module (once), and makes `alias.name` mean what it declares.
  void ImportModule(const cst::UseDecl* ctx, const std::string& alias);
  // `inv.update`, `inv.start`: a function or constant of an imported module
  auto ResolveModuleMember(const cst::Node* where, const ModuleInfo& info, const std::string& member) -> Expr*;
  auto LoadExactName(const cst::Node* where, const std::string& name) -> Expr*;
  auto LoadNameUnnarrowed(const cst::Node* where, const std::string& name) -> Expr*;
  void BuildTypeArms(MatchExpr* expr, const cst::MatchArm* arm, const cst::TypePattern* type, LocalVariable* subject);
  // while building an arm of a type pattern: the subject, and how to make it again as the variant that matched

  auto BuildGiven(const cst::GivenExpr* ctx) -> Expr*;
  auto BuildResume(const cst::Call* ctx, ExprList args) -> ResumeExpr*;
  void BuildCmdDecl(const cst::CmdDecl* decl);
  auto ResolveBuiltin(const Span& where, const std::string& name) -> Expr*;

  auto IsCommandTypeNode(const cst::Node* type_node) const -> bool;
  auto BuildCommandHandlerFromRecord(const cst::Node* where, const std::string& qcmd, const cst::RecordLit* rec)
      -> WithExpr::CommandHandler;
  auto EvalComptimeHandler(const cst::Node* expr_node, const cst::Node* expected_type,
                           const cst::Node* inline_record = nullptr) -> std::vector<WithExpr::CommandHandler>;

  auto BuildImplies(const cst::Binary* binary) -> Expr*;
  auto BuildContractCheck(const cst::ContractClause* clause, bool is_ensures, const std::string& result_local = {})
      -> Expr*;
  void CheckCallSiteContracts(const cst::Node* call_site, const std::string& qualified_fn_name, const ExprList& args);

  auto HasConceptParamsOrGenerics(const cst::FnDecl* fn) const -> bool;

  [[noreturn]] void Error(const Span& where, const std::string& message) const;
  [[noreturn]] void Error(const cst::Node* where, const std::string& message) const;

  void Warn(const Span& where, const std::string& message) const;

  auto TryBuildScopedBinding(const cst::Binding* binding, std::vector<DeferExpr*>& deferred)
      -> std::optional<StoreLocalExpr*>;
  auto ResolveScopedCloserCall(const cst::Node* where, const cst::Node* inner_type_node, LocalVariable* target_local)
      -> Expr*;

  // An Int (`10`) or a Float (`10.0`).
  auto NumberLiteral(const Span& where, const std::string& text, const bool negate) const -> Object*;
  // Syntax that parses (it is part of v1) but that the Expr IR cannot represent yet.
  // Nothing in the core language is left in this state; it is only used for the
  // remaining unspecified corners (see the callers).
  [[noreturn]] void Unsupported(const cst::Node* where, const std::string& what) const;

  auto Build(const cst::Node* node) -> Expr*;
  auto BuildSeq(const cst::Node* node) -> SeqExpr*;
  auto BuildBlock(const cst::Block* block) -> SeqExpr*;
  auto BuildStringTemplate(const cst::StringTemplate* ctx) -> Expr*;

  auto IsSealedConceptNode(const cst::Node* type_node) const -> bool;
  auto IsExternalSealedTypeNode(const cst::Node* type_node) const -> bool;
  auto CheckCommandRefinements(const cst::Node* where, const CommandSpec& spec, const WithExpr::CommandHandler& handler)
      -> ExprList;
  auto LoadLocal(LocalVariable* rhs) -> Expr*;

  // The properties the rules in force give the View, for the root of `view`'s body: the innermost, latest wins.
  auto ViewRuleProperties() -> NodeExpr::PropertyList;
  auto BuildBindings(const cst::Binding* binding, std::vector<DeferExpr*>* deferred = nullptr)
      -> std::vector<StoreLocalExpr*>;
  auto BuildBinding(const cst::Binding* binding) -> StoreLocalExpr*;
  auto BuildDirectives(const std::vector<cst::Directive*>& directives) -> DirectiveList;
  auto BuildType(const cst::Node* node) -> TypeExpr*;
  auto BuildTypeDecl(const cst::TypeDecl* decl) -> TypeDecl*;
  auto BuildUseDecl(const cst::UseDecl* decl) -> UseDecl*;
  auto BuildMacroCall(const cst::MacroCall* call) -> Expr*;
  auto BuildDefer(const cst::Defer* defer, ExprList& setup) -> DeferExpr*;
  auto BuildCSignature(const cst::ExternDecl* decl, const std::string& name) -> CSignature*;
  auto ToCType(const cst::Node* where, TypeExpr* type, const bool is_result, const std::string& what) -> CType;
  auto ResolveImport(const cst::Node* where, const std::string& alias, const std::string& member) -> Expr*;
  auto BuildUnit(const cst::UnitLit* unit, const bool negate) const -> Object*;
  auto BuildCall(Expr* target, ExprList args, const cst::Node* call_site = nullptr) -> Expr*;

  auto BuildStreamPipe(const cst::StreamPipe* pipe) -> Expr*;
  auto BuildPipeFork(const cst::PipeFork* fork) -> Expr*;
  auto BuildChannelJoin(const cst::ChannelJoin* join) -> Expr*;
  auto BuildChannelMerge(const cst::ChannelMerge* merge) -> Expr*;
  auto BuildBlackholeSink(const cst::BlackholeSink* sink) -> Expr*;
  auto ApplyPipeMode(Expr* lhs, const PipeMode mode, const Span& where, const std::function<Expr*(Expr*)>& apply)
      -> Expr*;
  auto BuildStreamTarget(const cst::Node* target_node, const Span& where, bool& is_auto_lifted) -> Expr*;
  auto BuildPipe(const cst::Pipe* pipe) -> Expr*;
  auto BuildStagedPipe(const cst::Pipe* pipe) -> Expr*;
  // `value |> callee(args)`: the call with the value in front of the arguments
  auto PipeInto(Expr* value, const cst::Node* callee, const std::vector<cst::Node*>& args) -> Expr*;
  // The stage of a pipe or of a composition applied to a value: `add(_, 1)`, `add(1)`, or a function.
  auto ApplyStage(Expr* value, const cst::Node* stage, const Span& where) -> Expr*;
  auto BuildStageWith(Expr* value, const cst::Node* stage, const Span& where) -> Expr*;
  // `add(_, 10)` is a function of the missing arguments; `f >> g` and `f << g` are functions of one
  auto BuildPartial(const cst::Call* call) -> Expr*;
  auto BuildCompose(const cst::Binary* binary) -> Expr*;
  auto BuildWhen(const cst::WhenExpr* when) -> Expr*;
  // A string among the children of an element is `#text("...")`.
  auto BuildImplicitText(const cst::Node* value) -> Expr*;
  // `a ?? b`, `x is pattern`: matches on a value that is computed once
  auto BuildCoalesce(const cst::Binary* binary) -> Expr*;
  auto BuildIs(const cst::IsExpr* is) -> Expr*;
  auto BuildIndex(const cst::Index* index) -> Expr*;
  // `a?.[i]` and `a?.(args)`: None when `a` is, otherwise the access or call on `a` without its None. The
  // index or the arguments are only evaluated when `a` isn't None.
  auto BuildOptionalChain(const cst::Node* object, const cst::Node* where,
                          const std::function<Expr*(Expr* object)>& build) -> Expr*;
  void Destructure(const cst::Node* pattern, const std::string& source, std::vector<StoreLocalExpr*>& out);
  auto BuildRecordUpdate(const cst::RecordUpdate* update) -> Expr*;
  auto BuildUpdateLevel(const cst::Node* base, const std::vector<std::string>& prefix,
                        const std::vector<const cst::UpdateEntry*>& entries) -> Expr*;
  auto BuildPipeBack(const cst::PipeBack* back) -> Expr*;
  auto BuildPipedStage(const cst::Node* value, const cst::Node* stage, const Span& where) -> Expr*;
  void BuildStaticAssert(const cst::StaticAssert* assertion);

  auto BuildErrorCoalesce(const cst::ErrorCoalesce* node) -> Expr*;
  auto BuildPropagateError(const cst::PropagateError* node) -> Expr*;
  auto BuildPattern(const cst::Node* node) -> PatternExpr*;
  auto BuildLiteralPattern(const cst::LiteralPattern* pattern) -> PatternExpr*;
  auto BuildArgs(const std::vector<cst::Node*>& args) -> ExprList;
  auto BuildMember(const cst::Member* member) -> Expr*;
  auto BuildCallExpr(const cst::Call* call) -> Expr*;
  auto BuildMatch(const cst::MatchExpr* match) -> Expr*;
  auto BuildFor(const cst::ForExpr* loop) -> Expr*;
  auto BuildIf(const cst::IfExpr* node) -> Expr*;
  auto BuildTodo(const cst::TodoExpr* rhs) -> Expr*;
  auto BuildLambda(const cst::Lambda* lambda) -> Expr*;
  auto BuildRecord(const cst::RecordLit* record) -> Expr*;
  auto BuildUi(const cst::UiElement* element) -> Expr*;
  auto BuildUiChildren(NodeExpr* node, const cst::UiElement* element) -> void;
  auto BuildBinary(const cst::Binary* binary) -> Expr*;
  auto LoadName(const cst::Node* where, const std::string& name) -> Expr*;
  auto ToSeq(Expr* expr) -> SeqExpr*;
  auto BuildSelect(const cst::Select* rhs) -> SelectExpr*;
  auto BuildSend(const cst::ChannelSend* rhs) -> SendExpr*;
  auto BuildRecv(const cst::ChannelRecv* rhs) -> RecvExpr*;

  void CheckCanSuspendChannel(const cst::Node* where, std::string_view what) const;

  // `let x = ...` / `x = ...`. Redefinition inside the same block reuses the
  // local; redefinition from a nested block shadows it for that block only.
  auto DeclareLocal(const Span& where, const std::string& name) -> LocalVariable*;
  auto CreateLocal(const Span& where, const std::string& name) -> LocalVariable*;

  auto ResolveRecordSpec(const cst::Node* type_node) const -> const RecordSpec*;
  auto BuildRecordWithSpec(const cst::RecordLit* ctx, const RecordSpec* spec) -> Expr*;
  auto NormalizeCallArgs(const cst::Call* ctx, const std::string& callee, const std::vector<cst::Node*>& params)
      -> ExprList;

  // The text of a node, as it was written.
  auto TextOf(const cst::Node* node) const -> std::string {
    // Nodes `mount` makes have the span of the `mount`, so what they say is in the node, not in the text.
    if (const auto* ref = node->As<cst::VarRef>())
      return ref->name.text;
    if (const auto* ref = node->As<cst::VariantRef>())
      return ref->name.text;
    return std::string(tree_.GetText(node));
  }

  inline auto Literal(Object* rhs) -> Expr* {
    return LiteralExpr::New(rhs);
  }

  inline auto InTest() const -> bool {
    return test_builder_.InTest();
  }

  auto BuildModule() -> Module*;

 public:
  ExprBuilder(ModuleBuilder* owner, const cst::SyntaxTree& tree) :
    owner_(owner),
    tree_(tree),
    test_builder_(this),
    benchmark_builder_(this),
    concept_resolver_(this),
    witness_eval_(this),
    constant_folder_(this),
    set_rule_tracker_(this),
    call_specializer_(this),
    type_refiner_(this) {
    for (const auto& s : BuiltinCommandSpecs()) {
      commands_.insert({s.name, s});
      command_ops_.insert_range(s.ops);
    }
  }
  ~ExprBuilder() = default;

  auto GetOwner() const -> ModuleBuilder* {
    return owner_;
  }

  inline auto GetScope() const -> LocalScope* {
    return GetOwner()->GetScope();
  }

  // Builds the whole module. Throws BuildError.
  auto operator()() -> Module* {
    return BuildModule();
  }
};

class ExpansionScope {
 private:
  ExprBuilder* owner_;
  Span prev_span_;
  std::string prev_name_;

 public:
  ExpansionScope(ExprBuilder* owner, const Span& call_span, std::string macro_name) :
    owner_(owner),
    prev_span_(owner->active_expansion_span_),
    prev_name_(std::move(owner->active_macro_name_)) {
    if (call_span.begin != 0 || call_span.end != 0) {
      owner_->active_expansion_span_ = call_span;
      owner_->active_macro_name_ = std::move(macro_name);
    }
  }

  ~ExpansionScope() {
    owner_->active_expansion_span_ = prev_span_;
    owner_->active_macro_name_ = std::move(prev_name_);
  }
};
}  // namespace kura::expr

#endif  // KURA_EXPR_BUILDER_H
