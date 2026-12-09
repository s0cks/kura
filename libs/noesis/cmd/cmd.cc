#include "cmd.h"

#include "noesis.h"

namespace noesis::cmd {
auto ParseOutputFormat(const std::string_view rhs) -> std::optional<OutputFormat> {
  if (rhs == "plain")
    return kPlain;
  else if (rhs == "colored" || rhs == "color")
    return kColored;
  else if (rhs == "pretty")
    return kPretty;
  else if (rhs == "json")
    return kJson;
  else if (rhs == "jsonl")
    return kJsonl;

  return std::nullopt;
}

void AddOutputFormatArg(argparse::ArgumentParser& cmd, CliOpts& opts) {
  // clang-format off
  cmd.add_argument("-f", "--format")
     .help("Set the output format for the command")
     .choices("plain", "color", "colored", "pretty", "json", "jsonl")
     .default_value("pretty")
     .action([&opts](const std::string_view rhs) {
         const auto format = ParseOutputFormat(rhs);
         opts.out_format = format.value_or(kDefaultOutputFormat);
     });
  // clang-format off
}

auto ParseCliOptions(CliOpts& opts, int argc, char** argv) -> bool {
  argparse::ArgumentParser program("noesis", NOESIS_VERSION);
  program.add_description("a CLI tool for noesis");

#define REGISTER_SUBCOMMAND(Name, Subcommand)             \
  argparse::ArgumentParser Subcommand##_cmd(#Subcommand); \
  Register##Name##Command(Subcommand##_cmd, opts);        \
  program.add_subparser(Subcommand##_cmd);

  FOR_EACH_COMMAND(REGISTER_SUBCOMMAND)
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

  FOR_EACH_COMMAND(CHECK)
#undef CHECK

  if (argc > 1)
    std::cerr << "invalid command: " << argv[1] << "\n";
  std::cerr << program << std::endl;
  return false;
}
}  // namespace noesis::cmd
