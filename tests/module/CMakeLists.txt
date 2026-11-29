find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(kura-module-tests
  test_module.cc
  test_mount.cc)
target_link_libraries(kura-module-tests
  PRIVATE kura-module
          GTest::gtest_main)
target_compile_definitions(kura-module-tests
  PRIVATE KURA_STD_DIR="${PROJECT_SOURCE_DIR}/std")
gtest_discover_tests(kura-module-tests
  DISCOVERY_MODE PRE_TEST)
