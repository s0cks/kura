target_sources(noesis
  PRIVATE cmd.cc
          cmd_info.cc
          cmd_index.cc
          cmd_version.cc)
target_include_directories(noesis
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
