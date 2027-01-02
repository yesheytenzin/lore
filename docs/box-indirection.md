# Box[T] Heap Indirection

`Box[T]` is the first implemented indirection primitive for recursive
aggregates and owned heap cells. It is an opaque, non-null, 64-bit heap handle
whose ownership follows the normal move rules (non-`Copy`).

## Syntax and operations

```lore
Box[i32] b = box(41);   // allocate and initialize a cell
print_i32(*b);          // load through the box (deref expression)
*b = *b + 1;            // store through the box
box_free(b);            // consume and free the cell
```

- `box(value)` allocates `sizeof(T)` bytes via the runtime allocator
  (`lang_rt_alloc`), initializes the cell with `value`, and returns `Box[T]`.
- `*b` loads the boxed value; `*b = v` stores a value. Nested assignment paths
  such as `(*b).field = v`, `(*b)[i] = v`, and `(*head).next = ...` are
  lowered as load/store through the box handle.
- `box_free(b)` consumes the box and releases the cell (`lang_rt_free`).
- User-defined `struct Box[T]`/`enum Box[T]`/`type Box[T]` declarations shadow
  the built-in `Box` spelling, preserving existing generic code.
- `Box[void]` and boxes of view types are rejected (`E0200`); using a box after
  `box_free` or moving it twice is an ownership error (`E0301`).

## Recursive aggregates

Because `Box[T]` has a fixed pointer-sized representation, it breaks by-value
recursion cycles in `sema`'s infinite-size check. Direct or mutually recursive
structs/enums without indirection are still rejected with `E0200`.

```lore
enum Opt { None, Some(Box[Node]) }
struct Node { value: i32, next: Opt }
```

## Backend lowering

- IR adds `LIR_BOX_NEW`, `LIR_BOX_GET`, `LIR_BOX_SET`, and `LIR_BOX_FREE`;
  verify, SSA, optimize, and min-size passes understand all four. The IR value
  representation is an `i64` handle.
- VM represents boxes as `VK_BOX` cells; a freed box is rejected at runtime
  as well as by ownership checking.
- Direct x86-64, fast-dev, ARM64 direct, and LLVM backends lower alloc/free to
  the existing runtime allocation helpers (`lang_rt_alloc`/`lang_rt_free`) and
  lower loads/stores through the box pointer. The cell is allocated with a
  16-byte header (`magic` live word) before the payload; `box_free` clears the
  magic before freeing so borrowed views into the cell trap `R0007`.
- Ownership checking treats `box(x)`/`box_free(x)` as consuming operations and
  permits mutation through `*box` places.

## Formal model

`proofs/lean/MemorySemantics.lean` and `MemorySafety.lean` model `Box`
ownership in unique local slots with explicit `.owns`/`.moved`/`.freed`
tombstones and a heap-cell liveness bit. They prove progress/preservation for
well-typed configurations, the heap/slot ownership invariant across
alloc/move/free/store, and explicit traps for use-after-free/use-after-move
(`boxLoad_freed_slot_traps`, `boxLoad_moved_slot_traps`), double free
(`freeSlot_freed_traps`, `freeSlot_dead_cell_traps`), move-after-move and
move-after-free (`moveSlot_moved_src_traps`, `moveSlot_freed_src_traps`), and
out-of-bounds box access. The model abstracts surface variables to slots and
does not prove the ownership checker or native runtime implementation.

## Scope

`Box[T]` is deliberately non-null and uniquely owned; structured
deallocation/lifetime analysis beyond use-after-free/move checks remains
future work. Raw nullable pointers (`ptr[T]`) and borrowed views
(`&x`, `view T`, `view [T]`/`T[]`) are implemented separately (see
`docs/pointers.md`, `docs/views.md`). See
`tests/conformance/box_indirection.lore`, `tests/conformance/err_box_*.lore`,
`tests/vm/box_recursive.lore`, `tests/differential/corpus/box_indirection.lore`,
and the ownership fixtures `tests/ownership/valid_box.lore` /
`err_box_use_after_free.lore`.
