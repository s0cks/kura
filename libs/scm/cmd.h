#ifndef DJEME_CMD_H
#define DJEME_CMD_H

#include <argparse/argparse.hpp>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <llvm/Config/llvm-config.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/ExecutionEngine/Orc/ThreadSafeModule.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/PassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Target/TargetOptions.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>
#include <rang.hpp>
#include <sstream>
#include <string_view>
#include <vector>

#include "scheme.h"

namespace scm {
namespace fs = std::filesystem;

static inline auto ReadFile(const fs::path& p) -> std::string {
  std::ifstream in(p);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

#define FOR_EACH_SUBCOMMAND(V) \
  V(Info, info)                \
  V(Version, version)          \
  V(Build, build)              \
  V(Repl, repl)                \
  V(Eval, eval)                \
  V(Test, test)

enum class Command {
#define DEFINE_COMMAND(Name, Subcommand) k##Name,
  FOR_EACH_SUBCOMMAND(DEFINE_COMMAND)
#undef DEFINE_COMMAND
};

struct CliOptions {
  Command command;
  std::string expr{};
  std::string filename{};
  bool is_raw = false;
  std::string ir_filename{};
  std::string prefix{};
  std::string prelude{};
  std::string output{};
  std::vector<std::string> input{};
};

auto ParseCliOptions(CliOptions& opts, int argc, char** argv) -> bool;

#define DECLARE_COMMAND(Name, Subcommand)                                        \
  void Register##Name##Command(argparse::ArgumentParser& cmd, CliOptions& opts); \
  auto Run##Name(const CliOptions& opts) -> int;

FOR_EACH_SUBCOMMAND(DECLARE_COMMAND)
#undef DECLARE_COMMAND

#define COMMAND_ARGS(Name) void Register##Name##Command(argparse::ArgumentParser& cmd, CliOptions& opts)

#define COMMAND_FN(Name)                                   \
  static inline void Do##Name(const CliOptions&);          \
  auto Run##Name(const CliOptions& opts) -> int {          \
    try {                                                  \
      Do##Name(opts);                                      \
    } catch (const DjemeError& exc) {                      \
      std::cerr << "  error: " << exc.what() << std::endl; \
      return EXIT_FAILURE;                                 \
    }                                                      \
    return EXIT_SUCCESS;                                   \
  }                                                        \
  static inline void Do##Name(const CliOptions& opts)
}  // namespace scm

#endif  // DJEME_CMD_H
