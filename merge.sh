#!/usr/bin/bash

# Run this file in the directory where you want the new branch to be created
set -e

TARGET_BRANCH="my_master"
FORK_REMOTE="origin"
UPSTREAM_REMOTE="upstream"
UPSTREAM_URL="https://github.com/""chipsalliance/verible.git"
BASE_BRANCH="master"

BRANCHES_TO_MERGE=(
    # Nothing in this branch - planned rule to use regex for module names
    # "origin/module_name_style_rule"
    # "origin/file-header-rule"

    # This is just vscode extension changes which I don't need
    # "origin/vscode_gen_project_file"

    # Has this merge script
    "origin/always_block_rule_2"
    "origin/always_ff_rule"
    "origin/my_master_merge_script"
    "origin/interface_name_style_regex"
    "origin/literal-digit-separator"
    "origin/mixed_indentation"
    "origin/package-name-style"
    "origin/parameter_type_name_style_regex"
    "origin/struct_union_name_style_regex"
    "origin/unpacked_arrays_rule"
    "origin/instance_name_differs_from_type"
    "origin/instance_name_conflicts"
    "origin/no_empty_parameter_list"
    "origin/explicit_function_task_parameter_direction"
    "origin/numeric_format_string_autofix"
    "origin/one_variable_per_declaration"
    "origin/enum_name_declaration_style"
    "origin/default_nettype"
    # Completion merges interface indexing and package re-exports together.
    "origin/lsp_member_completion"
    "origin/lsp_argument_hints"
    "origin/lsp_completion_kind"
    "origin/lsp_package_enum_completion"
    "origin/lsp_qualify_package_references"
    "origin/lsp_completion_metadata"
    "origin/lsp_scope_completion"
    "origin/lsp_hover_details"
    "origin/lsp_macro_definition"
    "origin/lsp_macro_header_definition"
    "origin/lsp_macro_references"
    "origin/lsp_macro_completion"
    "origin/lsp_macro_hover"
    "origin/clang-json-comparison-check"
    "origin/interface_member_indexing"
    "origin/preserve_syntax_diagnostics"
    "origin/lsp_include_path_diagnostics"
    "origin/lsp_include_navigation"

    # fix-package_reexports branches (and includes) fix-package_imports
    # "origin/fix-package_imports"
    "origin/fix-package_reexports"

    # There will be a conflict with these two
    "origin/forbid_port_type"
    "origin/port_name_style_rule"
    "origin/lsp_project_tracking"
    "origin/lsp_project_snapshot"
    "origin/lsp_background_analysis"
    "origin/lsp_local_rename"
    "origin/check-instantiations"
    "origin/lsp_instantiation_diagnostics"
    "origin/lsp_project_rename"
    "origin/lsp_callable_rename"
    "origin/lsp_parameter_rename"
    "origin/lsp_module_rename"
    "origin/lsp_hierarchy_rename"
    "origin/lsp_package_rename"
    "origin/lsp_interface_rename"
    "origin/lsp_type_rename"
    "origin/lsp_class_rename"
    "origin/lsp_verification_rename"
    "origin/lsp_macro_rename"
    "origin/fix_windows_parser_error_recovery"
    "origin/format_paren_spacing"
    "origin/format_tab_stops"
    "origin/format_instance_layout"
    "origin/format_declaration_columns"
    "origin/format_modport_lists"
    "origin/format_section_spacing"
    "origin/format_named_block_spacing"
    "origin/format_case_item_spacing"
    "origin/format_block_comments"
    "origin/format_macro_indentation"
    "origin/format_trailing_whitespace"
    "origin/format_tab_indentation"
)

# 1. Ensure no uncommitted changes exist on tracked files (ignores untracked files like this script)
if [[ -n $(git status --porcelain -uno) ]]; then
    echo "Error: Your working directory has uncommitted changes to tracked files."
    echo "Please commit or stash them before running this script."
    exit 1
fi

# 2. Ensure upstream remote exists (adds it automatically if missing)
if ! git remote get-url "$UPSTREAM_REMOTE" >/dev/null 2>&1; then
    echo "Adding upstream remote '$UPSTREAM_REMOTE' ($UPSTREAM_URL)..."
    git remote add "$UPSTREAM_REMOTE" "$UPSTREAM_URL"
fi

# 3. Fetch latest refs from both fork and upstream
echo "Fetching latest refs from '$FORK_REMOTE' and '$UPSTREAM_REMOTE'..."
git fetch "$FORK_REMOTE"
git fetch "$UPSTREAM_REMOTE"

# 4. Sync fork's master (origin/master) with upstream/master
echo "Syncing '$FORK_REMOTE/$BASE_BRANCH' with '$UPSTREAM_REMOTE/$BASE_BRANCH'..."
git push "$FORK_REMOTE" "refs/remotes/${UPSTREAM_REMOTE}/${BASE_BRANCH}:refs/heads/${BASE_BRANCH}"
git fetch "$FORK_REMOTE"

BASE_REF="${FORK_REMOTE}/${BASE_BRANCH}"

# Record manual resolutions so later rebuilds can reuse them.
git config --local rerere.enabled true

# 5. Create or reset local TARGET_BRANCH without setting upstream to origin/master
echo "Creating/resetting local '$TARGET_BRANCH' to '$BASE_REF'..."
git checkout --no-track -B "$TARGET_BRANCH" "$BASE_REF"

MERGED_BRANCHES=()

# 6. Loop through and merge each branch
for branch in "${BRANCHES_TO_MERGE[@]}"; do
    echo "------------------------------------------------"
    echo "Merging '$branch' into '$TARGET_BRANCH'..."
    branch_tip=$(git rev-parse --verify "${branch}^{commit}")

    merge_exit_code=0
    git merge --no-edit --no-rerere-autoupdate "$branch" || merge_exit_code=$?
    if (( merge_exit_code != 0 )); then
        if ! git rev-parse -q --verify MERGE_HEAD >/dev/null; then
            echo "Git could not start the merge of '$branch'." >&2
            exit "$merge_exit_code"
        fi

        echo ""
        echo "Merge of '$branch' needs manual completion."

        while git rev-parse -q --verify MERGE_HEAD >/dev/null; do
            echo ""
            unmerged=$(git diff --name-only --diff-filter=U)
            if [[ -n "$unmerged" ]]; then
                printf 'Unmerged files:\n%s\n' "$unmerged"
                echo "In another terminal, review any reused resolutions, resolve remaining conflicts, then stage and commit."
            else
                echo "In another terminal, review the staged changes and commit the merge."
            fi
            if ! read -rp "Press [Enter] after committing the merge..."; then
                echo "Input ended while waiting for the merge of '$branch'." >&2
                exit "$merge_exit_code"
            fi
        done
    fi

    if [[ $(git symbolic-ref --quiet HEAD) != "refs/heads/$TARGET_BRANCH" ]] ||
        ! git merge-base --is-ancestor "$branch_tip" HEAD; then
        echo "Merge of '$branch' did not complete on '$TARGET_BRANCH'." >&2
        exit 1
    fi

    MERGED_BRANCHES+=("$branch")
done

# 7. Print final summary
echo ""
echo "================================================"
echo "🎉 Merge Process Complete!"
echo "================================================"
echo "Synced '$FORK_REMOTE/$BASE_BRANCH' with '$UPSTREAM_REMOTE/$BASE_BRANCH'."
echo "Local branch '$TARGET_BRANCH' was reset to '$BASE_REF'."
echo "Successfully merged branches:"
for b in "${MERGED_BRANCHES[@]}"; do
    echo "  - $b"
done
echo ""
echo "Summary of changes (commits & diffstat vs '$BASE_REF'):"
git log --oneline "${BASE_REF}..refs/heads/${TARGET_BRANCH}"
echo ""
git diff --stat "${BASE_REF}..refs/heads/${TARGET_BRANCH}"

# 8. Run Bazel test suite before pushing
echo ""
echo "================================================"
echo "🧪 Running Bazel test suite (bazel test -c opt //...)..."
echo "================================================"
until bazel test -c opt //...; do
    TEST_EXIT_CODE=$?
    echo ""
    echo "❌ Tests failed (exit code $TEST_EXIT_CODE). Fix the failures in another terminal."
    printf 'Press any key to rerun the tests...' >&2
    if ! read -rsn 1; then
        printf '\nTest retry canceled because no input was received.\n' >&2
        exit "$TEST_EXIT_CODE"
    fi
    printf '\n' >&2
done

echo "✅ All tests passed!"

# 9. Check build dependencies before pushing
echo ""
echo "Checking build dependencies..."
./.github/bin/run-build-cleaner.sh ...

# 10. Ask user before pushing my_master to origin
echo ""
echo "================================================"
read -rp "Push '$TARGET_BRANCH' to '$FORK_REMOTE/$TARGET_BRANCH' with --force-with-lease? [y/N]: " PUSH_CONFIRM
if [[ "$PUSH_CONFIRM" =~ ^[Yy]$ ]]; then
    git push --force-with-lease -u "$FORK_REMOTE" "refs/heads/${TARGET_BRANCH}:refs/heads/${TARGET_BRANCH}"
    echo "🚀 Successfully pushed '$TARGET_BRANCH' to '$FORK_REMOTE/$TARGET_BRANCH'."
else
    echo "Skipped push. Local branch '$TARGET_BRANCH' is ready whenever you want to push it manually."
fi
