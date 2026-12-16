#include "compiler/backend/flow_graph_compiler.h"

#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/Support/InitLLVM.h>
#include <llvm/Support/TargetSelect.h>

#include "compiler/backend/cow.h"
#include "compiler/backend/dce.h"
#include "compiler/backend/escape_analysis.h"
#include "compiler/backend/flow_graph.h"
#include "compiler/backend/llvm_codegen.h"
#include "compiler/backend/pass.h"
#include "compiler/backend/purity_analysis.h"
#include "compiler/backend/runtime_abi.h"
#include "compiler/backend/type_analysis.h"

namespace kura {
auto FlowGraphCompiler::Compile(Module* m, ModuleGraph* graphs, std::vector<std::string>& errors) -> bool {
  if (!graphs || !TypeAnalysis::Run(m, graphs, &errors) || !PurityAnalysis::Run(m, graphs, &errors))
    return false;

  for (FlowGraph* graph : graphs->GetGraphs()) {
    if (graph->SimplifyCFG())
      graph->RebuildCFG();
    RunPass<DeadCodeElimination>(graph);
    RunPass<CopyOnWriteOptimizer>(graph);
  }

  EscapeAnalysis::Run(graphs);

  for (FlowGraph* graph : graphs->GetGraphs()) {
    if (graph == graphs->GetInit())
      continue;
    graph->InsertARC(graphs);
  }

  context_ = std::make_unique<llvm::LLVMContext>();
  std::string error;
  module_ = GenerateLLVM(*context_, m, graphs, emit_main_, &error);
  if (!module_) {
    errors.push_back(error);
    return false;
  }

  if (emit_main_) {
    if (!m->main_func_) {
      errors.push_back("no `main` function defined in root module");
      return false;
    }

    const std::string native_name = "kura.fn." + std::string(m->main_func_->GetName()->GetData());
    auto* kura_main = module_->getFunction(native_name);
    if (!kura_main) {
      errors.push_back("internal error: lowered `main` function missing from LLVM module");
      return false;
    }

    auto* i32_ty = llvm::Type::getInt32Ty(*context_);
    auto* ptr_ty = llvm::PointerType::getUnqual(*context_);
    auto* main_ty = llvm::FunctionType::get(i32_ty, {i32_ty, ptr_ty}, false);
    auto* c_main = llvm::Function::Create(main_ty, llvm::Function::ExternalLinkage, "main", *module_);

    auto* entry = llvm::BasicBlock::Create(*context_, "entry", c_main);
    llvm::IRBuilder<> ir(entry);

    if (auto* init_fn = module_->getFunction(graphs->GetInit()->GetName()))
      ir.CreateCall(init_fn);

    llvm::Value* res = ir.CreateCall(kura_main);
    if (m->main_returns_int_ && res->getType()->isIntegerTy()) {
      llvm::Value* exit_code = ir.CreateIntCast(res, i32_ty, /*isSigned=*/true);
      ir.CreateRet(exit_code);
    } else {
      ir.CreateRet(llvm::ConstantInt::get(i32_ty, 0));
    }
  }

  if (optimize_)
    OptimizeLLVM(*module_);

  return true;
}
}  // namespace kura
