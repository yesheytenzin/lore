# Benchmark Methodology

Companion to [`../plan/07-benchmarks.md`](../plan/07-benchmarks.md) and
[`../spec/budgets.toml`](../spec/budgets.toml). Every claim in project docs
must trace to a committed receipt produced under these rules.

## Correctness before timing

- Each workload declares an expected normalized stdout hash and exit code
  (`expected.txt` / per-benchmark manifest). A wrong or missing output is never
  timed: the benchmark fails.
- **Parity check first:** run all language implementations on the identical
  input, compare normalized output and exit status. Only passing binaries enter
  the timing loop.
- **Opaque inputs:** inputs are runtime-opaque (volatile/`black_box`/argument
  guard; e.g. data read from a file or passed through an opaque pointer) so the
  compiler cannot fold or hoist the workload. The same input bytes are used for
  every language; fixed seeds, no network during timing.
- Inputs/generators are committed or pinned by script and SHA-256; receipts
  record source and corpus hashes.

## Fairness and idiomatic implementations

- Same algorithm, data structures, and I/O buffering across languages unless a
  deviation is documented in the benchmark's notes file.
- Idiomatic code: stdlib and native SIMD where idiomatic; no inline-asm or
  unsafe/`unchecked` tricks that bypass safety checks unless the language
  idiom allows it and the benchmark notes justify it.
- Pinned toolchains (see `toolchains.toml` once present): Rust stable with
  `-C opt-level=3 -C lto=fat -C codegen-units=1 -C panic=abort` (PGO/BOLT only
  if published for that entry), C `cc -O3`, Zig `ReleaseFast`/`ReleaseSmall`,
  Go latest, Blood pinned release; Lang uses the documented release profile.
  Compiler flags and versions are recorded in the receipt.
- One pinned benchmark host (CPU, memory, kernel, frequency governor) for
  headline numbers; CI runners compare ratios against on-host baselines.

## Measurement protocol

- **ABBA / interleaved rounds:** alternate binary order (A B B A or shuffled)
  across rounds to cancel drift and thermal effects.
- Warm up before timing (discarded runs), then collect **at least 10 timed
  runs** per binary after warmup (compile smoke jobs may use n=3 and are not
  gating absolute numbers).
- Report **median** wall time (`summary.wall_ms_median`) as the primary
  metric; also record stddev, min, max, CPU time, and peak RSS per run in the
  raw runs. Runs use the monotonic clock.
- **Memory:** peak RSS via `os.wait4` (`ru_maxrss`, KiB) is required in every
  receipt; allocation-byte counters (measured via untimed per-language probes
  so counters never affect timing) and binary size are recorded separately
  where applicable. Deterministic structural code/image-size regressions are
  gated by `scripts/perf-gate.py` against stored baselines; wall-time
  thresholds are never applied on shared hosts without pinned-host gating.
- **PMU:** where `perf` is permitted, record `instructions`, `cycles`,
  `branch-misses`, and cache misses; record host load average. Optional CPU
  pinning (`taskset`/`numactl`) is recorded in the receipt.
- **A/A controls:** each suite runs the same binary as both "A" and "B".
  An A/A ratio distribution that is too wide (noise floor too high) fails
  suite qualification before any A/B result is accepted.

## Receipts

Produced by `benchmarks/harness/bbench.py time` (schema version 1):

```json
{
  "schema_version": 1,
  "kind": "time",
  "label": "...",
  "ok": true,
  "command": ["..."],
  "runs": 10,
  "raw_runs": [{"wall_ms": 1.2, "maxrss_kb": 1234, "exit": 0, "...": "..."}],
  "summary": {
    "wall_ms_median": 1.2,
    "wall_ms_min": 1.1,
    "wall_ms_max": 1.3,
    "wall_ms_stdev": 0.05,
    "maxrss_kb_median": 1234.0
  }
}
```

`bench_gate.py` rejects any receipt with `schema_version != 1`,
`kind != "time"`, `ok != true`, missing `summary.wall_ms_median` or
`summary.maxrss_kb_median`, non-finite/zero/negative medians, or invalid JSON.

## Gate evaluation

`bench_gate.py` compares Lang (`lang`) against the primary rival (`rust` by
default) using the budgets in `../spec/budgets.toml`:

- `ratio = rival_wall_ms_median / lang_wall_ms_median` (higher is better;
  > 1 means Lang is faster). `rss_ratio = lang_maxrss_kb_median /
  rival_maxrss_kb_median` (lower is better).
- Per-benchmark verdict: `win` if `ratio > 1 + 1e-9`, `loss` if
  `ratio < 1 - 1e-9`, otherwise `tie`.
- `[runtime.targets]` gates:
  - every benchmark `ratio >= min_ratio_every_benchmark` (0.952381 => <=1.05x);
  - suite `geomean(ratio) >= min_geomean_ratio` (1.052632 => >=5% faster);
  - unwaived loss fraction `<= max_loss_fraction` (0.10).
- `[memory.targets]` gates (when present):
  - `geomean(lang_rss / rival_rss) <= max_rss_geomean_ratio_vs_rust` (0.90);
  - no benchmark `lang_rss / rival_rss > max_rss_any_benchmark_ratio` (1.05).
- Loss fraction is `losses / benchmark_count` where a loss is a benchmark with
  `ratio < 1`. The report publishes both raw `loss_fraction` and
  `unwaived_loss_fraction` plus `total_losses`, `waived_losses`, and
  `unwaived_losses`.
- `--json` emits deterministic, key-sorted JSON (`schema_version: 1`,
  `suite: "runtime"`, `ok`, `committed_wall_ms_median` and `lang_ms_median`
  = median of Lang per-benchmark medians across the suite, `geomean_ratio`,
  `loss_fraction`, plus per-benchmark rows, reasons, and waived failures).
  Exit codes: 0 PASS, 1 gate FAIL, 2 usage/input error.

## Waivers and honesty policy

- Publish **all** results, including losses, in
  `results/<date>/REPORT.md`; never delete a benchmark because Lang loses.
- A loss beyond the per-benchmark tolerance (or an RSS per-benchmark overrun)
  can be waived only by an explicit JSON entry:

  ```json
  {"orderbook": {"reason": "tracked allocator regression", "issue": "https://.../issues/42"}}
  ```

  A waiver requires non-empty `reason` and `issue` and must name an existing
  benchmark. It excuses that benchmark's per-benchmark runtime/RSS failure and
  excludes it from the unwaived loss fraction, but the loss and waiver are
  still printed in the table/report, counted in `total_losses` and
  `waived_losses`, and listed under `waived_failures`. Waivers never excuse the
  suite geomean (runtime or RSS).
- Raising a budget in `spec/budgets.toml` requires an explicit reviewed change,
  never a silent drift.
