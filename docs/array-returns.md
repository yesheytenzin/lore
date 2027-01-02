# Array Return Types and Recursive Aggregate Status

## Fixed-size array values (#24)

Fixed-size arrays `T[N]` are first-class values across the VM, IR, direct
x86-64, ARM64 (`--backend=arm64`), fast-dev (`--backend=fast`) and LLVM.
Functions may return `T[N]` directly, including arrays of structs, strings,
enums, nested arrays, generic instantiations, and arrays returned through
`if`/`match`/loops/defer paths.

Semantics and representation:

- **VM:** arrays are copied by value on assignment/declaration, parameter
  passing, return and container insertion; mutation writes into the owned copy.
- **Native (direct/ARM64/fast/LLVM):** array values use value semantics.
  Direct/ARM64/fast pass a pointer to an immutable heap block (`8 * len`
  bytes of 8-byte slots) and `array.set` allocates a fresh block with the
  update, so aliases never observe mutation. LLVM represents arrays as
  aggregate `{ [N x T] }` values. Array returns therefore need no special
  calling convention on direct/ARM64/fast (pointer return in `rax`/`x0`) and
  use ordinary aggregate return by value in LLVM.
- **IR:** `LIR_T_ARRAY` is a first-class type with `array.new/get/set`; array
  return types are lowered and verified like any other type. Array type table
  entries are zero-initialized when interned (fields/name/variants).

Array locals, parameters, copies, indexing, assignment and nested lvalues
(`m[i][j] = v`, `s.arr[i] = v`, `arr[i].field = v`, `m[i][j] += v`) lower
through a generalized lvalue path: the RHS is evaluated first, then index
expressions are evaluated once in root-to-leaf order and stored in compiler
temporaries, and the value is written back bottom-up through functional
`array.set`/`struct.set` updates. This matches VM side-effect order and avoids
re-evaluating index expressions during nested update write-back.

Extern "C" fixed-size arrays and aggregates

Fixed-size arrays, structs, and `str` values are valid `extern "C"` aggregate
parameters and returns across all five native backends (direct x86-64,
fast-dev, direct ARM64, fast ARM64, and LLVM), sharing one C ABI classifier in
`src/backend/ext_abi.h`:

- **Layout:** a fixed-size array `T[N]` uses the by-value `struct { T v[N]; }`
  C layout (nested zero-length arrays contribute zero bytes with element
  alignment; standalone zero-length arrays and empty structs use a 1-byte
  placeholder matching LLVM `{ i8 }`); structs use natural C field
  alignment/padding; `str` uses the two-word fat-pointer struct
  `struct { const uint8_t *data; uint64_t len; }` (16 bytes, 8-byte aligned);
  packed enums use a 64-bit integer word and unpacked enums match LLVM's
  `{ i32 tag, {variant0...}, {variant1...}, ... }` layout. Supported leaf
  types are `bool`, `i32`, `u32`, `i64`, `u64`, `f64`, `str`, and enums
  (with dynamically grown leaf/node tables and nesting up to
  `EXT_ABI_MAX_DEPTH = 64`).
- **SysV AMD64 (x86-64 — direct, fast, LLVM):**
  - Aggregates `<= 16` bytes are split into 1 or 2 eightbytes, each classified
    as `INTEGER` or `SSE` (`f64`) using SysV eightbyte merge rules, and
    passed/returned in GPRs (`rdi..r9` / `rax, rdx`) and SSE registers
    (`xmm0..xmm7` / `xmm0, xmm1`). If insufficient registers remain for all
    eightbytes of an aggregate, the entire aggregate spills to the stack
    without consuming partial registers.
  - Aggregates `> 16` bytes use `MEMORY` class: passed on the stack (`byval`
    in LLVM) and returned via a hidden caller-allocated `sret` pointer in
    `rdi`.
- **AAPCS64 (AArch64 — direct ARM64, fast ARM64, LLVM):**
  - Homogeneous Floating-point Aggregates (HFAs) of 1..4 `f64` leaves with no
    padding (including `f64[3]` / `f64[4]` at 24/32 bytes) are passed in
    `d0..d7` (spilling all subsequent FP/HFA arguments once exhausted) and
    returned in `d0..d[N-1]`.
  - Non-HFA composites `<= 16` bytes (including mixed `f64`/integer structs
    and `str`) are passed in 1 or 2 GPRs (`x0..x7`, spilling all subsequent
    GPR arguments once exhausted) and returned in `x0` / `x0..x1`.
  - Non-HFA composites `> 16` bytes (including `f64[5]` and large structs/
    arrays) are copied into caller-allocated stack memory and passed by
    pointer in a GPR (or on the stack if `x0..x7` are exhausted), and
    returned via the indirect result pointer in `x8`.
- **Internal semantics unchanged:** internal Lang function calls and array/
  struct/string value semantics remain heap-cell pointers on the raw backends
  and aggregate values on LLVM; marshalling happens only at `extern "C"` call
  boundaries.
- **Unsupported shapes:** unsized array views (`T[]`, `view [T]`) and `void`
  arrays are rejected in sema (`E0200`). Aggregates exceeding
  `EXT_ABI_MAX_DEPTH` (64) or containing non-ABI leaves (e.g. `void`) are
  rejected on the raw backends with an explicit unsupported-ABI diagnostic
  rather than being mis-marshalled.

Recursive aggregate types through `Box[T]`

By-value recursive aggregate types are infinitely sized and rejected with
`E0200` across VM and native backends (`struct Node { next: Node }`,
mutual cycles, generic substitution cycles). Recursive aggregates through
`Box[T]` are supported across sema/ownership/IR/VM/direct/ARM64/fast/LLVM
because the box handle has a fixed pointer-sized representation; direct or
mutual recursion without indirection remains an error.

Diagnostics for unsupported cases (`E0200`):

- unsized array types in extern signatures (`T[]`/`view [T]`) and owning
  unsized array values;
- arrays of `void`;
- by-value recursive aggregates without `Box[T]`/pointer indirection;
- `main` returning a non-integer/void type (array returns from `main` are
  rejected by existing `main` return checks).
- VM execution of `extern "C"` calls is not supported (clear `E0200`
  diagnostic; native/LLVM backends execute them).
