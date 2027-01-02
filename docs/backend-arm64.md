# AArch64 Machine-Code / ELF Backend Foundation

`src/backend/arm64.{h,c}` is the self-contained ARM64 foundation for the
direct backend (task #6 start). It has no dependency on the frontend, IR,
VM, libc or an external assembler/linker, and it emits deterministic output
for identical inputs.

## Layers and API

Include `backend/arm64.h`. Errors are negative `A64Error` values
(`A64_OK == 0`, `A64_ERR_INVALID`, `A64_ERR_NOMEM`, `A64_ERR_RANGE`,
`A64_ERR_BAD_LABEL`, `A64_ERR_UNBOUND_LABEL`, `A64_ERR_BAD_FIXUP`,
`A64_ERR_BAD_SYMBOL`, `A64_ERR_TOO_LARGE`).

### 1. Code buffer + instruction encoder

```c
A64Code *a64_code_new(void);
void a64_code_free(A64Code *code);
const uint8_t *a64_code_data(const A64Code *code);
size_t a64_code_size(const A64Code *code);
```

Integer instructions use the 64-bit X-register forms (`A64_X0`..`A64_X30`,
`A64_XZR`, `A64_SP`). SP is validated per instruction: it is accepted only
where the encoding allows it (add/sub immediate, load/store base, logical
immediate destination/SP, ldp/stp base) and rejected elsewhere. Scalar
floating-point instructions use the FP/SIMD register file through
`A64_D0`..`A64_D31` (64-bit double view) and `A64_S0`..`A64_S31` (32-bit
single view); both name the same 32 architectural registers and the
instruction selects the width.

Implemented instruction families:

- Moves: `a64_movz`, `a64_movn`, `a64_movk` (shift 0/16/32/48),
  `a64_mov_reg`, `a64_mov_imm` (deterministic shortest movz/movk pseudo),
  `a64_mov_abs_label`, `a64_mov_abs_symbol` (4-instruction movz/movk
  absolute address sequence with `MOVW_UABS_G0_NC..G3` fixups).
- Arithmetic: `a64_add_reg`, `a64_add_shifted`, `a64_add_imm`,
  `a64_sub_reg`, `a64_sub_shifted`, `a64_sub_imm`, `a64_neg`.
- Bitwise: `a64_and_reg`, `a64_orr_reg`, `a64_eor_reg`, `a64_and_imm`,
  `a64_orr_imm`, `a64_eor_imm` (full AArch64 logical-immediate bitmask
  encoder), `a64_not` (renders as GAS `mvn`).
- Shifts: `a64_lsl_imm`, `a64_lsr_imm`, `a64_asr_imm`,
  `a64_lsl_reg`, `a64_lsr_reg`, `a64_asr_reg`.
- Multiply/divide: `a64_mul`, `a64_sdiv`, `a64_udiv`.
- Compare/select: `a64_cmp_reg`, `a64_cmp_imm`, `a64_cset`.
- Scalar FP/SIMD: `a64_fadd`, `a64_fsub`, `a64_fmul`, `a64_fdiv`,
  `a64_fneg`, `a64_fcmp` (`fcmp d, d`), `a64_fcmp_zero` (`fcmp d, #0.0`),
  `a64_fcsel` (conditional select), `a64_fmov_d_from_x` / `a64_fmov_x_from_d`
  (bitwise X<->D moves), `a64_scvtf_d` / `a64_ucvtf_d` (64-bit integer to
  double), `a64_fcvtzs_x` / `a64_fcvtzu_x` (double to 64-bit integer,
  round toward zero, saturating), `a64_fcvt_d_from_s` / `a64_fcvt_s_from_d`
  (binary32 <-> binary64, used for `f32` rounding).
- Memory: `a64_ldr_imm`, `a64_str_imm` (unsigned scaled offset),
  `a64_ldur`, `a64_stur` (unscaled signed imm9), `a64_ldp`, `a64_stp`
  (signed offset), `a64_ldp_pre/post`, `a64_stp_pre/post`,
  `a64_ldr_d_imm`, `a64_str_d_imm` (64-bit FP load/store), `a64_ldur_d`,
  `a64_stur_d` (unscaled FP load/store), plus
  `a64_ldr_lo12_label/symbol`, `a64_str_lo12_label/symbol`.
- PC-relative: `a64_adrp_label/symbol`, `a64_add_lo12_label/symbol`,
  `a64_adrp_add_label/symbol`.
- Control flow: `a64_b_label/symbol`, `a64_bl_label/symbol`,
  `a64_b_cond_label/symbol`, `a64_cbz/cbnz_label/symbol`, `a64_br`,
  `a64_blr`, `a64_ret`, `a64_ret_reg`, `a64_svc`, `a64_nop`.

### 2. Labels and fixups

```c
int a64_label_new(A64Code *code, A64Label *out_label);
int a64_label_bind(A64Code *code, A64Label label);
int a64_label_bind_at(A64Code *code, A64Label label, size_t offset);
int a64_label_offset(const A64Code *code, A64Label label, size_t *out_offset);

int a64_fixup_label(A64Code *code, size_t insn_offset, A64FixupKind kind,
                    A64Label label, int64_t addend);
int a64_fixup_symbol(A64Code *code, size_t insn_offset, A64FixupKind kind,
                     const char *symbol, int64_t addend);
size_t a64_fixup_count(const A64Code *code);
const A64Fixup *a64_fixup_at(const A64Code *code, size_t index);
```

Fixup kinds cover branch `B26`/`BL26`/`B19`, `ADRP`, `ADD_LO12`,
`LDST64_LO12`, and `MOVW_UABS_G0..G3` (register/absolute immediate
materialisation). Instruction helpers record their own fixups; backend code
can also attach fixups directly to emitted instruction placeholders.
Relocation mapping for `ET_REL`:

| Fixup | ELF relocation |
|---|---|
| `B26` / `BL26` / `B19` | `JUMP26` / `CALL26` / `CONDBR19` |
| `ADRP` | `ADR_PREL_PG_HI21` |
| `ADD_LO12` | `ADD_ABS_LO12_NC` |
| `LDST64_LO12` | `LDST64_ABS_LO12_NC` |
| `MOVW_G0..G3` | `MOVW_UABS_G0_NC`/`G1_NC`/`G2_NC`/`G3` |

In relocatable objects, same-section label branches are resolved in place;
label-based ADRP/LO12/MOVW fixups become relocations against the `.text`
section symbol with the label offset as addend. Named symbol fixups target
the named symbol directly (defined or undefined/imported).

### 3. GAS-style assembly renderer

```c
char *a64_render_asm(const A64Code *code); /* caller frees via a64_asm_free */
void a64_asm_free(char *text);
```

Output is deterministic and accepted by GNU `as` and clang's AArch64
integrated assembler:

```asm
.text
	movz x0, #0x1234, lsl #16
	adrp x0, msg
	add x0, x0, :lo12:msg
.L0:
	b.eq .L0
	ret
```

Internal labels become `.L<id>:` in `(offset, id)` order. Symbol expressions
are rendered with `:lo12:` and `:abs_gN[_nc]:` syntax. For `movk` absolute
symbol expressions the assembler infers the shift from the `:abs_gN:`
suffix, so no `lsl #N` is printed (matching GAS requirements).

### 4. ELF64 `EM_AARCH64` writers

```c
int a64_emit_object(const A64ObjectSpec *spec,
                    uint8_t **out_buf, size_t *out_len);
int a64_emit_executable(const A64ExecSpec *spec,
                        uint8_t **out_buf, size_t *out_len);
void a64_buf_free(uint8_t *buf);
```

`A64Symbol { name, section, value, size, binding, type }` describes symbols
for `.text`/`.data`/`.bss` (section-relative `value`), `UNDEF` (import), or
`ABS`. Symbol names must be unique; defined ranges must fit their section.

#### Relocatable object (`ET_REL`)

Sections in fixed order: null, `.text` (PROGBITS, AX, align 4), `.data`
(PROGBITS, WA, align 8), `.bss` (NOBITS, WA), `.symtab` (locals first,
then globals/weak), `.strtab`, `.shstrtab`, `.rela.text` (RELA, sorted by
instruction offset then insertion order). Section symbols for `.text`,
`.data`, `.bss` are always present; `sh_info` of `.symtab` points to the
first global symbol. No timestamps, paths or pointer values are emitted, so
identical input produces byte-identical objects.

#### Freestanding executable (`ET_EXEC`)

Base virtual address `A64_EXEC_BASE_VADDR = 0x400000`. Layout mirrors
`elf_x64.c`:

- ELF header at file offset 0 (64 bytes), then 1 or 2 `PT_LOAD` headers.
- `.text` immediately follows the headers; `e_entry = base + code_off +
  spec->entry` (`entry` must be 4-byte aligned and inside `.text`).
- When `data_writable == 0` and `bss_size == 0`, read-only data is appended
  to the single R+X segment (169-byte hello for `"hello, arm64\n"`).
- When `data_writable != 0` or `bss_size > 0`, a second page-aligned R+W
  `PT_LOAD` segment holds writable data and/or `.bss` (zero-filled file
  padding aligns the segment; `.bss` uses `p_memsz > p_filesz`).
- No `PT_INTERP`, `.dynamic`, section headers, symbols or relocations;
  static raw-syscall Linux AArch64 binaries run under `qemu-aarch64-static`.

## Tests

New files: `tests/backend/arm64_harness.c`, `tests/backend/test_arm64.py`
(no existing build files modified; `src/backend/arm64.c` is picked up by
the existing `BACKEND_SRCS` wildcard).

Run:

```sh
python3 tests/backend/test_arm64.py
```

The test builds the harness with the project's strict warning flags and
checks:

- exact encodings for every instruction family and error paths, including
  the scalar FP/SIMD instructions (fadd/fsub/fmul/fdiv/fneg/fcmp/fcsel,
  fmov X<->D, scvtf/ucvtf, fcvtzs/fcvtzu, fcvt d<->s, ldr/str/ldur/stur d);
- label resolution and emitter validation errors;
- deterministic assembly and object output;
- ELF64 `ET_REL` header/section/symbol/relocation invariants (parsed with
  Python `struct`), 19 expected relocations;
- optional clang cross-check: clang assembles the rendered `.s` and its
  `.text` bytes and `.rela.text` entries match ours exactly (the sample
  includes a block of every scalar FP/SIMD instruction);
- `readelf` sanity checks;
- under `qemu-aarch64-static` (when installed): hello, empty message,
  writable-data hello (2nd R+W PT_LOAD), `1..10` loop/stack/arithmetic
  program exiting 55, BSS store/load program exiting 42, and a scalar FP
  program (`(int)(9.0 / 2.0)` plus `fcmp` branch) exiting 4.

## Current status

This document originally described the standalone AArch64 encoding/object/
executable foundation. The production ARM64 backend now lives in
`src/backend/arm64_direct.{h,c}` (selectable with `lang build --backend=arm64`)
and builds on this foundation: it lowers verified Lang IR, uses the AAPCS64
call/stack conventions, supports integers/floats (hardware scalar FP/SIMD)
/aggregates/strings/traps, emits `.debug_line`/`.debug_info` with full
aggregate/enum/array/pointer type DIEs, nested lexical-block ranges and
range-aware locations, plus `.eh_frame`, non-alloc `.eh_frame_hdr` in
executables and all non-relocatable linked outputs, `.note.GNU-stack`,
objects and freestanding
executables, and is covered by
the direct-vs-ARM64 QEMU parity suite. See
`docs/arm64-direct.md` and `docs/build.md` for the current feature set and
limitations.

Remaining ARM64 limitations are tracked in `docs/arm64-direct.md`: the inline
runtime does not implement atomics/threads/channels (modules that reference
concurrency/Box helpers automatically select the shared runtime, and
`lang build --backend=arm64 --runtime=shared` explicitly links
`src/runtime/librt_arm64.S`, routes helper call sites to `lang_rt_*`
directly, and exposes the ABI v6 concurrency/reclamation surface), the
built-in linker merges/relocates object debug/unwind sections into linked
executable/PIE/shared/dynamic/dynamic-PIE outputs (synthesizing
`.eh_frame_hdr` with final relocated addresses and failing closed on
unsupported/unresolved debug relocations) and preserves them in relocatable
output, and an internal call convention still passes `f64` values as raw bits
in `x` registers rather than AAPCS64 `v` registers (the arithmetic itself is
hardware scalar FP/SIMD). Static ELF linking, static PIE, `--shared` and
`--dynamic` outputs are supported through the built-in linker.
