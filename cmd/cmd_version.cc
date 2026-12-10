#include "cmd/cmd.h"
#include "info/build_info.h"

namespace kura::cmd {
COMMAND_ARGS(version) {
  cmd.add_description("Print the version");
}

COMMAND_FN(version) {
  std::cout << "kura v" << kura_build_version() << std::endl;
  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
