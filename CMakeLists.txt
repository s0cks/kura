cmake_minimum_required(VERSION 3.29)

find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
  message(STATUS "compiling using ccache")
  set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
  set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
endif()

project(kura
  VERSION 0.0.1
  HOMEPAGE_URL https://github.com/s0cks/kura
  LANGUAGES CXX C)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

add_compile_definitions(TRACY_ENABLE)

if(CMAKE_BUILD_TYPE MATCHES "^[Dd]ebug")
  add_compile_definitions(KURA_DEBUG)
  add_compile_definitions(_NDEBUG)
endif()

find_package(PkgConfig REQUIRED)
find_package(rang CONFIG REQUIRED)

find_package(glm CONFIG REQUIRED)
pkg_check_modules(XXHASH REQUIRED IMPORTED_TARGET libxxhash)
pkg_check_modules(EDITORCONFIG REQUIRED IMPORTED_TARGET editorconfig)
include(clang)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

include(FetchContent)

option(KURA_ADD_TRACING_SUPPORT "" ON)
if(KURA_ADD_TRACING_SUPPORT)
  find_package(Tracy CONFIG REQUIRED)
endif()

include_directories("${CMAKE_CURRENT_SOURCE_DIR}")
add_subdirectory(util)
add_subdirectory(libs)
add_subdirectory(tracing)
add_subdirectory(heap)
add_subdirectory(runtime)
add_subdirectory(layout)
add_subdirectory(text)
add_subdirectory(compiler)
add_subdirectory(cli)
add_subdirectory(linter)
add_subdirectory(formatter)
add_subdirectory(explain)
add_subdirectory(info)
add_subdirectory(mcp)

add_subdirectory(renderer)

add_subdirectory(kurac)

option(KURA_BUILD_DEBUGGER "Build debugger (needs GTK4, EGL and epoxy)" OFF)
if(KURA_BUILD_DEBUGGER)
  add_subdirectory(debugger)
endif()

option(KURA_BUILD_LSP "Build lsp (needs libuv)" ON)
if(KURA_BUILD_LSP)
  add_subdirectory(lsp)
endif()

option(KURA_BUILD_BENCHMARKS "Build benchmarks" ON)
if(KURA_BUILD_BENCHMARKS)
  add_subdirectory(benchmarks)
endif()

option(KURA_BUILD_TESTS "Build the unit tests (run them with ctest)" ON)
if(KURA_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

# The standard library: point KURA_STD at <prefix>/share/kura/std (see std/README.md).
install(DIRECTORY std/ DESTINATION share/kura/std
        FILES_MATCHING PATTERN "*.kui" PATTERN "README.md")
