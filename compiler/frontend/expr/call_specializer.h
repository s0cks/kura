#ifndef KURA_CALL_SPECIALIZER_H
#define KURA_CALL_SPECIALIZER_H

#include "compiler/frontend/cst/cst.h"
#include "compiler/frontend/expr/expr.h"
#include "compiler/frontend/expr/record_spec.h"
#include "compiler/frontend/expr/witness.h"

namespace kura::expr {
class Expr;
class ExprBuilder;
class CallSpecializer {
  struct InferredRecordShape {
    std::vector<std::string> field_names{};
    const RecordSpec* spec = nullptr;
  };

  using BoundWitnesses = std::vector<std::pair<size_t, Witness>>;
  using ParamPatterns = std::vector<std::pair<const cst::Node*, std::string>>;

 private:
  ExprBuilder* owner_;

  auto InferArgRecordShape(ExprBuilder* owner, Expr* arg_expr) -> std::optional<InferredRecordShape>;
  void ProcessWitnesses(const cst::FnDecl* fn, const BoundWitnesses& bound_witnesses, ExprList& body_stmts);
  void ProcessRawArgs(const cst::FnDecl* decl, const std::vector<cst::Node*>& raw_args,
                      std::vector<const cst::Node*>& positional,
                      std::unordered_map<std::string, const cst::Node*>& named);
  void ProcessParamPatterns(const ParamPatterns& param_patterns, ExprList& body_stmts);

  void ProcessEnsuresClauses(const cst::FnDecl* fn, ExprList& body_stmts);

  auto BuildArg() -> Expr*;
  void ProcessRecordSpreadParam(const cst::Node* call_site, const cst::Param* param, const bool is_omitted_first_pipe,
                                const RecordSpec* param_rec, Expr* first_piped_arg,
                                const std::vector<const cst::Node*>& positional, size_t& pos_cursor, size_t idx,
                                std::unordered_map<std::string, const cst::Node*>& named, ExprList& runtime_args,
                                std::unordered_map<size_t, const RecordSpec*>& param_record_specs);

  auto BuildArg(const bool is_omitted_first_pipe, Expr* first_piped_arg, const cst::Node* call_site,
                const cst::FnDecl* fn, const cst::Param* param, const std::vector<const cst::Node*>& positional,
                std::unordered_map<size_t, const RecordSpec*>& param_record_specs, const RecordSpec* param_rec,
                std::unordered_map<std::string, const cst::Node*>& named,
                std::unordered_map<std::string, TypeExpr*>& type_sub, size_t& pos_cursor, size_t idx,
                std::string& mangled) -> Expr*;

  void ProcessWitnessParam(const cst::Node* call_site, const cst::FnDecl* fn, const cst::Param* param,
                           const bool is_omitted_first_pipe, size_t& pos_cursor, size_t idx,
                           const std::vector<const cst::Node*>& positional,
                           std::unordered_map<std::string, const cst::Node*>& named, BoundWitnesses& bound_witnesses,
                           std::string& mangled);

 public:
  explicit CallSpecializer(ExprBuilder* owner) :
    owner_(owner) {}
  ~CallSpecializer() = default;

  auto GetOwner() const -> ExprBuilder* {
    return owner_;
  }

  auto SpecializeGenericCall(const cst::Node* call_site, const std::string& qname,
                             const std::vector<cst::Node*>& raw_args, Expr* first_piped_arg = nullptr) -> Expr*;
};
}  // namespace kura::expr

#endif  // KURA_CALL_SPECIALIZER_H
