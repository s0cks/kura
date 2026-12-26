find_package(GTest REQUIRED)
include(GoogleTest)

macro(add_kuratest name sources)
  add_executable(test-${name}
    ${sources})
  target_link_libraries(test-${name}
    PRIVATE GTest::gtest_main)
  gtest_discover_tests(test-${name}
    DISCOVERY_MODE PRE_TEST)
endmacro()

add_subdirectory(diagnostic)
add_subdirectory(build-tags)

add_library(kura-compiler STATIC)
add_subdirectory(frontend)
add_subdirectory(backend)
add_subdirectory(dom)

find_package(PNG REQUIRED)
find_package(JPEG REQUIRED)

target_link_libraries(kura-compiler
  PUBLIC kurart
         PNG::PNG
         JPEG::JPEG
         kura-tracing
         djot)
