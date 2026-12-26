#ifndef KURA_COMPILER_PASS_H
#define KURA_COMPILER_PASS_H

#include <concepts>
#include <iostream>
#include <ostream>
#include <rang.hpp>
#include <string>
#include <string_view>

#include "diagnostic/diagnostic.h"

namespace kura {
#define DECLARE_PASS_TYPE(Name)                                    \
 public:                                                           \
  auto Run() -> PassResult override;                               \
  static inline constexpr auto GetPassName() -> std::string_view { \
    return #Name;                                                  \
  }

#define DECLARE_SIMPLE_PASS_TYPE(Name)                   \
  class Name : Pass {                                    \
   public:                                               \
    explicit Name(FlowGraph* owner) :                    \
      Pass(owner) {}                                     \
    ~Name() = default;                                   \
                                                         \
    DECLARE_PASS_TYPE(Name);                             \
                                                         \
   public:                                               \
    static inline auto Execute(FlowGraph* rhs) -> bool { \
      Name cse(rhs);                                     \
      return cse.Run();                                  \
    }                                                    \
  };

#define SIMPLE_PASS_FN(Name) auto Name::Run() -> PassResult

struct PassResult {
  enum Status {
    kChanged = 0,
    kUnchanged,
    kWarning,
    kError,
  };

  friend auto operator<<(std::ostream& stream, const Status& rhs) -> std::ostream& {
    switch (rhs) {
      case kUnchanged:
        return stream << "unchanged";
      case kChanged:
        return stream << "changed";
      case kWarning:
        return stream << "warning";
      case kError:
        return stream << "error";
      default:
        return stream << "unknown";
    }
  }

  Status status = kUnchanged;
  std::string message{};
  DiagnosticList diagnostics{};

  PassResult(Status s = kUnchanged, std::string m = {}) :
    status(s),
    message(m) {}
  PassResult(const bool changed, std::string m = {}) :
    PassResult(changed ? kChanged : kUnchanged, std::move(m)) {}
  ~PassResult() = default;

  auto IsUnchanged() const -> bool {
    return status == kUnchanged;
  }

  auto IsChanged() const -> bool {
    return status == kChanged;
  }

  inline auto IsOk() const -> bool {
    return IsChanged() || IsUnchanged();
  }

  auto IsWarning() const -> bool {
    return status == kWarning;
  }

  auto IsError() const -> bool {
    return status == kError;
  }

  inline operator bool() const {
    return IsChanged();
  }

  friend auto operator<<(std::ostream& stream, const PassResult& rhs) -> std::ostream& {
    stream << rang::style::bold;
    switch (rhs.status) {
      case Status::kUnchanged:
      case Status::kChanged:
        stream << rang::fg::gray;
        stream << rhs.status;
        stream << rang::fg::reset << rang::style::reset;
        return stream;

      case Status::kWarning:
        stream << rang::fg::yellow;
        stream << rhs.status;
        stream << rang::style::reset << rang::fg::reset;
        break;

      case Status::kError:
        stream << rang::fg::red;
        stream << rhs.status;
        stream << rang::style::reset << rang::fg::reset;
        break;

      default:
        stream << rang::fgB::gray;
        stream << rhs.status;
        stream << rang::style::reset << rang::fg::reset;
        break;
    }

    if (!rhs.message.empty())
      stream << ": " << rhs.message;
    return stream;
  }
};

class FlowGraph;
class Pass {
 protected:
  FlowGraph* owner_;

  explicit Pass(FlowGraph* owner) :
    owner_(owner) {}

 public:
  virtual ~Pass() = default;

  auto GetOwner() const -> FlowGraph* {
    return owner_;
  }

  virtual auto Run() -> PassResult = 0;
};

template <typename P>
concept IsPass = requires(P pass) {
  { P::GetPassName() } -> std::convertible_to<std::string_view>;
  { pass.Run() } -> std::convertible_to<PassResult>;
};

template <IsPass P>
static inline auto RunPass(FlowGraph* owner, const bool default_value = true) -> bool {
  if (!owner)
    return default_value;

  PassResult result = P::Execute(owner);
  if (!result.IsOk()) {
    std::cerr << result << std::endl;
    return result.IsError();
  }

  return result.IsChanged();
}
}  // namespace kura

#endif  // KURA_COMPILER_PASS_H
