target_sources(kura-compiler
  PUBLIC c_compile.cc
         c_header.cc
         compile_type.cc
         dom_lowering.cc
         effect_visitor.cc
         flow_graph.cc
         flow_graph_builder.cc
         escape_analysis.cc
         flow_graph_compiler.cc
         ir.cc
         gir.cc
         stub.cc
         ir_printer.cc
         jit.cc
         arc.cc
         layout_plan.cc
         llvm_codegen.cc
         program.cc
         purity_analysis.cc
         runtime_abi.cc
         runtime_events.cc
         runtime_image.cc
         runtime_input.cc
         runtime_test.cc
         runtime_tracy.cc
         runtime_benchmark.cc
         runtime_view.cc
         runtime_layout.cc
         session.cc
         runtime_coro.cc
         runtime_renderer.cc
         runtime_tooltip.cc
         type_analysis.cc
         node_visitor.cc
         value_visitor.cc)

add_kuratest(arc arc_test.cc)
target_link_libraries(test-arc PRIVATE kura-compiler)
