#include "noesis.h"

namespace noesis {
struct RawCodec : public Codec {
  auto Compress(const Input& in, Output& out) const -> bool {
    return false;
  }

  auto Decompress(const Input& in, Output& out) const -> bool {
    return false;
  }
};

auto NewRawCodec() -> CodecPtr {
  return std::make_unique<RawCodec>();
}

struct ZstdCodec : public Codec {
  auto Compress(const Input& in, Output& out) const -> bool {
    return false;
  }

  auto Decompress(const Input& in, Output& out) const -> bool {
    return false;
  }
};

auto NewZstdCodec() -> CodecPtr {
  return std::make_unique<ZstdCodec>();
}
}  // namespace noesis
