add_library(kura-expr
  STATIC expr.cc
         builtins.cc
         expr.cc
         expr_bbcode_expander.cc
         expr_bbcode_expander.cc
         expr_builder.cc
         expr_builder.cc
         expr_printer.cc
         expr_printer.cc
         ghost.cc
         test_builder.cc
         unused_tracker.cc)
target_link_libraries(kura-expr PUBLIC kura-diagnostics)
target_link_libraries(kura-compiler PUBLIC kura-expr)
