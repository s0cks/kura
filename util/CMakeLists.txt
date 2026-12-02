add_library(kura-util STATIC
  pretty_stream.cc)
target_link_libraries(kura-util
  PUBLIC rang::rang)
