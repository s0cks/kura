find_package(zstd CONFIG REQUIRED)

set(Python3_FIND_VIRTUALENV FIRST)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
file(GLOB
  RULE_FILES
  CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/rules/*.scm")
set(PACKED_RULES_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/packed_rules.cc")

add_custom_command(
  OUTPUT "${PACKED_RULES_SOURCE}"
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_SOURCE_DIR}/scripts/pack_rules.py"
          "-r"
          "${CMAKE_CURRENT_SOURCE_DIR}/rules/"
          "-p"
          "${CMAKE_CURRENT_SOURCE_DIR}/prelude.scm"
          "-o"
          "${PACKED_RULES_SOURCE}"
  DEPENDS ${DJOT_FILES} "${CMAKE_SOURCE_DIR}/scripts/pack_rules.py"
  COMMENT "Packing and Zstd-compressing linter rules"
  VERBATIM
)
add_custom_target(kura-linter-rules
  DEPENDS "${PACKED_RULES_SOURCE}")

add_library(kura-linter STATIC
  linter.cc
  "${PACKED_RULES_SOURCE}")
target_link_libraries(kura-linter
  PUBLIC kura-syntax
         kura-scheme
         zstd::libzstd)
add_dependencies(kura-linter kura-linter-rules)
