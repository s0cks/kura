#ifndef KURA_EXPR_TEST_BUILDER_H
#define KURA_EXPR_TEST_BUILDER_H

#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/expr/witness.h"
#include "runtime/test_suite.h"

namespace kura {

class Function;

namespace expr {

using cst::TestDecl;

struct PendingLawCheck {
  Span where{};
  std::string witness_name{};
  Witness witness{};
  std::unordered_map<std::string, TypeExpr*> type_sub{};
  std::vector<const cst::LawDecl*> laws{};
};

class ExprBuilder;
class TestBuilder {
 public:
  using Result = std::pair<TestCase, Function*>;

 private:
  ExprBuilder* owner_;
  bool in_test_ = false;
  uint32_t active_test_flags_ = 0;
  uint32_t num_tests_ = 0;

  auto CheckFlags(const Span& span, const uint32_t flags) -> uint32_t;
  auto ComputeTestCaseFlags(const std::vector<cst::Directive*>& rhs, std::string* expect) -> uint32_t;

 public:
  explicit TestBuilder(ExprBuilder* owner) :
    owner_(owner) {}
  ~TestBuilder() = default;

  auto InTest() const -> bool {
    return in_test_;
  }

  auto GetActiveTestFlags() const -> uint32_t {
    return active_test_flags_;
  }

  auto GetTotalNumberOfTests() const -> uint32_t {
    return num_tests_;
  }

  auto GetOwner() const -> ExprBuilder* {
    return owner_;
  }

  auto Build(const TestDecl& rhs) -> Result;
  auto Build(const PendingLawCheck& check, const cst::LawDecl& rhs) -> Result;

  auto operator()(const TestDecl& rhs) -> Result {
    return Build(rhs);
  }

  auto operator()(const PendingLawCheck& check, const cst::LawDecl& rhs) -> Result {
    return Build(check, rhs);
  }
};
}  // namespace expr

}  // namespace kura

#endif  // KURA_EXPR_TEST_BUILDER_H
