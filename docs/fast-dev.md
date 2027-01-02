# Copy-and-Patch Fast Development Backend (`fast_dev`)

`src/backend/fast_dev.{h,c}` implements checklist item #10: a TPDE-style /
copy-and-patch fast development backend for verified `LangIrModule` inputs.
It lowers the stack-machine IR into deterministic x86-64 machine code and
emits a freestanding Linux ELF64 executable, a linkable ELF64 `ET_REL`
relocatable object, or deterministic GAS assembly using **pre-encoded template
stubs** patched with immediates and relative offsets. No external assembler,
linker, libc, CRT or C code generation is involved in executable/object
emission.

The implementation exposes an in-process C API and is selectable from the CLI
with `lang build --backend=fast` (executables),
`lang build --backend=fast --runtime=shared` (executables whose
print/alloc/assert/`str_len`/checked-arithmetic/trap sites call the shared ABI
v5 `librt_x64.S` runtime directly, with only the string-concat shim supplied
by the fixed-name adapter object), and
`lang build --backend=fast --emit=obj|asm` (objects/assembly). It is covered
by `make gate`.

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
  size_t debug_line_bytes;   /* emitted .debug_line section bytes */
  size_t debug_info_bytes;   /* emitted .debug_info section bytes */
  size_t debug_abbrev_bytes; /* emitted .debug_abbrev section bytes */
  size_t debug_str_bytes;    /* emitted .debug_str section bytes */
  size_t debug_loc_bytes;    /* emitted .debug_loc section bytes */
  size_t eh_frame_bytes;     /* emitted .eh_frame section bytes */
  size_t debug_rows;         /* source rows recorded in .debug_line */
  size_t accumulator_writes; /* values produced directly in RAX */
  size_t accumulator_reads;  /* consumers reusing cached RAX without a load */
  size_t peephole_immediates; /* binary ops using immediate templates */
  size_t fused_compare_branches; /* comparison+branch fused templates */
  size_t fused_load_op_stores; /* load-local/op-immediate/store-local fusions */
  size_t fused_local_copies; /* load-local/store-local copy fusions */
  size_t fused_mem_compare_branches; /* compare-branch with local mem operands */
  size_t fused_local_ops;    /* load-local + immediate op fused templates */
  size_t fused_local_loads;  /* load-local + tag/field deref fused templates */
  size_t fused_compare_sets; /* fused compare + setcc producing bool in RAX */
  size_t extra_register_writes; /* values cached directly in R8/R9 */
  size_t extra_register_reads;  /* consumers reusing R8/R9 cache without load */
  size_t extra_register_spills; /* R8/R9 cache values stored to frame slots */
  size_t callee_register_writes; /* values placed in RBX/R12/R13 cache regs */
  size_t callee_register_reads;  /* consumers reusing RBX/R12/R13 without load */
  size_t callee_register_preserves; /* live values kept in callee-saved regs
                                       across a call instead of a frame spill */
  size_t callee_register_spills; /* RBX/R12/R13 cache values stored to slots */
  size_t slot_stores;        /* canonical frame-slot stores emitted */
  size_t slot_loads;         /* canonical operand-slot loads emitted */
  size_t slot_stores_elided; /* deferred stores dropped by liveness DSE */
  size_t local_register_pins;    /* locals assigned a register for the function */
  size_t local_register_loads;   /* pinned-local reads served from a register */
  size_t local_register_stores;  /* pinned-local writes kept in a register */
  size_t local_register_spills;  /* caller-saved pinned locals saved to slots */
  size_t local_register_reloads; /* caller-saved pinned locals reloaded */
  size_t local_register_graph_nodes; /* locals in interference-graph coloring */
  size_t local_register_graph_edges; /* interference edges built */
  size_t local_register_coalesces; /* copy-related locals coalesced */
  size_t local_register_spill_candidates; /* groups left unpinned by coloring */
  size_t local_register_moves_elided; /* same-register local copies removed */
  size_t compact_image; /* 1 when the compact layout was used */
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
/* Size-optimised executable: no section table/DWARF metadata, .rodata folded
 * into the R+X segment, all-zero writable region demoted to NOBITS. */
int fast_dev_emit_compact_executable(const LangIrModule *mod, uint8_t **out_buf,
                                     size_t *out_len,
                                     LangIrIssueList *issues);
int fast_dev_emit_compact_result(const LangIrModule *mod, FastDevResult *out,
                                 LangIrIssueList *issues);
int fast_dev_emit_object(const LangIrModule *mod, uint8_t **out_buf,
                         size_t *out_len, LangIrIssueList *issues);
int fast_dev_emit_object_ex(const LangIrModule *mod, int include_startup,
                            uint8_t **out_buf, size_t *out_len,
                            LangIrIssueList *issues);
int fast_dev_emit_asm(const LangIrModule *mod, FILE *out,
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

`FAST_DEV_TEMPLATE_LIST(X)` (single-patch stubs) and
`FAST_DEV_FUSED_TEMPLATE_LIST(X)` (multi-hole fused stubs) define **627
pre-encoded x86-64 stubs** as static byte arrays. Each entry records:

- a stable name (`MOV_IMM64_RAX`, `MOV_RBP_TO_RAX`, `CALL_REL32`, `JE_REL32`,
  `ADDSD_XMM0_XMM1`, ...),
- raw stub bytes, with explicit placeholder bytes for patch holes,
- one to four patch holes, each with a patch kind and byte offset inside the
  stub, plus aggregate `template_copies` / `patched_sites` counters:

| Patch kind | Width | Used by |
|---|---:|---|
| `PATCH_NONE` | 0 | fixed instructions / macro sequences |
| `PATCH_DISP32` | 4 | `[rbp+disp32]` stack-slot loads/stores, `[rax/r8+disp32]` field/array accesses |
| `PATCH_IMM32` | 4 | ALU/imul/compare immediate operands, frame-size adjustments, masks |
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
  `[rbp - 8*(n_locals + 1 + slot)]`, callee-saved save slots immediately
  below the operand slots, and outgoing stack arguments in the reserved low
  part of the frame.

Lowering then selects template sequences per IR instruction. Because every IR
operation is lowered through the same template emitter, the compiler itself
contains no per-encoding byte emission.

### 2.1 Deferred accumulator cache, liveness and register reuse

The emitter keeps operand-stack values out of their canonical frame slots
until needed.  Four independent deferred representations are tracked in
`EmitCtx`:

- **RAX cache:** RAX holds the value of one operand slot whose frame store is
  deferred;
- **virtual constants:** a pushed constant can be tracked symbolically
  without emitting a `MOV_IMM` at all (a second virtual constant is first
  materialised into RAX), enabling immediate-operand folding;
- **RDX cache:** a second straight-line value is held in RDX when a new
  top-of-stack producer arrives while RAX already holds a live lower slot.
  This turns two-local expressions such as `a + b`, `i <= n` and
  `acc = acc * i` into `load a; load b; op` with no spills, using the
  `RAX,RDX` ALU/compare templates (and a heuristic skips RDX placement when
  the next instruction would immediately force the value back to RAX, e.g.
  a constant push followed by an immediate op);
- **R8/R9 cache:** third and fourth straight-line values are held in R8 and
  R9 when RAX/RDX already hold live lower slots (for example six-argument
  call setup such as `sum6(a,b,c,d,e,f)` or nested expressions).  Consumers
  move cached values directly with pre-encoded register-move templates;
  R8/R9 values are stored back to canonical frame slots (or elided by
  liveness DSE) when live across calls, aggregate helpers, control-flow
  joins or register pressure, and `extra_register_{writes,reads,spills}`
  count this four-register cache activity.  The virtual-constant
  representation remains available alongside the four physical registers.
- **Callee-saved pool (RBX/R12/R13):** three additional register homes are
  allocated by the liveness-driven allocator.  Live operand values that
  cross a call, runtime-helper invocation or fused-stub boundary are moved
  into a free callee-saved register instead of being stored to a frame slot;
  values already resident there remain live across the call (SysV ABI
  preservation) and are consumed directly by later register-move/ALU/arg
  templates.  When all pool registers are live, a deterministic victim is
  spilled to its canonical slot (`callee_register_spills`) and reloaded on
  demand.  Registers are marked dirty on first use and saved/restored around
  the whole function via prologue saves spliced in after lowering (so early
  returns restore the caller value; functions that never use the pool emit
  no save bytes).  `callee_register_{writes,reads,preserves,spills}` report
  this activity.  For example fib(n-1) moves into RBX across the second
  recursive call, eliminating fib's remaining slot store/load pair.
- **Cross-block local-variable register allocator (interference-graph
  coloring):** a second backward dataflow pass computes per-instruction
  local-variable liveness (`local_live_in`/`local_live_out` bitsets,
  `LOAD_LOCAL` reads and `STORE_LOCAL` kills) over the reachable CFG,
  including loop backedges.  Eligible scalar locals (hot/loop-carried or
  cross-block, with reads and writes) form an interference graph: a clique
  over simultaneously live candidates at every live-in/live-out point, a
  store-definition edge from each `STORE_LOCAL` target to every live-out
  local, an entry clique over all parameters and entry-live locals, and a
  per-node cross-clobber flag for calls/syscalls/aggregate helpers.  A
  deterministic union-find pass coalesces copy-related (`LOAD_LOCAL x;
  STORE_LOCAL y`) candidates whose groups do not interfere.  The merged
  graph is simplified with the Chaitin-Briggs degree rule over four
  physical colors (two callee-saved homes RBX/R12, leaving R13 for the
  operand cache, plus caller-saved R10/R11): nodes with degree < 4 are
  pushed first, otherwise the lowest-hotness group is selected as a
  potential spill, and colors are selected in reverse stack order.  Colors
  are reused by disjoint live ranges, so more than four locals can be pinned
  per function.  Cross-clobber groups prefer callee-saved colors and fall
  back to R10/R11 with spill/reload around clobbering instructions;
  non-clobber groups prefer caller-saved colors (no prologue cost).  Local
  loads/stores move between the colored home and the operand cache with
  pre-encoded register-move/imm64 templates instead of touching the
  canonical local slot; fused local-memory patterns are skipped for pinned
  locals so semantics, trap order and debug rows are unchanged.  Because
  every pinned local keeps one stable home on every path, joins/branches
  need no phi moves; callee-saved pins reuse the existing prologue
  save/epilogue restore splice (covering early returns), and caller-saved
  pins are dead at return.  `local_register_{pins,loads,stores,spills,
  reloads,graph_nodes,graph_edges,coalesces,spill_candidates,moves_elided}`
  report this activity and `slot_stores`/`slot_loads` drop accordingly for
  loop-heavy fixtures.  A copy whose source and destination share one pinned
  register (`LOAD_LOCAL x; STORE_LOCAL y`, or the `DUP; STORE_LOCAL; POP`
  statement form) emits no code and no debug row.  This is local-value graph
  coloring over the stack-machine IR, not a full Chaitin-Briggs SSA
  allocator: there is no live-range splitting, SSA phi/join operand coloring
  or rematerialisation.

Per-instruction **operand-slot liveness** (`live_in`/`live_out` bitsets over
the reachable CFG, computed backward from exact read/write sets for every
`LangIrOp`) drives both allocation and dead-store elimination: cached values
that are live across a call/fused region are assigned callee-saved homes or
relocated to a free register before RAX is reused, and evicting a cached
value or canonicalising at a boundary emits a store only when the slot is
live at the relevant program point, otherwise `slot_stores_elided` / `proof_checks_elided` is
incremented.  The
analysis is conservative at joins and calls; every control-flow boundary
canonicalises live cached values before labels/branches so arbitrary CFG
merges and the stack-slot ABI remain valid.  Calls and builtins use
`cache_prepare_call()` to flush only live slots below the argument base and
consume cached arguments directly from RAX/RDX/R8/R9 or folded constants,
using direct register-move templates so multi-argument setup avoids frame
traffic.  The stack-slot model is unchanged: every spillable value still
has a canonical frame slot and the lowering can fall back to it at any time.

### 2.2 Fused and immediate templates

Pre-encoded fused stubs combine hot multi-instruction sequences into a
single template copy (with up to four patch holes and fixups resolved after
emit):

- **compare-branch:** integer `CMP + SETcc + MOVZX + TEST + Jcc` (standalone
  compare/branch) lowers to one fused compare/branch template with the
  operand-immediate or register form (`CMP_EAX_IMM32_Jcc_REL32`,
  `CMP_RAX_RCX_Jcc_REL32`, `CMP_RAX_RDX_Jcc_REL32`, 32/64-bit and all ten
  signed/unsigned conditions), choosing the JZ/JNZ inversion directly;
- **memory compare/branch:** `LOAD_LOCAL x; PUSH const; CMP; JZ/JNZ` and
  `LOAD_LOCAL x; LOAD_LOCAL y; CMP; JZ/JNZ` become one memory-operand
  compare-branch template (`CMP_M32|M64_IMM32_Jcc_REL32`,
  `CMP_M32|M64_M32|M64_Jcc_REL32`) with local disp32 and branch rel32 holes;
  enum tag tests `LOAD_LOCAL x; ENUM_TAG; PUSH const; CMP; JZ/JNZ` fuse into
  one `ENUM_TAG_LOCAL_IMM32_Jcc_REL32` stub; simple `TEST + JZ/JNZ` and
  assertion/contract checks use fused `TEST_RAX|RDX_RDX_Jcc_REL32` stubs;
- **local immediate ops:** `LOAD_LOCAL x; PUSH const; ADD/SUB/MUL/AND/OR/XOR/
  SHL/SHR` lowers to a single `FLI_*` template (32/64-bit signed/unsigned,
  preserving overflow traps and `movsxd` canonicalisation); `LOAD_LOCAL x;
  ENUM_TAG` and `LOAD_LOCAL x; STRUCT_GET/ENUM_PAYLOAD` fuse into single
  local-tag / local-deref stubs (`LOAD_LOCAL_ENUM_TAG`,
  `LOAD_LOCAL_LOAD_DISP`);
- **local compare-set:** standalone `LOAD_LOCAL x; (PUSH const|LOAD_LOCAL y);
  CMP` becomes one load/cmp/setcc/movzx stub (`CMP_M32|M64_*_SETcc_RAX`,
  `CMP_EAX|RAX_*_SETcc_RAX`) returning a canonical bool in RAX, and generic
  standalone compares use fused immediate/RCX/RDX compare-set templates;
- **load-op-store:** `LOAD_LOCAL x; PUSH const; ADD/SUB; STORE_LOCAL y`
  (optionally wrapped in the expression-statement `DUP; STORE; POP` tail)
  becomes one `FLOS_*` template; `LOAD_LOCAL x; LOAD_LOCAL y; ADD/SUB/MUL;
  STORE_LOCAL z` becomes one `FLLOS_*` template; both cover i32/u32/i64/u64
  with exact overflow traps/canonicalisation and signed imm32 range checks;
- **local copy:** `LOAD_LOCAL x; STORE_LOCAL y` (with or without the
  `DUP/STORE/POP` statement tail) becomes one `COPY_LOCAL_LOCAL` stub;
- **immediate stores:** `PUSH const; STORE_LOCAL/GLOBAL` uses
  `MOV_IMM32_TO_RBP` / `MOV_IMM32_TO_RCX_MEM` when the canonical value fits
  a signed imm32 (no RAX clobber);
- **constant division/modulo:** a known nonzero divisor that is not -1
  removes the zero-divisor and overflow checks (plus the `-1` divisor check
  when the divisor is a known other value), emitting only the immediate
  load + `CDQ/CQO + DIV/IDIV` (+ remainder move); a known -1 divisor keeps
  only the `MIN / -1` overflow check;
- **immediate ALU:** `ADD/SUB/AND/OR/XOR/CMP/IMUL` with signed imm32
  (`RAX|EAX, imm32` immediate ALU forms), shift-by-imm8 templates,
  and 32-bit canonicalisation are used when the cached RHS is a
  virtual constant (64-bit constants fall back to the register path unless
  they fit a sign-extended imm32).

`fused_compare_branches`, `fused_mem_compare_branches`, `fused_local_ops`,
`fused_local_loads`, `fused_compare_sets`, `fused_load_op_stores` and
`fused_local_copies` count template-copy fusions; `peephole_immediates`
counts folded immediate binary/compare operands.  All fused paths preserve
canonicalisation, overflow and divide-by-zero traps, debug rows and
determinism; together with the cross-block local allocator the checked-in
11-fixture benchmark corpus reduces aggregate `template_copies` by 26.1%
against the pre-optimization baselines (e.g. `driver_math.lore`
2314 -> 1505, `payload_patterns.lore` 1284 -> 888,
`idioms_loops_recursion.lore` 547 -> 428, `idioms_arrays_strings.lore`
601 -> 496, `string_patterns.lore` 927 -> 701, `driver_prelude.lore`
874 -> 600, `fib.lore` 304 -> 280) and cuts aggregate slot traffic by
16.6% (332 -> 277), with identical fast/direct runtime output.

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
  `enum_new/tag/payload`; fixed-size array values are pointers, so array
  parameters, locals/copies, nested array/field lvalues and array returns
  follow the same calling/return convention (`tests/backend/test_array_returns.py`).

Runtime helpers are themselves emitted from the same templates:

- `__lang_rt_alloc`: bump allocator, `mmap` slow path (raw syscall 9),
  `heap_cur`/`heap_end` in the data blob. Sizes whose 8-byte rounding would
  wrap (`size > SIZE_MAX - 7`) and `heap_cur + size` overflow jump to the
  out-of-memory trap; `mmap` errors use the Linux `[-4095, -1]` unsigned
  error check and also trap to the `out of memory` exit-1 block instead of
  treating an error code as an allocated pointer;
- `__lang_rt_print_u64/i64/u32/i32/bool`: decimal formatting using a stack
  buffer and raw `write` (syscall 1);
- `__lang_rt_str_eq/cmp/concat`: byte-wise comparison and concatenation (in
  shared-runtime mode string equality/ordering call the ABI
  `lang_rt_str_eq/cmp` through adapter wrappers) via
  `rep movsb`;
- trap blocks for `R0001`/`R0002`/`R0003`/`R0004` (exit 101),
  cast-out-of-range (`R0002`, exit 101), out-of-memory (exit 1) and assertion
  failure
  (exit 1), writing the same messages as the direct backend. Internal
  print helpers tail-jump so SysV stack alignment is preserved; casts follow
  the same f64/f32/u64 range and unsigned semantics as the direct backend.

### 3.1 Compact (no-section-table) executable

`fast_dev_emit_compact_executable()` / `fast_dev_emit_compact_result()` emit
the same freestanding program with a size-optimised layout (the `stats.
compact_image` counter is 1 for these images):

- no section header table (`e_shoff = 0`, `e_shnum = 0`,
  `e_shstrndx = 0`), no `.symtab`/`.strtab`/`.shstrtab` and no
  `.debug_line`/`.debug_info`/`.debug_abbrev`/`.debug_str`/`.eh_frame`
  metadata (all `debug_*`/`eh_frame_bytes`/`debug_rows` counters are 0);
- `.rodata` is folded into the `PF_R|PF_X` text segment directly after the
  code (`rodata_offset = align8(code_offset + code_bytes)`), so the ELF header
  plus two program headers is 176 B instead of 232 B and the read-only blob
  costs no page;
- when every file-backed writable byte is zero (always true for executable
  mode: the only `.data` words are `lang_heap_cur`/`lang_heap_end`), the whole
  writable region becomes NOBITS (`p_filesz = 0`, `p_memsz` covering the
  former `.data` plus `.bss`), so the image ends at the last readable byte;
- an empty writable region omits its program header entirely (`e_phnum = 1`).

The result stays pure W^X (at most one R+X and one R+W `PT_LOAD`, no
interpreter) and byte-deterministic. A freestanding `hello` is 4096 bytes
(`code_bytes` 2207 + `rodata_bytes` 480 in the text page) versus 10328 bytes
for the full layout; `fib`, `exit7` and the trap fixtures are also 4096 bytes
and keep exact fast/direct parity. Because there is no section table the image
carries no DWARF/unwind/symbol metadata and cannot be stripped further; use
the full `fast_dev_emit_executable()` path when symbols or debug sections are
needed.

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
  table), `.debug_info`/`.debug_abbrev`/`.debug_str` (DWARF v4 compile unit,
  full type DIEs, subprogram DIEs, parameters/locals and lexical block),
  `.debug_loc` (multi-range location lists), `.eh_frame` (CIE/FDE unwind
  records), `.eh_frame_hdr` (binary-search header with final virtual
  addresses), `.symtab`/`.strtab` (defined code symbols with final virtual
  addresses), `.shstrtab` and a 15-entry section header table describing
  `.text`, `.rodata`, `.data`, `.bss`, `.symtab`, `.strtab`, `.debug_line`,
  `.debug_info`, `.debug_abbrev`, `.debug_str`, `.debug_loc`, `.eh_frame`,
  `.eh_frame_hdr` and `.shstrtab`. Metadata is
  packed into the unused gap between the end of `.text` and the R-only
  segment when it fits (keeping the hello image at its existing size); when
  it overflows the gap (e.g. modules with hundreds of globals/symbols) the
  same metadata is appended after the writable segment, with all section
  offsets outside every mapped `PT_LOAD`. Non-alloc metadata is never mapped
  by a `PT_LOAD`.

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

Executable `.debug_info`/`.debug_abbrev`/`.debug_str`/`.eh_frame` come from the
shared `src/backend/dwarf_info.h` builder with the same sanitized source name.
The fast backend builds a `DwarfTypePool` over `LangIrModule.types` (scalars,
aggregate/enum/array/pointer and `str` DIEs), and each `DW_TAG_subprogram`
carries return type, formal parameters, locals and return/declaration ranges.
Unpinned locals use `DW_OP_fbreg` into their rbp-relative frame slots; locals
pinned to RBX/R12/R13 use `DW_OP_regN`; caller-saved pinned locals
(R10/R11) emit a multi-range `.debug_loc` list (`DW_OP_reg10`/`DW_OP_reg11`
while live, CFA-relative `DW_OP_fbreg` spill slots across calls, and no
location for rematerialised constant pins while clobbered). Objects carry
`.rela.debug_loc` relocations and executables carry absolute base-address
lists. Locals are placed in nested suffix-union range-aware lexical blocks
(identical ranges grouped, siblings non-overlapping) whose ranges come from
observed local references. The x86-64 CFI uses the CIE (`CFA = rsp+8`,
return address at CFA-8) plus `DW_CFA_def_cfa_offset 16`, `DW_CFA_offset rbp`
and `DW_CFA_def_cfa_register rbp` records matching the `push rbp; mov rsp,rbp`
prologue; callee-saved registers stored in fast spill slots emit
`DW_CFA_offset` rules with their explicit factored CFA offsets after the
post-prologue insert point. The same CFI (including saved-register rules) is
embedded in `__lang_bt_meta` (`LBT1` flags=0, full CFI) for object/linked
backtrace unwinding. All debug/unwind sections are non-alloc and carry
deterministic section metadata (type `SHT_PROGBITS`, no alloc flags,
`.eh_frame`/`.eh_frame_hdr` 8-byte aligned and given their final virtual
`sh_addr`).

`_start` clears `rbp`, aligns `rsp` to 16 bytes, calls `init` when present,
calls `main`, moves the return value to `edi` (or 0 for void), and issues raw
`exit` (syscall 60).

### 5. Relocatable object (`--emit=obj`)

`fast_dev_emit_object()` emits a deterministic ELF64 `ET_REL` (`EM_X86_64`)
object from the same lowered code and data buffers. `fast_dev_emit_object_ex()`
optionally includes `_start` (default `0`, matching
`direct_x64_emit_object()` so `lang link` synthesises startup around `main`).

Sections and metadata:

- `.text` (AX), `.rodata` (A), `.data` (WA), `.bss` (WA, `SHT_NOBITS`);
- `.rela.text`, `.rela.rodata`, `.rela.data` (`SHT_RELA`, `SHF_INFO_LINK`,
  linked to `.symtab` and their target section);
- `.symtab` with null, section symbols, local data/runtime symbols and global
  user functions plus the global `__lang_bt_meta` backtrace metadata blob
  (symbol-only `LBT1` table appended to `.data` with `R_X86_64_64` relocations
  to function symbols); `sh_info` points at the first global symbol;
- `.strtab`, `.shstrtab`, `.note.GNU-stack`;
- `.rela.debug_line`, `.rela.debug_info`, `.rela.debug_loc`,
  `.rela.eh_frame` and the section-relative `.debug_line`, `.debug_info`,
  `.debug_abbrev`, `.debug_str`, `.debug_loc` and `.eh_frame` sections (same
  `dwarf_line.h` / `dwarf_info.h` builders as the direct backend, addresses
  starting at 0). Address-bearing fields carry relocations against
  function/section/line/str/loc symbols so the built-in linker merges and
  relocates them into linked executable, PIE, shared, dynamic and
  dynamic-PIE outputs; `.debug_line`/`.debug_info`/`.debug_loc` are also
  readable directly on the object.

Relocations emitted:

- internal labels, internal branches and calls to functions defined in the
  same object are resolved in place (all in `.text`);
- RIP-relative references into `.rodata`/`.data`/`.bss` become
  `R_X86_64_PC32` relocations against the corresponding local data symbol
  with addend `-4`;
- string descriptor pointers in `.rodata` become `R_X86_64_64` relocations
  against the raw string data symbol (in `.rela.rodata`);
- unresolved external functions become undefined global symbols plus
  `R_X86_64_PLT32` call relocations (addend `-4`), so a second object or
  archive defining the symbol resolves them with `lang link`.

The resulting object links with both the built-in `lang link` pipeline and
system ELF64 linkers into a runnable executable; the object bytes are a pure
function of the module.

#### 5.1 PIE/shared-safe object data layout

Executable images keep literals, messages and string descriptors together in
the read-only `.rodata` PT_LOAD.  Relocatable objects instead place string
descriptors (`lang_str_desc_*`) in writable `.data` while string bytes stay
in `.rodata`.  Their pointer relocations therefore become `R_X86_64_64`
entries in `.rela.data` targeting `lang_str_data_*` or (for `__lang_bt_meta`)
function symbols; `.rela.rodata` is empty.
This satisfies the built-in linker's PIE/shared PIC check (absolute
relocations must target writable data), so `lang link --pie` turns them into
self-relocating `R_X86_64_RELATIVE` entries and `lang link --shared` emits
loadable `ET_DYN` shared objects (`R_X86_64_RELATIVE` in `.rela.dyn`) from
fast objects.  Code references remain `R_X86_64_PC32` text relocations against
section-relative symbols.

## 6. GAS assembly (`--emit=asm`)

`fast_dev_emit_asm()` writes deterministic AT&T-syntax GAS assembly for the
same module (including runtime helpers and `_start`). Internal branches and
calls are emitted as raw `.byte` rows at their final in-section offsets; data
references are emitted as `.long <symbol> - 4 - .`, external calls as
`.long <symbol> - 4 - .` (PC32), data pointers as `.quad <symbol>` and `.bss`
as `.zero`; all symbols are defined at exact offsets. Assembling with GNU
`as --64` yields a linkable `ET_REL` object that `lang link` or `ld` turns
into a working executable. No debug sections are emitted in asm mode (same
convention as the direct x86-64 backend).

## Determinism

The output is a pure function of the input `LangIrModule`: template order,
data ordering, symbol naming (`lang_fn_<index>_<sanitized-name>`, `main`,
`_start`, runtime names), fixup resolution, ELF layout, `.debug_line`/
`.debug_info`/`.debug_abbrev`/`.debug_str`/`.eh_frame` tables, section/symbol
metadata and peephole counters contain no timestamps, build IDs, pointer
values or host paths. Rebuilding the same module in fresh processes yields
byte-identical executables, relocatable objects and assembly listings, plus
identical `FastDevStats` and identical repeated execution output, as checked
by the tests.

## Tests

`tests/backend/test_fast_dev.py` compiles `tests/backend/fast_dev_harness.c`
with the project's strict warnings-as-errors flags (`-std=c11 -Wall -Wextra
-Wpedantic -Wshadow -Wconversion -Wcast-qual -Wstrict-prototypes
-Wmissing-prototypes -Wvla -Wformat=2 -fno-common -Werror=implicit-function-declaration
-Werror`) together with `fast_dev.c`, `direct_x64.c`, `dwarf_line.c`,
`dwarf_info.c`, `frontend/*.c` and `ir/*.c`. It checks:

- template table: count, required stubs, exact known-byte stubs;
- allocation fault injection (`fast_dev_test_fail_alloc_after`, compiled
  only with `-DFAST_DEV_ENABLE_TEST_HOOKS`): `oom-sweep` and `oom-sweep-obj`
  fail every allocation point in turn for fib and arrays+strings fixtures and
  check each failure returns nonzero, leaves result/output buffers zeroed,
  and emits an `out of memory` diagnostic;
- runtime allocator overflow/mmap traps: a synthetic caller passes an
  alignment-wrapping size and an unmappable size to `__lang_rt_alloc`, and
  both exit `1` with the OOM diagnostic; `RLIMIT_AS` forces a real `mmap`
  failure and checks fast/direct parity;
- fast-vs-direct parity (`stdout`, `stderr`, exit status) on checked-in
  fixtures: hello, fib recursion, exit(7), compound assignment, bounds /
  divide-by-zero / overflow traps (`R0001`–`R0003`), loops/recursion,
  arrays+strings, structs, enums, prelude enums/assertions, f64 math;
- immediate-peephole parity for i32/i64/u32/u64 add/sub/mul/bitwise/shift/
  comparison operations with small and large constants plus overflow traps;
- generated programs for >6 integer and >8 f64 stack-spilled arguments,
  mixed spills, f64 comparisons/casts/negation, arithmetic and branches, and
  mutable globals verifying `.bss` read/write at runtime;
- CLI `lang build --backend=fast` executable determinism across processes and
  runner parity (in addition to harness-level determinism);
- deterministic byte-identical output and stats across fresh-process
  rebuilds and repeated runner executions, including nonzero deterministic
  accumulator/peephole/fused-template statistics, four-register R8/R9
  cache exercise (`extra_register_writes`/`reads` > 0, no spills on the
  six-argument `regcache` fixture), callee-saved allocation receipts (`fib`
  has `callee_register_writes`/`callee_register_preserves` > 0 and zero
  remaining slot stores/loads), cross-block local allocation receipts
  (loop-carried locals exercise `local_register_{pins,loads,stores}` and
  caller-saved pins spill/reload across calls in the generated `localreg`
  program), interference-graph coloring receipts (`graphcol` builds nonzero
  graph nodes/edges, reuses colors to pin more than four locals, coalesces
  copy-related locals deterministically, elides at least one same-register
  copy and preserves fast/direct parity)
  and reduced template-copy counts (`fib`
  below the pre-accumulator 312, pre-peephole 307, pre-fusion 304 and
  previous-release 285 baselines); benchmark receipts over 11 corpus fixtures
  assert per-fixture and aggregate copy reductions and aggregate slot-traffic
  reductions (besides the old copy baselines) against pre-optimization
  baselines, deterministic stats, preserved fast/direct execution and a
  median compile+emit timing bound, and `tests/backend/fast_dev_bench.py`
  emits the same receipt as JSON (`--json PATH`);
- ELF64 ET_EXEC layout: three `PT_LOAD`s in text / R-only `.rodata` /
  R+W `.data`+`.bss` order, no `PT_INTERP`, no W+X flags, page-aligned load
  segments, entry inside the R+X segment; section flags/types for
  `.text`/`.rodata`/`.data`/`.bss`/`.symtab`/`.strtab`/`.debug_line`/
  `.debug_info`/`.debug_abbrev`/`.debug_str`/`.eh_frame`/`.shstrtab`, `.bss`
  as `SHT_NOBITS` with `p_memsz > p_filesz` for globals, and literal/message
  bytes verified in the R-only segment but absent from writable `.data`;
  non-alloc metadata packed into the text/rodata gap for hello (existing size
  preserved) and appended after the writable segment for a generated
  300-global metadata-overflow module, with no overlap of mapped segments;
  `readelf --debug-dump=decodedline/info/frames`, `readelf --unwind`,
  `llvm-readelf --unwind`, `dwarfdump -i/-F` and `llvm-dwarfdump --verify`
  validated for executable `.debug_info`/`.eh_frame` virtual addresses,
  function PC ranges and CFA records; filename policy (relative normalized,
  absolute leaf-only, fallback `input.lore`), zero-code row suppression and
  `.text` clamping verified via a synthetic debug-edge module;
- real machine code: `_start` begins with the expected pre-encoded template
  bytes and `exit7` contains the patched `movabs rax, 7` template bytes;
- relocatable object emission: `ET_REL` header/no phdrs, section flags/types/
  links for `.text`/`.rodata`/`.data`/`.bss`/`.rela.*`/`.symtab`/`.strtab`/
  debug/unwind sections, local-before-global symbol ordering, undefined
  external symbols + `PLT32`, `PC32` data references, `R_X86_64_64` string
  descriptor/metadata relocations in writable `.rela.data` (empty
  `.rela.rodata`),
  deterministic bytes, `lang link` round-trips (including
  `emit-fast-obj-startup` and `lang link --pie` execution + `lang link
  --shared` ET_DYN with `R_X86_64_RELATIVE` relocations), object debug
  lines/info/frames, and linking an extern call against a second helper
  object;
- compact no-section-table executables: `emit-fast-compact`/`stats-compact`
  check `compact_image=1`, zero debug/unwind metadata, `e_shoff=e_shnum=0`,
  at most two W^X `PT_LOAD`s (R+X text+`.rodata`, R+W NOBITS writable),
  entry inside the text segment, `image_bytes <= 4096` for hello and a mixed
  strings/globals/arrays program, byte-determinism across processes, hello
  execution, and fast/direct parity for `fib`, `exit7`, `divzero`,
  `trap_bounds` and the mixed program;
- GAS assembly emission: deterministic text with expected sections/symbols,
  assembled with `as --64` when available and linked through both `lang link`
  and `ld` to matching executable output;
- diagnostics for programs without `main`.

Run:

```sh
python3 tests/backend/test_fast_dev.py
```

The harness also supports manual inspection:

```sh
cc -std=c11 -Isrc tests/backend/fast_dev_harness.c \
  src/backend/fast_dev.c src/backend/direct_x64.c src/backend/dwarf_line.c \
  src/backend/dwarf_info.c src/frontend/*.c src/ir/*.c \
  -o /tmp/fast_dev_harness
/tmp/fast_dev_harness templates
/tmp/fast_dev_harness stats tests/vm/fib.lore
/tmp/fast_dev_harness emit-both tests/vm/fib.lore /tmp/fast.bin /tmp/direct.bin
/tmp/fast_dev_harness emit-fast-obj tests/vm/fib.lore /tmp/fib.o
/tmp/fast_dev_harness emit-fast-obj-startup tests/vm/fib.lore /tmp/fib_s.o
/tmp/fast_dev_harness emit-fast-asm tests/vm/fib.lore /tmp/fib.s
```

The allocation fault-injection sweep is a test-build feature: add
`-DFAST_DEV_ENABLE_TEST_HOOKS` to both `fast_dev.c` and the harness to expose
`fast_dev_test_fail_alloc_after()` and the `oom-sweep` / `oom-sweep-obj`
commands. Normal compiler builds do not define the hook or use allocator
indirection.

## Constant rematerialisation

Operand-stack constants that are still live when a call or a fused template
preserves lower slots are kept as *rematerialisation records* rather than
being moved into a callee-saved register (`RBX`/`R12`/`R13`) or stored to a
frame slot.  The record maps the operand slot to its compile-time value and
the emitter re-materialises it with an immediate move (`movabs`/`mov imm32`)
at each use, so no register is tied up across the call and no `movabs` plus
prologue save is emitted at the boundary.  The records follow the same
liveness/flush discipline as the virtual constant cache:

- they are created only at straight-line preservation points
  (`cache_prepare_call` and fused-template `cache_preserve_below_to_cs`) for
  slots that are live below the boundary and whose cached value is a known
  constant (deferred accumulator constant or virtual constant);
- every use is served from the record (`force_rax_slot`, `emit_load_slot`,
  `emit_load_binop_operands`) and consumes it; non-constant values and
  remat-capacity overflow fall back to the existing callee-saved move;
- any write to the slot or a lower slot, a control-flow boundary
  (`cache_flush`/`cache_flush_below` store live records, `cache_drop` drops
  them) and the function epilogue discard the records, so the canonical slot
  ABI is preserved and stale slots are never read.

`rematerialized_constants` counts records created (callee-saved moves or
spills avoided) and `rematerialized_reads` counts uses materialised from a
record instead of a slot load.  On a fixture with constants live across
calls (`40 + bump(2)`, `bump(3) + 100`, `7 + bump(3) + bump(4)`) the two
counters are balanced, slot store/load traffic stays at zero, and template
copies, code bytes and `callee_register_preserves` all drop (460 -> 458
copies, 2404 -> 2398 code bytes, 3 -> 1 callee-saved preserves on that
fixture).  Caller-saved pinned locals holding compile-time constants are
also rematerialised after clobbers instead of spilling/reloading (counted by
`rematerialized_local_pins`); branch fallthrough retains live register copies
(`branch_register_retains`) and simple global loads can be forwarded from a
known register/constant (`global_loads_forwarded`).

## Limitations / next steps

- **CLI emit targets:** `lang build --backend=fast` supports executables and
  `--emit=ir` / `--emit=asm` / `--emit=obj` / `--emit=elf` / `--emit=pie`
  (with `-o PATH` or stdout; deterministic; 0644 for IR/asm/object, 0755 for
  executable/ELF/PIE). `--emit=pie` emits the fast relocatable object and
  links it through the built-in linker as a self-relocating static PIE;
  `--emit=elf` writes the freestanding fast executable image.
- **Object startup / init:** `--emit=obj` and `fast_dev_emit_object()` omit
  `_start` (matching direct objects) and rely on `lang link` synthesising a
  startup that calls `main`; a module with an `init` hook should use
  `fast_dev_emit_object_ex(mod, 1, ...)` (which includes `_start` and calls
  `init`) or emit an executable.
- **Object debug/unwind metadata:** `.debug_line`, `.debug_info`,
  `.debug_abbrev`, `.debug_str`, `.debug_loc` and `.eh_frame` are emitted
  with `.text`-relative addresses and `.rela.debug_line`/`.rela.debug_info`/
  `.rela.debug_loc`/`.rela.eh_frame` relocations, matching the direct object
  convention. `.debug_loc` carries multi-range lists for caller-saved pinned
  locals, and `__lang_bt_meta` (`LBT1` flags=0) embeds full CFI including
  saved-register rules. The built-in `lang link` merges and relocates these
  sections into static/PIE/shared/dynamic/dynamic-PIE outputs (synthesizing
  `.eh_frame_hdr` for all non-relocatable modes) and preserves them in
  relocatable output; external `ld` may still report an `.eh_frame_hdr`
  warning when linking an object that has no header section. Executables
  carry the same sections plus `.eh_frame_hdr` with final virtual addresses,
  function PC ranges and x86-64 CFA records.
- **No-section-table/4 KiB hello budget:** the default executable path still
  emits its section table plus DWARF/unwind metadata and three `PT_LOAD`
  segments (R+X text, R-only `.rodata`, R+W `.data`/`.bss`), so a hello image
  spans the text and data pages (~10 KiB) with metadata packed into the page
  gap. The size-optimised path is now available as
  `fast_dev_emit_compact_executable()` / `fast_dev_emit_compact_result()`
  (no section table, no DWARF/unwind/symbol metadata, `.rodata` folded into
  the R+X segment, all-zero writable region demoted to NOBITS), which brings
  `hello` to exactly 4096 bytes and keeps `fib`/`exit7`/trap parity. It is
  wired to `lang build --backend=fast --min-size` and
  `--backend=fast --emit=elf --min-size` for inline-runtime executables
  (shared-runtime builds still go through the linker and keep its layout),
  and it is not the compact `elf_x64` emitter used by the direct
  `--min-size` path. Full-layout images still cannot be stripped of their
  section table by the backend itself.
- **x86-64 Linux only;** freestanding `ET_EXEC`/`ET_REL` with raw syscalls.
  Fast executables remain freestanding (no dynamic loader/PIE entry), but
  fast objects are PIE/shared-safe and can be linked with `lang link --pie`
  or `lang link --shared` into static PIE / ET_DYN outputs; the fast ARM64
  counterpart is documented in `docs/fast-arm64.md`. External `C` functions
  are supported as relocations in
  objects/asm (and resolved by PIE/shared links when linked against another
  object), but cannot be resolved in freestanding executables: there is no
  dynamic loader/CRT, so executable emission fails with a precise diagnostic
  naming the symbol and the supported workaround (`lang build --emit=obj
  --backend=fast` / `fast_dev_emit_object()` followed by `lang link` against
  a definition object, or the shared-runtime build).
  Concurrency (`chan`/spawn/mutex/atomic/Box) uses the shared runtime on fast
  x86-64 via the same adapter shims as direct; `fn.addr` lowers to a
  RIP-relative code-symbol load and process exit uses `exit_group(231)` so
  worker threads are terminated deterministically.
- **Cross-block register allocator is graph-colored locals, not full SSA
  allocation:** the emitter combines liveness-driven operand caching
  (RAX/RDX/R8/R9 plus callee-saved RBX/R12/R13 with victim spill/reload) and
  whole-function local homes colored from a local interference graph (two
  callee-saved + two caller-saved colors, deterministic Chaitin-Briggs
  simplify/select, spill priority by loop-weighted hotness, copy coalescing
  for non-interfering candidates, clobber spill/reload fallback).  Local
  coloring has no live-range splitting or SSA phi/join operand coloring; each
  colored local keeps a single stable home across all blocks, so joins/phi
  edges and early returns need no parallel-copy resolution.  Operand-stack
  values live across control-flow joins are still canonicalised into frame
  slots at labels/branches, and globals remain canonical memory words, so
  extending graph coloring/SSA splitting to operand values and globals is the
  next step for further reducing memory traffic.  Operand-stack *constants*
  live across calls/fused templates and caller-saved pinned local constants
  are rematerialised instead of occupying a callee-saved register or frame
  slot (see "Constant rematerialisation" above), branch fallthrough keeps
  live register copies valid, and simple global loads can be forwarded.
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
- **Expected platform gaps:** extern `C` calls are rejected in freestanding
  executables with a named-symbol diagnostic (objects/asm still carry the
  undefined symbol relocation, resolvable with `lang link`); generators,
  traits/monomorphization, closures, variadics, or stdlib full corpus parity
  beyond the fixtures above (frontend-lowered `defer`/labeled loops are
  covered by the parity fixtures).
- **Compile-time receipts are harness-level:** `tests/backend/fast_dev_bench.py`
  (and the benchmark-receipt section of `test_fast_dev.py`) records
  deterministic template-copy reductions, fused-template hit counts, slot
  traffic and a host wall-clock median for harness compile+emit, and checks
  preserved fast/direct execution. It does not yet compare against
  LLVM/direct compile times or run a large generated-corpus compile-time
  budget; those remain benchmark/CI tasks.

## Range-proof check elision

Fast dev consults the shared conservative range-proof analysis
(`lang_ir_range_proof_compute` in `src/ir/ssa.c`) per function and elides
provably redundant array/string bounds checks, divide-by-zero checks,
signed overflow checks (including immediate/RAX-RDX operand paths), and
assert/contract checks whose condition is proven true. Facts flow across the
function CFG with interval joins (and widening for loop-carried values), so
cross-block and loop-invariant facts are preserved. The
`proof_checks_elided` stats counter reports removed checks; unknown values,
unconverged joins, aliasing pointer writes, and allocation failures leave
checks emitted (fail-closed). Dynamic out-of-bounds and divide-by-zero traps
retain their exact runtime diagnostics and parity with direct/VM.

### Branch-refined induction intervals

The analysis also refines local intervals along conditional CFG edges. When a
block ends in `LOAD_LOCAL L; PUSH k; CMP [; NOT]; JZ/JNZ` (operands in either
stack order; the optimizer's `NOT`-inverted branch pattern is folded in), the
edge that establishes `L CMP k` narrows `L`'s interval and the edge that
refutes it narrows the complement:

- taken/fallthrough edges are distinguished per CFG edge, so the `i < 4` guard
  of a counted loop gives the loop body `i` in `[0, 3]`;
- the initial `i = 0` store and the back-edge `i = i + 1` join to a stable
  `[0, 4]` interval at the loop header, so nested counted loops prove both
  induction variables independently (nested outer/inner guards);
- consecutive guards accumulate (`if v >= 0 { if v < 8 { a[v] } }` proves the
  index in `[0, len)`), while a single-sided guard stays fail-closed;
- `LOAD_LOCAL A; LOAD_LOCAL B; CMP` guards narrow both locals. With an unknown
  bound, `i < n` still proves that `i + 1` cannot overflow, but not that `i`
  is a valid array index;
- `L != k` trims `k` only when it is an endpoint of `L`'s interval;
- an edge that contradicts the current intervals is not propagated;
- facts are derived in the local's own signed/unsigned domain, clamped to the
  declared width; mixed-type comparisons, other operand shapes, float
  comparisons and comparisons whose taken target is the fallthrough block
  yield no fact.

Joins take the interval hull of all predecessors. After 12 exact rounds, loop
endpoints that still grow are widened to the nearest integer literal (or its
neighbour) in the function, and after 64 rounds to the declared type's limits.
Ranges also flow through value-preserving casts between 32/64-bit integers,
signed `/` and `%` by positive divisors, and the length of literal strings.

At `-O1` and above the IR optimizer uses the same proofs to remove
assert/contract checks that are always true (counted in `checks_elided`).

Because the facts are produced by `lang_ir_range_proof_compute`, the direct
x86-64 SSA and stack/vector, direct AArch64, fast and LLVM consumers pick them
up without divergent range analyses; direct x86-64 uses the shared
assert/contract flags in both lowering paths and counts each elided check in
`proof_checks_elided`. `LangIrRangeProof.branch_refined_blocks` reports how
many conditional blocks supplied an edge fact (diagnostics/tests only).
