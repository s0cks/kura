#ifndef KURA_MCP_CURSOR_H
#define KURA_MCP_CURSOR_H

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

namespace base64 {
static constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

static constexpr std::array<int8_t, 256> kDecodeTable = []() {
  std::array<int8_t, 256> table{};
  table.fill(-1);
  for (size_t i = 0; i < kAlphabet.size(); ++i)
    table[static_cast<uint8_t>(kAlphabet[i])] = static_cast<int8_t>(i);
  return table;
}();

template <const size_t WireSize, const size_t EncodeLength>
[[nodiscard]] static std::string Encode(const std::array<uint8_t, WireSize>& in) {
  std::string out;
  out.reserve(EncodeLength);

  size_t i = 0;
  for (; i + 2 < in.size(); i += 3) {
    uint32_t triple = (static_cast<uint32_t>(in[i]) << 16) | (static_cast<uint32_t>(in[i + 1]) << 8) |
                      static_cast<uint32_t>(in[i + 2]);
    out.push_back(kAlphabet[(triple >> 18) & 0x3F]);
    out.push_back(kAlphabet[(triple >> 12) & 0x3F]);
    out.push_back(kAlphabet[(triple >> 6) & 0x3F]);
    out.push_back(kAlphabet[triple & 0x3F]);
  }

  if (i < in.size()) {
    uint32_t rem = static_cast<uint32_t>(in[i]) << 16;
    if (i + 1 < in.size())
      rem |= static_cast<uint32_t>(in[i + 1]) << 8;

    out.push_back(kAlphabet[(rem >> 18) & 0x3F]);
    out.push_back(kAlphabet[(rem >> 12) & 0x3F]);
    if (i + 1 < in.size())
      out.push_back(kAlphabet[(rem >> 6) & 0x3F]);
  }

  return out;
}

template <const size_t WireSize>
[[nodiscard]] static bool Decode(std::string_view in, std::array<uint8_t, WireSize>& out) noexcept {
  size_t out_idx = 0;
  size_t i = 0;

  for (; i + 3 < in.size(); i += 4) {
    int8_t a = kDecodeTable[static_cast<uint8_t>(in[i])];
    int8_t b = kDecodeTable[static_cast<uint8_t>(in[i + 1])];
    int8_t c = kDecodeTable[static_cast<uint8_t>(in[i + 2])];
    int8_t d = kDecodeTable[static_cast<uint8_t>(in[i + 3])];
    if ((a | b | c | d) < 0)
      return false;

    uint32_t triple = (static_cast<uint32_t>(a) << 18) | (static_cast<uint32_t>(b) << 12) |
                      (static_cast<uint32_t>(c) << 6) | static_cast<uint32_t>(d);
    out[out_idx++] = static_cast<uint8_t>((triple >> 16) & 0xFF);
    out[out_idx++] = static_cast<uint8_t>((triple >> 8) & 0xFF);
    out[out_idx++] = static_cast<uint8_t>(triple & 0xFF);
  }

  if (in.size() - i == 3) {
    int8_t a = kDecodeTable[static_cast<uint8_t>(in[i])];
    int8_t b = kDecodeTable[static_cast<uint8_t>(in[i + 1])];
    int8_t c = kDecodeTable[static_cast<uint8_t>(in[i + 2])];
    if ((a | b | c) < 0)
      return false;

    if ((c & 0x03) != 0)
      return false;

    uint32_t rem =
        (static_cast<uint32_t>(a) << 18) | (static_cast<uint32_t>(b) << 12) | (static_cast<uint32_t>(c) << 6);
    out[out_idx++] = static_cast<uint8_t>((rem >> 16) & 0xFF);
    out[out_idx++] = static_cast<uint8_t>((rem >> 8) & 0xFF);
  } else {
    return false;
  }

  return out_idx == WireSize;
}
}  // namespace base64

namespace kura::mcp {
struct CursorToken {
  uint64_t catalog_version = 0;
  uint64_t offset = 0;

  static constexpr uint8_t kFormatVersion = 1;
  static constexpr size_t kWireSize = 1 + sizeof(uint64_t) + sizeof(uint64_t);
  static constexpr size_t kEncodedLen = 23;

  [[nodiscard]] auto Encode() const -> std::string {
    std::array<uint8_t, kWireSize> raw{};
    raw[0] = kFormatVersion;
    WriteBigEndian64(raw.data() + 1, catalog_version);
    WriteBigEndian64(raw.data() + 9, offset);
    return base64::Encode<kWireSize, kEncodedLen>(raw);
  }

  [[nodiscard]] static inline auto Decode(std::string_view token) -> std::optional<CursorToken> {
    if (token.empty() || token.size() != kEncodedLen)
      return std::nullopt;

    std::array<uint8_t, kWireSize> raw{};
    if (!base64::Decode<kWireSize>(token, raw))
      return std::nullopt;

    if (raw[0] != kFormatVersion)
      return std::nullopt;

    return CursorToken{
        .catalog_version = ReadBigEndian64(raw.data() + 1),
        .offset = ReadBigEndian64(raw.data() + 9),
    };
  }

 private:
  static constexpr void WriteBigEndian64(uint8_t* dst, uint64_t val) noexcept {
    if constexpr (std::endian::native == std::endian::little)
      val = std::byteswap(val);
    std::memcpy(dst, &val, sizeof(uint64_t));
  }

  [[nodiscard]] static constexpr uint64_t ReadBigEndian64(const uint8_t* src) noexcept {
    uint64_t val = 0;
    std::memcpy(&val, src, sizeof(uint64_t));
    if constexpr (std::endian::native == std::endian::little)
      val = std::byteswap(val);
    return val;
  }
};
}  // namespace kura::mcp

#endif  // KURA_MCP_CURSOR_H
