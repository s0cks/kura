#include <filesystem>
#include <fstream>
#include <iomanip>
#include <rang.hpp>

#include "cmd/cmd.h"
#include "explain/index.h"
#include "explain/renderer.h"
#include "explain/suggest.h"
#include "util/editorconfig_wrapper.h"

namespace kura::cmd {
namespace fs = std::filesystem;

using namespace kura::explain;

static inline auto GetLastErrorCodePath() -> fs::path {
  const auto current_workdir = fs::weakly_canonical(fs::current_path());
  const auto hash = std::hash<std::string>{}(current_workdir.string());

  fs::path cache_dir;
  if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg && *xdg) {
    cache_dir = fs::path(xdg) / "kura";
  } else if (const char* home = std::getenv("HOME"); home && *home) {
    cache_dir = fs::path(home) / ".cache" / "kura";
  } else {
    cache_dir = fs::temp_directory_path() / "kura";
  }

  std::error_code ec;
  fs::create_directories(cache_dir, ec);

  return cache_dir / std::format("last_{:016x}.txt", hash);
}

COMMAND_ARGS(explain) {
  cmd.add_description("Explain an error");
#ifdef KURA_HAS_EDITORCONFIG
  RegisterEditorconfigArgs(cmd, opts);
#endif  // KURA_HAS_EDITORCONFIG
  RegisterPagerArgs(cmd, opts);

  auto& o = opts.explain;
  // clang-format off
  cmd.add_argument("error_code")
    .nargs(argparse::nargs_pattern::optional)
    .action([&o](const std::string& value) {
      o.code = value;
      std::ranges::transform(o.code, o.code.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
      });
    })
    .store_into(o.code);
  cmd.add_argument("-f", "--format")
      .default_value("pretty")
      .choices("plain", "pretty")
      .action([&opts](const std::string& value) {
        const auto format = cli::ParseFormat(value);
        if (format)
          opts.format = format.value();
      });
  cmd.add_argument("--list")
    .flag()
    .default_value(false)
    .store_into(o.is_list);
  cmd.add_argument("--last")
    .flag()
    .default_value(false)
    .implicit_value(true)
    .store_into(o.is_last);
  // clang-format on
}

COMMAND_FN(explain) {
  const auto color_mode = (opts.format == cli::Format::kPlain) ? rang::control::Off : rang::control::Auto;
  rang::setControlMode(color_mode);

  RenderOptions render_opts{
      .color = color_mode,
      .tab_width = 2,
      .base_indent = 1,
      .nerd_icons = opts.format == cli::Format::kPretty,
  };

#ifdef KURA_HAS_EDITORCONFIG
  if (opts.editorconfig) {
    try {
      auto props = ::kura::parse_editorconfig("explain.kui");
      if (auto it = props.find("indent_size"); it != props.end()) {
        long long parsed_indent = 0;
        const auto& val = it->second;
        auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), parsed_indent);
        if (ec == std::errc{} && ptr == val.data() + val.size() && parsed_indent >= 0)
          render_opts.tab_width = static_cast<decltype(render_opts.tab_width)>(parsed_indent);
      }
    } catch (const std::exception& e) {
      std::cerr << e.what() << '\n';
      return 1;
    }
  }
#endif  // KURA_HAS_EDITORCONFIG

  auto& o = opts.explain;
  if (o.is_list) {
    list_error_codes(render_opts);
    return EXIT_SUCCESS;
  }

  if (o.is_last || o.code.empty()) {
    const auto filename = GetLastErrorCodePath();
    std::ifstream file(filename);
    if (!file.is_open()) {
      std::cerr << rang::style::bold << rang::fg::cyan << "note: " << rang::style::reset << rang::fg::reset
                << "no diagnostics recorded from the last run (everything compiled cleanly)\n";
      return EXIT_SUCCESS;
    }

    RenderOptions buf_opts = render_opts;
    if (buf_opts.color == rang::control::Auto) {
      buf_opts.color = stdout_is_tty() ? rang::control::Force : rang::control::Off;
      buf_opts.nerd_icons = opts.format == cli::Format::kPretty;
    }

    std::ostringstream combined_out{};
    TerminalRenderer renderer(combined_out, buf_opts);

    std::vector<std::string> missing{};
    std::string json_line{};
    size_t rendered_count = 0;

    while (std::getline(file, json_line)) {
      if (!json_line.empty() && json_line.back() == '\r')
        json_line.pop_back();
      if (json_line.empty())
        continue;

      json_error_t jerr{};
      json_t* root = json_loads(json_line.c_str(), 0, &jerr);
      if (!root) {
        std::cerr << rang::style::bold << rang::fg::red << "error" << rang::style::reset << rang::fg::reset
                  << ": corrupted diagnostic entry in `" << filename.string() << "`\n";
        continue;
      }

      const char* raw_code = json_string_value(json_object_get(root, "code"));
      std::string code = raw_code ? raw_code : "";
      std::ranges::transform(code, code.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
      });

      const auto explanation = load_explanation(code);
      if (!explanation) {
        if (!code.empty())
          missing.push_back(std::move(code));
        json_decref(root);
        continue;
      }

      if (rendered_count == 0) {
        combined_out << '\n';
      } else {
        renderer.render_separator();
      }

      renderer.render_fragment(explanation->text, root);
      rendered_count++;
      json_decref(root);
    }

    if (rendered_count == 0 && missing.empty()) {
      std::cerr << rang::style::bold << rang::fg::cyan << "note: " << rang::style::reset << rang::fg::reset
                << "no diagnostics recorded from the last run (everything compiled cleanly)\n";
      return EXIT_SUCCESS;
    }

    if (rendered_count > 0) {
      if (opts.pager) {
        render_with_pager(combined_out.str());
      } else {
        std::cout << combined_out.str();
        std::cout.flush();
      }
    }

    for (const auto& m : missing) {
      std::cerr << rang::style::bold << rang::fg::red << "error" << rang::style::reset << rang::fg::reset
                << ": unknown error code: `" << m << "`\n";

      auto suggestions = suggest_error_codes(m);
      print_suggestions(std::cerr, suggestions.span());
    }

    return missing.empty() ? EXIT_SUCCESS : EXIT_FAILURE;
  }

  // Explicit error code path: `kurac explain K0034`
  const auto explanation = load_explanation(o.code);
  if (!explanation) {
    std::cerr << rang::style::bold << rang::fg::red << "error" << rang::style::reset << rang::fg::reset
              << ": unknown error code: `" << o.code << "`\n";

    auto suggestions = suggest_error_codes(o.code);
    print_suggestions(std::cerr, suggestions.span());
    return EXIT_FAILURE;
  }

  if (opts.pager) {
    RenderOptions buf_opts = render_opts;
    if (buf_opts.color == rang::control::Auto) {
      buf_opts.color = stdout_is_tty() ? rang::control::Force : rang::control::Off;
      buf_opts.nerd_icons = opts.format == cli::Format::kPretty;
    }

    std::ostringstream buf{};
    TerminalRenderer renderer(buf, buf_opts);
    renderer.render(explanation->text);

    render_with_pager(buf.str(), buf_opts);
  } else {
    TerminalRenderer renderer(std::cout, render_opts);
    renderer.render(explanation->text);
  }

  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
