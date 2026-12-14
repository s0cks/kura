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
