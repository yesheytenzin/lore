# 13 — Contracts, Refinement Types, and Verification

Normative keywords follow RFC 2119. This file defines contracts, refinement
types, proof obligations, the solver interface, waivers, proof caching, and
`lang verify`. These mechanisms support `plan/06-safety.md` §4–5 and
`plan/03-language.md` §4. Reservations for new diagnostic codes remain
governed by `diagnostics.md`.

## §13.1 Contract syntax and placement

- Declaration clauses per grammar (`grammar.ebnf` `contract`):
  `requires expr`, `ensures expr`, `invariant expr`, `decreases expr` attached
  after the parameter list/return type (and `needs`) of a function.
- `requires` (precondition) MUST hold on entry; `ensures` (postcondition)
  MUST hold on every normal return, with `result` bound to the returned
  value. `invariant` on a type/loop states a property preserved across
  operations/iterations; `decreases` supplies a well-founded measure
  (non-negative integer/ordinal expression strictly decreasing each loop
  iteration or recursive call).
- Loop contracts attach to `while`/`for`/`loop` statements (grammar
  extension planned with the feature) using the same clause keywords.
- Contract expressions MUST be pure expressions following `§04.10` (no
  mutation, no side-effecting calls, no `unchecked` blocks); they may refer
  to parameters, `result`, immutable globals/constants, and prior bindings as
  specified per clause. Unknown names are `E0100`; ill-typed conditions are
  `E0200`.
- A function may have multiple `requires`/`ensures` clauses; their
  conjunction is the contract. Clauses have source spans and participate in
  the interface hash only via a normalized contract summary (`§12.7`,
  `plan/04-compiler.md` §3.3) so body edits do not invalidate callers.
- Recursive functions with `decreases` must have the measure checked on every
  recursive call; missing/provably non-decreasing measure is a verification
  diagnostic (reserved code; register with feature). Currently the measure is
  typechecked and checked non-negative at runtime on entry; strict
  call-to-call decrease checking remains planned. Termination is not inferred
  without `decreases` (loops/recursion may run forever unless a contract
  requires termination).

## §13.2 Semantics: runtime checks vs static proof

- `requires` checks execute on function entry and `ensures` on every return
  path (including explicit returns, implicit fallthrough, and `?`/error
  returns), in every execution engine. Function-level `invariant` is checked
  on entry and on every return; function-level `decreases` is typechecked as
  an integer expression and runtime-checked as non-negative on entry. Loop
  `invariant`/`decreases` remain planned with the loop-contract grammar
  extension.
- Contract expressions are typechecked in function scope by the semantic
  checker: `requires`/`invariant`/`ensures` must be `bool`, `decreases` must
  be an integer expression, parameters and constants/globals are visible, and
  `result` is bound only inside `ensures` (using it elsewhere is `E0100`).
  Invalid contract types are `E0200`. Assignment, `?`, and block expressions
  are rejected as impure (`E0200`); static purity classification of function
  calls is not yet enforced.
- Contract failure at runtime is the registered trap `R0004`
  `contract_violation` (exit `101`) with the clause keyword/span and function
  context. VM reports the clause location and function; native backends emit
  the deterministic `lang: runtime error [R0004]: contract violation`
  diagnostic. All engines lower the check to a single IR contract-check
  operation so direct x86-64, ARM64, fast and LLVM inherit identical
  semantics. Release builds currently retain runtime checks (proof-driven
  check elision and `verified` module enforcement remain `§13.8`/`#69`).
- Contract facts feed the optimizer: ranges, non-null, alignment, no-alias,
  length relations, and monotonic measures may justify elision of bounds/
  overflow checks and IR metadata (`§04.3`, `§12.3`). Any elision requires a
  proof recorded with the obligation ID; unproved facts MUST NOT be assumed.
- A contract clause must be sound under all inputs satisfying `requires`;
  contracts are trusted as user assumptions by callers (callers must
  discharge callee `requires` or keep a runtime check when calling). The
  verifier checks that a caller can prove the callee's precondition when the
  caller is in a verified module, otherwise inserts a runtime check.
- Provision for tests: `provide` can mark deterministic services available
  to a function/test body (`§06.13`); contract failures are testable with
  `// expect-trap: R0004`.

## §13.3 Refinement types

- Syntax: `type Name = Base where predicate;` where `Base` is a concrete
  numeric/bool/index-like type (or alias thereof) and `predicate` is a pure
  expression binding `self` (e.g. `type Month = u8 where 1 <= self <= 12`).
- Construction of a refined type (literal, `as`, conversion, function
  return, field assignment, deserialization boundary) MUST check the
  predicate: statically proved by the solver/optimizer when possible,
  otherwise a runtime check that traps (reserved refinement-violation trap,
  same contract-violation family) or returns an explicit checked-result
  helper. Implicit coercion from `Base` to refined `Name` is checked, never
  silently assumed.
- Refined values carry their predicate facts to uses: within scope, a value
  of `Month` may be treated as range `1..=12` for bounds/overflow elision and
  for SMT. Conversely, arithmetic producing a `Base` requires re-checking to
  produce the refined type.
- Predicates are local predicate-level refinements (no general dependent
  types, no quantifiers initially); unsupported predicate forms are rejected
  with a clear diagnostic (reserved code). Predicate evaluation MUST be pure
  and total within its domain; division by zero/overflow in a predicate is a
  verification error, not runtime UB.
- Refinement type identity: the name is distinct from `Base` for type
  checking at boundaries (no implicit widening without an explicit `as`
  checked against the predicate); representation layout is that of `Base`.

## §13.4 Obligations and stable IDs

- Every proof/check obligation gets a stable ID derived deterministically
  from its origin: item identity (`DefId` stable hash), clause kind
  (`requires`/`ensures`/`invariant`/`decreases`/refinement/bounds/overflow/
  cast/`unchecked` precondition), source span offset, and instantiation
  context (generic type args canonicalized). IDs MUST be stable across
  unrelated edits and body formatting changes, and unique within a build;
  collisions are resolved deterministically (e.g., by ordinal in source
  order) and tested.
- Obligation records include: ID, kind, source span, normalized expression/
  formula, assumptions (in-scope facts/refinements/contracts), expected
  status, and links to the consuming check/elision.
- Statuses: `proved` (discharged statically), `runtime-checked` (kept as
  runtime check, valid in non-verified modules), `unproved` (failed proof and
  not runtime-checked or disallowed by module policy), `waived` (explicit
  accepted waiver with justification). Every status is reported by
  `lang verify --list`/JSON (`§13.8`, `08-errors.md` §08.4 schema v1).
- Obligations are generated for: each function `requires` (assumed at entry),
  each `ensures` (checked at exits), loop `invariant`/`decreases`, refinement
  construction/boundaries, `unchecked` preconditions/invariants, and
  optimizer check-elision sites (bounds/overflow/casts). Memoization key is
  obligation ID + solver/version + relevant assumption hash.

## §13.5 Solver

- The default static prover is Z3 (SMT-LIB2-compatible interface) over
  decidable fragments: linear arithmetic, booleans, bit-vectors (bounded
  widths), simple arrays/records as needed for local predicates. Other
  solvers may be plugged behind the same obligation interface if they emit
  compatible results and are versioned in the proof cache key.
- Solver interactions are bounded: per-obligation timeout, per-run total
  budget, and bounded expression sizes before sending. Timeout/unknown
  yields `runtime-checked`/`unproved` per policy, NEVER an unsound proof and
  never an unbounded hang. Budget exceedance is deterministic and reported.
- The solver is an optimization/verification aid, not part of runtime
  semantics. If Z3 is unavailable (offline/toolchain-minimal environments),
  `verify` reports obligations as `runtime-checked`/`unproved` according to
  policy; it does not crash (missing solver is an explicit status/tool
  diagnostic, exit `1` if `verified` policy requires proof).
- Soundness: assumptions MUST be exactly the obligations proved/assumed by
  the pipeline; no unstated axioms. Solver model/unsat cores may be logged
  for debug (`--verify-explain` planned) but only stable status/ID is
  normative. Generated formulas are canonicalized for cache determinism.
- Future formal proof (Lean/Coq) of the core calculus and verifier is a
  separate trusted-core milestone (`plan/06-safety.md` §7); SMT proofs never
  substitute for core safety.

## §13.6 Waivers and `unchecked`

- Waivers live in a project-controlled registry `build/verify/waivers.json`
  (generated/updated by tooling, human-reviewable) plus source-level
  `// invariant: ...` annotations and `requires` on `unchecked` blocks
  (`§07.10`).
- A waiver entry MUST include: obligation/`unchecked` site ID, file/span,
  reason string, justification (discharged precondition, tested invariant
  reference/test name, or explicit policy waiver), author/change reference
  when tooling supports it, and expiry/review metadata if policy requires.
- `lang audit` lists every `unchecked` block and waiver, fails (exit `1`) on
  missing justifications, and reports diffs in waiver count. The
  `allow_unproved_unchecked` policy setting is off by default; enabling it
  requires explicit project config and is reported in JSON output as
  non-default.
- Waiving a check-elision site must be impossible (optimizer only elides on
  proof); waivers apply to `unchecked` preconditions/invariants and to
  unproved contracts only under documented policy. Removing/renaming a waived
  site causes stale-waiver diagnostics (reserved) so registries do not rot.
- Stdlib rule: no `unchecked` without a tested invariant; audits and waiver
  counts are published in CI (`plan/06-safety.md` §4).

## §13.7 Proof cache

- Proof results are cached keyed by obligation ID, canonical formula hash,
  assumption set hash, solver name/version/options, and relevant compiler/
  refinement semantics version. Cache entries record status, solver time,
  and (optionally) proof/model digest.
- Cache is content-addressed and deterministic: cache miss recomputation
  yields identical status and is verified in tests; stale entries with
  mismatched key versions are ignored. Cache storage may use the project
  store or a separate verify cache path with byte budget/LRU rules
  (`§12.7`).
- Invalidation: changing a contract/refinement/type/layout or assumptions
  changes the formula/assumption hash, invalidating affected entries only;
  body edits not affecting formulas keep proofs (early cutoff analogy).
- Cache is an optimization only: `lang verify --no-cache` MUST produce the
  same statuses/exit code (modulo solver timing fields). Proof cache does not
  affect runtime code generation except through recorded elision facts,
  which are re-derived deterministically from proofs.

## §13.8 `lang verify` behavior

- `lang verify [paths]` checks the project (or single file) through semantic
  analysis and generates/discharges obligations; it stops before codegen
  (`plan/03-language.md` §4). Flags include `--list`, `--json` (schema v1),
  `--verified-modules <pattern>` policy, solver budget/timeout overrides, and
  `--no-cache` (exact flag set frozen in `tooling.md` §17.2–17.3).
- Module policy: modules marked verified (policy/config) MUST have zero
  `unproved` obligations; any unproved obligation fails verification with
  exit `1` and a diagnostic referencing the obligation ID and source span.
  Non-verified modules report `runtime-checked` as success (exit `0`) unless
  `--strict`/policy requires proof; `unproved` when a check is elided without
  proof is always an error (compiler bug or policy violation).
- Output: human report on stderr, structured JSON on stdout when `--json`;
  `--list` shows obligation ID, kind, status, span, solver time; reports order
  deterministically by file/span/ID (`§08.5`). Exit codes follow `§08.2`
  (`0` all required discharged, `1` failure/unproved in verified module,
  `2` usage).
- `lang verify` MUST NOT mutate source files; waiver registry updates are via
  explicit tooling commands/flags, and `audit` reports are read-only. Rust-
  style "trusted but unverified" is not silently allowed: results are always
  explicit in reports.
- Integration: `make gate` includes verify/audit for the repo/stdlib and
  contract/refinement conformance tests (`plan/06-safety.md` §8). Contract
  and refinement features are added to `features.toml` in lockstep with
  grammar productions and diagnostics; until then, syntax in this file is
  normative design intent and codes mentioned as reserved must be registered
  with tests before emission.
