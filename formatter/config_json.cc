#include <iostream>
#include <jansson.h>

#include "common.h"
#include "formatter/config.h"

namespace kura::fmt {

#define DEFINE_GETTER(Name, CType, JsonType)                                                       \
  static inline auto Get##Name(json_t* doc, const std::string_view name) -> std::optional<CType> { \
    KASSERT(doc);                                                                                  \
    json_t* value = json_object_get(doc, name.data());                                             \
    if (value) {                                                                                   \
      if (json_is_##JsonType(value))                                                               \
        return json_##JsonType##_value(value);                                                     \
    }                                                                                              \
    return std::nullopt;                                                                           \
  }

DEFINE_GETTER(Int, int, integer);
DEFINE_GETTER(Bool, bool, boolean);
#undef DEFINE_GETTER

static inline auto GetString(json_t* doc, const std::string_view name) -> std::optional<std::string_view> {
  if (!doc)
    return std::nullopt;

  json_t* value = json_object_get(doc, name.data());
  if (!value || !json_is_string(value))
    return std::nullopt;

  return json_string_value(value);
}

static inline auto GetIndentStyle(json_t* doc, const std::string_view name) -> std::optional<IndentStyle> {
  KASSERT(doc);
  json_t* value = json_object_get(doc, name.data());
  if (value) {
    if (json_is_string(value))
      return ParseIndentStyle(json_string_value(value));
  }

  return std::nullopt;
}

auto ParseConfigJson(const std::string_view data, Config& config) -> bool {
  json_error_t error{};
  json_t* doc = json_loads(data.data(), JSON_REJECT_DUPLICATES, &error);
  if (!doc)
    return false;

  if (const auto indent_style = GetIndentStyle(doc, Config::kKeyIndentStyle))
    config.indent_style = (*indent_style);

  if (const auto max_width = GetInt(doc, Config::kKeyMaxWidth))
    config.max_width = (*max_width);

  if (const auto indent_size = GetInt(doc, Config::kKeyIndentSize))
    config.indent_size = (*indent_size);

  if (const auto types_first = GetInt(doc, Config::kKeyTypesFirst))
    config.types_first = (*types_first);

  if (const auto insert_final_newline = GetBool(doc, Config::kKeyInsertFinalNewline))
    config.insert_final_newline = (*insert_final_newline);

  if (const auto charset = GetString(doc, Config::kKeyCharset))
    config.charset = (*charset);

  return false;
}
}  // namespace kura::fmt
