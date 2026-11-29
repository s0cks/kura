#include <gtest/gtest.h>

#include "frontend/module/module.h"
#include "tests/module/test_util.h"

namespace kura::module {
namespace {
using syntax::DiagnosticCode;
using syntax::DiagnosticCodes;
using test::HasCode;
using test::MemoryFileSystem;
namespace fs = std::filesystem;
}  // namespace

TEST(ResolveHeaderTest, CHeadersAreNotModules) {
  EXPECT_EQ(ResolveHeader("/p/a.kui", "math.h", std::nullopt).kind, ResolvedHeader::kCHeader);
  EXPECT_EQ(ResolveHeader("/p/a.kui", "std/color.h", "/s").kind, ResolvedHeader::kCHeader);
}

TEST(ResolveHeaderTest, RelativeToTheFileThatSaysIt) {
  const auto resolved = ResolveHeader("/p/ui/a.kui", "../shared/b.kui", std::nullopt);
  EXPECT_EQ(resolved.kind, ResolvedHeader::kFile);
  EXPECT_EQ(resolved.path, fs::path("/p/shared/b.kui"));
}

TEST(ResolveHeaderTest, StdIsBelowTheStandardLibraryFolder) {
  const auto resolved = ResolveHeader("/p/a.kui", "std/color.kui", fs::path("/opt/kura/std"));
  EXPECT_EQ(resolved.kind, ResolvedHeader::kStd);
  EXPECT_EQ(resolved.path, fs::path("/opt/kura/std/color.kui"));
}

TEST(ResolveHeaderTest, StdWithoutALocationIsNotGuessed) {
  EXPECT_EQ(ResolveHeader("/p/a.kui", "std/color.kui", std::nullopt).kind, ResolvedHeader::kStdUnset);
}

TEST(ResolveHeaderTest, StdCannotClimbOut) {
  EXPECT_EQ(ResolveHeader("/p/a.kui", "std/../secret.kui", fs::path("/opt/kura/std")).kind,
            ResolvedHeader::kStdEscapes);
}

TEST(AliasTest, DefaultsToTheFileName) {
  auto tree = syntax::ParseText("a", "use \"ui/inventory.kui\"\nuse \"x.kui\" as other\n");
  const auto& items = tree->GetRoot()->items;
  EXPECT_EQ(GetImportAlias(*items[0]->As<syntax::UseDecl>()), "inventory");
  EXPECT_EQ(GetImportAlias(*items[1]->As<syntax::UseDecl>()), "other");
}

TEST(GraphTest, LoadsWhatIsImportedAndOrdersDependenciesFirst) {
  MemoryFileSystem files{};
  files.files["/p/main.kui"] = "use \"a.kui\"\nuse \"b.kui\"\n";
  files.files["/p/a.kui"] = "use \"b.kui\"\n";
  files.files["/p/b.kui"] = "fn f(): Int => 1\n";
  Graph graph(files);

  auto* main = graph.Load("/p/main.kui");
  ASSERT_NE(main, nullptr);
  ASSERT_EQ(main->GetImports().size(), 2u);
  EXPECT_TRUE(main->GetDiagnostics().empty());
  EXPECT_NE(main->FindImport("a")->module, nullptr);
  // `b` is imported twice, and is one module.
  EXPECT_EQ(main->FindImport("b")->module, main->FindImport("a")->module->FindImport("b")->module);

  const auto order = graph.GetBuildOrder(*main);
  ASSERT_EQ(order.size(), 3u);
  EXPECT_EQ(order[0]->GetPath().filename(), "b.kui");
  EXPECT_EQ(order[1]->GetPath().filename(), "a.kui");
  EXPECT_EQ(order[2]->GetPath().filename(), "main.kui");
}

TEST(GraphTest, CHeadersAreImportsThatAreNotModules) {
  MemoryFileSystem files{};
  files.files["/p/main.kui"] = "use \"math.h\" as m\n";
  Graph graph(files);
  auto* main = graph.Load("/p/main.kui");
  ASSERT_NE(main, nullptr);
  EXPECT_FALSE(main->FindImport("m")->is_module);
  EXPECT_TRUE(main->GetDiagnostics().empty());
}

TEST(GraphTest, AMissingModuleIsReportedAtTheUse) {
  MemoryFileSystem files{};
  files.files["/p/main.kui"] = "use \"nope.kui\"\n";
  Graph graph(files);
  auto* main = graph.Load("/p/main.kui");
  ASSERT_NE(main, nullptr);
  const auto* d = test::Find(*main, DiagnosticCodes::kModuleNotFound);
  ASSERT_NE(d, nullptr);
  EXPECT_NE(d->message.find("nope.kui"), std::string::npos);
  EXPECT_FALSE(d->notes.empty());
}

TEST(GraphTest, ACycleIsReportedWithItsChain) {
  MemoryFileSystem files{};
  files.files["/p/a.kui"] = "use \"b.kui\"\n";
  files.files["/p/b.kui"] = "use \"a.kui\"\n";
  Graph graph(files);
  auto* a = graph.Load("/p/a.kui");
  ASSERT_NE(a, nullptr);

  auto* b = a->FindImport("b")->module;
  ASSERT_NE(b, nullptr);
  const auto* d = test::Find(*b, DiagnosticCodes::kModuleCycle);
  ASSERT_NE(d, nullptr);
  ASSERT_EQ(d->notes.size(), 1u);
  EXPECT_EQ(d->notes[0], "a.kui -> b.kui -> a.kui");
  // The cycle is not followed: it ends.
  EXPECT_EQ(b->FindImport("a")->module, nullptr);
  EXPECT_EQ(graph.GetBuildOrder(*a).size(), 2u);
}

TEST(GraphTest, TheFileYouAreEditingInACycleSaysSo) {
  MemoryFileSystem files{};
  files.files["/p/a.kui"] = "use \"b.kui\"\n";
  files.files["/p/b.kui"] = "use \"a.kui\"\n";
  Graph graph(files);
  // From b's side the cycle is found in a; from a's side it is found in b. Either way the file
  // being edited says "cycle", not "the module you import has an error".
  auto* a = graph.Load("/p/a.kui");
  ASSERT_NE(a, nullptr);
  EXPECT_TRUE(HasCode(*a, DiagnosticCodes::kModuleCycle));
  EXPECT_FALSE(HasCode(*a, DiagnosticCodes::kModuleHasErrors));
  auto* b = graph.Load("/p/b.kui");
  ASSERT_NE(b, nullptr);
  EXPECT_TRUE(HasCode(*b, DiagnosticCodes::kModuleCycle));
  EXPECT_FALSE(HasCode(*b, DiagnosticCodes::kModuleHasErrors));
}

TEST(GraphTest, AFileCannotImportItself) {
  MemoryFileSystem files{};
  files.files["/p/a.kui"] = "use \"a.kui\"\n";
  Graph graph(files);
  auto* a = graph.Load("/p/a.kui");
  ASSERT_NE(a, nullptr);
  EXPECT_TRUE(HasCode(*a, DiagnosticCodes::kModuleCycle));
}

TEST(GraphTest, TwoImportsUnderOneName) {
  MemoryFileSystem files{};
  files.files["/p/main.kui"] = "use \"a/x.kui\"\nuse \"b/x.kui\"\n";
  files.files["/p/a/x.kui"] = "";
  files.files["/p/b/x.kui"] = "";
  Graph graph(files);
  auto* main = graph.Load("/p/main.kui");
  ASSERT_NE(main, nullptr);
  EXPECT_TRUE(HasCode(*main, DiagnosticCodes::kDuplicateAlias));
}

TEST(GraphTest, ImportedModuleWithErrorsIsReportedAtTheUse) {
  MemoryFileSystem files{};
  files.files["/p/main.kui"] = "use \"bad.kui\"\n";
  files.files["/p/bad.kui"] = "fn broken( =>\n";
  Graph graph(files);
  auto* main = graph.Load("/p/main.kui");
  ASSERT_NE(main, nullptr);
  const auto* d = test::Find(*main, DiagnosticCodes::kModuleHasErrors);
  ASSERT_NE(d, nullptr);
  ASSERT_FALSE(d->notes.empty());
  EXPECT_NE(d->notes[0].find("bad.kui:1:"), std::string::npos);
}

TEST(GraphTest, StdNeedsALocation) {
  MemoryFileSystem files{};
  files.files["/p/main.kui"] = "use \"std/color.kui\"\n";
  Graph unset(files, GraphOptions{.std_root = std::nullopt});
  // The environment may have one; a graph is only unset when that does too.
  if (!GetStdRootFromEnvironment()) {
    auto* main = unset.Load("/p/main.kui");
    ASSERT_NE(main, nullptr);
    EXPECT_TRUE(HasCode(*main, DiagnosticCodes::kStdNotConfigured));
  }

  files.files["/std/color.kui"] = "type Color = Red | Blue\n";
  Graph configured(files, GraphOptions{.std_root = fs::path("/std")});
  auto* main = configured.Load("/p/main.kui");
  ASSERT_NE(main, nullptr);
  EXPECT_TRUE(main->GetDiagnostics().empty());
  EXPECT_NE(main->FindImport("color")->module, nullptr);
}

TEST(GraphTest, ReloadingSeesChangesToWhatIsImported) {
  MemoryFileSystem files{};
  files.files["/p/main.kui"] = "use \"b.kui\"\n";
  files.files["/p/b.kui"] = "fn f(): Int => 1\n";
  Graph graph(files);
  auto* main = graph.Load("/p/main.kui");
  ASSERT_NE(main, nullptr);
  EXPECT_TRUE(main->GetDiagnostics().empty());

  files.files["/p/b.kui"] = "fn f( =>\n";
  main = graph.Load("/p/main.kui");
  EXPECT_TRUE(HasCode(*main, DiagnosticCodes::kModuleHasErrors));

  files.files["/p/b.kui"] = "fn f(): Int => 2\n";
  main = graph.Load("/p/main.kui");
  EXPECT_TRUE(main->GetDiagnostics().empty());
}

TEST(GraphTest, TextThatIsNotOnDiskCanBeLoaded) {
  MemoryFileSystem files{};
  files.files["/p/b.kui"] = "fn f(): Int => 1\n";
  Graph graph(files);
  auto* main = graph.LoadText("/p/main.kui", "use \"b.kui\"\n");
  ASSERT_NE(main, nullptr);
  EXPECT_NE(main->FindImport("b")->module, nullptr);
}
}  // namespace kura::module
