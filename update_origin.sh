#!/usr/bin/bash

set -e

FORK_REMOTE="origin"
UPSTREAM_REMOTE="upstream"
UPSTREAM_URL="https://github.com/chipsalliance/verible.git"
BASE_BRANCH="master"

BRANCHES_TO_UPDATE=(
    # Future feature
    "module_name_style_rule"
    "file-header-rule"
    "always_ff_rule"
    
    # Implemented Features
    "always_block_rule_2"
    "my_master_merge_script"
    "interface_name_style_regex"
    "literal-digit-separator"
    "mixed_indentation"
    "package-name-style"
    "parameter_type_name_style_regex"
    "struct_union_name_style_regex"
    "unpacked_arrays_rule"
    "enum_name_declaration_style"
    "default_nettype"
    "vscode_gen_project_file"
    "forbid_port_type"
    "port_name_style_rule"
    "fix-package_imports"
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

for branch in "${BRANCHES_TO_UPDATE[@]}"; do
    local_ref="refs/heads/$branch"
    remote_ref="refs/remotes/$FORK_REMOTE/$branch"
    echo "Updating $branch with $BASE_BRANCH..."
    if git show-ref --verify --quiet "$local_ref"; then
        git switch "$branch"
        if git show-ref --verify --quiet "$remote_ref"; then
            git merge --ff-only "$remote_ref"
        fi
    else
        git switch --track -c "$branch" "$FORK_REMOTE/$branch"
    fi

    if git merge --ff --no-edit "$master_commit"; then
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
            elif ! git merge-base --is-ancestor "$master_commit" "$local_ref"; then
                echo "$branch still needs the master commit. Finish the merge before confirming." >&2
            elif [[ -n $(git status --porcelain -uno) ]]; then
                echo "Tracked changes remain. Commit or stash them before confirming." >&2
            else
                break
            fi
        done
    fi

    git push "$FORK_REMOTE" "$local_ref:$local_ref"
done

git switch my_master_merge_script
