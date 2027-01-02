# Strict Engineering Policy

This policy is mandatory for every compiler, backend, runtime, stdlib, tooling,
test, and documentation change in Lore. The goal is a system where no failure
is hidden, no shortcut silently changes semantics, and no unverified claim is
presented as complete.

## Core rules

1. **Fix the root cause.** Never work around a defect with a special case that
   only satisfies a test, a fixture, or one caller. If the abstraction is wrong,
   fix the abstraction and update all callers.
2. **No monkeypatching.** Do not mutate globals, environment variables,
   filesystem state, process state, or another subsystem's internals to bypass
   a contract. Do not patch binaries, generated files, or tests from outside
   the normal build path.
3. **No skipping.** Tests, checks, proof obligations, and feature paths must
   run or fail loudly. Forbidden: `@pytest.mark.skip`, `xfail`, disabled CI
   steps, commented-out assertions, early `return` that bypasses a check,
   `if skip` branches, `todo!`, `unimplemented!`, `panic("not implemented")`,
   `sorry`, `admit`, and unproved `axiom`/oracle shortcuts in proof-critical
   code.
4. **No uncertain code.** If behavior is unknown, ambiguous, or dependent on
   an unverified assumption, fail closed with a registered diagnostic (`E####`)
   or trap (`R####`). Never produce "best effort" output that may be silently
   wrong. Do not guess types, ABIs, layouts, encodings, or semantics.
5. **No dead code.** Remove unused functions, parameters, flags, branches,
   imports, generated files, compatibility shims, and unreachable fallbacks.
   Do not keep speculative APIs "just in case"; add them with a caller and a
   test. Dead code must not survive a change that makes it obsolete.
6. **Reuse before adding.** Search the repository first, including `.agents/
   skills/lore-index` when present, existing IR/backend helpers, diagnostics,
   test harnesses, and Make targets. Extend the shared implementation instead
   of copying it. If two implementations exist, converge them or delete the
   obsolete one.
7. **No silent fallback.** Never swallow an error, ignore an unsupported case,
   or return a default that hides failure. Unsupported features must emit a
   clear diagnostic or a documented trap.
8. **Determinism by construction.** Identical inputs, flags, and environment
   must produce byte-identical outputs. No timestamps, random IDs, unordered
   iteration, absolute paths, or locale-dependent text in generated artifacts
   or diagnostics unless explicitly part of the contract.
9. **No test-only production branches.** Production code must not detect tests,
   fixtures, CI, or specific input values to take a different path. Tests must
   exercise the same code paths as users.
10. **No hardcoded environment assumptions.** Do not embed absolute paths,
    usernames, hostnames, fixed tool locations, or network access in
    production paths. Tools must discover dependencies and fail with an
    actionable diagnostic when unavailable.
11. **Safe code has no UB.** Every defined runtime failure is a registered trap
    (`R####`). `unchecked` and FFI escape hatches require explicit justification,
    a waiver entry where applicable, and audit coverage.
12. **Every optimization needs a receipt.** Do not claim "faster", "smaller",
    or "optimal" without a reproducible benchmark or measurement. Prefer the
    simplest implementation that meets the measured target; remove code that
    does not pay for itself.
13. **Every change ships complete.** A change includes the implementation,
    tests (positive and failure cases), spec/diagnostic updates when behavior
    changes, documentation updates, and a passing gate receipt. No "follow-up
    later" for behavior that is already exposed.
14. **No partial acceptance of unproved output.** In proof-critical paths,
    either produce a machine-checked proof/certificate, translation-validation
    certificate, or a clearly labeled failure. Do not silently accept a model
    proof as proof of an implementation.

## Prohibited patterns checklist

Reviewers and agents must reject a patch containing any of the following unless
it is an explicitly tracked task with a removal criterion in `task.md`:

- a hardcoded return value or special-case branch that exists only to pass a test;
- skipped, deleted, or weakened tests/checks/proofs;
- `TODO`, `FIXME`, `XXX`, placeholder implementation, or empty function body
  in production code;
- swallowed error, ignored return value, broad catch-all, or fallback default
  that masks failure;
- duplicate helper/implementation that already exists elsewhere;
- unused symbol, flag, branch, file, or dependency;
- magic number without a named constant/specification reference;
- implicit conversion, unchecked narrowing cast, raw pointer without audit,
  or `unchecked` without justification;
- nondeterministic ordering, time, path, or hash-map iteration in output;
- environment-specific workaround or "works on my machine" path;
- doc claim that is not backed by a test, receipt, or proof.

## Automated enforcement

Run `make strict-check` (also part of `make gate` and CI). The checker
(`scripts/strict-check.py`) fails on:

- placeholder tokens (`TODO`, `FIXME`, `XXX`, `HACK`, `todo!`, `unimplemented!`)
  in source/tests/scripts;
- Lean proof placeholders (`sorry`, `admit`, `axiom`);
- Python `skip`/`xfail` decorators, calls, exceptions, `unittest.mock`/`mock`
  imports, monkeypatch usage, and `sys.modules` mutation;
- new runtime prerequisite skip branches (tracked legacy counts live in
  `scripts/strict-skip-baseline.json`; new or stale entries fail until the
  baseline is burned down to empty by `task.md` STRICT-14);
- duplicate source files in production code directories;
- README language naming/claim drift (`# Lore`, no `Lang` prose).

The review rejection list, root-cause/evidence rules, and no-uncertain-code /
no-dead-code / reuse requirements remain mandatory even where a static checker
cannot fully decide them; reviewers and agents must apply the checklist below.

## Required evidence for completion

For every task, report:

1. **Exact files changed** and why each change is necessary.
2. **Tests run**, with commands and results, including failure-path tests.
3. **Gate/receipt status** (`make lean-proofs`, `make gate`, benchmark receipt,
   proof check, or targeted suite as appropriate).
4. **Removed code** (dead/duplicate paths) if any.
5. **Remaining scope**, tracked explicitly in `task.md`; never hide it behind a
   passing subset test or vague comment.

## Exception process

There are no silent exceptions. If a temporary limitation is unavoidable:

- record it as an unchecked task in `task.md` with a concrete removal
  criterion;
- make it fail loudly at runtime/compile time with a registered diagnostic;
- add a test that proves the limitation is rejected, not silently accepted;
- never describe the system as complete while the exception exists.

## Review questions

- Does this fix the real cause, or only the symptom?
- Could this code be deleted? Is anything left unused?
- Is there an existing implementation or helper to reuse?
- What happens on malformed/hostile input, unsupported feature, OOM, or tool
  failure? Does it fail loudly and deterministically?
- Is any branch reachable only in tests, or bypassing a check?
- Is the claimed optimization/performance measured?
- Are proof, test, spec, diagnostic, doc, and task status all consistent?
- Does `git diff --check` and the relevant gate pass from a clean tree?
