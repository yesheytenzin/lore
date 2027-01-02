# 07 — Memory, Ownership, and Safety Model

Normative keywords follow RFC 2119. This file expands `03-types.md` §03.3 and
`plan/06-safety.md` into rules with examples. All checks are per-definition,
local, and linear-time (no global constraint solving, no lifetime annotations
in ordinary source).

## §07.1 Values and `Copy`

- Every value is either a **value type** stored inline (primitives, structs,
  enums, fixed arrays, tuples) or an **owned buffer/string/container**
  (`str`, `buf[T]`, `Vec[T]`, selected stdlib types) whose header is a value
  and whose storage is owned.
- Moves transfer ownership of the value (bit-copy of header plus ownership
  state in the type system); there is no hidden clone, deep copy,
  allocation, or reference counting (`plan/03-language.md` §2.1).
- `Copy` is opt-in for small trivial types: a named type may be marked/derived
  `Copy` only if all fields are `Copy`, it has no `drop` declaration, and no
  linear resource fields. The bounded `@derive(Copy)` form (`§06.17`) validates
  these rules strictly and fails with `E0200` on ineligible fields or targets.
  Primitive scalars (`bool`, integers, floats) and `fn(...)` pointers are
  `Copy`; `str`, views, containers, and linear resources are not `Copy`.
  Tuple types have no declaration to annotate, so a tuple is `Copy` implicitly
  iff every element type is `Copy`; otherwise it moves by value. A tuple
  containing a linear element is linear.
- Passing/copying a `Copy` value copies its bits; original remains usable.
  Passing/copying a non-`Copy` value moves it (`§07.2`).
- Struct/enum/tuple layout is deterministic for a given compiler build and
  target; release-only field reordering/niche packing (`§12.5`) MUST preserve
  semantics and be reflected consistently in the runtime layout metadata.
  Tuple elements are ordered `0..N-1` and compact layout keeps logical tuple
  indices stable. Moving/copying a tuple copies or transfers all elements;
  dropping a tuple drops its elements recursively in element order under the
  deterministic aggregate cleanup rules.

## §07.2 Moves, initialization, and use-after-move

- A binding becomes **moved** when its value is transferred by `move x` at a
  call, returned, assigned into another place, captured by a `move` value in
  a `defer`, or matched by value. After a move the old binding MUST NOT be
  read or moved again until reassigned (`E0301` `use_after_move`, registered
  and implemented). Reading a moved value or branching on it is a compile
  error with the move span and use span (dual spans).
- Reassignment to a moved local re-initializes it; conditional moves require
  re-initialization on the path before any later use (definite-initialization
  analysis over the CFG). Joining branches where one branch moved and the
  other did not marks the variable uninitialized on that merge; using it is
  an error unless both paths reinitialize.
- Variables MUST be definitely initialized on all paths before a read; an
  uninitialized declaration without an initializer creates an
  uninitialized state that requires assignment before use (`§05.2`).
- Moving out of a place partially moves fields: a struct with some fields
  moved retains the unmoved fields; using the whole struct after a partial
  move is rejected, while accessing the unmoved fields is allowed. Moving
  synchronously out of an array element is restricted to `Copy` types or
  explicit replacement with a new value.
- Moving a `linear` value is the only way to consume it (`§07.4`); moving a
  non-linear value transfers its drop obligation to the destination.
- Moves are not observable at runtime as writes to the source; debug builds
  MAY poison moved slots, but release behavior MUST match parity tests
  (`plan/06-safety.md` §6).

## §07.2a Indirection with `Box[T]`

`Box[T]` is an owned, non-null heap cell holding a `T`. It is not `Copy`:
moving a `Box[T]` transfers ownership and the source binding becomes moved
(`§07.2`). `box(v)` creates a box initialized with `v`; `*b` reads the cell
and `*b = v` (including nested field/index paths rooted at a dereference)
writes it; `box_free(b)` consumes the box and releases its storage. A box MUST
NOT be used after `box_free` or after being moved (`E0301`). `Box[void]` and
boxes of view types are invalid (`E0200`). Because the box handle is
pointer-sized, a `Box[T]` field or payload breaks by-value aggregate recursion;
direct or mutual recursive aggregates without indirection remain errors
(`E0200`).

## §07.3 Origins and views (no lifetime syntax)

- A view (`view T`, `view mut T`, `view [T]`, `view mut [T]`, `str`) carries
  an **origin**: the place or allocation it borrows, plus a loan kind
  (shared read vs exclusive write). Source code writes types without lifetime
  parameters; the compiler tracks origins internally.
- Creating a view borrows the origin: `let`-style local declaration
  `view T v = &x;` (or borrow expression per grammar) records the loan. The
  loan is **live from the borrow expression to the last use of the view**
  (NLL-style backward liveness over the local CFG).
- Safety rules:
  - While a read loan on origin `x` is live, writing to `x` or taking an
    exclusive loan of `x` is rejected.
  - While an exclusive loan on `x` is live, any other read/write/loan on `x`
    is rejected (exclusive access for the duration of the loan).
  - A view MUST NOT outlive its origin: returning a view of a local, storing a
    view in a struct/enum/array that escapes the origin's scope, or returning
    a view whose origin is a temporary local is rejected.
  - Storing a view in a field/payload is permitted only when the origin is a
    parameter/global/arena that provably outlives the container at every use;
    checked lexically against the container's scope.
- Return-origin rules: a function may return a view only if the view's origin
  is (a) a parameter of the function (with the borrower obligation propagated
  to the caller), (b) a global/static with program lifetime, (c) an arena
  allocation whose region outlives the return, or (d) a temporary created
  inside the function only if the function also returns ownership of the
  owning container (self-referential/move-out forms are deferred; the default
  is rejection). The single-origin return rule may allow returning a view
  derived from one parameter; multi-origin returns require an explicit
  escape-hatch annotation `'a` (kept minimal, only when inference is
  ambiguous at a function boundary, `plan/03-language.md` §2.2).
- Views are non-owning; they MUST NOT be dropped as owners, MUST NOT escape
  into `Send` tasks unless `Share` allows it (`§07.7`), and cannot be
  mutated through a read view. Creating a `view mut` from a mutually borrowed
  path is checked by the same loan rules.
- Example (rejected):
  ```lang
  fn bad() -> view i32 {
      let x: i32 = 1;
      view i32 v = &x;
      return v; // error: view of local `x` escapes
  }
  ```
- Example (accepted):
  ```lang
  fn head(view [i32] xs) -> view i32 {
      return &xs[0]; // origin is parameter `xs`
  }
  ```
- Explicit `'a`-style escape-hatch syntax is only allowed where the feature
  matrix marks it accepted; until then, ambiguous multi-origin returns are
  rejected with a diagnostic suggesting restructuring.
- Diagnostics MUST include the borrow-creation span, the conflicting-use or
  escape span, and an origin note ("view of `x` declared here"), plus a fix
  suggestion when practical (`.clone()` for owned data, `mut`, restructure).
  Suggested fixes are tested for round-trip (`plan/04-compiler.md` §3.5).
- Implementation status: non-null borrowed views `view T` / `view mut T`
  and slice views `view [T]` / `view mut [T]` (also spelled `T[]` for the
  read-only slice) are accepted by the frontend, type-checked with
  sized-to-unsized slice coercion plus `view mut` -> `view` weakening at
  initializer/assignment/argument/return sites, and enforced by the
  ownership/origin checker (`E0302` borrow conflicts, Box free/move while
  borrowed, and mutation through a read view; `E0305` escape of a
  local/temporary or by-value-parameter origin). View storage in struct
  fields/enum payloads is rejected with `E0200`. The VM executes `&place` /
  `&mut place` (including field and index lvalues), `*view` reads/writes,
  view parameters/returns and bounds-checked slice indexing (`R0001`);
  runtime checks trap `R0007` for dangling/invalid views (dead frame token or
  freed Box) and `R0008` for mutation through a read-only view. Native
  backends (direct x86-64, fast-dev, direct/fast ARM64, LLVM) enforce the
  same `R0001`/`R0007`/`R0008` checks using 32-byte view descriptors with
  owner tokens and Box liveness headers. Functions containing view/pointer
  alias operations are excluded from scalar optimizer passes; alias-free
  functions in the same module still optimize. See `docs/views.md`.
- Implementation status: nullable raw pointers `ptr[T]` with
  `ptr_null[T]()`, `&place` coerced to `ptr[T]`, `*p` load/store and
  field/index paths, and `p +/- n` arithmetic (inside `unchecked` only).
  Raw pointer operations outside `unchecked` are `E0207`; null dereference
  traps `R0005` on the VM and all native backends. See `docs/pointers.md`.

## §07.4 Linear types

- A `linear` type (or a type containing a linear field) must be **consumed
  exactly once on every exit path**: by `move` to a function/parameter,
  explicit consumption builtin, or transfer into a `defer`/container that is
  consumed. Forgetting to consume is a compile error (`E0303`
  `linear_unconsumed`); double consumption is a compile error (`E0304`
  `linear_double_consume`). Both codes are registered and implemented.
- Linear values cannot be `Copy`, captured by shared reference, dropped
  implicitly, or stored in a scope that exits without consuming them. The
  checker computes consumption state over the CFG and joins branches: a
  branch that consumes on one path and not on another is rejected unless the
  other path returns/diverges before scope exit.
- `Task`, `Channel` ends, `MutexGuard`, `Fd`, and scope handles are linear
  (`plan/03-language.md` §1); `defer` is the canonical way to guarantee
  cleanup on error and normal paths. Implemented `MutexGuard[T]`/
  `RwLockGuard[T]` values are local-only linear guards (`E0307`
  `linear_escape` rejects copy/move/escape/reassignment), consumed exactly
  once either by explicit `*_guard_unlock` or automatically by scope
  drop-unlock; a second use or unlock is `E0304`.
- Linear payloads inside enums/structs inherit consumption requirements:
  matching by value consumes the matched payload; dropping an enum with a
  linear payload is rejected unless `drop` explicitly consumes the payload
  in its body (drop can consume linear fields only under the linear rules).
- Error-path propagation (`?`) and `break`/`continue` MUST preserve linear
  obligations; consuming a linear value only on the success path is an
  error unless the error path also transfers/consumes it (`errdefer` or
  explicit move into an error-reporting helper).

## §07.5 Drops and defer ordering

- Non-linear types with a `drop` declaration are destroyed deterministically
  when their scope exits (normal, early `return`, `?` error, or loop control
  transfer), once per initialized value, in **reverse declaration order**.
- Scope-exit order is normative:
  1. If exiting via an error path, `errdefer` blocks run in reverse
     declaration order among themselves; normal `defer` blocks always run
     (on every exit).
  2. Full LIFO order across `defer` and `errdefer` declarations: blocks run
     in reverse declaration order; an `errdefer` is skipped on non-error
     exits (`§05.10`).
  3. Automatic drops of locals/temporaries that remain initialized run after
     the defer blocks, in reverse declaration order, each running its `drop`
     body once.
- Values moved out before scope exit are not dropped by the source scope;
  the destination owns the drop obligation. Match arms drop unmatched
  payload parts; conditional initialization uses drop flags deterministically
  (debug builds may assert double-drop).
- Traps abort without guaranteed drop execution unless the build profile
  explicitly documents unwinding; safe code MUST NOT rely on cleanup across a
  trap (`§05.10`, `§08.3`).
- Drop bodies MUST be infallible (no error propagation/trapping) and MUST NOT
  access values already dropped earlier in the same scope; borrow checking
  of drop bodies enforces exclusive access to `self` only.
- Implementation status: the VM and all native backends share the
  deterministic cleanup order — all `defer`/`errdefer` blocks of exited
  scopes in LIFO declaration order (with `errdefer` only on error exits),
  then all remaining automatic drops in reverse declaration order across
  fallthrough, `return`, `?`, `break`, and `continue`. Concrete drop types
  (structs, enums, fixed arrays, their nested aggregates, and concrete
  monomorphized generic aggregate instantiations) are tracked with
  deterministic hidden liveness flags: locals and `move` parameters are live
  after initialization, overwrite assignments drop the old live value before
  storing the new one, and moves (explicit `move`, implicit non-`Copy`
  local/assignment/return moves, and `move` parameters) clear the source flag
  so the destination owns the drop obligation. Struct and tuple fields have
  independent per-field drop flags to arbitrary nesting depth: moving a field
  leaves the remaining fields live and dropping the aggregate later runs only
  the unmoved fields in deterministic field order; overwriting a field drops
  its old live value (skipping if already moved) and reinitializes its nested
  flags; overwriting a whole field or local resets the subtree/live flags.
  Fixed-array elements have independent per-element liveness flags (including
  nested array dimensions and struct fields inside elements): moving an
  element with `move arr[i]` or binding/moving it implicitly clears only that
  element's drop obligation, constant and runtime indices are supported,
  replacing an element drops its old live value unless it was moved out and
  resets that element's nested flags, and dropping the array later runs only
  the remaining live elements in ascending index order. A runtime-indexed
  element move conservatively marks the owning aggregate as partially moved
  in the static ownership state until whole reassignment (element overwrites
  remain allowed; further element reads are rejected), while the runtime
  liveness flags track the exact moved element. Discarded
  expression-statement temporaries of drop type are dropped at statement
  end. Drop bodies receive an exclusive mutable `self` copy validated by the
  ownership checker (`E0302` borrow conflicts, `E0200` move/overwrite of
  `self`). Nested aggregate fields, enum payloads, and fixed arrays
  containing drop types are destroyed recursively in deterministic
  field/payload/ascending-element order after any owner drop body. Match by
  value on a drop-containing struct/enum consumes the scrutinee; bound
  fields/payloads (including partial moves/overwrites within bound aggregate,
  tuple, or array values) drop at arm exit in reverse binding order unless
  moved out, unbound wildcard/tag-only parts drop when the arm is selected,
  failed guards leave the scrutinee owned by the match, and a no-arm match
  drops the scrutinee before failing closed. Generic aggregates whose
  concrete monomorphized fields or payloads need drop are supported, and
  `drop` declarations may target concrete generic instantiations such as
  `drop Box[i32]` with a body over that instantiation's fields/payloads.
  Loud `E0200` rejection covers generic drop declarations on a generic
  template without concrete arguments, generic aggregate templates with
  concrete drop-typed fields/payloads, `copy` aggregates containing drop
  fields, recursive drop bodies, globals/consts of drop type, partial moves
  from a type with its own `drop` body or through an intermediate type with
  its own `drop` body (including moving a field out of an array element with
  its own `drop` body), partial moves from temporary/non-local aggregates,
  partial moves of linear aggregates, overwrites through
  views/`Box`/non-local roots, non-`move` place arguments into drop-typed
  aggregate fields/elements, iteration over drop elements, `?`/`??` over
  drop-containing values, `Box` of drop types, matching a drop-typed
  field/element by value, temporary drop values passed to borrowed
  parameters, and flag-state shapes exceeding the partial-move bound.

## §07.6 Arenas and regions

- An arena/region is an owning allocator value (stdlib `core::Arena`,
  `plan/03-language.md` §6) that allocates values/views with a known origin:
  the arena. Views into arena storage are valid while the arena is live and
  not reset; dropping or resetting the arena invalidates all such views
  (checked by origin liveness, so a view cannot be used after arena reset).
- Arena allocation is explicit (`arena.alloc(value)` / `push`); no hidden
  allocation is inserted by the language. Regions are nested lexically and
  freed as a unit when the arena/drop runs, giving predictable cost and peak
  memory (`plan/02-targets.md` §1.3).
- An arena is `Send` when its element/value type is `Send` and no live views
  escape across threads; otherwise it is not `Send`. Sharing arena storage
  across threads requires `Share`-compatible immutable data or external
  synchronization.
- Returning a view into a local arena is rejected unless the arena itself is
  returned/moved together with the view (self-referential bundles are
  handled by explicit bundle types in stdlib, not implicit).

## §07.7 `Send` and `Share`

- `Send`: a value of a `Send` type may be *moved* across a thread/task
  boundary (e.g., into a task spawned by `tasks`/`scope`). `Share`: a value
  of a `Share` type may be *shared immutably* across threads (borrowed by
  multiple tasks concurrently).
- Auto-derivation: a struct/enum is `Send` if all fields/payloads are `Send`;
  `Share` if all fields/payloads are `Share` and immutable. Primitives are
  `Send + Share`; `str` is `Send + Share` (immutable bytes); raw pointers and
  `unchecked` handles are neither unless explicitly wrapped in a proof-gated
  `unchecked impl` (`plan/03-language.md` §2.4).
- `linear` handles (`Fd`, `Task`, `MutexGuard`) are `Send` where the API
  documents ownership transfer; `MutexGuard` is not `Share`. Views are
  `Send`/`Share` only if their origin type is and the loan cannot outlive the
  crossing; by default a view containing a mutable loan is not `Send`.
- Explicit opt-out/opt-in impls are only via
  `unchecked "reason" [requires cond] impl ...` with a documented invariant
  and a test; audit records them (`§07.10`). Plain built-in `Send`/`Share`
  marker impls are checked structurally under their generic bounds (including
  generic and bounded blanket impls) and cannot bypass the structural rules;
  unbounded or unsound marker impls fail with `E0200`. An `unchecked impl` is
  restricted to `Send`/`Share` marker impls (or user traits with a `Send` or
  `Share` supertrait), requires a non-empty reason string, may carry one pure
  boolean `requires` precondition, rejects a bare generic parameter target
  (`impl[U] Send for U`), and only bypasses the marker opt-in check; its
  method bodies remain fully checked, so unsafe operations inside them still
  require a local `unchecked` block.
- `scope`/task spawn requires argument/return types satisfying the required
  `Send`/`Share` bounds; failure is a compile-time type diagnostic (`E0200`
  for non-`Send`/`Share` spawn/channel payloads, generic instantiations, and
  invalid marker impls in the current implementation). Generic parameters
  satisfy `Send`/`Share` only through declared bounds (including trait
  supertraits), and aggregate/generic checks substitute type arguments and
  fail closed on raw pointers, views, function types, and trait objects.

## §07.8 No GC, no RC, no hidden allocation

- The language has NO tracing garbage collector and NO implicit
  reference-counting (`Rc`/`Arc`) in the default model. Optional explicit
  handles in stdlib (e.g., `Shared`/`Arc`-like with documented atomics) are
  library types with explicit clone/drop semantics, not language defaults.
- No hidden allocation may occur in operators, copies, closures, iteration,
  formatting, or calls; `buf[T]`, `Vec[T]`, `str`, and arenas expose their
  allocation explicitly. `str` inline small-string optimization (≤ 23 bytes)
  is layout, not hidden allocation.
- Cost model (`§07.9`) is part of the spec: `lang` optimizations cannot
  insert heap allocation or reference counting to satisfy safety.

## §07.9 Cost model

- Moves are zero-cost in release except where ownership state affects drops
  (conditional drop flags); `Copy` is bit-copy. Borrows/views are pointer +
  length/origin metadata; creating a view does not allocate.
- Drops are static calls to the type's drop impl; no dynamic destructor
  search or RTTI. Linear consumption is a static obligation with no runtime
  cost beyond the explicit move/transfer API.
- Bounds/overflow/contract checks may be elided only via proof-backed
  analysis (`§13`, `§12.3`); when retained they trap with registered codes
  and predictable cost. Debug builds may add sentinels/poisoning, release
  builds MUST NOT.
- The cost model and results are validated by the production benchmark suite
  (`plan/07-benchmarks.md`); any rule needing hidden work (e.g. RC) is
  rejected by design review.

## §07.10 `unchecked` discipline

- Unsafe operations (raw pointer deref/arithmetic/casts, calling `extern`
  functions, unchecked indexing/overflow, FFI ownership escapes) MUST occur
  only inside a lexical `unchecked "reason" { ... }` block (`§06.1`,
  `plan/06-safety.md` §4).
- `unchecked` blocks require a non-empty reason string. An `unchecked` block
  MAY carry a `requires cond` precondition (after the reason string or as the
  first statement of the block); a failing precondition traps `R0004`.
  Blocks SHOULD have either a machine-discharged precondition (`lang verify`)
  or an adjacent `// invariant: ...` documentation plus a conformance test. Every
  block is recorded (file, span, reason, waived checks) into
  `build/verify/waivers.json`.
- `unchecked "reason" [requires cond] impl ...` is the explicit opt-in form
  for `Send`/`Share` marker impls (including user traits with a `Send`/`Share`
  supertrait). It requires a non-empty reason string (`E0001` at parse time),
  accepts an optional pure `bool` `requires` precondition after the reason
  (`E0200` for impure or non-bool conditions), and rejects non-marker impls
  and bare generic-parameter blanket targets (`E0200`). `lang verify`
  records an `unchecked` obligation with stable ID
  `impl.<Trait>.<Type>.unchecked.0`: a statically proved `requires true` is
  `proved`, an unsatisfiable one is `failed`, and an undecided/missing
  precondition is `unproved` until matched by a `--waivers` entry. `lang
  audit` lists each unchecked impl as an `unchecked` site with its reason.
  The opt-in does not make method bodies unchecked; raw-pointer dereference/
  address-taking/arithmetic and FFI calls still require lexical `unchecked`
  blocks (`E0207`/`E0200`).
- `lang audit` and `verify` fail on missing justifications unless policy
  explicitly allows unproved `unchecked` sites (`allow_unproved_unchecked`,
  off by default). Audit records deterministic site IDs for `unchecked`,
  `extern "C"`/`extern "lang"`, raw pointers, `@repr(c)`, inline asm, and
  source waivers; `--waivers FILE` enforces exact-ID registry binding with
  duplicate/blanket/unknown/stale failures (`E0346`), and `--inventory FILE`
  checks the machine-readable stdlib/runtime API inventory. The stdlib rule
  is: no `unchecked` without a tested invariant; CI diffs the waiver count.
- `unchecked` does NOT disable type checking, move/linear checking, drop
  obligations, or bounds checks outside the explicitly opted-in operation;
  it only enables the listed unsafe primitive inside the block.
- An `unchecked` block must not be used to leak a view/origin beyond its
  lifetime or to bypass `Send`/`Share` without a documented proof-gated impl.

## §07.11 FFI boundary ownership (summary)

- Values cross the FFI boundary only with explicit ownership annotations
  (`§11.4`): borrow for call duration, transfer ownership to C, or transfer
  from C into a Lang owner. Mismatches are bugs and are prevented by
  requiring `unchecked` at call sites and testing interop against C harnesses.
- Lang-to-C callbacks receive borrowed views/pointers valid only for the
  callback duration unless ownership is explicitly transferred; storing a
  callback pointer beyond the call requires an unchecked impl/test.
- Memory allocated by C and freed by Lang (or vice versa) is managed through
  explicit allocator/free function pairs or ownership-transfer helpers, never
  assumed compatible allocators; mismatch is rejected by API design and
  documented in `ffi.md` §11.4.
