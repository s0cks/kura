#ifndef KURA_CMD_H
#define KURA_CMD_H

#include <argparse/argparse.hpp>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/Linker/Linker.h>
#include <print>
#include <rang.hpp>
#include <string>
#include <vector>

#include "backend/c_compile.h"
#include "backend/c_header.h"
#include "backend/escape_analysis.h"
#include "backend/flow_graph.h"
#include "backend/flow_graph_builder.h"
#include "backend/flow_graph_compiler.h"
#include "backend/ir_printer.h"
#include "backend/jit.h"
#include "backend/llvm_codegen.h"
#include "backend/program.h"
#include "backend/purity_analysis.h"
#include "backend/runtime_abi.h"
#include "backend/type_analysis.h"
#include "c_import.h"
#include "cli/format.h"
#include "common.h"
#include "compiler/backend/flow_graph_builder.h"
#include "compiler/backend/runtime_abi.h"
#include "compiler/frontend/doc/doctest_builder.h"
#include "compiler/frontend/module/module.h"
#include "compiler/frontend/syntax/parser.h"
#include "formatter/formatter.h"
#include "frontend/syntax/parser.h"
#include "frontend/syntax/source.h"
#include "heap/heap.h"
#include "info/build_info.h"
#include "kura.h"
#include "linter/linter.h"
#include "util/editorconfig_wrapper.h"
#include "util/pretty_stream.h"

namespace kura {
class Module;
}

namespace kura::cmd {
#define FOR_EACH_COMMAND(V) \
  V(info)                   \
  V(version)                \
  V(explain)                \
  V(lint)                   \
  V(format)                 \
  V(run)                    \
  V(test)                   \
  V(build)                  \
  V(bench)                  \
  V(check)                  \
  V(doc)                    \
  V(complete)               \
  V(completion)             \
  V(mcp)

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

struct ExplainOpts {
  std::string code{};
  bool is_last = false;
  bool is_list = false;
};

struct CliOptions {
#define DEFINE_MODE_FLAG(Name) bool is_##Name = false;

  FOR_EACH_COMMAND(DEFINE_MODE_FLAG)
#undef DEFINE_MODE_FLAG

  std::string filename{};
  std::string output{};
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

  bool trace = false;
  bool emit_llvm = false;
  std::string emit_object{};
  std::string emit_header{};
  std::string depfile{};
  bool emit_main = false;

  std::string filter{};
  bool fail_fast = false;
  bool pager = true;
  bool run_doctests = true;

  std::string function{};
  std::vector<std::string> args{};
  std::unordered_set<std::string> tags{};

  CompleteOptions complete{};
  CompletionOptions completion{};
  McpOptions mcp{};
  ExplainOpts explain{};

  cli::Format format = cli::Format::kPretty;
  DocFormat doc_format = DocFormat::kMarkdown;
};

template <typename T>
concept IsCommand = requires(argparse::ArgumentParser cmd, CliOptions opts) {
  { T::GetName() } -> std::convertible_to<std::string_view>;
  { T::RegisterArgs(cmd, opts) };
  { T::Execute(opts) } -> std::convertible_to<int>;
};

#define DECLARE_COMMAND(Name)                                                  \
  struct Name {                                                                \
    static constexpr auto GetName() -> std::string_view {                      \
      return #Name;                                                            \
    }                                                                          \
    static void RegisterArgs(argparse::ArgumentParser& cmd, CliOptions& opts); \
    static auto Execute(CliOptions& opts) -> int;                              \
  };

FOR_EACH_COMMAND(DECLARE_COMMAND)
#undef DECLARE_COMMAND

#define COMMAND_FN(Name)   auto Name::Execute(CliOptions& opts) -> int
#define COMMAND_ARGS(Name) void Name::RegisterArgs(argparse::ArgumentParser& cmd, CliOptions& opts)

static inline void RegisterPagerArgs(argparse::ArgumentParser& cmd, CliOptions& opts) {
  auto& pager_group = cmd.add_mutually_exclusive_group();
  pager_group.add_argument("-p", "--pager").help("use pager for output (default)").flag().action([&opts](const auto&) {
    opts.pager = true;
  });
  pager_group.add_argument("--no-pager").help("disable pager for output").flag().action([&opts](const auto&) {
    opts.pager = false;
  });
}

static inline void RegisterTagsArg(argparse::ArgumentParser& cmd, CliOptions& opts) {
  // clang-format off
  cmd.add_argument("-t", "--tags")
      .help("")
      .nargs(argparse::nargs_pattern::any)
      .append()
      .action([&opts](const std::string& arg) {
        opts.tags.insert(arg);
      });
  // clang-format on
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

namespace kura {
static inline auto TraceOptionsFor(const cmd::CliOptions& options) -> TraceOptions {
  TraceOptions trace{};
  trace.enabled = options.trace;
  trace.file = options.filename;
  if (options.trace && kura_rt_tracy_enabled() == 0)
    std::cerr << "warning: --trace: this kurac was built without tracing support (KURA_ADD_TRACING_SUPPORT), so "
                 "the zones are compiled in but nothing records them"
              << std::endl;
  return trace;
}

static inline auto Slurp(const std::string& filename) -> std::optional<std::string> {
  std::ifstream file(filename, std::ios::in | std::ios::binary);
  if (!file.is_open())
    return std::nullopt;

  return {std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>())};
}

static inline auto ParseTree(const std::string filename) -> std::unique_ptr<kura::syntax::SyntaxTree> {
  const auto contents = Slurp(filename);
  if (!contents)
    return nullptr;

  return kura::syntax::ParseText(filename, *contents);
}

static inline auto FindLibrary(const cmd::CliOptions& options, const std::string& name) -> std::string {
  std::vector<std::string> dirs = options.library_dirs;
  for (const auto* dir : {"/usr/local/lib", "/usr/lib", "/usr/lib/x86_64-linux-gnu", "/lib", "/lib/x86_64-linux-gnu"})
    dirs.emplace_back(dir);
  for (const auto& dir : dirs) {
    for (const auto* ext : {".so", ".dylib"}) {
      const auto path = dir + "/lib" + name + ext;
      if (std::filesystem::exists(path))
        return path;
    }
  }
  return {};
}

static inline auto CreateJit(const cmd::CliOptions& opts, std::unique_ptr<llvm::LLVMContext>& ctx,
                             std::unique_ptr<llvm::Module>& module) -> std::unique_ptr<Jit> {
  std::string error{};
  auto jit = Jit::Create(&error);
  if (jit) {
    for (const auto& name : opts.libraries) {
      const auto path = FindLibrary(opts, name);
      if (path.empty())
        throw cmd::CommandError(std::format("can't find library -l{}", name));

      if (!jit->LoadLibrary(path, &error))
        throw cmd::CommandError(error);
    }
  }

  if (!jit || !jit->Add(std::move(module), std::move(ctx), &error) || !jit->Initialize(&error))
    throw cmd::CommandError(error);

  return jit;
}

static inline void CompileAndLink(const cmd::CliOptions& opts, std::unique_ptr<llvm::LLVMContext>& ctx,
                                  std::unique_ptr<llvm::Module>& module, Module* m) {
  std::vector<std::string> errors{};
  const auto graphs =
      FlowGraphBuilder::BuildModuleGraph(m, &errors, opts.dump_dom ? &std::cerr : nullptr, TraceOptionsFor(opts));
  if (!graphs) {
    for (const auto& err : errors)
      std::cerr << "error: " << err << '\n';
    throw cmd::CommandError("failed to build module flow graph");
  }

  FlowGraphCompiler compiler(ctx, module, opts.optimize, opts.emit_main);
  if (!compiler.Compile(m, graphs, errors)) {
    for (const auto& err : errors)
      std::cerr << err << '\n';
    throw cmd::CommandError("failed to compile module flow graphs");
  }

  std::string error{};
  for (const auto& path : opts.c_sources) {
    auto compiled = CompileCFile(*ctx, path, &error);
    if (!compiled)
      throw cmd::CommandError(error);

    if (module->getDataLayoutStr().empty())
      module->setDataLayout(compiled->getDataLayout());

    if (module->getTargetTriple().empty())
      module->setTargetTriple(compiled->getTargetTriple());

    if (llvm::Linker::linkModules(*module, std::move(compiled)))
      throw cmd::CommandError(std::format("can't link `{}` into the module", path));
  }
}
}  // namespace kura

#endif  // KURA_CMD_H
