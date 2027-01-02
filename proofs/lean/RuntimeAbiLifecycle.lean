import RuntimeAbi

/-!
# Stateful runtime/ABI lifecycle model: allocator accounting and handles

This module extends the stateless runtime/ABI contract model in `RuntimeAbi.lean`
with executable state transitions for two runtime surfaces that generated code
depends on across calls:

* **Allocator lifecycle** (`lang_rt_alloc`, `lang_rt_free`, `lang_rt_str_free`,
  heap accounting) over a model heap of payload blocks with capacities,
  live/free state, a 16-byte aligned bump cursor, and heap-stats counters
  matching the documented `LangRtHeapStats` fields `live_bytes`,
  `peak_live_bytes`, `alloc_count`, `free_count`, `double_free_count`, and the
  `lang_rt_heap_alloc_bytes` cumulative counter. Allocation rounds `size == 0`
  to 16 bytes, reuses a freed block of the same capacity class when available,
  otherwise bumps a fresh aligned payload, and records accounting only on
  success. `lang_rt_free(NULL)` is a no-op, freeing a live block marks it free
  and updates `live_bytes`/`free_count`, and freeing an already-free block is
  skipped while incrementing `double_free_count` (matching the assembly's
  free/cached flag double-free check). `lang_rt_str_free` validates that the
  pointer is the exact start of a live managed block and otherwise returns
  `-EINVAL` without mutating state.
* **Handle-table lifecycle** (`.Lhandle_insert`, `.Lhandle_acquire`,
  `.Lhandle_unlink`, reused handle slots) for the ABI v6 handle encoding in
  `RuntimeAbi.lean`: a table with capacity up to `LANG_RT_HANDLE_MAX_SLOTS`,
  initial growth to `LANG_RT_HANDLE_BASE_SLOTS`, first-free-slot insertion that
  preserves the slot's generation, token encoding, lookup/acquire against the
  live generation/object entry, and release/unlink that clears the object and
  advances the slot generation modulo `2^31`, making the released token stale.

The model is deterministic and fails closed: unsupported/overflowing allocation
sizes return `null` with an unchanged state; invalid/freed pointers fail closed;
malformed tokens, missing/present-mismatched entries, and wrong-generation or
wrong-object releases return the invalid outcome with an unchanged table.

## Honest scope and limits

These are machine-checked contracts about this executable model, not a
refinement proof of `src/runtime/librt_x64.S` or `librt_arm64.S`.
Specifically, this slice does **not** model: the bump chunk split/mmap
geometry, segregated free-list scan/splitting, magazine LRU/capacity limits,
adjacent-block coalescing/trimming/`coalesce_count`, `realloc` copy/shrink
paths, cross-thread locking/arenas, the object reference count or release
callback invoked by `.Lhandle_acquire`/`.Lhandle_unlink`, token tag-bit
rejection above bit 50 beyond `decodeHandle`, table locks/growth failure
allocation, or the concurrency/scheduler/syscall runtime. Handle generation
wrap-around still permits eventual slot-token reuse after `2^31` releases of
the same slot, exactly as the 31-bit runtime generation counter does.
-/

namespace Lore.RuntimeAbiLifecycle

open Lore.RuntimeAbi

/-! ## Allocator lifecycle -/

/-- A managed heap block with payload address, aligned capacity, and live state. -/
structure HeapBlock where
  addr : Nat
  capacity : Nat
  live : Bool
  deriving DecidableEq, BEq, Repr, Inhabited

/-- Allocator state and the documented `LangRtHeapStats` accounting fields
modelled by this slice. -/
structure HeapState where
  blocks : List HeapBlock
  nextAddr : Nat
  liveBytes : Nat
  peakLiveBytes : Nat
  allocCount : Nat
  freeCount : Nat
  doubleFreeCount : Nat
  allocBytes : Nat
  deriving DecidableEq, BEq, Repr, Inhabited

/-- Empty heap: aligned bump cursor at 4096, no blocks, all counters zero. -/
def HeapState.empty : HeapState :=
  { blocks := []
    nextAddr := 4096
    liveBytes := 0
    peakLiveBytes := 0
    allocCount := 0
    freeCount := 0
    doubleFreeCount := 0
    allocBytes := 0 }

/-- Sum of capacities of live blocks (the modeled `live_bytes`). -/
def blockLiveSum : List HeapBlock → Nat
  | [] => 0
  | b :: bs => (if b.live then b.capacity else 0) + blockLiveSum bs

/-- Structural/accounting invariant for heap states. -/
def HeapState.WellFormed (s : HeapState) : Prop :=
  s.liveBytes = blockLiveSum s.blocks ∧
  s.liveBytes ≤ s.peakLiveBytes ∧
  s.nextAddr % heapAlignment = 0 ∧
  (∀ b ∈ s.blocks,
    b.capacity % heapAlignment = 0 ∧
    heapAlignment ≤ b.capacity ∧
    b.addr % heapAlignment = 0) ∧
  (∀ b ∈ s.blocks, b.addr + b.capacity ≤ s.nextAddr)

/-- Remove the first free block whose capacity equals `cap`, returning the
block and all remaining blocks. -/
def takeReusable (cap : Nat) : List HeapBlock → Option (HeapBlock × List HeapBlock)
  | [] => none
  | b :: bs =>
      if !b.live && b.capacity = cap then
        some (b, bs)
      else
        match takeReusable cap bs with
        | none => none
        | some (found, rest) => some (found, b :: rest)

/-- Result of `lang_rt_alloc`: aligned payload address and next state, or
`null` (allocation failure) with unchanged state. -/
inductive AllocOutcome where
  | ok (addr : Nat) (state : HeapState)
  | null (state : HeapState)
  deriving DecidableEq, BEq, Repr

/-- Executable model of `lang_rt_alloc(size)`. -/
def allocState (s : HeapState) (size : Nat) : AllocOutcome :=
  match alignUp16 size with
  | none => .null s
  | some cap =>
      match takeReusable cap s.blocks with
      | some (b, rest) =>
          let live := s.liveBytes + b.capacity
          .ok b.addr
            { s with
              blocks := { b with live := true } :: rest
              liveBytes := live
              peakLiveBytes := max s.peakLiveBytes live
              allocCount := s.allocCount + 1
              allocBytes := s.allocBytes + b.capacity }
      | none =>
          let addr := s.nextAddr + heapHeaderBytes
          if s.nextAddr % heapAlignment = 0 ∧ addr + cap ≤ maxU64 then
            let live := s.liveBytes + cap
            .ok addr
              { s with
                blocks := { addr := addr, capacity := cap, live := true } :: s.blocks
                nextAddr := addr + cap
                liveBytes := live
                peakLiveBytes := max s.peakLiveBytes live
                allocCount := s.allocCount + 1
                allocBytes := s.allocBytes + cap }
          else .null s

/-- Find a block by payload address, returning the updated block list with the
block marked free and the original block record (including its `live` flag). -/
def freeBlockById (ptr : Nat) : List HeapBlock → Option (List HeapBlock × HeapBlock)
  | [] => none
  | b :: bs =>
      if b.addr = ptr then
        some ({ b with live := false } :: bs, b)
      else
        match freeBlockById ptr bs with
        | none => none
        | some (rest, old) => some (b :: rest, old)

/-- Result of `lang_rt_free`. -/
inductive FreeOutcome where
  | freed (state : HeapState)
  | doubleFree (state : HeapState)
  | invalid (state : HeapState)
  | nullNoop (state : HeapState)
  deriving DecidableEq, BEq, Repr

/-- Executable model of `lang_rt_free(ptr)`. `none` represents the NULL
pointer (a no-op); an unknown pointer fails closed as `invalid`. -/
def freeState (s : HeapState) (ptr : Option Nat) : FreeOutcome :=
  match ptr with
  | none => .nullNoop s
  | some p =>
      match freeBlockById p s.blocks with
      | none => .invalid s
      | some (blocks', old) =>
          if old.live then
            .freed
              { s with
                blocks := blocks'
                liveBytes := s.liveBytes - old.capacity
                freeCount := s.freeCount + 1 }
          else
            .doubleFree { s with doubleFreeCount := s.doubleFreeCount + 1 }

/-- Executable model of `lang_rt_str_free(s.data)`: only an exact live heap
payload start is freed (`0`); unknown, interior, static, or already-free
pointers return `-EINVAL` without modifying heap state. -/
def strFreeState (s : HeapState) (ptr : Nat) : Int × HeapState :=
  match freeBlockById ptr s.blocks with
  | none => (errEINVAL, s)
  | some (blocks', old) =>
      if old.live then
        (0,
          { s with
            blocks := blocks'
            liveBytes := s.liveBytes - old.capacity
            freeCount := s.freeCount + 1 })
      else (errEINVAL, s)

/-! ## Handle-table lifecycle -/

/-- Handle table with current capacity and fixed-order entry slots. -/
structure HandleTable where
  cap : Nat
  entries : List HandleEntry
  deriving DecidableEq, BEq, Repr, Inhabited

/-- Empty handle table (no backing entries yet). -/
def HandleTable.empty : HandleTable := { cap := 0, entries := [] }

/-- Blank slot with generation zero. -/
def emptyHandleEntry : HandleEntry :=
  { present := false, objectId := 0, gen := 0 }

/-- Table invariant: capacity bound and growth shape, entry list length matches
capacity, and every stored generation is in the 31-bit range. -/
def HandleTable.WellFormed (t : HandleTable) : Prop :=
  t.cap ≤ handleMaxSlots ∧
  (t.cap = 0 ∨ handleBaseSlots ≤ t.cap) ∧
  t.entries.length = t.cap ∧
  ∀ e ∈ t.entries, e.gen < handleGenMod

/-- Decode a raw token with the runtime's tag-range check (`< 2^51`). -/
def decodeHandle (token : Nat) : Option Handle :=
  if token < 2 ^ 51 then
    some { gen := decodeGenRaw token, slot := decodeSlotRaw token }
  else none

/-- First absent slot index in an entry list, or `none` if every entry is
present. -/
def firstAbsent : List HandleEntry → Option Nat
  | [] => none
  | e :: es =>
      if !e.present then some 0
      else
        match firstAbsent es with
        | some i => some (i + 1)
        | none => none

/-- Replace the entry at slot `slot` (indexing from zero), leaving shorter
lists unchanged beyond their length. -/
def setEntryAt (slot : Nat) (entry : HandleEntry) : List HandleEntry → List HandleEntry
  | [] => []
  | e :: es =>
      if slot = 0 then entry :: es else e :: setEntryAt (slot - 1) entry es

/-- Next table capacity on growth: 4096 initially, doubled up to the ABI v6
maximum 1048576. -/
def growHandleCap (cap : Nat) : Option Nat :=
  if cap = 0 then some handleBaseSlots
  else if cap < handleMaxSlots then
    some (min (cap * 2) handleMaxSlots)
  else none

/-- Result of inserting an object into a handle table. -/
inductive InsertOutcome where
  | ok (token : Nat) (state : HandleTable)
  | full (state : HandleTable)
  deriving DecidableEq, BEq, Repr

/-- Executable model of `.Lhandle_insert`: find the first absent slot, reuse
its generation and encode the token; or grow the table (initial 4096, then
doubling to the 1048576 maximum) and use the first new slot; or fail closed
with an unchanged table when full/ungrowable. -/
def handleInsert (t : HandleTable) (objectId : Nat) : InsertOutcome :=
  match firstAbsent t.entries with
  | some slot =>
      match t.entries[slot]? with
      | some e =>
          match encodeHandle { gen := e.gen, slot := slot } with
          | some token =>
              let entries' :=
                setEntryAt slot
                  { e with present := true, objectId := objectId } t.entries
              .ok token { t with entries := entries' }
          | none => .full t
      | none => .full t
  | none =>
      match growHandleCap t.cap with
      | none => .full t
      | some newCap =>
          let entries' :=
            t.entries ++ List.replicate (newCap - t.cap) emptyHandleEntry
          let slot := t.cap
          match encodeHandle { gen := 0, slot := slot } with
          | some token =>
              let entries'' :=
                setEntryAt slot
                  { present := true, objectId := objectId, gen := 0 } entries'
              .ok token { cap := newCap, entries := entries'' }
          | none => .full t

/-- Entry state after `.Lhandle_unlink`: object cleared and generation
advanced modulo `2^31`. -/
def releasedEntry (e : HandleEntry) : HandleEntry :=
  { e with
    present := false
    objectId := 0
    gen := nextGeneration e.gen }

/-- Result of `.Lhandle_acquire` (temporary reference acquisition). -/
inductive AcquireOutcome where
  | ok (objectId : Nat) (state : HandleTable)
  | invalid (state : HandleTable)
  deriving DecidableEq, BEq, Repr

/-- Executable model of `.Lhandle_acquire` (without refcount mutation): decode
the token, reject out-of-range/malformed tokens, then look up the live entry
with matching generation. -/
def handleAcquire (t : HandleTable) (token : Nat) : AcquireOutcome :=
  match decodeHandle token with
  | none => .invalid t
  | some h =>
      match lookupHandle t.cap t.entries h with
      | some obj => .ok obj t
      | none => .invalid t

/-- Result of `.Lhandle_unlink` (release/destroy). -/
inductive ReleaseOutcome where
  | ok (state : HandleTable)
  | invalid (state : HandleTable)
  deriving DecidableEq, BEq, Repr

/-- Executable model of `.Lhandle_unlink`: validate token range, slot, live
entry, object identity, and generation; clear the object pointer and advance
the slot generation modulo `2^31`; otherwise return invalid with unchanged
table (`-EINVAL` in the assembly). -/
def handleRelease
    (t : HandleTable) (token : Nat) (expectedObject : Nat) : ReleaseOutcome :=
  match decodeHandle token with
  | none => .invalid t
  | some h =>
      if h.gen < handleGenMod ∧ h.slot < t.cap ∧ t.cap ≤ handleMaxSlots then
        match t.entries[h.slot]? with
        | some e =>
            if e.present ∧ e.objectId = expectedObject ∧ e.gen = h.gen then
              let entries' := setEntryAt h.slot (releasedEntry e) t.entries
              .ok { t with entries := entries' }
            else .invalid t
        | none => .invalid t
      else .invalid t

/-! ## Executable contract/support predicates -/

/-- Executable fail-closed heap invariant check matching `HeapState.WellFormed`:
accounting equality, peak bound, aligned bump cursor, and per-block capacity/
alignment/address-bound facts. -/
def HeapState.Contract (s : HeapState) : Bool :=
  (s.liveBytes == blockLiveSum s.blocks) &&
  decide (s.liveBytes ≤ s.peakLiveBytes) &&
  (s.nextAddr % heapAlignment == 0) &&
  s.blocks.all (fun b =>
    (b.capacity % heapAlignment == 0) &&
    decide (heapAlignment ≤ b.capacity) &&
    (b.addr % heapAlignment == 0) &&
    decide (b.addr + b.capacity ≤ s.nextAddr))

/-- Executable fail-closed handle-table invariant check matching
`HandleTable.WellFormed`. -/
def HandleTable.Contract (t : HandleTable) : Bool :=
  decide (t.cap ≤ handleMaxSlots) &&
  (decide (t.cap = 0) || decide (handleBaseSlots ≤ t.cap)) &&
  (t.entries.length == t.cap) &&
  t.entries.all (fun e => decide (e.gen < handleGenMod))

/-! ## Futex wait/wake primitive lifecycle -/

abbrev maxFutexWord : Nat := 2 ^ 32 - 1

/-- A futex word plus the number of parked waiters.  This models the runtime
`lang_rt_futex_wait`/`lang_rt_futex_wake` syscall wrapper contract, not the
kernel wait queue. -/
structure FutexState where
  word : Nat
  waiters : Nat
  deriving DecidableEq, BEq, Repr, Inhabited

def FutexState.WellFormed (s : FutexState) : Prop :=
  s.word ≤ maxFutexWord ∧ s.waiters ≤ handleMaxSlots

inductive FutexWaitOutcome where
  | parked (state : FutexState)
  | mismatch (state : FutexState)
  | invalid (state : FutexState)
  deriving DecidableEq, BEq, Repr

/-- Fail-closed model of `FUTEX_WAIT`: out-of-range word/expected fails closed;
mismatched word returns `-EAGAIN` with unchanged state; matching expected parks
one waiter. -/
def futexWait (s : FutexState) (expected : Nat) : FutexWaitOutcome :=
  if expected > maxFutexWord ∨ s.word > maxFutexWord then .invalid s
  else if expected = s.word then .parked { s with waiters := s.waiters + 1 }
  else .mismatch s

inductive FutexWakeOutcome where
  | woke (count : Nat) (state : FutexState)
  | invalid (state : FutexState)
  deriving DecidableEq, BEq, Repr

/-- Fail-closed model of `FUTEX_WAKE`: wakes at most the requested count and at
most the currently parked waiters, preserving the word and never over-waking. -/
def futexWake (s : FutexState) (count : Nat) : FutexWakeOutcome :=
  if s.word > maxFutexWord then .invalid s
  else
    let n := min count s.waiters
    .woke n { s with waiters := s.waiters - n }

/-! ## Startup ABI check and exit-status mapping -/

structure StartupState where
  linkedAbi : Nat
  ready : Bool
  deriving DecidableEq, BEq, Repr, Inhabited

inductive StartupOutcome where
  | ready (state : StartupState)
  | abort (state : StartupState)
  deriving DecidableEq, BEq, Repr

/-- Startup ABI check matching the generated-code/runtime version handshake:
matching ABI version marks the runtime ready; any mismatch aborts unchanged. -/
def startupCheck (s : StartupState) : StartupOutcome :=
  if s.linkedAbi = abiVersion then .ready { s with ready := true }
  else .abort s

/-- Process exit status for a top-level ABI result (`ok` -> 0, trap -> 101,
fatal -> 1) matching `RuntimeAbi`'s documented exit code constants. -/
def exitStatusFor {α : Type} : AbiResult α → Nat
  | .ok _ => 0
  | .trap _ => trapExitCode
  | .fatal _ => fatalExitCode

/-- Raw `exit_group` syscall request `(number, status)` for an architecture. -/
def exitGroupRequest (arch : Arch) (status : Nat) : Option (Nat × Nat) :=
  match syscallNumber arch .exitGroup with
  | some nr => some (nr, status)
  | none => none


end Lore.RuntimeAbiLifecycle
