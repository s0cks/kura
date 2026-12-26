#include "compiler/backend/arc.h"

#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "compiler/backend/compile_type.h"
#include "compiler/backend/flow_graph.h"
#include "compiler/backend/ir.h"
#include "compiler/backend/runtime_abi.h"
#include "runtime/function.h"
#include "runtime/object.h"
#include "runtime/property.h"

using kura::arc::Inserter;
using kura::arc::TypeNeedsARC;

namespace kura {
class ARCPassTest : public ::testing::Test {
 protected:
  static inline auto CollectInstructions(EntryInstr* block) -> std::vector<Instruction*> {
    std::vector<Instruction*> out{};
    for (Instruction* instr = block->GetNext(); instr != nullptr; instr = instr->GetNext()) {
      out.push_back(instr);
    }
    return out;
  }

  static inline auto CountRetains(FlowGraph* graph, Definition* def) -> int {
    int count = 0;
    for (EntryInstr* block : graph->GetReversePostorder()) {
      for (Instruction* instr = block->GetNext(); instr != nullptr; instr = instr->GetNext()) {
        if (const auto r = instr->AsRetain(); r && r->GetValue()->GetDefinition() == def) {
          count++;
        }
      }
    }
    return count;
  }

  static inline auto CountReleases(FlowGraph* graph, Definition* def) -> int {
    int count = 0;
    for (EntryInstr* block : graph->GetReversePostorder()) {
      for (Instruction* instr = block->GetNext(); instr != nullptr; instr = instr->GetNext()) {
        if (const auto r = instr->AsRelease(); r && r->GetValue()->GetDefinition() == def) {
          count++;
        }
      }
    }
    return count;
  }

  struct SingleBlockGraph {
    FlowGraph* graph;
    TargetEntryInstr* body;
  };

  static inline auto MakeSingleBlockGraph(const std::string& name, Function* fn = nullptr) -> SingleBlockGraph {
    auto* body = TargetEntryInstr::New();
    auto* entry = GraphEntryInstr::New(body);
    auto* graph = FlowGraph::New(name, fn, entry);
    return {graph, body};
  }

  static void SetUpTestSuite() {
    kura_rt_init();
    Property::FindOrCreate(String::New("label"), Type::StringType());
  }
};

TEST_F(ARCPassTest, TypeNeedsARCClassification) {
  EXPECT_FALSE(TypeNeedsARC(nullptr));
  EXPECT_FALSE(TypeNeedsARC(CompileType::Int()));
  EXPECT_FALSE(TypeNeedsARC(CompileType::Float()));
  EXPECT_FALSE(TypeNeedsARC(CompileType::Bool()));
  EXPECT_FALSE(TypeNeedsARC(CompileType::None()));
  EXPECT_FALSE(TypeNeedsARC(CompileType::Rect()));
  EXPECT_FALSE(TypeNeedsARC(CompileType::Vec2()));
  EXPECT_FALSE(TypeNeedsARC(CompileType::RgbaColor()));
  EXPECT_FALSE(TypeNeedsARC(CompileType::Px()));

  EXPECT_TRUE(TypeNeedsARC(CompileType::String()));
  EXPECT_TRUE(TypeNeedsARC(CompileType::Any()));
  EXPECT_TRUE(TypeNeedsARC(CompileType::Seq(CompileType::Int())));
  EXPECT_TRUE(TypeNeedsARC(CompileType::Record({})));
}

TEST_F(ARCPassTest, StringConcatChainReleasesAfterOuterJoin) {
  auto [graph, body] = MakeSingleBlockGraph("concat_chain");

  auto* num = ParameterInstr::New(nullptr, 0);
  num->SetCompileType(CompileType::Int());
  graph->AddParameter(num);

  auto* prefix = ConstantInstr::New(String::New("["));
  prefix->SetCompileType(CompileType::String());

  auto* suffix = ConstantInstr::New(String::New("]"));
  suffix->SetCompileType(CompileType::String());

  auto* num_str = UnaryOpInstr::New(UnaryOp::kStringify, Value::New(num));
  num_str->SetCompileType(CompileType::String());

  auto* inner_add = BinaryOpInstr::New(BinaryOp::kAdd, Value::New(prefix), Value::New(num_str));
  inner_add->SetCompileType(CompileType::String());

  auto* outer_add = BinaryOpInstr::New(BinaryOp::kAdd, Value::New(inner_add), Value::New(suffix));
  outer_add->SetCompileType(CompileType::String());

  auto* ret = ReturnInstr::New(Value::New(outer_add));

  Instruction::Link(body, num);
  Instruction::Link(num, prefix);
  Instruction::Link(prefix, suffix);
  Instruction::Link(suffix, num_str);
  Instruction::Link(num_str, inner_add);
  Instruction::Link(inner_add, outer_add);
  Instruction::Link(outer_add, ret);

  graph->SetSignature({CompileType::Int()}, CompileType::String());
  graph->Finalize();
  Inserter::Run(graph);

  const auto instrs = CollectInstructions(body);
  int inner_idx = -1;
  int outer_idx = -1;
  int release_num_str_idx = -1;

  for (int i = 0; i < static_cast<int>(instrs.size()); i++) {
    if (instrs[i] == inner_add)
      inner_idx = i;
    if (instrs[i] == outer_add)
      outer_idx = i;
    if (const auto rel = instrs[i]->AsRelease(); rel && rel->GetValue()->GetDefinition() == num_str) {
      release_num_str_idx = i;
    }
  }

  ASSERT_NE(inner_idx, -1);
  ASSERT_NE(outer_idx, -1);
  ASSERT_NE(release_num_str_idx, -1);
  EXPECT_GT(release_num_str_idx, outer_idx) << "num_str must stay alive until after outer_add";
  EXPECT_EQ(CountReleases(graph, num_str), 1);
  EXPECT_EQ(CountReleases(graph, outer_add), 0);
}

TEST_F(ARCPassTest, CriticalEdgeBranchReleasesDeadArmOnce) {
  auto* head = TargetEntryInstr::New();
  auto* entry = GraphEntryInstr::New(head);
  auto* then_bb = TargetEntryInstr::New();
  auto* join_bb = JoinEntryInstr::New();

  auto* graph = FlowGraph::New("branch_drop", nullptr, entry);

  auto* cond = ParameterInstr::New(nullptr, 0);
  cond->SetCompileType(CompileType::Bool());
  graph->AddParameter(cond);

  auto* str_arg = ParameterInstr::New(nullptr, 1);
  str_arg->SetCompileType(CompileType::String());
  graph->AddParameter(str_arg);

  auto* fallback = ConstantInstr::New(String::New("default"));
  fallback->SetCompileType(CompileType::String());

  // Critical edge: head -> join_bb (when cond is false)
  auto* branch = BranchInstr::New(Value::New(cond), then_bb, nullptr, join_bb);
  Instruction::Link(head, fallback);
  Instruction::Link(fallback, branch);

  auto* then_list = NewListInstr::New({Value::New(str_arg)});
  then_list->SetCompileType(CompileType::Seq(CompileType::String()));
  Instruction::Link(then_bb, then_list);
  Instruction::Link(then_list, GotoInstr::New(join_bb));

  auto* phi = join_bb->NewPhi();
  phi->SetCompileType(CompileType::Any());
  phi->AddIncoming(then_bb, Value::New(then_list));
  phi->AddIncoming(head, Value::New(fallback));
  auto* ret = ReturnInstr::New(Value::New(phi));
  Instruction::Link(join_bb, ret);

  graph->SetSignature({CompileType::Bool(), CompileType::String()}, CompileType::Any());
  graph->Finalize();
  Inserter::Run(graph);

  // `str_arg` is consumed by `then_bb`'s phi edge, so it must be released exactly once
  // (on the false/else edge) and never retained.
  EXPECT_EQ(CountRetains(graph, str_arg), 0);
  EXPECT_EQ(CountReleases(graph, str_arg), 1);

  // Verify `then_bb` itself has no Release(str_arg).
  for (Instruction* instr : CollectInstructions(then_bb)) {
    if (const auto rel = instr->AsRelease()) {
      EXPECT_NE(rel->GetValue()->GetDefinition(), str_arg);
    }
  }
}

TEST_F(ARCPassTest, UpdateRecordMarksInPlaceMoveOnlyOnLastUse) {
  auto [graph, body] = MakeSingleBlockGraph("update_record");

  auto* rec_type = CompileType::Record({
      {.name = "label", .type = CompileType::String(), .optional = false},
  });

  auto* base = ParameterInstr::New(nullptr, 0);
  base->SetCompileType(rec_type);
  graph->AddParameter(base);

  auto* new_str = ConstantInstr::New(String::New("updated"));
  new_str->SetCompileType(CompileType::String());

  auto* prop = Property::FindOrCreate(String::New("label"), Type::StringType());
  auto* load = LoadPropertyInstr::New(Value::New(base), prop);
  load->SetCompileType(CompileType::String());

  auto* len = LoadLengthInstr::New(Value::New(load));
  len->SetCompileType(CompileType::Int());
  auto* keep = BenchmarkKeepInstr::New(Value::New(len));

  auto* upd = UpdateRecordInstr::New(Value::New(base), {{prop, Value::New(new_str)}});
  upd->SetCompileType(rec_type);

  auto* ret = ReturnInstr::New(Value::New(upd));

  Instruction::Link(body, base);
  Instruction::Link(base, new_str);
  Instruction::Link(new_str, load);
  Instruction::Link(load, len);
  Instruction::Link(len, keep);
  Instruction::Link(keep, upd);
  Instruction::Link(upd, ret);

  graph->SetSignature({rec_type}, rec_type);
  graph->Finalize();
  Inserter::Run(graph);

  EXPECT_TRUE(upd->IsMoveBase());
  EXPECT_TRUE(load->IsMove());
  // `load` took ownership of the moved-out field and wasn't returned, so it is released once.
  EXPECT_EQ(CountReleases(graph, load), 1);
  // `base` was moved into `upd`, so no separate Release(base) should be emitted.
  EXPECT_EQ(CountReleases(graph, base), 0);
}

TEST_F(ARCPassTest, InfersBorrowedParameterAcrossHelperCall) {
  ModuleGraph module{};

  // Helper: fn read_len(s: String) -> Int { return len(s) }
  auto* helper_fn = Function::New(String::New("read_len"));
  auto [helper_graph, helper_body] = MakeSingleBlockGraph("read_len", helper_fn);

  auto* s_param = ParameterInstr::New(nullptr, 0);
  s_param->SetCompileType(CompileType::String());
  helper_graph->AddParameter(s_param);

  auto* len_instr = LoadLengthInstr::New(Value::New(s_param));
  len_instr->SetCompileType(CompileType::Int());
  auto* helper_ret = ReturnInstr::New(Value::New(len_instr));

  Instruction::Link(helper_body, s_param);
  Instruction::Link(s_param, len_instr);
  Instruction::Link(len_instr, helper_ret);

  helper_graph->SetSignature({CompileType::String()}, CompileType::Int());
  helper_graph->Finalize();
  module.Add(helper_graph);

  // Caller: fn caller(x: String) -> String { _ = read_len(x); return x }
  auto* caller_fn = Function::New(String::New("caller"));

  auto [caller_graph, caller_body] = MakeSingleBlockGraph("caller", caller_fn);
  auto* x_param = ParameterInstr::New(nullptr, 0);
  x_param->SetCompileType(CompileType::String());
  caller_graph->AddParameter(x_param);
  auto* load_fn = LoadFunctionInstr::New(helper_fn);
  load_fn->SetCompileType(CompileType::Function({CompileType::String()}, CompileType::Int()));
  auto* call = CallInstr::New(Value::New(load_fn), {Value::New(x_param)});
  call->SetCompileType(CompileType::Int());
  auto* caller_ret = ReturnInstr::New(Value::New(x_param));
  Instruction::Link(caller_body, x_param);
  Instruction::Link(x_param, load_fn);
  Instruction::Link(load_fn, call);
  Instruction::Link(call, caller_ret);
  caller_graph->SetSignature({CompileType::String()}, CompileType::String());
  caller_graph->Finalize();
  module.Add(caller_graph);
  Inserter::Run(&module);
  EXPECT_TRUE(s_param->IsBorrowed());
  EXPECT_FALSE(x_param->IsBorrowed()) << "x_param escapes via ReturnInstr so it must remain owned";
  EXPECT_EQ(CountRetains(caller_graph, x_param), 0) << "Borrowed callee should not require Retain at call site";
  EXPECT_EQ(CountReleases(helper_graph, s_param), 0) << "Borrowed callee must not Release its parameter";
}

TEST_F(ARCPassTest, StackAllocatedDefinitionsEmitNoRetainOrRelease) {
  auto [graph, body] = MakeSingleBlockGraph("stack_alloc");

  auto* elem = ConstantInstr::New(String::New("item"));
  elem->SetCompileType(CompileType::String());

  auto* stack_list = NewListInstr::New({Value::New(elem)});
  stack_list->SetCompileType(CompileType::Seq(CompileType::String()));
  stack_list->SetStackAllocated(true);

  auto* len = LoadLengthInstr::New(Value::New(stack_list));
  len->SetCompileType(CompileType::Int());

  auto* ret = ReturnInstr::New(Value::New(len));

  Instruction::Link(body, elem);
  Instruction::Link(elem, stack_list);
  Instruction::Link(stack_list, len);
  Instruction::Link(len, ret);

  graph->SetSignature({}, CompileType::Int());
  graph->Finalize();
  Inserter::Run(graph);

  EXPECT_EQ(CountRetains(graph, stack_list), 0);
  EXPECT_EQ(CountReleases(graph, stack_list), 0);
}

TEST_F(ARCPassTest, BorrowedProjectionRetainedWhenConsumed) {
  auto [graph, body] = MakeSingleBlockGraph("borrowed_projection");

  auto* list_type = CompileType::Seq(CompileType::String());
  auto* list_param = ParameterInstr::New(nullptr, 0);
  list_param->SetCompileType(list_type);
  graph->AddParameter(list_param);

  auto* zero = ConstantInstr::New(Int::New(0));
  zero->SetCompileType(CompileType::Int());

  // `LoadIndexInstr` is collected into `borrowed_` in `CollectBorrowedDefinitions`.
  auto* elem = LoadIndexInstr::New(Value::New(list_param), Value::New(zero));
  elem->SetCompileType(CompileType::String());

  // `ReturnInstr` consumes `elem`, requiring a Retain before Return.
  auto* ret = ReturnInstr::New(Value::New(elem));

  Instruction::Link(body, list_param);
  Instruction::Link(list_param, zero);
  Instruction::Link(zero, elem);
  Instruction::Link(elem, ret);

  graph->SetSignature({list_type}, CompileType::String());
  graph->Finalize();
  Inserter::Run(graph);

  EXPECT_EQ(CountRetains(graph, elem), 1) << "Borrowed LoadIndex must be retained when returned";
  EXPECT_EQ(CountReleases(graph, elem), 0);
  // `list_param` is not returned, so it is released after its last use (`LoadIndex`).
  EXPECT_EQ(CountReleases(graph, list_param), 1);
}

TEST_F(ARCPassTest, UpdateRecordPreservesBaseWhenStillLive) {
  auto [graph, body] = MakeSingleBlockGraph("update_record_shared");

  auto* rec_type = CompileType::Record({
      {.name = "label", .type = CompileType::String(), .optional = false},
  });

  auto* base = ParameterInstr::New(nullptr, 0);
  base->SetCompileType(rec_type);
  graph->AddParameter(base);

  auto* new_str = ConstantInstr::New(String::New("updated"));
  new_str->SetCompileType(CompileType::String());

  auto* prop = Property::FindOrCreate(String::New("label"), Type::StringType());
  auto* load = LoadPropertyInstr::New(Value::New(base), prop);
  load->SetCompileType(CompileType::String());

  auto* upd = UpdateRecordInstr::New(Value::New(base), {{prop, Value::New(new_str)}});
  upd->SetCompileType(rec_type);

  // Keep `base` alive after `upd` so `upd` cannot move `base` destructively.
  auto* keep_base = BenchmarkKeepInstr::New(Value::New(base));
  auto* ret = ReturnInstr::New(Value::New(upd));

  Instruction::Link(body, base);
  Instruction::Link(base, new_str);
  Instruction::Link(new_str, load);
  Instruction::Link(load, upd);
  Instruction::Link(upd, keep_base);
  Instruction::Link(keep_base, ret);

  graph->SetSignature({rec_type}, rec_type);
  graph->Finalize();
  Inserter::Run(graph);

  EXPECT_FALSE(upd->IsMoveBase());
  EXPECT_FALSE(load->IsMove());
  // `base` is consumed by `upd` while still live for `keep_base`, so it must be retained once.
  EXPECT_EQ(CountRetains(graph, base), 1);
  // `base` is released once after its true last use (`keep_base`).
  EXPECT_EQ(CountReleases(graph, base), 1);
}

TEST_F(ARCPassTest, LoopCarriedValueReleasedOnlyOnExitEdge) {
  auto* preheader = TargetEntryInstr::New();
  auto* entry = GraphEntryInstr::New(preheader);
  auto* header = JoinEntryInstr::New();
  auto* loop_body = TargetEntryInstr::New();
  auto* exit_bb = TargetEntryInstr::New();

  auto* graph = FlowGraph::New("loop_arc", nullptr, entry);

  auto* cond = ParameterInstr::New(nullptr, 0);
  cond->SetCompileType(CompileType::Bool());
  graph->AddParameter(cond);

  auto* str_arg = ParameterInstr::New(nullptr, 1);
  str_arg->SetCompileType(CompileType::String());
  graph->AddParameter(str_arg);

  Instruction::Link(preheader, GotoInstr::New(header));

  auto* branch = BranchInstr::New(Value::New(cond), loop_body, exit_bb, nullptr);
  Instruction::Link(header, branch);

  auto* len = LoadLengthInstr::New(Value::New(str_arg));
  len->SetCompileType(CompileType::Int());
  auto* keep = BenchmarkKeepInstr::New(Value::New(len));
  Instruction::Link(loop_body, len);
  Instruction::Link(len, keep);
  Instruction::Link(keep, GotoInstr::New(header));

  auto* ret = ReturnInstr::New();
  Instruction::Link(exit_bb, ret);

  graph->SetSignature({CompileType::Bool(), CompileType::String()}, CompileType::None());
  graph->Finalize();
  Inserter::Run(graph);

  EXPECT_EQ(CountRetains(graph, str_arg), 0);
  EXPECT_EQ(CountReleases(graph, str_arg), 1);

  // Release must be inserted at the start of `exit_bb`, never inside `loop_body`.
  EXPECT_TRUE(CollectInstructions(loop_body)[0]->IsLoadLength());
  const auto* exit_first = CollectInstructions(exit_bb)[0]->AsRelease();
  ASSERT_NE(exit_first, nullptr);
  EXPECT_EQ(exit_first->GetValue()->GetDefinition(), str_arg);
}

TEST_F(ARCPassTest, DuplicateConsumedInputsRetainOnce) {
  auto [graph, body] = MakeSingleBlockGraph("dup_inputs");

  auto* str_arg = ParameterInstr::New(nullptr, 0);
  str_arg->SetCompileType(CompileType::String());
  graph->AddParameter(str_arg);

  auto* list = NewListInstr::New({Value::New(str_arg), Value::New(str_arg)});
  list->SetCompileType(CompileType::Seq(CompileType::String()));

  auto* ret = ReturnInstr::New(Value::New(list));

  Instruction::Link(body, str_arg);
  Instruction::Link(str_arg, list);
  Instruction::Link(list, ret);

  graph->SetSignature({CompileType::String()}, CompileType::Seq(CompileType::String()));
  graph->Finalize();
  Inserter::Run(graph);

  // Backward scan sees second input as last use (transfers ownership) and first input as non-last use (1 Retain).
  EXPECT_EQ(CountRetains(graph, str_arg), 1);
  EXPECT_EQ(CountReleases(graph, str_arg), 0);
}
}  // namespace kura
