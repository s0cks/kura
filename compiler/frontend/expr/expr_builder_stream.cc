#include "compiler/frontend/expr/expr_builder.h"
#include "compiler/frontend/expr/locals_scope.h"

namespace kura::expr {
using cst::Node;

static auto CollectIntersectChannels(const cst::Node* node, std::vector<const cst::Node*>& out) -> bool {
  if (const auto* join = node->As<cst::ChannelJoin>()) {
    for (const auto* ch : join->channels)
      out.push_back(ch);
    return true;
  }

  if (const auto* bin = node->As<cst::Binary>(); bin && bin->op == BinaryOp::kIntersect) {
    const auto collect_leaf = [&](auto& self, const cst::Node* n) -> void {
      if (const auto* inner_join = n->As<cst::ChannelJoin>()) {
        for (const auto* ch : inner_join->channels)
          out.push_back(ch);
        return;
      }
      if (const auto* inner_bin = n->As<cst::Binary>(); inner_bin && inner_bin->op == BinaryOp::kIntersect) {
        self(self, inner_bin->lhs);
        self(self, inner_bin->rhs);
        return;
      }
      out.push_back(n);
    };
    collect_leaf(collect_leaf, bin->lhs);
    collect_leaf(collect_leaf, bin->rhs);
    return true;
  }

  return false;
}

static inline auto HasPlaceholder(const cst::Node* root) -> bool {
  std::vector<const cst::Node*> stack{root};
  while (!stack.empty()) {
    const auto* node = stack.back();
    stack.pop_back();
    if (node->Is<cst::Placeholder>())
      return true;

    node->ForEachChild([&](const cst::Node* child) {
      stack.push_back(child);
    });
  }

  return false;
}

auto ExprBuilder::BuildChannelJoin(const cst::ChannelJoin* join) -> Expr* {
  ExprList channels{};
  channels.reserve(join->channels.size());
  for (const auto* ch : join->channels) {
    if (ch->Is<cst::BlackholeSink>())
      channels.push_back(nullptr);
    else
      channels.push_back(Build(ch));
  }

  return ChannelJoinExpr::New(std::move(channels));
}

auto ExprBuilder::BuildChannelMerge(const cst::ChannelMerge* merge) -> Expr* {
  ExprList channels{};
  channels.reserve(merge->channels.size());
  for (const auto* ch : merge->channels) {
    if (ch->Is<cst::BlackholeSink>())
      channels.push_back(nullptr);
    else
      channels.push_back(Build(ch));
  }
  return ChannelMergeExpr::New(std::move(channels));
}

auto ExprBuilder::BuildBlackholeSink(const cst::BlackholeSink* sink) -> Expr* {
  Error(sink,
        "`_` blackhole sink can only be used as the target of a stream operator (`~>`, `<~`, `~=>`, `<=~`, `~:>`)");
}

auto ExprBuilder::BuildStreamTarget(const cst::Node* target_node, const Span& where, bool& is_auto_lifted) -> Expr* {
  is_auto_lifted = false;

  if (target_node->Is<cst::BlackholeSink>())
    return nullptr;

  std::vector<const cst::Node*> join_channels{};
  if (CollectIntersectChannels(target_node, join_channels)) {
    ExprList channels{};
    channels.reserve(join_channels.size());
    for (const auto* ch : join_channels) {
      if (ch->Is<cst::BlackholeSink>())
        channels.push_back(nullptr);
      else
        channels.push_back(Build(ch));
    }
    return ChannelJoinExpr::New(std::move(channels));
  }

  if (const auto* join = target_node->As<cst::ChannelJoin>())
    return BuildChannelJoin(join);

  if (const auto* merge = target_node->As<cst::ChannelMerge>())
    return BuildChannelMerge(merge);

  const bool is_stage = [&]() -> bool {
    if (HasPlaceholder(target_node))
      return true;

    if (target_node->Is<cst::Lambda>() || target_node->Is<cst::Cast>() || target_node->Is<cst::VariantRef>())
      return true;

    if (const auto* call = target_node->As<cst::Call>(); call != nullptr && !call->optional) {
      if (const auto* var = call->callee->As<cst::VarRef>()) {
        if (var->name.text != "channel" && var->name.text != "spawn")
          return true;
      } else {
        return true;
      }
    }

    if (const auto* var = target_node->As<cst::VarRef>()) {
      const auto qname = Qualify(var->name.text);
      if (function_names_.contains(qname))
        return true;
    }

    return false;
  }();

  if (is_stage) {
    is_auto_lifted = true;
    LocalsScope lambda_scope(this);
    const auto param_name = "%stream_item" + std::to_string(pipe_count_++);
    auto* param = CreateLocal(where, param_name);
    Expr* applied = ApplyStage(LoadLocalExpr::New(param), target_node, where);
    return LambdaExpr::New(LambdaExpr::ParamList{param}, ToSeq(applied));
  }

  return Build(target_node);
}

auto ExprBuilder::BuildStreamPipe(const cst::StreamPipe* pipe) -> Expr* {
  CheckCanSuspendChannel(pipe, "stream forwarding operator");

  const bool is_backward = IsBackward(pipe->op);
  const bool is_spill = IsSpill(pipe->op);
  const PipeMode mode = ToPipeMode(pipe->op);

  const cst::Node* src_node = is_backward ? pipe->rhs : pipe->lhs;
  const cst::Node* dst_node = is_backward ? pipe->lhs : pipe->rhs;

  Expr* source = nullptr;
  std::vector<const cst::Node*> src_join_channels{};
  if (CollectIntersectChannels(src_node, src_join_channels)) {
    ExprList channels{};
    channels.reserve(src_join_channels.size());
    for (const auto* ch : src_join_channels) {
      if (ch->Is<cst::BlackholeSink>())
        channels.push_back(nullptr);
      else
        channels.push_back(Build(ch));
    }
    source = ChannelJoinExpr::New(std::move(channels));
  } else {
    source = Build(src_node);
  }

  bool is_auto_lifted = false;
  Expr* target = BuildStreamTarget(dst_node, pipe->span, is_auto_lifted);

  return StreamPipeExpr::New(source, target, mode, is_spill, /*returns_channel=*/is_auto_lifted);
}

auto ExprBuilder::BuildPipeFork(const cst::PipeFork* fork) -> Expr* {
  if (fork->IsStream()) {
    std::vector<const cst::Node*> join_channels{};
    if (CollectIntersectChannels(fork, join_channels)) {
      ExprList channels{};
      channels.reserve(join_channels.size());
      for (const auto* ch : join_channels) {
        if (ch->Is<cst::BlackholeSink>())
          channels.push_back(nullptr);
        else
          channels.push_back(Build(ch));
      }
      return ChannelJoinExpr::New(std::move(channels));
    }

    CheckCanSuspendChannel(fork, "`~:>` stream fork operator");
    Expr* source = Build(fork->input);
    bool ok_lifted = false;
    bool err_lifted = false;
    Expr* ok_target = BuildStreamTarget(fork->ok_branch, fork->span, ok_lifted);
    Expr* err_target = BuildStreamTarget(fork->err_branch, fork->span, err_lifted);
    if (ok_lifted || err_lifted)
      Error(fork, "`~:>` stream fork branches must be channel sinks (`tx`, `tx1 & tx2`, `tx1 | tx2`, or `_`)");

    return StreamForkExpr::New(source, ok_target, err_target);
  }

  if (fork->IsEager()) {
    const auto match = MatchExpr::New(Build(fork->input))->AsMatch();
    const auto err_type = QualifyType("Error");

    {
      LocalsScope err_scope(this);
      const auto err_name = "%fork_err" + std::to_string(pipe_count_++);
      const auto err_local = CreateLocal(fork->span, err_name);
      const auto pat = VariantPatternExpr::New(err_type, BindingPatternExpr::New(err_local));
      Expr* err_body = ApplyStage(LoadLocalExpr::New(err_local), fork->err_branch, fork->span);
      match->AppendCase(CaseExpr::New(pat, ToSeq(err_body))->AsCase());
    }

    {
      LocalsScope ok_scope(this);
      const auto ok_name = "%fork_ok" + std::to_string(pipe_count_++);
      const auto ok_local = CreateLocal(fork->span, ok_name);
      const auto pat = BindingPatternExpr::New(ok_local);
      Expr* unwrapped = PropagateErrorExpr::New(LoadLocalExpr::New(ok_local));
      Expr* ok_body = ApplyStage(unwrapped, fork->ok_branch, fork->span);
      match->AppendCase(CaseExpr::New(pat, ToSeq(ok_body))->AsCase());
    }

    return match;
  }

  LocalsScope lambda_scope(this);
  const auto param_name = "%fork_in" + std::to_string(pipe_count_++);
  auto* param = CreateLocal(fork->span, param_name);
  Expr* piped = ApplyStage(LoadLocalExpr::New(param), fork->input, fork->span);

  const auto match = MatchExpr::New(piped)->AsMatch();
  const auto err_type = QualifyType("Error");

  {
    LocalsScope err_scope(this);
    const auto err_name = "%fork_err" + std::to_string(pipe_count_++);
    const auto err_local = CreateLocal(fork->span, err_name);
    const auto pat = VariantPatternExpr::New(err_type, BindingPatternExpr::New(err_local));
    Expr* err_body = ApplyStage(LoadLocalExpr::New(err_local), fork->err_branch, fork->span);
    match->AppendCase(CaseExpr::New(pat, ToSeq(err_body))->AsCase());
  }

  {
    LocalsScope ok_scope(this);
    const auto ok_name = "%fork_ok" + std::to_string(pipe_count_++);
    const auto ok_local = CreateLocal(fork->span, ok_name);
    const auto pat = BindingPatternExpr::New(ok_local);
    Expr* ok_body = ApplyStage(LoadLocalExpr::New(ok_local), fork->ok_branch, fork->span);
    match->AppendCase(CaseExpr::New(pat, ToSeq(ok_body))->AsCase());
  }

  return LambdaExpr::New(LambdaExpr::ParamList{param}, ToSeq(match));
}
}  // namespace kura::expr
