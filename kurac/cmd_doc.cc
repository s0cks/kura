#include <cstdlib>
#include <fstream>
#include <memory>
#include <rang.hpp>
#include <type_traits>

#include "cmd.h"
#include "common.h"
#include "compiler/frontend/syntax/parser.h"
#include "frontend/syntax/ast.h"
#include "runtime/module.h"
#include "util/pretty_stream.h"

using kura::syntax::BenchmarkDecl;
using kura::syntax::Binding;
using kura::syntax::DocComment;
using kura::syntax::FnDecl;
using kura::syntax::Module;
using kura::syntax::MountDecl;
using kura::syntax::SourceFile;
using kura::syntax::TestDecl;
using kura::syntax::TypeDecl;

namespace {
static inline auto Slurp(const std::string& filename) -> std::optional<std::string> {
  std::ifstream file(filename, std::ios::in | std::ios::binary);
  if (!file.is_open())
    return std::nullopt;

  return {std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>())};
}

static inline auto ParseSyntaxTreeFromFile(const std::string& filename) -> std::unique_ptr<kura::syntax::SyntaxTree> {
  const auto contents = Slurp(filename);
  if (!contents)
    return nullptr;
  return kura::syntax::ParseText(filename, *contents);
}

template <typename T>
concept NameLike = std::convertible_to<T, const kura::syntax::Name> || std::convertible_to<T, std::string_view>;

template <typename T>
concept HasDocComment = requires(const T value) {
  { value.doc } -> std::convertible_to<const DocComment&>;
};

template <typename T>
concept HasName = requires(const T value) {
  { value.name } -> NameLike;
};

template <NameLike N>
static inline auto Name(const N& rhs) -> std::string_view {
  if constexpr (std::convertible_to<N, std::string_view>) {
    return rhs;
  } else {
    return rhs.text;
  }
}

template <typename T>
concept HasAlias = requires(const T value) {
  { value.alias } -> std::convertible_to<const kura::syntax::Name&>;
};

template <typename N>
concept Documentable = HasDocComment<N> && (HasName<N> || HasAlias<N>);

static inline void PrintDocs(std::ostream& stream, const SourceFile& source, kura::Indent& indent,
                             const DocComment& dc) {
  kura::IndentScope scope(indent);
  stream << indent << dc.GetText(source);
}

template <Documentable N>
static inline void PrintDocs(std::ostream& stream, const SourceFile& source, kura::Indent& indent, const N& rhs) {
  if (rhs.doc.IsEmpty())
    return;

  kura::IndentScope scope(indent);
  if constexpr (HasName<N>) {
    stream << indent << Name(rhs.name) << ":\n";
  } else {
    stream << indent << rhs.alias.text << ":\n";
  }

  PrintDocs(stream, source, indent, rhs.doc);
}

template <Documentable N>
static inline void PrintAllDocs(std::ostream& stream, const SourceFile& source, kura::Indent& indent, const Module& m) {
  kura::IndentScope scope(indent);
  bool seen = false;
  for (const auto& item : m.items) {
    if (const auto* t = item->As<N>()) {
      PrintDocs(stream, source, indent, *t);
      seen = true;
    }
  }

  if (seen)
    stream << "\n";
}
}  // namespace

namespace kura::cmd {
COMMAND_ARGS(Doc) {
  RegisterCommonArgs(cmd, opts);
}

COMMAND_FN(Doc) {
  const auto tree = ParseSyntaxTreeFromFile(opts.filename);
  if (!tree || !tree->IsValid()) {
    std::cerr << "\n";
    std::cerr << "  ";
    std::cerr << rang::style::bold << rang::fg::red << nf::kError << " error: " << rang::style::reset
              << rang::fg::reset;
    std::cerr << "failed to parse `" << opts.filename << "`\n";
    std::cerr << std::endl;
    // TODO(@s0cks): dump error
    return EXIT_FAILURE;
  }

  const auto& source = tree->GetSource();
  const auto m = tree->GetRoot();
  if (!m)
    return EXIT_FAILURE;

  Indent indent{};
  std::ostream& stream = std::cout;
  stream << source.GetName() << ":\n";
  if (!m->doc.IsEmpty()) {
    IndentScope scope(indent);
    stream << indent << m->doc.GetText(source);
    stream << "\n";
  }

  PrintAllDocs<MountDecl>(stream, source, indent, *m);
  PrintAllDocs<Binding>(stream, source, indent, *m);
  PrintAllDocs<TypeDecl>(stream, source, indent, *m);
  PrintAllDocs<FnDecl>(stream, source, indent, *m);
  PrintAllDocs<TestDecl>(stream, source, indent, *m);
  PrintAllDocs<BenchmarkDecl>(stream, source, indent, *m);
  std::cout << std::endl;
  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
