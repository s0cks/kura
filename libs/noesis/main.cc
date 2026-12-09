#include <cstdlib>
#include <iostream>

#include "cmd.h"
#include "noesis.h"

auto main(int argc, char** argv) -> int {
  using namespace noesis::cmd;

  CliOpts opts{};
  if (!ParseCliOptions(opts, argc, argv))
    return EXIT_FAILURE;

  switch (opts.command) {
#define DEFINE_CASE(Name, Subcommand) \
  case Command::k##Name:              \
    return Run##Name(opts);

    FOR_EACH_COMMAND(DEFINE_CASE)
#undef DEFINE_CASE
    default:
      return EXIT_FAILURE;
  }
}
