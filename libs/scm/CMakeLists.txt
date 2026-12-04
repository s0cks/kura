add_library(kura-scheme STATIC)
target_include_directories(kura-scheme
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(kura-scheme
  PUBLIC kura-syntax
         LLVM)

add_subdirectory(src)
add_subdirectory(benchmarks)
add_subdirectory(tests)

add_executable(kura-scmc
  main.cc)
target_link_libraries(kura-scmc
  PRIVATE kura-scheme)
