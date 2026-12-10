find_package(jansson CONFIG REQUIRED)
find_package(libuv CONFIG REQUIRED)
find_package(RPP CONFIG REQUIRED)

add_library(kura-mcp-server STATIC
  server.cc
  tools.cc
  cache_scope.cc
  content.cc
  result_type.cc
  resources.cc
  capabilities.cc
  collection.cc
  prompts.cc
  page.cc
  cursor.cc
  rx.cc)
target_link_libraries(kura-mcp-server
  PUBLIC jansson::jansson
         $<IF:$<TARGET_EXISTS:libuv::uv_a>,libuv::uv_a,libuv::uv>
         kura-jsonrpc
         kura-explain
         kura-syntax
         djot
         RPP::rpp)
target_compile_features(kura-mcp-server
  PRIVATE cxx_std_26)
target_compile_options(kura-mcp-server
  PRIVATE "--embed-dir=${CMAKE_CURRENT_SOURCE_DIR}/tools")
add_subdirectory(tools)
