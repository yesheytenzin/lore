# 02 — Grammar (skeleton)

The authoritative syntax is `grammar/grammar.ebnf`. This file explains
conventions and the initial grammar layout; it MUST agree with the EBNF and
with the parser (validated by `spec-check` + conformance tests).

## §02.1 Conventions

- Tokens: `IDENT`, `INT`, `FLOAT`, `STRING`, keywords, operators/punctuation.
- `?` optional, `*` zero or more, `+` one or more, `( ... )` grouping,
  `[ ... ]` optional list, `//` comments.
- No newline sensitivity, no automatic semicolon insertion.
- Declarations are order-independent within a module (forward references
  allowed); imports are resolved before declarations.

## §02.2 Top level (draft)

```
file        := import* item*
import      := "pub"? ("import" | "use") import_spec ";"
import_spec := path ("as" IDENT)? | path "::" "*"
path        := IDENT ("::" IDENT)*
item        := attribute* visibility? (fn_decl | struct_decl | enum_decl
             | trait_decl | impl_decl | type_decl | const_decl
             | global_decl | extern_decl | drop_decl | test_decl
             | service_decl | provider_decl)
attribute   := "@" IDENT ("(" IDENT ("," IDENT)? ")")?
visibility  := "pub"
```

Attribute forms in the accepted surface: `@skip`/`@ignore` on test
declarations, `@repr(c)` / `@repr(c, TAG)` on struct/enum declarations
(`ffi.md` §11.2), `@derive(Copy)`, `@derive(Eq)`, or `@derive(Copy, Eq)` on
struct/enum declarations (`06-declarations.md` §06.17), and
`@deprecated` / `@deprecated(REPLACEMENT)` on fn, struct, enum, trait, type,
const, global, and extern declarations (`06-declarations.md` §06.16).
Unknown attributes, wrong targets, duplicate attributes/derive names, and
`@deprecated(NAME)` where `NAME` equals the declaration name are rejected
(`E0001`/`E0002`).

Effect forms (`06-declarations.md` §06.13): `provide_clause` entries are
`path` or `path "=" path`; `service Name { fn op(params) -> Ret; ... }`
declares capability operations and `provider Name : path { fn op(...) { ... } }`
implements them for compile-time substitution. `service` and `provider` are
contextual at item start.

## §02.3 Types (draft)

```
type        := "view" "mut"? type
             | "mut"? type
             | base_type type_args? array_suffix*
base_type   := IDENT | "void" | "bool" | int_type | float_type | "str"
             | "fn" "(" type_list? ")" "->" type
array_suffix := "[" INT? "]"
type_args   := "[" type_list "]"       // brackets chosen for consistency
```

## §02.4 Statements and expressions (draft)

```
block       := "{" statement* "}"
statement   := "fn" ... | decl_stmt | expr_stmt | if_stmt | match_stmt
             | while_stmt | for_stmt | loop_stmt | return_stmt
             | break_stmt | continue_stmt | defer_stmt | test_decl
decl_stmt   := type IDENT ("=" expr)? ";"
return_stmt := "return" expr? ";"
match_stmt  := "match" expr "{" match_arm* "}"
match_arm   := pattern ("if" expr)? "=>" (block | expr) ","?
pattern     := "_" | IDENT | IDENT "(" pattern_list? ")"
             | path ("(" pattern_list? ")")? | literal
pattern_list:= pattern ("," pattern)* ","?
```

Expression precedence follows C (unary, multiplicative, additive, shifts,
bitwise, comparison, equality, logical, assignment); no ternary, no `++`/`--`
(loop forms use explicit update). Exact productions are frozen in Phase 1
and every production must have a conformance test.

## §02.5 Parser error conditions

First syntax error in a module is reported with `E0001`/`E0002` and exact
span; deterministic phase order means at most one diagnostic unless
`--max-errors` requests more. Error recovery never produces bogus semantic
errors; nested/oversized constructs are rejected with limits, never stack
overflow.
