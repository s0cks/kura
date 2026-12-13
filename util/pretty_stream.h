#ifndef KURA_PRETTY_STREAM_H
#define KURA_PRETTY_STREAM_H

#include <chrono>
#include <cmath>
#include <format>
#include <iostream>
#include <rang.hpp>
#include <streambuf>
#include <string>
#include <string_view>

namespace nf {
static constexpr const auto kInfo = "";
static constexpr const auto kError = "";
static constexpr const auto kWarning = "";
static constexpr const auto kCheck = "";
}  // namespace nf

namespace kura {

template <typename Rep, typename Period>
static inline std::string PrettyDuration(std::chrono::duration<Rep, Period> d) {
  using namespace std::chrono;
  auto ns = duration_cast<nanoseconds>(d).count();

  if (ns < 0)
    return "-" + PrettyDuration(-d);
  else if (ns < 1'000) {
    return std::format("{}ns", ns);
  } else if (ns < 1'000'000) {
    const double us = ns / 1e3;
    if (std::round(us * 100.0) == std::round(us) * 100.0)
      return std::format("{:.0f}µs", us);
    return std::format("{:.2f}µs", us);
  } else if (ns < 1'000'000'000) {
    const double ms = ns / 1e6;
    if (std::round(ms * 100.0) == std::round(ms) * 100.0)
      return std::format("{:.0f}ms", ms);
    return std::format("{:.2f}ms", ms);
  } else if (ns < 60'000'000'000LL) {
    const double s = ns / 1e9;
    if (std::round(s * 100.0) == std::round(s) * 100.0)
      return std::format("{:.0f}s", s);
    return std::format("{:.2f}s", s);
  }

  auto mins = duration_cast<minutes>(d);
  auto secs = duration_cast<seconds>(d - mins);
  return std::format("{}m {}s", mins.count(), secs.count());
}

// TODO(@s0cks): busted
class pretty_streambuf : public std::streambuf {
 private:
  std::streambuf* dest_;

 protected:
  int_type overflow(int_type ch) override {
    if (ch == traits_type::eof())
      return traits_type::not_eof(ch);
    return dest_->sputc(traits_type::to_char_type(ch));
  }

  int sync() override {
    return dest_->pubsync();
  }

 public:
  pretty_streambuf(std::streambuf* dest) :
    dest_(dest) {}
  ~pretty_streambuf() override = default;
};

class pretty_ostream : public pretty_streambuf, public std::ostream {
 public:
  explicit pretty_ostream(std::ostream& stream) :
    pretty_streambuf(stream.rdbuf()),
    std::ostream(static_cast<std::streambuf*>(this)) {}
  ~pretty_ostream() override = default;

  inline auto reset() -> pretty_ostream& {
    (*this) << rang::style::reset << rang::fg::reset << rang::bg::reset;
    return *this;
  }

  inline auto style_reset() -> pretty_ostream& {
    (*this) << rang::style::reset;
    return *this;
  }

#define DEFINE_STYLE_OP(Name)             \
  inline auto Name() -> pretty_ostream& { \
    (*this) << rang::style::Name;         \
    return *this;                         \
  }

  DEFINE_STYLE_OP(dim);
  DEFINE_STYLE_OP(bold);
  DEFINE_STYLE_OP(italic);
  DEFINE_STYLE_OP(underline);
#undef DEFINE_STYLE_OP

  inline auto fg_reset() -> pretty_ostream& {
    (*this) << rang::fg::reset;
    return *this;
  }

#define DEFINE_FG(Name)                                  \
  inline auto Name() -> pretty_ostream& {                \
    (*this) << rang::fg::Name;                           \
    return *this;                                        \
  }                                                      \
  inline auto bold_##Name() -> pretty_ostream& {         \
    (*this) << rang::style::bold << rang::fg::Name;      \
    return *this;                                        \
  }                                                      \
  inline auto italic_##Name() -> pretty_ostream& {       \
    (*this) << rang::style::italic << rang::fg::Name;    \
    return *this;                                        \
  }                                                      \
  inline auto dim_##Name() -> pretty_ostream& {          \
    (*this) << rang::style::dim << rang::fg::Name;       \
    return *this;                                        \
  }                                                      \
  inline auto underline_##Name() -> pretty_ostream& {    \
    (*this) << rang::style::underline << rang::fg::Name; \
    return *this;                                        \
  }

  DEFINE_FG(red);
  DEFINE_FG(green);
  DEFINE_FG(blue);
  DEFINE_FG(yellow);
  DEFINE_FG(magenta);
  DEFINE_FG(black);
#undef DEFINE_FG

  inline auto error(const std::string_view message = "error", const bool use_nf = true) -> pretty_ostream& {
    bold_red();
    if (use_nf)
      (*this) << nf::kError << " ";
    (*this) << message;
    return reset();
  }
};
}  // namespace kura

#endif  // KURA_PRETTY_STREAM_H
