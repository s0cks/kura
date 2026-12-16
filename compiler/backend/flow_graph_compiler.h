#ifndef KURA_FLOW_GRAPH_COMPILER_H
#define KURA_FLOW_GRAPH_COMPILER_H

#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <string>
#include <vector>

#include "compiler/backend/flow_graph.h"
#include "runtime/module.h"

namespace kura {
class FlowGraphCompiler {
 private:
  std::unique_ptr<llvm::LLVMContext>& context_;
  std::unique_ptr<llvm::Module>& module_;
  bool optimize_;
  bool emit_main_;

 public:
  explicit FlowGraphCompiler(std::unique_ptr<llvm::LLVMContext>& ctx, std::unique_ptr<llvm::Module>& module,
                             bool optimize = true, bool emit_main = false) :
    context_(ctx),
    module_(module),
    optimize_(optimize),
    emit_main_(emit_main) {}
  ~FlowGraphCompiler() = default;

  auto Compile(Module* m, ModuleGraph* graphs, std::vector<std::string>& errors) -> bool;
};
}  // namespace kura

#endif  // KURA_FLOW_GRAPH_COMPILER_H
