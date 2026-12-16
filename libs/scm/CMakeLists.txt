find_package(jansson CONFIG REQUIRED)
find_package(argparse CONFIG REQUIRED)
find_package(re2 CONFIG REQUIRED)

add_library(kura-scheme STATIC)
target_include_directories(kura-scheme
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
         ${LLVM_INCLUDE_DIRS}
         ${CLANG_INCLUDE_DIRS})
target_link_libraries(kura-scheme
  PUBLIC kura-cst
         kura-diagnostics
         LLVM
         clang-cpp
         re2::re2
         jansson::jansson
         djot)
target_compile_definitions(kura-scheme
  PUBLIC ${LLVM_DEFINITIONS})

add_subdirectory(src)
add_subdirectory(benchmarks)
add_subdirectory(tests)

add_executable(kura-scmc
  main.cc
  cmd.cc
  cmd_build.cc
  cmd_doc.cc
  cmd_eval.cc
  cmd_info.cc
  cmd_repl.cc
  cmd_run.cc
  cmd_test.cc
  cmd_version.cc)

target_link_libraries(kura-scmc
  PRIVATE kura-scheme
          argparse::argparse)
target_compile_features(kura-scmc
  PRIVATE cxx_std_26)
target_compile_options(kura-scmc
  PRIVATE "--embed-dir=${CMAKE_CURRENT_SOURCE_DIR}/scm")
