#ifndef KURA_MCP_COLLECTION_H
#define KURA_MCP_COLLECTION_H

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "mcp/cache_scope.h"
#include "mcp/result_type.h"

namespace kura::mcp {
template <typename T>
struct Query {
  size_t offset;
  size_t limit;
  std::shared_ptr<std::atomic<bool>> cancelled{};
};

template <typename T>
struct List {
  uint64_t ttl_ms = 60000;
  ResultType result_type = ResultType::kDefaultResultType;
  CacheScope cache_scope = CacheScope::kDefaultCacheScope;
  std::vector<T> data{};
  std::optional<std::string> next_cursor{};
};

template <typename T>
class Collection {
  using ItemList = std::vector<T>;

 private:
  uint64_t version_ = 1;
  ItemList items_{};

 public:
  Collection() = default;
  ~Collection() = default;

  auto Get(const uint64_t idx) const -> const T& {
    return items_[idx];
  }

  auto Get(const uint64_t idx) -> T& {
    return items_[idx];
  }

  auto GetLength() const -> uint64_t {
    return items_.size();
  }

  void Add(T rhs) {
    version_++;
    items_.push_back(std::move(rhs));
  }

  auto GetVersion() const -> uint64_t {
    return version_;
  }

  auto begin() const -> ItemList::const_iterator {
    return items_.begin();
  }

  auto begin() -> ItemList::iterator {
    return items_.begin();
  }

  auto end() const -> ItemList::const_iterator {
    return items_.end();
  }

  auto end() -> ItemList::iterator {
    return items_.end();
  }

  auto Query(Query<T> query) const -> std::vector<T> {
    if (query.cancelled->load(std::memory_order_acquire) || query.offset >= items_.size())
      return {};

    const size_t end = std::min(query.offset + query.limit, items_.size());
    return {items_.begin() + query.offset, items_.begin() + end};
  }

  auto operator[](const uint64_t idx) const -> const T& {
    return items_[idx];
  }

  auto operator[](const uint64_t idx) -> T& {
    return items_[idx];
  }
};
}  // namespace kura::mcp

#endif  // KURA_MCP_COLLECTION_H
