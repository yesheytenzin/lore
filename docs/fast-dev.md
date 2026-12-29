# Copy-and-Patch Fast Development Backend (`fast_dev`)

`src/backend/fast_dev.{h,c}` implements checklist item #10: a TPDE-style /
copy-and-patch fast development backend for verified `LangIrModule` inputs.
It lowers the stack-machine IR into deterministic x86-64 machine code and a
freestanding Linux ELF64 executable using **pre-encoded template stubs**
patched with immediates and relative offsets. No external assembler, linker,
libc, CRT or C code generation is involved.

The implementation exposes an in-process C API and is selectable from the CLI
with `lang build --backend=fast` (it is covered by `make gate`).

## API (`src/backend/fast_dev.h`)

```c
#include "backend/fast_dev.h"

#define FAST_DEV_BASE_VADDR 0x400000u

typedef struct FastDevStats {
  size_t template_copies; /* pre-encoded stubs copied into code buffer */
  size_t patched_sites;   /* template holes patched */
  size_t code_bytes;
  size_t rodata_bytes;    /* read-only .rodata bytes */
  size_t data_bytes;      /* writable .data bytes (runtime state) */
  size_t bss_bytes;       /* zero-initialised .bss bytes (globals) */
  size_t image_bytes;
  size_t functions;
  size_t labels;
  size_t call_sites;
  size_t trap_sites;
  size_t debug_line_bytes; /* emitted .debug_line section bytes */
  size_t debug_rows;       /* source rows recorded in .debug_line */
  size_t accumulator_writes; /* values produced directly in RAX */
  size_t accumulator_reads;  /* consumers reusing cached RAX without a load */
} FastDevStats;

typedef struct FastDevResult {
  uint8_t *image;       /* ELF64 ET_EXEC image, free with fast_dev_free() */
  size_t len;
  size_t entry_vaddr;
  size_t code_offset;
  size_t rodata_offset; /* file offset of read-only data segment */
  size_t data_offset;   /* file offset of writable data segment */
  FastDevStats stats;
} FastDevResult;

int fast_dev_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                             size_t *out_len, LangIrIssueList *issues);
int fast_dev_emit_result(const LangIrModule *mod, FastDevResult *out,
                         LangIrIssueList *issues);
void fast_dev_free(uint8_t *buf);

/* Pre-encoded template table introspection. */
size_t fast_dev_template_count(void);
const char *fast_dev_template_name(size_t index);
int fast_dev_template_info(size_t index, const char **name,
                           const uint8_t **bytes, size_t *len);
```

All emitters return 0 on success and nonzero on failure. Diagnostics are
appended to `issues` when non-NULL (code `E0000`, function name when known).
Buffers returned through `FastDevResult.image` / `out_buf` are malloc-backed
and must be released with `fast_dev_free()`.

## Copy-and-patch design

### 1. Template table

`FAST_DEV_TEMPLATE_LIST(X)` defines **240 pre-encoded x86-64 stubs** as static
byte arrays. Each entry records:

- a stable name (`MOV_IMM64_RAX`, `MOV_RBP_TO_RAX`, `CALL_REL32`, `JE_REL32`,
  `ADDSD_XMM0_XMM1`, ...),
- raw stub bytes, with explicit placeholder bytes for patch holes,
- one patch kind and byte offset inside the stub:

| Patch kind | Width | Used by |
|---|---:|---|
| `PATCH_NONE` | 0 | fixed instructions / macro sequences |
| `PATCH_DISP32` | 4 | `[rbp+disp32]` stack-slot loads/stores, `[rax/r8+disp32]` field/array accesses |
| `PATCH_IMM32` | 4 | ALU immediate operands, frame-size adjustments, masks |
| `PATCH_IMM64` | 8 | `movabs` constants, string/f64 bit patterns, syscall numbers/flags |
| `PATCH_IMM8` | 1 | shift counts (`shl/shr/sar r64, imm8`) |
| `PATCH_REL32` | 4 | `jmp`/`jcc`/`call` rel32, RIP-relative `lea` into the data blob |

`fd_emit_raw()` copies the template bytes into the code buffer, patches the
single hole with the computed value, and updates deterministic
`template_copies` / `patched_sites` counters. Branch, call and data-reference
holes are recorded as fixups and resolved after all functions and runtime
helpers have been emitted; the solver checks `int32` range and rejects
unresolved labels/calls.

The table is observable via `fast_dev_template_count()` /
`fast_dev_template_info()`, which the test harness uses to verify exact
pre-encoded stub bytes (e.g. `MOV_IMM64_RAX = 48 b8 00*8`,
`JMP_REL32 = e9 00*4`, `ADDSD_XMM0_XMM1 = f2 0f 58 c1`).

All growable buffers carry a sticky `oom` flag: size-overflow or allocation
failure marks the buffer permanently failed, out-of-range patch writes set
the same flag instead of silently truncating, and the build/ELF writers check
sticky state plus overflow-checked alignment/layout arithmetic before
returning any image. Failures propagate as a nonzero return with an `E0000`
diagnostic and leave `FastDevResult.image`/lengths zeroed.

### 2. Analysis and lowering

Per function, the backend performs a CFG/stack analysis:

- worklist over instruction indices computes the operand-stack depth and top
  type at every reachable instruction (unreachable instructions are skipped);
- maximum stack depth sizes the frame; scanning calls computes maximum
  stack-spilled argument count;
- locals live at `[rbp - 8*(i+1)]`, operand slots at
  `[rbp - 8*(n_locals + 1 + slot)]`, outgoing stack arguments in the
  reserved low part of the frame.

Lowering then selects template sequences per IR instruction. Because every IR
operation is lowered through the same template emitter, the compiler itself
contains no per-encoding byte emission.

### 2.1 Lightweight accumulator reuse

The emitter keeps one cached top-of-stack value in `RAX` (a deterministic
`EmitCtx` cache keyed by operand slot; there is no cross-function or global
register allocator). Values produced by constants, locals, globals, unary and
binary operations, comparisons, calls, builtins and aggregate/string reads are
left in `RAX` and their canonical frame-slot store is deferred. Immediately
consuming operations (stores, branches, returns, unary/binary ops, print
arguments, dup/pop) use the cached register directly instead of reloading the
slot. The cache is flushed to the canonical frame slot before any control-flow
label, jump, call/builtin that needs canonical slots, or operation that
requires all operands in memory (aggregate updates, string indexing, string
concat/compare, pushes/loads that keep the old top live).

This is deliberately local and conservative: the cache is correctness-first,
deals only with the top of stack, and every branch/call boundary materialises
slots so arbitrary CFG merges remain valid. The deterministic
`accumulator_writes` / `accumulator_reads` counters report how often values
were produced in `RAX` and consumed without a frame-slot load; on the checked-in
fixtures this reduces template-copy counts (e.g. `fib.lore` from 312 to 299,
`idioms_struct.lore` from 460 to 404) while preserving identical runtime output.

### 3. Supported IR coverage

All `LangIrOp` operations currently emitted by the frontend are lowered:

- constants: `push.i32/i64/u32/u64/bool/f64/str` (with f64 bit patterns in
  `PATCH_IMM64`), `dup`, `pop`;
- locals, globals and strings: `load/store.local`, `load/store.global`,
  string descriptors `{data,len}` with data relocations, `str_len`,
  `str_get` with bounds trap;
- integer arithmetic/bitwise/shifts/comparisons: `add/sub/mul/div/mod`,
  `bitand/bitor/bitxor/shl/shr`, `neg/not/bitnot`, `eq/ne/lt/le/gt/ge`
  for signed/unsigned widths and i32/i64; signed overflow (`R0002`) and
  divide-by-zero (`R0003`) traps; 32-bit canonicalisation via `movsxd`/`mov`;
- f64: `add/sub/mul/div`, `neg`, ordered comparisons (including NaN handling
  matching the direct backend), casts int↔f64, u64→f64;
- control flow: `jmp`, `jz`, `jnz`, `ret`, `call` with SysV register
  assignment (integer/pointer in rdi/rsi/rdx/rcx/r8/r9, f64 in xmm0..xmm7,
  remaining arguments spilled in order, f64 returns in xmm0);
- builtins: `print_str/i32/i64/u32/u64/bool/nl`, `eprint_str/nl`, `assert`,
  `str_len`, `str_concat`;
- aggregates (value semantics, immutable heap blocks copied on update):
  `array_new/get/set` (with `R0001` bounds trap), `struct_new/get/set`,
  `enum_new/tag/payload`.

Runtime helpers are themselves emitted from the same templates:

- `__lang_rt_alloc`: bump allocator, `mmap` slow path (raw syscall 9),
  `heap_cur`/`heap_end` in the data blob. Sizes whose 8-byte rounding would
  wrap (`size > SIZE_MAX - 7`) and `heap_cur + size` overflow jump to the
  out-of-memory trap; `mmap` errors use the Linux `[-4095, -1]` unsigned
  error check and also trap to the `out of memory` exit-1 block instead of
  treating an error code as an allocated pointer;
- `__lang_rt_print_u64/i64/u32/i32/bool`: decimal formatting using a stack
  buffer and raw `write` (syscall 1);
- `__lang_rt_str_eq/cmp/concat`: byte-wise comparison and concatenation via
  `rep movsb`;
- trap blocks for `R0001`/`R0002`/`R0003` (exit 101), cast-out-of-range
  (`R0002`, exit 101), out-of-memory (exit 1) and assertion failure
  (exit 1), writing the same messages as the direct backend. Internal
  print helpers tail-jump so SysV stack alignment is preserved; casts follow
  the same f64/f32/u64 range and unsigned semantics as the direct backend.

### 4. Data blob and ELF layout

Data is built in one deterministic combined buffer split into three regions:

1. **read-only `.rodata`** (`PF_R` segment): string raw bytes
   (`mod->strings`), literals (`"\n"`, `"-"`, `"true"`, `"false"`, trap
   messages), and 8-byte aligned string descriptors `{data_ptr, len}` whose
   pointers are patched by data relocations after final layout. String
   descriptors and their raw bytes are both read-only; code references them
   with RIP-relative fixups resolved into the R-only segment.
2. **writable initialized `.data`** (`PF_R|PF_W` segment): `heap_cur` and
   `heap_end` allocator state (zero-initialised on disk so the segment is
   file-backed).
3. **zero-initialised writable `.bss`** (`PF_R|PF_W` segment, NOBITS):
   module globals. `.bss` contributes to `p_memsz` but not `p_filesz`, so
   globals are zero-filled by the kernel and cost no file bytes.

All code/data address patching uses the final virtual address of the target
region: RIP displacements and descriptor relocations select `rodata_offset` or
`data_offset` according to which side of the split the combined offset lies on,
then add `FAST_DEV_BASE_VADDR`.

The image is an `ET_EXEC` ELF64 for `EM_X86_64` at base `0x400000`:

- `PT_LOAD #0` (`PF_R|PF_X`, file offset 0): ELF header + 3 program headers
  (232 B) followed by machine code. `entry` is `_start`.
- `PT_LOAD #1` (`PF_R`, page-aligned file/virtual offset): the `.rodata`
  segment (read-only, never writable or executable).
- `PT_LOAD #2` (`PF_R|PF_W`, page-aligned file/virtual offset): `.data`
  (file-backed runtime state) followed in memory by `.bss` (NOBITS globals,
  `p_memsz >= p_filesz`). There is no `PT_INTERP` and no writable+executable
  segment; `.text` is the only executable segment.
- Non-allocated section metadata: `.debug_line` (deterministic DWARF v4 line
  table), `.symtab`/`.strtab` (defined code symbols with final virtual
  addresses), `.shstrtab` and a 9-entry section header table describing
  `.text`, `.rodata`, `.data`, `.bss`, `.debug_line`, `.symtab`, `.strtab`
  and `.shstrtab`. Metadata is packed into the unused gap between the end of
  `.text` and the R-only segment when it fits; otherwise it is appended after
  the writable segment. Non-alloc metadata is never mapped by a `PT_LOAD`.

No loadable segment is writable and executable at the same time (W^X), and
read-only literals/strings never share a segment with writable `.data`/`.bss`
(W^R separation).

`.debug_line` uses `src/backend/dwarf_line.h` with
`DWARF_LINE_OPT_NORMALIZE_PATHS` and embeds final virtual addresses
(`FAST_DEV_BASE_VADDR + code_offset + row_offset`). Rows are recorded during
lowering only after an instruction emits code, so `NOP`/`POP`/`LABEL` and
unreachable instructions produce no rows; per-function sequences end at the
function's code end and are clamped to `.text`. Source filenames follow the
same deterministic policy as the direct x86-64/ARM64 backends: relative paths
are normalized, absolute paths are reduced to their leaf filename, and
unknown/empty paths fall back to `input.lore` (no host directory leak).

`_start` clears `rbp`, aligns `rsp` to 16 bytes, calls `init` when present,
calls `main`, moves the return value to `edi` (or 0 for void), and issues raw
`exit` (syscall 60).

## Determinism

The output is a pure function of the input `LangIrModule`: template order,
data ordering, symbol naming (`lang_fn_<index>_<sanitized-name>`, `main`,
`_start`, runtime names), fixup resolution, ELF layout, `.debug_line`
file/row tables and section/symbol metadata contain no timestamps, build IDs,
pointer values or host paths. Rebuilding the same module yields byte-identical
executables and identical `FastDevStats`, as checked by the tests.

## Tests

`tests/backend/test_fast_dev.py` compiles `tests/backend/fast_dev_harness.c`
with the project's strict warnings-as-errors flags (`-std=c11 -Wall -Wextra
-Wpedantic -Wshadow -Wconversion -Wcast-qual -Wstrict-prototypes
-Wmissing-prototypes -Wvla -Wformat=2 -fno-common -Werror=implicit-function-declaration
-Werror`) together with `fast_dev.c`, `direct_x64.c`, `dwarf_line.c`,
`frontend/*.c` and `ir/*.c`. It checks:

- template table: count, required stubs, exact known-byte stubs;
- allocation fault injection (`fast_dev_test_fail_alloc_after`, compiled
  only with `-DFAST_DEV_ENABLE_TEST_HOOKS`): `oom-sweep` fails every
  allocation point in turn for fib and arrays+strings fixtures and checks
  each failure returns nonzero, leaves the result buffer zeroed, and emits an
  `out of memory` diagnostic;
- runtime allocator overflow/mmap traps: a synthetic caller passes an
  alignment-wrapping size and an unmappable size to `__lang_rt_alloc`, and
  both exit `1` with the OOM diagnostic; `RLIMIT_AS` forces a real `mmap`
  failure and checks fast/direct parity;
- fast-vs-direct parity (`stdout`, `stderr`, exit status) on checked-in
  fixtures: hello, fib recursion, exit(7), compound assignment, bounds /
  divide-by-zero / overflow traps (`R0001`–`R0003`), loops/recursion,
  arrays+strings, structs, enums, prelude enums/assertions, f64 math;
- generated programs for >6 integer and >8 f64 stack-spilled arguments,
  mixed spills, f64 comparisons/casts/negation, arithmetic and branches, and
  mutable globals verifying `.bss` read/write at runtime;
- deterministic byte-identical output and stats across rebuilds, including
  nonzero deterministic accumulator statistics and reduced template-copy
  counts (`fib` below the pre-accumulator 312 copies);
- ELF64 ET_EXEC layout: three `PT_LOAD`s in text / R-only `.rodata` /
  R+W `.data`+`.bss` order, no `PT_INTERP`, no W+X flags, page-aligned load
  segments, entry inside the R+X segment; section flags/types for
  `.text`/`.rodata`/`.data`/`.bss`/`.symtab`/`.strtab`/`.debug_line`/
  `.shstrtab`, `.bss` as `SHT_NOBITS` with `p_memsz > p_filesz` for globals,
  and literal/message bytes verified in the R-only segment but absent from
  writable `.data`; non-alloc metadata packed into the text/rodata gap for
  hello and `readelf --debug-dump=decodedline` rows; filename policy (relative
  normalized, absolute leaf-only, fallback `input.lore`), zero-code row
  suppression and `.text` clamping verified via a synthetic debug-edge module;
- real machine code: `_start` begins with the expected pre-encoded template
  bytes and `exit7` contains the patched `movabs rax, 7` template bytes;
- diagnostics for programs without `main`.

Run:

```sh
python3 tests/backend/test_fast_dev.py
```

The harness also supports manual inspection:

```sh
cc -std=c11 -Isrc tests/backend/fast_dev_harness.c \
  src/backend/fast_dev.c src/backend/direct_x64.c src/backend/dwarf_line.c \
  src/frontend/*.c src/ir/*.c -o /tmp/fast_dev_harness
/tmp/fast_dev_harness templates
/tmp/fast_dev_harness stats tests/vm/fib.lore
/tmp/fast_dev_harness emit-both tests/vm/fib.lore /tmp/fast.bin /tmp/direct.bin
```

The allocation fault-injection sweep is a test-build feature: add
`-DFAST_DEV_ENABLE_TEST_HOOKS` to both `fast_dev.c` and the harness to expose
`fast_dev_test_fail_alloc_after()` and the `oom-sweep` command. Normal
compiler builds do not define the hook or use allocator indirection.

## Limitations / next steps

- **CLI wired:** `lang build --backend=fast` selects this backend and it is
  covered by `make gate` (`tests/backend/test_fast_dev.py`). It remains
  executable-only: the CLI rejects every `--emit=...` target with
  `--backend=fast` (including `--emit=ir|asm|obj|elf`) with exit status 2.
  `fast_dev_emit_object()` / `--emit=obj` and `--emit=asm` are still not
  implemented. This is deliberate for this pass: the copy-and-patch backend
  resolves absolute RIP/relative branch/data addresses in place for a
  fixed-base freestanding `ET_EXEC`, and has no relocatable symbol/relocation
  model, section GC/merge semantics, or text disassembler to make an `ET_REL`
  object or asm listing genuinely correct. A partial object writer would be
  link-unsafe, so callers should use `--backend=direct` (or `arm64`) for
  `--emit=obj` / `--emit=asm` and keep the fast backend exe-only.
- **x86-64 Linux only;** freestanding `ET_EXEC` with raw syscalls. No object
  file / relocations, assembly listing, `.debug_info` metadata, PIE, dynamic
  linking or ARM64 counterpart (the deterministic `.debug_line` table is
  present and readable with `readelf --debug-dump=decodedline`).
- **Accumulator, not a register allocator:** lowering keeps only the top
  operand stack value cached in `RAX`; it still materialises every other IR
  value in a frame slot at control-flow joins/calls. Templates remain
  correctness-first and not size- or speed-optimised. A real dev-profile fast
  path should add an SSA/register allocator (items #1/#2) and larger fused
  macro templates (e.g. fused load-op-store, immediate-operand peepholes) to
  cut copy and patch counts further.
- **Heap model:** bump allocator via `mmap`; no free/GC/RC, and aggregate
  updates copy entire arrays/structs (matches direct backend value
  semantics but is `O(n)` per update). Large copy loops are emitted inline.
- **Data layout:** literals/strings/descriptors are R-only `.rodata` in their
  own `PF_R` segment and globals are NOBITS `.bss` in the R+W segment. Heap
  allocations and large aggregate copies still use `mmap` at runtime; there
  is no per-object protection or `mprotect` hardening.
- **Templates hand-encoded:** stub bytes are static arrays verified by tests
  exercising emitted binaries, known-byte checks and disassembly during
  development; upstream should keep a stub-level golden/asm cross-check when
  new templates are added.
- **Expected platform gaps:** extern `C` calls are rejected as unresolved
  functions in executables; no runtime contract checks, generators,
  traits/monomorphization, closures, variadics, or stdlib full corpus parity
  beyond the fixtures above (frontend-lowered `defer`/labeled loops are
  covered by the parity fixtures).
- **Fast-compile claim not benchmarked:** this work validates architecture,
  parity and determinism. Measuring compile-time speedups vs LLVM/direct and
  wiring compile-time budgets is a separate benchmark task.
