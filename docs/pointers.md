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
- Raw pointers are not implicitly `Send`/`Share`. Proof-gated opt-in for a
  wrapper type is `unchecked "reason" [requires cond] impl Send for Holder {}`
  (or `Share`, or a trait with a `Send`/`Share` supertrait); the reason is
  recorded by `lang audit`, `lang verify` records an `unchecked` obligation,
  and method bodies remain checked, so pointer dereference still needs a
  local `unchecked` block.
- Raw pointers are `Copy` handles in the ownership checker; dereferencing
  them is already gated behind `unchecked`. Dangling non-null raw pointers
  beyond null checks are not tracked by the safe-view lifetime tokens and
  still require future lifetime/ownership analysis (tracked in the plan
  checklist); safe borrowed views never use this unchecked path.

## Formal model

`proofs/lean/MemorySemantics.lean` and `MemorySafety.lean` model nullable raw
pointers (`null`, cell address + element offset, arithmetic that may produce a
dangling pointer) and prove explicit traps for null, dangling, freed and
out-of-bounds dereference (`ptrLoad_null_traps`, `ptrLoad_dangling_traps`,
`ptrLoad_freed_traps`, `ptrLoad_oob_traps`), plus
`ptrLoad_ok_valid` for successful loads. The model's heap has no address reuse,
no allocator failure, and no concurrency; it is an abstract trap-contract model,
not a refinement proof of the VM/native pointer implementations.

## Backend status

- IR represents `ptr[T]` as a 64-bit address and reuses existing
  `LIR_LADDR_*`/`LIR_PTR_LOAD`/`LIR_PTR_STORE` operations. Pointer arithmetic
  is an `LIR_ADD`/`LIR_SUB` marked with `a = 1`, `b = element IR type`, so
  x86-64/ARM64 scale by 8-byte slots while LLVM emits typed `getelementptr`.
- Direct x86-64, fast-dev, ARM64, and LLVM all emit a runtime null check that
  traps `R0005` on `LIR_PTR_LOAD`/`LIR_PTR_STORE`. Borrowed-view runtime
  checks (`R0007`/`R0008`) are independent and documented in
  `docs/views.md`; `Box` cells now carry a 16-byte liveness header so views
  into freed Boxes trap `R0007`.
- VM pointers hold a place reference plus element offset; dereference of a
  null base traps `R0005`.

## Tests

- `tests/conformance/ptr_pointer.lore`
- `tests/conformance/err_ptr_deref_unchecked.lore` (`E0207`)
- `tests/conformance/err_ptr_arith_unchecked.lore` (`E0207`)
- `tests/conformance/err_ptr_addr_unchecked.lore` (`E0207`)
- `tests/conformance/trap_ptr_null.lore` (`R0005`)
- `tests/differential/corpus/ptr_indirection.lore`
- `tests/ownership/valid_ptr.lore`
- `tests/vm/ptr_null.lore`
