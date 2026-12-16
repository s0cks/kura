#ifndef KURA_WITNESS_H
#define KURA_WITNESS_H

#include <string>
#include <unordered_map>

namespace kura {
class Function;
struct Witness {
  std::string name{};
  std::unordered_map<std::string, Function*> methods{};
};
}  // namespace kura

#endif  // KURA_WITNESS_H
