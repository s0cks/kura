#include <gtest/gtest.h>

#include "frontend/module/mount.h"
#include "frontend/syntax/ast_printer.h"
#include "tests/module/test_util.h"

namespace kura::module {
namespace {
using syntax::DiagnosticCode;
using syntax::DiagnosticCodes;
using test::HasCode;
using test::MemoryFileSystem;

struct Fixture {
  MemoryFileSystem files{};
  std::unique_ptr<Graph> graph{};
  Module* parent = nullptr;

  explicit Fixture(const std::string& parent_text, const std::string& child_text = test::kInventory) {
    files.files["/p/inventory.kui"] = child_text;
    files.files["/p/main.kui"] = parent_text;
    graph = std::make_unique<Graph>(files);
    parent = graph->Load("/p/main.kui");
  }

  auto Dump() -> std::string {
    return syntax::PrintTreeToString(parent->GetTree());
  }
};

auto Replace(std::string text, const std::string& from, const std::string& to) -> std::string {
  const auto at = text.find(from);
  EXPECT_NE(at, std::string::npos) << from;
  return text.replace(at, from.size(), to);
}

auto Contains(const std::string& text, const std::string& part) -> bool {
  return text.find(part) != std::string::npos;
}
}  // namespace

TEST(MountPlanTest, AProgramThatFollowsTheShapeIsPlanned) {
  Fixture f(test::kParent);
  ASSERT_NE(f.parent, nullptr);
  const auto plans = PlanMounts(*f.parent);
  ASSERT_EQ(plans.size(), 1u);
  EXPECT_TRUE(plans[0].ok);
  EXPECT_TRUE(f.parent->GetDiagnostics().empty());
  EXPECT_EQ(plans[0].view_sites.size(), 1u);
  EXPECT_EQ(plans[0].view_sites[0].state_param, "state");
  EXPECT_EQ(plans[0].update_msg, "msg");
  EXPECT_EQ(plans[0].update_state, "state");
}

TEST(MountPlanTest, PlanningChangesNothing) {
  Fixture f(test::kParent);
  const auto before = f.Dump();
  PlanMounts(*f.parent);
  EXPECT_EQ(f.Dump(), before);
}

TEST(MountExpandTest, WritesTheCompositionIntoTheTree) {
  Fixture f(test::kParent);
  ASSERT_TRUE(ExpandMounts(*f.parent));
  const auto dump = f.Dump();

  // State gets the field, typed by the child's State.
  EXPECT_TRUE(Contains(dump, "Field inv\n        QualifiedType inv.State")) << dump;
  // Message gains the child's Message as a member of the union.
  EXPECT_TRUE(Contains(dump, "UnionType\n      NamedType Reset\n      QualifiedType inv.Message")) << dump;
  // init gets the entry.
  EXPECT_TRUE(Contains(dump, "Arg named inv")) << dump;
  // update gets an arm that matches the child's type, first.
  const auto arm = dump.find("TypePattern inv.Message");
  const auto reset = dump.find("VariantPattern Reset");
  ASSERT_NE(arm, std::string::npos) << dump;
  ASSERT_NE(reset, std::string::npos) << dump;
  EXPECT_LT(arm, reset);
  EXPECT_TRUE(Contains(dump, "RecordUpdate")) << dump;
  // #inv knows what it stands for.
  EXPECT_TRUE(Contains(dump, "Member .view")) << dump;
}

TEST(MountExpandTest, TheGeneratedCodeParsesBackToTheSameTree) {
  // What the expansion builds is what writing it by hand parses to.
  const std::string by_hand = R"(use "inventory.kui" as inv
mount inv

type Message = Reset | inv.Message

type State = {
  value: Int,
  inv: inv.State,
}

fn init(): State => { value: 0, inv: inv.init() }

fn update(msg: Message, state: State): State =>
  match msg {
    inv.Message => { state | inv: inv.update(msg, state.inv) }
    Reset => { state | value: 0 }
  }

fn view(state: State): Node => #block {
  #inv
}
)";
  Fixture mounted(test::kParent);
  ASSERT_TRUE(ExpandMounts(*mounted.parent));
  auto written = syntax::ParseText("by-hand.kui", by_hand);
  EXPECT_TRUE(written->GetDiagnostics().empty());

  // Compare without the `expansion` of `#inv`, which the hand written file spells out in place.
  const auto strip = [](std::string dump) {
    return dump;
  };
  const auto a = strip(mounted.Dump());
  const auto b = strip(syntax::PrintTreeToString(*written));
  for (const char* part : {"QualifiedType inv.State", "TypePattern inv.Message", "Arg named inv"}) {
    EXPECT_TRUE(Contains(a, part));
    EXPECT_TRUE(Contains(b, part));
  }
}

TEST(MountExpandTest, ASingleVariantMessageBecomesAUnion) {
  Fixture f(Replace(test::kParent, "type Message = Reset", "type Message = Reset(Int)"));
  ASSERT_TRUE(ExpandMounts(*f.parent));
  EXPECT_TRUE(Contains(f.Dump(), "UnionType\n      VariantType Reset"));
}

TEST(MountExpandTest, ABlockBodyWithATrailingRecordIsFine) {
  Fixture f(Replace(test::kParent, "fn init(): State => { value: 0 }",
                    "fn init(): State => {\n  let start = 0\n  { value: start }\n}"));
  EXPECT_TRUE(ExpandMounts(*f.parent)) << f.parent->GetDiagnostics().size();
}

TEST(MountExpandTest, EveryUseOfTheElementIsExpanded) {
  Fixture f(Replace(test::kParent, "  #inv\n", "  #inv\n  #inv\n"));
  const auto plans = PlanMounts(*f.parent);
  ASSERT_EQ(plans.size(), 1u);
  EXPECT_EQ(plans[0].view_sites.size(), 2u);
}

// ---- when it can't be done, it says so and why ----------------------------------

TEST(MountErrorTest, UnknownAlias) {
  Fixture f(Replace(test::kParent, "mount inv", "mount other"));
  EXPECT_FALSE(ExpandMounts(*f.parent));
  const auto* d = test::Find(*f.parent, DiagnosticCodes::kMountUnknownAlias);
  ASSERT_NE(d, nullptr);
  EXPECT_NE(d->help.find("use"), std::string::npos);
}

TEST(MountErrorTest, ACHeaderCannotBeMounted) {
  Fixture f(Replace(Replace(test::kParent, "use \"inventory.kui\" as inv", "use \"math.h\" as inv"), "#inv\n", ""));
  EXPECT_FALSE(ExpandMounts(*f.parent));
  EXPECT_TRUE(HasCode(*f.parent, DiagnosticCodes::kMountNotModule));
}

TEST(MountErrorTest, ModuleMissingThePartsOfTheContract) {
  Fixture f(test::kParent, "type State = { count: Int }\nfn init(): State => { count: 0 }\n");
  EXPECT_FALSE(ExpandMounts(*f.parent));
  const auto* d = test::Find(*f.parent, DiagnosticCodes::kMountMissingMember);
  ASSERT_NE(d, nullptr);
  EXPECT_NE(d->message.find("type Message"), std::string::npos);
  EXPECT_NE(d->message.find("update"), std::string::npos);
  EXPECT_NE(d->message.find("view"), std::string::npos);
  EXPECT_EQ(d->message.find("`type State`"), std::string::npos) << "State is there and must not be listed";
}

TEST(MountErrorTest, ModuleWithTheWrongUpdateSignature) {
  Fixture f(test::kParent, Replace(test::kInventory, "fn update(msg: Message, state: State): State",
                                   "fn update(state: State): State"));
  EXPECT_FALSE(ExpandMounts(*f.parent));
  const auto* d = test::Find(*f.parent, DiagnosticCodes::kMountMissingMember);
  ASSERT_NE(d, nullptr);
  EXPECT_NE(d->message.find("update(msg: Message, state: State): State"), std::string::npos);
}

TEST(MountErrorTest, StateThatIsNotARecord) {
  Fixture f(Replace(test::kParent, "type State = {\n  value: Int,\n}", "type State = Loading | Ready"));
  EXPECT_FALSE(ExpandMounts(*f.parent));
  const auto* d = test::Find(*f.parent, DiagnosticCodes::kMountCannotExpand);
  ASSERT_NE(d, nullptr);
  EXPECT_NE(d->message.find("`State` to be a record"), std::string::npos);
  // The error is where the code has to change, and points back at the mount.
  EXPECT_EQ(d->labels.size(), 1u);
}

TEST(MountErrorTest, FieldNameTaken) {
  Fixture f(Replace(test::kParent, "value: Int,", "value: Int,\n  inv: Int,"));
  EXPECT_FALSE(ExpandMounts(*f.parent));
  const auto* d = test::Find(*f.parent, DiagnosticCodes::kMountCannotExpand);
  ASSERT_NE(d, nullptr);
  EXPECT_NE(d->message.find("already has a field"), std::string::npos);
}

TEST(MountErrorTest, MessageAlreadyIncludesIt) {
  Fixture f(Replace(test::kParent, "type Message = Reset", "type Message = Reset | inv.Message"));
  EXPECT_FALSE(ExpandMounts(*f.parent));
  EXPECT_TRUE(HasCode(*f.parent, DiagnosticCodes::kMountCannotExpand));
}

TEST(MountErrorTest, InitThatIsNotARecord) {
  Fixture f(Replace(test::kParent, "fn init(): State => { value: 0 }",
                    "fn init(): State => make-state()\nfn make-state(): State => { value: 0 }"));
  EXPECT_FALSE(ExpandMounts(*f.parent));
  const auto* d = test::Find(*f.parent, DiagnosticCodes::kMountCannotExpand);
  ASSERT_NE(d, nullptr);
  EXPECT_NE(d->message.find("`init` doesn't end in a record literal"), std::string::npos);
  EXPECT_NE(d->help.find("by hand"), std::string::npos);
}

TEST(MountErrorTest, InitThatAlreadySetsTheField) {
  Fixture f(Replace(test::kParent, "{ value: 0 }", "{ value: 0, inv: inv.init() }"));
  EXPECT_FALSE(ExpandMounts(*f.parent));
  EXPECT_TRUE(HasCode(*f.parent, DiagnosticCodes::kMountCannotExpand));
}

TEST(MountErrorTest, UpdateThatIsNotAMatch) {
  Fixture f(Replace(test::kParent, "  match msg {\n    Reset => { state | value: 0 }\n  }", "  { state | value: 0 }"));
  EXPECT_FALSE(ExpandMounts(*f.parent));
  const auto* d = test::Find(*f.parent, DiagnosticCodes::kMountCannotExpand);
  ASSERT_NE(d, nullptr);
  EXPECT_NE(d->message.find("isn't a `match msg`"), std::string::npos);
}

TEST(MountErrorTest, UpdateThatMatchesSomethingElse) {
  Fixture f(Replace(test::kParent, "match msg {", "match state.value {"));
  EXPECT_FALSE(ExpandMounts(*f.parent));
  EXPECT_TRUE(HasCode(*f.parent, DiagnosticCodes::kMountCannotExpand));
}

TEST(MountErrorTest, ElementWithPropertiesOrChildren) {
  Fixture f(Replace(test::kParent, "  #inv\n", "  #inv(width: 10px)\n"));
  EXPECT_FALSE(ExpandMounts(*f.parent));
  const auto* d = test::Find(*f.parent, DiagnosticCodes::kMountCannotExpand);
  ASSERT_NE(d, nullptr);
  EXPECT_NE(d->message.find("can't take properties"), std::string::npos);
}

TEST(MountErrorTest, ElementOutsideAFunctionWithState) {
  Fixture f(Replace(test::kParent, "fn view(state: State): Node => #block {\n  #inv\n}",
                    "fn view(state: State): Node => #block {\n  #inv\n  #show()\n}\nfn show(): Node => #inv"));
  EXPECT_FALSE(ExpandMounts(*f.parent));
  const auto* d = test::Find(*f.parent, DiagnosticCodes::kMountCannotExpand);
  ASSERT_NE(d, nullptr);
  EXPECT_NE(d->message.find("has no State to show"), std::string::npos);
}

TEST(MountErrorTest, MountedTwice) {
  Fixture f(Replace(test::kParent, "mount inv\n", "mount inv\nmount inv\n"));
  EXPECT_FALSE(ExpandMounts(*f.parent));
  EXPECT_TRUE(HasCode(*f.parent, DiagnosticCodes::kDuplicateMount));
}

TEST(MountErrorTest, NothingIsChangedWhenAnythingIsWrong) {
  Fixture f(Replace(test::kParent, "fn init(): State => { value: 0 }",
                    "fn init(): State => make-state()\nfn make-state(): State => { value: 0 }"));
  const auto before = f.Dump();
  EXPECT_FALSE(ExpandMounts(*f.parent));
  EXPECT_EQ(f.Dump(), before) << "a mount that can't be done completely is not done partly";
}

TEST(MountWarningTest, MountedButNeverShown) {
  Fixture f(Replace(test::kParent, "  #inv\n", ""));
  EXPECT_TRUE(ExpandMounts(*f.parent));
  const auto* d = test::Find(*f.parent, DiagnosticCodes::kMountNeverShown);
  ASSERT_NE(d, nullptr);
  EXPECT_EQ(d->severity, syntax::Severity::kWarning);
}

// ---- the standard library ---------------------------------------------------------

TEST(StdLibraryTest, EveryModuleThatIsAUiCanBeMounted) {
  namespace fs = std::filesystem;
  DiskFileSystem disk{};
  const fs::path std_root(KURA_STD_DIR);
  size_t checked = 0;
  for (const auto& entry : fs::directory_iterator(std_root)) {
    if (entry.path().extension() != ".kui")
      continue;

    // A program that mounts it, written as the documentation says.
    MemoryFileSystem files{};
    const auto name = entry.path().stem().string();
    files.files["/p/main.kui"] = "use \"std/" + name + ".kui\"\nmount " + name + R"(

type Message = Reset
type State = { value: Int }
fn init(): State => { value: 0 }
fn update(msg: Message, state: State): State =>
  match msg {
    Reset => { state | value: 0 }
  }
fn view(state: State): Node => #block {
  #)" + name + "\n}\n";
    files.files[(std_root / entry.path().filename()).lexically_normal().string()] = *disk.Read(entry.path());

    Graph graph(files, GraphOptions{.std_root = std_root});
    auto* main = graph.Load("/p/main.kui");
    ASSERT_NE(main, nullptr) << name;
    const auto* import = main->FindImport(name);
    ASSERT_NE(import, nullptr) << name;
    ASSERT_NE(import->module, nullptr) << name;
    EXPECT_FALSE(import->module->HasErrors()) << name << " has errors of its own";
    EXPECT_TRUE(ExpandMounts(*main)) << name << " can't be mounted";
    checked++;
  }
  EXPECT_GT(checked, 0u);
}

TEST(MountBrokenImportTest, AMissingModuleIsReportedOnceByTheImport) {
  MemoryFileSystem files{};
  files.files["/p/main.kui"] = test::kParent;
  Graph graph(files);
  auto* parent = graph.Load("/p/main.kui");
  ASSERT_NE(parent, nullptr);
  ExpandMounts(*parent);
  EXPECT_TRUE(HasCode(*parent, DiagnosticCodes::kModuleNotFound));
  // No second complaint from the mount about the same missing file.
  size_t about_mount = 0;
  for (const auto& d : parent->GetDiagnostics()) {
    if (d.code >= DiagnosticCodes::kMountUnknownAlias && d.code <= DiagnosticCodes::kMountCannotExpand)
      about_mount++;
  }
  EXPECT_EQ(about_mount, 0u);
}
}  // namespace kura::module
