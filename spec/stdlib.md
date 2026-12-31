# 18 — Standard Library Layout and API Sketch

Normative keywords follow RFC 2119. The standard library is written in Lang
itself, documented with validated doc comments and executable doc examples,
and shipped precompiled/interface-hashed with the toolchain
(`plan/03-language.md` §6). This file fixes module layout, ownership/effect
conventions, and API sketches; exact signatures are added in lockstep with
grammar/spec/diagnostic/test features and capped by
`spec/budgets.toml` (`prelude_items = 30`, stdlib public-item caps).
Syntax shown here is intended API shape; until a feature is accepted it does
not add grammar productions.

## §18.1 Principles and conventions

- No hidden allocation, no ambient global mutable state, no network at
  import/init time; capabilities (fs, clock, net, random) are explicit
  `needs { ... }` effects and replaceable via `provide` in tests
  (`§06.13`, `plan/03-language.md` §1).
- Ownership is explicit in signatures: read borrow by default (`x: T`),
  `mut x: T` for mutation, `move x: T` for transfer. Views (`view T`,
  `view mut T`) are non-owning and origin-tracked (`07-memory.md` §07.3);
  owned buffers are `buf[T]`/`Vec[T]`/`str`.
- Errors are values (`Result[T, E]`, `Option[T]`); APIs document error
  types/sets and never trap for recoverable conditions (`§04.9`). Allocation
  failures/precondition violations use defined policies (`§08.3`).
- Containers support explicit arenas/allocators where performance-sensitive
  (`core::Arena`, `Vec::with_allocator`-style planned) and avoid hidden RC;
  iteration is static/zero-cost (`§05.6`, `§06.8`) with no trait objects.
- Naming: modules snake_case, types PascalCase, functions snake_case,
  constants UPPER_SNAKE; all public items documented and covered by doc
  examples. `unchecked` in stdlib requires a tested invariant and appears in
  the audit report (`§13.6`).

## §18.2 `prelude` (≤ 30 items)

- Auto-imported into every module at lowest precedence (`§14.3`); contains:
  `Option[T]` (`Some`, `None`), `Result[T, E]` (`Ok`, `Err`), core marker
  traits (`Copy`, `Eq`, `Ord`, `Send`, `Share`), minimal error/format traits
  needed by `?`/`From`, and small helpers for option/result combinators that
  do not require collections.
- Prelude items are the only names available without an import; no I/O,
  collections, or formatting implementation lives in prelude. Adding items
  needs budget/design review (`plan/03-language.md` §8).

## §18.3 `core` (memory, allocation, arenas, regions)

- `core::mem`: size/align queries (const where possible), `swap`, `replace`,
  `take`, zeroed/default initialization bounds, `copy`/`copy_nonoverlapping`
  unchecked primitives (with requires/invariants).
- `core::alloc`: allocator trait/interface (static dispatch), global
  allocator configuration for hosted programs, `AllocError`, explicit
  allocation APIs used by `Vec`/`buf`; no implicit allocator calls in language
  operations (`§07.8`).
- `core::arena` / `core::region`: lexical arena/region allocators with
  `alloc`/`reset`/`drop` and origin-tracked views (`§07.6`); deterministic
  bulk free; used by parsers/builders for low peak memory.
- `core::ptr` (unchecked primitives only): raw pointer type(s), null-checked
  constructors, offset/read/write within `unchecked` (`ffi.md` §11.3);
  safe wrappers expose checked/slice-based APIs.
- `core::ops`: arithmetic/marker traits (no operator overloading in the
  language; traits exist for generic numeric bounds like `Add`, `Ord`).

## §18.4 `io`, `fs`, `os`, `time`

- `io`: `Read`/`Write`-style static traits (`read(mut self, view mut [u8]) ->
  Result[usize, IoError]`), buffered readers/writers, `Cursor` over
  buffers/views, standard streams via capabilities; errors are values
  (`IoError` with kind/path context, no hidden allocation in byte loops).
- `fs`: file/dir handles as linear resources (`Fd`-like, `File`,
  directory iteration, metadata, open/create/read/write/append/rename/remove)
  with explicit `needs { Fs }`; paths as `str`/`Path` with checked UTF-8
  boundary helpers; RAII-style `drop` closes handles deterministically
  (`§07.5`), and `defer` closes on error paths.
- `os`: process args/env (`Args`/`Env` explicit capability), exit status
  helpers, process spawn with explicit ownership/IO handles (planned; no
  shell interpolation in safe APIs), platform-conditional modules documented
  per target.
- `time`: `Instant`/`Duration` monotonic clock, wall `DateTime`/calendar
  helpers in `time` with explicit `needs { Clock }`; timers/sleep integrate
  with structured concurrency (`concurrency.md` §10.6) and can be provided
  deterministically in tests (`provide`).

## §18.5 `math`

- Integer checked/saturating/wrapping/overflowing operation families
  (safe checked default is language-level `+`; explicit helpers exist for
  intentional wrapping with documented semantics and tests), min/max/abs
  checked edge cases, gcd/lcm, bit operations (`leading_zeros`, rotates with
  shift-amount rules `§04.3`).
- Float helpers: sqrt/abs/floor/ceil/round/trig/exp/log/pow with documented
  IEEE edge behavior; constants (`PI`, etc.); no implicit fast-math. Numeric
  parsing/formatting lives in `text`/`json` with explicit error types.
- Random: `math::rng` deterministic generator types (`needs { Random }` for
  OS seeding; seeded PRNGs are values for reproducible tests/property tests).
- Fixed-point/decimal/big-int are not initially included; documented as
  future stdlib modules if needed.

## §18.6 `text` (UTF-8, formatting, parsing helpers)

- `text`: UTF-8 validation/decoding over `str`/`view [u8]` with error
  positions, char/codepoint iteration, grapheme/word helpers (Unicode data
  version pinned), case/trim/search/replace/case conversions with explicit
  allocation or view results.
- `text::format`: compile-time-checked format strings/formatting trait
  (static dispatch); formatting writes into caller-provided buffer/writer or
  returns an owned `str`; no hidden allocation in write-to-buffer APIs.
- Parsing: integer/float/bool/path/escaped-string parsers returning
  `Result` with precise offsets; no locale-dependent parsing (locale only in
  explicit localized APIs if added).
- `buf`/string builder (`collections::StringBuilder`) shares APIs with
  `text`; UTF-8 small-string layout is `str` runtime property (`§03.1`).

## §18.7 `collections`

- `Vec[T]` (owned growable array, `buf[T]` alias/underlying buffer), `Map[K,
  V]`, `Set[K]`, `Deque[T]`, `Arena[T]` (typed arena handles/indexes),
  `StringBuilder`. Ownership/moves are explicit; iteration (`iter`,
  `iter_mut`, `into_iter`) is statically dispatched and deterministic;
  capacity/reserve/shrink APIs expose allocation behavior (`§07.8`).
- `Vec` operations include push/pop/insert/remove/get (checked `Option`),
  slice views (`view [T]`, `view mut [T]`), sort (deterministic; requires
  `Ord`/comparator static), binary search, drain/retain/truncate/resize,
  extend from iterables, and `with_capacity`/arena variants.
- `Map`/`Set` use deterministic hashing (documented hash function; default
  map iteration order deterministic or explicitly ordered `BTreeMap` variant)
  to avoid nondeterministic output; `Map[K,V]` requires `Eq + Hash` static
  bounds from stdlib traits. `collections::BTreeMap/BTreeSet` provide ordered
  maps/sets for deterministic sorted iteration.
- No hidden clones when moving elements; `drain`/`take` yield moved values;
  view-returning accessors tie origins to the container (`§07.3`).

## §18.8 `json`, `compress`, `regex`, `csv`, `toml`

- `json`: `Value` tree with explicit allocation/arena options, streaming
  parser/encoder (`parse(view [u8]) -> Result[Value, JsonError]`, write to
  writer/buffer), typed extraction helpers (mapper/deserializer static over
  fields, documented; no hidden reflection tables in size mode). Numbers
  preserve exact integer/float representation rules and error on malformed
  UTF-8/escapes with offsets.
- `compress`: `deflate`/`gzip`/`zstd` encode/decode over readers/writers/
  buffers with explicit allocation and error codes (corrupt stream/truncated
  input), checked against reference vectors; performance benchmarks
  (`plan/07-benchmarks.md`).
- `regex`: compiled pattern handle (linear resource/owned value with explicit
  drop) using a bounded engine (no exponential backtracking; documented
  grammar/flags), captures returned as views/ranges into input or owned
  strings, `Result` compile errors with pattern offsets. Regex syntax/feature
  set pinned and documented.
- `csv`: streaming reader/writer over `Read`/`Write` or buffers, RFC 4180
  compatible with documented quoting/error rules, field views valid until
  next row (documented) or owned copies; error offsets; no hidden full-file
  load for streaming APIs.
- `toml`: parser/serializer for manifests and general config with schema
  helpers, strict/typed errors with line/column spans; used by `lang pkg`
  manifest parsing (same limits/parser discipline, `packages.md` §15).

## §18.9 `hash`

- `hash`: BLAKE3 and SHA-256 (initial), incremental `Hasher` state objects
  with update/finalize (explicit value moves, deterministic, no hidden
  allocation in fixed-size state), hex/base64 helpers in `text` or `space`
  module; constant-time comparison helpers for MAC/digest checks where added.
- Hashing for `Map`/`Set` uses stdlib `Hash` trait with documented default
  (e.g. SipHash/FxHash documented; randomized seeding only via explicit
  `needs { Random }` and never silently changing test determinism).
- Crypto primitives added only with audited implementation/tests and
  published known-answer test vectors; no custom crypto in safe code.

## §18.10 `sync` and `tasks`

- `sync`: `Mutex[T]`/`MutexGuard[T]`, `RwLock[T]`, `atomic[T]` with explicit
  `Ordering`, `chan[T]` bounded channels, `Once`/wait-group primitives for
  one-time init and structured joins (linear/structured per
  `concurrency.md` §10.7–10.9). All generic over `Send`/`Share` bounds.
- Implemented core surface (compiler built-ins, not yet packaged as stdlib
  modules): `chan[T]`/`mutex[T]`/`rwlock[T]`/`atomic[T]`/`Task[T]` types and
  the `chan_*`, `mutex_*`, `rwlock_*`, `atomic_*`, `spawn`, `join`,
  `join_timeout`, `cancel`, `task_*`, `sleep_ns`, `monotonic_ns` built-ins
  documented in `concurrency.md` §10.0. `sync`/`tasks` wrappers remain
  follow-up work.
- `tasks`: `scope`, `async`/spawn handles `Task[T]`, combinators `race`,
  `parallel`, `timeout`, timers/sleep with `needs { Clock }`, cancellation
  tokens/checks, task-local-free structured APIs. All tasks join/cancel at
  scope exit; no detached tasks in initial stdlib (`concurrency.md` §10.1).
- `sync`/`tasks` APIs are thin, documented wrappers over runtime primitives
  (`runtime.md` §12.4); semantics identical across VM/native; TSan tests
  mandatory (`concurrency.md` §10.13).

## §18.11 `testing` and `verify`

- `testing`: test assertion helpers producing structured failure messages
  (expected/actual with `view`/format, no hidden abort except test runner
  failure), property-test hooks with deterministic seeded random tape and
  automatic shrinking (`test "..." (seed: u64, mut r: Tape)` per
  `plan/03-language.md` §4), model-checking hooks for finite-state systems,
  benchmark helpers (`bench` timing harness).
- `verify`: finite model-checking library (state spaces with bounded/exhaustive
  exploration, invariant checks, counterexample traces), assumption/assertion
  helpers usable inside contracts; integrates with `lang verify` obligations
  (`contracts.md` §13).
- Test-only visibility/provide helpers documented with modules/tests phases;
  no test framework code may require network or nondeterministic scheduling.

## §18.12 Optional and deferred modules

- `net`: HTTP client/server and TLS via an audited library (planned; explicit
  `needs { Net }` and capability-scoped APIs), async I/O integrated with
  `tasks`; no hidden global network state.
- `sql` and `ui` are optional/later modules per `plan/03-language.md` §6;
  not part of the initial stdlib surface or feature matrix.
- Module-level lints forbid `unchecked` without tested invariants and
  document every public item (`§13.6`, `§18.1`). New stdlib modules/items
  follow the design-review process with budget accounting, feature rows, doc
  examples, and tests in the same change.
