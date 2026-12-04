// Programs of several files, through the Session: a module that is imported and mounted, and what its
// messages and state become in the program that mounts it (programs/modules).
#include <gtest/gtest.h>

#include <string>

#include "backend/program.h"
#include "backend/session.h"
#include "renderer/headless/renderer.h"

namespace {
using kura::Session;
using kura::renderer::HeadlessOptions;
using kura::renderer::HeadlessRenderer;
namespace rt = kura::rt;

constexpr uint32_t kWidth = 400;
constexpr uint32_t kHeight = 300;

auto Message(const std::string& name) -> rt::KuraValue {
  return rt::MakeVariant(name);
}

auto SetMessage(const std::string& name, const int64_t value) -> rt::KuraValue {
  const rt::KuraValue payload{rt::kTagInt, static_cast<uint64_t>(value)};
  return rt::MakeVariant(name, &payload);
}

// `state.field`
auto Field(const rt::KuraValue& record, const std::string& name) -> rt::KuraValue {
  return kura_rt_record_get(reinterpret_cast<void*>(record.bits), rt::HashName(name));
}

auto IntField(const rt::KuraValue& record, const std::string& name) -> int64_t {
  return static_cast<int64_t>(Field(record, name).bits);
}

class ModulesTest : public ::testing::Test {
 protected:
  void Start(const std::string& program) {
    renderer_ = std::make_unique<HeadlessRenderer>(HeadlessOptions{.rasterize = false});
    abi_ = renderer_->Abi();
    ASSERT_EQ(kura_rt_set_renderer(&abi_), KURA_RENDERER_OK);
    kura_rt_set_viewport(kWidth, kHeight);
    std::string error{};
    program_ = kura::Program::Load(std::string(KURA_SESSION_PROGRAMS_DIR) + "/modules/" + program, {}, &error);
    ASSERT_NE(program_, nullptr) << error;
    session_ = Session::Create(program_.get(), &error);
    ASSERT_NE(session_, nullptr) << error;
  }

  void TearDown() override {
    kura_rt_events_clear();
    kura_rt_set_renderer(nullptr);
  }

  auto Value() const -> int64_t {
    return IntField(session_->GetState(), "value");
  }

  // the mounted module's `count`: `state.<alias>.count`
  auto Count(const std::string& alias = "inv") const -> int64_t {
    return IntField(Field(session_->GetState(), alias), "count");
  }

  auto FindClick(const std::string& name, double* x, double* y) -> bool {
    for (uint32_t py = 0; py < kHeight; py++) {
      for (uint32_t px = 0; px < kWidth; px++) {
        rt::KuraValue message{};
        if (kura_rt_event_hit(rt::kEventClick, px + 0.5, py + 0.5, &message) != 0 && rt::Format(message) == name) {
          *x = px + 0.5;
          *y = py + 0.5;
          return true;
        }
      }
    }
    return false;
  }

  std::unique_ptr<HeadlessRenderer> renderer_;
  KuraRenderer abi_{};
  std::unique_ptr<kura::Program> program_;
  std::unique_ptr<Session> session_;
};

TEST_F(ModulesTest, TheModulesStateIsPartOfTheProgramsState) {
  Start("mounted.kui");
  EXPECT_EQ(Value(), 7);
  EXPECT_EQ(Count(), 0);
}

TEST_F(ModulesTest, TheModulesMessagesGoToTheModulesUpdate) {
  Start("mounted.kui");
  std::string error{};
  ASSERT_TRUE(session_->Send(Message("inv.Add"), &error)) << error;
  ASSERT_TRUE(session_->Send(Message("inv.Add"), &error)) << error;
  ASSERT_TRUE(session_->Send(Message("inv.Remove"), &error)) << error;
  EXPECT_EQ(Count(), 1);
  EXPECT_EQ(Value(), 7) << "the program's own state is not touched by the module's messages";
}

TEST_F(ModulesTest, AMessageWithAPayloadKeepsItsPayload) {
  Start("mounted.kui");
  std::string error{};
  ASSERT_TRUE(session_->Send(SetMessage("inv.Set", 41), &error)) << error;
  EXPECT_EQ(Count(), 41);
}

TEST_F(ModulesTest, TheProgramsOwnMessagesStillGoToItsOwnUpdate) {
  Start("mounted.kui");
  std::string error{};
  ASSERT_TRUE(session_->Send(Message("inv.Add"), &error)) << error;
  ASSERT_TRUE(session_->Send(Message("Reset"), &error)) << error;
  EXPECT_EQ(Value(), 0);
  EXPECT_EQ(Count(), 1) << "Reset is the program's: it does not reset the module";
}

TEST_F(ModulesTest, AMessageNobodyDeclaredIsRefused) {
  Start("mounted.kui");
  std::string error{};
  EXPECT_FALSE(session_->Send(Message("inv.Nope"), &error));
  EXPECT_FALSE(session_->Send(Message("Add"), &error)) << "the module's names are the module's: it is `inv.Add`";
  EXPECT_EQ(Count(), 0);
}

TEST_F(ModulesTest, TheModulesViewIsShownWhereItIsMounted) {
  Start("mounted.kui");
  std::string error{};
  ASSERT_TRUE(session_->Render(&error)) << error;
  double x = 0;
  double y = 0;
  EXPECT_TRUE(FindClick("inv.Add", &x, &y)) << "the module's + button is in the program's view";
  EXPECT_TRUE(FindClick("inv.Remove", &x, &y));
}

TEST_F(ModulesTest, AClickInTheModulesViewReachesTheModulesUpdate) {
  Start("mounted.kui");
  std::string error{};
  ASSERT_TRUE(session_->Render(&error)) << error;
  double x = 0;
  double y = 0;
  ASSERT_TRUE(FindClick("inv.Add", &x, &y));
  rt::KuraValue message{};
  ASSERT_NE(kura_rt_event_hit(rt::kEventClick, x, y, &message), 0);
  ASSERT_TRUE(session_->Send(message, &error)) << error;
  EXPECT_EQ(Count(), 1);
}

TEST_F(ModulesTest, ThereAreAsManyCopiesAsThereAreMounts) {
  Start("two.kui");
  std::string error{};
  ASSERT_TRUE(session_->Send(Message("stock.Add"), &error)) << error;
  ASSERT_TRUE(session_->Send(Message("stock.Add"), &error)) << error;
  ASSERT_TRUE(session_->Send(Message("spare.Remove"), &error)) << error;
  EXPECT_EQ(Count("stock"), 2);
  EXPECT_EQ(Count("spare"), -1);
}
}  // namespace
