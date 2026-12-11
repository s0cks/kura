#include "frontend/builtins.h"

#include "frontend/expr.h"
#include "frontend/type_expr.h"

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
  return {size, messages, benchmarkState};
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
  static const std::vector<expr::CommandSpec> specs{
      CommandSpec{
          .name = "Timer",
          .is_extern = false,
          .ops =
              {
                  {
                      "sleep",
                      CommandOpSpec{
                          .cmd_name = "Timer",
                          .op_name = "sleep",
                          .is_co = true,
                          .is_extern = false,
                          .param_types = {Named("Float")},
                          .result_type = Named("None"),
                      },
                  },
              },
      },
      CommandSpec{
          .name = "State",
          .is_extern = false,
          .type_params = {"S"},
          .ops =
              {
                  {
                      "get",
                      CommandOpSpec{
                          .cmd_name = "State",
                          .op_name = "get",
                          .is_co = false,
                          .is_extern = false,
                          .param_types = {},
                          .result_type = Named("S"),
                      },
                  },
                  {
                      "modify",
                      CommandOpSpec{
                          .cmd_name = "State",
                          .op_name = "modify",
                          .is_co = false,
                          .is_extern = false,
                          .param_types = {new FunctionTypeExpr({Named("S")}, Named("S"))},
                          .result_type = Named("None"),
                      },
                  },
              },
      },
      CommandSpec{
          .name = "Host",
          .is_extern = false,
          .ops =
              {
                  {
                      "dispatch",
                      CommandOpSpec{
                          .cmd_name = "Host",
                          .op_name = "dispatch",
                          .is_co = false,
                          .is_extern = false,
                          .param_types = {Named("Any")},
                          .result_type = Named("None"),
                      },
                  },
              },
      },
  };
  return specs;
}
}  // namespace kura
