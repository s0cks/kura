#ifndef KURA_DIAGNOSTIC_SUPPRESSION_H
#define KURA_DIAGNOSTIC_SUPPRESSION_H

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "compiler/diagnostic/diagnostic.h"
#include "compiler/frontend/source.h"
#include "compiler/frontend/span.h"

namespace kura {
using cst::SourceFile;

struct SuppressionRule {
  bool all = false;
  bool used = false;
  Span span{};
  std::vector<DiagnosticCode> codes{};

  auto Matches(const DiagnosticCode rhs) const -> bool {
    if (all)
      return true;

    return std::find(codes.begin(), codes.end(), rhs) != codes.end();
  }
};

using SuppressionRuleList = std::vector<SuppressionRule>;

struct SuppressionRange {
  uint32_t start = 0;
  uint32_t end = UINT32_MAX;
  Span span{};
  SuppressionRule rule{};
};

using SuppressionRangeList = std::vector<SuppressionRange>;

struct SuppressionSet {
  SuppressionRuleList file{};
  std::unordered_map<uint32_t, SuppressionRuleList> lines{};
  SuppressionRangeList ranges{};

  auto IsEmpty() const -> bool {
    return file.empty() && lines.empty() && ranges.empty();
  }

  auto IsSuppressed(const uint32_t line, const DiagnosticCode code) -> bool {
    for (auto& rule : file) {
      if (rule.Matches(code)) {
        rule.used = true;
        return true;
      }
    }

    if (const auto it = lines.find(line); it != lines.end()) {
      for (auto& rule : it->second) {
        if (rule.Matches(code)) {
          rule.used = true;
          return true;
        }
      }
    }

    for (auto& entry : ranges) {
      if (line >= entry.start && line <= entry.end && entry.rule.Matches(code)) {
        entry.rule.used = true;
        return true;
      }
    }

    return false;
  }

  void ReportUnused(const SourceFile& source, DiagnosticList& diagnostics) const;
};

void ApplySuppressions(const SourceFile& source, SuppressionSet& suppressions, DiagnosticList& diagnostics);

void ParseSuppressionRuleComments(const SourceFile& source, const std::vector<Span>& comments, SuppressionSet& rules,
                                  DiagnosticList& diagnostics);
}  // namespace kura

#endif  // KURA_DIAGNOSTIC_SUPPRESSION_H
