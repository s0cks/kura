#ifndef KURA_DOC_H
#define KURA_DOC_H

#include <memory>
#include <string_view>
#include <variant>
#include <vector>

namespace doc {
struct Node;
using NodePtr = std::shared_ptr<Node>;

struct Nil {};

struct Text {
  std::string text;
};

struct Line {
  bool soft = true;
  bool hard = false;
};

struct BreakIf {
  NodePtr when_break;
  NodePtr when_flat;
};

struct Indent {
  int amount;
  NodePtr node;
};

struct Concat {
  std::vector<NodePtr> nodes;
};

struct Group {
  NodePtr node;
};

struct Node {
  std::variant<Nil, Text, Line, BreakIf, Indent, Concat, Group> value;
};

static inline auto NewEmpty() -> NodePtr {
  return std::make_shared<Node>(Nil{});
}

static inline auto NewText(const std::string_view text) -> NodePtr {
  return std::make_shared<Node>(Text{std::string(text)});
}

static inline auto NewLine(const bool soft = true, const bool hard = false) -> NodePtr {
  return std::make_shared<Node>(Line{soft, hard});
}

static inline auto NewSoftLine() -> NodePtr {
  return NewLine(false);
}

static inline auto NewHardLine() -> NodePtr {
  return NewLine(true, true);
}

static inline auto NewBreakIf(NodePtr broken, NodePtr flat) -> NodePtr {
  return std::make_shared<Node>(BreakIf{broken, flat});
}

static inline auto NewIndent(const int amt, NodePtr value) -> NodePtr {
  if (amt == 0)
    return value;

  return std::make_shared<Node>(Indent{amt, value});
}

static inline auto NewConcat(const std::vector<NodePtr> values) -> NodePtr {
  return std::make_shared<Node>(Concat{values});
}

static inline auto NewGroup(NodePtr node) -> NodePtr {
  return std::make_shared<Node>(Group{node});
}

static inline auto NewGroup(const std::vector<NodePtr> values) -> NodePtr {
  return NewGroup(NewConcat(std::move(values)));
}

static inline auto Quote(NodePtr body, const bool single = false) -> NodePtr {
  const auto quote = single ? NewText("'") : NewText("\"");
  return NewConcat({
      quote,
      body,
      quote,
  });
}

static inline auto DoubleQuote(NodePtr rhs) -> NodePtr {
  return Quote(rhs, false);
}

static inline auto SingleQuote(NodePtr rhs) -> NodePtr {
  return Quote(rhs, true);
}

using NodeList = std::vector<NodePtr>;

struct Parts {
  NodeList nodes{};

  auto front() const -> const NodeList::value_type& {
    return nodes.front();
  }

  auto begin() -> NodeList::iterator {
    return nodes.begin();
  }

  auto begin() const -> NodeList::const_iterator {
    return nodes.begin();
  }

  auto end() -> NodeList::iterator {
    return nodes.end();
  }

  auto end() const -> NodeList::const_iterator {
    return nodes.end();
  }

  auto empty() const -> bool {
    return nodes.empty();
  }

  inline void reserve(const NodeList::size_type rhs) {
    nodes.reserve(rhs);
  }

  inline void push_back(const NodeList::value_type& rhs) {
    nodes.push_back(rhs);
  }

  inline void push_back(NodeList::value_type&& rhs) {
    nodes.push_back(std::forward<NodeList::value_type&&>(rhs));
  }

  inline void push_back(const std::string_view rhs) {
    nodes.push_back(NewText(rhs));
  }

  operator NodePtr() const {
    if (nodes.empty())
      return NewEmpty();

    return NewGroup(std::move(nodes));
  }

  operator NodeList&() {
    return nodes;
  }

  operator const NodeList&() const {
    return nodes;
  }
};
}  // namespace doc

#endif  // KURA_DOC_H
