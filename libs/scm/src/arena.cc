#include "scheme.h"

namespace scm {
Arena::Arena(const size_t block_size) :
  block_size_(block_size) {}

Arena::~Arena() {
  RunFinalizers();
  for (const auto& blk : blocks_)
    ::operator delete(blk.data);
  blocks_.clear();
}

void Arena::RunFinalizers() {
  // Objects with non-trivial destructors (closures, envs, tables, builtins)
  // own heap memory; run them in reverse allocation order.
  for (auto it = finalizers_.rbegin(); it != finalizers_.rend(); ++it)
    it->fn(it->obj);
  finalizers_.clear();
}

void Arena::Reset() {
  RunFinalizers();
  // Keep the first block so a scratch arena that is reset per rule invocation
  // doesn't malloc/free on every call.
  for (size_t i = 1; i < blocks_.size(); i++)
    ::operator delete(blocks_[i].data);
  if (blocks_.size() > 1)
    blocks_.resize(1);
  if (!blocks_.empty())
    blocks_[0].used = 0;
}

auto Arena::Allocate(size_t size, size_t align) -> void* {
  if (!blocks_.empty()) {
    auto& b = blocks_.back();
    const size_t aligned = (b.used + (align - 1)) & ~(align - 1);
    if (aligned + size <= b.capacity) {
      b.used = aligned + size;
      return b.data + aligned;
    }
  }
  const size_t cap = std::max(block_size_, size + align);
#ifdef KURA_ENABLE_HEAP
  auto* mem = static_cast<uint8_t*>(kura::heap::Alloc(cap));
#else
  auto* mem = static_cast<uint8_t*>(::operator new(cap));
#endif
  const size_t start = (size + (align - 1)) & ~(align - 1);
  blocks_.push_back(Block{mem, cap, start});
  return mem;
}
}  // namespace scm
