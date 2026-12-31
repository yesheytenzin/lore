#!/usr/bin/env bash
# Local definition-of-done gate for the Lang scaffold.
# Mirrors CI: build, all unit tests, conformance (check/run/lint), spec-check,
# CLI smoke (every implemented command), ELF backend, harness/LSP self-tests,
# native build integration tests, generator determinism, timed receipt smoke.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

PYTHON="${PYTHON:-python3}"
steps=0

step() {
  steps=$((steps + 1))
  echo "gate[$steps]: $*"
}

step "python syntax check"
"$PYTHON" -m py_compile scripts/spec-check.py scripts/run_conformance.py \
  scripts/check-tree-sitter.py scripts/release.py \
  benchmarks/scale/gen.py benchmarks/harness/bbench.py \
  benchmarks/harness/bench_gate.py benchmarks/harness/test_bench_gate.py \
  tests/lsp/test_lsp.py tests/release/test_release.py \
  tests/editors/test_tree_sitter.py tests/backend/test_direct.py \
  tests/cli/test_build_cli.py tests/backend/test_array_returns.py \
  tests/runtime/test_tsan.py \
  tests/runtime/test_librt_arm64.py tests/runtime/test_concurrency.py

step "tree-sitter grammar validation"
"$PYTHON" scripts/check-tree-sitter.py --root .
"$PYTHON" tests/editors/test_tree_sitter.py

step "build"
make -s all

step "unit tests"
make -s unit

step "spec-check"
"$PYTHON" scripts/spec-check.py --root .

step "conformance (check/run/lint directives)"
"$PYTHON" scripts/run_conformance.py --bin build/lang tests/conformance

step "CLI smoke"
test "$(build/lang version)" = "lang $(cat VERSION)"
build/lang version --json | "$PYTHON" -c '
import json, sys
d = json.load(sys.stdin)
assert d["schema_version"] == 1 and d["name"] == "lang", d
assert d["stage"] == "scaffold", d
'
build/lang qe-demo >/dev/null
build/lang qe-demo --json | "$PYTHON" -c '
import json, sys
d = json.load(sys.stdin)
assert d["schema_version"] == 1 and d["consistent"] is True, d
assert d["cold"]["recomputed"] == 3, d
assert d["warm"]["recomputed"] == 0, d
assert d["cutoff"]["recomputed"] == 1 and d["cutoff"]["early_cutoffs"] == 1, d
'
build/lang check tests/conformance/hello.lore --json | "$PYTHON" -c '
import json, sys
d = json.load(sys.stdin)
assert d["schema_version"] == 1 and d["diagnostics"] == [], d
'
set +e
build/lang check tests/conformance/err_type_mismatch.lore --json > build/check-fail.json
rc_cf=$?
set -e
test "$rc_cf" -eq 1
"$PYTHON" -c '
import json
d = json.load(open("build/check-fail.json"))
assert d["schema_version"] == 1 and d["diagnostics"][0]["code"] == "E0200", d
'
# ownership check: standalone command + default via driver `check`
build/lang own tests/ownership/valid_linear.lore
set +e
build/lang own tests/ownership/err_use_after_move.lore --json > build/own.json
rc_own=$?
build/lang check tests/ownership/err_use_after_move.lore --json > build/check_own.json
rc_check_own=$?
set -e
test "$rc_own" -eq 1
test "$rc_check_own" -eq 1
"$PYTHON" -c '
import json
d = json.load(open("build/own.json"))
assert d["schema_version"] == 1 and d["diagnostics"][0]["code"] == "E0301", d
d2 = json.load(open("build/check_own.json"))
assert d2["schema_version"] == 1 and d2["diagnostics"][0]["code"] == "E0301", d2
'
# doc / audit
build/lang doc --check stdlib/math.lore --json | "$PYTHON" -c '
import json, sys
d = json.load(sys.stdin)
assert d["schema_version"] == 1 and d["ok"] is True, d
'
build/lang doc stdlib/math.lore > build/math-doc.md
grep -q "gcd_i32" build/math-doc.md
build/lang audit tests/tools/doc/audit_justified.lore --json | "$PYTHON" -c '
import json, sys
d = json.load(sys.stdin)
assert d["schema_version"] == 1, d
assert "summary" in d and "unchecked" in d["summary"], d
'
set +e
build/lang audit tests/tools/doc/audit_unjustified.lore >/dev/null 2>&1
rc_audit=$?
set -e
test "$rc_audit" -eq 1
build/lang audit --json --allow-unproved-unchecked \
  tests/tools/doc/audit_unjustified.lore | "$PYTHON" -c '
import json, sys
d = json.load(sys.stdin)
assert d["ok"] is True, d
assert d["policy"]["allow_unproved_unchecked"] is True, d
assert d["policy"]["non_default"] is True, d
'
set +e
build/lang audit --json --waiver-budget 3 \
  tests/tools/doc/audit_justified.lore > build/audit_budget.json
rc_audit_budget=$?
set -e
test "$rc_audit_budget" -eq 1
"$PYTHON" -c '
import json
d = json.load(open("build/audit_budget.json"))
assert d["ok"] is False, d
assert any(v["rule"] == "waiver_budget" for v in d["policy_violations"]), d
'
# bench delegate (quick compile-scale gate)
build/lang bench --quick --workdir build/gate-scale --json build/gate-scale.json >/dev/null
"$PYTHON" -c '
import json
d = json.load(open("build/gate-scale.json"))
assert d["schema_version"] == 1 and d["ok"] is True, d
assert d["counts"]["warm_files_checked"] == 0, d
assert d["counts"]["edit_files_checked"] == 1, d
'
# run (VM)
test "$(build/lang run tests/vm/hello.lore)" = "hello"
set +e
build/lang run tests/conformance/trap_bounds.lore >/dev/null 2> build/trap.err
rc_trap=$?
set -e
test "$rc_trap" -eq 101
grep -q "trap: R0001" build/trap.err
# build (direct x86-64 ELF) + execute
build/lang build tests/vm/fib.lore -o build/native_fib >/dev/null
test "$("$ROOT/build/native_fib")" = "55"
build/lang build --min-size tests/vm/fib.lore -o build/min_fib >/dev/null
test "$("$ROOT/build/min_fib")" = "55"
build/lang build --backend=fast tests/vm/fib.lore -o build/fast_fib >/dev/null
test "$("$ROOT/build/fast_fib")" = "55"
build/lang build --emit=ir tests/vm/hello.lore > build/hello.ir
build/lang build --emit=asm tests/vm/hello.lore > build/hello.s
build/lang build --emit=obj tests/vm/hello.lore > build/hello.o
build/lang link build/hello.o -o build/hello_linked >/dev/null
test "$("$ROOT/build/hello_linked")" = "hello"
build/lang build --backend=llvm -O1 --lto tests/vm/hello.lore -o build/hello_llvm >/dev/null
test "$("$ROOT/build/hello_llvm")" = "hello"
grep -q "main" build/hello.ir
grep -q "main:" build/hello.s
# verify
build/lang verify tests/verify/proved.lore >/dev/null
set +e
build/lang verify tests/verify/failed.lore >/dev/null 2>&1
rc_vf=$?
set -e
test "$rc_vf" -eq 1
# fmt / lint / fix
build/lang fmt --check tests/tools/formatted.lore
set +e
build/lang lint tests/conformance/lint_unused_value.lore --json > build/lint.json
rc_lint=$?
set -e
test "$rc_lint" -eq 1
"$PYTHON" -c '
import json
d = json.load(open("build/lint.json"))
assert d["schema_version"] == 1 and d["diagnostics"][0]["code"] == "W0101", d
'
cp tests/tools/lint_unused.lore build/fixme.lore
set +e
build/lang fix --check --rule unused-value build/fixme.lore >/dev/null 2>&1
rc_fix=$?
set -e
test "$rc_fix" -eq 1
build/lang fix --write --rule unused-value build/fixme.lore >/dev/null
set +e
build/lang lint build/fixme.lore --json >/dev/null 2>&1
rc_lint_after=$?
set -e
test "$rc_lint_after" -eq 0
# pkg
build/lang pkg tree tests/pkg/fixtures/basic/root --json | "$PYTHON" -c '
import json, sys
d = json.load(sys.stdin)
assert d["schema_version"] == 1, d
'
# lsp single-shot through python is covered in python-tests; check CLI lsp rejects bad flag
set +e
build/lang lsp --bogus >/dev/null 2>&1
rc_lsp=$?
set -e
test "$rc_lsp" -eq 2
# test delegate
build/lang test tests/conformance >/dev/null
# usage/planned/unknown exit codes
set +e
build/lang check >/dev/null 2>&1; rc_usage=$?
build/lang doc --bogus >/dev/null 2>&1; rc_badflag=$?
build/lang bogus-command >/dev/null 2>&1; rc_unknown=$?
set -e
test "$rc_usage" -eq 2
test "$rc_badflag" -eq 2
test "$rc_unknown" -eq 2

step "direct x86-64 backend (asm/obj/elf, LLVM parity)"
"$PYTHON" tests/backend/test_direct.py
"$PYTHON" tests/backend/test_array_returns.py
"$PYTHON" tests/cli/test_build_cli.py

step "backend foundation suites"
"$PYTHON" tests/backend/test_x86_64.py
"$PYTHON" tests/backend/test_elf_exec.py
"$PYTHON" tests/backend/test_dwarf_line.py
"$PYTHON" tests/backend/test_dwarf_info.py
"$PYTHON" tests/backend/test_size_pass.py
"$PYTHON" tests/backend/test_arm64.py
"$PYTHON" tests/backend/test_arm64_direct.py
"$PYTHON" tests/backend/test_direct_ssa_dwarf.py
"$PYTHON" tests/backend/test_fast_dev.py
"$PYTHON" tests/backend/test_min_size.py
"$PYTHON" tests/build/test_link_pipeline.py
"$PYTHON" tests/build/test_arm64_link.py
"$PYTHON" tests/build/test_shared_link.py
"$PYTHON" tests/build/test_dynamic_link.py
"$PYTHON" tests/build/test_linker_gaps.py
"$PYTHON" tests/backend/test_size_pass_link.py
"$PYTHON" tests/build/test_llvm_pipeline.py
"$PYTHON" tests/unit/test_llvm_emit.py
"$PYTHON" tests/runtime/test_librt.py
"$PYTHON" tests/runtime/test_tsan.py
"$PYTHON" tests/runtime/test_librt_arm64.py
"$PYTHON" tests/runtime/test_shared_runtime.py
"$PYTHON" tests/runtime/test_concurrency.py
cc -std=c11 -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
  -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 -fno-common \
  -Werror=implicit-function-declaration -Werror \
  tests/unit/test_ssa.c src/ir/ssa.c src/ir/ir.c src/ir/optimize.c \
  src/ir/verify.c src/frontend/*.c -o build/test_ssa
build/test_ssa

step "ELF backend (freestanding hello <= 4 KiB)"
"$PYTHON" tests/backend/test_elf.py

step "benchmark harness + scale + stdlib + LSP self-tests"
"$PYTHON" benchmarks/harness/bbench.py self-test
"$PYTHON" benchmarks/harness/test_bench_gate.py
"$PYTHON" benchmarks/scale/test_scale_gate.py
"$PYTHON" tests/stdlib/test_stdlib.py
"$PYTHON" tests/lsp/test_lsp.py

step "native build integration tests"
tests/build/run_build_tests.sh

step "direct-vs-LLVM differential + reproducibility"
"$PYTHON" tests/differential/run_diff.py --gate
"$PYTHON" tests/differential/test_differential.py
"$PYTHON" tests/backend/test_reproducibility.py

step "release tooling self-test"
"$PYTHON" scripts/release.py self-test
"$PYTHON" tests/release/test_release.py

step "scale generator determinism"
rm -rf build/gate-corpus-a build/gate-corpus-b
"$PYTHON" benchmarks/scale/gen.py --loc 12000 --packages 4 --seed 7 \
  --topology mix --profile mixed --out build/gate-corpus-a
"$PYTHON" benchmarks/scale/gen.py --loc 12000 --packages 4 --seed 7 \
  --topology mix --profile mixed --out build/gate-corpus-b
"$PYTHON" benchmarks/scale/gen.py --check-same build/gate-corpus-a \
  build/gate-corpus-b
"$PYTHON" benchmarks/scale/gen.py --loc 12000 --packages 4 --seed 8 \
  --topology mix --profile mixed --out build/gate-corpus-b >/dev/null
if "$PYTHON" benchmarks/scale/gen.py --check-same build/gate-corpus-a \
  build/gate-corpus-b >/dev/null 2>&1; then
  echo "gate: generator produced identical trees for different seeds" >&2
  exit 1
fi

step "timed receipt smoke"
"$PYTHON" benchmarks/harness/bbench.py time --runs 3 --warmups 1 \
  --label lang-version --json build/gate-receipt.json -- \
  build/lang version --json
test -s build/gate-receipt.json
"$PYTHON" -c '
import json
d = json.load(open("build/gate-receipt.json"))
assert d["schema_version"] == 1 and d["ok"] is True, d
assert len(d["raw_runs"]) == 3, d
assert d["summary"]["wall_ms_median"] > 0, d
assert d["summary"]["maxrss_kb_median"] > 0, d
'

echo "gate: OK ($steps steps)"
