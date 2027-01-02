# C FFI: `@repr(c)`, Layouts, and C Headers

Lore interoperates with C through `extern "C"` declarations (calls require
`unchecked "reason"`), fixed-size arrays, and explicit `@repr(c)` types
(`spec/ffi.md` §11.1–§11.6).

## `@repr(c)` types

```lore
@repr(c)
struct Point { x: i32, y: i64, flag: bool }

@repr(c, u32)
enum Color { Red, Green, Blue }

@repr(c)
struct Node { next: ptr[Node], value: i32 }

extern "C" fn c_point(p: Point) -> Point;
extern "C" fn c_color(c: Color) -> Color;
```

- `@repr(c)` on a struct preserves field order and uses natural C alignment
  and padding even when building with `--layout=compact`.
- `@repr(c)` on an enum requires an explicit `i32` or `u32` tag type:
  `@repr(c, u32)`. The tag values are the declaration-order variant indices.
- Allowed fields/payloads are `bool`, `i32`, `u32`, `i64`, `u64`, `isize`,
  `usize`, `f64`, raw `ptr[T]` (recursive pointer fields are allowed),
  positive fixed-size arrays, and other `@repr(c)` structs/enums.
- Rejected with `E0200`: generic or zero-sized `@repr(c)` declarations,
  missing/unsupported enum tags, `str`, views, `Box`, concurrency handles,
  narrow primitives (`i8`/`i16`/`u8`/`u16`/`f32`, which have no distinct
  native ABI representation), and non-`@repr(c)` nested aggregates.

## Deterministic C headers

`lang build --emit=c-header file.lore [-o file.h]` emits a stable C header
for the checked module:

- include guard and `<stdbool.h>`/`<stddef.h>`/`<stdint.h>` includes;
- `LangStr` (`struct { const uint8_t *data; uint64_t len; }`) matching the
  existing `str` ABI;
- typedefs and definitions for `@repr(c)` aggregates and aggregates
  referenced by `extern "C"` signatures, with declaration-order fields;
- wrapper structs for fixed-size array parameters/returns
  (`struct LangArray_i32_2 { int32_t v[2]; }`);
- `extern "C"` prototypes (with C++ linkage guard).

Output is byte-identical across runs and working directories; no paths,
timestamps, or host data are embedded. `tests/backend/test_ffi_c.py` compiles
a C harness against the generated header with `_Static_assert` layout checks
and round-trips values through both direct x86-64 and LLVM builds.

## Remaining FFI scope

C callbacks/function pointers, variadic C functions (`...`), audited
ownership helper APIs (`move`/`into_c`/`from_c`/`borrow_c` wrappers), Lang
`pub extern "C" fn` exports callable from C, a true C `union` payload
representation for `@repr(c)` enums, and cross-target (AArch64) C layout
tests remain tracked in `spec/ffi.md` and `task.md`.
