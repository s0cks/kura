#include <cstdlib>

#include "cmd/cmd.h"

namespace kura::cmd {
COMMAND_ARGS(check) {
  cmd.add_description("Parse, type-check, and analyze a Kura file without codegen");
  RegisterCommonArgs(cmd, opts);
  cmd.add_argument("--dump-ir").help("Print Kura SSA IR after analysis passes").flag().store_into(opts.dump_ir);
}

COMMAND_FN(check) {
  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
