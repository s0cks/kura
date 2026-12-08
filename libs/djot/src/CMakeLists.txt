target_sources(djot
  PRIVATE sax_parser.cc
          dom_parser.cc
          to_markdown.cc
          to_html.cc
          to_typst.cc
          to_djot.cc)
