find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(kura-cst-tests
  test_lexer.cc
  test_parser.cc
  test_v1_syntax.cc
  test_recovery.cc
  test_robustness.cc)
target_compile_definitions(kura-cst-tests
  PRIVATE KURA_GRAMMAR_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../grammar")
target_link_libraries(kura-cst-tests
  PRIVATE kura-cst
          GTest::gtest_main)
gtest_discover_tests(kura-cst-tests
  DISCOVERY_MODE PRE_TEST)

# A small command line front end for poking at the parser by hand, and for tests/grammar/run_tests.py.
add_executable(kura-cst-dump dump.cc)
target_link_libraries(kura-cst-dump PRIVATE kura-cst)
