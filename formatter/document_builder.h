#ifndef KURA_DOCUMENT_BUILDER_H
#define KURA_DOCUMENT_BUILDER_H

#include <concepts>
#include <ranges>

#include "formatter/config.h"
#include "formatter/document.h"

namespace kura::fmt {
template <typename T>
concept HasDocComment = requires(T value) {
  { value.doc } -> std::convertible_to<const syntax::DocComment&>;
};

template <typename T>
concept HasDirectives = requires(const T value) {
  { value.directives } -> std::convertible_to<const std::vector<syntax::Node*>&>;
};

using NodeList = std::vector<NodePtr>;

class DocumentBuilder {
 private:
  Config config_{};
  const syntax::SourceFile& source_;

  inline auto ShouldOrderTypesFirst() const -> bool {
    return config_.types_first;
  }

  inline auto GetTabWidth() const -> int {
    return config_.indent_size;
  }

#define DECLARE_LOWER_FN(Name) auto Lower##Name(const syntax::Name& rhs) -> NodePtr;
  FOR_EACH_NODE(DECLARE_LOWER_FN);
#undef DECLARE_LOWER_FN

  template <typename T, typename ListType>
  inline void LowerAllOfType(NodeList& parts, const ListType& items) {
    for (const auto& item : items) {
      if (const auto* use_node = item->template As<T>())
        parts.push_back(Lower(*use_node));
    }
  }

  template <HasDocComment T>
  inline void LowerDocCommentIfExists(NodeList& parts, const T& rhs) {
    if (rhs.doc.IsEmpty())
      return;

    parts.push_back(Lower(rhs.doc));
    parts.push_back(NewHardLine());
  }

  template <HasDirectives T>
  inline void LowerDirectivesIfExists(NodeList& parts, const T& rhs) {
    if (rhs.directives.empty())
      return;

    for (const auto* dir : rhs.directives) {
      parts.push_back(Lower(*dir));
      parts.push_back(NewLine(true, true));
    }
  }

 public:
  explicit DocumentBuilder(const syntax::SourceFile& source, const Config config = {}) :
    source_(source),
    config_(std::move(config)) {}
  ~DocumentBuilder() = default;

  auto Lower(const syntax::Node& node) -> NodePtr;
};
}  // namespace kura::fmt

#endif  // KURA_DOCUMENT_BUILDER_H
