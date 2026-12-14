#ifndef KURA_UTIL_DEPFILE_GENERATOR_H
#define KURA_UTIL_DEPFILE_GENERATOR_H

#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace kura {
namespace fs = std::filesystem;

class DepfileGenerator {
 private:
  std::ostream& stream_;
  std::vector<fs::path> targets_{};
  std::set<fs::path> deps_{};

  inline auto out() const -> std::ostream& {
    return stream_;
  }

 public:
  DepfileGenerator(std::ostream& out, std::vector<fs::path> targets, std::set<fs::path> deps) :
    stream_(out),
    targets_(std::move(targets)),
    deps_(std::move(deps)) {}
  ~DepfileGenerator() = default;

  void GenerateDepfile(std::string* error);

 public:
  static void Generate(std::ostream& stream, const std::vector<fs::path> targets, std::set<fs::path> deps,
                       std::string* error);
  static auto Generate(const fs::path p, const std::vector<fs::path> targets, std::set<fs::path> deps,
                       std::string* error) -> bool;
};
}  // namespace kura

#endif  // KURA_UTIL_DEPFILE_GENERATOR_H
