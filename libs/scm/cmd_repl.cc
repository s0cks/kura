#include "cmd.h"

namespace scm {

COMMAND_ARGS(Repl) {
  cmd.add_description("open a REPL");
}

static inline auto HasBalancedParens(std::string_view src) -> bool {
  int depth = 0;
  bool in_string = false;
  for (size_t i = 0; i < src.size(); ++i) {
    if (src[i] == '"' && (i == 0 || src[i - 1] != '\\')) {
      in_string = !in_string;
    } else if (!in_string) {
      if (src[i] == ';') {
        while (i < src.size() && src[i] != '\n')
          ++i;
      } else if (src[i] == '(') {
        ++depth;
      } else if (src[i] == ')') {
        --depth;
      }
    }
  }

  return !in_string && depth <= 0;
}

COMMAND_FN(Repl) {
  scm::SchemeJit jit{};
  if (!opts.prelude.empty()) {
    if (!fs::exists(opts.prelude))
      throw DjemeError(std::format("no such prelude file exists: {}", opts.prelude));

    jit.LoadPrelude(ReadFile(opts.prelude));
  }

  std::cout << "djeme v" << DJEME_VERSION << " REPL (ctrl+d to exit)\n";

  std::string line{};
  std::string buffer{};
  while (true) {
    std::cout << (buffer.empty() ? "djeme> " : "  ...> ") << std::flush;
    if (!std::getline(std::cin, line)) {
      std::cout << "\n";
      break;
    }

    buffer += line + "\n";
    if (!HasBalancedParens(buffer))
      continue;

    if (buffer == "exit\n" || buffer == "(exit)\n" || buffer == ",q\n" || buffer == ",exit\n")
      break;

    try {
      scm::Value result = jit.EvalSource(buffer);
      if (result != scm::Value::Void()) {
        std::cout << scm::DatumToString(jit.State(), result) << "\n";
      }
    } catch (const std::exception& e) {
      std::cerr << rang::fg::red << "error: " << rang::fg::reset << e.what() << "\n";
    }

    buffer.clear();
  }
}
}  // namespace scm
