# 05 — Statements and Control Flow

Normative keywords follow RFC 2119. Statements execute in source order inside
blocks; no statement is implicitly reordered. Expressions, evaluation order,
and traps are defined in `04-expressions.md`.

## §05.1 Blocks and scopes

- A block `{ statement* }` introduces a lexical scope. Locals declared in the
  block are visible from their declaration to the end of the block (no use
  before declaration; forward use is `E0100`).
- Items declared at module level are order-independent (`§02.1`); local
  bindings and local `fn` items obey lexical order for their visible scope.
- Scope exit executes, in this order: `defer` blocks in reverse declaration
  order, then `errdefer` blocks when exiting via error propagation, then
  automatic drops in reverse declaration order (`§05.10`, `§07.5`).
- A block used as an expression (`{ expr }`, grammar primary) yields its
  trailing expression value; blocks with no trailing expression are `void`.
  Control flow that exits the block early (`return`, `?`, `break`) makes the
  block value unavailable on those paths. Block expressions are implemented
  in parser/sema/mono and lower across VM and native backends.
- Shadowing an outer local in an inner block is permitted only for non-linear
  values or after the outer value is moved/consumed; shadowing a live linear
  value is rejected (`§07.4`). Shadowing a parameter in the same scope is
  rejected to keep diagnostics unambiguous (reserved detail, register when
  implemented).

## §05.2 Local declarations

- Form: `Type name = expr;` (`grammar.ebnf` `decl_stmt`). The type is
  explicit; there is no `let` type inference and no `:=` (`plan/03-language.md` §1).
- A declaration without an initializer (`Type name;`) is allowed only for
  types that have a defined default initialization rule (planned for
  non-linear, zeroable types) and MUST be definitely initialized on all paths
  before any read (`§07.2`); reading uninitialized state is a compile error.
- The initializer MUST be assignable to `Type` with no implicit numeric
  conversion (`E0200`); arity errors for call initializers are `E0201`.
- Declaring a local with `linear` type moves/borrows according to `§07.4`;
  the binding must eventually be consumed exactly once on every path.
- `mut` on a local binding is not part of the grammar; mutability flows from
  the value's place and borrow mode (`§06.3`). Reassignment requires a
  mutable binding or a path through a `view mut`; the rules are fixed in
  Phase 2 and documented in `§07.3`.
- A local's scope ends at the closing brace; returning a view of a local is
  rejected (`§07.3`).

## §05.3 Assignment

- `place = expr;` assigns a new value to an initialized place, dropping the
  previous value first (drop order `§07.5`). The right-hand side is fully
  evaluated before the drop/store sequence; a trap during RHS evaluation
  leaves the destination unchanged.
- The left-hand side MUST be a mutable place: a local variable, a field
  through a mutable path, an array/slice element through `view mut`, or an
  `unchecked` raw pointer dereference (`§11`). Assignment to an immutable
  place is a type error (`E0200`, detailed ownership code planned).
- Compound assignments `+= -= *= /= %=` are equivalent to reading the place,
  applying the operator (with its trap rules), and storing the result, with
  the place evaluated once. They are implemented and accepted (`§01.6`,
  `tests/conformance/compound_assignment.lore`).
- Assignment of a moved-from local re-initializes it; after reassignment the
  local is valid and may be read again (`§07.2`).
- Assigning to a place while a view of that place is live is rejected
  (`§07.3`), unless the view's last use has already occurred.
- The value of an assignment expression is `void`; using it as a value is
  `E0200`.

## §05.4 `if`/`else`

- `if cond { ... } else if cond2 { ... } else { ... }` evaluates `cond` as
  `bool` (no truthiness, `§04.4`).
- Exactly one branch executes; branches may be blocks or nested `if`. An
  `else` block is optional; an `if` without `else` has type `void`.
- Both branches of an `if` used in expression position MUST produce the same
  type (or never diverge); otherwise `E0200`. Diverging branches (`return`,
  panic/trap, infinite `loop`) unify with any type.
- Conditions containing `defer` scope side effects keep the enclosing block
  semantics; each branch is its own scope for drops/defer.
- Multiple conditions (`if a && b`) are written with short-circuit operators;
  there is no pattern-matching `if` in the initial grammar.

## §05.5 `while`

- `while cond { body }` evaluates `cond` (a `bool`) before each iteration; the
  body executes while true. The condition's side effects are sequenced once
  per iteration.
- `break` exits the nearest enclosing loop; `continue` starts the next
  iteration (condition re-evaluated). Labeled loops and labeled
  `break`/`continue` are implemented (`§05.12`).
- Loop contracts `invariant expr` and `decreases expr` are specified for
  per-iteration checking once the loop-contract grammar extension lands
  (`§13.1`); the `decreases` expression must be a well-founded integer
  measure supplied by the user. Function-level `invariant`/`decreases` are
  implemented; loop-level clauses remain planned.
- Values moved inside a loop body require re-initialization on each path
  before the next iteration if used again (`§07.2`); the borrow checker
  models each iteration conservatively.
- `while` has type `void`; `break` does not carry a value in the initial
  language.

## §05.6 `for`

- `for x in expr { body }` iterates over a finite sequence as provided by the
  collection/iterator protocol defined in the stdlib (`§18.7`); `x` is bound
  per iteration and is a move or view according to the iterable's documented
  ownership mode.
- The iterable expression is evaluated once; iteration order is the
  iterable's documented deterministic order (arrays and slices in index
  order). Hidden allocation is forbidden (`plan/03-language.md` §2.1).
- The loop variable's scope is the body only. `break`/`continue` follow
  `§05.5`. Drops for per-iteration temporaries run at the end of each
  iteration in reverse declaration order.
- The iterator protocol places no hidden trait objects and no dynamic
  dispatch; iteration is static (`§06.8`). Malformed iterables are `E0200`.

## §05.7 `loop`

- `loop { body }` repeats until a `break` exits. A `loop` with no reachable
  `break` has type "never" and may unify with any expected type.
- `loop` is the explicit unbounded loop; preference for `while`/`for` when a
  condition or iterable exists is a style lint (reserved, not registered).
- `break`/`continue` follow `§05.5`; a `loop` used as an expression returns
  the value of its `break` only if the value-carrying break extension is
  later accepted (currently deferred).

## §05.8 `match`

- `match scrutinee { arm* }` evaluates `scrutinee` once and selects the first
  matching arm in source order. Arms have syntax
  `pattern [if guard] => (block | expr) [,]` (`grammar.ebnf`).
- Patterns: wildcard `_`; binding identifier; integer, float, bool and string
  literals (string escapes are decoded; equality is deterministic byte length
  and byte content); path/variant patterns `Enum::Variant` optionally followed
  by a parenthesized payload pattern list `Enum::Variant(p1, ..., pn)`; and
  positional struct patterns `Struct(p1, ..., pn)` naming the struct and its
  fields in declaration order. All forms nest arbitrarily (including struct
  patterns inside enum payloads and vice versa). A path pattern without
  `(...)` matches only the variant tag; with `(...)` the sub-pattern count
  MUST equal the variant's payload arity (`E0201`) and each sub-pattern is
  checked against the corresponding payload type (`E0200`). A struct pattern
  MUST supply exactly one sub-pattern per declared field (`E0201`), each
  checked against the field type (`E0200`), and the struct name must resolve
  to a visible struct (`E0100`). Float literal patterns compare with IEEE
  equality (`NaN` never matches; `-0.0` equals `0.0`); an `f32` suffix narrows
  the literal to `f32` before comparison, and float patterns require an
  `f32`/`f64` scrutinee (`E0200`). Payload and struct-field bindings are
  immutable fresh locals scoped to the arm guard/body; duplicate bindings in
  one pattern are rejected (`E0100`) and linear payload bindings must be
  consumed on every arm exit (`E0303`/`E0304`). A binding pattern moves or
  borrows the matched value according to
  the scrutinee's ownership mode; binding by value of a non-`Copy` scrutinee
  moves it and is valid only when no later arm can observe it. Concrete
  Option/Result-shaped enums (`Option::Some(x)`, `Result::Ok(x)`,
  `Result::Err(e)`) and the prelude `OptionI32`/`ResultI32` shims are
  supported; generic `Option[T]`/`Result[T,E]` enums monomorphize to concrete
  enum instances whose payload construction and binding patterns are checked
  and executed across VM/direct/ARM64/fast/LLVM.
- Guards (`if expr`) are `bool` and are evaluated only after the pattern
  matches, in arm order; a side-effecting guard is permitted but its effects
  are sequenced and deterministic.
- Exhaustiveness: a `match` used as a statement or expression MUST be
  exhaustive over the scrutinee's type unless it has an irrefutable wildcard
  or binding arm. Non-exhaustive match is a compile-time error (reserved
  diagnostic detail; register with feature). Reachability: an arm after an
  irrefutable arm is flagged (reserved lint/error).
- Exhaustiveness checking is syntactic over declared enum variants
  (including guards not counted as covering a variant) and refined variants
  when contracts are present; no row-polymorphism or open-world matching.
- Match arm bodies that produce values must unify to the expected type
  (`E0200`); `void` arms are allowed only when the match is a statement.
- Destruction of matched payloads obeys `§07.5`; a moved payload is not
  dropped again at scope exit, only the unmatched/remaining parts are.
- Match ordering and diagnostics are deterministic; arm spans are primary,
  scrutinee type span secondary.

## §05.9 `return`, `break`, `continue`

- `return expr?;` evaluates `expr` if present, checks it against the
  function's declared return type (`E0200`), then runs cleanup (`defer`,
  `errdefer` if appropriate, drops) in `§05.1` order before returning to the
  caller.
- `return` without an expression is valid only in functions returning `void`
  or when the function has no return type; mismatch is `E0200`.
- `break;` and `continue;` exit/continue the nearest enclosing loop
  (`while`, `for`, `loop`); using them outside a loop or inside a
  `defer`/`drop` body is rejected (`E0001`). `break`/`continue` MUST run
  scope cleanup for exited scopes.
- `?` early return (`§04.9`) follows the same cleanup path as `return`.
- `return`/`break`/`continue` in a `defer` block are rejected: defer bodies
  cannot transfer control outward (`§05.10`). `return` inside `errdefer` is
  also rejected.
- Unreachable statements after a guaranteed-exit statement are rejected or
  linted (see `§05.13`); the compiler MUST not silently drop side-effecting
  unreachable code without a diagnostic.

## §05.10 `defer` and `errdefer`

- `defer { ... }` schedules the block to run exactly once when the enclosing
  scope exits normally or via `return`/`break`/`continue`/`?`/panic-free
  error return, after the statement that declared it has completed.
- `errdefer { ... }` runs only when the scope exits through an error path:
  `?` propagation returning `Err`/`None` or explicit error-return control
  flow. Normal `return` of a success value does not run `errdefer`.
- Multiple defers execute in reverse declaration order (LIFO). `errdefer`
  blocks execute before normal `defer`/drop cleanup when both apply to the
  same scope exit, or in a single LIFO order over declaration; the choice is
  fixed as: all `defer` and `errdefer` blocks run together in reverse
  declaration order, with an `errdefer` skipped on non-error exits. This
  order is normative and tested.
- Defer blocks MUST NOT: `return`, `break`, `continue`, propagate `?` outward,
  capture a view whose origin is being destroyed in the same scope without
  moving ownership into the defer, or consume a linear value owned by the
  scope unless the defer is the designated consumer (`§07.4`).
- Moving a linear resource into a `defer` block is permitted and is the
  canonical cleanup pattern; the borrow checker treats the capture as a move
  at defer declaration time and forbids use after.
- A trap (defined runtime failure) does not run normal defers in the
  initial runtime model unless the profile explicitly supports panic
  unwinding; cleanup on trap is NOT guaranteed and code MUST NOT rely on it.
  This is documented as abort-on-trap (`§08.3`).
- Implementation status: the VM, IR verifier/lowering, and all native
  backends (direct x86-64, ARM64, fast dev, LLVM) implement `defer` cleanup on
  normal fallthrough, `return`, `break`, and `continue` (including nested and
  labeled-loop exits) by lowering cleanup into existing IR jumps/labels.
  `errdefer` blocks run in the same LIFO order on `?` error propagation and
  explicit `return` of an `Err`/`None` value, and are skipped on normal
  returns; the VM and IR lowerings emit identical cleanup order. A limited
  deterministic `drop Type { ... }` form (concrete non-generic struct/enum
  targets, `self` bound to a copy of the dropped value with exclusive mutable
  access in the drop body) also runs after defers in reverse declaration
  order on every non-trap scope exit. Drop ownership is tracked with
  deterministic drop flags in VM and all IR backends: locals and `move`
  parameters drop only while live, reassignment drops the previous value
  before storing the new one, moved-from values (implicit non-`Copy` moves,
  explicit `move`, `move` parameters, returns) are not dropped again, and
  discarded expression-statement temporaries of drop type are dropped at
  statement end. Struct, enum, and fixed-array aggregates may contain
  drop-typed fields/payloads/elements; destroying an aggregate runs its own
  drop body (if declared), then destroys contained fields in declaration
  order, active enum variant payloads in declaration order, and array
  elements in ascending index order. Struct/tuple fields support partial
  moves at any nesting depth: moving a field leaves the remaining fields
  live and they drop deterministically later; overwriting a live field drops
  the old value before storing the new one and resets its nested flags;
  overwriting a whole field/local reinitializes the subtree. Fixed-array
  elements also have independent liveness flags: moving an element with
  `move arr[i]` or an implicit move clears only that element's drop
  obligation (constant and runtime indices supported), overwriting an element
  drops the old value unless it was already moved out and resets its nested
  flags, moving fields/nested arrays inside array elements is supported, and
  dropping the array later runs remaining live elements in ascending index
  order. Match by value on a drop-containing struct/enum consumes the
  scrutinee: bound fields/payloads (including partial moves inside bound
  aggregate, tuple, or array values) become owned arm-scoped drop obligations
  (dropped in reverse binding order at arm exit unless moved out), unbound
  wildcard/tag-only fields/payloads are dropped when the arm is selected
  before its body, a failed guard leaves the scrutinee untouched for later
  arms, non-matching branches/discarded arm expression temporaries drop
  normally, and a no-arm match drops the scrutinee before failing closed.
  Concrete generic aggregate instantiations containing drop-typed
  fields/payloads and drop declarations for concrete generic instantiations
  are supported. The ownership checker validates drop bodies with an
  exclusive `self` receiver (borrow conflicts are `E0302`; moving or
  overwriting `self` is `E0200`). Unsupported drop shapes fail loudly with
  `E0200`: drop declarations on generic templates without concrete
  arguments, recursive drop bodies, by-value recursive aggregate drop
  targets, generic aggregate templates with concrete drop fields/payloads,
  `copy` aggregates containing drop-typed fields/payloads, globals/constants
  of drop type, partial moves from a type (or intermediate field type) with
  its own `drop` body (including fields of an array element with its own
  `drop` body), partial moves from temporaries or non-local aggregates,
  partial moves of linear aggregates, overwrites through
  views/`Box`/non-local roots, place arguments to drop-typed aggregate
  fields/array elements without explicit `move`, iteration over drop-typed
  array elements, `?`/`??` over drop-containing values, `Box` of drop-typed
  values, matching a drop-typed field/element by value, passing a temporary
  drop value to a borrowed parameter, and flag-state shapes exceeding the
  partial-move bound. A runtime-indexed element move conservatively marks
  the owning aggregate as partially moved in the static ownership state until
  whole reassignment; element overwrites remain allowed.
- Defer body diagnostics use the span of the defer statement and the
  enclosing function frame; trap frames inside a defer report the defer's
  source span.

## §05.11 `goto` (deferred)

- `goto` is NOT in the initial grammar and is deferred; the parser rejects it
  explicitly with `E0001` ("goto is deferred and not supported by the
  grammar"). If accepted later it
  would be restricted to function-local labels with no jumping into a scope
  with initialized values, no crossing of `defer`/`unchecked` blocks, and no
  backward jumps over variable declarations. It MUST NOT bypass linear
  consumption or drop obligations.
- Until then, structured control flow (`if`, `while`, `for`, `loop`,
  `match`, early `return`) is the only control transfer. `break`/`continue`
  handle loop exits.

## §05.12 Labeled loops

- A `while`, `for`, or `loop` statement may be prefixed with a loop label:
  `label: while cond { ... }`, `label: for x in xs { ... }`, or
  `label: loop { ... }`. The spec's legacy sigil spelling (`'label: while ...`)
  is also accepted; the label itself is an ordinary identifier.
- `break label;` and `continue label;` target the enclosing labeled loop with
  that identifier, skipping any inner loops. Unlabeled `break`/`continue`
  target the innermost enclosing loop.
- Labels MUST be unique among active enclosing loops (sibling loops may reuse
  a label); duplicate active labels, unknown labeled targets, and a label
  before a non-loop statement are rejected with `E0001`.
- Leaving a loop via `break`, `continue`, or a labeled jump to an outer loop
  MUST run the deferred cleanup (`defer`/`errdefer` rules of §05.10) for every
  exited block/loop scope in LIFO order, then transfer to the target loop.
- `goto` and arbitrary statement labels remain deferred (`§05.11`).

## §05.13 Guaranteed return and reachability

- A non-`void` function MUST return on every reachable control-flow path
  (explicit `return`, `?` early return typed compatibly, or a diverging
  expression/statement such as `loop` with no break). Otherwise the compiler
  reports a missing-return error (reserved diagnostic detail; register with
  feature).
- A `void` function may fall off the end; implicit return of `void` is
  well-defined and runs scope cleanup.
- Statements after a guaranteed-exit statement in the same block are
  unreachable; the compiler reports the registered lint `W0104`
  (`unreachable_code`, `diagnostics.md`) rather than silently discarding them.
- Exhaustiveness of `match` and loop/divergence analysis determine "never"
  paths: `match` with all arms diverging is a guaranteed exit; `if`/`else`
  where both branches exit is a guaranteed exit.
- `main` has the entry rules in `§06.14`: it may return `void`, an integer
  exit status, or a `Result`/error type processed by the runtime.

## §05.14 Statement diagnostics and limits

- Syntax errors in statements use `E0001`/`E0002` with exact spans
  (`02-grammar.md` §02.5). Unknown names use `E0100`.
- Wrong condition types, mismatched branch/arm/return types are `E0200`;
  wrong call argument counts in expressions are `E0201`.
- Unreachable code is reported as registered lint `W0104`. Remaining
  statement semantics without a dedicated registered code (missing return,
  invalid defer capture, non-exhaustive match) use `E0200` where the current
  implementation diagnoses them or are reserved and MUST be added to
  `spec/diagnostics.md` with conformance tests before a dedicated code is
  emitted. Break/continue outside a loop and control flow in `defer`/`drop`
  use `E0001`.
- Parser/checker limits (nesting depth 512, bounded block size) apply per
  `§01.7`; exceeding them emits `E0001` with the limit named, never stack
  overflow.
- Statement checking order is deterministic (source order, then nested
  scopes), satisfying the single-diagnostic-by-default rule in `§08.5`.
