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
- `Copy` is opt-in for small trivial types: a type may be marked/derived
  `Copy` only if all fields are `Copy`, it has no `drop` declaration, and no
  linear resource fields. Primitive scalars (`bool`, integers, floats) and
  `fn(...)` pointers are `Copy`; `str`, views, containers, and linear
  resources are not `Copy`.
- Passing/copying a `Copy` value copies its bits; original remains usable.
  Passing/copying a non-`Copy` value moves it (`§07.2`).
- Struct/enum layout is deterministic for a given compiler build and target;
  release-only field reordering/niche packing (`§12.5`) MUST preserve
  semantics and be reflected consistently in the runtime layout metadata.

## §07.2 Moves, initialization, and use-after-move

- A binding becomes **moved** when its value is transferred by `move x` at a
  call, returned, assigned into another place, captured by a `move` value in
  a `defer`, or matched by value. After a move the old binding MUST NOT be
  read or moved again until reassigned (`E03xx` ownership code, planned;
  register in `diagnostics.md` with tests). Reading a moved value or branching
  on it is a compile error with the move span and use span (dual spans).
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
  ownership/origin checker (`E0302` borrow conflicts and mutation through a
  read view, `E0305` escape of a local/temporary origin). The VM executes
  `&place` / `&mut place` (including field and index lvalues), `*view`
  reads/writes, view parameters/returns and bounds-checked slice indexing
  (`R0001`); runtime checks reject null/dangling handles (`E0305`) and
  mutation through a read-only view (`E0302`). Native backends (direct
  x86-64, fast-dev, ARM64, LLVM) lower views and pointer operations; native
  runtime dangling/read-only validation remains deferred. See
  `docs/views.md`.
- Implementation status: nullable raw pointers `ptr[T]` with
  `ptr_null[T]()`, `&place` coerced to `ptr[T]`, `*p` load/store and
  field/index paths, and `p +/- n` arithmetic (inside `unchecked` only).
  Raw pointer operations outside `unchecked` are `E0207`; null dereference
  traps `R0005` on the VM and all native backends. See `docs/pointers.md`.

## §07.4 Linear types

- A `linear` type (or a type containing a linear field) must be **consumed
  exactly once on every exit path**: by `move` to a function/parameter,
  explicit consumption builtin, or transfer into a `defer`/container that is
  consumed. Forgetting to consume is a compile error; double consumption is
  a compile error (`E0303`/`E0304` reserved in `diagnostics.md`, register
  with tests).
- Linear values cannot be `Copy`, captured by shared reference, dropped
  implicitly, or stored in a scope that exits without consuming them. The
  checker computes consumption state over the CFG and joins branches: a
  branch that consumes on one path and not on another is rejected unless the
  other path returns/diverges before scope exit.
- `Task`, `Channel` ends, `MutexGuard`, `Fd`, and scope handles are linear
  (`plan/03-language.md` §1); `defer` is the canonical way to guarantee
  cleanup on error and normal paths.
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
  deterministic cleanup order — `defer`/`errdefer` blocks LIFO (with
  `errdefer` only on error exits), then local `drop` bodies in reverse
  declaration order — across fallthrough, `return`, `?`, `break`, and
  `continue`. `drop` currently applies to initialized local bindings of
  concrete struct/enum types and binds `self` by value copy in its body;
  assignment/overwrite drops, parameter/temporary/match-payload drops,
  move-aware drop flags, and linear/borrow integration with drop bodies are
  deferred (checklist items 31 and 70).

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
- Explicit opt-out/opt-in impls are only via `unchecked impl` with a
  documented invariant and a test; audit records them (`§07.10`).
- `scope`/task spawn requires argument/return types satisfying the required
  `Send`/`Share` bounds; failure is a compile-time ownership/type diagnostic
  (reserved codes; register with feature).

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
- `lang audit` and `verify` fail on missing justifications unless policy
  explicitly allows unproved waivers (`allow_unproved_unchecked`, off by
  default). The stdlib rule is: no `unchecked` without a tested invariant;
  CI diffs the waiver count.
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
