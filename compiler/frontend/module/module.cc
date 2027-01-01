#include "compiler/frontend/module/module.h"

#include <cstdlib>
#include <format>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

#include "compiler/diagnostic/diagnostic.h"
#include "compiler/frontend/cst/macro_expander.h"
#include "compiler/frontend/cst/tree_builder.h"

namespace kura::module {
namespace fs = std::filesystem;

auto DiskFileSystem::Read(const fs::path& path) const -> std::optional<std::string> {
  std::error_code ec{};
  if (!fs::is_regular_file(path, ec))
    return std::nullopt;

  std::ifstream file(path, std::ios::in | std::ios::binary);
  if (!file.is_open())
    return std::nullopt;

  std::stringstream text{};
  text << file.rdbuf();
  return text.str();
}

auto GetStdRootFromEnvironment() -> std::optional<fs::path> {
  const auto* value = std::getenv(std::string(kStdRootVariable).c_str());
  if (!value || !*value)
    return std::nullopt;

  std::error_code ec{};
  const fs::path root(value);
  if (!fs::is_directory(root, ec))
    return std::nullopt;
  return root;
}

auto Canonicalize(const fs::path& path) -> fs::path {
  std::error_code ec{};
  auto absolute = fs::absolute(path, ec);
  if (ec)
    absolute = path;
  auto canonical = fs::weakly_canonical(absolute, ec);
  return ec ? absolute.lexically_normal() : canonical;
}

auto ResolveHeader(const fs::path& importer, const std::string_view header, const std::optional<fs::path>& std_root)
    -> ResolvedHeader {
  // `.h` says the file is C; `.kui` says it is a module. Anything else is left to C.
  if (!header.ends_with(".kui"))
    return {ResolvedHeader::kCHeader, {}};

  if (header.starts_with("std/")) {
    if (!std_root)
      return {ResolvedHeader::kStdUnset, {}};

    const auto root = Canonicalize(*std_root);
    const auto target = Canonicalize(root / std::string(header.substr(4)));
    // `std/../x.kui` is not in the standard library.
    const auto relative = target.lexically_relative(root);
    if (relative.empty() || *relative.begin() == "..")
      return {ResolvedHeader::kStdEscapes, {}};
    return {ResolvedHeader::kStd, target};
  }

  const fs::path name{std::string(header)};
  const auto target = name.is_absolute() ? name : importer.parent_path() / name;
  return {ResolvedHeader::kFile, Canonicalize(target)};
}

auto GetImportAlias(const cst::UseDecl& use) -> std::string {
  if (use.has_alias)
    return use.alias.GetValue();
  return fs::path(use.header).stem().string();
}

auto Module::HasErrors() const -> bool {
  const auto is_error = [](const Diagnostic& d) {
    return d.severity == Severity::kError;
  };
  return std::any_of(diagnostics_.begin(), diagnostics_.end(), is_error) ||
         (tree_ != nullptr && std::any_of(tree_->GetDiagnostics().begin(), tree_->GetDiagnostics().end(), is_error));
}

auto Graph::GetStdRoot() const -> std::optional<fs::path> {
  return options_.std_root ? options_.std_root : GetStdRootFromEnvironment();
}

namespace {
auto MakeDiagnostic(const DiagnosticCode code, const Severity severity, const Span span, std::string message,
                    std::string label) -> Diagnostic {
  Diagnostic d{};
  d.code = code;
  d.severity = severity;
  d.span = span;
  d.message = std::move(message);
  d.span_label = std::move(label);
  return d;
}
}  // namespace

void Graph::Link(Module& module, std::vector<const Module*>& visiting) {
  module.imports_.clear();
  module.diagnostics_.clear();

  const auto std_root = GetStdRoot();
  std::vector<std::pair<std::string, const cst::UseDecl*>> seen{};
  const auto& items = module.tree_->GetRoot()->items;

  for (const auto* item : items) {
    const auto* use = item->As<cst::UseDecl>();
    if (!use || !use->has_header)
      continue;

    Import import{};
    import.decl = use;
    import.alias = GetImportAlias(*use);

    // Two imports under one name: whichever is used, the other would be
    // unreachable, and a `.` after the name couldn't say which was meant.
    if (!import.alias.empty()) {
      const auto previous = std::find_if(seen.begin(), seen.end(), [&](const auto& s) {
        return s.first == import.alias;
      });
      if (previous != seen.end()) {
        auto d = MakeDiagnostic(
            DiagnosticCodes::kDuplicateAlias, Severity::kError, use->has_alias ? use->alias.span : use->header_span,
            std::format("`{}` is already the name of another import", import.alias), "this name is taken");
        d.WithLabel(previous->second->has_alias ? previous->second->alias.span : previous->second->header_span,
                    "first used here");
        d.WithHelp(use->has_alias
                       ? "give this import another name with `as`"
                       : std::format("give this import a name of its own: `use \"{}\" as other-name`", use->header));
        module.diagnostics_.push_back(std::move(d));
      } else {
        seen.emplace_back(import.alias, use);
      }
    }

    const auto resolved = ResolveHeader(module.path_, use->header, std_root);
    switch (resolved.kind) {
      case ResolvedHeader::kCHeader:
        module.imports_.push_back(std::move(import));
        continue;
      case ResolvedHeader::kStdUnset: {
        auto d = MakeDiagnostic(DiagnosticCodes::kStdNotConfigured, Severity::kError, use->header_span,
                                "the standard library's location is not set", "`std/` is the standard library");
        d.WithHelp(std::format("set {} to the folder that holds it, such as `export {}=/usr/local/share/kura/std`",
                               kStdRootVariable, kStdRootVariable));
        module.diagnostics_.push_back(std::move(d));
        import.is_module = true;
        module.imports_.push_back(std::move(import));
        continue;
      }
      case ResolvedHeader::kStdEscapes: {
        auto d = MakeDiagnostic(DiagnosticCodes::kModuleNotFound, Severity::kError, use->header_span,
                                std::format("`{}` leaves the standard library", use->header), "not in `std/`");
        d.WithHelp("a path that starts with `std/` stays inside it; remove the `..`");
        module.diagnostics_.push_back(std::move(d));
        import.is_module = true;
        module.imports_.push_back(std::move(import));
        continue;
      }
      case ResolvedHeader::kFile:
      case ResolvedHeader::kStd:
        break;
    }

    import.is_module = true;
    import.path = resolved.path;

    // A module that is already being loaded further up is a cycle: what it
    // imports would be loaded again, forever.
    const auto cycle_start = std::find_if(visiting.begin(), visiting.end(), [&](const Module* m) {
      return m->path_ == import.path;
    });
    if (cycle_start != visiting.end()) {
      std::string chain{};
      for (auto it = cycle_start; it != visiting.end(); ++it)
        chain += (*it)->path_.filename().string() + " -> ";
      chain += import.path.filename().string();

      auto d = MakeDiagnostic(DiagnosticCodes::kModuleCycle, Severity::kError, use->header_span,
                              std::format("`{}` imports back into this file, which makes a cycle", use->header),
                              "this closes the cycle");
      d.notes.push_back(chain);
      d.WithHelp("modules can only import modules that don't import them; move what both need into a third module");
      module.diagnostics_.push_back(std::move(d));
      module.imports_.push_back(std::move(import));
      continue;
    }

    const auto text = files_.Read(import.path);
    if (!text) {
      auto d = MakeDiagnostic(DiagnosticCodes::kModuleNotFound, Severity::kError, use->header_span,
                              std::format("the module `{}` was not found", use->header), "no such file");
      d.notes.push_back(std::format("looked for {}", import.path.string()));
      d.WithHelp(resolved.kind == ResolvedHeader::kStd
                     ? std::format("check the name, and that {} points at the standard library", kStdRootVariable)
                     : "paths are relative to the file that has the `use`");
      module.diagnostics_.push_back(std::move(d));
      module.imports_.push_back(std::move(import));
      continue;
    }

    import.module = Build(import.path, *text, visiting);
    if (import.module && import.module->IsExcluded()) {
      if (import.module->HasErrors()) {
        for (const auto& err : import.module->GetDiagnostics())
          module.diagnostics_.push_back(err);
      } else {
        auto d = MakeDiagnostic(DiagnosticCodes::kModuleHasErrors, Severity::kError, use->header_span,
                                std::format("`{}` is excluded by build constraints", use->header),
                                "excluded by build constraints");
        module.diagnostics_.push_back(std::move(d));
      }
      module.imports_.push_back(std::move(import));
      continue;
    }

    if (import.module && import.module->HasErrors()) {
      const auto& tree = import.module->GetTree();
      size_t errors = 0;
      const Diagnostic* first = nullptr;
      for (const auto& d : tree.GetDiagnostics()) {
        if (d.severity == Severity::kError) {
          errors++;
          if (!first)
            first = &d;
        }
      }

      // A cycle that runs through this file is found from the other side, in the module
      // that closes it. Here it is this file's `use` that is part of it, and that is what to say.
      const auto here = module.path_.filename().string();
      const Diagnostic* cycle = nullptr;
      size_t cycles = 0;
      for (const auto& d : import.module->GetDiagnostics()) {
        if (d.severity != Severity::kError)
          continue;
        errors++;
        if (d.code == DiagnosticCodes::kModuleCycle && !d.notes.empty() && d.notes[0].find(here) != std::string::npos) {
          cycles++;
          cycle = &d;
        }
      }

      if (cycle) {
        auto d = MakeDiagnostic(DiagnosticCodes::kModuleCycle, Severity::kError, use->header_span,
                                std::format("`{}` imports back into this file, which makes a cycle", use->header),
                                "this is part of the cycle");
        d.notes = cycle->notes;
        d.WithHelp("modules can only import modules that don't import them; move what both need into a third module");
        module.diagnostics_.push_back(std::move(d));
      }

      if (errors > cycles) {
        auto d = MakeDiagnostic(DiagnosticCodes::kModuleHasErrors, Severity::kError, use->header_span,
                                std::format("the module `{}` has {} error{}", use->header, errors - cycles,
                                            errors - cycles == 1 ? "" : "s"),
                                "imported here");
        if (first) {
          const auto position = tree.GetSource().GetPosition(first->span.begin);
          d.notes.push_back(std::format("{}:{}:{}: {}", import.module->path_.filename().string(), position.line + 1,
                                        position.column + 1, first->message));
        }
        d.WithHelp("fix the errors in that file first");
        module.diagnostics_.push_back(std::move(d));
      }
    }
    module.imports_.push_back(std::move(import));
  }

  cst::ImportedTrees imported_trees{};
  for (const auto& imp : module.imports_) {
    if (imp.is_module && imp.module != nullptr && !imp.module->IsExcluded())
      imported_trees[imp.alias] = &imp.module->GetTree();
  }

  if (!imported_trees.empty()) {
    cst::ExpandMacros(*module.tree_, imported_trees);
    cst::TreeBuilder::CoverChildren(module.GetRoot());
  }
}

auto Graph::Build(const fs::path& path, std::string text, std::vector<const Module*>& visiting) -> Module* {
  const auto key = path.string();
  auto& slot = modules_[key];
  if (!slot) {
    slot = std::make_unique<Module>();
    slot->path_ = path;
  }
  auto& module = *slot;

  // A module being linked is already known; asking again (a diamond, or a cycle) must not start over.
  if (std::find(visiting.begin(), visiting.end(), &module) != visiting.end())
    return &module;

  const auto result = options_.build.EvalFileConstraints(path, text);
  if (result.error) {
    module.diagnostics_.push_back(*result.error);
    module.excluded_ = true;
    return &module;
  } else if (!result.included) {
    module.excluded_ = true;
    module.imports_.clear();
    return &module;
  }

  const auto hash = std::hash<std::string>{}(text);
  if (!module.tree_ || module.text_hash_ != hash) {
    module.tree_ = cst::ParseText(key, std::move(text));
    module.text_hash_ = hash;
  }

  visiting.push_back(&module);
  Link(module, visiting);
  visiting.pop_back();
  return &module;
}

auto Graph::Load(const fs::path& path) -> Module* {
  const auto key = Canonicalize(path);
  const auto text = files_.Read(key);
  if (!text)
    return nullptr;
  return LoadText(key, *text);
}

auto Graph::LoadText(const fs::path& path, std::string text) -> Module* {
  std::vector<const Module*> visiting{};
  return Build(Canonicalize(path), std::move(text), visiting);
}

auto Graph::Find(const fs::path& path) const -> Module* {
  const auto it = modules_.find(Canonicalize(path).string());
  return it == modules_.end() ? nullptr : it->second.get();
}

auto Graph::GetBuildOrder(Module& module) const -> std::vector<Module*> {
  std::vector<Module*> order{};
  std::set<const Module*> done{};
  std::set<const Module*> active{};
  const std::function<void(Module&)> visit = [&](Module& m) {
    if (done.contains(&m) || !active.insert(&m).second)
      return;
    for (const auto& import : m.imports_) {
      if (import.module && !import.module->IsExcluded())
        visit(*import.module);
    }
    active.erase(&m);
    done.insert(&m);
    order.push_back(&m);
  };
  visit(module);
  return order;
}
}  // namespace kura::module
