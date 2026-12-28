# Project Plan — A Fast, Safe Systems Language (working name: *Lang*)

This directory is the design and execution plan for a new systems programming
language built around four aggressive goals:

1. **Compile-time**: 100M lines of code checked cold in seconds, edited
   incrementally in milliseconds.
2. **Runtime**: at or faster than Rust on a fixed production benchmark suite.
3. **Memory**: at or below Rust's peak RSS and total allocated bytes on that
   suite.
4. **Binary size**: the smallest generated binaries, via a freestanding
   direct-ELF profile (hello ≤ 4 KiB), while staying memory-safe like Rust
   (no GC, no UB in safe code, data-race free).

The plan is research-backed, honest about physical limits, and gated on
measured results — never on adjectives. Every claim in the README and docs
must trace to a committed receipt in `benchmarks/`.

## Documents

| File | Contents |
|---|---|
| [`01-research.md`](01-research.md) | State-of-the-art findings with numbers and sources; competitor analysis (Blood, Haste, TPDE, copy-and-patch, mold/wild, PGO/BOLT, Rust, Zig, Lore). |
| [`02-targets.md`](02-targets.md) | Definitions of "fast", "smallest", "safest"; physics floors; the measurable targets and pass/fail gates. |
| [`03-language.md`](03-language.md) | Language surface, ownership/origins model, linear types, effects, refinement types, contracts, concurrency, stdlib, budgets. |
| [`04-compiler.md`](04-compiler.md) | Query-based store-backed parallel incremental compiler; data model, invalidation rules, scheduler, caching, IR, scaling plan. |
| [`05-backends.md`](05-backends.md) | Fast baseline backend (TPDE-style/copy-and-patch), LLVM release backend with PGO/BOLT, freestanding size profile, linker strategy, targets. |
| [`06-safety.md`](06-safety.md) | Memory-safety contract, verification stack (SMT, reference oracle, Lean), `unchecked` waivers, trusted computing base, test matrix. |
| [`07-benchmarks.md`](07-benchmarks.md) | 100M-LOC synthetic corpus, production runtime/memory/size corpus, methodology, harness, CI gates, publishing losses. |
| [`08-roadmap.md`](08-roadmap.md) | Phased execution plan with deliverables, durations, exit gates, and staffing assumptions. |
| [`09-risks.md`](09-risks.md) | Risks and mitigations, conflicts between goals, explicit non-promises, open decisions. |

## Implementation

[`README.md`](../README.md) documents the implemented compiler and tooling at
the repository root: spec/budget/diagnostic/feature files, grammar draft,
deterministic scale-corpus generator, benchmark receipt harness, query-engine
prototype with unit tests, spec-check validator, and `make gate`.

## One-page summary

**The three bets that make the extreme goals possible:**

1. **Query-based, store-backed, parallel incremental compiler** (proven by
   Haste: 2.5M LOC Go frontend in <1 s, 6M LOC/s on a supercomputer,
   sub-millisecond trivial incremental edits; and by Blood: ~0.2 s to
   re-check a one-line edit in a 3.6M-LOC self-hosting compiler).
2. **Fast baseline codegen for dev builds, LLVM+PGO+BOLT only for release**
   (TPDE: 8–24× faster than LLVM -O0 with ±9% runtime and <8k LOC;
   copy-and-patch: 100–1000× faster than LLVM; Blood's own loss at 1M LOC
   dev-build — 9.48 s vs cargo 743 ms — is precisely the LLVM-in-dev-build
   trap to avoid).
3. **Memory model designed to beat Rust on memory and match/beat it on
   speed**: no GC/RC, origin-inferred borrows without lifetime annotations,
   linear types, arenas/regions, compact layout (inline small strings,
   niche enums), contract/refinement facts feeding the optimizer, and a
   built-in structured-concurrency runtime.

**The honest limits (documented, not hidden):**

- Cold-compiling 100M LOC in *milliseconds* is physically impossible
  (3 GB of source + tens of GB of AST traffic against 50–100 GB/s memory
  bandwidth puts a cold check floor at hundreds of ms). The plan targets
  **cold check 1–3 s on 64–128 cores**, **incremental check 10–100 ms**,
  **no-op/cache-hit 1–10 ms**, **incremental dev build 100–500 ms**.
- "Fastest in every benchmark" and "smallest in every app" are scoreboard
  outcomes, not theorems. The plan targets **≤ Rust on ≥95% of the fixed
  suite and never >1.05×**, **memory ≤ 0.9× Rust**, **hello ≤ 4 KiB and
  binary ≤ Zig/C on the size suite**, and **publishes every loss**.

**What we will not compromise:**

- No undefined behavior in safe code; every defined runtime failure is a
  trapped `R####` code.
- No GC, no hidden RC, no hidden allocations/copies/boxing in safe code.
- `unchecked` is proof-gated and audited; every waiver is recorded.
- No feature ships without spec text, grammar rule, conformance tests, and
  a diagnostic code; budgets are enforced in CI.
- No performance/size claim without a committed, reproducible receipt.
- One command (`make gate`) is the definition of done and includes runtime,
  memory, size, and compile-time gates.

**First 90 days (see `08-roadmap.md`):**

- Weeks 0–2: corpora, baselines, harness, `make gate`, spec/budgets skeleton.
- Weeks 2–6: query engine + store + work-stealing scheduler + minimal
  lexer/parser/typechecker on the 1M/10M-LOC synthetic corpus.
- Weeks 6–12: ownership (origins), linear types, traps, contracts, and the
  fast baseline backend; first end-to-end 100M-LOC scale numbers.
