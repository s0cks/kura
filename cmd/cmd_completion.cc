#include <fstream>
#include <iostream>
#include <ostream>

#include "cmd/cmd.h"

namespace kura::cmd {
COMMAND_ARGS(Completion) {
  // clang-format off
  cmd.add_description("generate a completion script for a shell");
  cmd.add_argument("-o", "--output")
    .help("")
    .store_into(opts.completion.output);
  cmd.add_argument("shell")
    .help("the shell to generate the completion script for")
    .choices("zsh", "bash", "sh", "fish")
    .store_into(opts.completion.shell);
  // clang-format on
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"

static const constexpr char kZshCompletionData[] = {
#if defined(__has_embed)
#embed "completion.zsh" if_empty()
#endif
};
static const constexpr std::string_view kZshCompletion{kZshCompletionData, sizeof(kZshCompletionData)};

static const constexpr char kBashCompletionData[] = {
#if defined(__has_embed)
#embed "completion.sh" if_empty()
#endif
};
static const constexpr std::string_view kBashCompletion{kBashCompletionData, sizeof(kBashCompletionData)};

static const constexpr char kFishCompletionData[] = {
#if defined(__has_embed)
#embed "completion.fish" if_empty()
#endif
};
static const constexpr std::string_view kFishCompletion{kFishCompletionData, sizeof(kFishCompletionData)};

#pragma clang diagnostic pop

#define GENERATE_FN(Name)                                                                 \
  static inline auto Generate##Name##CompletionFile(std::ostream& rhs) -> std::ostream& { \
    return rhs << k##Name##Completion << "\n";                                            \
  }

GENERATE_FN(Zsh);
GENERATE_FN(Bash);
GENERATE_FN(Fish);
#undef GENERATE_FN

static inline auto HasOutputFile(const CompletionOptions& rhs) -> bool {
  return !rhs.output.empty();
}

static inline auto GetCompletionShell(const CompletionOptions& opts) -> std::string_view {
  return opts.shell;
}

static inline void GenerateCompletion(std::ostream& stream, const CompletionOptions& opts) {
  const auto& shell = GetCompletionShell(opts);
  if (shell == "zsh") {
    GenerateZshCompletionFile(stream);
  } else if (shell == "bash" || shell == "sh") {
    GenerateBashCompletionFile(stream);
  } else if (shell == "fish") {
    GenerateFishCompletionFile(stream);
  }
}

COMMAND_FN(Completion) {
  if (!HasOutputFile(opts.completion)) {
    GenerateCompletion(std::cout, opts.completion);
    return EXIT_SUCCESS;
  }

  std::ofstream out(opts.completion.output);
  if (!out.is_open())
    throw std::runtime_error(std::format("failed to open `{}`", opts.completion.output));

  GenerateCompletion(out, opts.completion);

  out.flush();
  out.close();
  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
