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
- Runtime micro-optimizations MUST preserve the specified observable
  behavior and memory bounds: `memcpy`/`memset` helpers never read or write
  outside the caller's range, string equality/ordering preserves unsigned
  byte first-difference and length tie-break, bounded channels retain their
  exact logical message capacity, FIFO order, and closed/error semantics
  (inline small-payload storage is an unobservable implementation detail),
  and synchronization fast paths retain ordering, cancellation, poisoning,
  and deadlock diagnostics. Such implementation changes do not alter the ABI
  and require deterministic before/after receipts plus cross-backend parity
  tests.
- Linear lock guards (`MutexGuard[T]`/`RwLockGuard[T]`) lower to shared
  adapter wrappers in native/LLVM builds over the ABI mutex/rwlock
  lock/unlock and `*_guard_get/set` entry points: acquisition, access,
  explicit unlock, and drop-unlock map any negative runtime status or
  write-through-read attempt to a deterministic `R0006` trap; the wrapper
  read-mode tag (bit 62, outside the runtime handle bits 0..50) is stripped
  before runtime calls and never changes raw ABI handles. Drop-unlock runs on
  all scope exits (fallthrough, return, break/continue, error propagation and
  after defers), matching the VM; explicit unlock clears the drop flag.
- Network runtime ABI (`lang_rt_os_net_*`, `lang_rt_os_net_*6`, and
  `lang_rt_os_net_unix_*`) MUST keep socket descriptors explicitly
  caller-owned: creation helpers are nonblocking/close-on-exec with
  `SO_REUSEADDR` (AF_INET) or dual-stack AF_INET6 (`IPV6_V6ONLY=0`) and close
  the new descriptor on option-setup failure; bind/listen/connect/send/recv
  failures never close the caller's socket; `close` is explicit and traps
  abort without implicit cleanup (the OS reclaims descriptors on process
  exit). All waits use bounded monotonic deadlines (`0..65535` ms), payloads
  are capped at `LANG_RT_NET_IO_MAX` (1048576 bytes), specs validate
  exact/header lengths and little-endian i32 fields, IPv6 address fields are
  raw network-order 16-byte values, and malformed/unsupported inputs fail
  closed with negative errno statuses. AF_UNIX helpers cover `socket`,
  `bind`, and `connect` over filesystem paths of 1..`LANG_RT_NET_UNIX_PATH_MAX`
  (107) bytes with no embedded NUL (empty/embedded NUL `-EINVAL`, >107
  `-ENAMETOOLONG`), never unlink paths or create parent directories, and share
  the existing explicit listen/accept/send/recv/close descriptors. DNS
  resolution and IPv6 zone/scope IDs are not performed by the runtime; the
  safe `std::net` module implements bounded deterministic DNS over the socket
  and bounded file-read ABI in safe code.
- The built-in static linker ignores GNU as's implicit undefined
  `_GLOBAL_OFFSET_TABLE_` pseudo-symbol (emitted beside GOT relocations) in
  unresolved-symbol diagnostics while still materializing GOT slots for the
  named target symbols and resolving weak `__lang_bt_meta` to zero when absent.

## §12.5 Layout engine

- The layout engine is the single source of truth for size, alignment, field
  offsets, enum tags/niche packing, small-string layout, and `@repr(c)`
  layout. Codegen and runtime metadata MUST agree with it; codegen emits
  assertions/checks against layout metadata where practical.
- Default Lang layout may reorder fields and pack enum niches in release for
  space/perf; `@repr(c)` disables these (`§11.2`). Reordering MUST preserve
  drop/order semantics (destruction order is declaration order regardless of
  layout) and must be deterministic for the given compiler/target/profile.
- Under `--layout=compact`, source `i8/i16/u8/u16`/`bool` fields and array
  elements MAY use 1/2-byte storage and packed enums MAY use 1/2/4/8-byte
  storage when not `@repr(c)`, extern-reachable, or address-taken; pointers,
  views, `LFIELD_ADDR`/`LARRAY_ADDR`, and extern/repr-c cells MUST stay at
  their full 8-byte native width. Narrow loads MUST restore the canonical
  sign/zero-extended 64-bit operand value and stores MUST truncate to the cell
  width; aggregate copies MUST copy the word-rounded cell, never a partial
  tail. VM/reference semantics MUST remain independent of layout.
- Packed enums encode tag and payload in a deterministic scalar; fallback to
  the declaration/heap representation MUST occur per type for unsupported
  payloads (floats, strings, aggregates, multi-variant 64-bit payloads,
  multi-nullary handle options, malformed tables). Null-handle niche packing
  is restricted to provably non-null handles (`Box`, views, function values),
  never nullable raw pointers.
- Layout facts feed bounds/range/alias analysis; optimized code accessing
  fields must use layout-derived offsets, never ad-hoc duplicated layout
  computation. Native and LLVM DWARF debug metadata for compact aggregates
  MUST describe the concrete compact sizes, member offsets, narrow integer
  types, and array element sizes; declaration layout keeps its existing ABI
  and debug shape. SoA/small-string transforms MUST fail closed and are not
  applied by the current layout pass.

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
  requested; no `.eh_frame`/unwind tables required by default. Debug/dev
  native objects and non-relocatable linked outputs MAY carry non-alloc
  `.eh_frame` plus matching `.eh_frame_hdr` (version 1, pcrel/udata4/datarel
  encodings, final relocated addresses); relocatable output preserves
  `.debug_*`/`.debug_loc`/`.eh_frame` and their `.rela.*` sections while
  omitting `.eh_frame_hdr`. Unsupported or malformed debug/unwind metadata
  and relocations MUST fail closed with a structured diagnostic rather than
  emitting guessed addresses or CFI.
- Native raw-frame backtrace metadata (`__lang_bt_meta`, `LBT1` version 1) is
  ABI-visible to `lang_rt_backtrace_print`: entries carry start/size,
  name/file/line/column and optional CFI streams. Full-CFI tables use flags
  0 (saved-register, return-address and frame-pointer rules must match the
  emitted unwind records); symbol-only tables use flag bit 2 with zero entry
  sizes and rely on a preserved frame-pointer chain. Consumers must reject
  malformed/out-of-range table or CFI offsets instead of guessing frames.
- Direct RISC-V 64 objects and executables emit the same DWARF v4 line/info
  sections and RV64I `.eh_frame` CIE/FDE CFI (return column `x1`/`ra`, CFA
  `sp` at entry then `sp+16`/`s0+16`; `ra` at CFA-8, `s0` at CFA-16) with
  `.eh_frame_hdr` in executables and `R_RISCV_64`/`R_RISCV_32` debug
  relocations in relocatable objects; this backend emits no `.debug_loc`,
  allocated unwind tables, or `LBT1` backtrace metadata, and no
  strip-debug flag exists. Debug sections are retained by default through
  linking and relocatable round-trips.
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
- Store integrity and crash safety: records carry the full content digest and
  are fsynced before success; a torn/malformed trailing record is detected and
  truncated back to the last valid record boundary (never misread, with byte
  count exposed in store stats), corrupt interior records are skipped by scan
  and dropped by compaction, and unknown/bad headers fail open without
  modifying the file. The side index is deterministic (strictly sorted by
  key) and is trusted only after every entry's record header and full payload
  digest verify; otherwise it is discarded and rebuilt from the log. Atomic
  replacement uses unique temp files + fsync + rename + directory fsync;
  stale temp files are cleaned under the exclusive lock.
- Bounded cache: LRU eviction under configured byte budget
  (`LANG_CACHE_MAX_GB`, with explicit `LANG_CACHE_MAX_BYTES` override; invalid
  values MUST fail loudly, not silently fall back), crash-safe atomic writes,
  file locking for concurrent access (shared reader locks for stable
  snapshots, exclusive for writes/repair/compaction, kernel-released on
  process death); eviction and explicit compaction MUST NOT change semantics.
  Store location defaults/project-local `.lang/store` with `--store`/
  `LANG_STORE` overrides. Store scale receipts MUST report the workload and
  host honestly; a 100M-LOC store size/RSS claim requires a full run on the
  required host, not a small synthetic extrapolation.
- Emit/codegen caching must also be deterministic for parallel builds:
  scheduling order must not affect artifacts or diagnostic ordering
  (`§08.5`).

## §12.8 Backends, profiles, and parity

- Profiles: `dev` (default build/run; direct x86-64/AArch64 or optional fast
  dev backend, line tables), release path (`--backend=llvm` with `-O1..-O3`,
  `--lto`, PGO/AutoFDO/BOLT; a literal `--release` flag is planned), `size`
  (`--min-size`; freestanding ELF/no libc, `-Oz`, section GC/ICF/string
  merge), inspection emission (`--emit=ir|ir-json|asm|obj|elf|pie|shared`),
  and later `wasm`. The C backend and `--emit=c`/`--backend=c` were removed;
  inspection output is deterministic and never mutates build caches
  (`plan/05-backends.md` §6).
- Conflicting flags are usage errors (exit `2`); missing optional toolchain
  for release/size is exit `1` with a clear diagnostic, never silent
  fallback to another profile. `--min-size` reports a size breakdown.
- Parity gates: reference interpreter, VM, native dev, and native release
  MUST match on all conformance tests (stdout/stderr/exit/trap frames) and
  property/differential suites (`plan/06-safety.md` §6). Size profile output
  `--min-size` hello ≤ 4 KiB and ELF inspection tests (no `.eh_frame`, no
  RTTI, no unused sections) are gates in `spec/budgets.toml`.
- Cross-compile: emitting objects/asm for Linux x86-64, AArch64, and RISC-V
  64 is supported (RISC-V 64 directed by `--target=riscv64...`; the ABI v6
  shared runtime `src/runtime/librt_riscv64.S` supports RISC-V shared-runtime
  executable builds and exports the same 220 `lang_rt_*` symbols), and the
  built-in linker links Linux ELF64 x86-64/AArch64/RISC-V 64
  objects/archives for all supported output kinds (static executable, PIE,
  shared, dynamic, relocatable) without a host cross-linker; `lang link
  --target=<Linux triple>` enforces the expected input machine.  macOS/Darwin
  and Windows targets are explicitly unsupported and rejected with a loud
  diagnostic rather than emitting guessed output.  `--sysroot DIR` is passed
  to external compiler driver invocations (for example the LLVM backend) and
  validated as a readable directory.  See `docs/build.md` and `docs/tcb.md`.
