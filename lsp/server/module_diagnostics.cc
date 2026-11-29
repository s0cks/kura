#include <format>

#include "frontend/module/mount.h"
#include "lsp/server/server.h"
#include "lsp/uri.h"

namespace kura::lsp {
auto Server::EditorFileSystem::Read(const std::filesystem::path& path) const -> std::optional<std::string> {
  if (auto* doc = docs_.Get(PathToUri(path.string())))
    return doc->GetContents();
  return disk_.Read(path);
}

auto Server::GetGraph() -> module::Graph& {
  if (!graph_) {
    module::GraphOptions options{};
    options.std_root = modules_.GetStdRoot();
    graph_ = std::make_unique<module::Graph>(editor_files_, options);
  }
  return *graph_;
}

void Server::PublishDiagnostics(Document& doc) {
  std::vector<Diagnostic> diagnostics = doc.GetSyntaxDiagnostics();

  // Only a file with imports or mounts has anything to say as part of a program.
  const auto path = UriToPath(doc.GetUri());
  const auto& text = doc.GetContents();
  if (path && (text.find("use") != std::string::npos || text.find("mount") != std::string::npos)) {
    auto& graph = GetGraph();
    if (auto* module = graph.LoadText(*path, text)) {
      // Linking has just rebuilt the module's list; the mounts add to it.
      module::PlanMounts(*module);
      const auto& source = module->GetTree().GetSource();
      for (const auto& d : module->GetDiagnostics())
        diagnostics.push_back(ConvertDiagnostic(d, source, doc.GetUri()));
    }
  }

  Send(doc.GetUri(), diagnostics);
}

void Server::RefreshImporters(Document& doc) {
  const auto path = UriToPath(doc.GetUri());
  if (!path)
    return;

  const auto changed = module::Canonicalize(*path);
  std::vector<Document*> importers{};
  docs_.ForEach([&](Document& other) {
    if (&other == &doc)
      return;
    const auto other_path = UriToPath(other.GetUri());
    if (!other_path || other.GetContents().find("use") == std::string::npos)
      return;
    // Cheap test before the graph: does the text name the file at all?
    const auto stem = changed.filename().string();
    if (other.GetContents().find(stem) == std::string::npos)
      return;
    importers.push_back(&other);
  });

  for (auto* other : importers)
    PublishDiagnostics(*other);
}
}  // namespace kura::lsp
