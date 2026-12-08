#ifndef KURA_CLI_COMPLETION_H
#define KURA_CLI_COMPLETION_H

#include <string>
#include <vector>

namespace kura::cli {
struct CompletionItem {
  std::string value{};
  std::string description{};
};

struct CommandSpec {
  std::string name{};
  std::string description{};
  std::vector<CompletionItem> items{};
};
}  // namespace kura::cli

#endif  // KURA_CLI_COMPLETION_H
