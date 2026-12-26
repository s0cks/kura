target_sources(kura-build-tags
  PRIVATE parser.cc
          build_tags.cc
          build_context.cc)
target_include_directories(kura-build-tags
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
