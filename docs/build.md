# Build Pipeline, IR, Optimizer, Verifier, and Native Backends

This document describes the pipeline under `src/ir/`, `src/codegen/`,
`src/backend/`, and `src/build/`. The production backends are the direct
x86-64 backend (default) and the LLVM backend (via `clang`). There is no C
code-generation path in the Lang build pipeline; C is only an `extern "C"`
FFI ABI target and benchmark competitor.

## CLI and API

`lang build [options] <file>`:

- `--backend=direct|arm64|fast|llvm` (default `direct`; `fast` uses the
  copy-and-patch development backend; `arm64` emits AArch64 asm/object/ELF);
- `--emit=ir|asm|obj|elf` writes to stdout by default, or atomically to
  `-o PATH` when given. `ir` is the textual Lang IR dump (available with
  the direct backend); `asm`/`obj`/`elf` use the direct x86-64 backend or
  the AArch64 backend with `--backend=arm64`. `--backend=llvm` and `--backend=fast` build
  executables only and reject `--emit`; `--backend=arm64` rejects
  `--emit=ir`;
- `--min-size` runs the deterministic IR min-size pass before direct,
  arm64, fast, and LLVM native builds, and before `--emit=ir` / direct and
  arm64 `--emit` modes.  For direct x86-64 executable output (`lang build
  --min-size` and `--emit=elf`) it additionally runs the section-level
  `src/backend/size_pass.c` GC/ICF/compact-layout stage over the emitted
  function/constant sections and reports deterministic `DirectX64SizeStats`;
  `--emit=obj` emits per-function/per-constant sections so `lang link
  --gc-sections` / `--icf` / `--min-size` can collect/fold them;
- `--runtime=inline|shared` (executable builds with `--backend=direct`,
  `arm64`, or `fast`; default `inline`, selected explicitly; shared mode is
  not auto-enabled). `--runtime=shared` (synonym `--link-runtime`) suppresses
  the inline allocator/print helpers and routes print, alloc, assert, bounds
  checks, trap blocks, `str_len` and checked arithmetic/div/mod calls directly
  to the shared ABI v6 `lang_rt_*` symbols (the fast backend keeps its inline
  arithmetic/bounds instruction templates where caching is involved but
  routes traps/assert/print/alloc/str_len through the shared ABI). It links
  `src/runtime/librt_x64.S` or `src/runtime/librt_arm64.S` plus a fixed-name
  adapter object converting the inline descriptor-pointer string convention
  to the shared by-value `LangStr` ABI (`__lang_rt_str_concat`,
  `__lang_rt_str_eq`, `__lang_rt_str_cmp`); all 160 `lang_rt_*` symbols are
  exposed, including concurrency, allocation, trap, print, string equality/
  ordering and checked-arithmetic entry points. On ARM64 the adapter also
  keeps `__lang_rt_init` for BSS string descriptors. The runtime and adapter are
  assembled with deterministic fixed names: GNU `as`/`aarch64-linux-gnu-as`,
  `clang`'s integrated assembler, or a gcc/clang driver (first working tool
  wins; `LANG_RUNTIME_AS` overrides and must be executable). Both x86-64 and
  AArch64 linking use the built-in ELF linker (the AArch64 static ET_EXEC
  path), so no external `ld`/`ld.lld` or `aarch64-linux-gnu-ld` is required
  and output is deterministic byte-for-byte. The flag is rejected for
  `--emit` builds and invalid with `--runtime=inline` for `--backend=llvm`;
  missing tools/sources fail cleanly with a diagnostic naming the missing
  tool, `LANG_RUNTIME_AS`, or `LANG_RUNTIME_SRC`;
- `-O0..-O3` (IR optimizer for `-O1+`; LLVM optimization level for the
  `llvm` backend). `--emit=ir` defaults to `-O1` when no `-O` flag is given;
  other emit/build modes default to `-O0`;
- LLVM release options: `--lto`, `--pgo=generate|use`, `--pgo-profile=PATH`,
  `--pgo-train`, `--autofdo=PATH`, `--bolt`, `--bolt-profile=PATH`,
  `--llvm-report`, `--keep-temps`. These require `--backend=llvm`; the CLI
  rejects LLVM-only flags with any other backend (exit 2). `--bolt-profile`
  requires `--bolt`, `--pgo-profile` requires `--pgo=generate|use`,
  `--pgo-train` requires `--pgo=generate`, and `--pgo=use` requires
  `--pgo-profile=PATH`;
- `-o PATH` output path. For a native build the default strips a trailing
  `.lore`; every other input (including extensionless files) gets `.out`
  appended, so the output can never be the source path. Input and output
  resolving to the same path string, device/inode, or canonical target
  (hardlinks, symlinks, relative aliases) are rejected with exit 2 before
  compiling or writing. The same check applies to `--emit=... -o PATH` and
  `lang link -o`;
- `--json` JSON diagnostics on stdout. All emit and JSON diagnostic writes
  check `fflush(stdout)`/`ferror(stdout)` and return exit 2 on stdout write
  failure.

`lang link [-o PATH] [--relocatable|--pie|--shared|--dynamic]
[--dynamic-linker PATH] [--needed LIB]... [--crt PATH]... [--soname NAME]
[--rpath DIRS|--runpath DIRS] [--enable-new-dtags|--disable-new-dtags]
[--start-group|--end-group] [--lazy] [--interpose] [--entry SYM]
[--force-plt] [--gc-sections] [--icf] [--min-size] [--json]
<object.o|lib.a|lib.so>...` links ELF64 x86-64 relocatable objects and Unix
`ar` archives (`.a`, ELF64 ET_REL members extracted on demand) with the
built-in linker (sections/symbols/relocations/PLT/GOT, optional executable
section GC, optional `--pie` static ET_DYN PIE, optional `--icf`
identical-section folding backed by `src/backend/size_pass.c`, `--min-size` =
GC + ICF, deterministic atomic output).  `--shared` emits a deterministic
ET_DYN shared object with `.dynsym`/`.dynstr`/`.hash`, `.rela.dyn`/`.rela.plt`,
`.plt`, `.got`/`.got.plt`, exported global symbols, dynamic
`RELATIVE`/`GLOB_DAT`/`JUMP_SLOT`/`R_X86_64_64` relocations and eager
`BIND_NOW` binding; with `--shared`, `.so` inputs are accepted and become
`DT_NEEDED` dependencies (resolved to `DT_SONAME` or the input basename),
while executable/PIE/relocatable output rejects `.so` inputs.  `--dynamic`
(or `--dynamic-linker PATH`) emits a deterministic fixed-base (`0x400000`)
`ET_EXEC` dynamic executable with `PT_INTERP` (default
`/lib64/ld-linux-x86-64.so.2`), `PT_DYNAMIC`, `.dynsym`/`.dynstr`/`.hash`,
`.rela.dyn`/`.rela.plt`, `.plt`/`.got`/`.got.plt`, eager `BIND_NOW`, and
`DT_NEEDED` (`libc.so.6` by default, `--needed LIB` explicit, or positional
`.so` inputs' SONAME/basename); `--soname NAME` emits `DT_SONAME`, and
`--rpath DIRS` emits `DT_RUNPATH` by default or legacy `DT_RPATH` with
`--disable-new-dtags` (`--runpath DIRS` always emits `DT_RUNPATH`).
`--start-group`/`--end-group` (and `-(`/`-)`) are accepted and
balanced-delimiter-checked; archive rescanning is already unconditional, so
unbalanced delimiters are rejected with exit code 2 while groups do not
change resolution order.  Undefined symbols such as libc `puts`/`exit`
are resolved by the dynamic linker through PLT/GOT/`JUMP_SLOT`/`GLOB_DAT`.
A generated `_start` calls `main` and libc `exit` when no input defines
`_start`; `--crt PATH` (repeatable) adds a CRT ET_REL object (for example
`/usr/lib/crt1.o`) before positional inputs, whose `_start` is then used.
Dynamic executables are `ET_EXEC` only (no dynamic ET_DYN PIE), ignore
GC/ICF.  GNU hash (`.gnu.hash`/`DT_GNU_HASH`), AArch64 lazy PLT binding,
shared-library interposition (`--interpose`), thin-archive BSD long names,
linker-script `MEMORY`/`INCLUDE`/wildcards, and default/weak symbol-version
metadata (`.gnu.version`/`.gnu.version_d`/`.gnu.version_r` with
`DT_VERSYM`/`DT_VERDEF`/`DT_VERNEED`) are supported.  Named symbol-version
binding, versioned relocatable inputs, TLS relocations and `DT_INIT_ARRAY`
remain unimplemented (structured diagnostics where applicable); see
`docs/link-pipeline.md` for details.
`--shared`/`--dynamic` cannot be combined with `--pie` or `--relocatable`;
GC/ICF are currently ignored for shared and dynamic output (as for
relocatable output).  Relocation failures report type, section, offset and
symbol.

`lang run` uses the bytecode VM interpreter for conformance/development.
`lang build` produces freestanding native x86-64 ELF executables with raw
Linux syscalls (no libc/CRT).

`lang test [--json] [--engine=vm|native] [--list] [--changed|--all]
[--cache-dir DIR] [--filter SUBSTR] <file.lore>...` runs in-language
`test "..."` declarations on the VM (default) or the direct native engine
(`--native`/`--engine=native`; `--vm`/`--engine=vm` select VM). Test/import
reachability is computed from the loader's resolved module graph: each test
receipt hashes its declaration slice plus the non-test source of its
declaring module and transitively imported modules, keyed by engine so VM and
native receipts stay separate. Receipts live under `--cache-dir` (or
`$LANG_TEST_CACHE`, default `.lang-cache/test`). `--list` prints selected
tests (`--json` adds digest/changed fields) without executing;
`--changed` executes only missing or invalidated tests and reports cached
tests separately; `--all` forces execution and is mutually exclusive with
`--changed`. Plain `.lore` execution remains the default and directories
still delegate to `scripts/run_conformance.py`.

The public API lives in `src/build/build.h`:

```c
int lang_build_file(const char *path, const char *out_path, int opt_level,
                    int json);
int lang_build_direct_file(const char *path, const char *out_path,
                           int opt_level, int json);
int lang_build_llvm_file(const char *path, const char *out_path,
                         int opt_level, int json);
int lang_paths_refer_to_same_file(const char *a, const char *b);
int lang_emit_ir_file_opt(const char *path, int opt_level, int json);
int lang_emit_ir_file_opts(const char *path, int opt_level, int json,
                           int min_size);
int lang_emit_ir_file_opts_path(const char *path, int opt_level, int json,
                                int min_size, const char *out_path);
int lang_emit_asm_file_opt(const char *path, int opt_level, int json);
int lang_emit_obj_file_opt(const char *path, int opt_level, int json);
int lang_emit_elf_file_opt(const char *path, int opt_level, int json);
int lang_emit_llvm_file_opt(const char *path, int opt_level, int json);
int lang_emit_llvm_file_opts(const char *path, int opt_level, int json,
                             int min_size);
int lang_emit_llvm_file_opts_path(const char *path, int opt_level, int json,
                                  int min_size, const char *out_path);
/* Direct/arm64 emit `_opts` and `_opts_path` variants follow the same shape. */
int lang_build_direct_file_runtime(const char *path, const char *out_path,
                                   int opt_level, int json, int min_size,
                                   int runtime_mode); /* LANG_RUNTIME_* */
int lang_build_arm64_file_runtime(const char *path, const char *out_path,
                                  int opt_level, int json, int min_size,
                                  int runtime_mode);
int lang_build_fast_file_runtime(const char *path, const char *out_path,
                                 int opt_level, int json, int min_size,
                                 int runtime_mode);
/* Legacy wrappers kept for the CLI: default optimization level 1. */
int lang_emit_ir_file(const char *path, int json);
int lang_run_native_file(const char *path, int json);
```

The plain `lang_emit_*` functions write to stdout and verify stdout was
flushed successfully. Every emit family also has `*_opts_path(...,
min_size, out_path)` variants: `out_path == NULL` writes to stdout, while a
non-NULL path installs the output atomically and refuses an output path that
refers to the input file. Text outputs (IR/assembly) and relocatable objects
are created with mode `0644`; ELF executables and native builds use `0755`.

The `--backend=llvm` CLI path goes through `lang_llvm_pipeline_build_path`: it
emits deterministic textual LLVM IR, assembles the shared runtime
`src/runtime/librt_x64.S` to a fixed-name object, links both with `clang`
(`CLANG` overrides) in a deterministic environment, and installs the output
atomically. `lang_build_llvm_file` is a thin wrapper over the same pipeline
with deterministic defaults.

Return values are `0` success, `1` compile/verify/optimizer/backend failure,
and `2` usage or I/O error (including stdout write failures). Human
diagnostics go to stderr; with `json != 0` diagnostics use the schema_version
1 JSON document on stdout.

`lang_build_file` is an alias for `lang_build_direct_file`. The
direct/ARM64/fast backends emit into memory and install atomically as
described below.

## Pipeline

```
source file
  -> lang_parse_source            (frontend lexer + parser)
  -> lang_ir_inject_builtins      (builtin/constructor synthetic externs)
  -> lang_check_module            (frontend type checker)
  -> lang_ir_lower_module         (typed stack-machine IR)
  -> lang_ir_verify_module        (fails closed with E0000 issues)
  -> lang_ir_optimize_module      (only when opt_level >= 1; -O0 is a no-op)
  -> direct x86-64 backend        (default: asm/obj/freestanding ELF64)
     or LLVM pipeline             (--backend=llvm: emit IR, assemble
                                   src/runtime/librt_x64.S, clang -O<n>)
     or --runtime=shared          (direct/arm64/fast: emit shared-ABI object,
                                   assemble librt_x64.S/librt_arm64.S and the
                                   string-concat adapter, link)
```

## Typed IR

`src/ir/ir.h` defines a small deterministic stack-machine module IR:

- **Type table**: fixed primitive entries `void, bool, i32, i64, u32, u64,
  f64, str` at indices `0..7`, followed by canonical array types
  (`elem` type index, `len`), struct types (`name`, ordered fields with names
  and type indices), and enum types (`name`, ordered variants with names and
  payload type arrays) in first-use order. Aggregate dependencies always
  precede the aggregate that uses them.
- **String table**: length-delimited byte strings, deduplicated in insertion
  order (binary safe, strings may contain NUL).
- **Globals table**: scalar/str/array/struct/enum globals. Their initializers
  are lowered into a synthetic `__lang_init_globals` function.
- **Function table**: user functions and extern declarations (builtins and
  synthetic struct constructors are handled as dedicated instructions).
  Functions carry parameter/local type tables, a flat instruction list, source
  line/column metadata, and a label count.
- **Instructions** carry an opcode, principal type index, two integer
  operands, and literal values:
  - literals: `push.i32/i64/u32/u64/bool/f64/str`
  - storage: `load/store.local`, `load/store.global`
  - arrays: `array.new`, `array.get`, `array.set`
  - aggregates: `struct.new` (fields in order), `struct.get` (field index),
    `struct.set` (pops struct, value; pushes updated struct), `enum.new`
    (variant index + payload count), `enum.tag` (pushes i32 tag),
    `enum.payload` (variant + payload index; pushes payload)
  - strings: `str.len` (pops str, pushes u32), `str.get` (pops str,index,
    pushes u32 byte), `add` with type `str` (concatenation), and
    `eq/ne/lt/le/gt/ge` with type `str` (bytewise lexical comparison)
  - control flow: `jmp`, `jz`, `jnz`, `label`, `ret`
  - calls: direct `call` and typed `call.builtin`
  - checked arithmetic, division/modulo, bitwise/shift, numeric casts,
    compound assignment lowering.

`lang_ir_emit_text` prints a deterministic textual dump (`ir v1`) with no
pointers, timestamps, or absolute paths.

## Optimizer and verifier

`src/ir/optimize.c` runs only for `opt_level >= 1`. `-O0` is a strict
no-op. Every pass is bracketed by the verifier, which fails closed with
`E0000` if any rewrite would produce invalid IR. At `-O1` the per-function
cleanup fixpoint runs:

- constant folding and basic-block local constant/copy propagation
  (`LOAD_LOCAL` rewritten to literal pushes or the copied source local);
- bounded cross-block CFG constant/copy propagation: a deterministic forward
  must-analysis merges constants/aliases of locals over reachable predecessor
  edges and rewrites a `LOAD_LOCAL` to a literal push or to the source local
  when every reachable path agrees. The analysis is skipped (no rewrite) if
  the fixed budget is exceeded (`n_instrs > 50000`, `n_locals > 4096`, or
  `blocks * locals > 262144` cells) or if it does not converge within 64
  rounds, so it can only ever run on validated converged facts;
- redundant local-store lowering (storing a local's current constant/alias
  back is a `POP`) plus CFG liveness-based dead local-store cleanup: a
  `STORE_LOCAL` with no path to a subsequent `LOAD_LOCAL` before an overwrite
  is lowered to a stack-balanced `POP`, preserving RHS evaluation, traps and
  side effects;
- safe algebraic identity strength cleanup (`x + 0`, `x - 0`, `x * 1`,
  `x / 1`, `x ^ 0`, `x | 0`, `x & ~0`, shift-by-zero on integer types only);
  operations that can trap on overflow/divide/range (including float
  identities that change signed-zero/NaN behaviour) are not rewritten;
- proof-backed strength reduction / check elision for provably safe
  constant operands: unsigned `x / 2^k` becomes `x >> k`, unsigned
  `x % 2^k` becomes `x & (2^k-1)` (the literal non-zero power-of-two divisor
  proves R0003 cannot fire and removes the division entirely), integer
  `x * 0` / `x & 0` materialise a literal 0 after dropping the already-evaluated
  operand, `x | ~0` materialises all-ones, `x ^ ~0` becomes `BITNOT`, integer
  `x % 1` materialises literal 0, and same-kind casts are removed without
  losing constant facts. In-range constant checked casts (including narrow
  integer targets such as `u8`/`u16` and checked `u32 -> i32`) fold to typed
  literal pushes using the exact VM bounds; an out-of-range constant cast is
  deliberately left in place so its R0002 trap is preserved. Trapping
  algebraic identities (`x + 0`, `x - 0`, `x * 1`, `x / 1`, shifts by 0) also
  count their eliminated overflow/divide/shift checks; operations whose
  overflow or truncation behavior is not identical are left untouched (in
  particular signed division/shift and out-of-range checked casts);
- dead pure-instruction elimination (`PUSH`/`LOAD_LOCAL`/`LOAD_GLOBAL`/`DUP`
  immediately discarded by `POP`);
- constant conditional-branch folding (`PUSH_BOOL; JZ/JNZ`), NOT-feed branch
  inversion (`NOT; JZ/JNZ` becomes the opposite branch with the `NOT`
  removed, which is safe because the branch is the only consumer of the
  boolean), jump threading through label-only trampoline blocks,
  fallthrough-jump removal, and CFG unreachable-block cleanup with dense label
  compaction.

At `-O2`/`-O3` four additional deterministic passes run between cleanup
fixpoints:

- **Bounded counted-loop unrolling** for canonical straight-line loops
  (`label L; load iv; push limit; cmp; jz/jnz exit; body; load iv; push step;
  add/sub; dup; store iv; pop; jmp L; label exit`) whose initial `iv` is a
  literal constant established in the fallthrough preheader, whose header
  has no other incoming jumps, and whose body contains no labels, jumps,
  returns or other `iv` stores. Iterations are evaluated by checked constant
  folding; at most `LOOP_UNROLL_MAX_ITERS=8` iterations with at most 32 body
  instructions are unrolled. The latch increment is removed only when every
  intermediate increment is proven non-trapping; otherwise (larger/unbounded
  trip counts or any possible overflow) the loop is left unchanged so exact
  R0002/R0003 trap order is preserved. Each cloned body substitutes the
  iteration's constant for `iv` and the final constant is stored back so
  post-loop uses observe the same value.
- **Bounded 2x counted-loop unrolling** for the same canonical loops when the
  literal trip count is larger than the full-unroll cap but at most
  `LOOP_UNROLL2_MAX_TRIP=1024` and every intermediate increment is proven
  non-trapping. The straight-line body and latch increment are cloned twice
  per iteration with one header comparison per pair; an odd trip count peels
  one leading iteration before the preserved loop header. Every intermediate
  increment stays at its original position so exact R0002/R0003 trap order is
  preserved, while statically true intermediate loop conditions (which have
  no side effects) are dropped. Stats report `loops_partially_unrolled`,
  `loop_partial_unroll_pairs` and `loop_partial_unroll_instrs_added`.
- **Small-function inlining**, only for non-extern callees. Argument
  evaluation order, source line metadata and all tracing/trapping instruction
  order are preserved; callee `ret` points become jumps to a fresh
  continuation label and callee locals/labels are remapped into freshly
  appended slots. Budgets are fixed
  (`LANG_IR_INLINE_MAX_CALLEE_INSTRS=24`, `LANG_IR_INLINE_MAX_SITES=64`,
  `LANG_IR_INLINE_MAX_ADDED=512`, `LANG_IR_INLINE_MAX_DEPTH=2` in
  `src/ir/optimize.h`); call-graph cycles are rejected by a cycle guard.
- **Loop-invariant pure-expression hoisting** for natural single-header loop
  regions (validated so no external edge enters the loop interior). Only a
  contiguous, self-contained expression made of literal pushes, loads of
  locals not written anywhere in the loop region, and provably non-trapping
  operations (bitwise ops, `not`, integer/bool/float/string comparisons) is
  hoisted. The copied expression and a fresh `$licm<N>` temporary store are
  placed at a new preheader label before the loop header; external entries
  are retargeted to the preheader while backedge jumps keep targeting the
  header, and the original body slice becomes a load of the temporary.
  Overflowing arithmetic, division/remainder, checked casts, memory writes
  and calls are never hoisted, so zero-trip loops cannot gain traps. Hoisting
  adds a store+load pair and a temporary local while removing dynamic work
  from the loop; static instruction count can grow by two per hoist.

`lang_ir_optimize_module_stats()` publishes deterministic counters for
folded constants, copy propagations, cross-block propagated constants/copies,
redundant/dead local stores, constant branch folds, NOT-branch inversions,
jump threading, unreachable instructions removed, algebraic simplifications,
proof-backed strength reductions and elided trap checks, unrolled loops /
cloned iterations / instructions added by unrolling, 2x partially unrolled
loops / cloned pairs / instructions added, loop-invariant hoists,
and inlined sites/added instructions plus recursive/budget/depth rejections. Cross-block rewrites also increment the
aggregate folded-constant / copy-propagation counters. Stats are zeroed on
entry and only published on success. Dead-global/string/local-table cleanup
is performed by the separate `--min-size` pass (`docs/min-size.md`).

`src/ir/verify.c` fails closed with `E0000` issues: structural checks over
types, strings, globals, functions, parameters/locals, labels, jump targets,
instruction field ranges, call arity/types, opcode/type consistency,
abstract-stack typing across CFG joins, and local initialization dataflow.

## Direct x86-64 backend

`src/backend/direct_x64.{h,c}` is a self-contained x86-64 backend with a
parallel binary encoder and AT&T GAS textual emitter:

- 64-bit word value model; booleans are 0/1 words, floats are IEEE-754 f64
  in SSE2 registers;
- per-function stack-depth/type analysis, frame layout, and stack-slot
  lowering with spilling;
- SysV calling convention for calls/returns (up to 6 GP / 8 SSE register
  args, stack args beyond that);
- raw Linux syscalls for I/O and heap allocation (`mmap`-backed arena with
  bump pointer; size rounding overflow, `heap_cur + size` overflow, and
  `mmap` errors in the Linux `[-4095, -1]` range all trap with "out of
  memory" and exit `1`); traps emit the `R0001` (bounds), `R0002`
  (overflow/cast-out-of-range), `R0003` (divide-by-zero) codes and exit
  `101`; assertion failures exit `1`;
- the SSE2 encoder accepts the full XMM0..XMM15 register set with REX.R/REX.B
  extension bits; `direct_x64_encode_xmm_high_probe` emits a raw executable
  probe mixing XMM8..15 with XMM0..7 sentinels, exercised at runtime by
  `tests/backend/test_direct_ssa_dwarf.py`;
- the stack-depth/type analyzer is also exposed as
  `direct_x64_analyze_module` for fail-closed diagnostics; malformed IR
  (stack underflow, type mismatch, invalid call/builtin/label) is rejected
  by the analyzer or SSA validation with `E0000` issues instead of falling
  back to code generation;
- `direct_x64_emit_asm` emits deterministic GAS assembly;
- an SSA-based lowering path (`lang_ssa_convert_function` + liveness +
  linear-scan allocation) assigns values to callee-saved registers or spill
  slots, with stack-slot lowering as fallback;
- `direct_x64_emit_object` emits a deterministic ELF64 `ET_REL` object with
  one `.text.<sanitized-function-name>` section per emitted function/runtime
  helper/trap block/startup, one `.rodata.<name>` / `.data.<name>` section
  per constant (`.bss` stays one NOBITS section), matching
  `.rela.<section>` relocation sections (PC32 for labels/data, PLT32 for
  calls, R_X86_64_64 for descriptor pointers), `.symtab` (local section and
  runtime-helper symbols plus globals/undefined externs), `.strtab`,
  `.shstrtab`, `.note.GNU-stack`, and non-alloc DWARF v4
  `.debug_line/.debug_info/.debug_abbrev/.debug_str` plus `.eh_frame` when
  linked with `dwarf_line.c`/`dwarf_info.c`; object debug addresses remain
  flat-code-relative (deterministic, no debug relocations).  Object emission
  does not require `main` and does not define a strong `_start` by default
  (`direct_x64_emit_object_ex(..., include_startup=1)` opts into startup
  emission); `lang link` synthesizes startup when linking objects that define
  `main` without `_start`.  Per-function/per-constant sections let
  `lang link --gc-sections` and `--icf` / `--min-size` drop/fold individual
  direct functions and constants;
- `direct_x64_emit_executable` emits a deterministic freestanding x86-64
  Linux `ET_EXEC` executable with `_start`, R+X code, R+W data, no
  interpreter/CRT/libc, entry `_start`, and non-alloc DWARF v4 line/info
  sections plus `.eh_frame` and `.eh_frame_hdr`;
- `direct_x64_emit_executable_min_size_ex` (used by `lang build --min-size`
  and `--emit=elf`, with `direct_x64_emit_executable_min_size` as a
  no-stats wrapper) feeds the direct per-function/constant sections and
  PC32/ABS64 relocations into `size_pass_run()`, then emits a compact
  freestanding `ET_EXEC` from the result: `_start` is the GC root, dead
  functions/helpers/traps/constants are dropped, identical machine-code
  functions and read-only constants fold/merge, code+rodata share the packed
  R+X segment, and writable data gets a page-aligned R+W segment.  The
  section header table and DWARF/unwind metadata are omitted in this size
  mode; `DirectX64SizeStats` carries the deterministic size report.  When
  `size_pass.c` is not linked into a standalone harness it falls back to
  `direct_x64_emit_executable` with zero stats;
- `direct_x64_free` releases emitter buffers.

`src/backend/dwarf_info.{h,c}` builds deterministic DWARF v4 compile-unit
metadata: one `DW_TAG_compile_unit`, deterministic type DIEs, and one
`DW_TAG_subprogram` per source function. The direct x86-64 and ARM64 backends
build a `DwarfTypePool` from `LangIrModule.types` so aggregate kinds are full
DIE trees instead of opaque base types:

- scalar types are `DW_TAG_base_type` (`bool`, `i32`, `i64`, `u32`, `u64`,
  `f64`, `char`);
- aggregate and string values use the backend's 8-byte word representation:
  the value type is a `DW_TAG_pointer_type` (byte size 8) to the aggregate
  DIE. Structs are `DW_TAG_structure_type` with `DW_AT_byte_size = 8*fields`
  and `DW_TAG_member` children carrying names, type references and
  `DW_AT_data_member_location = 8*k`; fixed arrays are `DW_TAG_array_type`
  with element type, byte size, `DW_AT_byte_stride = 8` and a
  `DW_TAG_subrange_type` with `DW_AT_count`; enums are
  `DW_TAG_enumeration_type` with an underlying signed integer type and
  `DW_TAG_enumerator` children (`DW_AT_const_value` = variant index); `str`
  is a `DW_TAG_structure_type` named `str` with `data` (pointer to `char`)
  and `len` (`u64`) members. Struct member/array element/enum underlying and
  pointer target references are patched after DIE emission, so the pool may
  reference forward types deterministically. Callers that supply no pool
  (for example fast-dev) keep the legacy opaque 8-byte base-type encoding;
- subprograms carry `DW_AT_name`, `DW_AT_low_pc`/`DW_AT_high_pc`,
  `DW_AT_decl_file` (file 1 of `.debug_line`), `DW_AT_decl_line` (exact
  declaration line from `LangIrFunction.decl_line`, falling back to the
  first real IR instruction line or 1 for synthetic/empty bodies),
  `DW_AT_frame_base` = `DW_OP_call_frame_cfa`, and `DW_AT_type` resolving to
  the aggregate/scalar return type. Formal parameters are
  `DW_TAG_formal_parameter` children with names, declaration lines, resolved
  types and location expressions. Locals live in nested
  `DW_TAG_lexical_block` scopes: the direct backends emit a conservative
  nested chain (ARM64 groups equal-range locals into one block) whose PC ranges are suffix unions of the locals' observed
  live-range PCs (first/last local reference in the emitted code), so every
  variable's block contains its live range while sibling blocks never overlap
  and child ranges stay inside their parent. This is range-aware scoping
  without requiring a `.debug_loc` section; the builder also accepts an
  arbitrary nested block tree and a legacy function-body block when no
  blocks are supplied. Locations are `DW_OP_fbreg` offsets relative to the
  CFA for both ARM64 stack slots and the direct x86-64 frame/SSA debug home
  slots (maintained on prologue parameter initialization and local stores);
  the builder API also supports register location expressions. The builder
  emits `.debug_abbrev`, a deduplicated sorted `.debug_str`, and `.eh_frame`
  CIE/FDE records. The x86-64 CFI uses `rsp+8` at entry with `rip` at CFA-8,
  the `push rbp; mov rsp,rbp` prologue (`rbp+16` body rule), and at the
  post-prologue PC emits `DW_CFA_offset` rules for each callee-saved register
  the SSA allocator stored in the frame (at CFA-16-8*k). The AArch64 CFI uses
  `sp+0` at entry and the `stp x29,x30,[sp,#-16]!` + stack-adjustment
  prologue (`sp+16`..`sp+16+framesize`, `x29` at CFA-16, `x30` at CFA-8).
  Both emit one FDE with a PC range per source function.

Addresses follow the `.debug_line` convention (`.text`-relative for objects,
final virtual addresses for executables) and no relocations are emitted;
`.eh_frame` and the debug sections are non-alloc `SHT_PROGBITS` metadata.
Direct x86-64 and ARM64 **executables** additionally carry a non-alloc
`.eh_frame_hdr` section built by `dwarf_eh_frame_hdr_build()` (and the
equivalent ARM64 writer helper): version 1 with
`eh_frame_ptr_enc = DW_EH_PE_pcrel|sdata4 (0x1b)`,
`fde_count_enc = DW_EH_PE_udata4 (0x03)`,
`table_enc = DW_EH_PE_datarel|sdata4 (0x3b)`, and a binary-search table
sorted by FDE initial location whose entries point at the matching FDE
records in `.eh_frame`. Both header builders validate the CIE shape (version
1, empty augmentation), reject malformed/truncated records and reject FDEs
whose CIE pointer does not reference an earlier valid CIE, and reject counts
or PC/data-relative displacements that do not fit the encoded width. `.eh_frame`/`.eh_frame_hdr` executable section
headers carry their final virtual addresses so the PC/data-relative encoding
is self-consistent; the sections remain non-alloc and are not mapped by a
PT_LOAD, matching the freestanding no-dynamic-unwinder design. Relocatable
objects omit `.eh_frame_hdr`; the Lang linker ignores debug/unwind sections,
so object round-trip/link behavior is unchanged.

Debug-line rows are recorded only for instructions that actually emit code:
zero-code NOP/POP/label rows and unreachable tails produce no rows, duplicate
addresses are suppressed, row addresses are clamped to `.text`, and each
function's end-sequence address is clamped to the function/text end.

The direct backend covers scalars, recursion, arrays, structs, enums/match,
strings, compound assignments, casts, bit operations, calls, `print_*`/
`eprint_*`/`assert`/`str_*` builtins. Casts follow VM semantics: f64→integer
traps `R0002` for NaN/infinity/out-of-range (`[-2^63, 2^64)`), unsigned
targets map negative values to 0 and handle `>=2^63`, and f32 casts round
via binary32. `str.len` canonicalizes its `u32` result, debug line rows are
only recorded for emitted code, malformed IR produces analyzer/SSA `E0000`
diagnostics, and encoder/OOM failures propagate. `lang
build` defaults to this backend.

## LLVM backend and release pipeline

`src/codegen/emit_llvm.{h,c}` lowers the same verified IR to deterministic
LLVM IR text (functions, globals, string literals, structs/enums,
SSE2-compatible scalar arithmetic, traps/asserts). It does not define runtime
helpers: the single shared runtime ABI v6 (`src/runtime/librt_x64.S`, with
headers `src/runtime/librt.h` and `src/runtime/librt_llvm.ll`) owns every strong
`lang_rt_*` symbol. Emitted IR declares the shared `lang_rt_*` helpers, and
string equality/ordering calls the shared `lang_rt_str_eq`/`lang_rt_str_cmp`
symbols, and the remaining internal helper (`__lang_llvm_contract_check`) uses
private `internal` linkage under `__lang_llvm_*`, so linking generated IR with
`librt_x64.S` cannot create duplicate definitions or contradictory trap/print
semantics.

The release pipeline in `src/build/llvm_pipeline.{h,c}` drives `clang` with a
deterministic environment and `-frandom-seed`: it locates
`src/runtime/librt_x64.S` (explicit `runtime_path`, `LANG_LLVM_RUNTIME`, or
repository/executable discovery), assembles it once to `<work>/librt.o`, and
links it with the generated IR. It supports LTO, PGO generate/use
(`llvm-profdata`), AutoFDO sample profiles, and BOLT (`llvm-bolt`) with
deterministic fallback/skip behavior documented in `docs/llvm-pipeline.md`. A
missing runtime source fails cleanly with an error naming `librt_x64.S` and
`LANG_LLVM_RUNTIME`. LLVM IR text emission is available through the API
(`lang_emit_llvm_file_opts` / `lang_emit_llvm_file_opts_path`, including
`--min-size`) and through `lang build --backend=llvm --emit=ir` (textual LLVM
IR; `--emit=llvm` is not a CLI spelling). `--emit=ir` without
`--backend=llvm` still emits Lang stack IR (`ir v1`). Manual users of the
emitted LLVM IR must supply `src/runtime/librt_x64.S` assembled to a
fixed-name object.

## Fast development backend, min-size, linker, and librt

- `src/backend/fast_dev.{h,c}` is a TPDE-style copy-and-patch x86-64
  development backend (693 pre-encoded template stubs, deterministic ELF
  executable) selected by `--backend=fast`.
- `src/ir/min_size.{h,c}` implements the `--min-size` IR pass (CFG dead-block and
  pure dead-expression cleanup, unused local/type compaction, fixed-point dead
  globals/strings, duplicate string merge, identical-function folding) used by
  `lang build --min-size`; `src/backend/size_pass.{h,c}` is the section-level
  GC/ICF/compact-layout pass wired into both the direct `--min-size`
  executable writer (`direct_x64_emit_executable_min_size_ex`, which
  consumes the compact layout and report) and the built-in linker's link-time
  ICF path (`lang link --icf` / `lang link --min-size`).
- `src/build/link_pipeline.{h,c}` wraps `src/backend/elf_exec.{h,c}` with the
  CLI-ready linker pipeline used by `lang link`, including executable, static
  PIE, relocatable, shared-object (`ET_DYN` with dynamic tables, PLT/GOT and
  `DT_NEEDED` shared-object inputs) and dynamic-executable (`ET_EXEC` with
  `PT_INTERP`, `DT_NEEDED`, libc-symbol PLT/GOT resolution and optional CRT
  object inputs) output.
- `src/runtime/librt.h` ABI v6 provides 8/16/32/64-bit atomics (including
  fetch-and/or/xor), futex, threads, mutexes, rwlock/condvar/once, bounded
  channels with try/timeout-send/recv, bounded M:N worker-pool tasks with
  pooled guarded task stacks/TCBs, delayed tasks, timer handles, scheduler
  stats/graceful shutdown, per-thread frames, monotonic timing/timed waits,
  and cancellation-aware futex waits in `librt_x64.S` (x86-64 Linux) and
  `librt_llvm.ll` with work-stealing per-worker task queues and extended 65536-slot handle tables and tests under
  `tests/runtime/` (including a best-effort pthread/TSan protocol harness).
  The LLVM backend links this shared runtime (`librt_x64.S`) into every
  executable; the direct/fast/ARM64 backends default to inline syscall
  helpers and can opt into the shared runtime with `--runtime=shared`.
- `src/runtime/librt_arm64.S` is the AArch64 Linux implementation of the
  same ABI v6 surface (all 160 symbols, no undefined symbols): freestanding
  GNU-as-compatible AArch64 assembly using raw Linux syscalls, `tpidr_el0`
  thread-local TCBs, LL/SC spinlocks/atomics, the AArch64 raw `clone`
  argument order, and AAPCS64 calling convention. It mirrors the x86-64
  allocator/frame/trap/handle-table/channel/mutex/rwlock/cond/once/thread
  design, bounded M:N scheduler, delayed tasks, timers, and cooperative
  cancellation semantics. `tests/runtime/test_librt_arm64.py` plus
  `tests/runtime/selftest_arm64.S` verify symbol parity, ELF type/machine,
  and runtime behavior under `qemu-aarch64-static`/`qemu-aarch64`; the test
  skips cleanly when an AArch64 assembler/linker or QEMU is unavailable and
  is wired into `scripts/gate.sh`. The direct ARM64 backend defaults to its
  inline syscall helpers and selects this runtime with
  `lang build --backend=arm64 --runtime=shared` when an AArch64 assembler
  (`aarch64-linux-gnu-as` or `clang`) is available; linking needs only the
  built-in AArch64 static ELF linker. The LLVM pipeline selects its target
  runtime automatically. `tests/runtime/test_shared_runtime.py` covers the
  x86-64 and AArch64 shared-runtime build modes (including a no-external-ld
  AArch64 build) and skips AArch64 execution cleanly without an AArch64
  assembler/QEMU.
- `src/backend/arm64_direct.{h,c}` is the direct AArch64 backend
  (`direct_arm64_emit_asm/object/executable` and
  `direct_arm64_analyze_module`) used by `--backend=arm64`, with Linux
  syscalls, traps, aggregate/string lowering, hardware scalar FP/SIMD `f64`
  arithmetic/comparisons/conversions (no floating-point runtime helpers),
  QEMU parity tests, deterministic
  DWARF v4 `.debug_line` in objects and debug executables, `.note.GNU-stack`
  objects, ELF section metadata for debug executables, and a hardened
  malformed-IR analyzer matching `direct_x64` (fail-closed `E0000`
  diagnostics for stack underflow/type mismatch/invalid indices or targets/
  duplicate labels/bad builtins/calls). ARM64 objects intentionally emit no
  `.rela.data`: ordinary `.data` contains only raw literal/message bytes;
  string descriptors live in `.bss` and are filled at startup, and symbol
  references are `.rela.text` entries except optional ABS64
  `__lang_bt_meta` code-pointer metadata relocations.

## Supported language subset

- Functions, parameters, recursion, direct calls; `extern "C" fn` calls.
- Scalars: `i32`, `i64`, `u32`, `u64`, `bool`, `f64`, `str` (`isize`/`usize`
  map to `i64`/`u64`; narrow `i8`/`i16` map to `i32`, `u8`/`u16` to `u32`,
  and `f32` to `f64` in IR).
- Locals, constants, scalar/array/struct/enum globals.
- Assignment, arithmetic/comparisons/logical/unary operators, short-circuit
  `&&`/`||`, `if`/`else`/`else if`, `while`, `loop`, `for v in array`,
  `for v in str`, `return`, block expressions, labeled loops (`label: while`
  / `label: loop` / `label: for` and the `'label:` alias) with labeled
  `break label;` / `continue label;`.
- `defer { ... }` cleanup executes in LIFO order on every scope exit
  (fallthrough, `return`, `break`, `continue`, including exits from nested
  scopes and labeled jumps) in the VM and all native backends; the lowering
  emits cleanup using existing IR operations so direct/ARM64/fast/LLVM share
  one implementation. `errdefer` runs in the same LIFO order on `?` error
  propagation and explicit `return` of `Err`/`None`, and is skipped on
  normal returns.
- `?`/`??` propagation lowers to existing enum tag/payload ops plus branches
  and temporary locals (no new IR opcode), so VM/direct/ARM64/fast/LLVM
  share identical success/error/default semantics; declared non-generic
  `impl From for Target { fn from(src: Source) -> Target { ... } }`
  conversions are lowered as hidden IR functions and invoked on `?` error
  paths. Local `drop Type { ... }` bodies are inlined after defer cleanup in
  reverse declaration order on every structured scope exit.
- Fixed-size arrays with literals, indexing, indexed assignment, `for`
  iteration, and runtime bounds checking.
- Structs: constructor calls `Pair(a, b)`, field reads `p.a`, field writes
  `p.a = v` including nested field lvalue chains. Structs are passed/returned
  by value (heap-represented in the direct/LLVM value model).
- Enums with payloads: unit variants `Shape::Empty`, payload constructors
  `Shape::Circle(r)` / `Shape::Rect(w, h)`, and `match` statements with
  enum-path patterns, payload-binding patterns (`Shape::Circle(r)`,
  `Option::Some(x)`, `Result::Ok(x)` / `Result::Err(e)`, nested sub-patterns
  such as `Outer::Wrap(Inner::Pair(true, s))`), wildcard `_`, binding patterns
  (`k`), integer/bool/string literal patterns with decoded string escapes, and
  guards (`if cond`). Path patterns without `(...)` match only the tag; with
  `(...)` the sub-pattern count must equal the variant payload arity (`E0201`)
  and each payload is typechecked (`E0200`). Bindings are immutable fresh
  locals scoped to the arm guard/body with linearity/ownership checks
  (`E0302`-`E0304`). String patterns lower to deterministic byte-length +
  byte-content equality. A non-exhaustive match fails closed at runtime with
  exit `1` (assertion-style runtime error).
- Strings: `str_len` (returns `usize`), `str_concat`, `str + str`
  concatenation, `s[i]` byte indexing with `R0001` bounds traps,
  `==`/`!=` equality, lexical `<`/`<=`/`>`/`>=` ordering, and `for` over
  string bytes.
- Builtins: `print_str`, `print_i32`, `print_i64`, `print_u32`, `print_u64`,
  `print_bool`, `print_nl`, `eprint_str`, `eprint_nl`, `assert`, `str_len`,
  `str_concat` (pre-registered as a prelude surface by the type checker and
  injected as declarations before IR lowering when not already declared).
- Casts: numeric/bool `expr as T` is lowered to `LIR_CAST`; integer narrowing
  and signedness casts range-check and trap `R0002` "cast out of range" on
  VM/direct/ARM64/fast/LLVM, while casts inside `unchecked "reason" { ... }`
  keep the truncating conversion. `unchecked` blocks require a non-empty
  reason string, optionally accept `requires cond` (checked as `R0004`), and
  `extern "C"` calls outside `unchecked` are rejected (`E0200`); `lang audit`
  still reports every block.
- `main` returning `void` or an integer type, with no parameters.

## Imports and module linking

Before type checking and lowering, the build pipeline loads the root file and
all transitive imports (`import std::math;` resolves to `stdlib/math.lore`;
relative imports resolve against the importing file and its `src/` directory,
`self::`/`super::` prefixes select the current/parent directory, aliases use
`import path as alias;`, wildcards use `import path::*;`, and `pub import`/
`pub use` re-exports public exports transitively). Imported modules are
flattened into one module with module-qualified internal names. Visibility is
enforced during linking: only `pub` exports (including re-exported names) are
visible across modules, private declarations/types/import aliases and
private wildcard items report `E0371`, alias/wildcard/re-export collisions
report `E0100`, cycles report `E0340`, and missing modules report `E0341`.
Duplicate builtin/extern declarations are deduplicated. The IR lowerer only
lowers functions reachable from `main`.

## Limitations (current baseline)

- `lang check` on a single file links imports and checks imported modules
  (`E0340` cycles, `E0341` missing imports, `E0371` privacy, `E0100`
  alias/wildcard collisions); import-free files keep the driver's incremental
  cache/stats. Package-directory checking keeps per-file checking without
  cross-module name rewriting; use single-file `lang check`/`run`/`build` or
  the loader for cross-module linking and privacy enforcement.
- Static traits/impls (methods, default method bodies, supertraits, coherence
  and generic bounds checked during template checking and monomorphization)
  compile to hidden per-impl functions shared by VM/IR/direct/ARM64/fast/LLVM;
  generic trait/impl declarations, associated-type declarations/bindings and
  generic `From` impls are specialized by mono before lowering (see
  `docs/generic-traits.md`). Associated-type projections through generic
  bounds, generic-trait default bodies, explicit method type arguments, orphan
  rules, blanket impls (with `E0100` overlap rejection), and closed-world
  `dyn Trait` trait objects with dynamic dispatch lower through the same
  shared IR path across VM/direct/fast/ARM64/LLVM. Trait objects reject
  generic/associated-type/supertrait/generic-method forms with `E0200`, and
  blanket specialization overrides remain rejected rather than selected. `view`/references/pointers and
  `for` over non-array/str iterables remain deferred (in-language `test`
  declarations and `lang test` are implemented). `goto`/arbitrary statement
  labels remain deferred (`spec/05-statements.md` §05.11).
- Generic functions/structs/enums (`Option[T]`, `Result[T, E]`, user generics)
  are monomorphized on demand across IR/native backends; float literal
  patterns and nested positional struct patterns (`Point(x, 0)`) lower to
  existing IR comparisons and `struct.get` ops shared by VM/direct/ARM64/
  fast/LLVM, with arity/type mismatches rejected as `E0201`/`E0200`/`E0100`.
- Recursive aggregate types by value are rejected in the frontend with
  `E0200` across VM/native (including mutual and generic-substitution cycles).
  Explicit indirection through `Box[T]` is implemented end-to-end across
  sema/ownership/IR/VM/direct/ARM64/fast/LLVM (see `docs/box-indirection.md`);
  raw pointers and borrowed views are documented in `docs/pointers.md` and
  `docs/views.md`.
- Fixed-size array return types (#24) are supported across IR, VM, direct
  x86-64, ARM64, fast-dev and LLVM, along with array locals/parameters/copies,
  indexing, assignment and nested array/field lvalues (copy-on-write value
  semantics on native, value copies in the VM; index expressions are evaluated
  once in root-to-leaf order after the RHS, matching the VM). Arrays work
  inside generic instances, structs and enums. Fixed-size arrays, structs, and
  `str` values are valid extern-C parameters and returns across all five
  native backends (direct/fast x86-64, direct/fast AArch64, and LLVM) via the
  shared `src/backend/ext_abi.h` classifier: SysV AMD64 eightbyte INTEGER/SSE
  classification, stack/byval + `rdi` `sret` for `> 16`-byte aggregates,
  AAPCS64 HFA (`d0..d7`), 1-2 GPR composites, and caller-copy pointer + `x8`
  `sret` for `> 16`-byte non-HFA composites, with `str` marshalled as the
  two-word `{ ptr, len }` C fat-pointer struct (aggregates with enum leaves or
  exceeding classifier caps are rejected with an explicit diagnostic on the
  raw backends); unsized array views in extern signatures and `void` arrays are
  rejected with `E0200`; zero-length arrays have IR length 0 for bounds
  checks; empty structs have a placeholder field. Raw backends also accept
  extra C object/archive inputs on `lang build --backend=direct|fast|arm64`
  executable builds, linking them through the built-in linker. See
  `docs/array-returns.md`.
- Generated string concatenation allocates heap memory and does not free it.
- Build-time `lang build --min-size` uses the IR pass `src/ir/min_size.c`,
  and direct x86-64 builds (`--min-size` / `--emit=elf`) then run the
  section-level `src/backend/size_pass.c` stage in
  `direct_x64_emit_executable_min_size_ex`: it consumes the size pass's
  GC/ICF aliases and compact per-section layout, emits a stripped compact
  freestanding executable (no `.eh_frame`/debug/section table) and fills
  `DirectX64SizeStats`; if `size_pass.c` is absent it falls back to the
  normal direct emitter. The direct SSA emitter also elides provably
  redundant runtime checks from IR constant/range facts (in-range array and
  string-literal indices including masked/bounded ranges such as `v & 3` or
  `(v & 7) + 1`, constant-true `assert`/contract conditions, non-zero or
  non-`-1` divisors and dividends excluding signed-min where proved by a
  range, and bounded add/sub/mul overflow checks) while keeping every
  dynamic check and trap path intact; the count is reported as
  `DirectX64SizeStats.proof_checks_elided`, and shared outlined `lang_trap_*`
  cold stubs are reported by `outlined_trap_functions` /
  `outlined_trap_bytes`. Safe SSE2 packed loop vectorization for canonical
  f64/u64/i64/copy array loops (with scalar fallback/tail and deterministic
  `loops_vectorized` / `vector_packed_elements` / `vector_tail_elements` /
  `vector_loop_bytes` receipts) is documented in `docs/vectorize.md`. In the
  `--min-size` (`-Oz`) executable path the encoder also applies size-only ISel
  peepholes (zero-extended 32-bit values use `movl` encoding, sign-extended
  imm32 constants use the 7-byte `movq $imm32` form instead of 10-byte
  `movabsq`, ALU immediates fitting int8 use the `0x83` form, and count-1
  shifts use the implicit `0xD1` form), reported deterministically as
  `isel_peepholes` / `isel_peephole_saved_bytes`. Every mode additionally
  strength-reduces an integer multiply by a positive power-of-two constant
  into a shift when the range facts prove no signed overflow (`u32`/`u64`
  wrapping multiplies are always exact), keeping the `R0002` trap whenever
  signed overflow is still possible.  Direct objects are emitted with per-function
  `.text.<sanitized>` and per-constant `.rodata.<name>`/`.data.<name>`
  sections, so link-time minimization (`lang link --icf` / `lang link
  --min-size`, `ELF_LINK_FLAG_ICF_SECTIONS` / `LANG_LINK_FLAG_ICF`) folds
  individual direct functions/constants through `src/backend/elf_exec.c`
  with symbol/relocation rewriting and ELF-accurate fixed-point verification,
  while the linker's section GC handles `--gc-sections` / `--min-size` dead
  removal.  Limits: `.bss` stays a single retained section, writable data is
  never folded, relocatable output supports GC (all defined globals rooted)
and ICF, shared/dynamic output ignores GC/ICF, the linker uses the size
  pass alias/class result rather than its packed layout, and direct-object
  DWARF sections keep deterministic flat-code-relative addresses (no debug
  relocations).  Object `--min-size` still relies on the IR pass plus
  per-section output and later link-time GC/ICF.
- Direct, ARM64 and LLVM binaries are deterministic for identical inputs;
  direct and ARM64 objects/executables carry `.debug_line`, `.debug_info`,
  `.debug_abbrev`, `.debug_str`, and `.eh_frame` using the attached source
  path (relative paths are normalized; absolute host directories are stripped
  to the source filename), and executables also carry `.eh_frame_hdr`.
  Modules without an attached path fall back to `input.lore`. ARM64 objects
  also carry `.note.GNU-stack`; ARM64 executables carry section metadata only
  when debug/meta sections are present, and ARM64 objects only use
  `.rela.data` for ABS64 `__lang_bt_meta` code-pointer entries (ordinary
  `.data` stores no absolute addresses).
  LLVM builds assemble the shared runtime to a fixed-name object inside the
  build work directory so temp object names do not leak into symbol tables.
- `src/runtime/librt` ABI v6 is linked into every LLVM backend executable
  and tested standalone by `tests/runtime/`. `librt_x64.S` targets x86-64
  Linux and `librt_arm64.S` implements the same 160-symbol surface for
  AArch64 Linux. The direct, ARM64 and fast backends keep self-contained
  inline syscall helpers as the default so standalone ELF output needs no
  external runtime object; `lang build --runtime=shared` (or
  `--link-runtime`) opts into linking the shared runtime instead. In shared
  mode print/alloc/assert/bounds/trap/checked-arithmetic/`str_len` calls are
  rewritten to the shared `lang_rt_*` ABI directly, and all 160 ABI v6
  symbols (including concurrency/tasks/threads, trap, string and
  checked-arithmetic entry points) are resolved in the final executable. The
  fixed-name adapter object provides ABI-specific descriptor-to-`LangStr`
  shims for `__lang_rt_str_concat`, `__lang_rt_str_eq` and
  `__lang_rt_str_cmp` (ARM64 also keeps `__lang_rt_init` to populate BSS
  descriptors). Both x86-64 and AArch64 shared builds assemble with GNU
  `as`/`aarch64-linux-gnu-as` or `clang` (fallback on failure) and link with
  the built-in ELF linker (the AArch64 static executable linker for AArch64),
  requiring no external `ld`/`ld.lld`. `tests/runtime/test_shared_runtime.py`
  verifies object symbol references, trap/assert parity, clang-only assembler
  fallback, an AArch64 build with only `clang` in `PATH`, and AArch64
  execution under QEMU (skipping cleanly when an assembler/QEMU is
  unavailable). Lang source
  syntax for concurrency remains a frontend item (`#76`-`#81`).
- Signed shift/overflow corner cases follow checked semantics where
  implemented; floating-point fast-math is never enabled.

## Tests

```sh
# from the repository root
tests/build/run_build_tests.sh
```

The script builds `tests/unit/test_ir.c` with strict project warning flags
and again with AddressSanitizer/UBSan, then builds/runs through the direct
backend: hello, arithmetic loops, recursive fibonacci, if/else + array
indexing + for loops, void main + stderr, deterministic IR/asm dumps,
optimizer constant folding/dead-code checks at `-O1/-O2`, compile-error
cleanup, bounds trap exit `101`, struct constructors and nested field
read/write, enums with payloads and match patterns/guards, payload-binding
and string-literal patterns across `-O0..-O2`, string
concat/`+`/len/index/comparison/`for`, string bounds trap `R0001`, assert
failure runtime error, compound assignments, and `lang_run_native_file`.
Backend foundations have dedicated Python test suites under `tests/backend/`
and `tests/runtime/` (including `test_librt_arm64.py` for the AArch64 shared
runtime and `test_shared_runtime.py` for direct/fast/ARM64 shared-runtime
linking, both of which skip cleanly without an AArch64 toolchain/QEMU); in
particular `test_direct_ssa_dwarf.py` covers SSA
allocation, `.debug_line` zero-code/end clamping, richer `.debug_info`
(types, parameters, locals, declarations, lexical blocks), `.eh_frame`/
`.eh_frame_hdr` `readelf`, `llvm-readelf --unwind`, `llvm-dwarfdump --verify`
and `dwarfdump` validation, deterministic debug bytes, XMM8..XMM15 encoding
execution, malformed-IR diagnostics, runtime allocator overflow/mmap traps,
and `test_fast_dev.py` covers copy-and-patch parity plus OOM fault injection.
