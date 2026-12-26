#include "tracing/tracing.h"
#include "util.h"

#include "kura/text.h"

namespace kura::text {
Font::Font() = default;

Font::~Font() {
  if (scratch_buffer_ != nullptr)
    hb_buffer_destroy(scratch_buffer_);
  if (hb_ != nullptr)
    hb_font_destroy(hb_);
  if (face_ != nullptr)
    FT_Done_Face(face_);
}

auto Font::ShapeUncached(const std::string_view utf8, const float size) -> CachedRun {
  // what the run cache is for: every one of these is a harfbuzz shape
  KURA_ZONE_C("text.shape", kura::tracing::kColorText);
  KURA_ZONE_TEXT(utf8.data(), std::min<size_t>(utf8.size(), 64));
  SetSize(size);

  const auto& m = face_->size->metrics;
  const float ascent = static_cast<float>(m.ascender) / 64.0f;
  const float descent = -static_cast<float>(m.descender) / 64.0f;
  float line_height = static_cast<float>(m.height) / 64.0f;
  if (line_height <= 0.0f)
    line_height = ascent + descent;

  CachedRun out{};
  out.metrics.ascent = ascent;

  size_t pos = 0;
  while (true) {
    const auto end = std::min(utf8.find('\n', pos), utf8.size());
    auto text = utf8.substr(pos, end - pos);
    if (!text.empty() && text.back() == '\r')
      text.remove_suffix(1);

    Line line{};
    if (!text.empty()) {
      hb_buffer_clear_contents(scratch_buffer_);
      hb_buffer_add_utf8(scratch_buffer_, text.data(), static_cast<int>(text.size()), 0, static_cast<int>(text.size()));
      hb_buffer_guess_segment_properties(scratch_buffer_);
      hb_shape(hb_, scratch_buffer_, nullptr, 0);

      unsigned int count = 0;
      const auto info = hb_buffer_get_glyph_infos(scratch_buffer_, &count);
      const auto position = hb_buffer_get_glyph_positions(scratch_buffer_, &count);
      line.glyphs.reserve(count);
      for (unsigned int i = 0; i < count; i++) {
        Glyph glyph{};
        glyph.id = info[i].codepoint;
        glyph.cluster = info[i].cluster;
        glyph.x_advance = static_cast<float>(position[i].x_advance) / 64.0f;
        glyph.y_advance = -static_cast<float>(position[i].y_advance) / 64.0f;
        glyph.x_offset = static_cast<float>(position[i].x_offset) / 64.0f;
        glyph.y_offset = -static_cast<float>(position[i].y_offset) / 64.0f;
        line.width += glyph.x_advance;
        line.glyphs.push_back(glyph);
      }
    }

    out.metrics.width = std::max(out.metrics.width, line.width);
    out.lines.push_back(std::move(line));
    if (end >= utf8.size())
      break;

    pos = end + 1;
  }

  out.metrics.height = static_cast<float>(out.lines.size()) * line_height;
  return out;
}

auto Font::GetOrShape(const std::string_view utf8, const float size) -> const CachedRun* {
  const auto wanted = static_cast<FT_F26Dot6>(std::lround(ClampSize(size) * 64.0f));
  const auto size_bits = static_cast<uint32_t>(wanted);
  const RunKeyView lookup{utf8, size_bits};

  if (const auto it = run_cache_.find(lookup); it != run_cache_.end())
    return &it->second;

  if (run_cache_.size() >= kMaxCacheEntries)
    run_cache_.clear();

  auto [it, _] = run_cache_.emplace(RunKey{std::string(utf8), size_bits}, ShapeUncached(utf8, size));
  return &it->second;
}

void Font::SetSize(const float size) {
  const auto wanted = static_cast<FT_F26Dot6>(std::lround(ClampSize(size) * 64.0f));
  if (wanted == current_)
    return;

  if (FT_Set_Char_Size(face_, 0, wanted, 72, 72) != 0) {
    if (face_->num_fixed_sizes > 0)
      FT_Select_Size(face_, 0);
  }

  hb_ft_font_changed(hb_);
  current_ = wanted;
}

auto Font::GetFamily() const -> const std::string& {
  return family_;
}

auto Font::GetPath() const -> const std::string& {
  return path_;
}

auto Font::GetMetrics(const float size) -> FontMetrics {
  SetSize(size);
  const auto& m = face_->size->metrics;
  FontMetrics out{};
  out.ascent = static_cast<float>(m.ascender) / 64.0f;
  out.descent = -static_cast<float>(m.descender) / 64.0f;
  out.line_height = static_cast<float>(m.height) / 64.0f;
  if (out.line_height <= 0.0f)
    out.line_height = out.ascent + out.descent;

  return out;
}

auto Font::Measure(const std::string_view utf8, const float size) -> Metrics {
  if (!utf8.empty() && utf8.size() <= 256)
    return GetOrShape(utf8, size)->metrics;

  return ShapeUncached(utf8, size).metrics;
}

auto Font::Shape(const std::string_view utf8, const float size) -> const std::vector<Line>& {
  if (!utf8.empty() && utf8.size() <= 256)
    return GetOrShape(utf8, size)->lines;

  scratch_run_ = ShapeUncached(utf8, size);
  return scratch_run_.lines;
}

auto Font::Rasterize(const uint32_t glyph, const float size) -> GlyphBitmap {
  SetSize(size);
  GlyphBitmap out{};
  if (FT_Load_Glyph(face_, glyph, FT_LOAD_RENDER | FT_LOAD_NO_HINTING) != 0)
    return out;

  const auto& slot = *face_->glyph;
  const auto& bitmap = slot.bitmap;
  if (bitmap.width == 0 || bitmap.rows == 0 || bitmap.buffer == nullptr)
    return out;

  out.width = static_cast<int>(bitmap.width);
  out.height = static_cast<int>(bitmap.rows);
  out.left = slot.bitmap_left;
  out.top = slot.bitmap_top;
  out.alpha.resize(static_cast<size_t>(out.width) * static_cast<size_t>(out.height));
  const auto pitch = std::abs(bitmap.pitch);
  for (int y = 0; y < out.height; y++) {
    // a negative pitch is a bitmap stored bottom-up
    const auto row = bitmap.pitch >= 0 ? y : out.height - 1 - y;
    const auto source = bitmap.buffer + static_cast<size_t>(row) * static_cast<size_t>(pitch);
    auto target = out.alpha.data() + static_cast<size_t>(y) * static_cast<size_t>(out.width);
    if (bitmap.pixel_mode == FT_PIXEL_MODE_MONO) {
      for (int x = 0; x < out.width; x++)
        target[x] = (source[x / 8] & (0x80 >> (x % 8))) != 0 ? 255 : 0;
    } else {
      std::copy(source, source + out.width, target);
    }
  }

  return out;
}
}  // namespace kura::text
