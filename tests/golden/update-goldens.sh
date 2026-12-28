#!/bin/sh
# Regenerate deterministic IR/C golden snapshots. Usage: update-goldens.sh [lore]
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
LORE_BIN=${1:-${LORE_BIN:-$ROOT/build/release/lore}}
cd "$ROOT"
"$LORE_BIN" build --emit=ir examples/tour/hello.lore > tests/golden/ir/hello.ir
"$LORE_BIN" build --emit=c examples/tour/hello.lore > tests/golden/c/hello.c
"$LORE_BIN" build --emit=ir -O0 examples/tour/arithmetic.lore > tests/golden/ir/arithmetic_o0.ir
"$LORE_BIN" build --emit=c -O0 examples/tour/arithmetic.lore > tests/golden/c/arithmetic_o0.c
"$LORE_BIN" build --emit=ir -O2 tests/golden/inputs/optimizer_checks.lore > tests/golden/ir/optimizer_checks.ir
"$LORE_BIN" build --emit=c -O2 tests/golden/inputs/optimizer_checks.lore > tests/golden/c/optimizer_checks.c
"$LORE_BIN" build --emit=ir -O2 --no-check-elision tests/golden/inputs/optimizer_checks.lore > tests/golden/ir/optimizer_checks_noelide.ir
"$LORE_BIN" build --emit=c -O2 --no-check-elision tests/golden/inputs/optimizer_checks.lore > tests/golden/c/optimizer_checks_noelide.c
"$LORE_BIN" build --emit=ir -O0 tests/golden/inputs/optimizer_checks.lore > tests/golden/ir/optimizer_checks_o0.ir
"$LORE_BIN" build --emit=c -O0 tests/golden/inputs/optimizer_checks.lore > tests/golden/c/optimizer_checks_o0.c
mkdir -p tests/golden/cfg
"$LORE_BIN" build --emit=cfg -O0 tests/golden/inputs/cfg_ssa.lore > tests/golden/cfg/cfg_ssa_o0.cfg
"$LORE_BIN" build --emit=cfg -O2 tests/golden/inputs/cfg_ssa.lore > tests/golden/cfg/cfg_ssa_o2.cfg
"$LORE_BIN" build --emit=ir -O2 tests/golden/inputs/aggregate_array_access.lore > tests/golden/ir/aggregate_array_access.ir
"$LORE_BIN" build --emit=c -O2 tests/golden/inputs/aggregate_array_access.lore > tests/golden/c/aggregate_array_access.c
mkdir -p tests/golden/llvm
"$LORE_BIN" build --emit=llvm -O2 examples/tour/hello.lore > tests/golden/llvm/hello.ll
"$LORE_BIN" build --emit=llvm -O2 tests/golden/inputs/optimizer_checks.lore > tests/golden/llvm/optimizer_checks.ll
echo "goldens: updated"
