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
#include "compiler/frontend/expr/builtins.h"
#include "compiler/frontend/expr/c_decl.h"
#include "compiler/frontend/expr/expr.h"
#include "compiler/frontend/expr/ghost.h"
#include "compiler/frontend/expr/test_builder.h"
#include "compiler/frontend/expr/unused_tracker.h"
#include "compiler/frontend/expr/witness.h"
#include "heap/color_storage.h"
#include "runtime/c_import.h"
#include "runtime/c_type.h"
#include "runtime/function.h"
#include "runtime/local_scope.h"
#include "runtime/object.h"
#include "runtime/property.h"

namespace kura {
struct Module;
class Parser;
}  // namespace kura

namespace kura::module {
class Module;
}  // namespace kura::module

namespace kura::expr {
// Raised when the syntax tree is well formed but cannot be turned into an Expr
// tree: either the program is wrong (undefined name, ...) or it uses syntax the
// Expr IR has no node for yet (see `Unsupported`).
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

  // One based, like a compiler prints it.
  auto GetLine() const -> size_t {
    return line_;
  }

  // Zero based, like it always was.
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

struct ModuleInfo {
  std::string prefix{};  // `inv.`, or nothing for the program's own file
  std::unordered_set<std::string> functions{};
  std::unordered_set<std::string> bindings{};
  std::unordered_set<std::string> types{};
  std::unordered_set<std::string> variants{};

  std::unordered_set<std::string> pub_functions{};
  std::unordered_set<std::string> pub_bindings{};
  std::unordered_set<std::string> pub_types{};
  std::unordered_set<std::string> pub_variants{};
  std::unordered_set<std::string> pub_commands{};
  std::unordered_set<std::string> pub_concepts{};
  std::unordered_set<std::string> pub_witnesses{};
  std::unordered_set<std::string> pub_handlers{};

  std::unordered_set<std::string> sealed_types{};

  std::unordered_map<std::string, std::vector<std::string>> type_variants{};
  std::unordered_map<std::string, std::vector<WithExpr::CommandHandler>> handlers{};
  std::unordered_map<std::string, CommandSpec> commands{};
  std::unordered_map<std::string, Concept> concepts{};
  std::unordered_map<std::string, Witness> witnesses{};

  std::unordered_set<std::string> ghost_functions{};
  std::unordered_set<std::string> ghost_bindings{};
  std::unordered_set<std::string> ghost_types{};
  std::unordered_map<std::string, std::unordered_set<std::string>> ghost_record_fields{};
};

// Shared by the builders of the modules of one program: each module is built once, however many modules
// import it, and keeps the prefix it was first imported under.
struct ModuleBuildContext {
  std::unordered_map<std::string, std::unique_ptr<ModuleInfo>> infos{};
  std::set<std::filesystem::path> header_paths{};

  auto GetImportedHeaders() const -> const std::set<std::filesystem::path>& {
    return header_paths;
  }
};

class ExprBuilder;
class ModuleBuilder {
  friend class kura::Parser;
  friend class ExprBuilder;
  DEFINE_NON_COPYABLE_TYPE(ModuleBuilder);

 private:
  bool include_tests_ = false;
  bool include_benchmarks_ = false;
  LocalScope* scope_;

  inline auto PushScope() -> LocalScope* {
    const auto new_scope = LocalScope::New(scope_);
    scope_ = new_scope;
    return new_scope;
  }

  inline auto PopScope() -> LocalScope* {
    if (scope_->IsRoot())
      return nullptr;
    const auto old_scope = scope_;
    scope_ = old_scope->GetParent();
    return old_scope;
  }

 public:
  explicit ModuleBuilder(LocalScope* scope, const bool include_tests = false, const bool include_benchmarks = false) :
    scope_(scope),
    include_tests_(include_tests),
    include_benchmarks_(include_benchmarks) {}
  ~ModuleBuilder() = default;

  auto GetScope() const -> LocalScope* {
    return scope_;
  }

  void SetIncludeTests(const bool rhs) {
    include_tests_ = rhs;
  }

  auto ShouldIncludeTests() const -> bool {
    return include_tests_;
  }

  // `tree` must be valid (no syntax errors). Throws BuildError.
  auto Build(const cst::SyntaxTree& tree) -> Module*;

  // A program of several files: `root` and the modules it imports, loaded and checked (see frontend/module).
  // Everything is built into one Module, the imported modules' names under the names they were imported as.
  auto Build(module::Module& root, ModuleBuildContext* ctx) -> Module*;

  auto operator()(const cst::SyntaxTree& tree) -> Module* {
    return Build(tree);
  }
};

// Turns the v1 syntax tree into Expr nodes. This is where names are resolved,
// C headers are imported and the semantic rules of the language are checked;
// the syntax tree itself knows none of that.
class ExprBuilder {
  friend class ModuleBuilder;
  friend class GhostTracker;
  friend class TestBuilder;

 protected:
  class LocalsScope {
   private:
    ModuleBuilder* owner_;
    ExprBuilder* builder_ = nullptr;

    inline auto scope() -> UnusedTracker::ScopeTracked& {
      return builder_->unused_tracker_.GetScopeTracked();
    }

    inline auto symbols() -> UnusedTracker::TrackedSymbols& {
      return builder_->unused_tracker_.GetTrackedSymbols();
    }

   public:
    explicit LocalsScope(ModuleBuilder* owner, ExprBuilder* builder = nullptr) :
      owner_(owner),
      builder_(builder) {
      GetOwner()->PushScope();
      if (builder_)
        scope().emplace_back();
    }
    ~LocalsScope() {
      if (builder_ && !scope().empty()) {
        for (const auto* local : scope().back()) {
          if (const auto it = symbols().find(local); it != symbols().end()) {
            if (it->second.read_count == 0 && !it->second.is_ghost)
              builder_->EmitUnusedWarning(it->second);
            symbols().erase(it);
          }
        }
        scope().pop_back();
      }
      GetOwner()->PopScope();
    }

    auto GetOwner() const -> ModuleBuilder* {
      return owner_;
    }
  };

  struct GenericFn {
    const cst::FnDecl* decl = nullptr;
    std::vector<size_t> concept_param_indices{};
    std::vector<std::string> param_concept_names{};
  };

 private:
  ModuleBuilder* owner_;
  const cst::SyntaxTree& tree_;
  LocalScope* module_scope_ = nullptr;
  UnusedTracker unused_tracker_{};
  GhostTracker ghost_{};
  std::unordered_set<std::string> external_sealed_types_{};
  std::unordered_set<std::string> function_names_{};
  std::unordered_set<std::string> use_aliases_{};
  std::unordered_map<std::string, std::shared_ptr<CHeader>> headers_{};
  std::unordered_set<std::string> imported_{};
  std::unordered_set<std::string> pure_headers_{};
  std::unordered_set<std::string> builtins_{};
  std::unordered_map<std::string, std::unordered_set<std::string>> pure_names_{};
  std::unordered_map<std::string, Concept> concepts_{};
  std::unordered_map<std::string, Witness> witnesses_{};
  std::unordered_map<std::string, GenericFn> generic_functions_{};
  std::unordered_map<std::string, Function*> specializations_{};
  std::unordered_set<std::string> active_type_params_{};
  uint32_t witness_lift_count_ = 0;
  Module* module_ = nullptr;
  // The locals that hold the value of each enclosing `x |> stage-with-_`, innermost last. A `_` reads the
  // innermost one.
  std::vector<std::string> pipe_locals_{};
  // The parameter that stands for each `_` of a partial application being built.
  std::unordered_map<const cst::Node*, std::string> placeholder_names_{};
  // The call whose placeholders are being turned into parameters.
  const cst::Call* partial_ = nullptr;
  std::string_view current_function_name_{};
  uint32_t pipe_count_ = 0;
  bool include_tests_ = false;
  bool include_benchmarks_ = false;
  bool in_benchmark_ = false;
  bool saw_benchmark_loop_ = false;
  LocalVariable* active_benchmark_state_ = nullptr;
  uint32_t active_benchmark_flags_ = 0;
  uint32_t num_benchmarks_ = 0;
  TestBuilder test_builder_;
  std::vector<PendingLawCheck> pending_law_checks_{};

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

  struct RefinedType {
    std::string name{};
    bool is_distinct = false;
    const cst::Node* base_type_node = nullptr;
    std::vector<const cst::Node*> predicates{};
  };

  std::unordered_map<std::string, RefinedType> refined_types_{};
  std::unordered_set<std::string> distinct_types_{};
  std::unordered_map<std::string, const cst::FnDecl*> fn_decls_{};

  auto EnforceRefinement(const cst::Node* where, const cst::Node* type_node, Expr* value_expr) -> Expr*;
  auto EnforceRefinementByName(const cst::Node* where, const std::string& qualified_type_name, Expr* value_expr)
      -> Expr*;

  auto SubstituteTypeParams(TypeExpr* type, const std::unordered_map<std::string, TypeExpr*>& sub) -> TypeExpr*;
  auto GenerateLawSamples(TypeExpr* type, int depth = 0) -> ExprList;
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
  LocalVariable* narrowed_local_ = nullptr;
  std::function<Expr*()> narrowed_again_{};

  auto BuildGiven(const cst::GivenExpr* ctx) -> Expr*;
  auto BuildResume(const cst::Call* ctx, ExprList args) -> ResumeExpr*;
  void BuildCmdDecl(const cst::CmdDecl* decl);
  auto BuildBenchmarkBuiltin(const cst::Node* where, const std::string& name, ExprList args) -> Expr*;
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

  auto IsConceptTypeNode(const cst::Node* type_node) const -> bool;
  auto ResolveConceptMethods(const cst::Node* type_node, std::vector<std::pair<std::string, const cst::Node*>>& out,
                             std::vector<const cst::LawDecl*>& out_laws) -> bool;
  void BuildConceptDecl(const cst::ConceptDecl* decl);
  auto LiftWitnessCallable(const cst::Node* expr_node, const std::string& hint_name) -> Function*;
  auto EvalComptimeWitness(const cst::Node* expr_node, const cst::Node* expected_type, const std::string& hint_name)
      -> Witness;
  auto HasConceptParamsOrGenerics(const cst::FnDecl* fn) const -> bool;
  auto SpecializeGenericCall(const cst::Node* call_site, const std::string& fn_name,
                             const std::vector<cst::Node*>& raw_args, Expr* first_piped_arg = nullptr) -> Expr*;
  auto HasConceptParamsOrGenerics(const cst::FnDecl* fn) -> bool;

  [[noreturn]] void Error(const Span& where, const std::string& message) const;
  [[noreturn]] void Error(const cst::Node* where, const std::string& message) const;

  void Warn(const Span& where, const std::string& message) const;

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

  const Witness* active_refined_witness_ = nullptr;
  const WithExpr::CommandHandler* active_refined_handler_ = nullptr;

  auto IsSealedConceptNode(const cst::Node* type_node) const -> bool;
  auto IsExternalSealedTypeNode(const cst::Node* type_node) const -> bool;
  auto CheckConceptRefinements(const cst::Node* where, const cst::Node* concept_type_node, const Witness& witness)
      -> void;
  auto CheckCommandRefinements(const cst::Node* where, const CommandSpec& spec, const WithExpr::CommandHandler& handler)
      -> ExprList;
  auto LoadLocal(LocalVariable* rhs) -> Expr*;

  // A `set` rule gives the elements of a kind below it defaults for properties they don't set themselves. It is
  // in force for the rest of the block, element, function or file it is written in, and for what is inside that.
  // Its values are built where it is written, so what names mean in them is what it means there.
  using SetEntry = SetRuleEntry;
  using SetEntries = SetRuleEntries;
  // the rules in force, outermost first; the entries of one are in the order written, the last of them winning
  std::vector<SetEntries> set_scopes_{};

  class SetScope {
   private:
    ExprBuilder* owner_;

   public:
    explicit SetScope(ExprBuilder* owner) :
      owner_(owner) {
      owner_->set_scopes_.emplace_back();
    }
    ~SetScope() {
      owner_->set_scopes_.pop_back();
    }
  };

  // every rule in force, outermost first: what a call carries into the helper it calls
  auto ActiveSetRules() const -> SetEntries;
  auto BuildSetRule(const cst::SetRule* rule) -> SetEntries;
  void AddSetRule(const cst::SetRule* rule);
  // `set view(...)` says how the view looks, and the view is not written anywhere, so it can be set only where it
  // is for the whole of it: the top level of a file, and before the body of `view`.
  void RejectViewRules(const cst::SetRule* rule, const std::string& where);
  // The properties the rules in force give the View, for the root of `view`'s body: the innermost, latest wins.
  auto ViewRuleProperties() -> NodeExpr::PropertyList;
  auto BuildBinding(const cst::Binding* binding) -> StoreLocalExpr*;
  auto BuildDirectives(const std::vector<cst::Directive*>& directives) -> DirectiveList;
  auto BuildType(const cst::Node* node) -> TypeExpr*;
  auto BuildTypeDecl(const cst::TypeDecl* decl) -> TypeDecl*;
  auto BuildUseDecl(const cst::UseDecl* decl) -> UseDecl*;
  auto BuildDefer(const cst::Defer* defer, ExprList& setup) -> DeferExpr*;
  auto BuildCSignature(const cst::ExternDecl* decl, const std::string& name) -> CSignature*;
  auto ToCType(const cst::Node* where, TypeExpr* type, const bool is_result, const std::string& what) -> CType;
  auto ResolveImport(const cst::Node* where, const std::string& alias, const std::string& member) -> Expr*;
  auto BuildUnit(const cst::UnitLit* unit, const bool negate) const -> Object*;
  auto BuildCall(Expr* target, ExprList args, const cst::Node* call_site = nullptr) -> Expr*;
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
  // `let { a, b: c } = value` is a binding of the value followed by one binding per name
  auto BuildBindings(const cst::Binding* binding) -> std::vector<StoreLocalExpr*>;
  void Destructure(const cst::Node* pattern, const std::string& source, std::vector<StoreLocalExpr*>& out);
  // `{ p | x: 1, pos.y += 2 }` is a record that spreads `p` and sets the listed fields
  auto BuildRecordUpdate(const cst::RecordUpdate* update) -> Expr*;
  auto BuildUpdateLevel(const cst::Node* base, const std::vector<std::string>& prefix,
                        const std::vector<const cst::UpdateEntry*>& entries) -> Expr*;
  // `f <| x`, and the shared part of `x |> stage` when the stage has a `_`
  auto BuildPipeBack(const cst::PipeBack* back) -> Expr*;
  auto BuildPipedStage(const cst::Node* value, const cst::Node* stage, const Span& where) -> Expr*;
  void BuildStaticAssert(const cst::StaticAssert* assertion);

  // A value the compiler can compute: what `static-assert` conditions are made of.
  struct Constant {
    enum Kind { kBool, kInt, kFloat, kPct, kString, kColor };
    Kind kind = kBool;
    bool boolean = false;
    int64_t integer = 0;
    double real = 0.0;
    std::string text{};
    ColorModel color_model = ColorModel::kRgbaColor;
    ColorStorage color{};
  };

  auto Fold(Expr* expr) const -> std::optional<Constant>;
  std::unordered_map<const LocalVariable*, Constant> constants_{};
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

  // `let x = ...` / `x = ...`. Redefinition inside the same block reuses the
  // local; redefinition from a nested block shadows it for that block only.
  auto DeclareLocal(const Span& where, const std::string& name) -> LocalVariable*;
  auto CreateLocal(const Span& where, const std::string& name) -> LocalVariable*;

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
    test_builder_(this) {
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
}  // namespace kura::expr

#endif  // KURA_EXPR_BUILDER_H
