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
* control flow (`if`/`while`/labels, `jmp`/`jz`/`jnz`, comparisons);
* functions and direct calls (AAPCS64 `x0..x7` plus stack-spilled args beyond
  8), recursion, functions as addresses (`FN_ADDR`);
* locals and globals;
* fixed-size arrays (`array_new/get/set` with `R0001` bounds traps) and
  structs (`struct_new/get/set`);
* string literals, concatenation, length, byte indexing, equality/ordering;
* runtime builtins: `print_str/i32/i64/u32/u64/bool/nl`, `eprint_str/nl`,
  `assert` (exit 1), contract traps, `str_len`, `str_concat`, with inline
  raw-syscall helpers (no libc/CRT);
* executable (freestanding ET_EXEC), relocatable object (ET_REL EM_AARCH64)
  and GAS assembly output; deterministic images.

## Unsupported (fail closed with structured `E0000` diagnostics)

* `f64` literals, arithmetic, comparisons, casts, parameters and returns;
* enums (`enum_new/tag/payload`);
* boxes (`box_new/get/set/free`);
* borrowed views and raw pointers (`laddr_*`, `ptr_load/store`, `view_*`);
* shared runtime mode (`--runtime=shared` or modules that require it);
* `--emit=pie`, DWARF debug sections and `.eh_frame`.

Unsupported instructions report the function and instruction index, e.g.
`fast arm64 backend: unsupported f64 literals (push_f64) [E0000]`.  They never
silently fall back to the direct AArch64 backend.

## Tests

`tests/backend/test_fast_arm64.py` builds focal programs with both
`--backend=fast --target=aarch64` and the direct `--backend=arm64` backend and
compares stdout/stderr/exit status under `qemu-aarch64-static` when available;
it also checks ELF headers, deterministic output, object/asm emission and
unsupported-op diagnostics.
