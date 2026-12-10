#include "cmd/cmd.h"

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
  Module* m = nullptr;
  Parser parser(scope);

  const auto tree = ParseTree(opts.filename);
  if (!tree || !tree->IsValid()) {
    std::cerr << "parse error in synthesized doctests for `" << opts.filename << "`\n";
    return EXIT_FAILURE;
  }

  const auto parse_res = parser.ParseModuleFromTree(*tree, &m, /*is_test=*/false, /*is_bench=*/true);
  if (!parse_res) {
    std::cerr << "parse error: " << parse_res;
    return EXIT_FAILURE;
  }

  std::string error{};
  std::unique_ptr<llvm::LLVMContext> ctx{};
  std::unique_ptr<llvm::Module> module{};
  CompileAndLink(opts, ctx, module, m);
  const auto jit = CreateJit(opts, ctx, module);
  kura_rt_set_source(&tree->GetSource());

  uint64_t over_budget = 0;
  if (!jit->RunBenchmarks(opts.filter.empty() ? nullptr : opts.filter.c_str(), &over_budget, &error)) {
    std::cerr << "error: " << error << '\n';
    return EXIT_FAILURE;
  }

  return over_budget == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
}  // namespace kura::cmd
