#include <cstdlib>

#include "cmd/cmd.h"

namespace kura::cmd {
COMMAND_ARGS(Build) {
  cmd.add_description("Compile a Kura module to LLVM IR, object file, or C header");
  RegisterCommonArgs(cmd, opts);
  cmd.add_argument("--emit-llvm").help("Print generated LLVM IR to stdout").flag().store_into(opts.emit_llvm);
  cmd.add_argument("--emit-obj")
      .help("Emit native object file (.o)")
      .default_value(std::string{})
      .store_into(opts.emit_object);
  cmd.add_argument("--emit-header")
      .help("Emit C FFI header (.h)")
      .default_value(std::string{})
      .store_into(opts.emit_header);
}

COMMAND_FN(Build) {
  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
