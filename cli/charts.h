#ifndef KURA_CLI_CHARTS_H
#define KURA_CLI_CHARTS_H

#include <cstdint>
#include <ostream>
#include <vector>

namespace kura::cli::charts {
namespace spectrum {
struct RenderOpts {
  int width = 50;
  bool use_utf8 = true;
};

struct Chart {
  uint64_t num_failed;
  uint64_t num_skipped;
  uint64_t num_passed;

  auto Render(std::ostream& stream, const RenderOpts opts = {}) -> std::ostream&;
};
}  // namespace spectrum

namespace top5 {
struct RenderOpts {
  int width = 50;
  bool use_utf8 = true;
  int indent = 0;
  std::string_view units{};
};

struct Chart {
  std::vector<std::pair<std::string, uint64_t>> entries;

  auto Render(std::ostream& stream, const RenderOpts ops = {}) -> std::ostream&;
};
}  // namespace top5

}  // namespace kura::cli::charts

#endif  // KURA_CLI_CHARTS_H
