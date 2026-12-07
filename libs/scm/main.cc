#include <argparse/argparse.hpp>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <rang.hpp>
#include <sstream>
#include <string_view>
#include <vector>

#include "cmd.h"
#include "djot.h"
#include "scheme.h"

int main(int argc, char** argv) {
  using namespace scm;

  CliOptions opts{};
  if (!ParseCliOptions(opts, argc, argv))
    return EXIT_FAILURE;

  switch (opts.command) {
#define DEFINE_CASE(Name, Subcommand) \
  case Command::k##Name:              \
    return Run##Name(opts);

    FOR_EACH_SUBCOMMAND(DEFINE_CASE)
#undef DEFINE_CASE
    default:
      return EXIT_FAILURE;
  }
}
