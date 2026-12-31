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

Diagnostics for unsupported cases (`E0200`):

- `extern "C"` function parameters/returns of fixed-array type (fixed arrays
  are not part of the C ABI);
- unsized array types (`T[]`) anywhere in a signature/declaration;
- arrays of `void`;
- `main` returning a non-integer/void type (array returns from `main` are
  rejected by existing `main` return checks).

## Recursive aggregate types (#23) — blocker

By-value recursive aggregate types are infinitely sized and cannot be assigned
a finite layout. The frontend checker now detects by-value recursion across
struct fields, enum payloads, nested arrays and generic substitution
(`struct Node { next: Node }`, mutual `A`/`B`, `struct B { a: Wrap[B] }`) and
reports `E0200` consistently before IR lowering, so `lang check`, VM and
native builds all agree.

Supporting legal recursive aggregates requires explicit indirection
(`Box[T]` or a raw pointer in `unchecked`). That is not feasible in the
current pipeline because:

1. there is no pointer/`Box[T]` type constructor or ownership/borrow semantics
   for indirection in the parser, AST, type checker or ownership checker;
2. the layout engine currently treats structs/enums as fixed 8-byte-slot
   blocks with pointer values representing aggregates (no boxed/inline
   distinction);
3. the IR has no pointer/allocate/load/store representation or ownership of
   heap indirection in `LangIrType`, VM values or the native DWARF/runtime
   models.

Until pointer/box types land, recursive aggregate definitions are rejected
with a clear `E0200` diagnostic naming the type and pointing at the blocker.
