#include <memory>

#include "match.h"
#include "util.h"

#include "kura/text.h"

namespace kura::text {
FontLibrary::FontLibrary() {
  if (FT_Init_FreeType(&ft_) != 0)
    ft_ = nullptr;
}

FontLibrary::~FontLibrary() {
  resolved_.clear();
  fonts_.clear();
  if (ft_ != nullptr)
    FT_Done_FreeType(ft_);
}

auto FontLibrary::FindExact(const std::string& name) -> Font* {
  const auto lower = Lower(name);
  if (const auto it = files_.find(lower); it != files_.end()) {
    Match match{};
    match.path = it->second;
    if (const auto font = Open(match, name))
      return font;
  }

#ifdef KURA_TEXT_HAS_FONTCONFIG

  Match match{};
  if (MatchWithFontconfig(name, &match)) {
    const auto found =
        IsGeneric(lower) || std::find(match.matched.begin(), match.matched.end(), lower) != match.matched.end();
    if (found)
      return Open(match, name);
  }

#endif

  return nullptr;
}

auto FontLibrary::FindDefault() -> Font* {
#ifdef KURA_TEXT_HAS_FONTCONFIG

  Match match{};
  if (MatchWithFontconfig("", &match)) {
    if (const auto font = Open(match, ""))
      return font;
  }

#endif

  Match well_known{};
  if (MatchWellKnown(&well_known))
    return Open(well_known, "");

  return nullptr;
}

auto FontLibrary::Open(const Match& match, const std::string& family) -> Font* {
  if (ft_ == nullptr)
    return nullptr;

  const auto key = match.path + "#" + std::to_string(match.index);
  if (const auto it = fonts_.find(key); it != fonts_.end())
    return it->second.get();

  auto f = std::unique_ptr<Font>(new Font());
  if (FT_New_Face(ft_, match.path.c_str(), match.index, &f->face_) != 0) {
    f->face_ = nullptr;
    return nullptr;
  }

  if (FT_Select_Charmap(f->face_, FT_ENCODING_UNICODE) != 0 && f->face_->num_charmaps > 0)
    FT_Set_Charmap(f->face_, f->face_->charmaps[0]);

  f->hb_ = hb_ft_font_create_referenced(f->face_);
  if (f->hb_ == nullptr)
    return nullptr;

  hb_ft_font_set_load_flags(f->hb_, FT_LOAD_NO_HINTING);
  f->path_ = match.path;
  f->family_ = f->face_->family_name != nullptr ? f->face_->family_name : family;
  f->SetSize(16.0f);

  const auto raw = f.get();
  fonts_[key] = std::move(f);
  return raw;
}

void FontLibrary::AddFile(const std::string_view family, std::string path) {
  files_[Lower(Trim(family))] = std::move(path);
}

auto FontLibrary::Find(const std::string_view family) -> Font* {
  const auto key = Lower(Trim(family));
  if (const auto it = resolved_.find(key); it != resolved_.end())
    return it->second.font;

  Font* font = nullptr;
  for (const auto& name : SplitFamilies(family)) {
    if ((font = FindExact(name)) != nullptr)
      break;
  }

  const auto asked = !SplitFamilies(family).empty();
  auto fallback = false;
  if (font == nullptr) {
    font = FindDefault();
    fallback = asked && font != nullptr;
  }

  resolved_[key] = {font, fallback};
  return font;
}

auto FontLibrary::IsFallback(const std::string_view family) -> bool {
  Find(family);
  return resolved_[Lower(Trim(family))].fallback;
}
}  // namespace kura::text
