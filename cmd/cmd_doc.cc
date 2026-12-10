#include <cstdlib>
#include <fstream>
#include <memory>
#include <rang.hpp>
#include <re2/re2.h>
#include <type_traits>

#include "cmd/cmd.h"
#include "common.h"
#include "compiler/frontend/syntax/parser.h"
#include "djot.h"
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

template <typename T>
concept HasAlias = requires(const T value) {
  { value.alias } -> std::convertible_to<const kura::syntax::Name&>;
};

template <NameLike N>
static inline auto Name(const N& rhs) -> std::string_view {
  if constexpr (std::convertible_to<N, std::string_view>) {
    return rhs;
  } else {
    return rhs.text;
  }
}

template <typename N>
concept Documentable = HasDocComment<N> && (HasName<N> || HasAlias<N>);

using Filter = std::unique_ptr<RE2>;

struct DocPrinter {
  std::ostream& stream;
  const SourceFile& source;

  DocPrinter(std::ostream& st, const SourceFile& so) :
    stream(st),
    source(so) {}
  virtual ~DocPrinter() = default;

  virtual void Print(const DocComment& rhs) const = 0;
};

using Printer = std::unique_ptr<DocPrinter>;

#define DEFINE_PRINTER(Name)                                                            \
  struct Name##Printer : DocPrinter {                                                   \
    Name##Printer(std::ostream& stream, const SourceFile& source) :                     \
      DocPrinter(stream, source) {}                                                     \
    static inline auto New(std::ostream& stream, const SourceFile& source) -> Printer { \
      return std::make_unique<Name##Printer>(stream, source);                           \
    }                                                                                   \
    void Print(const DocComment& rhs) const override;                                   \
  };

FOR_EACH_DOC_FORMAT(DEFINE_PRINTER);
#undef DEFINE_PRINTER

#define PRINT_FN(Name) void Name##Printer::Print(const DocComment& rhs) const

PRINT_FN(Djot) {
  stream << rhs.GetText(source);
}

PRINT_FN(Markdown) {
  const auto code = rhs.GetText(source);
  const auto doc = djot::ParseToTree(code);
  djot::MarkdownOptions options{
      .base_indent_level = 1,
  };
  stream << djot::ToMarkdown(doc, options);
}

PRINT_FN(Html) {
  const auto code = rhs.GetText(source);
  const auto doc = djot::ParseToTree(code);
  djot::HtmlOptions options{
      .base_indent_level = 1,
  };
  stream << djot::ToHtml(doc, options);
}

PRINT_FN(Typst) {
  const auto code = rhs.GetText(source);
  const auto doc = djot::ParseToTree(code);
  djot::TypstOptions options{
      .base_indent_level = 1,
  };
  stream << djot::ToTypst(doc, options);
}

static inline auto NewFilter(std::string_view rhs) -> std::unique_ptr<RE2> {
  if (rhs.empty())
    return nullptr;

  std::unique_ptr<RE2> re = std::make_unique<RE2>(rhs, RE2::Quiet);
  if (!re->ok())
    return nullptr;
  return re;
}

static inline auto NewPrinter(const kura::cmd::DocFormat format, std::ostream& stream, const SourceFile& source)
    -> Printer {
  switch (format) {
#define DEFINE_CASE(Name)             \
  case kura::cmd::DocFormat::k##Name: \
    return Name##Printer::New(stream, source);

    FOR_EACH_DOC_FORMAT(DEFINE_CASE)
#undef DEFINE_CASE
  }
};

struct PrintContext {
  Printer printer;
  Filter filter = nullptr;

  auto operator<<(const std::string_view& rhs) const -> const PrintContext& {
    printer->stream << rhs;
    return *this;
  }

  auto operator<<(const DocComment& rhs) const -> const PrintContext& {
    printer->Print(rhs);
    return *this;
  }
};

template <Documentable N>
static inline void PrintDocs(const PrintContext& ctx, const N& rhs) {
  if (rhs.doc.IsEmpty())
    return;

  if constexpr (HasName<N>) {
    ctx << Name(rhs.name) << ":\n";
  } else {
    ctx << rhs.alias.text << ":\n";
  }
  ctx << rhs.doc;
  ctx << "\n";
}

template <Documentable N>
static inline auto MatchesFilter(const PrintContext& ctx, const N& node) -> bool {
  if (!ctx.filter)
    return true;

  std::string_view name{};
  if constexpr (HasName<N>) {
    name = Name(node.name);
  } else {
    name = node.alias.text;
  }

  return RE2::FullMatch(name, *ctx.filter);
}

template <Documentable N>
static inline void PrintAllDocs(const PrintContext& ctx, const Module& m) {
  bool seen = false;
  for (const auto& item : m.items) {
    if (const auto* t = item->As<N>()) {
      if (!MatchesFilter(ctx, *t))
        continue;

      PrintDocs(ctx, *t);
      seen = true;
    }
  }

  if (seen)
    ctx << "\n";
}
}  // namespace

namespace kura::cmd {
COMMAND_ARGS(doc) {
  RegisterCommonArgs(cmd, opts);
  // clang-format off
  cmd.add_argument("-f", "--filter")
      .help("Filter")
      .default_value(std::string{})
      .store_into(opts.filter);
  // clang-format on
  cmd.add_argument("-f", "--format")
      .default_value("md")
      .choices("djot", "markdown", "md", "html", "typst")
      .action([&opts](const std::string& value) {
        const auto format = ParseDocFormat(value);
        if (format)
          opts.doc_format = format.value();
      });
}

COMMAND_FN(doc) {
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

  std::ostream& stream = std::cout;
  PrintContext ctx = {
      .printer = NewPrinter(opts.doc_format, stream, source),
      .filter = NewFilter(opts.filter),
  };

  ctx << source.GetName() << ":\n";
  if (!m->doc.IsEmpty())
    ctx << m->doc << "\n";

  PrintAllDocs<MountDecl>(ctx, *m);
  PrintAllDocs<Binding>(ctx, *m);
  PrintAllDocs<TypeDecl>(ctx, *m);
  PrintAllDocs<FnDecl>(ctx, *m);
  PrintAllDocs<TestDecl>(ctx, *m);
  PrintAllDocs<BenchmarkDecl>(ctx, *m);
  std::cout << std::endl;
  return EXIT_SUCCESS;
}
}  // namespace kura::cmd
