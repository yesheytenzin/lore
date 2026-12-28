#!/bin/sh
# Lint every valid Lore source in the repository.
#
# Skips intentionally invalid fixtures that expect a compile or lint error:
#   - files containing "// expect-error:" or "// expect-lint:" directives
#   - tests/conformance/lint/ fixtures (they assert lint warnings)
#   - tests/bootstrap/cases/bad_*.lore negative bootstrap cases
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
LORE_BIN=${1:-${LORE_BIN:-$ROOT/build/release/lore}}
LORE_BIN=$(CDPATH= cd -- "$(dirname -- "$LORE_BIN")" && pwd)/$(basename "$LORE_BIN")
cd "$ROOT"

checked=0
failed=0
for f in $(find . -path ./build -prune -o -name '*.lore' -print | LC_ALL=C sort); do
    case "$f" in
        ./tests/conformance/lint/*) continue ;;
        ./tests/bootstrap/cases/bad_*) continue ;;
    esac
    if grep -q '// expect-error:' "$f" || grep -q '// expect-lint:' "$f"; then
        continue
    fi
    if ! "$LORE_BIN" lint "$f" >/dev/null 2>&1; then
        echo "check-lint: FAIL $f" >&2
        "$LORE_BIN" lint "$f" >&2 2>&1 || true
        failed=$((failed + 1))
        continue
    fi
    checked=$((checked + 1))
done
if [ "$failed" -ne 0 ]; then
    echo "check-lint: $failed failure(s) (checked $checked files)" >&2
    exit 1
fi
echo "check-lint: OK ($checked files)"
