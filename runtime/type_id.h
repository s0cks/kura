#ifndef KURA_TYPE_ID_H
#define KURA_TYPE_ID_H

#include <cstdint>

#include "heap/color_model.h"

namespace kura {
#define FOR_EACH_TYPE(V) \
  V(Bool)                \
  V(None)                \
  V(Number)              \
  V(Int)                 \
  V(Float)               \
  V(String)              \
  V(Property)            \
  V(Record)              \
  V(Seq)                 \
  V(Px)                  \
  V(Pct)                 \
  V(Fr)                  \
  V(Vec2)                \
  V(Vec3)                \
  V(Rect)                \
  FOR_EACH_COLOR_MODEL(V)

using TypeId = uint64_t;

// clang-format off
enum BuiltinTypes : TypeId {
  kInvalidType = 0,
  kAnyType,
#define DEFINE_TYPE(Name) k##Name##Type,
  FOR_EACH_TYPE(DEFINE_TYPE)
#undef DEFINE_TYPE
  kTupleType,
  kTotalNumberOfBuiltinTypes,
};
// clang-format on
static constexpr const uint64_t kBuiltinTypePadding = 100;
static constexpr const uint64_t kFirstTypeIdAfterBuiltins = kTotalNumberOfBuiltinTypes + kBuiltinTypePadding;

static inline constexpr auto IsBuiltinType(const TypeId id) -> bool {
  return id > 0 && id < kFirstTypeIdAfterBuiltins;
}

static inline constexpr auto IsRuntimeType(const TypeId id) -> bool {
  return id > kFirstTypeIdAfterBuiltins;
}

static inline constexpr auto IsColorType(const TypeId id) -> bool {
  switch (id) {
#define DEFINE_CASE(Name) \
  case k##Name##Type:     \
    return true;

    FOR_EACH_COLOR_MODEL(DEFINE_CASE)
#undef DEFINE_CASE
    default:
      return false;
  }
}
}  // namespace kura

#endif  // KURA_TYPE_ID_H
