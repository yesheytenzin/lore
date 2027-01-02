# 03 — Language Design

Principles: **small, orthogonal, C-family, explicit, deterministic, safe by
construction, and shaped for fast compilation.** Every surface feature must
pay rent in compile-time, runtime, memory, binary-size, or safety budgets
(see `spec/budgets.toml`), and no feature is added without spec + grammar +
diagnostics + conformance tests + an RFC.

## 1. Surface syntax (baseline)

- C-family: braces delimit blocks; semicolons optional or required
  (decision: keep semicolons required — simpler parser and less ASI risk;
  Blood omits them, but this plan favors explicit unambiguous grammar).
  **No newline sensitivity, no `:=`, no HM inference.**
- Declarations: `Type name = expr;` / `fn name(params) -> Ret { ... }`
  (or `fn name(...) -> Ret` style — pick one and lock it in the grammar).
- Explicit numeric types: `i8/i16/i32/i64`, `u8/u16/u32/u64`, `isize/usize`,
  `f32/f64`, `bool`, `str` (UTF-8 byte-oriented, 24-byte header with inline
  small-string ≤ 23 bytes). No implicit numeric conversions, no truthiness,
  no `null`; `Option[T]`/`Result[T,E]` from prelude.
- Fixed arrays `T[N]`, slices/views `view T` / `view mut T` (non-owning,
  origin-tracked), owned buffers `buf[T]`/`Vec[T]`.
- Sum types: `enum` with payloads, `match` with exhaustiveness, wildcard,
  guards; no exceptions (errors are values; `?` propagation with explicit
  `From`-style conversion — see §5).
- Generic structs/enums/functions with explicit type arguments; static
  traits/impls, bounds, associated types — but **no trait objects, no
  blanket coherence search, no macro system** (closed `@derive` with fully
  cached, bounded expansion and content-hash invalidation; implemented for
  `Copy`/`Eq` only — see `spec/06-declarations.md` §06.17).
- Modules: file/directory = module; explicit `pub` visibility; imports
  resolved from module root + stdlib; no cyclic imports; packages via
  manifest with lockfile/vendor/offline (optional for single files).
- Effects as annotations: `needs { Service }` (Blood-style) for
  capabilities (Fs, Clock, Net, Random, ...), resolved at compile time and
  replaceable with `provide` in tests. No hidden ambient global state.
- Linear types: `linear` resources (`Fd`, `Task`, `Channel`, `Shared`,
  `MutexGuard`, ...) must be consumed exactly once; `defer`/`errdefer` for
  cleanup. `drop` for non-linear types has deterministic scope-exit
  semantics.
- Contracts: `requires`/`ensures`/`invariant`/`decreases` on functions,
  loops, and types; refinement types (`type Month = u8 where 1 <= self <= 12`).
  Contracts are local, cheap to verify/solve, and feed optimizer facts.
- Structured concurrency: `scope` (all tasks joined/cancelled before exit),
  `async`/tasks, `race`, `parallel` combinators, `chan[T]`, `mutex[T]`,
  `atomic[T]`, timers/cancellation, work-stealing M:N runtime; `Send`/`Share`
  marker checks; no shared mutable state outside these primitives.

## 2. Memory and ownership model (the core safety story)

### 2.1 Values

- Structs/enums/tuples are **stack-allocated values** with C-compatible
  layout unless dynamically sized (`str`, slice, `buf`) or recursive;
  recursive inhabited types are boxed (explicit), with deterministic layout.
- **Copy** is opt-in for small trivial types (`Copy` marker); otherwise
  values move by default (bit-copy + ownership transfer).
- **No GC, no RC/Arc in the default model**; no hidden clone/box/allocation.
- Deterministic cleanup: `drop`/`defer` run exactly once on scope exit and
  on early error/return; double-drop/use-after-move rejected statically.

### 2.2 Ownership without lifetime syntax (origin model)

Adopt and strengthen the Blood model:
- Every value has one owner; when passed to a function the call site states
  the mode: `f(x)` borrows read-only, `f(mut x)` borrows exclusively,
  `f(move x)` transfers ownership. Methods borrow their receiver; `mut`
  inferred for mutating methods as a documented rule.
- **Views** (`view T`, `view mut T`, slices, `str`) remember their
  **origin**. The compiler tracks the origin of each view and ends the loan
  at the **last use** (NLL-style liveness over a scope/borrow-region graph).
  No lifetime parameters in source; explicit `'a` only if inference is
  ambiguous at function boundaries (escape-hatch syntax kept minimal).
- Rules: any write to the origin while a view is live is rejected; returning
  a view of a local is rejected; storing views in fields/payloads requires
  the origin to outlive the container (checked lexically, diagnostics with
  dual spans and origin trace). This is a **local, linear-time** analysis —
  no global constraint solving.
- Diagnostics: stable codes, two spans (borrow created / conflicting use),
  origin notes ("view of `x` declared here"), and fix suggestions
  (`.clone()`, `mut`, restructure).

### 2.3 Linear types

- `linear` values must be consumed exactly once on every path (explicit
  `consume`/passed to `move` parameter); forgetting is a compile error.
- Ensures cleanup without hidden destructors on resources and makes
  concurrency handoff (tasks/channels/scopes) checkable.
- `defer`/`errdefer` execute structured cleanup in reverse order; double
  consume rejected.

### 2.4 Concurrency safety

- `Send` (can move across threads), `Share` (can be shared immutably);
  auto-derived for safe shapes, opt-out/opt-in rules; explicit `unsafe`
  impls are proof-gated.
- `spawn` requires `Send` payloads; `scope` joins/cancels deterministically;
  `chan[T]`/`mutex[T]`/`atomic[T]` generic handles with ordering-aware
  atomics; runtime with lock-free bounded rings + futex waits + work
  stealing (see `05-backends.md` / runtime section).
- No data races by construction; TSan suite gates every concurrency
  primitive.

## 3. Safety contract (formal-ish)

1. **Type safety**: well-typed programs do not get stuck (progress +
   preservation on the core calculus, tested by property tests; later Lean
   proof for the core).
2. **Temporal safety**: no use-after-move, double-drop/consume, dangling
   view, use-after-free; checked at compile time; traps for defined runtime
   errors (bounds, overflow, divide, null-like option unwrap, etc.).
3. **Data-race freedom**: via `Send`/`Share`, ownership, and structured
   concurrency.
4. **No UB in safe code**: unchecked operations require `unchecked` block
   with a discharged contract obligation or documented invariant + test;
   all waivers recorded in `build/verify/waivers.json`; `audit` fails on
   missing justification.
5. **Determinism**: evaluation order specified; no undefined behavior from
   evaluation-order/aliasing; traps carry stable codes and source frames.
6. **FFI boundary**: `@repr(c)` types, explicit ownership transfer/borrow
   annotations, call sites require `unchecked`; ABI documented and tested.

## 4. Contracts, refinement types, and verification

- Function contracts: `requires` (pre), `ensures` (post; `result` binding),
  `invariant` (type/loop), `decreases` (termination measure).
- Refinement types: `type T = U where predicate`; checked at construction
  and boundaries; provide range facts to the optimizer (bounds/overflow
  check elision, noalias/nonnull metadata) and to the SMT verifier.
- `check`/`verify` modes: runtime checks in debug builds; `verify` extracts
  obligations and discharges with Z3-compatible solver; each obligation has
  a stable ID; report proved / runtime-checked / unproved; cache proofs.
- Effects: `needs` services, `fails { E }` error sets (or Result types),
  purity annotations where they buy check elision; compile-time `provide`
  resolution for tests.
- Property tests: `test "..." (seed: u64, mut r: Tape)` with automatic
  shrinking; model checking library for finite-state invariants.

## 5. Errors and diagnostics

- Error values (`Result[T,E]`, `Option[T]`) with `?`; explicit conversion
  via `From`-style trait or `??` default operator (pick one canonical
  spelling).
- Compile diagnostics: stable `E####` codes, single-line header + caret
  render, deterministic ordering, one error per phase/invocation option,
  versioned JSON (`schema_version: 1`) for tools.
- Trap codes `R####` for runtime failures; exit code 101 for traps.
- Lint warnings `W####` with structured fixes shared among `lint`, `fix`,
  and LSP code actions.

## 6. Standard library direction

- Written in the language itself, with validated doc comments and
  executable doc examples.
- Core modules: `prelude` (Option/Result/Error/iterators-free helpers),
  `core` (mem/alloc/arena/region), `io`, `fs`, `os`, `time`, `math`,
  `text` (unicode/format), `collections` (vec, map, set, deque, arena,
  string builder), `json`, `compress` (deflate/gzip/zstd), `regex`, `csv`,
  `hash` (BLAKE3/SHA-256), `net` (http client/server, tls via audited
  library), `sync` (channels/mutex/atomics), `tasks` (structured
  concurrency), `testing` (property tests, model checking hooks), `verify`
  (finite model checking), `sql` (optional), `ui` (optional, later).
- Performance-sensitive libraries should be able to beat C libraries via
  contract-driven elision, arenas/SoA, and native layout (cf. Blood's std
  JSON beating yyjson 1.43×).
- No hidden build scripts/hooks in packages; no network in toolchain.

## 7. Feature budget and deferred list

Enforced caps (initial, reviewed via RFC):
- Keywords: ≤ 55; grammar productions: ≤ 110; builtins: ≤ 90; diagnostics:
  ≤ 110 compile + ≤ 20 traps; prelude items: ≤ 30; stdlib public items per
  module capped.

Deferred initially (documented as `deferred.*` in the feature matrix,
syntax reserved or absent):
- user-defined generic exceptions, trait objects/dynamic dispatch, blanket
  impls, macros beyond cached derive, operator overloading, variadic
  generics, dependent types beyond refinement subset, distributed runtime,
  package build scripts, custom calling conventions, full self-hosting
  (kept as a later fixpoint milestone).

## 8. Design-review process

Every syntax/type/stdlib/CLI/diagnostic change requires:
1. Concrete failing program or workflow (minimal example).
2. Inventory of new keywords/productions/builtins/codes/budget impact.
3. Determinism/agent-ergonomics check (JSON, spans, non-mutating check,
   offline, bounded input).
4. Compatibility tier + migration/fix rule if breaking.
5. Spec + grammar + features + tests + docs + changelog in the same change.
