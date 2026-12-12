#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <ostream>
#include <rang.hpp>
#include <string_view>

#include "charts.h"
#include "cli/cli.h"

namespace kura::cli::charts {
namespace {
inline std::array<int, 3> ComputeSegmentWidths(const std::array<uint64_t, 3>& counts, int width) {
  std::array<int, 3> cells{0, 0, 0};
  const uint64_t total = counts[0] + counts[1] + counts[2];
  if (total == 0 || width <= 0) {
    return cells;
  }

  int used = 0;
  std::array<double, 3> rem{};
  std::array<double, 3> exact{};
  for (size_t i = 0; i < 3; ++i) {
    exact[i] = (static_cast<double>(counts[i]) / static_cast<double>(total)) * width;
    cells[i] = static_cast<int>(std::floor(exact[i]));
    rem[i] = exact[i] - cells[i];

    if (counts[i] > 0 && cells[i] == 0 && width >= 3) {
      cells[i] = 1;
      rem[i] = -1.0;
    }

    used += cells[i];
  }

  while (used < width) {
    size_t best = 0;
    for (size_t i = 1; i < 3; ++i) {
      if (rem[i] > rem[best])
        best = i;
    }

    if (rem[best] < 0.0) {
      for (size_t i = 0; i < 3; ++i) {
        if (counts[i] > 0) {
          best = i;
          break;
        }
      }
    }

    ++cells[best];
    rem[best] = -1.0;
    ++used;
  }

  while (used > width) {
    size_t largest = 0;
    for (size_t i = 1; i < 3; ++i) {
      if (cells[i] > cells[largest])
        largest = i;
    }

    --cells[largest];
    --used;
  }

  return cells;
}

inline void WriteBlocks(std::ostream& os, int count, std::string_view glyph) {
  for (int i = 0; i < count; ++i)
    os << glyph;
}
}  // namespace

namespace spectrum {
auto Chart::Render(std::ostream& os, const RenderOpts opts) -> std::ostream& {
  const std::string padding(opts.padding, ' ');
  os << padding;
  const std::string_view block = opts.use_utf8 ? "█" : "#";
  const std::string_view empty = opts.use_utf8 ? "░" : "-";

  const size_t max_width = GetTerminalWidth() - 3 - (opts.padding * 2);
  const uint64_t total = num_failed + num_skipped + num_passed;
  if (total == 0) {
    os << rang::fg::gray;
    WriteBlocks(os, max_width, empty);
    os << rang::style::reset << "  0 total\n";
    return os;
  }

  const auto [w_failed, w_skipped, w_passed] = ComputeSegmentWidths({num_failed, num_skipped, num_passed}, max_width);

  if (w_failed > 0) {
    os << rang::fg::red;
    WriteBlocks(os, w_failed, block);
  }

  if (w_skipped > 0) {
    os << rang::fg::gray;
    WriteBlocks(os, w_skipped, block);
  }

  if (w_passed > 0) {
    os << rang::fg::green;
    WriteBlocks(os, w_passed, block);
  }

  os << rang::fg::reset << rang::style::reset;
  return os;
}
}  // namespace spectrum
}  // namespace kura::cli::charts
