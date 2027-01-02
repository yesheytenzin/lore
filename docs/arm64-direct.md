# Direct ARM64 Backend

`src/backend/arm64_direct.{h,c}` is the AArch64 direct backend for the Lang
stack-machine IR (checklist item #6). It consumes a verified
`LangIrModule` and lowers it directly to AArch64 machine code using only the
existing `src/backend/arm64.{h,c}` encoder/ELF writers (integer and scalar
FP/SIMD instructions) plus raw Linux AArch64 syscalls. No C is generated and
no assembler, linker, libc or runtime library is required at compile time or
in the emitted program.

Three output forms are produced from the same lowering pass:

- deterministic GAS-style textual AArch64 assembly (`--emit=asm` equivalent),
- a relocatable ELF64 `EM_AARCH64` object (`ET_REL`),
- a freestanding ELF64 `EM_AARCH64` executable (`ET_EXEC`, raw syscalls).

## API

```c
#include "backend/arm64_direct.h"

int direct_arm64_emit_asm(const LangIrModule *mod, FILE *out,
                          LangIrIssueList *issues);
int direct_arm64_emit_object(const LangIrModule *mod, uint8_t **out_buf,
                             size_t *out_len, LangIrIssueList *issues);
int direct_arm64_emit_object_ex(const LangIrModule *mod, int include_startup,
                                uint8_t **out_buf, size_t *out_len,
                                LangIrIssueList *issues);
int direct_arm64_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                                 size_t *out_len, LangIrIssueList *issues);
int direct_arm64_analyze_module(const LangIrModule *mod,
                                LangIrIssueList *issues);
void direct_arm64_free(uint8_t *buf);
```

All emitters return `0` on success and nonzero on failure, appending
diagnostics to `issues` when non-NULL. `direct_arm64_analyze_module()` runs
the same fail-closed stack-depth/type analyzer used by the emitters over every
non-extern function without generating code. Buffers returned by the object and
executable emitters are `malloc`-owned and released with
`direct_arm64_free()`. Output is byte-identical for identical input: no
timestamps, host pointers or paths are emitted.

## Lowering and value model

Every IR local, operand-stack slot and global is one 64-bit word:

- `i32` values are canonical sign-extended 32-bit values; `u32` values are
  zero-extended 32-bit values; `i64`/`u64` occupy the full word.
- `bool` is `0` or `1`.
- `f64` is stored as its raw IEEE-754 bit pattern; arithmetic, negation,
  comparisons and conversions execute on the hardware FP/SIMD registers (see
  the hardware floating-point section below).
- `str` is a pointer to a 16-byte `{data, len}` descriptor.
- arrays, structs and enums are pointers to immutable heap blocks; updates
  copy the block and return the new pointer, matching value semantics.

Function bodies use a stack-slot lowering with a per-function frame:

- `stp x29, x30, [sp, #-16]!` preserves the frame/link registers.
- The frame holds an outgoing stack-argument area at `[sp, ...]`, then local
  slots, then the operand stack; its size is 16-byte aligned.
- `x0..x7` carry the first eight arguments; remaining arguments are stored in
  the outgoing area at `[sp, #8*k]`. The callee reads them from its incoming
  argument area. Returns use `x0`.
- `x19..x28` are never touched, and `sp` is 16-byte aligned at every `bl`,
  so the integer/pointer subset follows the AAPCS64 calling convention.
- `f64` values are passed and returned as raw 64-bit bit patterns in the same
  `x` registers rather than `v0..v7`. This keeps the object-level call
  convention of the backend unchanged. Inside a function, `d0`/`d1`/`d2`
  (caller-saved scratch) hold the operands of one FP operation at a time;
  live `f64` values always sit in their frame slots, so nothing has to be
  preserved across calls and none of the AAPCS64 callee-saved `d8..d15`
  registers is ever touched. The FPCR is left at its Linux default
  (round-to-nearest-even, no flush-to-zero), so subnormals are preserved.

A per-function reachability/stack-depth pass determines the maximum operand
depth, local slots and outgoing spill area (including stack arguments for
calls with more than eight parameters). Unreachable instructions are skipped.

## Supported language/IR surface

All verifier-accepted core IR instructions are implemented:

- constants: `i32`, `i64`, `u32`, `u64`, `bool`, `f64`, string literals;
- locals and globals (globals are zeroed BSS cells filled by the synthesized
  init function, which runs after string descriptor initialisation);
- integer arithmetic, checked signed overflow/divide-by-zero traps
  (`R0002`/`R0003`), signed/unsigned division and remainder, bitwise ops,
  shifts with x86-compatible count masking, unary negate/not/bit-not;
- comparisons for integers, bools, strings (`__lang_rt_str_eq/cmp`) and
  floating point, including IEEE NaN unordered semantics;
- casts between integer widths, bool, and f64, plus narrow `i8/u8/i16/u16`
  mask/sign-extension; f64→integer casts follow Lang VM semantics (NaN/inf/
  out-of-range trap `R0002` "cast out of range", unsigned negative maps to 0
  and supports `[0,2^64)`, signed out-of-signed-range yields `INT64_MIN`),
  and f32 targets round through binary32;
- control flow (`label`, `jmp`, `jz`, `jnz`), `dup`, `pop`, calls and
  recursion, `ret`;
- arrays (`new/get/set` with `R0001` bounds checks and copy-on-write value
  semantics), structs (`new/get/set`), enums (`new/tag/payload` using the
  module's payload-prefix layout);
- strings (`str.len` (u32 canonicalized), `str.get` byte loads with bounds checks, equality,
  ordering, concatenation);
- builtins: `print_str/i32/i64/u32/u64/bool/nl`, `eprint_str/nl`, `assert`
  (exit status 1 on failure), `str_len`, `str_concat`.

Branch fixups are emitted through `arm64.h`; conditional traps use a local
inverted conditional branch plus an unconditional `B` so shared trap targets
are not limited by the `B.cond` range.

### Malformed-IR validation

The per-function analyzer (`analyze_function`,
`direct_arm64_analyze_module`) matches the hardened `direct_x64` analyzer:
malformed IR fails closed with `E0000` diagnostics instead of reaching code
generation. It validates stack underflow and duplicate-address/zero-depth
operations (`pop`/`dup`), operand/result/principal type consistency for every
opcode (including numeric/integer/bool/string restrictions and casts),
local/global/string/struct-field/enum-variant/payload indices, array element
counts, call target indices and callee argument types, builtin ids and
arity/argument types, label indices and undefined/duplicate labels,
control-flow stack-depth/type consistency at branch targets and joins, and
frame-spill bounds for calls with more than eight arguments. The emitters and
`direct_arm64_analyze_module()` share this analyzer; malformed modules never
produce a partially written buffer. `tests/backend/test_arm64_direct.py`
exercises every category through both the analyzer API and the public emit
entry points.

### Hardware scalar FP (`f64`)

`f64` values are lowered inline to AArch64 scalar FP/SIMD instructions on
the `d` registers; no floating-point runtime helper is emitted and
integer-only programs contain no FP instructions at all:

- `add`/`sub`/`mul`/`div`: `fadd`/`fsub`/`fmul`/`fdiv d0, d0, d1`, with the
  operands loaded straight from their stack slots (`ldr d0, [sp, #off]`) and
  the result stored back with `str d0, [sp, #off]`;
- `neg`: `fneg d0, d0` (sign-bit flip, NaN payload preserved);
- comparisons `== != < <= > >=`: `fcmp d0, d1` plus `cset` with the ordered
  conditions `eq`/`ne`/`mi`/`ls`/`gt`/`ge`. `fcmp` sets NZCV to `equal`,
  `less`, `greater` or `unordered` (`N=0,Z=0,C=1,V=1`), so `MI`, `LS`, `GT`
  and `GE` are false for NaN while `EQ` is false and `NE` is true — the same
  IEEE unordered semantics as the direct x86-64 backend's
  `ucomisd` + `setcc` sequences;
- integer -> `f64`: `scvtf d0, x9` for signed sources and `ucvtf d0, x9` for
  unsigned/bool sources, followed by `fmov x9, d0`;
- `f64` -> integer: a range check (`fcmp d0, d0` traps NaN via `VS`, then
  `fcmp` against `-2^63` and `2^64`) followed by `fcvtzs`/`fcvtzu`, which
  round toward zero. `fcvtzs` saturates, so `[2^63, 2^64)` is remapped with
  `fmov` + `fcmp` + `fcsel d0, d_min, d0, ge` to `-2^63` and converted to
  `INT64_MIN` like x86 `cvttsd2si`; `fcvtzu` saturates negative values to
  `0`. NaN, infinity and values outside `[-2^63, 2^64)` trap `R0002`
  ("cast out of range"), matching the direct x86-64 backend, the VM and
  `tests/backend/test_arm64_direct.py`;
- `f32` narrowing (`as f32`): `fcvt s0, d0` followed by `fcvt d0, s0`
  (round to binary32 then widen), the hardware equivalent of x86
  `cvtsd2ss` + `cvtss2sd`;
- `f64` -> `bool`: `fmov d0, x9`, `fcmp d0, #0.0`, `cset ne` masked with
  `cset vc` so NaN is false and `±0.0` is false, matching the x86-64
  `ucomisd`/`setne` pair.

All emitted code is a deterministic function of the IR; there are no
runtime helper symbols for floating point. Correctness is covered by
comparison against the direct x86-64 backend for arithmetic, casts,
comparisons, NaN/infinity, subnormals, `f32` rounding, cast-range traps and
`f64` branches, and by the encoder-level qemu test in
`tests/backend/test_arm64.py`.

## Runtime helpers and raw syscalls

The emitted program is freestanding and talks to Linux directly:

- `write` = syscall 64,
- `exit` = syscall 93,
- `mmap` = syscall 222 (`MAP_PRIVATE|MAP_ANONYMOUS`, `PROT_READ|PROT_WRITE`).

Runtime helpers (local symbols) include:

- `__lang_rt_init`: fills string descriptors in BSS with data addresses and
  lengths (called by `_start` before the module init function and `main`);
- `__lang_rt_alloc`: bump allocator over BSS `lang_heap_cur`/`lang_heap_end`
  backed by `mmap` chunks (minimum 1 MiB);
- `__lang_rt_memcpy`: byte copy helper used by string concatenation;
- `__lang_rt_print_u64/i64/u32/i32/bool`, `__lang_rt_str_eq/cmp/concat`.

`f64` has no runtime helpers: it is lowered inline to hardware scalar
FP/SIMD instructions.

Trap blocks print the same `R0001` (bounds), `R0002` (integer overflow),
`R0003` (divide by zero), `R0004` (contract violation) and assertion messages
as the direct x86-64 backend
and exit with status `101` (traps) or `1` (assertion).

## Data layout and relocations

Literals, trap messages and (in objects) the backtrace metadata blob
`__lang_bt_meta` live in `.data`. Globals, string descriptors, shadow-frame
state and the heap cursor pair live in `.bss`. String descriptors are
populated by `__lang_rt_init` at startup, so user data needs no absolute
addresses; every data reference in code is an `ADRP`/`ADD :lo12:` fixup
resolved by the linker (or directly in the executable). Startup code
addresses data with `adrp`/`add :lo12:` symbol references.

The only `.rela.data` entries emitted for ARM64 objects are
`R_AARCH64_ABS64` (`257`) relocations inside `__lang_bt_meta` pointing at
function symbols so the runtime raw backtrace unwinder can resolve source
functions from code addresses. Ordinary `.data` literal/message bytes hold
no absolute addresses, and all other symbol-bearing relocations are code
relocations in `.rela.text` (`ADR_PREL_PG_HI21`, `ADD_ABS_LO12_NC`,
`LDST64_ABS_LO12_NC`, `MOVW_UABS_G*`, and direct branch relocations when
not resolved locally). `__lang_rt_init` fills `.bss` string/frame
descriptors at runtime without link-time pointer patching; executables
resolve metadata pointers at link time (no `.rela.data` in final images).
The ARM64 test allows `.rela.data` only for these ABS64 metadata entries.

`_start` aligns `sp` to 16 bytes, calls `__lang_rt_init`, optionally calls
the module init function, calls `main`, and exits with `main`'s return value
(0 for `void main`). The built-in linker's AArch64 executable startup stub
also calls `__lang_rt_init` when the linked image defines it, covering
direct-object links that omit `_start`.

## Output forms

### GAS assembly

`direct_arm64_emit_asm()` renders the shared encoder buffer with
`a64_render_asm()` and augments it with:

- `.globl`/`.type`/label definitions for every code symbol (functions and
  runtime helpers) at their exact offsets,
- `.data` byte contents with object labels,
- `.bss` zero-reserved object labels,
- a `.section .note.GNU-stack,"",%progbits` footer.

The output is accepted by GNU `as` and clang's AArch64 integrated assembler.

### Relocatable object (`ET_REL`, `EM_AARCH64`)

`direct_arm64_emit_object()` builds an `A64Symbol` table from the code, data
and BSS symbols and calls `a64_emit_object()`:

- sections: null, `.text`, `.data`, `.bss`, `.symtab`, `.strtab`,
  `.shstrtab`, `.rela.text`, `.note.GNU-stack` (non-executable stack marker)
  and deterministic non-alloc DWARF v4 `.debug_line`, `.debug_info`,
  `.debug_abbrev`, `.debug_str`, plus `.eh_frame`;
- symbols: local data/BSS/runtime symbols, global user functions (`main`,
  `lang_fn_*`) and undefined externals if referenced;
- relocations: `R_AARCH64_JUMP26`/`CALL26`/`CONDBR19`,
  `ADR_PREL_PG_HI21`, `ADD_ABS_LO12_NC`, `LDST64_ABS_LO12_NC` and movw
  absolute relocations for external/defined symbol references; a
  `.rela.data` section is emitted only when `__lang_bt_meta` needs
  `R_AARCH64_ABS64` code-pointer relocations (see "Data layout and
  relocations").

The default object does not require `main` and omits `_start` so it can be
linked under an external entry; `direct_arm64_emit_object_ex()` with
`include_startup != 0` opts into emitting `_start` (and requiring `main`).
The object has no `PT_LOAD`; `.rela.data` is absent unless optional
`__lang_bt_meta` metadata needs ABS64 code relocations. Symbol and
relocation ordering are deterministic. It links and runs as a freestanding executable with a
linker that honours `_start` as entry (for example `zig cc
--target=aarch64-linux-musl -nostdlib -Wl,-e,_start`).

The built-in linker (`src/build/link_pipeline.c`, `lang link`) accepts these
`EM_AARCH64` objects and links them into static `ET_EXEC`, static PIE `ET_DYN`,
`--shared` ET_DYN shared objects and `--dynamic` ET_EXEC executables (AArch64
relocations, GOT slots, PLT stubs including 16-byte `adrp/ldr/br/nop` dynamic
stubs, `dynsym`/`dynstr`/`hash`/`rela.dyn`/`rela.plt`, default
`/lib/ld-linux-aarch64.so.1` interpreter), or merges them with
`--relocatable`; `--gc-sections` and relocation-aware `--icf` work on AArch64
inputs too.  See `docs/link-pipeline.md`.

### Freestanding executable (`ET_EXEC`, `EM_AARCH64`)

`direct_arm64_emit_executable()` calls `a64_emit_executable()` with
`data_writable = 0` and the module's BSS size. The layout mirrors the
x86-64 direct backend:

- ELF header + two `PT_LOAD` program headers;
- R+X segment at base `0x400000` containing `.text` and read-only literal
  data, with `e_entry` pointing at `_start`;
- page-aligned R+W segment containing zero-initialised BSS (no file bytes);
- non-alloc section headers for `.text`, `.rodata`, `.data`, `.bss`,
  `.debug_line`, `.debug_info`, `.debug_abbrev`, `.debug_str`, `.eh_frame`,
  `.eh_frame_hdr` and `.shstrtab` (debug/eht metadata uses final virtual
  addresses; `.eh_frame_hdr` is a sorted binary-search table matching
  `.eh_frame`);
- no `PT_INTERP`, no W+X segment (metadata remains non-alloc and is not
  mapped into the loadable segments; there is no dynamic unwinder).

Non-alloc section payloads and headers are placed in the unused page padding
between the RX payload and the page-aligned RW segment when they fit, so the
hello executable remains exactly 4096 bytes (RX payload under one page plus
page-aligned RW BSS segment); larger programs append the sections after the
loadable payload. Section ordering and alignment are deterministic.

## Deterministic `.debug_line` and debug metadata

`direct_arm64_emit_object()` and `direct_arm64_emit_executable()` record a
row for each reachable IR instruction that emits code, using
`LangIrInstr.line`/`col` and the deterministic DWARF v4 builder in
`src/backend/dwarf_line.h` (the same module used by `direct_x64`). Rows for
zero-code instructions (labels, `nop`, `pop`), duplicate addresses, and
unreachable code are dropped; each function closes its own line sequence.

The file-name policy matches `direct_x64`: a relative `LangIrModule.source_path`
is normalized and emitted as directory + file entry, an absolute path is
reduced to its leaf filename so host directories never leak, and modules with
no attached source path fall back to the deterministic relative name
`input.lore`. Identical modules produce byte-identical `.debug_line` sections.

Object `.debug_line` addresses are `.text`-relative offsets; executable
addresses are final virtual addresses (`0x400000` + `.text` file offset). The
section is `SHT_PROGBITS`, non-alloc, alignment 1, and is listed in the
ELF section headers. ARM64 objects always carry a zero-sized
`.note.GNU-stack` section marking a non-executable stack. `readelf
--debug-dump=decodedline` (and `rawline`) validate both objects and
executables in `tests/backend/test_arm64_direct.py`.

`src/backend/dwarf_info.{h,c}` (shared with the direct x86-64 backend)
additionally emits deterministic DWARF v4 `.debug_info`, `.debug_abbrev`,
`.debug_str`, `.eh_frame` and (executables only) `.eh_frame_hdr` metadata:

- `.debug_info` carries one compile unit with `DW_AT_name`,
  `DW_AT_low_pc`/`DW_AT_high_pc`, deterministic type DIEs built from the IR
  type table (`DW_TAG_base_type` scalars; `DW_TAG_structure_type` with
  `DW_TAG_member` children for structs; `DW_TAG_array_type` +
  `DW_TAG_subrange_type`/`DW_AT_count` + `DW_AT_byte_stride` for arrays;
  `DW_TAG_enumeration_type` with underlying type and `DW_TAG_enumerator`
  children for enums; `DW_TAG_structure_type` `str {data: char*, len: u64}`
  for strings; `DW_TAG_pointer_type` value types for aggregates/strings),
  and one `DW_TAG_subprogram` per source function with `DW_AT_name`,
  `DW_AT_low_pc`/`DW_AT_high_pc`, `DW_AT_decl_file` (file 1 of `.debug_line`),
  exact `DW_AT_decl_line` from the IR declaration line,
  `DW_AT_frame_base` = `DW_OP_call_frame_cfa`, and `DW_AT_type` for non-void
  returns resolved through the type pool. Parameters are
  `DW_TAG_formal_parameter` children and locals are `DW_TAG_variable`
  children inside a nested chain of `DW_TAG_lexical_block` scopes (locals
  with identical suffix-union live ranges share one block DIE, matching the
  direct x86-64 scope layout) whose PC
  ranges are conservative suffix unions of each local's observed live range
  (nested, non-overlapping siblings, range-aware without a `.debug_loc`
  section); every parameter/local has a `DW_OP_fbreg` location relative to
  the CFA pointing at its ARM64 frame slot (`sp + outbytes + 8*idx`), plus
  its type and declaration line;
- `.debug_str` is deduplicated and sorted (no timestamps, PIDs, host paths,
  or build IDs); `.debug_abbrev` is a fixed table;
- `.eh_frame` has one CIE (`sp+0` entry CFA, return address column `x30`) and
  one FDE per function with its PC range, the prologue `stp x29,x30` rule
  (`sp+16`, `x29` at CFA-16, `x30` at CFA-8), and the post-stack-adjustment
  `sp+16+framesize` rule.
- ARM64 **executables** also carry a non-alloc `.eh_frame_hdr` (version 1,
  `0x1b` pcrel/sdata4 `eh_frame_ptr`, `0x03` udata4 count, `0x3b`
  datarel/sdata4 binary-search table sorted by FDE initial location and
  pointing at matching `.eh_frame` FDEs). `.eh_frame`/`.eh_frame_hdr` section
  headers carry their deterministic virtual addresses (`0x400000 + file
  offset`) while remaining non-alloc metadata; relocatable objects omit
  `.eh_frame_hdr`.
- All sections are `SHT_PROGBITS`, non-alloc, with alignment 1 (8 for
  `.eh_frame` and `.eh_frame_hdr`). Standalone executable images embed final
  virtual addresses with no relocations; relocatable objects use
  `.text`-relative addresses and emit `.rela.debug_line`/`.rela.debug_info`/
  `.rela.eh_frame` relocations so the built-in linker merges and relocates
  them into linked executable/PIE/shared/dynamic outputs. They are packed
  with the page-gap layout above.

Tests validate `readelf --debug-dump=info,decodedline`, `readelf
--debug-dump=frames` (including `.eh_frame_hdr` decoding), `readelf
--unwind`, `llvm-readelf --unwind`, `llvm-dwarfdump --verify`, and
`dwarfdump -i -l -F`, plus a structural `.eh_frame_hdr` binary-search table
validation against `.eh_frame`, on real compiled objects and executables,
including the relative/leaf/`input.lore` filename policy and byte-for-byte
determinism. `tests/backend/test_dwarf_info.py` additionally checks full
aggregate DIE trees, parameter/return type references, nested lexical-block
range containment, callee-saved CFI rules, and malformed `.eh_frame_hdr`
rejection for both the direct x86-64 and ARM64 backends.

## Tests

New test files (no existing build files modified; `src/backend/*.c` is picked
up by the existing Makefile wildcard):

- `tests/backend/arm64_direct_harness.c`
- `tests/backend/test_arm64_direct.py`

Run:

```sh
python3 tests/backend/test_arm64_direct.py
```

The Python test:

1. compiles the C harness with the Makefile's strict warning flags
   (`-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual ... -Werror`)
   and checks that no warnings are emitted;
2. verifies deterministic `.s`, `.o` and executable output, expected
   assembly markers (including the hardware scalar FP/SIMD mnemonics and the
   absence of `__lang_rt_f64_*` helpers, while integer-only programs stay free
   of FP instructions), and clang `--target=aarch64-linux-gnu` assembly of the
   rendered GAS text (when clang is available);
3. parses ELF headers/sections/relocations and checks `ET_REL` `EM_AARCH64`
   sections (including `.note.GNU-stack`, `.debug_line`, and absence of
   `.rela.data`) and relocation types, plus `ET_EXEC` W^X program headers,
   section metadata, `4 KiB` hello budget, and absence of `PT_INTERP`; runs
   `readelf --debug-dump=decodedline`/`rawline` checks for both objects and
   executables (relative normalization, absolute leaf policy, `input.lore`
   fallback, zero-code row suppression, sequence-end clamping, and virtual
   vs `.text`-relative addresses);
4. exercises malformed-IR regression cases through
   `direct_arm64_analyze_module()` and the public object/executable emit
   entry points (underflow, type mismatch, bad call/builtin id or arity,
   undefined/unresolved/duplicate labels, and out-of-range local/global/
   string/struct indices);
5. runs CLI regressions against `build/lang --backend=arm64` (object/ELF
   debug line output, hardware-FP executable build/run with x86-64 parity,
   and clean malformed-source rejection) when `build/lang` exists;
6. executes programs under `qemu-aarch64-static` (skipped gracefully when
   absent): hello, fib, loops/recursion, traps
   (`R0001`/`R0002`/`R0003`/`R0004`),
   assertion failure, prelude/enum/struct/array/string idioms, stdlib drivers
   (`math`, `io`, `text`, `testing`), a comprehensive custom core test, a
   focused hardware-FP arithmetic/negation/comparison/cast test, a hardware-FP
   aggregate test (`f64` parameters and returns, spilled `>8` arguments,
   struct/array/global `f64`, recursion) and `f64` cast-range trap cases
   (NaN, ±infinity, `>= 2^64`, `<-2^63` → `R0002` "cast out of range");
7. when `build/lang` exists, builds the same sources with the direct x86-64
   backend and requires identical exit code, stdout and stderr for every
   executed case.

## Limitations / follow-ups

- Wired into the CLI as `lang build --backend=arm64` (asm/object/ELF emit and
  executable build); tests cover both the harness and CLI paths.
- `f64` arithmetic, negation, comparisons and conversions are hardware
  scalar FP/SIMD instructions. AAPCS64 parameter passing is used for calls
  and returns: `f64` arguments occupy the FP bank `v0..v7` (`d0..d7`) and
  `f64` results return in `d0`, independent of the integer/pointer bank
  `x0..x7`; arguments beyond an exhausted bank spill to the stack in order.
  Values still live in 8-byte stack slots internally; `d0..d2` are used as
  caller-saved scratch and `d8..d15` are never touched.
- The relocatable object supports calls to undefined external functions via
  relocations, but standalone executables cannot resolve external symbols.
  Linking an object into a non-Lang caller must enter through `_start` (or
  otherwise run `__lang_rt_init`) so string descriptors are initialised.
- `.rela.data` is emitted only for optional `__lang_bt_meta` ABS64
  code-pointer entries; ordinary `.data` remains relocation-free. If a
  future lowering stores other pointers in `.data`, extend the same path.
- ARM64 objects carry `.note.GNU-stack` and DWARF v4
  `.debug_line/.debug_info/.debug_abbrev/.debug_str` plus `.eh_frame`;
  executables carry the same debug/eht sections plus `.eh_frame_hdr` in
  section metadata. `.eh_frame`/`.eh_frame_hdr` remain non-alloc metadata
  (not mapped by a PT_LOAD). `.ARM.exidx` is intentionally absent: it belongs
  to the 32-bit ARM EHABI, and AArch64 unwinds through `.eh_frame`.
- DWARF locals use CFA-relative frame-slot locations; there are no location
  lists. Lexical blocks follow observed live ranges, not source scopes.
- `.eh_frame`/`.eh_frame_hdr` remain non-alloc metadata; `.ARM.exidx` is
  not emitted because it belongs to the 32-bit ARM EHABI/AArch64 uses
  `.eh_frame`. Allocated unwind metadata remains out of scope.
- Object DWARF and `.eh_frame` carry `.rela.debug_line`/`.rela.debug_info`/
  `.rela.eh_frame` relocations against code/section symbols; the built-in
  linker merges and relocates them, and `lang link --relocatable` preserves
  the non-alloc debug/unwind sections with their `.rela.*` relocations;
  executable/PIE/shared/dynamic/dynamic-PIE linked outputs synthesize
  `.eh_frame_hdr` with final relocated addresses, while relocatable output
  omits it. Unsupported/unresolved debug relocations fail closed with
  structured diagnostics.
- Objects use per-function `.text.*` and per-constant `.rodata.*`/`.data.*`
  sections. `--gc-sections` keeps `__lang_rt_init`, which the linker startup
  calls. `--icf` folds identical constants, but functions that push a shadow
  frame reference their own `__lang_frame_N` descriptor and do not fold.
- The direct ARM64 backend's default inline runtime is single-threaded with a
  simple bump allocator and does not free; no atomics/threads/channels are
  implemented inline. The full ABI v6 runtime for AArch64 (atomics, futex,
  threads, mutexes, channels, rwlock/cond/once, bounded M:N tasks, timers) is
  `src/runtime/librt_arm64.S`, documented in `docs/librt-abi.md` and tested
  standalone under QEMU. `lang build --backend=arm64 --runtime=shared` (or
  `--link-runtime`) opts into linking that shared runtime plus a fixed-name
  adapter object (`src/runtime/librt_arm64.S` and the string-concat shim
  assembled with `aarch64-linux-gnu-as`/`clang`) and links them with the
  object through the built-in AArch64 static ELF linker, so no external
  `aarch64-linux-gnu-ld`/`ld.lld` is needed; it exposes all 166 `lang_rt_*`
  symbols and prints, alloc, assert, bounds, trap, checked-arithmetic and
  `str_len` call sites target `lang_rt_*` directly, while `__lang_rt_init`
  stays inline and string equality/ordering route through AArch64 adapter
  wrappers to `lang_rt_str_eq/cmp`. AArch64
  adapter wrappers mirror the x86-64 concurrency/Box shims
  (`__lang_chan_*`, `__lang_box_*`, `__lang_atomic_new_i64`), `fn.addr`
  lowers through `adrp`/`:lo12:` symbol addressing, and `_start`/trap paths
  use `exit_group(94)` so shared-runtime worker threads terminate. The output
  is deterministic byte-for-byte. The default remains the self-contained
  inline runtime and `tests/runtime/test_shared_runtime.py` skips AArch64
  execution cleanly when no AArch64 assembler/QEMU is available.
- Automatic shared-runtime selection for `--backend=arm64`: modules that
  reference `__lang_*`/`lang_rt_*` externals (channels, `Box`, tasks/threads,
  atomics) cannot run on the single-threaded inline runtime, so every
  executable-producing entry point selects the shared runtime on its own —
  `lang build --backend=arm64`, `--emit=elf` (including stdout emission,
  which writes through a temp file and is byte-identical to `-o`) and
  `--emit=obj`, which emits the shared-runtime ABI object so the only
  unresolved symbols are the `lang_rt_*`/`__lang_*` runtime entry points.
  `tests/backend/test_arm64_direct.py` covers determinism, the object symbol
  shape and qemu execution parity with the direct x86-64 backend for
  `tests/conformance/concurrency_core.lore`. Programs without such externals
  (hello, min-size, stdlib drivers) keep the standalone inline runtime, so
  the 4 KiB hello executable budget is unchanged. The inline runtime itself
  still has no atomics/threads/channels; concurrency always routes through
  the shared runtime.
- Fixed-size array returns, array locals/params/copies/index/assignment with
  nested array/field lvalues, generics and defer are shared frontend/IR
  features and work identically on ARM64 (QEMU parity is covered by
  `tests/backend/test_array_returns.py` and the differential corpus). Other
  frontend/backend limitations match the direct x86-64 backend.

## Encoder peepholes and aggregate coverage

The direct ARM64 emitter drops semantically no-op instructions at codegen:
self-moves (`mov xN, xN`), zero add/sub immediates, zero-count immediate
shifts (`add/sub/lsl/lsr/asr #0`), same-operand `and`/`orr`/`eor` (`x & x`,
`x | x` become moves; `x ^ x` becomes zero), `and #-1` / `and #0`, and
`eor #0`. These are flag-neutral on AArch64 (comparisons are separate `cmp`
instructions), so trap and range-proof sequences are unchanged.
`tests/backend/test_arm64_direct.py` checks their absence across generated
assembly and adds a large-aggregate QEMU/x86-64 parity fixture (12-element
array copy, nested struct value copy/field update through parameters and
returns, a 10-field struct copy that exercises the looped word-copy path,
and a bitwise-identity fixture covering the new encoder peepholes).

## Range-proof check elision

Direct ARM64 consumes the shared conservative stack-IR range analysis and
elides provably redundant array/string bounds checks, divide-by-zero checks,
and signed overflow checks (inline and shared-runtime lowering both fall
through to proof-elided inline code). Unproven or dynamic operations keep
their trap sequences unchanged, preserving R0001/R0002/R0003 diagnostics.
