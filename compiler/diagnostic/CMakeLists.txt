set(Python3_FIND_VIRTUALENV FIRST)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(EXPLAIN_DATA_DIR "${CMAKE_SOURCE_DIR}/explain/data")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
file(GLOB DJOT_FILES CONFIGURE_DEPENDS "${EXPLAIN_DATA_DIR}/*.dj")
set(DIAGNOSTIC_CODES_SOURCE
  "${CMAKE_CURRENT_BINARY_DIR}/diagnostic_codes.h")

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

add_library(kura-diagnostics STATIC
  diagnostic.cc
  diagnostic_code.cc
  renderer.cc
  severity.cc
  suppression.cc)
target_link_libraries(kura-diagnostics
  PUBLIC rang::rang)
add_dependencies(kura-diagnostics kura-diagnostic-codes)
