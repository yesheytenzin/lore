# 09 — Risks, Mitigations, Non-Promises, and Open Decisions

## 1. Goal conflicts and how they are resolved

| Conflict | Resolution |
|---|---|
| Compile speed vs runtime speed | Two tiers: fast baseline backend (TPDE-style/copy-and-patch) for dev; LLVM -O3+LTO+PGO+BOLT only for release. Same verified IR, parity-tested. |
| Compile speed vs binary size | `--min-size` is a separate profile using `-Oz`-class size opt + freestanding ELF; dev profile optimizes for compile time, release for speed, size mode for bytes. |
| Rust-level safety vs compile speed | Keep checks local and linear-time: origin-inferred borrows (NLL-style liveness), no trait coherence solver, no blanket impls, no macros, explicit types, static dispatch. No whole-program inference. |
| Whole-program optimization vs incremental builds | Whole-program work is opt-in release-only (`--lto`, `--pgo`); correctness and dev builds never depend on whole-program info; strict module interfaces with body-vs-signature invalidation. |
| Small binaries vs fast release | Size mode trades speed (`-Oz`, code sharing/dictionaries) for bytes; both are gated separately and reported. |

## 2. Risks and mitigations

| Risk | Likelihood / impact | Mitigation |
|---|---|---|
| 100M-LOC cold target misses (1–3 s) | Medium / high | Corpus-driven tuning from Phase 0; parallel query engine proven at 2.5M LOC by Haste; use SIMD lexer, compact arena AST, per-item checking, work-stealing; publish measured scaling curve; target is a gate to iterate on, and even 5–10 s exceeds Rust by ~100×. |
| Incremental invalidation bugs (stale results) | Medium / high | Differential harness: warm/incremental results must equal clean build results on every test; property tests randomly edit files and compare; store entries content-hashed; early cutoff verified by output hash. |
| Fast baseline backend quality/integration (TPDE C++/license, copy-and-patch coverage) | Medium / medium | Phase 3 spikes measure both; fallback: extend existing Lore NIR+direct x86-64/ARM64 emitter; keep LLVM behind feature flag for dev parity tests. |
| LLVM dependency slows/burdens release builds | High / medium | LLVM only for `--release` and `--min-size` (or size backend); dev path needs no LLVM; prebuilt compiler distributions statically link or bundle minimal tools; document toolchain requirements. |
| Runtime cannot beat Rust everywhere | High / inherent | Redefine claim as a gated scoreboard: ≤1.05× any, ≥5% faster geomean, ≤10% losses published. Win via arenas/no-RC, contract facts, PGO/BOLT, stdlib excellence, structured concurrency, smaller binaries/startup. |
| Memory target (≤0.9× RSS) conflicts with safety/ergonomics | Medium / medium | Design representation for it (inline small strings, niche enums, zero-RC buffers, arenas, no monomorphization bloat); gate RSS/alloc bytes; allow documented per-benchmark waivers with issues. |
| Binary size "smallest ever" unattainable vs hand asm/C | High / low (claim) | Frame as "smallest generated binaries from a safe high-level language"; hello ≤4 KiB target; publish comparisons vs asm/Zig/C/Rust/Go; never claim absolute smallest for all programs. |
| Origin-inferred borrow checker subtle soundness gaps | Medium / high | Formalize rules in spec; property tests + small-step interpreter; adversarial test corpus; independent reimplementation/differential (like rustc vs miri); proof-gated unchecked; later Lean proof of core. |
| Compiler bugs / non-total decoders on hostile input | Medium / high | Bounded inputs, total decoders, fuzz corpus, ASan/UBSan, security regression suite, store version checks, forbidden-call scans. |
| Feature creep destroys speed budgets | High / high | Budgets in `spec/budgets.toml` + spec-check; RFC + design review for every feature; benchmark gates on compile/runtime/memory/size; "one canonical spelling". |
| Ecosystem/tooling takes longer than compiler | High / medium | Tools share query engine APIs; stdlib/docs/LSP/packages scheduled early (Phase 6 overlaps), agent ergonomics from day one; asymptotic: language usability needs stdlib + package manager. |
| Team/burnout on extremely ambitious plan | Medium / high | Phase gates allow stopping/limiting scope: even Phases 0–4 yield a fast, safe, incremental systems language; explicit deferred list; reuse Lore's verification/CLI/repo structure instead of rebuilding tooling from scratch. |
| Benchmark methodology disputes (unfair comparisons) | Medium / medium | Publish methodology, code, receipts, A/A controls, PMU data, losses; idiomatic implementations reviewed; opaque inputs; third-party leaderboards as corroboration. |

## 3. Explicit non-promises

- **Not** "100M LOC cold-compiled in milliseconds" — impossible given I/O
  and memory bandwidth. Promised: ms for incremental/no-op; seconds cold.
- **Not** "fastest/ smallest in every possible program/benchmark" —
  promised: wins the defined suite targets and never regresses beyond
  stated tolerances, with published losses.
- **Not** "provably safe compiler on day one" — promised: strong static
  and dynamic safety, proof-gated unsafe, verification stack, and a path
  to formal proofs of the core; no safe-code UB/races in the gated corpus.
- **Not** "zero dependency on C/C++/LLVM toolchains" — dev and size paths
  are self-contained; release optimization uses LLVM/PGO/BOLT initially.
- **Not** "Rust ecosystem compatibility" — C FFI is the interop boundary;
  Rust/other interop beyond C is deferred.

## 4. Open decisions (to resolve by end of Phase 0/1)

1. **Syntax details**: semicolons required vs optional; `fn` keyword vs
   C-style; `let`/declaration forms; error operator (`?`, `??`) canonical
   spelling; `pub` syntax. Decide and freeze in grammar before Phase 1.
2. **Trait/generics depth**: static traits only + associated types, or
   also constrained traits with associated-type bindings (Blood has
   `impl`/`layer`/service traits); decide coherence rules (no blanket
   impls?) explicitly.
3. **Monomorphization strategy**: full specialization vs dictionary
   passing/shared generics in size mode; affects runtime, binary size,
   compile time (cache keys), and code bloat.
4. **Origin model details**: whether views can be stored in fields/
   generic aggregates; fallback lifetime annotation syntax and rules;
   how origins interact with arenas/regions.
5. **Fast baseline backend choice**: TPDE integration (C++) vs in-house C
   implementation vs copy-and-patch stencils — decide after Phase 3
   spikes; licensing (Apache-2.0/LLVM?) and maintenance cost.
6. **Release pipeline**: direct LLVM IR lowering vs C emission; whether
   PGO/BOLT are default-on in released compiler builds; how profiles are
   packaged/reproduced for users.
7. **Store location/format**: project-local `.lang/store` vs global cache;
   format versioning/migration; daemon vs on-demand process model for
   editor integration; concurrency/locking design.
8. **Package/registry model**: manifest keys, lockfile format, dependency
   resolution (path/git/registry), vendoring/offline, signing; whether
   packages are optional for single files (yes).
9. **Standard library scope**: minimal core vs batteries-included; which
   libraries are first-party (json/compress/regex/http/sql/ui) and their
   performance/audit ownership.
10. **Self-hosting scope/timing**: subset compiler fixpoint after 1.0 vs
    earlier; mirrored on Lore's bootstrap lane (lexer/parser/sema/codegen
    subset with pinned stage0).

## 5. Success criteria review

At the end of Phase 4/5 the project is credible if and only if committed
receipts show, on the pinned host:
- 100M LOC cold check 1–3 s, incremental check 10–100 ms, no-op 1–10 ms,
  incremental dev build 100–500 ms;
- runtime ≤ Rust on the suite within stated tolerances with published
  losses;
- memory RSS ≤ 0.9× Rust geomean and never >1.05×;
- hello ≤ 4 KiB and suite binary sizes beating Zig/C on the size suite;
- all safety gates green (no safe-code UB, no data races, every unchecked
  justified) and `make gate` passing from a clean tree.

Anything short of these is reported honestly, with the gap and a plan.
