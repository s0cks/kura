# The prelude and every rule are compiled ahead of time by kura-scmc into one
# object file (`kura_lint_rules_unit`, a scm::CompiledUnit) that is linked
# straight into kura-linter. Nothing is parsed or interpreted at runtime.
file(
  GLOB
  RULE_FILES
  CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/rules/*.scm")
list(SORT RULE_FILES)

set(PRELUDE_FILE "${CMAKE_CURRENT_SOURCE_DIR}/prelude.scm")
set(COMPILED_RULES_OBJECT
    "${CMAKE_CURRENT_BINARY_DIR}/kura_lint_rules${CMAKE_CXX_OUTPUT_EXTENSION}")

add_custom_command(
  OUTPUT "${COMPILED_RULES_OBJECT}"
  COMMAND kura-scmc "build" "--prefix" "kura_lint_rules" "--prelude" "${PRELUDE_FILE}" "${COMPILED_RULES_OBJECT}" ${RULE_FILES}
  DEPENDS kura-scmc "${PRELUDE_FILE}" ${RULE_FILES}
  COMMENT "Compiling linter rules (kura-scmc)"
  VERBATIM
)
set_source_files_properties("${COMPILED_RULES_OBJECT}"
  PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

add_library(kura-linter STATIC
  linter.cc
  "${COMPILED_RULES_OBJECT}")
target_link_libraries(kura-linter
  PUBLIC kura-cst
         kura-diagnostics
         kura-scheme)
