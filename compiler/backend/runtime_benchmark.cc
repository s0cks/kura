#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <format>
#include <iostream>
#include <numeric>
#include <rang.hpp>
#include <string>
#include <vector>

#include "compiler/backend/runtime_abi.h"
#include "compiler/backend/runtime_input.h"
#include "heap/objects.h"
#include "runtime/benchmark.h"
#include "runtime/view.h"

using kura::heap::RecordObj;

namespace kura::rt {
namespace {
using Clock = std::chrono::high_resolution_clock;

struct BenchSuiteState {
  Clock::time_point suite_start{};
  uint64_t total_run = 0;
  uint64_t skipped = 0;

  std::string name{};
  uint32_t flags = 0;
  bool has_result = false;
  uint64_t iterations_per_sample = 0;
  double mean_ns = 0.0;
  double median_ns = 0.0;
  double min_ns = 0.0;
  double max_ns = 0.0;

  Clock::time_point timer_start{};
  uint64_t elapsed_ns = 0;
  bool running = false;
};

BenchSuiteState bench_{};

auto NowNs() -> uint64_t {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
}

auto FormatDurationNs(double ns) -> std::string {
  if (ns < 1'000.0)
    return std::format("{:.2f} ns", ns);
  if (ns < 1'000'000.0)
    return std::format("{:.2f} us", ns / 1'000.0);
  if (ns < 1'000'000'000.0)
    return std::format("{:.2f} ms", ns / 1'000'000.0);
  return std::format("{:.2f} s", ns / 1'000'000'000.0);
}

auto FormatOpsPerSec(double ns_per_op) -> std::string {
  if (ns_per_op <= 0.0)
    return "inf ops/s";
  const double ops = 1'000'000'000.0 / ns_per_op;
  if (ops >= 1'000'000'000.0)
    return std::format("{:.2f} Gops/s", ops / 1'000'000'000.0);
  if (ops >= 1'000'000.0)
    return std::format("{:.2f} Mops/s", ops / 1'000'000.0);
  if (ops >= 1'000.0)
    return std::format("{:.2f} Kops/s", ops / 1'000.0);
  return std::format("{:.2f} ops/s", ops);
}

void SetStateIterations(heap::RecordObj* state, uint64_t count) {
  static const uint64_t kIterHash = HashName("iterations");
  state->Set(kIterHash, "iterations", heap::Value{kTagInt, count});
}
}  // namespace
}  // namespace kura::rt

using namespace kura::rt;

extern "C" {
void kura_rt_bench_suite_begin(const uint64_t total, const char* filter) {
  bench_ = BenchSuiteState{};
  bench_.suite_start = Clock::now();
  if (filter && *filter)
    std::printf("running benchmarks matching \"%s\"...\n\n", filter);
  else
    std::printf("running %" PRIu64 " benchmark(s)...\n\n", total);

  std::cout << rang::style::bold
            << std::format("{:<36} {:>12} {:>14} {:>14} {:>14} {:>14}\n", "Benchmark", "Iterations", "Mean/op",
                           "Median/op", "Min/op", "Throughput")
            << rang::style::reset << std::string(108, '-') << "\n";
}

void kura_rt_bench_begin(const char* name, const uint32_t flags) {
  bench_.name = name ? name : "<unnamed>";
  bench_.flags = flags;
  bench_.has_result = false;
  bench_.elapsed_ns = 0;
  bench_.running = false;
}

void kura_rt_bench_start(void* state) {
  (void)state;
  bench_.elapsed_ns = 0;
  bench_.running = true;
  bench_.timer_start = Clock::now();
}

void kura_rt_bench_pause(void* state) {
  (void)state;
  if (bench_.running) {
    const auto now = Clock::now();
    bench_.elapsed_ns +=
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now - bench_.timer_start).count());
    bench_.running = false;
  }
}

void kura_rt_bench_resume(void* state) {
  (void)state;
  if (!bench_.running) {
    bench_.timer_start = Clock::now();
    bench_.running = true;
  }
}

void kura_rt_bench_stop(void* state) {
  kura_rt_bench_pause(state);
}

void kura_rt_bench_invoke(uint8_t (*bench_fn)(void*)) {
  if (!bench_fn)
    return;

  auto* state = static_cast<RecordObj*>(kura_rt_record_new(1));

  uint64_t iters = 1;
  constexpr uint64_t kTargetBatchNs = 15'000'000ULL;  // 15 ms per sample
  constexpr uint64_t kMaxIters = 100'000'000ULL;

  while (true) {
    SetStateIterations(state, iters);
    bench_.elapsed_ns = 0;
    bench_.running = false;
    bench_fn(state);

    if (bench_.elapsed_ns >= kTargetBatchNs || iters >= kMaxIters)
      break;

    if (bench_.elapsed_ns == 0) {
      iters *= 100;
    } else {
      const uint64_t scaled = (iters * kTargetBatchNs) / bench_.elapsed_ns;
      iters = std::max<uint64_t>(iters * 2, std::min<uint64_t>(scaled, kMaxIters));
    }
  }

  constexpr size_t kSamples = 20;
  std::vector<double> per_op_ns{};
  per_op_ns.reserve(kSamples);

  SetStateIterations(state, iters);
  for (size_t s = 0; s < kSamples; s++) {
    bench_.elapsed_ns = 0;
    bench_.running = false;
    bench_fn(state);
    per_op_ns.push_back(static_cast<double>(bench_.elapsed_ns) / static_cast<double>(iters));
  }

  std::sort(per_op_ns.begin(), per_op_ns.end());
  const double sum = std::accumulate(per_op_ns.begin(), per_op_ns.end(), 0.0);

  bench_.has_result = true;
  bench_.iterations_per_sample = iters;
  bench_.mean_ns = sum / static_cast<double>(per_op_ns.size());
  bench_.median_ns = per_op_ns[per_op_ns.size() / 2];
  bench_.min_ns = per_op_ns.front();
  bench_.max_ns = per_op_ns.back();
}

void kura_rt_bench_end() {
  if (bench_.flags & kura::AllBenchmarkFlags::kSkipBenchmark) {
    bench_.skipped++;
    std::cout << std::format("{:<36} ", bench_.name) << rang::fg::yellow << "skipped" << rang::fg::reset << "\n";
    return;
  }

  bench_.total_run++;
  if (!bench_.has_result)
    return;

  std::cout << std::format("{:<36} {:>12} ", bench_.name, bench_.iterations_per_sample) << rang::style::bold
            << rang::fg::cyan << std::format("{:>14} ", FormatDurationNs(bench_.mean_ns)) << rang::fg::reset
            << std::format("{:>14} {:>14} {:>14}\n", FormatDurationNs(bench_.median_ns),
                           FormatDurationNs(bench_.min_ns), FormatOpsPerSec(bench_.mean_ns));
}

uint64_t kura_rt_bench_suite_end() {
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - bench_.suite_start);
  std::cout << "\nbenchmark summary: " << rang::style::bold << rang::fg::green << bench_.total_run << " completed"
            << rang::fg::reset << "; " << bench_.skipped << " skipped (" << elapsed << ")\n";
  return 0;
}
}
