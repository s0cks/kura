#ifndef KURA_LINTER_H
#define KURA_LINTER_H

#include <iostream>

#include "cli/format.h"
#include "compiler/frontend/syntax/parser.h"
#include "scheme.h"

namespace kura::lint {
struct LinterRule {
  std::string_view code{};
  uint32_t offset = 0;
  uint32_t length = 0;

  friend auto operator<<(std::ostream& stream, const LinterRule& rhs) -> std::ostream& {
    return stream << rhs.offset << ":" << rhs.length;
  }
};

struct RegisteredRule {
  scm::Symbol name;
  std::vector<scm::Symbol> node_kinds;
  scm::Value proc;
};

class Linter {
 private:
  cli::Format format_ = cli::Format::kPretty;
  scm::SchemeState state_{};
  std::vector<RegisteredRule> rules_{};
  // rules_ indexed by Node::Kind, resolved lazily (see RulesFor)
  std::vector<std::vector<const RegisteredRule*>> by_kind_{};
  std::vector<bool> resolved_{};

  auto RulesFor(const kura::syntax::Node& node) -> const std::vector<const RegisteredRule*>&;

 public:
  explicit Linter(cli::Format format);
  ~Linter() = default;

  auto GetFormat() const -> cli::Format {
    return format_;
  }

  void Lint(kura::syntax::SyntaxTree& rhs) noexcept;
};
}  // namespace kura::lint

#endif  // KURA_LINTER_H
