#include "cmd.h"

namespace scm {
constexpr char kTestPreludeData[] = {
#if defined(__cpp_pp_embed) && __cpp_pp_embed >= 202502L
#embed "doctest-prelude.scm" if_empty()
#endif
};
constexpr std::string_view kTestPrelude{kTestPreludeData, sizeof(kTestPreludeData)};

COMMAND_ARGS(Test) {
  // clang-format off
  cmd.add_description("run doctests in djeme files");
  cmd.add_argument("--prelude")
    .help("the prelude file to include (.djtss)")
    .store_into(opts.prelude);
  cmd.add_argument("files")
    .help("the djeme files to test (.djtss)")
    .nargs(argparse::nargs_pattern::at_least_one)
    .append()
    .store_into(opts.input);
  // clang-format on
}

COMMAND_FN(Test) {
  size_t passed = 0;
  size_t failed = 0;

  for (const auto& file : opts.input) {
    if (!fs::exists(file))
      throw DjemeError(std::format("no such file: {}", file));

    const std::string src = ReadFile(file);
    const scm::ExtractedDjot extracted = scm::ExtractDjotDoc(src);
    djot::Document* doc = djot::ParseToTree(extracted.text, extracted.line_map);
    const std::vector<scm::DocTest> doctests = scm::CollectDjemeDocTests(doc);

    scm::SchemeJit jit;
    jit.LoadPrelude(kTestPrelude);

    if (!opts.prelude.empty()) {
      if (!fs::exists(opts.prelude))
        throw DjemeError(std::format("no such prelude file: {}", opts.prelude));

      jit.LoadPrelude(ReadFile(opts.prelude));
    }

    scm::Value module_val = jit.EvalSource(src);
    jit.State().GlobalEnv()->Define(jit.State().Intern("this"), module_val);

    for (const auto& dt : doctests) {
      if (dt.is_no_run)
        continue;

      bool threw = false;
      std::string err_msg;

      try {
        jit.EvalSource(dt.code);
      } catch (const std::exception& e) {
        threw = true;
        err_msg = e.what();
      }

      if (dt.should_fail == threw) {
        ++passed;
        std::cout << rang::fg::green << "  PASS " << rang::fg::reset << file << ":" << dt.line << " (" << dt.name
                  << ")\n";
      } else {
        ++failed;
        std::cout << rang::fg::red << "  FAIL " << rang::fg::reset << file << ":" << dt.line << " (" << dt.name
                  << "): " << (dt.should_fail ? "expected failure, but succeeded" : err_msg) << "\n";
      }
    }
  }

  std::cout << "\n" << passed << " passed, " << failed << " failed\n";
  if (failed > 0)
    throw DjemeError("doctest suite failed");
}
}  // namespace scm
