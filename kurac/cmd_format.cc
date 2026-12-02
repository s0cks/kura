#include <fstream>
#include <rang.hpp>

#include "cmd.h"
#include "editorconfig_wrapper.h"
#include "formatter/config.h"
#include "formatter/formatter.h"
#include "util/pretty_stream.h"

namespace {
static inline auto Slurp(const std::string& filename) -> std::optional<std::string> {
  std::ifstream file(filename, std::ios::in | std::ios::binary);
  if (!file.is_open())
    return std::nullopt;

  return {std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>())};
}

static inline auto ParseSyntaxTreeFromFile(const std::string& filename) -> std::unique_ptr<kura::syntax::SyntaxTree> {
  const auto contents = Slurp(filename);
  if (!contents)
    return nullptr;
  return kura::syntax::ParseText(filename, *contents);
}
}  // namespace

namespace kura::cmd {
COMMAND_ARGS(Format) {
  cmd.add_description("Format a file");
  RegisterCommonArgs(cmd, opts);
#ifdef KURA_HAS_EDITORCONFIG
  RegisterEditorconfigArgs(cmd, opts);
#endif  // KURA_HAS_EDITORCONFIG
}

COMMAND_FN(Format) {
  fmt::Config config{};

#ifdef KURA_HAS_EDITORCONFIG
  if (opts.editorconfig) {
    try {
      // TODO(@s0cks):
      //  charset = utf-8
      //  end_of_line = lf
      //  insert_final_newline = true

      auto props = ::kura::parse_editorconfig("explain.kui");
      if (auto it = props.find("indent_size"); it != props.end()) {
        long long parsed_indent = 0;
        const auto& val = it->second;
        auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), parsed_indent);
        if (ec == std::errc{} && ptr == val.data() + val.size() && parsed_indent >= 0)
          config.indent_size = static_cast<decltype(config.indent_size)>(parsed_indent);
      }

      if (const auto it = props.find("indent_style"); it != props.end()) {
        const auto& val = it->second;
        if (const auto indent_style = fmt::ParseIndentStyle(val))
          config.indent_style = (*indent_style);
      }
    } catch (const std::exception& e) {
      std::cerr << e.what() << '\n';
      return 1;
    }
  }
#endif  // KURA_HAS_EDITORCONFIG

  fmt::ParseConfig(config);
  const auto tree = ParseSyntaxTreeFromFile(opts.filename);
  if (!tree || !tree->IsValid()) {
    std::cerr << "\n";
    std::cerr << "  ";
    std::cerr << rang::style::bold << rang::fg::red << nf::kError << " error: " << rang::style::reset
              << rang::fg::reset;
    std::cerr << "failed to parse `" << opts.filename << "`\n";
    std::cerr << std::endl;
    // TODO(@s0cks): dump error
    return EXIT_FAILURE;
  }

  fmt::Formatter::Format(std::cout, (*tree), std::move(config));
  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
