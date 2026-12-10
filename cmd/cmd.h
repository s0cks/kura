#ifndef KURA_CMD_H
#define KURA_CMD_H

#include <argparse/argparse.hpp>
#include <cstdarg>
#include <rang.hpp>
#include <string>
#include <vector>

#include "cli/format.h"
#include "util/pretty_stream.h"

namespace kura {
class Module;
}

namespace kura::cmd {
class CommandError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

#define FOR_EACH_DOC_FORMAT(V) \
  V(Djot)                      \
  V(Markdown)                  \
  V(Html)                      \
  V(Typst)

enum class DocFormat {
#define DEFINE_KIND(Name) k##Name,
  FOR_EACH_DOC_FORMAT(DEFINE_KIND)
#undef DEFINE_KIND
};

static inline auto Name(const DocFormat& rhs) -> std::string_view {
  switch (rhs) {
#define DEFINE_TOSTRING(Name) \
  case DocFormat::k##Name:    \
    return #Name;

    FOR_EACH_DOC_FORMAT(DEFINE_TOSTRING)
#undef DEFINE_TOSTRING

    default:
      return "Unknown";
  }
}

static inline auto operator<<(std::ostream& stream, const DocFormat& rhs) -> std::ostream& {
  return stream << Name(rhs);
}

static inline auto ParseDocFormat(std::string rhs) -> std::optional<DocFormat> {
  std::transform(rhs.begin(), rhs.end(), rhs.begin(), [](const char c) {
    return std::tolower(c);
  });

  if (rhs == "djot")
    return DocFormat::kDjot;
  else if (rhs == "markdown" || rhs == "md")
    return DocFormat::kMarkdown;
  else if (rhs == "html")
    return DocFormat::kHtml;
  else if (rhs == "typst")
    return DocFormat::kTypst;

  return std::nullopt;
}

struct CompletionOptions {
  std::string shell{};
  std::string output{};
};

struct CompleteOptions {
  std::string shell{};
  std::string line{};
  uint64_t cword = 0;
};

struct McpOptions {};

struct CliOptions {
  std::string error_code{};
  std::string filename{};
  std::vector<std::string> c_sources{};
  std::vector<std::string> include_dirs{};
  std::vector<std::string> defines{};
  std::vector<std::string> library_dirs{};
  std::vector<std::string> libraries{};

  bool optimize = true;
  bool dump_ir = false;
  bool dump_dom = false;
  bool dump_draw = false;

#ifdef KURA_HAS_EDITORCONFIG
  bool editorconfig = true;
#endif  // KURA_HAS_EDITORCONFIG

  // compile Tracy zones into the program (see TraceOptions)
  bool trace = false;
  bool emit_llvm = false;
  std::string emit_object{};
  std::string emit_header{};

  // Mode flags
  bool is_test = false;
  bool is_lint = false;
  bool is_info = false;
  bool is_doc = false;
  bool is_version = false;
  bool is_completion = false;
  bool is_complete = false;
  bool is_bench = false;
  bool is_run = false;
  bool is_format = false;
  bool is_explain = false;
  bool is_mcp = false;
  bool is_explain_list = false;
  bool explain_last = false;
  std::string filter{};
  bool fail_fast = false;
  bool pager = true;
  bool run_doctests = true;

  std::string function{};
  std::vector<std::string> args{};

  CompleteOptions complete{};
  CompletionOptions completion{};
  McpOptions mcp{};

  cli::Format format = cli::Format::kPretty;
  DocFormat doc_format = DocFormat::kMarkdown;
};

#define DECLARE_COMMAND(Name, ...)                                            \
  void Register##Name##Args(argparse::ArgumentParser& cmd, CliOptions& opts); \
  auto Run##Name(CliOptions& opts __VA_OPT__(, ) __VA_ARGS__) -> int;

DECLARE_COMMAND(Info);
DECLARE_COMMAND(Version);
DECLARE_COMMAND(Explain);
DECLARE_COMMAND(Lint);
DECLARE_COMMAND(Format);
DECLARE_COMMAND(Run);
DECLARE_COMMAND(Test);
DECLARE_COMMAND(Build);
DECLARE_COMMAND(Bench);
DECLARE_COMMAND(Check);
DECLARE_COMMAND(Doc);
DECLARE_COMMAND(Complete);
DECLARE_COMMAND(Completion);
DECLARE_COMMAND(Mcp);
#undef DECLARE_COMMAND

static inline void RegisterPagerArgs(argparse::ArgumentParser& cmd, CliOptions& opts) {
  auto& pager_group = cmd.add_mutually_exclusive_group();
  pager_group.add_argument("-p", "--pager").help("use pager for output (default)").flag().action([&opts](const auto&) {
    opts.pager = true;
  });
  pager_group.add_argument("--no-pager").help("disable pager for output").flag().action([&opts](const auto&) {
    opts.pager = false;
  });
}

#ifdef KURA_HAS_EDITORCONFIG

static inline void RegisterEditorconfigArgs(argparse::ArgumentParser& cmd, CliOptions& opts) {
  auto& group = cmd.add_mutually_exclusive_group();
  group.add_argument("--editorconfig").help("use .editorconfig (default)").flag().action([&opts](const auto&) {
    opts.editorconfig = true;
  });
  group.add_argument("--no-editorconfig").help("disable editorconfig support").flag().action([&opts](const auto&) {
    opts.editorconfig = false;
  });
}

#endif  // KURA_HAS_EDITORCONFIG

static inline void RegisterCommonArgs(argparse::ArgumentParser& cmd, CliOptions& opts) {
  cmd.add_argument("file").help("Kura source file (.kui)").store_into(opts.filename);
  cmd.add_argument("--c-source")
      .help("Additional C source file to compile and link")
      .append()
      .store_into(opts.c_sources);
  cmd.add_argument("-I", "--include-dir")
      .help("Add directory to C header include search path")
      .append()
      .store_into(opts.include_dirs);
  cmd.add_argument("-D", "--define").help("Define preprocessor macro for C headers").append().store_into(opts.defines);
  cmd.add_argument("-L", "--library-dir")
      .help("Add directory to library search path")
      .append()
      .store_into(opts.library_dirs);
  cmd.add_argument("-l", "--library").help("Link against shared library").append().store_into(opts.libraries);
  cmd.add_argument("--no-opt").help("Disable LLVM O2 optimization passes").flag().action([&](const auto&) {
    opts.optimize = false;
  });
  cmd.add_argument("--dump-dom").help("Dump lowered UI DOM tree").flag().store_into(opts.dump_dom);
  cmd.add_argument("--trace")
      .help("Compile Tracy zones into the program: one per function, and one for each frame of `view`")
      .flag()
      .store_into(opts.trace);
}
}  // namespace kura::cmd

#define COMMAND_FN(Name, ...)                                                                           \
  auto Run##Name##Command(CliOptions& opts __VA_OPT__(, ) __VA_ARGS__) -> int;                          \
  auto Run##Name(CliOptions& opts __VA_OPT__(, ) __VA_ARGS__) -> int {                                  \
    int code = EXIT_FAILURE;                                                                            \
    try {                                                                                               \
      code = Run##Name##Command(opts __VA_OPT__(, ) __VA_ARGS__);                                       \
    } catch (const CommandError& ex) {                                                                  \
      std::cerr << "\n";                                                                                \
      std::cerr << "  ";                                                                                \
      std::cerr << rang::style::bold << rang::fg::red << nf::kError << " error: " << rang::style::reset \
                << rang::fg::reset;                                                                     \
      std::cerr << ex.what();                                                                           \
      std::cerr << std::endl;                                                                           \
      return EXIT_FAILURE;                                                                              \
    }                                                                                                   \
    return code;                                                                                        \
  }                                                                                                     \
  auto Run##Name##Command(CliOptions& opts __VA_OPT__(, ) __VA_ARGS__) -> int

#define COMMAND_ARGS(Name) void Register##Name##Args(argparse::ArgumentParser& cmd, CliOptions& opts)

#endif  // KURA_CMD_H
