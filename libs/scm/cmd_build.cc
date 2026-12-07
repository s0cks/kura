#include "cmd.h"

namespace scm {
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
}  // namespace scm
