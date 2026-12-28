# Lang Standard Library (Phase 5/6 scaffold slice)

This directory documents the in-language standard library under `stdlib/`.
Every module is written in Lang source and is expected to pass both
`build/lang check <file>` and `build/lang own <file>` with exit status 0.

The library targets the **currently implemented frontend and VM subset**, not
the full API sketches in `spec/stdlib.md`. Where the frontend cannot yet express
an API, the limitation is called out below instead of hiding unparsable or
untypeable code behind a comment.

## Modules

| Module | File | Public surface |
| --- | --- | --- |
| prelude | `stdlib/prelude.lore` | `Option[T]`, `Result[T, E]`, `Error`, concrete bootstrap `OptionI32`/`ResultI32`, tag/error helpers |
| core | `stdlib/core.lore` | min/max/abs/clamp/sign, copy/swap-pair helpers, integer limits |
| math | `stdlib/math.lore` | gcd/lcm, integer powers, overflow-safe modular multiplication/exponentiation, integer sqrt, f64 helpers |
| text | `stdlib/text.lore` | length/concat, byte access, prefix/suffix/contains/search/count, repeat, ASCII predicates |
| collections | `stdlib/collections.lore` | fixed-capacity `i32[4]`, `i32[8]`, `i64[4]` aggregate/search/reverse helpers |
| io | `stdlib/io.lore` | thin stdout/stderr print wrappers over VM builtins |
| testing | `stdlib/testing.lore` | assertion helpers over the VM `assert` builtin |

Public names are module-prefixed (`core_min_i32`, `math_gcd_i32`,
`text_contains`, `collections_sum_i32_4`, `io_print_line`,
`testing_assert_eq_i32`) except the small prelude predicate set (`is_some`,
`is_none`, `is_ok`, `is_err`, `error_code`). Since cross-file imports are not
resolved by the current VM, prefixing also makes concatenated test modules
unambiguous.

## `stdlib/prelude.lore`

```lang
pub enum Option[T] { None, Some(T) }
pub enum Result[T, E] { Ok(T), Err(E) }
pub enum Error { InvalidArgument, OutOfRange, Overflow, Unsupported, NoValue }
```

The generic `Option[T]` and `Result[T, E]` declarations parse and typecheck as
declarations. The current frontend has two limitations that prevent using
generic payload variants in expressions today:

1. An enum constructor expression such as `Option::Some(1)` is typed as the
   bare named enum `Option` rather than an instantiated `Option[i32]`, and
   payload parameter types are not substituted with call-site type arguments.
2. Match patterns do not accept payload binders such as `Option::Some(v)`;
   patterns are wildcard/identifier/path/literal only, and path patterns match
   only the variant tag.

To keep helpers executable on the VM now, `prelude.lore` also provides concrete
monomorphic enums `OptionI32 { None, Some(i32) }` and
`ResultI32 { Ok(i32), Err(Error) }` plus:

- `error_code(e: Error) -> i32` (`InvalidArgument=0` ... `NoValue=4`)
- `is_some(o: OptionI32) -> bool`, `is_none(o: OptionI32) -> bool`
- `is_ok(r: ResultI32) -> bool`, `is_err(r: ResultI32) -> bool`

Payload extraction (`unwrap_or`, etc.) is planned and blocked on payload
pattern matching/field-like payload access. No hidden allocation or global
state is used.

## `stdlib/core.lore`

Pure scalar helpers; checked arithmetic follows the language rules and traps
`R0002` on overflow.

- `core_min_i32`, `core_max_i32`, `core_abs_i32`, `core_clamp_i32`,
  `core_sign_i32`
- `core_min_i64`, `core_max_i64`, `core_abs_i64`, `core_clamp_i64`
- `core_min_u32`, `core_max_u32`, `core_clamp_u32`
- `core_min_u64`, `core_max_u64`, `core_clamp_u64`
- `core_copy_i32`, `core_copy_i64`, `core_copy_str`
- `core_swap_pair_i32(a, b) -> i32[2]`, `core_swap_pair_i64(a, b) -> i64[2]`
- limit functions: `core_i8_min/max`, `core_i16_min/max`, `core_i32_min/max`,
  `core_i64_min/max`, `core_u8_max`, `core_u16_max`, `core_u32_max`,
  `core_u64_max`, `core_isize_min/max`, `core_usize_max`

Notes:

- `core_abs_i32(i32::MIN)` and `core_abs_i64(i64::MIN)` trap because the
  positive result is not representable; this is intentional checked behavior.
- Clamp helpers return `lo` if called with `lo > hi` (documented precondition
  violation fallback).
- Limits are functions because top-level `const` items are checked by the
  frontend but are not evaluated/looked up by the current VM.
- In-place `swap(mut a, mut b)` is intentionally not provided: the current VM
  passes function parameters by value, so mutations would not propagate to
  callers. `core_swap_pair_*` returns a fresh two-element array instead.

## `stdlib/math.lore`

- `math_gcd_i32`, `math_gcd_i64`, `math_lcm_i32`, `math_lcm_i64`
- `math_pow_i32(base, exp)` (returns 0 for negative exponent),
  `math_pow_u64(base, exp)`
- `math_mul_mod_u64(a, b, m)` (overflow-safe doubling/masking arithmetic;
  returns 0 for `m == 0`)
- `math_pow_mod_u64(base, exp, m)` (0 for `m == 0` or `m == 1`)
- `math_isqrt_u64`, `math_isqrt_i32` (floor square root; `n <= 0` yields 0 for
  the signed variant)
- `math_f64_abs`, `math_f64_min`, `math_f64_max`, `math_f64_clamp`,
  `math_f64_sign`, `math_f64_is_nan`

Notes:

- Integer power helpers use checked multiplication and therefore trap `R0002`
  when the mathematical result is out of range.
- `math_mul_mod_u64` avoids overflowing `a * b` by adding/doubling modulo `m`.
- Float helpers cover only what the current VM supports (IEEE `+ - * /` and
  comparisons). Trigonometry, `sqrt`/`pow` floating intrinsics, casts, and
  formatting/parsing are planned; there are no float builtins in the VM yet.

## `stdlib/text.lore`

The frontend does not register VM builtins for type checking, so this file
declares the existing VM string builtins as `extern "lang"` declarations:

```lang
extern "lang" fn str_len(s: str) -> usize;
extern "lang" fn str_concat(a: str, b: str) -> str;
```

Wrappers and helpers:

- `text_len(s)`, `text_concat(a, b)`, `text_is_empty(s)`
- `text_byte_at(s, idx) -> u8` (bounds trap `R0001`)
- `text_eq(a, b)`
- `text_starts_with(s, prefix)`, `text_ends_with(s, suffix)`
- `text_matches_at(s, needle, start)`, `text_contains(s, needle)`
- `text_find_byte(s, byte) -> usize` (returns `text_len(s)` when absent)
- `text_count_byte(s, byte) -> usize`
- `text_repeat(s, times) -> str` (linear concatenation; caller bounds `times`)
- ASCII predicates: `text_is_ascii_digit`, `text_is_ascii_upper`,
  `text_is_ascii_lower`, `text_is_ascii_alpha`,
  `text_is_ascii_alphanumeric`, `text_is_ascii_space`

Notes:

- Indexing yields `u8`; string `==`/`!=` work in both the checker and VM.
  Relational string comparisons (`<`, `<=`, `>`, `>=`) work in the VM but the
  checker currently rejects them as non-numeric, so the stdlib does not rely on
  them.
- String slicing/trimming, case conversion, UTF-8 decoding, and numeric
  parsing are planned: the subset has no slicing expression or byte-to-string
  conversion yet. Trimming/search returning borrowed views will arrive with
  views/slices.

## `stdlib/collections.lore`

The checker currently does not unify a fixed array value (`i32[5]`) with an
unsized parameter (`i32[]`), and there are no length-generic functions. The
module therefore provides monomorphic helpers for common fixed capacities:

- `i32[4]`: `collections_sum_i32_4`, `collections_min_i32_4`,
  `collections_max_i32_4`, `collections_contains_i32_4`,
  `collections_count_i32_4`, `collections_index_of_i32_4` (returns -1 when
  absent), `collections_reverse_i32_4`
- `i32[8]`: `collections_sum_i32_8`, `collections_min_i32_8`,
  `collections_max_i32_8`, `collections_contains_i32_8`,
  `collections_count_i32_8`, `collections_index_of_i32_8`,
  `collections_reverse_i32_8`
- `i64[4]`: `collections_sum_i64_4`, `collections_min_i64_4`,
  `collections_max_i64_4`

Constraints are compile-time array lengths; no heap allocation is used.
Dynamic vectors/maps/sets, slices, sorting, and generic-length helpers are
planned.

## `stdlib/io.lore`

Declares the VM print builtins as `extern "lang"` declarations and wraps them:

- `io_print_str`, `io_print_line`
- `io_print_i32`, `io_print_i32_line`
- `io_print_i64`, `io_print_i64_line`
- `io_print_u32`, `io_print_u32_line`
- `io_print_u64`, `io_print_u64_line`
- `io_print_bool`, `io_print_bool_line`
- `io_print_nl`
- `io_eprint_str`, `io_eprint_line`

The VM has no structured file/reader/writer I/O yet; these wrappers only cover
the existing print builtins. Typed formatting, buffered writers, and
`Read`/`Write` traits are planned per `spec/stdlib.md` §18.4.

## `stdlib/testing.lore`

Declares the VM `assert` builtin as `extern "lang" fn assert(cond: bool);` and
provides:

- `testing_assert`, `testing_assert_not`
- `testing_assert_eq_i32`, `testing_assert_ne_i32`,
  `testing_assert_lt_i32`, `testing_assert_le_i32`
- `testing_assert_eq_i64`, `testing_assert_eq_u32`, `testing_assert_eq_u64`,
  `testing_assert_eq_bool`
- `testing_assert_eq_str`, `testing_assert_ne_str`

On failure the VM reports `assertion failed [E0001]` and exits non-zero.
Structured expected/actual formatting, generic equality helpers, and
property-test/benchmark hooks are planned once generics and formatting APIs
are usable.

## Tests

Run the stdlib test harness with the built CLI:

```sh
python3 tests/stdlib/test_stdlib.py
```

The harness (`tests/stdlib/test_stdlib.py`, Python stdlib `unittest`) checks:

1. Every `stdlib/*.lore` file passes `build/lang check` and `build/lang own`
   with exit 0 (and the expected seven modules exist).
2. Each stdlib module is concatenated with a small main-only driver
   (`tests/stdlib/driver_*.lore`) into a temporary single module, then checked,
   ownership-checked, and executed with `build/lang run`; stdout is compared
   exactly.
3. A failing assertion in the testing module exits non-zero and reports
   `assertion failed`.
4. Standalone idiom programs (`tests/stdlib/idioms_*.lore`) exercise arrays,
   strings, enums/match/guards, loops, recursion, and structs directly on the
   VM. All are `lang run`-clean; all except the struct idiom are also
   `lang check`-clean (struct constructor calls are executable in the VM but
   are not yet accepted by the type checker).

Manual verification commands:

```sh
for f in stdlib/*.lore; do build/lang check "$f" && build/lang own "$f"; done
cat stdlib/math.lore tests/stdlib/driver_math.lore > /tmp/math_demo.lore
build/lang check /tmp/math_demo.lore
build/lang own /tmp/math_demo.lore
build/lang run /tmp/math_demo.lore
```

## Limitations and current frontend/VM gaps

These are recorded so stdlib work does not appear to require language features
the scaffold does not have yet:

- **Imports**: the parser stores `import` declarations, but the VM executes a
  single module AST and the checker does not resolve imported names. Tests
  therefore concatenate a module with its driver instead of relying on cross
  module imports.
- **Builtins vs checker**: VM builtins (`print_*`, `assert`, `str_len`,
  `str_concat`) are not pre-registered in the type checker. Stdlib modules
  declare them with `extern "lang" fn ...;` so `lang check` succeeds, while the
  VM still resolves those names to its builtins at run time.
- **Generic enum payloads**: generic enum declarations parse/check, but
  constructor instantiation and payload pattern matching are not implemented.
  Concrete `OptionI32`/`ResultI32` shims provide executable tag helpers.
- **Structs**: struct declarations and field access check, and the VM executes
  `Point(3, 4)` constructor calls, but the checker does not accept struct
  constructor-call expressions (`E0100` undefined name). This is why the struct
  idiom test is run-only.
- **Unsized arrays**: `T[]` is accepted in parameter declarations but does not
  unify with fixed arrays at call sites, so collection helpers are monomorphic
  over lengths 4 and 8.
- **Constants**: `const`/`global` declarations check, but the VM does not load
  them into scope. Limits are functions instead.
- **String operators**: `str + str` is rejected by the checker (use
  `text_concat` / `str_concat`); relational `str` comparisons are rejected by
  the checker even though the VM supports them.
- **Mutation**: VM parameters are passed by value, so `mut` parameter helpers
  such as in-place swap are deferred until reference/place semantics reach the
  VM.
- **Planned stdlib areas** still unimplemented: collections (`Vec`, `Map`,
  `Set`), fs/os/time, JSON/TOML/CSV/regex/compress, hash, sync/tasks,
  formatting, property testing, `verify`, and generics-based combinators.
