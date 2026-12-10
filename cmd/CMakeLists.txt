target_sources(kurac
  PRIVATE cmd_bench.cc
          cmd_build.cc
          cmd_check.cc
          cmd_doc.cc
          cmd_explain.cc
          cmd_format.cc
          cmd_info.cc
          cmd_lint.cc
          cmd_run.cc
          cmd_test.cc
          cmd_version.cc
          cmd_mcp.cc
          cmd_complete.cc
          cmd_completion.cc)
set_source_files_properties(cmd_completion.cc PROPERTIES
  OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/completion.zsh;${CMAKE_CURRENT_SOURCE_DIR}/completion.sh;${CMAKE_CURRENT_SOURCE_DIR}/completion.fish")
