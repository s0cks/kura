find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(test-scheme
  test_scheme.cc)
target_link_libraries(test-scheme
  PRIVATE kura-scheme
          GTest::gtest_main)
gtest_discover_tests(test-scheme
  DISCOVERY_MODE PRE_TEST)

add_executable(test-scheme-compiler
  test_compiler.cc)
target_link_libraries(test-scheme-compiler
  PRIVATE kura-scheme
          GTest::gtest_main)
gtest_discover_tests(test-scheme-compiler
  DISCOVERY_MODE PRE_TEST)
