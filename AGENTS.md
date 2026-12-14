# Repository guidance

- Read the [project README](README.md) for an overview of Verible and its tools.
- Follow [the development guide](doc/development.md) when writing or modifying code.
- Consult the relevant [Markdown documentation in `doc/`](doc/) to understand the intended design and behavior of the code you are changing.
- Use [TODO.md](TODO.md) to track project tasks.
- Keeping changes focused on the task, ask instead of guessing when requirements are unclear.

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
