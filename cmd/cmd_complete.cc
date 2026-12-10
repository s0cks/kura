#include <filesystem>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cli/completion.h"
#include "cmd/cmd.h"

namespace kura::cmd {
COMMAND_ARGS(complete) {
  // clang-format off
  cmd.add_description("Complete a shell");
  cmd.add_argument("shell")
    .help("Target shell")
    .choices("zsh", "sh", "bash", "fish")
    .store_into(opts.complete.shell);
  cmd.add_argument("cword")
    .help("Current word index")
    .store_into(opts.complete.cword);
  cmd.add_argument("words")
    .help("Command line tokens")
    .nargs(argparse::nargs_pattern::any)
    .store_into(opts.complete.line);
  // clang-format on
}

namespace {
const std::vector<cli::CommandSpec>& GetSubcommands() {
  static const std::vector<cli::CommandSpec> kSpecs = {
      {"bench",
       "Compile and run all bench blocks in a file",
       {{"-h", "Show help"}, {"--help", "Show help"}, {"--compact", "Compact output"}}},
      {"build",
       "Compile a Kura module to LLVM IR, object file, or C header",
       {{"-h", "Show help"}, {"--help", "Show help"}, {"-o", "Output path"}, {"--emit", "Emit type"}}},
      {"check",
       "Parse, type-check, and analyze a Kura file without codegen",
       {{"-h", "Show help"}, {"--help", "Show help"}}},
      {"doc", "Generate documentation", {{"-h", "Show help"}, {"--help", "Show help"}}},
      {"explain",
       "Explain an error",
       {{"-h", "Show help"}, {"--help", "Show help"}, {"--last", "Explain the last error"}}},
      {"fmt",
       "Format a file",
       {{"-h", "Show help"}, {"--help", "Show help"}, {"--check", "Check formatting without writing"}}},
      {"info", "Print the runtime info", {{"-h", "Show help"}, {"--help", "Show help"}}},
      {"lint", "Lint a file", {{"-h", "Show help"}, {"--help", "Show help"}}},
      {"run", "JIT-compile and execute a Kura function", {{"-h", "Show help"}, {"--help", "Show help"}}},
      {"test",
       "Compile and run all test blocks in a file",
       {{"-h", "Show help"},
        {"--help", "Show help"},
        {"--skip-passed", "Hide passing tests"},
        {"--compact", "Compact output"}}},
      {"version", "Print the version", {{"-h", "Show help"}, {"--help", "Show help"}}},
  };
  return kSpecs;
}

void PrintItems(std::string_view shell, std::span<const cli::CompletionItem> items) {
  for (const auto& item : items) {
    if (shell == "zsh" || shell == "fish") {
      char sep = (shell == "zsh") ? ':' : '\t';
      if (!item.description.empty()) {
        std::cout << item.value << sep << item.description << '\n';
      } else {
        std::cout << item.value << '\n';
      }
    } else {
      std::cout << item.value << '\n';
    }
  }
}

std::vector<std::string_view> SplitWords(std::string_view line) {
  std::vector<std::string_view> out;
  if (line.empty())
    return out;
  size_t pos = 0;
  while (true) {
    size_t next = line.find('\x1f', pos);
    out.push_back(line.substr(pos, next - pos));
    if (next == std::string_view::npos)
      break;
    pos = next + 1;
  }
  return out;
}
}  // namespace

static const std::vector<cli::CompletionItem> kDefaultCompletionItems = {
    {"-h", "Show help message and exit"},
    {"--help", "Show help message and exit"},
};

COMMAND_FN(complete) {
  const auto& shell = opts.complete.shell;
  const int cword = opts.complete.cword;
  std::string_view raw_line = opts.complete.line.empty() ? std::string_view{} : std::string_view(opts.complete.line);
  const auto words = SplitWords(raw_line);

  std::string_view cur = (cword >= 0 && static_cast<size_t>(cword) < words.size()) ? words[cword] : std::string_view{};

  std::vector<cli::CompletionItem> results{};
  if (cword <= 1) {
    if (cur.starts_with('-')) {
      for (const auto& item : kDefaultCompletionItems) {
        if (item.value.starts_with(cur))
          results.push_back(item);
      }
    } else {
      for (const auto& sub : GetSubcommands()) {
        if (sub.name.starts_with(cur)) {
          results.push_back({std::string(sub.name), std::string(sub.description)});
        }
      }
    }
  } else if (words.size() > 1) {
    std::string_view subcmd_name = words[1];
    const cli::CommandSpec* active = nullptr;
    for (const auto& sub : GetSubcommands()) {
      if (sub.name == subcmd_name) {
        active = &sub;
        break;
      }
    }

    if (active != nullptr) {
      if (cur.starts_with('-')) {
        for (const auto& flag : active->items) {
          if (flag.value.starts_with(cur))
            results.push_back(flag);
        }
      }
    }
  }

  PrintItems(shell, results);
  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
