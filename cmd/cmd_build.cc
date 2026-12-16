#include <cstdlib>
#include <filesystem>
#include <llvm/Support/Program.h>
#include <llvm/TargetParser/Host.h>
#include <unistd.h>

#include "cmd/cmd.h"
#include "compiler/backend/c_compile.h"
#include "compiler/backend/c_header.h"
#include "compiler/backend/llvm_codegen.h"
#include "compiler/frontend/expr/expr_builder.h"
#include "util/depfile_generator.h"

namespace kura::cmd {

static auto FindRuntimeArchive(const std::vector<std::string>& lib_dirs) -> std::string {
  if (const char* env = std::getenv("KURA_RT_LIB"); env && *env) {
    if (std::filesystem::exists(env))
      return env;
  }

  std::error_code ec{};
  const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec) {
    const auto candidate = exe.parent_path().parent_path() / "lib" / "libkurart.a";
    if (std::filesystem::exists(candidate, ec))
      return candidate.string();
  }

  for (const auto& dir : lib_dirs) {
    const auto candidate = std::filesystem::path(dir) / "libkurart.a";
    if (std::filesystem::exists(candidate, ec))
      return candidate.string();
  }

#ifdef KURA_DEFAULT_RT_DIR
  const auto default_rt = std::filesystem::path(KURA_DEFAULT_RT_DIR) / "libkurart.a";
  if (std::filesystem::exists(default_rt, ec))
    return default_rt.string();
#endif

  return {};
}

static auto LinkExecutable(const CliOptions& opts, const std::string& obj_path, const std::string& out_exe,
                           std::string* error) -> bool {
  auto cxx = llvm::sys::findProgramByName("c++");
  if (!cxx)
    cxx = llvm::sys::findProgramByName("clang++");
  if (!cxx)
    cxx = llvm::sys::findProgramByName("g++");
  if (!cxx) {
    if (error)
      *error = "no C++ linker (`c++`, `clang++`, or `g++`) found in PATH";
    return false;
  }

  std::vector<std::string> args_storage = {*cxx, obj_path, "-o", out_exe};

  for (const auto& dir : opts.library_dirs)
    args_storage.push_back("-L" + dir);

  const std::string rt_archive = FindRuntimeArchive(opts.library_dirs);
  if (!rt_archive.empty()) {
    const auto rt_dir = std::filesystem::path(rt_archive).parent_path();
    args_storage.emplace_back("-Wl,--start-group");
    std::error_code ec{};
    for (const auto& entry : std::filesystem::directory_iterator(rt_dir, ec)) {
      if (!entry.is_regular_file(ec))
        continue;
      const auto fname = entry.path().filename().string();
      if (fname == "libkura-compiler.a" || fname == "libkurart.a" || fname == "libkura-heap.a")
        args_storage.push_back(entry.path().string());
    }
    args_storage.emplace_back("-Wl,--end-group");
  } else {
    args_storage.emplace_back("-lkurart");
  }

  for (const auto& lib : opts.libraries)
    args_storage.push_back("-l" + lib);

  args_storage.emplace_back("-lm");
  args_storage.emplace_back("-lpthread");
  args_storage.emplace_back("-ldl");
#ifdef KURA_TRACY_LIB
  if (std::filesystem::exists(KURA_TRACY_LIB))
    args_storage.emplace_back(KURA_TRACY_LIB);
#endif

  std::vector<llvm::StringRef> argv{};
  argv.reserve(args_storage.size());
  for (const auto& s : args_storage)
    argv.emplace_back(s);

  std::string err_msg{};
  const int rc = llvm::sys::ExecuteAndWait(*cxx, argv, /*Env=*/std::nullopt, /*Redirects=*/{},
                                           /*SecondsToWait=*/0, /*MemoryLimit=*/0, &err_msg);
  if (rc != 0) {
    if (error)
      *error = err_msg.empty() ? std::format("linker failed with exit code {}", rc) : err_msg;
    return false;
  }

  return true;
}

COMMAND_ARGS(build) {
  // clang-format off
  cmd.add_description("Compile a Kura module to LLVM IR, object file, or C header");
  RegisterCommonArgs(cmd, opts);
  RegisterTagsArg(cmd, opts);
  cmd.add_argument("--emit-llvm")
     .help("Print generated LLVM IR to stdout")
     .flag()
     .store_into(opts.emit_llvm);
  cmd.add_argument("--emit-obj")
     .help("Emit native object file (.o)")
     .default_value(std::string{})
     .store_into(opts.emit_object);
  cmd.add_argument("--depfile", "-MF")
     .help("Write Makefile-compatible dependency file (.d)")
     .default_value(std::string{})
     .store_into(opts.depfile);
  cmd.add_argument("--emit-main")
     .help("")
     .flag()
     .default_value(false)
     .store_into(opts.emit_main);
  cmd.add_argument("--emit-header")
     .help("Emit C FFI header (.h)")
     .default_value(std::string{})
     .store_into(opts.emit_header);
  // clang-format on
}

// TODO(@s0cks): compilation timing
COMMAND_FN(build) {
  auto build_ctx = module::BuildContext::FromTargetTriple(llvm::sys::getDefaultTargetTriple());
  build_ctx.include_tests = false;
  build_ctx.include_benchmarks = false;
  build_ctx.active_tags.insert_range(opts.tags);
  module::GraphOptions graph_opts = {
      .build = build_ctx,
  };

  auto contents = Slurp(opts.filename);
  if (!contents)
    return EXIT_FAILURE;

  module::DiskFileSystem fs{};
  module::Graph graph(fs, graph_opts);
  auto* root_mod = graph.LoadText(opts.filename, *contents);
  if (!root_mod) {
    std::cerr << "failed to load `" << opts.filename << "`\n";
    return EXIT_FAILURE;
  }

  if (root_mod->HasErrors()) {
    if (root_mod->IsExcluded())
      return EXIT_FAILURE;

    const auto& tree = root_mod->GetTree();

    cst::DiagnosticList diagnostics{};
    if (!tree.GetDiagnostics().empty())
      diagnostics.Append(tree.GetDiagnostics());

    if (!root_mod->GetDiagnostics().empty())
      diagnostics.Append(root_mod->GetDiagnostics());

    cst::Render(std::cerr, tree.GetSource(), diagnostics);
    return EXIT_FAILURE;
  }

  if (root_mod->IsExcluded()) {
    std::cout << "No tests found" << std::endl;
    return EXIT_SUCCESS;
  }

  LocalScope* scope = LocalScope::New();
  expr::ModuleBuildContext build_context{};
  Module* m = nullptr;
  try {
    expr::ModuleBuilder builder(scope, false, false);
    m = builder.Build(*root_mod, &build_context);
  } catch (const expr::BuildError& exc) {
    throw CommandError(exc.what());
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

  std::unique_ptr<llvm::LLVMContext> ctx{};
  std::unique_ptr<llvm::Module> module{};
  CompileAndLink(opts, ctx, module, m);
  if (!opts.emit_object.empty()) {
    std::string error{};
    if (!EmitObjectFile(*module, opts.emit_object, &error)) {
      std::cerr << "error: " << error << '\n';
      return EXIT_FAILURE;
    }
  }

  if (opts.emit_llvm) {
    module->print(llvm::outs(), nullptr);
    return EXIT_SUCCESS;
  }

  if (opts.emit_main) {
    const auto tmp_obj = std::filesystem::temp_directory_path() /
                         std::format("kura_{}_{}.o", std::filesystem::path(opts.filename).stem().string(), ::getpid());
    std::string error{};
    if (!EmitObjectFile(*module, tmp_obj.string(), &error)) {
      std::cerr << "error: " << error << '\n';
      return EXIT_FAILURE;
    }

    const std::string out_exe =
        opts.output.empty() ? std::filesystem::path(opts.filename).stem().string() : opts.output;
    const bool linked = LinkExecutable(opts, tmp_obj.string(), out_exe, &error);
    std::error_code ec{};
    std::filesystem::remove(tmp_obj, ec);

    if (!linked) {
      std::cerr << "error: " << error << '\n';
      return EXIT_FAILURE;
    }
  }

  if (!opts.depfile.empty()) {
    std::set<std::filesystem::path> deps{};
    for (const auto* mod : graph.GetBuildOrder(*root_mod))
      deps.insert(mod->GetPath());
    for (const auto& hdr : build_context.header_paths)
      deps.insert(hdr);
    for (const auto& c_src : opts.c_sources)
      deps.insert(module::Canonicalize(c_src));

    std::vector<std::filesystem::path> targets{};
    if (!opts.emit_object.empty())
      targets.emplace_back(opts.emit_object);
    if (!opts.emit_header.empty())
      targets.emplace_back(opts.emit_header);
    if (opts.emit_main)
      targets.emplace_back(opts.output.empty() ? std::filesystem::path(opts.filename).stem().string() : opts.output);

    std::string dep_err{};
    if (!DepfileGenerator::Generate(std::filesystem::path(opts.depfile), targets, deps, &dep_err)) {
      std::cerr << "error: " << dep_err << '\n';
      return EXIT_FAILURE;
    }
  }

  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
