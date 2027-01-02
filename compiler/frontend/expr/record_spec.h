#ifndef KURA_RECORD_SPEC_H
#define KURA_RECORD_SPEC_H

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/expr/type_expr.h"

namespace kura::expr {
struct RecordFieldSpec {
  std::string name{};
  TypeExpr* type = nullptr;
  const cst::Node* type_node = nullptr;
  const cst::Node* default_value = nullptr;  // CST Expr (`= 0`) or nullptr
  bool optional = false;                     // `name?: Type` or `Type?`
  bool is_embedded = false;
  std::vector<std::string> access_path{};  // e.g., {"Base", "success"} if promoted
};

struct RecordSpec {
  std::string qualified_name{};
  std::vector<std::string> type_params{};
  std::vector<RecordFieldSpec> direct_fields{};                        // Fields declared directly on this record
  std::unordered_map<std::string, RecordFieldSpec> resolved_fields{};  // Direct + flattened embedded fields
  std::unordered_set<std::string> ambiguous_fields{};
  bool is_open = false;  // Row polymorphism (`..r` or `...`)
  std::string row_name{};
};
}  // namespace kura::expr

#endif  // KURA_RECORD_SPEC_H
