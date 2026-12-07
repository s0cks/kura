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

#include "djot.h"
#include "scheme.h"

constexpr char kTestPreludeData[] = {
#if defined(__cpp_pp_embed) && __cpp_pp_embed >= 202502L
#embed "doctest-prelude.scm" if_empty()
#endif
};
constexpr std::string_view kTestPrelude{kTestPreludeData, sizeof(kTestPreludeData)};

namespace fs = std::filesystem;

static inline auto EmitRulesObjectFile(llvm::Module& mod, const std::string& output_obj_path, std::string& err_out)
    -> bool {
  llvm::InitializeNativeTarget();
  llvm::InitializeNativeTargetAsmPrinter();

  // The Triple-based overloads arrived in LLVM 21 (the project supports 20 and 22).
  llvm::Triple triple(llvm::sys::getDefaultTargetTriple());
  std::string lookup_err;
#if LLVM_VERSION_MAJOR >= 21
  mod.setTargetTriple(triple);
  const llvm::Target* target = llvm::TargetRegistry::lookupTarget(triple, lookup_err);
#else
  mod.setTargetTriple(triple.str());
  const llvm::Target* target = llvm::TargetRegistry::lookupTarget(triple.str(), lookup_err);
#endif
  if (!target) {
    err_out = lookup_err;
    return false;
  }

  llvm::TargetOptions opt;
#if LLVM_VERSION_MAJOR >= 21
  auto tm =
      std::unique_ptr<llvm::TargetMachine>(target->createTargetMachine(triple, "generic", "", opt, llvm::Reloc::PIC_));
#else
  auto tm = std::unique_ptr<llvm::TargetMachine>(
      target->createTargetMachine(triple.str(), "generic", "", opt, llvm::Reloc::PIC_));
#endif

  mod.setDataLayout(tm->createDataLayout());

  if (llvm::verifyModule(mod, &llvm::errs())) {
    err_out = "LLVM IR verification failed";
    return false;
  }

  llvm::LoopAnalysisManager lam;
  llvm::FunctionAnalysisManager fam;
  llvm::CGSCCAnalysisManager cgam;
  llvm::ModuleAnalysisManager mam;
  llvm::PassBuilder pb(tm.get());
  pb.registerModuleAnalyses(mam);
  pb.registerCGSCCAnalyses(cgam);
  pb.registerFunctionAnalyses(fam);
  pb.registerLoopAnalyses(lam);
  pb.crossRegisterProxies(lam, fam, cgam, mam);
  pb.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O2).run(mod, mam);

  std::error_code ec;
  llvm::raw_fd_ostream dest(output_obj_path, ec, llvm::sys::fs::OF_None);
  if (ec) {
    err_out = ec.message();
    return false;
  }

  llvm::legacy::PassManager codegen_pm;
  if (tm->addPassesToEmitFile(codegen_pm, dest, nullptr, llvm::CodeGenFileType::ObjectFile)) {
    err_out = "TargetMachine cannot emit an object file";
    return false;
  }

  codegen_pm.run(mod);
  dest.flush();
  return true;
}

static inline auto ReadFile(const fs::path& p) -> std::string {
  std::ifstream in(p);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

struct CliOptions {
  bool is_version = false;
  bool is_info = false;

  bool is_eval = false;
  std::string expr{};
  std::string filename{};
  bool is_raw = false;

  bool is_repl = false;

  bool is_test = false;

  bool is_build = false;
  std::string ir_filename{};
  std::string prefix{};
  std::string prelude{};
  std::string output{};
  std::vector<std::string> input{};
};

#define COMMAND_ARGS(Name) static inline void Register##Name##Command(argparse::ArgumentParser& cmd, CliOptions& opts)

COMMAND_ARGS(Info) {
  cmd.add_description("print the runtime info");
}

COMMAND_ARGS(Version) {
  cmd.add_description("print the version");
}

COMMAND_ARGS(Test) {
  // clang-format off
  cmd.add_description("run doctests in djeme files");
  cmd.add_argument("--prelude")
    .help("the prelude file to include (.djtss)")
    .store_into(opts.prelude);
  cmd.add_argument("files")
    .help("the djeme files to test (.djtss)")
    .nargs(argparse::nargs_pattern::at_least_one)
    .append()
    .store_into(opts.input);
  // clang-format on
}

COMMAND_ARGS(Build) {
  // clang-format off
  cmd.add_description("build an object (.o) from djeme sources");
  cmd.add_argument("output.o")
    .help("the output object file (.o)")
    .nargs(1)
    .store_into(opts.output);
  cmd.add_argument("--prelude")
    .help("the prelude file to include (.djtss)")
    .store_into(opts.prelude);
  cmd.add_argument("input.scm")
    .help("the input djeme source files (.djtss)")
    .nargs(argparse::nargs_pattern::at_least_one)
    .append()
    .store_into(opts.input);
  cmd.add_argument("--dump-ir")
    .help("dump the llvm ir to a file")
    .store_into(opts.ir_filename);
  cmd.add_argument("--prefix")
    .help("set the prefix")
    .default_value("djeme")
    .store_into(opts.prefix);
  // clang-format on
}

COMMAND_ARGS(Eval) {
  // clang-format off
  cmd.add_description("eval an expression and print the result");
  cmd.add_argument("--raw")
    .help("")
    .flag()
    .default_value(false)
    .implicit_value(true)
    .store_into(opts.is_raw);
  auto& group = cmd.add_mutually_exclusive_group();
  group.add_argument("--expr")
    .help("the djeme expression to evaluate")
    .store_into(opts.expr);
  group.add_argument("--file")
    .help("the djeme file to eval")
    .store_into(opts.filename);
  cmd.add_argument("--prelude")
    .help("the prelude file to include (.djtss)")
    .store_into(opts.prelude);
  // clang-format on
}

COMMAND_ARGS(Repl) {
  cmd.add_description("open a REPL");
}

#undef COMMAND_ARGS

#define DJEME_VERSION "0.0.0"

static inline auto ParseCliOptions(CliOptions& opts, int argc, char** argv) -> bool {
  const std::string_view binary_path(argv[0]);
  const auto binary_name = binary_path.substr(binary_path.find_last_of('/') + 1);

  argparse::ArgumentParser program(binary_name.data(), DJEME_VERSION);
  program.add_description("a CLI tool for djeme");

#define FOR_EACH_SUBCOMMAND(V) \
  V(Info, info)                \
  V(Version, version)          \
  V(Build, build)              \
  V(Repl, repl)                \
  V(Eval, eval)                \
  V(Test, test)

#define REGISTER_SUBCOMMAND(Name, Subcommand)             \
  argparse::ArgumentParser Subcommand##_cmd(#Subcommand); \
  Register##Name##Command(Subcommand##_cmd, opts);        \
  program.add_subparser(Subcommand##_cmd);

  FOR_EACH_SUBCOMMAND(REGISTER_SUBCOMMAND)
#undef REGISTER_SUBCOMMAND

  try {
    program.parse_args(argc, argv);
  } catch (const std::exception& err) {
    std::cerr << err.what() << "\n\n" << program;
    return false;
  }

  if (program.is_subcommand_used("version")) {
    opts.is_version = true;
  } else if (program.is_subcommand_used("build")) {
    opts.is_build = true;
  } else if (program.is_subcommand_used("info")) {
    opts.is_info = true;
  } else if (program.is_subcommand_used("repl")) {
    opts.is_repl = true;
  } else if (program.is_subcommand_used("eval")) {
    opts.is_eval = true;
  } else if (program.is_subcommand_used("test")) {
    opts.is_test = true;
  }

  return true;
}

class DjemeError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

#define COMMAND_FN(Name)                                   \
  static inline void Do##Name(CliOptions&);                \
  static inline auto Run##Name(CliOptions& opts) -> int {  \
    try {                                                  \
      Do##Name(opts);                                      \
    } catch (const DjemeError& exc) {                      \
      std::cerr << "  error: " << exc.what() << std::endl; \
      return EXIT_FAILURE;                                 \
    }                                                      \
    return EXIT_SUCCESS;                                   \
  }                                                        \
  static inline void Do##Name(CliOptions& opts)

COMMAND_FN(Test) {
  size_t passed = 0;
  size_t failed = 0;

  for (const auto& file : opts.input) {
    if (!fs::exists(file))
      throw DjemeError(std::format("no such file: {}", file));

    const std::string src = ReadFile(file);
    const scm::ExtractedDjot extracted = scm::ExtractDjotDoc(src);
    djot::Document* doc = djot::ParseToTree(extracted.text, extracted.line_map);
    const std::vector<scm::DocTest> doctests = scm::CollectDjemeDocTests(doc);

    scm::SchemeJit jit;
    jit.LoadPrelude(kTestPrelude);

    if (!opts.prelude.empty()) {
      if (!fs::exists(opts.prelude))
        throw DjemeError(std::format("no such prelude file: {}", opts.prelude));

      jit.LoadPrelude(ReadFile(opts.prelude));
    }

    scm::Value module_val = jit.EvalSource(src);
    jit.State().GlobalEnv()->Define(jit.State().Intern("this"), module_val);

    for (const auto& dt : doctests) {
      if (dt.is_no_run)
        continue;

      bool threw = false;
      std::string err_msg;

      try {
        jit.EvalSource(dt.code);
      } catch (const std::exception& e) {
        threw = true;
        err_msg = e.what();
      }

      if (dt.should_fail == threw) {
        ++passed;
        std::cout << rang::fg::green << "  PASS " << rang::fg::reset << file << ":" << dt.line << " (" << dt.name
                  << ")\n";
      } else {
        ++failed;
        std::cout << rang::fg::red << "  FAIL " << rang::fg::reset << file << ":" << dt.line << " (" << dt.name
                  << "): " << (dt.should_fail ? "expected failure, but succeeded" : err_msg) << "\n";
      }
    }
  }

  std::cout << "\n" << passed << " passed, " << failed << " failed\n";
  if (failed > 0)
    throw DjemeError("doctest suite failed");
}

COMMAND_FN(Build) {
  scm::SchemeState state{};

  std::vector<scm::Value> all_forms;
  if (!opts.prelude.empty()) {
    if (!fs::exists(opts.prelude))
      throw DjemeError(std::format("no such file: {}", opts.prelude));

    std::string src = ReadFile(opts.prelude);
    scm::Reader reader(state, src);
    while (true) {
      scm::Value form = reader.Read();
      if (form.IsEof())
        break;
      all_forms.push_back(form);
    }
  }

  for (size_t i = 0; i < opts.input.size(); ++i) {
    if (!fs::exists(opts.input[i]))
      throw DjemeError(std::format("no such file: {}", opts.input[i]));

    std::string src = ReadFile(opts.input[i]);
    scm::Reader reader(state, src);
    while (true) {
      scm::Value form = reader.Read();
      if (form.IsEof())
        break;
      all_forms.push_back(form);
    }
  }

  scm::CoreProgram program;
  try {
    scm::ClosureConverter cc(state);
    program = cc.CompileTopLevel(all_forms, opts.prefix + "_init");
  } catch (const scm::ConvertError& e) {
    throw DjemeError(std::format("failed to convert closures: {}", e.what()));
  }

  auto lctx = std::make_unique<llvm::LLVMContext>();
  auto mod = std::make_unique<llvm::Module>(opts.prefix, *lctx);

  scm::SchemeLlvmEmitter emitter(state, *lctx, *mod, opts.prefix);
  emitter.EmitProgram(program);

  if (!opts.ir_filename.empty()) {
    std::error_code ec;
    llvm::raw_fd_ostream ir(opts.ir_filename, ec, llvm::sys::fs::OF_Text);
    if (!ec)
      mod->print(ir, nullptr);
  }

  std::string err;
  if (!EmitRulesObjectFile(*mod, opts.output, err))
    throw DjemeError(std::format("failed to emit object file: {}", err));
}

COMMAND_FN(Version) {
  std::cout << "v" << DJEME_VERSION << std::endl;
}

COMMAND_FN(Info) {
  std::cout << "djeme v" << DJEME_VERSION << "\n";

  std::cout << std::endl;
}

COMMAND_FN(Eval) {
  scm::SchemeJit jit{};
  if (!opts.prelude.empty()) {
    if (!fs::exists(opts.prelude))
      throw DjemeError(std::format("no such prelude file exists: {}", opts.prelude));

    jit.LoadPrelude(ReadFile(opts.prelude));
  }

  if (!opts.expr.empty()) {
    try {
      scm::Value result = jit.EvalSource(opts.expr);
      if (result != scm::Value::Void()) {
        if (opts.is_raw && result.GetTag() == scm::Value::kTagObj && result.raw != 0 &&
            reinterpret_cast<const scm::HeapObj*>(result.raw)->kind == scm::ObjKind::kString) {
          std::cout << scm::ExtractString(result) << std::flush;
        } else {
          std::cout << scm::DatumToString(jit.State(), result) << "\n";
        }
      }
    } catch (const std::exception& exc) {
      throw DjemeError(exc.what());
    }
  } else if (!opts.filename.empty()) {
    try {
      scm::Value result = jit.EvalSource(ReadFile(opts.filename));
      if (result != scm::Value::Void()) {
        if (opts.is_raw && result.GetTag() == scm::Value::kTagObj && result.raw != 0 &&
            reinterpret_cast<const scm::HeapObj*>(result.raw)->kind == scm::ObjKind::kString) {
          std::cout << scm::ExtractString(result) << std::flush;
        } else {
          std::cout << scm::DatumToString(jit.State(), result) << "\n";
        }
      }
    } catch (const std::exception& exc) {
      throw DjemeError(exc.what());
    }
  }
}

static inline auto HasBalancedParens(std::string_view src) -> bool {
  int depth = 0;
  bool in_string = false;
  for (size_t i = 0; i < src.size(); ++i) {
    if (src[i] == '"' && (i == 0 || src[i - 1] != '\\')) {
      in_string = !in_string;
    } else if (!in_string) {
      if (src[i] == ';') {
        while (i < src.size() && src[i] != '\n')
          ++i;
      } else if (src[i] == '(') {
        ++depth;
      } else if (src[i] == ')') {
        --depth;
      }
    }
  }

  return !in_string && depth <= 0;
}

COMMAND_FN(Repl) {
  scm::SchemeJit jit{};
  if (!opts.prelude.empty()) {
    if (!fs::exists(opts.prelude))
      throw DjemeError(std::format("no such prelude file exists: {}", opts.prelude));

    jit.LoadPrelude(ReadFile(opts.prelude));
  }

  std::cout << "djeme v" << DJEME_VERSION << " REPL (ctrl+d to exit)\n";

  std::string line{};
  std::string buffer{};
  while (true) {
    std::cout << (buffer.empty() ? "djeme> " : "  ...> ") << std::flush;
    if (!std::getline(std::cin, line)) {
      std::cout << "\n";
      break;
    }

    buffer += line + "\n";
    if (!HasBalancedParens(buffer))
      continue;

    if (buffer == "exit\n" || buffer == "(exit)\n" || buffer == ",q\n" || buffer == ",exit\n")
      break;

    try {
      scm::Value result = jit.EvalSource(buffer);
      if (result != scm::Value::Void()) {
        std::cout << scm::DatumToString(jit.State(), result) << "\n";
      }
    } catch (const std::exception& e) {
      std::cerr << rang::fg::red << "error: " << rang::fg::reset << e.what() << "\n";
    }

    buffer.clear();
  }
}

#undef COMMAND_FN

int main(int argc, char** argv) {
  CliOptions opts{};
  if (!ParseCliOptions(opts, argc, argv))
    return EXIT_FAILURE;

  if (opts.is_version)
    return RunVersion(opts);
  else if (opts.is_info)
    return RunInfo(opts);
  else if (opts.is_build)
    return RunBuild(opts);
  else if (opts.is_eval)
    return RunEval(opts);
  else if (opts.is_repl)
    return RunRepl(opts);
  else if (opts.is_test)
    return RunTest(opts);

  return EXIT_SUCCESS;
}
