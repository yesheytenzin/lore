# Benchmarks

Benchmark harness, corpora, and gate checks for Lang. See
[`METHODOLOGY.md`](METHODOLOGY.md) for how measurements are produced and
[`../plan/07-benchmarks.md`](../plan/07-benchmarks.md) /
[`../plan/02-targets.md`](../plan/02-targets.md) for the full suite and
targets. Budgets live in [`../spec/budgets.toml`](../spec/budgets.toml).

## Layout

```
benchmarks/
  README.md                  this file
  METHODOLOGY.md             measurement, receipt, verdict, and waiver rules
  harness/
    hostmeta.py              shared deterministic machine metadata + fingerprint
    bbench.py                timing/RSS harness -> JSON receipts (schema v1)
    bench_gate.py            receipt validator + runtime/memory budget gate
    test_bench_gate.py       stdlib unittest suite for bench_gate.py
  scale/
    gen.py                   deterministic synthetic corpus generator
  compile/
    compile_bench.py         compile-speed parity harness + edit scenarios +
                             Lore N-module/1..N scaling receipts (vs C/Go/Rust)
                             plus --scale synthetic package mode and
                             --scale-gate/--claim-status pinned-host budgets
    scale_corpus.py          streaming deterministic synthetic package generator
                             (module/line control up to 100M LOC, no fixture)
    scale_budgets.json       claim thresholds + >=64-core host qualification
    regression_budgets.json  same-host median/p95/variance/RSS regression budgets
    test_compile_bench.py    stdlib unittest suite
    toolchains.json          pinned gcc/clang/go/rustc/cargo/lang versions
    results/quick-seed1.json        recorded quick smoke receipt
    results/scale-quick-seed1.json  recorded 8x400-LOC scale smoke receipt
    results/claim-status.json       explicit claimed=false/not-claimed status
  perf-gate/
    fixture.lore             deterministic backend/opt gate fixture
    baselines.json           stored ELF size/code baselines (update explicitly)
    fixture_loops.lore       focused array-sort/matrix/hash gate fixture
    fixture_loops.expected   committed expected stdout for the focused fixture
    loops-baselines.json     stored focused fixture ELF baselines
    test_perf_gate.py        stdlib unittest suite
  ../scripts/perf-gate.py    deterministic no-regression gate (`make perf-gate`)
  runtime/
    runtime_bench.py         runtime/memory/startup/size parity harness
                             (Lore vs C/Rust/Go/Zig)
    launcher.c               static measurement parent (accurate child peak RSS)
    test_runtime_bench.py    stdlib unittest suite (pure + all-tool integration)
    toolchains.json          pinned lang/gcc/rustc/go/zig versions
    regression_budgets.json  same-host median/p95/variance/RSS/allocation budgets
    results/quick-seed1.json recorded quick smoke receipt
    <workload>/              hello, compute, alloc, chain, sort, matmul, hash,
                             json, strbuild with lang/c/rust/go/zig impls,
                             bench.toml, expected.txt, notes.md
                             (alloc/chain/strbuild have untimed allocation probes)
  size/<app>/                (pending) larger real-app size suite
  results/<date>/            (pending) full-suite receipts + REPORT.md + host.json
```

## Current status

- [x] `bbench.py`: wall/CPU/peak-RSS receipt writer (`kind="time"`,
      `schema_version=1`) with self-test.
- [x] `bench_gate.py`: validates receipts and evaluates
      `[runtime.targets]` and `[memory.targets]`; supports waivers, human
      table, and deterministic JSON.
- [x] `test_bench_gate.py`: synthetic-receipt unit tests.
- [x] `scale/gen.py`: synthetic corpus generator scaffold.
- [x] `compile/compile_bench.py`: deterministic small parity corpus compiled
      with pinned Lore/gcc/clang/go/rustc/cargo, exact stdout parity, peak RSS,
      median/p95/variance receipts, single/root/import/whitespace edit
      scenarios, Lore N-module parallel-build/1→N scaling receipts, `--status`
      JSON, and fail-loud missing/mismatched-tool errors (see
      [`../docs/compile-bench.md`](../docs/compile-bench.md)). Includes a
      same-host regression baseline/gate (`--write-regression-baseline`,
      `--regression-gate`, `regression_budgets.json`) using shared
      deterministic machine metadata/fingerprints; no pinned-host baseline
      is committed on the shared development host.
- [x] `compile/test_compile_bench.py`: pure and real-tool integration tests.
- [~] Compile-speed claim thresholds (`compile/scale_budgets.json`) and
      pinned-host gate (`--scale-gate`): implemented but not claimed; the
      explicit committed status remains `claimed=false`/`not-claimed` until a
      qualified >=64-core host runs the 100M-LOC shape. Deterministic
      structural no-regression gate below remains the CI blocking gate.
- [~] Compile-scale harness (`compile_bench.py --scale`, `scale_corpus.py`):
      deterministic streaming synthetic packages, clean/incremental/root/
      import/whitespace build scenarios, N-module `--jobs` scaling 1→available
      cores (cap 64), median/p95/variance wall/CPU/peak RSS, byte-identical
      output/artifact checks, fail-loud missing tool/oversubscription/claim
      status; self-tested and smoke-receipted at 8x400 LOC on a 12-CPU host.
      Full 100M-LOC and 1→64-core runs remain unexecuted/open.
- [~] Small/medium runtime/memory/startup/binary-size corpus (9 workloads:
      hello/compute/alloc/chain/sort/matmul/hash/json/strbuild x
      Lore/gcc/rustc/go/zig, deterministic fixtures, exact stdout parity,
      median/p95/variance, peak RSS via launcher, untimed deterministic
      allocation-byte probes for alloc/chain/strbuild, binary sizes, budget
      checks, `--status`, fail-loud prerequisites; see
      [`../docs/runtime-bench.md`](../docs/runtime-bench.md)). Recorded quick
      receipt (~100 s on the shared host): `runtime/results/quick-seed1.json`.
      Also has same-host regression baseline/gate flags and
      `runtime/regression_budgets.json` (median/p95/variance/RSS/alloc-byte
      budgets) with deterministic machine metadata/fingerprints.
      Baseline passes the binary-size claim but **does not** meet the
      runtime/memory targets (no runtime/memory superiority claim).
- [x] `scripts/perf-gate.py`: deterministic no-regression gate across
      direct/fast/arm64/llvm, `-O0..-O3`, `--min-size`, LLVM `--lto` with
      stored ELF image/code baselines for the default fixture and the focused
      `fixture_loops` fixture (array-view sort/matrix/hash patterns, custom
      `--expected-stdout-file`) and explicit `--update-baselines`
      (`make perf-gate`; see [`../docs/perf-gate.md`](../docs/perf-gate.md)).
- [ ] Full 25–35 workload production corpus (apps, strings, JSON, concurrency)
      and PMU/A-A/pinned-host methodology.
- [~] Allocation-byte counters for `alloc`/`chain`/`strbuild` are measured
      via untimed per-language probes and evaluated by the memory budget;
      startup allocation counts remain unmeasured.
- [ ] Size suite for larger real apps and compile-scale receipts.
- [~] Structural blocking gate `perf-gate` wired into `make perf-gate` and
      `scripts/gate.sh`; pinned-host wall-time threshold gates and full
      `bench-full` wiring remain.

## How to add a benchmark

1. Create `runtime/<name>/` with an idiomatic implementation per language
   (`lang/`, `c/`, `rust/`, `zig/`, `go/`, `blood/` as available), shared
   inputs (or a pinned generator + seed/hash), `expected.txt` (normalized
   stdout hash + exit code), `bench.toml` (compile/run commands, flags,
   input hash), and `notes.md` documenting any algorithmic deviation or unsafe
   usage.
2. Verify parity first: every implementation must produce identical
   normalized output and exit code.
3. Ensure inputs are runtime-opaque so the compiler cannot fold the workload.
4. Add the benchmark to the suite manifest; do not remove existing benchmarks
   because Lang loses.
5. Produce receipts with `bbench.py` and run `bench_gate.py`; publish results
   (including losses and waivers) under `results/<date>/REPORT.md`.

## Running

Deterministic structural no-regression gate:

```sh
make perf-gate
python3 scripts/perf-gate.py --update-baselines   # explicit baseline update only
python3 benchmarks/perf-gate/test_perf_gate.py -v
```

Runtime/memory/size parity harness:

```sh
make runtime-bench
python3 benchmarks/runtime/runtime_bench.py --status --json /tmp/runtime-status.json
python3 benchmarks/runtime/runtime_bench.py --quick --seed 1 \
  --workdir /tmp/runtime-bench --json /tmp/runtime-bench.json
python3 benchmarks/runtime/test_runtime_bench.py -v
```

Time a command into a receipt:

```sh
python3 benchmarks/harness/bbench.py time --runs 10 --warmups 1 \
  --label nbody --json benchmarks/results/local/rust/nbody-rust.json -- \
  ./runtime/nbody/rust/nbody < runtime/nbody/input.txt
```

Evaluate receipts against budgets:

```sh
python3 benchmarks/harness/bench_gate.py \
  --budgets spec/budgets.toml \
  --lang-receipts benchmarks/results/local/lang \
  --rival-receipts benchmarks/results/local/rust \
  --rival-name rust \
  --waivers benchmarks/waivers.json \
  --json          # or --table (default)
```

Discovery rules (flat directory, non-recursive):

- Lang receipts: `<name>.json` or `<name>-lang.json`.
- Rival receipts: `<name>.json` or `<name>-<rival-name>.json`.
- The Lang and rival benchmark-name sets must match exactly; duplicate names
  are rejected. Single receipt files are accepted in place of a directory
  (the same filename rules apply).

Alternatively pass a JSON manifest (paths relative to the manifest):

```json
{
  "nbody": {
    "lang": "receipts/nbody-lang.json",
    "rivals": {"rust": "receipts/nbody-rust.json", "c": "receipts/nbody-c.json"}
  }
}
```

```sh
python3 benchmarks/harness/bench_gate.py --budgets spec/budgets.toml \
  --pairs benchmarks/pairs.json --json
```

Primary rival selection in a manifest: `--rival-name` (default `rust`) if
present, else `rust`, else the lexicographically first rival key.

Exit codes: `0` suite PASS, `1` gate FAIL, `2` usage/input/schema error.
`--json` prints deterministic key-sorted JSON with `schema_version: 1`,
`suite: "runtime"`, `ok`, `committed_wall_ms_median`, `lang_ms_median`,
`geomean_ratio`, `loss_fraction`, per-benchmark verdicts, and failure reasons.
`committed_wall_ms_median` and `lang_ms_median` are the suite median of Lang's
per-benchmark `wall_ms_median` values.

## Waivers

`--waivers FILE` accepts a JSON mapping benchmark name to
`{"reason": "...", "issue": "https://..."}` (both non-empty, benchmark must
exist). A waiver excuses a per-benchmark runtime ratio or RSS-ratio failure
and excludes that benchmark from the unwaived loss fraction, while still
reporting it as a loss/waived failure in the table and JSON. Suite geomeans
cannot be waived. See [`METHODOLOGY.md`](METHODOLOGY.md#waivers-and-honesty-policy).

## Tests

```sh
python3 -m py_compile benchmarks/harness/bench_gate.py \
  benchmarks/harness/test_bench_gate.py
python3 benchmarks/harness/test_bench_gate.py -v
```
