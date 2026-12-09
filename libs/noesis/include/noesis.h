#ifndef NOESIS_H
#define NOESIS_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "compiler/frontend/syntax/ast.h"

#define NOESIS_VERSION "0.1.0"

namespace fnv1a {
struct Hasher64 {
  uint64_t state = 14695981039346656037ULL;

  void MixU8(uint8_t v) {
    state ^= v;
    state *= 1099511628211ULL;
  }

  void MixU16(uint16_t v) {
    MixU8(v >> 8);
    MixU8(v & 0xFF);
  }

  void MixU64(uint64_t v) {
    for (int i = 0; i < 8; ++i) {
      MixU8(static_cast<uint8_t>(v >> (i * 8)));
    }
  }

  void MixStr(std::string_view s) {
    MixU64(s.size());
    for (unsigned char c : s)
      MixU8(c);
  }
};
}  // namespace fnv1a

namespace noesis {
using namespace kura::syntax;

class Codec {
 public:
  using Input = std::span<const uint8_t>;
  using Output = std::vector<uint8_t>;

 public:
  virtual ~Codec() = default;
  virtual auto Compress(const Input& in, Output& out) const -> bool = 0;
  virtual auto Decompress(const Input& in, Output& out) const -> bool = 0;
};

using CodecPtr = std::unique_ptr<Codec>;

auto NewRawCodec() -> CodecPtr;
auto NewZstdCodec() -> CodecPtr;

struct SparseEntry {
  uint64_t feature_hash;
  float weight;
};

struct ExtractorConfig {
  size_t max_path_len = 8;
  size_t max_path_width = 3;
  bool normalize_vars = true;
};

class PathExtractor {
 private:
  ExtractorConfig cfg_;
  std::unordered_map<std::string, uint32_t> var_ids_;
  std::unordered_map<uint64_t, uint32_t> counts_;

  struct LeafPath {
    uint64_t terminal_hash;
    std::vector<std::pair<uint16_t, uint16_t>> chain;
  };

  static auto EncodeNodeTag(const Node* n) -> uint16_t {
    uint16_t base = static_cast<uint16_t>(n->GetKind()) << 8;
    if (const auto* bin = n->As<Binary>())
      return base | static_cast<uint8_t>(bin->op);
    if (const auto* un = n->As<Unary>())
      return base | static_cast<uint8_t>(un->op);
    if (const auto* asrt = n->As<Assert>())
      return base | static_cast<uint8_t>(asrt->op);
    if (const auto* upd = n->As<UpdateEntry>())
      return base | static_cast<uint8_t>(upd->op);
    return base;
  }

  auto HashTerminal(const Node* n) -> uint64_t;
  auto CollectLeaves(const Node* node) -> std::vector<LeafPath>;

 public:
  explicit PathExtractor(ExtractorConfig cfg = {}) :
    cfg_(cfg) {}

  auto ExtractSubtreeTF(const Node* root) -> std::vector<SparseEntry>;
};

auto CosineSimilarity(const std::vector<SparseEntry>& q_norm, const SparseEntry* c_begin, const SparseEntry* c_end)
    -> float;
}  // namespace noesis

#endif  // NOESIS_H
