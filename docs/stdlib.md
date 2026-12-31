# Lang Standard Library

This directory documents the in-language standard library under `stdlib/`.
Every module is written in Lang source and passes both `build/lang check <file>`
and `build/lang own <file>` with exit status 0.

The library targets the **currently implemented frontend, VM and native build
subset**, not the full API sketches in `spec/stdlib.md`. Where a feature is
missing, the limitation is called out below instead of hiding unparsable or
untypeable code behind a comment.

## Modules and imports

Modules are imported with `import std::<module>;` and referenced through their
namespace:

```lore
import std::math;
import std::io;

fn main() -> i32 {
  io::write_i32_line(math::gcd_i32(48, 18));
  return 0;
}
```

The VM and native build linker resolve `std::<module>` to `stdlib/<module>.lore`
and local imports (`import util;`, `import pkg::util;`) relative to the
importing file. Imports must form an acyclic graph; missing modules report
`E0341` and cycles report `E0340`. `lang check` on a single file, `lang run`,
and `lang build` load and link the full program.

| Module | File | Public surface |
| --- | --- | --- |
| prelude | `stdlib/prelude.lore` | `Option[T]`, `Result[T, E]`, `Error`, concrete bootstrap `OptionI32`/`ResultI32`, tag/error helpers |
| core | `stdlib/core.lore` | min/max/abs/clamp/sign, copy/swap-pair helpers, integer limits |
| math | `stdlib/math.lore` | gcd/lcm, integer powers, overflow-safe modular arithmetic, integer sqrt, f64 helpers |
| text | `stdlib/text.lore` | length/concat, byte access, prefix/suffix/contains/search/count, repeat, ASCII predicates |
| collections | `stdlib/collections.lore` | fixed-capacity `i32[4]`, `i32[8]`, `i64[4]` aggregate/search/reverse helpers |
| io | `stdlib/io.lore` | stdout/stderr wrappers over the VM/native print builtins |
| testing | `stdlib/testing.lore` | assertion helpers over the `assert` builtin |

Public names are short inside each module; callers qualify them with the module
name (`core::min_i32`, `math::gcd_i32`, `text::contains`,
`collections::sum_i32_4`, `io::write_line`, `testing::assert_eq_i32`,
`prelude::is_some`).

## `stdlib/prelude.lore`

```lore
pub enum Option[T] { None, Some(T) }
pub enum Result[T, E] { Ok(T), Err(E) }
pub enum Error { InvalidArgument, OutOfRange, Overflow, Unsupported, NoValue }
```

The generic `Option[T]` and `Result[T, E]` declarations parse and typecheck as
declarations, and payload patterns typecheck against concrete instantiations
in the frontend. One limitation prevents using generic payload variants in
expressions/builds today:

1. An enum constructor such as `Option::Some(1)` is typed as the bare named enum
   `Option` rather than an instantiated `Option[i32]`, and true generic enum
   instantiation/monomorphization across IR and native backends is still
   tracked under checklist item #20.

To keep helpers executable now, `prelude.lore` also provides concrete
monomorphic enums `OptionI32 { None, Some(i32) }` and
`ResultI32 { Ok(i32), Err(Error) }` plus:

- `error_code(e: Error) -> i32` (`InvalidArgument=0` ... `NoValue=4`)
- `is_some(o: OptionI32) -> bool`, `is_none(o: OptionI32) -> bool`
- `is_ok(r: ResultI32) -> bool`, `is_err(r: ResultI32) -> bool`

`OptionI32`/`ResultI32` payloads can be extracted with `?`/`??`, with payload
pattern bindings such as `OptionI32::Some(v)` and `ResultI32::Ok(v)` /
`ResultI32::Err(e)` in `match` arms, or propagated across compatible result
enums using a declared
`impl From for Target { fn from(...) -> Target { ... } }`
conversion. Payload bindings are immutable arm-scoped values checked by the
type and ownership passes; string literal patterns with escapes are also
supported in `match`. Named unwrap helpers (`unwrap_or`, `expect`, etc.)
remain planned.

## `stdlib/core.lore`

- `min_i32`, `max_i32`, `abs_i32`, `clamp_i32`, `sign_i32`
- `min_i64`, `max_i64`, `abs_i64`, `clamp_i64`
- `min_u32`, `max_u32`, `clamp_u32`
- `min_u64`, `max_u64`, `clamp_u64`
- `copy_i32`, `copy_i64`, `copy_str`
- `swap_pair_i32(a, b) -> i32[2]`, `swap_pair_i64(a, b) -> i64[2]`
- limit functions: `i8_min/max`, `i16_min/max`, `i32_min/max`, `i64_min/max`,
  `u8_max`, `u16_max`, `u32_max`, `u64_max`, `isize_min/max`, `usize_max`

Notes:

- `abs_i32(i32::MIN)` and `abs_i64(i64::MIN)` trap because the negation is not
  representable (checked arithmetic, `R0002`).
- Limits are exposed as functions because top-level `const` values are not yet
  evaluated by the VM.
- Parameters are passed by value in the VM; `swap_pair_*` returns a fresh
  two-element array instead of mutating caller storage.

## `stdlib/math.lore`

- `gcd_i32`, `gcd_i64`, `lcm_i32`, `lcm_i64`
- `pow_i32(base, exp)` (returns 0 for negative exponent), `pow_u64(base, exp)`
- `mul_mod_u64(a, b, m)` (overflow-safe doubling/masking arithmetic; returns 0
  for `m == 0`)
- `pow_mod_u64(base, exp, m)` (0 for `m == 0` or `m == 1`)
- `isqrt_u64`, `isqrt_i32` (floor square root; `n <= 0` yields 0 for `i32`)
- `f64_abs`, `f64_min`, `f64_max`, `f64_clamp`, `f64_sign`, `f64_is_nan`

`mul_mod_u64` avoids overflowing `a * b` by adding/doubling modulo `m`.
All integer operations use the language's checked arithmetic (`R0002` overflow
trap, `R0003` divide-by-zero trap).

## `stdlib/text.lore`

- `len(s)`, `concat(a, b)`, `is_empty(s)`
- `byte_at(s, idx) -> u8` (bounds trap `R0001`)
- `eq(a, b)`
- `starts_with(s, prefix)`, `ends_with(s, suffix)`
- `matches_at(s, needle, start)`, `contains(s, needle)`
- `find_byte(s, byte) -> usize` (returns `len(s)` when absent)
- `count_byte(s, byte) -> usize`
- `repeat(s, times) -> str` (linear concatenation; caller bounds `times`)
- ASCII predicates: `is_ascii_digit`, `is_ascii_upper`, `is_ascii_lower`,
  `is_ascii_alpha`, `is_ascii_alphanumeric`, `is_ascii_space`

Strings are byte strings; indices and lengths are byte counts. Slicing,
trimming, and Unicode decoding need allocation or slice features and are not
implemented yet.

## `stdlib/collections.lore`

Operations are monomorphic over fixed capacities because unsized array types
do not yet unify with fixed arrays at call sites:

- `i32[4]`: `sum_i32_4`, `min_i32_4`, `max_i32_4`, `contains_i32_4`,
  `count_i32_4`, `index_of_i32_4` (returns -1 when absent), `reverse_i32_4`
- `i32[8]`: `sum_i32_8`, `min_i32_8`, `max_i32_8`, `contains_i32_8`,
  `count_i32_8`, `index_of_i32_8`, `reverse_i32_8`
- `i64[4]`: `sum_i64_4`, `min_i64_4`, `max_i64_4`

The `reverse_*` helpers (and `core::swap_pair_*`) return fixed-size arrays;
array return types are supported across the VM, IR and all native backends, so
these helpers are native-buildable (`tests/stdlib/test_stdlib.py`).

## `stdlib/io.lore`

Thin wrappers over the builtin print functions:

- `write_str`, `write_line`
- `write_i32`, `write_i32_line`
- `write_i64`, `write_i64_line`
- `write_u32`, `write_u32_line`
- `write_u64`, `write_u64_line`
- `write_bool`, `write_bool_line`
- `write_nl`
- `write_err_str`, `write_err_line`

The VM and native build provide structured file/reader/writer I/O only through
these print wrappers so far; typed formatting, buffered writers, and
`Read`/`Write` traits are planned per `spec/stdlib.md` §18.4.

## `stdlib/testing.lore`

Declares the `assert` builtin as `extern "lang" fn assert(cond: bool);` and
provides:

- `check`, `check_not`
- `assert_eq_i32`, `assert_ne_i32`, `assert_lt_i32`, `assert_le_i32`
- `assert_eq_i64`, `assert_eq_u32`, `assert_eq_u64`, `assert_eq_bool`
- `assert_eq_str`, `assert_ne_str`

On failure the VM/native runtime reports `assertion failed` and exits non-zero.
Structured expected/actual formatting and generic equality helpers are planned
once generics and formatting APIs are usable.

## Tests

Run the stdlib test harness with the built CLI:

```sh
python3 tests/stdlib/test_stdlib.py
```

The harness (`tests/stdlib/test_stdlib.py`, Python stdlib `unittest`) checks:

1. Every `stdlib/*.lore` file passes `build/lang check` and `build/lang own`
   with exit 0 (and the expected seven modules exist).
2. Each driver (`tests/stdlib/driver_*.lore`) is a standalone program that
   imports its stdlib module (`import std::math;`, `math::gcd_i32(...)`) and is
   executed with `build/lang run`; stdout is compared exactly.
3. The supported drivers (`math`, `text`, `io`, `prelude`, `testing`) are also
   built with `build/lang build` and the resulting native binaries checked for
   identical output. `core`/`collections` are VM-tested because they expose
   array-returning helpers the native backend does not support yet; importing `core`
   and using a simple helper is build-tested separately.
4. Module-linking tests cover local relative imports (`import util;`), nested
   imports, aliases/wildcards/`pub` re-exports, `self::`/`super::` prefixes,
   missing-import `E0341`, cycle `E0340`, privacy `E0371`, and alias collision
   `E0100` diagnostics.
5. A failing assertion in the testing module exits non-zero and reports
   `assertion failed`.
6. Standalone idiom programs (`tests/stdlib/idioms_*.lore`) exercise arrays,
   strings, enums/match/guards, loops, recursion, and structs directly on the
   VM. All are `lang run`-clean and `lang check`-clean, including struct
   constructor calls such as `Point(3, 4)`.

Manual verification commands:

```sh
for f in stdlib/*.lore; do build/lang check "$f" && build/lang own "$f"; done
build/lang run tests/stdlib/driver_math.lore
build/lang build tests/stdlib/driver_math.lore -o /tmp/math_demo && /tmp/math_demo
```

## Limitations and current frontend/VM gaps

These are recorded so stdlib work does not appear to require language features
the project does not have yet:

- **Imports / linking**: `lang check` on a single file, `lang run`, and
  native build resolve imports (`import std::math;`, relative `import util;`,
  `self::`/`super::` relative prefixes), import aliases (`import path as a;`),
  wildcard imports (`import path::*;`), and re-exports (`pub import`/`pub use`),
  detect missing imports (`E0341`), cycles (`E0340`), alias/wildcard collisions
  (`E0100`), and privacy violations (`E0371`), and flatten modules with
  module-qualified internal names.
- **Builtins vs checker**: the type checker pre-registers the builtin prelude
  surface (`print_*`, `eprint_*`, `assert`, `str_len`, `str_concat`), so
  single-file `lang check` accepts calls to them without an
  `extern "lang" fn ...;` declaration. A module-level declaration of the same
  name takes precedence; stdlib modules still declare the externs explicitly
  for documentation. The IR build injects declarations for undeclared
  builtins before lowering, and the VM resolves them at run time.
- **Generic enum payloads**: generic enum declarations parse/check and
  frontend payload patterns substitute concrete type arguments, but true
  generic constructor instantiation/monomorphization (#20) is not implemented.
  Concrete `OptionI32`/`ResultI32` shims support executable tag helpers and
  immutable payload pattern bindings (`Some(v)` / `Ok(v)` / `Err(e)`).
- **Structs**: struct declarations, field access, and constructor calls
  `Point(3, 4)` check; the constructor must supply every field in declaration
  order with matching types, and generic struct constructors are not supported
  yet (`E0201`). The VM and native build execute constructor calls.
- **Unsized arrays**: `T[]` is accepted in parameter declarations but does not
  unify with fixed arrays at call sites, so collection helpers are monomorphic
  over lengths 4 and 8.
- **Constants**: `const`/`global` declarations check and the VM loads them into
  scope; the stdlib limit helpers remain functions for the current API shape.
- **String operators**: `str + str` and relational `str` comparisons are
  rejected by the single-file checker even though the VM/native build rewrite
  and support them; use `text::concat`.
- **Mutation**: VM parameters are passed by value, so `mut` parameter helpers
  such as in-place swap are deferred until reference/place semantics reach the
  VM.
- **Planned stdlib areas** still unimplemented: collections (`Vec`, `Map`,
  `Set`), fs/os/time, JSON/TOML/CSV/regex/compress, hash, sync/tasks,
  formatting, property testing, `verify`, and generics-based combinators.
