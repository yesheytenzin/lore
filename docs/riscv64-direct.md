# Direct RISC-V 64 Backend (RV64I, Bounded Subset)

`src/backend/riscv64.{h,c}` and `src/backend/riscv64_direct.{h,c}` implement a
direct, in-process Linux RISC-V 64 backend for the typed stack-machine IR.
It consumes a verified `LangIrModule` and emits deterministic RV64I machine
code without a C compiler, assembler, linker, libc, or CRT. It is selected by
`lang build --backend=riscv64` and supports `--emit=asm|obj|elf` as well as
freestanding executable builds.

This is a bounded production slice, not full-language RISC-V support. The
Lean `proofs/lean/RiscvElf.lean` emitter remains a separate, handwritten
validated-program artifact; it is not used by this backend and this backend
is not covered by the Lean `RiscvElf` proofs.

## Supported subset

The backend fails closed with a registered `E0000` diagnostic
(`direct riscv64 backend: ...`, including function and instruction index)
for everything outside this subset:

- scalar types `bool`, `i32`, `u32`, `i64`, `u64` and `str` values;
- constants, locals, globals (zeroed `.bss`, initializers run through
  `__lang_init_globals`), function addresses, non-capturing function values
  in locals/constants/globals (including concrete generic-function value
  instantiation), and indirect calls (`fn.addr` and `call.indirect` using the
  same `a0..a7` argument ABI, `t0` target, and `jalr ra, 0(t0)`);
- checked integer arithmetic (`add`, `sub`, `mul`, `div`, `mod`), bitwise
  operations, shifts with Lang range checks, unary negate/not/bit-not, and
  scalar comparisons; signed overflow and division-by-zero trap with `R0002`
  / `R0003`, and unsigned overflow is checked like the VM;
- RISC-V 64 `sdivmod`/`udivmod`/`mul128` are emitted as RV64I software
  helpers (no M/A/F/D/C extension instructions are emitted);
- control flow (`label`, `jmp`, conditional branches, `dup`, `pop`), user
  function calls with up to eight arguments (first eight in `a0..a7`), and
  recursion; functions with more than eight parameters or extern calls are
  rejected;
- casts between `bool`/integer types (including narrow `i8/u8/i16/u16`
  target kinds and the `unchecked` truncating-cast flag), checked narrowing
  traps with `R0002`;
- string literals, `str_len`, `str_get` (bounds trap `R0001`), string
  equality/ordering, and `print_str`/`eprint_str`;
- print builtins (`print_str`, `print_i32`, `print_i64`, `print_u32`,
  `print_u64`, `print_bool`, `print_nl`, `eprint_str`, `eprint_nl`), `assert`
  (exit 1), runtime contract checks (`R0004`), and `os_exit`;
- raw Linux RISC-V syscalls: `write` (number 64) and `exit_group` (number 94),
  16-byte aligned stack at process entry, and `_start` calling
  `__lang_rt_init`, the global initializer (if present), and `main`.

Explicitly rejected with `E0000` (no silent fallback or best-effort output):
`f64` values/arithmetic/casts/comparisons, arrays, structs, enums/match,
boxes/ownership heap values, pointers/views/unchecked memory operations,
string concatenation (`+` or `str_concat`), other OS builtins, extern
functions, and functions/calls with more than eight arguments. Function
values themselves are supported for the scalar/`str` ABI (up to eight
parameters); function values stored in unsupported aggregates or with `f64`
signatures fail through those aggregate/`f64` diagnostics.

## Value model and frame layout

Every local, global, argument, and operand-stack slot is one 64-bit word.
`i32` values are canonical sign-extended 32-bit values, `u32` values are
zero-extended 32-bit values, `bool` is `0`/`1`, and `str` is a pointer to a
16-byte `{data,len}` descriptor. `s0` is the frame pointer (preserved), `ra`
is saved at `8(sp)`, `sp` is 16-byte aligned at every call, and operand stack
slots live below the saved frame. Temporary registers are caller-saved
`t0..t6` plus `a0..a7`; no callee-saved register other than `s0` is touched.

## Output forms

- `--emit=asm`: deterministic GAS-style RV64I listing with `.text`,
  `.rodata`, `.bss`, and `.note.GNU-stack` (readable/auditable; no external
  assembler is needed to build).
- `--emit=obj`: deterministic ELF64 `ET_REL` `EM_RISCV` object with
  `.text`, `.rodata`, `.data`, `.bss`, `.rela.text`, `.symtab`, `.strtab`,
  `.shstrtab`, and `.note.GNU-stack`, plus non-alloc DWARF v4 `.debug_line`,
  `.debug_info`, `.debug_abbrev`, `.debug_str`, `.eh_frame` and their
  `.rela.debug_line`/`.rela.debug_info`/`.rela.eh_frame` relocation sections.
  Symbol fixups become `R_RISCV_JAL`, `R_RISCV_HI20`, and
  `R_RISCV_LO12_I` relocations; debug address/reference fixups use
  `R_RISCV_64` and `R_RISCV_32`. These objects link through the built-in
  RISC-V ELF linker (`lang link --target=riscv64...`), including relocatable
  round-trips, PIE/shared outputs for compatible PIC objects, and emulator
  execution.
- `--emit=elf` / executable build: deterministic freestanding ELF64
  `ET_EXEC` `EM_RISCV` image at base `0x400000` with an R+X `PT_LOAD`
  (headers, `.text`, `.rodata`), and when globals/string descriptors exist a
  page-aligned R+W `PT_LOAD` (zero-file-size `.data`, `.bss` memory) — never
  W+X. It includes a section table and symbol table, entry `_start`, and
  non-alloc DWARF v4 `.debug_line`/`.debug_info`/`.debug_abbrev`/`.debug_str`,
  `.eh_frame`, and matching `.eh_frame_hdr` (all with final image addresses).

All output is a pure function of the IR and flags: no timestamps, host
paths, or randomized ordering are emitted.

## DWARF and unwind metadata

Objects and executables carry deterministic non-alloc DWARF v4 metadata:

- `.debug_line` v4 maps emitted instruction start addresses (`.text`-relative
  in objects, final virtual addresses in executables) to source line/column
  rows recorded from the IR; only instructions that actually emit code create
  rows, duplicate/backwards addresses are dropped, and the source path uses
  the same relative/leaf normalization policy as the x86-64 and AArch64
  backends. `.debug_info`/`.debug_abbrev`/`.debug_str` describe the compile
  unit, scalar and `str` type DIEs, each user function (`DW_TAG_subprogram`
  with low/high PC and declaration line), formal parameters, locals, and
  function-wide lexical blocks. Parameter/local locations are CFA-relative
  `DW_OP_fbreg` offsets `-(24 + 8*slot)` (`CFA = s0 + 16`, slot values live at
  `s0 - 8*(slot+1)`).
- `.eh_frame` contains one CIE plus one FDE per emitted user function.
  RV64I CFI uses return-address column `x1` (`ra`), entry CFA `sp+0`, and the
  emitted prologue rules: after `addi sp,sp,-16` CFA is `sp+16` with `ra` at
  CFA-8 and `s0` at CFA-16; after `mv s0,sp` (PC +16) CFA becomes `s0+16`.
  Executables also emit a matching `.eh_frame_hdr` version 1 binary-search
  table built from the final relocated FDE addresses.
- Object `.debug_line`/`.debug_info`/`.eh_frame` carry `.rela.debug_line`,
  `.rela.debug_info`, and `.rela.eh_frame` entries using section symbols:
  `R_RISCV_64` for code/CFI addresses and `R_RISCV_32` for `.debug_abbrev`,
  `.debug_str`, and `.debug_line` references. The built-in RISC-V linker
  applies these (and `R_RISCV_32_PCREL` where present), synthesizes
  `.eh_frame_hdr` for linked non-relocatable outputs, and preserves the
  debug sections plus relocations in `--relocatable` output for a later link.
- Limits: there is no `.debug_loc` (locals use one function-wide lexical
  block), no allocated unwind/personality tables, and no `__lang_bt_meta`
  (`LBT1`) backtrace metadata for RISC-V (backtrace builtins are outside the
  supported subset). CFI covers user functions, not the runtime helpers,
  trap stubs, or `_start`. There is currently no strip-debug flag in the
  CLI; debug sections are always emitted by this backend and retained/merged
  by the linker (including relocatable round-trips).

## CLI and API

```c
int direct_riscv64_emit_asm(const LangIrModule *mod, FILE *out,
                            LangIrIssueList *issues);
int direct_riscv64_emit_object(const LangIrModule *mod, uint8_t **out_buf,
                               size_t *out_len, LangIrIssueList *issues);
int direct_riscv64_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                                   size_t *out_len, LangIrIssueList *issues);
int direct_riscv64_analyze_module(const LangIrModule *mod,
                                  LangIrIssueList *issues);
void direct_riscv64_free(uint8_t *buf);
```

Build wrappers in `src/build/build.h`: `lang_emit_riscv64_{asm,obj,elf}_file_opts_path`
and `lang_build_riscv64_file_runtime`.

`--target=riscv64` and `--target=riscv64-linux-gnu` are now accepted for
`lang build` (selecting this direct backend) and for `lang link` (enforcing
`EM_RISCV` inputs and selecting the built-in RISC-V linker). Matching
`--target=riscv64...` may be combined with `--backend=riscv64`; mismatched
targets (for example `--backend=riscv64 --target=aarch64` or an x86-64 input
under `--target=riscv64-linux-gnu`) fail loudly with exit 2. `--emit=pie` and
`--emit=shared` remain rejected for the direct `--backend=riscv64` encoder
itself, and `--runtime=shared` is still unsupported (no RISC-V shared
runtime); however the built-in linker supports RISC-V static ET_EXEC/static
PIE/shared/dynamic/relocatable output for compatible objects (see
`docs/link-pipeline.md`). Linking extra object/archive inputs with
`--backend=riscv64` uses the built-in linker; multiple direct backend
objects each define the runtime helpers and therefore report duplicate
definitions if linked together. `--emit=ir`/`--emit=ir-json` remain available
as backend-independent IR inspection modes.

`lang build --backend=llvm --target=riscv64[‑linux-gnu]` supports
`--emit=obj|asm|ir` via clang with `--target=riscv64-linux-gnu -march=rv64i
-mabi=lp64` (RV64I without compressed instructions, so it produces no RVC
relocations). LLVM executable/shared output is fail-closed because no verified
RISC-V shared runtime is shipped.

## Verification and testing

`tests/backend/test_riscv64_direct.py` builds a strict-warning C harness,
checks object/executable ELF headers, program headers, sections, symbols,
relocations, `readelf`, and `llvm-objdump` when available, validates the
DWARF line/info/abbrev/str/eh_frame sections, CFI records, `.eh_frame_hdr`
search table, and `.rela.debug_*` RISC-V relocation metadata with Python
and `readelf --debug-dump=...`, checks determinism and E0000 rejection
diagnostics, and executes emitted ELF64 images on an independent Python
RV64I ELF loader/emulator (`ecall` `write`/`exit_group`, segments, stack,
registers, RV64I decoding). It compares stdout/exit/stderr to expected
results and to `lang run` on 22 programs at `-O0` and `-O1` (including
hello, recursion, loops, globals, strings, scalar arithmetic, casts,
contracts, asserts, and overflow/divide/cast/shift traps). It also checks
matching `--target=riscv64`/`riscv64-linux-gnu` build and object selection.
`tests/build/test_riscv64_link.py` covers the built-in linker: handcrafted
relocations for static ET_EXEC/PIE/shared/relocatable output, emulator
execution, determinism, machine-mismatch and unsupported/overflow relocation
diagnostics, direct object linking with merged/relocated DWARF and
`.eh_frame_hdr`, relocatable debug-section round-trips, fail-closed rejection
of unsupported RISC-V debug relocations, RISC-V TLS Variant I multi-object
local-exec/initial-exec/general-dynamic static+PIE execution, relocatable TLS
round-trips, shared TLS dynamic tables, and TLSDESC/shared-LE/non-TLS/
malformed negative diagnostics, plus LLVM RISC-V object/assembly target
selection. No `qemu-riscv64` is required (execution uses the independent
emulator; `qemu-riscv64-static` is also exercised when present). Run:

```sh
python3 tests/backend/test_riscv64_direct.py
python3 tests/build/test_riscv64_link.py
make riscv64-test
```

## Known limitations (tracked in `task.md` BE-20/BE-21/BE-22)

- The direct RV64I backend still has no arrays, structs, enums/match, boxes,
  pointers/views, `f64`, string concatenation, generic aggregate lowering,
  extern/FFI calls, or more than eight arguments. Non-capturing scalar/`str`
  function values and indirect calls are supported; closures/captures and
  methods as values remain frontend-rejected.
- No shared `librt` RISC-V runtime, so `--backend=riscv64 --runtime=shared`,
  direct `--emit=pie|shared`, and LLVM RISC-V executable/shared links are
  rejected; RISC-V `ir-json`/Lean lowering paths are not implemented.
  The built-in linker supports RISC-V static
  ET_EXEC/PIE/shared/dynamic/relocatable output for the documented relocation
  subset, including TLS Variant I local-exec/initial-exec/general-dynamic/
  local-dynamic (`R_RISCV_TPREL_*`, `TLS_GOT_HI20`, `TLS_GD_HI20`, `.tdata`/
  `.tbss` merge, `PT_TLS`, and dynamic `DTPMOD64`/`DTPREL64`/`TPREL64`
  relocations with `DF_STATIC_TLS` in shared output); `--lazy` binding and
  RISC-V TLSDESC relocations are unsupported and fail closed explicitly.
  RISC-V shared/dynamic output is structurally validated (no RISC-V
  dynamic-loader runtime execution receipt). The direct backend has no
  source-level thread-local global surface (TLS is outside the safe-language
  surface) and emits no TLS sections; handcrafted/clang TLS ET_REL objects
  link and execute as documented in `docs/link-pipeline.md`.
- DWARF is bounded to `.debug_line`/`.debug_info`/`.debug_abbrev`/
  `.debug_str` plus `.eh_frame`/`.eh_frame_hdr`: no `.debug_loc`, no
  allocated unwind/personality tables, no `__lang_bt_meta` backtrace table,
  and no strip-debug CLI flag; lexical blocks conservatively span the
  whole user function.
- The independent emulator validates the emitted instruction subset rather
  than replacing native Linux kernel execution; no `qemu-riscv64` execution
  receipt is recorded in this environment.
- No machine-checked refinement between the production C backend and the
  Lean RISC-V semantics/encoder (`RiscvEncode`/`RiscvDecode`/`RiscvSemantics`/
  `RiscvElf` remain separate).
