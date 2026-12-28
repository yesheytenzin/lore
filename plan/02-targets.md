# 02 — Targets, Definitions, and Gates

## 1. Defining the four goals

"Fastest", "smallest", and "safest" are only meaningful against a defined
baseline and corpus. This document fixes them.

### 1.1 Compile-time

Measured on:
- `hello` (single file, stdlib prelude),
- synthetic **100M-LOC corpus** (`benchmarks/scale/`, generated, committed
  generator + checksum),
- representative real program (~50K–1M LOC once it exists).

Four numbers, always reported with hardware, core count, and flags:
1. **cold check** — no cache, from source, check only.
2. **incremental check** — one-line body edit in a leaf/mid/branch of the
   package DAG.
3. **no-op / cache-hit** — nothing changed.
4. **builds** — cold dev, incremental dev, cold release (-O3 + PGO/BOLT).

### 1.2 Runtime

Fixed **production benchmark suite** (see `07-benchmarks.md`): classic
language benchmarks (spectral-norm, nbody, fannkuch-redux, binary-trees,
reverse-complement), real-world/library workloads (PNG decode, zlib
decompress, JSON parse/DOM, regex, lz4, CSV/NDJSON, BLAKE3/SHA-256),
service workloads (HTTP c10k-style, JSON API, order-book, key-value store),
and parser/compiler workloads. Each has idiomatic implementations in
target languages; correctness (stdout hash) is verified before timing.

### 1.3 Memory

- **Peak RSS** (max resident set size) and **total allocated bytes**
  (allocator counters / `/proc` sampling), median over runs.
- Also **startup heap allocation count** and **binary size** (separate
  goal).

### 1.4 Binary size

- **hello-world** (idiomatic, no inline asm) with the language's smallest
  documented profile.
- **suite binaries**: product of all benchmark apps, plus a small real
  application (CLI tool + service) built with `--min-size`.

### 1.5 Safety

- "Memory-safe like Rust" is necessary, not sufficient. The target is
  **zero UB in safe code**, **data-race freedom by construction**, and
  **every `unchecked` site justified and audited**. Stronger than Rust
  where cheap: linear types, refinement facts proven by `verify` for
  unchecked blocks, no safe-code panics with hidden unwinding.

## 2. Physics floor (why some targets are impossible)

100M LOC ≈ 3 GB source (30 B/line). Cold check requires:
- reading 3 GB (≥150 ms from page cache at 20 GB/s),
- materializing/scanning AST data ~5–10× source (tens of GB of memory
  traffic),
- evaluating every semantic rule for every module.

At 50–100 GB/s aggregate memory bandwidth, a **cold check under ~100–300
ms is physically impossible on one machine**, regardless of design.
Incremental work after a one-line edit touches a few MB → **ms is
achievable** because it genuinely does not read or process the other 99.9%
of the program (proven by Blood: 0.2 s on 3.6M LOC single-process; Haste:
hundreds of µs for trivial edits with a parallel query engine).

The cold floor also sets the **cold build** floor: emitting and linking a
huge optimized binary costs seconds to minutes (LLVM -O3 + link). A fast
baseline backend makes cold dev builds seconds-scale.

## 3. Target table

### 3.1 Compile-time targets

| Measurement | Target | Rationale |
|---|---|---|
| hello `check` | **≤ 1 ms** | Haste/Blood-class query engine; sub-ms for tiny inputs |
| hello `build` (dev backend) | **≤ 30 ms** | fast baseline codegen + direct ELF/cc; avoids LLVM |
| 1M LOC incremental body-edit `check` | **≤ 20 ms** | Blood measured 78 ms without work-stealing/parallel; 3–4× better with parallel queries |
| 100M LOC cold `check` (64–128 cores) | **1–3 s** | 30–100M LOC/s; Haste reached 6M LOC/s on an older supercomputer |
| 100M LOC incremental body-edit `check` | **10–100 ms** | changed definition + direct callers only; parallel store |
| 100M LOC signature-edit `check` | **≤ 500 ms** | direct callers + affected tests only |
| no-op/cache-hit `check`/`test` | **1–10 ms** | hash of changed inputs + early cutoff |
| 100M LOC cold dev build | **2–10 s** | parallel emit + wild/mold link |
| 100M LOC incremental dev build | **100–500 ms** | fast baseline codegen for one module + link; Blood's 9.48 s failure is the anti-target |
| 100M LOC incremental test selection | **≤ 200 ms** | reachability graph; skip unaffected tests |
| 100M LOC cold release build (-O3+PGO+BOLT) | **recorded, no hard ms target** | optimization cost is inherent; must be ≤ naive LLVM build |
| Parallel scaling 1→64 cores (frontend) | **≥ 40×** | Haste 10.7× at lower core counts; work-stealing |

### 3.2 Runtime targets

| Metric | Target |
|---|---|
| Per-benchmark vs Rust `-O` (rustc latest stable, LTO, PGO where published) | **≤ 1.05× on every benchmark** |
| Aggregate (geomean) | **≤ 0.95×** (i.e., ≥ 5% faster overall) |
| Benchmarks where we lose (>1.00×) | **≤ 10% of suite**; every loss published with receipt |
| Memory-intensive benchmarks | **≤ 0.95×** |
| Concurrency/throughput benchmarks | **≥ 1.0× (target wins)** due to structured-concurrency runtime |
| Energy/instructions (PMU) | tracked; report instructions and cycles per benchmark |

### 3.3 Memory targets

| Metric | Target |
|---|---|
| Peak RSS on suite (geomean) | **≤ 0.90× Rust** |
| Total allocated bytes on allocation-heavy suite | **≤ 0.85× Rust** |
| Startup heap allocations (hello) | **0–1** (vs Rust ~7) |
| Per-benchmark max RSS | **never > 1.05× Rust** |

### 3.4 Binary size targets

| Metric | Target |
|---|---|
| hello (freestanding profile) | **≤ 4 KiB** |
| hello (default dynamic profile) | ≤ 16 KiB |
| Suite binaries vs Zig `ReleaseSmall` / C static | **≤ 1.0× on ≥ 80%**, geomean ≤ 0.9× |
| vs Rust stripped | geomean **≤ 0.25×** |
| vs Go static | geomean **≤ 0.10×** |
| No dead code / no `.eh_frame` / no RTTI in `--min-size` (verified by ELF inspection tests) | mandatory |

### 3.5 Safety targets

| Property | Gate |
|---|---|
| Safe-code UB | zero across conformance/property/fuzz/ASan/UBSan/TSan suites |
| Data races | compile-time `Send`/`Share` rejection + TSan-clean concurrency suite |
| Use-after-move, double-drop, dangling view, escaping local view | compile error with stable code + dual spans |
| `unchecked` blocks | every block has a discharged obligation or documented invariant + test; `audit` fails otherwise |
| Spec conformance | every grammar production, diagnostic code, feature row has ≥1 conformance test (`spec-check` fails otherwise) |
| Differential parity | VM/ref/native agree on all conformance tests (stdout, stderr, exit, trap frames) |
| Contract verification | proved / runtime-checked / unproved classification reported; unproved = failure in verified modules |
| Formal core | later: Lean/Coq proofs of type/move/borrow safety for the trusted core; axioms audited |

## 4. Gates in CI

All targets become pass/fail gates in `make gate`:

1. `spec-check` (grammar/spec/feature/diagnostic/budget lockstep)
2. `unit`, conformance (VM/ref/native differential), fuzz smoke,
   property/mutation, sanitizers, TSan concurrency
3. `verify` (contracts/waivers)
4. `bench-runtime` (ratio vs stored Rust/C baselines; fails on >1.05× any,
   >0.95× geomean, >10% losses without a waiver entry)
5. `bench-memory` (RSS/alloc bytes ratios)
6. `bench-size` (hello and suite binaries vs baselines)
7. `bench-compile` (hello, 1M/10M/100M-LOC corpus cold/incremental/no-op,
   scaling; fails on budget overrun)
8. `release-test` (reproducible artifacts, SBOM, provenance, signing)

Budgets live in a versioned file (e.g. `spec/budgets.toml`) so raising a
target is an explicit, reviewed change, never a silent drift.

## 5. Baseline pinning

- Baselines are recorded on a fixed machine spec (CPU, memory, kernel,
  compiler versions) in `benchmarks/results/<date>/` with JSON receipts.
- Cross-machine comparisons are done with **ratios normalized to on-host
  C/Rust baselines**, not absolute ms, so CI on different runners is
  comparable.
- Toolchains pinned: Rust stable version, `rustc -C opt-level=3 -C lto=fat
  -C codegen-units=1 -C panic=abort` (+ PGO/BOLT if the benchmark claims
  it), C `cc -O3`, Zig latest `ReleaseFast`/`ReleaseSmall`, Go latest,
  Blood pinned release if present.
- Every receipt records: command line, compiler versions, host, load
  average, runs, median/stddev, A/A control result, parity check output.
