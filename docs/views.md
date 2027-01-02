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
  parameter/global that outlives the return; returning a view of a local or
  a by-value parameter is rejected (`E0305`). Borrowing `*box` borrows the
  owning `Box` binding, so moving or freeing the Box while the view is live
  is rejected (`E0302`). View types cannot yet be stored in struct fields,
  enum payloads, or arrays of aggregates; such declarations are rejected
  loudly with `E0200` (no dangling aggregate views).

## Execution and backend status

- VM: fully executes `&`, `&mut`, deref reads/writes, field/index lvalues
  through views, view parameters/returns, and slice indexing with bounds
  checks. Runtime defenses report registered traps: `R0007`
  (`dangling_view`) for an invalid handle, a view whose owning frame or
  binding is dead, or a view into a freed `Box`; `R0008`
  (`read_only_view`) for writes or mutable reborrows through a read-only
  view.
- IR/native: borrowed views and slice views lower through 32-byte opaque
  non-null descriptors `[target, len, flags, owner]` on direct x86-64,
  fast-dev, ARM64, and LLVM. `flags` carries mutability and the owner kind
  (static, local frame token, or `Box` heap cell); locals use a per-function
  liveness token initialized at entry and cleared before every return, and
  `Box` cells carry a 16-byte header with a live magic word cleared on free.
  Every view read/write/address/index operation validates the descriptor,
  owner token/lifetime, and mutability, and slice indexing performs the same
  `R0001` bounds trap as VM execution; writes require mutable descriptors and
  otherwise trap `R0008`, and dead/freed/invalid views trap `R0007` across
  direct x86-64, fast-dev, direct/fast ARM64, and LLVM.
- Sema and ownership continue to enforce compile-time `E0302`/`E0305`
  rejection and reject view storage in aggregate fields with `E0200`.
  The runtime checks are a second line of defense for IR/unsafe paths and
  for programs built through APIs that bypass ownership.
- Raw pointers (`ptr[T]`, nullable pointers, pointer arithmetic) are
  implemented with `unchecked` gating; see `docs/pointers.md`.
- Native optimizer aliasing: functions containing address-taking, raw
  pointer, or view operations are kept unoptimized as a unit (no proof-check
  elision, scalar replacement, inlining, unrolling, or hoisting inside them),
  while alias-free functions in the same module still receive the normal
  optimizer passes. This avoids miscompiling aliased accesses without
  skipping whole modules.

## Formal model

`proofs/lean/MemorySemantics.lean` and `MemorySafety.lean` model borrowed views
as descriptors with an owner token (`frame` or `Box` cell), target address,
offset, length and read-only flag. They prove explicit traps for dead frame
tokens (`viewRead_dead_frame_traps`), freed box owners/targets
(`viewRead_freed_box_owner_traps`, `viewRead_freed_target_traps`), dangling
targets, read-only writes (`viewWrite_readonly_traps`), and bounds failures
(`viewRead_oob_traps`, `viewWrite_oob_traps`), with `viewRead_ok_valid` and
`viewWrite_ok_valid` characterizing successful accesses. The model covers this
block's memory/trap contract only; aggregate-field embedding, frame semantics
beyond owner tokens, and correspondence to generated native descriptors remain
outside the proof.

## Tests

- `tests/conformance/views.lore` (VM execution across scalar, field, slice,
  parameter and return views)
- `tests/conformance/slice_coercion.lore` (mut->read weakening, sized->unsized
  slice widening, `T[]` parameters, handle rebinding)
- `tests/conformance/err_view_widen_mut.lore` (`E0200` for read view -> mut)
- `tests/conformance/err_view_box_free.lore` (`E0302` Box free while viewed)
- `tests/conformance/err_view_param_escape.lore` (`E0305` by-value param escape)
- `tests/conformance/err_view_field_aggregate.lore` (`E0200` aggregate field view)
- `tests/conformance/trap_view_readonly.lore` (`R0008`)
- `tests/conformance/trap_view_dangling.lore` (`R0007`)
- `tests/conformance/trap_view_box_freed.lore` (`R0007`)
- `tests/ownership/valid_view_slice_coercion.lore`
- `tests/conformance/err_view_read_mutate.lore` (`E0302`)
- `tests/conformance/err_view_slice_local_escape.lore` (`E0305`)
- `tests/conformance/err_view_temporary.lore` (`E0305`)
- `tests/ownership/valid_move_borrow_view.lore`,
  `tests/ownership/err_borrow_mutation.lore`,
  `tests/ownership/err_view_escape.lore`
- `tests/unit/test_vm.c` (`views_references_slices` plus runtime trap tests)
- `tests/unit/test_ir.c` (`test_optimizer_view_alias_conservative`)
- `tests/backend/test_fast_dev.py`, `test_arm64_direct.py`,
  `test_fast_arm64.py`, and `tests/build/test_llvm_pipeline.py` (runtime view
  trap parity across direct/fast/ARM64/LLVM)
