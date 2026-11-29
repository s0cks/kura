#ifndef KURA_TESTS_MODULE_TEST_UTIL_H
#define KURA_TESTS_MODULE_TEST_UTIL_H

#include <map>
#include <string>

#include "frontend/module/module.h"

namespace kura::module::test {
// Files that exist only in the test.
class MemoryFileSystem final : public FileSystem {
 public:
  std::map<std::string, std::string> files{};

  auto Read(const std::filesystem::path& path) const -> std::optional<std::string> override {
    const auto it = files.find(path.lexically_normal().string());
    if (it == files.end())
      return std::nullopt;
    return it->second;
  }
};

inline auto HasCode(const Module& module, const syntax::DiagnosticCode code) -> bool {
  for (const auto& d : module.GetDiagnostics()) {
    if (d.code == code)
      return true;
  }
  return false;
}

inline auto Find(const Module& module, const syntax::DiagnosticCode code) -> const syntax::Diagnostic* {
  for (const auto& d : module.GetDiagnostics()) {
    if (d.code == code)
      return &d;
  }
  return nullptr;
}

constexpr auto kInventory = R"(type Message = Add | Remove

type State = {
  count: Int,
}

fn init(): State => { count: 0 }

fn update(msg: Message, state: State): State =>
  match msg {
    Add => { state | count += 1 }
    Remove => { state | count -= 1 }
  }

fn view(state: State): Node => #text("{state.count}")
)";

constexpr auto kParent = R"(use "inventory.kui" as inv
mount inv

type Message = Reset

type State = {
  value: Int,
}

fn init(): State => { value: 0 }

fn update(msg: Message, state: State): State =>
  match msg {
    Reset => { state | value: 0 }
  }

fn view(state: State): Node => #block {
  #inv
}
)";
}  // namespace kura::module::test

#endif  // KURA_TESTS_MODULE_TEST_UTIL_H
