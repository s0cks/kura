#include "cmd.h"

namespace scm {

auto ParseCliOptions(CliOptions& opts, int argc, char** argv) -> bool {
  const std::string_view binary_path(argv[0]);
  const auto binary_name = binary_path.substr(binary_path.find_last_of('/') + 1);

  argparse::ArgumentParser program(binary_name.data(), DJEME_VERSION);
  program.add_description("a CLI tool for djeme");

#define REGISTER_SUBCOMMAND(Name, Subcommand)             \
  argparse::ArgumentParser Subcommand##_cmd(#Subcommand); \
  Register##Name##Command(Subcommand##_cmd, opts);        \
  program.add_subparser(Subcommand##_cmd);

  FOR_EACH_SUBCOMMAND(REGISTER_SUBCOMMAND)
#undef REGISTER_SUBCOMMAND

  try {
    program.parse_args(argc, argv);
  } catch (const std::exception& err) {
    std::cerr << err.what() << "\n\n" << program;
    return false;
  }

#define CHECK(Name, Subcommand)                  \
  if (program.is_subcommand_used(#Subcommand)) { \
    opts.command = Command::k##Name;             \
    return true;                                 \
  }

  FOR_EACH_SUBCOMMAND(CHECK)
#undef CHECK
  return false;
}
}  // namespace scm
