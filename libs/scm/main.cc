
#include <filesystem>
#include <fstream>
#include <iostream>
#include <llvm/Config/llvm-config.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/PassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Target/TargetOptions.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>
#include <sstream>
#include <vector>

#include "scheme.h"

namespace fs = std::filesystem;

auto EmitRulesObjectFile(llvm::Module& mod, const std::string& output_obj_path, std::string& err_out) -> bool {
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

static auto ReadFile(const fs::path& p) -> std::string {
  std::ifstream in(p);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

int main(int argc, char** argv) {
  // usage: kura-scmc [--ir <file.ll>] [--prefix <name>] <output.o> <input.scm>...
  std::string ir_path;
  std::string prefix = "kura_lint_rules";
  std::vector<std::string> positional;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--ir" && i + 1 < argc) {
      ir_path = argv[++i];
    } else if (arg == "--prefix" && i + 1 < argc) {
      prefix = argv[++i];
    } else {
      positional.push_back(arg);
    }
  }

  if (positional.size() < 2) {
    std::cerr << "usage: kura-scmc [--ir <file.ll>] [--prefix <name>] <output.o> <input.scm> [input.scm ...]\n"
              << "  emits <prefix>_unit (a scm::CompiledUnit) for SchemeState::LoadUnit()\n";
    return 1;
  }

  const std::string out_obj = positional[0];
  scm::SchemeState state{};

  std::vector<scm::Value> all_forms;
  for (size_t i = 1; i < positional.size(); ++i) {
    if (!fs::exists(positional[i])) {
      std::cerr << "kura-scmc error: no such file: " << positional[i] << "\n";
      return 1;
    }

    std::string src = ReadFile(positional[i]);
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
    program = cc.CompileTopLevel(all_forms, prefix + "_init");
  } catch (const scm::ConvertError& e) {
    std::cerr << "kura-scmc error: " << e.what() << "\n";
    return 1;
  }

  auto lctx = std::make_unique<llvm::LLVMContext>();
  auto mod = std::make_unique<llvm::Module>(prefix, *lctx);

  scm::SchemeLlvmEmitter emitter(state, *lctx, *mod, prefix);
  emitter.EmitProgram(program);

  if (!ir_path.empty()) {
    std::error_code ec;
    llvm::raw_fd_ostream ir(ir_path, ec, llvm::sys::fs::OF_Text);
    if (!ec)
      mod->print(ir, nullptr);
  }

  std::string err;
  if (!EmitRulesObjectFile(*mod, out_obj, err)) {
    std::cerr << "kura-scmc error: " << err << "\n";
    return 1;
  }

  return 0;
}
