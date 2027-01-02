#include "compiler/frontend/expr/expr_builder.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "compiler/frontend/expr/benchmark_builder.h"
#include "compiler/frontend/expr/expr.h"
#include "compiler/frontend/expr/locals_scope.h"
#include "compiler/frontend/expr/math_op.h"
#include "compiler/frontend/expr/test_builder.h"
#include "compiler/frontend/expr/witness_eval.h"
#include "compiler/frontend/module/module.h"
#include "compiler/frontend/source.h"
#include "frontend/cst/cst.h"
#include "frontend/expr/type_expr.h"
#include "runtime/benchmark.h"
#include "runtime/binary_op.h"
#include "runtime/color.h"
#include "runtime/function.h"
#include "runtime/module.h"
#include "runtime/object.h"
#include "util/case.h"

namespace kura::expr {
using cst::Node;

static inline auto IsBuiltin(const std::string& rhs) -> bool {
  return rhs == "panic" || rhs == "spawn";
}

static inline auto IsOptionalTypeNode(const cst::Node* node) -> bool {
  if (!node)
    return false;

  if (const auto* named = node->As<cst::NamedType>())
    return named->is_optional || (named->name.text == "Optional" && named->args.size() == 1);

  return false;
}

void ExprBuilder::Error(const Span& where, const std::string& message) const {
  std::string full_msg = message;
  if (active_expansion_span_.begin != 0 || active_expansion_span_.end != 0) {
    const auto exp_pos = tree_.GetSource().GetPosition(active_expansion_span_.begin);
    full_msg += std::format(" (in expansion of `{}!` at {}:{})", active_macro_name_, exp_pos.line + 1, exp_pos.column);
  }

  const auto position = tree_.GetSource().GetPosition(where.begin);
  BuildError error(position.line + 1, position.column, full_msg, where);
  if (!prefix_.empty() && graph_module_ != nullptr)
    error.SetFile(graph_module_->GetPath().string());

  throw error;
}

void ExprBuilder::Error(const Node* where, const std::string& message) const {
  Error(where != nullptr ? where->span : Span{}, message);
}

void ExprBuilder::Unsupported(const Node* where, const std::string& what) const {
  Error(where, what + " is valid v1 syntax but the Expr IR has no node for it yet");
}

void ExprBuilder::Warn(const Span& where, const std::string& message) const {
  std::cout << "[WARNING]: ";
  if (graph_module_) {
    const auto pos = tree_.GetSource().GetPosition(where.begin);
    std::cout << graph_module_->GetPath().string() << ":" << (pos.line + 1) << ":" << pos.column << ": ";
  }

  std::cout << message << std::endl;
}

namespace {
// A type from a C header, written as a Kura type expression: a struct is the
// record with the same fields.
auto TypeExprOf(const CType& c) -> TypeExpr* {
  if (c.kind == CType::kRecord) {
    std::vector<RecordTypeExpr::Field> fields{};
    for (const auto& field : c.record->fields)
      fields.push_back({field.name, TypeExprOf(field.type), false});
    return new RecordTypeExpr(std::move(fields));
  }

  TypeExpr* named = new NamedTypeExpr(c.ToName());
  if (c.nullable)
    return new UnionTypeExpr({named, new NamedTypeExpr("None")});
  return named;
}

auto IsKeyword(const std::string& name) -> bool {
  static const std::unordered_set<std::string> kKeywords{
      "let",   "fn",   "type",   "if",   "else",    "match", "for",    "in",     "fold",
      "use",   "as",   "extern", "true", "false",   "None",  "black",  "white",  "red",
      "green", "blue", "yellow", "cyan", "magenta", "gray",  "orange", "purple", "transparent"};
  return kKeywords.contains(name);
}

// Whether `name` lexes as a single IDENT or UPPER_IDENT.
auto IsPlainName(const std::string& name) -> bool {
  if (name.empty() || IsKeyword(name))
    return false;
  const auto head = static_cast<unsigned char>(name.front());
  const auto upper = std::isupper(head) != 0;
  if (!upper && !std::islower(head) && head != '_')
    return false;
  for (size_t i = 1; i < name.size(); i++) {
    const auto c = static_cast<unsigned char>(name[i]);
    if (std::isalnum(c) || c == '_')
      continue;
    const auto kebab = c == '-' && !upper && i + 1 < name.size() && name[i + 1] != '-';
    if (!kebab)
      return false;
  }
  return true;
}

// `use "math.h"` is named `math`; `use "SDL2/SDL.h"` is named `SDL`.
auto DeriveAlias(const std::string& header) -> std::optional<std::string> {
  // `math.h` is `math`, `ui/inventory.kui` is `inventory`
  const auto suffix = header.ends_with(".kui") ? std::string_view(".kui") : std::string_view(".h");
  if (header.size() <= suffix.size() || header.substr(header.size() - suffix.size()) != suffix)
    return std::nullopt;
  const auto slash = header.find_last_of('/');
  const auto begin = slash == std::string::npos ? 0 : slash + 1;
  const auto stem = header.substr(begin, header.size() - suffix.size() - begin);
  if (!IsPlainName(stem))
    return std::nullopt;
  return stem;
}
}  // namespace

auto ExprBuilder::ToSeq(Expr* expr) -> SeqExpr* {
  if (expr->IsSeq())
    return expr->AsSeq();
  return SeqExpr::New(expr);
}

auto ExprBuilder::BuildSeq(const Node* node) -> SeqExpr* {
  return ToSeq(Build(node));
}

static auto MatchColorConstructor(const std::string& name) -> std::optional<ColorModel> {
  if (name == "rgb" || name == "rgba")
    return ColorModel::kRgbaColor;
  if (name == "hsl" || name == "hsla")
    return ColorModel::kHslaColor;
  if (name == "hsb" || name == "hsba")
    return ColorModel::kHsbaColor;
  return std::nullopt;
}

auto ExprBuilder::LoadExactName(const Node* where, const std::string& name) -> Expr* {
  if (const auto local = GetScope()->GetLocalRecursive(name)) {
    return LoadLocal(local);
  }

  Error(where, "undefined name '" + name + "'");
}

auto ExprBuilder::LoadName(const Node* where, const std::string& name) -> Expr* {
  const auto loaded = LoadNameUnnarrowed(where, name);
  // In an arm of a `inv.Message` pattern, the matched variable is the variant that matched, not the whole union.
  if (narrowed_local_ != nullptr && loaded->IsLoadLocal() && loaded->AsLoadLocal()->GetLocal() == narrowed_local_)
    return narrowed_again_();
  return loaded;
}

auto ExprBuilder::LoadLocal(LocalVariable* rhs) -> Expr* {
  MarkSymbolRead(rhs);
  return LoadLocalExpr::New(rhs);
}

auto ExprBuilder::LoadNameUnnarrowed(const Node* where, const std::string& name) -> Expr* {
  if (prefix_.empty()) {
    if (const auto local = GetScope()->GetLocalRecursive(name))
      return LoadLocal(local);
  } else {
    // In an imported module a name is one of the function's own, or one the module declares (which the program
    // knows as `inv.name`). It is never one of the program's: that file's `update` is not this one's.
    for (auto* scope = GetScope(); scope != nullptr; scope = scope->IsRoot() ? nullptr : scope->GetParent()) {
      if (scope == module_scope_) {
        if (const auto local = scope->GetLocal(Qualify(name)))
          return LoadLocal(local);

        break;
      }

      if (const auto local = scope->GetLocal(name))
        return LoadLocal(local);
    }
  }

  if (IsBuiltin(name))
    return ResolveBuiltin(where ? where->span : Span{}, name);

  Error(where, "undefined name '" + name + "'");
}

namespace {
auto IsBuiltinTypeName(const std::string& name) -> bool {
  static const std::unordered_set<std::string> names{
      "Bool", "None", "Int",  "Float", "Number", "String", "Color", "Rgba", "Hsla",     "Hsba",  "Hsva",
      "Vec2", "Vec3", "Rect", "Px",    "Pct",    "Fr",     "Node",  "Seq",  "Optional", "Error",
  };
  return names.contains(name);
}
}  // namespace

auto ExprBuilder::QualifyType(const std::string& name) const -> std::string {
  return !prefix_.empty() && info_->types.contains(name) ? Qualify(name) : name;
}

auto ExprBuilder::QualifyVariant(const std::string& name) const -> std::string {
  return !prefix_.empty() && info_->variants.contains(name) ? Qualify(name) : name;
}

void ExprBuilder::CollectDeclaredNames() {
  const auto& items = tree_.GetRoot()->items;
  for (const auto* item : items) {
    if (const auto* type = item->As<cst::TypeDecl>()) {
      info_->types.insert(type->name.text);
      if (type->is_pub)
        info_->pub_types.insert(type->name.text);
      if (type->is_sealed)
        info_->sealed_types.insert(type->name.text);
    } else if (const auto* fn = item->As<cst::FnDecl>()) {
      info_->functions.insert(fn->name.text);
      if (fn->is_pub)
        info_->pub_functions.insert(fn->name.text);
    } else if (const auto* ext = item->As<cst::ExternDecl>()) {
      const auto name = ext->c_name.GetValue();
      info_->functions.insert(name);
      if (ext->is_pub)
        info_->pub_functions.insert(name);
    } else if (const auto* binding = item->As<cst::Binding>(); binding && binding->pattern == nullptr) {
      const bool is_capitalized =
          !binding->name.text.empty() && std::isupper(static_cast<unsigned char>(binding->name.text.front()));
      if (!is_capitalized) {
        info_->bindings.insert(binding->name.text);
        if (binding->is_pub)
          info_->pub_bindings.insert(binding->name.text);
      } else if (binding->is_pub) {
        info_->pub_witnesses.insert(binding->name.text);
      }
      if (binding->is_pub && binding->annotation != nullptr && IsCommandTypeNode(binding->annotation))
        info_->pub_handlers.insert(binding->name.text);
    } else if (const auto* cmd = item->As<cst::CmdDecl>()) {
      info_->types.insert(cmd->name.text);
      if (cmd->is_pub) {
        info_->pub_types.insert(cmd->name.text);
        info_->pub_commands.insert(cmd->name.text);
      }
    } else if (const auto* concept_decl = item->As<cst::ConceptDecl>()) {
      if (concept_decl->is_pub)
        info_->pub_concepts.insert(concept_decl->name.text);
    }
  }

  // Variants of a type: inherit `pub` from their owning TypeDecl
  for (const auto* item : items) {
    const auto* type = item->As<cst::TypeDecl>();
    if (!type || !type->type)
      continue;

    std::vector<const Node*> members{};
    if (const auto* onion = type->type->As<cst::UnionType>())
      members.assign(onion->members.begin(), onion->members.end());
    else if (type->type->Is<cst::VariantType>())
      members.push_back(type->type);
    else
      continue;

    auto& names = info_->type_variants[type->name.text];
    for (const auto* member : members) {
      if (const auto* variant = member->As<cst::VariantType>()) {
        info_->variants.insert(variant->name.text);
        if (type->is_pub)
          info_->pub_variants.insert(variant->name.text);
        if (type->is_sealed)
          info_->sealed_types.insert(variant->name.text);
        names.push_back(Qualify(variant->name.text));
      } else if (const auto* named = member->As<cst::NamedType>()) {
        const auto& name = named->name.text;
        if (named->args.empty() && !info_->types.contains(name) && !IsBuiltinTypeName(name)) {
          info_->variants.insert(name);
          if (type->is_pub)
            info_->pub_variants.insert(name);
          if (type->is_sealed)
            info_->sealed_types.insert(name);
          names.push_back(Qualify(name));
        }
      } else if (const auto* qualified = member->As<cst::QualifiedType>()) {
        const auto alias = module_aliases_.find(qualified->qualifier.text);
        if (alias == module_aliases_.end())
          continue;
        const auto found = alias->second->type_variants.find(qualified->member.GetValue());
        if (found != alias->second->type_variants.end())
          names.insert(names.end(), found->second.begin(), found->second.end());
      }
    }
  }
}

void ExprBuilder::ImportModule(const cst::UseDecl* ctx, const std::string& alias) {
  const Span where = ctx->has_header ? ctx->header_span : ctx->span;
  const module::Import* import = nullptr;
  if (graph_module_ != nullptr) {
    for (const auto& candidate : graph_module_->GetImports()) {
      if (candidate.decl == ctx)
        import = &candidate;
    }
  }

  if (import == nullptr || import->module == nullptr) {
    Error(where, "can't use the module \"" + ctx->header + "\": " +
                     (graph_module_ == nullptr ? "this file was not loaded with its imports"
                                               : "it could not be loaded (see the module errors)"));
  }

  // A module that is only used is one module however many files use it, so that what it declares is the same
  // thing to all of them. A module that is mounted is a copy of its own for each mount: the same file mounted
  // twice is two states and two sets of messages.
  const auto key = mounted_aliases_.contains(alias) ? "mount:" + prefix_ + alias : import->module->GetPath().string();
  auto& info = context_->infos[key];
  if (!info) {
    info = std::make_unique<ModuleInfo>();
    info->prefix = Qualify(alias + ".");

    // The module is built where it is first imported, completely, before the file that imports it goes on.
    ExprBuilder child(owner_, import->module->GetTree());
    child.module_ = module_;
    child.module_scope_ = module_scope_;
    child.context_ = context_;
    child.graph_module_ = import->module;
    child.prefix_ = info->prefix;
    child.info_ = info.get();
    child.include_tests_ = false;
    child.BuildItems();
  }

  module_aliases_[alias] = info.get();
  for (const auto& [cmd_name, spec] : info->commands) {
    commands_[info->prefix + cmd_name] = spec;
    for (const auto& [op_name, op_spec] : spec.ops)
      command_ops_[op_name] = op_spec;
  }

  for (const auto& [name, spec] : info->records)
    records_[info->prefix + name] = spec;

  for (const auto& [concept_name, concept_spec] : info->concepts)
    concepts_[info->prefix + concept_name] = concept_spec;

  for (const auto& sealed_ty : info->sealed_types)
    external_sealed_types_.insert(info->prefix + sealed_ty);
}

auto ExprBuilder::ResolveRecordSpec(const cst::Node* type_node) const -> const RecordSpec* {
  if (!type_node)
    return nullptr;

  if (const auto* named = type_node->As<cst::NamedType>()) {
    const auto qname = QualifyType(named->name.text);
    if (const auto it = records_.find(qname); it != records_.end())
      return &it->second;
  } else if (const auto* qual = type_node->As<cst::QualifiedType>()) {
    if (const auto mod_it = module_aliases_.find(qual->qualifier.text); mod_it != module_aliases_.end()) {
      const auto qname = mod_it->second->prefix + qual->member.GetValue();
      if (const auto it = records_.find(qname); it != records_.end())
        return &it->second;
    }
  }

  return nullptr;
}

auto ExprBuilder::BuildRecordWithSpec(const cst::RecordLit* ctx, const RecordSpec* spec) -> Expr* {
  if (spec == nullptr) {
    ExprList entries{};
    for (const auto* entry_node : ctx->entries) {
      const auto* entry = entry_node->As<cst::Arg>();
      if (entry->form == cst::Arg::kNamed || entry->form == cst::Arg::kPun) {
        const auto property = Property::FindOrCreate(String::New(entry->name.text), Type::NoneType());
        entries.push_back(StorePropertyExpr::New(property, Build(entry->value)));
      } else if (entry->form == cst::Arg::kSpread) {
        entries.push_back(SpreadExpr::New(Build(entry->value)));
      }
    }

    return RecordExpr::NewOrdered(std::move(entries));
  }

  bool has_spread = false;
  std::unordered_map<std::string, Expr*> provided{};
  ExprList raw_entries{};

  for (const auto* entry_node : ctx->entries) {
    const auto* entry = entry_node->As<cst::Arg>();
    if (entry->form == cst::Arg::kSpread) {
      has_spread = true;
      raw_entries.push_back(SpreadExpr::New(Build(entry->value)));
    } else if (entry->form == cst::Arg::kNamed || entry->form == cst::Arg::kPun) {
      const auto& fname = entry->name.text;
      if (!spec->resolved_fields.contains(fname))
        Error(entry, "record '" + spec->qualified_name + "' has no field named '" + fname + "'");

      if (provided.contains(fname))
        Error(entry, "duplicate field '" + fname + "' in record literal");

      Expr* val = Build(entry->value);
      provided[fname] = val;
      const auto property = Property::FindOrCreate(String::New(fname), Type::NoneType());
      raw_entries.push_back(StorePropertyExpr::New(property, val));
    }
  }

  if (has_spread)
    return RecordExpr::NewOrdered(std::move(raw_entries));

  return BuildRecordFromValues(ctx, spec, provided);
}

auto ExprBuilder::ResolveCommandName(const cst::Node* type_node) const -> std::optional<std::string> {
  if (!type_node)
    return std::nullopt;

  if (const auto* named = type_node->As<cst::NamedType>()) {
    if (commands_.contains(named->name.text))
      return named->name.text;

    const auto qname = Qualify(named->name.text);
    if (commands_.contains(qname))
      return qname;

    return std::nullopt;
  }

  if (const auto* qual = type_node->As<cst::QualifiedType>()) {
    const auto mod_it = module_aliases_.find(qual->qualifier.text);
    if (mod_it == module_aliases_.end())
      return std::nullopt;

    const auto member = qual->member.GetValue();
    if (!mod_it->second->commands.contains(member))
      return std::nullopt;

    const bool bypass_vis = InTest();
    if (!bypass_vis && !mod_it->second->pub_commands.contains(member))
      Error(type_node, "command '" + member + "' is private to module '" + qual->qualifier.text +
                           "' (mark it `pub cmd` to export)");

    return mod_it->second->prefix + member;
  }

  return std::nullopt;
}

auto ExprBuilder::ResolveModuleMember(const Node* where, const ModuleInfo& info, const std::string& member) -> Expr* {
  const std::string alias_name =
      info.prefix.ends_with('.') ? info.prefix.substr(0, info.prefix.size() - 1) : info.prefix;
  const bool bypass_vis = InTest();
  if (info.functions.contains(member)) {
    if (!bypass_vis && !info.pub_functions.contains(member))
      Error(where, "function '" + member + "' is private to module '" + alias_name + "' (mark it `pub fn` to export)");

    return LoadExactName(where, info.prefix + member);
  }

  if (info.bindings.contains(member)) {
    if (!bypass_vis && !info.pub_bindings.contains(member))
      Error(where, "binding '" + member + "' is private to module '" + alias_name + "' (mark it `pub let` to export)");

    return LoadExactName(where, info.prefix + member);
  }

  if (info.variants.contains(member)) {
    if (!bypass_vis && !info.pub_variants.contains(member))
      Error(where, "variant '" + member + "' belongs to a private type in module '" + alias_name + "'");

    if (info.sealed_types.contains(member) && !InTest())
      Error(where, "cannot construct variant '" + member + "' of sealed type outside its defining module");

    return VariantExpr::New(info.prefix + member);
  }

  Error(where, "the module doesn't declare '" + member + "'");
}

auto ExprBuilder::CreateLocal(const Span& where, const std::string& name) -> LocalVariable* {
  const auto declared = GetScope() == module_scope_ ? Qualify(name) : name;
  const auto local = GetScope()->CreateLocal(declared);
  if (!local)
    Error(where, "'" + name + "' is already defined in this scope");

  return local;
}

auto ExprBuilder::DeclareLocal(const Span& where, const std::string& name) -> LocalVariable* {
  const auto declared = GetScope() == module_scope_ ? Qualify(name) : name;
  if (GetScope() == module_scope_ && function_names_.contains(declared))
    Error(where, "'" + name + "' is already defined as a function");

  const auto existing = GetScope()->GetLocal(declared);
  if (existing)
    return existing;

  return CreateLocal(where, name);
}

auto ExprBuilder::BuildArgs(const std::vector<Node*>& args) -> ExprList {
  ExprList result{};
  for (const auto* arg : args)
    result.push_back(Build(arg));

  return result;
}

auto ExprBuilder::BuildCall(Expr* target, ExprList args, const cst::Node* call_site) -> Expr* {
  if (!target)
    Error(call_site, "invalid call target");

  if (const auto* load = target->AsLoadLocal()) {
    const auto fn_name = std::string(load->GetLocal()->GetName()->GetData());
    if (function_names_.contains(fn_name))
      CheckCallSiteContracts(call_site, fn_name, args);

    if (const auto fn_it = fn_decls_.find(fn_name); fn_it != fn_decls_.end()) {
      const auto* callee_decl = fn_it->second;

      // 1. Enforce `co` propagation & `defer` ban
      if (callee_decl->is_co && !effect_scopes_.empty()) {
        const auto& caller_eff = effect_scopes_.back();
        if (!caller_eff.is_co)
          Error(call_site, "cannot call `co fn` '" + callee_decl->name.text + "' from synchronous function");

        if (caller_eff.in_defer)
          Error(call_site, "cannot call `co fn` '" + callee_decl->name.text + "' inside a `defer` block");
      }

      // 2. Propagate callee's required commands into caller's observed commands
      if (const auto cmds_it = fn_used_cmds_.find(fn_name); cmds_it != fn_used_cmds_.end()) {
        if (current_function_name_ == "view" && !cmds_it->second.empty())
          Error(call_site, "`view` must be pure and cannot call '" + callee_decl->name.text + "'");

        if (!effect_scopes_.empty()) {
          auto& caller_eff = effect_scopes_.back();
          for (const auto& cmd : cmds_it->second) {
            caller_eff.observed_cmds.insert(cmd);
            if (caller_eff.has_explicit_uses && !caller_eff.allowed_cmds.contains(cmd)) {
              Error(call_site, "function '" + std::string(current_function_name_) + "' calls '" +
                                   callee_decl->name.text + "', which uses undeclared command '" + cmd + "'");
            }
          }
        }
      }

      if (callee_decl->params.size() == args.size()) {
        for (size_t i = 0; i < args.size(); ++i) {
          const auto* param = callee_decl->params[i]->As<cst::Param>();
          if (param && param->type != nullptr)
            args[i] = type_refiner_.EnforceRefinement(call_site, param->type, args[i]);
        }
      }
    }
  }

  const auto call = CallExpr::New(target, std::move(args));
  if (auto rules = set_rule_tracker_.ActiveSetRules(); !rules.empty())
    call->AsCall()->SetInheritedRules(std::move(rules));

  return call;
}

auto ModuleBuilder::Build(const cst::SyntaxTree& tree) -> Module* {
  ExprBuilder builder(this, tree);
  builder.include_tests_ = include_tests_;
  builder.include_benchmarks_ = include_benchmarks_;
  return builder();
}

auto ModuleBuilder::Build(module::Module& root, ModuleBuildContext* ctx) -> Module* {
  ExprBuilder builder(this, root.GetTree());
  builder.include_tests_ = include_tests_;
  builder.include_benchmarks_ = include_benchmarks_;
  builder.graph_module_ = &root;
  builder.context_ = ctx;
  return builder();
}

auto ExprBuilder::BuildModule() -> Module* {
  // TODO(@s0cks): get module name from the syntax tree
  const auto m = Module::New("Kura");
  module_ = m;
  module_scope_ = GetScope();
  BuildItems();

  if (prefix_.empty()) {
    for (const auto& [local, sym] : unused_tracker_.GetTrackedSymbols()) {
      if (sym.read_count == 0 && !sym.is_ghost)
        EmitUnusedWarning(sym);
    }

    auto& mutable_tree = const_cast<cst::SyntaxTree&>(tree_);
    ApplySuppressions(mutable_tree.GetSource(), mutable_tree.GetSuppressions(), mutable_tree.GetDiagnostics());
    mutable_tree.GetSuppressions().ReportUnused(mutable_tree.GetSource(), mutable_tree.GetDiagnostics());
    mutable_tree.GetDiagnostics().SortBySpan();
  }

  return m;
}

void ExprBuilder::MarkSymbolRead(const LocalVariable* local) {
  if (!local || local == unused_tracker_.GetCurrentFunctionLocal())
    return;

  if (const auto it = unused_tracker_.GetTrackedSymbols().find(local); it != unused_tracker_.GetTrackedSymbols().end())
    it->second.read_count++;
}

void ExprBuilder::EmitUnusedWarning(const TrackedSymbol& sym) {
  if (!prefix_.empty())
    return;

  const auto code = sym.role == SymbolRole::kFunction ? DiagnosticCodes::kUnusedFunction
                  : sym.role == SymbolRole::kParam    ? DiagnosticCodes::kUnusedParam
                                                      : DiagnosticCodes::kUnusedLocal;

  const std::string label = sym.role == SymbolRole::kFunction ? "function"
                          : sym.role == SymbolRole::kParam    ? "parameter"
                                                              : "local variable";

  auto& diag = const_cast<cst::SyntaxTree&>(tree_).GetDiagnostics().Error(
      code, sym.span, std::format("{} `{}` is never used", label, sym.name), "unused");

  if (sym.role == SymbolRole::kParam || sym.role == SymbolRole::kLocal) {
    diag.WithHelp(sym.role == SymbolRole::kParam ? "rename it to `_` to ignore it explicitly"
                                                 : std::format("discard it with `_ = {}` or rename to `_`", sym.name))
        .WithSuggestion(TextEdit{
            .kind = TextEdit::Kind::kFix,
            .span = sym.span,
            .replacement = "_",
            .title = std::format("Rename `{}` to `_`", sym.name),
        });
  }

  diag.WithSuggestion(MakeAddIgnoreEdit(tree_.GetSource(), diag));
}

static inline auto ContainsOpenRecordType(const cst::Node* node) -> bool {
  if (!node)
    return false;

  if (const auto* rec = node->As<cst::RecordType>())
    return rec->is_open;

  bool found = false;
  node->ForEachChild([&](const cst::Node* child) {
    if (!found && ContainsOpenRecordType(child))
      found = true;
  });
  return found;
}

auto ExprBuilder::HasConceptParamsOrGenerics(const cst::FnDecl* fn) const -> bool {
  if (!fn->type_params.empty())
    return true;

  for (const auto* param_node : fn->params) {
    if (const auto* param = param_node->As<cst::Param>();
        param && (concept_resolver_.IsConceptTypeNode(param->type) || ContainsOpenRecordType(param->type)))
      return true;
  }

  return ContainsOpenRecordType(fn->result);
}

void ExprBuilder::EmitLawAssertions(const cst::LawDecl* law, const std::vector<ExprList>& param_samples, size_t idx,
                                    const cst::Position& pos, Expr* msg, ExprList& out_body) {
  if (idx == law->params.size()) {
    Expr* cond = Build(law->body);
    auto* a = AssertExpr::New(cond, msg);
    a->SetFile(tree_.GetSource().GetName());
    a->SetLine(pos.line + 1);
    a->SetColumn(pos.column);
    a->SetLength(law->span.end - law->span.begin);
    a->SetFailFast(true);
    out_body.push_back(a);
    return;
  }

  const auto* param = law->params[idx]->As<cst::Param>();
  for (Expr* sample_val : param_samples[idx]) {
    LocalsScope sample_scope(this);
    auto* local = CreateLocal(param->span, param->name.text);
    unused_tracker_.TrackParam(local, param->name, param->is_ghost);
    out_body.push_back(StoreLocalExpr::New(local, sample_val));
    EmitLawAssertions(law, param_samples, idx + 1, pos, msg, out_body);
  }
}

// The declarations of one file: the program's own, or a module's. They go into the program's one Module, a
// module's under the prefix it was imported with.
auto ExprBuilder::BuildItems() -> void {
  const auto m = module_;
  const auto& items = tree_.GetRoot()->items;

  distinct_types_.insert("Error");

  for (const auto* item : items) {
    if (const auto* mount = item->As<cst::MountDecl>())
      mounted_aliases_.insert(mount->alias.GetValue());
  }

  // Pass 0: `use` declarations. Their aliases are known before anything else
  // is built, so `alias.name` can be told apart from a property access.
  for (const auto* item : items) {
    if (const auto* use = item->As<cst::UseDecl>()) {
      if (const auto decl = BuildUseDecl(use))
        m->AddUse(decl);
    }
  }

  // What this file declares, so that a name in it can be told to be its own.
  CollectDeclaredNames();

  for (const auto* item : items) {
    if (const auto* concept_decl = item->As<cst::ConceptDecl>())
      concept_resolver_.BuildConcept(*concept_decl);
  }

  for (const auto* item : items) {
    if (const auto* cmd_decl = item->As<cst::CmdDecl>())
      BuildCmdDecl(cmd_decl);
  }

  // Pass 1: declare every function so calls may refer to functions declared
  // later in the file. (Recursion is rejected later, by the call-graph check.)
  // An `extern fn` with a body is a function that C can call.
  struct Pending {
    const Node* decl;
    Span where;
    std::string name;
    const std::vector<cst::Directive*>* directives;
    const std::vector<Node*>* params;
    const Node* result;
    const Node* body;
    bool exported;
    bool imported;
    Function* func;
  };

  std::vector<Pending> pending{};
  for (const auto* item : items) {
    Pending next{item, {}, {}, nullptr, nullptr, nullptr, nullptr, false, false, nullptr};
    if (const auto* fn = item->As<cst::FnDecl>()) {
      if (HasConceptParamsOrGenerics(fn)) {
        GenericFn generic{.decl = fn};
        for (size_t i = 0; i < fn->params.size(); i++) {
          const auto* param = fn->params[i]->As<cst::Param>();
          if (param && concept_resolver_.IsConceptTypeNode(param->type))
            generic.concept_param_indices.push_back(i);
        }

        const auto qname = Qualify(fn->name.text);
        generic_functions_[qname] = std::move(generic);
        function_names_.insert(qname);
        continue;
      }

      next.where = fn->name.span;
      next.name = fn->name.text;
      next.directives = &fn->directives;
      next.params = &fn->params;
      next.result = fn->result;
      next.body = fn->body;
    } else if (const auto* ext = item->As<cst::ExternDecl>()) {
      next.where = ext->c_name.span;
      next.name = ext->c_name.GetValue();
      next.directives = &ext->directives;
      next.params = &ext->params;
      next.result = ext->result;
      next.body = ext->body;
      next.exported = next.body != nullptr;
      next.imported = next.body == nullptr;
    } else {
      continue;
    }

    if (function_names_.contains(Qualify(next.name)))
      Error(next.where, "function '" + next.name + "' is already defined");

    next.func = Function::New(Qualify(next.name));
    if (const auto* fn = item->As<cst::FnDecl>()) {
      if (prefix_.empty() && fn->name.text == "main") {
        if (fn->is_co)
          Error(fn->name.span, "`main` cannot be a coroutine (`co fn`)");

        if (!fn->params.empty())
          Error(fn->name.span, "`main` takes no parameters");

        bool returns_int = false;
        if (fn->result != nullptr) {
          if (const auto* named = fn->result->As<cst::NamedType>();
              named && named->args.empty() && named->name.text == "Int") {
            returns_int = true;
          } else if (!fn->result->Is<cst::NoneType>()) {
            Error(fn->result, "`main` must return `None` or `Int`");
          }
        }

        next.func = Function::New("%kura_main");
        m->main_func_ = next.func;
        m->main_returns_int_ = returns_int;
      }

      const auto qname = std::string(next.func->GetName()->GetData());
      fn_decls_[qname] = fn;
      for (const auto* clause : fn->contracts) {
        if (const auto* uses = clause->As<cst::Uses>()) {
          for (const auto* cmd_node : uses->commands) {
            if (const auto qcmd = ResolveCommandName(cmd_node))
              fn_used_cmds_[qname].insert(*qcmd);
          }
        }
      }

      if (!fn->contracts.empty())
        fn_contracts_[std::string(next.func->GetName()->GetData())] = FnContractSpec{fn, &fn->params, &fn->contracts};

    } else if (const auto* ext = item->As<cst::ExternDecl>(); ext && !ext->contracts.empty()) {
      fn_contracts_[std::string(next.func->GetName()->GetData())] = FnContractSpec{ext, &ext->params, &ext->contracts};
    }

    if (!GetScope()->CreateLocal(next.func->GetName()))
      Error(next.where, "failed to declare function '" + next.name + "'");

    const auto* fn_local = GetScope()->GetLocal(next.func->GetName()->GetData().data());
    const auto* fn_decl = item->As<cst::FnDecl>();
    const bool is_entry = (next.name == "main" || next.name == "init" || next.name == "update" || next.name == "view");
    if (!next.imported && !next.exported && !is_entry) {
      unused_tracker_.TrackFunction(fn_local, next.name, next.where, fn_decl ? fn_decl->is_ghost : false,
                                    next.exported);
    }

    function_names_.insert(Qualify(next.name));
    if (next.exported) {
      next.func->SetCSignature(BuildCSignature(item->As<cst::ExternDecl>(), next.name));
      next.func->SetCExport(true);
    }

    if (next.imported) {
      const auto* ext = item->As<cst::ExternDecl>();
      const auto signature = BuildCSignature(ext, next.name);
      auto directives = BuildDirectives(*next.directives);
      for (const auto directive : directives)
        signature->pure = signature->pure || directive->name == "pure";

      if (ext->contracts.empty()) {
        next.func->SetCSignature(signature);
        next.func->SetDirectives(std::move(directives));
        next.func->SetPub(ext->is_pub);
        m->AddFunction(next.func);
        continue;
      }

      // Has contracts: declare the raw C import as `%extern.<qualified_name>`
      // and let Pass 3 build the checked wrapper under `Qualify(next.name)`.
      const auto raw_name = "%extern." + Qualify(next.name);
      auto* raw_func = Function::New(raw_name);
      raw_func->SetCSignature(signature);
      raw_func->SetDirectives(std::move(directives));
      raw_func->SetPub(ext->is_pub);
      if (!GetScope()->CreateLocal(raw_name))
        Error(next.where, "failed to declare raw extern function '" + next.name + "'");

      m->AddFunction(raw_func);
    }

    pending.push_back(std::move(next));
  }

  // Pass 2: type declarations, extern imports and top-level bindings, in source
  // order. They are built before any function body so bodies can use every
  // top-level name.
  for (const auto* item : items) {
    if (const auto* type = item->As<cst::TypeDecl>()) {
      m->AddType(BuildTypeDecl(type));
    } else if (const auto* binding = item->As<cst::Binding>()) {
      for (const auto store : BuildBindings(binding))
        m->AddBinding(store);
    } else if (const auto* macro_call = item->As<cst::MacroCall>()) {
      if (macro_call->expanded != nullptr) {
        ExpansionScope exp_scope(this, macro_call->span, macro_call->name.text);
        if (const auto* expanded_bind = macro_call->expanded->As<cst::Binding>()) {
          for (const auto store : BuildBindings(expanded_bind))
            m->AddBinding(store);
        }
      }
    } else if (item->Is<cst::SetRule>()) {
      // in force for the functions below it: see pass 3
    } else if (const auto* assertion = item->As<cst::StaticAssert>()) {
      BuildStaticAssert(assertion);
    } else if (item->Is<cst::Error>()) {
      Error(item, "syntax error");  // can't happen: the tree was checked to be valid
    }
  }

  // The `set` rules of the file, with where they are: a function is under the ones above it. Their values are
  // built here, outside any function, so that no parameter of a function can be what a name in one means.
  std::vector<std::pair<const Node*, SetEntries>> file_rules{};
  for (const auto* item : items) {
    if (const auto* rule = item->As<cst::SetRule>())
      file_rules.emplace_back(item, set_rule_tracker_.BuildSetRule(rule));
  }

  // Pass 3: function bodies.
  for (const auto& [decl, where, name, directives, params, result, body, exported, imported, func] : pending) {
    SetScope file_scope(&set_rule_tracker_);
    for (const auto& [at, entries] : file_rules) {
      if (std::find(items.begin(), items.end(), at) < std::find(items.begin(), items.end(), decl))
        set_rule_tracker_.back().insert(set_rule_tracker_.back().end(), entries.begin(), entries.end());
    }

    LocalsScope func_scope(this);
    Function::ParameterList parameters{};
    std::vector<std::pair<const cst::Node*, std::string>> param_patterns{};
    for (size_t idx = 0; idx < params->size(); idx++) {
      const auto* param = (*params)[idx]->As<cst::Param>();
      if (param->pattern != nullptr) {
        const auto hidden = "%param" + std::to_string(idx);
        const auto local = CreateLocal(param->span, hidden);
        parameters.push_back({local, BuildType(param->type)});
        param_patterns.emplace_back(param->pattern, hidden);
      } else {
        const auto local = CreateLocal(param->span, param->name.text);
        unused_tracker_.TrackParam(local, param->name, param->is_ghost);
        if (const auto* rspec = ResolveRecordSpec(param->type))
          local_record_types_[local] = rspec->qualified_name;
        parameters.push_back({local, BuildType(param->type)});
      }
    }

    func->SetParameters(std::move(parameters));
    if (result)
      func->SetReturnType(BuildType(result));

    func->SetDirectives(BuildDirectives(*directives));
    func->SetCExport(exported);

    // the function's own `set` rules, written before its body, are in force in all of it
    SetScope func_rules(&set_rule_tracker_);
    if (const auto* fn = decl->As<cst::FnDecl>()) {
      for (const auto* rule_node : fn->set_rules) {
        const auto* rule = rule_node->As<cst::SetRule>();
        if (name != "view")
          set_rule_tracker_.RejectViewRules(rule, "a function that isn't `view`");
        set_rule_tracker_.AddSetRule(rule);
      }
    }

    LocalsScope body_scope(this);
    current_function_name_ = name;

    const auto* fn_decl = decl->As<cst::FnDecl>();
    func->SetPub(fn_decl->is_pub);
    EffectScope fn_eff{};
    if (fn_decl != nullptr) {
      fn_eff.is_co = fn_decl->is_co;
      for (const auto* clause : fn_decl->contracts) {
        if (const auto* uses = clause->As<cst::Uses>()) {
          fn_eff.has_explicit_uses = true;
          for (const auto* cmd_node : uses->commands) {
            if (const auto qcmd = ResolveCommandName(cmd_node)) {
              fn_eff.allowed_cmds.insert(*qcmd);
            } else {
              Error(cmd_node, "unknown command '" + TextOf(cmd_node) + "' in `uses` clause");
            }
          }
        }
      }
    }
    effect_scopes_.push_back(std::move(fn_eff));

    const auto* ext_decl = decl->As<cst::ExternDecl>();
    const auto* contracts = fn_decl ? &fn_decl->contracts : (ext_decl ? &ext_decl->contracts : nullptr);

    ExprList body_stmts{};
    for (const auto& [pat, hidden] : param_patterns) {
      std::vector<StoreLocalExpr*> stores{};
      Destructure(pat, hidden, stores);
      for (auto* s : stores)
        body_stmts.push_back(s);
    }

    std::vector<const cst::ContractClause*> ensures_clauses{};
    if (contracts != nullptr) {
      for (const auto* clause : *contracts) {
        if (clause->Is<cst::Uses>())
          continue;

        if (clause->Is<cst::Ensures>()) {
          ensures_clauses.push_back(clause);
          continue;
        }

        if (auto* check = BuildContractCheck(clause, /*is_ensures=*/false))
          body_stmts.push_back(check);
      }
    }

    Expr* raw_body = nullptr;
    if (imported) {
      ExprList call_args{};
      for (const auto& [param_local, _] : func->GetParameters())
        call_args.push_back(LoadLocalExpr::New(param_local));

      raw_body = CallExpr::New(LoadExactName(decl, "%extern." + Qualify(name)), std::move(call_args));
    } else {
      {
        UnusedTracker::FnScope current_fn_scope(unused_tracker_, GetScope()->GetLocal(func->GetName()));
        raw_body = Build(body);
      }

      if (fn_decl && fn_decl->result != nullptr)
        raw_body = type_refiner_.EnforceRefinement(body, fn_decl->result, raw_body);
    }

    if (!ensures_clauses.empty()) {
      const auto res_name = "%result" + std::to_string(pipe_count_++);
      const auto res_local = CreateLocal(decl->span, res_name);
      body_stmts.push_back(StoreLocalExpr::New(res_local, raw_body));
      for (const auto* clause : ensures_clauses) {
        if (auto* check = BuildContractCheck(clause, /*is_ensures=*/true, res_name))
          body_stmts.push_back(check);
      }

      body_stmts.push_back(LoadLocalExpr::New(res_local));
    } else {
      body_stmts.push_back(raw_body);
    }

    SeqExpr* function_body = SeqExpr::New(std::move(body_stmts));
    EffectScope completed_eff = std::move(effect_scopes_.back());
    effect_scopes_.pop_back();

    if (completed_eff.has_explicit_uses) {
      for (const auto& cmd : completed_eff.allowed_cmds) {
        if (!completed_eff.observed_cmds.contains(cmd))
          Warn(fn_decl->span, std::format("command `{}` declared in `uses` is never used", cmd));
      }
    }

    if (name == "view") {
      // The View is the root of every view, and it isn't written: what the rules give it is the properties of a
      // View that holds the whole of the body, which is how the builder gets the root's.
      if (auto properties = ViewRuleProperties(); !properties.empty()) {
        const auto root = NodeExpr::New(NodeExpr::Kind::kView, std::move(properties))->AsNode();
        root->Append(function_body);
        function_body = SeqExpr::New(root);
      }
    }

    func->SetBody(function_body);
    const auto qname = std::string(func->GetName()->GetData());
    fn_used_cmds_[qname].insert_range(completed_eff.observed_cmds);
    m->AddFunction(func);
  }

  if (include_benchmarks_) {
    for (const auto& item : items) {
      if (const auto* decl = item->As<cst::BenchmarkDecl>()) {
        const auto [benchmark, fn] = benchmark_builder_(*decl);
        m->AddFunction(fn);
        m->benchmarks.push_back(std::move(benchmark));
      }
    }
  }

  if (include_tests_) {
    for (const auto& check : pending_law_checks_) {
      for (const auto* law : check.laws) {
        const auto [test_case, fn] = test_builder_(check, *law);
        m->tests.push_back(std::move(test_case));
        m->AddFunction(fn);
      }
    }

    for (const auto* item : items) {
      if (const auto* test = item->As<cst::TestDecl>()) {
        const auto [test_case, fn] = test_builder_(*test);
        m->tests.push_back(std::move(test_case));
        m->AddFunction(fn);
      }
    }
  }
}

void ExprBuilder::CheckCallSiteContracts(const cst::Node* call_site, const std::string& qualified_fn_name,
                                         const ExprList& args) {
  const auto found = fn_contracts_.find(qualified_fn_name);
  if (found == fn_contracts_.end())
    return;

  const auto& spec = found->second;
  if (spec.params->size() != args.size())
    return;  // arity mismatch will be diagnosed by type/call checker

  // Check if there are any Requires / StaticRequires clauses at all
  bool has_requires = false;
  for (const auto* clause : *spec.contracts) {
    if (clause->Is<cst::Requires>()) {
      has_requires = true;
      break;
    }
  }

  if (!has_requires)
    return;

  LocalsScope call_eval_scope(this);
  std::vector<const LocalVariable*> temp_locals{};

  // Bind constant arguments to the callee's parameter names
  for (size_t i = 0; i < args.size(); ++i) {
    const auto* param = (*spec.params)[i]->As<cst::Param>();
    if (!param || param->pattern != nullptr || param->name.missing)
      continue;

    if (const auto arg_const = constant_folder_.Fold(args[i])) {
      auto* local = CreateLocal(param->span, param->name.text);
      constant_folder_.Bind(local, *arg_const);
      temp_locals.push_back(local);
    }
  }

  // Evaluate each Requires / StaticRequires clause with the bound constant arguments
  for (const auto* clause : *spec.contracts) {
    if (!clause->Is<cst::Requires>())
      continue;

    // Only build/fold if all referenced parameter names are either constants or top-level bindings.
    // If a runtime parameter is missing from scope, `LoadName` would throw `undefined name`;
    // catch `BuildError` when `clause->is_static == false` so non-constant runtime args defer to runtime!
    try {
      Expr* cond_expr = Build(clause->cond);
      const auto folded = constant_folder_.Fold(cond_expr);
      if (folded) {
        if (folded->kind != Constant::kBool) {
          for (const auto* l : temp_locals)
            constant_folder_.Erase(l);

          Error(clause->cond, "contract condition must evaluate to a Bool");
        }

        if (!folded->boolean) {
          for (const auto* l : temp_locals)
            constant_folder_.Erase(l);

          const std::string kind_str = clause->is_static ? "static-requires" : "requires";
          Error(call_site ? call_site->span : clause->span,
                kind_str + " contract violated at call site: `" + TextOf(clause->cond) + "`");
        }
      } else if (clause->is_static) {
        for (const auto* l : temp_locals)
          constant_folder_.Erase(l);

        Error(call_site ? call_site->span : clause->span,
              "this call violates `static-requires`: `" + TextOf(clause->cond) + "` cannot be proven at compile time");
      }
    } catch (const BuildError&) {
      if (clause->is_static) {
        for (const auto* l : temp_locals)
          constant_folder_.Erase(l);

        Error(call_site ? call_site->span : clause->span,
              "this call requires compile-time constant arguments to satisfy `static-requires`: `" +
                  TextOf(clause->cond) + "`");
      }
    }
  }

  for (const auto* l : temp_locals)
    constant_folder_.Erase(l);
}

auto ExprBuilder::BuildMacroCall(const cst::MacroCall* call) -> Expr* {
  if (call->expanded == nullptr)
    Error(call, "macro `" + call->name.text + "!` failed to expand");

  ExpansionScope exp_scope(this, call->span, call->name.text);
  return Build(call->expanded);
}

auto ExprBuilder::BuildUseDecl(const cst::UseDecl* ctx) -> UseDecl* {
  const Span where = ctx->has_header ? ctx->header_span : ctx->span;
  const auto& header = ctx->header;
  std::string alias{};

  if (ctx->has_alias) {
    alias = ctx->alias.text;
  } else if (const auto derived = DeriveAlias(header)) {
    alias = *derived;
  } else if (header.size() < 3 || (header.substr(header.size() - 2) != ".h" && !header.ends_with(".kui"))) {
    Error(where, "'" + header + "' is not a C header or a module: use \"name.h\" or \"name.kui\"");
  } else {
    Error(where, "cannot derive a name from '" + header + "'; write: use \"" + header + "\" as <name>");
  }

  if (alias == "c")
    Error(where,
          "'c' is the name of the built-in C types (c.int, c.float, ...); write: use \"" + header + "\" as <name>");
  if (!use_aliases_.insert(alias).second)
    Error(where, "'" + alias + "' already names another use; write: use \"" + header + "\" as <name>");

  if (header.ends_with(".kui")) {
    ImportModule(ctx, alias);
    return nullptr;
  }

  std::string problem{};
  auto loaded = CHeader::Load(header, &problem);
  if (!loaded)
    Error(where, "can't use \"" + header + "\": " + problem);

  if (context_ != nullptr)
    context_->header_paths.insert(loaded->GetIncludedFiles().begin(), loaded->GetIncludedFiles().end());

  headers_.emplace(alias, std::move(loaded));

  std::vector<cst::Directive*> others{};
  for (auto* node : ctx->directives) {
    const auto* directive = node->As<cst::Directive>();
    if (directive->name.text != "pure") {
      others.push_back(node);
      continue;
    }

    if (directive->args.empty()) {
      pure_headers_.insert(alias);
      continue;
    }

    for (const auto* arg_node : directive->args) {
      const auto* arg = arg_node->As<cst::Arg>();
      if (arg->form != cst::Arg::kPositional)
        Error(arg_node, "@pure takes the names of functions");

      const auto name = TextOf(arg->value);
      const auto function = headers_.at(alias)->FindFunction(name);
      if (!function)
        Error(arg_node, "@pure(" + name + "): '" + header + "' doesn't declare a function named '" + name + "'");

      pure_names_[alias].insert(name);
    }
  }

  return new UseDecl(header, alias, BuildDirectives(others));
}

auto ExprBuilder::ToCType(const cst::Node* where, TypeExpr* type, const bool is_result, const std::string& what)
    -> CType {
  const auto fail = [&](const std::string& why) {
    Error(where, "extern fn " + what + ": " + why);
  };

  std::vector<TypeExpr*> alternatives{};
  if (const auto onion = type->AsUnion()) {
    alternatives = onion->GetMembers();
  } else {
    alternatives.push_back(type);
  }

  if (alternatives.size() == 1) {
    if (const auto named = alternatives[0]->AsNamed(); named && named->GetArgs().size() == 1) {
      if (named->GetTypeName() == "c.out") {
        if (is_result)
          fail("c.out is only for parameters");

        auto pointee = ToCType(where, named->GetArgs()[0], true, what);
        if (!pointee.IsInteger() && !pointee.IsFloat() && pointee.kind != CType::kBool)
          fail("c.out takes a number or a Bool, not " + pointee.ToString());

        auto out = CType::Make(CType::kOut);
        out.pointee = std::make_shared<CType>(pointee);
        return out;
      }

      if (named->GetTypeName() == "c.callback") {
        const auto function = named->GetArgs()[0]->AsFunction();
        if (is_result || !function)
          fail("c.callback<(...) => T> is a parameter type");

        auto callback = std::make_shared<CSignature>();
        for (const auto param : function->GetParams())
          callback->params.push_back(ToCType(where, param, false, what + " callback"));

        callback->result = ToCType(where, function->GetResult(), true, what + " callback");
        if (callback->HasOuts() || callback->HasCallbacks())
          fail("a callback can't take c.out or callback parameters");

        auto type = CType::Make(CType::kCallback);
        type.callback = callback;
        return type;
      }
    }
  }

  bool nullable = false;
  std::optional<CType> found{};
  for (const auto alternative : alternatives) {
    const auto named = alternative->AsNamed();
    if (!named || !named->GetArgs().empty())
      fail("'" + alternative->ToString() + "' is not a type C understands");

    const auto& name = named->GetTypeName();
    if (name == "None" && alternatives.size() > 1) {
      nullable = true;
      continue;
    }

    const auto c = CType::FromName(name);
    if (!c)
      fail("'" + name + "' is not a C type; use Int, Float, Bool, String, or c.int, c.float, c.ptr and the like");

    if (found)
      fail("a union of C types isn't supported");

    found = c;
  }

  if (!found)
    fail("'" + type->ToString() + "' is not a type C understands");

  if (nullable) {
    if (!found->IsPointer())
      fail("only String and c.ptr can be `| None`");

    found->nullable = true;
  }

  if (found->kind == CType::kVoid && !is_result)
    fail("None is only a result type");

  return *found;
}

auto ExprBuilder::ResolveImport(const cst::Node* ctx, const std::string& alias, const std::string& member) -> Expr* {
  if (const auto module = module_aliases_.find(alias); module != module_aliases_.end())
    return ResolveModuleMember(ctx, *module->second, member);

  const auto& header = headers_.at(alias);
  // In an imported module, `m.sqrt` is that module's: `inv.m.sqrt`, so that its `m` is not the program's.
  const auto name = Qualify(alias + "." + member);
  if (const auto fn = header->FindFunction(member)) {
    if (!fn->problem.empty())
      Error(ctx, name + " can't be called from Kura: " + fn->problem);

    if (imported_.insert(name).second) {
      const auto function = Function::New(name);
      const auto signature = new CSignature(fn->signature);
      signature->pure = signature->pure || pure_headers_.contains(alias) || pure_names_[alias].contains(member);
      function->SetCSignature(signature);
      if (!module_scope_->CreateLocal(function->GetName()))
        Error(ctx, "failed to declare " + name);

      module_->AddFunction(function);
    }

    return LoadExactName(ctx, name);
  }

  if (const auto constant = header->FindConstant(member)) {
    switch (constant->kind) {
      case CHeader::Constant::kInt:
        return Literal(Int::New(constant->integer));

      case CHeader::Constant::kFloat:
        return Literal(Float::New(constant->real));

      case CHeader::Constant::kString:
        return Literal(String::New(constant->text));
    }
  }

  Error(ctx, "'" + header->GetPath() + "' doesn't declare '" + member + "'");
}

auto ExprBuilder::BuildCSignature(const cst::ExternDecl* ctx, const std::string& name) -> CSignature* {
  const auto signature = new CSignature();
  const auto exported = ctx->body != nullptr;
  signature->symbol = ctx->has_symbol ? ctx->symbol : exported ? CSymbolName(name) : name;
  if (ctx->variadic) {
    if (exported)
      Error(ctx->c_name.span, "extern fn " + name + ": a function C calls can't be variadic");

    signature->variadic = true;
  }

  for (const auto* param_node : ctx->params) {
    const auto* param = param_node->As<cst::Param>();
    const auto what = name + " parameter '" + param->name.text + "'";
    signature->names.push_back(param->name.text);
    signature->params.push_back(ToCType(param, BuildType(param->type), false, what));
  }

  signature->result = ToCType(ctx, BuildType(ctx->result), true, name);
  if (exported && (signature->HasOuts() || signature->HasCallbacks()))
    Error(ctx->c_name.span, "extern fn " + name + ": a function C calls can't have c.out or callback parameters");

  return signature;
}

auto ExprBuilder::IsCommandTypeNode(const cst::Node* type_node) const -> bool {
  return ResolveCommandName(type_node).has_value();
}

auto ExprBuilder::BuildCommandHandlerFromRecord(const cst::Node* where, const std::string& qcmd,
                                                const cst::RecordLit* rec) -> WithExpr::CommandHandler {
  const auto& spec = commands_.at(qcmd);

  if (spec.is_sealed && !InTest()) {
    const auto dot_pos = qcmd.rfind('.');
    const std::string cmd_prefix = (dot_pos != std::string::npos) ? qcmd.substr(0, dot_pos + 1) : "";
    if (cmd_prefix != prefix_) {
      Error(where, "cannot implement `sealed cmd` '" + qcmd + "' outside its defining module");
    }
  }

  WithExpr::CommandHandler out{.cmd_name = qcmd};
  std::unordered_set<std::string> handled_ops{};

  for (const auto* entry_node : rec->entries) {
    const auto* entry = entry_node->As<cst::Arg>();
    if (entry->form != cst::Arg::kNamed)
      Error(entry, "command handler entries must be named operations `op: (args) => body`");

    const auto& op_name = entry->name.text;
    const auto op_it = spec.ops.find(op_name);
    if (op_it == spec.ops.end())
      Error(entry, "command '" + qcmd + "' has no operation named '" + op_name + "'");

    if (!handled_ops.insert(op_name).second)
      Error(entry, "duplicate handler arm for operation '" + op_name + "'");

    const auto* lam = entry->value ? entry->value->As<cst::Lambda>() : nullptr;
    if (!lam)
      Error(entry->value, "handler entry '" + op_name + "' must be a lambda `(args) => body`");

    const auto& op_spec = op_it->second;
    if (lam->is_co != op_spec.is_co) {
      Error(lam, std::string("handler arm for '") + op_name + "' must " +
                     (op_spec.is_co ? "be marked `co (args) => ...`" : "not be marked `co`"));
    }

    if (lam->params.size() != op_spec.param_types.size()) {
      Error(lam, "handler arm for '" + op_name + "' expects " + std::to_string(op_spec.param_types.size()) +
                     " parameter(s), got " + std::to_string(lam->params.size()));
    }

    LocalsScope arm_scope(this);
    WithExpr::Arm built_arm{.op_name = op_name, .is_co = lam->is_co, .is_tail_resumptive = true};
    std::vector<std::pair<const cst::Node*, std::string>> param_patterns{};

    for (size_t i = 0; i < lam->params.size(); ++i) {
      const cst::Node* pat = i < lam->param_patterns.size() ? lam->param_patterns[i] : nullptr;
      if (pat != nullptr) {
        const auto hidden = "%handler_param" + std::to_string(pipe_count_++);
        built_arm.params.push_back(CreateLocal(pat->span, hidden));
        param_patterns.emplace_back(pat, hidden);
      } else {
        built_arm.params.push_back(CreateLocal(lam->params[i].span, lam->params[i].text));
      }
    }

    const bool saved_in_arm = in_with_arm_;
    in_with_arm_ = true;

    ExprList arm_stmts{};
    for (const auto& [pat, hidden] : param_patterns) {
      std::vector<StoreLocalExpr*> stores{};
      Destructure(pat, hidden, stores);
      for (auto* s : stores)
        arm_stmts.push_back(s);
    }

    arm_stmts.push_back(Build(lam->body));
    built_arm.body = SeqExpr::New(std::move(arm_stmts));

    in_with_arm_ = saved_in_arm;
    out.arms.push_back(std::move(built_arm));
  }

  for (const auto& [op_name, _] : spec.ops) {
    if (!handled_ops.contains(op_name))
      Error(where, "handler for '" + qcmd + "' is missing operation '" + op_name + "'");
  }

  return out;
}

auto ExprBuilder::EvalComptimeHandler(const cst::Node* expr_node, const cst::Node* expected_type,
                                      const cst::Node* inline_record) -> std::vector<WithExpr::CommandHandler> {
  if (const auto* variant = expr_node->As<cst::VariantRef>()) {
    const auto qcmd = commands_.contains(variant->name.text) ? variant->name.text : Qualify(variant->name.text);
    if (!commands_.contains(qcmd))
      Error(expr_node, "unknown command '" + variant->name.text + "'");

    const auto* rec = inline_record ? inline_record->As<cst::RecordLit>() : nullptr;
    if (!rec)
      Error(expr_node, "expected `{ op: ... }` record implementation for command '" + variant->name.text + "'");

    return {BuildCommandHandlerFromRecord(expr_node, qcmd, rec)};
  }

  if (const auto* member = expr_node->As<cst::Member>()) {
    const auto* head = member->object ? member->object->As<cst::VarRef>() : nullptr;
    if (head != nullptr) {
      const auto mod_it = module_aliases_.find(head->name.text);
      if (mod_it != module_aliases_.end()) {
        const auto h_it = mod_it->second->handlers.find(member->member.text);
        if (h_it == mod_it->second->handlers.end())
          Error(expr_node,
                "module '" + head->name.text + "' has no command handler named '" + member->member.text + "'");

        const bool bypass_vis = InTest();
        if (!bypass_vis && !mod_it->second->pub_handlers.contains(member->member.text))
          Error(expr_node,
                "command handler '" + member->member.text + "' is private to module '" + head->name.text + "'");

        return h_it->second;
      }
    }
  }

  if (const auto* var = expr_node->As<cst::VarRef>()) {
    const auto it = handlers_.find(var->name.text);
    if (it == handlers_.end())
      Error(expr_node, "undefined command handler '" + var->name.text + "'");

    return it->second;
  }

  if (const auto* bin = expr_node->As<cst::Binary>(); bin && bin->op == BinaryOp::kIntersect) {
    auto lhs = EvalComptimeHandler(bin->lhs, nullptr, inline_record);
    auto rhs = EvalComptimeHandler(bin->rhs, nullptr, inline_record);
    std::unordered_set<std::string> seen{};
    for (const auto& h : lhs)
      seen.insert(h.cmd_name);

    for (auto& h : rhs) {
      if (!seen.insert(h.cmd_name).second)
        Error(expr_node, "duplicate handler for command '" + h.cmd_name + "' in `&` composition");

      lhs.push_back(std::move(h));
    }

    return lhs;
  }

  if (const auto* rec = expr_node->As<cst::RecordLit>(); rec && expected_type != nullptr) {
    if (const auto qcmd = ResolveCommandName(expected_type))
      return {BuildCommandHandlerFromRecord(expr_node, *qcmd, rec)};
  }

  Error(expr_node, "expected a command handler expression");
}

void ExprBuilder::BuildCmdDecl(const cst::CmdDecl* decl) {
  const auto qname = Qualify(decl->name.text);
  if (commands_.contains(qname))
    Error(decl, "command '" + decl->name.text + "' is already defined");

  CommandSpec spec{.name = qname, .is_extern = decl->is_extern, .is_sealed = decl->is_sealed};
  for (const auto& tp : decl->type_params)
    spec.type_params.push_back(tp.text);

  const auto saved_tp = active_type_params_;
  for (const auto& tp : decl->type_params)
    active_type_params_.insert(tp.text);

  const auto add_op = [&](const cst::Node* where, const std::string& op_name, const cst::Node* type_node) {
    const auto* fn_ty = type_node ? type_node->As<cst::FunctionType>() : nullptr;
    if (!fn_ty)
      Error(where, "command operation '" + op_name + "' must have a function type `(Args) => ReturnType`");

    CommandOpSpec op_spec{
        .cmd_name = qname,
        .op_name = op_name,
        .is_co = fn_ty->is_co,
        .is_extern = decl->is_extern,
        .result_type = BuildType(fn_ty->result),
    };
    for (const auto* p_ty : fn_ty->params)
      op_spec.param_types.push_back(BuildType(p_ty));

    if (command_ops_.contains(op_name))
      Error(where, "command operation '" + op_name + "' conflicts with an existing command operation");

    command_ops_[op_name] = op_spec;
    spec.ops[op_name] = std::move(op_spec);
  };

  if (decl->alias_type != nullptr) {
    add_op(decl->alias_type, PascalToKebab(decl->name.text), decl->alias_type);
  } else {
    for (const auto* op_node : decl->ops) {
      const auto* field = op_node->As<cst::Field>();
      add_op(field, field->name.text, field->type);
    }
  }

  if (decl->predicate != nullptr)
    spec.predicates.push_back(decl->predicate);

  active_type_params_ = saved_tp;
  module_->commands.push_back(spec);
  if (!prefix_.empty() && info_ != nullptr)
    info_->commands[decl->name.text] = spec;

  commands_[qname] = std::move(spec);
}

auto ExprBuilder::IsExternalSealedTypeNode(const cst::Node* type_node) const -> bool {
  if (!type_node)
    return false;

  if (const auto* qual = type_node->As<cst::QualifiedType>()) {
    const auto mod_it = module_aliases_.find(qual->qualifier.text);
    if (mod_it != module_aliases_.end())
      return mod_it->second->sealed_types.contains(qual->member.GetValue());
  }

  return false;
}

auto ExprBuilder::BuildDirectives(const std::vector<cst::Directive*>& directives) -> DirectiveList {
  DirectiveList result{};
  for (const auto* node : directives) {
    const auto* d = node->As<cst::Directive>();
    const auto directive = new Directive();
    directive->name = d->name.text;
    for (const auto* arg_node : d->args) {
      const auto* arg = arg_node->As<cst::Arg>();
      std::string name = "value";
      switch (arg->form) {
        case cst::Arg::kNamed:
        case cst::Arg::kPun:
          name = arg->name.text;
          break;

        case cst::Arg::kPositional:
          break;

        default:
          Error(arg_node, "spread is not allowed in directive arguments");
      }

      const auto property = Property::FindOrCreate(String::New(name), Type::NoneType());
      directive->args.push_back(StorePropertyExpr::New(property, Build(arg->value)));
    }

    result.push_back(directive);
  }

  return result;
}

auto ExprBuilder::BuildType(const Node* node) -> TypeExpr* {
  if (!node)
    return nullptr;

  const auto build_all = [&](const std::vector<Node*>& nodes) {
    std::vector<TypeExpr*> types{};
    for (const auto* member : nodes)
      types.push_back(BuildType(member));

    return types;
  };

  const auto flatten_union = [&](std::vector<TypeExpr*> raw_members) -> TypeExpr* {
    std::vector<TypeExpr*> flat{};
    bool has_error = false;
    bool has_none = false;

    const auto push_member = [&](auto& self, TypeExpr* m) -> void {
      if (const auto* u = m->AsUnion()) {
        for (auto* sub : u->GetMembers())
          self(self, sub);

        return;
      }

      if (const auto* n = m->AsNamed()) {
        if (n->GetTypeName() == "Optional" && n->GetArgs().size() == 1) {
          self(self, n->GetArgs()[0]);
          if (!has_none) {
            has_none = true;
            flat.push_back(new NamedTypeExpr("None"));
          }

          return;
        }

        if (n->GetTypeName() == "Error" && n->GetArgs().empty()) {
          if (!has_error) {
            has_error = true;
            flat.push_back(m);
          }

          return;
        }

        if (n->GetTypeName() == "None" && n->GetArgs().empty()) {
          if (!has_none) {
            has_none = true;
            flat.push_back(m);
          }

          return;
        }
      }

      flat.push_back(m);
    };

    for (auto* m : raw_members)
      push_member(push_member, m);

    return flat.size() == 1 ? flat[0] : new UnionTypeExpr(std::move(flat));
  };

  if (const auto* failible = node->As<cst::FailibleType>()) {
    return flatten_union({
        BuildType(failible->inner),
        new NamedTypeExpr("Error"),
    });
  }

  if (const auto* chan = node->As<cst::ChanType>()) {
    const auto dir = chan->dir == ChanDir::kSend ? ChanDir::kSend
                   : chan->dir == ChanDir::kRecv ? ChanDir::kRecv
                                                 : ChanDir::kBoth;
    return new ChanTypeExpr(dir, BuildType(chan->inner));
  }

  if (const auto* onion = node->As<cst::UnionType>()) {
    std::vector<TypeExpr*> members{};
    for (const auto* member : onion->members) {
      if (const auto* bare = member->As<cst::NamedType>(); bare && bare->args.empty() &&
                                                           info_->variants.contains(bare->name.text) &&
                                                           !info_->types.contains(bare->name.text)) {
        members.push_back(new NamedTypeExpr(Qualify(bare->name.text)));
        continue;
      }

      if (const auto* qualified = member->As<cst::QualifiedType>()) {
        const auto alias = module_aliases_.find(qualified->qualifier.text);
        if (alias != module_aliases_.end()) {
          const auto full = alias->second->prefix + qualified->member.GetValue();
          const auto& decls = module_->types;
          const auto found = std::find_if(decls.begin(), decls.end(), [&](const auto* decl) {
            return decl->GetName() == full;
          });

          if (found != decls.end()) {
            if (const auto inner = (*found)->GetDefinition()->AsUnion()) {
              for (auto* part : inner->GetMembers())
                members.push_back(part);

              continue;
            }
          }
        }
      }

      members.push_back(BuildType(member));
    }

    return flatten_union(std::move(members));
  }

  if (const auto* variant = node->As<cst::VariantType>())
    return new VariantTypeExpr(Qualify(variant->name.text), BuildType(variant->payload));

  if (const auto* named = node->As<cst::NamedType>()) {
    if (named->name.text == "Scoped") {
      if (named->args.size() != 1)
        Error(named, "`Scoped<T>` requires exactly 1 type argument");

      return BuildType(named->args[0]);
    }

    if (active_type_params_.contains(named->name.text))
      return new NamedTypeExpr("Any");

    auto args = build_all(named->args);
    if (named->name.text == "Optional" && args.size() == 1 && args[0]->IsUnion())
      return flatten_union({args[0], new NamedTypeExpr("None")});

    return new NamedTypeExpr(QualifyType(named->name.text), std::move(args));
  }

  if (const auto* tuple = node->As<cst::TupleType>())
    return new TupleTypeExpr(build_all(tuple->elements));

  if (const auto* qualified = node->As<cst::QualifiedType>()) {
    auto args = build_all(qualified->args);
    const auto& alias = qualified->qualifier.text;
    const auto name = qualified->member.GetValue();
    if (alias != "c" && !use_aliases_.contains(alias))
      Error(qualified, "'" + alias + "' is not a use");

    if (const auto module = module_aliases_.find(alias); module != module_aliases_.end()) {
      if (!module->second->types.contains(name))
        Error(qualified, "the module '" + alias + "' doesn't declare a type named '" + name + "'");

      const bool bypass_vis = InTest();
      if (!bypass_vis && !module->second->pub_types.contains(name))
        Error(qualified, "type '" + name + "' is private to module '" + alias + "' (mark it `pub type` to export)");

      return new NamedTypeExpr(module->second->prefix + name, std::move(args));
    }

    if (alias != "c") {
      const auto type = headers_.at(alias)->FindType(name);
      if (!type)
        Error(qualified, "'" + headers_.at(alias)->GetPath() + "' doesn't declare a type named '" + name + "'");

      if (!type->problem.empty())
        Error(qualified, alias + "." + name + " can't be used: " + type->problem);

      return TypeExprOf(type->type);
    }

    return new NamedTypeExpr(alias + "." + name, std::move(args));
  }

  if (node->Is<cst::NoneType>())
    return new NamedTypeExpr("None");

  if (const auto* record = node->As<cst::RecordType>()) {
    std::vector<RecordTypeExpr::Field> fields{};
    for (const auto* field_node : record->fields) {
      const auto* field = field_node->As<cst::Field>();
      fields.push_back({field->name.text, BuildType(field->type), field->optional});
    }

    return new RecordTypeExpr(std::move(fields), record->is_open, record->row_name.text);
  }

  if (const auto* function = node->As<cst::FunctionType>())
    return new FunctionTypeExpr(build_all(function->params), BuildType(function->result));

  Error(node, "invalid type");
}

auto ExprBuilder::BuildRecordFromValues(const cst::Node* where, const RecordSpec* spec,
                                        const std::unordered_map<std::string, Expr*>& provided) -> Expr* {
  // Check for unknown fields
  for (const auto& [fname, _] : provided) {
    if (spec->ambiguous_fields.contains(fname))
      Error(where, "field '" + fname + "' is ambiguous in record '" + spec->qualified_name + "'");
    if (!spec->resolved_fields.contains(fname))
      Error(where, "record '" + spec->qualified_name + "' has no field named '" + fname + "'");
  }

  ExprList final_entries{};
  final_entries.reserve(spec->direct_fields.size());

  for (const auto& field : spec->direct_fields) {
    const auto property = Property::FindOrCreate(String::New(field.name), Type::NoneType());

    if (field.is_embedded) {
      const RecordSpec* base_spec = ResolveRecordSpec(field.type_node);
      // Collect all `provided` entries whose access_path starts with `field.name`
      std::unordered_map<std::string, Expr*> sub_provided{};
      for (const auto& [fname, val] : provided) {
        if (fname == field.name)
          continue;
        const auto& target_fspec = spec->resolved_fields.at(fname);
        if (!target_fspec.access_path.empty() && target_fspec.access_path[0] == field.name) {
          sub_provided[fname] = val;
        }
      }

      if (const auto explicit_it = provided.find(field.name); explicit_it != provided.end()) {
        if (!sub_provided.empty()) {
          Error(where, "cannot specify both embedded record '" + field.name + "' and its promoted field '" +
                           sub_provided.begin()->first + "'");
        }
        final_entries.push_back(StorePropertyExpr::New(property, explicit_it->second));
      } else {
        // Recursively construct `Base{ ... }` with promoted fields + `Base`'s defaults!
        Expr* nested = BuildRecordFromValues(where, base_spec, sub_provided);
        final_entries.push_back(StorePropertyExpr::New(property, nested));
      }
      continue;
    }

    if (const auto it = provided.find(field.name); it != provided.end()) {
      final_entries.push_back(StorePropertyExpr::New(property, it->second));
    } else if (field.default_value != nullptr) {
      final_entries.push_back(StorePropertyExpr::New(property, Build(field.default_value)));
    } else if (field.optional) {
      final_entries.push_back(StorePropertyExpr::New(property, Literal(None::Get())));
    } else {
      Error(where, "missing required field '" + field.name + "' for record '" + spec->qualified_name + "'");
    }
  }

  return RecordExpr::NewOrdered(std::move(final_entries));
}

auto ExprBuilder::ResolveSoaRecordSpec(const cst::Node* type_node) const -> const RecordSpec* {
  if (!type_node)
    return nullptr;

  if (const auto* named = type_node->As<cst::NamedType>()) {
    if (named->name.text == "SoA" && named->args.size() == 1) {
      const RecordSpec* elem = ResolveRecordSpec(named->args[0]);
      if (!elem)
        Error(named, "`SoA<T>` requires `T` to be a known record type");
      return elem;
    }

    const auto qname = QualifyType(named->name.text);
    if (const auto it = soa_aliases_.find(qname); it != soa_aliases_.end()) {
      if (const auto rec_it = records_.find(it->second); rec_it != records_.end())
        return &rec_it->second;
    }
  } else if (const auto* qual = type_node->As<cst::QualifiedType>()) {
    if (const auto mod_it = module_aliases_.find(qual->qualifier.text); mod_it != module_aliases_.end()) {
      const auto qname = mod_it->second->prefix + qual->member.GetValue();
      if (const auto it = soa_aliases_.find(qname); it != soa_aliases_.end()) {
        if (const auto rec_it = records_.find(it->second); rec_it != records_.end())
          return &rec_it->second;
      }
    }
  }

  return nullptr;
}

auto ExprBuilder::BuildTypeDecl(const cst::TypeDecl* ctx) -> TypeDecl* {
  const auto saved_type_params = active_type_params_;

  std::vector<std::string> params{};
  for (const auto& param : ctx->type_params) {
    params.push_back(param.text);
    active_type_params_.insert(param.text);
  }

  const auto qname = Qualify(ctx->name.text);
  TypeExpr* lowered_def = BuildType(ctx->type);

  if (const auto* inner_soa = ResolveSoaRecordSpec(ctx->type))
    soa_aliases_[qname] = inner_soa->qualified_name;

  if (const auto* rec_ty = ctx->type ? ctx->type->As<cst::RecordType>() : nullptr) {
    std::unordered_set<std::string> ambiguous_fields{};

    RecordSpec spec{
        .qualified_name = qname,
        .type_params = params,
        .is_open = rec_ty->is_open,
        .row_name = rec_ty->row_name.text,
    };

    for (const auto* field_node : rec_ty->fields) {
      const auto* field = field_node->As<cst::Field>();
      if (!field)
        continue;

      if (field->is_embedded) {
        const RecordSpec* base_spec = ResolveRecordSpec(field->type);
        if (!base_spec)
          Error(field, "embedded field '" + field->name.text + "' must be a known record type");

        RecordFieldSpec embed_fspec{
            .name = field->name.text,
            .type = BuildType(field->type),
            .type_node = field->type,
            .default_value = nullptr,
            .optional = false,
            .is_embedded = true,
            .access_path = {field->name.text},
        };
        spec.direct_fields.push_back(embed_fspec);
        spec.resolved_fields[embed_fspec.name] = embed_fspec;

        for (const auto& [promoted_name, base_field] : base_spec->resolved_fields) {
          if (base_field.is_embedded)
            continue;

          if (const auto existing = spec.resolved_fields.find(promoted_name);
              existing != spec.resolved_fields.end() && existing->second.access_path.size() == 1)
            continue;

          if (spec.resolved_fields.contains(promoted_name)) {
            ambiguous_fields.insert(promoted_name);
            continue;
          }

          RecordFieldSpec promoted = base_field;
          promoted.access_path.insert(promoted.access_path.begin(), field->name.text);
          spec.resolved_fields[promoted_name] = std::move(promoted);
        }

        continue;
      }

      const bool is_opt = field->optional || IsOptionalTypeNode(field->type);
      RecordFieldSpec fspec{
          .name = field->name.text,
          .type = BuildType(field->type),
          .type_node = field->type,
          .default_value = field->default_value,
          .optional = is_opt,
          .is_embedded = false,
          .access_path = {field->name.text},
      };

      ambiguous_fields.erase(fspec.name);
      spec.resolved_fields[fspec.name] = fspec;
      spec.direct_fields.push_back(std::move(fspec));
    }

    for (const auto& amb : ambiguous_fields)
      spec.resolved_fields.erase(amb);

    if (!prefix_.empty() && info_ != nullptr)
      info_->records[ctx->name.text] = spec;

    records_[qname] = std::move(spec);
  }

  if (ctx->is_distinct || ctx->predicate != nullptr) {
    RefinedType spec{
        .name = qname,
        .is_distinct = ctx->is_distinct,
        .base_type_node = ctx->type,
    };

    if (const auto* base_named = ctx->type ? ctx->type->As<cst::NamedType>() : nullptr) {
      const auto base_qname = QualifyType(base_named->name.text);
      if (const auto it = type_refiner_.Find(base_qname); it != type_refiner_.end())
        spec.predicates.insert(spec.predicates.end(), it->second.predicates.begin(), it->second.predicates.end());
    }

    if (ctx->predicate != nullptr)
      spec.predicates.push_back(ctx->predicate);

    type_refiner_[qname] = std::move(spec);
    if (ctx->is_distinct)
      distinct_types_.insert(qname);
  }

  const auto decl = new TypeDecl(qname, std::move(params), lowered_def, BuildDirectives(ctx->directives));
  decl->SetDistinct(ctx->is_distinct);
  active_type_params_ = saved_type_params;
  return decl;
}

void ExprBuilder::CheckCanSuspendChannel(const cst::Node* where, std::string_view what) const {
  if (effect_scopes_.empty())
    Error(where, std::string(what) + " cannot be used at top level");

  const auto& eff = effect_scopes_.back();
  if (!eff.is_co)
    Error(where, std::string(what) + " suspends and can only be used inside a `co fn` (use `<?-` for non-blocking)");

  if (eff.in_defer)
    Error(where, std::string(what) + " cannot be used inside a `defer` block");

  if (current_function_name_ == "view")
    Error(where, "`view` must be pure and cannot perform channel operations");
}

auto ExprBuilder::BuildSelect(const cst::Select* rhs) -> SelectExpr* {
  SelectArmList arms{};
  bool has_default = false;

  for (const auto* arm_node : rhs->arms) {
    const auto* arm = arm_node->As<cst::SelectArm>();
    if (arm->mode == cst::SelectArm::kDefault) {
      if (has_default)
        Error(arm, "a `select` expression can have at most one `default` arm");
      has_default = true;
      arms.push_back(SelectArmExpr::NewDefault(nullptr, nullptr, nullptr, BuildSeq(arm->body)));
      continue;
    }

    LocalsScope arm_scope(this);
    LocalVariable* bound = nullptr;
    if (!arm->binding.missing && !arm->binding.text.empty()) {
      bound = CreateLocal(arm->binding.span, arm->binding.text);
      unused_tracker_.TrackLocal(bound, arm->binding);
    }

    if (arm->mode == cst::SelectArm::kRecv) {
      const auto* recv = arm->op->As<cst::ChannelRecv>();
      arms.push_back(SelectArmExpr::NewRecv(bound, Build(recv->value), nullptr, BuildSeq(arm->body)));
    } else {
      const auto* send = arm->op->As<cst::ChannelSend>();
      arms.push_back(SelectArmExpr::NewSend(bound, Build(send->channel), Build(send->value), BuildSeq(arm->body)));
    }
  }

  if (!has_default)
    CheckCanSuspendChannel(rhs, "blocking `select` without `default`");
  else if (current_function_name_ == "view")
    Error(rhs, "`view` must be pure and cannot use `select`");

  return SelectExpr::New(std::move(arms));
}

auto ExprBuilder::BuildSend(const cst::ChannelSend* rhs) -> SendExpr* {
  if (rhs->is_blocking)
    CheckCanSuspendChannel(rhs, "`<-` channel send");
  else if (current_function_name_ == "view")
    Error(rhs, "`view` must be pure and cannot send to channels");

  return SendExpr::New(Build(rhs->channel), Build(rhs->value), rhs->is_blocking);
}

auto ExprBuilder::BuildRecv(const cst::ChannelRecv* rhs) -> RecvExpr* {
  if (rhs->is_blocking)
    CheckCanSuspendChannel(rhs, "`<-` channel receive");
  else if (current_function_name_ == "view")
    Error(rhs, "`view` must be pure and cannot receive from channels");

  return RecvExpr::New(Build(rhs->value), rhs->is_blocking);
}

auto ExprBuilder::Build(const Node* node) -> Expr* {
#define FORWARD(Name) \
  case Node::k##Name: \
    return Build##Name(node->As<cst::Name>());

  switch (node->GetKind()) {
    case Node::kNumberLit:
      return Literal(NumberLiteral(node->span, node->As<cst::NumberLit>()->text, false));

    case Node::kChannelSend:
      return BuildSend(node->As<cst::ChannelSend>());

    case Node::kChannelRecv:
      return BuildRecv(node->As<cst::ChannelRecv>());

    case Node::kStringLit:
      return Literal(String::New(node->As<cst::StringLit>()->value));

    case Node::kTupleLit: {
      ExprList items{};
      for (const auto* item : node->As<cst::TupleLit>()->elements) {
        if (const auto* arg = item->As<cst::Arg>()) {
          items.push_back(expr::SpreadExpr::New(Build(arg->value)));
          continue;
        }

        items.push_back(Build(item));
      }

      return TupleExpr::New(std::move(items));
    }

    case Node::kSeqLit: {
      ExprList items{};
      for (const auto* item : node->As<cst::SeqLit>()->elements)
        items.push_back(Build(item));

      return ListExpr::New(std::move(items));
    }

    case Node::kRecordLit:
      return BuildRecord(node->As<cst::RecordLit>());

    case Node::kBoolLit:
      return Literal(node->As<cst::BoolLit>()->value ? Bool::True() : Bool::False());

    case Node::kNoneLit:
      return Literal(None::Get());

    case Node::kUnitLit:
      return Literal(BuildUnit(node->As<cst::UnitLit>(), false));

    case Node::kGivenExpr:
      return BuildGiven(node->As<cst::GivenExpr>());

    case Node::kVarRef: {
      const auto* ref = node->As<cst::VarRef>();
      if (ref->name.syntax_context > 0) {
        const auto scoped = ScopedName(ref->name);
        if (const auto local = GetScope()->GetLocalRecursive(scoped))
          return LoadLocal(local);
      }

      return LoadName(node, ref->name.text);
    }

    case Node::kVariantRef:
      return VariantExpr::New(QualifyVariant(node->As<cst::VariantRef>()->name.text));

    case Node::kIfExpr:
      return BuildIf(node->As<cst::IfExpr>());

    case Node::kTodoExpr:
      return BuildTodo(node->As<cst::TodoExpr>());

    case Node::kMatchExpr:
      return BuildMatch(node->As<cst::MatchExpr>());

    case Node::kForExpr:
      return BuildFor(node->As<cst::ForExpr>());

    case Node::kLambda:
      return BuildLambda(node->As<cst::Lambda>());

    case Node::kUiElement:
      return BuildUi(node->As<cst::UiElement>());

    case Node::kParen:
      return Build(node->As<cst::Paren>()->inner);

    case Node::kUnary: {
      const auto* unary = node->As<cst::Unary>();
      const auto op = unary->op == cst::Unary::kNeg ? UnaryOp::kMinus : UnaryOp::kBang;
      return UnaryExpr::New(op, Build(unary->operand));
    }

    case Node::kCast: {
      const auto* cast = node->As<cst::Cast>();
      return CastExpr::New(cast->target.text, Build(cast->value));
    }

    case Node::kMember:
      return BuildMember(node->As<cst::Member>());

    case Node::kCall:
      return BuildCallExpr(node->As<cst::Call>());

    case Node::kWhenExpr:
      return BuildWhen(node->As<cst::WhenExpr>());

    case Node::kPlaceholder: {
      if (const auto found = placeholder_names_.find(node); found != placeholder_names_.end())
        return LoadName(node, found->second);

      if (pipe_locals_.empty())
        Error(node, "`_` has no value here");

      return LoadName(node, pipe_locals_.back());
    }

    case Node::kRangeExpr:
      Unsupported(node, "a range");
      break;

      FORWARD(StringTemplate);
      FORWARD(Index);
      FORWARD(Pipe);
      FORWARD(PipeBack);
      FORWARD(RecordUpdate);
      FORWARD(PropagateError);
      FORWARD(ErrorCoalesce);
      FORWARD(MacroCall);
      FORWARD(Binary);
      FORWARD(Block);
      FORWARD(Select);
      FORWARD(PipeFork);
      FORWARD(StreamPipe);
      FORWARD(ChannelJoin);
      FORWARD(ChannelMerge);
      FORWARD(BlackholeSink);

    case Node::kIsExpr:
      return BuildIs(node->As<cst::IsExpr>());

#undef FORWARD
    default:
      Error(node, "failed to build expression");
  }
}

auto ExprBuilder::BuildImplies(const cst::Binary* val) -> Expr* {
  const auto lhs = Build(val->lhs);
  const auto rhs = Build(val->rhs);
  return BinaryExpr::New(BinaryOp::kOr, UnaryExpr::New(UnaryOp::kBang, lhs), rhs);
}

auto ExprBuilder::BuildBinary(const cst::Binary* binary) -> Expr* {
  if (binary->op == BinaryOp::kCoalesce)
    return BuildCoalesce(binary);

  if (IsComposeOp(binary->op))
    return BuildCompose(binary);

  if (binary->op == BinaryOp::kImplies)
    return BuildImplies(binary);

  BinaryOp op;
  switch (binary->op) {
    case BinaryOp::kAdd:
    case BinaryOp::kSub:
    case BinaryOp::kMul:
    case BinaryOp::kDiv:
    case BinaryOp::kLt:
    case BinaryOp::kLe:
    case BinaryOp::kGt:
    case BinaryOp::kGe:
    case BinaryOp::kEq:
    case BinaryOp::kNeq:
    case BinaryOp::kAnd:
    case BinaryOp::kOr:
    case BinaryOp::kMod:
      op = binary->op;
      break;

    default:
      break;
  }

  return BinaryExpr::New(op, Build(binary->lhs), Build(binary->rhs));
}

auto ExprBuilder::BuildWhen(const cst::WhenExpr* when) -> Expr* {
  return IfExpr::New(Build(when->condition), BuildSeq(when->body), ToSeq(Literal(None::Get())));
}

auto ExprBuilder::BuildCoalesce(const cst::Binary* binary) -> Expr* {
  const auto match = MatchExpr::New(Build(binary->lhs))->AsMatch();

  {
    LocalsScope arm_scope(this);
    const auto name = "%coalesce" + std::to_string(pipe_count_++);
    const auto pattern = VariantPatternExpr::New("Some", BindingPatternExpr::New(CreateLocal(binary->span, name)));
    match->AppendCase(CaseExpr::New(pattern, ToSeq(LoadName(binary->lhs, name)))->AsCase());
  }

  match->SetWildcard(BuildSeq(binary->rhs));
  return static_cast<Expr*>(match);
}

auto ExprBuilder::BuildOptionalChain(const cst::Node* object, const cst::Node* where,
                                     const std::function<Expr*(Expr* object)>& build) -> Expr* {
  const auto match = MatchExpr::New(Build(object))->AsMatch();

  {
    LocalsScope arm_scope(this);
    const auto name = "%optional" + std::to_string(pipe_count_++);
    const auto pattern = VariantPatternExpr::New("Some", BindingPatternExpr::New(CreateLocal(where->span, name)));
    match->AppendCase(CaseExpr::New(pattern, ToSeq(build(LoadName(object, name))))->AsCase());
  }

  match->SetWildcard(ToSeq(Literal(None::Get())));
  return static_cast<Expr*>(match);
}

auto ExprBuilder::BuildIndex(const cst::Index* ctx) -> Expr* {
  if (ctx->index->Is<cst::RangeExpr>())
    Unsupported(ctx->index, "slicing");

  if (ctx->optional) {
    return BuildOptionalChain(ctx->object, ctx, [&](Expr* object) {
      return IndexExpr::New(object, Build(ctx->index));
    });
  }

  if (!ctx->optional) {
    if (const auto* var = ctx->object->As<cst::VarRef>()) {
      if (const auto* local = GetScope()->GetLocalRecursive(var->name.text)) {
        if (const auto soa_it = local_soa_types_.find(local); soa_it != local_soa_types_.end()) {
          const auto& elem_spec = records_.at(soa_it->second);

          LocalsScope gather_scope(this);
          const auto soa_tmp_name = "%soa" + std::to_string(pipe_count_++);
          const auto idx_tmp_name = "%soa_idx" + std::to_string(pipe_count_++);
          auto* soa_local = CreateLocal(ctx->object->span, soa_tmp_name);
          auto* idx_local = CreateLocal(ctx->index->span, idx_tmp_name);

          ExprList seq{};
          seq.push_back(StoreLocalExpr::New(soa_local, Build(ctx->object)));
          seq.push_back(StoreLocalExpr::New(idx_local, Build(ctx->index)));

          std::unordered_map<std::string, Expr*> gathered{};
          for (const auto& [fname, fspec] : elem_spec.resolved_fields) {
            if (fspec.is_embedded)
              continue;

            const auto col_prop = Property::FindOrCreate(String::New(fname), Type::NoneType());
            Expr* col_seq = GetPropertyExpr::New(LoadLocalExpr::New(soa_local), col_prop, false);
            gathered[fname] = IndexExpr::New(col_seq, LoadLocalExpr::New(idx_local));
          }

          seq.push_back(BuildRecordFromValues(ctx, &elem_spec, gathered));
          return SeqExpr::New(std::move(seq));
        }
      }
    }
  }

  const auto object = Build(ctx->object);
  const auto index = Build(ctx->index);
  if (const auto constant = constant_folder_.Fold(index); constant && constant->kind == Constant::kInt) {
    if (constant->integer < 0) {
      Error(ctx->index,
            "index " + std::to_string(constant->integer) + " is out of range: negative positions are not allowed");
    }

    if (object->IsList() && static_cast<size_t>(constant->integer) >= object->AsList()->GetChildren().size()) {
      Error(ctx->index, "index " + std::to_string(constant->integer) + " is out of range for a Seq of " +
                            std::to_string(object->AsList()->GetChildren().size()));
    }

    if (object->IsTuple() && static_cast<size_t>(constant->integer) >= object->AsTuple()->GetChildren().size()) {
      Error(ctx->index, "index " + std::to_string(constant->integer) + " is out of range for a Tuple of " +
                            std::to_string(object->AsTuple()->GetChildren().size()));
    }
  }

  return IndexExpr::New(object, index);
}

auto ExprBuilder::BuildIs(const cst::IsExpr* is) -> Expr* {
  const auto match = MatchExpr::New(Build(is->value))->AsMatch();
  LocalsScope arm_scope(this);
  const auto pattern = BuildPattern(is->pattern);
  if (!pattern->IsWildcardPattern())
    match->AppendCase(CaseExpr::New(pattern, ToSeq(Literal(Bool::True())))->AsCase());

  match->SetWildcard(ToSeq(Literal(pattern->IsWildcardPattern() ? Bool::True() : Bool::False())));
  return static_cast<Expr*>(match);
}

auto ExprBuilder::BuildStringTemplate(const cst::StringTemplate* ctx) -> Expr* {
  Expr* result = nullptr;
  const auto append = [&result](Expr* part) {
    result = result ? BinaryExpr::New(BinaryOp::kAdd, result, part) : part;
  };

  for (size_t idx = 0; idx < ctx->exprs.size(); idx++) {
    if (!ctx->texts[idx].empty())
      append(Literal(String::New(ctx->texts[idx])));

    append(UnaryExpr::NewStringify(Build(ctx->exprs[idx])));
  }

  if (!ctx->texts.back().empty())
    append(Literal(String::New(ctx->texts.back())));

  return result;
}

auto ExprBuilder::BuildMember(const cst::Member* ctx) -> Expr* {
  const auto member = ctx->member.GetValue();

  if (benchmark_builder_.InBenchmark() && ctx->object->Is<cst::VarRef>()) {
    const auto local = GetScope()->GetLocalRecursive(ctx->object->As<cst::VarRef>()->name.text);
    if (local != nullptr && local == benchmark_builder_.GetActiveBenchmarkState() && member == "iterations")
      Error(ctx, "`iterations` can only be used as the iterable of a `for` loop: `for i in " + TextOf(ctx->object) +
                     ".iterations => ...`");
  }

  if (ctx->object->Is<cst::VarRef>() || ctx->object->Is<cst::VariantRef>()) {
    const auto base = TextOf(ctx->object);
    if (use_aliases_.contains(base))
      return ResolveImport(ctx, base, member);
  }

  if (ctx->object->Is<cst::Placeholder>()) {
    if (active_refined_witness_ != nullptr) {
      const auto m_it = active_refined_witness_->methods.find(member);
      if (m_it == active_refined_witness_->methods.end())
        Error(ctx, "concept has no method named '" + member + "'");

      return LoadExactName(ctx, std::string(m_it->second->GetName()->GetData()));
    }

    if (active_refined_handler_ != nullptr) {
      for (const auto& arm : active_refined_handler_->arms) {
        if (arm.op_name == member) {
          LambdaExpr::ParamList lam_params(arm.params.begin(), arm.params.end());
          return LambdaExpr::New(std::move(lam_params), ToSeq(arm.body));
        }
      }

      Error(ctx, "command '" + active_refined_handler_->cmd_name + "' has no operation named '" + member + "'");
    }
  }

  if (const auto* idx_node = ctx->object->As<cst::Index>(); idx_node && !idx_node->optional && !ctx->optional) {
    if (const auto* var = idx_node->object->As<cst::VarRef>()) {
      if (const auto* local = GetScope()->GetLocalRecursive(var->name.text)) {
        if (const auto soa_it = local_soa_types_.find(local); soa_it != local_soa_types_.end()) {
          const auto& elem_spec = records_.at(soa_it->second);
          if (!elem_spec.resolved_fields.contains(member))
            Error(ctx, "record '" + elem_spec.qualified_name + "' has no field named '" + member + "'");

          Expr* soa_obj = Build(idx_node->object);
          const auto col_prop = Property::FindOrCreate(String::New(member), Type::NoneType());
          Expr* col_seq = GetPropertyExpr::New(soa_obj, col_prop, false);
          return IndexExpr::New(col_seq, Build(idx_node->index));
        }
      }
    }
  }

  const auto target = Build(ctx->object);
  const auto property = Property::FindOrCreate(String::New(member), Type::NoneType());

  if (const auto* var = ctx->object->As<cst::VarRef>()) {
    if (const auto* local = GetScope()->GetLocalRecursive(var->name.text)) {
      if (const auto ty_it = local_record_types_.find(local); ty_it != local_record_types_.end()) {
        if (const auto rec_it = records_.find(ty_it->second); rec_it != records_.end()) {
          if (rec_it->second.ambiguous_fields.contains(member))
            Error(ctx, "field '" + member + "' is ambiguous in record '" + rec_it->second.qualified_name + "'");

          if (const auto f_it = rec_it->second.resolved_fields.find(member);
              f_it != rec_it->second.resolved_fields.end() && f_it->second.access_path.size() > 1) {
            Expr* cur = target;
            for (size_t i = 0; i < f_it->second.access_path.size(); ++i) {
              const auto prop = Property::FindOrCreate(String::New(f_it->second.access_path[i]), Type::NoneType());
              cur = GetPropertyExpr::New(cur, prop, i == 0 ? ctx->optional : false);
            }

            return cur;
          }
        }
      }
    }
  }

  return GetPropertyExpr::New(target, property, ctx->optional);
}

auto ExprBuilder::BuildCompose(const cst::Binary* binary) -> Expr* {
  struct Step {
    const cst::Node* stage;
    PipeMode mode;
  };

  std::vector<Step> steps{};
  const cst::Node* node = binary;
  const bool forward = IsForwardOp(binary->op);
  while (const auto* chain = node->As<cst::Binary>()) {
    if (!IsComposeOp(chain->op) || IsForwardOp(chain->op) != forward)
      break;

    steps.push_back({chain->rhs, ToPipeMode(chain->op)});
    node = chain->lhs;
  }

  if (forward) {
    std::reverse(steps.begin(), steps.end());
    LocalsScope lambda_scope(this);
    const auto name = "%compose" + std::to_string(pipe_count_++);
    const auto param = CreateLocal(binary->span, name);
    Expr* value = ApplyStage(LoadName(binary, name), node, binary->span);
    for (const auto& step : steps) {
      value = ApplyPipeMode(value, step.mode, binary->span, [&](Expr* v) {
        return ApplyStage(v, step.stage, binary->span);
      });
    }

    return LambdaExpr::New(LambdaExpr::ParamList{param}, ToSeq(value));
  } else {
    // Backward composition: `f <? g << x` -> applies `g` (via `<<`), then `f` (via `<?`)
    std::vector<const cst::Node*> nodes{node};
    std::vector<PipeMode> modes{};
    for (auto it = steps.rbegin(); it != steps.rend(); ++it) {
      nodes.push_back(it->stage);
      modes.push_back(it->mode);
    }

    LocalsScope lambda_scope(this);
    const auto name = "%compose" + std::to_string(pipe_count_++);
    const auto param = CreateLocal(binary->span, name);
    Expr* value = LoadName(binary, name);
    for (size_t i = nodes.size(); i-- > 0;) {
      if (i == nodes.size() - 1) {
        value = ApplyStage(value, nodes[i], binary->span);
      } else {
        value = ApplyPipeMode(value, modes[i], binary->span, [&](Expr* v) {
          return ApplyStage(v, nodes[i], binary->span);
        });
      }
    }

    return LambdaExpr::New(LambdaExpr::ParamList{param}, ToSeq(value));
  }
}

auto ParseHexChannel(char hi, char lo) -> std::optional<float> {
  const auto hex_val = [](char c) -> std::optional<uint8_t> {
    if (c >= '0' && c <= '9')
      return static_cast<uint8_t>(c - '0');

    if (c >= 'a' && c <= 'f')
      return static_cast<uint8_t>(c - 'a' + 10);

    if (c >= 'A' && c <= 'F')
      return static_cast<uint8_t>(c - 'A' + 10);

    return std::nullopt;
  };

  const auto h = hex_val(hi);
  const auto l = hex_val(lo);
  if (!h || !l)
    return std::nullopt;

  return static_cast<float>((*h << 4) | *l) / 255.0f;
}

auto ParseRgbaLiteral(std::string_view text) -> RgbaColor* {
  if (text.empty())
    return nullptr;

  if (text.front() == '#') {
    const auto hex = text.substr(1);
    if (hex.size() == 3 || hex.size() == 4) {
      const auto r = ParseHexChannel(hex[0], hex[0]);
      const auto g = ParseHexChannel(hex[1], hex[1]);
      const auto b = ParseHexChannel(hex[2], hex[2]);
      const auto a = hex.size() == 4 ? ParseHexChannel(hex[3], hex[3]) : std::optional<float>{1.0f};
      if (!r || !g || !b || !a)
        return nullptr;

      return RgbaColor::New({*r, *g, *b, *a});
    }

    if (hex.size() == 6 || hex.size() == 8) {
      const auto r = ParseHexChannel(hex[0], hex[1]);
      const auto g = ParseHexChannel(hex[2], hex[3]);
      const auto b = ParseHexChannel(hex[4], hex[5]);
      const auto a = hex.size() == 8 ? ParseHexChannel(hex[6], hex[7]) : std::optional<float>{1.0f};
      if (!r || !g || !b || !a)
        return nullptr;

      return RgbaColor::New({*r, *g, *b, *a});
    }

    return nullptr;
  }

  if (text == "transparent")
    return RgbaColor::New({0.0f, 0.0f, 0.0f, 0.0f});
  else if (text == "black")
    return RgbaColor::New({0.0f, 0.0f, 0.0f, 1.0f});
  else if (text == "white")
    return RgbaColor::New({1.0f, 1.0f, 1.0f, 1.0f});
  else if (text == "red")
    return RgbaColor::New({1.0f, 0.0f, 0.0f, 1.0f});
  else if (text == "green")
    return RgbaColor::New({0.0f, 1.0f, 0.0f, 1.0f});
  else if (text == "blue")
    return RgbaColor::New({0.0f, 0.0f, 1.0f, 1.0f});
  else if (text == "yellow")
    return RgbaColor::New({1.0f, 1.0f, 0.0f, 1.0f});
  else if (text == "cyan")
    return RgbaColor::New({0.0f, 1.0f, 1.0f, 1.0f});
  else if (text == "magenta")
    return RgbaColor::New({1.0f, 0.0f, 1.0f, 1.0f});
  else if (text == "gray")
    return RgbaColor::New({0.5f, 0.5f, 0.5f, 1.0f});
  else if (text == "orange")
    return RgbaColor::New({1.0f, 0.64705884f, 0.0f, 1.0f});
  else if (text == "purple")
    return RgbaColor::New({0.5019608f, 0.0f, 0.5019608f, 1.0f});

  return nullptr;
}

auto ParseHexColor(std::string_view text) -> RgbaColor* {
  if (!text.empty() && text.front() == '#')
    text.remove_prefix(1);

  if (text.size() == 3 || text.size() == 4) {
    const auto r = ParseHexChannel(text[0], text[0]);
    const auto g = ParseHexChannel(text[1], text[1]);
    const auto b = ParseHexChannel(text[2], text[2]);
    const auto a = text.size() == 4 ? ParseHexChannel(text[3], text[3]) : std::optional<float>{1.0f};
    if (!r || !g || !b || !a)
      return nullptr;

    return RgbaColor::New({*r, *g, *b, *a});
  }

  if (text.size() == 6 || text.size() == 8) {
    const auto r = ParseHexChannel(text[0], text[1]);
    const auto g = ParseHexChannel(text[2], text[3]);
    const auto b = ParseHexChannel(text[4], text[5]);
    const auto a = text.size() == 8 ? ParseHexChannel(text[6], text[7]) : std::optional<float>{1.0f};
    if (!r || !g || !b || !a)
      return nullptr;

    return RgbaColor::New({*r, *g, *b, *a});
  }

  return nullptr;
}

auto ExprBuilder::BuildResume(const cst::Call* ctx, ExprList args) -> ResumeExpr* {
  if (args.size() != 1)
    Error(ctx, std::format("`resume` takes exactly 1 argument, got {}", args.size()));

  if (saw_resume_in_arm_)
    Error(ctx, "`resume` can only be called once per handler arm (single-shot continuations only)");

  saw_resume_in_arm_ = true;
  return ResumeExpr::New(args[0]);
}

auto ExprBuilder::ResolveScopedCloserCall(const cst::Node* where, const cst::Node* inner_type_node,
                                          LocalVariable* target_local) -> Expr* {
  if (inner_type_node != nullptr && inner_type_node->Is<cst::ChanType>()) {
    if (current_function_name_ == "view")
      Error(where, "`view` must be pure and cannot close channels");
    return SeqExpr::New({CloseExpr::New(LoadLocalExpr::New(target_local)), Literal(None::Get())});
  }

  const auto qclose = Qualify("close");
  if (fn_decls_.contains(qclose) || generic_functions_.contains(qclose)) {
    Expr* arg = LoadLocal(target_local);
    if (generic_functions_.contains(qclose))
      return BuildCall(LoadExactName(where, qclose), {arg}, where);

    return BuildCall(LoadExactName(where, qclose), {arg}, where);
  }

  if (!prefix_.empty() && fn_decls_.contains("close"))
    return BuildCall(LoadExactName(where, qclose), {LoadLocalExpr::New(target_local)}, where);

  Error(where, "no `close` function found for `" + TextOf(inner_type_node) + "`; define `fn close(v: " +
                   TextOf(inner_type_node) + "): None` or initialize with `scoped(val, witness)`");
}

auto ExprBuilder::TryBuildScopedBinding(const cst::Binding* binding, std::vector<DeferExpr*>& deferred)
    -> std::optional<StoreLocalExpr*> {
  const auto* annot_named = binding->annotation ? binding->annotation->As<cst::NamedType>() : nullptr;
  const bool has_scoped_annot = annot_named != nullptr && annot_named->name.text == "Scoped";

  const auto* init_call = binding->value ? binding->value->As<cst::Call>() : nullptr;
  const auto* init_callee = init_call && init_call->callee ? init_call->callee->As<cst::VarRef>() : nullptr;
  const bool has_scoped_call = init_callee != nullptr && init_callee->name.text == "scoped";

  if (!has_scoped_annot && !has_scoped_call)
    return std::nullopt;

  if (!binding->is_let)
    Error(binding, "`Scoped<T>` can only be used with `let` bindings");

  if (binding->pattern != nullptr)
    Error(binding, "`Scoped<T>` does not support destructuring patterns");

  if (GetScope() == module_scope_)
    Error(binding, "`Scoped<T>` cannot be used for top-level module bindings");

  if (binding->name.text == "_")
    Error(binding->name.span, "`Scoped<T>` binding cannot be discarded with `_`");

  if (!binding->name.text.empty() && std::isupper(static_cast<unsigned char>(binding->name.text.front())))
    Error(binding->name.span, "capitalized name `" + binding->name.text + "` cannot be used for a `Scoped` binding");

  const cst::Node* inner_type_node = nullptr;
  if (has_scoped_annot) {
    if (annot_named->is_optional)
      Error(annot_named, "`Scoped<T>?` is not supported; unwrap the value before wrapping in `Scoped<T>`");

    if (annot_named->args.size() != 1)
      Error(annot_named, "`Scoped<T>` requires exactly 1 type argument");

    inner_type_node = annot_named->args[0];
  }

  Expr* init_value = nullptr;
  Expr* deferred_call = nullptr;
  LocalVariable* local = nullptr;

  if (has_scoped_call) {
    if (init_call->optional || init_call->HasPlaceholder())
      Error(init_call, "`scoped(...)` cannot use optional calls or `_` placeholders");

    if (init_call->args.size() != 2)
      Error(init_call,
            "`scoped` expects 2 arguments `(value, close_witness)`, got " + std::to_string(init_call->args.size()));

    if (init_call->type_args.size() > 1)
      Error(init_call, "`scoped` takes at most 1 type argument `<T>`");

    if (inner_type_node == nullptr && init_call->type_args.size() == 1)
      inner_type_node = init_call->type_args[0];

    const auto unwrap_arg = [](const cst::Node* arg_node) -> const cst::Node* {
      if (const auto* arg = arg_node->As<cst::Arg>(); arg && arg->form == cst::Arg::kPositional)
        return arg->value;

      return arg_node;
    };

    const cst::Node* val_node = unwrap_arg(init_call->args[0]);
    const cst::Node* witness_node = unwrap_arg(init_call->args[1]);

    const RecordSpec* prev_expected = expected_record_spec_;
    const RecordSpec* prev_soa = expected_soa_spec_;
    if (inner_type_node != nullptr) {
      expected_record_spec_ = ResolveRecordSpec(inner_type_node);
      expected_soa_spec_ = ResolveSoaRecordSpec(inner_type_node);
    }

    init_value = Build(val_node);
    expected_record_spec_ = prev_expected;
    expected_soa_spec_ = prev_soa;

    if (auto* chan_new = init_value->AsChanNew(); chan_new && inner_type_node != nullptr) {
      if (const auto* chan_annot = inner_type_node->As<cst::ChanType>())
        chan_new->SetElement(BuildType(chan_annot->inner));
    }

    if (inner_type_node != nullptr)
      init_value = type_refiner_.EnforceRefinement(val_node, inner_type_node, init_value);

    local = DeclareLocal(binding->name.span, ScopedName(binding->name));
    scoped_locals_.insert(local);

    std::optional<std::string> witness_name{};
    if (const auto* w_variant = witness_node->As<cst::VariantRef>())
      witness_name = w_variant->name.text;
    else if (const auto* w_var = witness_node->As<cst::VarRef>())
      witness_name = w_var->name.text;

    if (witness_name.has_value()) {
      if (const auto w_it = witnesses_.find(*witness_name); w_it != witnesses_.end()) {
        if (w_it->second.methods.size() != 1)
          Error(witness_node, "witness `" + *witness_name + "` is not a valid `Close<T>` single-method witness");

        const auto fn_name = std::string(w_it->second.methods.begin()->second->GetName()->GetData());
        deferred_call = BuildCall(LoadExactName(witness_node, fn_name), {LoadLocalExpr::New(local)}, init_call);
      }
    } else if (const auto* w_mem = witness_node->As<cst::Member>()) {
      if (const auto* head = w_mem->object ? w_mem->object->As<cst::VarRef>() : nullptr) {
        if (const auto mod_it = module_aliases_.find(head->name.text); mod_it != module_aliases_.end()) {
          const auto w_it = mod_it->second->witnesses.find(w_mem->member.text);
          if (w_it != mod_it->second->witnesses.end()) {
            if (!InTest() && !mod_it->second->pub_witnesses.contains(w_mem->member.text))
              Error(witness_node,
                    "witness `" + w_mem->member.text + "` is private to module `" + head->name.text + "`");

            const auto fn_name = std::string(w_it->second.methods.begin()->second->GetName()->GetData());
            deferred_call = BuildCall(LoadExactName(witness_node, fn_name), {LoadLocalExpr::New(local)}, init_call);
          }
        }
      }
    }

    if (deferred_call == nullptr) {
      if (const auto* w_variant = witness_node->As<cst::VariantRef>())
        Error(witness_node, "undefined `Close<T>` witness `" + w_variant->name.text + "`");

      Expr* closer_fn = Build(witness_node);
      if (!closer_fn->IsLoadLocal()) {
        const auto fn_tmp = "%scoped_close" + std::to_string(pipe_count_++);
        const auto fn_local = DeclareLocal(witness_node->span, fn_tmp);
        init_value = SeqExpr::New({StoreLocalExpr::New(fn_local, closer_fn), init_value});
        closer_fn = LoadLocalExpr::New(fn_local);
      }

      deferred_call = BuildCall(closer_fn, {LoadLocalExpr::New(local)}, init_call);
    }
  } else {
    const RecordSpec* prev_expected = expected_record_spec_;
    const RecordSpec* prev_soa = expected_soa_spec_;
    expected_record_spec_ = ResolveRecordSpec(inner_type_node);
    expected_soa_spec_ = ResolveSoaRecordSpec(inner_type_node);

    init_value = Build(binding->value);
    expected_record_spec_ = prev_expected;
    expected_soa_spec_ = prev_soa;

    if (auto* chan_new = init_value->AsChanNew()) {
      if (const auto* chan_annot = inner_type_node->As<cst::ChanType>())
        chan_new->SetElement(BuildType(chan_annot->inner));
    }

    init_value = type_refiner_.EnforceRefinement(binding->value, inner_type_node, init_value);

    local = DeclareLocal(binding->name.span, ScopedName(binding->name));
    scoped_locals_.insert(local);

    deferred_call = ResolveScopedCloserCall(binding, inner_type_node, local);
  }

  // Attach record/SoA metadata so field access (`user.name`) works identically to `let user: User`
  if (inner_type_node != nullptr) {
    if (const auto* soa_spec = ResolveSoaRecordSpec(inner_type_node))
      local_soa_types_[local] = soa_spec->qualified_name;

    if (const auto* rspec = ResolveRecordSpec(inner_type_node))
      local_record_types_[local] = rspec->qualified_name;
  } else if (const auto* val_rec =
                 has_scoped_call ? init_call->args[0]->As<cst::RecordLit>() : binding->value->As<cst::RecordLit>();
             val_rec && val_rec->has_name) {
    const auto qname = QualifyType(val_rec->name.text);
    if (records_.contains(qname))
      local_record_types_[local] = qname;
  }

  unused_tracker_.TrackLocal(local, binding->name, binding->is_ghost || ghost_.InGhostContext());

  auto* store = StoreLocalExpr::New(local, init_value);
  if (inner_type_node != nullptr)
    store->SetAnnotation(BuildType(inner_type_node));

  store->SetDirectives(BuildDirectives(binding->directives));

  deferred.push_back(DeferExpr::New(deferred_call, binding->span, /*desugared=*/true));
  return store;
}

auto ExprBuilder::BuildCallExpr(const cst::Call* ctx) -> Expr* {
  if (ctx != partial_ && pipe_locals_.empty() && ctx->HasPlaceholder())
    return BuildPartial(ctx);

  if (ctx->optional) {
    return BuildOptionalChain(ctx->callee, ctx, [&](Expr* callee) {
      return BuildCall(callee, BuildArgs(ctx->args));
    });
  }

  if (const auto* variant = ctx->callee->As<cst::VariantRef>()) {
    const auto& name = variant->name.text;
    const auto qtype = QualifyType(name);

    // Distinct type constructor: `UserId(42)`
    if (distinct_types_.contains(qtype)) {
      const auto args = BuildArgs(ctx->args);
      if (args.size() != 1)
        Error(ctx, "distinct type constructor '" + name + "' takes exactly 1 argument");

      Expr* checked = type_refiner_.EnforceRefinementByName(ctx->args[0], qtype, args.front());
      return CastExpr::New(qtype, checked);
    }

    const auto args = BuildArgs(ctx->args);
    if (args.size() != 1)
      Error(ctx, "variant '" + name + "' takes exactly one payload");

    return VariantExpr::New(QualifyVariant(name), args.front());
  }

  if (const auto* member = ctx->callee->As<cst::Member>()) {
    const auto* head = member->object ? member->object->As<cst::VarRef>() : nullptr;
    const auto module = head ? module_aliases_.find(head->name.text) : module_aliases_.end();
    if (module != module_aliases_.end()) {
      const auto& mname = member->member.text;
      if (module->second->variants.contains(mname)) {
        if (!InTest() && !module->second->pub_variants.contains(mname))
          Error(ctx, "variant '" + mname + "' belongs to a private type in module '" + head->name.text + "'");

        if (!InTest() && module->second->sealed_types.contains(mname))
          Error(ctx, "cannot construct variant '" + mname + "' of sealed type outside its defining module");

        const auto args = BuildArgs(ctx->args);
        if (args.size() != 1)
          Error(ctx, "variant '" + mname + "' takes exactly one payload");

        return VariantExpr::New(module->second->prefix + mname, args.front());
      }

      if (module->second->types.contains(mname)) {
        if (!InTest() && !module->second->pub_types.contains(mname))
          Error(ctx, "type '" + mname + "' is private to module '" + head->name.text + "'");

        if (!InTest() && module->second->sealed_types.contains(mname))
          Error(ctx,
                "cannot construct sealed type '" + head->name.text + "." + mname + "' outside its defining module");

        const auto qtype = module->second->prefix + mname;
        if (distinct_types_.contains(qtype)) {
          const auto args = BuildArgs(ctx->args);
          if (args.size() != 1)
            Error(ctx, "distinct type constructor '" + mname + "' takes exactly 1 argument");

          Expr* checked = type_refiner_.EnforceRefinementByName(ctx->args[0], qtype, args.front());
          return CastExpr::New(qtype, checked);
        }
      }
    }
  }

  if (const auto* var = ctx->callee->As<cst::VarRef>()) {
    const auto& name = var->name.text;

    if (name == "clone") {
      if (ctx->args.size() != 1)
        Error(ctx, std::format("`clone` takes exactly 1 argument, got {}", ctx->args.size()));

      return CloneExpr::New(Build(ctx->args[0]));
    }

    if (name == "scoped")
      Error(ctx, "`scoped(...` can only be used as the initializer of a local `let` binding");

    if (name == "spawn") {
      if (current_function_name_ == "view")
        Error(ctx, "`view` must be pure and cannot spawn coroutines");

      if (ctx->args.size() != 1)
        Error(ctx, std::format("`spawn` takes exactly 1 argument, got {}", ctx->args.size()));

      EffectScope spawn_eff{};
      spawn_eff.is_co = true;
      effect_scopes_.push_back(std::move(spawn_eff));
      Expr* task_expr = Build(ctx->args[0]);
      effect_scopes_.pop_back();

      return BuildCall(ResolveBuiltin(ctx->span, "spawn"), {task_expr}, ctx);
    }

    if (name == "channel") {
      if (current_function_name_ == "view")
        Error(ctx, "`view` must be pure and cannot create channels");

      if (ctx->args.size() > 1)
        Error(ctx, std::format("`channel` takes at most 1 argument (capacity), got {}", ctx->args.size()));

      Expr* cap = ctx->args.empty() ? Literal(Int::New(0)) : Build(ctx->args[0]);
      return ChanNewExpr::New(new NamedTypeExpr("Any"), cap);
    }

    // `close(ch)` -> `None!`
    if (name == "close") {
      if (current_function_name_ == "view")
        Error(ctx, "`view` must be pure and cannot close channels");

      if (ctx->args.size() != 1)
        Error(ctx, std::format("`close` takes exactly 1 channel argument, got {}", ctx->args.size()));

      return CloseExpr::New(Build(ctx->args[0]));
    }

    if (name == "hex") {
      const auto args = BuildArgs(ctx->args);
      if (args.size() != 1)
        Error(ctx, "'hex' takes exactly 1 string argument, got " + std::to_string(args.size()));

      const auto* lit = args[0]->AsLiteral();
      const auto* str = lit ? dynamic_cast<String*>(lit->GetValue()) : nullptr;
      if (!str)
        Error(ctx, "'hex' expects a string literal like hex(\"#RRGGBB\") or hex(\"#RRGGBBAA\")");

      auto* rgba = ParseHexColor(str->GetValue());
      if (!rgba)
        Error(ctx, "invalid hex color '" + str->GetValue() + "'");

      return Literal(rgba);
    }

    struct ColorCallSpec {
      ColorModel model;
      bool has_alpha;
    };
    const auto spec = [&]() -> std::optional<ColorCallSpec> {
      if (name == "rgb")
        return ColorCallSpec{ColorModel::kRgbaColor, false};
      else if (name == "rgba")
        return ColorCallSpec{ColorModel::kRgbaColor, true};
      else if (name == "hsl")
        return ColorCallSpec{ColorModel::kHslaColor, false};
      else if (name == "hsla")
        return ColorCallSpec{ColorModel::kHslaColor, true};
      else if (name == "hsb")
        return ColorCallSpec{ColorModel::kHsbaColor, false};
      else if (name == "hsba")
        return ColorCallSpec{ColorModel::kHsbaColor, true};

      return std::nullopt;
    }();

    if (spec) {
      const auto args = BuildArgs(ctx->args);
      if (args.size() == 1 && !spec->has_alpha)
        return CastColorExpr::New(spec->model, args[0]);

      const size_t expected = spec->has_alpha ? 4 : 3;
      if (args.size() != expected) {
        Error(ctx,
              "'" + name + "' takes " + std::to_string(expected) + " argument(s), got " + std::to_string(args.size()));
      }

      Expr* alpha = spec->has_alpha ? args[3] : Literal(Float::New(1.0));
      return NewColorExpr::New(spec->model, args[0], args[1], args[2], alpha);
    }

    const auto math_spec = [&]() -> std::optional<std::pair<MathOp, size_t>> {
      if (name == "lerp")
        return std::make_pair(MathOp::kLerp, 3);
      else if (name == "clamp")
        return std::make_pair(MathOp::kClamp, 3);
      else if (name == "dot")
        return std::make_pair(MathOp::kDot, 2);
      else if (name == "length")
        return std::make_pair(MathOp::kLength, 1);
      else if (name == "normalize")
        return std::make_pair(MathOp::kNormalize, 1);

      return std::nullopt;
    }();

    if (math_spec) {
      const auto args = BuildArgs(ctx->args);
      if (args.size() != math_spec->second)
        Error(ctx, "'" + name + "' takes " + std::to_string(math_spec->second) + " argument(s), got " +
                       std::to_string(args.size()));

      return MathCallExpr::New(math_spec->first, args);
    }

    if (name == "cancel" && (in_with_arm_ || (!effect_scopes_.empty() && effect_scopes_.back().is_co))) {
      if (!ctx->args.empty())
        Error(ctx, "`cancel` takes 0 arguments");

      return CancelExpr::New();
    }

    if (name == "resume" && in_with_arm_)
      return BuildResume(ctx, BuildArgs(ctx->args));

    if (name == "keep" || name == "pause" || name == "resume")
      return benchmark_builder_.BuildBenchmarkBuiltin(ctx, name, BuildArgs(ctx->args));

    if (const auto op_it = command_ops_.find(name); op_it != command_ops_.end()) {
      const auto& op = op_it->second;
      if (ctx->args.size() != op.param_types.size())
        Error(ctx, "command operation '" + name + "' expects " + std::to_string(op.param_types.size()) +
                       " argument(s), got " + std::to_string(ctx->args.size()));

      if (effect_scopes_.empty())
        Error(ctx, "command operation '" + name + "' cannot be called at top level");

      auto& eff = effect_scopes_.back();
      if (op.is_co && !eff.is_co)
        Error(ctx, "cannot call suspending operation '" + name + "' inside synchronous function '" +
                       std::string(current_function_name_) + "'; mark it as `co fn`");

      if (op.is_co && eff.in_defer)
        Error(ctx, "cannot call suspending operation '" + name + "' inside a `defer` block");

      if (current_function_name_ == "view")
        Error(ctx, "`view` must be pure and cannot use command '" + op.cmd_name + "'");

      eff.observed_cmds.insert(op.cmd_name);
      if (eff.has_explicit_uses && !eff.allowed_cmds.contains(op.cmd_name))
        Error(ctx, "function '" + std::string(current_function_name_) + "' uses command '" + op.cmd_name +
                       "', which is not declared in its `uses` clause");

      return PerformExpr::New(op.cmd_name, op.op_name, op.is_co, op.is_extern, BuildArgs(ctx->args));
    }
  }

  if (const auto* var = ctx->callee->As<cst::VarRef>()) {
    const auto qname = Qualify(var->name.text);
    if (generic_functions_.contains(qname))
      return call_specializer_.SpecializeGenericCall(ctx, qname, ctx->args);
  }

  if (const auto* member = ctx->callee->As<cst::Member>()) {
    if (const auto* head = member->object ? member->object->As<cst::VarRef>() : nullptr) {
      if (const auto mod_it = module_aliases_.find(head->name.text); mod_it != module_aliases_.end()) {
        const auto qname = mod_it->second->prefix + member->member.text;
        if (generic_functions_.contains(qname)) {
          if (!InTest() && !mod_it->second->pub_functions.contains(member->member.text))
            Error(ctx, "function '" + member->member.text + "' is private to module '" + head->name.text + "'");
          return call_specializer_.SpecializeGenericCall(ctx, qname, ctx->args);
        }
      }
    }
  }

  if (const auto* var = ctx->callee->As<cst::VarRef>()) {
    const auto qname = Qualify(var->name.text);
    if (const auto fn_it = fn_decls_.find(qname); fn_it != fn_decls_.end()) {
      ExprList args = NormalizeCallArgs(ctx, var->name.text, fn_it->second->params);
      return BuildCall(Build(ctx->callee), std::move(args), ctx);
    }
  }

  const auto target = Build(ctx->callee);
  return BuildCall(target, BuildArgs(ctx->args));
}

auto ExprBuilder::NormalizeCallArgs(const cst::Call* ctx, const std::string& callee_name,
                                    const std::vector<cst::Node*>& params) -> ExprList {
  std::vector<const cst::Node*> positional{};
  std::unordered_map<std::string, const cst::Node*> named{};
  bool saw_named = false;

  for (const auto* arg_node : ctx->args) {
    if (const auto* arg = arg_node->As<cst::Arg>()) {
      if (arg->form == cst::Arg::kNamed || arg->form == cst::Arg::kPun) {
        saw_named = true;
        if (!named.emplace(arg->name.text, arg->value).second)
          Error(arg_node, "duplicate named argument '" + arg->name.text + "' in call to '" + callee_name + "'");
        continue;
      }
    }

    if (saw_named)
      Error(arg_node, "positional arguments cannot follow named arguments");

    positional.push_back(arg_node);
  }

  ExprList normalized{};
  normalized.reserve(params.size());

  for (size_t i = 0; i < params.size(); ++i) {
    const auto* param = params[i]->As<cst::Param>();
    const RecordSpec* param_rec = param ? ResolveRecordSpec(param->type) : nullptr;

    // 1. V-Style Record Spread Parameter (`config: ...MyConfig`)
    if (param && param->is_spread) {
      if (!param_rec) {
        Error(param, "spread parameter '" + param->name.text + "' must have a record type");
      }

      // Allow passing a positional MyConfig directly (`build(cfg)`) OR named fields (`build(success: true, ...)`)
      if (i < positional.size()) {
        if (!named.empty())
          Error(ctx, "cannot mix positional record argument with spread fields for '" + param->name.text + "'");
        if (positional.size() > i + 1)
          Error(ctx, "too many positional arguments in call to '" + callee_name + "'");

        const RecordSpec* saved = expected_record_spec_;
        expected_record_spec_ = param_rec;
        normalized.push_back(Build(positional[i]));
        expected_record_spec_ = saved;
        continue;
      }

      std::unordered_map<std::string, Expr*> spread_values{};
      for (auto it = named.begin(); it != named.end();) {
        const auto& key = it->first;
        if (param_rec->resolved_fields.contains(key) || param_rec->ambiguous_fields.contains(key)) {
          const auto& fspec = param_rec->resolved_fields.at(key);
          const RecordSpec* saved = expected_record_spec_;
          expected_record_spec_ = ResolveRecordSpec(fspec.type_node);
          spread_values[key] = Build(it->second);
          expected_record_spec_ = saved;
          it = named.erase(it);
        } else {
          ++it;
        }
      }

      normalized.push_back(BuildRecordFromValues(ctx, param_rec, spread_values));
      continue;
    }

    // 2. Standard / Defaulted Parameter
    const auto build_with_expected = [&](const cst::Node* expr_node) -> Expr* {
      const RecordSpec* saved = expected_record_spec_;
      expected_record_spec_ = param_rec;
      Expr* built = Build(expr_node);
      expected_record_spec_ = saved;
      return built;
    };

    if (i < positional.size()) {
      if (!param->name.missing && named.contains(param->name.text))
        Error(ctx, "argument '" + param->name.text + "' passed both positionally and by name");

      normalized.push_back(build_with_expected(positional[i]));
      continue;
    }

    if (!param->name.missing) {
      if (const auto it = named.find(param->name.text); it != named.end()) {
        normalized.push_back(build_with_expected(it->second));
        named.erase(it);
        continue;
      }
    }

    if (param->default_value != nullptr) {
      normalized.push_back(build_with_expected(param->default_value));
      continue;
    }

    Error(ctx, "missing required argument '" + param->name.text + "' in call to '" + callee_name + "'");
  }

  if (positional.size() > params.size()) {
    Error(ctx, std::format("function `{}` expects at most {} argument(s), got {}", callee_name, params.size(),
                           positional.size()));
  }

  if (!named.empty()) {
    const auto& unknown = named.begin()->first;
    Error(ctx, "unknown argument or spread field '" + unknown + "' in call to '" + callee_name + "'");
  }

  return normalized;
}

auto ExprBuilder::BuildGiven(const cst::GivenExpr* ctx) -> Expr* {
  if (ctx->handler->Is<cst::Call>() && ctx->inline_record == nullptr) {
    Expr* handler_val = Build(ctx->handler);
    SeqExpr* body = BuildSeq(ctx->body);
    return WithExpr::New(false, "", {}, handler_val, body, {});
  }

  auto handlers = EvalComptimeHandler(ctx->handler, nullptr, ctx->inline_record);

  auto& eff = effect_scopes_.back();
  std::vector<std::string> newly_allowed{};
  std::vector<std::string> newly_observed{};
  for (const auto& h : handlers) {
    if (eff.allowed_cmds.insert(h.cmd_name).second)
      newly_allowed.push_back(h.cmd_name);

    if (!eff.observed_cmds.contains(h.cmd_name))
      newly_observed.push_back(h.cmd_name);
  }

  ExprList refinement_checks{};
  for (const auto& h : handlers) {
    if (const auto cmd_it = commands_.find(h.cmd_name); cmd_it != commands_.end()) {
      auto checks = CheckCommandRefinements(ctx, cmd_it->second, h);
      refinement_checks.insert(refinement_checks.end(), checks.begin(), checks.end());
    }
  }

  SeqExpr* body = BuildSeq(ctx->body);
  if (!refinement_checks.empty()) {
    refinement_checks.push_back(body);
    body = SeqExpr::New(std::move(refinement_checks));
  }

  for (const auto& cmd : newly_allowed)
    eff.allowed_cmds.erase(cmd);

  for (const auto& cmd : newly_observed)
    eff.observed_cmds.erase(cmd);

  return WithExpr::New(true, "", {}, nullptr, body, std::move(handlers));
}

auto ExprBuilder::ResolveBuiltin(const Span& where, const std::string& name) -> Expr* {
  if (!module_scope_->GetLocal(name)) {
    const auto fn = Function::New(name);
    if (name == "panic") {
      LocalsScope func_scope(this);
      Function::ParameterList parameters{};
      parameters.push_back({
          CreateLocal(where, "msg"),
          new NamedTypeExpr("String"),
      });
      fn->SetParameters(std::move(parameters));
      fn->SetReturnType(new NamedTypeExpr("None"));
    } else if (name == "spawn") {
      LocalsScope func_scope(this);
      Function::ParameterList parameters{};
      parameters.push_back({
          CreateLocal(where, "task"),
          new FunctionTypeExpr({}, new NamedTypeExpr("None")),
      });
      fn->SetParameters(std::move(parameters));
      fn->SetReturnType(new NamedTypeExpr("None"));
    }

    if (!module_scope_->CreateLocal(fn->GetName()))
      Error(where, std::format("failed to declare builtin `{}`", name));
  }

  return LoadLocal(module_scope_->GetLocal(name));
}

auto ExprBuilder::NumberLiteral(const Span& where, const std::string& text, const bool negate) const -> Object* {
  if (text.find('.') != std::string::npos) {
    const auto value = std::stod(text);
    return Float::New(negate ? -value : value);
  }

  try {
    const auto value = std::stoll(negate ? "-" + text : text);
    return Int::New(value);
  } catch (const std::out_of_range&) {
    Error(where, "integer literal `" + text + "` does not fit in a 64-bit Int");
  }
}

auto ExprBuilder::BuildUnit(const cst::UnitLit* ctx, const bool negate) const -> Object* {
  const auto sign = negate ? -1.0 : 1.0;
  const auto& text = ctx->text;
  switch (ctx->unit) {
    case cst::UnitLit::kPx:
      return Px::New(sign * std::stod(text.substr(0, text.size() - 2)));

    case cst::UnitLit::kPct:
      return Pct::New(sign * std::stod(text.substr(0, text.size() - 1)));

    case cst::UnitLit::kFr:
      return Fr::New(sign * std::stod(text.substr(0, text.size() - 2)));

    default:
      break;
  }

  if (negate)
    Error(ctx, "cannot negate color literal '" + text + "'");

  auto* color = ParseRgbaLiteral(text);
  if (!color)
    Error(ctx, "invalid color literal '" + text + "'");

  return color;
}

auto ExprBuilder::BuildLambda(const cst::Lambda* lambda) -> Expr* {
  LocalsScope lambda_scope(this);
  LambdaExpr::ParamList params{};
  std::vector<std::pair<const cst::Node*, std::string>> param_patterns{};

  for (size_t idx = 0; idx < lambda->params.size(); idx++) {
    const cst::Node* pat = idx < lambda->param_patterns.size() ? lambda->param_patterns[idx] : nullptr;
    if (pat != nullptr) {
      const auto hidden = "%lambda_param" + std::to_string(pipe_count_++);
      const auto local = CreateLocal(pat->span, hidden);
      unused_tracker_.TrackParam(local, lambda->params[idx].text, lambda->params[idx].span);
      params.push_back(local);
      param_patterns.emplace_back(pat, hidden);
    } else {
      LocalVariable* local = CreateLocal(lambda->params[idx].span, lambda->params[idx].text);
      unused_tracker_.TrackParam(local, lambda->params[idx].text, lambda->params[idx].span);
      params.push_back(local);
    }
  }

  if (param_patterns.empty())
    return LambdaExpr::New(std::move(params), BuildSeq(lambda->body));

  ExprList body_stmts{};
  for (const auto& [pat, hidden] : param_patterns) {
    std::vector<StoreLocalExpr*> stores{};
    Destructure(pat, hidden, stores);
    for (auto* s : stores)
      body_stmts.push_back(s);
  }

  body_stmts.push_back(Build(lambda->body));
  return LambdaExpr::New(std::move(params), SeqExpr::New(std::move(body_stmts)));
}

auto ExprBuilder::BuildRecord(const cst::RecordLit* ctx) -> Expr* {
  const RecordSpec* spec = expected_record_spec_;
  const RecordSpec* saved_expected = expected_record_spec_;
  expected_record_spec_ = nullptr;

  if (ctx->has_name) {
    const auto qname = QualifyType(ctx->name.text);
    const auto it = records_.find(qname);
    if (it == records_.end()) {
      expected_record_spec_ = saved_expected;
      Error(ctx, "unknown record type '" + ctx->name.text + "'");
    }

    spec = &it->second;
  }

  if (expected_soa_spec_ != nullptr) {
    const RecordSpec* soa_spec = expected_soa_spec_;
    expected_soa_spec_ = nullptr;
    expected_record_spec_ = saved_expected;

    if (!ctx->entries.empty())
      Error(ctx, "`SoA<" + soa_spec->qualified_name + ">` must be initialized with empty `{}`");

    ExprList cols{};
    for (const auto& [fname, fspec] : soa_spec->resolved_fields) {
      if (fspec.is_embedded)
        continue;

      const auto prop = Property::FindOrCreate(String::New(fname), Type::NoneType());
      cols.push_back(StorePropertyExpr::New(prop, ListExpr::New({})));
    }

    return RecordExpr::NewOrdered(std::move(cols));
  }

  Expr* result = BuildRecordWithSpec(ctx, spec);
  expected_record_spec_ = saved_expected;
  return result;
}

auto ExprBuilder::IsSealedConceptNode(const cst::Node* type_node) const -> bool {
  if (!type_node)
    return false;

  if (const auto* qual = type_node->As<cst::QualifiedType>()) {
    const auto mod_it = module_aliases_.find(qual->qualifier.text);
    if (mod_it != module_aliases_.end()) {
      const auto c_it = mod_it->second->concepts.find(qual->member.GetValue());
      return c_it != mod_it->second->concepts.end() && c_it->second.is_sealed;
    }
  }

  if (const auto* inter = type_node->As<cst::IntersectionType>()) {
    return std::any_of(inter->members.begin(), inter->members.end(), [&](const cst::Node* m) {
      return IsSealedConceptNode(m);
    });
  }

  return false;
}

auto ExprBuilder::BuildBinding(const cst::Binding* binding) -> StoreLocalExpr* {
  if (binding->name.text == "_") {
    auto* value = Build(binding->value);  // evaluates `x`, calling LoadLocal(x) -> MarkSymbolRead(x)
    if (binding->annotation != nullptr)
      value = type_refiner_.EnforceRefinement(binding->value, binding->annotation, value);

    const auto discard = DeclareLocal(binding->span, "%discard" + std::to_string(pipe_count_++));
    auto* store = StoreLocalExpr::New(discard, value);
    store->SetDirectives(BuildDirectives(binding->directives));
    return store;
  }

  const auto scoped_name = ScopedName(binding->name);
  StoreLocalExpr* store = nullptr;
  if (binding->is_let) {
    if (!binding->name.text.empty() && std::isupper(static_cast<unsigned char>(binding->name.text.front())))
      Error(binding->name.span, "capitalized name `" + binding->name.text +
                                    "` can only be bound to a `concept` type (for example `let " + binding->name.text +
                                    ": MyConcept<T> = ...`)");

    const RecordSpec* prev_expected = expected_record_spec_;
    const RecordSpec* prev_soa = expected_soa_spec_;
    if (binding->annotation != nullptr) {
      expected_record_spec_ = ResolveRecordSpec(binding->annotation);
      expected_soa_spec_ = ResolveSoaRecordSpec(binding->annotation);
    }

    auto value = Build(binding->value);
    if (const auto* rhs_load = value->AsLoadLocal(); rhs_load && scoped_locals_.contains(rhs_load->GetLocal())) {
      Error(binding->value, "cannot copy or move `Scoped` binding `" +
                                std::string(rhs_load->GetLocal()->GetName()->GetData()) + "` into another variable");
    }

    expected_record_spec_ = prev_expected;
    expected_soa_spec_ = prev_soa;
    if (auto* chan_new = value->AsChanNew(); chan_new && binding->annotation != nullptr) {
      if (const auto* chan_annot = binding->annotation->As<cst::ChanType>()) {
        chan_new->SetElement(BuildType(chan_annot->inner));
      }
    }

    if (binding->annotation != nullptr)
      value = type_refiner_.EnforceRefinement(binding->value, binding->annotation, value);

    const auto local = DeclareLocal(binding->name.span, scoped_name);

    if (binding->annotation != nullptr) {
      if (const auto* soa_spec = ResolveSoaRecordSpec(binding->annotation))
        local_soa_types_[local] = soa_spec->qualified_name;
    }

    if (binding->annotation != nullptr) {
      if (const auto* rspec = ResolveRecordSpec(binding->annotation))
        local_record_types_[local] = rspec->qualified_name;
    } else if (const auto* rec_lit = binding->value ? binding->value->As<cst::RecordLit>() : nullptr;
               rec_lit && rec_lit->has_name) {
      const auto qname = QualifyType(rec_lit->name.text);
      if (records_.contains(qname))
        local_record_types_[local] = qname;
    }

    const bool is_toplevel = (GetScope() == module_scope_);
    unused_tracker_.TrackLocal(local, binding->name, binding->is_ghost || ghost_.InGhostContext(), binding->is_pub,
                               is_toplevel);
    store = StoreLocalExpr::New(local, value);
    store->SetAnnotation(BuildType(binding->annotation));

    if (const auto constant = constant_folder_.Fold(value))
      constant_folder_.Bind(local, *constant);

  } else {
    if (!GetScope()->GetLocalRecursive(scoped_name))
      Error(binding->name.span, "cannot redefine '" + binding->name.text + "': it is not defined");

    const auto value = Build(binding->value);
    const auto local = DeclareLocal(binding->name.span, scoped_name);

    if (binding->annotation != nullptr) {
      if (const auto* soa_spec = ResolveSoaRecordSpec(binding->annotation))
        local_soa_types_[local] = soa_spec->qualified_name;
    }

    if (binding->annotation != nullptr) {
      if (const auto* rspec = ResolveRecordSpec(binding->annotation))
        local_record_types_[local] = rspec->qualified_name;
    } else if (const auto* rec_lit = binding->value ? binding->value->As<cst::RecordLit>() : nullptr;
               rec_lit && rec_lit->has_name) {
      const auto qname = QualifyType(rec_lit->name.text);
      if (records_.contains(qname))
        local_record_types_[local] = qname;
    }

    store = StoreLocalExpr::New(local, value);
    if (const auto constant = constant_folder_.Fold(value))
      constant_folder_.Bind(local, *constant);
  }

  const auto existing = GetScope()->GetLocalRecursive(scoped_name);
  if (!existing)
    Error(binding->name.span, "cannot redefine '" + binding->name.text + "': it is not defined");

  if (scoped_locals_.contains(existing))
    Error(binding->name.span, "cannot reassign `Scoped` binding '" + binding->name.text + "'");

  store->SetDirectives(BuildDirectives(binding->directives));
  return store;
}

auto ExprBuilder::SubstituteTypeParams(TypeExpr* type, const std::unordered_map<std::string, TypeExpr*>& sub)
    -> TypeExpr* {
  if (!type)
    return nullptr;

  if (const auto* named = type->AsNamed()) {
    if (named->GetArgs().empty()) {
      if (const auto it = sub.find(named->GetTypeName()); it != sub.end())
        return it->second;
    }

    std::vector<TypeExpr*> args{};
    for (auto* arg : named->GetArgs())
      args.push_back(SubstituteTypeParams(arg, sub));

    return new NamedTypeExpr(named->GetTypeName(), std::move(args));
  }

  if (const auto* tuple = type->AsTuple()) {
    std::vector<TypeExpr*> elems{};
    for (auto* elem : tuple->GetElements())
      elems.push_back(SubstituteTypeParams(elem, sub));

    return new TupleTypeExpr(std::move(elems));
  }

  if (const auto* rec = type->AsRecord()) {
    std::vector<RecordTypeExpr::Field> fields{};
    std::unordered_set<std::string> seen{};
    for (const auto& f : rec->GetFields()) {
      seen.insert(f.name);
      fields.push_back({f.name, SubstituteTypeParams(f.type, sub), f.optional});
    }

    if (rec->IsOpen() && !rec->GetRowVar().empty()) {
      if (const auto it = sub.find(rec->GetRowVar()); it != sub.end() && it->second != nullptr) {
        if (const auto* residual = it->second->AsRecord()) {
          for (const auto& rf : residual->GetFields()) {
            if (seen.insert(rf.name).second)
              fields.push_back(rf);
          }
          return new RecordTypeExpr(std::move(fields), residual->IsOpen(), residual->GetRowVar());
        }
      }
    }

    return new RecordTypeExpr(std::move(fields), rec->IsOpen(), rec->GetRowVar());
  }

  if (const auto* chan = type->AsChan()) {
    return new ChanTypeExpr(chan->GetDirection(), SubstituteTypeParams(chan->GetElement(), sub));
  }

  if (const auto* onion = type->AsUnion()) {
    std::vector<TypeExpr*> members{};
    for (auto* m : onion->GetMembers())
      members.push_back(SubstituteTypeParams(m, sub));

    return new UnionTypeExpr(std::move(members));
  }

  return type;
}

auto ExprBuilder::CheckCommandRefinements(const cst::Node* where, const CommandSpec& spec,
                                          const WithExpr::CommandHandler& handler) -> ExprList {
  ExprList checks{};
  if (spec.predicates.empty())
    return checks;

  const auto* saved_handler = active_refined_handler_;
  active_refined_handler_ = &handler;

  for (const auto* pred : spec.predicates) {
    Expr* cond = Build(pred);
    if (const auto folded = constant_folder_.Fold(cond)) {
      if (folded->kind != Constant::kBool) {
        active_refined_handler_ = saved_handler;
        Error(pred, "command `when` refinement condition must evaluate to a Bool");
      }

      if (!folded->boolean) {
        active_refined_handler_ = saved_handler;
        Error(where, "command handler violates `when` refinement on `" + spec.name + "`: `" + TextOf(pred) + "`");
      }

      continue;
    }

    // Dynamic check at `given` entry
    const auto pos = tree_.GetSource().GetPosition(where ? where->span.begin : pred->span.begin);
    const auto msg = std::format("{}:{}:{}: command refinement `{}` failed: `{}`", tree_.GetSource().GetName(),
                                 pos.line + 1, pos.column, spec.name, TextOf(pred));
    auto* panic_call = CallExpr::New(ResolveBuiltin(pred->span, "panic"), {Literal(String::New(msg))});
    checks.push_back(IfExpr::New(cond, ToSeq(Literal(None::Get())), ToSeq(panic_call)));
  }

  active_refined_handler_ = saved_handler;
  return checks;
}

// `let { a, b: c } = value` evaluates the value once into a local, then binds each name to a field of it.
// A name that isn't a field of the value is an error where the field is read.
auto ExprBuilder::BuildBindings(const cst::Binding* binding, std::vector<DeferExpr*>* deferred)
    -> std::vector<StoreLocalExpr*> {
  if (deferred != nullptr) {
    if (auto scoped_store = TryBuildScopedBinding(binding, *deferred))
      return {*scoped_store};
  } else {
    const auto* annot_named = binding->annotation ? binding->annotation->As<cst::NamedType>() : nullptr;
    const auto* init_call = binding->value ? binding->value->As<cst::Call>() : nullptr;
    const auto* init_callee = init_call && init_call->callee ? init_call->callee->As<cst::VarRef>() : nullptr;
    if ((annot_named && annot_named->name.text == "Scoped") || (init_callee && init_callee->name.text == "scoped")) {
      Error(binding, "`Scoped<T>` can only be used inside a block `let` binding");
    }
  }

  if (binding->is_let && binding->pattern == nullptr) {
    const bool annotated_concept =
        binding->annotation != nullptr && concept_resolver_.IsConceptTypeNode(binding->annotation);
    const bool is_intersect_expr = binding->value && binding->value->Is<cst::Binary>() &&
                                   binding->value->As<cst::Binary>()->op == BinaryOp::kIntersect;

    const bool annotated_cmd = binding->annotation != nullptr && IsCommandTypeNode(binding->annotation);
    if (annotated_cmd) {
      auto built_handlers = EvalComptimeHandler(binding->value, binding->annotation);
      if (!prefix_.empty() && info_ != nullptr) {
        info_->handlers[binding->name.text] = built_handlers;
        if (binding->is_pub)
          info_->pub_handlers.insert(binding->name.text);
      }

      handlers_[binding->name.text] = std::move(built_handlers);
      return {};
    }

    if (annotated_concept || is_intersect_expr) {
      if (!InTest() && binding->annotation != nullptr && IsSealedConceptNode(binding->annotation)) {
        // Only allow referencing an existing `pub` witness from that module; forbid constructing a new one
        const bool is_existing_ref = binding->value->Is<cst::Member>() || binding->value->Is<cst::VariantRef>() ||
                                     binding->value->Is<cst::VarRef>();
        if (!is_existing_ref)
          Error(binding, "cannot implement `sealed concept` outside its defining module");
      }

      Witness w = witness_eval_.EvalComptimeWitness(binding->value, binding->annotation, binding->name.text);
      w.name = binding->name.text;

      // After verifying required methods, validate any `when` refinements on the concept!
      if (binding->annotation != nullptr) {
        concept_resolver_.CheckConceptRefinements(binding, binding->annotation, w);
        std::vector<std::pair<std::string, const cst::Node*>> req_methods{};
        std::vector<const cst::LawDecl*> req_laws{};
        concept_resolver_.ResolveConceptMethods(binding->annotation, req_methods, req_laws);
        for (const auto& [m_name, _] : req_methods) {
          if (!w.methods.contains(m_name))
            Error(binding, "witness '" + w.name + "' is missing required method '" + m_name + "'");
        }

        if (include_tests_ && !req_laws.empty()) {
          PendingLawCheck check{
              .where = binding->span,
              .witness_name = w.name,
              .witness = w,
              .laws = std::move(req_laws),
          };
          const auto bind_type_args = [&](const cst::Node* type_node) {
            const auto* named = type_node ? type_node->As<cst::NamedType>() : nullptr;
            if (!named)
              return;

            const auto c_it = concepts_.find(named->name.text);
            if (c_it == concepts_.end())
              return;

            const size_t count = std::min(c_it->second.type_params.size(), named->args.size());
            for (size_t i = 0; i < count; ++i)
              check.type_sub[c_it->second.type_params[i]] = BuildType(named->args[i]);
          };

          if (const auto* inter = binding->annotation->As<cst::IntersectionType>()) {
            for (const auto* member : inter->members)
              bind_type_args(member);
          } else {
            bind_type_args(binding->annotation);
          }

          pending_law_checks_.push_back(std::move(check));
        }
      }

      if (!prefix_.empty() && info_ != nullptr) {
        info_->witnesses[w.name] = w;
        if (binding->is_pub)
          info_->pub_witnesses.insert(w.name);
      }

      witnesses_[w.name] = std::move(w);
      return {};
    }
  }

  if (binding->pattern == nullptr)
    return {BuildBinding(binding)};

  std::vector<StoreLocalExpr*> stores{};
  const auto value = Build(binding->value);
  const auto name = "%destructure" + std::to_string(pipe_count_++);
  const auto source = StoreLocalExpr::New(DeclareLocal(binding->pattern->span, name), value);
  source->SetAnnotation(BuildType(binding->annotation));
  source->SetDirectives(BuildDirectives(binding->directives));
  stores.push_back(source);
  Destructure(binding->pattern, name, stores);
  return stores;
}

static auto UpdateOp(const cst::UpdateEntry::Op op) -> BinaryOp {
  switch (op) {
    case cst::UpdateEntry::kAdd:
      return BinaryOp::kAdd;

    case cst::UpdateEntry::kSub:
      return BinaryOp::kSub;

    case cst::UpdateEntry::kMul:
      return BinaryOp::kMul;

    case cst::UpdateEntry::kDiv:
      return BinaryOp::kDiv;

    default:
      return BinaryOp::kMod;
  }
}

auto ExprBuilder::BuildPropagateError(const cst::PropagateError* node) -> Expr* {
  // if (effect_scopes_.empty())
  //   Error(node, "`!` error propragation can only be used inside an effect");
  //
  // if (effect_scopes_.back().in_defer)
  //   Error(node, "cannot propagate errors with `!` inside a `defer` block");

  return PropagateErrorExpr::New(Build(node->target));
}

auto ExprBuilder::BuildRecordUpdate(const cst::RecordUpdate* update) -> Expr* {
  const RecordSpec* base_spec = nullptr;
  if (const auto* var = update->base ? update->base->As<cst::VarRef>() : nullptr) {
    if (const auto* local = GetScope()->GetLocalRecursive(var->name.text)) {
      if (const auto ty_it = local_record_types_.find(local); ty_it != local_record_types_.end()) {
        if (const auto rec_it = records_.find(ty_it->second); rec_it != records_.end())
          base_spec = &rec_it->second;
      }
    }
  }

  std::vector<std::unique_ptr<cst::UpdateEntry>> expanded_storage{};
  std::vector<const cst::UpdateEntry*> entries{};
  entries.reserve(update->entries.size());

  for (const auto* entry_node : update->entries) {
    const auto* entry = entry_node->As<cst::UpdateEntry>();
    if (base_spec != nullptr && !entry->path.empty()) {
      const auto& head = entry->path[0].text;
      if (base_spec->ambiguous_fields.contains(head))
        Error(entry, "field '" + head + "' is ambiguous in record '" + base_spec->qualified_name + "'");

      if (const auto f_it = base_spec->resolved_fields.find(head);
          f_it != base_spec->resolved_fields.end() && f_it->second.access_path.size() > 1) {
        auto rewritten = std::make_unique<cst::UpdateEntry>();
        rewritten->span = entry->span;
        rewritten->op = entry->op;
        rewritten->op_span = entry->op_span;
        rewritten->value = entry->value;
        for (const auto& seg : f_it->second.access_path)
          rewritten->path.push_back(cst::Name{.span = entry->path[0].span, .text = seg, .missing = false});

        for (size_t i = 1; i < entry->path.size(); ++i)
          rewritten->path.push_back(entry->path[i]);

        entries.push_back(rewritten.get());
        expanded_storage.push_back(std::move(rewritten));
        continue;
      }
    }

    entries.push_back(entry);
  }

  return BuildUpdateLevel(update->base, {}, entries);
}

auto ExprBuilder::BuildErrorCoalesce(const cst::ErrorCoalesce* node) -> Expr* {
  auto* lhs = Build(node->lhs);
  if (const auto* lam = node->rhs->As<cst::Lambda>(); lam && lam->params.size() == 1)
    return CoalesceErrorExpr::New(lhs, BuildLambda(lam), true);

  return CoalesceErrorExpr::New(lhs, BuildSeq(node->rhs), false);
}

// The record at `base.prefix`, copied with the fields the entries name. Entries with a longer path update a
// record inside, so they become an update of that field's record.
auto ExprBuilder::BuildUpdateLevel(const cst::Node* base, const std::vector<std::string>& prefix,
                                   const std::vector<const cst::UpdateEntry*>& entries) -> Expr* {
  const auto depth = prefix.size();
  const auto property_of = [](const std::string& name) {
    return Property::FindOrCreate(String::New(name), Type::NoneType());
  };

  const auto load_current = [&]() -> Expr* {
    auto* current = Build(base);
    for (const auto& name : prefix)
      current = GetPropertyExpr::New(current, property_of(name));

    return current;
  };

  ExprList items{};
  items.push_back(SpreadExpr::New(load_current()));
  std::vector<std::string> order{};
  for (const auto* entry : entries) {
    const auto& name = entry->path[depth].text;
    if (std::find(order.begin(), order.end(), name) == order.end())
      order.push_back(name);
  }

  for (const auto& name : order) {
    const cst::UpdateEntry* leaf = nullptr;
    std::vector<const cst::UpdateEntry*> deeper{};
    for (const auto* entry : entries) {
      if (entry->path[depth].text != name)
        continue;

      if (entry->path.size() == depth + 1) {
        // `x += 1` means `x: <the record>.x + 1`, so two entries for one field can't both be applied
        if (leaf != nullptr)
          Error(entry, "`" + name + "` is updated twice in one record update");

        leaf = entry;
      } else {
        deeper.push_back(entry);
      }
    }

    if (leaf != nullptr && !deeper.empty())
      Error(leaf, "`" + name + "` is updated as a whole and also by a field inside it");

    const auto property = property_of(name);
    Expr* value = nullptr;
    if (leaf != nullptr) {
      if (leaf->op == cst::UpdateEntry::kSet) {
        value = Build(leaf->value);
      } else {
        // `x += v` is `x: <the record>.x + v`
        value = BinaryExpr::New(UpdateOp(leaf->op), GetPropertyExpr::New(load_current(), property), Build(leaf->value));
      }
    } else {
      auto next = prefix;
      next.push_back(name);
      value = BuildUpdateLevel(base, next, deeper);
    }

    items.push_back(StorePropertyExpr::New(property, value));
  }

  return RecordExpr::NewOrdered(std::move(items));
}

auto ExprBuilder::BuildContractCheck(const cst::ContractClause* clause, const bool is_ensures,
                                     const std::string& result_local) -> Expr* {
  if (!clause || clause->Is<cst::Uses>() || clause->cond == nullptr)
    return nullptr;

  if (is_ensures)
    pipe_locals_.push_back(result_local);

  Expr* cond = Build(clause->cond);

  if (is_ensures)
    pipe_locals_.pop_back();

  if (const auto folded = constant_folder_.Fold(cond)) {
    if (folded->kind != Constant::kBool)
      Error(clause->cond, "contract condition must evaluate to a Bool");

    if (!folded->boolean) {
      const std::string kind_str = clause->is_static ? (is_ensures ? "static-ensures" : "static-requires")
                                                     : (is_ensures ? "ensures" : "requires");
      Error(clause, kind_str + " contract failed at compile time: `" + TextOf(clause->cond) + "`");
    }

    return nullptr;
  }

  if (clause->is_static) {
    const std::string kind_str = is_ensures ? "static-ensures" : "static-requires";
    Error(clause->cond,
          "this `" + kind_str + "` condition can't be computed while compiling: it depends on runtime values");
  }

  // TODO(@s0cks): elide out during release builds
  const auto pos = tree_.GetSource().GetPosition(clause->span.begin);
  const std::string kind_str = is_ensures ? "ensures" : "requires";
  const auto msg = std::format("{}:{}:{}: {} failed: `{}`", tree_.GetSource().GetName(), pos.line + 1, pos.column,
                               kind_str, TextOf(clause->cond));

  auto* panic_call = CallExpr::New(ResolveBuiltin(clause->span, "panic"), {Literal(String::New(msg))});
  return IfExpr::New(cond, ToSeq(Literal(None::Get())), ToSeq(panic_call));
}

void ExprBuilder::BuildStaticAssert(const cst::StaticAssert* assertion) {
  const auto condition = constant_folder_.Fold(Build(assertion->condition));
  if (!condition) {
    Error(assertion->condition,
          "this `static-assert` condition can't be computed while compiling: it uses something that is only "
          "known when the program runs");
  }

  if (condition->kind != Constant::kBool)
    Error(assertion->condition, "the condition of a `static-assert` must be a Bool");

  if (condition->boolean)
    return;

  std::string message = "static assertion failed";
  if (const auto* text = assertion->message ? assertion->message->As<cst::StringLit>() : nullptr)
    message += ": " + text->value;

  Error(assertion, message);
}

auto ExprBuilder::BuildDefer(const cst::Defer* defer, ExprList& setup_stmts) -> DeferExpr* {
  if (!effect_scopes_.empty())
    effect_scopes_.back().in_defer = true;

  const auto* block = defer->body->As<cst::Block>();
  if (block == nullptr) {
    if (!effect_scopes_.empty())
      effect_scopes_.back().in_defer = false;

    return DeferExpr::New(Build(defer->body), defer->span, defer->desugared);
  }

  if (defer->desugared && block->statements.empty() && block->result != nullptr) {
    if (const auto* call = block->result->As<cst::Call>(); call != nullptr && !call->optional) {
      if (!call->callee->Is<cst::VariantRef>()) {
        Expr* built = BuildCallExpr(call);
        if (auto* call_expr = built->AsCall()) {
          Expr* deferred_target = call_expr->GetTarget();
          if (!deferred_target->IsLoadLocal()) {
            const auto target_name = "%defer_fn" + std::to_string(pipe_count_++);
            const auto target_local = DeclareLocal(call->callee->span, target_name);
            setup_stmts.push_back(StoreLocalExpr::New(target_local, deferred_target));
            deferred_target = LoadLocalExpr::New(target_local);
          }

          ExprList deferred_args{};
          deferred_args.reserve(call_expr->GetNumberOfArgs());
          for (uint64_t i = 0; i < call_expr->GetNumberOfArgs(); ++i) {
            Expr* arg = call_expr->GetArgAt(i);
            if (arg->IsLiteral()) {
              deferred_args.push_back(arg);
              continue;
            }

            const auto arg_name = "%defer_arg" + std::to_string(pipe_count_++);
            const auto arg_span = i < call->args.size() ? call->args[i]->span : defer->span;
            const auto arg_local = DeclareLocal(arg_span, arg_name);
            setup_stmts.push_back(StoreLocalExpr::New(arg_local, arg));
            deferred_args.push_back(LoadLocalExpr::New(arg_local));
          }

          auto* deferred_call = CallExpr::New(deferred_target, std::move(deferred_args))->AsCall();
          deferred_call->SetInheritedRules(call_expr->GetInheritedRules());
          effect_scopes_.back().in_defer = false;
          return DeferExpr::New(deferred_call, defer->span, true);
        }
      }
    }
  }

  effect_scopes_.back().in_defer = false;
  return DeferExpr::New(BuildBlock(block), defer->span, defer->desugared);
}

auto ExprBuilder::BuildBlock(const cst::Block* block) -> SeqExpr* {
  LocalsScope block_scope(this);
  SetScope block_rules(&set_rule_tracker_);
  ExprList body{};
  std::vector<DeferExpr*> deferred{};

  const auto lower_stmt = [&](auto& self, const cst::Node* stmt) -> void {
    if (const auto* binding = stmt->As<cst::Binding>()) {
      for (const auto store : BuildBindings(binding, &deferred))
        body.push_back(store);
    } else if (const auto* rule = stmt->As<cst::SetRule>()) {
      set_rule_tracker_.RejectViewRules(rule, "a block");
      set_rule_tracker_.AddSetRule(rule);
    } else if (const auto* defer = stmt->As<cst::Defer>()) {
      deferred.push_back(BuildDefer(defer, body));
    } else if (const auto* assertion = stmt->As<cst::Assert>()) {
      if (!InTest())
        Error(assertion, "`assert` can only be used inside a `test` block");

      const auto pos = tree_.GetSource().GetPosition(assertion->span.begin);
      const auto cond = Build(assertion->cond);
      const auto msg = assertion->message ? Build(assertion->message) : Literal(String::New("assertion failed"));
      const bool fail_fast = (test_builder_.GetActiveTestFlags() & TestFlag::kFailFast) != 0;
      const auto a = AssertExpr::New(cond, msg);
      a->SetFile(tree_.GetSource().GetName());
      a->SetLine(pos.line + 1);
      a->SetColumn(pos.column);
      a->SetLength(assertion->span.end - assertion->span.begin);
      a->SetFailFast(fail_fast);
      body.push_back(a);
    } else if (const auto* sassert = stmt->As<cst::StaticAssert>()) {
      BuildStaticAssert(sassert);
    } else if (const auto* macro_call = stmt->As<cst::MacroCall>()) {
      if (macro_call->expanded == nullptr)
        Error(macro_call, "macro `" + macro_call->name.text + "!` failed to expand");

      ExpansionScope exp_scope(this, macro_call->span, macro_call->name.text);
      if (const auto* expanded_block = macro_call->expanded->As<cst::Block>()) {
        // Splice multi-statement macro expansion directly into the enclosing block scope!
        for (const auto* inner_stmt : expanded_block->statements)
          self(self, inner_stmt);
        if (expanded_block->result != nullptr)
          self(self, expanded_block->result);
      } else {
        self(self, macro_call->expanded);
      }
    } else {
      body.push_back(Build(stmt));
    }
  };

  for (const auto* stmt : block->statements)
    lower_stmt(lower_stmt, stmt);

  Expr* result = block->result ? Build(block->result) : Literal(None::Get());
  if (const auto* load = result->AsLoadLocal(); load && scoped_locals_.contains(load->GetLocal())) {
    Error(block->result, "cannot return `Scoped` binding `" + std::string(load->GetLocal()->GetName()->GetData()) +
                             "` from its enclosing block");
  }

  if (deferred.empty()) {
    body.push_back(result);
    return SeqExpr::New(std::move(body));
  }

  Expr* final_value = result;
  if (!result->IsLiteral()) {
    const auto res_name = "%defer_res" + std::to_string(pipe_count_++);
    const auto res_span = block->result ? block->result->span : block->span;
    const auto res_local = DeclareLocal(res_span, res_name);
    unused_tracker_.TrackLocal(res_local, res_name, res_span);
    body.push_back(StoreLocalExpr::New(res_local, result));
    final_value = LoadLocalExpr::New(res_local);
  }

  for (auto it = deferred.rbegin(); it != deferred.rend(); it++)
    body.push_back(*it);

  body.push_back(final_value);
  return SeqExpr::New(std::move(body));
}

auto ExprBuilder::BuildTodo(const cst::TodoExpr* rhs) -> Expr* {
  return CallExpr::New(
      ResolveBuiltin(rhs->span, "panic"),
      {
          LiteralExpr::New(String::New(std::format("function `{}` is not implemented", current_function_name_))),
      });
}

auto ExprBuilder::BuildLiteralPattern(const cst::LiteralPattern* ctx) -> PatternExpr* {
  Expr* literal = nullptr;
  const auto* value = ctx->literal;
  if (const auto* number = value->As<cst::NumberLit>()) {
    literal = Literal(NumberLiteral(number->span, number->text, ctx->negated));
  } else if (const auto* string = value->As<cst::StringLit>()) {
    literal = Literal(String::New(string->value));
  } else if (const auto* boolean = value->As<cst::BoolLit>()) {
    literal = Literal(boolean->value ? Bool::True() : Bool::False());
  } else if (const auto* unit = value->As<cst::UnitLit>()) {
    literal = Literal(BuildUnit(unit, ctx->negated));
  } else {
    Error(ctx, "invalid match pattern");
  }

  return LiteralPatternExpr::New(literal->AsLiteral());
}

auto ExprBuilder::BuildPattern(const Node* node) -> PatternExpr* {
  if (node->Is<cst::WildcardPattern>())
    return WildcardPatternExpr::New();

  if (node->Is<cst::NonePattern>())
    return LiteralPatternExpr::New(Literal(None::Get())->AsLiteral());

  if (const auto* tuple = node->As<cst::TuplePattern>()) {
    TuplePatternExpr::ElementList elements{};
    for (const auto* elem : tuple->elements)
      elements.push_back(BuildPattern(elem));

    auto* pat = static_cast<TuplePatternExpr*>(TuplePatternExpr::New(std::move(elements)));
    if (tuple->rest_index >= 0) {
      LocalVariable* rest_local = (!tuple->rest.missing && !tuple->rest.text.empty())
                                    ? CreateLocal(tuple->rest.span, tuple->rest.text)
                                    : nullptr;
      pat->SetRest(tuple->rest_index, rest_local);
    }

    return pat;
  }

  if (const auto* lit = node->As<cst::LiteralPattern>())
    return BuildLiteralPattern(lit);

  if (const auto* binding = node->As<cst::BindingPattern>()) {
    const auto local = CreateLocal(binding->span, ScopedName(binding->name));
    unused_tracker_.TrackParam(local, binding->name);
    return BindingPatternExpr::New(local);
  }

  if (const auto* type = node->As<cst::TypePattern>())
    // `inv.Message => ...` is expanded where the arm is built, one arm to a variant (see BuildTypeArms).
    Error(type, "a type of a module can only be matched as an arm of a `match`: `" + type->qualifier.text + "." +
                    type->member.text + " => ...`");

  if (const auto* variant = node->As<cst::VariantPattern>()) {
    const auto payload = variant->payload ? BuildPattern(variant->payload) : nullptr;
    return VariantPatternExpr::New(QualifyVariant(variant->name.text), payload);
  }

  if (const auto* range = node->As<cst::RangePattern>()) {
    const auto bound = [&](const Node* end) -> LiteralExpr* {
      if (end == nullptr)
        return nullptr;

      return BuildLiteralPattern(end->As<cst::LiteralPattern>())->AsLiteralPattern()->GetLiteral();
    };

    return RangePatternExpr::New(bound(range->begin), bound(range->end), range->inclusive);
  }

  if (const auto* record = node->As<cst::RecordPattern>()) {
    if (record->has_rest)
      Unsupported(node, "`...rest` in a record pattern");

    if (record->has_type) {
      // the name must be a type of this module; the fields are matched by name, whatever the type
      const auto& types = module_->types;
      const auto declared = std::any_of(types.begin(), types.end(), [&](const auto* decl) {
        return decl->GetName() == QualifyType(record->type_name.text);
      });
      if (!declared)
        Error(record->type_name.span, "there is no type named `" + record->type_name.text + "`");
    }

    RecordPatternExpr::FieldList fields{};
    for (const auto* field_node : record->fields) {
      const auto* field = field_node->As<cst::FieldPattern>();
      PatternExpr* pattern = nullptr;
      if (field->pattern != nullptr) {
        pattern = BuildPattern(field->pattern);
      } else {
        // `{ x }` pun binds `x`
        const auto local = CreateLocal(field->span, field->name.text);
        unused_tracker_.TrackLocal(local, field->name);
        pattern = BindingPatternExpr::New(local);
      }

      fields.push_back({Property::FindOrCreate(String::New(field->name.text), Type::NoneType()), pattern});
    }

    return RecordPatternExpr::New(std::move(fields));
  }

  Error(node, "invalid match pattern");
}

auto ExprBuilder::ViewRuleProperties() -> NodeExpr::PropertyList {
  NodeExpr::PropertyList properties{};
  std::unordered_set<std::string> given{};
  for (auto scope = set_rule_tracker_.rbegin(); scope != set_rule_tracker_.rend(); ++scope) {
    for (auto entry = scope->rbegin(); entry != scope->rend(); ++entry) {
      if (entry->kind != NodeExpr::Kind::kView || !given.insert(entry->property).second)
        continue;

      const auto property = Property::FindOrCreate(String::New(entry->property), Type::NoneType());
      const auto store = StorePropertyExpr::New(property, entry->value);
      store->SetFromSet();
      properties.push_back(store);
    }
  }

  return properties;
}
}  // namespace kura::expr
