# Bounded `@derive`

Lore has no general macro system. The only derive is a closed, deterministic
attribute on struct and enum declarations:

```lore
@derive(Copy, Eq)
struct Point { x: i32, y: i32 }

@derive(Copy)
enum Flag { Off, On }

@derive(Eq)
enum Value { Empty, Number(i32), Text(str), Point(Point) }
```

## Accepted forms

- `@derive(Copy)`, `@derive(Eq)`, or `@derive(Copy, Eq)` on a `struct` or
  `enum` declaration. `Eq, Copy` and repeated commas/trailing commas are
  rejected; at least one name is required and each name may appear once.
- Unknown names, duplicate `@derive` attributes, missing parentheses, empty
  argument lists, and use on other declarations (`fn`, `type`, `trait`,
  `impl`, `drop`, `test`, etc.) are parse errors (`E0001`) at the offending
  attribute/name span.
- Generic derivations are rejected with `E0200` at the derive-name span.
  Derives are a small closed set: there is no user-defined derive hook,
  `Default`, `Display`, `Ord`, or arbitrary code generation.

## `@derive(Copy)`

After validation, `@derive(Copy)` marks the declaration `Copy` exactly like
the `copy` marker. Eligibility is checked recursively with a depth bound of
64:

- The target must be non-generic, non-`linear`, and have no `drop`
  declaration.
- Every field/payload must recursively be `Copy`: `bool`, integer, float,
  `fn` scalars, raw `ptr[T]`, fixed arrays/tuples of `Copy`, or another
  non-generic nominal type marked `copy` or `@derive(Copy)`.
- `str`, views, `Box[T]`, builtin containers, linear values, drop-typed
  values, and generic aggregates are rejected with `E0200` at the offending
  field or variant span.

## `@derive(Eq)`

`@derive(Eq)` enables structural `==`/`!=` on the VM and every IR/native
backend. Comparison visits fields/payloads in declaration order and compares
enum tags before payloads:

- Comparable leaves are `bool`, numeric primitives, and `str` (byte content;
  floats use IEEE `==`, so `NaN != NaN`).
- Comparable aggregates are tuples of comparable types and non-generic
  structs/enums that themselves carry `@derive(Eq)`.
- Linear values, views, raw pointers, `Box[T]`, arrays, builtin containers,
  function values, generic aggregates, and recursive ineligible fields are
  rejected with `E0200` at the offending field/variant span.
- Comparing a struct/enum without `@derive(Eq)` with `==`/`!=` is `E0200` at
  the operator span. Ordering comparisons remain unsupported.

## Determinism, caching, and bounds

Derivation is a pure function of declaration content: no generated user-facing
source, no macros, no allocation, and no backend-specific runtime behavior.
The compiler recomputes eligibility from the declaration shape (bounded depth
64); package/build cache keys include source content hashes and public
interface hashes include the `@copy`/`@eq` derive markers, so changing a
field, payload, or derive list invalidates both the defining module and its
dependents. Diagnostics use registered codes `E0001`/`E0200` with source
spans.

## Tests

- `tests/conformance/derive_ok.lore` and `tests/conformance/err_derive_*.lore`
- `tests/vm/derive.lore` (runtime behavior)
- `tests/backend/test_derive.py` (VM, direct/fast/LLVM, compact, AArch64 when
  qemu is available, deterministic IR JSON)
- `tests/unit/test_frontend.c` (parser/sema/eligibility/negative cases) and
  `tests/unit/test_vm.c` (runtime structural equality and fail-closed
  rejections)
