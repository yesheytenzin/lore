# 04 — Expressions

Normative keywords follow RFC 2119. This file defines evaluation order,
operator semantics, casts, aggregates, views, calls, error propagation, and
the span/trap obligations of expressions. The authoritative productions are
in `grammar/grammar.ebnf`; precedence is fixed by `§04.2` and `§02.4`.

## §04.1 Evaluation order and sequencing

- Every expression MUST be deterministic. The implementation MUST NOT
  introduce observable reordering, undefined evaluation order, or
  unsequenced side effects.
- Operands of binary operators evaluate left-to-right; function call
  arguments and callee evaluate left-to-right; array/aggregate literal
  elements evaluate left-to-right in source order; index base evaluates
  before the index expression; receiver evaluates before method arguments.
- Short-circuit operators `&&` and `||` evaluate the right operand only when
  required by `§04.4`. All other operands MUST be evaluated exactly once.
- Assignment `lhs = rhs` evaluates `rhs` before the store, with `lhs`
  address evaluation performed before `rhs` only when the target contains a
  side-effecting index expression; the result value of an assignment
  expression is `void` (see `§05.3`).
- Compiler-introduced temporaries and copies MUST NOT change observable
  order or trap behavior. `defer`/`errdefer` are not expressions.
- Reading an uninitialized or moved-from local is rejected at compile time
  (`§07.2`); it MUST NOT become a zero value silently.

## §04.2 Operators and precedence

Precedence is C-like, highest first:

| Level | Operators | Associativity |
|---|---|---|
| 1 | primary, grouping `( )`, aggregate literal, block expression, postfix call/index/field | left |
| 2 | unary `-` `!` `~` `&` `&mut` `*` `as` (cast binds at unary) | right |
| 3 | `*` `/` `%` | left |
| 4 | `+` `-` | left |
| 5 | `<<` `>>` | left |
| 6 | `&` | left |
| 7 | `^` | left |
| 8 | `\|` | left |
| 9 | `==` `!=` `<` `<=` `>` `>=` | non-chaining |
| 10 | `&&` | left |
| 11 | `\|\|` | left |
| 12 | `=` and compound assignments (`+=`, `-=`, `*=`, `/=`, `%=`) | right, non-associative in practice |

- Comparison operators MUST NOT chain (`a < b < c` is a type/syntax error);
  write `a < b && b < c`. The comparison level is non-associative.
- Bitwise operators operate on integer types of equal width only; shifts
  require a shift amount of an unsigned integer (or a non-negative integer
  proved by the type); no implicit widening or narrowing (`E0200`).
- There is no ternary operator, no `++`/`--`, no operator overloading, and no
  user-defined precedence (`plan/03-language.md` §7).
- `.` is field access, tuple element access (`.0`, `.1`, ...), or method
  call; method resolution is static and does not perform autoderef across user
  types except documented built-in view slices (`§04.7`). Chained tuple
  indices such as `t.1.0` are valid. Tuple indices are decimal without
  leading zeros or suffixes; a named field on a tuple is `E0100`, and an
  out-of-range index is `E0201`. Parentheses group an expression (`(e)` is
  just `e`).
- Parenthesized expressions preserve source spans of inner expressions for
  diagnostics and must not change semantics.

## §04.3 Arithmetic and traps

- Integer arithmetic is checked in safe code: `+`, `-`, `*`, unary `-`, and
  compound forms trap with `R0002` on overflow/underflow. Signed division of
  `MIN / -1` and remainder `MIN % -1` trap with `R0002` (not UB).
- Division and remainder by zero trap with `R0003`. This applies to every
  integer type, including unsigned; there is no silent wrap.
- Shifts trap with `R0002` when the shift amount is `>= bit width` of the
  left operand; negative shift amounts are prevented by the type system or
  trap as `R0002` if produced through an unchecked path.
- Floating-point `+ - * /` follow IEEE 754 round-to-nearest-even in dev and
  release builds (no fast-math contraction unless explicitly requested by
  profile flags; flag behavior MUST be documented and tested). Float
  division by zero yields infinity/NaN per IEEE, not `R0003`. NaN comparisons
  are IEEE-compliant (`x != x` is true).
- Integer casts are explicit (`as`) and checked as `§04.5`; arithmetic on
  refined types (`§13.3`) may be check-elided only when the verifier proves
  the result stays within the refinement.
- Overflow trap checks MAY be elided by the optimizer only when a proof
  from types, refinement predicates, or local range analysis guarantees no
  overflow (`§12.3`, `§13`). Proof-backed elision MUST preserve parity with
  the reference interpreter.

## §04.4 Logical and comparison semantics

- Conditions in `if`, `while`, `match` guards, and contracts MUST be `bool`;
  there is no truthiness (`E0200`).
- `&&` and `||` short-circuit and yield `bool`; the right operand is not
  evaluated when the result is already determined. Both operands MUST be
  `bool`.
- `==`/`!=` are defined for primitives, `bool`, and types that implement `Eq`
  statically (`§06.8`); structural equality is never implicit for nominal
  aggregate types unless derived (`@derive(Eq)`, `§06.17`) or implemented.
  Tuples are structural value types: `==`/`!=` compare tuples structurally
  left-to-right when every element is `bool`, numeric, `str`, a comparable
  tuple, or a struct/enum with `@derive(Eq)`; non-comparable tuple equality
  and tuple ordering are `E0200`. Equality on a struct/enum without
  `@derive(Eq)` is `E0200`. Pointer/view equality compares origin value and
  length as documented in `§04.7`.
- Ordering `< <= > >=` is defined for numeric primitives and `str` byte-wise
  lexicographic order; other types require a static `Ord` implementation.
- Bitwise `!` is logical NOT on `bool` only; `~` is bitwise NOT on integers
  only; using the wrong one is `E0200`.

## §04.5 Casts

- `expr as T` is the only conversion syntax; there are no implicit numeric
  conversions (`E0200`).
- Integer widening casts are lossless and may be elided. Integer narrowing
  and signedness casts are checked at runtime and trap `R0002` "cast out of
  range" when the source value is not representable in the target; inside an
  `unchecked` block with a discharged range precondition they retain the
  explicit truncating conversion (`§07.10`).
- Integer-to-float and float-to-integer casts are explicit. Float-to-int
  traps `R0002` "cast out of range" when out of range or NaN, consistently
  in the VM, direct x86-64/ARM64, fast, and LLVM backends.
- Bool-to-integer is explicit; integer-to-bool is not allowed (`E0200`).
- Casts between `view T` and `view mut T` are forbidden; removing mutability
  requires an explicit borrow expression (`§04.7`) and never a cast.
- Casts to/from raw pointers or C integer types are only valid inside
  `unchecked` (`§11`) and are recorded by the audit pass (`§07.10`).
- `as` binds tighter than binary operators but looser than postfix call,
  index, and field access.

## §04.6 Aggregate and array literals

- Fixed-array literals use `[e1, e2, ...]` with a single element type and
  exact length; the type is `[T; N]` equivalent to `T[N]` in the grammar
  suffix form (`§02.3`).
- Repeat literals `[x; N]` evaluate `x` once and copy it `N` times; `x` MUST
  be `Copy` or the repeat form is rejected (`E0200`).
- Struct literals use `Name { field: expr, ... }`; every field MUST be
  specified exactly once unless a `..base` functional update form is
  explicitly supported (planned, requires `Copy` or move semantics of base).
  Field evaluation order is source order. Implementation status: the current
  parser accepts positional constructors `Name(expr, ...)` in declaration
  order (and named-brace literals remain planned).
- Enum construction uses `Enum::Variant(expr, ...)` or a unit variant path;
  arity and payload types are checked (`E0201`, `E0200`). Enum payloads are
  destructured with payload-binding patterns (`Enum::Variant(p, ...)`,
  recursively nested) in `match` arms (`§05.8`). Tuple values are similarly
  destructured with tuple patterns `(p1, p2, ...)` in `match` arms; pattern
  arity must match the scrutinee tuple (`E0201`) and a non-tuple scrutinee is
  `E0200`.
- Tuple literals `(a, b, ...)` require at least two elements (`()` and
  `(a,)` are rejected with `E0001`), evaluate elements left-to-right in source
  order, and have type `(T1, T2, ...)`. When the expected type is a tuple of
  the same arity, each element is checked against its corresponding expected
  type; an arity mismatch is `E0201` and an element type mismatch is `E0200`.
  Tuple elements must be non-`void` and non-view (`E0200`). The layout is
  deterministic and follows element declaration order.
- Aggregate literals MUST NOT leave fields uninitialized; partial
  initialization requires explicit option/result or builder patterns.

## §04.7 Views, slices, and indexing

- `view T` and `view mut T` are non-owning references with an origin and a
  length for slice forms (`view [T]`); creating a view borrows the origin
  according to `§07.3`. No lifetime annotations appear in expressions.
- `T[]` (unsized, no `view`) is accepted as the read-only slice spelling of
  `view [T]`; there is no owning unsized array value, so `T[]` is always an
  implicit shared borrow when used as a type.
- Implicit view coercion at initializer, assignment, argument and return
  sites: `view mut T` weakens to `view T` and `view mut [T]` weakens to
  `view [T]`; a sized view (`&arr`, type `view [T; N]`) widens to the unsized
  slice `view [T]`/`T[]`. Widening is one-way and a no-op at runtime because
  every view is one opaque handle; the reverse (`view T` to `view mut T`, or
  unsized slice to sized view) is `E0200`. Rebinding a view-typed local
  (`s = &other`) replaces the handle.
- Indexing `a[i]` on a fixed array or view performs a bounds check in safe
  code and traps with `R0001` when `i >= len(a)` or `i < 0` is impossible by
  type (unsigned index). Index type is `usize` or an integer; conversion is
  explicit (`as`).
- Slicing `a[lo..hi]` (slice expression, planned syntax) produces a view with
  the same origin and length `hi - lo`; range validity traps with `R0001`
  when `lo > hi` or `hi > len(a)` in safe code. Bounds checks may be elided
  only with proof (`§12.3`).
- A `view mut T` permits reads and writes through it while its exclusive loan
  is live; a read borrow conflicts with any live write borrow (`§07.3`).
- Structuring a view of a temporary is rejected unless the temporary's
  lifetime is extended by an explicit `temp`/binding rule documented in
  `§07.3`; by default only named locals, parameters, fields reached through
  a live borrow, and arena allocations can be borrowed.
- `str` is a UTF-8 byte slice with inline small-string storage; indexing
  `str[i]` yields a byte `u8` view operation, while character iteration is a
  stdlib operation in `text` (`§18.6`). Byte bounds trap as `R0001`.

## §04.8 Calls and method calls

- `f(a, b)` passes arguments according to the parameter modes: by-value
  borrow for `x: T`, exclusive borrow for `mut x: T`, ownership transfer for
  `move x: T` (`§06.3`). Call-site `move` annotations are required at the
  call to make transfer explicit; the parser rejects ambiguity.
- Method calls `recv.m(args)` desugar to a static function call on the impl
  for the receiver type; `mut` receiver requires the receiver place be mutable
  and not otherwise borrowed. Closed-world `dyn Trait` objects use tagged
  dynamic dispatch as specified in `§06.8`; there is no open-world vtable
  ABI.
- Generic calls MAY elide type arguments only when they are inferable from
  the explicit argument types using local inference; otherwise the call MUST
  supply them (`name[T](...)`) and arity errors are `E0201`.
- Calls to functions and trait/impl methods with `needs { ... }` are valid
  only if the caller's declared needs plus `provide` labels include every
  callee need (`§03.4`, `§06.13`).
- Service operation calls `Service::op(args...)` require the service effect
  in the caller's available set and a matching `provide { Service = Provider }`
  binding; they are rewritten at compile time to the resolved provider
  operation (`§06.13`). Missing effects are `E0370`; missing, duplicate, or
  mismatched providers are `E0373`.
- Argument evaluation order is left-to-right; a moved argument is marked
  moved after its evaluation, even if a later argument evaluation traps.
- A function value expression may be called indirectly with `callee(args...)`
  whenever the callee has function type: local/parameter/global/const
  bindings, struct/tuple fields, array elements and indexes, and call results
  (`make_fn()(x)`). Arguments are checked against the function type's
  parameters (`E0200`/`E0201`) and the result has the declared return type.
  Indirect calls take no type arguments (`E0201`). Calling a function-valued
  struct field takes precedence over a same-named method. Generic function
  values are instantiated only from a concrete target function type and check
  their trait bounds. Non-capturing closure literals `|params| [-> R] body`
  are accepted; captures of locals, parameters, `self`, or enclosing generic
  values and closures inside generic functions/impls are rejected (`E0200`).
  Concrete static method paths `Type::method` produce function values whose
  first parameter is the receiver; trait method paths and bound receiver
  methods (`obj.method`) require receiver binding and are rejected (`E0200`).
  Nested function types are accepted in function-type parameters and returns.
  Function values are called with read/scalar semantics only; variadic types,
  declarations, and call spreads are explicitly unsupported (`E0001`), and
  function-value equality/ordering is rejected (`E0200`).
- Calling conventions, `extern "C"` calls, and variadic calls are only in
  `unchecked` contexts (`§11`).
- A call whose return type is `void` used as a value is `E0200`; a non-void
  call as an expression statement requires `_` discard or is linted with
  `W0101` when a value is ignored in a non-void context (`diagnostics.md`).

## §04.9 Error propagation: `?` and `??`

- `?` postfix operator applies to `Result[T, E]` and `Option[T]` in a
  function whose return type is compatible (result/option or error-set
  annotated). On `Ok`/`Some` it yields the payload; on `Err`/`None` it
  returns early from the enclosing function.
- Explicit conversion on `?` uses a static `From`-style trait
  implementation: `E1 -> E2` MUST have a declared impl. Missing conversion is
  `E0200` (type mismatch). No implicit exception or dynamic catch.
- `??` is the canonical default operator: `maybe ?? default` yields the
  payload or evaluates `default` when `maybe` is `None`/`Err`. The default
  expression is lazy (evaluated only on the empty/error branch) and MUST
  typecheck to the payload type; right-associative.
- `?` and `??` do not swallow cleanup: `defer`/`errdefer` and drop
  destruction run on early return exactly as specified in `§05.10` and
  `§07.5`.
- Using `?` inside a function that cannot return the error type, inside a
  `defer` block, or in a test without a compatible signature is `E0200`.
- Unwrap helpers (`or_else`, `expect`, etc.) live in the prelude; unwrapping
  `None`/`Err` outside safe combinators traps with a reserved unwrap trap
  code (planned, add to `diagnostics.md` with tests).
- Implementation status: `?` and `??` are implemented for concrete
  two-variant enums with canonical `Ok`/`Err` (payloads: one each) or
  `Some`/`None` (`Some` one payload, `None` unit) shapes, including the
  prelude `ResultI32`/`OptionI32` shims. `?` checks compatible enclosing
  return shapes/payload types, requires identity or a declared
  `impl From for Target { fn from(src: Source) -> Target { ... } }` error
  conversion (missing conversion is `E0200`), and is rejected in `defer`/
  drop bodies and functions without a compatible return type (`E0200`).
  `??` is right-associative, lazy in its default branch, and requires the
  default to match the success payload (`E0200`). Generic `Option[T]`/
  `Result[T, E]` instantiations monomorphize to concrete enums and work with
  `?`/`??` on VM, IR and native backends. `From` conversions include declared
  concrete impls and generic impls such as `impl[T] From for Wrap[T]`
  (specialized at `?` sites; see `docs/generic-traits.md`).
  Error-set annotations `fn f(...) -> R fails { E1, E2 }` require a Result
  return type (`E0200` otherwise), reject empty/duplicate/unknown/non-enum
  entries (`E0200`), require every listed error type to equal or convert via
  `From` to the return error type, and require each `?` source error to be
  listed in the annotation (`E0200`); runtime cleanup order is unchanged.
  Nested function types inside function-value signatures are checked
  recursively against the same eight-parameter and allowed-parameter rules.

## §04.10 Expressions in contracts and contracts on expressions

- Contract clauses (`requires`, `ensures`, `invariant`, `decreases`) take
  expressions that MUST be pure: no mutation of borrowed state, no calls to
  functions with side effects or `needs` beyond those declared by the
  enclosing item, no `unchecked` blocks, and no traps that are not intended
  obligations.
- `ensures` may refer to `result` and to parameters; `old(x)`-style
  snapshots are planned and constrained to value types or explicit view
  snapshots.
- Expressions inside `unchecked "reason" { requires cond; ... }` are
  checked at block entry in debug/test builds and discharged by `verify`
  where possible (`§07.10`, `§13.6`).
- Evaluation of a contract expression is deterministic and its trap behavior
  is defined: a failing `requires`/`ensures`/`invariant` traps with
  registered code `R0004` (`contract_violation`, exit 101) and a source span
  across VM and native backends; in `verify` mode it is a proof obligation
  (`§13.4`).
- Contract expressions MUST NOT mutate program-visible state; a contract
  that observes mutation through a view is rejected or diagnosed as impure.

## §04.11 Spans, errors, and determinism

- Every expression node carries byte-offset, line, and column spans
  (`§01.1`). Error diagnostics for subexpressions MUST use the smallest
  expression span that explains the error, plus secondary spans for
  operand/borrow origin where applicable (`§07.3`).
- Expression checking proceeds in a fixed order (left-to-right within an
  expression, declaration order within a module); the first error is
  reported unless `--max-errors` requests more (`§08.5`).
- Constant expression contexts (array lengths, const initializers, generic
  arguments, refinement bounds) must be evaluated by a total, bounded
  constant evaluator; division by zero or overflow in a const initializer is
  a compile-time diagnostic, never a compiler crash or host UB.
- Overflow, bounds, and cast trap sites MUST emit the registered `R####`
  code and stable source frame; optimizer elision of checks is allowed only
  under proof and MUST keep observable behavior identical (`§04.3`).
- Reserved diagnostic detail: arithmetic/cast/aggregate specific E-codes
  beyond `E0200`/`E0201` are not yet registered; the implementation MUST
  register them in `diagnostics.md` with conformance tests before use.
