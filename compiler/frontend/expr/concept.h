#ifndef KURA_CONCEPT_H
#define KURA_CONCEPT_H

#include <string>
#include <vector>

#include "compiler/frontend/cst/cst.h"

namespace kura {
struct Concept {
  std::string name{};
  bool is_sealed = false;
  std::vector<std::string> type_params{};
  std::vector<std::pair<std::string, const cst::Node*>> methods{};
  std::vector<const cst::LawDecl*> laws{};
  std::vector<const cst::Node*> predicates{};
};
}  // namespace kura

#endif  // KURA_CONCEPT_H
