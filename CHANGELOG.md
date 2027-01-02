## Unreleased

- Data-format/regex/compression stdlib slice (task #86): `stdlib/regex.lore` extends Unicode property tables to supplementary-plane practical scripts/categories (`Deseret`, `Osage`, `Adlam`, `Warang_Citi`, `Old_Italic`, `Gothic`, `Old_Hungarian`, `Old_Turkic`, `Linear_B`, `Cypriot`, `Cherokee`, `Armenian`/`Georgian`/`Ethiopic`/`Runic`/`Tamil`/`Telugu`/`Kannada`/`Malayalam`/`Bengali`/`Gurmukhi`/`Gujarati`/`Oriya`/`Sinhala`/`Myanmar`/`Khmer`/`Lao`/`Tibetan`, supplementary `L`/`N`/`Nd`/`P`/`S`/`M`, `Cf`/`Format`, supplementary `Han`), adds multi-code-point `(?i)` folding expansions on literals/backreferences (`ß`/`ẞ`->`ss`, ligatures, Armenian/Greek expansions) and bounded 64-byte positive/negative lookbehind with variable-width/nested bodies, captures and explicit step/resource errors; `stdlib/unicode.lore` `to_lower`/`to_upper` now cover Unicode 16 simple mappings across BMP/supplementary scripts; `stdlib/compress.lore` adds streaming zstd encoder/decoder states (`ZstdEncoder` rolling 64 KiB history/8192-byte blocks, `ZstdDecoder` incremental frame/block/checksum/concatenation handling) with dictionary support and fail-closed error codes; `stdlib/csv.lore` adds resumable incremental chunk-feed `CsvFeedReader` and writer policy (`csv_writer_configured_policy` escape/doubled-quote/quote-all) with `CSV_ERR_STATE`; `stdlib/toml.lore` adds in-place `TomlDom` builders and normalized local date-time/local time range schema rules with merge conflict detection. Added VM/native drivers and Python interop tests for all new cases, updated docs/spec/inventory (`794` audited APIs)/regression baseline/task.
- Self-hosting bootstrap milestone (tasks #119/#120/#121): the Lore-written
  stage0 frontend and x86-64 ELF backend now compile the full
  `bootstrap/src/stage0.lore` and `bootstrap/src/backend_x64.lore` self-sources
  through the Lore pipeline into deterministic static Linux x86-64 ELF stage1
  compiler binaries; native `stage1_stage0` execution matches host stage0
  artifacts across all modes/sources, `stage1_backend` reproduces both stage1
  ELFs byte-for-byte (stage2 == stage1 fixpoint), and `stage1_stage0` is
  independently emulator-validated on a tiny virtual source. The bootstrap
  subset adds ignored `pub` markers, bitwise/shift operators (`<< >> & ^ | ~`),
  blob-backed backend instruction/fixup tables with chunked text/ELF
  assembly, adaptive deterministic heap sizing, and raised runtime file-read
  caps (4 MiB). Dual stdlib compilation covers the bootstrap-visible
  `bootstrap/stdlib/encoding.lore` + probe bundle across host/stage0/stage1
  with emulated/native ELF execution while every full `stdlib/*.lore` file
  outside the subset fails closed with deterministic registered diagnostics
  and stage1 parity. The independent Python emulator adds bitwise/shift opcode
  support and sparse large-bss regions; lock pins `--no-cache` builds and
  updated source/subset hashes; docs/spec/task/plan records the exact scope
  and remaining gaps.

- CSV configurable reader slice (task #86): `stdlib/csv.lore` adds `CsvConfig`/`csv_config_new`/`csv_reader_configured` with delimiter, quote, escape byte, doubled-quote policy, `CSV_EOL_ANY`/`LF`/`CRLF` newline policy, optional header consumption/exposure, strict malformed-quoting detection (`CSV_ERR_UNTERMINATED_QUOTE`/`UNQUOTED_QUOTE`/`CHAR_AFTER_QUOTE`/`DANGLING_ESCAPE`/`BARE_CR`/`BARE_LF`) with exact byte and 1-based line/column offsets and sticky errors, configurable `field_count_with`/`field_at_with`, `csv_validate`, and `csv_reader_from_read[R: io::Read]`; legacy `csv_reader_new`/field/row APIs retain lenient comma/double-quote defaults, and configured strict readers round-trip default/custom writer output. Added `driver_csv_config.lore`, VM/native/Python `csv` interop (custom dialect escape/no-doubling/CRLF, default CRLF/header/multiline, malformed offsets, >64 KiB streaming and tail error) and updated docs/spec/inventory (`717` audited APIs)/regression baseline.
- Generic `Option`/`Result` callback combinators (task #83):
  `prelude::option_map/map_or/and_then/or_else/filter/flatten/ok_or_else` and
  `result_map/map_err/and_then/or_else/map_or/unwrap_or_else/
  unwrap_err_or_else` with consuming `move` receivers/fallbacks and
  move-correct payload forwarding for Copy, `str`, aggregate, and drop-typed
  payloads. Function-value signatures now accept owning aggregate payloads
  and generic type parameters alongside scalar/`str`/`f64`/void, with
  monomorphized generic callbacks and trait-bound checks; `Box`/linear,
  view, pointer, trait-object, and nested function signatures stay E0200
  fail-closed and RISC-V enum/aggregate combinators stay E0000 fail-closed.
  Added VM/direct/fast/ARM64/LLVM/compact/min-size parity tests, conformance
  positive/negative fixtures, trap/cleanup/generic-function-value coverage,
  docs/spec/feature updates, prelude budget review (30→44), safety inventory
  refresh and regression baseline update; also reject native tail calls that
  pass frame-local address arguments (`src/ir/tailcall.h`).

- Compact aggregate layout slice (task #63): `--layout=compact` now packs
  `bool`/`i8`/`i16`/`u8`/`u16`/packed-enum fields and array elements into
  aligned 1/2/4/8-byte native cells across direct/fast x86-64 and AArch64
  (signed/unsigned narrow loads, word-rounded copies, address/extern/repr-c
  pinning) and narrows LLVM struct/array storage with boundary trunc/sext/zext;
  enum packing adds narrow 8/16-bit and multi-payload FIELDS, single-variant
  64-bit payloads, and null-handle NICHE64 packing for non-null `Box`/view/fn
  options with safe per-type fallback; direct/fast/ARM64 and LLVM DWARF now
  describe compact sizes, offsets and narrow integer types; expanded
  `LangIrLayoutStats`/IR-JSON layout receipts; added
  `tests/backend/test_layout_compact.py` and unit coverage for narrow cells,
  packed/wide/niche enums, pinning, traps, ownership/uninitialized negatives,
  and RISC-V fail-closed behavior; docs/layout.md and spec/runtime.md updated.

- Stdlib API cleanup slice (task #90): added canonical monomorphized generic
  `core::min/max/abs/clamp/sign/copy_value/swap_pair` and
  `math::gcd/lcm/pow`, plus slice-view `format::concat_slice`,
  `csv::format_row`, `json::array_values`/`object_entries`, and
  `toml::inline_table_entries`; 37 width/arity-suffixed wrappers remain
  accepted with `@deprecated` (19 core/math wrappers with mechanical
  `lang fix --rule migration` replacements, 18 arity wrappers with documented
  call-shape migrations). Migrated in-tree drivers/examples/stdlib callers,
  added deterministic `scripts/stdlib-api-inventory.py` report/table (470
  matched APIs: 37 deprecated, 433 active justified) with `--check-doc`
  test coverage, compatibility positive/negative/migration fixtures, updated
  `docs/stdlib.md`/`spec/stdlib.md`, refreshed safety inventory (634 APIs)
  and regression baseline.
- Lint/fix semantic and overlay upgrade + compatibility corpus: loader now accepts in-memory overlays and exposes deterministic content/module hashes (`lang_program_load_source_overlays`, `lang_program_module_hash`, `lang_program_content_hash`); lint resolves imported modules through the overlays, runs the merged program's semantic pass, and adds type-aware `W0106` redundant cast with a suffix-only structured fix and `redundant-cast` fix rule; `lang fix` accepts `--apply`; LSP diagnostics/code actions pass all open documents as overlays and background diagnostic jobs snapshot open overlays so unsaved imported changes invalidate deterministically; added `tests/compat/` positive/negative/migration corpus with `test_compat.py`, `spec/stability.toml`, `docs/stability.md`, and `docs/migration.md` (schema-versioned tiers, deprecation cycle, and migration guide); new unit/CLI/LSP/conformance receipts.

- Bounded `@derive(Copy)` / `@derive(Eq)`: closed non-macro derivations on non-generic struct/enum declarations with deterministic declaration-order expansion, bounded recursive eligibility checks (depth 64), `E0001` attribute/duplicate/unsupported/target diagnostics and `E0200` ineligible-field/generic/recursive/underived-equality diagnostics with spans. `@derive(Copy)` integrates with the ownership Copy marker; `@derive(Eq)` adds structural `==`/`!=` for derived structs/enums across the VM, IR, direct/fast x86-64, ARM64, LLVM, and compact layouts, including nested aggregates, enums with payloads, and tuples of derived types. Added conformance/unit/VM/backend tests, grammar/spec/feature/docs updates (`docs/derive.md`), and task receipts.

- Auditable status reports and `--no-cache`: `lang report <proof-status|safety-status|compile-speed|performance> [--json] [--from PATH] [--waivers PATH]` summarizes deterministic proof/audit/benchmark artifacts as schema-version-1 JSON or text with source paths and SHA-256 digests, no timestamps, exit `1` on source failure, and registered `E0350`/`E0351` diagnostics (exit `2`) for missing/malformed artifacts. Added `--no-cache` to `check`/`build` (no persistent store reads/writes, identical diagnostics/output bytes), gate checks/report generation from existing artifacts, `tests/cli/test_reports.py` JSON/text/help snapshots and failure/side-effect/determinism coverage, and updated walkthrough/spec/task docs.

- Direct x86-64 `--min-size` binary size: immutable string descriptors are emitted in RODATA in the size profile, so read-only-only programs need a single R+X PT_LOAD with no R+W page; the min-size writer also aligns the shared R+X file base to the largest code/rodata section alignment and honors data-section alignment. Freestanding `hello --min-size` shrinks from 4112 B (two PT_LOADs, 16-byte RW page) to 248 B, closing the 4096 B budget; `DirectX64SizeStats` reports `output_rodata_bytes=22`, `output_data_bytes=0`, `output_image_bytes=120`, and `tests/backend/test_min_size.py` asserts the 4 KiB budget with determinism/one-segment/run parity while `test_size_pass.c` covers RODATA alignment padding. Docs and the quick runtime-bench receipt/budget evaluation are updated (`binary_size` claim now passes; runtime/memory claims remain false).

- Tuples end-to-end: `(T1, T2, ...)` structural tuple types, literals, `.0`/`.1` element access (including chained indices and element assignment), tuple patterns/destructuring, structural `==`/`!=` for comparable element types with explicit `E0200` rejection of ordering/unsupported equality, implicit `Copy` iff all elements are `Copy`, move/linearity/ownership/drop handling, generic tuple monomorphization, and IR/VM/direct/fast/ARM64/LLVM parity. Empty/single-element tuple syntax is rejected with `E0001`, wrong arity/index with `E0201`, named tuple field access with `E0100`, and tuple moves with `E0301`. Added conformance/VM/backend/differential tests, grammar/spec updates, and `docs/tuples.md`.

- Native raw-backend extern-C aggregate ABI marshalling: shared `src/backend/ext_abi.h` classification plus SysV x86-64/AAPCS64 register/stack aggregate parameter and return lowering on direct x86-64, fast x86-64, direct ARM64 and fast ARM64 (1–16 byte integer/bool arrays and structs, nested aggregates, unsupported larger/float aggregates diagnosed); `lang build` accepts extra C objects/archives for executable linking on raw backends, and `test_array_returns.py` covers real C-helper interop parity across all backends. `docs/array-returns.md` and `docs/build.md` updated.

- AArch64 runtime completion: per-thread exact-size allocator magazines (32 classes <=512 B, 16 cached blocks/class, cached flag/double-free safety, atomic heap stats, flush on thread/worker/timer exit) and condvar/untimed-channel wait-graph edges with speculative lock-chain cycle detection match x86-64; new `selftest_arm64.S` magazine mode `m` and `wfg_arm64.S` condvar/channel/timed modes bring `test_librt_arm64.py` to 18 modes. `docs/librt-abi.md` updated.

- Trait objects and complete generic-trait frontend: `dyn Trait` parses/typechecks and monomorphizes through a closed-world tagged-enum/vtable dispatch representation covering VM, direct/fast x86-64 and ARM64, and LLVM; blanket impls resolve through bounds/method lookup with overlap and orphan diagnostics; explicit method type arguments, generic trait default bodies and associated-type projections are covered by conformance/VM/differential/unit tests. Object safety rejects generic/associated-type/supertrait/generic-method trait objects with `E0200`; IR exhaustive-match fallthrough and implicit-return emission fixed for generated dispatch helpers. Docs/spec updated.

- Generic-trait frontend slice (partial): associated-type projections through generic bounds (`U::Assoc`) resolve in sema and monomorphization, generic trait default method bodies attach with substituted signatures, explicit method type arguments are accepted in call syntax and specialization, orphan impls of foreign trait/foreign type are rejected with `E0200`, and specialized impl instances no longer conflict with their generic template. Trait objects (`dyn Trait`), blanket impls and full dynamic dispatch remain follow-up.

- Built-in linker TLS, versioned ET_REL and `.bss` GC: x86-64/AArch64 now merge `.tdata`/`.tbss` into deterministic TLS layouts with PT_TLS program headers and local-exec relocations (`R_X86_64_TPOFF64`/`TPOFF32`, `R_AARCH64_TLSLE_ADD_TPREL_HI12`/`LO12_NC`), preserve TLS sections/relocations for `--relocatable`, parse/propagate `.gnu.version` metadata and version definition/reference tables for versioned ET_REL inputs and named `name@VERSION` bindings, and support `.rela.bss` in GC/relocatable output while keeping structured diagnostics for unsupported dynamic TLS/versioned dynamic cases. New `tests/build/test_linker_gaps.py` covers TLS image/relocations, versioned ET_REL metadata and `.bss` GC; `docs/link-pipeline.md` updated.

- x86-64 runtime allocator magazines and complete wait-for graph: per-OS-thread exact-size magazines (32 classes up to 512 bytes, 16 cached blocks/class) bypass the global heap lock on hot small alloc/free paths while preserving safe double-free/str_free/heap_stats and flushing on thread exit; untimed condvar waits (via associated mutex owner) and blocking channel send/recv now publish wait-graph edges with speculative cross-type cycle detection (`-EDEADLK`), while finite timeouts still return `-ETIMEDOUT`. New `tests/runtime/wfg_x64.S` modes (`c`,`h`,`r`,`t`) bring `test_librt.py` to 49 modes; `docs/librt-abi.md` updated.

- AArch64 runtime parity with x86-64 hardening: extended wait-for graph (untimed mutex/RwLock/once/join with 4096-hop walk and cancelled-node chain break), RwLock writer/reader TCB tracking, `-EOWNERDEAD` poisoning and reader turnstile, per-local-queue scheduler cache-line spinlocks for enqueue/steal, and large-free `madvise(MADV_DONTNEED)` trimming; new `selftest_arm64.S` mode `h` covers poisoning/recovery, turnstile order, rwlock/mutex/once wait-cycle diagnostics and cancel+join non-false-deadlock. `docs/librt-abi.md` updated.

- Fixed-array C ABI and type-system cleanup: `extern "C"` parameters/returns of fixed-size arrays are accepted and lowered with x86-64 SysV/AArch64 APPCS aggregate coercion on the LLVM backend (plus VM clear `E0200` for bodyless C calls and updated frontend/conformance coverage); unsized `T[]` views remain rejected in extern signatures, stale `Box[T]`/recursive-aggregate blocker notes are removed across docs/specs, and `test_array_returns.py` gains LLVM C-interop coverage. Direct/fast/ARM64 raw C-ABI aggregate marshalling remains documented as a follow-up.

- Pure-Lang `std::os` OS/process surface: `stdlib/os.lore` plus 13 `os_*` builtins (`args_count`, `arg`, `env`, `env_exists`, `exit`, `cwd`, `chdir`, `file_exists`, `file_read`, `file_write`, `file_remove`, `wall_time_secs`, `wall_time_ns`) across the VM, direct/fast x86-64 and ARM64 backends, LLVM, and the shared x86-64/AArch64/LLVM runtimes (runtime ABI surface grows additively to 160 exported symbols); `lang run file [args...]` forwards argv, `os_exit` unwinds with a process status distinct from `main`, and tests cover VM/native drivers, exit codes, args, env, file round-trips and wall clock. `docs/stdlib.md` and `docs/librt-abi.md` updated.

- x86-64 runtime wait-graph, rwlock and scheduler hardening: the wait-for graph now tracks untimed rwlock/once waits alongside mutexes and joins (4096-hop walk, cancelled nodes break the chain so cancel+join races do not report `-EDEADLK`), rwlocks gain writer/reader TCB tracking, `-EOWNERDEAD` poisoning when a writing thread exits, a reader turnstile (`RW_TURN`), and owner-checked unlock; the scheduler uses per-local-queue cache-line spinlocks for enqueue/steal, and large frees return pages with `madvise(MADV_DONTNEED)`. `docs/librt-abi.md` records the x86-64/AArch64 split and remaining limitations; `tests/runtime/test_librt.py` (45 modes), receipt/ABI v6 147-symbol checks and shared-runtime/ARM64 tests pass.

- LLVM PGO profile aggregation: repeated `--pgo-profile` flags (or `pgo_extra_profiles` in the pipeline API, up to 64) in `--pgo=use` linked builds are merged with `llvm-profdata merge -sparse` before `-fprofile-instr-use`, enabling profiles from separate builds/binaries; missing/extra failures fall back cleanly, tests and docs updated.

- LLVM shared-library output kind: `LANG_LLVM_OUTPUT_SHARED` / `lang build --backend=llvm --emit=shared` links ET_DYN `.so` images with `-shared -fPIC`, shared runtime object and `LANG_LLVM_EMIT_SHARED` IR (no C main wrapper, global constructors), supports PGO use/AutoFDO/LTO while rejecting PGO generation/training and BOLT, and accepts Lang source without `main`; `test_build_cli.py` verifies deterministic ET_DYN output and callable Lang functions via `ctypes`, and `docs/llvm-pipeline.md` documents it (also correcting the stale `lang_build_llvm_file` limitation).

- Compact native cells on fast ARM64 and fast x86-64: all four native backends now consume `LangIrNativeSlot` widths/offsets for array/struct construction, element/field access, copies and address lowering; fast x86-64 adds narrow load/store templates and disables the 8-byte struct-get fusion for narrow fields, while fast ARM64 uses the shared narrow ARM64 load/store encoders. Compact parity tests cover all backends.

- Compact native cells on direct ARM64: array/struct construction, element/field access, copies and field/array address lowering use `LangIrNativeSlot` offsets/widths via new narrow ARM64 load/store encoders (`ldrsw`/`ldr w`/`str w`/`ldrb`/`strb`), matching direct x86-64 compact parity; `test_build_cli` compact fixture now covers signed `i32` and `bool` arrays on VM/direct/fast/ARM64/LLVM.

- LLVM emitter debug fidelity: payload enums now emit a `DW_TAG_variant_part` with per-variant union/member DIEs and discriminator, non-address-taken scalar parameters/locals get `llvm.dbg.value` SSA updates, source column locations are emitted, and `LANG_LLVM_EMIT_SHARED` marks library IR for shared output with constructors; `tests/unit/test_llvm_emit.py` and `docs/llvm-pipeline.md` updated.

- Compact native heap cells: `--layout=compact` now plans 1/4/8-byte native heap cells via `LangIrNativeSlot`/`lang_ir_native_*` (aliased/extern-exchanged types pinned to 8 bytes, word-rounded struct cells, packed DWARF member offsets), and the direct x86-64 backend consumes them for array/struct construction, element access, struct get/set/field-address and aggregate copies; vectorizer loops require 8-byte element cells. ARM64 encoder narrow load/store helpers added for the next slice. Layout stats, docs and `arm64_harness` encoding checks updated.

- Fast x86-64 completion slice: `--min-size` now wires the compact no-section-table executable path for inline-runtime builds (`--emit=elf` too, including `lang_build_fast_file_runtime`), pinned local constants are rematerialised after clobbers instead of spilled/reloaded, branch fallthrough retains live register copies, and simple global loads are forwarded, with new receipts in `FastDevStats`; `tests/backend/test_fast_dev.py` and `docs/fast-dev.md` updated.

- Direct x86-64 vectorizer: packed checked signed `i64` multiply (full 128-bit product overflow detection with R0002 parity, scalar tail), nested/chained integer expression trees up to 32 nodes with per-op trap checks, and fixes for packed `i64` right-shift on large magnitudes, negative `i32` result sign-extension, and unused trapping temporaries being dropped. `f64` reductions stay scalar with evaluation-order/NaN rationale documented; `tests/backend/test_vectorize.py` and `docs/vectorize.md` updated.

- Fast ARM64 parity and diagnostics: every `LangIrOp`/`LangIrBuiltin` has an explicit lowering matching direct ARM64 (new opcode-coverage tests compare enumerations against switch cases), shared-runtime trap strings and `__lang_rt_init` stack handling are fixed so R0001-R0005 first lines match standalone/shared/PIE, and remaining unsupported paths are defensive (`~` on `f64` is sema/IR rejected) with E0000 diagnostics naming the op. New `tests/backend/fast_arm64_ops.lore` and opcode/bt-meta/determinism checks expand `test_fast_arm64.py`; `docs/fast-arm64.md` documents that linked debug/unwind sections still require shared linker debug-section support.
- stdlib breadth increments (pure Lang, VM + native): `stdlib/compress.lore`
  adds RFC 1951 fixed-Huffman DEFLATE encode, stored/fixed-Huffman decode and
  RFC 1950 zlib framing with Adler-32 checksum validation (`zlib_compress`,
  `zlib_decompress`, `zlib_is_valid`, `deflate_fixed_*`), cross-checked with
  Python `zlib`; `stdlib/blake3.lore` now implements full multi-chunk BLAKE3
  hashing (up to the fixed 256-chunk/256 KiB tree stack) and a streaming
  `Blake3State` init/update/final API plus `blake3_chunk_raw`;
  `stdlib/collections.lore` adds `VecU32`, `MapString`, slot/element iteration
  helpers for existing containers; `stdlib/unicode.lore` adds
  `utf8_replace_invalid`, `utf8_chunk_prefix_len`, `utf8_byte_len`,
  codepoint predicates, `capitalize`, `swap_ascii_case` and `grapheme_at`;
  `stdlib/time.lore` adds `epoch_seconds_from_datetime`, `elapsed_since_ms`
  and `sleep_seconds` (no os/process module is provided because no such
  builtins exist; documented honestly). Drivers (`compress`, `blake3`,
  `containers`, `unicode`, `time`), harness expectations, Python zlib
  interop test, `docs/stdlib.md` and Limitations are updated.

## Unreleased

- Match patterns: float literal patterns (`1.5`, `2.25f32`) and nested
  positional struct patterns (`Point(x, 0)`, including inside enum payloads)
  across parser/sema/mono/IR/VM; lowered through existing IR F64 equality and
  `struct.get` ops so direct/ARM64/fast/LLVM inherit parity with no emitter
  changes. Float comparisons use IEEE equality (NaN never matches, `-0.0 ==
  0.0`, `f32` suffix narrows); struct patterns require one sub-pattern per
  field in declaration order (`E0201`), type-checked per field (`E0200`),
  with unknown structs `E0100`. Spec §05.8, grammar, docs, features, new
  `tests/conformance/patterns_struct_float.lore` plus error fixtures and
  frontend/VM unit tests; `err_pattern_float.lore` retired (float patterns
  now accepted). `goto`/arbitrary statement labels remain deferred (§05.11).
## Unreleased

- stdlib breadth (pure Lang, VM + native, no libc): new `stdlib/time.lore`
  with proleptic Gregorian calendar conversions/formatting, UTC epoch-seconds
  formatting, and monotonic clock/sleep wrappers; `stdlib/io.lore` gains the
  functional buffered `StringWriter` and immutable `StringReader`
  (`read_line`/`read_until`/`parse_i32`) helpers; `stdlib/compress.lore` gains
  a bounded-window LZ77/LZSS token codec (documented as not DEFLATE);
  `stdlib/unicode.lore` gains UTF-8 error offsets, simple Latin-1/Greek/
  Cyrillic case mapping and approximate UAX #29 grapheme helpers;
  `stdlib/hash.lore` gains incremental init/update/final state for
  FNV-1a/DJB2/CRC-32/Adler-32; `stdlib/collections.lore` gains `VecI64`;
  drivers (`driver_time.lore`, plus io/hash/compress/unicode/containers
  extensions), docs/stdlib.md limitations and the expected 22-module list are
  updated and covered by `tests/stdlib/test_stdlib.py` on VM and native.

- String interpolation format specifiers and f64 holes: `{expr:spec}` with
  `[<|>|^][0][width][.precision][d|x|X|b|o|f]` (alignment, sign-aware zero
  padding, width, digit/fraction precision, decimal/hex/binary/octal
  integers, fixed/decimal f64, deterministic `nan`/`inf`/`-inf`). `f64` holes
  without a spec use the deterministic plain formatter. Sema resolves specs
  to linked Lang helpers; the un-sema'd VM handles the same grammar in C, so
  VM/direct/fast/LLVM agree without IR/backend emitter changes. `f32` remains
  `E0200`; malformed/unsupported specs are `E0001`. Spec §01.5, docs,
  `tests/conformance/string_format_specs.lore`, updated interpolation
  fixtures, and frontend/VM unit tests.

- Byte string literals `b"..."`: parser desugars decoded bytes (string escapes,
  raw `\xNN`, UTF-8 `\u{...}` encoding) into fixed `u8[N]` array literals,
  giving them documented byte-array type semantics across VM/IR/native with
  no backend changes. Spec §01.5, `tests/conformance/byte_strings.lore`, and
  frontend/VM unit tests added.

- `runtime`: ABI v6 unbuffered rendezvous channels (`capacity == 0`) on both
  x86-64 and AArch64 (`chan_create(0)`/`chan_create_typed(0, n)` now hand off
  sender/receiver directly through a single in-flight ring slot, with
  blocking send, parked-receiver `try_send`, atomic retraction on
  timeout/cancel/close, and close waking rendezvous senders before draining
  active claims). Added `rendezvous` coverage to `tests/runtime/v5_x64.S`
  (run by `test_librt.py`) and updated the ABI docs; 147 exports unchanged.
- fast ARM64 backend backtrace and cast fixes: trapping functions now emit
  shadow-frame descriptors and push/pop frames (inline helpers standalone,
  `lang_rt_frame_push`/`pop` shared), print symbolized innermost-first
  `  at fn (file:line:col)` frames from `R0001`-`R0005` trap blocks, and emit a
  relocated global `__lang_bt_meta` (`LBT1`) table for raw backtrace
  symbolization in standalone/shared links. Fixed missing zero compare
  in signed-to-unsigned checked narrowing casts (spurious `R0002` on valid
  casts), verified with expanded conformance parity (`cast_checked_ok`,
  `string_format_specs`, byte strings/chars/compound assignment/slices/
  generics/traits and trap fixtures) under qemu-aarch64-static, plus
  `tests/backend/fast_arm64_bt.lore` and backtrace coverage in
  `test_fast_arm64.py`/`test_backtrace_native.py`.
- fast ARM64 backend gap closure: standalone objects/executables now emit
  deterministic DWARF v4 `.debug_line`/`.debug_info`/`.debug_abbrev`/
  `.debug_str` and `.eh_frame` (plus `.eh_frame_hdr` for executables) with
  function ranges, return types and AArch64 prologue CFI; added
  `tests/backend/fast_arm64_more.lore` covering nested fixed-size aggregates,
  field/index access, richer pattern matching/control flow, strings/casts/
  builtins and all compact enum layouts (`PACK_BOOL`/`PACK_WORD32`/
  `PACK_FIELDS`), with qemu parity vs direct AArch64 under decl/compact/
  min-size and expanded conformance fixtures; docs updated.
- Direct x86-64 packed `u64` multiply vectorization: SSE2 `pmuludq` cross
  terms (`a_lo*b_lo + ((a_hi*b_lo + a_lo*b_hi) << 32)` modulo 2^64) plus a
  matching scalar-tail `imulq`, with O0/O1/O2 differential parity and
  odd-tail coverage in `tests/backend/test_vectorize.py`. Signed `i64`
  multiply overflow checks still stay scalar.

- Direct x86-64 `-Oz` mask/divmod identity folds (`x & -1`, `x | -1`,
  `x / 1`, `x % 1`) are counted in `isel_peepholes` /
  `isel_peephole_saved_bytes` with min-size execution parity in
  `tests/backend/test_direct_ssa_dwarf.py`; direct ARM64 encoder peepholes
  also elide same-operand `and`/`orr`/`eor`, `and #-1`, `and #0`, and
  `eor #0`, covered by the expanded `tests/backend/test_arm64_direct.py`
  QEMU/x86-64 parity fixture.

- Direct x86-64 packed `i32` multiply and `shl` vectorization: `pmuludq`
  plus sign-correction terms computes signed 32x32->64 products per lane and
  a `pcmpeqd`/`movmskpd` range check traps `R0002` on overflow (scalar tail
  uses `imull`/`jo`); `i32` `shl` and masked `add`/`sub` lanes now restore
  canonical sign-extension after the 32-bit mask. `tests/backend/test_vectorize.py`
  covers packed multiply, odd-tail multiply, packed `shl`, and multiply trap
  parity.

- Direct x86-64 `-Oz` same-operand SSA identity folds (`x & x`, `x | x`,
  `x ^ x`, `x - x`) and multiply-by-zero elision are counted in
  `isel_peepholes` / `isel_peephole_saved_bytes`; `tests/backend/test_direct_ssa_dwarf.py`
  checks receipts and execution parity.

- Direct ARM64 encoder peepholes elide self-moves, zero immediate add/sub,
  and zero-count shifts, with expanded QEMU/x86-64 parity fixtures for
  >8-word array/struct copies and nested aggregate field updates in
  `tests/backend/test_arm64_direct.py`.

- Direct x86-64 packed signed right-shift vectorization: `i32` arithmetic
  `shr` uses packed `psrad` over canonical sign-extended slots and `i64`
  arithmetic `shr` emulates the 64-bit sign fill with `psrlq` + `pshufd
  $0xB5` + `psllq` + `por`, with matching scalar tail (`sar`) semantics;
  `tests/backend/test_vectorize.py` covers negative lanes and odd tails.

- Direct x86-64 `-Oz` peepholes with receipts: SSA identity folds (`+0`,
  `-0`, `|0`, `^0`, `&0`, `*1`, shift by 0) are elided before instruction
  emission in size mode, and the encoder elides self-moves and shift-by-zero,
  all accounted for in `isel_peepholes` / `isel_peephole_saved_bytes`.
  `tests/backend/test_direct_ssa_dwarf.py` verifies receipts, code size and
  executable parity.

- Direct x86-64 DWARF lexical scopes now coalesce equal-range locals into a
  shared `DW_TAG_lexical_block` DIE (matching direct AArch64), covered in
  `tests/backend/test_direct.py`; `.eh_frame`/`.eh_frame_hdr` allocation and
  object debug `.rela.*` sections remain documented gaps.

- Built-in ELF linker: shared/dynamic output now emits default/weak symbol
  version metadata (`.gnu.version`, `.gnu.version_d`, `.gnu.version_r`,
  `DT_VERSYM`/`DT_VERDEF`/`DT_VERDEFNUM` and per-dependency weak
  `DT_VERNEED`/`DT_VERNEEDNUM`) while keeping generated libraries loadable
  by the dynamic loader; docs refreshed for remaining limitations.
- `llvm` debug metadata: real DWARF variable/type DIEs in emitted IR
  (`DIBasicType`, `DIDerivedType` pointer/member, `DICompositeType` struct/
  array/enum, `DIEnumerator`/`DISubrange`), `DILocalVariable` +
  `llvm.dbg.declare` for named parameters/locals, and full
  `DIFile(filename, directory)` source path handling that stays deterministic
  for identical inputs; verified with `llvm-dwarfdump --debug-info`.
- `llvm` multi-module links: `lang_llvm_pipeline_link`/`lang build
  --backend=llvm` now accept multiple Lang source inputs directly (library
  modules without `main` lower via `lang_ir_lower_library_module` and emit
  with `LANG_LLVM_EMIT_LIBRARY`; `__lang_bt_meta` is `weak global`; duplicate
  `main` is rejected before clang), and AArch64 `--emit=obj|asm` works with no
  AArch64 linker.
- `llvm` structured fallback: report gains `pgo_detail` and
  `autofdo_detail` tokens (`disabled`, `not_run`, `instrumented`, `trained`,
  `trained_no_profdata`, `profile_written`, `profile_used`,
  `profile_unavailable`, `profile_rejected`, `failed`); missing/unreadable/
  empty PGO-use, AutoFDO and BOLT profiles are treated uniformly and
  `.o`/`.dylib` suffix classification was fixed.

- `ir/layout`: enable `LANG_IR_ENUM_PACK_FIELDS` bit-field encoding for
  multi-payload `bool`/`i32`/`u32` enums when payload bits plus tag bits fit in
  64 bits; expose payload width/shift/tag-shift metadata and lower FIELDS in
  direct x86-64 stack+SSA, direct AArch64, fast x86-64/AArch64, and LLVM with
  matching tests.
- `ir/optimize`: extend scalar replacement of aggregates to non-escaping local
  fixed-size scalar arrays with constant indices, in addition to local structs;
  now also flattens nested struct/array fields hierarchically across cleanup
  rounds, handles direct field writes and constant-index array writes, and
  rejects escaped/derived-struct stores conservatively.
- `ir/min_size`: broaden the dead pure-expression trap proof with known
  constant comparisons and integer bitwise/NOT evaluation, plus signed/unsigned
  constant shifts with R0002 negative/out-of-range count checks; keep fail-closed
  behavior for possibly trapping ops.
- `ir/layout`: add `lang_ir_layout_field_span` to consume compact layout
  metadata (field byte offset plus natural size/alignment) for native
  byte-addressable backends, with compact-layout unit tests.

# Changelog

All notable changes to the Lang compiler and standard library are recorded in
this file. The project follows semantic versioning once it leaves the
`0.0.1-scaffold` stage; until then, entries are grouped under the current
scaffold version and date.

## [0.0.1-scaffold] — 2026-12-31

### Added
- `ir/min_size`: prove additional dead pure expressions with unknown operands
  removable when the literal RHS makes the op trap-free (`x+0`, `x-0`, `x*0`,
  `x*1`, `x/1`, `x%1`, and in-range literal shifts), preserving evaluation and
  all R0002/R0003 trap cases; add idempotence and trap-preservation unit tests.
- `ir/optimize`: add DUP-fed self-operation peepholes (`DUP; AND/OR` identity,
  `DUP; SUB/XOR` typed zero, `DUP; EQ/NE/LT/LE/GT/GE` constant bool) that keep
  operand evaluation and leave trapping `DUP; ADD/MUL/DIV/MOD` untouched, with
  stats, verifier, idempotence and O0..O1 execution parity tests.
- `ir/optimize` tests: add SRA fail-closed coverage proving dynamic array
  indexing and escaping aggregate arguments are not scalar-replaced; document
  remaining layout/native-packing and SRA gaps in `docs/layout.md`.

- Direct AArch64 signed-to-unsigned integer casts now compare the source before
  trapping negatives, fixing spurious `R0002` traps (e.g. `i64 -> u64` and
  f64 formatter helpers) and matching the other backends.

- LLVM pipeline gap closure: new `lang_llvm_pipeline_link` (alias
  `lang_llvm_pipeline_build_multi`) entry point links caller-ordered `.o`,
  static `.a`, `.so` and textual LLVM IR inputs with optional `-flto`
  fallback, shared runtime, target/lld handling, PGO/AutoFDO/BOLT stages, and
  `lang build --backend=llvm` accepts multiple inputs and `--lld`/`--llvm-lld`.
  `lang_emit_llvm_ex` gained explicit host-independent
  `LANG_LLVM_EMIT_TARGET_X86_64|AARCH64` flags so cross-target `--emit=ir`
  emits the right target triple. AArch64 builds warn with `ld.lld`/
  `LANG_LLVM_LLD` guidance when no linker is discoverable, and `--emit=obj/asm`
  now retries without failing LTO/PGO/AutoFDO stages with structured
  `fallback`/`skipped` statuses; docs and `test_llvm_pipeline.py` updated
  (multi-link, codegen fallback, cross target IR, no-lld diagnostic).
- Direct x86-64 `-Oz` encoder peephole: `cmp reg, 0` now emits the shorter
  `test reg, reg` (identical ZF/SF/PF/CF/OF flags) and is accounted for in
  `isel_peepholes` / `isel_peephole_saved_bytes`.

- Direct AArch64 DWARF lexical scopes coalesce locals with identical
  suffix-union live ranges into one `DW_TAG_lexical_block` with multiple
  `DW_TAG_variable` children, reducing block DIEs while keeping child PC
  ranges inside their parents. Object/executable debug metadata layout and
  `.eh_frame` remain unchanged.
- Built-in ELF linker gap closure: `--lazy` now supports AArch64 dynamic/
  shared output with a 32-byte PLT0 and `adrp/ldr/add/br` stubs; dynamic and
  shared output emits GNU hash (`.gnu.hash` + `DT_GNU_HASH`) alongside SysV
  `.hash`; shared output adds `--interpose`/`LANG_LINK_FLAG_INTERPOSE` to
  route defined default-visibility calls through PLT `JUMP_SLOT` entries for
  runtime interposition; TLS relocations now produce structured
  `LANG_LINK_ERR_UNSUPPORTED` diagnostics naming type/section/offset/symbol;
  thin archives parse BSD `#1/<len>` extended member names and fail cleanly
  when members cannot be read; linker scripts add `MEMORY` (ORIGIN as
  fallback base) and recursive `INCLUDE("file")` with wildcard section bodies.
  Added regression coverage in `tests/build/test_linker_gaps.py` and updated
  `docs/link-pipeline.md` / `docs/build.md`.

- Range-proof soundness and optimizer elision: shared `lang_ir_range_proof_compute`
  now joins incoming intervals on CFG edges (hull) instead of intersecting them,
  widens growing loop variables at join-point thresholds before type limits,
  drops all proofs if block stack shapes disagree, and adds local-vs-local
  guards (`i < n`), disequality guards, value-preserving casts, signed positive
  division/remainder ranges, and literal string lengths. The optimizer removes
  assertions/contracts proven always-true (counted in `checks_elided`) and fixes
  an SRA output-buffer bound. Widening is restricted to join points/self-loop
  headers so single-predecessor loop bodies keep branch-refined bounds. Adds
  unit regression/fixture coverage in `tests/unit/test_ssa.c` and
  `tests/unit/test_ir.c`; `docs/fast-dev.md` documents the lattice.

- String interpolation: `$"...{expr}..."` with `{{`/`}}` escapes and nested
  literals. The parser desugars it to `str_concat`; sema selects a formatter
  for `str`, `bool` and integer holes (other types are `E0200`) and links the
  formatters as ordinary Lang functions, so no backend or IR change is needed.
  Format specifiers and `f64` holes are documented separately below. Spec §01.5 updated;
  `tests/conformance/string_interpolation.lore`,
  `tests/conformance/err_interpolation_{type,spec}.lore`, and unit tests.

- AArch64 `--gc-sections`: the built-in linker now keeps `__lang_rt_init`
  when its generated startup calls it and writes compacted relocation offsets
  back into the relocation table, so GC-compacted `.text` links relocate
  correctly. Previously GC could drop the startup's init section or leave
  stale pre-compaction relocation offsets. Added AArch64 GC and constant-ICF
  link tests, and fixed a wrong block count in the direct ARM64 DWARF
  out-of-memory cleanup path.

- Runtime join cycle detection (ABI v6, 147 symbols unchanged): an untimed
  thread/task join that would close a cycle of joins now returns `-EDEADLK`
  on x86-64 and AArch64 instead of deadlocking. Also fixed shadow frames
  overlapping the TCB wait fields, which let a blocking wait overwrite an
  active frame pointer, and initialized those fields for reused task TCBs.

- Fast x86-64 coalesced-move elimination: a local-to-local copy whose source
  and destination were assigned the same pinned register no longer emits the
  register round trip through the operand cache. Reported by the new
  `local_register_moves_elided` counter.

- Fast x86-64 constant rematerialisation and precise extern fallback:
  operand-stack constants live across a call or fused template are kept as
  compile-time rematerialisation records (`rematerialized_constants` /
  `rematerialized_reads`) and re-materialised with an immediate move at each
  use instead of being moved into a callee-saved register or spilled to a
  frame slot, which frees callee-saved registers and shrinks code (constants
  live across a call lose the `movabs` + prologue-save pair). Unresolved
  `extern "C"` symbols in freestanding executables now fail with a precise
  diagnostic that names the symbol and the supported workaround (emit
  `--emit=obj --backend=fast` and link with `lang link`). Covered by new
  cases in `tests/backend/test_fast_dev.py`; `docs/fast-dev.md` documents
  both.

- Standard library slice 2 (no compiler/backend changes): extended
  `stdlib/encoding.lore` with raw `byte_to_str`, `hex_decode`,
  `base64_{encode,decode,is_valid}` and URL percent
  `url_{encode,decode,is_valid}`; added `stdlib/crypto.lore` (pure-Lang
  SHA-256 and HMAC-SHA256, raw and hex, verified against Python
  `hashlib`/`hmac` vectors), `stdlib/json.lore` (JSON tokenizer/scanner,
  validator, escaping, compact serializer and value builders),
  `stdlib/csv.lore` (record/field access, quoting/unquoting and row
  formatters), and `stdlib/regex.lore` (byte-oriented regex subset:
  literals, `.`, `^`/`$`, classes/ranges/negation, escapes, `*`/`+`/`?`).
  Added `tests/stdlib/driver_{crypto,json,csv,regex}.lore`, extended
  `driver_encoding.lore`, updated `tests/stdlib/test_stdlib.py` (sixteen
  modules; all new drivers run on VM and native build), and documented the
  APIs and remaining gaps in `docs/stdlib.md` (BLAKE3, constant-time crypto,
  streaming hash/encoding state, generic JSON AST/pretty printer, TOML,
  CSV multi-line quoted fields, regex alternation/grouping/captures, and
  property testing blocked on callable function values).
- Standard library expansion (no compiler/backend changes): new
  `stdlib/format.lore` (`u64_to_str`, `u32_to_str`, `i64_to_str`,
  `i32_to_str`, `bool_to_str`, zero-padded `hex_u32`/`hex_u64`/`hex_byte`,
  `pad_zero_left`/`pad_space_left`, `concat3`), `stdlib/hash.lore` (FNV-1a
  32/64, DJB2, CRC-32, Adler-32, `mix_u64`, and overflow-free wrapping
  `add/sub/mul_wrap_u64`, `add_wrap_u32_wide`, `low32_i64` because unsigned
  arithmetic traps `R0002`), `stdlib/encoding.lore` (hex encode/validate and
  digit/pair decoding), and fixed-capacity (16) monomorphic
  `VecI32`/`MapI32`/`SetI32` containers in `stdlib/collections.lore` with
  functional update APIs (`vec_i32_*`, `map_i32_*`, `set_i32_*`).
  `tests/stdlib/driver_{format,hash,encoding,containers}.lore` verify
  deterministic outputs (VM and native build) against published hash/CRC
  vectors; `tests/stdlib/test_stdlib.py` now expects twelve stdlib modules and
  build-tests every driver. `docs/stdlib.md` documents the APIs and the
  remaining gaps (growable generic containers, fs/os/process because libc is
  not linked and the VM has no extern-C dispatch, JSON/TOML/CSV, regex,
  compression, SHA-256/BLAKE3, base64, property testing, f64 formatting).
- Runtime timer-callback dispatch (ABI v6, 147 symbols unchanged): due timer
  callbacks no longer execute on the dedicated timer thread. Both
  `src/runtime/librt_x64.S` and `src/runtime/librt_arm64.S` now hand each
  fire to a detached helper thread (raw `clone(2)` without
  `CLONE_CHILD_CLEARTID`, guarded 512 KiB stack, TCB as TLS, no handle; the
  thread unmaps its own stack/TCB and exits via `SYS_EXIT`), so a callback
  that blocks on a mutex/sleep/channel no longer stalls later timers or
  delayed-task promotion. `clone` failure (`EAGAIN`) falls back to the
  previous inline execution so no fire is lost. `tests/runtime/v5_x64.S`
  mode `t` adds a deterministic check (a 10 ms callback parked in
  `lang_rt_mutex_lock` while a 30 ms timer still fires, then the blocked
  callback completes after unlock); it fails against the old inline
  dispatch. `docs/librt-abi.md` timer/limitation sections updated, including
  a correction that handle tables already grow dynamically past 65536 slots
  up to 1048576 rather than being fixed.

- Fast AArch64 backend coverage extended (`src/backend/fast_arm64.c`):
  `f64` literals, scalar FP arithmetic/comparisons, `f64`<->integer/`bool`
  casts (including `f32` rounding and range traps), `f64` parameters/returns
  through the AAPCS64 `d0..d7` bank, enums (`enum_new/tag/payload`) in both
  declaration and compact word-packed layouts, `Box` cells, and borrowed
  views/raw pointers (`laddr_*`, `ptr_load/store`, `view_*`) now lower
  directly with hardware FP and match the direct AArch64 backend under
  `qemu-aarch64-static`.  `tests/backend/test_fast_arm64.py` gains parity
  coverage (`tests/backend/fast_arm64_ext.lore` plus shared VM/conformance
  fixtures); shared runtime mode, `--emit=pie` and DWARF/`.eh_frame` remain
  fail-closed/unsupported and are documented in `docs/fast-arm64.md`.
- Direct AArch64 `--emit=elf`/`--emit=obj` now auto-select the shared
  runtime for concurrency/Box modules, matching `lang build`:
  `lang build --backend=arm64 --emit=elf` on a concurrency module links
  `librt_arm64.S` plus the adapter object instead of failing in the
  freestanding executable emitter (stdout emission goes through a temp file
  and is byte-identical to `-o`), and `--emit=obj` emits the shared-runtime
  ABI object so only `lang_rt_*`/`__lang_*` entry points stay undefined.
  Standalone hello/min-size inline emission is unchanged.
  `tests/backend/test_arm64_direct.py` covers determinism, symbol shape and
  qemu execution parity with the direct x86-64 backend.
- Fast x86-64 compact (no-section-table) executables:
  `fast_dev_emit_compact_executable()` / `fast_dev_emit_compact_result()`
  add a size-optimised freestanding layout to the copy-and-patch fast backend.
  The image omits the section header table, `.symtab`/`.strtab`/`.shstrtab`
  and all DWARF/unwind metadata, folds `.rodata` into the `PF_R|PF_X` text
  segment, demotes an all-zero writable region to NOBITS (and omits its
  program header when empty), and stays pure W^X, interpreter-free and
  byte-deterministic. A freestanding `hello` drops from 10328 to exactly 4096
  bytes with identical output, and `fib`/`exit7`/divide-by-zero/bounds-trap
  fixtures keep fast/direct parity. `FastDevStats.compact_image` reports the layout; `tests/backend/test_fast_dev.py` gains
  `emit-fast-compact`/`stats-compact` coverage for layout metadata, the 4 KiB
  budget and runtime parity. The full layout, `--emit=obj`/`--emit=asm` and
  `lang build --backend=fast` defaults are unchanged.
- LLVM backend `--emit=ir`: `lang build --backend=llvm --emit=ir` now emits
  textual LLVM IR instead of failing. The new `LANG_LLVM_OUTPUT_IR` output kind
  (`lang_llvm_pipeline_output_name`) installs the emitted module verbatim with
  no external tool invocation (`clang_invocations = 0`), and `--lto`, `--pgo`,
  `--autofdo` and `--bolt` are rejected for it with a clear error. `--emit=ir`
  without `--backend=llvm` still emits Lang stack IR (`ir v1`), and the
  `lang_emit_llvm*`/`--emit=llvm` APIs are unchanged. Reports now include
  `output_kind` / JSON `"output"` (`executable|object|assembly|ir`).

- LLVM DWARF debug metadata: `lang_emit_llvm` now emits a deterministic
  `DICompileUnit`, `DIFile` (leaf source file name only), one `DISubprogram`
  per function, and per-instruction `DILocation`s with `!dbg` attachments
  (new `lang_emit_llvm_ex(..., flags, ...)` with `LANG_LLVM_EMIT_DEBUG_INFO`,
  `LANG_LLVM_EMIT_NONE` to omit). Objects, assembly and executables now carry
  a real `.debug_line` table (verified with `llvm-dwarfdump`) so AutoFDO
  sample profiles and post-link symbolizers resolve addresses to Lang source
  lines; emitted IR, objects and assembly remain byte-identical across runs.
- Character literals: `'a'`, `'\n'`, `'\''`, `'\x41'`, `'\u{1F600}'` (one
  UTF-8 scalar value, optional integer suffix such as `'a'u8`) lex as integer
  literals whose value is the code point, so they default/coerce like any
  other integer literal. The `'label` loop-label sigil is preserved by
  disambiguating on a closing quote. Invalid/empty/multi-character literals
  are `E0001`. Spec §01.5 updated; `tests/conformance/char_literals.lore`.

- Slice/view unification: `T[]` is accepted as the read-only slice spelling
  of `view [T]`, and implicit view coercion now applies at initializer,
  assignment, argument and return sites: `view mut T`/`view mut [T]` weaken
  to `view T`/`view [T]`, and a sized view (`&arr`, `view [T; N]`) widens to
  the unsized slice. The reverse directions are rejected with `E0200`;
  type diagnostics now print `view mut` vs `view`. The VM no longer treats
  assignment to a view-typed local as an assignment through the view, and
  accepts `T[]` parameters in un-sema'd ASTs. Lowering is unchanged (all
  views are one opaque handle), so VM, direct x86-64/AArch64, fast and LLVM
  all execute the coercions. Tests: `tests/conformance/slice_coercion.lore`,
  `tests/conformance/err_view_widen_mut.lore`,
  `tests/ownership/valid_view_slice_coercion.lore`, `tests/unit/test_frontend.c`.

- Raw backtrace unwinding and symbolization: `lang_rt_backtrace_print` now
  unwinds raw machine frames through a freestanding DWARF CFI interpreter in
  `src/runtime/backtrace_impl.c` (emitted into `librt_x64.S` and
  `librt_arm64.S`) and resolves source functions via the compiler-emitted
  `__lang_bt_meta` (`LBT1`) table instead of printing raw addresses only.
  Direct x86-64, direct AArch64 and fast emit full CFI metadata with
  `R_X86_64_64`/`R_AARCH64_ABS64` function-symbol relocations; LLVM emits a
  symbol-only table and compiles with `-fno-omit-frame-pointer`. AArch64
  objects now carry a `.rela.data` section for these metadata relocations
  (ordinary data remains relocation-free), and the built-in AArch64 linker
  startup stub calls `__lang_rt_init` so direct-object links initialize
  BSS-held descriptors. `tests/backend/test_backtrace_native.py` covers raw
  symbolized frames on all four native backends.

- Nullable raw pointers `ptr[T]`: `ptr_null[T]()`, `&place` coerced to
  `ptr[T]`, `*p` load/store and field/index paths, and scaled `p +/- n`
  arithmetic; raw pointer operations require `unchecked` (`E0207`), null
  dereference traps `R0005` on VM/direct/fast/ARM64/LLVM, and `ptr[T]` is a
  copyable handle in ownership checking. See `docs/pointers.md`.

- Runtime gap closure (ABI v6, 147 symbols unchanged): `lang_rt_backtrace_print`
  now falls back to a bounded frame-pointer chain walk (`rbp` on x86-64,
  `x29`/`x30` on AArch64) when no shadow frames are active, emitting raw
  `  at 0x<16 hex>\n` return-address lines with alignment/monotonicity/step
  bounds and a 64-frame cap; self-tests cover the fallback on x86-64
  (mode `j`) and ARM64/QEMU (mode `w`). Lock-free Vyukov bounded channel
  rings are verified under 4-producer/4-consumer contention in the
  deterministic `bench_librt.c` receipt (exact sum/count), cancellation
  targeted-futex wake and 50 us fallback semantics are documented precisely
  in `docs/librt-abi.md`, and stale spinlock/no-unwinding caveats plus
  checklist #72/#78 were corrected.
- Shared string comparison ABI: added `lang_rt_str_eq` and `lang_rt_str_cmp`
  (147-symbol ABI v6 surface) to `librt_x64.S`/`librt_arm64.S`, declared in
  `librt.h`/`librt_llvm.ll`; direct/fast/ARM64 `--runtime=shared` build no
  longer embeds inline comparison loops and LLVM string equality/ordering
  calls the shared helpers directly (private `__lang_llvm_str_*` loops
  removed). Adapter shims convert inline descriptor strings to by-value
  `LangStr`. Runtime self-tests, shared-runtime/LLVM emitter tests and docs
  updated.
- ARM64 AAPCS64 floating-point calling convention: `f64` parameters are
  passed in `v0..v7` (`d0..d7`) and return in `d0`, with an independent
  integer bank (`x0..x7`) and ordered stack spills when either bank is
  exhausted (prologue, user calls and returns updated; QEMU/CLI parity
  suites green). Object/assembly emit (`--emit=obj|asm`) was added to the
  LLVM release pipeline, and fast now supports `--emit=ir|elf|pie` plus
  arm64 `--emit=ir`.
- Backend concurrency/optimizer completion: x86-64 fast and AArch64 native
  shared-runtime builds now lower `fn.addr` (RIP-relative code-symbol load /
  `adrp`+`:lo12:`), AArch64 gained channel/Box/atomic adapter wrappers, and
  fast/AArch64 startup and trap paths use `exit_group` (231/94) so worker
  threads terminate deterministically. The IR optimizer no longer treats
  pointer-like aggregate casts as same-kind identities or constant-folds
  `str`/aggregate-to-`i64` casts (which broke `-O1+` aggregate channel/spawn
  paths), and `test_concurrency.py` now exercises VM, direct, fast, LLVM and
  QEMU-run AArch64 native parity including aggregate payloads.
- Borrowed/slice views (`3ff8da5`, checklist #23): `view T` / `view mut T`
  non-null borrowed references and `view [T]` / `view mut [T]` unsized slice
  views execute in the VM with `&place` / `&mut place`, deref reads/writes,
  field/index lvalue paths through views, view parameters/returns, reborrows,
  bounds-checked slice indexing, and dangling/mutation runtime guards
  (`E0305`/`E0302`); ownership checking rejects temporary borrows and local
  escapes. Adds `docs/views.md`, conformance/error/VM tests. Native backends
  still reject view types pending pointer-based lowering.
- Concurrency aggregate payloads and task values: `chan[T]` and `spawn`
  payloads/arguments/results now accept any non-void `Send` type (scalars,
  `str`, arrays, structs, enums) across the VM, direct x86-64 shared runtime,
  and LLVM. Native channels transfer values through an 8-byte pointer slot to
  a heap snapshot (sender mutation is not observed); the VM deep-copies on
  send/recv and task completion. IR/SSA/verify/direct/ARM64 analysis allow
  pointer-like cast bridges for boxed spawn arguments and `join_value`
  results; the LLVM backend materializes by-value aggregates on the heap for
  `aggregate -> i64` casts and reloads them for `i64 -> aggregate`. Spawn
  supports up to six Send arguments, and `join_value`/`join_timeout_value`
  return strings/aggregates. Driver check-cache records bumped to `LDR3` so
  stale diagnostics from older compiler semantics are invalidated. Extends
  `tests/runtime/test_concurrency.py` (VM/direct/LLVM aggregate parity),
  conformance fixtures, `spec/concurrency.md` §10.0, and checklist #76/#77.
- Generic traits/impls and associated types (checklist #26/#29): traits may
  declare type parameters, associated types (`type Item;`) and bounds with
  type arguments; impls may be generic (`impl[T] Convert[T] for Boxed[T]`),
  bind associated types (`type Item = T;`) and declare generic methods
  (`fn wrap[U](x: U) -> Boxed[U]`). Sema substitutes trait type arguments and
  associated bindings for signature conformance, validates missing/extra
  associated bindings (`E0200`), bound/arity errors (`E0201`) and
  generic/concrete coherence overlap (`E0100`); monomorphization specializes
  generic impls and generic impl methods (receiver/argument/expected-result
  inference, direct-call rewrite) and generic `impl[T] From for Wrap[T]`
  conversions at `?` sites; VM/IR/direct/ARM64/fast/LLVM share the lowering.
  Adds conformance/error/VM/differential tests and `docs/generic-traits.md`.
- Direct x86-64 safe SSE2 packed loop vectorization: canonical counted
  fixed-array loops (`i = 0; while i < N { A[i] = expr; i = i + 1; }`, plus the
  optimizer's even-count 2x partial unroll) with element copies and pure
  `f64` add/sub/mul/div, `u64` add/sub, and `i64` add/sub (packed overflow
  check -> `R0002`) are lowered to `movdqu`/packed SSE2 with a scalar tail;
  all other loops use the unchanged scalar fallback. Preserves bounds/alias
  snapshot/value semantics, reports deterministic `loops_vectorized`,
  `vector_packed_elements`, `vector_tail_elements`, `vector_loop_bytes`
  receipts in `DirectX64SizeStats` and a new
  `direct_x64_emit_executable_stats()` API, and adds
  `tests/backend/test_vectorize.py` plus `docs/vectorize.md`.
- Direct x86-64 packed integer vectorization (broadened): the safe SSE2 loop
  fast path now also admits `i32` add/sub (packed bit-31 overflow check ->
  `R0002`) and bitwise ops, `u32` add/sub/`mul` (`pmuludq`) /bitwise/constant
  `shl`/`shr`, `i64` bitwise and `shl`, `u64` bitwise and constant `shl`/`shr`,
  and `PUSH_I32`/`PUSH_U32` literal leaves. Sub-word lanes are normalized with
  broadcast `pand`/`psrad`/`por` masks so results are independent of unused
  upper bits; odd-count integer tails are emitted with the exact scalar
  sequence (also fixes a null-pointer crash on packed integer scalar tails
  with array sources). Adds packed/scalar differential cases and `i32`
  overflow-trap parity to `tests/backend/test_vectorize.py` and documents the
  widened grammar in `docs/vectorize.md`.
- Direct x86-64 instruction selection: integer multiply by a positive
  power-of-two constant is strength-reduced to a shift when existing SSA range
  facts prove the signed result cannot overflow (`u32`/`u64` wrapping
  multiplies are always exact), preserving the `R0002` trap and `jo` check
  whenever overflow is still possible; `-Oz`/`--min-size` additionally encodes
  sign-extended imm32 constants with the 7-byte `movq $imm32` form instead of
  10-byte `movabsq`. Adds strength-reduction, trap-parity and min-size parity
  checks to `tests/backend/test_direct.py` and updates `docs/build.md`.
- Array return types (checklist #24): fixed-size arrays can now be returned
  from functions across VM, IR, direct x86-64, ARM64, fast-dev and LLVM;
  array locals/params/copies/indexing/assignment and nested array/field
  lvalues lower through a generalized lvalue path that evaluates index
  expressions once in root-to-leaf order after the RHS (matching VM value
  semantics and side-effect order). Adds conformance/error/differential/VM/IR/
  frontend/backend/stdlib tests and docs. Extern-C fixed-array parameters and
  returns, unsized arrays and `void` arrays report `E0200`; `IR` array type
  entries are now zero-initialized on intern (fixes garbage `name`/field
  pointers on free). Recursive by-value aggregate types (direct, mutual and
  generic-substitution cycles) are rejected in the frontend with `E0200`
  consistently across VM/native (#23); explicit indirection (`Box[T]`/raw
  pointer) remains blocked on pointer/box type support (documented in
  `docs/array-returns.md`). Native stdlib `core::swap_pair_*` and
  `collections::reverse_*` array-returning helpers now build natively (#88).
- Concurrency core slice (checklist #76/#77/#79/#81): built-in `chan[T]`,
  `mutex[T]`, `atomic[T]`, `rwlock[T]`, and `Task[T]` source types;
  `spawn`/`join`/`cancel`/`scope` structured tasks; blocking/try/timed channel
  operations; mutex/rwlock/atomic built-ins; deterministic VM emulation plus
  direct x86-64 `--runtime=shared` lowering over the ABI v5 runtime, with
  Send/scalar diagnostics, conformance fixtures, and `test_concurrency.py`
  VM/native parity coverage (remaining gaps listed in spec/concurrency.md §10.0).
- Generic monomorphization (checklist #19/#20/#21/#30): generic function,
  struct and enum declarations are instantiated lazily by a new frontend pass
  (`src/frontend/mono.c`) into concrete, deterministic mangled items keyed by
  `(template, canonical type arguments)` with shared instances; explicit type
  arguments (`id[i64](x)`, `Box[i32](v)`, `Opt::Some[i32](x)`) and unique
  local inference from argument/expected types (`id(x)`, `wrap(x)`,
  `Opt::None` in an `Opt[i32]` context) are supported. Generic enum payload
  construction/matching/patterns (including `Option[T]`/`Result[T,E]`),
  generic structs/fields, nested generic aggregates, recursive generic
  calls, generic `?`/`??`, and string-specialized generic operations work
  across VM, IR, direct x86-64, ARM64, fast-dev and LLVM; instantiated
  concrete bodies are type-checked after substitution (invalid instances
  report `E0200`, uninferable arguments `E0201`). Added conformance,
  VM/IR/frontend/backend parity fixtures and spec/checklist updates; prelude
  `OptionI32`/`ResultI32` shims remain for source compatibility.

- AArch64 linker (`0723e86`): built-in linker accepts homogeneous EM_AARCH64 ET_REL inputs and supports common AArch64 relocations, GOT/PLT, static ET_EXEC and self-relocating static PIE, merged relocatable output, QEMU tests and `test_arm64_link.py` wired into gate.
- AArch64 shared runtime wiring: `lang build --backend=arm64 --runtime=shared` (and direct/fast equivalents) assemble `librt_arm64.S` with clang or `aarch64-linux-gnu-as`, link runtime + adapter + object through the built-in AArch64 static linker with no external `ld`/`ld.lld`, and produce deterministic QEMU-verified executables; `test_shared_runtime.py` covers the no-external-ld build and x86-64/fast shared-mode parity/min-size checks.
- Fast allocator/PIE (`a2662b6`): liveness-driven callee-saved RBX/R12/R13 register homes with prologue/epilogue preservation and early-return handling; fast objects now emit writable string descriptors with `.rela.data` so `lang link --pie`/`--shared` work (600 templates; slot traffic and copy receipts updated).
- Optimizer/`-Oz` (`304781c`): bounded 2x partial loop unrolling, conservative SSA range analysis and broader proof elision (bounds/divisor/overflow), min-size local peepholes, direct `-Oz` short-encoding peepholes and byte receipts.
- Runtime timers/cancel (`9097697`, `06db89a`): dedicated timer thread on x64/ARM64, targeted cancellation futex wakes, bounded worker growth up to 64 when parked workers block pending work, new timer/cancel/growth tests.
- Concurrency syntax (`1d6b673`, `2c14dfa`): `chan[T]`, `mutex[T]`, `atomic[T]`, `rwlock[T]`, `Task[T]`; spawn/join/cancel/scope, blocking/try/timed channel ops, sync/atomic built-ins, timing built-ins, VM + x64 shared-runtime lowering, diagnostics/tests/docs.
- Sema fix (`2c14dfa`): concurrency call arity guard no longer rejects unrelated generic constructors with multiple type arguments.

- Array returns/outer lvalues (`115b387`): fixed-size array return types work across VM/IR/direct/ARM64/fast/LLVM, nested array/field lvalue assignment with single evaluation order, array diagnostics for extern-C/unsized/void arrays, recursive-by-value rejection, stdlib swap/reverse native coverage; recursive indirection still blocked by absent pointers/Box.
- AArch64 shared-runtime linking (`f8f196f`): `--backend=arm64 --runtime=shared` now assembles with clang/aarch64-as and links runtime+adapter+program through the built-in AArch64 static linker (no external ld/lld); QEMU shared-runtime execution and deterministic no-ld clang-only build tests pass.
- Concurrency follow-up (`c05dea7`): task return values/multi-arg spawn support in VM/native shared lowering and `stdlib/sync.lore` + `stdlib/tasks.lore` wrappers.
- Fast callee-saved liveness allocator (`a2662b6`), AArch64 static/PIE linker (`0723e86`), optimizer 2x unroll/range proofs/Oz peepholes (`304781c`), dedicated timer thread/targeted cancel/worker growth (`9097697`) and concurrency core syntax (`1d6b673`, `2c14dfa`) documented above; gate green with new suites.

- Runtime ABI v6 (`e6bc4d5`): heap/string reclamation API and stats, chunk registry/live counters, validated `lang_rt_str_free`, double-free safety, blocked-worker growth for nested waits, 50 µs cancellation polling with targeted re-wake; GC/stress x64/ARM64 tests (145 exports).
- AArch64 linker completion (`4b1d7a1`): shared ET_DYN output with dynamic tables/PLT/GOT, dynamic ET_EXEC with PT_INTERP/DT_NEEDED, relocation-aware `--icf`; QEMU/readelf tests.
- SSE2 vectorization (`038ea74`): safe packed loop fast path for copies, f64 add/sub/mul/div, u64/i64 add/sub with overflow traps, scalar tails and deterministic vectorization stats.
- Fast cross-block allocator (`7ad4e7d`): CFG-local liveness and function-wide pin homes (callee/caller-saved with spill/reload around clobbers), joins handled via stable homes; aggregate copy benchmark -26% copies/-17% slot traffic.
- Box[T] indirection (`f6be064`): owned non-null heap boxes, deref load/store/nested lvalues, recursive structs/enums via Box, ownership use-after-move/free checks, VM/IR/direct/ARM64/fast/LLVM lowering, `box_free`.
- Generic traits/associated types (`3958779`): generic trait bounds/type args, associated type declarations/bindings, generic impls and methods, generic `From` specialization in mono, conformance/error/differential/VM tests.
- Concurrency/LLVM parity fixes (`b81f31f`, `79ea2b7`, `94f0e52`): auto-select shared runtime for modules with concurrency/Box externs on direct/fast/ARM64, LLVM `fn.addr` and runtime wrapper linking, `%gs` Lang TCB so glibc `%fs` survives hosted LLVM executables, strict-warning build fixes; differential now passes 52/51 skipped/0 failed.

- Native views/slices (`e2c4fea`): `view T`/`view mut T`/`view [T]` with `&place`/`&mut`/`*` and nested lvalues lowered on direct, fast, ARM64, and LLVM, exact R0001 trap parity and views differential fixtures.
- Linker gaps (`3f2eace`, `ae6ffd3`): x86-64 `--lazy` PLT/GOT binding, GNU thin archive parsing, `-T`/`--script` SECTIONS/ENTRY/ALIGN/PROVIDE subset, structured symbol-versioning diagnostics; `test_linker_gaps.py`.
- Runtime hardening (`46a4cbf`): bounded frame-pointer backtrace fallback on x64/ARM64, MPMC lock-free channel contention stress, docs/checklist parity (ABI v6, 147 symbols).
- Optimizer range-proof ports (`8098653`): shared conservative stack-IR range analysis and proof elision for bounds/div-zero/overflow in fast, ARM64, and LLVM with stats/trap parity.
- Layout engine slice (`8cc00c4`): `--layout=compact` deterministic struct field reordering with IR field-index remapping and VM/direct/fast/ARM64/LLVM parity; layout docs/checklist.

## [0.0.1-scaffold] — 2026-12-29

### Added

- Full aggregate DWARF v4 type DIEs across direct x86-64 and ARM64:
  `DW_TAG_structure_type`/`DW_TAG_member` (byte offsets), `DW_TAG_array_type`/
  `DW_TAG_subrange_type` (`DW_AT_count`, `DW_AT_byte_stride`),
  `DW_TAG_enumeration_type` with underlying type and enumerator constants,
  `str {data, len}` structure, and `DW_TAG_pointer_type` value types via a
  deterministic `DwarfTypePool`; parameter/return type references resolve to
  those DIEs. Nested `DW_TAG_lexical_block` chains now carry conservative
  live-range PC scopes for locals (no sibling overlap, validates under
  `llvm-dwarfdump --verify`), x86-64 SSA callee-saved register unwinding rules
  are emitted in `.eh_frame`, and `.eh_frame_hdr` builders validate CIE/FDE
  structure (version/augmentation, CIE pointer bounds, malformed rejection).
- IR optimizer (`src/ir/optimize.c`): CFG liveness-based dead local-store
  lowering to `POP`, safe algebraic identity strength cleanup (`x+0`, `x*1`,
  `x&~0`, ...), label-chain jump threading, constant branch folding/dead-block
  cleanup, and opt-level-controlled loop-invariant pure-expression hoisting
  at `-O2/-O3` with preheader temporaries and deterministic stats counters;
  execution/trap parity covered at `-O0..-O3` and with `--min-size`.
- Optimizer completeness pass: proof-backed strength reduction/check elision
  (`u32/u64` divide/modulo by literal power-of-two -> shift/mask, integer
  `x*0`/`x%1` -> literal zero, same-kind casts), bounded canonical counted
  loop unrolling at `-O2/-O3` (<=8 statically proven non-trapping iterations,
  exact trap-order preservation, new deterministic `loops_unrolled`,
  `loop_unrolled_iterations`, `loop_unroll_instrs_added`, `strength_reductions`
  and `checks_elided` stats), and `--min-size` branch layout cleanup
  (trampoline jump threading, fallthrough-jump deletion, conditional
  branch-to-fallthrough lowering with `jumps_threaded`/`jumps_removed`/
  `conditionals_folded` stats). Verified across `-O0..-O3`/`--min-size` with
  R0001-R0004 parity tests.
- Initial compiler scaffold: lexer, parser, diagnostics (human + JSON), module
  loader/linker, and `lang check` with persistent incremental cache.
- Ownership/origin/linearity checker (`lang own`, E0301–E0306).
- Stack-machine IR, verifier, optimizer, and native VM (`lang run`) with
  traps R0001–R0003 (the earlier C11 backend was replaced by direct x86-64
  and LLVM backends; see Changed/Removed below).
- Freestanding ELF64 x86-64 emitter for minimal hello-world binaries.
- Contract/refinement verifier with obligation reporting and waiver files.
- Tooling: formatter, linter (W0101), fixer, doc generator/checker, audit
  scanner, language server, and package manager (path dependencies only).
- In-language standard library modules and conformance fixtures.
- Deterministic scale corpus generator, benchmark harness, and definition-of-
  done gate (`scripts/gate.sh`).
- Query engine and content-addressed persistent store foundations.
- 35 reserved keywords; primitive type names moved to prelude type identifiers;
- Module privacy (`E0371`) for `pub` declarations/types/functions/fields/imports
  and public-interface leak checks; import aliases (`import path as alias;`),
  wildcard imports (`import path::*;`), `use` synonym, `self::`/`super::`
  relative import prefixes, `pub import`/`pub use` transitive re-exports, and
  alias/wildcard/re-export collision diagnostics (`E0100`) with loader,
  single-file check, and LSP workspace-index support;
- `defer` cleanup semantics in IR and all native backends (direct x86-64,
  ARM64, fast dev, LLVM) plus VM parity: LIFO cleanup runs on fallthrough,
  `return`, `break`, `continue`, and nested/labeled scope exits via shared
  lowering into existing IR jump/label operations.
- Labeled loops (`label: while/for/loop`, legacy `'label:` spelling) and
  labeled `break label;` / `continue label;` with validation and VM/native
  parity; `goto` remains deferred.
- Payload-binding match patterns (`Shape::Circle(r)`, `Option::Some(x)`,
  `Result::Ok(x)`/`Result::Err(e)`, nested `Outer::Wrap(Inner::Pair(true, s))`)
  and string literal patterns with decoded escapes across grammar/parser/AST,
  sema (types, nesting, payload arity `E0201`, type mismatch `E0200`),
  ownership (immutable arm-scoped bindings, linear consume checks), IR
  lowering (existing `enum.tag`/`enum.payload`/STR equality ops, no new
  opcode), VM, and direct/ARM64/fast/LLVM backends; unsupported float/struct
  patterns reject clearly (`E0001`); conformance, VM/IR/frontend/build/backend
  parity tests and spec/docs updated (true generic enum instantiation remains
  #20).
- `?`/`??` propagation and lazy defaults for concrete Result/Option-shaped
  enums (including prelude `ResultI32`/`OptionI32`), declared non-generic
  `impl From for Target { fn from(...) }` conversions, error-path `errdefer`
  execution on `?` and explicit `Err`/`None` returns, and deterministic
  local `drop Type { ... }` cleanup ordering across the VM, IR verifier, and
  direct/ARM64/fast/LLVM backends.
  contextual `needs` effect clause; `as` casts and `unchecked` blocks.
- CI workflow running the full gate and Python tooling suites.
- Tree-sitter grammar and editor integrations under `editors/tree-sitter-lang/`
  (highlights/locals/outline queries, Neovim/VSCode highlighting files) with a
  keyword-coverage validator wired into `make gate` and `make python-tests`.
- Parallel implementation batch: compound assignments (`+= -= *= /= %=`);
  `impl Trait for Type` keyword fix; VM `const`/global loading; struct
  constructor and builtin prelude type checking; single-file `lang check`
  import linking; formatter config/width/indent/import organization; audit
  policy config and raw-pointer heuristics; doc reference-tree generation and
  doc-tests; LSP incremental sync, lint warnings, and workspace indexing;
  deterministic release tooling (tarballs, SBOM, provenance, signing) and
  security policy; grammar/builtin/prelude budget validation in `spec-check`;
  VM-vs-native differential harness; deterministic frontend fuzz harness;
  nightly CI workflow; master checklist status file.
- `lang test` reachability selection and skip-unchanged caching: loader now
  exposes the resolved module import graph; each test gets a deterministic
  source/import receipt (test declaration slice + non-test source of declaring
  and transitively imported modules, keyed by engine) stored under
  `--cache-dir`/`$LANG_TEST_CACHE` (default `.lang-cache/test`). New `--list`
  (text/JSON digest + changed flag), `--changed`/`--all`, `--engine=vm|native`
  (alias for `--vm`/`--native`), and `--cache-dir` flags; editing one test only
  invalidates that receipt while helper/import edits invalidate dependents.
  Existing VM/native/`--json`/`--filter`/`@skip` behavior and conformance
  directory delegation are preserved.

### Changed

- `lang build` now defaults to the direct x86-64 backend and emits
  freestanding ELF64 executables without libc/CRT or a system C compiler.
- Added `--emit=asm|obj|elf` (deterministic GAS assembly, ELF64 relocatable
  object, ELF64 executable) and `--backend=direct|llvm`; `--backend=llvm`
  lowers IR to LLVM IR and invokes `clang` with the requested `-O` level.
- Fixed direct x64 heap allocation to advance the mmap arena pointer and
  record the true arena end, preventing repeated allocations from aliasing.
- Wired backend foundation suites (SSA/CFG/regalloc, x86-64 encoder, ELF
  executable emitter/static linker, ARM64 encoder, DWARF line tables, size
  pass, LLVM IR emitter, and `librt`) into the local gate.
- Rewrote build documentation and README status for the direct + LLVM
  architecture; updated IR diagnostics to say "native backend".

### Removed

- Removed the C code-generation pipeline (`src/codegen/emit_c.{c,h}`,
  `lang_emit_c*` build APIs, `cc` fork/exec, `--emit=c`, and C golden test
  assumptions). C remains only as an `extern "C"` FFI ABI target and
  benchmark competitor.

### Backend and codegen completion batch

- Direct x86-64 backend: SSA conversion/liveness/linear-scan register
  allocation integrated with callee-saved registers and spill slots (stack
  lowering retained as fallback); deterministic DWARF v4 `.debug_line`
  emitted in ELF objects and executables.
- Direct AArch64 backend (`arm64_direct`): asm/object/ELF emitters, core IR
  lowering, checked traps, aggregate/string support, software f64, and
  QEMU-verified parity with x86-64.
- Copy-and-patch fast development backend (`src/backend/fast_dev.c`,
  `--backend=fast`): 234 pre-encoded x86-64 templates, deterministic
  freestanding ELF output, parity tests across scalars/aggregates/traps.
- LLVM release pipeline (`src/build/llvm_pipeline.c`): LTO, PGO
  generate/use via `llvm-profdata`, AutoFDO sample profiles, BOLT when
  available, deterministic tool environment and CLI flags (`--lto`,
  `--pgo=...`, `--autofdo=...`, `--bolt`, `--llvm-report`).
- Built-in static linker pipeline (`src/build/link_pipeline.c`) and
  `lang link` CLI for ELF64 x86-64 objects (relocations, PLT/GOT, atomic
  output).
- `--min-size` deterministic IR pass (reachability GC, dead globals,
  duplicate string/function folding) wired into direct/ARM64/fast emission.
- ABI v2-v4 `librt` concurrency runtime: extended atomics, futex, OS threads,
  mutexes, rwlocks, condvars, once, bounded/try/timed channels, tasks, per-thread
  frames, monotonic timing/timed waits, and cancellation wakeups (134 exports at
  ABI v4).
- Full direct-vs-LLVM differential harness over the corpus and
  reproducibility tests for direct/LLVM binaries.
- Gate expanded to run all backend/foundation/runtime/linker/LLVM/
  differential/reproducibility suites.

### Backend/codegen limitation closure pass

- Runtime ABI v3/v4 (`src/runtime/librt_x64.S`, header/LLVM declarations/docs
  in sync): 134 exported `lang_rt_*` symbols at v4 with 8/16/32/64-bit atomics
  (`load/store/cas/swap/fetch_add/fetch_sub/fetch_and/fetch_or/fetch_xor` and
  ordering validation), non-blocking channel `try_send`/`try_recv` with typed
  element-size checks, `rwlock_*`/`cond_*`/`once_*` futex primitives, and
  1024-slot handle tables per subsystem; selftest/stress suites updated.
- `--min-size` IR pass: CFG unreachable-block removal with dense label
  renumbering, fixed-point dead-global/string cleanup, conservative pure
  expression cleanup, unused local/type compaction with reference renumbering,
  and expanded stats.
- Direct/fast hardening: explicit XMM8–XMM15 encoding execution regression,
  zero-code/boundary debug-line clamping regression, sticky fast-dev OOM and
  layout-overflow propagation with allocation-failure sweep, malformed-IR
  diagnostics tests, and allocator size-overflow/mmap-failure trap checks.
- Linker: Unix `.a` archive parsing/on-demand extraction (GNU/BSD long names,
  thin archive diagnostics), `lang link --gc-sections` mark-and-sweep reachability
  from entry over relocations with compaction and dead-symbol filtering, and
  structured relocation-overflow diagnostics with section/symbol/offset/type.
- Runtime ABI v4: monotonic timing/timed waits (`mutex_lock_timeout`,
  `chan_*_timeout`, `rwlock_*_lock_timeout`, `cond_wait_timeout`,
  `*_join_timeout`, `monotonic_ns`, `sleep_ns`), cancellation APIs and
  cancellation-aware blocked futex waits returning `-ECANCELED`, and 4096-slot
  handle tables.
- `defer` cleanup lowered to existing IR jumps/labels and verified across VM and
  all native backends (including return-value preservation and nested scopes);
  labeled loops and labeled `break`/`continue` supported end-to-end in parser,
  sema, VM, IR, and native backends.
- Link-time ICF (`lang link --icf` / `--min-size`) backed by `size_pass` with
  relocation/symbol remapping and deterministic execution parity tests.
- LLVM pipeline multi-run PGO (`--pgo-runs=N`) aggregating raw profiles and
  improved BOLT tool discovery/reporting (versioned/standard paths, CI reporting).
- Docs/README/tests updated for ABI v4, release pipeline, linker, min-size, and
  backend docs.

### Conversion, PIE, full DWARF, and fast layout pass

- Error handling: `?`/`??` propagation and `From` conversions implemented across
  sema, IR, VM and native backends; `errdefer` runs on error propagation in the
  same LIFO cleanup order as `defer`; deterministic local `drop Type` cleanup
  runs after defer/errdefer; added negative/positive conformance fixtures and
  unit tests.
- Full debug metadata: direct x86-64 and ARM64 emit deterministic DWARF v4
  `.debug_info`/`.debug_abbrev`/`.debug_str` (CU + subprogram DIEs) and
  `.eh_frame` CIE/FDE unwind records in addition to `.debug_line`, validated
  with readelf/dwarfdump/unwind checks.
- Static PIE: `lang link --pie` and `lang build --emit=pie` emit self-relocating
  `ET_DYN` executables with `PT_DYNAMIC`/`R_X86_64_RELATIVE`, RIP-relative
  load-bias startup, PI/PIC relocation validation, deterministic bytes and
  execution tests.
- Fast development backend: separated R+X text, R-only `.rodata` and R+W
  `.data`/NOBITS `.bss` segments; added conservative RAX accumulator lowering
  and stats; retained deterministic `.debug_line`/section metadata, W^X and
  OOM fault-injection coverage.

### M:N runtime, module privacy, contracts, and linker surface pass

- Runtime ABI v5 (`e8eaf72`): bounded M:N task scheduler with configurable
  worker pool (1–64 workers, default 4), futex FIFO queue, pooled guarded task
  stacks/TCBs, delayed tasks, one-shot timers, graceful drain/shutdown, stats,
  and pthread/TSan protocol harness wired into gate (skips if TSan absent);
  143 exported `lang_rt_*` symbols; v4 symbols and compatibility tests retained.
- Modules (`ea5ec21`): `pub` privacy enforcement with `E0371`, public-interface
  leak checks, `self::`/`super::`, import aliases, wildcard imports, and
  `pub import`/`pub use` re-exports with collision/cycle/missing diagnostics.
- Contracts/effects (`9b3c7c4`): runtime `requires`/`ensures`/`invariant`/
  `decreases` checks lowered to `R0004` trap diagnostics across VM and all
  native backends; contextual `needs`/`provide` clauses with call-site effect
  checking (`E0370`) and documented structural subset.
- Linker (`96c9d38`): deterministic `lang link --shared` ELF64 shared objects
  with `.dynsym/.dynstr/.hash/.rela.dyn/.rela.plt/.plt/.got/.dynamic`,
  eager `BIND_NOW`, PIC validation, `.so` inputs, and dlopen/ctypes tests.
- Direct backend (`753667a`): per-function/per-constant ELF sections enabling
  per-function `--gc-sections`/`--icf` via `lang link`; section-level
  `size_pass` compact executable layout for direct `--min-size` and PIE.
- Fast backend (`c314749`): relocatable ELF64 `ET_REL` objects and
  deterministic GAS assembly emitters wired to `--emit=obj|asm`, including
  symbols, relocations, debug metadata, and OOM fault-injection tests.
- ARM64 (`1b89221`): scalar hardware FP/SIMD lowering for f64 arithmetic,
  comparisons, conversions, and casts with VM/x86-compatible trap semantics.
- Docs/README/tests updated for ABI v5, shared objects, privacy, contracts,
  fast object/asm emission, direct sections/size-pass, and hardware FP.

### Patterns, fast metadata, and ARM64 runtime pass

- Payload-binding and string-literal match patterns (`558ef10`): nested
  payload sub-patterns (`Shape::Circle(r)`, `Option::Some(x)`,
  `Result::Ok(x)`/`Err(e)`), `_`/identifier/int/bool/decoded-string patterns,
  arm-scoped immutable bindings with type/arity/ownership/linearity checks,
  lowered to existing IR enum/string ops across VM and all native backends;
  true generic instantiation/monomorphization remains tracked separately.
- Fast backend (`6bad7d9`): executables now emit deterministic `.debug_info`,
  `.debug_abbrev`, `.debug_str`, and `.eh_frame` with final virtual addresses
  and CFA records; added immediate-operand peephole templates (249 total) and
  expanded DWARF/unwind/determinism tests.
- ARM64 runtime (`87ad7a6`): new freestanding raw-syscall
  `src/runtime/librt_arm64.S` implementing the full ABI v5 surface (143
  exported symbols, no undefined symbols) including atomics, futex, threads,
  channels, sync primitives, timers, and bounded M:N task pool; added
  `tests/runtime/selftest_arm64.S` and QEMU-gated `test_librt_arm64.py`
  wired into gate, plus docs/Makefile integration.

### `lang test` and optimizer pass

- `lang test` (`76b33a0`): in-language `test "name" { ... }` declarations run
  on VM by default or direct native backend with `--native`, with `--json`,
  `--filter`, `@skip`/`@ignore`, bool/trap reporting, and deterministic CLI
  tests; existing conformance-runner delegation preserved.
- Optimizer (`d4fd992`): IR optimizer stats API, basic-block copy propagation,
  redundant self/duplicate local store cleanup, and missing cast stack
  simulation fix, with verification/execution-parity tests.
- Docs fixes (`45a2597`): test names quoted in generated Markdown headings and
  signatures.

### Test selection, inlining, and checked casts pass

- `lang test` reachability selection: module/import-closure hashes produce
  per-test receipts (engine/path/test-name keyed), with `--list`, `--changed`,
  `--all`, `--engine=vm|native`, `--cache-dir`, and skip-unchanged behavior.
- IR optimizer: deterministic small-function inlining at `-O2`/`-O3` with
  cycle/depth/instruction/call-site budgets, stats/rejection counters, and
  trap/order-preserving execution parity tests.
- Checked narrowing/signedness casts trap `R0002` out of range across VM, IR,
  direct, ARM64, fast, and LLVM; LLVM float→int NaN/inf/range parity added.
- `unchecked` gating: non-empty reason required, optional `requires cond`
  runtime precondition (`R0004`), and non-`lang` extern/FFI calls outside
  `unchecked` rejected; remaining raw-pointer/unchecked-impl items documented.

### Backend optimization and completeness pass

- Fast backend (`d9dfbee`): per-instruction slot liveness and deferred
  accumulator dead-store elimination, RAX+RDX straight-line value/constant
  cache, consuming loads, fused compare-branch / load-op-store / local-copy /
  immediate-memory / ALU templates, constant division/modulo fast paths, and
  deterministic benchmark receipts (`fast_dev_bench.py` and 11-fixture parity
  tests).
- IR optimizer (`0418535`): CFG liveness dead local-store cleanup, dead-block
  and jump threading, constant branch folding, algebraic identity cleanup, and
  safe `-O2`/`-O3` loop-invariant pure-expression hoisting with stats/tests.
- DWARF/unwind (`e9bb7c2`): base types, typed return/parameters/locals with
  `DW_OP_fbreg` locations, function-body lexical blocks, exact declaration
  lines, and executable `.eh_frame_hdr` binary-search tables for direct x64 and
  ARM64; validated with readelf/dwarfdump/llvm-unwind.
- Runtime (`eb104e4`): per-worker FIFO queues with round-robin submission and
  peer work stealing (preserving single-worker FIFO), test-and-test-and-set
  spinlocks with pause/yield, 2 ms cancellation poll slices, and compatible
  65536-slot handle tables with slot-hint search; x64 + ARM64 parity and
  repeat stress verified.

### Backend optimization/completeness pass (second)

- Fast dev (`d6bc49a`): four-register operand cache (RAX/RDX/R8/R9 with
  spill/reload + liveness DSE), memory-operand fused compare/branch, enum-tag
  and local-load/op fusions, compare+setcc, test+branch; 350→549 templates and
  benchmark receipts (`9899→7125` copies across 13 fixtures, -28.0%).
- IR optimizer (`99a5ae1`): deterministic cross-block must-analysis constant
  and copy propagation with budgets, `NOT`-branch inversion, expanded cleanup;
  verifier/trap-parity/differential tests.
- DWARF/unwind (`a32dd4e`): aggregate struct/array/enum/str/pointer type DIEs,
  typed params/returns/locals, nested lexical block PC ranges, x86-64
  callee-saved CFI offsets, validated `.eh_frame_hdr`; new `test_dwarf_info.py`
  in gate.
- Runtime (`ddf4139`): segregated exact size-class allocator bins with
  splitting, channel payload allocation outside lock + waiter-gated futex
  wakes, scheduler join/timer wake gating, 1 ms cancellation polls, allocator
  stress/receipt tests.
- LLVM ARM64 target (`9d0d791`): `--target x86_64|aarch64` / `--llvm-target`,
  `librt_arm64.S` selection, freestanding aarch64 clang/lld startup stub,
  deterministic bytes and QEMU execution when lld/qemu available; x86-64
  pipeline unchanged.
- Gate fixes (`9c05826`, `8dd3993`) and fast template count docs updated.

### Shared-runtime, generics, runtime allocation/channel, and optimizer pass

- Shared runtime linking (`ba907e4`): `lang build --runtime=shared` /
  `--link-runtime` for direct x86-64, ARM64, and fast assembles
  `librt_x64.S`/`librt_arm64.S` into deterministic fixed-name objects, links
  via built-in linker/adapters, and exposes all 143 ABI v5 symbols while
  preserving inline defaults/fallback.
- Monomorphization (`2b3a937`): generic functions, structs, enums,
  `Option[T]`/`Result[T,E]`-style instantiation, inferred/explicit type
  arguments, recursion, payload construction/matching, concrete re-validation,
  diagnostics, and VM/IR/native parity tests.
- Runtime (`c4224fb`): boundary-tagged coalescing allocator, Vyukov lock-free
  bounded MPMC channels on x64/ARM64 with active-sender close barrier,
  250 µs cancellation polls, and dynamically growable per-subsystem handle
  tables (65536 → 1,048,576 slots) preserving 143-symbol ABI v5.
- Optimizer (`08a6f64`): bounded canonical loop unrolling at -O2/-O3,
  proof-backed strength reduction for power-of-two div/mod, zero/one folding,
  same-kind cast removal, and min-size jump threading/fallthrough cleanup.
- Test-driver fixes (`9c05826`, `8dd3993`, `2e93f0a`) wire ssa.c/mono.c into
  harness builds; full gate green.

### Traits, dynamic linking, shared-runtime callsites, and -Oz pass

- Traits/impls (`502a3f3`): trait declarations with required/default methods,
  supertraits and cycle checks, `impl Trait for Type` signature/extra/missing
  checks, `(trait,type)` coherence, static method dispatch, generic bounds and
  monomorphization rejection, VM/IR/native parity tests.
- Dynamic executable profile (`746ea0d`): `lang link --dynamic`,
  `--dynamic-linker PATH`, `--needed LIB`, `--crt PATH`; deterministic ET_EXEC
  with `PT_INTERP`/`PT_DYNAMIC`, dynsym/dynstr/hash, eager PLT/GOT
  `JUMP_SLOT`/`GLOB_DAT`, libc resolution, CRT objects and custom `.so` inputs;
  dynamic-link test suite added to gate.
- Shared runtime callsites (`329897e`): direct x64/ARM64/fast shared mode now
  calls `lang_rt_*` directly for print/alloc/assert/string length/traps/checked
  arithmetic/bounds/div-zero, removes duplicate inline definitions, improves
  assembler/linker probing/fallback, and adds object-symbol/QEMU tests.
- Cold layout/proof elision (`34e587b`): min-size hot/cold block layout and
  branch inversion; optimizer constant-cast folding, strength identities, and
  direct-backend proof elision for bounds/asserts/contracts/divisors with trap
  receipts/stats and differential/trap parity tests.
- Gate test-driver fixes (`9c05826`, `8dd3993`, `2e93f0a`) and full gate green.

### Linus-style backend/codegen review fixes

- Source paths now attach to `LangIrModule` and flow into deterministic
  `.debug_line` entries; absolute host directories are stripped to the source
  filename for reproducibility.
- Fixed empty-input/zero-count allocation and `forbid_spills` bypass bugs in
  `size_pass` and SSA register allocation; spill slots are 8-byte word slots;
  fixed DWARF32 unit-length underflow and min-size instruction overflow checks.
- Direct/ARM64/fast backends: VM-compatible float-to-int cast traps/range
  semantics and f32 rounding, full XMM0-XMM15 encoding, SysV stack alignment
  fixes, object emitters no longer require `main` or emit strong `_start` by
  default, zero-code debug rows/sequence ends clamped, malformed-IR rejection
  instead of silent fallback, canonicalized `str.len`, OOM propagation and
  section-buffer checks, general data relocations, and mmap failure trapping.
- LLVM backend now emits declarations only and links the single shared ABI v4
  `librt_x64.S` runtime (no duplicate `lang_rt_*` definitions); pipeline
  resolves runtime source robustly and assembles it to a fixed-name object for
  deterministic outputs.
- Runtime ABI v2/v3: generation-tagged refcounted handle tables with deferred
  free, safe concurrent mutex/channel/task/thread join/destroy, and guarded
  thread stacks (`PROT_NONE` guard page); added race/guard stress tests.
- Build/CLI hardening: source-overwrite protection, atomic emit `-o` path
  support, strict flag/backend validation, safe mkstemp-fd atomic installs with
  file/parent fsync, exec-failure reporting via CLOEXEC pipe, stdout error
  checks, errno preservation, and `VERSION` Makefile dependencies.
