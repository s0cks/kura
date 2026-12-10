#include <cstdlib>

#include "cmd/cmd.h"

namespace kura::cmd {
COMMAND_ARGS(run) {
  cmd.add_description("JIT-compile and execute a Kura function");
  RegisterCommonArgs(cmd, opts);
  cmd.add_argument("function").help("Entrypoint function to invoke").store_into(opts.function);
  cmd.add_argument("args").help("Arguments passed to the function").remaining().store_into(opts.args);
  cmd.add_argument("--dump-draw").help("Print headless renderer draw commands").flag().store_into(opts.dump_draw);
}

COMMAND_FN(run) {
  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
