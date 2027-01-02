#include "compiler/frontend/expr/test_builder.h"

#include "compiler/frontend/expr/expr.h"
#include "compiler/frontend/expr/expr_builder.h"
#include "compiler/frontend/expr/law_sample_gen.h"
#include "compiler/frontend/expr/locals_scope.h"
#include "runtime/test_suite.h"

namespace kura::expr {
// for (const auto& check : pending_law_checks_) {
//   for (const auto* law : check.laws) {
//     // 1. Generate sample `Expr*` lists for each law parameter (`a: T`, `b: T`, ...)
//     std::vector<ExprList> param_samples{};
//     for (const auto* param_node : law->params) {
//       const auto* param = param_node->As<cst::Param>();
//       TypeExpr* concrete_ty = SubstituteTypeParams(BuildType(param->type), check.type_sub);
//       param_samples.push_back(GenerateLawSamples(concrete_ty));
//     }
//
//     // 2. Build the test function `%test.law.<WitnessName>.<LawName>`
//     LocalsScope test_scope(GetOwner(), this);
//     const auto test_name = std::format("law {}::{}", check.witness_name, law->name.text);
//     const auto fn = Function::New(std::format("%test.{}", num_tests_++));
//     fn->SetReturnType(new NamedTypeExpr("None"));
//
//     // Bind the witness's methods into local scope (`compare`, `eq`, etc.)
//     ExprList body{};
//     for (const auto& [method_name, method_fn] : check.witness.methods) {
//       auto* local = CreateLocal(law->span, method_name);
//       auto* fn_ref = LoadExactName(law, std::string(method_fn->GetName()->GetData()));
//       body.push_back(StoreLocalExpr::New(local, fn_ref));
//     }
//
//     // 3. Unroll Cartesian product of sample inputs and emit `AssertExpr` for each!
//     const auto pos = tree_.GetSource().GetPosition(law->span.begin);
//     const auto msg = Literal(String::New(std::format("law `{}` violated by witness `{}`: `{}`", law->name.text,
//                                                      check.witness_name, TextOf(law->body))));
//
//     EmitLawAssertions(law, param_samples, /*param_idx=*/0, pos, msg, body);
//
//     body.push_back(Literal(None::Get()));
//     fn->SetBody(SeqExpr::New(std::move(body)));
//     m->AddFunction(fn);
//     m->tests.push_back({test_name, fn, /*flags=*/0, /*expect=*/""});
//   }
// }

auto TestBuilder::ComputeTestCaseFlags(const std::vector<cst::Directive*>& rhs, std::string* expect) -> uint32_t {
  uint32_t flags = 0;
  for (const auto* dir_node : rhs) {
    const auto* dir = dir_node->As<cst::Directive>();
    if (dir->name.text == "fail-fast")
      flags |= TestFlag::kFailFast;
    else if (dir->name.text == "should-fail" || dir->name.text == "should-panic") {
      flags |= dir->name.text == "should-fail" ? TestFlag::kShouldFail : TestFlag::kShouldPanic;
      // `@should-fail("text")`: the failure has to say that, so the test can't pass for a reason it didn't mean
      if (!dir->args.empty()) {
        const auto* arg = dir->args.size() == 1 ? dir->args[0]->As<cst::Arg>() : nullptr;
        const auto* text = arg != nullptr && arg->form == cst::Arg::kPositional && arg->value != nullptr
                             ? arg->value->As<cst::StringLit>()
                             : nullptr;
        if (text == nullptr)
          GetOwner()->Error(
              dir, "@" + dir->name.text + " takes at most one argument: a string that the failure must contain");
        else
          (*expect) = text->value;
      }
    } else if (dir->name.text == "skip")
      flags |= TestFlag::kSkip;
    else
      GetOwner()->Error(dir, "unknown test directive @" + dir->name.text);
  }

  return flags;
}

auto TestBuilder::Build(const PendingLawCheck& check, const cst::LawDecl& rhs) -> Result {
  // 1. Generate sample `Expr*` lists for each law parameter (`a: T`, `b: T`, ...)
  std::vector<ExprList> param_samples{};
  for (const auto* param_node : rhs.params) {
    const auto* param = param_node->As<cst::Param>();
    TypeExpr* concrete_ty = GetOwner()->SubstituteTypeParams(GetOwner()->BuildType(param->type), check.type_sub);

    ExprList samples;
    LawSampleGenerator::Generate(GetOwner(), concrete_ty, samples);
    param_samples.push_back(samples);
  }

  // 2. Build the test function `%test.law.<WitnessName>.<LawName>`
  LocalsScope test_scope(GetOwner());
  const auto test_name = std::format("law {}::{}", check.witness_name, rhs.name.text);
  const auto fn = Function::New(std::format("%test.{}", num_tests_++));
  fn->SetReturnType(new NamedTypeExpr("None"));

  // Bind the witness's methods into local scope (`compare`, `eq`, etc.)
  ExprList body{};
  for (const auto& [method_name, method_fn] : check.witness.methods) {
    auto* local = GetOwner()->CreateLocal(rhs.span, method_name);
    auto* fn_ref = GetOwner()->LoadExactName(&rhs, std::string(method_fn->GetName()->GetData()));
    body.push_back(StoreLocalExpr::New(local, fn_ref));
  }

  // 3. Unroll Cartesian product of sample inputs and emit `AssertExpr` for each!
  const auto pos = GetOwner()->tree_.GetSource().GetPosition(rhs.span.begin);
  const auto msg = GetOwner()->Literal(String::New(std::format("law `{}` violated by witness `{}`: `{}`", rhs.name.text,
                                                               check.witness_name, GetOwner()->TextOf(rhs.body))));

  GetOwner()->EmitLawAssertions(&rhs, param_samples, /*param_idx=*/0, pos, msg, body);

  body.push_back(GetOwner()->Literal(None::Get()));
  fn->SetBody(SeqExpr::New(std::move(body)));

  return std::make_pair(
      TestCase{
          test_name,
          fn,
          /*flags=*/0,
          /*expect=*/"",
      },
      fn);
}

auto TestBuilder::CheckFlags(const Span& span, const uint32_t flags) -> uint32_t {
  if ((flags & TestFlag::kShouldFail) != 0 && (flags & TestFlag::kShouldPanic) != 0) {
    GetOwner()->Error(span,
                      "a test can't be both @should-fail and @should-panic: @should-fail accepts a panic, so "
                      "@should-panic is the one that says it has to be one");
    return (flags | ~kShouldFail);
  }

  return flags;
}

auto TestBuilder::Build(const TestDecl& rhs) -> Result {
  std::string expect{};
  const auto flags = ComputeTestCaseFlags(rhs.directives, &expect);
  active_test_flags_ = CheckFlags(rhs.span, flags);

  LocalsScope test_scope(GetOwner());
  const auto fn = Function::New(std::format("%test.{}", num_tests_++));
  fn->SetReturnType(new NamedTypeExpr("None"));
  ExprBuilder::FlagScope in_test_scope(in_test_, true);
  GetOwner()->PushEffectScope({
      .is_co = true,
  });
  fn->SetBody(GetOwner()->BuildSeq(rhs.body));
  if (!GetOwner()->effect_scopes_.back().observed_cmds.empty()) {
    std::stringstream ss{};
    const auto& observed = GetOwner()->effect_scopes_.back().observed_cmds;
    uint64_t remaining = observed.size();
    for (const auto& cmd : observed) {
      ss << cmd;
      if (--remaining > 0)
        ss << ", ";
    }

    GetOwner()->Warn(rhs.span, std::format("commands `{}` not discharged by handlers", ss.str()));
  }
  GetOwner()->PopEffectScope();
  fn->SetDirectives(GetOwner()->BuildDirectives(rhs.directives));

  active_test_flags_ = 0;

  for (const auto& [local, sym] : GetOwner()->unused_tracker_.GetTrackedSymbols()) {
    if (sym.read_count == 0 && !sym.is_ghost)
      GetOwner()->EmitUnusedWarning(sym);
  }

  return std::make_pair(
      TestCase{
          rhs.name,
          fn,
          flags,
          expect,
      },
      fn);
}
}  // namespace kura::expr
