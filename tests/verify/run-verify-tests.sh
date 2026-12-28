#!/bin/sh
# Run lore verify contract annotation, soundness, solver, cache, and CLI tests.
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
LORE_BIN=${1:-${LORE_BIN:-$ROOT/build/release/lore}}
PYTHON=${PYTHON:-python3}
exec "$PYTHON" "$SCRIPT_DIR/run_verify_tests.py" "$LORE_BIN"
