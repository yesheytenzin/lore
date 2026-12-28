# Internals: memory, heap, and layout (M5 + production safety)

Normative rules are in `spec/07-memory.md` (§07) and `spec/03-types.md`
(§03.15–§03.17). There is no tracing GC or RC; value semantics, explicit moves,
deterministic `drop` destructors (production safety), and explicit runtime
primitives define the cost model.

## Value layout

* Built-in scalars are LP64-sized (`bool`/`i8`/`u8` 1 byte, `i32`/`u32` 4, `i64`/`u64` 8);
  `Vec[u8]`/`Vec[i8]` therefore use 1-byte compact slots in C, LLVM, and native
  layout; the VM keeps a compact byte payload plus written bitset for such
  element buffers. Compact capacity is bounded by `UINT32_MAX - 7` (headroom
  so rounding the bitset to bytes cannot wrap a 32-bit `size_t`; exceeding it
  or an allocation failure traps `R0013`), intentionally larger than the
  tagged `Value[]` limit of `UINT32_MAX / sizeof(Value)` elements. Shared `&T`
  references to compact u8/i8 elements use one stable shadow `Value` cell per
  referenced index (reused for the same index), updated by compact
  stores/replaces/pushes and freed when buffer storage is released; shadows
  are retained until release if a promotion happens while another shared
  borrow such as a slice view is live. Mutable references, slice views, and
  mixed element types promote to normal tagged `Value` slots (trapping `R0013`
  if the capacity exceeds the `Value[]` limit). This is an implementation
  detail, not observable layout;
  `str` is a `(ptr,len)` descriptor with immutable bytes (length ≤ 65,535);
  handles (`chan`/`mutex`/`atomic`/`buf`) are pointer-sized Copy handles;
  `Thread` is a move-only pointer-sized handle.
* Fixed arrays `T[N]` are inline `N` elements; structs lay out fields in
  declaration order with alignment; enums are tag + max-size payload storage.
  Generated C asserts layout sizes/alignments (`layout.c` is the single source
  of truth) and host unit tests verify them.
* Nested non-recursive aggregates are stored inline; moves are O(1)
  ownership transfers (no deep copies). Recursive aggregates (inhabited SCCs
  with a terminating enum base case such as `Option[T]::None`/`Nil`) use
  pointer-sized owned boxes: `layout.c` reports 8/8 for recursive aggregate
  values and finite body layouts (fields of recursive aggregate type are
  8-byte pointers); native `struct_new`/`enum_new` allocate one boxed body via
  `rt_alloc_checked`, while the VM stores aggregates as `Agg*` records
  (per-VM arena, or process-global shared nodes when crossing a thread
  boundary) and the reference interpreter uses Python objects. Uninhabited
  cycles (pure struct cycles or all-recursive enums) are rejected `E0328`
  before layout/lowering; generic instantiation depth > 32 is `E0343`.
  Moving a recursive aggregate is a pointer copy/ownership transfer.

## Destructors (`drop`) and moves (production safety)

* `drop Type { ... }` declares one deterministic destructor per struct, and
  `drop[T] Type[T] { ... }` one per generic struct (instantiated with the
  type). Structs and enums that store a drop-managed value are drop-managed
  too. Recursive drop-managed types are `E0349`, so destruction depth is fixed
  at compile time.
* A struct's destructor destroys its own droppable fields through a cleanup
  entry that reads the live `self`, so a field replaced in the body is not
  destroyed twice. Structs without `drop` and enums that own droppable values
  get a hidden `__lore_drop` function, appended by sema
  (`sema_append_drop_glue`) and lowered by `lower_drop_glue`; programs without
  `drop` get none.
* A `match` whose arms bind droppable payloads owns its scrutinee: it has its
  own drop flag, cleared when an arm takes the payloads.
* Lowering allocates a hidden `bool` flag local per drop-managed local/param;
  moves clear it, reassignment drops the old live value first, and scope
  exit/return/`break`/`continue`/`?` emit guarded `CALL` to the destructor in
  reverse declaration order (innermost scope first, parameters after body
  locals). No new opcode or bytecode format is introduced; cost is O(1) plus
  the destructor body and no allocation.
* Non-Copy field move-out marks the root local moved conservatively (`E0401`
  on reuse); moving out of a drop-managed type is `E0349`. Copy-scalar fields never
  move the aggregate.
* `unchecked "annotation" { ... }` is lexical and annotation-gated; it does
  not disable runtime checks. `lore audit` reports every site and validates
  `waiver: <id>` entries in `spec/unchecked-waivers.toml`.

## Concurrency handles and shared memory (M6 extension)

* **Generic payload handles.** `chan[T]`, `mutex[T]`, and `atomic[T]` remain
  8-byte Copy Send/Share handles whose runtime object is allocated once and
  kept live until process exit (shared by aliases). The payload type is stored
  in the interning type table as `(kind, payload TypeId)`; `chan[i64]`/
  `atomic[i64]` canonicalize to the pre-existing handle TypeIds, while other
  payload instances carry the payload TypeId in the type table's existing
  `base` field and serialize into package/interface keys as kind+payload.
  Non-`i64` payloads store opaque bytes equal to the compile-time payload
  layout size (the VM stores tagged values in its own slots; native C uses C
  value copies; the reference interpreter stores Python values with copy
  semantics): bounded channels use a lock-free multi-producer/multi-consumer
  ring, unbounded channels allocate linked element nodes, and `mutex[T]` stores
  one width-sized payload word/bytes guarded by the mutex. A bounded ring has
  a cache-line aligned channel header (enqueue and dequeue positions on
  separate lines from the wait state) and per-slot `(tag, payload)` cells whose
  tag alternates `2*pos` (free) and `2*pos+1` (filled), which is unambiguous
  across wrap even for capacity 1; cell tags occupy the 8-byte `RT_CHAN_HDR`
  header, cells are 64-byte padded for capacities up to 4096
  (`RT_CHAN_PAD_MAX_CAP`, at most 256 KiB of ring storage) and use an
  `8 + elem_size` rounded-to-8 stride above that. Typed channel element
  payloads are 1..1 MiB (`RT_CHAN_MAX_ELEM_SIZE`, with explicit size 0
  normalized to 1), and bounded capacities are positive `int32_t` values.
  Send and receive reserve positions with CAS and copy payloads before/after
  release/acquire tag publication, with the closed bit in the high bit of the
  enqueue position so close linearizes against bounded sends and drain waits
  for already-reserved in-flight slots. Unbounded push/pop/close serialize on a
  per-channel mutex, keep popped-node freeing under that mutex, and publish an
  atomic count plus the same closed bit so waiters can probe without the lock.
  OS waiters spin up to 64 relaxations (`RT_CHAN_SPIN`) on the next cell tag
  (or count/closed for unbounded) and then park on a per-direction futex wait
  word on Linux (POSIX condition fallback elsewhere), updating the wait word
  only while waiters are
  registered; parked async tasks use separate per-channel task wait lists
  under `task_mu` with the same spin-register-recheck protocol. Channel objects
  and their bounded ring storage remain reachable from the process-lifetime
  registry until process exit; FIFO, close/drain, and select readiness
  semantics are preserved, and select arms commit their action directly in
  cyclic fairness order.
* **Bounds and copy/move/drop.** `chan[T]`/`mutex[T]` require Send `T` and
  reject `Thread`, references, `void`, and drop-managed payload types
  (`E0332`/`E0349`); `atomic[T]` accepts only `bool`/`i8`/`i32`/`i64`/`u8`/`u32`/`u64`
  (`E0343`). Copy payloads copy on send/init/swap/get; non-Copy Send payloads
  move in/out with ordinary move-state checking (`E0401`); no payload
  destructor runs because drop payload types are rejected. Buffered/overwritten
  payload values are abandoned inside the process-lifetime runtime object.
  `mutex_get` requires a Copy payload; `mutex_swap` exchanges by value under
  the mutex (or under an already held `mutex_lock`).
* **Atomic memory orderings.** `*_ord` builtins pack the validated ordering
  code (0 relaxed, 1 acquire, 2 release, 3 acq_rel, 4 seq_cst) beside the
  handle TypeId in the bytecode builtin immediate. Native/VM runtime maps
  codes to C11 `__atomic_*`/`__atomic_thread_fence` operations on the payload
  width (1 byte for bool/i8/u8, 4 for i32/u32, 8 for i64/u64; 8-bit adds/CAS use a masked CAS loop); unsuffixed atomics are
  seq_cst. The Python reference interpreter performs atomic operations with
  seq_cst-strength visibility as a stronger oracle.
* **Select/scope/task runtime state.** Select uses a process-global atomic
  fairness cursor and a global mutex/condition/generation for blocked select
  wakeups; each thread holds a TLS select descriptor stack. Scoped spawns
  record per-thread TLS scope frames (max 64) and join in spawn order on scope
  exit/early control transfer. `spawn` remains a 1:1 OS-thread mapping (with
  `pthread` TLS, join/detach, and thread exception state); async tasks use a
  separate process-global FIFO queue served by 1..64 worker pthreads (default
  1, opt-in), with per-task mutex/condition/completion/cancel flags; each task
  sleeps via bounded timed waits polling cancellation. Runtime objects/tasks
  remain live until process exit.
* **VM cross-thread aggregates.** Values moved/copied into a spawned or
  async worker are deep-cloned into process-global shared VM `Agg` nodes
  (`shared` flag linked on a process-global list freed at `atexit`) instead
  of the parent VM arena, so worker VMs can tear down without dangling
  pointers; Copy arrays are cloned member-wise and non-Copy structs/enums are
  moved as shared nodes. `mutex_swap`/`mutex_get` likewise transfer shared
  clones across threads.
* **Unchecked wait/wake.** `atomic_wait`/`atomic_wake_one`/`atomic_wake_all`
  are compiled only inside `unchecked` blocks (`E0350` otherwise) and use a
  per-atomic mutex/condition plus wake generation and monotonic-clock timed
  waits; stores/adds/CAS never implicitly wake waiters (callers publish then
  wake), and waiters recheck expected value/generation after each return.

## Runtime heap (`librt`, VM, reference)

* `str_concat` allocates immutable string bytes tracked for the process/VM
  arena lifetime; result length > 65,535 or allocation failure traps `R0013`.
  `str_slice` returns a bounds-checked view (no allocation).
* `buf_new`/`buf_reserve`/`buf_free` expose process-owned slot storage used by
  `Vec`/`Map`/`Set`; capacity reserves 16 bytes per slot while scalar slot
  accesses use the scalar width as stride (`8` bytes for `i64`, etc.) and
  `str` uses a 16-byte descriptor. Negative capacities and out-of-range slot
  indices trap `R0010`, overflow/OOM traps `R0013`. `buf_free` is idempotent;
  the stdlib treats buffers as single-owner values and requires `*_free`.
* Runtime allocation wrappers (`rt_alloc_checked`, `rt_calloc`,
  `rt_track_alloc`) check size overflow; the runtime tracks allocations for
  host unit tests and VM cleanup. No hidden allocation occurs on variable
  copy/move/field/indexing of scalars.
* Arena/sandboxing boundary: generated native binaries link only `librt`
  (`src/runtime/rt.c`) plus libc/pthread; the VM uses Val/Calloc structures
  for array/value slots and frees buffers on exit.

## Untrusted input safety

All bounds/length arithmetic in the compiler and runtime uses overflow-safe
helpers (`util_add_overflow`/`util_mul_overflow`, checked casts); ASan/UBSan
and the security suite exercise limit files, deep nesting, array/string traps,
manifest limits, and invalid bytecode.
