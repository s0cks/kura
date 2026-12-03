
#include <filesystem>
#include <fstream>
#include <iostream>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/PassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/TargetSelect.h>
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

  // Replace lines 26-41 with:
  llvm::Triple triple(llvm::sys::getDefaultTargetTriple());
  mod.setTargetTriple(triple);

  std::string lookup_err;
  const llvm::Target* target = llvm::TargetRegistry::lookupTarget(triple, lookup_err);
  if (!target) {
    err_out = lookup_err;
    return false;
  }

  llvm::TargetOptions opt;
  auto tm =
      std::unique_ptr<llvm::TargetMachine>(target->createTargetMachine(triple, "generic", "", opt, llvm::Reloc::PIC_));

  mod.setDataLayout(tm->createDataLayout());

  mod.print(llvm::errs(), nullptr);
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
  if (argc < 4) {
    std::cerr << "usage: kura-scmc <output.o> <prelude.scm> <rule1.scm> [rule2.scm ...]\n";
    return 1;
  }

  const std::string out_obj = argv[1];
  scm::SchemeState state{};

  std::vector<scm::Value> all_forms;
  for (int i = 2; i < argc; ++i) {
    std::string src = ReadFile(argv[i]);
    scm::Reader reader(state, src);
    while (true) {
      scm::Value form = reader.Read();
      if (form.IsEof())
        break;
      all_forms.push_back(form);
    }
  }

  scm::ClosureConverter cc(state);
  auto hoisted = cc.CompileTopLevel(all_forms, "kura_lint_rules_init");

  auto lctx = std::make_unique<llvm::LLVMContext>();
  auto mod = std::make_unique<llvm::Module>("kura_lint_rules", *lctx);

  scm::SchemeLlvmEmitter emitter(state, *lctx, *mod);
  emitter.EmitAll(hoisted);

  std::string err;
  if (!EmitRulesObjectFile(*mod, out_obj, err)) {
    std::cerr << "kura-scmc error: " << err << "\n";
    return 1;
  }

  return 0;
}
