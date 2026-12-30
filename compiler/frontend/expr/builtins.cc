#include "compiler/frontend/expr/builtins.h"

#include "compiler/frontend/expr/expr.h"
#include "compiler/frontend/expr/type_expr.h"

namespace kura {
namespace {
using namespace expr;

auto Named(const std::string& name) -> TypeExpr* {
  return new NamedTypeExpr(name);
}

auto Build() -> std::vector<TypeDecl*> {
  const auto size = new TypeDecl(
      "Size", {}, new RecordTypeExpr({{"width", Named("Float"), false}, {"height", Named("Float"), false}}));
  const auto messages = new TypeDecl("SystemMessage", {},
                                     new UnionTypeExpr({new VariantTypeExpr("Resized", Named("Size")),
                                                        new VariantTypeExpr("Focused", Named("Bool"))}));
  const auto benchmarkState = new expr::TypeDecl("BenchmarkState", {},
                                                 new expr::RecordTypeExpr({
                                                     {"iterations", new expr::NamedTypeExpr("Int"), /*optional=*/false},
                                                 }),
                                                 {});
  const auto errorDecl = new TypeDecl("Error", {}, Named("String"));
  errorDecl->SetDistinct(true);
  return {size, messages, benchmarkState, errorDecl};
}
}  // namespace

auto BuiltinTypeDecls() -> const std::vector<TypeDecl*>& {
  // made once, and never freed: they are declarations every analysis shares
  static const auto decls = Build();
  return decls;
}

auto BuiltinMessages() -> const std::vector<BuiltinMessage>& {
  static const std::vector<BuiltinMessage> messages{{"Resized", "Size"}, {"Focused", "Bool"}};
  return messages;
}

auto BuiltinCommandSpecs() -> const std::vector<expr::CommandSpec>& {
  static const std::vector<expr::CommandSpec> specs{};
  return specs;
}
}  // namespace kura
