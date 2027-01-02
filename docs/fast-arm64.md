# Fast AArch64 backend slice

`lang build --backend=fast --target=aarch64 <input.lore>` selects a separate
fast-development lowering path for AArch64 (`src/backend/fast_arm64.{h,c}`).
It emits AArch64 machine code directly through the deterministic encoder/ELF
writer in `src/backend/arm64.{h,c}` and uses the existing build/emit pipeline
and `--emit=asm|obj|elf` plumbing.  It is not a wrapper around `arm64_direct`:
the lowering, frame layout and diagnostics live in `fast_arm64.c`.

## Supported core subset

Value model matches the other backends: one 64-bit word per stack slot/local/
global; canonical i32/u32/bool; strings as `{data,len}` descriptors; arrays
and structs as immutable heap blocks (copy-on-write via heap allocation).

Supported today:

* integer (`i32`/`i64`/`u32`/`u64`) and `bool` constants, arithmetic
  (`+ - * / %`, bitwise, shifts, neg, bitnot, `not`) with signed overflow,
  divide-by-zero and division-overflow traps (`R0002`/`R0003`, exit 101);
* integral/bool casts including checked narrowing range traps;
* `f64` literals (raw IEEE-754 bits in a 64-bit slot), hardware scalar FP
  arithmetic (`+ - * /`, unary `-`), ordered/unordered comparisons matching
  the VM (`NaN` is `!=` everything, including itself), `f64` globals, arrays
  and struct fields, `f64` parameters/returns (AAPCS64 `d0..d7` bank plus
  stack spill beyond 8), and casts between `f64` and integer/`bool` types
  including `f32` round-trip (`fcvt s,d`/`fcvt d,s`) and range traps
  (`NaN`, infinity, `< -2^63`, `>= 2^64` -> `R0002`);
* control flow (`if`/`while`/`for`, labels, `break`/`continue`, `jmp`/`jz`/
  `jnz`, comparisons), `defer`/`errdefer` lowering, and pattern matching over
  enum tags, payload bindings, nested payloads, literals and guards;
* functions and direct calls (AAPCS64 `x0..x7` and `d0..d7` plus stack-spilled
  args beyond 8 of either bank), recursion, functions as addresses (`FN_ADDR`);
* locals and globals, module init on startup;
* fixed-size arrays and nested arrays (`array_new/get/set` with `R0001` bounds
  traps; array copies/returns and array fields inside structs) and structs
  (`struct_new/get/set`), including nested struct/array combinations and
  structs in arrays/enums;
* enums (`enum_new/tag/payload`) in the declaration layout (heap block
  `[tag, payload...]`) and all compact layouts chosen by `--layout=compact`:
  bool-packed (`PACK_BOOL`), 32-bit word-packed (`PACK_WORD32`) and bit-field
  multi-payload (`PACK_FIELDS`); `--min-size` composes with compact layout;
* `Box` cells (`box_new/get/set/free`; `box_free` is a no-op under the
  freestanding bump allocator, and forwards to `lang_rt_free` in shared mode);
* borrowed views and raw pointers (`laddr_local/global`, `lfield_addr`,
  `larray_addr`, `ptr_load/store`, `view_new/get/set/target`,
  `view_index_addr/get/set`) with `R0001` view bounds and `R0005` null
  dereference traps;
* string literals, concatenation, length, byte indexing, equality/ordering,
  interpolation;
* runtime builtins: `print_str/i32/i64/u32/u64/bool/nl`, `eprint_str/nl`,
  `assert` (exit 1), contract traps (`R0004`), `str_len`, `str_concat`,
  with inline raw-syscall helpers (no libc/CRT);
* shared runtime mode (`--runtime=shared` or modules that require it): object
  emission routes alloc/print/assert/bounds/trap/string helpers through the
  shared librt ABI and links with the same runtime as the direct AArch64
  backend;
* executable (freestanding ET_EXEC), relocatable object (ET_REL EM_AARCH64),
  static PIE (`--emit=pie`, ET_DYN) and GAS assembly output; deterministic
  images;
* DWARF v4 metadata and unwind information for standalone executables and
  objects: `.debug_line` (source rows for lowered instructions),
  `.debug_info`/`.debug_abbrev`/`.debug_str` (compile unit, full aggregate/
  array/enum/pointer type DIEs, subprogram DIEs with function ranges,
  declaration lines, return types, formal parameters, locals with CFA-relative
  locations and nested range-aware lexical blocks) and `.eh_frame` (AArch64
  CIE/FDE records with prologue frame-size CFI), plus `.eh_frame_hdr` in
  executable images; objects emit `.rela.debug_line`/`.rela.debug_info`/
  `.rela.eh_frame`;
* automatic runtime trap backtraces and shadow frames matching the direct
  AArch64 backend: trapping modules emit per-function frame descriptors and
  push/pop active frames across calls (inline helpers in standalone builds,
  `lang_rt_frame_push`/`pop` in shared mode).  Traps print the structured
  `Rxxxx` message followed by innermost-first symbolized
  `  at function (file:line:col)` frames from the emitted metadata; a
  global `__lang_bt_meta` (`LBT1`) table with relocated function ranges and
  CFI is emitted for runtime raw-backtrace symbolization (standalone/shared
  links).  Automatic trap backtraces use the same frame path in standalone,
  shared-runtime and `--emit=pie` images.

## Opcode coverage

Every `LangIrOp` and `LangIrBuiltin` in `src/ir/ir.h` has an explicit lowering
case, the same set as the direct AArch64 backend; the test suite compares the
enums with the `switch` cases, so a new op without a lowering fails the test.
The remaining `unsupported` paths are defensive:

* `~` on `f64` is invalid, not unimplemented.  Sema rejects it, and the IR
  verifier and the backend's stack analysis both require an integer type;
* an unknown opcode or builtin reports an `E0000` issue with the function and
  instruction index, and never falls back to the direct AArch64 backend.

In shared mode, cast, contract, null and out-of-memory traps pass
NUL-terminated bare messages to `lang_rt_trap`/`lang_rt_fatal`, which add the
runtime error `"lang: runtime error [Rxxxx]: "` prefix.  `R0001`-`R0005` therefore print the
same first line in standalone, shared-runtime and `--emit=pie` images.

## Remaining gaps

* Object debug/unwind sections now carry `.rela.debug_line`/
  `.rela.debug_info`/`.rela.eh_frame`, and the built-in linker merges and
  relocates them into linked executable, static PIE, shared, dynamic and
  dynamic-PIE outputs; all non-relocatable linked outputs and standalone
  executables emit `.eh_frame_hdr` with final relocated addresses.
  Relocatable link output preserves non-alloc debug/unwind sections and
  relocations while omitting `.eh_frame_hdr`. The linker fails closed on
  unsupported/unresolved debug relocations. Remaining limit: `.debug_loc`
  is not emitted for fast ARM64 (variables describe their CFA-relative frame
  slots for the whole lexical block; caller-saved spills do not occur because
  fast ARM64 has no caller-saved local pins). `__lang_bt_meta` (ordinary
  `.data` with `R_AARCH64_ABS64`/`R_AARCH64_PREL32`-family relocations)
  carries function ranges, names, declaration lines and full CFI
  (`LBT1` flags=0, saved x29/x30 rules) into all linked modes.

## Tests

`tests/backend/test_fast_arm64.py` builds focal programs with both
`--backend=fast --target=aarch64` and the direct `--backend=arm64` backend and
compares stdout/stderr/exit status under `qemu-aarch64-static` when available;
it also checks ELF headers, deterministic output, object/asm emission,
hardware-FP-only `f64` lowering, debug/unwind section presence (including
type/parameter/local DIE and `.rela.debug_*` coverage in
`tests/backend/test_dwarf_info.py`), compact-layout
parity (`--layout=compact`, `--min-size`), trap backtrace parity
(standalone/shared/PIE) and shared-runtime/PIE execution.  It also checks
opcode coverage, `R0001`-`R0005` message lines and `__lang_bt_meta` contents in
all three link modes, and rejection of `~` on `f64`.

Fixtures: `tests/backend/fast_arm64_core.lore` (core integer/bool/str/array/
struct subset), `tests/backend/fast_arm64_ext.lore` (`f64`, enums, `Box`,
views and raw pointers) and `tests/backend/fast_arm64_more.lore` (nested
fixed-size aggregates, control flow, pattern matching, strings/casts/builtins
and all compact enum encodings), `tests/backend/fast_arm64_bt.lore` (nested
trap shadow-frame backtrace), `tests/backend/fast_arm64_ops.lore` (integer
operators at every width and global initializers), plus the shared VM/conformance programs
(`tests/vm/box_recursive.lore`, `tests/vm/generic_traits.lore`,
`tests/vm/ptr_null.lore`, `tests/conformance/views.lore`,
`tests/conformance/ptr_pointer.lore`,
`tests/conformance/array_returns.lore`,
`tests/conformance/payload_patterns.lore`,
`tests/conformance/string_patterns.lore`,
`tests/conformance/string_interpolation.lore`,
`tests/conformance/defer_labeled.lore`,
`tests/conformance/cast_checked_ok.lore`,
`tests/conformance/string_format_specs.lore`,
`tests/conformance/byte_strings.lore`,
`tests/conformance/char_literals.lore`,
`tests/conformance/compound_assignment.lore`,
`tests/conformance/slice_coercion.lore`,
`tests/conformance/views_nested_slice.lore`,
`tests/conformance/generics.lore`,
`tests/conformance/impl_trait.lore`,
`tests/conformance/traits_impls.lore`,
`tests/conformance/trap_cast_narrow.lore`,
`tests/conformance/trap_ptr_null.lore`,
`tests/conformance/trap_contract_requires.lore`).
