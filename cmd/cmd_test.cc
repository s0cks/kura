#include "cmd/cmd.h"

#include <cstdlib>

namespace kura::cmd {
COMMAND_ARGS(Test) {
  cmd.add_description("Compile and run all `test` blocks in a file");
  RegisterCommonArgs(cmd, opts);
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

COMMAND_FN(Test) {
  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
