#include "build_info.h"
#include "cmd/cmd.h"
#include "mcp/server.h"

namespace kura::cmd {
static const kura::mcp::ServerInfo kServerInfo = {
    .name = "kura-mcp",
    .version = KURA_VERSION_STR,
};

COMMAND_ARGS(mcp) {
  cmd.add_description("Run kura's builtin MCP server");
}

COMMAND_FN(mcp) {
  const auto server = kura::mcp::Server::Init(kServerInfo);
  if (!server) {
    std::cerr << "failed to create mcp::Server" << std::endl;
    return EXIT_FAILURE;
  }

  return server->Run();
}
}  // namespace kura::cmd
