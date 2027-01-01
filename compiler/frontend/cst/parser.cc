#include "compiler/frontend/cst/parser.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>

#include "compiler/diagnostic/diagnostic.h"
#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/cst/lexer.h"
#include "compiler/frontend/cst/tree_builder.h"
#include "runtime/assert_op.h"

namespace kura::cst {
auto Parse(std::shared_ptr<const SourceFile> source, const ParseOptions& options) -> std::unique_ptr<SyntaxTree> {
  return TreeBuilder::Build(std::move(source), options);
}

auto ParseText(std::string name, std::string text, const ParseOptions& options) -> std::unique_ptr<SyntaxTree> {
  return Parse(std::make_shared<const SourceFile>(std::move(name), std::move(text)), options);
}
}  // namespace kura::cst
