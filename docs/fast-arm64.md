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
* control flow (`if`/`while`/labels, `jmp`/`jz`/`jnz`, comparisons);
* functions and direct calls (AAPCS64 `x0..x7` plus stack-spilled args beyond
  8), recursion, functions as addresses (`FN_ADDR`);
* locals and globals;
* fixed-size arrays (`array_new/get/set` with `R0001` bounds traps) and
  structs (`struct_new/get/set`);
* enums (`enum_new/tag/payload`) in both the declaration layout (heap block
  `[tag, payload...]`) and the compact layout chosen by the size pass
  (bool-packed and 32-bit word-packed single payloads);
* `Box` cells (`box_new/get/set/free`; `box_free` is a no-op under the
  freestanding bump allocator, as on the non-shared direct backend);
* borrowed views and raw pointers (`laddr_local/global`, `lfield_addr`,
  `larray_addr`, `ptr_load/store`, `view_new/get/set/target`,
  `view_index_addr/get/set`) with `R0001` view bounds and `R0005` null
  dereference traps;
* string literals, concatenation, length, byte indexing, equality/ordering;
* runtime builtins: `print_str/i32/i64/u32/u64/bool/nl`, `eprint_str/nl`,
  `assert` (exit 1), contract traps, `str_len`, `str_concat`, with inline
  raw-syscall helpers (no libc/CRT);
* executable (freestanding ET_EXEC), relocatable object (ET_REL EM_AARCH64)
  and GAS assembly output; deterministic images.

## Unsupported (fail closed with structured `E0000` diagnostics)

* shared runtime mode (`--runtime=shared` or modules that require it);
* `--emit=pie`, DWARF debug sections (`.debug_line`/`.debug_info`/
  `.debug_abbrev`/`.debug_str`) and `.eh_frame`/`.eh_frame_hdr`;
* runtime error backtraces/shadow frames (the fast slice emits no unwind
  metadata, so traps print the structured `Rxxxx` message without a
  symbolized frame list).

Unsupported instructions report the function and instruction index, e.g.
`fast arm64 backend: shared runtime mode is not implemented yet [E0000]`
for the shared-runtime path and `fast arm64 backend: unsupported opcode N (opcode N)
[E0000]` for any instruction the fast slice does not lower.  They never
silently fall back to the direct AArch64 backend.

## Tests

`tests/backend/test_fast_arm64.py` builds focal programs with both
`--backend=fast --target=aarch64` and the direct `--backend=arm64` backend and
compares stdout/stderr/exit status under `qemu-aarch64-static` when available;
it also checks ELF headers, deterministic output, object/asm emission,
hardware-FP-only `f64` lowering and the diagnostics for the still-unsupported
options (`--runtime=shared`, `--emit=pie`).

Fixtures: `tests/backend/fast_arm64_core.lore` (core integer/bool/str/array/
struct subset) and `tests/backend/fast_arm64_ext.lore` (`f64`, enums, `Box`,
views and raw pointers), plus the shared VM/conformance programs
(`tests/vm/box_recursive.lore`, `tests/vm/generic_traits.lore`,
`tests/vm/ptr_null.lore`, `tests/conformance/views.lore`,
`tests/conformance/ptr_pointer.lore`).
