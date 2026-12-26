target_sources(djot
  PRIVATE sax_parser.cc
          dom_parser.cc
          to_markdown.cc
          to_html.cc
          to_typst.cc
          to_djot.cc)

add_executable(djot-lint linter.cc)
target_link_libraries(djot-lint
  PRIVATE djot)

add_executable(djot-fmt formatter.cc)
target_link_libraries(djot-fmt
  PRIVATE djot)
