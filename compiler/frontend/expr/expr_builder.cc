#include "compiler/frontend/expr/expr_builder.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "compiler/frontend/expr/expr.h"
#include "compiler/frontend/expr/math_op.h"
#include "compiler/frontend/expr/test_builder.h"
#include "compiler/frontend/module/module.h"
#include "compiler/frontend/source.h"
#include "runtime/benchmark.h"
#include "runtime/color.h"
#include "runtime/function.h"
#include "runtime/module.h"
#include "runtime/object.h"

namespace kura::expr {
using cst::Node;

static inline auto IsBuiltin(const std::string& rhs) -> bool {
  return rhs == "panic" || rhs == "print";
}

static inline auto IsCastTargetName(std::string_view name) -> bool {
  return name == "String" || name == "Int" || name == "Float" || name == "Bool";
}

static auto PascalToKebab(std::string_view name) -> std::string {
  std::string out;
  for (size_t i = 0; i < name.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(name[i]);
    if (std::isupper(c)) {
      if (i > 0 && std::islower(static_cast<unsigned char>(name[i - 1])))
        out.push_back('-');

      out.push_back(static_cast<char>(std::tolower(c)));
    } else {
      out.push_back(static_cast<char>(c));
    }
  }

  return out;
}

auto ExprBuilder::IsConceptTypeNode(const cst::Node* type_node) const -> bool {
  if (!type_node)
    return false;

  if (const auto* named = type_node->As<cst::NamedType>())
    return concepts_.contains(named->name.text) || concepts_.contains(Qualify(named->name.text));

  if (const auto* qual = type_node->As<cst::QualifiedType>()) {
    const auto mod_it = module_aliases_.find(qual->qualifier.text);
    if (mod_it != module_aliases_.end())
      return mod_it->second->concepts.contains(qual->member.GetValue());
  }

  if (const auto* inter = type_node->As<cst::IntersectionType>()) {
    return std::all_of(inter->members.begin(), inter->members.end(), [&](const cst::Node* m) {
      return IsConceptTypeNode(m);
    });
  }

  return false;
}

auto ExprBuilder::ResolveConceptMethods(const cst::Node* type_node,
                                        std::vector<std::pair<std::string, const cst::Node*>>& out,
                                        std::vector<const cst::LawDecl*>& out_laws) -> bool {
  if (!type_node)
    return false;

  if (const auto* named = type_node->As<cst::NamedType>()) {
    const auto it = concepts_.find(named->name.text);
    if (it == concepts_.end())
      return false;

    for (const auto& m : it->second.methods)
      out.push_back(m);

    for (const auto* law : it->second.laws)
      out_laws.push_back(law);

    return true;
  }

  if (const auto* inter = type_node->As<cst::IntersectionType>()) {
    for (const auto* m : inter->members) {
      if (!ResolveConceptMethods(m, out, out_laws))
        return false;
    }

    return true;
  }

  return false;
}

void ExprBuilder::BuildConceptDecl(const cst::ConceptDecl* decl) {
  Concept c{};
  c.name = decl->name.text;
  c.is_sealed = decl->is_sealed;
  for (const auto& tp : decl->type_params)
    c.type_params.push_back(tp.text);

  // Flatten inherited bounds (`concept Ord<T>: Eq<T> { ... }`)
  for (const auto* bound : decl->bounds) {
    if (!ResolveConceptMethods(bound, c.methods, c.laws))
      Error(bound, "unknown concept in bound");

    // Inherit predicates from parent bounds as well
    if (const auto* named = bound->As<cst::NamedType>()) {
      if (const auto it = concepts_.find(named->name.text); it != concepts_.end())
        c.predicates.insert(c.predicates.end(), it->second.predicates.begin(), it->second.predicates.end());
    }
  }

  if (decl->alias_type != nullptr) {
    if (IsConceptTypeNode(decl->alias_type)) {
      ResolveConceptMethods(decl->alias_type, c.methods, c.laws);
    } else if (decl->alias_type->Is<cst::FunctionType>()) {
      c.methods.emplace_back(PascalToKebab(c.name), decl->alias_type);
    } else {
      Error(decl->alias_type, "concept alias must be a function type `(A) => B` or a concept intersection `A & B`");
    }
  } else {
    for (const auto* member : decl->members) {
      if (const auto* field = member->As<cst::Field>()) {
        c.methods.emplace_back(field->name.text, field->type);
      } else if (const auto* law = member->As<cst::LawDecl>()) {
        c.laws.push_back(law);
      }
    }
  }

  if (decl->predicate != nullptr)
    c.predicates.push_back(decl->predicate);

  const auto qname = Qualify(c.name);
  if (concepts_.contains(qname))
    Error(decl, "concept '" + c.name + "' is already defined");

  if (!prefix_.empty() && info_ != nullptr)
    info_->concepts[c.name] = c;

  concepts_[qname] = std::move(c);
}

auto ExprBuilder::LiftWitnessCallable(const cst::Node* expr_node, const std::string& hint_name) -> Function* {
  // Case 1: Reference to an existing top-level function (`compare: compare-user-age`)
  if (const auto* ref = expr_node->As<cst::VarRef>()) {
    const auto qname = Qualify(ref->name.text);
    if (const auto* local = module_scope_->GetLocal(qname)) {
      MarkSymbolRead(local);
      if (function_names_.contains(qname)) {
        // Look up the Function* in module_->functions
        for (auto* fn : module_->functions) {
          if (fn->GetName()->GetData() == qname)
            return fn;
        }
      }
    }

    Error(expr_node, "'" + ref->name.text + "' in witness must be a compile-time function or non-capturing lambda");
  }

  // Case 2: Non-capturing lambda (`(a, b) => compare-int(a.age, b.age)`) -> lift to static Function*
  if (const auto* lam = expr_node->As<cst::Lambda>()) {
    const auto lifted_name = "%witness." + hint_name + "." + std::to_string(witness_lift_count_++);
    auto* fn = Function::New(lifted_name);
    if (!module_scope_->CreateLocal(lifted_name))
      Error(expr_node, "failed to declare lifted witness function '" + lifted_name + "'");

    function_names_.insert(lifted_name);

    LocalsScope fn_scope(GetOwner(), this);
    Function::ParameterList params{};
    for (size_t i = 0; i < lam->params.size(); ++i) {
      auto* p_local = CreateLocal(lam->params[i].span, lam->params[i].text);
      params.push_back({p_local, new NamedTypeExpr("Any")});
    }

    fn->SetParameters(std::move(params));
    fn->SetReturnType(new NamedTypeExpr("Any"));
    fn->SetBody(BuildSeq(lam->body));
    module_->AddFunction(fn);
    return fn;
  }

  Error(expr_node, "witness entry must be a function name or a lambda");
}

auto ExprBuilder::EvalComptimeWitness(const cst::Node* expr_node, const cst::Node* expected_type,
                                      const std::string& hint_name) -> Witness {
  if (const auto* ref = expr_node->As<cst::VariantRef>()) {
    const auto it = witnesses_.find(ref->name.text);
    if (it == witnesses_.end())
      Error(expr_node, "undefined witness '" + ref->name.text + "'");

    return it->second;
  }

  if (const auto* ref = expr_node->As<cst::VarRef>()) {
    const auto it = witnesses_.find(ref->name.text);
    if (it != witnesses_.end())
      return it->second;
  }

  if (const auto* member = expr_node->As<cst::Member>()) {
    const auto* head = member->object ? member->object->As<cst::VarRef>() : nullptr;
    if (head != nullptr) {
      const auto mod_it = module_aliases_.find(head->name.text);
      if (mod_it != module_aliases_.end()) {
        const auto w_it = mod_it->second->witnesses.find(member->member.text);
        if (w_it == mod_it->second->witnesses.end())
          Error(expr_node, "module '" + head->name.text + "' has no witness named '" + member->member.text + "'");

        const bool bypass_vis = InTest();
        if (!bypass_vis && !mod_it->second->pub_witnesses.contains(member->member.text))
          Error(expr_node, "witness '" + member->member.text + "' is private to module '" + head->name.text + "'");

        return w_it->second;
      }
    }
  }

  if (const auto* bin = expr_node->As<cst::Binary>(); bin && bin->op == cst::Binary::kIntersect) {
    Witness lhs = EvalComptimeWitness(bin->lhs, nullptr, hint_name + ".lhs");
    Witness rhs = EvalComptimeWitness(bin->rhs, nullptr, hint_name + ".rhs");
    Witness merged{.name = lhs.name + "_" + rhs.name, .methods = lhs.methods};
    for (const auto& [m_name, fn_ptr] : rhs.methods) {
      if (const auto existing = merged.methods.find(m_name); existing != merged.methods.end()) {
        if (existing->second != fn_ptr)
          Error(expr_node, "conflicting implementation for method '" + m_name + "' in witness intersection");
      } else {
        merged.methods[m_name] = fn_ptr;
      }
    }

    return merged;
  }

  // 3. Record literal (`{ compare: ..., ...Base }`)
  if (const auto* rec = expr_node->As<cst::RecordLit>()) {
    Witness w{.name = hint_name};
    for (const auto* entry_node : rec->entries) {
      const auto* entry = entry_node->As<cst::Arg>();
      if (entry->form == cst::Arg::kSpread) {
        Witness base = EvalComptimeWitness(entry->value, nullptr, hint_name + ".base");
        for (const auto& [k, v] : base.methods)
          w.methods[k] = v;
      } else if (entry->form == cst::Arg::kNamed || entry->form == cst::Arg::kPun) {
        w.methods[entry->name.text] = LiftWitnessCallable(entry->value, hint_name + "." + entry->name.text);
      }
    }

    return w;
  }

  // 4. Single-method concept shorthand (`let UserEq: Eq<User> = (a, b) => ...` or inline lambda at call site)
  if (expected_type != nullptr) {
    std::vector<std::pair<std::string, const cst::Node*>> expected_methods{};
    std::vector<const cst::LawDecl*> expected_laws{};
    if (ResolveConceptMethods(expected_type, expected_methods, expected_laws) && expected_methods.size() == 1) {
      const auto& method_name = expected_methods[0].first;
      Witness w{.name = hint_name};
      w.methods[method_name] = LiftWitnessCallable(expr_node, hint_name + "." + method_name);
      return w;
    }
  }

  Error(expr_node, "expected a compile-time concept witness");
}

// ╭────────╮
// │ Errors │
// ╰────────╯
void ExprBuilder::Error(const Span& where, const std::string& message) const {
  const auto position = tree_.GetSource().GetPosition(where.begin);
  BuildError error(position.line + 1, position.column, message, where);
  // A problem in an imported module is in that module's file, not in the one being compiled.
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

// ╭─────────╮
// │ Helpers │
// ╰─────────╯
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

// ╭─────────╮
// │ Modules │
// ╰─────────╯
namespace {
auto IsBuiltinTypeName(const std::string& name) -> bool {
  static const std::unordered_set<std::string> names{
      "Bool", "None", "Int",  "Float", "Number", "String", "Color", "Rgba", "Hsla", "Hsba",
      "Hsva", "Vec2", "Vec3", "Rect",  "Px",     "Pct",    "Fr",    "Node", "Seq",  "Optional",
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

  for (const auto& [concept_name, concept_spec] : info->concepts)
    concepts_[info->prefix + concept_name] = concept_spec;

  for (const auto& sealed_ty : info->sealed_types)
    external_sealed_types_.insert(info->prefix + sealed_ty);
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

auto ExprBuilder::ActiveSetRules() const -> SetEntries {
  SetEntries rules{};
  for (const auto& scope : set_scopes_)
    rules.insert(rules.end(), scope.begin(), scope.end());
  return rules;
}

auto ExprBuilder::BuildCall(Expr* target, ExprList args, const cst::Node* call_site) -> Expr* {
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
            args[i] = EnforceRefinement(call_site, param->type, args[i]);
        }
      }
    }
  }

  const auto call = CallExpr::New(target, std::move(args));
  if (auto rules = ActiveSetRules(); !rules.empty())
    call->AsCall()->SetInheritedRules(std::move(rules));
  return call;
}

// ╭──────────────╮
// │ Declarations │
// ╰──────────────╯
auto ModuleBuilder::Build(const cst::SyntaxTree& tree) -> Module* {
  ExprBuilder builder(this, tree);
  builder.include_tests_ = include_tests_;
  builder.include_benchmarks_ = include_benchmarks_;
  return builder();
}

auto ModuleBuilder::Build(module::Module& root, ModuleBuildContext* ctx) -> Module* {
  ExprBuilder builder(this, root.GetTree());
  builder.include_tests_ = include_tests_;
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
    cst::ApplySuppressions(mutable_tree.GetSource(), mutable_tree.GetSuppressions(), mutable_tree.GetDiagnostics());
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

  using cst::DiagnosticCodes;
  using cst::TextEdit;

  const auto code = sym.role == SymbolRole::kFunction ? DiagnosticCodes::kUnusedFunction
                  : sym.role == SymbolRole::kParam    ? DiagnosticCodes::kUnusedParam
                                                      : DiagnosticCodes::kUnusedLocal;

  const std::string label = sym.role == SymbolRole::kFunction ? "function"
                          : sym.role == SymbolRole::kParam    ? "parameter"
                                                              : "local variable";

  auto& diag = const_cast<cst::SyntaxTree&>(tree_).GetDiagnostics().Warning(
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

  diag.WithSuggestion(cst::MakeAddIgnoreEdit(tree_.GetSource(), diag));
}

auto ExprBuilder::HasConceptParamsOrGenerics(const cst::FnDecl* fn) -> bool {
  if (!fn->type_params.empty())
    return true;

  for (const auto* param_node : fn->params) {
    if (const auto* param = param_node->As<cst::Param>();
        param && (IsConceptTypeNode(param->type) || param->default_value))
      return true;
  }

  return false;
}

auto ExprBuilder::SpecializeGenericCall(const cst::Node* call_site, const std::string& qname,
                                        const std::vector<cst::Node*>& raw_args, Expr* first_piped_arg) -> Expr* {
  const auto& spec = generic_functions_.at(qname);
  const auto* fn = spec.decl;
  size_t min_required = fn->params.size();
  while (min_required > 0) {
    const auto* p = fn->params[min_required - 1]->As<cst::Param>();
    if (!p || p->default_value == nullptr)
      break;
    --min_required;
  }

  const size_t total_passed = raw_args.size() + (first_piped_arg != nullptr ? 1 : 0);
  if (total_passed < min_required || total_passed > fn->params.size()) {
    Error(call_site, "function '" + fn->name.text + "' expects " +
                         (min_required == fn->params.size()
                              ? std::to_string(fn->params.size())
                              : std::to_string(min_required) + ".." + std::to_string(fn->params.size())) +
                         " argument(s), got " + std::to_string(total_passed));
  }

  ExprList runtime_args{};
  std::vector<std::pair<size_t, Witness>> bound_witnesses{};
  std::string mangled = qname + "$spec";

  for (size_t i = 0; i < fn->params.size(); ++i) {
    const auto* param = fn->params[i]->As<cst::Param>();
    const bool is_concept = param && IsConceptTypeNode(param->type);

    const size_t raw_idx = first_piped_arg != nullptr ? i - 1 : i;
    const bool is_omitted_first_pipe = (i == 0 && first_piped_arg != nullptr);

    if (is_concept) {
      if (is_omitted_first_pipe)
        Error(call_site, "cannot pipe a runtime value into a compile-time concept parameter");

      const cst::Node* arg_node = (raw_idx < raw_args.size()) ? raw_args[raw_idx] : param->default_value;
      if (!arg_node)
        Error(call_site, "missing required concept witness argument for parameter " + std::to_string(i + 1));

      if (!InTest() && IsSealedConceptNode(param->type)) {
        const bool is_existing_ref =
            arg_node->Is<cst::Member>() || arg_node->Is<cst::VariantRef>() || arg_node->Is<cst::VarRef>();
        if (!is_existing_ref)
          Error(arg_node, "cannot pass an inline witness for `sealed concept` outside its defining module");
      }

      Witness w = EvalComptimeWitness(arg_node, param->type, fn->name.text + "." + std::to_string(i));
      mangled += "." + w.name;
      bound_witnesses.emplace_back(i, std::move(w));
    } else {
      if (i == 0 && first_piped_arg != nullptr) {
        runtime_args.push_back(first_piped_arg);
      } else {
        runtime_args.push_back(Build(raw_args[first_piped_arg != nullptr ? i - 1 : i]));
      }
    }
  }

  // 2. Specialize on demand if not already cached
  auto it = specializations_.find(mangled);
  if (it == specializations_.end()) {
    auto* spec_fn = Function::New(mangled);
    if (!module_scope_->CreateLocal(mangled))
      Error(call_site, "failed to declare specialized function '" + mangled + "'");
    function_names_.insert(mangled);
    specializations_[mangled] = spec_fn;
    fn_decls_[mangled] = fn;

    LocalsScope func_scope(GetOwner(), this);
    Function::ParameterList parameters{};
    std::vector<std::pair<const cst::Node*, std::string>> param_patterns{};

    const auto saved_type_params = active_type_params_;
    for (const auto& tp : fn->type_params)
      active_type_params_.insert(tp.text);

    // Build ONLY runtime parameters (concept parameters are completely elided!)
    for (size_t i = 0; i < fn->params.size(); ++i) {
      const auto* param = fn->params[i]->As<cst::Param>();
      if (param && IsConceptTypeNode(param->type))
        continue;

      // Replace generic type params (`T`) with `Any` in the lowered TypeExpr
      TypeExpr* ptype = BuildType(param->type);
      if (param->pattern != nullptr) {
        const auto hidden = "%param" + std::to_string(i);
        const auto local = CreateLocal(param->span, hidden);
        parameters.push_back({local, ptype});
        param_patterns.emplace_back(param->pattern, hidden);
      } else {
        const auto local = CreateLocal(param->span, param->name.text);
        unused_tracker_.TrackParam(local, param->name, param->is_ghost);
        parameters.push_back({local, ptype});
      }
    }

    spec_fn->SetParameters(std::move(parameters));
    if (fn->result)
      spec_fn->SetReturnType(BuildType(fn->result));
    spec_fn->SetDirectives(BuildDirectives(fn->directives));

    LocalsScope body_scope(GetOwner(), this);
    const auto saved_fn_name = current_function_name_;
    const auto saved_witnesses = witnesses_;
    current_function_name_ = mangled;

    // Bind destructured or named concept witness methods directly to their static Function*s!
    for (const auto& [param_idx, w] : bound_witnesses) {
      const auto* param = fn->params[param_idx]->As<cst::Param>();
      if (param->pattern != nullptr) {
        if (const auto* rec_pat = param->pattern->As<cst::RecordPattern>()) {
          for (const auto* field_node : rec_pat->fields) {
            const auto* fp = field_node->As<cst::FieldPattern>();
            const auto& method_name = fp->name.text;
            const std::string local_name = (fp->pattern && fp->pattern->Is<cst::BindingPattern>())
                                             ? fp->pattern->As<cst::BindingPattern>()->name.text
                                             : method_name;
            const auto m_it = w.methods.find(method_name);
            if (m_it == w.methods.end())
              Error(fp, "concept does not provide method '" + method_name + "'");
            auto* alias_local = CreateLocal(fp->span, local_name);
          }
        }
      } else if (!param->name.missing) {
        // Named concept param (e.g. `eq: Eq<T>` or `ord: Ord<T>`):
        // Register in `witnesses_` so it can be forwarded to inner generic calls (`partition(xs, ord)`),
        // AND if single-method (`eq: Eq<T>`), also bind `eq` as a callable function!
        witnesses_[param->name.text] = w;
      }
    }

    ExprList body_stmts{};

    // Emit local aliases for concept methods (resolved to direct LoadFunctionInstr by FlowGraphBuilder)
    for (const auto& [param_idx, w] : bound_witnesses) {
      const auto* param = fn->params[param_idx]->As<cst::Param>();
      if (param->pattern != nullptr) {
        if (const auto* rec_pat = param->pattern->As<cst::RecordPattern>()) {
          for (const auto* field_node : rec_pat->fields) {
            const auto* fp = field_node->As<cst::FieldPattern>();
            const auto& method_name = fp->name.text;
            const std::string local_name = (fp->pattern && fp->pattern->Is<cst::BindingPattern>())
                                             ? fp->pattern->As<cst::BindingPattern>()->name.text
                                             : method_name;
            auto* alias_local = GetScope()->GetLocal(local_name);
            auto* fn_ref = LoadExactName(fp, std::string(w.methods.at(method_name)->GetName()->GetData()));
            body_stmts.push_back(StoreLocalExpr::New(alias_local, fn_ref));
          }
        }
      } else if (!param->name.missing && w.methods.size() == 1) {
        auto* alias_local = CreateLocal(param->span, param->name.text);
        unused_tracker_.TrackParam(alias_local, param->name, param->is_ghost);
        auto* fn_ref = LoadExactName(param, std::string(w.methods.begin()->second->GetName()->GetData()));
        body_stmts.push_back(StoreLocalExpr::New(alias_local, fn_ref));
      }
    }

    // Destructure runtime tuple/record parameters
    for (const auto& [pat, hidden] : param_patterns) {
      std::vector<StoreLocalExpr*> stores{};
      Destructure(pat, hidden, stores);
      for (auto* s : stores)
        body_stmts.push_back(s);
    }

    // Emit `requires` / `static-requires`
    std::vector<const cst::ContractClause*> ensures_clauses{};
    for (const auto* clause : fn->contracts) {
      if (clause->Is<cst::Uses>())
        continue;
      if (clause->Is<cst::Ensures>()) {
        ensures_clauses.push_back(clause);
        continue;
      }
      if (auto* check = BuildContractCheck(clause, /*is_ensures=*/false))
        body_stmts.push_back(check);
    }

    Expr* raw_body = Build(fn->body);
    if (fn->result != nullptr)
      raw_body = EnforceRefinement(fn->body, fn->result, raw_body);
    if (!ensures_clauses.empty()) {
      const auto res_name = "%result" + std::to_string(pipe_count_++);
      const auto res_local = CreateLocal(fn->span, res_name);
      body_stmts.push_back(StoreLocalExpr::New(res_local, raw_body));
      for (const auto* clause : ensures_clauses) {
        if (auto* check = BuildContractCheck(clause, /*is_ensures=*/true, res_name))
          body_stmts.push_back(check);
      }
      body_stmts.push_back(LoadLocalExpr::New(res_local));
    } else {
      body_stmts.push_back(raw_body);
    }

    spec_fn->SetBody(SeqExpr::New(std::move(body_stmts)));
    module_->AddFunction(spec_fn);

    witnesses_ = saved_witnesses;
    current_function_name_ = saved_fn_name;
    active_type_params_ = saved_type_params;
  }

  return BuildCall(LoadExactName(call_site, mangled), std::move(runtime_args), call_site);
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
    LocalsScope sample_scope(GetOwner(), this);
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
      BuildConceptDecl(concept_decl);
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
          if (param && IsConceptTypeNode(param->type))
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
      file_rules.emplace_back(item, BuildSetRule(rule));
  }

  // Pass 3: function bodies.
  for (const auto& [decl, where, name, directives, params, result, body, exported, imported, func] : pending) {
    SetScope file_scope(this);
    for (const auto& [at, entries] : file_rules) {
      if (std::find(items.begin(), items.end(), at) < std::find(items.begin(), items.end(), decl))
        set_scopes_.back().insert(set_scopes_.back().end(), entries.begin(), entries.end());
    }

    LocalsScope func_scope(GetOwner(), this);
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
        parameters.push_back({local, BuildType(param->type)});
      }
    }

    func->SetParameters(std::move(parameters));
    if (result)
      func->SetReturnType(BuildType(result));

    func->SetDirectives(BuildDirectives(*directives));
    func->SetCExport(exported);

    // the function's own `set` rules, written before its body, are in force in all of it
    SetScope func_rules(this);
    if (const auto* fn = decl->As<cst::FnDecl>()) {
      for (const auto* rule_node : fn->set_rules) {
        const auto* rule = rule_node->As<cst::SetRule>();
        if (name != "view")
          RejectViewRules(rule, "a function that isn't `view`");
        AddSetRule(rule);
      }
    }

    LocalsScope body_scope(GetOwner(), this);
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
        raw_body = EnforceRefinement(body, fn_decl->result, raw_body);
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
    for (const auto* item : items) {
      if (const auto* benchmark = item->As<cst::BenchmarkDecl>()) {
        uint32_t flags = 0;
        for (const auto* dir_node : benchmark->directives) {
          const auto* dir = dir_node->As<cst::Directive>();
          if (dir->name.text == "skip")
            flags |= AllBenchmarkFlags::kSkipBenchmark;
          else
            Error(dir, "unknown benchmark directive @" + dir->name.text);
        }

        LocalsScope scope(GetOwner(), this);
        const auto fn = Function::New(std::format("%benchmark.{}", num_benchmarks_++));

        const auto* param = benchmark->param ? benchmark->param->As<cst::Param>() : nullptr;
        if (param != nullptr && param->type != nullptr) {
          const auto ty = BuildType(param->type);
          const auto* named = ty->AsNamed();
          if (!named || named->GetTypeName() != "BenchmarkState" || !named->GetArgs().empty())
            Error(param->type, "benchmark parameter must have type `BenchmarkState`");
        }

        const std::string param_name = param != nullptr ? param->name.text : "%bench_state";
        const auto state_local = CreateLocal(param ? param->span : benchmark->span, param_name);
        fn->SetParameters({{state_local, new NamedTypeExpr("BenchmarkState")}});
        fn->SetReturnType(new NamedTypeExpr("None"));

        in_benchmark_ = true;
        active_benchmark_state_ = state_local;
        saw_benchmark_loop_ = false;

        SeqExpr* body = BuildSeq(benchmark->body);
        if (param == nullptr) {
          const auto sink = BenchmarkKeepExpr::New(body);
          body = SeqExpr::New(ExprList{
              BenchmarkLoopExpr::New(LoadLocalExpr::New(state_local), nullptr, ToSeq(sink)),
              Literal(None::Get()),
          });
        } else {
          body = SeqExpr::New(ExprList{
              body,
              Literal(None::Get()),
          });
        }

        if (!saw_benchmark_loop_ && param) {
          Error(benchmark, "benchmark declares `" + param->name.text + "` but never iterates over `" +
                               param->name.text + ".iterations`; add `for _ in " + param->name.text +
                               ".iterations => ...` or omit the parameter to auto-loop");
        }

        fn->SetBody(body);
        fn->SetDirectives(BuildDirectives(benchmark->directives));
        m->AddFunction(fn);
        m->benchmarks.push_back({
            benchmark->name,
            fn,
            flags,
        });
        in_benchmark_ = false;
        active_benchmark_state_ = nullptr;
      }
    }
  }

  if (include_tests_) {
    TestBuilder builder(this);
    for (const auto& check : pending_law_checks_) {
      for (const auto* law : check.laws) {
        const auto [test_case, fn] = builder(check, *law);
        m->tests.push_back(std::move(test_case));
        m->AddFunction(fn);
      }
    }

    for (const auto* item : items) {
      if (const auto* test = item->As<cst::TestDecl>()) {
        const auto [test_case, fn] = builder(*test);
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

  LocalsScope call_eval_scope(GetOwner(), this);
  std::vector<const LocalVariable*> temp_locals{};

  // Bind constant arguments to the callee's parameter names
  for (size_t i = 0; i < args.size(); ++i) {
    const auto* param = (*spec.params)[i]->As<cst::Param>();
    if (!param || param->pattern != nullptr || param->name.missing)
      continue;

    if (const auto arg_const = Fold(args[i])) {
      auto* local = CreateLocal(param->span, param->name.text);
      constants_[local] = *arg_const;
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
      const auto folded = Fold(cond_expr);
      if (folded) {
        if (folded->kind != Constant::kBool) {
          for (const auto* l : temp_locals)
            constants_.erase(l);
          Error(clause->cond, "contract condition must evaluate to a Bool");
        }
        if (!folded->boolean) {
          for (const auto* l : temp_locals)
            constants_.erase(l);
          const std::string kind_str = clause->is_static ? "static-requires" : "requires";
          Error(call_site ? call_site->span : clause->span,
                kind_str + " contract violated at call site: `" + TextOf(clause->cond) + "`");
        }
      } else if (clause->is_static) {
        for (const auto* l : temp_locals)
          constants_.erase(l);
        Error(call_site ? call_site->span : clause->span,
              "this call violates `static-requires`: `" + TextOf(clause->cond) + "` cannot be proven at compile time");
      }
    } catch (const BuildError&) {
      // A parameter used in `clause->cond` was not a compile-time constant at this call site.
      if (clause->is_static) {
        for (const auto* l : temp_locals)
          constants_.erase(l);
        Error(call_site ? call_site->span : clause->span,
              "this call requires compile-time constant arguments to satisfy `static-requires`: `" +
                  TextOf(clause->cond) + "`");
      }
      // For dynamic `requires`, ignore and let the function's entry `AssertExpr` check it at runtime.
    }
  }

  for (const auto* l : temp_locals)
    constants_.erase(l);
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

  // A module of this program, not a C header: its declarations are built into the program, under `alias.`.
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
  // `@pure use "m.h"` and `@pure(sqrt, sin) use "m.h"` say which of the
  // header's functions have no effects.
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
  // `c.out<c.int>`: a pointer C writes through. `c.callback<(c.int) => c.int>`:
  // a function pointer, which a program fills with the name of a function.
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

  // Enforce `sealed cmd`: only the defining module (or a `test` block) can instantiate a handler for it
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

    LocalsScope arm_scope(GetOwner(), this);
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

  if (const auto* bin = expr_node->As<cst::Binary>(); bin && bin->op == cst::Binary::kIntersect) {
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

  // 4. Annotated record literal (`let fast-timer: Timer = { ... }` or `let h: coro.CounterCmd = { ... }`)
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

// ╭────────────╮
// │ Directives │
// ╰────────────╯
// Directives are hints (wiki: Language-Directives); they are recorded on the
// node they annotate and may be ignored by every later pass.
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

// ╭───────╮
// │ Types │
// ╰───────╯
auto ExprBuilder::BuildType(const Node* node) -> TypeExpr* {
  if (!node)
    return nullptr;

  const auto build_all = [&](const std::vector<Node*>& nodes) {
    std::vector<TypeExpr*> types{};
    for (const auto* member : nodes)
      types.push_back(BuildType(member));

    return types;
  };

  if (const auto* onion = node->As<cst::UnionType>()) {
    std::vector<TypeExpr*> members{};
    for (const auto* member : onion->members) {
      // A bare name that is not a type is a variant without a payload: this module's own, if it declares it.
      if (const auto* bare = member->As<cst::NamedType>(); bare && bare->args.empty() &&
                                                           info_->variants.contains(bare->name.text) &&
                                                           !info_->types.contains(bare->name.text)) {
        members.push_back(new NamedTypeExpr(Qualify(bare->name.text)));
        continue;
      }

      // `inv.Message` in a union is the variants of `inv.Message`: they are members of this union too.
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

    return new UnionTypeExpr(std::move(members));
  }

  if (const auto* variant = node->As<cst::VariantType>())
    return new VariantTypeExpr(Qualify(variant->name.text), BuildType(variant->payload));

  if (const auto* named = node->As<cst::NamedType>()) {
    if (active_type_params_.contains(named->name.text))
      return new NamedTypeExpr("Any");

    return new NamedTypeExpr(QualifyType(named->name.text), build_all(named->args));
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

    return new RecordTypeExpr(std::move(fields));
  }

  if (const auto* function = node->As<cst::FunctionType>())
    return new FunctionTypeExpr(build_all(function->params), BuildType(function->result));

  Error(node, "invalid type");
}

auto ExprBuilder::EnforceRefinementByName(const cst::Node* where, const std::string& qname, Expr* value_expr) -> Expr* {
  const auto it = refined_types_.find(qname);
  if (it == refined_types_.end() || it->second.predicates.empty())
    return value_expr;

  const auto& spec = it->second;

  // For `distinct` types, predicates are checked once at construction (`UserId(raw_val)`).
  // Any value that already has the distinct type (e.g., `CastExpr("UserId", ...)` or a variable/call
  // returning `UserId`) already satisfies its refinement invariant.
  if (spec.is_distinct) {
    if (const auto* cast = value_expr->AsCast(); cast && cast->GetTarget() == qname)
      return value_expr;
    // Also skip if `value_expr` is a variable/field/call whose type is already `qname` (not the raw base type):
    if (!value_expr->IsLiteral() && !value_expr->IsBinary() && !value_expr->IsUnary())
      return value_expr;
  }

  const auto folded_val = Fold(value_expr);

  LocalsScope refine_scope(GetOwner(), this);
  const auto local_name = "%refined" + std::to_string(pipe_count_++);
  auto* local = CreateLocal(where ? where->span : Span{}, local_name);
  if (folded_val)
    constants_[local] = *folded_val;

  ExprList runtime_checks{};
  pipe_locals_.push_back(local_name);

  for (const auto* pred : spec.predicates) {
    Expr* cond = Build(pred);
    if (const auto folded_cond = Fold(cond)) {
      if (folded_cond->kind != Constant::kBool) {
        pipe_locals_.pop_back();
        if (folded_val)
          constants_.erase(local);
        Error(pred, "type refinement `when` condition must evaluate to a Bool");
      }
      if (!folded_cond->boolean) {
        pipe_locals_.pop_back();
        if (folded_val)
          constants_.erase(local);
        Error(where, "value violates refinement constraint on `" + spec.name + "`: `" + TextOf(pred) + "`");
      }
      continue;
    }

    // Dynamic runtime value: emit `if cond { None } else { panic("...") }`
    // TODO(@s0cks): elide out during release builds
    const auto pos = tree_.GetSource().GetPosition(where ? where->span.begin : pred->span.begin);
    const auto msg = std::format("{}:{}:{}: refinement `{}` failed: `{}`", tree_.GetSource().GetName(), pos.line + 1,
                                 pos.column, spec.name, TextOf(pred));
    auto* panic_call = CallExpr::New(ResolveBuiltin(pred->span, "panic"), {Literal(String::New(msg))});
    runtime_checks.push_back(IfExpr::New(cond, ToSeq(Literal(None::Get())), ToSeq(panic_call)));
  }

  pipe_locals_.pop_back();
  if (folded_val)
    constants_.erase(local);

  // If every predicate folded to `true` at compile time, return `value_expr` untouched (zero overhead!)
  if (runtime_checks.empty())
    return value_expr;

  ExprList seq{};
  seq.push_back(StoreLocalExpr::New(local, value_expr));
  for (auto* chk : runtime_checks)
    seq.push_back(chk);
  seq.push_back(LoadLocalExpr::New(local));
  return SeqExpr::New(std::move(seq));
}

auto ExprBuilder::EnforceRefinement(const cst::Node* where, const cst::Node* type_node, Expr* value_expr) -> Expr* {
  if (!type_node)
    return value_expr;

  if (const auto* named = type_node->As<cst::NamedType>()) {
    const auto qname = QualifyType(named->name.text);

    // Handle `Seq<NonEmptyStr>` element-level refinement validation on list literals!
    if (named->name.text == "Seq" && named->args.size() == 1 && value_expr->IsList()) {
      auto* list = value_expr->AsList();
      ExprList checked_elems{};
      for (Expr* elem : list->GetChildren())
        checked_elems.push_back(EnforceRefinement(where, named->args[0], elem));
      return ListExpr::New(std::move(checked_elems));
    }

    return EnforceRefinementByName(where, qname, value_expr);
  }

  if (const auto* tuple = type_node->As<cst::TupleType>(); tuple && value_expr->IsTuple()) {
    auto* tup = value_expr->AsTuple();
    const auto& elems = tup->GetChildren();
    if (elems.size() == tuple->elements.size()) {
      ExprList checked{};
      for (size_t i = 0; i < elems.size(); ++i)
        checked.push_back(EnforceRefinement(where, tuple->elements[i], elems[i]));
      return TupleExpr::New(std::move(checked));
    }
  }

  return value_expr;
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

  if (ctx->is_distinct || ctx->predicate != nullptr) {
    RefinedType spec{
        .name = qname,
        .is_distinct = ctx->is_distinct,
        .base_type_node = ctx->type,
    };

    if (const auto* base_named = ctx->type ? ctx->type->As<cst::NamedType>() : nullptr) {
      const auto base_qname = QualifyType(base_named->name.text);
      if (const auto it = refined_types_.find(base_qname); it != refined_types_.end()) {
        spec.predicates.insert(spec.predicates.end(), it->second.predicates.begin(), it->second.predicates.end());
      }
    }

    if (ctx->predicate != nullptr)
      spec.predicates.push_back(ctx->predicate);

    refined_types_[qname] = std::move(spec);
    if (ctx->is_distinct)
      distinct_types_.insert(qname);
  }

  const auto decl = new TypeDecl(qname, std::move(params), lowered_def, BuildDirectives(ctx->directives));
  decl->SetDistinct(ctx->is_distinct);
  active_type_params_ = saved_type_params;
  return decl;
}

// ╭─────────────╮
// │ Expressions │
// ╰─────────────╯
auto ExprBuilder::Build(const Node* node) -> Expr* {
  switch (node->GetKind()) {
    case Node::kNumberLit:
      return Literal(NumberLiteral(node->span, node->As<cst::NumberLit>()->text, false));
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
    case Node::kBoolLit:
      return Literal(node->As<cst::BoolLit>()->value ? Bool::True() : Bool::False());
    case Node::kGivenExpr:
      return BuildGiven(node->As<cst::GivenExpr>());
    case Node::kNoneLit:
      return Literal(None::Get());
    case Node::kUnitLit:
      return Literal(BuildUnit(node->As<cst::UnitLit>(), false));
    case Node::kVarRef:
      return LoadName(node, node->As<cst::VarRef>()->name.text);
    case Node::kVariantRef:
      return VariantExpr::New(QualifyVariant(node->As<cst::VariantRef>()->name.text));
    case Node::kSeqLit: {
      ExprList items{};
      for (const auto* item : node->As<cst::SeqLit>()->elements)
        items.push_back(Build(item));
      return ListExpr::New(std::move(items));
    }
    case Node::kRecordLit:
      return BuildRecord(node->As<cst::RecordLit>());
    case Node::kBlock:
      return BuildBlock(node->As<cst::Block>());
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
    case Node::kBinary:
      return BuildBinary(node->As<cst::Binary>());
    case Node::kMember:
      return BuildMember(node->As<cst::Member>());
    case Node::kCall:
      return BuildCallExpr(node->As<cst::Call>());
    case Node::kPipe:
      return BuildPipe(node->As<cst::Pipe>());
    case Node::kWhenExpr:
      return BuildWhen(node->As<cst::WhenExpr>());
    case Node::kPlaceholder: {
      // in `add(_, 1)` it is a parameter of the function that makes; in a pipe stage it is the piped value
      if (const auto found = placeholder_names_.find(node); found != placeholder_names_.end())
        return LoadName(node, found->second);
      if (pipe_locals_.empty())
        Error(node, "`_` has no value here");
      return LoadName(node, pipe_locals_.back());
    }
    case Node::kStringTemplate:
      return BuildStringTemplate(node->As<cst::StringTemplate>());
    case Node::kRangeExpr:
      Unsupported(node, "a range");
    case Node::kIndex:
      return BuildIndex(node->As<cst::Index>());
    case Node::kIsExpr:
      return BuildIs(node->As<cst::IsExpr>());
    case Node::kPipeBack:
      return BuildPipeBack(node->As<cst::PipeBack>());
    case Node::kRecordUpdate:
      return BuildRecordUpdate(node->As<cst::RecordUpdate>());
    default:
      Error(node, "failed to build expression");
  }
}

auto ExprBuilder::BuildImplies(const cst::Binary* val) -> Expr* {
  const auto lhs = Build(val->lhs);
  const auto rhs = Build(val->rhs);
  return BinaryExpr::New(BinaryOp::kBinaryOr, UnaryExpr::New(UnaryOp::kBang, lhs), rhs);
}

auto ExprBuilder::BuildBinary(const cst::Binary* binary) -> Expr* {
  if (binary->op == cst::Binary::kCoalesce)
    return BuildCoalesce(binary);
  if (binary->op == cst::Binary::kCompose || binary->op == cst::Binary::kComposeBack)
    return BuildCompose(binary);
  if (binary->op == cst::Binary::kImplies)
    return BuildImplies(binary);
  BinaryOp op;
  switch (binary->op) {
    case cst::Binary::kAdd:
      op = BinaryOp::kAdd;
      break;
    case cst::Binary::kSub:
      op = BinaryOp::kSubtract;
      break;
    case cst::Binary::kMul:
      op = BinaryOp::kMultiply;
      break;
    case cst::Binary::kDiv:
      op = BinaryOp::kDivide;
      break;
    case cst::Binary::kLt:
      op = BinaryOp::kLessThan;
      break;
    case cst::Binary::kLe:
      op = BinaryOp::kLessThanEqual;
      break;
    case cst::Binary::kGt:
      op = BinaryOp::kGreaterThan;
      break;
    case cst::Binary::kGe:
      op = BinaryOp::kGreaterThanEqual;
      break;
    case cst::Binary::kEq:
      op = BinaryOp::kEq;
      break;
    case cst::Binary::kNeq:
      op = BinaryOp::kNeq;
      break;
    case cst::Binary::kAnd:
      op = BinaryOp::kBinaryAnd;
      break;
    case cst::Binary::kOr:
      op = BinaryOp::kBinaryOr;
      break;
    case cst::Binary::kMod:
      op = BinaryOp::kModulus;
      break;
    case cst::Binary::kCoalesce:
    case cst::Binary::kCompose:
    case cst::Binary::kComposeBack:
    default:
      break;
  }
  return BinaryExpr::New(op, Build(binary->lhs), Build(binary->rhs));
}

static inline auto ParseNodeExprKind(const std::string& rhs) -> std::optional<NodeExpr::Kind>;

// `x |> add(_, 1)`: the value is computed once into a local, and every `_` in the stage reads it.
auto ExprBuilder::BuildPipedStage(const cst::Node* value_node, const cst::Node* stage, const Span& where) -> Expr* {
  return BuildStageWith(Build(value_node), stage, where);
}

auto ExprBuilder::BuildStageWith(Expr* value, const cst::Node* stage, const Span& where) -> Expr* {
  LocalsScope pipe_scope(GetOwner(), this);
  // a name no program can write, so it can't clash with anything
  const auto name = "%pipe" + std::to_string(pipe_count_++);
  const auto store = StoreLocalExpr::New(DeclareLocal(where, name), value);
  pipe_locals_.push_back(name);
  const auto built = Build(stage);
  pipe_locals_.pop_back();
  return SeqExpr::New(ExprList{store, built});
}

auto ExprBuilder::BuildStagedPipe(const cst::Pipe* pipe) -> Expr* {
  return BuildPipedStage(pipe->lhs, pipe->stage, pipe->span);
}

static auto HasPlaceholder(const cst::Node* root) -> bool {
  std::vector<const cst::Node*> stack{root};
  while (!stack.empty()) {
    const auto* node = stack.back();
    stack.pop_back();
    if (node->Is<cst::Placeholder>())
      return true;
    node->ForEachChild([&](const cst::Node* child) {
      stack.push_back(child);
    });
  }
  return false;
}

// `f <| x` is `f(x)`; when `f` has a `_`, as in `add(_, 10) <| 200`, the `_` is where `x` goes.
auto ExprBuilder::BuildPipeBack(const cst::PipeBack* back) -> Expr* {
  if (HasPlaceholder(back->function))
    return BuildPipedStage(back->argument, back->function, back->span);

  if (const auto* var = back->function->As<cst::VarRef>()) {
    const auto qname = Qualify(var->name.text);
    if (generic_functions_.contains(qname))
      return SpecializeGenericCall(back, qname, {back->argument});
  }

  if (const auto* variant = back->function->As<cst::VariantRef>()) {
    const auto& name = variant->name.text;
    const auto qtype = QualifyType(name);
    if (distinct_types_.contains(qtype)) {
      Expr* checked = EnforceRefinementByName(back->argument, qtype, Build(back->argument));
      return CastExpr::New(qtype, checked);
    }

    if (IsCastTargetName(name))
      return CastExpr::New(name, Build(back->argument));

    return VariantExpr::New(QualifyVariant(name), Build(back->argument));
  }

  const auto target = Build(back->function);
  return BuildCall(target, ExprList{Build(back->argument)});
}

auto ExprBuilder::BuildWhen(const cst::WhenExpr* when) -> Expr* {
  // `when c { a }` is `if c { a } else { None }`
  return IfExpr::New(Build(when->condition), BuildSeq(when->body), ToSeq(Literal(None::Get())));
}

// `a ?? b` is `match a { Some(x) => x, _ => b }`: `a` is computed once, `b` only when `a` is None, and the
// result is `a` without its None.
auto ExprBuilder::BuildCoalesce(const cst::Binary* binary) -> Expr* {
  const auto match = MatchExpr::New(Build(binary->lhs))->AsMatch();
  {
    LocalsScope arm_scope(GetOwner(), this);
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
    LocalsScope arm_scope(GetOwner(), this);
    const auto name = "%optional" + std::to_string(pipe_count_++);
    const auto pattern = VariantPatternExpr::New("Some", BindingPatternExpr::New(CreateLocal(where->span, name)));
    match->AppendCase(CaseExpr::New(pattern, ToSeq(build(LoadName(object, name))))->AsCase());
  }
  match->SetWildcard(ToSeq(Literal(None::Get())));
  return static_cast<Expr*>(match);
}

// `s[i]`. A constant index that can't be in range is an error here; any other is checked when the
// program runs, where it panics.
auto ExprBuilder::BuildIndex(const cst::Index* ctx) -> Expr* {
  if (ctx->index->Is<cst::RangeExpr>())
    Unsupported(ctx->index, "slicing");
  if (ctx->optional) {
    return BuildOptionalChain(ctx->object, ctx, [&](Expr* object) {
      return IndexExpr::New(object, Build(ctx->index));
    });
  }
  const auto object = Build(ctx->object);
  const auto index = Build(ctx->index);
  if (const auto constant = Fold(index); constant && constant->kind == Constant::kInt) {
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

// `x is pattern` is `match x { pattern => true, _ => false }`
auto ExprBuilder::BuildIs(const cst::IsExpr* is) -> Expr* {
  const auto match = MatchExpr::New(Build(is->value))->AsMatch();
  LocalsScope arm_scope(GetOwner(), this);
  const auto pattern = BuildPattern(is->pattern);
  if (!pattern->IsWildcardPattern())
    match->AppendCase(CaseExpr::New(pattern, ToSeq(Literal(Bool::True())))->AsCase());
  match->SetWildcard(ToSeq(Literal(pattern->IsWildcardPattern() ? Bool::True() : Bool::False())));
  return static_cast<Expr*>(match);
}

// `"x is {pos.x}"` is `"x is " + pos.x` with the value written as text: every `{...}` is turned into a string,
// and the pieces are joined in order. A piece of text that is empty is left out.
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

auto ExprBuilder::BuildImplicitText(const cst::Node* value) -> Expr* {
  const auto kind = ParseNodeExprKind("text");
  if (!kind)
    Error(value, "there is no `#text` element to make this string into");
  const auto property = Property::FindOrCreate(String::New("value"), Type::NoneType());
  NodeExpr::PropertyList properties{};
  properties.push_back(StorePropertyExpr::New(property, Build(value)));
  return static_cast<Expr*>(NodeExpr::New(*kind, std::move(properties))->AsNode());
}

auto ExprBuilder::BuildPipe(const cst::Pipe* pipe) -> Expr* {
  if (pipe->stage != nullptr) {
    if (const auto* cast = pipe->stage->As<cst::Cast>())
      return CastExpr::New(cast->target.text, Build(pipe->lhs));

    return BuildStagedPipe(pipe);
  }

  return PipeInto(Build(pipe->lhs), pipe->callee, pipe->args);
}

auto ExprBuilder::PipeInto(Expr* lhs, const cst::Node* callee, const std::vector<cst::Node*>& pipe_args) -> Expr* {
  Expr* target = nullptr;
  if (const auto* paren = callee->As<cst::Paren>()) {
    target = Build(paren->inner);
  } else {
    std::vector<const cst::Member*> members{};
    const Node* head = callee;
    while (const auto* member = head->As<cst::Member>()) {
      members.push_back(member);
      head = member->object;
    }
    std::reverse(members.begin(), members.end());
    if (head->Is<cst::VariantRef>() && members.empty()) {
      const auto& name = head->As<cst::VariantRef>()->name.text;
      const auto qtype = QualifyType(name);
      if (distinct_types_.contains(qtype)) {
        if (!pipe_args.empty())
          Error(callee, "distinct type constructor '" + name + "' takes no further arguments");

        Expr* checked = EnforceRefinementByName(callee, qtype, lhs);
        return CastExpr::New(qtype, checked);
      }

      if (!pipe_args.empty())
        Error(callee, "a piped variant takes no further arguments");

      return VariantExpr::New(QualifyVariant(name), lhs);
    }

    const auto head_name =
        head->Is<cst::VarRef>() ? head->As<cst::VarRef>()->name.text : head->As<cst::VariantRef>()->name.text;

    if (members.empty() && (head_name == "keep" || head_name == "pause" || head_name == "resume")) {
      ExprList args{lhs};
      for (const auto arg : BuildArgs(pipe_args))
        args.push_back(arg);
      return BuildBenchmarkBuiltin(callee, head_name, std::move(args));
    }

    size_t first = 0;
    if (use_aliases_.contains(head_name) && !members.empty()) {
      target = ResolveImport(callee, head_name, members.front()->member.GetValue());
      first = 1;
    } else if (members.empty() && !use_aliases_.contains(head_name)) {
      const auto qname = Qualify(head_name);
      if (generic_functions_.contains(qname))
        return SpecializeGenericCall(callee, qname, pipe_args, lhs);
    } else {
      target = LoadName(callee, head_name);
    }

    for (size_t idx = first; idx < members.size(); idx++) {
      const auto property = Property::FindOrCreate(String::New(members[idx]->member.GetValue()), Type::NoneType());
      target = GetPropertyExpr::New(target, property);
    }
  }

  ExprList args{lhs};
  for (const auto arg : BuildArgs(pipe_args))
    args.push_back(arg);
  return BuildCall(target, std::move(args));
}

auto ExprBuilder::BuildMember(const cst::Member* ctx) -> Expr* {
  const auto member = ctx->member.GetValue();

  if (in_benchmark_ && ctx->object->Is<cst::VarRef>()) {
    const auto local = GetScope()->GetLocalRecursive(ctx->object->As<cst::VarRef>()->name.text);
    if (local != nullptr && local == active_benchmark_state_ && member == "iterations")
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

  const auto target = Build(ctx->object);
  const auto property = Property::FindOrCreate(String::New(member), Type::NoneType());
  // `a?.b` is None when `a` is
  return GetPropertyExpr::New(target, property, ctx->optional);
}

// `add(_, 10)` outside a pipe: a function of the arguments that are `_`, in order.
static auto HasPlaceholderArg(const cst::Call* call) -> bool {
  for (const auto* arg : call->args) {
    if (arg->Is<cst::Placeholder>())
      return true;
  }
  return false;
}

// `name`, `Name` or `name.member.member`, or a parenthesized expression: what can stand before the
// arguments of a stage.
static auto IsStageCallee(const cst::Node* node) -> bool {
  if (node->Is<cst::Paren>() || node->Is<cst::VarRef>() || node->Is<cst::VariantRef>())
    return true;
  if (const auto* member = node->As<cst::Member>())
    return !member->optional && IsStageCallee(member->object) && !member->object->Is<cst::Paren>();
  return false;
}

auto ExprBuilder::BuildPartial(const cst::Call* call) -> Expr* {
  LocalsScope lambda_scope(GetOwner());
  LambdaExpr::ParamList params{};
  std::vector<const cst::Node*> placeholders{};
  for (const auto* arg : call->args) {
    if (!arg->Is<cst::Placeholder>())
      continue;
    const auto name = "%arg" + std::to_string(pipe_count_++);
    params.push_back(CreateLocal(arg->span, name));
    placeholder_names_[arg] = name;
    placeholders.push_back(arg);
  }
  partial_ = call;
  const auto body = BuildCallExpr(call);
  partial_ = nullptr;
  for (const auto* placeholder : placeholders)
    placeholder_names_.erase(placeholder);
  return LambdaExpr::New(std::move(params), ToSeq(body));
}

auto ExprBuilder::ApplyStage(Expr* value, const cst::Node* stage, const Span& where) -> Expr* {
  if (HasPlaceholder(stage))
    return BuildStageWith(value, stage, where);

  if (const auto* cast = stage->As<cst::Cast>())
    return CastExpr::New(cast->target.text, value);

  if (const auto* call = stage->As<cst::Call>(); call != nullptr && !call->optional && IsStageCallee(call->callee))
    return PipeInto(value, call->callee, call->args);

  if (const auto* variant = stage->As<cst::VariantRef>()) {
    if (IsCastTargetName(variant->name.text))
      return CastExpr::New(variant->name.text, value);

    return VariantExpr::New(QualifyVariant(variant->name.text), value);
  }

  return BuildCall(Build(stage), ExprList{value});
}

// `f >> g` is `(x) => g(f(x))` and `f << g` is `(x) => f(g(x))`. Each operand is a stage, as after a `|>`,
// so `add(10) >> mul(2)` is `(x) => mul(add(x, 10), 2)`. A chain is applied in one function.
auto ExprBuilder::BuildCompose(const cst::Binary* binary) -> Expr* {
  std::vector<const cst::Node*> stages{};
  const cst::Node* node = binary;
  while (const auto* chain = node->As<cst::Binary>()) {
    if (chain->op != binary->op)
      break;
    stages.push_back(chain->rhs);
    node = chain->lhs;
  }
  stages.push_back(node);
  // `stages` is last operand first; `>>` applies the first operand first, `<<` the last
  if (binary->op == cst::Binary::kCompose)
    std::reverse(stages.begin(), stages.end());

  LocalsScope lambda_scope(GetOwner());
  const auto name = "%compose" + std::to_string(pipe_count_++);
  const auto param = CreateLocal(binary->span, name);
  Expr* value = LoadName(binary, name);
  for (const auto* stage : stages)
    value = ApplyStage(value, stage, binary->span);
  return LambdaExpr::New(LambdaExpr::ParamList{param}, ToSeq(value));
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

  // Named colors (matching IsKeyword in expr_builder.cc)
  if (text == "transparent")
    return RgbaColor::New({0.0f, 0.0f, 0.0f, 0.0f});
  if (text == "black")
    return RgbaColor::New({0.0f, 0.0f, 0.0f, 1.0f});
  if (text == "white")
    return RgbaColor::New({1.0f, 1.0f, 1.0f, 1.0f});
  if (text == "red")
    return RgbaColor::New({1.0f, 0.0f, 0.0f, 1.0f});
  if (text == "green")
    return RgbaColor::New({0.0f, 1.0f, 0.0f, 1.0f});
  if (text == "blue")
    return RgbaColor::New({0.0f, 0.0f, 1.0f, 1.0f});
  if (text == "yellow")
    return RgbaColor::New({1.0f, 1.0f, 0.0f, 1.0f});
  if (text == "cyan")
    return RgbaColor::New({0.0f, 1.0f, 1.0f, 1.0f});
  if (text == "magenta")
    return RgbaColor::New({1.0f, 0.0f, 1.0f, 1.0f});
  if (text == "gray")
    return RgbaColor::New({0.5f, 0.5f, 0.5f, 1.0f});
  if (text == "orange")
    return RgbaColor::New({1.0f, 0.64705884f, 0.0f, 1.0f});
  if (text == "purple")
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

auto ExprBuilder::BuildCallExpr(const cst::Call* ctx) -> Expr* {
  // `add(_, 10)` outside a pipe stage: a function waiting for the `_`
  if (ctx != partial_ && pipe_locals_.empty() && HasPlaceholderArg(ctx))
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
      Expr* checked = EnforceRefinementByName(ctx->args[0], qtype, args.front());
      return CastExpr::New(qtype, checked);
    }

    // Existing variant constructor: `Click(payload)`
    const auto args = BuildArgs(ctx->args);
    if (args.size() != 1)
      Error(ctx, "variant '" + name + "' takes exactly one payload");

    return VariantExpr::New(QualifyVariant(name), args.front());
  }

  // `inv.Click(payload)` or `inv.SealedDistinctType(val)`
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

          Expr* checked = EnforceRefinementByName(ctx->args[0], qtype, args.front());
          return CastExpr::New(qtype, checked);
        }
      }
    }
  }

  if (const auto* var = ctx->callee->As<cst::VarRef>()) {
    const auto& name = var->name.text;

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
      if (name == "rgba")
        return ColorCallSpec{ColorModel::kRgbaColor, true};
      if (name == "hsl")
        return ColorCallSpec{ColorModel::kHslaColor, false};
      if (name == "hsla")
        return ColorCallSpec{ColorModel::kHslaColor, true};
      if (name == "hsb")
        return ColorCallSpec{ColorModel::kHsbaColor, false};
      if (name == "hsba")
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
      if (name == "clamp")
        return std::make_pair(MathOp::kClamp, 3);
      if (name == "dot")
        return std::make_pair(MathOp::kDot, 2);
      if (name == "length")
        return std::make_pair(MathOp::kLength, 1);
      if (name == "normalize")
        return std::make_pair(MathOp::kNormalize, 1);
      return std::nullopt;
    }();

    if (math_spec) {
      const auto args = BuildArgs(ctx->args);
      if (args.size() != math_spec->second) {
        Error(ctx, "'" + name + "' takes " + std::to_string(math_spec->second) + " argument(s), got " +
                       std::to_string(args.size()));
      }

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
      return BuildBenchmarkBuiltin(ctx, name, BuildArgs(ctx->args));

    if (const auto op_it = command_ops_.find(name); op_it != command_ops_.end()) {
      const auto& op = op_it->second;
      if (ctx->args.size() != op.param_types.size()) {
        Error(ctx, "command operation '" + name + "' expects " + std::to_string(op.param_types.size()) +
                       " argument(s), got " + std::to_string(ctx->args.size()));
      }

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
      if (eff.has_explicit_uses && !eff.allowed_cmds.contains(op.cmd_name)) {
        Error(ctx, "function '" + std::string(current_function_name_) + "' uses command '" + op.cmd_name +
                       "', which is not declared in its `uses` clause");
      }

      return PerformExpr::New(op.cmd_name, op.op_name, op.is_co, op.is_extern, BuildArgs(ctx->args));
    }
  }

  if (const auto* var = ctx->callee->As<cst::VarRef>()) {
    const auto qname = Qualify(var->name.text);
    if (generic_functions_.contains(qname))
      return SpecializeGenericCall(ctx, qname, ctx->args);
  }

  const auto target = Build(ctx->callee);
  return BuildCall(target, BuildArgs(ctx->args));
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

auto ExprBuilder::BuildBenchmarkBuiltin(const cst::Node* where, const std::string& name, ExprList args) -> Expr* {
  if (name == "keep") {
    if (!in_benchmark_)
      Error(where, "`keep` can only be used inside a `benchmark` block");
    if (args.size() != 1)
      Error(where, "'keep' takes exactly 1 argument, got " + std::to_string(args.size()));
    return BenchmarkKeepExpr::New(args[0]);
  }
  if (name == "pause" || name == "resume") {
    if (!in_benchmark_)
      Error(where, "'" + name + "' can only be used inside a `benchmark` block");
    if (args.size() != 1)
      Error(where, "'" + name + "' takes exactly 1 argument (the BenchmarkState), got " + std::to_string(args.size()));
    return BenchmarkTimerExpr::New(args[0], name == "pause");
  }
  return nullptr;
}

auto ExprBuilder::ResolveBuiltin(const Span& where, const std::string& name) -> Expr* {
  if (builtins_.insert(name).second) {
    const auto fn = Function::New(name);
    if (name == "panic" || name == "print") {
      LocalsScope func_scope(GetOwner());
      Function::ParameterList parameters{};
      parameters.push_back({
          CreateLocal(where, "msg"),
          new NamedTypeExpr("String"),
      });
      fn->SetParameters(std::move(parameters));
      fn->SetReturnType(new NamedTypeExpr("None"));
    }

    if (!module_scope_->CreateLocal(fn->GetName()))
      Error(where, std::format("failed to declare builtin `{}`", name));
  }

  return LoadName(nullptr, name);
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
  LocalsScope lambda_scope(GetOwner(), this);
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
  ExprList entries{};
  for (const auto* entry_node : ctx->entries) {
    const auto* entry = entry_node->As<cst::Arg>();
    if (entry->form == cst::Arg::kNamed || entry->form == cst::Arg::kPun) {
      // a pun, `{ width, }`, has the name's own value as its value
      const auto property = Property::FindOrCreate(String::New(entry->name.text), Type::NoneType());
      entries.push_back(StorePropertyExpr::New(property, Build(entry->value)));
    } else if (entry->form == cst::Arg::kSpread) {
      entries.push_back(SpreadExpr::New(Build(entry->value)));
    }
  }

  return RecordExpr::NewOrdered(std::move(entries));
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
      value = EnforceRefinement(binding->value, binding->annotation, value);
    const auto discard = DeclareLocal(binding->span, "%discard" + std::to_string(pipe_count_++));
    auto* store = StoreLocalExpr::New(discard, value);
    store->SetDirectives(BuildDirectives(binding->directives));
    return store;
  }

  StoreLocalExpr* store = nullptr;
  if (binding->is_let) {
    if (!binding->name.text.empty() && std::isupper(static_cast<unsigned char>(binding->name.text.front()))) {
      Error(binding->name.span, "capitalized name `" + binding->name.text +
                                    "` can only be bound to a `concept` type (for example `let " + binding->name.text +
                                    ": MyConcept<T> = ...`)");
    }

    auto value = Build(binding->value);
    if (binding->annotation != nullptr && !InTest() && IsExternalSealedTypeNode(binding->annotation)) {
      if (binding->value->Is<cst::RecordLit>() || binding->value->Is<cst::RecordUpdate>())
        Error(binding->value, "cannot construct or mutate a `sealed` record type outside its defining module");
    }

    if (binding->annotation != nullptr)
      value = EnforceRefinement(binding->value, binding->annotation, value);

    const auto local = DeclareLocal(binding->name.span, binding->name.text);
    unused_tracker_.TrackLocal(local, binding->name, binding->is_ghost || ghost_.InGhostContext());
    store = StoreLocalExpr::New(local, value);
    store->SetAnnotation(BuildType(binding->annotation));
    // a value the compiler can compute can be used by a `static-assert`
    if (const auto constant = Fold(value))
      constants_[local] = *constant;

  } else {
    const auto& name = binding->name.text;
    if (!GetScope()->GetLocalRecursive(name))
      Error(binding->name.span, "cannot redefine '" + name + "': it is not defined");

    const auto value = Build(binding->value);
    const auto local = DeclareLocal(binding->name.span, name);
    store = StoreLocalExpr::New(local, value);
    if (const auto constant = Fold(value))
      constants_[local] = *constant;
  }

  const auto local = DeclareLocal(binding->name.span, binding->name.text);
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
    for (const auto& f : rec->GetFields())
      fields.push_back({f.name, SubstituteTypeParams(f.type, sub), f.optional});
    return new RecordTypeExpr(std::move(fields));
  }

  if (const auto* onion = type->AsUnion()) {
    std::vector<TypeExpr*> members{};
    for (auto* m : onion->GetMembers())
      members.push_back(SubstituteTypeParams(m, sub));
    return new UnionTypeExpr(std::move(members));
  }

  return type;
}

auto ExprBuilder::GenerateLawSamples(TypeExpr* type, int depth) -> ExprList {
  if (!type || depth > 3)
    return {Literal(None::Get())};

  // 1. Named types: built-in primitives, generic containers (`Seq<T>`, `Optional<T>`), or user `type` declarations
  if (const auto* named = type->AsNamed()) {
    const auto& name = named->GetTypeName();
    if (name == "Int") {
      return {
          Literal(Int::New(0)),
          Literal(Int::New(1)),
          Literal(Int::New(-1)),
          Literal(Int::New(42)),
      };
    }
    if (name == "Float") {
      return {
          Literal(Float::New(0.0)),
          Literal(Float::New(1.0)),
          Literal(Float::New(-1.0)),
          Literal(Float::New(0.5)),
      };
    }
    if (name == "Bool") {
      return {Literal(Bool::False()), Literal(Bool::True())};
    }
    if (name == "String") {
      return {
          Literal(String::New("")),
          Literal(String::New("a")),
          Literal(String::New("kura")),
      };
    }
    if (name == "None") {
      return {Literal(None::Get())};
    }
    if (name == "Px") {
      return {Literal(Px::New(0.0)), Literal(Px::New(10.0)), Literal(Px::New(100.0))};
    }
    if (name == "Pct") {
      return {Literal(Pct::New(0.0)), Literal(Pct::New(50.0)), Literal(Pct::New(100.0))};
    }
    if (name == "Fr") {
      return {Literal(Fr::New(1.0)), Literal(Fr::New(2.0))};
    }
    if (name == "Optional" && named->GetArgs().size() == 1) {
      ExprList out{Literal(None::Get())};
      for (auto* inner : GenerateLawSamples(named->GetArgs()[0], depth + 1))
        out.push_back(VariantExpr::New("Some", inner));
      return out;
    }
    if (name == "Seq" && named->GetArgs().size() == 1) {
      auto elem_samples = GenerateLawSamples(named->GetArgs()[0], depth + 1);
      ExprList out{ListExpr::New({})};
      if (!elem_samples.empty())
        out.push_back(ListExpr::New({elem_samples[0]}));
      if (elem_samples.size() >= 2)
        out.push_back(ListExpr::New({elem_samples[0], elem_samples[1]}));
      return out;
    }

    // Look up user-declared `type Name = ...` in `module_->types`
    for (const auto* decl : module_->types) {
      if (decl->GetName() == name) {
        std::unordered_map<std::string, TypeExpr*> sub{};
        const auto& tparams = decl->GetParams();
        const auto& targs = named->GetArgs();
        for (size_t i = 0; i < std::min(tparams.size(), targs.size()); ++i)
          sub[tparams[i]] = targs[i];
        return GenerateLawSamples(SubstituteTypeParams(decl->GetDefinition(), sub), depth + 1);
      }
    }
  }

  // 2. Record types (`{ id: Int, age: Int }`) -> synthesize 4 boundary/mixed record literals
  if (const auto* rec = type->AsRecord()) {
    const auto& fields = rec->GetFields();
    if (fields.empty())
      return {RecordExpr::NewOrdered({})};

    std::vector<ExprList> field_samples{};
    size_t max_samples = 1;
    for (const auto& f : fields) {
      auto s = GenerateLawSamples(f.type, depth + 1);
      max_samples = std::max(max_samples, s.size());
      field_samples.push_back(std::move(s));
    }

    const size_t count = std::min<size_t>(max_samples, 4);
    ExprList out{};
    for (size_t k = 0; k < count; ++k) {
      ExprList entries{};
      for (size_t f_idx = 0; f_idx < fields.size(); ++f_idx) {
        const auto& samples = field_samples[f_idx];
        Expr* val = samples[k % samples.size()];
        const auto prop = Property::FindOrCreate(String::New(fields[f_idx].name), Type::NoneType());
        entries.push_back(StorePropertyExpr::New(prop, val));
      }
      out.push_back(RecordExpr::NewOrdered(std::move(entries)));
    }
    return out;
  }

  // 3. Tuple types (`(Int, String)`)
  if (const auto* tuple = type->AsTuple()) {
    const auto& elems = tuple->GetElements();
    std::vector<ExprList> elem_samples{};
    size_t max_samples = 1;
    for (auto* e : elems) {
      auto s = GenerateLawSamples(e, depth + 1);
      max_samples = std::max(max_samples, s.size());
      elem_samples.push_back(std::move(s));
    }

    const size_t count = std::min<size_t>(max_samples, 4);
    ExprList out{};
    for (size_t k = 0; k < count; ++k) {
      ExprList items{};
      for (size_t i = 0; i < elems.size(); ++i)
        items.push_back(elem_samples[i][k % elem_samples[i].size()]);
      out.push_back(TupleExpr::New(std::move(items)));
    }
    return out;
  }

  // 4. Union / Enum types (`Less | Equal | Greater` or `Some(Int) | None`)
  if (const auto* onion = type->AsUnion()) {
    ExprList out{};
    for (auto* member : onion->GetMembers()) {
      if (const auto* variant = member->AsVariant()) {
        for (auto* payload_sample : GenerateLawSamples(variant->GetPayload(), depth + 1))
          out.push_back(VariantExpr::New(variant->GetTypeName(), payload_sample));
      } else if (const auto* named = member->AsNamed();
                 named && named->GetArgs().empty() &&
                 (info_->variants.contains(named->GetTypeName()) ||
                  (!prefix_.empty() && named->GetTypeName().starts_with(prefix_)))) {
        out.push_back(VariantExpr::New(named->GetTypeName()));
      } else {
        for (auto* sub_sample : GenerateLawSamples(member, depth + 1))
          out.push_back(sub_sample);
      }
    }
    return out;
  }

  if (const auto* variant = type->AsVariant()) {
    ExprList out{};
    for (auto* payload_sample : GenerateLawSamples(variant->GetPayload(), depth + 1))
      out.push_back(VariantExpr::New(variant->GetTypeName(), payload_sample));
    return out;
  }

  return {Literal(None::Get())};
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
    if (const auto folded = Fold(cond)) {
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

void ExprBuilder::CheckConceptRefinements(const cst::Node* where, const cst::Node* concept_type_node,
                                          const Witness& witness) {
  std::vector<const cst::Node*> predicates{};
  const auto collect = [&](auto& self, const cst::Node* node) -> void {
    if (!node)
      return;
    if (const auto* named = node->As<cst::NamedType>()) {
      if (const auto it = concepts_.find(Qualify(named->name.text)); it != concepts_.end())
        predicates.insert(predicates.end(), it->second.predicates.begin(), it->second.predicates.end());
      else if (const auto it2 = concepts_.find(named->name.text); it2 != concepts_.end())
        predicates.insert(predicates.end(), it2->second.predicates.begin(), it2->second.predicates.end());
    } else if (const auto* qual = node->As<cst::QualifiedType>()) {
      const auto mod_it = module_aliases_.find(qual->qualifier.text);
      if (mod_it != module_aliases_.end()) {
        if (const auto c_it = mod_it->second->concepts.find(qual->member.GetValue());
            c_it != mod_it->second->concepts.end())
          predicates.insert(predicates.end(), c_it->second.predicates.begin(), c_it->second.predicates.end());
      }
    } else if (const auto* inter = node->As<cst::IntersectionType>()) {
      for (const auto* m : inter->members)
        self(self, m);
    }
  };
  collect(collect, concept_type_node);
  if (predicates.empty())
    return;

  const auto* saved_witness = active_refined_witness_;
  active_refined_witness_ = &witness;
  for (const auto* pred : predicates) {
    Expr* cond = Build(pred);
    if (const auto folded = Fold(cond)) {
      if (folded->kind != Constant::kBool) {
        active_refined_witness_ = saved_witness;
        Error(pred, "concept `when` refinement condition must evaluate to a Bool");
      }
      if (!folded->boolean) {
        active_refined_witness_ = saved_witness;
        Error(where, "witness `" + witness.name + "` violates concept `when` refinement: `" + TextOf(pred) + "`");
      }
    }
  }
  active_refined_witness_ = saved_witness;
}

// `let { a, b: c } = value` evaluates the value once into a local, then binds each name to a field of it.
// A name that isn't a field of the value is an error where the field is read.
auto ExprBuilder::BuildBindings(const cst::Binding* binding) -> std::vector<StoreLocalExpr*> {
  if (binding->is_let && binding->pattern == nullptr) {
    const bool annotated_concept = binding->annotation != nullptr && IsConceptTypeNode(binding->annotation);
    const bool is_intersect_expr = binding->value && binding->value->Is<cst::Binary>() &&
                                   binding->value->As<cst::Binary>()->op == cst::Binary::kIntersect;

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

    // In BuildBindings, before EvalComptimeWitness:
    if (annotated_concept || is_intersect_expr) {
      if (!InTest() && binding->annotation != nullptr && IsSealedConceptNode(binding->annotation)) {
        // Only allow referencing an existing `pub` witness from that module; forbid constructing a new one
        const bool is_existing_ref = binding->value->Is<cst::Member>() || binding->value->Is<cst::VariantRef>() ||
                                     binding->value->Is<cst::VarRef>();
        if (!is_existing_ref)
          Error(binding, "cannot implement `sealed concept` outside its defining module");
      }

      Witness w = EvalComptimeWitness(binding->value, binding->annotation, binding->name.text);
      w.name = binding->name.text;

      // After verifying required methods, validate any `when` refinements on the concept!
      if (binding->annotation != nullptr) {
        CheckConceptRefinements(binding, binding->annotation, w);
        std::vector<std::pair<std::string, const cst::Node*>> req_methods{};
        std::vector<const cst::LawDecl*> req_laws{};
        ResolveConceptMethods(binding->annotation, req_methods, req_laws);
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

void ExprBuilder::Destructure(const cst::Node* pattern, const std::string& source, std::vector<StoreLocalExpr*>& out) {
  const auto bind_elem = [&](const cst::Node* elem, Expr* load) {
    if (const auto* binding = elem->As<cst::BindingPattern>()) {
      const auto local = DeclareLocal(binding->name.span, binding->name.text);
      unused_tracker_.TrackLocal(local, binding->name);
      out.push_back(StoreLocalExpr::New(local, load));
    } else if (elem->Is<cst::WildcardPattern>()) {
      // discard
    } else if (elem->Is<cst::TuplePattern>() || elem->Is<cst::RecordPattern>()) {
    } else if (elem->Is<cst::TuplePattern>() || elem->Is<cst::RecordPattern>()) {
      const auto nested = "%destructure" + std::to_string(pipe_count_++);
      const auto local = DeclareLocal(elem->span, nested);
      out.push_back(StoreLocalExpr::New(local, load));
      Destructure(elem, nested, out);
    } else {
      Unsupported(elem, "a pattern that can fail in a `let`");
    }
  };

  if (const auto* tuple = pattern->As<cst::TuplePattern>()) {
    const size_t total_pat = tuple->elements.size();
    if (tuple->rest_index < 0) {
      for (size_t i = 0; i < total_pat; i++) {
        const auto load =
            IndexExpr::New(LoadName(tuple->elements[i], source), Literal(Int::New(static_cast<int64_t>(i))));
        bind_elem(tuple->elements[i], load);
      }
      return;
    }

    // Prefix elements before `...rest`
    const size_t prefix = static_cast<size_t>(tuple->rest_index);
    const size_t suffix = total_pat - prefix;
    for (size_t i = 0; i < prefix; i++) {
      const auto load =
          IndexExpr::New(LoadName(tuple->elements[i], source), Literal(Int::New(static_cast<int64_t>(i))));
      bind_elem(tuple->elements[i], load);
    }

    // Named `...rest` -> SliceTupleExpr(source, prefix, suffix)
    if (!tuple->rest.missing && !tuple->rest.text.empty()) {
      const auto slice = SliceTupleExpr::New(LoadName(tuple, source), prefix, suffix);
      const auto local = DeclareLocal(tuple->rest.span, tuple->rest.text);
      unused_tracker_.TrackLocal(local, tuple->rest);
      out.push_back(StoreLocalExpr::New(local, slice));
    }

    // Suffix elements after `...rest`
    for (size_t j = 0; j < suffix; j++) {
      const int64_t neg_idx = -static_cast<int64_t>(suffix - j);
      const auto load = IndexExpr::New(LoadName(tuple->elements[prefix + j], source), Literal(Int::New(neg_idx)));
      bind_elem(tuple->elements[prefix + j], load);
    }
    return;
  }

  // Existing RecordPattern handling...

  if (const auto* tuple = pattern->As<cst::TuplePattern>()) {
    for (size_t i = 0; i < tuple->elements.size(); i++) {
      const auto* elem = tuple->elements[i];
      const auto load = IndexExpr::New(LoadName(elem, source), Literal(Int::New(static_cast<int64_t>(i))));
      if (const auto* binding = elem->As<cst::BindingPattern>()) {
        const auto local = DeclareLocal(binding->name.span, binding->name.text);
        unused_tracker_.TrackLocal(local, binding->name);
        out.push_back(StoreLocalExpr::New(local, load));
      } else if (elem->Is<cst::WildcardPattern>()) {
        continue;
      } else if (elem->Is<cst::TuplePattern>() || elem->Is<cst::RecordPattern>()) {
        const auto nested = "%destructure" + std::to_string(pipe_count_++);
        const auto local = DeclareLocal(elem->span, nested);
        out.push_back(StoreLocalExpr::New(local, load));
        Destructure(elem, nested, out);
      } else {
        Unsupported(elem, "a pattern that can fail in a `let`");
      }
    }
    return;
  }

  const auto* record = pattern->As<cst::RecordPattern>();
  if (record == nullptr)
    Unsupported(pattern, "a pattern that can fail in a `let`");
  if (record->has_type)
    Unsupported(pattern, "a type name in a destructuring `let`");
  if (record->has_rest)
    Unsupported(pattern, "`...rest` in a destructuring `let`");
  for (const auto* field_node : record->fields) {
    const auto* field = field_node->As<cst::FieldPattern>();
    const auto property = Property::FindOrCreate(String::New(field->name.text), Type::NoneType());
    const auto load = GetPropertyExpr::New(LoadName(field, source), property);

    if (field->pattern == nullptr) {
      const auto local = DeclareLocal(field->name.span, field->name.text);
      unused_tracker_.TrackLocal(local, field->name);
      out.push_back(StoreLocalExpr::New(local, load));
    } else if (const auto* binding = field->pattern->As<cst::BindingPattern>()) {
      const auto local = DeclareLocal(binding->name.span, binding->name.text);
      unused_tracker_.TrackLocal(local, binding->name);
      out.push_back(StoreLocalExpr::New(local, load));
    } else if (field->pattern->Is<cst::WildcardPattern>()) {
      continue;
    } else if (field->pattern->Is<cst::RecordPattern>() || field->pattern->Is<cst::TuplePattern>()) {
      const auto nested = "%destructure" + std::to_string(pipe_count_++);
      out.push_back(StoreLocalExpr::New(DeclareLocal(field->span, nested), load));
      Destructure(field->pattern, nested, out);
    } else {
      Unsupported(field->pattern, "a pattern that can fail in a `let`");
    }
  }
}

// ╭────────────────╮
// │ Record updates │
// ╰────────────────╯
static auto UpdateOp(const cst::UpdateEntry::Op op) -> BinaryOp {
  switch (op) {
    case cst::UpdateEntry::kAdd:
      return BinaryOp::kAdd;
    case cst::UpdateEntry::kSub:
      return BinaryOp::kSubtract;
    case cst::UpdateEntry::kMul:
      return BinaryOp::kMultiply;
    case cst::UpdateEntry::kDiv:
      return BinaryOp::kDivide;
    default:
      return BinaryOp::kModulus;
  }
}

auto ExprBuilder::BuildRecordUpdate(const cst::RecordUpdate* update) -> Expr* {
  std::vector<const cst::UpdateEntry*> entries{};
  for (const auto* entry : update->entries)
    entries.push_back(entry->As<cst::UpdateEntry>());
  return BuildUpdateLevel(update->base, {}, entries);
}

// The record at `base.prefix`, copied with the fields the entries name. Entries with a longer path update a
// record inside, so they become an update of that field's record.
auto ExprBuilder::BuildUpdateLevel(const cst::Node* base, const std::vector<std::string>& prefix,
                                   const std::vector<const cst::UpdateEntry*>& entries) -> Expr* {
  const auto depth = prefix.size();
  const auto property_of = [](const std::string& name) {
    return Property::FindOrCreate(String::New(name), Type::NoneType());
  };
  // built each time it is needed: an Expr can't have two parents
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

// ╭────────────────╮
// │ static-assert  │
// ╰────────────────╯
auto ExprBuilder::Fold(Expr* expr) const -> std::optional<Constant> {
  if (expr == nullptr)
    return std::nullopt;
  Constant result{};
  if (expr->IsLiteral()) {
    auto* value = expr->AsLiteral()->GetValue();
    if (const auto* b = dynamic_cast<Bool*>(value)) {
      result.kind = Constant::kBool;
      result.boolean = b->GetValue();
    } else if (const auto* i = dynamic_cast<Int*>(value)) {
      result.kind = Constant::kInt;
      result.integer = i->GetValue();
    } else if (const auto* f = dynamic_cast<Float*>(value)) {
      result.kind = Constant::kFloat;
      result.real = f->GetValue();
    } else if (const auto* str = dynamic_cast<String*>(value)) {
      result.kind = Constant::kString;
      result.text = str->GetValue();
    } else if (const auto* pct = dynamic_cast<Pct*>(value)) {
      result.kind = Constant::kPct;
      result.real = pct->GetValue();
#define DEFINE_COLOR_LIT(Name)                           \
  }                                                      \
  else if (const auto* c = dynamic_cast<Name*>(value)) { \
    result.kind = Constant::kColor;                      \
    result.color_model = ColorModel::k##Name;            \
    result.color = c->GetStorage();
      FOR_EACH_COLOR_MODEL(DEFINE_COLOR_LIT)
#undef DEFINE_COLOR_LIT
    } else {
      return std::nullopt;
    }

    return result;
  }
  if (expr->IsLoadLocal()) {
    const auto found = constants_.find(expr->AsLoadLocal()->GetLocal());
    if (found == constants_.end())
      return std::nullopt;
    return found->second;
  }

  if (const auto* prop = expr->AsGetProperty()) {
    const auto& name = prop->GetProperty()->GetPropertyName()->GetValue();
    // Fold literal Vec2 / Vec3 / Rect
    if (const auto* lit = prop->GetInstance()->AsLiteral()) {
      if (const auto* v2 = dynamic_cast<Vec2*>(lit->GetValue())) {
        if (name == "x") {
          result.kind = Constant::kFloat;
          result.real = v2->GetValue().x;
          return result;
        }
        if (name == "y") {
          result.kind = Constant::kFloat;
          result.real = v2->GetValue().y;
          return result;
        }
      } else if (const auto* v3 = dynamic_cast<Vec3*>(lit->GetValue())) {
        if (name == "x") {
          result.kind = Constant::kFloat;
          result.real = v3->GetValue().x;
          return result;
        }
        if (name == "y") {
          result.kind = Constant::kFloat;
          result.real = v3->GetValue().y;
          return result;
        }
        if (name == "z") {
          result.kind = Constant::kFloat;
          result.real = v3->GetValue().z;
          return result;
        }
      } else if (const auto* r = dynamic_cast<Rect*>(lit->GetValue())) {
        if (name == "x") {
          result.kind = Constant::kFloat;
          result.real = r->GetValue().x;
          return result;
        }
        if (name == "y") {
          result.kind = Constant::kFloat;
          result.real = r->GetValue().y;
          return result;
        }
        if (name == "w" || name == "width") {
          result.kind = Constant::kFloat;
          result.real = r->GetValue().width;
          return result;
        }
        if (name == "h" || name == "height") {
          result.kind = Constant::kFloat;
          result.real = r->GetValue().height;
          return result;
        }
      }
    }

    if (const auto obj = Fold(prop->GetInstance()); obj && obj->kind == Constant::kColor) {
      result.kind = Constant::kFloat;
      if (name == "a" || name == "alpha") {
        result.real = obj->color.a;
        return result;
      }
      if (obj->color_model == ColorModel::kRgbaColor || obj->color_model == ColorModel::kSrgbaColor) {
        if (name == "r" || name == "red") {
          result.real = obj->color.c0;
          return result;
        }
        if (name == "g" || name == "green") {
          result.real = obj->color.c1;
          return result;
        }
        if (name == "b" || name == "blue") {
          result.real = obj->color.c2;
          return result;
        }
      } else if (obj->color_model == ColorModel::kHslaColor) {
        if (name == "h" || name == "hue") {
          result.real = obj->color.c0;
          return result;
        }
        if (name == "s" || name == "saturation") {
          result.real = obj->color.c1;
          return result;
        }
        if (name == "l" || name == "lightness") {
          result.real = obj->color.c2;
          return result;
        }
      } else if (obj->color_model == ColorModel::kHsbaColor) {
        if (name == "h" || name == "hue") {
          result.real = obj->color.c0;
          return result;
        }
        if (name == "s" || name == "saturation") {
          result.real = obj->color.c1;
          return result;
        }
        if (name == "v" || name == "value" || name == "b" || name == "brightness") {
          result.real = obj->color.c2;
          return result;
        }
      }
    }
  }

  if (const auto* nc = expr->AsNewColor()) {
    const auto normalize = [&](Expr* comp, const int lane) -> std::optional<float> {
      const auto val = Fold(comp);
      if (!val)
        return std::nullopt;
      if (val->kind == Constant::kPct && !(lane == 0 && nc->GetModel() != ColorModel::kRgbaColor))
        return static_cast<float>(val->real / 100.0);
      if (val->kind == Constant::kInt) {
        if (nc->GetModel() == ColorModel::kRgbaColor && lane < 3)
          return static_cast<float>(static_cast<double>(val->integer) / 255.0);
        return static_cast<float>(val->integer);
      }
      if (val->kind == Constant::kFloat)
        return static_cast<float>(val->real);
      return std::nullopt;
    };

    const auto c0 = normalize(nc->GetC0(), 0);
    const auto c1 = normalize(nc->GetC1(), 1);
    const auto c2 = normalize(nc->GetC2(), 2);
    const auto a = normalize(nc->GetAlpha(), 3);
    if (!c0 || !c1 || !c2 || !a)
      return std::nullopt;
    result.kind = Constant::kColor;
    result.color_model = nc->GetModel();
    result.color = ColorStorage{*c0, *c1, *c2, *a};
    return result;
  }

  if (const auto* cc = expr->AsCastColor()) {
    const auto src = Fold(cc->GetValue());
    if (!src || src->kind != Constant::kColor)
      return std::nullopt;
    result.kind = Constant::kColor;
    result.color_model = cc->GetTarget();
    result.color = FoldColorConvert(src->color, src->color_model, cc->GetTarget());
    return result;
  }

  const auto numeric = [](const Constant& c) {
    return c.kind == Constant::kInt || c.kind == Constant::kFloat;
  };
  const auto as_real = [](const Constant& c) {
    return c.kind == Constant::kInt ? static_cast<double>(c.integer) : c.real;
  };
  if (expr->IsUnary()) {
    const auto* unary = expr->AsUnary();
    const auto operand = Fold(unary->GetValue());
    if (!operand)
      return std::nullopt;
    if (unary->IsBang() && operand->kind == Constant::kBool) {
      result.kind = Constant::kBool;
      result.boolean = !operand->boolean;
      return result;
    }
    if (unary->IsMinus() && numeric(*operand)) {
      result = *operand;
      result.integer = -result.integer;
      result.real = -result.real;
      return result;
    }
    if (unary->IsPlus() && numeric(*operand))
      return operand;
    return std::nullopt;
  }
  if (expr->IsBinary()) {
    const auto* binary = expr->AsBinary();
    const auto lhs = Fold(binary->GetLeft());
    if (lhs && lhs->kind == Constant::kBool) {
      if (binary->IsBinaryOr() && lhs->boolean)
        return Constant{.kind = Constant::kBool, .boolean = true};
      if (binary->IsBinaryAnd() && !lhs->boolean)
        return Constant{.kind = Constant::kBool, .boolean = false};
    }
    const auto rhs = Fold(binary->GetRight());
    if (!lhs || !rhs)
      return std::nullopt;
    if (lhs->kind == Constant::kBool && rhs->kind == Constant::kBool) {
      result.kind = Constant::kBool;
      if (binary->IsBinaryAnd())
        result.boolean = lhs->boolean && rhs->boolean;
      else if (binary->IsBinaryOr())
        result.boolean = lhs->boolean || rhs->boolean;
      else if (binary->IsImplies())
        result.boolean = !lhs->boolean || rhs->boolean;
      else if (binary->IsEq())
        result.boolean = lhs->boolean == rhs->boolean;
      else if (binary->IsNeq())
        result.boolean = lhs->boolean != rhs->boolean;
      else
        return std::nullopt;
      return result;
    }
    if (lhs->kind == Constant::kColor && rhs->kind == Constant::kColor) {
      const bool same = lhs->color_model == rhs->color_model && lhs->color.c0 == rhs->color.c0 &&
                        lhs->color.c1 == rhs->color.c1 && lhs->color.c2 == rhs->color.c2 &&
                        lhs->color.a == rhs->color.a;
      result.kind = Constant::kBool;
      if (binary->IsEq())
        result.boolean = same;
      else if (binary->IsNeq())
        result.boolean = !same;
      else
        return std::nullopt;
      return result;
    }
    if (lhs->kind == Constant::kString && rhs->kind == Constant::kString) {
      result.kind = Constant::kBool;
      if (binary->IsEq())
        result.boolean = lhs->text == rhs->text;
      else if (binary->IsNeq())
        result.boolean = lhs->text != rhs->text;
      else
        return std::nullopt;
      return result;
    }
    if (!numeric(*lhs) || !numeric(*rhs))
      return std::nullopt;
    const auto both_int = lhs->kind == Constant::kInt && rhs->kind == Constant::kInt;
    const auto l = as_real(*lhs);
    const auto r = as_real(*rhs);
    const auto compare = [&](const bool value) {
      result.kind = Constant::kBool;
      result.boolean = value;
      return result;
    };
    if (binary->IsEq())
      return compare(both_int ? lhs->integer == rhs->integer : l == r);
    if (binary->IsNeq())
      return compare(both_int ? lhs->integer != rhs->integer : l != r);
    if (binary->IsLessThan())
      return compare(both_int ? lhs->integer < rhs->integer : l < r);
    if (binary->IsLessThanEqual())
      return compare(both_int ? lhs->integer <= rhs->integer : l <= r);
    if (binary->IsGreaterThan())
      return compare(both_int ? lhs->integer > rhs->integer : l > r);
    if (binary->IsGreaterThanEqual())
      return compare(both_int ? lhs->integer >= rhs->integer : l >= r);
    if (both_int) {
      result.kind = Constant::kInt;
      if (binary->IsAdd())
        result.integer = lhs->integer + rhs->integer;
      else if (binary->IsSubtract())
        result.integer = lhs->integer - rhs->integer;
      else if (binary->IsMultiply())
        result.integer = lhs->integer * rhs->integer;
      else if (binary->IsDivide() && rhs->integer != 0)
        result.integer = lhs->integer / rhs->integer;
      else if (binary->IsModulus() && rhs->integer != 0)
        result.integer = lhs->integer % rhs->integer;
      else
        return std::nullopt;
      return result;
    }
    result.kind = Constant::kFloat;
    if (binary->IsAdd())
      result.real = l + r;
    else if (binary->IsSubtract())
      result.real = l - r;
    else if (binary->IsMultiply())
      result.real = l * r;
    else if (binary->IsDivide() && r != 0.0)
      result.real = l / r;
    else
      return std::nullopt;
    return result;
  }
  return std::nullopt;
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

  if (const auto folded = Fold(cond)) {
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

// Checked while compiling: the condition must be something the compiler can compute from literals and
// from the `let`s before it that are themselves computable.
void ExprBuilder::BuildStaticAssert(const cst::StaticAssert* assertion) {
  const auto condition = Fold(Build(assertion->condition));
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
  LocalsScope block_scope(GetOwner(), this);
  SetScope block_rules(this);
  ExprList body{};
  std::vector<DeferExpr*> deferred{};
  for (const auto* stmt : block->statements) {
    if (const auto* binding = stmt->As<cst::Binding>()) {
      for (const auto store : BuildBindings(binding))
        body.push_back(store);
    } else if (const auto* rule = stmt->As<cst::SetRule>()) {
      RejectViewRules(rule, "a block");
      AddSetRule(rule);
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
    } else {
      body.push_back(Build(stmt));
    }
  }

  Expr* result = block->result ? Build(block->result) : Literal(None::Get());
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

// ╭──────────────╮
// │ Control flow │
// ╰──────────────╯
auto ExprBuilder::BuildIf(const cst::IfExpr* ctx) -> Expr* {
  const auto condition = Build(ctx->condition);
  const auto then_expr = BuildSeq(ctx->then_branch);
  // else-if chains arrive as a nested IfExpr; wrap it so Else is always a Seq.
  const auto else_expr = BuildSeq(ctx->else_branch);
  return IfExpr::New(condition, then_expr, else_expr);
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
    const auto local = CreateLocal(binding->span, binding->name.text);
    unused_tracker_.TrackParam(local, binding->name);
    return BindingPatternExpr::New(local);
  }
  if (const auto* type = node->As<cst::TypePattern>()) {
    // `inv.Message => ...` is expanded where the arm is built, one arm to a variant (see BuildTypeArms).
    Error(type, "a type of a module can only be matched as an arm of a `match`: `" + type->qualifier.text + "." +
                    type->member.text + " => ...`");
  }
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

// `inv.Message => body`: an arm for every variant a value of the module's type can be.
//
// A value is told to be one variant or another by its name at run time, and the type of a match's subject is
// the whole union: it is not made narrower by the arm that matched. So that the arm's body gets what `inv.update`
// needs, a `inv.Message`, and not the program's whole `Message`, each variant gets an arm of its own, and in it
// the subject is built again as that variant, out of what the arm's pattern took from it:
//
//     inv.Add     => body(msg = inv.Add)
//     inv.Set(p)  => body(msg = inv.Set(p))
void ExprBuilder::BuildTypeArms(MatchExpr* expr, const cst::MatchArm* arm, const cst::TypePattern* type,
                                LocalVariable* subject) {
  const auto alias = module_aliases_.find(type->qualifier.text);
  if (alias == module_aliases_.end())
    Error(type, "'" + type->qualifier.text + "' is not an imported module");

  const auto member = type->member.GetValue();
  const auto full = alias->second->prefix + member;
  const auto& decls = module_->types;
  const auto found = std::find_if(decls.begin(), decls.end(), [&](const auto* decl) {
    return decl->GetName() == full;
  });
  if (found == decls.end())
    Error(type, "the module '" + type->qualifier.text + "' has no type named '" + member + "'");

  // what each variant is called in the program, and whether it carries something
  struct Variant {
    std::string name;
    bool has_payload;
  };
  std::vector<Variant> variants{};
  const auto add = [&](TypeExpr* part) {
    if (const auto variant = part->AsVariant())
      variants.push_back({variant->GetTypeName(), variant->GetPayload() != nullptr});
    else if (const auto named = part->AsNamed();
             named && named->GetArgs().empty() &&
             alias->second->variants.contains(named->GetTypeName().substr(alias->second->prefix.size())))
      variants.push_back({named->GetTypeName(), false});
  };
  const auto definition = (*found)->GetDefinition();
  if (const auto onion = definition->AsUnion()) {
    for (auto* part : onion->GetMembers())
      add(part);
  } else {
    add(definition);
  }
  if (variants.empty())
    Error(type, "'" + type->qualifier.text + "." + member + "' has no variants to match");

  for (const auto& variant : variants) {
    LocalsScope arm_scope(GetOwner(), this);
    PatternExpr* pattern = nullptr;
    std::function<Expr*()> again;
    if (variant.has_payload) {
      const auto payload = CreateLocal(arm->span, "%payload" + std::to_string(pipe_count_++));
      pattern = VariantPatternExpr::New(variant.name, BindingPatternExpr::New(payload));
      again = [name = variant.name, payload]() -> Expr* {
        return VariantExpr::New(name, LoadLocalExpr::New(payload));
      };
    } else {
      pattern = VariantPatternExpr::New(variant.name, nullptr);
      again = [name = variant.name]() -> Expr* {
        return VariantExpr::New(name);
      };
    }

    // in the arm, the subject is this variant
    const auto outer_local = narrowed_local_;
    const auto outer_again = narrowed_again_;
    narrowed_local_ = subject;
    narrowed_again_ = again;
    Expr* guard = arm->guard != nullptr ? Build(arm->guard) : nullptr;
    const auto body = BuildSeq(arm->body);
    narrowed_local_ = outer_local;
    narrowed_again_ = outer_again;

    expr->AppendCase(CaseExpr::New(pattern, body, guard)->AsCase());
  }
}

auto ExprBuilder::BuildMatch(const cst::MatchExpr* ctx) -> Expr* {
  const auto scrutinee = Build(ctx->scrutinee);
  const auto expr = MatchExpr::New(scrutinee)->AsMatch();
  // the variable the arms are about, when there is one: what a `inv.Message` arm makes narrower
  LocalVariable* subject = scrutinee->IsLoadLocal() ? scrutinee->AsLoadLocal()->GetLocal() : nullptr;
  for (const auto* arm_node : ctx->arms) {
    const auto* arm = arm_node->As<cst::MatchArm>();
    if (const auto* type = arm->pattern ? arm->pattern->As<cst::TypePattern>() : nullptr) {
      BuildTypeArms(expr, arm, type, subject);
      continue;
    }
    // Names bound by the pattern are visible in the guard and the arm body only.
    LocalsScope arm_scope(GetOwner(), this);
    const auto pattern = BuildPattern(arm->pattern);
    Expr* guard = arm->guard != nullptr ? Build(arm->guard) : nullptr;
    const auto body = BuildSeq(arm->body);
    // a wildcard with a guard still has to be tried in its place
    if (pattern->IsWildcardPattern() && guard == nullptr) {
      if (expr->HasWildcard())
        Error(arm, "match already has a wildcard arm");
      expr->SetWildcard(body);
      continue;
    }
    expr->AppendCase(CaseExpr::New(pattern, body, guard)->AsCase());
  }
  return static_cast<Expr*>(expr);
}

auto ExprBuilder::BuildFor(const cst::ForExpr* ctx) -> Expr* {
  if (const auto* member = ctx->iterable->As<cst::Member>()) {
    if (!member->optional && member->member.GetValue() == "iterations") {
      if (const auto* var = member->object->As<cst::VarRef>()) {
        const auto local = GetScope()->GetLocalRecursive(var->name.text);
        if (local != nullptr && local == active_benchmark_state_) {
          if (ctx->has_fold)
            Error(ctx, "`fold` cannot be used with `BenchmarkState.iterations`");
          if (ctx->guard != nullptr)
            Error(ctx, "`if` guard cannot be used with `BenchmarkState.iterations`");
          if (ctx->second != nullptr)
            Error(ctx, "`BenchmarkState.iterations` only yields the iteration index `i`");

          LocalsScope loop_scope(GetOwner(), this);
          const auto& index_name = ctx->first.text;
          LocalVariable* index_local = index_name != "_" ? CreateLocal(ctx->first.span, index_name) : nullptr;
          if (index_local != nullptr)
            unused_tracker_.TrackLocal(index_local, ctx->first, ghost_.InGhostContext());

          saw_benchmark_loop_ = true;
          return BenchmarkLoopExpr::New(LoadLocalExpr::New(active_benchmark_state_), index_local, BuildSeq(ctx->body));
        }
      }
    }
  }

  const auto iterable = Build(ctx->iterable);
  // The initial value is evaluated outside the loop: neither the loop variable
  // nor the accumulator is visible to it.
  Expr* initial = ctx->has_fold ? Build(ctx->initial) : nullptr;

  // Like Go, `for i, x in xs` binds the index and the element, a lone name, `for i in xs`, is the index, and a
  // `_` skips one of them.
  const auto& index_name = ctx->first.text;
  const auto has_index = index_name != "_";
  const cst::BindingPattern* element = nullptr;
  const bool has_destructure =
      ctx->second != nullptr && (ctx->second->Is<cst::TuplePattern>() || ctx->second->Is<cst::RecordPattern>());

  if (ctx->second != nullptr && !ctx->second->Is<cst::WildcardPattern>() && !has_destructure) {
    element = ctx->second->As<cst::BindingPattern>();
    if (element == nullptr)
      Unsupported(ctx->second, "a pattern for the loop element");
  }

  LocalsScope loop_scope(GetOwner(), this);
  const std::string binding = element != nullptr ? element->name.text
                            : has_destructure    ? ("%loop_elem" + std::to_string(pipe_count_++))
                                                 : "_";
  if (has_index && element != nullptr && index_name == binding)
    Error(ctx, "the index and the element of this loop are both named '" + binding + "'");
  const auto binding_local = (element != nullptr || has_destructure) ? CreateLocal(ctx->span, binding) : nullptr;
  if (element != nullptr && binding_local != nullptr)
    unused_tracker_.TrackLocal(binding_local, element->name, ghost_.InGhostContext());

  const auto index_local = has_index ? CreateLocal(ctx->span, index_name) : nullptr;
  if (index_local != nullptr)
    unused_tracker_.TrackLocal(index_local, ctx->first, ghost_.InGhostContext());

  std::vector<StoreLocalExpr*> destructure_stores{};
  if (has_destructure)
    Destructure(ctx->second, binding, destructure_stores);

  LocalVariable* accumulator_local = nullptr;
  if (ctx->has_fold) {
    const auto& accumulator = ctx->accumulator.text;
    if (accumulator == binding || (has_index && accumulator == index_name))
      Error(ctx, "the fold accumulator and the loop variable are both named '" + accumulator + "'");
    accumulator_local = CreateLocal(ctx->span, accumulator);
    unused_tracker_.TrackLocal(accumulator_local, ctx->accumulator, ghost_.InGhostContext());
  }

  Expr* guard = ctx->guard ? Build(ctx->guard) : nullptr;
  Expr* body = Build(ctx->body);
  if (!destructure_stores.empty()) {
    if (guard != nullptr) {
      ExprList guard_seq{};
      for (auto* store : destructure_stores)
        guard_seq.push_back(store);
      guard_seq.push_back(guard);
      guard = SeqExpr::New(std::move(guard_seq));
    } else {
      ExprList body_seq{};
      for (auto* store : destructure_stores)
        body_seq.push_back(store);
      body_seq.push_back(body);
      body = SeqExpr::New(std::move(body_seq));
    }
  }

  if (!ctx->has_fold)
    return ListComprehensionExpr::New(iterable, body, binding_local, binding, guard, index_local);

  return FoldExpr::New(iterable, binding_local, accumulator_local, initial, body, guard, index_local);
}

// ╭────────────╮
// │ UI element │
// ╰────────────╯
// The tags come from the same list as the kinds, so an element can't be added
// to one and forgotten in the other.
static inline auto ParseNodeExprKind(const std::string& rhs) -> std::optional<NodeExpr::Kind> {
  const auto kind = dom::FindKind(rhs);
  if (!kind || !dom::IsElement(*kind))
    return std::nullopt;

  switch (*kind) {
#define DEFINE_CASE(Name, Tag) \
  case dom::Kind::k##Name:     \
    return NodeExpr::Kind::k##Name;
    FOR_EACH_ELEMENT_NODE(DEFINE_CASE)
#undef DEFINE_CASE
    default:
      return std::nullopt;
  }
}

auto ExprBuilder::BuildSetRule(const cst::SetRule* rule) -> SetEntries {
  const auto& tag = rule->tag.text;
  const auto kind = ParseNodeExprKind(tag);
  if (!kind)
    Error(rule, "unknown UI element '#" + tag + "' in a `set` rule");

  SetEntries entries{};
  for (const auto* prop : rule->props) {
    const auto* arg = prop->As<cst::Arg>();
    if (arg->form != cst::Arg::kNamed && arg->form != cst::Arg::kPun)
      Error(prop, "a `set` rule takes named properties, like `set " + tag + "(size: 12px)`");
    entries.push_back({*kind, arg->name.text, Build(arg->value)});
  }
  return entries;
}

void ExprBuilder::RejectViewRules(const cst::SetRule* rule, const std::string& where) {
  if (rule->tag.text == "view")
    Error(rule, "`set view` can't be written in " + where +
                    ": the view is the same for all of `view`, so it is set at the top level of a file, or before "
                    "the body of `view`");
}

auto ExprBuilder::ViewRuleProperties() -> NodeExpr::PropertyList {
  NodeExpr::PropertyList properties{};
  std::unordered_set<std::string> given{};
  for (auto scope = set_scopes_.rbegin(); scope != set_scopes_.rend(); ++scope) {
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

void ExprBuilder::AddSetRule(const cst::SetRule* rule) {
  auto entries = BuildSetRule(rule);
  auto& scope = set_scopes_.back();
  scope.insert(scope.end(), entries.begin(), entries.end());
}

auto ExprBuilder::BuildUi(const cst::UiElement* ctx) -> Expr* {
  // `#inv` where `inv` is mounted stands for `inv.view(state.inv)`: see `mount`
  if (ctx->expansion != nullptr)
    return Build(ctx->expansion);

  const auto& tag = ctx->tag.text;
  const auto kind = ParseNodeExprKind(tag);
  if (!kind)
    Error(ctx, "unknown UI element '#" + tag + "'");
  if (*kind == NodeExpr::Kind::kView)
    Error(ctx,
          "#view can't be written: the view is made by Kura, and is the root of every view. Style it with a "
          "`set view(...)` rule at the top level of the file or before the body of `view`");

  NodeExpr::PropertyList properties{};
  for (const auto* arg_node : ctx->props) {
    const auto* arg = arg_node->As<cst::Arg>();
    switch (arg->form) {
      case cst::Arg::kNamed:
      case cst::Arg::kPun: {
        const auto property = Property::FindOrCreate(String::New(arg->name.text), Type::NoneType());
        properties.push_back(StorePropertyExpr::New(property, Build(arg->value)));
        break;
      }
      case cst::Arg::kPositional: {
        // Views are not specified yet: a positional argument, as in
        // `#text(model.message)`, is stored as the `value` property. The space is the exception, as in Typst:
        // `#h(8px)` is 8px of width, `#v(1fr)` a share of the height, and `#image("logo.png")` is the file of the
        // picture.
        const auto name = *kind == NodeExpr::Kind::kH     ? "width"
                        : *kind == NodeExpr::Kind::kV     ? "height"
                        : *kind == NodeExpr::Kind::kImage ? "source"
                                                          : "value";
        const auto property = Property::FindOrCreate(String::New(name), Type::NoneType());
        properties.push_back(StorePropertyExpr::New(property, Build(arg->value)));
        break;
      }
      default:
        Unsupported(arg_node, "spread in UI element arguments");
    }
  }

  // the defaults the rules in force give, for what the element didn't set: the innermost, latest rule wins
  std::unordered_set<std::string> given{};
  for (const auto store : properties)
    given.insert(store->GetProperty()->GetPropertyName()->GetValue());
  for (auto scope = set_scopes_.rbegin(); scope != set_scopes_.rend(); ++scope) {
    for (auto entry = scope->rbegin(); entry != scope->rend(); ++entry) {
      if (entry->kind != *kind || !given.insert(entry->property).second)
        continue;
      const auto property = Property::FindOrCreate(String::New(entry->property), Type::NoneType());
      const auto store = StorePropertyExpr::New(property, entry->value);
      store->SetFromSet();
      properties.push_back(store);
    }
  }

  const auto node = NodeExpr::New(*kind, std::move(properties))->AsNode();
  node->SetDirectives(BuildDirectives(ctx->directives));
  if (ctx->has_id)
    node->SetId(ctx->id.text);
  if (ctx->has_children)
    BuildUiChildren(node, ctx);
  return static_cast<Expr*>(node);
}

auto ExprBuilder::BuildUiChildren(NodeExpr* node, const cst::UiElement* ctx) -> void {
  LocalsScope children_scope(GetOwner());
  SetScope children_rules(this);
  for (const auto* child : ctx->children) {
    if (const auto* element = child->As<cst::UiElement>()) {
      node->Append(BuildUi(element));
    } else if (const auto* binding = child->As<cst::Binding>()) {
      for (const auto store : BuildBindings(binding))
        node->Append(store);
    } else if (child->Is<cst::StringLit>() || child->Is<cst::StringTemplate>()) {
      node->Append(BuildImplicitText(child));
    } else if (const auto* rule = child->As<cst::SetRule>()) {
      RejectViewRules(rule, "the children of an element");
      AddSetRule(rule);
    } else if (child->Is<cst::Call>() || child->Is<cst::IfExpr>() || child->Is<cst::MatchExpr>() ||
               child->Is<cst::ForExpr>() || child->Is<cst::WhenExpr>()) {
      // Content that is worked out when the view runs: a call to a helper that returns a node, and the
      // control flow that picks or repeats nodes. What it evaluates to is what the node holds there.
      node->Append(Build(child));
    } else {
      Unsupported(child, "a spacer");
    }
  }
}
}  // namespace kura::expr
