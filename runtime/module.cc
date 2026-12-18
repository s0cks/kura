#include "runtime/module.h"

#include <sstream>

namespace kura {
auto Module::FindTypeDecl(const std::string_view rhs) const -> expr::TypeDecl* {
  for (auto* decl : types) {
    if (decl->GetName() == rhs)
      return decl;
  }

  return nullptr;
}

auto Module::VisitFunctions(const std::function<bool(Function*)> vis) -> bool {
  for (const auto func : functions) {
    if (!vis(func))
      return false;
  }
  return true;
}

auto Module::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Module(";
  ss << "name=" << name;
  ss << "view=" << (HasView() ? view->ToString() : "") << ",";
  if (!functions.empty()) {
    ss << ", functions=[";
    for (auto idx = 0; idx < functions.size(); idx++) {
      ss << functions[idx]->ToString();
      if (idx < functions.size() - 1)
        ss << ",";
    }
    ss << "]";
  }
  ss << ")";
  return ss.str();
}
}  // namespace kura
