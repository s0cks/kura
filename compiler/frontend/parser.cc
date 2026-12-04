#include "parser.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>

#include "frontend/expr_builder.h"
#include "frontend/module/module.h"
#include "frontend/module/mount.h"
#include "frontend/syntax/diagnostic.h"
#include "frontend/syntax/parser.h"
#include "module.h"

namespace kura {
static inline auto ReadContentsFrom(const std::string& filename, std::string& content) -> bool {
  std::ifstream in(filename, std::ios::binary);
  if (!in)
    return false;
  std::stringstream buffer{};
  buffer << in.rdbuf();
  content = buffer.str();
  return true;
}

auto Parser::ParseModuleFromTree(const syntax::SyntaxTree& tree, Module** out, bool is_test, bool is_bench)
    -> ParseResult {
  if (!tree.IsValid()) {
    // Every problem the parser found, not just the first, each with its line.
    size_t errors = 0;
    for (const auto& diagnostic : tree.GetDiagnostics())
      errors += diagnostic.IsError() ? 1 : 0;
    std::stringstream ss{};
    syntax::Render(ss, tree.GetSource(), tree.GetDiagnostics());
    ss << "error: could not parse " << tree.GetSource().GetName() << " (" << errors
       << (errors == 1 ? " syntax error)" : " syntax errors)");
    return Fail(ss);
  }

  expr::ModuleBuilder builder(GetScope(), is_test, is_bench);
  try {
    (*out) = builder(tree);
  } catch (const expr::BuildError& err) {
    std::stringstream ss{};
    ss << tree.GetSource().GetName() << ":" << err.ToString();
    return Fail(ss);
  }
  return Success();
}

auto Parser::ParseModuleFromFile(const std::string filename, Module** m, const bool is_test, const bool is_bench)
    -> ParseResult {
  std::string source{};
  if (!ReadContentsFrom(filename, source)) {
    std::stringstream ss{};
    ss << "failed to read source from: " << filename;
    return Fail(ss);
  }
  return ParseModuleFromSource(filename, std::move(source), m, is_test, is_bench);
}

auto Parser::ParseModuleFromSource(const std::string& name, std::string text, Module** m, const bool is_test,
                                   const bool is_bench) -> ParseResult {
  const auto source_text = text;
  const auto tree = syntax::ParseText(name, std::move(text));
  if (!tree->IsValid()) {
    // Every problem the parser found, not just the first, each with its line.
    size_t errors = 0;
    for (const auto& diagnostic : tree->GetDiagnostics())
      errors += diagnostic.IsError() ? 1 : 0;
    std::stringstream ss{};
    syntax::Render(ss, tree->GetSource(), tree->GetDiagnostics());
    ss << "error: could not parse " << name << " (" << errors << (errors == 1 ? " syntax error)" : " syntax errors)");
    return Fail(ss);
  }

  expr::ModuleBuilder builder(GetScope(), is_test, is_bench);

  // A program of one file is built from its tree. One that imports other `.kui` files, or mounts them, is
  // loaded through the module graph first: the modules are found, checked, and the mounts written into it.
  const auto is_module_use = [](const syntax::Node* item) {
    if (item->Is<syntax::MountDecl>())
      return true;
    const auto* use = item->As<syntax::UseDecl>();
    return use != nullptr && use->has_header && use->header.ends_with(".kui");
  };
  const auto& items = tree->GetRoot()->items;
  if (std::none_of(items.begin(), items.end(), is_module_use)) {
    try {
      (*m) = builder(*tree);
    } catch (const expr::BuildError& err) {
      std::stringstream ss{};
      ss << name << ":" << err.ToString();
      return Fail(ss);
    }
    return Success();
  }

  module::DiskFileSystem files{};
  module::Graph graph(files);
  auto* root = graph.LoadText(name, source_text);
  if (root == nullptr)
    return Fail("failed to load " + name);
  const auto expanded = module::ExpandMounts(*root);

  // Every problem of every module, each module with its own source: the ones in the files that are imported
  // as well as the ones in this file.
  std::stringstream problems{};
  size_t errors = 0;
  for (auto* each : graph.GetBuildOrder(*root)) {
    syntax::DiagnosticList all{};
    for (const auto& d : each->GetTree().GetDiagnostics().data())
      all.Add(d);
    for (const auto& d : each->GetDiagnostics())
      all.Add(d);
    size_t count = 0;
    for (const auto& d : all.data())
      count += d.IsError() ? 1 : 0;
    if (count == 0)
      continue;
    errors += count;
    syntax::Render(problems, each->GetTree().GetSource(), all);
  }
  if (errors > 0 || !expanded) {
    problems << "error: could not build " << name << " (" << errors << (errors == 1 ? " error)" : " errors)") << '\n';
    return Fail(problems);
  }

  try {
    (*m) = builder.Build(*root);
  } catch (const expr::BuildError& err) {
    std::stringstream ss{};
    ss << (err.GetFile().empty() ? name : err.GetFile()) << ":" << err.ToString();
    return Fail(ss);
  }
  return Success();
}
}  // namespace kura
