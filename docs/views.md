# Borrowed Views and Slice Views

Non-null borrowed views are the safe reference primitive. They borrow an
existing place (never allocate, never carry `null`) and are checked by the
ownership/origin checker before execution.

## Syntax and operations

```lore
i32 x = 1;
view i32 v = &x;          // shared borrow
i32 a = *v;               // deref read
view mut i32 m = &mut x;
*m = a + 4;               // deref write (requires view mut)

struct P { x: i32, y: i32 }
P p = P(1, 2);
view mut i32 px = &mut p.x;  // field lvalue
*px = 40;
view P vp = &p;
print_i32((*vp).x + (*vp).y);

i32[3] arr = [5, 6, 7];
view [i32] xs = &arr;        // slice view over the whole array
print_i32(xs[0]);            // bounds-checked index
view i32 e = &arr[1];        // element reference
```

- `&place` / `&mut place` accept identifiers, field paths, index paths,
  dereferences and views (reborrow). Borrowing a temporary value is rejected
  (`E0305`).
- `view T` / `view mut T` are non-`Copy` handles carrying an origin; the
  ownership checker tracks last-use liveness and rejects conflicting
  mutation/borrows (`E0302`) and escapes of a local or temporary origin
  (`E0305`).
- `view [T]` / `view mut [T]` are unsized slice views; `T[]` (unsized, no
  `view`) is accepted as a synonym for the read-only slice `view [T]`. A
  sized view of an array (`&arr`, type `view [T; N]`) coerces to `view [T]` /
  `T[]`. Indexing checks bounds at runtime (`R0001`).
- Implicit view coercion at initializer, assignment, argument and return
  sites (sema `sema_type_coercible`): `view mut T` -> `view T`,
  `view mut [T]` -> `view [T]`, and sized view -> unsized slice. The reverse
  directions are rejected with `E0200` and the diagnostic now prints the
  mutability (`view mut [i32]` vs `view [i32]`). All coercions are no-ops in
  IR/VM/native code because every view lowers to one opaque `i64` handle.
- Rebinding a view-typed local (`s = &other`) replaces the handle without
  going through the viewed value; the ownership checker still enforces the
  loan rules (the previous origin stays borrowed until the handle is
  overwritten, and moving a `view mut` handle into a `view` binding
  transfers it).
- Views may be passed as parameters and returned when their origin is a
  parameter/global that outlives the return; returning a view of a local is
  rejected (`E0305`).

## Execution and backend status

- VM: fully executes `&`, `&mut`, deref reads/writes, field/index lvalues
  through views, view parameters/returns, and slice indexing with bounds
  checks. Invalid/dangling handles report `E0305`; mutation through a read
  view reports `E0302` at runtime as a second line of defense.
- IR/native: borrowed views and slice views lower through opaque non-null
  runtime descriptors (`[target, len, mut]` handles) on direct x86-64,
  fast-dev, ARM64, and LLVM. Lvalue addressing, field/index paths, view
  parameters/returns and mutable slice element writes are supported; slice
  indexing performs the same `R0001` bounds trap as VM execution. Sema and
  ownership continue to enforce compile-time `E0302`/`E0305` rejection.
  Runtime dangling-handle validation and the read-only runtime defense are
  not replicated natively because ownership rejects those programs earlier.
- Raw pointers (`ptr[T]`, nullable pointers, pointer arithmetic) are now
  implemented with `unchecked` gating; see `docs/pointers.md`.
- Native optimizer passes skip modules containing view/address operations
  for now (conservative aliasing).

## Tests

- `tests/conformance/views.lore` (VM execution across scalar, field, slice,
  parameter and return views)
- `tests/conformance/slice_coercion.lore` (mut->read weakening, sized->unsized
  slice widening, `T[]` parameters, handle rebinding)
- `tests/conformance/err_view_widen_mut.lore` (`E0200` for read view -> mut)
- `tests/ownership/valid_view_slice_coercion.lore`
- `tests/conformance/err_view_read_mutate.lore` (`E0302`)
- `tests/conformance/err_view_slice_local_escape.lore` (`E0305`)
- `tests/conformance/err_view_temporary.lore` (`E0305`)
- `tests/ownership/valid_move_borrow_view.lore`,
  `tests/ownership/err_borrow_mutation.lore`,
  `tests/ownership/err_view_escape.lore`
- `tests/unit/test_vm.c` (`views_references_slices`)
