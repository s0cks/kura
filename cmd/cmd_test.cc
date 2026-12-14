#include "cmd/cmd.h"

#include <argparse/argparse.hpp>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/Linker/Linker.h>
#include <llvm/TargetParser/Host.h>
#include <print>

#include "backend/c_compile.h"
#include "backend/c_header.h"
#include "backend/escape_analysis.h"
#include "backend/flow_graph.h"
#include "backend/flow_graph_builder.h"
#include "backend/flow_graph_compiler.h"
#include "backend/ir_printer.h"
#include "backend/jit.h"
#include "backend/llvm_codegen.h"
#include "backend/program.h"
#include "backend/purity_analysis.h"
#include "backend/runtime_abi.h"
#include "backend/type_analysis.h"
#include "c_import.h"
#include "cli/format.h"
#include "cmd/cmd.h"
#include "common.h"
#include "compiler/frontend/doc/doctest_builder.h"
#include "compiler/frontend/module/module.h"
#include "formatter/formatter.h"
#include "frontend/expr_builder.h"
#include "frontend/syntax/diagnostic.h"
#include "frontend/syntax/parser.h"
#include "frontend/syntax/source.h"
#include "heap/heap.h"
#include "info/build_info.h"
#include "kura.h"
#include "linter/linter.h"
#include "module.h"
#include "util/editorconfig_wrapper.h"

namespace kura::cmd {
COMMAND_ARGS(test) {
  cmd.add_description("Compile and run all `test` blocks in a file");
  RegisterCommonArgs(cmd, opts);
  RegisterTagsArg(cmd, opts);
  cmd.add_argument("-f", "--filter")
      .help("Only run tests matching substring")
      .default_value(std::string{})
      .store_into(opts.filter);
  cmd.add_argument("--fail-fast")
      .help("Abort each test on its first failing assertion")
      .flag()
      .store_into(opts.fail_fast);
  // clang-format off
  auto& docs_group = cmd.add_mutually_exclusive_group();
  docs_group.add_argument("--doctests")
    .help("run doctests (default)")
    .flag()
    .action([&opts](const auto&) {
      opts.run_doctests = true;
    });
  docs_group.add_argument("--skip-doctests")
    .help("do not run doctests")
    .flag()
    .action([&opts](const auto&) {
      opts.run_doctests = false;
    });
  // clang-format on
}

COMMAND_FN(test) {
  LocalScope* scope = LocalScope::New();

#ifdef KURA_DEBUG
  const auto comp_start = std::chrono::high_resolution_clock::now();
#endif  // KURA_DEBUG

  SynthesizedDocTests synth{};
  auto contents = Slurp(opts.filename);
  if (!contents)
    return EXIT_FAILURE;

  if (opts.run_doctests) {
    const auto host_tree = syntax::ParseText(opts.filename, *contents);
    if (!host_tree || !host_tree->IsValid()) {
      std::cerr << "parse error in `" << opts.filename << "`\n";
      if (host_tree)
        syntax::Render(std::cerr, host_tree->GetSource(), host_tree->GetDiagnostics());
      return EXIT_FAILURE;
    }

    synth = BuildSynthesizedDocTests(*host_tree, opts.filter);
    if (!synth.source.empty()) {
      contents->append("\n");
      contents->append(synth.source);
    }
  }

  auto build_ctx = module::BuildContext::FromTargetTriple(llvm::sys::getDefaultTargetTriple());
  build_ctx.include_tests = true;
  build_ctx.include_benchmarks = false;
  build_ctx.active_tags.insert_range(opts.tags);
  build_ctx.active_tags.insert("test");
  module::GraphOptions graph_opts = {
      .build = build_ctx,
  };

  module::DiskFileSystem fs{};
  module::Graph graph(fs, graph_opts);
  auto* root_mod = graph.LoadText(opts.filename, *contents);
  if (!root_mod) {
    std::cerr << "failed to load `" << opts.filename << "`\n";
    return EXIT_FAILURE;
  }

  if (root_mod->HasErrors()) {
    if (root_mod->IsExcluded())
      return EXIT_FAILURE;

    const auto& tree = root_mod->GetTree();

    syntax::DiagnosticList diagnostics{};
    if (!tree.GetDiagnostics().empty())
      diagnostics.Append(tree.GetDiagnostics());

    if (!root_mod->GetDiagnostics().empty())
      diagnostics.Append(root_mod->GetDiagnostics());

    syntax::Render(std::cerr, tree.GetSource(), diagnostics);
    return EXIT_FAILURE;
  }

  if (root_mod->IsExcluded()) {
    std::cout << "No tests found" << std::endl;
    return EXIT_SUCCESS;
  }

  expr::ModuleBuildContext mbc{};
  Module* m = nullptr;
  try {
    expr::ModuleBuilder builder(scope, true, false);
    m = builder.Build(*root_mod, &mbc);
  } catch (const expr::BuildError& exc) {
    throw CommandError(exc.what());
  }

  std::unique_ptr<llvm::LLVMContext> ctx{};
  std::unique_ptr<llvm::Module> module{};
  CompileAndLink(opts, ctx, module, m);
  const auto jit = CreateJit(opts, ctx, module);
#ifdef KURA_DEBUG
  const auto comp_end = std::chrono::high_resolution_clock::now();
  const auto comp_dur = std::chrono::duration_cast<std::chrono::milliseconds>(comp_end - comp_start);
  std::cout << "compilation finished in " << comp_dur.count() << "ms\n";
#endif  // KURA_DEBUG

  kura_rt_set_source(&root_mod->GetTree().GetSource());

  uint64_t failed = 0;
  std::string error{};
  if (!jit->RunTests(opts.filter.empty() ? nullptr : opts.filter.c_str(), opts.fail_fast, &failed, &error))
    throw CommandError(error);

  return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
}  // namespace kura::cmd
