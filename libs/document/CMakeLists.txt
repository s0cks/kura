add_library(document)
target_include_directories(document
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
add_subdirectory(src)
