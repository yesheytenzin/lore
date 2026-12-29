# Lang Specification — Overview (skeleton)

Version: `0.0.1-scaffold`. Normative keywords follow RFC 2119.

Lang is a C-family systems language: explicit types, braces, deterministic
semantics, no undefined behavior in well-typed safe code, no garbage
collector and no hidden reference counting.

## §00.1 Goals

1. Compile-time: 100M LOC cold check in seconds on 64–128 cores; incremental
   edits in milliseconds; no-op/cache-hit in milliseconds.
2. Runtime: at or faster than Rust on the fixed production benchmark suite.
3. Memory: at or below Rust's peak RSS and allocated bytes on that suite.
4. Binary size: smallest generated binaries via the freestanding `--min-size`
   profile (hello ≤ 4 KiB).
5. Safety: memory safety and data-race freedom by construction; every
   defined runtime failure is a trapped `R####`; `unchecked` is proof-gated
   and audited.

## §00.2 Normative language

- A conforming implementation MUST accept every program defined as valid by
  this specification and `grammar/grammar.ebnf`, MUST produce the specified
  observable behavior (stdout bytes, stderr bytes, exit code), and MUST
  reject invalid programs with the registered diagnostic code and source span.
- Well-typed safe programs MUST NOT invoke undefined behavior. Defined runtime
  failures are traps with registered `R####` codes; compiler bugs are `E0000`.
- Implementation limits are hard bounds; exceeding them is a diagnostic, not
  a crash or unbounded resource use.

## §00.3 Execution model

1. Ingest sources into the compiler store (content hashes, line tables).
2. Parse modules; resolve imports and names against public interfaces.
3. Check types, effects, ownership/origins, linearity, moves, contracts.
4. Lower checked items to verified IR; verify invariants around every pass.
5. Dev path: interpreted/bytecode VM (`lang run`) for reference semantics.
6. Release path: fast baseline backend for dev builds; LLVM (-O3+LTO+PGO+BOLT)
   for `--release`; freestanding ELF for `--min-size`.
7. `lang check` stops after phase 3; `lang verify` stops after phase 3 and
   discharges contract obligations.

## §00.4 Document map

The specification is a skeleton: sections marked (planned) define normative
design intent and reservations; their detailed rules, diagnostic codes, and
conformance tests land in lockstep with each feature (see §00.8 and the
design-review process in `../plan/03-language.md`).

| File | Normative content |
|---|---|
| `00-overview.md` | goals, model, scope, conformance map (§00.1–§00.8) |
| `01-lexical.md` | bytes, UTF-8, tokens, keywords, literals, limits (§01.1–§01.7) |
| `02-grammar.md` | grammar conventions, productions, precedence (§02.1–§02.5) |
| `03-types.md` | types, typing rules, generics, traits, effects, refinement (§03.1–§03.6) |
| `04-expressions.md` | evaluation order, operators/precedence, arithmetic traps, casts, aggregates, views/slices, calls, `?`/`??`, contracts on expressions, spans (§04.1–§04.11) |
| `05-statements.md` | blocks, local decls, assignment, if/else, while, for, loop, match, return/break/continue, defer/errdefer, labeled loops/break/continue, deferred goto, guaranteed return (§05.1–§05.14) |
| `06-declarations.md` | functions, parameter modes, generics/bounds, structs/enums, constants/globals, traits/impls, aliases, extern, drop, tests, effects, `main`, duplicate rules (§06.1–§06.15) |
| `07-memory.md` | values/`Copy`, moves, origins/views, linear types, drops/defer ordering, arenas/regions, `Send`/`Share`, no GC/RC, cost model, `unchecked`, FFI ownership (§07.1–§07.11) |
| `08-errors.md` | diagnostic model/rendering, phase order and exit codes, traps, JSON `schema_version: 1`, ordering/determinism, fuzz/limits (§08.1–§08.7) |
| `concurrency.md` | structured concurrency (`scope`/`async`/`race`/`parallel`/timers/cancellation), channels, mutex, atomics/orderings, scoped threads, `Send`/`Share`, work-stealing runtime, TSan gates (§10.1–§10.13) |
| `ffi.md` | `extern "C"`, `@repr(c)`, pointers/slices/`str`/callbacks, ownership helpers, `unchecked`, headers, safety (§11.1–§11.6) |
| `runtime.md` | verified IR, verifier invariants, optimizer passes, runtime ABI, layout, debug info, caching/store keys, trap frames, profiles/parity (§12.1–§12.8) |
| `contracts.md` | contracts, refinement types, obligations/stable IDs, solver, waivers, proof cache, `lang verify` (§13.1–§13.8) |
| `modules.md` | modules, imports/resolution roots, prelude, `pub` visibility, cycle/missing errors `E0340`/`E0341`/`E0371` (planned), limits (§14.1–§14.7) |
| `packages.md` | `lang.toml` manifest, lockfile, semver, path/git/registry deps, vendor/offline, content-addressed keys, no build scripts (§15.1–§15.8) |
| `tooling.md` | CLI commands/flags, JSON schemas, formatter, linter/fixer, docs, LSP, bench/pkg/audit/version, determinism (§17.1–§17.9) |
| `stdlib.md` | module layout (`prelude`, `core`, `io`, `fs`, `os`, `time`, `math`, `text`, `collections`, `json`, `compress`, `regex`, `csv`, `hash`, `sync`, `tasks`, `testing`, `verify`, optional `net`/`sql`/`ui`) and API sketches (§18.1–§18.12) |
| `bootstrap.md` | self-hosting subset, stage0–stage3, fixpoint equality, exclusions, retirement criteria, bootstrap gates (§19.1–§19.7) |
| `diagnostics.md` | normative registry of `E####`, `R####`, `W####` (only registered codes may be emitted) |
| `features.toml` | feature matrix linking spec sections, grammar, status, tests |
| `budgets.toml` | versioned simplicity, compile, runtime, memory, safety budgets |
| `version.md` | version source of truth, schema/store versions, compatibility rules |

## §00.5 Scope and conformance

- This specification defines the Lang language surface, static semantics,
  runtime behavior, toolchain contracts, and standard library layout for the
  version in `VERSION`. It is normative together with
  `grammar/grammar.ebnf`, `features.toml`, `diagnostics.md`, and
  `budgets.toml`.
- A conforming implementation MUST be checked by `scripts/spec-check.py`
  (grammar/spec/feature/diagnostic/budget lockstep) and MUST pass the
  conformance/differential gates described in `08-errors.md` and `plan/`.
- Reserved codes/features in this skeleton (notably `E0340`, `E0341`,
  `E0371`, `E0303`, `E0304`, `E0343`, and most `E03xx`/`E04xx`/`R`/`W`
  ranges) MUST NOT be emitted until they are registered in `diagnostics.md`
  with conformance tests. This spec uses "reserved/planned" wording to keep
  the skeleton honest; each future feature change fills in its sections.

## §00.6 Compatibility and stability

- Stability tiers, deprecation cycles, and migration rules are defined in
  `version.md` and the compatibility phase of `plan/08-roadmap.md`. Adding
  diagnostic codes/features is additive; existing code meanings never
  change silently and breaking changes require a migration/fix path.
- Implementations MUST guarantee deterministic, byte-identical structured
  outputs and artifacts for identical inputs/compiler/flags/target
  (`08-errors.md` §08.5, `runtime.md` §12.7). Tooling JSON uses
  `schema_version: 1` additively until a version bump is reviewed.
- Safe code MUST NOT rely on unspecified behavior: evaluation order,
  layout for source-visible types, trap codes/spans, and cleanup ordering are
  all specified (`04-expressions.md`, `07-memory.md`, `08-errors.md`).

## §00.7 Reading guide

- Language users: `01-lexical.md`, `02-grammar.md`, `03-types.md`,
  `04-expressions.md`, `05-statements.md`, `06-declarations.md`,
  `07-memory.md`, `08-errors.md`, `stdlib.md`.
- Systems/concurrency users: `concurrency.md`, `ffi.md`, `runtime.md`.
- Verifiers and tooling authors: `contracts.md`, `modules.md`,
  `packages.md`, `tooling.md`, `diagnostics.md`, `features.toml`,
  `budgets.toml`.
- Compiler/bootstrap engineers: `runtime.md`, `bootstrap.md`, plus
  `plan/04-compiler.md`, `plan/05-backends.md`, `plan/06-safety.md`.

## §00.8 Change process and non-goals

- Every language-visible change lands spec + grammar + features + diagnostics
  + tests + docs + changelog together (`plan/03-language.md` §8); budgets
  changes require review; new diagnostic codes need conformance tests.
- Explicit non-goals/deferred items (`plan/03-language.md` §7): GC/RC,
  exceptions/unwinding, trait objects/dynamic dispatch, blanket impls,
  macros beyond cached derive, operator overloading, dependent types beyond
  refinement, package build scripts/hooks, network at compile time, and full
  self-hosting until its dedicated fixpoint milestone (`bootstrap.md` §19).
