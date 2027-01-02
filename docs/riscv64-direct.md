# Direct RISC-V 64 Backend (RV64I + RV64D Scalar Double)

`src/backend/riscv64.{h,c}` and `src/backend/riscv64_direct.{h,c}` implement a
direct, in-process Linux RISC-V 64 backend for the typed stack-machine IR.
It consumes a verified `LangIrModule` and emits deterministic RV64I machine
code (plus scalar double-precision FP instructions for `f64`) without a C
compiler, assembler, linker, libc, or CRT. It is selected by
`lang build --backend=riscv64` and supports `--emit=asm|obj|elf` as well as
freestanding executable and optional `--runtime=shared` builds.

This is a production direct backend slice, not a full-language RISC-V proof.
The Lean `proofs/lean/RiscvElf.lean` emitter remains a separate, handwritten
validated-program artifact; it is not used by this backend and this backend
is not covered by the Lean `RiscvElf` proofs.

## Supported subset

The backend fails closed with a registered `E0000` diagnostic
(`direct riscv64 backend: ...`, including function and instruction index)
for everything outside this subset:

- scalar types `bool`, `i32`, `u32`, `i64`, `u64`, `f64`, and `str` values;
- constants, locals, globals (zeroed `.bss`, initializers run through
  `__lang_rt_init`), function addresses, non-capturing function values in
  locals/constants/globals (including concrete generic-function value
  instantiation), and indirect calls (`fn.addr` and `call.indirect` using the
  same argument ABI, including calls with more than eight arguments);
- checked integer arithmetic (`add`, `sub`, `mul`, `div`, `mod`), bitwise
  operations, shifts with Lang range checks, unary negate/not/bit-not, and
  scalar comparisons; signed overflow and division-by-zero trap with `R0002`
  / `R0003`, and unsigned overflow is checked like the VM;
- `f64` literals, arithmetic (`+`, `-`, `*`, `/`), comparisons (including NaN
  and signed-zero semantics), negate, parameters/returns, globals, aggregate
  fields, and `i64`/`u64`/narrow-int/bool/f32/f64 casts with checked cast
  range traps (`R0002` cast out of range). Hardware scalar double-precision
  instructions (RV64D) are emitted for `f64`; integer multiply/divide use
  RV64I software helpers and no RV64M/A/C instructions are emitted by the
  direct backend;
- `str` literals, `str_len`, `str_get` (bounds trap `R0001`), string
  equality/ordering, `str_concat` / `+` concatenation, and `print`/`eprint`;
- fixed-size arrays (`array.new/get/set`), structs
  (`struct.new`, `struct.get`, `struct.set`), enums/match (`enum.new`,
  `enum.tag`, `enum.payload`, packed and unpacked representations), `Box`
  heap cells (`box.new`, `box.get`, `box.set`, `box.free`),
  raw pointers and local/global/field/array addresses (`laddr.local`,
  `laddr.global`, `lfield.addr`, `larray.addr`, `ptr.load`, `ptr.store`, null
  trap `R0005`),
  borrowed views (`view.new/get/set/target/index.*` with dangling-view
  `R0007` and read-only-view `R0008` traps), and nested aggregate values using
  the IR native heap-cell layout;
- extern `"C"` calls with scalar/`bool`/`str`/`f64` parameters and returns
  (LP64 integer/float register and stack argument mapping, C `LangStr`
  two-word by-value convention, descriptor allocation for returned strings);
  extern calls whose parameters or return are arrays/structs/enums are
  rejected fail-closed with `E0000` because C aggregate ABI marshalling is
  not implemented in this backend;
- control flow (`label`, `jmp`, conditional branches, `dup`, `pop`), user
  function calls and extern calls with arbitrary argument counts (first eight
  integer arguments in `a0..a7`, further arguments on the 16-byte-aligned
  outgoing stack), recursion, and tail calls;
- casts between `bool`/integer types (including narrow `i8/u8/i16/u16`
  target kinds and the `unchecked` truncating-cast flag), checked narrowing
  traps with `R0002`;
- print builtins (`print_str`, `print_i32`, `print_i64`, `print_u32`,
  `print_u64`, `print_bool`, `print_nl`, `eprint_str`, `eprint_nl`), `assert`
  (exit 1), runtime contract checks (`R0004`), and `os_exit`;
- raw Linux RISC-V syscalls: `write` (number 64), `exit_group` (number 94),
  and `mmap` (number 222) for the inline bump allocator, 16-byte aligned
  stack at process entry, and `_start` calling `__lang_rt_init`, the global
  initializer (if present), and `main`.

Explicitly rejected fail-closed with `E0000` (no silent fallback or
best-effort output): closures/captures and methods as values
(frontend-rejected), extern aggregate ABI shapes, and all other OS builtins
except `os_exit` (for example `os_cwd`, file/process/network builtins; use a
frontend/runtime path that supports them). Struct/array/enum/Box/view/pointer
operations and `f64` are no longer rejected.

## Shared runtime mode and linker integration

`lang build --backend=riscv64 --runtime=shared` (or `--link-runtime`) emits a
shared-ABI object and links it through the built-in RISC-V ELF linker with
`src/runtime/librt_riscv64.S` (ABI v6, 220 exported `lang_rt_*` symbols) plus
a fixed-name RISC-V adapter object for the descriptor-to-`LangStr`
`__lang_rt_str_concat` shim. In shared mode:

- print/alloc/free/assert/bounds/trap/checked signed arithmetic/division/
  string length calls resolve to `lang_rt_*`; the adapter provides
  `__lang_rt_str_concat`; `__lang_rt_init` and memory-only
  `__lang_rt_str_eq`/`__lang_rt_str_cmp` remain local object helpers;
- inline allocator/print/string-concat helper definitions are omitted so the
  final executable defines no duplicate helpers and exports the full runtime
  symbol surface;
- internal software multiply/divide helpers use `lang_rv_*` names instead of
  `__lang_rt_*`;
- trap messages, exit codes, stdout/stderr, and deterministic byte output
  match inline mode; `--min-size` (section GC/ICF) is supported;
- the runtime source is assembled with `clang --target=riscv64-linux-gnu
  -march=rv64ima -mabi=lp64` (or `riscv64-linux-gnu-as`) and linked by the
  built-in RISC-V static linker, so no external RISC-V `ld`/`lld` is needed.

`src/runtime/librt_riscv64.S` uses raw Linux RISC-V syscalls, `rv64ima`
baseline atomics, `tp`-based thread control blocks, and implements the ABI v6
runtime surface (checked arithmetic/strings/allocator/frames/atomics/futexes,
threads/mutexes/rwlocks/condvars/once/channels/tasks/timers, and OS helpers).
`tests/runtime/test_librt_riscv64.py` checks exact 220-symbol parity, no
undefined symbols, and executes a freestanding C selftest plus trap modes
under QEMU; `tests/runtime/test_shared_runtime.py` checks inline/shared
output parity, ABI probe calls, determinism, `--min-size`, and trap parity.

## Value model and frame layout

Every local, global, argument, and operand-stack slot is one 64-bit word.
`i32` values are canonical sign-extended 32-bit values, `u32`/`u16`/`u8`
values are zero-extended, `bool` is `0`/`1`, `f64` values are raw IEEE-754
double bit patterns, `str` is a pointer to a 16-byte `{data,len}` descriptor,
and aggregate values are pointers to heap cells allocated through
`__lang_rt_alloc` / `lang_rt_alloc`. `s0` is the frame pointer (preserved),
`ra` is saved at `8(sp)`, `sp` is 16-byte aligned at every call, and operand
stack slots live below the saved frame. Temporary registers are caller-saved
`t0..t6` plus `a0..a7`; no callee-saved register other than `s0` is touched.
Tail calls reload the saved return address before tearing down the frame.

## Output forms

- `--emit=asm`: deterministic GAS-style RV64I/RV64D listing with `.text`,
  `.rodata`, `.bss`, and `.note.GNU-stack` (readable/auditable; no external
  assembler is needed to build).
- `--emit=obj`: deterministic ELF64 `ET_REL` `EM_RISCV` object with
  `.text`, `.rodata`, `.data`, `.bss`, `.rela.text`, `.symtab`, `.strtab`,
  `.shstrtab`, and `.note.GNU-stack`, plus non-alloc DWARF v4 `.debug_line`,
  `.debug_info`, `.debug_abbrev`, `.debug_str`, `.eh_frame` and their
  `.rela.debug_line`/`.rela.debug_info`/`.rela.eh_frame` relocation sections.
  Symbol fixups become `R_RISCV_JAL`, `R_RISCV_HI20`, and `R_RISCV_LO12_I`
  relocations; debug address/reference fixups use `R_RISCV_64` and
  `R_RISCV_32`. Undefined extern/global references are emitted as global
  undefined symbols. These objects link through the built-in RISC-V ELF
  linker (`lang link --target=riscv64...`), including relocatable
  round-trips and PIE/shared outputs for compatible PIC/relocatable inputs.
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
int direct_riscv64_emit_object_runtime(const LangIrModule *mod,
                                       int include_startup,
                                       int shared_runtime,
                                       uint8_t **out_buf, size_t *out_len,
                                       LangIrIssueList *issues);
int direct_riscv64_emit_executable(const LangIrModule *mod, uint8_t **out_buf,
                                   size_t *out_len, LangIrIssueList *issues);
int direct_riscv64_analyze_module(const LangIrModule *mod,
                                  LangIrIssueList *issues);
void direct_riscv64_free(uint8_t *buf);
```

Build wrappers in `src/build/build.h`: `lang_emit_riscv64_{asm,obj,elf}_file_opts_path`
and `lang_build_riscv64_file_runtime`.

`--target=riscv64` and `--target=riscv64-linux-gnu` are accepted for
`lang build` (selecting this direct backend) and for `lang link` (enforcing
`EM_RISCV` inputs and selecting the built-in RISC-V linker). Matching
`--target=riscv64...` may be combined with `--backend=riscv64`; mismatched
targets fail loudly with exit 2. `--emit=pie` and `--emit=shared` remain
rejected for the direct `--backend=riscv64` encoder itself, while
`--runtime=shared` is supported and the built-in linker supports RISC-V
static ET_EXEC/static PIE/shared/dynamic/relocatable output for compatible
objects (see `docs/link-pipeline.md`). Linking extra
object/archive inputs with `--backend=riscv64` uses the built-in linker;
multiple inline-mode direct objects each define their own runtime helpers and
therefore report duplicate definitions if linked together (use shared-mode
objects or a single object). `--emit=ir`/`--emit=ir-json` remain available
as backend-independent IR inspection modes.

`lang build --backend=llvm --target=riscv64[‑linux-gnu]` supports
`--emit=obj|asm|ir` via clang with `--target=riscv64-linux-gnu -march=rv64i
-mabi=lp64` (RV64I without compressed instructions, so it produces no RVC
relocations). LLVM executable/shared output remains fail-closed because the
RISC-V runtime assembly uses non-PIC absolute data relocations and there is
no dynamic-loader execution receipt; use the direct backend with
`--runtime=shared` for freestanding RISC-V executables.

## Verification and testing

`tests/backend/test_riscv64_direct.py` builds a strict-warning C harness,
checks object/executable ELF headers, program headers, sections, symbols,
relocations, `readelf`, and `llvm-objdump` when available, validates the
DWARF line/info/abbrev/str/eh_frame sections, CFI records, `.eh_frame_hdr`
search table, and `.rela.debug_*` RISC-V relocation metadata with Python
and `readelf --debug-dump=...`, checks determinism and E0000 rejection
diagnostics, and executes emitted ELF64 images on an independent Python
RV64I+RV64D ELF loader/emulator (syscalls `write`/`exit_group`/`mmap`,
segments, stack, registers, RV64I integer/control/load/store, and scalar
double FP instructions). It compares stdout/exit/stderr to expected results
and to `lang run` on 23 programs at `-O0` and `-O1` (including hello,
recursion, loops, globals, strings, string formatting, scalar arithmetic,
casts, contracts, asserts, overflow/divide/cast/shift traps, arrays,
structs, enums/match, Box cells, borrowed views, raw pointers, string
concatenation, >8 arguments, and `f64` arithmetic/casts/aggregates), and
checks matching `--target=riscv64`/`riscv64-linux-gnu` build selection.
`tests/build/test_riscv64_link.py` covers the built-in linker: handcrafted
relocations for static ET_EXEC/PIE/shared/relocatable output, emulator
execution, determinism, machine-mismatch and unsupported/overflow relocation
diagnostics, direct object linking (including a linked aggregate/f64/Box/
view program executed on the emulator and QEMU), merged/relocated DWARF and
`.eh_frame_hdr`, relocatable debug round-trips, fail-closed RISC-V debug
relocations, RISC-V TLS Variant I multi-object local-exec/initial-exec/
general-dynamic static+PIE execution, relocatable TLS round-trips, shared
TLS dynamic tables, TLSDESC/shared-LE/non-TLS/malformed negative diagnostics,
and LLVM RISC-V object/assembly target selection.
`tests/runtime/test_librt_riscv64.py` checks the 220-symbol RISC-V runtime
against `librt.h`, assembles it, links freestanding C selftests with the
built-in linker, and executes them under QEMU. `tests/runtime/
test_shared_runtime.py` checks direct RISC-V inline/shared parity, ABI probe
calls, determinism, `--min-size`, symbols, and traps. Run:

```sh
python3 tests/backend/test_riscv64_direct.py
python3 tests/build/test_riscv64_link.py
python3 tests/runtime/test_librt_riscv64.py
python3 tests/runtime/test_shared_runtime.py
make riscv64-test
```

## Known limitations (tracked in `task.md` BE-20/BE-21/BE-22/BE-24)

- The direct backend still rejects other OS/process/network builtins,
  closures/captures, methods as values, and extern aggregate ABI shapes
  (all fail closed with `E0000`). DWARF/CFI remains bounded as documented
  above (no `.debug_loc`, allocated unwind, or LBT1 metadata).
- Direct `--emit=pie|shared` PIC object emission is not implemented (the
  encoder emits absolute `HI20`/`LO12_I` data addresses); use objects from a
  PIC producer with the built-in linker for PIE/shared/dynamic outputs. The
  built-in linker supports RISC-V static ET_EXEC/PIE/shared/dynamic/
  relocatable output for the documented relocation subset, including TLS
  Variant I local-exec/initial-exec/general-dynamic/local-dynamic; `--lazy`
  binding and RISC-V TLSDESC relocations remain unsupported and fail closed
  explicitly. RISC-V shared/dynamic output is structurally validated by
  readelf/emulator tests but has no dynamic-loader execution receipt (no
  RISC-V dynamic loader is installed in this environment).
- `src/runtime/librt_riscv64.S` targets `rv64ima` (baseline integer,
  multiply/divide, and atomics for locks/atomics; scalar double FP for `f64`
  callers). It is validated by symbol/readelf checks and QEMU execution of
  freestanding C selftests, not by a full x86-64/AArch64-equivalent
  concurrency/race stress suite, and has no formal refinement proof.
- LLVM RISC-V executable/shared linking remains fail-closed; only
  object/assembly/IR emission is supported. No qemu-riscv64 receipt is
  required for the Python-emulator direct tests, but QEMU is exercised for
  the linked extended-feature and shared-runtime programs in this
  environment.
- No machine-checked refinement between the production C backend and the
  Lean RISC-V semantics/encoder (`RiscvEncode`/`RiscvDecode`/`RiscvSemantics`/
  `RiscvElf` remain separate).
