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


add_library(kura-compiler STATIC)
add_subdirectory(frontend/syntax)
add_subdirectory(frontend/module)
add_subdirectory(frontend)
add_subdirectory(backend)
add_subdirectory(dom)

# the pictures that an #image names are PNGs and JPEGs, read by the runtime (see runtime_image.cc)
find_package(PNG REQUIRED)
find_package(JPEG REQUIRED)

target_link_libraries(kura-compiler
  PUBLIC kurart
         PNG::PNG
         JPEG::JPEG
         kura-syntax
         kura-tracing
         kura-module
         djot)

#TODO(@s0cks): this is pretty stupid
# add_library(kura-heap-abi-check OBJECT
#   abi_check.cc)
# add_dependencies(kura-heap kura-heap-abi-check)
