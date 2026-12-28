#!/bin/sh
# Compile/run example programs through the conformance harness and verify the
# M3 contracts example.
set -eu
LORE_BIN=${1:?usage: run-examples.sh <lore>}
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
cd "$ROOT"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/lore-examples.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
# Projects are multi-file packages; run_projects.py tests them.
for f in $(find examples -path examples/projects -prune -o -name '*.lore' -print | LC_ALL=C sort); do
    if grep -q '^// native-only' "$f"; then
        echo "examples: $f (native-only)"
        out="$TMP/out"
        "$LORE_BIN" run --release "$f" > "$out"
        expected="$TMP/expected"
        : > "$expected"
        sed -n 's|^// expect: ||p' "$f" > "$expected"
        if ! cmp -s "$out" "$expected"; then
            echo "examples: FAIL $f output mismatch" >&2
            diff -u "$expected" "$out" >&2 || true
            exit 1
        fi
        if ! "$LORE_BIN" lint "$f" >/dev/null 2>&1; then
            echo "examples: FAIL $f lint" >&2
            exit 1
        fi
    else
        echo "examples: $f"
        tests/run-tests.sh --ref --native "$f" "$LORE_BIN" >/dev/null
        if ! "$LORE_BIN" fmt --check "$f" >/dev/null 2>&1; then
            echo "examples: FAIL $f fmt --check" >&2
            exit 1
        fi
        if ! "$LORE_BIN" lint "$f" >/dev/null 2>&1; then
            echo "examples: FAIL $f lint" >&2
            exit 1
        fi
    fi
done
echo "examples: m3_tour verify"
"$LORE_BIN" verify examples/tour/m3_tour.lore --json >/dev/null
echo "examples: OK"
