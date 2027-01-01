# 06 — Declarations and Items

Normative keywords follow RFC 2119. This file defines module-level and local
item forms, visibility, generics, traits, entry points, and duplicate-name
rules. Syntax productions are in `grammar/grammar.ebnf`; type structure is in
`03-types.md`.

## §06.1 Item ordering, visibility, and names

- Items in a module are order-independent: functions, types, constants, and
  globals may refer to declarations appearing later in the same module
  (`§02.1`). Imports are resolved before items (`14-modules.md`).
- Every item may be prefixed with `pub`; without `pub` the item is visible
  only within its defining module. `pub` exposes only the item's public
  signature/representation as defined in `14-modules.md` §14.4.
- Names in a module share a namespace per kind where the grammar permits
  (functions/types/consts/globals are separate namespaces or a single
  namespace is fixed in Phase 1; the initial rule is a single type/value
  namespace for declarations within a kind, with duplicates rejected).
- Duplicate declarations in the same namespace/kind within a module are a
  compile error (reserved diagnostic detail; register with feature). A type
  and a function with the same name are rejected unless namespaces are
  explicitly split by the final grammar decision.
- Async/unsafe/effect markers are not ad-hoc prefixes; effects are declared
  with `needs` (`§06.13`), and unsafe code is `unchecked` (`§07.10`).
- Visibility on trait methods, struct fields, and enum variants follows the
  container's visibility; per-field `pub` is deferred and not in the initial
  grammar.

## §06.2 Functions

- Form: `fn name[generics](params) -> Ret needs { ... } contract block`
  where the return type, `needs`, and contracts are optional per grammar.
  A missing return type means `void`.
- Parameters are immutable read borrows by default (`x: T`), exclusive
  borrows with `mut x: T`, and ownership transfers with `move x: T`; see
  `§06.3` and `07-memory.md`.
- The body is a block; every non-`void` function must satisfy the
  guaranteed-return rules in `§05.13`. Recursive functions are allowed;
  recursion must be structurally terminating when `decreases` is present.
- Function names are values only as `fn(...) -> R` function pointers when the
  grammar/type supports them (planned Phase 2+); no closures capturing by
  reference, and function values are plain pointers/static dispatch only.
- Functions with identical name and parameter types but differing return
  type are not overloads; overloading by signature is not supported in the
  initial language. Separate names or traits are used instead.
- A function's exported signature comprises: name, generics and bounds,
  parameter names/types/modes, return type, `needs` set, and contract
  summary. Body edits MUST NOT change the interface hash (`plan/04-compiler.md` §3.3).
- `main` follows `§06.14`. Tests are declared with `test` (`§06.12`).

## §06.3 Parameter modes and receivers

- `x: T` — read-only borrow of the caller's value for the call duration;
  callee cannot mutate or consume it. Calling with a temporary/materialized
  value is permitted if the value lives for the call.
- `mut x: T` — exclusive mutable borrow; caller passes a mutable place (or a
  temporary that becomes mutable for the call); aliasing borrows are rejected
  by `§07.3`.
- `move x: T` — ownership transfer; at the call site the argument MUST be
  written `f(move x)` and `x` is moved (`§04.8`). A `move` parameter owns the
  value inside the callee and is responsible for consuming/dropping it
  according to its type.
- Return values transfer ownership to the caller (or borrow from an explicit
  permitted origin under the return-origin rules of `§07.3`).
- Trait method signatures omit the receiver; an impl method receives an
  implicit first `self` parameter of the impl target type, or may declare an
  explicit first parameter named `self` whose type must equal the impl target.
  Dispatch uses `value.method(args...)`, which binds `value` to `self` and
  passes the remaining arguments. `self` is read-only in the current slice;
  exclusive-borrow receiver checking follows the ownership phase.
- A function MUST NOT return a view of its own local or of a temporary it
  created; returning views is allowed only from parameter origins or globals
  per `§07.3`, or from an arena whose lifetime outlives the return.

## §06.4 Generics and bounds

- Generic parameters: `[T, U: Trait + Trait2]` per grammar; bounds are
  static trait names resolved in scope (no structural/duck typing, no
  blanket impls).
- Type arguments are explicit at type and call sites:
  `Vec[i64]`, `f[i32](x)`. Local inference may fill arguments only when
  uniquely determined from explicit value types (`§04.8`); otherwise the
  user MUST write them.
- Generic functions and types are checked once as templates against their
  bounds; every trait operation used must be entailed by the declared bounds
  (`§03.2`). Missing bound is `E0200` (or a dedicated planned code).
- Instantiation is monomorphized lazily per `(template, canonical type
  args)` and cached; identical instances are shared. Instantiation depth and
  total size are capped (`E0343` planned; register with feature before use).
- Recursive generic instantiation that does not terminate (type-level
  infinite expansion) is rejected by the instantiation cap, never by
  compiler stack overflow.
- Generic arity errors are `E0201`; unknown type argument names `E0100`.
- Implementation status: generic function/struct/enum templates are
  monomorphized on demand by the frontend (`src/frontend/mono.c`) into
  concrete mangled items keyed by `(template, canonical type args)` and
  shared per module. Explicit type arguments (`id[i64](x)`, `Box[i32](v)`,
  `Opt::Some[i32](x)`) and unique local inference from argument/expected
  types (`id(x)`, `wrap(x)` returning `Maybe[T]`, `Opt::None` in an expected
  `Opt[i32]` context) are supported across VM, IR, direct x86-64, ARM64,
  fast-dev and LLVM. Generic enum payload construction/matching/patterns
  and concrete instantiation validation (the instantiated body is checked
  again after substitution; invalid instances report `E0200`) are included.
  Trait bounds on functions, structs and enums are validated as names
  (`E0100` for unknown traits; built-in marker names `Copy`, `Send`,
  `Share`, `Eq`, `Ord`, `From`, `Display`, `Debug`, `Read`, `Write` are
  accepted). Generic operations on a type parameter require a declared bound
  providing the operation (`E0200` otherwise), and each monomorphized
  instantiation checks that the concrete type argument has an impl for every
  declared bound (`E0200` if unsatisfied). By-value recursive aggregate
  expansion (direct, mutual, or through generic substitution) is rejected with
  `E0200` by the frontend checker consistently across VM and native backends;
  recursion through explicit indirection (`Box[T]`/`ptr[T]`) is supported.

## §06.5 Structs

- `struct Name[T...] { field: Type, ... }` defines a product type with
  fields in declaration order; trailing commas are accepted per grammar.
- Layout is C-compatible by default for non-generic, non-recursive structs
  unless annotated otherwise; the layout engine is the single source of
  truth (`§12.5`). `@repr(c)` fixes C layout for FFI (`§11.2`).
- Recursive struct types must recurse through an explicit box/pointer
  indirection (`Box[T]` or `ptr[T]` in `unchecked`); an infinitely sized
  by-value value type is rejected by the frontend with `E0200` (direct,
  mutual and generic-substitution cycles).
- Fields are not individually `pub` in the initial grammar; construction and
  field access outside the module are controlled by the type's `pub` and by
  accessor/constructor functions. Pattern matching on fields is permitted
  where the type is visible.
- Struct literals must initialize every field (`§04.6`); partial
  initialization requires `Option` fields or constructors.
- Empty structs are allowed and have size/alignment per the layout engine.

## §06.6 Enums

- `enum Name[T...] { Variant, Variant(Type, ...), ... }` defines a tagged
  union; unit, tuple-payload, and named-field variants (named fields
  planned) are supported as the grammar allows.
- Enum tags use deterministic representation with niche packing where the
  layout engine proves a free niche; the tag width/order is not part of the
  source language except under `@repr(c)` (`§11.2`).
- `match` exhaustiveness over variants is required (`§05.8`). Duplicate
  variant names within an enum are rejected.
- Generic enums instantiate like generic structs (`§06.4`); recursive enums
  require explicit indirection if they would be infinitely sized.
- `Option[T]` and `Result[T,E]` are stdlib/prelude enums (`§18.2`); they have
  no special-case language exception beyond niche/layout optimization.

## §06.7 Constants and globals

- `const Name: Type = expr;` declares a compile-time constant. The
  initializer MUST be a constant expression evaluable by the total bounded
  const evaluator (`§04.11`); it cannot allocate, perform I/O, depend on
  mutable state, or trap.
- Constants are substituted/interned; they can be `pub`. Re-exporting and
  referencing constants across modules is allowed; cyclic constant
  definitions are a compile error (reserved detail).
- `global Name: Type = expr;` declares a mutable global with program-lifetime
  storage. Globals MUST be initialized by a constant-compatible expression
  or an explicit runtime initializer declared in a deterministic order
  (module dependency order, then declaration order within a module).
- Mutable globals are shared state; accessing them across threads is
  restricted by `Send`/`Share` and requires synchronization primitives
  (`10-concurrency.md`). Safe code cannot create unsynchronized mutable
  global data races; `global` of non-atomic mutable data is single-threaded
  or must be wrapped in `Mutex`/`atomic`.
- Initialization/finalization of globals is deterministic; finalizers are
  only via explicit `drop` on a wrapper, not implicit for raw globals
  (planned detail with feature registration).

## §06.8 Traits and impls (static dispatch)

- `trait Name[T...] [: Super + ...] { fn method(...) -> R; ... }` declares a
  set of required method signatures and optional supertraits. A trait method
  may carry a default body `{ ... }`; impls that omit it inherit a per-impl
  copy checked against that impl's `self` type. Duplicate trait method names,
  unknown supertraits, and cyclic supertrait graphs are rejected
  (`E0100`/`E0200`).
- `impl [generics] Trait[T...] for Type { fn method(...) { ... } ... }`
  provides one implementation for a concrete type or a generic template
  (`impl[T] Convert[T] for Boxed[T]`). Every required method MUST be present;
  extra methods in an impl are rejected; signature mismatch is
  `E0200`/`E0201`. An impl of a subtrait requires impls of its supertraits
  for the same type (`E0200`). Impl methods may omit the receiver (an
  implicit `self` parameter of the impl target is bound) or declare an
  explicit first parameter named `self` with the target type. Generic impls
  and generic impl methods (`fn wrap[U](x: U) -> Boxed[U]`) are specialized
  by monomorphization at concrete call sites (receiver unification and
  argument/expected-result inference); traits may also be generic
  (`trait Convert[T]`) with type arguments on impls and bounds
  (`U: Convert[i32]`).
- Associated types: a trait may declare `type Item;`. An impl MUST bind every
  declared associated type with `type Item = ConcreteType;` (`E0200` for
  missing or undeclared bindings); trait signatures are checked after
  substituting trait type arguments and associated bindings. Generic-bound
  projections (`U::Item`, including through supertrait bounds) resolve in
  nested type, expression path/constructor, and match pattern positions;
  missing/invalid projections report `E0200`/`E0100`.
- Coherence and orphan rules: at most one non-blanket impl per `(trait,
  concrete type)` (duplicate impls, duplicate blanket impls, and overlapping
  non-blanket impls such as `impl[T] Trait for Boxed[T]` vs `impl Trait for
  Boxed[i32]` are rejected with `E0100`). A concrete or parameterized nominal
  impl may specialize a blanket impl (`impl[U] Trait for U`) of the same trait,
  selected by specificity (`concrete > parameterized nominal > blanket`) across
  direct calls, generic bounds, associated-type projections, and trait objects.
  An impl must be local to the module of the trait or implementing nominal type
  (`E0200` foreign orphan impl).
- Static dispatch resolves the unique impl method for the receiver's concrete
  type and lowers through hidden per-impl functions. Generic receivers require
  a declared bound (`E0200` otherwise); ambiguity is `E0200`, missing methods
  `E0100`. Generic-trait default method bodies are attached/substituted to
  impls, and explicit method type arguments (`c.put[bool](x)`) are checked for
  arity (`E0201`) and threaded through monomorphization.
- Trait objects: `dyn Trait`, `dyn Trait[T]`, and `dyn Trait[Item = U]` denote
  closed-world trait objects with tagged dynamic dispatch. Traits with
  associated types require explicit bindings on the trait object (`E0200` if
  omitted or mismatched); associated-type projections (`dyn Trait[Item =
  U]::Item` and alias projections) resolve to the bound type. Supertrait
  methods are callable on `dyn Sub`, and `dyn Sub` upcasts implicitly or via
  `as dyn Super` (unrelated trait upcasts are rejected with `E0200`). Generic
  methods remain rejected on trait objects (`E0200`), wrong trait arity is
  `E0201`, and trait objects cannot themselves be impl targets (`E0200`).
- Generic `From` impls: `impl[T] From for Wrap[T] { fn from(x: T) -> Wrap[T]
  { ... } }` are discovered by unifying the impl target with the destination
  error type at `?` sites, specialized into a concrete impl before IR/VM/
  native lowering, and validated by the existing `From` lookup. Foreign/
  orphan rules and explicit generic-bound projections are implemented.
- `Eq`, `Ord`, `Copy`, `Send`, `Share`, and formatting traits are marker or
  stdlib traits whose semantics are defined in `07-memory.md` and
  `stdlib.md`. Deriving implementations is via bounded `@derive` only
  (`plan/03-language.md` §1), with cached expansion and no arbitrary macros.

## §06.9 Type aliases

- `type Alias = Target;` introduces a transparent alias; `type Alias =
  Target where predicate;` introduces a refinement type (`§13.3`).
- Aliases are expanded for type identity unless the refinement predicate is
  present, in which case the refined type is distinct at construction and
  boundary checks. Cyclic aliases are rejected.
- Generic aliases are allowed as the grammar permits; arity mismatch `E0201`.

## §06.10 Extern declarations

- `extern "C" fn name(params) -> R;` declares a foreign function with the C
  ABI; calling it requires `unchecked` (`§11.1`). Only the literal `"C"`
  (and later documented ABIs) are accepted; unknown ABI is a syntax/semantic
  error.
- Extern declarations have no body and no Monomorphization; generic extern
  declarations are not allowed (reject with `E0200`/"not supported").
- Extern types use `@repr(c)` structs/enums and primitive types per `§11.2`;
  ownership annotations at the boundary follow `§11.4`.

## §06.11 Drop declarations

- `drop Type { body }` defines deterministic cleanup for a type that owns
  resources; the body runs exactly once when the value leaves scope or is
  reassigned, in reverse declaration order (`§07.5`).
- Drop bodies MUST NOT propagate errors or trap intentionally except by
  documented invariant; they receive the value by exclusive borrow for
  cleanup. Drop implementations are resolved statically by type.
- At most one drop declaration per type (duplicate rejected); `Copy` types
  must NOT have a drop declaration. Drop on a generic type uses the
  instantiated type as the target.
- Recursive drop types (a type whose drop transitively contains itself
  without indirection) are rejected to bound destruction depth
  (`plan/06-safety.md` §2).
- Implementation status: non-generic `drop Type { body }` declarations are
  accepted for concrete struct/enum targets (duplicate targets `E0100`,
  `copy` targets and control flow/`?` in the body rejected with `E0200`/
  `E0001`). The body may read `self` (a by-value copy is currently bound);
  local bindings with a drop declaration run their body deterministically at
  scope exit on all backends. Recursive/generic drop checks, assignment and
  temporary drops, and full exclusive-borrow enforcement remain open under
  checklist item 31.

## §06.12 Test declarations

- `test "name" (params?) { body }` declares a test at module scope; tests
  are compiled only in test configurations and are not part of the public
  interface.
- Test parameters are provided by the test harness (e.g. seed/tape for
  property tests, `plan/03-language.md` §4); arity/type errors are `E0201`.
- A test's name is a string literal; duplicate test names within a module
  are rejected. Tests are independent, deterministic (no ambient randomness
  unless seeded), and may not access private items of other modules except
  through `pub` or test-only visibility rules fixed with the modules phase.
- Test declarations are executed by `lang test` using the reachability graph
  (`plan/04-compiler.md` §2.4); failure behavior and directives are in
  `08-errors.md`.

## §06.13 Effects: `needs` and `provide`

- A function or test may declare `needs { Service, ... }`; the declared set
  is part of the exported interface hash. Body calls may only require
  services present in the enclosing declaration's available set.
- `provide { Service, ... }` is accepted as a contextual clause after
  `needs` on functions and tests. It marks services as locally provided for
  call checking inside that declaration's body; it does not alter the
  declaration's exported `needs` set and does not currently substitute
  service implementation bodies. The available set is `needs ∪ provide`.
- Calling a function whose needs are not a subset of the caller's available
  effects is a compile error with `E0370` (`effect_undeclared`). The
  implementation is purely syntactic set inclusion over opaque path labels,
  with no inference beyond explicit clauses (`§03.4`).
- Accepted subset: effect labels are compared structurally as paths (e.g.
  `Clock`, `fs::File`); service declaration items, module/package resolution
  of service names (`E0100` for unknown services), and compile-time `provide`
  impl substitution remain planned. `main` has no implicit ambient effects,
  so calls from `main` to effectful functions require a `provide` clause or
  an effect-free wrapper.

## §06.14 `main` entry point

- A program entry point is a top-level function named `main` (module root of
  the entry package/file). `main` has no generic parameters and no `needs`
  beyond explicitly allowed startup capabilities (fixed with the runtime
  phase; initially no `needs` on `main`).
- Accepted `main` shapes: `fn main() -> void`, `fn main() -> i32` (or
  `u8`/`usize`? fixed as `i32` and `void` initially; an integer return maps
  to process exit code modulo 256), and `fn main() -> Result[void, E]` where
  the runtime prints the error and exits nonzero (reserved exit-code detail
  in `08-errors.md`).
- Missing `main` in a program build is a compile/link-time error (reserved
  diagnostic); library packages need no `main`.
- `main` runs after global initialization in deterministic order; its return
  triggers deterministic cleanup of globals/drops where defined.

## §06.15 Duplicate and invalid declaration rules

- Duplicate item names in the same namespace/scope, duplicate struct fields,
  duplicate enum variants, duplicate parameter names, duplicate generic
  parameter names, and duplicate test names are all rejected at compile time
  with exact spans (reserved diagnostics; register with feature).
- Invalid combinations rejected: `drop` on a `Copy` type; `drop` on a type
  with an existing drop; trait impl missing methods or extra methods;
  generic `extern`; `main` with generics; non-`Copy` repeat array literal
  (`§04.6`); refinement predicate on a non-base type without a defined
  comparison domain.
- Declaration-phase errors MUST be reported before body checking within the
  phase order (`§08.2`, `plan/04-compiler.md` §5), and deterministic item
  order applies (source order, then dependency order where needed).
