#ifndef DJOT_RENDERER_H
#define DJOT_RENDERER_H

#include <concepts>

#include "djot.h"

namespace djot {
template <typename T>
concept HasEmit = requires(T value, const DocumentPtr doc) {
  { value.Emit(doc) } -> std::convertible_to<std::string>;
};

template <HasEmit Renderer, typename Options>
static inline auto Render(const Block& block, const Options opts) -> std::string {
  return Renderer(opts).Emit(block);
}

template <HasEmit Renderer, typename Options>
static inline auto Render(const DocumentPtr& doc, const Options opts) -> std::string {
  return Renderer(opts).Emit(doc);
}

#define DEFINE_TO(Target)                                                              \
  auto To##Target(const DocumentPtr& doc, const Target##Options opts) -> std::string { \
    return Render<Target##Emitter>(doc, std::move(opts));                              \
  }                                                                                    \
  auto To##Target(const Block& block, const Target##Options opts) -> std::string {     \
    return Render<Target##Emitter>(block, std::move(opts));                            \
  }
}  // namespace djot

#endif  // DJOT_RENDERER_H
