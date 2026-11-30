find_package(Git QUIET)
if(GIT_FOUND)
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" describe --always --dirty --broken
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    OUTPUT_VARIABLE KURA_GIT_REV
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" rev-parse --abbrev-ref HEAD
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    OUTPUT_VARIABLE KURA_GIT_BRANCH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
endif()

file(GLOB_RECURSE _kura_schema_files CONFIGURE_DEPENDS
  "${CMAKE_SOURCE_DIR}/*.ebnf")
list(SORT _kura_schema_files)

set(_kura_combined_hash "")
foreach(_file IN LISTS _kura_schema_files)
  if(EXISTS "${_file}")
    file(SHA256 "${_file}" _file_hash)
    string(APPEND _kura_combined_hash "${_file_hash}")
  endif()
endforeach()

if(_kura_combined_hash)
  string(SHA256 KURA_SCHEMA_SHA256 "${_kura_combined_hash}")
  string(SUBSTRING "${KURA_SCHEMA_SHA256}" 0 12 KURA_SCHEMA_SHORT_HASH)
else()
  set(KURA_SCHEMA_SHORT_HASH "none")
endif()

if(NOT KURA_GIT_REV)
  set(KURA_GIT_REV "unknown")
endif()
if(NOT KURA_GIT_BRANCH)
  set(KURA_GIT_BRANCH "unknown")
endif()

string(TIMESTAMP KURA_BUILD_TIMESTAMP "%Y-%m-%dT%H:%M:%SZ" UTC)

set(KURA_CXX_COMPILER "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
set(KURA_TARGET_SYSTEM "${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
set(KURA_BUILD_TYPE "${CMAKE_BUILD_TYPE}")

if(DEFINED LLVM_PACKAGE_VERSION)
  set(KURA_LLVM_VERSION "${LLVM_PACKAGE_VERSION}")
elseif(DEFINED LLVM_VERSION_STRING)
  set(KURA_LLVM_VERSION "${LLVM_VERSION_STRING}")
else()
  set(KURA_LLVM_VERSION "none")
endif()

if(LLVM_ENABLE_ASSERTIONS)
  set(KURA_LLVM_ASSERTIONS 1)
else()
  set(KURA_LLVM_ASSERTIONS 0)
endif()

if(EXISTS "${CMAKE_SOURCE_DIR}/.git/HEAD")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/.git/HEAD"
  )
endif()

configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/build_info.h.in"
  "${CMAKE_CURRENT_BINARY_DIR}/info/build_info.h"
  @ONLY
)

add_library(kura-build-info STATIC
  build_info.cc)
target_include_directories(kura-build-info
  PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")
