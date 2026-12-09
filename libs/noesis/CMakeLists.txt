find_package(re2 CONFIG REQUIRED)
find_package(jansson CONFIG REQUIRED)
find_package(argparse CONFIG REQUIRED)

add_library(noesis-core STATIC)
target_include_directories(noesis-core
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(noesis-core
  PUBLIC jansson::jansson
         djot
         kura-syntax)
target_compile_features(noesis-core
  PRIVATE cxx_std_26)

# target_compile_options(noesis
#   PRIVATE "--embed-dir=${CMAKE_CURRENT_SOURCE_DIR}/scm")

add_subdirectory(src)

add_executable(noesis
  main.cc)
target_link_libraries(noesis
  PRIVATE noesis-core
          re2::re2
          argparse::argparse)
add_subdirectory(cmd)
