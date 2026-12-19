#include <argparse/argparse.hpp>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/Linker/Linker.h>
#include <print>

#include "cli/format.h"
#include "cmd/cmd.h"
#include "compiler/backend/c_compile.h"
#include "compiler/backend/c_header.h"
#include "compiler/backend/cow.h"
#include "compiler/backend/escape_analysis.h"
#include "compiler/backend/ir_printer.h"
#include "compiler/backend/llvm_codegen.h"
#include "compiler/backend/program.h"
#include "compiler/backend/purity_analysis.h"
#include "compiler/backend/type_analysis.h"
#include "compiler/frontend/cst/parser.h"
#include "compiler/frontend/doc/doctest_builder.h"
#include "compiler/frontend/source.h"
#include "formatter/formatter.h"
#include "heap/heap.h"
#include "info/build_info.h"
#include "kura.h"
#include "linter/linter.h"
#include "runtime/c_import.h"
#include "runtime/common.h"
#include "runtime/local_scope.h"
#include "runtime/module.h"
#include "util/editorconfig_wrapper.h"

#ifdef KURA_HAS_HEADLESS_RENDERER
#include "renderer/headless/renderer.h"
#endif  // KURA_HAS_HEADLESS_RENDERER

using namespace kura;
using namespace kura::cmd;

namespace {
template <IsCommand C>
static inline void RegisterArgs(argparse::ArgumentParser& args, CliOptions& opts) {
  return C::RegisterArgs(args, opts);
}

template <IsCommand C>
static inline auto Run(CliOptions& opts) -> int {
  int code = EXIT_FAILURE;
  try {
    code = C::Execute(opts);
  } catch (const CommandError& exc) {
    std::cerr << "\n";
    std::cerr << "  ";
    std::cerr << rang::style::bold << rang::fg::red << nf::kError << " error: " << rang::style::reset
              << rang::fg::reset;
    std::cerr << exc.what();
    std::cerr << std::endl;
  }

  return code;
}

auto ParseCli(argparse::ArgumentParser& program, int argc, char** argv, CliOptions& opts) -> bool {
  program.add_description("Compiler, runner, and test harness for the Kura UI DSL");

#define REGISTER_SUBCOMMAND(Name)                                         \
  argparse::ArgumentParser Name##_cmd(kura::cmd::Name::GetName().data()); \
  kura::cmd::Name::RegisterArgs(Name##_cmd, opts);                        \
  program.add_subparser(Name##_cmd);

  FOR_EACH_COMMAND(REGISTER_SUBCOMMAND)
#undef REGISTER_SUBCOMMAND

  try {
    program.parse_args(argc, argv);
  } catch (const std::exception& err) {
    std::cerr << err.what() << "\n\n" << program;
    return false;
  }

  for (const auto& dir : opts.include_dirs)
    CImportConfig::Get().include_dirs.push_back(dir);
  for (const auto& def : opts.defines)
    CImportConfig::Get().defines.push_back(def);

  return true;
}
}  // namespace

auto main(int argc, char** argv) -> int {
  argparse::ArgumentParser program("kura", KURA_VERSION);

  CliOptions opts{};
  if (!ParseCli(program, argc, argv, opts))
    return EXIT_FAILURE;

  kura_rt_init();
#define CHECK(Name)                      \
  if (program.is_subcommand_used(#Name)) \
    return Run<cmd::Name>(opts);

  FOR_EACH_COMMAND(CHECK)
#undef CHECK

  std::cerr << program;
  return EXIT_FAILURE;
}
