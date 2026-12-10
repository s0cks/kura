#include <fstream>

#include "cmd/cmd.h"
#include "linter/linter.h"

namespace {
static inline auto Slurp(const std::string& filename) -> std::optional<std::string> {
  std::ifstream file(filename, std::ios::in | std::ios::binary);
  if (!file.is_open())
    return std::nullopt;

  return {std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>())};
}
}  // namespace

namespace kura::cmd {

COMMAND_ARGS(lint) {
  cmd.add_description("Lint a file");
  RegisterCommonArgs(cmd, opts);
#ifdef KURA_HAS_EDITORCONFIG
  RegisterEditorconfigArgs(cmd, opts);
#endif  // KURA_HAS_EDITORCONFIG
  auto& color_group = cmd.add_mutually_exclusive_group();
  // clang-format off
  color_group.add_argument("-f", "--format")
    .default_value("pretty")
    .choices("plain", "pretty", "json", "jsonl")
    .action([&opts](const std::string& value) {
        const auto format = cli::ParseFormat(value);
        if(format)
          opts.format = format.value();
    });
  // clang-format on
}

COMMAND_FN(lint) {
  const auto contents = Slurp(opts.filename);
  const auto tree = kura::syntax::ParseText(opts.filename, *contents);
  if (!tree) {
    std::cerr << "failed to parse syntax tree" << std::endl;
    return EXIT_FAILURE;
  }

  kura::lint::Linter linter(opts.format);
  linter.Lint(*tree);
  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
