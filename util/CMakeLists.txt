pkg_check_modules(EDITORCONFIG QUIET IMPORTED_TARGET editorconfig)

add_library(kura-util STATIC
  pretty_stream.cc
  depfile_generator.cc
  case.cc)
target_link_libraries(kura-util
  PUBLIC rang::rang)

if(EDITORCONFIG_FOUND)
  message(STATUS "building with editorconfig support")
  target_compile_definitions(kura-util
    PUBLIC KURA_HAS_EDITORCONFIG)
  target_link_libraries(kura-util
    PRIVATE PkgConfig::EDITORCONFIG)
  target_sources(kura-util
    PRIVATE editorconfig_wrapper.cc)
else()
  message(STATUS "editorconfig not found")
endif()
