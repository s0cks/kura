#include "cmd.h"

namespace scm {
COMMAND_ARGS(Version) {
  cmd.add_description("print the version");
}

COMMAND_FN(Version) {
  std::cout << "v" << DJEME_VERSION << std::endl;
}
}  // namespace scm
