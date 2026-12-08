find_package(jansson CONFIG REQUIRED)
find_package(libuv CONFIG REQUIRED)

add_library(kura-mcp-server STATIC
  server.cc
  tools.cc)
target_link_libraries(kura-mcp-server
  PUBLIC jansson::jansson
         $<IF:$<TARGET_EXISTS:libuv::uv_a>,libuv::uv_a,libuv::uv>
         kura-jsonrpc)
