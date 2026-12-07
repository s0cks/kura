#include "cmd.h"

namespace scm {
COMMAND_ARGS(Info) {
  cmd.add_description("print the runtime info");
}

COMMAND_FN(Info) {
  std::cout << "djeme v" << DJEME_VERSION << "\n";

  std::cout << std::endl;
}
}  // namespace scm
