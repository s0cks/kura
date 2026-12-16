#ifndef KURA_TEST_SUITE_STATE_H
#define KURA_TEST_SUITE_STATE_H

#include <chrono>
#include <csetjmp>
#include <cstdint>
#include <string>
#include <vector>

#include "compiler/frontend/span.h"
#include "djot.h"
#include "runtime/test_suite.h"

namespace kura {
struct TestResult {
  enum Status : uint8_t {
    kPassed,
    kSkipped,
    kFailed,
  };

  Status status;
  std::string name{};
  std::string message{};
  uint64_t duration_ms = 0;
  std::vector<std::string> notes{};
  std::vector<Label> labels{};

  Span span{};
  std::string span_label{};
  std::string help{};
  std::string file{};
  uint64_t line = 0;
  uint64_t column = 0;

  auto WithNote(const std::string rhs) -> TestResult& {
    notes.emplace_back(std::move(rhs));
    return *this;
  }
};

struct TestSuiteState {
  std::string suite_name{};
  std::chrono::high_resolution_clock::time_point suite_start{};
  std::chrono::high_resolution_clock::time_point suite_finish{};
  uint64_t total = 0;
  uint64_t passed = 0;
  uint64_t skipped = 0;
  uint64_t num_failed = 0;

  uint64_t max_name_len = 1;

  std::vector<TestResult> failed{};
  std::vector<TestResult> results{};
  std::vector<std::pair<std::string, uint64_t>> times{};
  std::vector<std::pair<std::string, uint64_t>> assertions{};

  std::string filter{};

  bool global_fail_fast = false;
  bool in_test = false;
  std::string expect{};
  uint64_t view_depth = 0;
  uint64_t zone_depth = 0;
  std::jmp_buf panic_jmp{};
  bool panicked = false;
  std::string panic_message{};

  std::string name{};
  uint64_t num_assertions = 0;
  kura::TestFlags flags = 0;
  std::chrono::high_resolution_clock::time_point start{};
  std::chrono::high_resolution_clock::time_point finish{};
};

auto ToDjot(const TestSuiteState& rhs) -> djot::DocumentPtr;
}  // namespace kura

#endif  // KURA_TEST_SUITE_STATE_H
