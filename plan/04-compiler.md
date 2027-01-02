# 04 — Compiler Architecture

The compiler is the product's main differentiator: a **query-based,
store-backed, parallel incremental compiler** with three codegen tiers. It is
written in C11 (fast to build, no runtime dependencies, explicit memory
control) with a strict C style (`-Wall -Wextra -Werror`, arena allocation,
bounded recursion on untrusted input).

## 1. Top-level pipeline

```
source files (mmap)
  └─ ingest (hash, byte-offset index, line table via SIMD newline scan)
       └─ parse(file) → CST/AST nodes in arena, stable DefIds
            └─ resolve(module) → symbol tables, pub interfaces (hashed)
                 └─ typecheck(def) → typed info + local constraints + effects
                      └─ borrowcheck(def) → origins/loans, move/linear state
                           └─ lower(module) → verified IR (BcModule)
                                └─ opt(fn) [release only, verified passes]
                                     └─ codegen(fn) → object/asm/IR
                                          └─ link → executable / lib / obj
```

Queries are pure functions of hashed inputs; the engine memoizes results and
recomputes only what is invalidated.

## 2. Query engine and persistent store

### 2.1 Query model

- Keys: content-addressed IDs:
  - `FileId` = hash(path, content).
  - `DefId` = hash(module, canonical path/name) (stable across edits where
    possible; item IDs mapped through a per-file `ItemMap`, Salsa-style, so
    edits don't invalidate other items).
  - Generic instance key = `(template DefId, canonical type args)`.
- Queries (examples):
  - `parse(FileId) -> ParsedFile` (items, diagnostics, item-map)
  - `resolve(ModuleId) -> ResolvedModule` (imports, pub interface hash)
  - `typecheck_item(DefId) -> CheckedItem`
  - `borrowcheck(DefId) -> BorrowResult` (moves/loans/diagnostics)
  - `interface(ModuleId) -> InterfaceHash` (public signatures only)
  - `lower_fn(DefId, mono) -> FnIR`
  - `verify_fn(DefId, mono) -> VerifiedFnIR`
  - `opt_fn(DefId, mono, profile) -> OptFnIR`
  - `emit_obj(ModuleId, profile, target) -> ObjectHash`
  - `tests_for(DefId, change_kind) -> [TestId]` (reachability graph)
- **Early cutoff**: if a recomputed query's output hash equals the memoized
  hash, dependents are not re-run (whitespace/comment edits stop at parse;
  body edits stop at the body's check result).
- **Change classification** (drives invalidation):
  - *body-only edit* of a definition: re-run that definition's
    typecheck/borrowcheck/lower/emit; skip callers whose interface hash is
    unchanged; re-run only reachable tests.
  - *signature edit*: re-run direct callers (transitively only if their
    public interfaces change); recompute interface hashes; reachable tests.
  - *type/struct layout edit*: dependents that mention the type; layout
    hash changes invalidate codegen of users.
  - *module add/remove/import edge edit*: affected module interfaces only.
  - *compiler/flags/target edit*: content-addressed cache keys include
    compiler build id, flags, target, runtime header hash.
- **Cycle detection** in the query graph (e.g. mutually recursive functions
  or import cycles): imports are acyclic by rule (error `E0340`); within a
  module, recursive functions handled by SCC grouping (check signatures
  first, then bodies) — concurrent SCC resolution as in Haste, but simpler
  because imports are acyclic.
- **Revision history**: keep per-query last-changed revision to skip
  verification of unchanged subgraphs; store a bounded history for undo/
  editor queries.

### 2.2 Persistent store format

- Location: project-local `.lang/store` (configurable `--store DIR`,
  `LANG_STORE`), or a per-workspace cache outside the repo for CI/warm
  daemon; content-addressed chunks.
- Entries: `(key, kind, version_hash, payload, deps list, revision)`;
  compressed blobs for ASTs/interfaces/IR; small fixed-size hash table +
  append log + periodic compaction; crash-safe atomic rename; integrity
  verified by content hash; corrupt entries dropped and recomputed.
- **Codec**: hand-written binary readers/writers (no reflection, strict
  bounds checks, versioned headers); every decoder is fuzzed and total;
  size/depth limits reject hostile input with a diagnostic, never crash.
- **Bounded cache**: LRU eviction under a configurable byte budget
  (`LANG_CACHE_MAX_GB`), safe concurrent access with file locks; store is
  an optimization only — never changes semantics; `--no-store` works.
- **Determinism**: store hits and clean builds must produce byte-identical
  artifacts (tested).

### 2.3 Parallel scheduler

- Work-stealing thread pool (e.g. Chase-Lev deque per worker, stdatomic,
  bounded queues) with dependency-driven wakeups: a query becomes runnable
  when its deps resolve; critical-path scheduling favors queries needed
  by the requested output.
- **Memory-aware concurrency**: cap runnable threads by estimated
  per-query memory (large modules) to avoid thrash; free per-module arenas
  immediately after object emit.
- **Cancellation**: if a query's input changes mid-run (daemon/LSP) or an
  error stops a phase (configurable `--max-errors`), cancel stale work
  cooperatively via generation counters.
- **No global locks on hot paths**: sharded interner tables (lock-free or
  per-shard mutex), per-query memo tables with atomic state machine
  (uncomputed/running/done/failed), wait-free reads for finished entries.
- Target scaling: ≥ 40× on 64 cores for the synthetic corpus; measure
  with `perf` thread/steal counters; every parallel algorithm gets
  property/differential tests against the single-threaded engine.

### 2.4 Daemon / language server reuse

`lang check`/`test`/`lsp` share the same query engine and store. The LSP
holds an in-memory database, updates changed files incrementally, and serves
diagnostics/hover/def/completion from cached queries with cancellable
priority (interactive queries before batch ones). `lang test` uses the
reachability graph to run only affected tests; `lang bench` uses the same
build path.

## 3. Frontend design for speed

### 3.1 Lexer

- SIMD structural classification (simdjson-style 64-byte chunk classification
  via SSE2/NEON fallback, compile-time selected) with scalar fallback;
  goal ≥ 1–3 GB/s/core.
- Tokens carry byte offsets only; trivia/comments recorded for formatter
  and doc comments without AST bloat; line/column table built with a single
  exact allocation and `memchr`-fast newline scan.
- All identifiers/strings interned once in a sharded table; hash-based
  comparison (length + bytes, no allocations during compare).
- Error recovery: report one diagnostic per phase deterministically by
  default (option to collect more); bounded diagnostics.

### 3.2 Parser

- Hand-written recursive-descent + Pratt expressions; tables for operator
  precedence; no parser generator (deterministic, fast, good errors).
- Arena AST: flat arrays of node structs indexed by `u32` (SoA/CSR-style
  child lists where hot), selectable field arrays; reusable arenas per
  file; no per-node malloc.
- Items parsed independently (declaration boundary detection with recovery),
  enabling per-item incremental reparse later (start with per-file; item
  granularity is the target once queries are stable). Current implementation
  parses whole modules in parallel waves on `LangParPool` (`--jobs N`) in the
  check driver and loader, preserving deterministic module order; per-item
  parse scheduling remains the target.
- Parse limits: max nesting depth, max tokens, max file bytes; hostile
  input fails cleanly with a diagnostic (`E####`), never overflows.

### 3.3 Name resolution and interfaces

- Resolution per module against imports + prelude; imports form a DAG
  (cycles are errors), so modules resolve in topological parallel waves.
- **Public interface** serialized compactly (binary) and hashed: only
  `pub` signatures, types, trait impls visible to other modules. Private
  items never appear; body edits never change an interface hash unless
  the signature changed.
- Duplicate/private-visibility errors with exact spans; module privacy
  (`pub` required, non-pub is module-private).

### 3.4 Type checker

- Explicit types everywhere; local inference only for obvious cases
  (e.g. integer literal width from context, `let` annotation required for
  non-literal? decide: explicit `Type name = expr;` always) — no HM, no
  global constraint graph. Each item checks independently given interfaces.
- Worklist-free local checks with early exit on first error (per-item
  isolation means an error in one item does not poison others; `--max-errors`).
- Generics: check template once against bounds (bounds are syntactic
  trait names; resolution by name lookup in scope, not search); derive
  obligations as a small list discharged syntactically for static traits.
  Monomorphize lazily per instantiation, cache by `(template, args)`, share
  identical instances; cap instantiation depth/size (`E0343`).
- Traits: static dispatch only; coherence = one impl per `(trait, type)`
  checked by a hash-set lookup, no overlap search over generic impls
  (reject blanket impls at the language level → no solver).
- Effects/services: each function declares `needs { Service }`; a call's
  requirements are a union checked syntactically against the caller's
  declared set; `provide` substitutes at compile time (no dynamic
  dispatch). Effect sets are part of the interface hash.
- Refinement types: predicates evaluated at construction/boundaries with
  SMT when available, runtime checks otherwise; predicate facts collected
  as a local environment for range analysis.

### 3.5 Borrow/origin checker and move/linear checker

- Per-definition local analysis over a CFG of the item (structured
  control flow); tracks: initialized/moved/dropped state per local and
  path, loan origins (scope/parameter/field/arena), view liveness by last
  use (backward liveness), linear consumption on all exits.
- Linear-time over item size using bitsets/interning; no cross-function
  constraint solving. Function-boundary rules are explicit (params borrow
  by default; `mut`/`move` modes; returning views allowed only from
  parameter/global origins or when the single return-origin rule applies).
- Diagnostics with two spans + origin provenance trace; suggestions tested
  as fix round-trips.

### 3.6 IR and verification

- Typed module IR (`BcModule`-like): type table (including generic
  instances, slice/view kinds, layouts), globals table with flags and
  init/fini indices, function table/name table, line/column tables,
  contract descriptors, extern decls, exception/cleanup metadata.
- **Layout engine** is the single source of truth for sizes/alignments
  (compact enums/niche packing, field reorder in release, inline small
  strings, SoA transforms); codegen asserts layouts (`_Static_assert`
  style or object metadata).
- **Verifier** checks every invariant (indices, CFG targets, abstract
  stack, types/signatures, contract/waiver shapes, exception stacks)
  before and after every optimizer pass; fails closed with `E0000`
  internal error context. Decoded IR/codec input is bounds-checked and
  total.
- Optimizer (release only, per-function, verified around each pass):
  const folding/prop, small-function inlining, DCE, copy/scalar
  replacement, proof-backed bounds/overflow check elision from range
  facts, devirtualization of static dispatch, cold/hot splitting hints
  for PGO. Keep passes cheap; expensive whole-program work is opt-in
  (`--lto`, `--pgo`).

## 4. Incremental data model details

- **Stable item identity**: per-file `ItemMap` assigns IDs by name+kind;
  inserting a function elsewhere doesn't shift others' IDs (avoids Salsa's
  classic churn).
- **Dependency slices**: query results store upstream hashes for every
  value read (inputs + other query outputs) so invalidation is precise
  and early cutoff works on values, not just dirty flags.
- **Test reachability**: `tests_for` built from the query graph (which
  definitions a test's execution may touch, conservatively including
  callees/effects); signature changes propagate further than body changes.
- **Compiler version hash**: changes in compiler code/flags invalidate
  cached queries via key component; stored receipts record compiler build
  id for benchmark reproducibility.
- **Store migration**: `store_format` versioned; unknown versions ignored
  with a warning and rebuilt (never misread).

## 5. Error handling and robustness

- Every allocation checked/bounded; inputs (source, store, manifests,
  bytecode) parsed with explicit limits and total functions; fuzz targets
  for lexer/parser/typechecker/borrow/IR/codec/store reader; ASan/UBSan
  clean; TSan-clean scheduler tests.
- No `exit()` from deep code; diagnostics returned via context; phases
  ordered deterministically; one diagnostic by default (fixed phase
  order) to keep agent/tool outputs stable.
- CLI contract: `lang check/build/run/test/verify/fmt/lint/fix/doc/lsp/
  bench/pkg/audit/version`, deterministic `schema_version: 1` JSON where
  documented, exit codes 0/1/2 (101 traps), human output to stderr and
  structured output to stdout.

## 6. Milestones within the compiler

1. Query engine + store + scheduler + minimal language through check.
2. Incremental invalidation classes (body/signature/type/interface) with
   receipt tests at 1M/10M LOC.
3. Parallel frontend (SIMD lexer, per-item check, arena AST) to scale.
4. IR verifier + fast baseline backend (see `05-backends.md`).
5. Release optimizer + LLVM + PGO/BOLT; size profile ELF writer.
6. Tooling on the same APIs (fmt/lint/doc/test/lsp/pkg) and self-hosting
   subset later.
