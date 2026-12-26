#ifndef KURA_TEXT_MATCH_H
#define KURA_TEXT_MATCH_H

#include <string>

#include "kura/text.h"

#ifdef KURA_TEXT_HAS_FONTCONFIG
#include <fontconfig/fontconfig.h>
#endif

namespace kura::text {

auto MatchWellKnown(Match* out) -> bool;

#ifdef KURA_TEXT_HAS_FONTCONFIG
auto MatchWithFontconfig(const std::string& family, Match* out) -> bool;
#endif  // KURA_TEXT_HAS_FONTCONFIG

}  // namespace kura::text

#endif  // KURA_TEXT_MATCH_H
