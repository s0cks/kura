#include <cstdlib>
#include <iomanip>
#include <jansson.h>
#include <rang.hpp>
#include <tuple>
#include <variant>

#include "cli/format.h"
#include "cmd/cmd.h"
#include "info/build_info.h"
#include "runtime/common.h"

namespace kura::cmd {
struct JsonDeleter {
  void operator()(json_t* doc) const noexcept {
    if (doc)
      json_decref(doc);
  }
};

using JsonPtr = std::unique_ptr<json_t, JsonDeleter>;

[[nodiscard]] static inline auto GetInfoJson() -> JsonPtr {
  JsonPtr doc(json_object());
  if (!doc)
    return nullptr;

  json_object_set_new(doc.get(), "version", json_string(kura_build_version()));
  json_object_set_new(doc.get(), "git_rev", json_string(kura_build_git_rev()));
  json_object_set_new(doc.get(), "git_branch", json_string(kura_build_git_branch()));
  json_object_set_new(doc.get(), "timestamp", json_string(kura_build_timestamp()));

  json_object_set_new(doc.get(), "compiler", json_string(kura_build_cxx_compiler()));
  json_object_set_new(doc.get(), "build_type", json_string(kura_build_type()));
  json_object_set_new(doc.get(), "build_target", json_string(kura_build_target_system()));
  json_object_set_new(doc.get(), "schema_hash", json_string(kura_build_schema_hash()));

  std::string llvm(kura_build_llvm_version());
  if (kura_build_llvm_assertions())
    llvm += " (+assertions)";
  json_object_set_new(doc.get(), "llvm", json_string(llvm.c_str()));

  return doc;
}

COMMAND_ARGS(info) {
  cmd.add_description("Print the runtime info");
  auto& color_group = cmd.add_mutually_exclusive_group();
  // clang-format off
  color_group.add_argument("-f", "--format")
    .default_value("pretty")
    .choices("plain", "colored", "pretty", "json", "jsonl")
    .action([&opts](const std::string& value) {
        const auto format = cli::ParseFormat(value);
        if(format)
          opts.format = format.value();
    });
  // clang-format on
}

struct StaticRow {
  std::string_view name;
  std::string value;
};

struct DynamicRow {
  std::string_view name;
  std::function<std::ostream&(std::ostream&)> value;
};

using Row = std::variant<StaticRow, DynamicRow>;

static inline constexpr auto GetRowName(const Row& rhs) -> std::string_view {
  if (const auto* row = std::get_if<StaticRow>(&rhs)) {
    return row->name;
  } else if (const auto* row = std::get_if<DynamicRow>(&rhs)) {
    return row->name;
  }

  return "";
}

struct Table {
  using Data = std::vector<Row>;

  Data data{};

  auto begin() const -> Data::const_iterator {
    return data.begin();
  }

  auto begin() -> Data::iterator {
    return data.begin();
  }

  auto end() const -> Data::const_iterator {
    return data.end();
  }

  auto end() -> Data::iterator {
    return data.end();
  }

  void Sort() {
    std::sort(begin(), end(), [](const Row& a, const Row& b) {
      return GetRowName(a) < GetRowName(b);
    });
  }
};

class TablePrinter {
 private:
  std::ostream& stream_;

  inline auto stream() const -> std::ostream& {
    return stream_;
  }

  static inline auto GetMaxName(const Table& rhs) -> int {
    size_t max = 1;
    for (const auto& r : rhs)
      max = std::max(max, GetRowName(r).length());
    return static_cast<int>(max) + 1;
  }

 public:
  explicit TablePrinter(std::ostream& stream) :
    stream_(stream) {}

  void operator()(const Table& table) const {
    const auto max_name = GetMaxName(table);
    for (const auto& row : table) {
      stream() << "  " << rang::style::bold << std::left << std::setw(max_name) << GetRowName(row)
               << rang::style::reset;
      if (const auto* r = std::get_if<StaticRow>(&row)) {
        stream() << r->value;
      } else if (const auto* r = std::get_if<DynamicRow>(&row)) {
        r->value(stream());
      }
      stream() << "\n";
    }
  }
};

template <const int JsonFlags>
static inline auto PrintInfo(std::ostream& ss, const JsonPtr& doc) -> int {
  ss << json_dumps(doc.get(), JsonFlags) << std::endl;
  return EXIT_SUCCESS;
}

static inline auto PrintInfo(std::ostream& ss) -> int {
  std::cout << rang::style::bold << rang::fg::magenta << "kura " << kura_build_version() << rang::style::reset << " ("
            << kura_build_git_rev() << ")\n";
  Table table{
      {
          StaticRow{
              "Branch",
              kura_build_git_branch(),
          },
          StaticRow{
              "Schema",
              kura_build_schema_hash(),
          },
          StaticRow{
              "Build Timestamp",
              kura_build_timestamp(),
          },
          StaticRow{
              "Target",
              kura_build_target_system(),
          },
          StaticRow{
              "Build Type",
              kura_build_type(),
          },
          StaticRow{
              "Compiler",
              kura_build_cxx_compiler(),
          },
          StaticRow{
              "LLVM",
              std::string(kura_build_llvm_version()) + (kura_build_llvm_assertions() ? " (+assertions)" : ""),
          },
      },
  };
  table.Sort();

  TablePrinter printer(std::cout);
  printer(table);
  return EXIT_SUCCESS;
}

COMMAND_FN(info) {
  switch (opts.format) {
    case cli::Format::kJson:
      return PrintInfo<JSON_SORT_KEYS | JSON_INDENT(2)>(std::cout, GetInfoJson());
    case cli::Format::kJsonl:
      return PrintInfo<JSON_SORT_KEYS | JSON_COMPACT>(std::cout, GetInfoJson());
    default:
      rang::setControlMode((opts.format == cli::Format::kPlain) ? rang::control::Off : rang::control::Auto);
      return PrintInfo(std::cout);
  }
}
}  // namespace kura::cmd
