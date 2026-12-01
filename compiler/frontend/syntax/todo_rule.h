#ifndef KURA_TODO_RULE_H
#define KURA_TODO_RULE_H

#include "compiler/frontend/syntax/ast.h"

namespace kura::syntax {
struct TodoRule {
  DiagnosticList& diagnostics;

  void operator()(const Module* rhs) const;
};
}  // namespace kura::syntax

#endif  // KURA_TODO_RULE_H
