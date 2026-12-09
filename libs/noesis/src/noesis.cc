#include "noesis.h"

namespace noesis {
auto CosineSimilarity(const std::vector<SparseEntry>& q_norm, const SparseEntry* c_begin, const SparseEntry* c_end)
    -> float {
  float dot = 0.0f;
  auto q_it = q_norm.begin();
  while (q_it != q_norm.end() && c_begin != c_end) {
    if (q_it->feature_hash < c_begin->feature_hash) {
      ++q_it;
    } else if (c_begin->feature_hash < q_it->feature_hash) {
      ++c_begin;
    } else {
      dot += q_it->weight * c_begin->weight;
      ++q_it;
      ++c_begin;
    }
  }
  return dot;
}
}  // namespace noesis
