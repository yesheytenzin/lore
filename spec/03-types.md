# 03 — Types, Ownership, Effects, Contracts (skeleton)

This skeleton fixes the type universe and the planned safety model; full
typing rules are added with each feature and linked from `features.toml`.

## §03.1 Types

- Primitives: `void`, `bool`, `i8/i16/i32/i64`, `u8/u16/u32/u64`,
  `isize/usize`, `f32/f64`, `str` (UTF-8 byte string, 24-byte header with
  inline small-string ≤ 23 bytes in release layout).
- Aggregates: structs, enums (tagged unions with niche packing where
  possible), fixed arrays `T[N]`, tuples (planned), generic aggregate types.
  Fixed arrays are first-class values: locals, parameters, copies, indexing,
  nested array/field assignment and returns are supported; mutation uses
  value semantics (copy-on-write on native, copy on assignment in the VM).
  Unsized `T[]` is accepted as the read-only slice-view spelling of
  `view [T]` (§04.7); an owning unsized array value and arrays of `void` are
  rejected with `E0200`. Fixed-size arrays are valid extern-C aggregate
  parameters/returns; unsized array views in extern signatures are rejected
  with `E0200`.
- Views: `view T`, `view mut T`; slices `view [T]`; owned buffers
  `buf[T]`/`Vec[T]` (stdlib).
- References in function signatures use borrow modes: `x: T` read borrow,
  `mut x: T` exclusive borrow, `move x: T` ownership transfer.
- Function values: `fn(T...) -> R` (planned Phase 2+; no closures capturing
  by reference; captures are Copy values).
- No implicit numeric conversions, no truthiness, no `null`, no implicit
  `void*`/pointer coercions.

## §03.2 Generic parameters and bounds

`fn name[T, U: Trait](...) -> R`; type arguments explicit at call/type sites
(`name[i64](...)`). Static-dispatch traits with coherence and orphan checks,
blanket impls with specificity-ordered specialization (concrete > parameterized
nominal > blanket), associated-type projections across nested type/path/pattern
positions, and closed-world `dyn Trait` / `dyn Trait[T, Item = U]` trait
objects with tagged dynamic dispatch, associated-type projections, and
supertrait upcasts; no open-world vtable ABI yet. Monomorphization is cached by `(template, type args)`; code-size
mode may share instantiations via dictionaries where semantics allow. The
current implementation monomorphizes eagerly per reachable use in the
frontend/IR pipeline into concrete IR/VM/native items shared by identical
canonical type arguments. Generic bounds are checked at template checking
(operations require a bound) and again when each concrete instantiation is
created (the type argument must have an impl for every bound; unsatisfied
bounds report `E0200`).

## §03.3 Ownership, views, origins (summary)

Owned values have one owner; moves check uses-after-move. Views remember an
origin; a view cannot outlive its origin and excludes conflicting mutation
while live (liveness to last use). No lifetime parameters in source except
an explicit escape-hatch annotation when inference is ambiguous at a function
boundary. Linear types must be consumed exactly once on all paths. Drops are
deterministic at scope exit/early exit. Details in `07-memory.md` (Phase 2).

## §03.4 Effects and services

Functions declare `needs { Service, ... }`; callers may only call functions
whose requirements are a subset of their own declared needs (plus ambient
standard capabilities if any — decided in Phase 2). `provide { Impl } { ... }`
substitutes services at compile time for tests. Error sets/`Result`:
`fails { E }` annotation planned; `?` propagation and explicit conversion.

## §03.5 Refinement types and contracts

`type T = U where predicate;` — checked at construction/boundaries; facts
given to the optimizer and the SMT verifier. Function contracts
`requires`/`ensures`; loop contracts `invariant`/`decreases`. Runtime-checked
by default in debug/test builds; statically discharged by `lang verify`
where possible; unproved = failure in verified modules.

## §03.6 Arity/typing rules (initial diagnostics)

- `E0100` undefined name; `E0200` type mismatch; `E0201` arity mismatch.
- Additional codes are added to `diagnostics.md` with each feature and must
  have conformance tests (`spec-check` enforces coverage).
