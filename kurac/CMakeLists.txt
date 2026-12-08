find_package(jansson CONFIG REQUIRED)
find_package(argparse CONFIG REQUIRED)
find_package(re2 CONFIG REQUIRED)

pkg_check_modules(EDITORCONFIG QUIET IMPORTED_TARGET editorconfig)

add_executable(kurac
  main.cc
  cmd_bench.cc
  cmd_build.cc
  cmd_check.cc
  cmd_doc.cc
  cmd_explain.cc
  cmd_format.cc
  cmd_info.cc
  cmd_lint.cc
  cmd_run.cc
  cmd_test.cc
  cmd_version.cc
  cmd_mcp.cc
  cmd_complete.cc
  cmd_completion.cc)
target_include_directories(kurac
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(kurac
  PUBLIC kura-compiler
         kura-explain
         kura-util
         kura-build-info
         kura-linter
         kura-mcp-server
         re2::re2
         argparse::argparse
         jansson::jansson)
target_compile_features(kurac
  PRIVATE cxx_std_26)
target_compile_options(kurac
  PRIVATE "--embed-dir=${CMAKE_CURRENT_SOURCE_DIR}")
set_source_files_properties(cmd_completion.cc PROPERTIES
  OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/completion.zsh;${CMAKE_CURRENT_SOURCE_DIR}/completion.sh;${CMAKE_CURRENT_SOURCE_DIR}/completion.fish")

if(EDITORCONFIG_FOUND)
  message(STATUS "building with editorconfig support")
  target_compile_definitions(kurac
    PUBLIC KURA_HAS_EDITORCONFIG)
  target_link_libraries(kurac
    PRIVATE PkgConfig::EDITORCONFIG)
  target_sources(kurac
    PRIVATE editorconfig_wrapper.cc)
else()
  message(STATUS "editorconfig not found")
endif()

if(TARGET kura-renderer-headless)
  target_link_libraries(kurac
    PRIVATE kura-renderer-headless)
  target_compile_definitions(kurac
    PRIVATE KURA_HAS_HEADLESS_RENDERER)
endif()
