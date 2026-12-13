#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <ostream>
#include <rang.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "cli/charts.h"
#include "cli/cli.h"

namespace kura::cli::charts {
namespace detail {
inline void write_fractional_bar(std::ostream& os, uint64_t value, uint64_t max_value, int width, bool use_utf8) {
  if (max_value == 0 || value == 0 || width <= 0)
    return;

  if (!use_utf8) {
    const int filled =
        static_cast<int>(std::llround((static_cast<double>(value) / static_cast<double>(max_value)) * width));

    for (int i = 0; i < filled; ++i)
      os << '#';

    return;
  }

  static constexpr std::array<std::string_view, 8> kEighths = {"▏", "▎", "▍", "▌", "▋", "▊", "▉", "█"};

  const double exact_eighths = (static_cast<double>(value) / static_cast<double>(max_value)) * (width * 8);
  int total_eighths = static_cast<int>(std::llround(exact_eighths));
  if (total_eighths == 0 && value > 0)
    total_eighths = 1;

  const int full_cells = total_eighths / 8;
  const int rem_eighths = total_eighths % 8;

  for (int i = 0; i < full_cells; ++i)
    os << "█";

  if (rem_eighths > 0 && full_cells < width)
    os << kEighths[static_cast<size_t>(rem_eighths - 1)];
}
}  // namespace detail

namespace top5 {
auto Chart::Render(std::ostream& os, const RenderOpts opts) -> std::ostream& {
  std::string padding(opts.padding, ' ');
  os << padding;
  if (entries.empty()) {
    os << rang::style::dim << "(no data)\n" << rang::style::reset;
    return os;
  }

  // Compute total across all entries for accurate share percentages
  uint64_t total = 0;
  for (const auto& entry : entries)
    total += entry.second;

  // Sort indices by value descending (tie-break by label ascending)
  std::vector<size_t> indices(entries.size());
  std::iota(indices.begin(), indices.end(), 0);
  const size_t k = std::min(size_t(5), indices.size());
  std::partial_sort(indices.begin(), indices.begin() + static_cast<std::ptrdiff_t>(k), indices.end(),
                    [&](size_t a, size_t b) {
                      if (entries[a].second != entries[b].second) {
                        return entries[a].second > entries[b].second;
                      }
                      return entries[a].first < entries[b].first;
                    });

  const uint64_t max_val = entries[indices[0]].second;

  std::vector<std::string> postfix{};
  postfix.resize(k);

  // Align vertical axis to the longest label among the top K rows
  size_t max_postfix_len = 1;
  size_t max_label_len = 1;
  for (size_t rank = 0; rank < k; ++rank) {
    const auto& entry = entries[indices[rank]];
    const double pct = (total > 0) ? (static_cast<double>(entry.second) / static_cast<double>(total)) * 100.0 : 0.0;

    max_label_len = std::max(max_label_len, entry.first.size());

    std::stringstream ss{};
    if (opts.format_unit) {
      ss << (*opts.format_unit)(entry.second);
    } else {
      ss << entry.second;
    }

    ss << " (" << std::fixed << std::setprecision(1) << pct << "%)";
    postfix[rank] = ss.str();
    max_postfix_len = std::max(max_postfix_len, postfix[rank].size());
  }

  const auto prev_flags = os.flags();
  const auto prev_prec = os.precision();

  const size_t max_len = GetTerminalWidth() - 5 - max_label_len - max_postfix_len - (opts.padding * 2);
  for (size_t rank = 0; rank < k; ++rank) {
    const auto& entry = entries[indices[rank]];
    const double pct = (total > 0) ? (static_cast<double>(entry.second) / static_cast<double>(total)) * 100.0 : 0.0;

    if (rank > 0)
      os << padding;
    os << std::left << std::setw(static_cast<int>(max_label_len)) << entry.first << ' ' << rang::style::dim
       << (opts.use_utf8 ? "│" : "|") << rang::style::reset << ' ';

    if (rank == 0) {
      os << rang::fg::magenta;
    } else {
      os << rang::fgB::magenta;
    }

    detail::write_fractional_bar(os, entry.second, max_val, max_len, opts.use_utf8);
    os << rang::style::reset;

    if (entry.second > 0 && max_val > 0)
      os << ' ';

    os << rang::style::bold << rang::style::dim;
    os << postfix[rank];
    os << rang::style::reset;
    if (rank < (k - 1))
      os << "\n";
  }

  os.flags(prev_flags);
  os.precision(prev_prec);
  return os;
}
}  // namespace top5

}  // namespace kura::cli::charts
