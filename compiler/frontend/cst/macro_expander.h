#ifndef KURA_MACRO_EXPANDER_H
#define KURA_MACRO_EXPANDER_H

#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/cst/parser.h"

namespace kura::cst {
using ImportedTrees = std::unordered_map<std::string, const SyntaxTree*>;

void ExpandMacros(SyntaxTree& tree, const ParseOptions& options = {});
void ExpandMacros(SyntaxTree& tree, const ImportedTrees& imports, const ParseOptions& options = {});
}  // namespace kura::cst

#endif  // KURA_MACRO_EXPANDER_H
