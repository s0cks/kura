#ifndef KURA_BENCHMARK_H
#define KURA_BENCHMARK_H

#include <cstdint>
#include <string>

namespace kura {
using BenchmarkFlags = uint32_t;

enum AllBenchmarkFlags : uint32_t {
  kNoBenchmarkFlags = 0,
  kSkipBenchmark = 1 << 1,
};

class Function;
struct Benchmark {
  std::string name{};
  Function* fn = nullptr;
  BenchmarkFlags flags = kNoBenchmarkFlags;
};
}  // namespace kura

#endif  // KURA_BENCHMARK_H
