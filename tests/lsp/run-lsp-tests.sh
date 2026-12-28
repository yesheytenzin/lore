#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
LORE_BIN=${1:-${LORE_BIN:-$ROOT/build/release/lore}}
PYTHON=${PYTHON:-python3}
TIMEOUT_BIN=""
if command -v timeout >/dev/null 2>&1; then TIMEOUT_BIN="timeout 60s"; fi
$TIMEOUT_BIN "$PYTHON" "$SCRIPT_DIR/run_lsp_tests.py" "$LORE_BIN"
