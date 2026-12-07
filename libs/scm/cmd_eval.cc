#include "cmd.h"

namespace scm {
COMMAND_ARGS(Eval) {
  // clang-format off
  cmd.add_description("eval an expression and print the result");
  cmd.add_argument("--raw")
    .help("")
    .flag()
    .default_value(false)
    .implicit_value(true)
    .store_into(opts.is_raw);
  auto& group = cmd.add_mutually_exclusive_group();
  group.add_argument("--expr")
    .help("the djeme expression to evaluate")
    .store_into(opts.expr);
  group.add_argument("--file")
    .help("the djeme file to eval")
    .store_into(opts.filename);
  cmd.add_argument("--prelude")
    .help("the prelude file to include (.djtss)")
    .store_into(opts.prelude);
  // clang-format on
}

static inline void PrettyPrint(scm::SchemeJit& jit, const CliOptions& opts, std::ostream& stream,
                               const scm::Value& result) {
  if (result == scm::Value::Void())
    return;

  if (opts.is_raw) {
    if (result.GetTag() == scm::Value::kTagObj && result.raw != 0 &&
        reinterpret_cast<const scm::HeapObj*>(result.raw)->kind == scm::ObjKind::kString) {
      std::cout << scm::ExtractString(result) << std::flush;
    } else if (result.IsNil()) {
      std::cout << "()" << std::flush;
    }
  } else {
    if (!result.IsNil())
      std::cout << scm::DatumToString(jit.State(), result) << "\n";
  }
}

static inline auto GetSource(const CliOptions& opts) -> std::string {
  if (!opts.expr.empty()) {
    return opts.expr;
  } else if (!opts.filename.empty()) {
    return ReadFile(opts.filename);
  }

  throw DjemeError("expected a source");
}

COMMAND_FN(Eval) {
  scm::SchemeJit jit{};
  if (!opts.prelude.empty()) {
    if (!fs::exists(opts.prelude))
      throw DjemeError(std::format("no such prelude file exists: {}", opts.prelude));
    jit.LoadPrelude(ReadFile(opts.prelude));
  }

  try {
    scm::Value result = jit.EvalSource(GetSource(opts));
    PrettyPrint(jit, opts, std::cout, result);
  } catch (const std::exception& exc) {
    throw DjemeError(exc.what());
  }
}
}  // namespace scm
