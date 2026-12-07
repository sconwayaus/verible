#!/usr/bin/env bash
set -euo pipefail

if version=$(git describe --match 'v*' 2>/dev/null); then
  printf '%s\n' "$version"
  exit 0
fi

# Verible's v0.0 baseline is its first commit, which counts as zero.
commit_count=$(git rev-list --count HEAD)
commit_id=$(git rev-parse --short=8 HEAD)
printf 'v0.0-%s-g%s\n' "$((commit_count - 1))" "$commit_id"
