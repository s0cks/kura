#include <jansson.h>
#include <rang.hpp>

#include "cmd.h"
#include "noesis.h"

namespace noesis::cmd {
COMMAND_ARGS(Info) {
  AddOutputFormatArg(cmd, opts);
}

static inline void PrintInfo(std::ostream& stream, const bool color, const bool nf) {
  rang::setControlMode(color ? rang::control::Auto : rang::control::Off);
  stream << rang::fgB::magenta << rang::style::bold << "noesis v" << NOESIS_VERSION << rang::fg::reset
         << rang::style::reset << "\n";
}

struct JsonDeleter {
  void operator()(json_t* doc) const {
    if (doc)
      json_decref(doc);
  }
};

using JsonPtr = std::unique_ptr<json_t, JsonDeleter>;

static inline void PrintJsonInfo(std::ostream& stream, const int flags) {
  auto doc = JsonPtr(json_object());
  json_object_set_new(doc.get(), "version", json_string(NOESIS_VERSION));

  stream << json_dumps(doc.get(), flags);
}

COMMAND_FN(Info) {
  switch (opts.out_format) {
    case kPlain:
      return PrintInfo(std::cout, false, false);
    case kColored:
      return PrintInfo(std::cout, true, false);
    case kPretty:
      return PrintInfo(std::cout, true, true);
    case kJson:
      return PrintJsonInfo(std::cout, JSON_INDENT(2));
    case kJsonl:
      return PrintJsonInfo(std::cout, JSON_COMPACT);
    default:
      return;
  }
}
}  // namespace noesis::cmd
