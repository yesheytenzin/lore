/-!
# Concurrency semantics for Lore

This module defines an executable, self-contained small-step model of the
structured-concurrency safety core described in `spec/concurrency.md` and the
shared runtime ABI (`src/runtime/librt.h`, `docs/librt-abi.md`):

* tasks with per-task program counters, a register, a flag and explicit
  `runnable` / `blocked` / `finished` states; tasks are created by `spawn`
  (with a `Send` result type) and joined explicitly;
* shared locations with an explicit protection mode: immutable shared data
  (`Share`), mutex-protected data, or rwlock-protected data;
* mutexes with single-owner lock/unlock and self-deadlock traps;
* rwlocks with multiple-reader / single-writer state, ownership-checked
  unlock, and upgrade/self-deadlock traps;
* atomics with the runtime ordering integers `0..4` (Relaxed, Acquire,
  Release, AcqRel, SeqCst), order validation on loads/stores/read-modify-write,
  and explicit invalid-ordering traps;
* bounded FIFO channels with send, blocking-when-full send, recv, close,
  closed-channel send errors, closed-empty recv end indication, and ghost
  send/receive histories used to state message conservation;
* `Send` / `Share` marker predicates over the type grammar, checked at spawn,
  channel, mutex, rwlock and atomic creation sites.

The scheduler is an explicit nondeterministic interleaving relation: a step
selects one runnable task id and executes one instruction of that task
atomically.  After every step, blocked waits whose condition became enabled
are re-run (modeled by `normalize`).  `runSchedule` executes a deterministic
list of task ids for concrete `#guard` examples.

## Honest scope

* Values are untyped `Nat`s with a boolean result bit in each task; the module
  models control/lifetime/synchronization invariants, not the runtime's typed
  value snapshots or heap layout.
* Atomics are sequentially consistent in the interleaving model.  The model
  validates the runtime's ordering legality rules (Acquire/Release/AcqRel
  rejection on pure loads/stores, all five accepted for RMW, out-of-range
  rejected) but does not model weak-memory reordering, fences, or litmus-test
  outcomes of x86-64/AArch64 hardware.  Lock/channel/join operations are the
  synchronization edges modeled here.
* Send/Share is a model of the static marker discipline: an illegal marker at
  a creation/spawn/send site becomes an explicit `.markerRejected` trap in
  this model rather than a compile diagnostic; recursive wrapper rules match
  `spec/concurrency.md` §10.0/§10.11.
* Channels carry `Nat` payloads; separation between a queue and later
  delivered prefix is represented by `received ++ queue = sent`.  The runtime's
  typed channel snapshots and deep-copy semantics are abstracted.
* Timers, timeouts, cancellation, poisoning, and structured scope-exit joins
  are not modelled here.
-/

namespace Lore.Concurrency

/-! ## Type-level Send / Share marker discipline -/

/-- Type grammar containing the concurrency wrappers and non-shareable
surface types. -/
inductive Ty where
  | unit
  | nat
  | bool
  | str
  | rawPtr
  | view
  | fn
  | chan (payload : Ty)
  | mutex (payload : Ty)
  | rwlock (payload : Ty)
  | atomic (payload : Ty)
  | task (result : Ty)
  deriving DecidableEq, Repr, Inhabited

mutual
/-- Recursive `Send` predicate.  Raw pointers, views and function types are
not `Send`; channels/mutexes require `Send` payloads; rwlocks/atomics require
both `Send` and `Share` payloads; tasks are `Send` when their result is
`Send`. -/
def isSend : Ty → Bool
  | .unit | .nat | .bool | .str => true
  | .rawPtr | .view | .fn => false
  | .chan t => isSend t
  | .mutex t => isSend t
  | .rwlock t => isSend t && isShare t
  | .atomic t => isSend t && isShare t
  | .task t => isSend t

/-- Recursive `Share` predicate (the `Sync`-like marker).  Tasks are never
`Share`; raw pointers, views and functions are neither `Send` nor `Share`. -/
def isShare : Ty → Bool
  | .unit | .nat | .bool | .str => true
  | .rawPtr | .view | .fn => false
  | .chan t => isSend t
  | .mutex t => isSend t
  | .rwlock t => isSend t && isShare t
  | .atomic t => isSend t && isShare t
  | .task _ => false
end

/-- Explicit marker check result. -/
inductive MarkerResult where
  | ok
  | rejected (reason : String)
  deriving DecidableEq, Repr

def checkSend (t : Ty) : MarkerResult :=
  if isSend t then .ok else .rejected "E0200: value is not Send"

def checkShare (t : Ty) : MarkerResult :=
  if isShare t then .ok else .rejected "E0200: value is not Share"

/-! ## Runtime values, locks, channels, tasks -/

/-- Runtime trap/error reasons.  Every invalid operation has an explicit
reason rather than a silent stuck or ignored failure. -/
inductive Trap where
  | invalidHandle
  | invalidPc
  | notRunnable
  | markerRejected
  | invalidOrdering
  | accessWithoutLock
  | immutableWrite
  | unlockNotOwned
  | selfDeadlock
  | alreadyHeld
  | sendOnClosed
  deriving DecidableEq, Repr, Inhabited

/-- Mutex state: either unlocked or owned by exactly one task id. -/
inductive MutexState where
  | unlocked
  | locked (owner : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- RwLock state: free, a non-empty reader set, or a single writer. -/
inductive RwState where
  | free
  | reading (readers : List Nat)
  | writing (writer : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- How an ordinary shared location may be accessed. -/
inductive LocMode where
  | immutable
  | mutexProtected (mutex : Nat)
  | rwlockProtected (rwlock : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- An ordinary shared location. -/
structure Location where
  value : Nat
  mode : LocMode
  deriving DecidableEq, Repr, Inhabited

/-- A bounded FIFO channel with ghost send/receive histories for conservation
proofs.  `queue` is the delivered prefix suffix still in flight; the invariant
proved in `ConcurrencySafety.lean` is `sent = received ++ queue`. -/
structure Channel where
  cap : Nat
  queue : List Nat
  sent : List Nat
  received : List Nat
  closed : Bool
  deriving DecidableEq, Repr, Inhabited

/-- What a blocked task is waiting for. -/
inductive Wait where
  | mutex (m : Nat)
  | rwlockRead (r : Nat)
  | rwlockWrite (r : Nat)
  | chanRecv (ch : Nat)
  | chanSend (ch : Nat)
  | join (target : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- Task lifecycle. -/
inductive TaskStatus where
  | runnable
  | blocked (wait : Wait)
  | finished (result : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- A task's local control state. -/
structure Task where
  codeId : Nat
  pc : Nat
  reg : Nat
  flag : Bool
  status : TaskStatus
  resultTy : Ty
  deriving DecidableEq, Repr, Inhabited

/-- Instruction set of the concurrency model.  Operands are immediate ids or
values; results are written into the executing task's `reg`/`flag`. -/
inductive Instr where
  | nop
  | setReg (v : Nat)
  | ret
  | loadLoc (loc : Nat)
  | storeLoc (loc : Nat)
  | spawn (bodyId : Nat) (resultTy : Ty)
  | joinReg
  | mutexNew (payloadTy : Ty)
  | mutexLock (m : Nat)
  | mutexTryLock (m : Nat)
  | mutexUnlock (m : Nat)
  | rwlockNew (payloadTy : Ty)
  | rwReadLock (r : Nat)
  | rwWriteLock (r : Nat)
  | rwReadTryLock (r : Nat)
  | rwWriteTryLock (r : Nat)
  | rwReadUnlock (r : Nat)
  | rwWriteUnlock (r : Nat)
  | atomicNew (payloadTy : Ty) (init : Nat)
  | atomicLoad (a : Nat) (ordering : Nat)
  | atomicStore (a : Nat) (value : Nat) (ordering : Nat)
  | atomicSwap (a : Nat) (value : Nat) (ordering : Nat)
  | atomicFetchAdd (a : Nat) (delta : Nat) (ordering : Nat)
  | atomicCas (a : Nat) (expected : Nat) (desired : Nat) (ordering : Nat)
  | chanNew (payloadTy : Ty) (cap : Nat)
  | chanSend (payloadTy : Ty) (ch : Nat) (value : Nat)
  | chanRecv (ch : Nat)
  | chanClose (ch : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- A fixed immutable program table: each spawn site names a body id. -/
structure Program where
  bodies : List (List Instr)
  deriving Repr

/-- Global machine state.  All collections are indexed by their handle id. -/
structure State where
  tasks : List Task
  locs : List Location
  mutexes : List MutexState
  rwlocks : List RwState
  atomics : List Nat
  channels : List Channel
  deriving DecidableEq, Repr, Inhabited

/-! ## Ordering abstraction -/

/-- The five runtime orderings (`docs/librt-abi.md`, ABI v3+). -/
inductive Ordering where
  | relaxed
  | acquire
  | release
  | acqRel
  | seqCst
  deriving DecidableEq, Repr, Inhabited

/-- Decode the numeric runtime ordering `0..4`; all other integers are
invalid and must trap without touching memory. -/
def Ordering.ofCode : Nat → Option Ordering
  | 0 => some .relaxed
  | 1 => some .acquire
  | 2 => some .release
  | 3 => some .acqRel
  | 4 => some .seqCst
  | _ => none

/-- Pure loads accept Relaxed, Acquire and SeqCst only. -/
def Ordering.validLoad : Ordering → Bool
  | .relaxed | .acquire | .seqCst => true
  | .release | .acqRel => false

/-- Pure stores accept Relaxed, Release and SeqCst only. -/
def Ordering.validStore : Ordering → Bool
  | .relaxed | .release | .seqCst => true
  | .acquire | .acqRel => false

/-- Read-modify-write operations accept all five orderings. -/
def Ordering.validRmw (_ : Ordering) : Bool := true

def validLoadCode (n : Nat) : Bool :=
  match Ordering.ofCode n with
  | some o => o.validLoad
  | none => false

def validStoreCode (n : Nat) : Bool :=
  match Ordering.ofCode n with
  | some o => o.validStore
  | none => false

/-! ## State updates and wait enabling -/

def setTask (s : State) (tid : Nat) (t : Task) : State :=
  { s with tasks := s.tasks.set tid t }

def setMutex (s : State) (m : Nat) (st : MutexState) : State :=
  { s with mutexes := s.mutexes.set m st }

def setRwlock (s : State) (r : Nat) (st : RwState) : State :=
  { s with rwlocks := s.rwlocks.set r st }

def setAtomic (s : State) (a : Nat) (v : Nat) : State :=
  { s with atomics := s.atomics.set a v }

def setChannel (s : State) (ch : Nat) (c : Channel) : State :=
  { s with channels := s.channels.set ch c }

/-- `true` when the resource a blocked task waits for is now available.  A
woken task retries its blocking instruction at the same program counter. -/
def waitEnabled (s : State) (tid : Nat) : Wait → Bool
  | .mutex m =>
      match s.mutexes[m]? with
      | some .unlocked => true
      | _ => false
  | .rwlockRead r =>
      match s.rwlocks[r]? with
      | some .free => true
      | some (.reading readers) => !readers.contains tid
      | _ => false
  | .rwlockWrite r =>
      match s.rwlocks[r]? with
      | some .free => true
      | _ => false
  | .chanRecv ch =>
      match s.channels[ch]? with
      | some c => !c.queue.isEmpty || c.closed
      | none => true
  | .chanSend ch =>
      match s.channels[ch]? with
      | some c => c.queue.length < c.cap || c.closed
      | none => true
  | .join target =>
      match s.tasks[target]? with
      | some t =>
          match t.status with
          | .finished _ => true
          | _ => false
      | none => true

def normalizeFrom (s : State) : Nat → List Task → List Task
  | _, [] => []
  | i, t :: ts =>
      let t' :=
        match t.status with
        | .blocked w =>
            if waitEnabled s i w then { t with status := .runnable } else t
        | _ => t
      t' :: normalizeFrom s (i + 1) ts

/-- Wake every blocked task whose wait has become enabled. -/
def normalize (s : State) : State :=
  { s with tasks := normalizeFrom s 0 s.tasks }

/-- Detect a join cycle before blocking: follow `.join` waits from `target`
and see whether the chain reaches `caller`. -/
def joinCycleAux (s : State) (caller : Nat) : Nat → Nat → Bool
  | 0, _ => false
  | fuel + 1, t =>
      if t = caller then true
      else
        match s.tasks[t]? with
        | some task =>
            match task.status with
            | .blocked (.join next) => joinCycleAux s caller fuel next
            | _ => false
        | none => false

def joinWouldCycle (s : State) (caller target : Nat) : Bool :=
  if target = caller then true
  else joinCycleAux s caller s.tasks.length target

/-! ## Small-step execution -/

/-- Outcome of choosing to execute one step of a task. -/
inductive StepResult where
  | ok (state : State)
  | trap (reason : Trap)
  deriving DecidableEq, Repr

def advanceTask (s : State) (tid : Nat) (t : Task) (reg? : Option Nat)
    (flag? : Option Bool) : State :=
  let t' := { t with pc := t.pc + 1,
                     reg := reg?.getD t.reg,
                     flag := flag?.getD t.flag }
  setTask s tid t'

/-- Remove the first occurrence of `x` from a natural-number list. -/
def eraseFirst (x : Nat) : List Nat → List Nat
  | [] => []
  | y :: ys => if y == x then ys else y :: eraseFirst x ys

/-- Check whether task `tid` currently holds the lock guarding a location
(with `write = true` requiring exclusive ownership). -/
def holdsGuard (s : State) (tid : Nat) (mode : LocMode) (write : Bool) : Bool :=
  match mode with
  | .immutable => !write
  | .mutexProtected m =>
      match s.mutexes[m]? with
      | some (.locked owner) => owner == tid
      | _ => false
  | .rwlockProtected r =>
      match s.rwlocks[r]? with
      | some (.writing w) => w == tid
      | some (.reading readers) => !write && readers.contains tid
      | _ => false

/-- Execute the instruction `instr` in task `tid`.  The caller has checked
that `tid` is a runnable task and `instr` is its current instruction. -/
def execInstr (P : Program) (s : State) (tid : Nat) (t : Task)
    (instr : Instr) : StepResult :=
  match instr with
  | .nop => .ok (advanceTask s tid t none none)
  | .setReg v => .ok (advanceTask s tid t (some v) none)
  | .ret => .ok (setTask s tid { t with status := .finished t.reg })
  | .loadLoc loc =>
      match s.locs[loc]? with
      | none => .trap .invalidHandle
      | some l =>
          if holdsGuard s tid l.mode false then
            .ok (advanceTask s tid t (some l.value) none)
          else .trap .accessWithoutLock
  | .storeLoc loc =>
      match s.locs[loc]? with
      | none => .trap .invalidHandle
      | some l =>
          match l.mode with
          | .immutable => .trap .immutableWrite
          | _ =>
              if holdsGuard s tid l.mode true then
                let locs' := s.locs.set loc { l with value := t.reg }
                .ok (advanceTask { s with locs := locs' } tid t none none)
              else .trap .accessWithoutLock
  | .spawn bodyId resultTy =>
      if !isSend resultTy then .trap .markerRejected
      else
        match P.bodies[bodyId]? with
        | none => .trap .invalidHandle
        | some _ =>
            let childId := s.tasks.length
            let child : Task :=
              { codeId := bodyId, pc := 0, reg := 0, flag := true,
                status := .runnable, resultTy := resultTy }
            let t' := { t with pc := t.pc + 1, reg := childId }
            StepResult.ok ({ s with tasks := (s.tasks.set tid t') ++ [child] })
  | .joinReg =>
      let target := t.reg
      match s.tasks[target]? with
      | none => .trap .invalidHandle
      | some tt =>
          if target = tid then .trap .selfDeadlock
          else if joinWouldCycle s tid target then .trap .selfDeadlock
          else
            match tt.status with
            | .finished result =>
                .ok (advanceTask s tid t (some result) none)
            | _ =>
                let tasks' := s.tasks.set tid
                  { t with status := .blocked (.join target) }
                StepResult.ok ({ s with tasks := tasks' })
  | .mutexNew payloadTy =>
      if !isSend payloadTy then .trap .markerRejected
      else
        let id := s.mutexes.length
        let t' := { t with pc := t.pc + 1, reg := id }
        let s1 : State := { s with mutexes := s.mutexes ++ [.unlocked], tasks := s.tasks.set tid t' }
        StepResult.ok s1
  | .mutexLock m =>
      match s.mutexes[m]? with
      | none => .trap .invalidHandle
      | some .unlocked =>
          let s1 := setMutex s m (.locked tid)
          .ok (advanceTask s1 tid t none none)
      | some (.locked owner) =>
          if owner == tid then .trap .selfDeadlock
          else
            let tasks' := s.tasks.set tid
              { t with status := .blocked (.mutex m) }
            StepResult.ok ({ s with tasks := tasks' })
  | .mutexTryLock m =>
      match s.mutexes[m]? with
      | none => .trap .invalidHandle
      | some .unlocked =>
          let s1 := setMutex s m (.locked tid)
          .ok (advanceTask s1 tid t none (some true))
      | some (.locked owner) =>
          if owner == tid then .trap .selfDeadlock
          else .ok (advanceTask s tid t none (some false))
  | .mutexUnlock m =>
      match s.mutexes[m]? with
      | none => .trap .invalidHandle
      | some (.locked owner) =>
          if owner == tid then
            let s1 := setMutex s m .unlocked
            .ok (advanceTask s1 tid t none none)
          else .trap .unlockNotOwned
      | some .unlocked => .trap .unlockNotOwned
  | .rwlockNew payloadTy =>
      if !(isSend payloadTy && isShare payloadTy) then .trap .markerRejected
      else
        let id := s.rwlocks.length
        let t' := { t with pc := t.pc + 1, reg := id }
        let s1 : State := { s with rwlocks := s.rwlocks ++ [.free], tasks := s.tasks.set tid t' }
        StepResult.ok s1
  | .rwReadLock r =>
      match s.rwlocks[r]? with
      | none => .trap .invalidHandle
      | some .free =>
          let s1 := setRwlock s r (.reading [tid])
          .ok (advanceTask s1 tid t none none)
      | some (.reading readers) =>
          if readers.contains tid then .trap .alreadyHeld
          else
            let s1 := setRwlock s r (.reading (readers ++ [tid]))
            .ok (advanceTask s1 tid t none none)
      | some (.writing w) =>
          if w == tid then .trap .selfDeadlock
          else
            let s1 : State := { s with tasks := s.tasks.set tid { t with status := .blocked (.rwlockRead r) } }
            StepResult.ok s1
  | .rwWriteLock r =>
      match s.rwlocks[r]? with
      | none => .trap .invalidHandle
      | some .free =>
          let s1 := setRwlock s r (.writing tid)
          .ok (advanceTask s1 tid t none none)
      | some (.writing w) =>
          if w == tid then .trap .selfDeadlock
          else
            let s1 : State := { s with tasks := s.tasks.set tid { t with status := .blocked (.rwlockWrite r) } }
            StepResult.ok s1
      | some (.reading readers) =>
          if readers.contains tid then .trap .selfDeadlock
          else
            let s1 : State := { s with tasks := s.tasks.set tid { t with status := .blocked (.rwlockWrite r) } }
            StepResult.ok s1
  | .rwReadTryLock r =>
      match s.rwlocks[r]? with
      | none => .trap .invalidHandle
      | some .free =>
          let s1 := setRwlock s r (.reading [tid])
          .ok (advanceTask s1 tid t none (some true))
      | some (.reading readers) =>
          if readers.contains tid then .trap .alreadyHeld
          else
            let s1 := setRwlock s r (.reading (readers ++ [tid]))
            .ok (advanceTask s1 tid t none (some true))
      | some (.writing w) =>
          if w == tid then .trap .selfDeadlock
          else .ok (advanceTask s tid t none (some false))
  | .rwWriteTryLock r =>
      match s.rwlocks[r]? with
      | none => .trap .invalidHandle
      | some .free =>
          let s1 := setRwlock s r (.writing tid)
          .ok (advanceTask s1 tid t none (some true))
      | some (.writing w) =>
          if w == tid then .trap .selfDeadlock
          else .ok (advanceTask s tid t none (some false))
      | some (.reading readers) =>
          if readers.contains tid then .trap .selfDeadlock
          else .ok (advanceTask s tid t none (some false))
  | .rwReadUnlock r =>
      match s.rwlocks[r]? with
      | none => .trap .invalidHandle
      | some (.reading readers) =>
          if readers.contains tid then
            let rest := eraseFirst tid readers
            let st := if rest.isEmpty then RwState.free else RwState.reading rest
            let s1 := setRwlock s r st
            .ok (advanceTask s1 tid t none none)
          else .trap .unlockNotOwned
      | some _ => .trap .unlockNotOwned
  | .rwWriteUnlock r =>
      match s.rwlocks[r]? with
      | none => .trap .invalidHandle
      | some (.writing w) =>
          if w == tid then
            let s1 := setRwlock s r .free
            .ok (advanceTask s1 tid t none none)
          else .trap .unlockNotOwned
      | some _ => .trap .unlockNotOwned
  | .atomicNew payloadTy init =>
      if !(isSend payloadTy && isShare payloadTy) then .trap .markerRejected
      else
        let id := s.atomics.length
        let t' := { t with pc := t.pc + 1, reg := id }
        let s1 : State := { s with atomics := s.atomics ++ [init], tasks := s.tasks.set tid t' }
        StepResult.ok s1
  | .atomicLoad a ordering =>
      match Ordering.ofCode ordering with
      | none => .trap .invalidOrdering
      | some o =>
          if !o.validLoad then .trap .invalidOrdering
          else
            match s.atomics[a]? with
            | none => .trap .invalidHandle
            | some v => .ok (advanceTask s tid t (some v) none)
  | .atomicStore a value ordering =>
      match Ordering.ofCode ordering with
      | none => .trap .invalidOrdering
      | some o =>
          if !o.validStore then .trap .invalidOrdering
          else
            match s.atomics[a]? with
            | none => .trap .invalidHandle
            | some _ =>
                let s1 := setAtomic s a value
                .ok (advanceTask s1 tid t none none)
  | .atomicSwap a value ordering =>
      match Ordering.ofCode ordering with
      | none => .trap .invalidOrdering
      | some o =>
          if !o.validRmw then .trap .invalidOrdering
          else
            match s.atomics[a]? with
            | none => .trap .invalidHandle
            | some old =>
                let s1 := setAtomic s a value
                .ok (advanceTask s1 tid t (some old) none)
  | .atomicFetchAdd a delta ordering =>
      match Ordering.ofCode ordering with
      | none => .trap .invalidOrdering
      | some o =>
          if !o.validRmw then .trap .invalidOrdering
          else
            match s.atomics[a]? with
            | none => .trap .invalidHandle
            | some old =>
                let s1 := setAtomic s a (old + delta)
                .ok (advanceTask s1 tid t (some old) none)
  | .atomicCas a expected desired ordering =>
      match Ordering.ofCode ordering with
      | none => .trap .invalidOrdering
      | some o =>
          if !o.validRmw then .trap .invalidOrdering
          else
            match s.atomics[a]? with
            | none => .trap .invalidHandle
            | some old =>
                if old == expected then
                  let s1 := setAtomic s a desired
                  .ok (advanceTask s1 tid t (some old) (some true))
                else
                  .ok (advanceTask s tid t (some old) (some false))
  | .chanNew payloadTy cap =>
      if !isSend payloadTy then .trap .markerRejected
      else
        let id := s.channels.length
        let ch : Channel :=
          { cap := cap, queue := [], sent := [], received := [], closed := false }
        let t' := { t with pc := t.pc + 1, reg := id }
        let s1 : State := { s with channels := s.channels ++ [ch], tasks := s.tasks.set tid t' }
        StepResult.ok s1
  | .chanSend payloadTy ch value =>
      if !isSend payloadTy then .trap .markerRejected
      else
        match s.channels[ch]? with
        | none => .trap .invalidHandle
        | some c =>
            if c.closed then .trap .sendOnClosed
            else if c.queue.length < c.cap then
              let c' := { c with queue := c.queue ++ [value],
                                 sent := c.sent ++ [value] }
              let s1 := setChannel s ch c'
              .ok (advanceTask s1 tid t none none)
            else
              let s1 : State := { s with tasks := s.tasks.set tid { t with status := .blocked (.chanSend ch) } }
              StepResult.ok s1
  | .chanRecv ch =>
      match s.channels[ch]? with
      | none => .trap .invalidHandle
      | some c =>
          match c.queue with
          | v :: rest =>
              let c' := { c with queue := rest,
                                 received := c.received ++ [v] }
              let s1 := setChannel s ch c'
              .ok (advanceTask s1 tid t (some v) (some true))
          | [] =>
              if c.closed then
                .ok (advanceTask s tid t none (some false))
              else
                let s1 : State := { s with tasks := s.tasks.set tid { t with status := .blocked (.chanRecv ch) } }
                StepResult.ok s1
  | .chanClose ch =>
      match s.channels[ch]? with
      | none => .trap .invalidHandle
      | some c =>
          let s1 := setChannel s ch { c with closed := true }
          .ok (advanceTask s1 tid t none none)

/-- Normalize a successful result (wake newly enabled waiters). -/
def normalizeResult : StepResult → StepResult
  | .ok s => .ok (normalize s)
  | .trap r => .trap r

/-- Execute one scheduled step of task `tid`. -/
def stepTask (P : Program) (s : State) (tid : Nat) : StepResult :=
  match s.tasks[tid]? with
  | none => .trap .invalidHandle
  | some t =>
      match t.status with
      | .runnable =>
          match P.bodies[t.codeId]? with
          | none => .trap .invalidPc
          | some body =>
              match body[t.pc]? with
              | none => .trap .invalidPc
              | some instr => normalizeResult (execInstr P s tid t instr)
      | _ => .trap .notRunnable

open Classical

/-- Nondeterministic interleaving transition: some runnable task takes a
successful step. -/
def Step (P : Program) (s s' : State) : Prop :=
  ∃ tid, stepTask P s tid = .ok s'

/-- A task may be chosen by the scheduler only when runnable. -/
def Runnable (s : State) (tid : Nat) : Prop :=
  ∃ t, s.tasks[tid]? = some t ∧ t.status = .runnable

/-- Execute a schedule up to the first trap or end, returning the trap
reason explicitly. -/
inductive ScheduleResult where
  | done (state : State)
  | trapped (reason : Trap)
  | badSchedule
  deriving DecidableEq, Repr

def runScheduleExact (P : Program) : State → List Nat → ScheduleResult
  | s, [] => .done s
  | s, tid :: rest =>
      match stepTask P s tid with
      | .ok s' => runScheduleExact P s' rest
      | .trap r => .trapped r

/-! ## Initial states and concrete `#guard` examples -/

def emptyState : State :=
  { tasks := [], locs := [], mutexes := [], rwlocks := [], atomics := [],
    channels := [] }

def startTask (bodyId : Nat) (reg : Nat) : Task :=
  { codeId := bodyId, pc := 0, reg := reg, flag := true,
    status := .runnable, resultTy := .unit }

def mutexLocation (m : Nat) (init : Nat) : Location :=
  { value := init, mode := .mutexProtected m }

def rwlockLocation (r : Nat) (init : Nat) : Location :=
  { value := init, mode := .rwlockProtected r }

def immutableLocation (init : Nat) : Location :=
  { value := init, mode := .immutable }

def emptyChannel (cap : Nat) : Channel :=
  { cap := cap, queue := [], sent := [], received := [], closed := false }

/-- A store-one task body: lock, set reg, store through loc 0, unlock, ret. -/
def writeOneBody : List Instr :=
  [ .mutexLock 0, .setReg 1, .storeLoc 0, .mutexUnlock 0, .ret ]

/-- A reader task body for a rwlock or immutable location. -/
def readBody : List Instr :=
  [ .loadLoc 0, .ret ]

/-- Program table used by the `#guard` examples. -/
def exampleProgram : Program :=
  { bodies := [
      writeOneBody,          -- 0
      readBody,              -- 1
      [.setReg 7, .ret],     -- 2
      [.spawn 2 .nat, .joinReg, .ret], -- 3
      [.mutexLock 0, .ret],  -- 4
      [.chanSend .nat 0 10, .chanSend .nat 0 10, .ret], -- 5
      [.chanRecv 0, .ret],   -- 6
      [.mutexUnlock 0, .ret], -- 7
      [.setReg 1, .storeLoc 0, .ret] -- 8
    ] }

/-- Initial state for the single-location write example. -/
def writeOneInit : State :=
  { emptyState with tasks := [startTask 0 0], locs := [mutexLocation 0 0], mutexes := [.unlocked] }

def guardWriteOne : Bool :=
  match runScheduleExact exampleProgram writeOneInit [0, 0, 0, 0, 0] with
  | .done s => s.locs[0]?.map (fun l => l.value) = some 1 &&
      s.mutexes[0]? == some .unlocked &&
      s.tasks[0]?.map (fun t => t.status) = some (.finished 1)
  | _ => false
#guard guardWriteOne

/-- Locking an unlocked mutex from two tasks: the second blocks until unlock. -/
def twoLockerInit : State :=
  { emptyState with
      tasks := [startTask 4 0, startTask 4 0],
      locs := [mutexLocation 0 5],
      mutexes := [.unlocked] }

def guardTwoLocker : Bool :=
  match runScheduleExact exampleProgram twoLockerInit [0, 1] with
  | .done s =>
      s.mutexes[0]? == some (.locked 0) &&
      s.tasks[1]?.map (fun t => t.status) = some (.blocked (.mutex 0))
  | _ => false
#guard guardTwoLocker

/-- Unlocking a mutex not held by the caller traps `unlockNotOwned`. -/
def badUnlockInit : State :=
  { emptyState with tasks := [startTask 7 0], mutexes := [.locked 1] }

def guardBadUnlock : Bool :=
  match runScheduleExact exampleProgram badUnlockInit [0] with
  | .trapped .unlockNotOwned => true
  | _ => false
#guard guardBadUnlock

/-- Self-lock deadlock traps immediately. -/
def guardSelfDeadlock : Bool :=
  match runScheduleExact exampleProgram
    ({ emptyState with tasks := [startTask 0 0], locs := [immutableLocation 0], mutexes := [.locked 0] }) [0] with
  | .trapped .selfDeadlock => true
  | _ => false
#guard guardSelfDeadlock

/-- Writing an immutable shared location is rejected explicitly. -/
def guardImmutableWrite : Bool :=
  match runScheduleExact exampleProgram
    ({ emptyState with tasks := [startTask 8 0], locs := [immutableLocation 0], mutexes := [.unlocked] }) [0, 0] with
  | .trapped .immutableWrite => true
  | _ => false
#guard guardImmutableWrite

/-- Writing a mutex-protected location without holding the mutex traps. -/
def guardUnguardedWrite : Bool :=
  match runScheduleExact exampleProgram
    ({ emptyState with tasks := [startTask 8 0], locs := [mutexLocation 0 0], mutexes := [.unlocked] }) [0, 0] with
  | .trapped .accessWithoutLock => true
  | _ => false
#guard guardUnguardedWrite

/-- Construction of a channel whose payload is not Send is rejected. -/
def guardChannelMarker : Bool :=
  match runScheduleExact
    { bodies := [[.chanNew .rawPtr 1, .ret]] }
    ({ emptyState with tasks := [startTask 0 0] }) [0] with
  | .trapped .markerRejected => true
  | _ => false
#guard guardChannelMarker

/-- Channel send/recv preserves FIFO and message histories. -/
def channelInit : State :=
  { emptyState with
      tasks := [startTask 5 0, startTask 6 0],
      channels := [emptyChannel 2] }

def guardChannelFifo : Bool :=
  match runScheduleExact exampleProgram channelInit [0, 0, 1] with
  | .done s =>
      match s.channels[0]? with
      | some c =>
          c.sent = [10, 10] && c.received = [10] && c.queue = [10] &&
          s.tasks[1]?.map (fun t => (t.reg, t.flag)) = some (10, true)
      | none => false
  | _ => false
#guard guardChannelFifo

/-- Sending to a closed channel traps `sendOnClosed`. -/
def guardSendClosed : Bool :=
  match runScheduleExact exampleProgram
    ({ emptyState with tasks := [startTask 5 0], channels := [({ emptyChannel 1 with closed := true })] }) [0] with
  | .trapped .sendOnClosed => true
  | _ => false
#guard guardSendClosed

/-- Receiving from a closed empty channel reports end (`flag = false`)
without consuming a fabricated value. -/
def closedRecvInit : State :=
  { emptyState with
      tasks := [startTask 6 0],
      channels := [({ emptyChannel 1 with closed := true })] }

def guardClosedRecv : Bool :=
  match runScheduleExact exampleProgram closedRecvInit [0] with
  | .done s =>
      s.channels[0]?.map (fun c => c.closed) = some true &&
      s.tasks[0]?.map (fun t => (t.flag, t.reg)) = some (false, 0)
  | _ => false
#guard guardClosedRecv

/-- Atomics: swapping returns the old value and stores the new one. -/
def guardAtomicSwap : Bool :=
  match runScheduleExact
    { bodies := [[.atomicSwap 0 9 4, .ret]] }
    ({ emptyState with tasks := [startTask 0 0], atomics := [3] }) [0] with
  | .done s => s.atomics[0]? == some 9 &&
      s.tasks[0]?.map (fun t => t.reg) = some 3
  | _ => false
#guard guardAtomicSwap

/-- CAS succeeds on match and fails without modifying on mismatch. -/
def guardAtomicCasSuccess : Bool :=
  match runScheduleExact
    { bodies := [[.atomicCas 0 3 7 3, .ret]] }
    ({ emptyState with tasks := [startTask 0 0], atomics := [3] }) [0] with
  | .done s => s.atomics[0]? == some 7 &&
      s.tasks[0]?.map (fun t => t.flag) = some true
  | _ => false
#guard guardAtomicCasSuccess

def guardAtomicCasFail : Bool :=
  match runScheduleExact
    { bodies := [[.atomicCas 0 4 7 3, .ret]] }
    ({ emptyState with tasks := [startTask 0 0], atomics := [3] }) [0] with
  | .done s => s.atomics[0]? == some 3 &&
      s.tasks[0]?.map (fun t => t.flag) = some false
  | _ => false
#guard guardAtomicCasFail

/-- Invalid atomic ordering codes and release-load/acquire-store trap. -/
def guardAtomicBadCode : Bool :=
  match runScheduleExact
    { bodies := [[.atomicLoad 0 9, .ret]] }
    ({ emptyState with tasks := [startTask 0 0], atomics := [1] }) [0] with
  | .trapped .invalidOrdering => true
  | _ => false
#guard guardAtomicBadCode

def guardAtomicReleaseLoad : Bool :=
  match runScheduleExact
    { bodies := [[.atomicLoad 0 2, .ret]] }
    ({ emptyState with tasks := [startTask 0 0], atomics := [1] }) [0] with
  | .trapped .invalidOrdering => true
  | _ => false
#guard guardAtomicReleaseLoad

def guardAtomicAcquireStore : Bool :=
  match runScheduleExact
    { bodies := [[.atomicStore 0 5 1, .ret]] }
    ({ emptyState with tasks := [startTask 0 0], atomics := [1] }) [0] with
  | .trapped .invalidOrdering => true
  | _ => false
#guard guardAtomicAcquireStore

/-- RwLock readers are shared, writers exclude readers. -/
def rwReaderBody : List Instr := [.rwReadLock 0, .loadLoc 0, .rwReadUnlock 0, .ret]
def rwWriterBody : List Instr := [.rwWriteLock 0, .setReg 8, .storeLoc 0,
                                  .rwWriteUnlock 0, .ret]

def guardRwSharedReaders : Bool :=
  match runScheduleExact
    { bodies := [rwReaderBody, rwWriterBody] }
    ({ emptyState with
        tasks := [startTask 0 0, startTask 0 0, startTask 1 0],
        locs := [rwlockLocation 0 4], rwlocks := [.free] }) [0, 1, 2] with
  | .done s =>
      s.rwlocks[0]? == some (.reading [0, 1]) &&
      s.tasks[2]?.map (fun t => t.status) = some (.blocked (.rwlockWrite 0))
  | _ => false
#guard guardRwSharedReaders

-- Marker check helper results are explicit (not silent acceptance/rejection).
#guard checkSend .rawPtr = .rejected "E0200: value is not Send"
#guard checkShare (.task .nat) = .rejected "E0200: value is not Share"
#guard checkSend (.chan .nat) = .ok
#guard checkShare (.atomic .str) = .ok

-- Send/Share marker facts checked by evaluation.
#guard isSend (.task .nat) && !isShare (.task .nat)
#guard !isSend .rawPtr && !isShare .rawPtr
#guard !isSend .view && !isShare .fn
#guard isSend (.chan .str) && isShare (.chan .str)
#guard !isSend (.chan .rawPtr) && !isShare (.chan .rawPtr)
#guard isSend (.atomic .nat) && isShare (.atomic .nat)
#guard !isSend (.atomic .rawPtr) && !isShare (.atomic .rawPtr)
#guard isSend (.rwlock .str) && isShare (.rwlock .str)
#guard !isSend (.rwlock (.chan .rawPtr))

/-- Spawn creates a Send result task and join retrieves its result. -/
def spawnInit : State :=
  { emptyState with tasks := [startTask 3 0] }

def guardSpawnJoin : Bool :=
  match runScheduleExact exampleProgram spawnInit [0, 1, 1, 0, 0] with
  | .done s =>
      s.tasks.length = 2 &&
      s.tasks[0]?.map (fun t => t.status) = some (.finished 7)
  | _ => false
#guard guardSpawnJoin

/-- Spawning a task with a non-Send result type is rejected. -/
def guardSpawnMarker : Bool :=
  match runScheduleExact
    { bodies := [[.spawn 2 .rawPtr, .ret], [.setReg 1, .ret]] }
    ({ emptyState with tasks := [startTask 0 0] }) [0] with
  | .trapped .markerRejected => true
  | _ => false
#guard guardSpawnMarker

end Lore.Concurrency
