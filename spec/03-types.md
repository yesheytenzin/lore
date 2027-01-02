# 03 — Types, Ownership, Effects, Contracts (skeleton)

This skeleton fixes the type universe and the planned safety model; full
typing rules are added with each feature and linked from `features.toml`.

## §03.1 Types

- Primitives: `void`, `bool`, `i8/i16/i32/i64`, `u8/u16/u32/u64`,
  `isize/usize`, `f32/f64`, `str` (UTF-8 byte string, 24-byte header with
  inline small-string ≤ 23 bytes in release layout).
- Aggregates: structs, enums (tagged unions with niche packing where
  possible), fixed arrays `T[N]`, tuples `(T1, T2, ...)`, and generic aggregate types.
  Tuple types require at least two elements; zero-element `()` and
  one-element `(T,)` tuples are rejected (`E0001`), and `(T)` is a
  parenthesized type, not a tuple. Tuple elements cannot be `void` or views
  (`E0200`). Tuple types are structural: `(i32, bool)` equals `(i32, bool)`
  and is distinct from every nominal struct/enum and from tuples with other
  element types or arity. Tuple elements are accessed with numeric fields
  `.0`, `.1`, ... in declaration order. Tuples are deterministic value types
  laid out as an ordered aggregate; `--layout=compact` preserves logical field
  indices while compacting storage (narrow `i8/i16/u8/u16`/`bool` fields and
  array elements may use 1/2-byte cells, packed enums may use compact scalar
  storage, and `@repr(c)`/address-taken cells remain pinned; VM semantics are
  layout-independent).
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
- Copy/move: a tuple is `Copy` implicitly iff every element type is `Copy`;
  a tuple containing a linear element is linear, and any other tuple moves by
  value (`E0301` use-after-move is enforced like other aggregates). Tuples are
  not `Copy` when an element is `str`, a view, `Box[T]`, or another non-`Copy`
  aggregate. Drops of tuple fields run recursively with the deterministic
  aggregate cleanup order. Nominal structs/enums opt into `Copy` with the
  `copy` marker or bounded `@derive(Copy)` (`§06.17`).
- Equality: `==`/`!=` are defined for tuples whose elements are all `bool`,
  numeric types, `str`, recursively comparable tuples, or structs/enums that
  `@derive(Eq)` (`§06.17`); structural equality compares elements/fields in
  declaration order. Ordering comparisons (`<`, `<=`, `>`, `>=`) and equality
  on tuples containing non-comparable aggregates are rejected with `E0200`;
  there is no implicit structural equality for structs, enums, or arrays
  without `@derive(Eq)`.
- Function values: `fn(T...) -> R` denotes a non-capturing 64-bit function
  pointer. First-slice implementation accepts a top-level `fn` name
  (non-generic, or generic when a concrete target function type resolves all
  type arguments and trait bounds), a non-capturing closure literal
  `|params| [-> Type] body`, or a concrete static method path `Type::method`
  (whose function-value signature includes the receiver as its first
  parameter) as a value and supports passing, returning (including
  function-typed returns), storing in locals, parameters, constants, globals,
  struct/tuple fields, fixed arrays, and enum payloads (including generic
  `Option`/`Result`), and indirect calls through any expression callee of
  function type (bindings, struct/tuple fields, array indexing/literals, and
  call results such as `make_fn()(x)`). Nested function types are allowed in
  function-type parameters and returns. Function types allow at most 8
  parameters; parameter and return types are `bool`, integer, float, `str`,
  `void` (missing or explicit return), nested function types, or owning
  aggregate values: named structs/enums/tuples, fixed arrays, and generic
  type parameters (aggregates are passed as opaque pointer-sized values, with
  moves/drops checked by the ownership pass). Views, trait objects, raw
  pointers, and `Box`/linear values remain rejected with `E0200`. Function
  handles are `Copy`, non-null, have no equality/ordering operators (`E0200`),
  and are not `Send`/`Share` or `@derive(Eq)` eligible. Closure literals may
  not capture local variables, parameters, `self`, or enclosing generic
  parameters (capture is rejected with `E0200`) and require explicit
  parameter types; an expression-bodied closure without an explicit return
  type infers it from the body. Trait method paths (`Trait::method`) and
  bound receiver methods (`obj.method`) require receiver binding and are
  rejected (`E0200`). Using an `extern` function as a value, a function-pointer
  type in an `extern` signature, a `mut`/`move`-parameter function as a value,
  a `mut`/`move` closure parameter, or a generic function without a concrete
  matching target function type is rejected (`E0200`; indirect-call
  arity/type-argument errors are `E0201`). Variadic function types and
  variadic parameter declarations are rejected (`E0001`). Indirect calls use
  the same value ABI as direct calls on all supported backends (scalar/`str`
  on direct RISC-V 64; aggregate payloads/enum-returning callbacks remain
  fail-closed there because RISC-V aggregate/enum lowering is unsupported).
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

Services are declared with operation signatures (`service Clock {
fn now() -> i64; }`, `§06.13`). Functions declare `needs { Service, ... }`;
callers may only call functions whose requirements are a subset of their own
declared needs plus `provide` labels. `provide { Service = Provider }`
selects a compile-time provider implementation used to rewrite service
operation calls in the enclosing body/test directly to provider functions;
bare `provide { Service }` only marks the label available. Unknown services
or providers are `E0100`; missing/unbound/conflicting providers and provider
signature errors are `E0373`; missing call-site effects are `E0370`. Error
sets/`Result`: `fails { E1, E2 }` error-set annotations on functions with a
Result return type check that every listed error type names an enum
convertible to the return error type and that every `?` source error is
listed; `?` propagation and explicit conversion are implemented for supported
error shapes/generic conversions (`§04.9`).

## §03.5 Refinement types and contracts

`type T = U where predicate;` — checked at construction/boundaries; facts
given to the optimizer and the SMT verifier. Function contracts
`requires`/`ensures`; loop contracts `invariant`/`decreases`. Function
contracts are runtime-checked across VM and native backends (release retains
checks until proof elision lands) and statically discharged by `lang verify`
where its interval/linear analysis proves them; unproved = failure in
verified modules. Loop-contract grammar and Z3/refinement proof obligations
remain planned (`contracts.md` §13).

## §03.6 Arity/typing rules (initial diagnostics)

- `E0100` undefined name; `E0200` type mismatch; `E0201` arity mismatch.
- Additional codes are added to `diagnostics.md` with each feature and must
  have conformance tests (`spec-check` enforces coverage).
