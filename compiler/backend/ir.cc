#include "compiler/backend/ir.h"

#include <cstdlib>
#include <cstring>
#include <sstream>

#include "compiler/backend/flow_graph.h"
#include "compiler/backend/gir.h"
#include "heap/color_model.h"
#include "runtime/color.h"
#include "runtime/function.h"
#include "runtime/local_scope.h"

namespace kura {
#define DEFINE_ACCEPT(Name)                                   \
  auto Name##Instr::Accept(InstructionVisitor* vis) -> bool { \
    return vis->Visit##Name(this);                            \
  }

FOR_EACH_INSTRUCTION(DEFINE_ACCEPT)
#undef DEFINE_ACCEPT

auto Value::Name(const Value* value) -> std::string {
  if (!value || !value->GetDefinition())
    return "<none>";

  return "%" + std::to_string(value->GetDefinition()->GetId());
}

static inline auto Name(const EntryInstr* block) -> std::string {
  if (!block)
    return "<none>";

  return "B" + std::to_string(block->GetBlockId());
}

static inline auto Name(const LocalVariable* local) -> std::string {
  if (!local || !local->GetName())
    return "<local>";

  return std::string(local->GetName()->GetData());
}

auto Value::ToString() const -> std::string {
  return Name(this);
}

auto PanicInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "PanicInsr(";
  if (HasMessage())
    ss << "message=" << Value::Name(GetMessage());
  ss << ")";
  return ss.str();
}

auto ConstantInstr::GetCanonicalKey() const -> std::string {
  switch (value_->GetType()) {
    case kNoneType:
      return "none";
    case kBoolType:
      return (dynamic_cast<Bool*>(value_)->GetValue() ? "bool:1" : "bool:0");
    case kIntType:
      return "int:" + std::to_string(dynamic_cast<Int*>(value_)->GetValue());
    case kFloatType: {
      const double v = dynamic_cast<Float*>(value_)->GetValue();
      uint64_t bits = 0;
      memcpy(&bits, &v, sizeof(bits));
      return "float:" + std::to_string(bits);
    }
    case kStringType:
      return "str:" + std::string(dynamic_cast<String*>(value_)->GetData());

#define DEFINE_CASE(Name)                                                                                   \
  case k##Name##Type: {                                                                                     \
    const auto c = static_cast<Name*>(value_);                                                              \
    const auto& storage = c->GetStorage();                                                                  \
    return std::string{#Name} + ":" + std::to_string(storage.c0) + ":" + std::to_string(storage.c1) + ":" + \
           std::to_string(storage.c2) + ":" + std::to_string(storage.a);                                    \
  }

      FOR_EACH_COLOR_MODEL(DEFINE_CASE)
#undef DEFINE_CASE

    case kPxType: {
      const float v = dynamic_cast<Px*>(value_)->GetValue();
      uint32_t bits = 0;
      memcpy(&bits, &v, sizeof(bits));
      return "px:" + std::to_string(bits);
    }
    default:
      return "ptr:" + std::to_string(reinterpret_cast<uintptr_t>(value_));
  }
}

auto ConstantInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Constant(" << (GetValue() ? GetValue()->ToString() : "null") << ")";
  return ss.str();
}

auto ReturnInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Return(";
  if (HasValue())
    ss << Value::Name(GetValue());

  ss << ")";
  return ss.str();
}

auto GraphEntryInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "GraphEntry(block_id=" << GetBlockId() << ")";
  return ss.str();
}

auto TargetEntryInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "TargetEntry(block_id=" << GetBlockId() << ")";
  return ss.str();
}

auto JoinEntryInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "JoinEntry(block_id=" << GetBlockId() << ")";
  return ss.str();
}

auto BranchInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Branch(" << Value::Name(GetCondition()) << ", then=" << Name(GetThen());
  if (HasElse())
    ss << ", else=" << Name(GetElse());

  ss << ", join=" << Name(GetJoin()) << ")";
  return ss.str();
}

auto GotoInstr::ToString() const -> std::string {
  return "Goto(" + Name(GetTarget()) + ")";
}

auto NewNodeInstr::ToString() const -> std::string {
  switch (GetKind()) {
#define DEFINE_CASE(Name, Tag) \
  case Kind::k##Name:          \
    return "NewNode(" #Name ")";

    FOR_EACH_ELEMENT_NODE(DEFINE_CASE)
#undef DEFINE_CASE
    default:
      return "NewNode(Unknown)";
  }
}

auto BinaryOpInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "BinaryOp(" << GetOp() << ", " << Value::Name(GetLeft()) << ", " << Value::Name(GetRight()) << ")";
  return ss.str();
}

auto UnaryOpInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "UnaryOp(" << GetOp() << ", " << Value::Name(GetValue()) << ")";
  return ss.str();
}

auto CallInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Call(" << Value::Name(GetTarget());
  for (const auto& arg : GetArgs())
    ss << ", " << Value::Name(arg);

  ss << ")";
  return ss.str();
}

auto MathCallInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "MathCall(";
  ss << "op=" << GetOp() << ", ";
  for (const auto& arg : GetArgs())
    ss << ", " << Value::Name(arg);

  ss << ")";
  return ss.str();
}

auto PipeCallInstr::ToString() const -> std::string {
  return "PipeCall()";
}

auto EntryInstr::GetLastInstruction() -> Instruction* {
  Instruction* last = this;
  while (last->HasNext())
    last = last->GetNext();

  return last;
}

auto GraphEntryInstr::GetLastInstruction() -> Instruction* {
  return HasTarget() ? GetTarget()->GetLastInstruction() : this;
}

auto NewRecordInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "NewRecord(properties=" << GetProperties();
  for (const auto input : GetInputs())
    ss << ", spread=" << Value::Name(input);
  if (IsStackAllocated())
    ss << ", stack";
  ss << ")";
  return ss.str();
}

auto StorePropertyInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "StoreProperty(" << Value::Name(GetInstance()) << ", " << GetProperty()->GetPropertyName()->GetData() << ", "
     << Value::Name(GetValue()) << ")";
  return ss.str();
}

auto LoadLocalInstr::ToString() const -> std::string {
  return "LoadLocal(" + Name(GetLocal()) + ")";
}

auto StoreLocalInstr::ToString() const -> std::string {
  return "StoreLocal(" + Name(GetLocal()) + ", " + Value::Name(GetValue()) + ")";
}

auto NewListInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "NewList(";
  const auto& values = GetInputs();
  for (auto idx = 0; idx < values.size(); idx++) {
    ss << Value::Name(values[idx]);
    if (idx < values.size() - 1)
      ss << ", ";
  }

  if (IsStackAllocated())
    ss << (values.empty() ? "stack" : ", stack");
  ss << ")";
  return ss.str();
}

auto NewTupleInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "NewTupleInstr(";
  ss << ")";
  return ss.str();
}

auto SpreadInstr::ToString() const -> std::string {
  return "Spread(" + Value::Name(GetInstance()) + ", " + Value::Name(GetValue()) + ")";
}

auto StoreIndexInstr::ToString() const -> std::string {
  return "StoreIndex(" + Value::Name(GetInstance()) + ", " + Value::Name(GetIndex()) + ", " + Value::Name(GetValue()) +
         ")";
}

auto LoadIndexInstr::ToString() const -> std::string {
  return "LoadIndex(" + Value::Name(GetInstance()) + ", " + Value::Name(GetIndex()) + ")";
}

auto LoadLengthInstr::ToString() const -> std::string {
  return "LoadLength(" + Value::Name(GetInstance()) + ")";
}

auto LoadPropertyInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "LoadProperty(" << Value::Name(GetInstance()) << ", " << GetProperty()->GetPropertyName()->GetData() << ")";
  return ss.str();
}

auto LoadPropertySafelyInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "LoadPropertySafely(" << Value::Name(GetInstance()) << ", " << GetProperty()->GetPropertyName()->GetData()
     << ")";
  return ss.str();
}

auto LoadFunctionInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "LoadFunction(" << (GetFunction() ? std::string(GetFunction()->GetName()->GetData()) : "<none>") << ")";
  return ss.str();
}

auto ParameterInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << (IsCapture() ? "Capture(" : "Parameter(") << GetIndex() << ", " << Name(GetLocal()) << ")";
  return ss.str();
}

auto NewVariantInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "NewVariant(" << GetVariantName();
  if (HasPayload())
    ss << ", " << Value::Name(GetPayload());

  if (IsStackAllocated())
    ss << ", stack";
  ss << ")";
  return ss.str();
}

auto TestVariantInstr::ToString() const -> std::string {
  return "TestVariant(" + Value::Name(GetValue()) + ", " + GetVariantName() + ")";
}

auto LoadVariantPayloadInstr::ToString() const -> std::string {
  return "LoadVariantPayload(" + Value::Name(GetValue()) + ", " + GetVariantName() + ")";
}

auto NewClosureInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "NewClosure(" << (GetTarget() ? GetTarget()->GetName() : std::string("<none>"));
  for (const auto& capture : GetCaptures())
    ss << ", " << Value::Name(capture);

  if (IsStackAllocated())
    ss << ", stack";
  ss << ")";
  return ss.str();
}

auto PhiInstr::Incoming::ToString() const -> std::string {
  return Name(predecessor) + ":" + Value::Name(value);
}

auto PhiInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Phi(";
  for (auto idx = 0; idx < GetNumberOfIncoming(); idx++) {
    ss << GetIncomingAt(idx).ToString();
    if (idx < GetNumberOfIncoming() - 1)
      ss << ", ";
  }

  ss << ")";
  return ss.str();
}

auto AllocInstr::ToString() const -> std::string {
  return "Alloc()";
}

auto LabelInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Label(";
  if (HasLabel())
    ss << GetLabel()->GetData();

  ss << ")";
  return ss.str();
}

auto TracyBeginZoneInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "TracyBeginZoneInstr(";
  ss << "name=" << zone_.name;
  if (!zone_.function.empty())
    ss << ", function=" << zone_.function;
  ss << ")";
  return ss.str();
}

auto TracyEndZoneInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "TracyEndZoneInstr(";
  if (!name_.empty())
    ss << "name=" << name_;
  ss << ")";
  return ss.str();
}

auto RetainInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "RetainInstr(";
  ss << "value=" << Value::Name(GetValue());
  ss << ")";
  return ss.str();
}

auto ReleaseInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "ReleaseInstr(";
  ss << "value=" << Value::Name(GetValue());
  ss << ")";
  return ss.str();
}

auto UpdateRecordInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "UpdateRecordInstr(";
  ss << "base=" << Value::Name(GetBase()) << ", ";
  ss << "entries=" << entries_.size() << ", ";
  ss << "move_base=" << move_base_;
  ss << ")";
  return ss.str();
}

auto SeqAppendInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "SeqAppendInstr(";
  ss << "seq=" << Value::Name(GetSeq()) << ", ";
  ss << "item=" << Value::Name(GetItem());
  ss << ")";
  return ss.str();
}

auto NewColorInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "NewColor(";
  ss << "model=" << GetModel() << ", ";
  ss << "value=" << Value::Name(GetC0()) << ", ";
  ss << "value=" << Value::Name(GetC1()) << ", ";
  ss << "value=" << Value::Name(GetC2()) << ", ";
  ss << "value=" << Value::Name(GetAlpha()) << ", ";
  ss << ")";
  return ss.str();
}

auto CastColorInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "CastColor(";
  ss << "target=" << GetTarget() << ", ";
  ss << "value=" << Value::Name(GetValue());
  ss << ")";
  return ss.str();
}

auto AssertInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Assert(";
  ss << "cond=" << Value::Name(GetCond()) << ", ";
  if (GetMessage())
    ss << "message=" << Value::Name(GetMessage()) << ", ";
  ss << "file=" << file_ << ", ";
  ss << "line=" << line_ << ", ";
  ss << "column=" << column_ << ", ";
  if (has_operands_)
    ss << "left=" << Value::Name(GetLeft()) << ", right=" << Value::Name(GetRight()) << ", ";
  ss << "fail_fast=" << fail_fast_;
  ss << ")";
  return ss.str();
}

auto CastInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "CastInstr(";
  ss << "from=" << GetFromType() << ", ";
  ss << "to=" << GetToType() << ", ";
  ss << "value=" << Value::Name(GetValue());
  ss << ")";
  return ss.str();
}

auto SliceTupleInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "SliceTuple(";
  ss << "value=" << Value::Name(GetValue()) << ", ";
  ss << "prefix=" << GetPrefix() << ", ";
  ss << "suffix=" << GetSuffix();
  ss << ")";
  return ss.str();
}

auto BenchmarkKeepInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "BenchmarkKeep(";
  ss << "value=" << Value::Name(GetValue());
  ss << ")";
  return ss.str();
}

auto BenchmarkTimerInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "BenchmarkTimer(";
  ss << "state=" << Value::Name(GetState()) << ", ";
  ss << "pause=" << IsPause();
  ss << ")";
  return ss.str();
}

auto BenchmarkStartInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "BenchmarkKeep(";
  ss << "state=" << Value::Name(GetState());
  ss << ")";
  return ss.str();
}

auto BenchmarkStopInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "BenchmarkStop(";
  ss << "state=" << Value::Name(GetState());
  ss << ")";
  return ss.str();
}

auto DeferInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Defer(";
  ss << "result=" << Value::Name(GetResult());
  ss << ")";
  return ss.str();
}

auto CallNativeInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "CallNative(";
  ss << "symbol=" << GetSymbol() << ", ";
  ss << "args=[";
  for (const auto& arg : GetArgs())
    ss << ", " << Value::Name(arg);
  ss << "], ";
  ss << "return_type=" << GetReturnType()->ToString();
  ss << ")";
  return ss.str();
}

auto PerformInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Perform(";
  // TODO(@s0cks): implement
  ss << ")";
  return ss.str();
}

auto SuspendInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Suspend(";
  // TODO(@s0cks): implement
  ss << ")";
  return ss.str();
}

auto ResumeValueInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "ResumeValue(";
  // TODO(@s0cks): implement
  ss << ")";
  return ss.str();
}

auto PushHandlerInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "PushHandler(";
  // TODO(@s0cks): implement
  ss << ")";
  return ss.str();
}

auto PopHandlerInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "PopHandler(";
  // TODO(@s0cks): implement
  ss << ")";
  return ss.str();
}

auto ResumeInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Resume(";
  // TODO(@s0cks): implement
  ss << ")";
  return ss.str();
}

auto StoreFrameInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "StoreFrame(";
  // TODO(@s0cks): implement
  ss << ")";
  return ss.str();
}

auto LoadFrameInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "LoadFrame(";
  // TODO(@s0cks): implement
  ss << ")";
  return ss.str();
}

auto CancelInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Cancel(";
  // TODO(@s0cks): implement
  ss << ")";
  return ss.str();
}

auto DecayErrorInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "DecayErrorInstr(";
  // TODO(@s0cks): implement
  ss << ")";
  return ss.str();
}

auto UnwrapErrorInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "UnwrapError(";
  // TODO(@s0cks): implement
  ss << ")";
  return ss.str();
}

auto NewChanInstr::ToString() const -> std::string {
  return "NewChan(cap=" + Value::Name(GetCapacity()) + ")";
}

auto TrySendInstr::ToString() const -> std::string {
  return "TrySend(" + Value::Name(GetTarget()) + ", " + Value::Name(GetValue()) + ")";
}

auto TryRecvInstr::ToString() const -> std::string {
  return "TryRecv(" + Value::Name(GetTarget()) + ")";
}

auto CloseInstr::ToString() const -> std::string {
  return "Close(" + Value::Name(GetTarget()) + ")";
}

auto SuspendChanInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "SuspendChan(" << (is_send_ ? "send" : "recv") << ", " << Value::Name(GetChannel());
  if (is_send_ && GetValue())
    ss << ", " << Value::Name(GetValue());
  ss << ", step=" << step_ << ")";
  return ss.str();
}

auto SelectInstr::ToString() const -> std::string {
  return "Select(cases=" + std::to_string(cases_.size()) + ", default=" + (has_default_ ? "true" : "false") + ")";
}

auto CloneInstr::ToString() const -> std::string {
  std::stringstream ss{};
  ss << "Clone(";
  ss << "value=" << Value::Name(GetValue());
  ss << ")";
  return ss.str();
}
}  // namespace kura
