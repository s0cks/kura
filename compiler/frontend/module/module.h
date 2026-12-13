#ifndef KURA_MODULE_MODULE_H
#define KURA_MODULE_MODULE_H

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "compiler/frontend/module/build_tags.h"
#include "compiler/frontend/syntax/ast.h"
#include "compiler/frontend/syntax/diagnostic.h"
#include "compiler/frontend/syntax/parser.h"

// Which file a `use "x.kui"` means, and the graph of files that results. This
// is the one place that knows: `kurac` and the language server both ask here,
// so what the editor says about an import is what the compiler will do with it.
//
//   use "inventory.kui"          next to the file that says it: `inventory`
//   use "../ui/hud.kui" as hud   relative paths are fine; `hud` is the name
//   use "std/color.kui"          the standard library: <std root>/color.kui
//   use "math.h"                 not a module: a C header (see c-interop)
namespace kura::module {
// Where the text of a file comes from. The compiler reads the disk; the
// language server answers with what is open in the editor first, so an import
// sees the edits that were never saved.
class FileSystem {
 public:
  virtual ~FileSystem() = default;
  virtual auto Read(const std::filesystem::path& path) const -> std::optional<std::string> = 0;
};

class DiskFileSystem final : public FileSystem {
 public:
  auto Read(const std::filesystem::path& path) const -> std::optional<std::string> override;
};

// The name of the environment variable that holds the standard library's folder.
inline constexpr std::string_view kStdRootVariable = "KURA_STD";

// $KURA_STD when it is set to a folder. Nothing otherwise: a standard library
// that isn't where it was looked for is an error to report, not a guess to make.
auto GetStdRootFromEnvironment() -> std::optional<std::filesystem::path>;

struct GraphOptions {
  // The folder `std/` stands for. Left empty, the environment's is used.
  std::optional<std::filesystem::path> std_root{};
  BuildContext build{};
};

// What a header string names.
struct ResolvedHeader {
  enum Kind {
    // `math.h`: not a module.
    kCHeader,
    // A `.kui` file, at `path`.
    kFile,
    // `std/...`, at `path` below the standard library folder.
    kStd,
    // `std/...` while the standard library's location is not known.
    kStdUnset,
    // `std/../../etc/x.kui`: climbs out of the standard library.
    kStdEscapes,
  };

  Kind kind = kCHeader;
  std::filesystem::path path{};
};

// Pure: only looks at the strings. Whether the file exists is for the loader.
auto ResolveHeader(const std::filesystem::path& importer, std::string_view header,
                   const std::optional<std::filesystem::path>& std_root) -> ResolvedHeader;

// The name an import is known by: the `as` name, or the file's base name.
auto GetImportAlias(const syntax::UseDecl& use) -> std::string;

class Module;

struct Import {
  const syntax::UseDecl* decl = nullptr;
  bool is_module = false;
  std::string alias{};
  std::filesystem::path path{};
  // Loaded and part of no cycle. Null when the file is missing, or would loop.
  Module* module = nullptr;
};

class Module {
  friend class Graph;

 private:
  bool excluded_ = false;
  std::filesystem::path path_{};
  std::unique_ptr<syntax::SyntaxTree> tree_{};
  size_t text_hash_ = 0;
  std::vector<Import> imports_{};
  // Problems with the module as a part of a program, as opposed to the ones
  // the parser found in its text. Their spans are in this module's text.
  std::vector<syntax::Diagnostic> diagnostics_{};

 public:
  Module() = default;
  Module(const Module&) = delete;
  Module& operator=(const Module&) = delete;

  auto IsExcluded() const -> bool {
    return excluded_;
  }

  void SetExcluded(const bool rhs) {
    excluded_ = rhs;
  }

  auto GetPath() const -> const std::filesystem::path& {
    return path_;
  }

  auto GetTree() -> syntax::SyntaxTree& {
    return *tree_;
  }

  auto GetTree() const -> const syntax::SyntaxTree& {
    return *tree_;
  }

  // The tree is the module's own, so it may be changed (see ApplyMounts); the
  // parser hands out a const pointer only because most of its users must not.
  auto GetRoot() -> syntax::Module* {
    return const_cast<syntax::Module*>(tree_->GetRoot());
  }

  auto GetImports() const -> const std::vector<Import>& {
    return imports_;
  }

  auto FindImport(std::string_view alias) const -> const Import* {
    for (const auto& import : imports_) {
      if (import.alias == alias)
        return &import;
    }
    return nullptr;
  }

  auto GetDiagnostics() const -> const std::vector<syntax::Diagnostic>& {
    return diagnostics_;
  }

  void AddDiagnostic(syntax::Diagnostic diagnostic) {
    diagnostics_.push_back(std::move(diagnostic));
  }

  auto HasErrors() const -> bool;
};

class Graph {
 private:
  const FileSystem& files_;
  GraphOptions options_;
  std::unordered_map<std::string, std::unique_ptr<Module>> modules_{};
  std::vector<const Module*> loading_{};

  auto GetStdRoot() const -> std::optional<std::filesystem::path>;
  auto Build(const std::filesystem::path& path, std::string text, std::vector<const Module*>& visiting) -> Module*;
  void Link(Module& module, std::vector<const Module*>& visiting);

 public:
  explicit Graph(const FileSystem& files, GraphOptions options = {}) :
    files_(files),
    options_(std::move(options)) {}

  // The module at `path` and, through its imports, the ones it needs. Text
  // that has not changed since the last call is not parsed again, but the
  // imports are looked at again every time, because a file they name may have.
  // Null when there is no such file.
  auto Load(const std::filesystem::path& path) -> Module*;

  // The same for text that is not (yet) what is on disk: an editor's buffer.
  auto LoadText(const std::filesystem::path& path, std::string text) -> Module*;

  auto Find(const std::filesystem::path& path) const -> Module*;

  // `module` and everything below it, each after the modules it imports.
  auto GetBuildOrder(Module& module) const -> std::vector<Module*>;
};

// The key a path is stored under: absolute, with `.` and `..` folded away.
auto Canonicalize(const std::filesystem::path& path) -> std::filesystem::path;
}  // namespace kura::module

#endif  // KURA_MODULE_MODULE_H
