#!/usr/bin/env bash

set -euo pipefail

FORMATTER="../../../../../bazel-bin/verible/verilog/tools/formatter/verible-verilog-format"
RULES_FILE="${1:-.verible-format.rules}"

# Check that the formatter is installed.
if ! command -v "$FORMATTER" >/dev/null 2>&1; then
    echo "Error: $FORMATTER not found in PATH."
    exit 1
fi

# Check that the formatting rules file exists.
if [[ ! -f "$RULES_FILE" ]]; then
    echo "Error: Formatting rules file not found: $RULES_FILE"
    exit 1
fi

# Convert the rules file to an absolute path.
RULES_FILE="$(realpath "$RULES_FILE")"

# Recursively format all Verilog and SystemVerilog files.
find . -type f \( \
    -name '*.sv'  -o \
    -name '*.svh' -o \
    -name '*.v'   -o \
    -name '*.vh' \
\) -print0 | while IFS= read -r -d '' file; do

    echo "Formatting: $file"

    "$FORMATTER" \
        --flagfile="$RULES_FILE" \
        --inplace \
        "$file"

done

echo "Formatting complete."