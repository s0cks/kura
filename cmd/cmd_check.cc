#include <cstdlib>

#include "cmd/cmd.h"
#include "compiler/backend/cow.h"
#include "compiler/backend/escape_analysis.h"
#include "compiler/backend/ir_printer.h"
#include "compiler/backend/purity_analysis.h"
#include "compiler/backend/type_analysis.h"
#include "runtime/module.h"

namespace kura::cmd {
COMMAND_ARGS(check) {
  cmd.add_description("Parse, type-check, and analyze a Kura file without codegen");
  RegisterCommonArgs(cmd, opts);
  cmd.add_argument("--dump-ir").help("Print Kura SSA IR after analysis passes").flag().store_into(opts.dump_ir);
}

COMMAND_FN(check) {
  std::cerr << "check is not implemented" << std::endl;
  return EXIT_FAILURE;

  // TODO(@s0cks):
  // std::vector<std::string> errors{};
  // Module* m = nullptr;
  // const auto graph =
  //     FlowGraphBuilder::BuildModuleGraph(m, &errors, opts.dump_dom ? &std::cout : nullptr, TraceOptionsFor(opts));
  // if (!graph || !TypeAnalysis::Run(m, graph, &errors) || !PurityAnalysis::Run(m, graph, &errors)) {
  //   for (const auto& err : errors)
  //     std::cerr << "error: " << err << '\n';
  //   return false;
  // }
  // for (FlowGraph* fg : graph->GetGraphs())
  //   RunPass<CopyOnWriteOptimizer>(fg);
  // EscapeAnalysis::Run(graph);
  // for (FlowGraph* fg : graph->GetGraphs()) {
  //   if (fg != graph->GetInit())
  //     fg->InsertARC();
  // }
  // if (opts.dump_ir)
  //   IRPrinter::Print(std::cout, graph, 0);
  // return EXIT_SUCCESS;
}
}  // namespace kura::cmd
