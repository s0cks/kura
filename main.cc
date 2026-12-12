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
#include "cmd/cmd.h"
#include "common.h"
#include "compiler/frontend/doc/doctest_builder.h"
#include "formatter/formatter.h"
#include "frontend/parser.h"
#include "frontend/syntax/parser.h"
#include "frontend/syntax/source.h"
#include "heap/heap.h"
#include "info/build_info.h"
#include "kura.h"
#include "linter/linter.h"
#include "module.h"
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

auto ParseCli(int argc, char** argv, CliOptions& opts) -> bool {
  const std::string_view binary_path(argv[0]);
  const auto binary_name = binary_path.substr(binary_path.find_last_of('/') + 1);

  argparse::ArgumentParser program(binary_name.data(), KURA_VERSION);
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

  if (program.is_subcommand_used("run")) {
    opts.is_run = true;
  } else if (program.is_subcommand_used("test")) {
    opts.is_test = true;
  } else if (program.is_subcommand_used("bench")) {
    opts.is_bench = true;
  } else if (program.is_subcommand_used("format")) {
    opts.is_format = true;
  } else if (program.is_subcommand_used("explain")) {
    opts.is_explain = true;
  } else if (program.is_subcommand_used("version")) {
    opts.is_version = true;
  } else if (program.is_subcommand_used("build")) {
    if (!opts.emit_llvm && opts.emit_object.empty() && opts.emit_header.empty()) {
      std::cerr << "build requires at least one of --emit-llvm, --emit-obj, or --emit-header\n";
      return false;
    }
  } else if (program.is_subcommand_used("check")) {
    // check mode
  } else if (program.is_subcommand_used("info")) {
    opts.is_info = true;
  } else if (program.is_subcommand_used("doc")) {
    opts.is_doc = true;
  } else if (program.is_subcommand_used("lint")) {
    opts.is_lint = true;
  } else if (program.is_subcommand_used("completion")) {
    opts.is_completion = true;
  } else if (program.is_subcommand_used("complete")) {
    opts.is_complete = true;
  } else if (program.is_subcommand_used("mcp")) {
    opts.is_mcp = true;
  } else {
    std::cerr << program;
    return false;
  }

  for (const auto& dir : opts.include_dirs)
    CImportConfig::Get().include_dirs.push_back(dir);
  for (const auto& def : opts.defines)
    CImportConfig::Get().defines.push_back(def);

  return true;
}

auto RunCheck(Module* m, const CliOptions& opts) -> bool {
  std::vector<std::string> errors{};
  const auto graph =
      FlowGraphBuilder::BuildModuleGraph(m, &errors, opts.dump_dom ? &std::cout : nullptr, TraceOptionsFor(opts));
  if (!graph || !TypeAnalysis::Run(m, graph, &errors) || !PurityAnalysis::Run(m, graph, &errors)) {
    for (const auto& err : errors)
      std::cerr << "error: " << err << '\n';
    return false;
  }
  for (FlowGraph* fg : graph->GetGraphs())
    fg->OptimizeCOWUpdates();
  EscapeAnalysis::Run(graph);
  for (FlowGraph* fg : graph->GetGraphs()) {
    if (fg != graph->GetInit())
      fg->InsertARC();
  }
  if (opts.dump_ir)
    IRPrinter::Print(std::cout, graph, 0);
  return true;
}
}  // namespace

auto main(int argc, char** argv) -> int {
  CliOptions opts{};
  if (!ParseCli(argc, argv, opts))
    return EXIT_FAILURE;

  const auto heap = new heap::Heap();
  KASSERT(heap);
  heap::Heap::SetCurrent(heap);
  Type::Init();

  if (opts.is_info)
    return Run<cmd::info>(opts);
  else if (opts.is_version)
    return Run<cmd::version>(opts);
  else if (opts.is_completion)
    return Run<cmd::completion>(opts);
  else if (opts.is_complete)
    return Run<cmd::complete>(opts);
  else if (opts.is_explain)
    return Run<cmd::explain>(opts);
  else if (opts.is_lint)
    return Run<cmd::lint>(opts);
  else if (opts.is_format)
    return Run<cmd::format>(opts);
  else if (opts.is_doc)
    return Run<cmd::doc>(opts);
  else if (opts.is_mcp)
    return Run<cmd::mcp>(opts);
  else if (opts.is_test)
    return Run<cmd::test>(opts);
  else if (opts.is_bench)
    return Run<cmd::bench>(opts);

  LocalScope* scope = LocalScope::New();
  Module* m = nullptr;
  Parser parser(scope);

  const auto comp_start = std::chrono::high_resolution_clock::now();

  if (!opts.is_run && !opts.emit_llvm && !opts.is_lint && opts.emit_object.empty() && opts.emit_header.empty()) {
    return RunCheck(m, opts) ? EXIT_SUCCESS : EXIT_FAILURE;
  }

  std::vector<std::string> errors{};
  const auto graphs =
      FlowGraphBuilder::BuildModuleGraph(m, &errors, opts.dump_dom ? &std::cerr : nullptr, TraceOptionsFor(opts));
  if (!graphs) {
    for (const auto& err : errors)
      std::cerr << "error: " << err << '\n';
    return EXIT_FAILURE;
  }

  if (!opts.emit_header.empty()) {
    std::string guard = "KURA_";
    for (const char c : std::filesystem::path(opts.emit_header).stem().string())
      guard += std::isalnum(static_cast<unsigned char>(c)) ? static_cast<char>(std::toupper(c)) : '_';
    guard += "_H";
    std::ofstream out(opts.emit_header);
    if (!out) {
      std::cerr << "error: can't write " << opts.emit_header << '\n';
      return EXIT_FAILURE;
    }
    out << GenerateCHeader(m, guard);
  }

  if (!opts.is_run && !opts.emit_llvm && opts.emit_object.empty())
    return EXIT_SUCCESS;

  std::string error{};
  std::unique_ptr<llvm::LLVMContext> ctx{};
  std::unique_ptr<llvm::Module> module{};
  FlowGraphCompiler compiler(ctx, module, opts.optimize);
  if (!compiler.Compile(m, graphs, errors)) {
    for (const auto& err : errors)
      std::cerr << err << '\n';
    return EXIT_FAILURE;
  }

  for (const auto& path : opts.c_sources) {
    auto compiled = CompileCFile(*ctx, path, &error);
    if (!compiled) {
      std::cerr << "error: " << error << '\n';
      return EXIT_FAILURE;
    }

    if (module->getDataLayoutStr().empty())
      module->setDataLayout(compiled->getDataLayout());

    if (module->getTargetTriple().empty())
      module->setTargetTriple(compiled->getTargetTriple());

    if (llvm::Linker::linkModules(*module, std::move(compiled))) {
      std::cerr << "error: can't link " << path << " into the module\n";
      return EXIT_FAILURE;
    }
  }

  if (!opts.emit_object.empty()) {
    if (!EmitObjectFile(*module, opts.emit_object, &error)) {
      std::cerr << "error: " << error << '\n';
      return EXIT_FAILURE;
    }

    if (!opts.emit_llvm && !opts.is_run)
      return EXIT_SUCCESS;
  }

  if (opts.emit_llvm) {
    module->print(llvm::outs(), nullptr);
    return EXIT_SUCCESS;
  }

  auto jit = Jit::Create(&error);
  if (jit) {
    for (const auto& name : opts.libraries) {
      const auto path = FindLibrary(opts, name);
      if (path.empty()) {
        std::cerr << "error: can't find library -l" << name << '\n';
        return EXIT_FAILURE;
      }

      if (!jit->LoadLibrary(path, &error)) {
        std::cerr << "error: " << error << '\n';
        return EXIT_FAILURE;
      }
    }
  }

  if (!jit || !jit->Add(std::move(module), std::move(ctx), &error) || !jit->Initialize(&error)) {
    std::cerr << "error: " << error << '\n';
    return EXIT_FAILURE;
  }

  const auto comp_end = std::chrono::high_resolution_clock::now();
  const auto comp_dur = std::chrono::duration_cast<std::chrono::milliseconds>(comp_end - comp_start);
  std::cout << "compilation finished in " << comp_dur.count() << "ms\n";
#ifdef KURA_HAS_HEADLESS_RENDERER
  renderer::HeadlessRenderer headless(renderer::HeadlessOptions{.rasterize = false});
  auto headless_abi = headless.Abi();
  kura_rt_set_renderer(&headless_abi);
#endif  // KURA_HAS_HEADLESS_RENDERER

  std::vector<rt::KuraValue> args{};
  for (const auto& arg : opts.args)
    args.push_back(ParseArgument(arg));

  if (!CheckArguments(m, graphs, opts.function, args, &error)) {
    std::cerr << "error: " << error << '\n';
    return EXIT_FAILURE;
  }

  const auto exec_start = std::chrono::high_resolution_clock::now();
  rt::KuraValue result{};
  if (!jit->Call(opts.function, args, &result, &error)) {
    std::cerr << "error: " << error << '\n';
    return EXIT_FAILURE;
  }

  const auto exec_end = std::chrono::high_resolution_clock::now();
  const auto exec_dur = std::chrono::duration_cast<std::chrono::microseconds>(exec_end - exec_start);
#ifdef KURA_HAS_HEADLESS_RENDERER
  if (opts.dump_draw) {
    for (const auto& command : headless.GetCommands()) {
      if (command.kind == renderer::Command::Kind::kText) {
        const auto byte = [](const float channel) {
          return static_cast<uint8_t>(std::lround(channel * 255.0f));
        };
        char color[16];
        std::snprintf(color, sizeof(color), "#%02x%02x%02x%02x", byte(command.color.r), byte(command.color.g),
                      byte(command.color.b), byte(command.color.a));
        std::cout << "text x=" << command.from.x << " y=" << command.from.y << " size=" << command.font_size
                  << " family="
                     " << command.family << "
                     " color="
                  << color
                  << " value="
                     " << command.text << "
                     "\n";
        continue;
      }

      if (command.kind == renderer::Command::Kind::kFillRect) {
        std::cout << "fill-rect x=" << command.rect.x << " y=" << command.rect.y << " w=" << command.rect.width
                  << " h=" << command.rect.height << '\n';
      }
    }
  }

  if (headless.GetFrameCount() > 0) {
    std::cout << "rendered " << headless.GetFrameCount() << " frame(s), " << headless.GetCommands().size()
              << " draw command(s) in the last one\n";
  }

#endif  // KURA_HAS_HEADLESS_RENDERER
  if (result.tag != rt::kTagInvalid)
    std::cout << "=> " << rt::Format(result) << "  (" << exec_dur.count() << "us)\n";
  else
    std::cout << "finished in " << exec_dur.count() << "us\n";

  return EXIT_SUCCESS;
}
