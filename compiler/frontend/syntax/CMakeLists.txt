find_package(argparse CONFIG REQUIRED)

set(Python3_FIND_VIRTUALENV FIRST)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(EXPLAIN_DATA_DIR "${CMAKE_SOURCE_DIR}/explain/data")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
file(GLOB DJOT_FILES CONFIGURE_DEPENDS "${EXPLAIN_DATA_DIR}/*.dj")
set(DIAGNOSTIC_CODES_SOURCE
  "${CMAKE_CURRENT_BINARY_DIR}/compiler/frontend/syntax/diagnostic_codes.h")

add_custom_command(
  OUTPUT "${DIAGNOSTIC_CODES_SOURCE}"
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_SOURCE_DIR}/scripts/gen_diagnostic_codes.py"
          "-i"
          "${EXPLAIN_DATA_DIR}"
          "-o"
          "${DIAGNOSTIC_CODES_SOURCE}"
  DEPENDS ${DJOT_FILES} "${CMAKE_SOURCE_DIR}/scripts/gen_diagnostic_codes.py"
  COMMENT "Generate diagnostic_codes.h"
  VERBATIM
)
add_custom_target(kura-diagnostic-codes
  DEPENDS "${DIAGNOSTIC_CODES_SOURCE}")

add_library(kura-syntax STATIC
  ast.cc
  ast_printer.cc
  diagnostic.cc
  lexer.cc
  parser.cc
  todo_rule.cc)
target_link_libraries(kura-syntax
  PUBLIC kura-heap
         rang::rang)
target_include_directories(kura-syntax
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..
         ${CMAKE_CURRENT_BINARY_DIR})
target_compile_features(kura-syntax
  PUBLIC cxx_std_23)
set_target_properties(kura-syntax PROPERTIES
  POSITION_INDEPENDENT_CODE ON)
add_dependencies(kura-syntax kura-diagnostic-codes)
