add_library(kura-expr
  STATIC benchmark_builder.cc
         builtins.cc
         call_specializer.cc
         concept.cc
         concept_resolver.cc
         constant_folder.cc
         expr.cc
         expr_bbcode_expander.cc
         expr_builder.cc
         expr_builder_control.cc
         expr_builder_pipe.cc
         expr_builder_destructure.cc
         expr_builder_ui.cc
         expr_builder_stream.cc
         locals_scope.cc
         module_builder.cc
         type_refiner.cc
         expr_printer.cc
         ghost.cc
         law_sample_gen.cc
         set_rule_tracker.cc
         test_builder.cc
         unused_tracker.cc
         witness_eval.cc)
target_link_libraries(kura-expr
  PUBLIC kura-diagnostics
         kura-module)
target_link_libraries(kura-compiler PUBLIC kura-expr)
