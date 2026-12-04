find_package(GTest REQUIRED)
include(GoogleTest)

# Messages between a UI and its host: a Program, run with the headless renderer
add_executable(kura-session-tests
  test_session.cc
  test_builtin_messages.cc
  test_scroll.cc
  test_paint.cc
  test_tooltip.cc
  test_input.cc
  test_text_edit.cc
  test_heap_wiring.cc
  test_view.cc
  test_modules.cc
  environment.cc)
target_compile_definitions(kura-session-tests
  PRIVATE KURA_EXAMPLES_DIR="${PROJECT_SOURCE_DIR}/examples"
          KURA_SESSION_PROGRAMS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/programs")
target_link_libraries(kura-session-tests
  PRIVATE kura-compiler
          kura-renderer-headless
          GTest::gtest_main)
gtest_discover_tests(kura-session-tests
  DISCOVERY_MODE PRE_TEST)
