add_library(kura-build-tags STATIC)
target_link_libraries(kura-build-tags
  PUBLIC LLVM
         kura-diagnostics)
target_include_directories(kura-build-tags
  PUBLIC ${LLVM_INCLUDE_DIRS})
target_compile_definitions(kura-build-tags
  PUBLIC ${LLVM_DEFINITIONS})
add_subdirectory(include)
add_subdirectory(src)

if(KURA_BUILD_BENCHMARKS)
  add_subdirectory(benchmark)
endif()

if(KURA_BUILD_TESTS)
  add_subdirectory(test)
endif()
