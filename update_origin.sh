#!/usr/bin/bash

set -e

FORK_REMOTE="origin"
UPSTREAM_REMOTE="upstream"
UPSTREAM_URL="https://github.com/chipsalliance/verible.git"
BASE_BRANCH="master"

# Entries can specify bases after the branch name. List each base before its dependents.
BRANCHES_TO_UPDATE=(
    # Future feature
    "module_name_style_rule"
    "file-header-rule"
    "interface_member_indexing"
    
    # Implemented Features
    "always_block_rule_2"
    "always_ff_rule"
    "my_master_merge_script"
    "interface_name_style_regex"
    "literal-digit-separator"
    "mixed_indentation"
    "package-name-style"
    "parameter_type_name_style_regex"
    "struct_union_name_style_regex"
    "unpacked_arrays_rule"
    "instance_name_differs_from_type"
    "instance_name_conflicts"
    "no_empty_parameter_list"
    "explicit_function_task_parameter_direction"
    "numeric_format_string_autofix"
    "one_variable_per_declaration"
    "enum_name_declaration_style"
    "default_nettype"
    "preserve_syntax_diagnostics"
    "lsp_include_path_diagnostics"
    "lsp_include_navigation"
    "vscode_gen_project_file"
    "forbid_port_type"
    "port_name_style_rule"
    "fix-package_imports"
    "fix-package_reexports fix-package_imports"
    "lsp_member_completion interface_member_indexing fix-package_reexports"
    "lsp_argument_hints lsp_member_completion"
    "lsp_completion_kind lsp_member_completion"
    "lsp_package_enum_completion lsp_completion_kind lsp_argument_hints"
    "lsp_qualify_package_references lsp_package_enum_completion"
    "lsp_completion_metadata lsp_qualify_package_references"
    "lsp_scope_completion lsp_completion_metadata"
    "lsp_hover_details lsp_completion_metadata"
    "lsp_macro_definition"
    "lsp_macro_header_definition lsp_macro_definition"
    "lsp_macro_references lsp_macro_definition"
    "lsp_macro_completion lsp_scope_completion lsp_macro_header_definition lsp_include_navigation"
    "lsp_macro_hover lsp_macro_completion lsp_macro_header_definition lsp_hover_details"
    "clang-json-comparison-check"
    "lsp_project_tracking"
    "lsp_project_snapshot lsp_project_tracking"
    "lsp_background_analysis lsp_project_snapshot lsp_scope_completion"
    "lsp_local_rename lsp_background_analysis"
    "check-instantiations fix-package_reexports"
    "lsp_instantiation_diagnostics lsp_background_analysis check-instantiations"
    "lsp_project_rename lsp_local_rename lsp_instantiation_diagnostics"
    "lsp_callable_rename lsp_project_rename"
    "lsp_parameter_rename lsp_project_rename"
    "lsp_module_rename lsp_project_rename"
    "lsp_hierarchy_rename lsp_project_rename"
    "lsp_package_rename lsp_project_rename"
    "lsp_interface_rename lsp_project_rename"
    "lsp_type_rename lsp_project_rename"
    "lsp_class_rename lsp_callable_rename"
    "lsp_verification_rename lsp_callable_rename"
    "lsp_macro_rename lsp_project_rename lsp_macro_references lsp_macro_header_definition"
    "fix_windows_parser_error_recovery"
    "format_paren_spacing"
    "format_tab_stops"
    "format_instance_layout format_tab_stops"
    "format_declaration_columns format_tab_stops"
    "format_modport_lists format_declaration_columns"
    "format_section_spacing"
    "format_named_block_spacing"
    "format_case_item_spacing"
    "format_block_comments"
    "format_macro_indentation"
    "format_trailing_whitespace"
    "format_tab_indentation format_tab_stops"
)

if [[ -n $(git status --porcelain -uno) ]] ||
    git rev-parse --verify -q MERGE_HEAD >/dev/null; then
    echo "Commit or stash tracked changes and finish any pending merge before running this script." >&2
    exit 1
fi

if ! git remote get-url "$UPSTREAM_REMOTE" >/dev/null 2>&1; then
    git remote add "$UPSTREAM_REMOTE" "$UPSTREAM_URL"
fi
git fetch "$UPSTREAM_REMOTE"
git fetch --prune "$FORK_REMOTE"

upstream_ref="refs/remotes/$UPSTREAM_REMOTE/$BASE_BRANCH"
master_commit=$(git rev-parse --verify "$upstream_ref^{commit}")
if git show-ref --verify --quiet "refs/heads/$BASE_BRANCH"; then
    if ! git merge-base --is-ancestor "refs/heads/$BASE_BRANCH" "$master_commit"; then
        echo "Local $BASE_BRANCH has commits outside $UPSTREAM_REMOTE/$BASE_BRANCH. Resolve the divergence before retrying." >&2
        exit 1
    fi
    git switch "$BASE_BRANCH"
else
    git switch --track -c "$BASE_BRANCH" "$FORK_REMOTE/$BASE_BRANCH"
fi

git merge --ff-only "$master_commit"
git push "$FORK_REMOTE" "refs/heads/$BASE_BRANCH:refs/heads/$BASE_BRANCH"

for entry in "${BRANCHES_TO_UPDATE[@]}"; do
    read -r -a branch_and_bases <<< "$entry"
    branch=${branch_and_bases[0]}
    bases=("${branch_and_bases[@]:1}")
    if (( ${#bases[@]} == 0 )); then
        bases=("$BASE_BRANCH")
    fi
    local_ref="refs/heads/$branch"
    remote_ref="refs/remotes/$FORK_REMOTE/$branch"
    if git show-ref --verify --quiet "$local_ref"; then
        git switch "$branch"
        if git show-ref --verify --quiet "$remote_ref"; then
            git merge --ff-only "$remote_ref"
        fi
    else
        git switch --track -c "$branch" "$FORK_REMOTE/$branch"
    fi

    for base_branch in "${bases[@]}"; do
        base_commit=$master_commit
        if [[ "$base_branch" != "$BASE_BRANCH" ]]; then
            base_commit=$(git rev-parse --verify "refs/heads/$base_branch^{commit}")
        fi
        echo "Updating $branch with $base_branch..."
        if git merge --ff --no-edit "$base_commit"; then
            :
        else
            merge_status=$?
            if [[ -z $(git diff --name-only --diff-filter=U) ]]; then
                exit "$merge_status"
            fi

            while true; do
                echo "Resolve, stage, and commit the merge in another terminal. Press Enter to confirm." >&2
                if ! read -r; then
                    echo "Merge paused on $branch. Resolve and commit it, then rerun $0." >&2
                    exit 1
                fi

                unmerged=$(git diff --name-only --diff-filter=U)
                if [[ $(git symbolic-ref -q HEAD) != "$local_ref" ]]; then
                    echo "Switch back to $branch before confirming." >&2
                elif [[ -n "$unmerged" ]]; then
                    printf 'Unresolved files remain:\n%s\n' "$unmerged" >&2
                elif git rev-parse --verify -q MERGE_HEAD >/dev/null; then
                    echo "The merge is still in progress. Commit the staged resolution before confirming." >&2
                elif ! git merge-base --is-ancestor "$base_commit" "$local_ref"; then
                    echo "$branch still needs the $base_branch commit. Finish the merge before confirming." >&2
                elif [[ -n $(git status --porcelain -uno) ]]; then
                    echo "Tracked changes remain. Commit or stash them before confirming." >&2
                else
                    break
                fi
            done
        fi
    done

    git push "$FORK_REMOTE" "$local_ref:$local_ref"
done

git switch my_master_merge_script
