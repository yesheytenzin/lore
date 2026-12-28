#!/bin/sh
# Run the deterministic conformance/negative mutation harness.
# Usage: tests/mutation/run-mutation-tests.sh [lore-binary] [harness options]
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
PYTHON=${PYTHON:-python3}
LORE_BIN=${LORE_BIN:-$ROOT/build/release/lore}
if [ $# -gt 0 ]; then
    case "$1" in
        -*) ;;
        *) LORE_BIN=$1; shift ;;
    esac
fi
exec "$PYTHON" "$SCRIPT_DIR/run_mutation_tests.py" --lang "$LORE_BIN" "$@"
