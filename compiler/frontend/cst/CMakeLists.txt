add_library(kura-cst STATIC
  cst.cc
  cst_printer.cc
  lexer.cc
  parser.cc
  macro.cc
  macro_expander.cc
  tree_builder.cc)
target_link_libraries(kura-cst
  PUBLIC kura-heap
         kura-diagnostics
         rang::rang)
target_include_directories(kura-cst
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..
         ${CMAKE_CURRENT_BINARY_DIR})
target_compile_features(kura-cst
  PUBLIC cxx_std_23)
set_target_properties(kura-cst PROPERTIES
  POSITION_INDEPENDENT_CODE ON)

target_link_libraries(kura-compiler PUBLIC kura-cst)
