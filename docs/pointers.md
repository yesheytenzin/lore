# Nullable Raw Pointers (`ptr[T]`)

`ptr[T]` is a nullable, copyable raw pointer type. It complements the
non-null borrowed views (`view T`) and owned `Box[T]` cells. Operations that
can touch raw memory are gated behind `unchecked` blocks with a reason string.

## Syntax and operations

```lore
ptr[i32] p = ptr_null[i32]();     // typed null pointer (0)
i32 x = 1;
unchecked "raw pointer" {
  p = &x;                         // &place coerced to ptr[T]
  *p = 41;                        // pointer store
  i32 v = *p;                     // pointer load
}
print_bool(p != ptr_null[i32]()); // pointer equality is safe
```

- `ptr[T]` accepts one non-void, non-view element type argument.
- `ptr_null[T]()` produces the null pointer for element type `T`.
- `&place` yields `ptr[T]` when the expected type is `ptr[T]` (taking a
  raw address requires `unchecked`, `E0207`).
- `*p` loads/stores through the pointer, including nested paths
  `(*p).field = v` and `(*p)[i] = v`.
- Pointer arithmetic `p + n` / `p - n` scales by the element stride and
  requires `unchecked` (`E0207`).
- Pointer comparison `==`/`!=` is permitted outside `unchecked`; `ptr_null`
  compares equal to a null pointer.

## Checking and runtime traps

- `*p`, `&place` to `ptr[T]`, and raw pointer arithmetic outside `unchecked`
  are compile-time errors (`E0207`).
- Null pointer dereference traps at runtime with `R0005` in the VM and in all
  native backends (direct x86-64, fast-dev, ARM64, LLVM).
- Raw pointers are `Copy` handles in the ownership checker. Dangling
  non-null pointers beyond null checks require future lifetime/ownership
  analysis (see the plan checklist).

## Backend status

- IR represents `ptr[T]` as a 64-bit address and reuses existing
  `LIR_LADDR_*`/`LIR_PTR_LOAD`/`LIR_PTR_STORE` operations. Pointer arithmetic
  is an `LIR_ADD`/`LIR_SUB` marked with `a = 1`, `b = element IR type`, so
  x86-64/ARM64 scale by 8-byte slots while LLVM emits typed `getelementptr`.
- Direct x86-64, fast-dev, ARM64, and LLVM all emit a runtime null check that
  traps `R0005` on `LIR_PTR_LOAD`/`LIR_PTR_STORE`.
- VM pointers hold a place reference plus element offset; dereference of a
  null base traps `R0005`.

## Tests

- `tests/conformance/ptr_pointer.lore`
- `tests/conformance/err_ptr_deref_unchecked.lore` (`E0207`)
- `tests/conformance/err_ptr_arith_unchecked.lore` (`E0207`)
- `tests/conformance/trap_ptr_null.lore` (`R0005`)
- `tests/differential/corpus/ptr_indirection.lore`
- `tests/ownership/valid_ptr.lore`
- `tests/vm/ptr_null.lore`
