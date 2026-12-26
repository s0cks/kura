find_package(Freetype REQUIRED)
pkg_check_modules(HARFBUZZ REQUIRED IMPORTED_TARGET harfbuzz)
pkg_check_modules(FONTCONFIG IMPORTED_TARGET fontconfig)

add_library(kura-text STATIC)
set_target_properties(kura-text PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(kura-text
  PUBLIC Freetype::Freetype
         PkgConfig::HARFBUZZ
  PRIVATE kura-tracing)
add_subdirectory(include)
add_subdirectory(src)

if(FONTCONFIG_FOUND)
  message(STATUS "kura-text: finding system fonts with fontconfig")
  target_link_libraries(kura-text PRIVATE PkgConfig::FONTCONFIG)
  target_compile_definitions(kura-text PRIVATE KURA_TEXT_HAS_FONTCONFIG=1)
else()
  message(STATUS "kura-text: fontconfig not found")
endif()

if(KURA_BUILD_BENCHMARKS)
  add_subdirectory(benchmark)
endif()

if(KURA_BUILD_TESTS)
  add_subdirectory(test)
endif()
