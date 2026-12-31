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
tests; they remain usable as local or parameter names elsewhere. `requires`,
`ensures`, `invariant`, and `decreases` are contextual identifiers for
contracts. `spawn` is contextual before a function-call expression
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
  (`true`/`false`) or an integer type (decimal); any other type is `E0200`.
  The literal desugars to `str_concat` calls. A hole may contain any
  expression, including string literals and nested interpolated strings (at
  most 16 levels), but no comments or line breaks. Empty holes, unmatched
  braces, more than 256 holes, and use where a constant string is required
  (patterns, `extern` ABI, `unchecked` reasons, test names) are `E0001`.
  Format specifiers `{expr:spec}` are **deferred** and rejected with `E0001`.
  Identifiers starting with `__lang_` are reserved for the compiler.
- Byte string literals `b"..."` for raw bytes (`view u8` / `buf[u8]`).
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
%=` (compound assignment decided in Phase 1), `( ) { } [ ] , ; : :: . .. ->
=> ? ?? @ #`. Exact operator list is frozen with the grammar in Phase 1;
overloading is never allowed.

## §01.7 Limits (initial)

Max file size 256 MiB; max token length 64 KiB; max nesting depth 512;
max identifiers interned bounded by memory budget; exceeding any limit emits
`E0001` with the limit named. These are hard bounds validated by fuzzing.
