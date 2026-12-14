#include "util/depfile_generator.h"

namespace kura {
static auto EscapeDepPath(std::string_view path) -> std::string {
  std::string out;
  out.reserve(path.size() + 4);
  for (char c : path) {
    if (c == ' ' || c == '\t' || c == '#' || c == ':')
      out.push_back('\\');
    else if (c == '$')
      out.push_back('$');
    out.push_back(c);
  }
  return out;
}

void DepfileGenerator::GenerateDepfile(std::string* error) {
  for (size_t i = 0; i < targets_.size(); ++i) {
    if (i > 0)
      out() << ' ';
    out() << EscapeDepPath(targets_[i].string());
  }
  out() << ':';

  for (const auto& dep : deps_) {
    if (!dep.empty())
      out() << " \\\n  " << EscapeDepPath(dep.string());
  }

  out() << '\n';
}

void DepfileGenerator::Generate(std::ostream& out, const std::vector<fs::path> targets, std::set<fs::path> deps,
                                std::string* error) {
  DepfileGenerator gen(out, std::move(targets), std::move(deps));
  return gen.GenerateDepfile(error);
}

auto DepfileGenerator::Generate(const fs::path p, const std::vector<fs::path> targets, std::set<fs::path> deps,
                                std::string* error) -> bool {
  std::error_code ec{};
  if (p.has_parent_path())
    std::filesystem::create_directories(p.parent_path(), ec);

  std::ofstream out(p, std::ios::out | std::ios::trunc);
  if (!out) {
    if (error)
      *error = "can't write depfile `" + p.string() + "`";

    return false;
  }

  Generate(out, std::move(targets), std::move(deps), error);
  return true;
}
}  // namespace kura
