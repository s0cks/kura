#include "match.h"

#include <filesystem>
#include <string>
#include <string_view>

#include "util.h"

#ifdef KURA_TEXT_HAS_FONTCONFIG
#include <fontconfig/fontconfig.h>
#endif

namespace kura::text {
#ifdef KURA_TEXT_HAS_FONTCONFIG

auto MatchWithFontconfig(const std::string& family, Match* out) -> bool {
  const auto pattern = FcPatternCreate();
  if (pattern == nullptr)
    return false;

  const auto query = family.empty() ? std::string("sans-serif") : family;
  FcPatternAddString(pattern, FC_FAMILY, reinterpret_cast<const FcChar8*>(query.c_str()));
  FcConfigSubstitute(nullptr, pattern, FcMatchPattern);
  FcDefaultSubstitute(pattern);

  FcResult result{};
  const auto font = FcFontMatch(nullptr, pattern, &result);
  FcPatternDestroy(pattern);
  if (font == nullptr)
    return false;

  auto ok = false;
  FcChar8* file = nullptr;
  if (FcPatternGetString(font, FC_FILE, 0, &file) == FcResultMatch && file != nullptr) {
    out->path = reinterpret_cast<const char*>(file);
    int index = 0;
    if (FcPatternGetInteger(font, FC_INDEX, 0, &index) == FcResultMatch)
      out->index = index;

    FcChar8* name = nullptr;
    for (int i = 0; FcPatternGetString(font, FC_FAMILY, i, &name) == FcResultMatch; i++)
      out->matched.emplace_back(Lower(reinterpret_cast<const char*>(name)));

    ok = true;
  }

  FcPatternDestroy(font);
  return ok;
}

#endif  // KURA_TEXT_HAS_FONTCONFIG

auto MatchWellKnown(Match* out) -> bool {
  static constexpr const char* kPaths[] = {

#if defined(__linux__) || defined(__FreeBSD__)

      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/TTF/DejaVuSans.ttf",
      "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
      "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
      "/usr/share/fonts/noto/NotoSans-Regular.ttf",
      "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",

#elif defined(__APPLE__)

      "/System/Library/Fonts/Supplemental/Arial.ttf",
      "/System/Library/Fonts/Helvetica.ttc",
      "/Library/Fonts/Arial.ttf",

#elif defined(_WIN32)

      "C:/Windows/Fonts/segoeui.ttf",
      "C:/Windows/Fonts/arial.ttf",

#else
#error "unsupported operating system"
#endif

  };

  std::error_code ec{};
  for (const auto path : kPaths) {
    if (std::filesystem::exists(path, ec)) {
      out->path = path;
      out->index = 0;
      return true;
    }
  }

  return false;
}
}  // namespace kura::text
