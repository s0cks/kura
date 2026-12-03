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

namespace detail {

namespace rules {
auto rule_index() -> const std::span<const LinterRule>;
auto compressed() -> const std::span<const uint8_t>;
auto uncompressed_size() -> size_t;
auto decompress(std::string& storage) -> bool;
}  // namespace rules

namespace prelude {
auto compressed() -> const std::span<const uint8_t>;
auto uncompressed_size() -> size_t;
auto decompress(std::string& storage) -> bool;
void LoadAll(scm::SchemeState& state, std::vector<RegisteredRule>& rules);
}  // namespace prelude

}  // namespace detail

class Linter {
 private:
  cli::Format format_ = cli::Format::kPretty;
  scm::SchemeState state_{};
  std::vector<RegisteredRule> rules_{};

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
