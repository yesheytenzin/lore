# Compile-Scale Gate

This document describes the compile-scale measurement harness in
`benchmarks/scale/scale_gate.py`, its scenarios, how it relates to the
targets in `spec/budgets.toml` and `plan/07-benchmarks.md`, and the limits of
what can be claimed on the current development host. The harness is Python 3
stdlib only and uses the scaffold's `benchmarks/scale/gen.py` generator and
the built `build/lang check` driver.

## Purpose

`plan/07-benchmarks.md` §1 requires a deterministic synthetic compile-scale
corpus and per-corpus compile measurements (`check_cold`, `check_body_leaf`,
`check_noop`, etc.). `plan/02-targets.md` §3.1 sets the corresponding hard
targets for 1M-LOC incremental check and 100M-LOC cold/incremental/no-op
checks. `spec/budgets.toml` `[compile.targets]` is the versioned encoding of
those numbers.

`scale_gate.py` turns that into one repeatable command that:

1. generates the corpus with `gen.py`;
2. runs `build/lang check <corpus-root> --json` cold, warm-no-op, and after a
   deterministic leaf body edit using one store;
3. verifies exit codes and JSON `files_checked`/`files_cached` counts;
4. optionally enforces the applicable `[compile.targets]` entries;
5. writes a schema-version-1 JSON receipt and prints a human summary.

## Usage

From the repository root:

```sh
# default quick mode (20k LOC / 4 packages)
python3 benchmarks/scale/scale_gate.py --quick \
  --bin build/lang --workdir /tmp/lang-scale-quick --json /tmp/lang-scale.json

# standard 1M-LOC gate (slow relative to quick; run when budget checking)
python3 benchmarks/scale/scale_gate.py --standard --gate \
  --bin build/lang --workdir /tmp/lang-scale-1m --json /tmp/lang-scale-1m.json

# full 100M-LOC corpus: explicit only, never required for CI
python3 benchmarks/scale/scale_gate.py --full --gate \
  --bin build/lang --workdir /tmp/lang-scale-100m --json /tmp/lang-scale-100m.json

# tests
python3 benchmarks/scale/test_scale_gate.py -v
```

Exit codes are `0` pass, `1` gate/assertion failure (a receipt is still
written), and `2` usage/setup/tooling error (missing `build/lang`, missing or
malformed budgets, generator failure, malformed `lang check` JSON, corpus
>5M LOC without `--allow-large` or explicit `--full`). See
`benchmarks/scale/README.md` for the complete flag/receipt reference.

## Modes and gate semantics

| Mode | Corpus default | Absolute budgets enforced? |
|---|---|---|
| `--quick` (default) | 20,000 LOC, 4 packages | No; sanity/incremental assertions only |
| `--standard` | 1,000,000 LOC, 20 packages | With `--gate`: `incremental_check_1m_loc_ms` (20 ms) on leaf edit |
| `--full` | 100,000,000 LOC, 4000 packages | With `--gate`: 100M cold/no-op/leaf-edit targets |
| custom `--loc` | `max(1, loc // 25000)` packages unless `--packages` | Only if `--gate` and LOC matches 1M/100M within 1% |

`--gate` and `--budgets-gate` are aliases. A corpus whose LOC does not match
a budgeted scale is measured and reported without an absolute millisecond
pass/fail even when `--gate` is supplied; correctness and incremental JSON
assertions still apply. Corpus sizes over 5,000,000 LOC are refused unless
`--allow-large` is passed or `--full` is explicitly requested.

The correctness assertions are:

- all three `lang check` invocations exit `0` with JSON `ok == true` and
  `diagnostics == []`;
- cold run checks every file (`files_checked == files_total`,
  `files_cached == 0`);
- warm no-op run checks `0` files and caches all files;
- leaf body edit rechecks exactly `1` file and caches the rest (failed
  assertion message names the edited file and observed count);
- `warm_check_ms < cold_check_ms` as a quick sanity check.

## Scenarios and corpus

`gen.py` creates deterministic multi-package trees (`pkg_0000/...`) with
`linear`, `wide`, `deep`, or `mix` dependency topologies and `monomorphic`,
`generic`, or `mixed` code profiles. The harness runs:

1. **Cold check** — fresh corpus and fresh `LANG_STORE` (the workdir's
   `store/` is removed before the run).
2. **Warm no-op** — same store, no source changes.
3. **Leaf body edit** — changes one numeric literal in the first non-comment
   literal of `pkg_0000`'s first `.lore` file, preserving syntax and the
   module interface.

A `pub` signature edit is not measured because the generator currently emits
no `pub` declarations; this is documented rather than simulated. Only
`check` is measured, not builds, test selection, or test execution.

### Generator compatibility normalization

The committed generator in this scaffold is not directly consumed by the
current parser/driver without a small deterministic bridge:

- generated manifests reference `src/mod_00.lore` while files are named
  `src/mod_000.lore`;
- generated monomorphic blocks use C-style `for (u64 i = 0; ...)` while the
  parser grammar is `for IDENT in expr`;
- checking the generated workspace root needs a root manifest declaring the
  path-dependency packages so `import pkg_NNNN;` resolves.

After `gen.py` runs, `scale_gate.py` fixes the manifest entry, adds a root
`lang.toml` if absent, and rewrites the exact generated for-loop header/tail
into an equivalent `while` loop with an increment. The pass is deterministic,
idempotent, and no-ops if the generator/parser later become compatible. It
adds two lines per monomorphic block; the quick 20k target yields 48 files and
21,327 actual lines. This is a scaffold bridge, not a change to `gen.py`
(which is read-only for this harness).

## Receipt

`--json PATH` writes sorted-key JSON with `schema_version: 1` and
`kind: "scale-gate"`:

- `loc`, `packages`, `topology`, `profile`;
- `host` (`platform`, `machine`, `processor`, `cpu_count`, matching
  `bbench.py`'s host shape);
- `scenarios`: `cold_check_ms`, `warm_check_ms`, `leaf_edit_check_ms`;
- `counts`: `cold_files_checked`, `warm_files_checked`,
  `edit_files_checked`;
- `budgets`: `file`, loaded `compile_targets`, matched `scale`,
  `gate_requested`, `enforced`, `checks` (scenario, budget key, measured and
  limit ms, `ok`), and `ok`;
- top-level `ok`.

No timestamps or scratch paths are written, so static fields are reproducible
across runs; timings naturally vary.

## Relation to budgets and the plan

- `spec/budgets.toml` `[compile.targets]` supplies all limits; the harness
  does not hard-code millisecond thresholds.
- 1M LOC leaf-edit time is compared with `incremental_check_1m_loc_ms`
  (20 ms) under `--gate`.
- 100M LOC compares cold check against `cold_check_100m_loc_s` (3 s),
  warm no-op against `noop_check_ms` (10 ms), and leaf body edit against
  `incremental_check_100m_loc_ms` (100 ms).
- `hello_check_ms`, `incremental_check_100m_sig_ms`,
  `incremental_check_100m_loc_ms` signature variants, build targets, test
  selection, and parallel scaling are not this gate's scenarios.

## Measured quick-mode baseline on this host

Run from `lang/`:

```sh
python3 benchmarks/scale/scale_gate.py --quick \
  --bin build/lang --workdir /tmp/lang-scale-quick --json /tmp/lang-scale.json
```

Host: Linux x86_64 (`Linux-7.3.10-6-omarchy-x86_64-with-glibc2.44`), 12
logical CPUs (Intel i5-11400H @ 2.70 GHz, 6 cores / 12 threads), 15 GiB RAM,
load average ~0.9. Output: `scale-gate: PASS`, exit `0`.

| Scenario | Measured | Count | Budget enforced |
|---|---:|---:|---|
| cold check | 31.979 ms | `files_checked=48` | none (quick) |
| warm no-op | 6.911 ms | `files_checked=0` | none (quick) |
| leaf body edit | 7.312 ms | `files_checked=1` | none (quick) |

Self-tests: `python3 benchmarks/scale/test_scale_gate.py -v` runs 11 tests in
about 0.6 s here (pure budget pass/fail logic plus 12k-LOC real-binary
integration). These local numbers are smoke evidence only; they are not a
claim against the 1M/100M targets or a 64-core machine.

## Limitations and honest gaps

- **Host scale:** this machine has 12 logical CPUs, not the 64–128 cores
  assumed by the 100M-LOC targets. `--full` is opt-in, slow, and not run in
  CI here.
- **No builds:** only `lang check` is timed. `build_dev_cold`,
  `build_dev_incremental`, release builds, and binary size belong to other
  gates.
- **No signature edit:** the synthetic corpus has no `pub` functions, so the
  100M signature-edit target is not measured.
- **No scaling curve here:** thread scaling 1→64 cores is not measured by
  this `lang check` gate. The separate build-scale harness in
  [`compile-bench.md`](compile-bench.md) (`compile_bench.py --scale`) records a
  capped 1→N `lang build --jobs` curve and synthetic package edits, with
  deterministic machine metadata/fingerprints, an optional exact
  `qualified_host.host_fingerprint` pin, and an explicit `not-claimed`
  pinned-host gate; same-host median/p95/variance/RSS regression budgets/gate
  live in `benchmarks/compile/regression_budgets.json` for the small harness
  (no qualified-host baseline committed). Its full 1→64/100M run has also not
  been executed on this 12-CPU host.
- **Single trial:** quick mode records one run per scenario (no median); quick
  timings are noisy at the ~few-ms process-startup scale.
- **Specificity:** only the leaf package's first file is edited; mid-chain,
  root, import add/remove, and whitespace-only edit scenarios are not yet
  covered.
- **Normalization caveat:** the compatibility pass is documented above;
  generator/parser alignment should replace it later.
