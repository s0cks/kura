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
  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
