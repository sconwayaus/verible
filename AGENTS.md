# Repository guidance

- Read the [project README](README.md) for an overview of Verible and its tools.
- Follow [the development guide](doc/development.md) when writing or modifying code.
- Consult the relevant [Markdown documentation in `doc/`](doc/) to understand the intended design and behavior of the code you are changing.
- Use [TODO.md](TODO.md) to track project tasks.
- Keeping changes focused on the task, ask instead of guessing when requirements are unclear.

## Lint rule and formatter changes

- When adding or modifying a lint rule, consult the [lint rule developer guide](doc/style_lint.md) for implementation and testing and the [linter README](verible/verilog/tools/lint/README.md) for user-facing behavior, configuration, and waivers.
- Keep the lint rule's descriptor current when adding a rule or changing its behavior or options. Verify the generated description using the commands in the linter README's [Lint Rules section](verible/verilog/tools/lint/README.md#lint-rules).
- When changing the formatter, consult the [formatter developer guide](doc/formatter.md) for design and troubleshooting and the [formatter README](verible/verilog/tools/formatter/README.md) for CLI flags and formatting behavior. Update the README when the change affects documented options or examples.

## Formatter feature plan coordination

- Follow the staged design and branch order in `doc/formatting-guide.md` (located on `my_master_merge_script`).
- Execute **one branch per session**. Never mix multiple features onto a single working branch.
- Before starting a dependent branch (`format_instance_layout`, `format_declaration_columns`, `format_modport_lists`), verify its base branch is already committed and read the base branch's flag definitions in `format-style.h` and `verible/verilog/tools/formatter/README.md` so naming and types match.
- On feature branches, keep tests self-contained in C++ unit tests (`token-annotator_test.cc`, `align_test.cc`, `formatter_module_test.cc`, `formatter_align_test.cc`). Do not copy `formatter-corpus`, `formatter-baseline`, or `formatter-expected` onto feature branches.
- Before finishing any branch, verify:
  1. `bazel test //verible/common/formatting:align_test //verible/verilog/formatting/... //verible/verilog/tools/formatter/...` passes.
  2. Running `verible-verilog-format` with `formatter-baseline/.verible-format.rules` (new flags at default) produces zero diff against `formatter-baseline` across all 26 valid corpus files.
  3. Running with the new option enabled passes syntax parsing, preserves non-whitespace lexer tokens, and is idempotent on a second pass.
  4. The branch is registered in `update_origin.sh` and `merge.sh` on `my_master_merge_script` (leave `git push` to the maintainer).

## MSVC-compatible JSON comparisons

- Convert `std::string_view` explicitly before comparing it with `nlohmann::json`. This applies to `==`, `!=`, and GoogleTest assertions such as `EXPECT_EQ` and `EXPECT_NE`. MSVC can report C2666 for the mixed types even when Linux builds pass.
- For example, use `EXPECT_EQ(hint["label"], std::string(label));` when `label` is a string view. You can also extract the JSON string with `.get<std::string>()` before comparing.
- After generating `compile_flags.txt`, run `.github/bin/check-json-comparisons.sh path/to/changed_file.cc` for affected files. The checker uses `clang-query-18`. If the feature branch lacks the checker, run it on the integrated changes in `my_master`.

## Branch workflow

- Keep `master` as a mirror of upstream Verible. Base new feature branches on `master` by default. If a feature depends on another feature branch, use that branch as its base.
- Most working branches carry one feature or one candidate upstream pull request. The maintainer handles pushes for upstream pull requests manually.
- Treat `my_master` as the fork's main output. [merge.sh](merge.sh) rebuilds it from `origin/master` by merging the branches in `BRANCHES_TO_MERGE`. When adding a feature, add its `origin/<branch>` entry to that list.
- Maintain [update_origin.sh](update_origin.sh) so it continues to bring upstream changes into `master` and refresh the fork's working branches. Register new working branches in `BRANCHES_TO_UPDATE`. When a branch depends on another branch, specify its base and list the base before its dependents.
- Ask the maintainer if the target branch, branch dependencies, or publishing expectations are unclear.
