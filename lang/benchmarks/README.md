# Benchmarks

Benchmark harness, corpora, and gate checks for Lang. See
[`METHODOLOGY.md`](METHODOLOGY.md) for how measurements are produced and
[`../../plan/07-benchmarks.md`](../../plan/07-benchmarks.md) /
[`../../plan/02-targets.md`](../../plan/02-targets.md) for the full suite and
targets. Budgets live in [`../spec/budgets.toml`](../spec/budgets.toml).

## Layout

```
benchmarks/
  README.md                  this file
  METHODOLOGY.md             measurement, receipt, verdict, and waiver rules
  harness/
    bbench.py                timing/RSS harness -> JSON receipts (schema v1)
    bench_gate.py            receipt validator + runtime/memory budget gate
    test_bench_gate.py       stdlib unittest suite for bench_gate.py
  scale/
    gen.py                   deterministic synthetic corpus generator
  runtime/<workload>/        (pending) lang/c/rust/zig/go/blood impls,
                             bench.toml, expected.txt, notes.md
  size/<app>/                (pending) size profiles
  results/<date>/            (pending) receipts + REPORT.md + host.json
```

## Current status

- [x] `bbench.py`: wall/CPU/peak-RSS receipt writer (`kind="time"`,
      `schema_version=1`) with self-test.
- [x] `bench_gate.py`: validates receipts and evaluates
      `[runtime.targets]` and `[memory.targets]`; supports waivers, human
      table, and deterministic JSON.
- [x] `test_bench_gate.py`: synthetic-receipt unit tests.
- [x] `scale/gen.py`: synthetic corpus generator scaffold.
- [ ] Runtime benchmark implementations and corpora (25–35 workloads, all
      rival languages) — **pending**.
- [ ] Size suite and compile-scale receipts — **pending**.
- [ ] `runtime/<workload>/bench.toml` manifests and pinned `toolchains.toml`.
- [ ] CI wiring for `bench-full` / `bench-quick` and stored baselines.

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
