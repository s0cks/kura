#include "scheme.h"

namespace scm {
Arena::Arena(const size_t block_size) :
  block_size_(block_size) {}

Arena::~Arena() {
  for (const auto& blk : blocks_)
    ::operator delete(blk.data);
  blocks_.clear();
}

void Arena::Reset() {
  for (const auto& blk : blocks_)
    ::operator delete(blk.data);
  blocks_.clear();
}

auto Arena::Allocate(size_t size, size_t align) -> void* {
  for (auto& b : blocks_) {
    size_t aligned = (b.used + (align - 1)) & ~(align - 1);
    if (aligned + size <= b.capacity) {
      b.used = aligned + size;
      return b.data + aligned;
    }
  }
  size_t cap = std::max(block_size_, size + align);
#ifdef KURA_ENABLE_HEAP
  auto* mem = static_cast<uint8_t*>(kura::heap::Alloc(cap));
#else
  auto* mem = static_cast<uint8_t*>(::operator new(cap));
#endif
  size_t start = (size + (align - 1)) & ~(align - 1);
  blocks_.push_back(Block{mem, cap, start});
  return mem;
}
}  // namespace scm
