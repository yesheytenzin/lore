# Tuples

Tuple types and values are implemented end-to-end across the parser, type
checker, monomorphizer, ownership checker, typed IR, VM, direct x86-64,
fast-dev, direct/fast AArch64, LLVM, IR/IR-JSON/asm/object/ELF emission, and
compact layout.

## Syntax

```lore
(i32, bool) t = (3, true);     // tuple type and literal
i32 n = t.0;                   // numeric element access (.0, .1, ...)
(i32, (bool, str)) x = (1, (true, "ok"));
x.1.1                          // chained element access
match t { (a, b) => { ... } }  // tuple pattern destructuring
```

- Tuple types and literals require at least two elements. `()` / `(T,)` and
  `(a,)` are rejected with `E0001`; `(T)` and `(a)` are parenthesized
  type/expression forms.
- Tuple element types cannot be `void` or views (`E0200`).
- Tuple element indices are decimal, have no suffix or leading zeros, and are
  checked against arity (`E0201`). Named fields on tuples are `E0100`.
- Tuple patterns require a tuple scrutinee of matching arity (`E0200`/`E0201`).
- Adjacent tuple indices such as `t.1.0` are accepted; the lexer tokenizes the
  numeric tail after `.` as a float literal, and the parser splits it into the
  corresponding chained tuple indices.

## Type and value semantics

- Tuple types are structural (`(i32, bool)` equals `(i32, bool)`), and distinct
  from nominal structs/enums and tuples with other arity/element types.
- Element evaluation order is left-to-right; layout and field order are
  deterministic (`0..N-1`). `--layout=compact` keeps logical tuple indices
  stable while compacting physical storage.
- A tuple is `Copy` implicitly iff every element type is `Copy`; a tuple with a
  linear element is linear, and all other tuples move by value (`E0301`
  use-after-move is enforced). Tuple fields participate in deterministic drops
  recursively, including independent per-element drop flags for partial moves
  (`S x = t.0` / `move t.1`) and element overwrites (`t.1 = S(...)` drops the
  old live element), and generic/nested tuple values are monomorphized like
  generic structs.
- `==`/`!=` are structural for tuples whose elements are all `bool`, numeric,
  `str`, or recursively comparable tuples, comparing left-to-right. Ordering
  (`<`, `<=`, `>`, `>=`) on tuples and equality on tuples containing other
  aggregates are rejected with `E0200` (no implicit nominal aggregate
  equality).
- `t.i = v`, nested field/element assignment, tuple parameters/returns,
  generic tuples, arrays/structs containing tuples, and destructuring in
  `match`/guards all lower through the existing aggregate IR operations.

## Implementation notes

Tuples are represented internally as generated generic struct templates named
`__lang_tupleN` (located in the reserved `__lang_` compiler namespace) with
fields `"0"` .. `"N-1"`, prepared once per module AST before sema/mono. The
monomorphizer instantiates concrete tuple structs like any other generic
aggregate, so equality lowering in IR uses element extraction plus scalar/str
`eq` operations and every native backend inherits aggregate ABI/layout/drop
handling. Tuple literals lower to `struct.new`; `.i` to `struct.get/set`;
tuple patterns lower to positional `struct.get` matching.

## Limitations

- Variadic tuple/function forms, closures/capturing values, and tuple
  impl/trait methods beyond the normal structural type are outside this
  feature (non-capturing function values are covered in `docs/fn-values.md`;
  see task #36).
- Structural equality is intentionally limited to the comparable element set
  above; there is no derived `Eq`/`Ord` for tuples.
- Tuple diagnostics use the structural rendering `(T1, T2)`; generated template
  names are internal and reserved (`E0100` if declared by user source).
