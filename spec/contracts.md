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
  Function-level `requires`/`ensures`/`invariant`/`decreases` clauses are
  implemented in the parser/checker and all execution engines; loop-level
  clauses remain planned.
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
  typechecked, checked non-negative at runtime on entry, and `lang verify`
  emits a `decreases` obligation that is `proved` when the measure is
  statically non-negative under the entry assumptions, `failed` when known
  negative, and `runtime-checked` otherwise; strict call-to-call decrease
  checking remains planned. Termination is not inferred without `decreases`
  (loops/recursion may run forever unless a contract requires termination).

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
- Implementation status: `lang verify` emits deterministic call-site
  `requires` obligations (`fn.<caller>.call.<callee>.<call_ordinal>.requires.<clause_ordinal>`)
  by substituting actual argument expressions for callee parameters. Callee
  `ensures` clauses are propagated as assumption facts for direct call
  bindings (`let`-style local declaration) and direct call returns, so caller
  postconditions can use the callee result contract. This is a bounded local
  same-module analysis; it does not yet model behavior for calls through
  function values, trait dispatch, externs, or cross-module summaries, and it
  does not analyze callee side effects on caller variables.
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
  types, no quantifiers initially); unsupported or malformed predicate forms
  are rejected with registered diagnostic `E0353` and an `unproved`
  obligation (never silently proved). Predicate evaluation MUST be pure and
  total within its domain; constant division/modulo by zero, constant
  arithmetic overflow at the declared integer width, and out-of-range
  constant shifts in a predicate are
  `E0353` verification errors, not runtime UB. Potential non-constant
  overflow/division-by-zero in a predicate remains `runtime-checked` rather
  than statically assumed total.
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
  status, and links to the consuming check/elision. The production JSON
  record emits `id`, `kind`, `status`, `subject`, `file`, `line`, `column`,
  `message`, normalized `formula`, `solver` method, deterministic `receipt`
  (`solver=verify-v1;method=<method>;verdict=<status>`), and `waiver_reason`.
- Statuses: `proved` (discharged statically), `runtime-checked` (kept as
  runtime check, valid in non-verified modules), `unproved` (failed proof and
  not runtime-checked or disallowed by module policy), `waived` (explicit
  accepted waiver with justification). Every status is reported by
  `lang verify --list`/JSON (`§13.8`, `08-errors.md` §08.4 schema v1).
- Obligations are generated for: each function `requires` (assumed at entry),
  each `ensures` (checked at exits), loop `invariant`/`decreases`, refinement
  construction/boundaries, `unchecked` preconditions/invariants (including
  `unchecked impl` opt-ins), and optimizer check-elision sites
  (bounds/overflow/casts). `unchecked` block obligations have stable IDs
  `fn.<fn>.unchecked.<ordinal>` and report `runtime-checked` when undecided;
  `unchecked impl` obligations have stable IDs
  `impl.<Trait>.<Type>.unchecked.0` and report `proved`/`failed`/`unproved`
  (an undecided or missing impl precondition requires a waiver). Memoization
  key is obligation ID + solver/version + relevant assumption hash.

## §13.5 Solver

- Implementation status: current `lang verify` discharges obligations with a
  deterministic bounded in-process solver and reports
  proved/runtime-checked/unproved/failed/waived obligations. The solver
  combines interval/constant evaluation, boolean DNF splitting (bounded
  branches/literals), and exact integer linear Fourier-Motzkin refutation
  over bounded variable/constraint sets (documented limits: 12 variables,
  160 constraints, 24 branches, 48 literals per branch). This handles linear
  inequalities/equalities, conjunctions/disjunctions/negation, constants,
  boolean equality, and `!=` splitting. Exceeding a bound or leaving the
  fragment yields `runtime-checked`/`unproved`, never `proved`; syntactically
  unsupported or malformed formulas emit `E0353`. The Z3/SMT backend, proof
  cache, non-linear arithmetic, float/array/record theory, and general
  infinite-state verification remain planned, not yet wired into the CLI.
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
  `// invariant: ...` annotations and `requires` on `unchecked` blocks and
  `unchecked impl` opt-ins (`§07.10`). Implementation status: `lang verify
  --waivers FILE` accepts a JSON mapping of obligation ID to justification,
  including `fn.<fn>.unchecked.<n>` and
  `impl.<Trait>.<Type>.unchecked.0` IDs (fixtures:
  `tests/verify/waivers.json`, `tests/verify/unchecked_waivers.json`,
  malformed input fails loudly with exit 2); automatic registry generation
  remains planned.
- A waiver entry MUST include: obligation/`unchecked` site ID, file/span,
  reason string, justification (discharged precondition, tested invariant
  reference/test name, or explicit policy waiver), author/change reference
  when tooling supports it, and expiry/review metadata if policy requires.
  Implemented JSON shape is a map from exact ID to a non-empty reason string
  (shared loader in `src/tools/waiver.c`); malformed JSON, duplicate keys,
  empty reasons, and blanket/wildcard IDs (`*`, `all`, `unchecked.*`, etc.)
  fail closed. Both `lang verify --waivers FILE` and `lang audit --waivers
  FILE` bind every entry to an actual obligation/site/API; unknown or stale
  IDs fail with registered diagnostic `E0346` (verify exit `1`, malformed
  registry exit `2`). Waivers bind exact IDs, so there is no blanket waiver.
  Applied waivers produce status `waived`, preserve obligation ID/site and
  formula, emit `waiver_reason`, and carry deterministic receipt
  `solver=verify-v1;method=waiver;verdict=waived`; they never promote an
  obligation to `proved`.
- `lang audit` lists every `unchecked` block/impl, raw pointer type,
  `extern "C"`/`extern "lang"` declaration, FFI `@repr(c)` attribute, inline
  asm token, source waiver, and discovered stdlib/runtime API with
  deterministic IDs, fails (exit `1`) on missing justifications, and reports
  diffs in waiver count. Source `// waiver: <id> <reason>` directives must
  name the exact ID of the site they justify and are unique; unbound source
  waivers fail with `E0346`. The `allow_unproved_unchecked` policy setting is
  off by default, only bypasses missing justifications for `unchecked` sites,
  and enabling it requires explicit project config reported in JSON output as
  non-default.
- Waiving a check-elision site must be impossible (optimizer only elides on
  proof); waivers apply to `unchecked` preconditions/invariants and to
  unproved contracts only under documented policy. Removing/renaming a waived
  site causes stale-waiver diagnostics (`E0346`) instead of silently leaving
  stale registry entries.
- Stdlib rule: no `unchecked` without a tested invariant; audits and waiver
  counts are published in CI (`plan/06-safety.md` §4). `spec/safety-inventory.json`
  enumerates every safe stdlib API discovered to touch runtime/unsafe
  internals (currently 766 APIs plus 2 `extern "lang"` runtime primitive
  declarations) with `proved`/`audited`/`waived` status, reason, and evidence;
  `lang audit --inventory spec/safety-inventory.json stdlib` fails on missing,
  duplicate, stale, or unjustified inventory entries (`E0346`). `audited`
  means source-level wrapper audit over TCB runtime primitives, not a formal
  S1 refinement proof; `proved`/`waived` require evidence or a matching
  waiver-registry entry.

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
  `--waivers FILE`, with `--verified-modules <pattern>` policy, solver
  budget/timeout overrides, and `--no-cache` planned (exact flag set frozen
  in `tooling.md` §17.2–17.3).
- Module policy: modules marked verified (policy/config) MUST have zero
  `unproved` obligations; any unproved obligation fails verification with
  exit `1` and a diagnostic referencing the obligation ID and source span.
  Non-verified modules report `runtime-checked` as success (exit `0`) unless
  `--strict`/policy requires proof; `unproved` when a check is elided without
  proof is always an error (compiler bug or policy violation).
- Output: human report on stderr, structured JSON on stdout when `--json`;
  `--list` shows obligation ID, kind, status, span, message, and solver method
  (the JSON record additionally carries the normalized formula, subject,
  deterministic proof/waiver receipt, `waiver_reason`, and top-level
  `receipt` with solver limits); reports order deterministically by
  file/line/column/ID and diagnostics by file/line/column/code (`§08.5`).
  JSON always includes a `diagnostics` array (currently `E0353` formula
  errors and `E0346` waiver-binding errors) plus `summary` and `receipt`.
  Exit codes follow `§08.2` (`0` all required discharged and no formula
  diagnostics, `1` failure/unproved/formula diagnostic in verified module,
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
