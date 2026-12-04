target_sources(kura-compiler
  PUBLIC builtins.cc
         expr.cc
         expr_printer.cc
         expr_builder.cc
         parser.cc
         expr_bbcode_expander.cc)
add_subdirectory(doc)
