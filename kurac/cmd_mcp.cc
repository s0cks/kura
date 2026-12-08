#include "cmd.h"
#include "mcp/server.h"

namespace kura::cmd {
COMMAND_ARGS(Mcp) {
  cmd.add_description("");
}

COMMAND_FN(Mcp) {
  const auto server = mcp::Server::New();
  if (!server) {
    std::cerr << "failed to create mcp::Server" << std::endl;
    return EXIT_FAILURE;
  }

  return server->Run();
}
}  // namespace kura::cmd
