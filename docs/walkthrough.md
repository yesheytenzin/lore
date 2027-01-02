# Lore Walkthrough

This walkthrough exercises the compiler and toolchain that exist in this
repository today. Run every command from the repository root unless a step
says otherwise. The examples use `/tmp/lore-walkthrough` for scratch files so
the working tree stays clean.

Prerequisites:

- a C11 compiler (`cc`), GNU `make`, and Python 3.11 or newer (`python3`);
- optionally `clang` for the LLVM backend, `gdb` for native debugging, and the
  pinned Lean toolchain from `proofs/lean/lean-toolchain` for proof checks.

## 1. Build the compiler and test binaries

```sh
make
build/lang --help
build/lang version --json
```

`make` builds `build/lang` and the unit-test binaries. `version --json`
prints a `schema_version: 1` document with the compiler version and stage.

## 2. Write, check, and run a first program

Create a small program:

```sh
mkdir -p /tmp/lore-walkthrough
cat > /tmp/lore-walkthrough/hello.lore <<'EOF'
fn main() -> i32 {
  print_str("hello from Lore");
  print_nl();
  return 0;
}
EOF
```

Check it with the machine-readable diagnostic schema and run it natively:

```sh
build/lang check /tmp/lore-walkthrough/hello.lore --json
build/lang run /tmp/lore-walkthrough/hello.lore
```

`check --json` prints `{"schema_version":1,"ok":true,...,"diagnostics":[]}`
and exits 0. `run` prints `hello from Lore` and exits 0.

## 3. Build native executables and inspect emitted artifacts

The default build target is the direct x86-64 backend, which emits a
freestanding ELF executable with raw Linux syscalls:

```sh
build/lang build /tmp/lore-walkthrough/hello.lore -o /tmp/lore-walkthrough/hello
/tmp/lore-walkthrough/hello
```

Other implemented build modes:

```sh
build/lang build --backend=fast /tmp/lore-walkthrough/hello.lore -o /tmp/lore-walkthrough/hello_fast
/tmp/lore-walkthrough/hello_fast
build/lang build --min-size /tmp/lore-walkthrough/hello.lore -o /tmp/lore-walkthrough/hello_min
/tmp/lore-walkthrough/hello_min
```

Emit inspection artifacts and link an object with the built-in linker:

```sh
build/lang build --emit=ir /tmp/lore-walkthrough/hello.lore -o /tmp/lore-walkthrough/hello.ir
build/lang build --emit=asm /tmp/lore-walkthrough/hello.lore -o /tmp/lore-walkthrough/hello.s
build/lang build --emit=obj /tmp/lore-walkthrough/hello.lore -o /tmp/lore-walkthrough/hello.o
build/lang link /tmp/lore-walkthrough/hello.o -o /tmp/lore-walkthrough/hello_linked
/tmp/lore-walkthrough/hello_linked
```

`--emit=ir-json` emits the versioned typed IR consumed by the Lean decoder.
The LLVM release pipeline requires `clang`:

```sh
build/lang build --emit=ir-json /tmp/lore-walkthrough/hello.lore -o /tmp/lore-walkthrough/hello.ir.json
build/lang build --backend=llvm -O1 --lto /tmp/lore-walkthrough/hello.lore -o /tmp/lore-walkthrough/hello_llvm
/tmp/lore-walkthrough/hello_llvm
```

## 4. Errors, ownership, lint, and formatter

Compile errors use stable `E####` codes and exit 1:

```sh
build/lang check tests/conformance/err_type_mismatch.lore --json
```

That fixture reports `E0200` with a source span and exits 1. Runtime traps
report `R####` and exit 101:

```sh
build/lang run tests/conformance/trap_bounds.lore; echo "exit=$?"
build/lang run tests/conformance/trap_contract_requires.lore; echo "exit=$?"
```

Ownership and move errors are reported by `check --json` and can also be
inspected directly with `own` (the ownership fixtures in `tests/ownership/`
may use minimal ownership-only declarations that full semantic checking
rejects):

```sh
build/lang own tests/ownership/valid_linear.lore
build/lang check tests/ownership/err_use_after_move.lore --json
build/lang own tests/ownership/err_use_after_move.lore --json
```

Format, lint, and apply a deterministic fix:

```sh
build/lang fmt --check tests/tools/formatted.lore
build/lang lint tests/conformance/lint_unused_value.lore --json
cp tests/tools/lint_unused.lore /tmp/lore-walkthrough/lint_unused.lore
build/lang fix --write --rule unused-value /tmp/lore-walkthrough/lint_unused.lore
build/lang lint /tmp/lore-walkthrough/lint_unused.lore --json
```

The lint fixture reports `W0101` and exits 1; after `fix --write`, the lint
check reports no diagnostics and exits 0.

Additional lint rules and migration codemods:

```sh
build/lang lint tests/tools/lint_rules.lore --json
cp tests/tools/lint_fixable.lore /tmp/lore-walkthrough/lint_fixable.lore
build/lang fix --write --rule all /tmp/lore-walkthrough/lint_fixable.lore
build/lang lint /tmp/lore-walkthrough/lint_fixable.lore --json
```

`lint_rules.lore` reports `W0102` unused locals, `W0103` an unused parameter,
`W0107` self-assignment (`lang fix --rule self-assignment` removes it),
`W0104` an unreachable statement, and `W0200` a reference to an
`@deprecated(replacement)` function (with per-code suppression). Cross-module
`@deprecated` references and unused explicit alias/wildcard imports (`W0105`)
are resolved through imports, and semantic type resolution reports redundant
casts as `W0106`; see `tests/tools`, `tests/conformance`, and `tests/compat`.
`fix --rule all` removes fixable unused locals/unreachable statements/unused
imports/redundant casts, migrates deprecated references to the replacement
name (including across imports), and formats the result. Run the committed
compatibility corpus after building:

```sh
python3 tests/compat/test_compat.py
```

Stability tiers, deprecation windows, and the deprecation/migration workflow
are documented in `docs/stability.md` and `docs/migration.md`.

## 5. Contracts and `lang verify`

Runtime contract checks work on the default native backend (and all native backends):

```sh
build/lang run tests/conformance/contract_runtime_ok.lore
```

`lang verify` reports proof obligations without running codegen:

```sh
build/lang verify tests/verify/proved.lore --list
build/lang verify tests/verify/proved.lore --json
build/lang verify tests/verify/failed.lore; echo "exit=$?"
```

`tests/verify/proved.lore` exits 0 with proved/runtime-checked obligations;
`tests/verify/failed.lore` exits 1 with failed obligations.
`tests/verify/linear_solver.lore` exercises exact linear/disjunctive
obligations and refinement facts; JSON reports include normalized formulas,
subject/site data, deterministic proof or waiver receipts, top-level solver
limits, and `diagnostics` (`E0353` unsupported/malformed formula errors).
`--waivers FILE` applies exact-ID waivers as `waived` with a `waiver_reason`
receipt (never `proved`); stale/duplicate/blanket/blank waivers fail closed.
The solver is bounded (12 variables, 160 linear constraints, 24 boolean
branches, 48 literals) and leaves undecided formulas `runtime-checked` or
`unproved`; it never proves unsupported or malformed formulas.

## 6. In-language tests and conformance fixtures

`lang test` runs `test "..." { ... }` declarations on the native direct
backend by default (`--engine=native` is an explicit alias; the legacy VM is
opt-in with `--engine=vm` when built via `make WITH_VM=1`):

```sh
build/lang test --list tests/frontend/valid.lore
build/lang test tests/frontend/valid.lore
build/lang test --engine=native tests/frontend/valid.lore
build/lang test --cache-dir /tmp/lore-walkthrough/test-cache --changed tests/frontend/valid.lore
build/lang test --cache-dir /tmp/lore-walkthrough/test-cache --changed tests/frontend/valid.lore
build/lang test --json --seed 42 tests/frontend/valid.lore
```

The second `--changed` run reports the test as cached. `--seed N` (default `1`)
is recorded in the JSON receipt and cache digest and passed to tests as
`LANG_TEST_SEED`. Assertion helpers from `std::testing` print deterministic
expected/actual values and diffs (integer delta, string/bytes first differing
byte, float delta), and JSON `results`/`failures` include source
`line`/`column` spans; `std::proptest` exposes deterministic generators, the
`ShrinkRun` automatic shrinker with traces, and seed `PropReceipt` summaries.
Passing a directory
delegates to the conformance runner (`expect`, `expect-error`, `expect-trap`,
`expect-lint` directives):

```sh
build/lang test tests/conformance
```

The same runner can be invoked directly:

```sh
python3 scripts/run_conformance.py --bin build/lang tests/conformance
```

## 7. Incremental package checking and package commands

A minimal package needs only `schema_version`, `name`, `version`, and `entry`:

```sh
mkdir -p /tmp/lore-walkthrough/pkg/src
cat > /tmp/lore-walkthrough/pkg/lang.toml <<'EOF'
schema_version = 1
name = "walkthrough_pkg"
version = "0.1.0"
entry = "src/main.lore"
EOF
cat > /tmp/lore-walkthrough/pkg/src/main.lore <<'EOF'
fn main() -> i32 {
  return 0;
}
EOF
LANG_STORE=/tmp/lore-walkthrough/store build/lang check /tmp/lore-walkthrough/pkg --json
LANG_STORE=/tmp/lore-walkthrough/store build/lang check /tmp/lore-walkthrough/pkg --json
```

The first check reports `files_checked: 1`; the second is a cache hit with
`files_checked: 0, files_cached: 1`. Inspect and validate the repository's
path-dependency package fixture:

```sh
build/lang pkg tree tests/pkg/fixtures/basic/root --json
build/lang pkg audit tests/pkg/fixtures/basic/root
build/lang pkg fetch --offline tests/pkg/fixtures/basic/root
```

Locking and vendoring write files, so exercise them on a scratch copy:

```sh
cp -r tests/pkg/fixtures/basic /tmp/lore-walkthrough/basic
build/lang pkg lock /tmp/lore-walkthrough/basic/root
build/lang pkg vendor --out /tmp/lore-walkthrough/vendor /tmp/lore-walkthrough/basic/root
build/lang pkg fetch --locked --offline /tmp/lore-walkthrough/basic/root
```

## 8. Docs and unsafe-code audit

```sh
build/lang doc --check stdlib/math.lore --json
build/lang doc stdlib/math.lore | head -20
build/lang doc --test stdlib/math.lore --json
build/lang doc --check docs --json
build/lang doc --test docs/examples --json
build/lang audit --json tests/tools/doc/audit_justified.lore
build/lang audit tests/tools/doc/audit_unjustified.lore; echo "exit=$?"
```

`doc --test docs/examples` runs the runnable examples listed by
`spec/doc-coverage.toml`; every feature in `spec/features.toml` maps to a spec
section, an indexed docs page, and one of these doc-tested examples or an
executable test target. `doc --check docs` validates the docs index
(`docs/README.md` covers every page), Markdown links, GitHub-style `#heading`
anchors (same-file and cross-file, including duplicate `-N` suffixes and
percent-decoded fragments), diagnostic-code references, IR opcode names, tool
paths, CLI flags/commands, and Make targets, failing with registered diagnostic
`E0352` on stale references and `E0354` on stale anchors.

The justified audit fixture reports `ok: true`; the unjustified one exits 1
unless policy explicitly allows unproved `unchecked` sites.

## 9. Debug a native build

Build a program and inspect it with `gdb`, or inspect emitted IR/assembly:

```sh
build/lang build tests/vm/fib.lore -o /tmp/lore-walkthrough/fib
/tmp/lore-walkthrough/fib
gdb -batch -ex "break main" -ex "run" -ex "bt" /tmp/lore-walkthrough/fib
build/lang build --emit=asm tests/vm/fib.lore -o /tmp/lore-walkthrough/fib.s
grep -n "main:" /tmp/lore-walkthrough/fib.s
build/lang build --emit=ir -O2 tests/vm/fib.lore -o /tmp/lore-walkthrough/fib.ir
```

`fib` prints `55`; the `build --emit=ir` form also shows optimizer output
when requested with `-O1`..`-O3`.

## 10. Lean proof and typed-IR verification

Run the Lean proof and backend self-check gate:

```sh
make proof-audit
make lean-proofs
```

`make proof-audit` writes the deterministic proof lint/axiom/graph/coverage
report to `build/proof-audit.json`, writes the deterministic hit/miss cache
receipt to `build/proof-cache-receipt.json`, and runs the proof regression
tests; see [`docs/tcb.md`](tcb.md) for the trust boundary and
[`docs/lean-verification.md`](lean-verification.md) for the audit/coverage and
cache details. The proof-check cache is content-addressed by proof-tree,
Lean source, manifest, pinned/detected toolchain, Lean flags/locale, audit
script hash, and module dependency closure, validates checksums/payloads, and
rebuilds corrupt or stale entries:

```sh
python3 scripts/proof_audit.py --report build/proof-audit.json \
  --cache-report build/proof-cache-receipt.json
python3 scripts/proof_audit.py --no-cache --quiet
LANG_PROOF_CACHE=0 python3 scripts/proof_audit.py --cache-dir .lang-cache/proof
python3 scripts/proof_audit.py --cache --cache-dir /tmp/lore-proof-cache
python3 tests/lean/test_proof_audit.py
python3 tests/tools/test_proof_separation.py
```

`--cache-report PATH` (or `LANG_PROOF_CACHE_REPORT`) records `hit`/`miss`/
`bypass`, rebuild reasons, key inputs, artifact checksum, and Lean invocation
counts; a hit skips module elaboration and axiom probing (only the pinned
`lean --version` check runs) and missing Lean still fails loudly. Normal
`make all`, `make build/lang`, `lang build`, and `lang check` never resolve
or invoke Lean; `tests/tools/test_proof_separation.py` guards that boundary
in the gate. To check individual pieces, build the IR decoder module once and
run the decoder over real compiler JSON:

```sh
build/lang build --emit=ir-json /tmp/lore-walkthrough/hello.lore -o /tmp/lore-walkthrough/hello.ir.json
(cd proofs/lean && lean -o IrJson.olean IrJson.lean && LEAN_PATH=. lean --run IrJsonCli.lean < /tmp/lore-walkthrough/hello.ir.json)
(cd proofs/lean && lean Abi.lean && lean Backend.lean && LEAN_PATH=. lean X64Emit.lean)
```

The gate rejects `sorry`, `admit`, `axiom`, `unsafe`, `native_decide`, and
`implemented_by` in `proofs/lean/*.lean`, verifies manifest theorem signatures
and kernel axioms with pinned Lean 4.10.0, writes `build/proof-audit.json`,
and runs the Lean differential tests under `tests/lean/`.

## 11. AI-agent workflow

Machine-readable commands emit a single deterministic JSON document on stdout
with `schema_version: 1`; diagnostics carry stable codes and byte/line/column
spans. Use the policy gates when changing the repository:

```sh
build/lang version --json
build/lang check tests/conformance/hello.lore --json
python3 scripts/spec-check.py --root .
python3 scripts/strict-check.py
python3 scripts/agent-check.py
make agent-eval
make golden-check
```

`make agent-eval` writes the measured receipt to `build/agent-eval.json`.
The full definition-of-done gate is:

```sh
make gate
```

## 12. Auditable status reports

`lang report` summarizes deterministic JSON artifacts already produced by the
build/test/benchmark tooling. Reports are read-only, omit timestamps, include
the source artifact path and SHA-256 digest, and emit either readable text or
stable `schema_version: 1` JSON:

```sh
make proof-audit
build/lang report proof-status --json
build/lang report proof-status --from build/proof-audit.json
build/lang report compile-speed --json --from benchmarks/compile/results/quick-seed1.json
build/lang report performance --json --from benchmarks/runtime/results/quick-seed1.json
build/lang report --help
```

Report kinds:

- `proof-status` reads `build/proof-audit.json` and summarizes proof
  verification, forbidden-token/axiom violations, theorem graph, and coverage
  status counts; cached proof-audit reports remain compatible and also expose
  the deterministic `proof_cache_key`/`proof_cache_format` summary fields.
- `safety-status` reads an audit artifact written with
  `build/lang audit --json <path> > build/safety-audit.json` (default
  `build/safety-audit.json`) and optionally attaches a waiver JSON file with
  `--waivers PATH` (for example `build/verify/waivers.json`).
- `compile-speed` reads a `compile-bench` receipt or `compile-bench-status`
  JSON document.
- `performance` reads a `runtime-bench` receipt or `runtime-bench-status`
  JSON document. A receipt whose budget checks fail produces `ok: false` and
  exit `1`; status-only artifacts report `measurements_available: false`
  instead of inventing benchmark numbers.

Exit codes are `0` when the source artifact reports success, `1` when a valid
source artifact reports failure, and `2` for usage errors or missing/malformed
artifacts. Missing artifacts diagnose `E0350`; malformed/unsupported artifacts
diagnose `E0351` (in JSON mode as a structured diagnostic document).

`check` and `build` accept `--no-cache` to disable persistent cache reads and
writes for determinism checks; `check --no-cache` leaves `files_cached` at 0
and creates no store directory while producing the same diagnostics.

For navigation across docs, spec, plan, and skills see
[`docs/README.md`](README.md) and the
[skills inventory](../.agents/skills/ROADMAP.md).
