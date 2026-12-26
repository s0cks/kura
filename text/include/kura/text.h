#ifndef KURA_TEXT_TEXT_H
#define KURA_TEXT_TEXT_H

#include <cstddef>
#include <cstdint>
#include <ft2build.h>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include FT_FREETYPE_H
#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <hb-ft.h>
#include <hb.h>
#include <string>
#include <string_view>
#include <unordered_map>

#ifdef KURA_TEXT_HAS_FONTCONFIG
#include <fontconfig/fontconfig.h>
#endif

namespace kura::text {
#ifndef NON_COPYABLE_TYPE

#define NON_COPYABLE_TYPE(Name)               \
 public:                                      \
  Name(Name&& rhs) = delete;                  \
  Name(const Name& rhs) = delete;             \
  auto operator=(Name&& rhs)->Name& = delete; \
  auto operator=(const Name& rhs)->Name& = delete;

#endif

struct Glyph {
  uint32_t id = 0;
  uint32_t cluster = 0;
  float x_advance = 0;
  float y_advance = 0;
  float x_offset = 0;
  float y_offset = 0;
};

struct Line {
  std::vector<Glyph> glyphs{};
  float width = 0;
};

struct Metrics {
  float width = 0;
  float height = 0;
  float ascent = 0;
  size_t lines = 0;
};

struct FontMetrics {
  float ascent = 0;
  float descent = 0;
  float line_height = 0;
};

struct GlyphBitmap {
  int width = 0;
  int height = 0;
  int left = 0;
  int top = 0;
  std::vector<uint8_t> alpha{};
};

class Font {
  friend class FontLibrary;
  NON_COPYABLE_TYPE(Font);

 private:
  struct CachedRun {
    std::vector<Line> lines{};
    Metrics metrics{};
  };

  struct MetricsKey {
    std::string text;
    uint32_t size_bits;

    auto operator==(const MetricsKey& other) const noexcept -> bool = default;
  };

  struct MetricsKeyView {
    std::string_view text;
    uint32_t size_bits;
  };

  struct MetricsKeyHash {
    friend class FontLibrary;

    using is_transparent = void;

    [[nodiscard]] auto operator()(const MetricsKeyView& k) const noexcept -> size_t {
      size_t h = std::hash<std::string_view>{}(k.text);
      // Boost-style hash combine with quantized font size bits
      h ^= static_cast<size_t>(k.size_bits) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
      return h;
    }

    [[nodiscard]] auto operator()(const MetricsKey& k) const noexcept -> size_t {
      return (*this)(MetricsKeyView{k.text, k.size_bits});
    }
  };

  struct MetricsKeyEqual {
    using is_transparent = void;

    [[nodiscard]] auto operator()(const MetricsKeyView& lhs, const MetricsKeyView& rhs) const noexcept -> bool {
      return lhs.size_bits == rhs.size_bits && lhs.text == rhs.text;
    }

    [[nodiscard]] auto operator()(const MetricsKey& lhs, const MetricsKeyView& rhs) const noexcept -> bool {
      return lhs.size_bits == rhs.size_bits && lhs.text == rhs.text;
    }

    [[nodiscard]] auto operator()(const MetricsKeyView& lhs, const MetricsKey& rhs) const noexcept -> bool {
      return lhs.size_bits == rhs.size_bits && lhs.text == rhs.text;
    }

    [[nodiscard]] auto operator()(const MetricsKey& lhs, const MetricsKey& rhs) const noexcept -> bool {
      return lhs == rhs;
    }
  };

  struct RunKey {
    std::string text;
    uint32_t size_bits;

    auto operator==(const RunKey& other) const noexcept -> bool = default;
  };

  struct RunKeyView {
    std::string_view text;
    uint32_t size_bits;
  };

  struct RunKeyHash {
    using is_transparent = void;

    [[nodiscard]] auto operator()(const RunKeyView& k) const noexcept -> size_t {
      size_t h = std::hash<std::string_view>{}(k.text);
      h ^= static_cast<size_t>(k.size_bits) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
      return h;
    }

    [[nodiscard]] auto operator()(const RunKey& k) const noexcept -> size_t {
      return (*this)(RunKeyView{k.text, k.size_bits});
    }
  };

  struct RunKeyEqual {
    using is_transparent = void;

    [[nodiscard]] auto operator()(const RunKeyView& lhs, const RunKeyView& rhs) const noexcept -> bool {
      return lhs.size_bits == rhs.size_bits && lhs.text == rhs.text;
    }

    [[nodiscard]] auto operator()(const RunKey& lhs, const RunKeyView& rhs) const noexcept -> bool {
      return lhs.size_bits == rhs.size_bits && lhs.text == rhs.text;
    }

    [[nodiscard]] auto operator()(const RunKeyView& lhs, const RunKey& rhs) const noexcept -> bool {
      return lhs.size_bits == rhs.size_bits && lhs.text == rhs.text;
    }

    [[nodiscard]] auto operator()(const RunKey& lhs, const RunKey& rhs) const noexcept -> bool {
      return lhs == rhs;
    }
  };

  static constexpr size_t kMaxCacheEntries = 4096;
  static constexpr size_t kMaxMetricsCacheEntries = 4096;

 private:
  FT_Face face_ = nullptr;
  hb_font_t* hb_ = nullptr;
  hb_buffer_t* scratch_buffer_ = hb_buffer_create();
  CachedRun scratch_run_{};
  std::string family_{};
  std::string path_{};
  FT_F26Dot6 current_ = 0;
  std::unordered_map<RunKey, CachedRun, RunKeyHash, RunKeyEqual> run_cache_{};
  mutable std::unordered_map<MetricsKey, FontMetrics, MetricsKeyHash, MetricsKeyEqual> metrics_cache_{};

  Font();

  void SetSize(const float size);
  auto ShapeUncached(const std::string_view utf8, const float size) -> CachedRun;
  auto GetOrShape(const std::string_view utf8, const float size) -> const CachedRun*;

 public:
  ~Font();

  auto GetPath() const -> const std::string&;
  auto GetFamily() const -> const std::string&;
  auto GetMetrics(float size) -> FontMetrics;
  auto Shape(std::string_view utf8, float size) -> const std::vector<Line>&;
  auto Measure(std::string_view utf8, float size) -> Metrics;
  auto Rasterize(uint32_t glyph, float size) -> GlyphBitmap;
};

struct Match {
  int index = 0;
  std::string path{};
  std::vector<std::string> matched{};
};

class FontLibrary {
  NON_COPYABLE_TYPE(FontLibrary);

 private:
  struct StringHash {
    using is_transparent = void;
    [[nodiscard]] auto operator()(std::string_view sv) const noexcept -> size_t {
      return std::hash<std::string_view>{}(sv);
    }
  };

  struct StringEqual {
    using is_transparent = void;
    [[nodiscard]] auto operator()(std::string_view lhs, std::string_view rhs) const noexcept -> bool {
      return lhs == rhs;
    }
  };

  struct Resolution {
    Font* font = nullptr;
    bool fallback = false;
  };

  using FileMap = std::unordered_map<std::string, std::string, StringHash, StringEqual>;
  using FontMap = std::unordered_map<std::string, std::unique_ptr<Font>, StringHash, StringEqual>;
  using ResolvedMap = std::unordered_map<std::string, Resolution, StringHash, StringEqual>;

 private:
  FT_Library ft_ = nullptr;
  FileMap files_{};
  FontMap fonts_{};
  ResolvedMap resolved_{};

  auto FindDefault() -> Font*;
  auto FindExact(const std::string& name) -> Font*;
  auto Open(const Match& match, const std::string& family) -> Font*;

 public:
  FontLibrary();
  ~FontLibrary();

  auto Find(std::string_view family) -> Font*;
  auto IsFallback(std::string_view family) -> bool;
  void AddFile(std::string_view family, std::string path);

 public:
  static inline auto New() -> FontLibrary*;
};
}  // namespace kura::text

#endif  // KURA_TEXT_TEXT_H
