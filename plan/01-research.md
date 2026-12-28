# 01 — Research Findings

All numbers below are from published sources (fetched December 2026) and are
the empirical basis for the plan. Where a claim is a measured third-party
result, the link is given. We treat these as evidence to reproduce, not as
guarantees.

## 1. Compile speed at scale

### 1.1 Parallel query-based incremental compilation (Haste)

Source: C. Nolander, *Parallel Query Systems: Demand-Driven Incremental
Compilers* (2023),
https://www.diva-portal.org/smash/get/diva2:1783240/FULLTEXT01.pdf

- Compiler = DAG of queries; dependencies recorded at runtime; only changed
  queries recomputed (red-green algorithm).
- Contributions: work-stealing multithreaded executor, concurrent cycle
  detection, parallel red-green, revision history for incremental speedup.
- A compiler frontend for Go parsed and type-checked a package of
  **2.5M LOC in under 1 second** on commodity hardware; on the Dardel
  supercomputer: **0.4 s = 6M LOC/s**.
- Up to **10.7× parallel speedup**; Go reference compiler was ~5.5× on
  laptop but still **~40× slower in total time** than Haste.
- Trivial incremental changes: **a few hundred microseconds**; 5× faster
  incremental than state of the art.

Implication: the frontend scale target (100M LOC cold check in 1–3 s on
64–128 cores; incremental ms) is in line with demonstrated results on a
simpler language with an efficient query engine.

### 1.2 Store-backed incremental compiler with fine-grained invalidation (Blood)

Sources: https://github.com/anomalyco/blood ,
https://deepwiki.com/anomalyco/blood/2-compiler-architecture ,
https://github.com/anomalyco/blood-benchmarks

- Blood is a self-hosting systems language (compiler written in Blood),
  native + WebAssembly, early pre-alpha (Dec 2026).
- Compiler architecture: query DAG executed via **wave scheduling** and
  **SCC resolution** (`qv2_run`, `QuerySession`), fine-grained dependency
  store (`.blood/store`), per-definition hashing.
- **README claim**: in Blood's own **3.6M LOC**, checking a one-line edit to
  a compiler function takes **~0.2 s** with `blood check`; `blood test`
  skips tests whose results cannot have changed.
- Invalidations are granular: **body-only edit** rechecks only that
  definition; callers reuse prior verdicts. **Signature edit** rechecks
  direct callers; test selection via reachability graph.
- Benchmarks at 1.045M LOC (50-package linear chain, monomorphic u64
  functions, no DWARF vs Cargo with debuginfo):
  - `body_edit_leaf_check`: **77.8 ms vs cargo check 541 ms (6.95×)**
  - `body_edit_mid_check`: **80.5 ms vs cargo check 7.57 s (94×)**
  - `sig_edit_mid_break_check`: 455.8 ms vs 573.7 ms (1.26×)
  - `warm_noop_test`: **46.7 ms vs cargo test 14.2 s (304×)**
  - `cold_build_dev`: 37.7 s vs cargo 48.2 s (1.28×)
  - **`body_edit_leaf_build_dev`: 9.48 s vs cargo 743 ms — 12.8× SLOWER**
  - **`cold_build_release`: 62.5 s vs cargo 41.8 s — 1.5× slower**
  - self-build closure (1.58M non-blank / 1.69M total LOC): cold `load .`
    83 s; body-edit check median 143 ms.

Implication: incremental *checking* and test selection are solved and
transferable. Incremental *build* is not — it fails when dev builds go
through LLVM. **The fast baseline backend is the missing piece**, and the
plan makes it Pillar B.

### 1.3 Fast code generation (the key to fast dev builds)

- **Copy-and-patch compilation** (F. Xu, F. Kjolstad, OOPSLA 2021,
  https://arxiv.org/html/2011.13127v3):
  - Generates code **two orders of magnitude faster than LLVM -O0** and
    three orders faster than higher opt levels (SQL/TPC-H query compiler).
  - Without TPC-H optimizations: generated code **~14% faster than LLVM
    -O0** for the high-level imperative language case.
  - WebAssembly: **4.9–6.5× faster than Liftoff** (Chrome baseline) and
    39–63% faster code on CoreMark/PolyBenchC; beats Wasmer SinglePass
    12.7–18.5×; comparable to Cranelift (2.6% slower CoreMark, 4.6% faster
    PolyBenchC).
  - Ideal for a `fast`/`dev` profile and for instant first-run.
- **TPDE** (Technical University of Munich, 2025,
  https://arxiv.org/html/2505.22610v1 , https://github.com/tpde2/tpde):
  - Fast adaptable compiler backend framework for SSA IRs; single-pass
    backend for x86-64 and AArch64; **<8k LOC** for LLVM-IR.
  - **8–24× faster than LLVM -O0** (geomean 12.15× x86-64, 18.96× ARM64);
    runtime performance within **±9%** of LLVM; code size **10–30% larger**
    for -O0 IR, ~equal for -O1 IR.
  - On optimized (-O1) IR: **85.8×/80.0× faster than LLVM -O1** and
    16.2×/18.7× faster than LLVM -O0.
  - Perfect for the plan's baseline/dev/release-fast codegen; the runtime
    gap (±9%) is acceptable behind a `--release` tier that uses LLVM.
- **Cranelift**: codegen ~10× faster than LLVM-based systems (paper), same
  paper shows output ~2% slower than V8 TurboFan and ~14% slower than an
  LLVM-based system; used by rustc debug builds (~3–5× faster compile,
  ~14% slower code) and production `rustc_codegen_cranelift`.
- **Micro-optimization insight from Blood benchmarks**: storing AST nodes
  as arrays of fields and searching leaves with SIMD were credited for
  porting gains; compact data-oriented compiler structures matter.

Implication: a two-engine codegen (fast single-pass baseline for dev;
LLVM for release) removes the only measured place where a query-based
compiler loses to Cargo/Go.

### 1.4 Linker speed

- **mold** (ASPLOS 2026, https://dl.acm.org/doi/10.1145/3845814.3850064):
  massively parallel linker; **2.4–16.1× faster than lld**, up to
  **112× faster than GNU ld**; multi-GB binaries in at most a few seconds,
  often under a second. Node.js link: 2.52 s GNU ld → 0.13 s mold (8
  threads) → 0.11 s (128 threads) (Lemire, 2026).
- **wild** (2025): ~40% faster than mold in comparisons (clang link
  0.175 s vs 0.242 s at 4 cores; 3.8 MB RSS vs 11 MB); still early.
- rustc defaults to lld on x86-64 Linux (1.90, 2025) for 7× faster
  incremental link / 40% end-to-end reduction in ripgrep example.

Implication: link with wild/mold/lld, never GNU ld; an in-process ELF
emitter for the size profile avoids a system linker entirely for small
outputs.

### 1.5 Cold-compile physics for 100M LOC

- 100M LOC ≈ **3 GB** of source at ~30 bytes/line.
- Read 3 GB (NVMe 150–400 ms; page cache ~150 ms at 20 GB/s).
- Lex at 1–3 GB/s/core × 64 cores ⇒ 15–50 ms; SIMD lexers can sustain
  multiple GB/s per core.
- AST/resolution/typecheck traffic is roughly 5–10× source size; at
  ~100 GB/s aggregate memory bandwidth that is several hundred ms of pure
  memory traffic *before* semantics.
- Haste's 6M LOC/s on Dardel ⇒ 100M LOC ≈ 17 s at that rate; a simpler
  language on 64–128 modern cores at 30–100M LOC/s ⇒ 1–3 s.
- **Conclusion**: cold <100 ms is not possible on one machine; cold
  1–3 s is plausible and world-class; incremental/no-op ms is achievable.

## 2. Runtime and memory

### 2.1 New languages reach C/Rust parity with LLVM

Blood benchmark highlights (https://github.com/anomalyco/blood-benchmarks):

- `clbg-kernels` (5-kernel geomean): **0.98× vs clang -O3** (within 2%).
- `image` (4K PNG decode): 3.24× faster than libpng; `zlib` decompress:
  1.27× faster than libdeflate (scope caveats: custom implementations).
- `json` twitter DOM: 1.03× vs yyjson; stdlib wins up to 1.43× vs C/C++
  with ThinLTO.
- Honest losses: spectral-norm 0.83×, nbody 0.93×, lz4 0.94–0.96×,
  typed-json extract 0.72× vs yyjson.

Implication: parity with C/Rust is achievable via LLVM -O3 + good stdlib +
static dispatch; wins come from **doing less work** (custom allocators,
zero-RC strings/buffers, contract facts, whole-program optimization) and
from **data layout**, not from beating LLVM's instruction selection.

### 2.2 PGO/BOLT is the main remaining lever

- rust-analyzer ships PGO: **15–20%** speedup.
- `cargo-pgo`: BOLT adds ~2–5% on rustc; BOLT on top of GCC+Clang PGO gave
  **+15.0%** on Clang full build; BOLT paper: +7.45% on GCC+PGO.
- 2025 binary-FDO study: Rust averages **up to 15.3%** on x86-64 from the
  best binary feedback optimization; real-world workloads ~2–10%.
- AutoFDO/sampling PGO is cheaper to adopt operationally than
  instrumentation PGO (needs profile data from representative workloads).

Implication: release profile defaults should include **LTO + PGO + BOLT**
(possibly AutoFDO as a lower-friction path), with reproducible profile
recipes stored alongside benchmarks.

### 2.3 Memory

- Rust startup allocates ~7 times (~2.6 KB heap) vs C's 1 allocation
  (~1 KB) for hello; Rust peak RSS often higher on simple workloads.
- c-and-rust microbenchmarks: C often lower RSS; Rust sometimes lower peak
  on numeric workloads; Rust usually comparable runtime, sometimes faster.
- Blood's memory design choices that help: **zero-RC 24-byte `str`/`buf`
  headers**, **inline small-string ≤23 bytes** (no heap), explicit
  `.clone()`, linear types for `Fd`/`Task`/`Shared`/`Channel`/`KvDb`.

Implication: winning memory requires **designing the representation** —
arenas/regions, inline small strings, compact enums/niche packing, no RC,
bounded monomorphization/shareable generics, allocator control — plus
gating peak RSS and total allocation bytes vs Rust.

## 3. Binary size

Published hello-world sizes (multiple sources):

| Implementation | Size |
|---|---|
| Assembly (x86-64) | ~2–8 KiB |
| Zig `ReleaseSmall` static | ~9–10 KiB |
| C dynamic (glibc) | ~16 KiB |
| C static (musl) | ~96 KiB |
| Rust stripped, panic=abort+LTO | ~240–340 KiB |
| Go static | ~1.5–2.2 MiB |
| Python/Node/JVM | MB–GB |

- Blood claims Wasm module **25–27% smaller than Rust after gzip**.
- To be *smallest generated binary*, the size profile must be
  **freestanding** (direct ELF, raw syscalls, no libc/CRT, no `.eh_frame`,
  no RTTI, dead stripping, string merging, compact layouts, `-Os`-class
  size pass). Hand-written asm will always tie/beat hello; the goal is to
  dominate generated binaries from a high-level safe language.

## 4. Safety / verification state of the art

- **Blood**: single-writer/many-reader ownership with **origin tracking and
  no lifetime parameters**; linear types for resources; `needs { Service }`
  effects with compile-time `provide` replacement; refinement types
  (`type Month = u8 where 1 <= self <= 12`); property-based tests with
  shrinking; finite-state model checking library (`verify`); known
  ownership-checker gaps disclosed in SECURITY.md.
- **Lore (in this repository)**: spec-first development with normative
  diagnostics (`E####`, `R####`, `W####`) and budgets; verified bytecode
  IR with verifier around every optimizer pass; independent Python
  reference interpreter for differential testing; traps instead of UB;
  proof-gated `unchecked` with waiver audit (`lore audit`); contract
  verifier with SMT solver, obligations, waivers, proof cache; self-hosting
  subset compiler with stage0→stage1→stage2 fixpoint; content-addressed
  cache; fuzz/property/mutation/sanitizer/TSan/security/debug gates;
  `make gate` mirroring CI.
- **CompCert / Lean / translation validation**: proven compilers are
  expensive (CompCert) but translation validation of optimizer passes and
  a small trusted core are practical; Lore's `verification/lean/` and
  `lean-check` target show the path for proofs of core safety.

Implication: combine Blood's ergonomic safety surface (origins, linear,
effects, refinement) with Lore's verification/measurement discipline. The
"ownership checker with no lifetime parameters" is the right simplification
for compile speed and UX; the safety gap must be closed by a stronger
checker plus `unchecked` proof obligations.

## 5. Competitor summary (who to beat, on what)

| Project | Strength | Weakness we exploit |
|---|---|---|
| **Rust** | ecosystem, maturity, LLVM -O3, borrow checker | slow compiles (macros, trait solver, LLVM), larger binaries, no built-in structured concurrency/tasks, RC/allocator overhead |
| **Blood** | incremental check/test, no-lifetime ownership, effects, refinement, batteries-included, self-hosting, Wasm | LLVM dev-build trap (9.5 s vs Cargo 743 ms at 1M LOC), cold release slower, known ownership gaps, pre-alpha |
| **Zig** | tiny static binaries, fast builds, C interop | no query-based incremental engine, no safety/ownership model, no refinement/contracts |
| **Go** | fast builds, GC simplicity | GC, runtime, no zero-cost abstractions, 1.6 MB binaries |
| **Haste (research)** | proven query-based parallel incremental frontend | frontend only; no backend/runtime/ecosystem |
| **TPDE/copy-and-patch (research)** | proven fast baseline codegen | not full languages |
| **Lore (this repo)** | spec/verification/gates, multiple backends, bootstrap | simplified borrow model, no origin inference/linear/effects, smaller scale |

## 6. Key sources

- Haste thesis: https://www.diva-portal.org/smash/get/diva2:1783240/FULLTEXT01.pdf
- Blood: https://github.com/anomalyco/blood , https://blood-lang.org/
- Blood benchmarks: https://github.com/anomalyco/blood-benchmarks
- Salsa: https://github.com/salsa-rs/salsa ,
  rustc incremental guide: https://rustc-dev-guide.rust-lang.org/queries/incremental-compilation-in-detail.html
- Copy-and-patch: https://arxiv.org/html/2011.13127v3
- TPDE: https://arxiv.org/html/2505.22610v1 , https://github.com/tpde2/tpde
- Cranelift: https://cranelift.dev/
- mold: https://dl.acm.org/doi/10.1145/3845814.3850064 ,
  https://github.com/rui314/mold
- wild: https://github.com/davidlattimore/wild
- rustc PGO/BOLT: https://rustc-dev-guide.rust-lang.org/building/optimized-build.html
- cargo-pgo: https://kobzol.github.io/rust/cargo/2023/07/28/rust-cargo-pgo.html
- Binary FDO study (2025): https://csslab-ustc.github.io/publications/2025/binary-opt.pdf
- Hello sizes: https://github.com/MichalStrehovsky/sizegame ,
  https://github.com/dtinth/hello-world-sizes ,
  https://drewdevault.com/blog/Slow
- Rust vs C memory: https://mihai.page/c-rust-1
- Programming-language benchmarks: https://programming-language-benchmarks.vercel.app/c-vs-rust
