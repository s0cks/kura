#ifndef NOESIS_CMD_H
#define NOESIS_CMD_H

#include <argparse/argparse.hpp>

namespace noesis::cmd {
struct NoesisError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

enum OutputFormat {
  kPlain,
  kColored,
  kPretty,
  kJson,
  kJsonl,

  kTotalNumberOfOutputFormats,
  kDefaultOutputFormat = kPretty,
};

auto ParseOutputFormat(const std::string_view rhs) -> std::optional<OutputFormat>;

#define FOR_EACH_COMMAND(V) \
  V(Info, info)             \
  V(Version, version)       \
  V(Index, index)

struct InfoOpts {};

struct VersionOpts {};

struct IndexOpts {};

enum class Command {
#define DEFINE_KIND(Name, Subcommand) k##Name,

  FOR_EACH_COMMAND(DEFINE_KIND)
#undef DEFINE_KIND
};

struct CliOpts {
  Command command;
  OutputFormat out_format = kDefaultOutputFormat;
  union {
    InfoOpts info;
    VersionOpts version;
    IndexOpts index;
  };
};

void AddOutputFormatArg(argparse::ArgumentParser& cmd, CliOpts& opts);
auto ParseCliOptions(CliOpts& opts, int argc, char** argv) -> bool;

#define DECLARE_COMMAND(Name, Subcommand)                                     \
  void Register##Name##Command(argparse::ArgumentParser& cmd, CliOpts& opts); \
  auto Run##Name(const CliOpts& opts) -> int;

FOR_EACH_COMMAND(DECLARE_COMMAND)
#undef DECLARE_COMMAND

#define COMMAND_ARGS(Name) void Register##Name##Command(argparse::ArgumentParser& cmd, CliOpts& opts)

#define COMMAND_FN(Name)                                   \
  static inline void Do##Name(const CliOpts&);             \
  auto Run##Name(const CliOpts& opts) -> int {             \
    try {                                                  \
      Do##Name(opts);                                      \
    } catch (const NoesisError& exc) {                     \
      std::cerr << "  error: " << exc.what() << std::endl; \
      return EXIT_FAILURE;                                 \
    }                                                      \
    return EXIT_SUCCESS;                                   \
  }                                                        \
  static inline void Do##Name(const CliOpts& opts)
}  // namespace noesis::cmd

#endif  // NOESIS_CMD_H
