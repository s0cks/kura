#ifndef KURA_DOCTEST_BUILDER_H
#define KURA_DOCTEST_BUILDER_H

#include "compiler/frontend/cst/parser.h"

namespace kura {
struct SynthesizedDocTests {
  std::string source{};
  std::vector<uint32_t> lines{};
  uint32_t total_cases = 0;
  uint32_t fail_cases = 0;
};

[[nodiscard]] auto BuildSynthesizedDocTests(const cst::SyntaxTree& tree, std::string_view filter = {})
    -> SynthesizedDocTests;
}  // namespace kura

#endif  // KURA_DOCTEST_BUILDER_H
