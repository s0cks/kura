#include <filesystem>
#include <fstream>
#include <llvm/Config/llvm-config.h>
#include <llvm/ExecutionEngine/Orc/Core.h>
#include <llvm/ExecutionEngine/Orc/Mangling.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Linker/Linker.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/CodeGen.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Target/TargetOptions.h>
#include <llvm/TargetParser/Host.h>

#include "scheme.h"

namespace scm {
namespace fs = std::filesystem;

static inline auto ReadFile(const fs::path& p) -> std::string {
  std::ifstream in(p);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

SchemeJit::SchemeJit() {
  llvm::InitializeNativeTarget();
  llvm::InitializeNativeTargetAsmPrinter();

  auto jit_or_err = llvm::orc::LLJITBuilder().create();
  if (!jit_or_err)
    throw std::runtime_error("failed to initialize LLJIT: " + llvm::toString(jit_or_err.takeError()));
  jit_ = std::move(*jit_or_err);

  auto& main_jd = jit_->getMainJITDylib();
  auto dlsg = llvm::orc::DynamicLibrarySearchGenerator::GetForCurrentProcess(jit_->getDataLayout().getGlobalPrefix());
  if (!dlsg)
    throw std::runtime_error("failed to create symbol generator: " + llvm::toString(dlsg.takeError()));
  main_jd.addGenerator(std::move(*dlsg));

  llvm::orc::MangleAndInterner mangle(jit_->getExecutionSession(), jit_->getDataLayout());

  llvm::orc::SymbolMap rt_symbols;
  auto add_sym = [&](const char* name, auto* fn_ptr) {
    rt_symbols[mangle(name)] = {
        llvm::orc::ExecutorAddr::fromPtr(fn_ptr),
        llvm::JITSymbolFlags::Exported,
    };
  };

  add_sym("djeme_rt_make_closure", &djeme_rt_make_closure);
  add_sym("djeme_rt_call", &djeme_rt_call);
  add_sym("djeme_rt_tail_call", &djeme_rt_tail_call);
  add_sym("djeme_rt_call_global", &djeme_rt_call_global);
  add_sym("djeme_rt_tail_buffer", &djeme_rt_tail_buffer);
  add_sym("djeme_rt_cons", &djeme_rt_cons);
  add_sym("djeme_rt_make_rest", &djeme_rt_make_rest);
  add_sym("djeme_rt_arity_error", &djeme_rt_arity_error);
  add_sym("djeme_rt_closure_patch", &djeme_rt_closure_patch);
  add_sym("djeme_rt_global_get", &djeme_rt_global_get);
  add_sym("djeme_rt_global_set", &djeme_rt_global_set);
  if (auto err = main_jd.define(llvm::orc::absoluteSymbols(std::move(rt_symbols))))
    throw std::runtime_error("failed to register runtime symbols: " + llvm::toString(std::move(err)));
}

auto SchemeJit::EvalSource(const std::string_view rhs) -> scm::Value {
  std::vector<scm::Value> forms;
  scm::Reader reader(state_, rhs);
  while (true) {
    scm::Value form = reader.Read();
    if (form.IsEof())
      break;

    forms.push_back(form);
  }

  if (forms.empty())
    return scm::Value::Void();

  const std::string prefix = std::format("__djeme_eval_{}", eval_counter_++);
  scm::ClosureConverter cc(state_);
  scm::CoreProgram program = cc.CompileTopLevel(forms, prefix + "_init");

  auto lctx = std::make_unique<llvm::LLVMContext>();
  auto mod = std::make_unique<llvm::Module>(prefix, *lctx);
  mod->setDataLayout(jit_->getDataLayout());

  scm::SchemeLlvmEmitter emitter(state_, *lctx, *mod, prefix);
  emitter.EmitProgram(program);

  if (auto err = jit_->addIRModule(llvm::orc::ThreadSafeModule(std::move(mod), std::move(lctx))))
    throw std::runtime_error(llvm::toString(std::move(err)));

  auto unit_sym = jit_->lookup(prefix + "_unit");
  if (!unit_sym)
    throw std::runtime_error("JIT symbol lookup failed: " + llvm::toString(unit_sym.takeError()));

  auto* unit = unit_sym->toPtr<scm::CompiledUnit*>();
  return state_.LoadUnit(*unit);
}

void SchemeJit::LoadPrelude(const std::string_view prelude_path) {
  if (prelude_path.empty())
    return;

  if (!fs::exists(prelude_path))
    throw std::runtime_error(std::format("no such prelude file: {}", prelude_path));

  EvalSource(ReadFile(prelude_path));
}
}  // namespace scm
