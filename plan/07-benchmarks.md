# 07 — Benchmarks, Corpora, and Measurement Methodology

Claims without receipts are marketing. This document defines the corpora,
the methodology, the harness, and the CI gates that produce receipts.

## 1. Compile-scale corpora

### 1.1 Synthetic generator (committed)

`benchmarks/scale/gen.py` (stdlib-only) generates deterministic package
trees with:
- configurable LOC (1K, 100K, 1M, 10M, 100M lines) and file count;
- multi-package DAG (linear chain, wide fan-out, deep+wide mix) to stress
  invalidation propagation and parallelism;
- generic-heavy, trait-heavy, large-function, many-small-function,
  deep-module-nesting profiles;
- realistic bodies (loops, matches, structs, calls, contracts) not just
  comments — every line must be parsed and checked;
- fixtures for edit scenarios: leaf body edit, mid-chain body edit, root
  signature edit, private type change, whitespace edit, add/remove import.

Receipts record corpus SHA-256 and generator version. A checked-in manifest
pins the generated corpus structure.

### 1.2 Real sources

Use the project's own repository and (once compilable) large open-source
Lore-like/Blood-like codebases ported or generated? Real source measurement
is optional and reported separately; synthetic is the primary gated
corpus because it is reproducible and license-clean.

### 1.3 Compile measurements (per corpus, per host, per flags)

| ID | Scenario | What is timed |
|---|---|---|
| `check_cold` | fresh store, `lang check .` | wall + CPU + peak RSS |
| `check_body_leaf` | warm store, edit 1 line in leaf body, `lang check .` | wall + CPU |
| `check_body_mid` | warm store, edit 1 line in mid-chain body | wall + CPU |
| `check_sig_mid` | warm store, change signature mid-chain | wall + CPU |
| `check_noop` | warm store, no change | wall |
| `test_noop` | warm store, `lang test .` (selection) | wall + tests run |
| `test_one` | warm store, one-line body edit affecting one test | wall |
| `build_dev_cold` | fresh store, dev profile build | wall + CPU + RSS |
| `build_dev_incremental` | warm store, one-line edit, dev build | wall + CPU |
| `build_release_cold` | fresh store, release profile | wall + CPU + RSS |
| `build_min_size` | size profile hello + suite app | wall + size |
| scaling | same as `check_cold` at 1,2,4,...,64,128 threads | wall vs threads |

Budgets (from `02-targets.md`) are encoded in `spec/budgets.toml`; the
harness fails CI on overrun. Every timing runs ≥3 trials (cold ≥2) with
median reported; host load and frequency scaling noted.

## 2. Production runtime/memory/size suite

Every workload has implementations in: **Lang**, **C** (`cc -O3`, latest
clang/gcc), **Rust** (`rustc -O`, latest stable, LTO+codegen-units=1+
panic=abort; optionally PGO/BOLT if shipped), **Zig** (ReleaseFast/Small),
**Go** (latest), **Blood** (pinned release if available), and optionally
C++/others. "Production benchmark" = real application-shaped workloads with
correctness-checked output; microbenchmarks are secondary.

### 2.1 Core set (target 25–35 workloads)

Classic kernels: spectral-norm, nbody, fannkuch-redux, binary-trees,
reverse-complement, mandelbrot.
Libraries/data: PNG decode (and encode), zlib/gzip decompress, lz4
compress/decompress, JSON parse + DOM (twitter.json), typed JSON extract,
regex, CSV parse/count, NDJSON decode, BLAKE3, SHA-256, TOML parse, base64.
Systems/apps: HTTP JSON service (c10k-style), order book (matching engine),
key-value store, parser/tree-sitter-style parse of a large source corpus,
diff (Myers), markdown render, ray tracer (single-thread + parallel),
sorting/strings, channel/task throughput, mutex/atomic contention.
Size: hello world (all languages), CLI tool (`wc`-style or `grep`-style),
JSON CLI, HTTP service binary.

### 2.2 Parity and safety rules

- Correctness first: each implementation must produce identical normalized
  stdout (hash) / exit code; wrong/missing output fails the benchmark and
  is never timed.
- Idiomatic implementations: no inline asm tricks for the language being
  measured; no skipping checks via unsafe unless the language idiom allows
  it and is documented; each language may use its stdlib/native SIMD where
  idiomatic, recorded in a per-benchmark notes file.
- Same algorithm and data structure across languages; deviations recorded.
- Inputs are runtime-opaque (volatile/black_box/arg guard) so compilers
  can't fold the work.
- No network during timing; fixed seeds; deterministic inputs committed or
  generated with pinned script.

### 2.3 Measurements per workload

- Runtime: median wall time over ≥10 interleaved rounds after warmup,
  rotating binary order (ABBA or shuffled) to cancel drift; report stddev
  and min.
- Memory: peak RSS (`getrusage`/`/proc/self/status` sampling or
  `/usr/bin/time -v`), total allocated bytes via allocator interposition/
  counters where available, binary size.
- Hardware: PMU `instructions`, `cycles`, `branch-misses`, cache misses
  where perf is permitted; record host load; locked/pinned CPU optional.
- A/A control per suite: run the same binary as both "A" and "B" to
  validate noise floor; fail suite qualification if A/A ratio CI too wide.

### 2.4 Verdict computation

Harness computes ratio = rival_median / lang_median (>1 = Lang faster).
Verdicts per workload: win/tie/loss with bootstrap CI; suite aggregate
geomean; gate rules from `02-targets.md`. Store raw receipts JSON
(`schema_version`, commands, versions, host, run list, medians, stddevs,
PMU, parity output).

### 2.5 Honesty policy

- Publish **all** results including losses (like Blood benchmarks' honest
  loss section) in `benchmarks/results/<date>/REPORT.md` generated from
  receipts.
- Never remove a benchmark because the language loses; a loss may be
  waived in the gate only by an explicit entry with link to an issue and
  rationale, and the waiver is shown in the report.
- Claims in README/docs must quote receipt paths and host specs.

## 3. Harness layout

```
benchmarks/
  README.md
  METHODOLOGY.md
  scale/gen.py + scenarios.toml
  runtime/<workload>/{lang,c,rust,zig,go,blood,bench.toml,expected.txt}
  size/<app>/...
  harness/
    bbench (or Python runner): ABBA runs, time/RSS/PMU, parity, JSON receipts
    report.py: generates REPORT.md and charts from receipts
    validate.py: validates receipt schema/parity/gate rules
  results/<date>/{<suite>.json, REPORT.md, host.json, ABBA-A-A.json}
```

CI jobs:
- `bench-quick`: 3–5 workloads with n=3 on every PR (smoke; not gating
  absolute numbers, catches gross regressions).
- `bench-full`: nightly on the pinned benchmark machine, all workloads
  n≥10, regenerate receipts + report, compare against pinned budgets; fail
  on gate violation.
- `bench-compile`: 1M/10M corpus on PR (budgeted), 100M on benchmark
  machine/nightly or dedicated runner with ≥64 cores.
- `bench-size`: hello + size apps every PR; assert size budgets and ELF
  inspection (no `.eh_frame`, no RTTI, etc.).

## 4. External leaderboards

Where available and rules allow, submit reproducible entries to public
leaderboards (e.g. Programming Language Benchmarks, Benchmarks Game mirrors,
TechEmpower-style frameworks) and link receipts. External leaderboards are
evidence, not the gate; our own suite with stored receipts and methodology
is the authoritative gate.

## 5. Reproducibility

- Pinned toolchain versions in `benchmarks/toolchains.toml`; install
  scripts document exact versions/commit hashes.
- Deterministic generated inputs and compiled outputs where applicable;
  record compiler flags and source hashes.
- Host baseline: one pinned machine spec for headline numbers; CI runner
  ratios normalized to on-host baselines so gate thresholds remain valid.
