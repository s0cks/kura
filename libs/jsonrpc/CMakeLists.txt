find_package(jansson CONFIG REQUIRED)
find_package(libuv CONFIG REQUIRED)

add_library(kura-jsonrpc STATIC)
target_link_libraries(kura-jsonrpc
  PUBLIC jansson::jansson
         $<IF:$<TARGET_EXISTS:libuv::uv_a>,libuv::uv_a,libuv::uv>)
target_include_directories(kura-jsonrpc
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

add_subdirectory(src)
