# 12 — Runtime, IR, Verifier, Optimizer, and Caching

Normative keywords follow RFC 2119. This file defines the shared runtime
contract across backends. All backends (reference interpreter, bytecode VM,
native dev baseline, native release LLVM, freestanding size profile) MUST
observe the same observable behavior: stdout bytes, stderr diagnostics/traps,
and exit codes (`§08.2`). Architecture details are in
`plan/04-compiler.md` and `plan/05-backends.md`.

## §12.1 Verified IR

- Checked items lower to a typed module IR (`BcModule`-like) that is the sole
  input to optimization and codegen. The IR contains: type table (including
  generic instances, views/slices, layouts), globals table with init/fini and
  mutability flags, function table/symbol names, line/column tables, contract
  descriptors, extern declarations, drop/cleanup metadata, and effect/needs
  metadata needed for runtime checks.
- The IR is deterministic and content-addressable: compiling the same
  checked input with the same compiler build, flags, target, and runtime
  header hash produces byte-identical IR (canonical ordering of tables and
  constants, stable symbol naming, no pointers/addresses/host paths/times).
- Modules lower independently per item/function; SCC grouping handles
  recursive functions (signatures checked first, then bodies) per
  `plan/04-compiler.md` §2.1. Generic instances are keyed by
  `(template DefId, canonical type args)` and shared.
- The IR is explicitly typed with no implicit coercions; every numeric
  conversion, view creation, move, drop, and trap check is explicit in the IR
  so verifier and optimizer can reason locally. Cleanup edges are explicit
  (no hidden unwinding tables).
- IR decoding from disk/store uses bounded, total, versioned codecs; hostile
  or corrupt input is rejected with an internal/format diagnostic and never
  executed (`§08.6`, `plan/04-compiler.md` §2.2).

## §12.2 Verifier invariants

- A verifier MUST run before any optimization and after every optimizer pass
  and before codegen. Failure fails closed (no artifact emitted) with
  `E0000` and phase/function context; this is a compiler bug report, not a
  normal program diagnostic.
- Verifier checks at minimum:
  - all table indices in range; type/function/global references valid;
  - CFG targets exist, blocks properly terminated, single entry, no
    unreachable malformed blocks (or defined handling);
  - abstract stack/register typing matches instruction signatures; no
    operand type mismatch;
  - explicit conversions/views/drops/moves match checked-source legality;
  - trap sites reference registered `R####` codes (or explicitly allowed
    internal/unchecked markers) and carry valid source span IDs;
  - contract descriptors are well-formed (well-typed conditions, obligation
    links, refinement predicates) and waiver/invariant metadata has valid
    shapes;
  - cleanup/defer/drop edges execute on exactly the paths defined in
    `§07.5`; linear consumption obligations are discharged or explicitly
    waived;
  - no use of an internal/unchecked primitive outside an `unchecked` region
    marker recorded in waivers.
- Verifier is total and bounded over its input (finite tables, depth-bounded
  type/CFG traversal); it is fuzzed independently. Verifier implementation
  and runtime checks are part of the TCB (`plan/06-safety.md` §7).
- Backends may lower the verified IR to backend-specific IR/LLVM/objects,
  but MUST re-verify any backend transformation that can affect semantics
  (e.g., lowering invariants tested by translation validation / golden IR
  snapshots / differential execution).

## §12.3 Optimizer passes (release only)

- Optimization runs only in release/profile builds, per function, with
  verifier invocation around each pass; dev builds use predictable fast
  lowering without whole-function optimization (`plan/05-backends.md` §1–2).
- Initial pass set:
  - constant folding/propagation (total, trap-preserving: folding a trapping
    operation may only remove the trap if the same path is provably
    unreachable or the operation is inside unchecked with proof);
  - dead code elimination (must preserve traps/side effects on reachable
    paths and drop/cleanup calls);
  - small-function inlining (bounded by size/cost budget; preserves source
    maps/trap frames via inlining metadata);
  - copy/scalar replacement (SROA-like, semantics-preserving for moves and
    drops; respect partial initialization/drop flags);
  - proof-backed bounds/overflow/cast check elision from types, refinement
    predicates, and local range facts (`§13`, `plan/03-language.md` §4);
  - static devirtualization of trait dispatch (trivial: dispatch is static);
  - unreachable/cold-path outline hints for PGO (does not change semantics);
  - optional `--lto` whole-program work and PGO/BOLT recipes (explicit opt-in
    or distribution profile defaults, documented).
- Optimization MUST be observationally equivalent: same output, same traps
  (code/location) for all defined inputs, same cleanup order. Floating-point
  transformations MUST preserve IEEE semantics unless a documented profile
  flag explicitly opts into fast-math (off by default; tested).
- Proof-based elision records its evidence (obligation ID/fact source) in
  build metadata so `audit`/verification reports explain every removed check
  (`§13.8`). Unproved assumptions MUST NOT elide checks.

## §12.4 Runtime ABI and `librt`

- A minimal runtime library `librt` provides: allocation/free and arena
  primitives, string/buffer helpers, bounds/trap reporting with frames,
  atomics, threads/tasks/channels/mutexes (structured concurrency runtime),
  syscall wrappers for freestanding mode, and startup/entry glue.
- The runtime ABI is versioned and shared by VM and native backends; the
  trap/report layout is stable and tested across all engines. ABI version is
  part of cache keys and object metadata (`§12.7`).
- No C++ runtime dependency; panic=abort semantics (traps abort, no
  unwinding tables required). Freestanding/size profile uses raw Linux
  syscalls and no libc/CRT; dynamic profile links libc for platform
  integration. The VM emulates runtime primitives with identical observable
  semantics.
- Entry/exit: runtime sets up arguments/environment in a deterministic shape
  for `main` (`§06.14`), runs global initializers in module/declaration order,
  invokes `main`, runs defined cleanup, flushes streams, and exits with the
  agreed code. A trap flushes stderr and exits `101`.
- Allocation failure behavior is defined and documented (checked error or
  abort path); no hidden allocation in language operations (`§07.8`). Debug
  builds may enable poison/sentinel/double-drop checks and allocator
  tracking; release builds disable them without changing defined behavior.

## §12.5 Layout engine

- The layout engine is the single source of truth for size, alignment, field
  offsets, enum tags/niche packing, small-string layout, and `@repr(c)`
  layout. Codegen and runtime metadata MUST agree with it; codegen emits
  assertions/checks against layout metadata where practical.
- Default Lang layout may reorder fields and pack enum niches in release for
  space/perf; `@repr(c)` disables these (`§11.2`). Reordering MUST preserve
  drop/order semantics (destruction order is declaration order regardless of
  layout) and must be deterministic for the given compiler/target/profile.
- Layout facts feed bounds/range/alias analysis; optimized code accessing
  fields must use layout-derived offsets, never ad-hoc duplicated layout
  computation.

## §12.6 Debug info and trap frames

- Every emitted function carries source line/column mapping sufficient to
  report trap frames (module, function, line, column). At minimum a compact
  line table (DWARF `.debug_line` v4 on native targets) is emitted in dev
  builds; release profiles may strip full debug info while retaining trap
  location/backtrace metadata required by `§08.3` (release traps report code
  and location).
- Inlining preserves call-site/inlined-frame information so frame counts and
  test directives (`// expect-trap-frames: N`, `// expect-trap-location`)
  remain stable and match the reference interpreter's abstract frame model.
- Trap frames and reports are deterministic and identical in shape across
  VM/native/reference; frame order is innermost-first as documented in
  golden fixtures. Debug symbols/full DWARF are off in `--min-size` unless
  requested; no `.eh_frame`/unwind tables required by default.
- Deterministic object output for debug metadata: zero timestamps/build
  paths; source paths are project-relative when reproducible builds are
  requested.

## §12.7 Caching and store keys

- Content-addressed cache/store keys MUST include at minimum: source content
  hash, compiler build id/version, schema/store format version, flags
  affecting semantics/codegen, target triple/CPU features, and runtime header
  hash. Release/profile/PGO keys additionally include profile digest and
  environment profile identifiers per `plan/05-backends.md` §3.
- Query memoization keys follow `plan/04-compiler.md` §2.1:
  `FileId = hash(path, content)`, `DefId = hash(module, canonical path/name)`
  with per-file ItemMap stability, generic key `(template, canonical args)`.
  Interface hashes cover only `pub` signatures/types/impls/effects/contract
  summaries; body edits MUST NOT invalidate callers when interface hash is
  unchanged (early cutoff).
- Store is strictly an optimization: `--no-store` and cold builds MUST
  produce byte-identical artifacts and diagnostics as cache-hit builds
  (tested). Corrupt/mismatched entries are ignored and recomputed; unknown
  store formats are never misread (versioned header, warning + rebuild).
- Bounded cache: LRU eviction under configured byte budget
  (`LANG_CACHE_MAX_GB`), crash-safe atomic writes, file locking for
  concurrent access; eviction MUST NOT change semantics. Store location
  defaults/project-local `.lang/store` with `--store`/`LANG_STORE` overrides.
- Emit/codegen caching must also be deterministic for parallel builds:
  scheduling order must not affect artifacts or diagnostic ordering
  (`§08.5`).

## §12.8 Backends, profiles, and parity

- Profiles: `dev` (default build/run; fast baseline single-pass backend, no
  LTO, line tables), `release` (`--release`; LLVM -O3 + LTO + PGO/BOLT where
  configured), `size` (`--min-size`; freestanding ELF/no libc, `-Oz`,
  section GC/ICF/string merge), `obj`/`asm` inspection emission, and later
  `wasm`. `--emit=ir|obj|asm|c` is deterministic inspection output and never
  mutates build caches (`plan/05-backends.md` §6).
- Conflicting flags are usage errors (exit `2`); missing optional toolchain
  for release/size is exit `1` with a clear diagnostic, never silent
  fallback to another profile. `--min-size` reports a size breakdown.
- Parity gates: reference interpreter, VM, native dev, and native release
  MUST match on all conformance tests (stdout/stderr/exit/trap frames) and
  property/differential suites (`plan/06-safety.md` §6). Size profile output
  `--min-size` hello ≤ 4 KiB and ELF inspection tests (no `.eh_frame`, no
  RTTI, no unused sections) are gates in `spec/budgets.toml`.
- Cross-compile: emitting objects/asm for x86-64/ARM64 is supported;
  linking for a foreign target is an explicit error (use `--emit` with the
  target toolchain) per `plan/05-backends.md` §5.
