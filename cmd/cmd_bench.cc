#include "cmd/cmd.h"
#include "compiler/frontend/expr/expr_builder.h"

namespace kura::cmd {
COMMAND_ARGS(bench) {
  cmd.add_description("Compile and run all `bench` blocks in a file");
  RegisterCommonArgs(cmd, opts);
  cmd.add_argument("-f", "--filter")
      .help("Only run benchmarks matching substring")
      .default_value(std::string{})
      .store_into(opts.filter);
}

COMMAND_FN(bench) {
  LocalScope* scope = LocalScope::New();

  auto contents = Slurp(opts.filename);
  if (!contents)
    return EXIT_FAILURE;

  auto build_ctx = module::BuildContext::FromTargetTriple("amd64-unknown-linux");
  build_ctx.include_tests = false;
  build_ctx.include_benchmarks = true;
  build_ctx.active_tags.insert_range(opts.tags);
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
    const auto& tree = root_mod->GetTree();

    cst::DiagnosticList diagnostics{};
    if (!tree.GetDiagnostics().empty())
      diagnostics.Append(tree.GetDiagnostics());

    if (!root_mod->GetDiagnostics().empty())
      diagnostics.Append(root_mod->GetDiagnostics());

    cst::Render(std::cerr, tree.GetSource(), tree.GetDiagnostics());
    return EXIT_FAILURE;
  }

  expr::ModuleBuildContext mbc{};
  Module* m = nullptr;
  try {
    expr::ModuleBuilder builder(scope, true, false);
    m = builder.Build(*root_mod, &mbc);
  } catch (const expr::BuildError& exc) {
    throw CommandError(exc.what());
  }

  std::string error{};
  std::unique_ptr<llvm::LLVMContext> ctx{};
  std::unique_ptr<llvm::Module> module{};
  CompileAndLink(opts, ctx, module, m);
  const auto jit = CreateJit(opts, ctx, module);
  kura_rt_set_source(&root_mod->GetTree().GetSource());

  uint64_t over_budget = 0;
  if (!jit->RunBenchmarks(opts.filter.empty() ? nullptr : opts.filter.c_str(), &over_budget, &error)) {
    std::cerr << "error: " << error << '\n';
    return EXIT_FAILURE;
  }

  return over_budget == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
}  // namespace kura::cmd
