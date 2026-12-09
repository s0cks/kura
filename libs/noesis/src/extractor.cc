#include "noesis.h"

namespace noesis {
auto PathExtractor::HashTerminal(const Node* n) -> uint64_t {
  fnv1a::Hasher64 h{};
  h.MixU16(EncodeNodeTag(n));

  auto norm_var = [&](const std::string& name) {
    if (!cfg_.normalize_vars) {
      h.MixStr(name);
      return;
    }

    auto [it, inserted] = var_ids_.try_emplace(name, static_cast<uint32_t>(var_ids_.size()));
    h.MixU8(0x01);
    h.MixU64(it->second);
  };

  if (const auto* v = n->As<VarRef>())
    norm_var(v->name.GetValue());
  else if (const auto* bp = n->As<BindingPattern>())
    norm_var(bp->name.GetValue());
  else if (const auto* vr = n->As<VariantRef>())
    h.MixStr(vr->name.GetValue());
  else if (const auto* nt = n->As<NamedType>())
    h.MixStr(nt->name.GetValue());
  else if (const auto* num = n->As<NumberLit>())
    h.MixStr(num->text);
  else if (const auto* str = n->As<StringLit>())
    h.MixStr("STR");
  else if (const auto* b = n->As<BoolLit>())
    h.MixU8(b->value ? 1 : 0);
  else if (const auto* u = n->As<UnitLit>()) {
    h.MixU8(static_cast<uint8_t>(u->unit));
    h.MixStr(u->text);
  }
  return h.state;
}

auto PathExtractor::ExtractSubtreeTF(const Node* root) -> std::vector<SparseEntry> {
  var_ids_.clear();
  counts_.clear();
  if (root)
    CollectLeaves(root);

  std::vector<SparseEntry> vec;
  vec.reserve(counts_.size());
  for (const auto& [hash, count] : counts_) {
    // Sublinear TF scaling: 1 + log(tf)
    float tf = 1.0f + std::log(static_cast<float>(count));
    vec.push_back({hash, tf});
  }

  std::sort(vec.begin(), vec.end(), [](const auto& a, const auto& b) {
    return a.feature_hash < b.feature_hash;
  });
  return vec;
}

auto PathExtractor::CollectLeaves(const Node* node) -> std::vector<LeafPath> {
  std::vector<const Node*> children;
  node->ForEachChild([&](const Node* c) {
    children.push_back(c);
  });

  uint16_t tag = EncodeNodeTag(node);
  // Fold tag names on UiElement/Member/SetRule into the structural tag hash
  uint64_t aux_hash = 0;
  if (const auto* ui = node->As<UiElement>()) {
    fnv1a::Hasher64 h{};
    h.MixStr(ui->tag.GetValue());
    aux_hash = h.state;
  } else if (const auto* mem = node->As<Member>()) {
    fnv1a::Hasher64 h{};
    h.MixStr(mem->member.GetValue());
    aux_hash = h.state;
  }

  if (children.empty()) {
    LeafPath lp;
    lp.terminal_hash = HashTerminal(node);
    lp.chain.push_back({tag, 0});
    // Emit self-loop unigram feature so single-leaf subtrees still vectorize
    counts_[lp.terminal_hash]++;
    return {std::move(lp)};
  }

  std::vector<std::vector<LeafPath>> child_leaves(children.size());
  for (size_t i = 0; i < children.size(); ++i) {
    child_leaves[i] = CollectLeaves(children[i]);
    for (auto& lp : child_leaves[i]) {
      lp.chain.push_back({tag, static_cast<uint16_t>(i)});
    }
  }

  // Pair leaves across sibling branches (LCA = `node`) within max_path_width & max_path_len
  for (size_t i = 0; i < children.size(); ++i) {
    size_t max_j = std::min(children.size(), i + cfg_.max_path_width + 1);
    for (size_t j = i + 1; j < max_j; ++j) {
      for (const auto& left : child_leaves[i]) {
        for (const auto& right : child_leaves[j]) {
          size_t total_len = left.chain.size() + right.chain.size() - 1;
          if (total_len > cfg_.max_path_len)
            continue;

          fnv1a::Hasher64 h{};
          h.MixU64(left.terminal_hash);
          if (aux_hash)
            h.MixU64(aux_hash);

          // Walk UP from left leaf to LCA (excluding duplicate LCA)
          for (size_t k = 0; k + 1 < left.chain.size(); ++k) {
            h.MixU8('^');
            h.MixU64(left.chain[k].first);
          }

          // LCA node
          h.MixU8('@');
          h.MixU64(tag);
          // Walk DOWN from LCA to right leaf
          for (size_t k = right.chain.size() - 1; k > 0; --k) {
            h.MixU8('_');
            h.MixU64(right.chain[k - 1].first);
          }

          h.MixU64(right.terminal_hash);
          counts_[h.state]++;
        }
      }
    }
  }

  // Merge and prune chains deeper than max_path_len before returning up the tree
  std::vector<LeafPath> merged;
  for (auto& vec : child_leaves) {
    for (auto& lp : vec) {
      if (lp.chain.size() < cfg_.max_path_len) {
        merged.push_back(std::move(lp));
      }
    }
  }

  return merged;
}

}  // namespace noesis
