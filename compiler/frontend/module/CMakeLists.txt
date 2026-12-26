add_library(kura-module STATIC
  module.cc
  mount.cc)
target_link_libraries(kura-module
  PUBLIC kura-cst
         kura-build-tags)
target_include_directories(kura-module
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(kura-module
  PUBLIC cxx_std_23)
set_target_properties(kura-module PROPERTIES
  POSITION_INDEPENDENT_CODE ON)

target_link_libraries(kura-compiler
  PUBLIC kura-module)
