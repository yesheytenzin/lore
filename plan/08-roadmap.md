# 08 — Roadmap and Execution Plan

Durations assume a small senior team (2–4 compiler engineers) or one
high-output engineer with agents; phases overlap where marked. Durations
are weeks from start. Exit gates are objective and must be demonstrable on
the committed corpus; no phase is "done" without `make gate`.

## Phase 0 — Foundations, baseline, and gates (weeks 0–3)

**Deliverables**
- Spec skeleton (`spec/`), grammar draft, feature matrix, diagnostic
  registry, `budgets.toml` (Lore structure as base template).
- Benchmark corpora: 100M-LOC generator (`benchmarks/scale/gen.py`),
  runtime/memory/size suite implementations in C/Rust/Zig/Go (+Blood if
  installed), baseline receipts on pinned host with methodology doc.
- Harness: `bbench`-style runner (ABBA, parity check, receipts JSON),
  report generation, gate scripts, top-level `make gate`.
- Reference interpreter skeleton (Python) and conformance harness with
  self-describing directives (`// expect`, `// expect-error`, traps).
- Repo layout, build system, CI skeleton, contribution/design-review docs,
  agent instructions and repo index.

**Exit gate**
- `make bench-*` and `make gate` run mechanically on the empty language;
  baselines committed with receipts; methodology validated by an A/A
  control; `spec-check` validates budgets/tests/features lockstep.

## Phase 1 — Query engine + minimal end-to-end language (weeks 2–8)

**Deliverables**
- Query engine: persistent store, content-addressed keys, red-green
  invalidation, early cutoff, revision history, concurrent cycle
  detection, work-stealing scheduler, cancel/priority, bounded cache,
  crash-safe codecs; property/differential tests vs single-threaded
  reference.
- Frontend: SIMD lexer, arena recursive-descent parser, resolution with
  public interfaces + hashes, item maps, per-item typechecker for core
  types (scalars, str, structs, enums/match, arrays, generics, functions,
  modules/imports, pub).
- Minimal IR + verifier + bytecode VM (`lang run`) + Python reference
  interpreter; conformance + differential runner wired into `make gate`.
- CLI: `check`, `run`, `build` (placeholder), `version`, `--json`.

**Exit gate**
- hello `check` ≤ 1 ms; 1M-LOC synthetic incremental body-edit `check`
  ≤ 20 ms; no-op ≤ 5 ms; 16-core scaling ≥ 10× on cold check.
- Differential VM/ref parity green on core conformance suite; store hit
  vs clean build byte-identical.

## Phase 2 — Ownership, safety core, diagnostics (weeks 6–16)

**Deliverables**
- Origin-inferred borrow checking (no lifetime syntax): views, origins,
  last-use liveness, move checking, definite initialization, return/escape
  rules, dual-span diagnostics with fix suggestions.
- Linear types + `defer`/`errdefer`; deterministic `drop`; trap system with
  registered `R####` codes and frames across VM/ref/native.
- `Option`/`Result`/`?` error handling; contracts runtime checks; effect
  (`needs`/`provide`) syntax and checking; refinement-type predicates
  (runtime checks first, SMT later).
- Diagnostics: stable codes, spans, JSON schema v1; error-message golden
  tests; spec-check coverage of every code/feature/grammar row.
- Concurrency types: `Send`/`Share` checking, channels/mutex/atomics/scopes
  in typechecker + VM; TSan suite scaffold.

**Exit gate**
- Safety test matrix part 1 (moves/views/linear/drops/traps) green;
  ASan/UBSan + property tests clean; no safe-code UB in corpus; `verify
  --list` reports obligations; diagnostics goldens reviewed.

## Phase 3 — Fast baseline backend + size profile (weeks 12–22)

**Deliverables**
- Backend spikes first (week 12–14 per `05-backends.md`): TPDE integration
  via C ABI, copy-and-patch prototype, freestanding ELF emitter hello,
  wild/mold link benchmarks.
- Chosen fast baseline backend: x86-64 + ARM64, single-pass SSA→machine
  code, in-process ELF64 objects, line tables, deterministic output,
  cross-target `--emit=obj|asm`.
- IR optimizer (release only, verified around passes): const prop/fold,
  DCE, inlining, copy/scalar replacement, proof-backed bounds/overflow
  elision, static devirtualization.
- Native runtime `librt` (alloc/strings/buffers/traps/frames/atomics/
  threads/channels/tasks), ABI versioned, shared by backends.
- Size profile: freestanding ELF, raw syscalls, no libc/CRT/unwind/RTTI,
  section GC/ICF, string merge, compact layout, hello ≤ 4 KiB.
- `lang build` dev profile default (baseline backend); parity gates
  VM/ref/native(C)/native(baseline); `lang test --native`.

**Exit gate**
- hello dev build ≤ 30 ms; 1M-LOC dev build incremental ≤ 100 ms;
  hello size ≤ 4 KiB; binary-size suite meets targets; differential
  parity across all engines; deterministic objects verified.

## Phase 4 — Scale to 100M LOC (weeks 18–30)

**Deliverables**
- Parallel frontend tuning: SIMD lexer multithreaded, per-item check
  parallelism, sharded interning, memory-aware scheduler, arena lifecycle
  free-on-emit, precompiled stdlib + runtime headers, multi-module parallel
  emit; incremental build of one changed module + fast link (wild/mold).
- Store scale: compaction/eviction, large-store benchmark (100M-LOC store
  size/RSS), crash/torn-write recovery, concurrent readers, cache-budget
  tests, corruption handling.
- Test selection reachability graph at scale; `lang test` skip-unchanged
  measured.
- Corpus: 10M and 100M scenarios runnable in CI/nightly on ≥64-core box.

**Exit gate (100M LOC targets)**
- cold `check`: 1–3 s on 64–128 cores; incremental body-edit `check`:
  10–100 ms; sig-edit: ≤ 500 ms; no-op: 1–10 ms; cold dev build: 2–10 s;
  incremental dev build: 100–500 ms; test selection ≤ 200 ms; ≥ 40×
  scaling 1→64 cores; peak compiler RSS bounded and recorded.

## Phase 5 — Release performance & memory dominance (weeks 24–40)

**Deliverables**
- LLVM release backend (direct IR or vetted C path): contract/refinement
  metadata, LTO, PGO/AutoFDO, BOLT recipes, reproducible profiles;
  release cache keys.
- Layout engine: niche enums, field reorder, SoA transforms, inline small
  strings, zero-RC buffers; arena/region allocators syntax + runtime;
  allocator tuning; startup allocation minimization.
- Structured concurrency runtime: work-stealing M:N tasks, timers,
  cancellation, lock-free bounded channels with futex waits, scoped
  threads; `sync`/`tasks` stdlib; TSan suite.
- Stdlib performance pass: json, compress (deflate/zstd), regex, hash
  (BLAKE3/SHA-256), csv/toml, collections; arena-backed APIs; doc
  examples.
- Benchmark-driven optimization loop with PMU counters; publish
  receipts + honest losses; waiver process for any >1.00× benchmarks.

**Exit gate**
- Runtime ≤ 1.05× Rust on every suite benchmark; geomean ≤ 0.95×; losses
  ≤ 10% and published; memory RSS ≤ 0.90× Rust geomean, never >1.05×;
  instruction/cycle PMU data recorded; release binaries reproducible.

## Phase 6 — Tooling, ecosystem, verification hardening (weeks 30–52, ongoing)

**Deliverables**
- Toolchain on the query engine: `fmt` (comment-preserving, idempotent,
  width config), `lint` (structured fixes), `fix` codemods, `doc` +
  doc-tests, `lsp` (diagnostics/hover/def/completion/symbols/format/code
  actions/UTF-16), `bench`, `audit`, package manager (`add/remove/update/
  tree/fetch/vendor`, lockfile, offline, vendor hash checks, signed
  registry protocol, no build scripts).
- Verification: Z3 contract solver path (obligations, waivers, cache,
  reports), refinement predicates with SMT, model-checking library,
  property-test runner with shrinking; later Lean proofs of core type/move/
  origin soundness and verifier properties.
- Self-hosting: write the compiler in the language itself (subset first:
  lexer/parser/checker/C-or-native emitter), pinned stage0 host compiler,
  stage1/stage2/stage3 fixpoint equality (Lore bootstrap lane as template).
- Compatibility/migration: stability tiers, deprecation cycle (`W0200`),
  migration diagnostics, compatibility corpus, `fix` rules, versioning.
- Security/release: CVE process, reproducible source tarballs, SBOM,
  provenance, signing/verification scripts, supported platform matrix,
  docs site, onboarding walkthrough, agent evaluation harness.

**Exit gate**
- `make gate` includes all tools, docs, LSP, packages, verification,
  compatibility, release, and benchmark gates; self-host fixpoint
  byte-identical; TCB doc and proofs audit; published scoreboard with
  receipts for all four goals.

## Cross-cutting workstreams (continuous)

- **Spec/grammar/features/diagnostics lockstep**: every change updates
  all four; spec-check fails otherwise.
- **Budgets**: keyword/grammar/builtin/diagnostic/prelude limits and
  compile/runtime/memory/size budgets versioned; increases require RFC +
  justification.
- **Fuzzing/sanitizers**: run nightly from week 1; corpora grow with the
  language.
- **Determinism**: every phase has golden/determinism tests; cache hit and
  clean build produce identical outputs.
- **Agent ergonomics**: deterministic JSON, stable spans/codes, non-
  mutating check, one-command gates, repo index, onboarding test.
- **Docs**: design docs updated with code; migration notes per milestone;
  changelog.

## Staffing / effort assumptions

- 1 compiler generalist + agents can start Phases 0–1; 2–4 engineers
  needed for Phases 2–5 in parallel (frontend/incremental, backends/size,
  runtime/concurrency, benchmarks/verification).
- Hardware: one pinned benchmark box (≥16 cores for suite; 64–128 cores
  for 100M-LOC gates), plus CI runners.
- External spikes (TPDE, copy-and-patch, mold/wild, BOLT) are 1-week each
  and can run in parallel in Phase 0/3.
