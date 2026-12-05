#!/usr/bin/env bash
# Build the spirv-cross-wgsl CLI and convert every shader corpus fixture with it.
#
# Exits non-zero if a fixture fails that is not listed in expected_failures.txt
# (one fixture file name per line, followed by a one-line reason after a space;
# '#' starts a comment), or if any produced WGSL is empty.
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
cd "$REPO_ROOT"

TRANSLATOR=spirv_cross bash ./drivers/webgpu/tint_cli/build.sh || { echo "Build failed" >&2; exit 1; }

CLI="bin/spirv_cross_convert_cli"
FIXTURES="webgpu_tests/shader_corpus/fixtures"
EXPECTED="$SCRIPT_DIR/expected_failures.txt"
OUT_DIR="$(mktemp -d)"
trap 'rm -rf "$OUT_DIR"' EXIT

is_expected_failure() {
    [[ -f "$EXPECTED" ]] && grep -v '^[[:space:]]*#' "$EXPECTED" | awk '{print $1}' | grep -qxF "$1"
}

total=0
unexpected=0
for spv in "$FIXTURES"/*.spv; do
    name="$(basename "$spv")"
    total=$((total + 1))
    if "$CLI" "$spv" > "$OUT_DIR/out.wgsl" 2> "$OUT_DIR/err.txt"; then
        if [[ ! -s "$OUT_DIR/out.wgsl" ]]; then
            echo "EMPTY   $name"
            unexpected=$((unexpected + 1))
        else
            echo "ok      $name"
        fi
    else
        msg="$(head -c 300 "$OUT_DIR/err.txt" | tr '\n' ' ')"
        if is_expected_failure "$name"; then
            echo "xfail   $name: $msg"
        else
            echo "ERROR   $name: $msg"
            unexpected=$((unexpected + 1))
        fi
    fi
done

echo "$total fixtures, $unexpected unexpected failures"
[[ "$unexpected" -eq 0 ]]
