---
name: lore-strict-engineering
description: Strict implementation and review rules for Lore compiler/backend/runtime changes — no monkeypatching, no skipped tests/features, no uncertain behavior, no dead code, reuse existing machinery, deterministic fail-loud behavior, and evidence-backed completion. Use before editing any Lore source, tests, proofs, docs, or build scripts, and when reviewing patches.
license: MIT
---

# Lore Strict Engineering

Every Lore change must make the system smaller, clearer, more checkable, or
measurably faster — never hide a failure or leave uncertainty in place.

## Non-negotiables

- **Root-cause fixes only.** Do not add a special case for a test, fixture, or
  caller if the abstraction is wrong. Fix the abstraction and update callers.
- **No monkeypatching.** Never mutate unrelated globals/process/env/filesystem
  state or patch generated artifacts/tests to bypass a contract.
- **No skipping.** No `skip`, `xfail`, disabled checks, commented-out
  assertions, early bypass returns, `todo!`, `unimplemented!`, placeholder
  bodies, `sorry`, `admit`, or unproved axioms in proof-critical code. If
  something cannot be implemented now, it must fail loudly with a registered
  diagnostic/trap and be recorded in `task.md`; never silently accept it.
- **No uncertain behavior.** If types, ABI, layout, encoding, or runtime
  behavior is uncertain, stop and make it explicit. Unsupported input fails
  closed with an `E####` diagnostic or `R####` trap. Never emit best-effort or
  guessed output.
- **No dead code.** Delete unused functions, fields, flags, imports, branches,
  compatibility shims, and unreachable fallbacks. No speculative APIs without a
  caller and test. Removing obsolete code is part of the change.
- **Reuse first.** Search existing helpers, diagnostics, layout/ABI code, test
  harnesses, and build targets before adding new ones. Converge duplicate
  implementations or delete the obsolete one.
- **Deterministic by construction.** Identical inputs/flags produce identical
  bytes, diagnostics, and artifacts. No timestamps, absolute paths, random IDs,
  or unordered iteration in output. Cache hits and misses must produce the
  same result.
- **Safe code has no UB.** Runtime failures are registered traps with exact
  diagnostics. `unchecked`/FFI/raw pointers require explicit justification,
  waiver/audit coverage, and tests. No test-only production branches.
- **Optimization needs a receipt.** Do not claim faster/smaller/optimal without
  a reproducible measurement. Choose the simplest implementation meeting the
  target; delete code that does not pay for itself.
- **Complete the surface.** A behavior change lands with implementation, tests
  (success and failure paths), spec/grammar/diagnostic updates, docs, and
  relevant gate receipts. No "follow-up later" for exposed behavior.

## Workflow

1. Read the relevant project skill(s) and `task.md`; check the existing
   implementation and diagnostics before editing.
2. Write down the failure reproduction or invariant first; add a failing test
   when fixing a bug.
3. Implement the smallest general solution in the shared layer; remove dead
   and duplicate code as you go.
4. Run targeted tests, then the relevant gate (`make lean-proofs`, `make
   spec-check`, `make gate`, or the specific harness). Report exact commands and
   results.
5. Update `task.md` and docs for any remaining limitation; never mark complete
   if a skipped/uncertain/dead path remains.

## Review rejection list

Reject patches with any of these unless explicitly tracked with a removal
criterion in `task.md`:

- hardcoded result or special-case branch only for a test/fixture;
- disabled/weakened tests, checks, CI steps, or proofs;
- `TODO`/`FIXME`/stub/empty implementation in production;
- swallowed error, ignored return, catch-all fallback masking failure;
- duplicate helper that already exists;
- unused symbol/flag/branch/file/dependency;
- magic number without spec/named constant;
- implicit cast, unchecked narrowing, raw pointer or `unchecked` without audit;
- nondeterministic ordering/time/path/hash iteration in output;
- environment-specific workaround or absolute path in production;
- unverified documentation/perf/safety claim.

## Evidence checklist

- [ ] Root cause fixed; regression/failure test added.
- [ ] No forbidden pattern from this skill or `docs/strict-engineering.md`.
- [ ] Existing helpers reused; dead/duplicate code removed.
- [ ] Failure paths tested and fail loudly with stable code/span.
- [ ] Determinism verified where output/artifacts are affected.
- [ ] Relevant gate receipts captured (exact command + result).
- [ ] Spec/docs/`task.md` updated; remaining scope explicit.
- [ ] `git diff --check` clean.
