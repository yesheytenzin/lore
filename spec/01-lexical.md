# 01 — Lexical Structure (skeleton)

## §01.1 Source encoding

Source files are UTF-8 bytes. A leading UTF-8 BOM is permitted and ignored.
Line endings `\n`, `\r\n`, and `\r` normalize to line breaks for line/column
accounting; columns count Unicode scalar values, spans are byte offsets plus
line/column. Files over the implementation limit are rejected with `E0001`.
NUL bytes are rejected.

## §01.2 Whitespace and comments

Whitespace is spaces, tabs, line breaks; newlines are whitespace (no
automatic semicolon insertion). Comments: `// ...` line comments and
`/* ... */` nested block comments. Doc comments are `///` line comments
attached to declarations.

## §01.3 Keywords

Reserved keywords are fixed by the grammar and capped at 55 by
`budgets.toml`. The reserved keyword set has 35 keywords:

`fn`, `struct`, `enum`, `trait`, `impl`, `type`, `const`, `global`, `import`,
`pub`, `extern`, `in`, `return`, `if`, `else`, `match`, `while`, `for`, `loop`,
`break`, `continue`, `defer`, `errdefer`, `drop`, `unchecked`, `test`, `true`,
`false`, `view`, `mut`, `move`, `linear`, `copy`, `as`, `where`.

Primitive type names (`void`, `bool`, `i8`, `i16`, `i32`, `i64`, `u8`, `u16`,
`u32`, `u64`, `isize`, `usize`, `f32`, `f64`, `str`) are **not** reserved
keywords: they are prelude type identifiers resolved by the type checker in the
type namespace, like user-defined type names. They are lexed as identifiers and
cannot be redefined as user types. This keeps the keyword budget for syntax
while leaving room for future primitive types.

`needs` and `provide` are contextual identifiers, recognized only for the
optional effect clauses (`needs { ... }`, `provide { ... }`) on functions and
tests; they remain usable as local or parameter names elsewhere. `service`
and `provider` are contextual identifiers recognized only at top level before
a service/provider declaration (`service Name { ... }`, `provider Name :
Service { ... }`); they remain usable as local or parameter names elsewhere.
`requires`,
`ensures`, `invariant`, and `decreases` are contextual identifiers for
contracts; `fails` is contextual after a function return type for the
`fails { E1, E2 }` error-set annotation and remains usable elsewhere. `spawn` is contextual before a function-call expression
(`spawn f(args)`) and `scope` is contextual before a `{` block (`scope { ... }`);
both remain usable as ordinary identifiers elsewhere. `use` is contextual at
the start of a top-level import declaration
(`use path;`, synonymous with `import path;`); `self` and `super` are
contextual leading segments in import/qualified paths and remain usable as
identifiers elsewhere.

(`Grammar/current keyword counts are validated by `spec-check`.)

## §01.4 Identifiers

`[A-Za-z_][A-Za-z0-9_]*`, ASCII; Unicode identifiers are deferred.
Type-like names conventionally start uppercase. Interned once in the
compiler.

## §01.5 Literals

- Integer literals: decimal, `0x` hex, `0b` binary, `0o` octal, optional `_`
  separators; type suffix optional (`42i64`), width defaults from context or
  `i32`.
- Float literals: decimal with `.` or exponent, suffixes `f32`/`f64`.
- Bool: `true`, `false`.
- String literals: `"..."` with escapes `\\ \" \n \r \t \0 \xNN \u{...}`.
- Interpolated strings `$"...{expr}..."` are expressions of type `str`. Text
  uses the string-literal escapes, and `{{`/`}}` denote literal braces. Holes
  are evaluated once, left to right, and must have type `str`, `bool`
  (`true`/`false`), an integer type, or `f64`; any other type (including `f32`)
  is `E0200`. The literal desugars to `str_concat` calls. A hole may contain
  any expression, including string literals and nested interpolated strings
  (at most 16 levels), but no comments or line breaks. Empty holes, unmatched
  braces, more than 256 holes, and use where a constant string is required
  (patterns, `extern` ABI, `unchecked` reasons, test names) are `E0001`.
  Identifiers starting with `__lang_` are reserved for the compiler.
- Format specifiers `{expr:spec}` have the grammar
  `[<|>|^][0][width][.precision][d|x|X|b|o|f]`. Width is `0..=256` code units
  and precision is `0..=64`. Alignment is left (`<`), right (`>`), or centered
  (`^`); the default is right for numbers and left for strings/bools. A `0`
  flag zero-pads numbers to the width (sign-aware) and cannot be combined with
  an explicit alignment. Types `d`, `x`, `X`, `b`, `o` select decimal,
  lower/uppercase hex, binary, and octal for integers; precision is the
  minimum digit count. Type `f` is valid only on `f64` and selects fixed
  notation (default precision 6); `.precision` on `f64` also selects fixed
  notation (0..=9 fractional digits, rounded half away from zero). Without a
  precision, `f64` uses the deterministic plain formatter (same as
  `f64_to_str`/`f64_fixed`, with `nan`/`inf`/`-inf`). `str` holes support only
  alignment and width; `bool` supports alignment and width. Malformed specs
  and unsupported combinations are `E0001`; incompatible type/spec pairs are
  `E0200`. All formatting is implemented by linked Lang helper functions, so
  VM and every native backend agree.
- Byte string literals `b"..."` are expressions of type `u8[N]`, where `N` is
  the decoded byte length. They use the same escapes as string literals;
  `\u{...}` contributes its UTF-8 encoding bytes and `\xNN` one raw byte.
  The literal desugars to a fixed `u8[N]` array literal (`[b0u8, ...]`), so it
  is a byte slice/array value compatible with existing array operations and
  does not require runtime support; an empty `b""` is accepted where a
  `u8[0]` array is expected. Byte strings in patterns are not part of the
  accepted surface yet.
- Character literals `'a'`, `'\n'`, `'\''`, `'\x41'`, `'\u{1F600}'` denote one
  Unicode scalar value and are lexed as integer literals whose value is that
  code point (so `'A' == 65`). Escapes are the string-literal set plus `\'`.
  An optional integer suffix selects the width (`'a'u8`, `'a'i64`); without a
  suffix, normal integer-literal defaulting applies (`i32` by default, or the
  context type). A `'` followed by an identifier and no closing quote remains
  the loop-label sigil (`'outer`, `§05.12`); a character literal must contain
  exactly one scalar value and is rejected with `E0001` otherwise.

## §01.6 Operators and punctuation (draft)

`+ - * / % & | ^ ~ ! < > <= >= == != && || << >>` assignments `= += -= *= /=
%=` (compound assignment is implemented and accepted), `( ) { } [ ] , ; : :: .
.. -> => ? ?? @ #`. The operator list is frozen with the grammar and
validated by `scripts/spec-check.py`; overloading is never allowed.

## §01.7 Limits (initial)

Max file size 256 MiB; max token length 64 KiB; max nesting depth 512;
max identifiers interned bounded by memory budget; exceeding any limit emits
`E0001` with the limit named. These are hard bounds validated by fuzzing.
