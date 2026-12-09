#include "cmd.h"
#include "noesis.h"

namespace noesis::cmd {
COMMAND_ARGS(Version) {
  // do nothing
}

COMMAND_FN(Version) {
  std::cout << "noesis v" << NOESIS_VERSION << std::endl;
}
}  // namespace noesis::cmd
