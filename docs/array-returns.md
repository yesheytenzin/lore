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

Extern "C" fixed-size arrays

Fixed-size arrays are valid `extern "C"` aggregate parameters and returns.
The C ABI convention is a by-value `struct { T v[N]; }` wrapper: SysV AMD64
and AAPCS64 aggregate classification applies to the wrapper (integer
aggregates up to 16 bytes in registers, larger aggregates via stack/byval or
hidden return pointer), and the LLVM backend emits matching coerced extern
declarations/calls (`i64`/`i32`, `{ i64, i64 }`, `[2 x i64]`, etc.).
Unsized array views (`T[]`, `view [T]`) are not FFI-safe and are rejected
with `E0200`.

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
