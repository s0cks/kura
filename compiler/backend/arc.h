#ifndef KURA_ARC_H
#define KURA_ARC_H

#include <unordered_map>
#include <unordered_set>

#include "compiler/backend/compile_type.h"
#include "compiler/backend/flow_graph.h"

namespace kura::arc {
using DefSet = std::unordered_set<Definition*>;

static inline auto TypeNeedsARC(const CompileType* type) -> bool {
  if (!type)
    return false;

  switch (type->GetKind()) {
    case CompileType::kNever:
    case CompileType::kNone:
    case CompileType::kBool:
    case CompileType::kInt:
    case CompileType::kFloat:
    case CompileType::kNumber:
#define DEFINE_CASE(Name) case CompileType::k##Name:
      FOR_EACH_COLOR_MODEL(DEFINE_CASE)
#undef DEFINE_CASE
    case CompileType::kVec2:
    case CompileType::kVec3:
    case CompileType::kRect:
    case CompileType::kPx:
    case CompileType::kPct:
    case CompileType::kFr:
    case CompileType::kHandle:
      return false;
    case CompileType::kDistinct:
      return TypeNeedsARC(type->GetUnderlying());
    default:
      return true;  // kString, kSeq, kRecord, kNode, kFunction (closure), kAny, kUnion, kVariant
  }
}

class Inserter {
 private:
  FlowGraph* graph_;
  ModuleGraph* module_;
  DefSet borrowed_{};
  std::unordered_map<EntryInstr*, DefSet> live_in_{};
  std::unordered_map<EntryInstr*, DefSet> live_out_{};

  void SplitCriticalEdges();
  void MarkDestructivePropertyMoves();
  void CollectBorrowedDefinitions();
  void ComputeLiveness();
  void InsertRetainsAndReleases();

  auto IsOwnedARC(Definition* def) const -> bool;
  auto InputIsConsumed(Instruction* instr, uint64_t idx) const -> bool;
  static auto GetConcatRoot(Instruction* instr) -> Instruction*;
  static void InsertAtBlockStart(EntryInstr* entry_block, Instruction* new_instr);
  static void InferBorrowedParameters(ModuleGraph* module);
  static auto ParameterCanBorrow(ModuleGraph* module, FlowGraph* graph, ParameterInstr* param) -> bool;

 public:
  explicit Inserter(FlowGraph* graph, ModuleGraph* module) :
    graph_(graph),
    module_(module) {}
  ~Inserter() = default;

  void Execute();

 public:
  static void Run(ModuleGraph* module);
  static void Run(FlowGraph* graph, ModuleGraph* module = nullptr);
};
}  // namespace kura::arc

#endif  // KURA_ARC_H
