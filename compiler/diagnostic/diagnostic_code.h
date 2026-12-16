#ifndef KURA_DIAGNOSTIC_CODE_H
#define KURA_DIAGNOSTIC_CODE_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace kura {
using DiagnosticCode = uint64_t;

auto ToString(DiagnosticCode code) -> std::string;
auto GetSummary(DiagnosticCode code) -> std::string_view;
auto ParseDiagnosticCode(const std::string_view rhs) -> std::optional<DiagnosticCode>;
}  // namespace kura

#endif  // KURA_DIAGNOSTIC_CODE_H
