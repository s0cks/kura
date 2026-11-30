#include <fstream>

#include "cmd.h"
#include "editorconfig_wrapper.h"
#include "formatter/formatter.h"

namespace {
static inline auto Slurp(const std::string& filename) -> std::optional<std::string> {
  std::ifstream file(filename, std::ios::in | std::ios::binary);
  if (!file.is_open())
    return std::nullopt;

  return {std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>())};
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
      auto props = ::kura::parse_editorconfig("explain.kui");
      if (auto it = props.find("indent_size"); it != props.end()) {
        long long parsed_indent = 0;
        const auto& val = it->second;
        auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), parsed_indent);
        if (ec == std::errc{} && ptr == val.data() + val.size() && parsed_indent >= 0)
          config.indent_size = static_cast<decltype(config.indent_size)>(parsed_indent);
      }
    } catch (const std::exception& e) {
      std::cerr << e.what() << '\n';
      return 1;
    }
  }
#endif  // KURA_HAS_EDITORCONFIG

  fmt::ParseConfig(config);

  const auto contents = Slurp(opts.filename);
  const auto tree = kura::syntax::ParseText(opts.filename, *contents);
  if (!tree) {
    std::cerr << "failed to parse syntax tree" << std::endl;
    return EXIT_FAILURE;
  }

  fmt::Formatter::Format(std::cout, (*tree), std::move(config));
  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
