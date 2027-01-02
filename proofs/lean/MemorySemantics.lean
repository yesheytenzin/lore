/-!
# Lifecycle and memory/ownership semantics for Lore

This module defines a self-contained, executable small-step model for the
memory-facing part of the safe Lore core:

* heap cells with monotone allocation (`heap.length` is the next fresh address),
  explicit free (`alive := false` tombstone, addresses are never reused), and
  liveness checks;
* `Box[T]` ownership tracked in local slots: allocation, move, free, load and
  store through the uniquely owning slot; consumed slots remain as `.moved` /
  `.freed` tombstones so use-after-move, use-after-free and double free are
  observable runtime traps;
* raw nullable pointers (`ptr[T]`) with null, invalid/dangling address,
  freed-cell and element-offset bounds checks, and pointer arithmetic that may
  produce a dangling pointer whose dereference traps;
* borrowed views as descriptors carrying an owner token (`frame` token or
  owning `Box` cell), target address, offset, length and read-only flag, with
  owner/target liveness, bounds, and read-only write checks;
* explicit deterministic trap reasons and a stack machine whose well-typed
  running configurations are proved total and invariant-preserving in
  `MemorySafety.lean`.

## Honest scope

* The heap is a flat list of cells addressed by `Nat` with no address reuse, no
  allocator failure/out-of-memory, and no concurrency.  Payloads are `Nat`s;
  the model abstracts the actual value representation.
* `Box` ownership is modelled by unique slots, not by the surface syntax of
  variables; aliasing through `dup` of raw handles does not exist because box
  handles live only in slots, not on the operand stack.
* Raw pointer arithmetic is defined on all pointers (including freed and null
  bases: null arithmetic stays null); only dereference observes validity, as in
  the `unchecked` raw-pointer surface.
* Runtime traps are explicit model states; the proof relates this abstract
  machine to Lore's trap contract (`R0005` null pointer, `R0007` dangling view,
  `R0008` read-only view, plus bounds and ownership traps), not to the C
  backend or VM implementation.
* This is a memory-model slice, not the whole language: no structs/enums,
  strings, floats, calls/frames, contracts, concurrency, or allocator reuse.
-/

namespace Lore.Memory

/-- Source-level types tracked by the memory stack machine. -/
inductive Ty where
  | int
  | ptr
  | view
  deriving DecidableEq, Repr, Inhabited

/-- Runtime trap reasons.  Every invalid memory access has an explicit reason. -/
inductive TrapReason where
  | nullPointer
  | danglingPointer
  | useAfterFree
  | doubleFree
  | moveAfterMove
  | slotOccupied
  | slotUninitialized
  | readOnlyView
  | bounds
  | invalidOperation
  deriving DecidableEq, Repr, Inhabited

/-- Outcome of a potentially trapping memory operation. -/
inductive OpResult (α : Type) where
  | ok (x : α)
  | trap (reason : TrapReason)
  deriving DecidableEq, Repr

/-- A token that owns a borrowed view: either a live frame token or a `Box`
cell address. -/
inductive Token where
  | frame (id : Nat)
  | box (cell : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- A raw nullable pointer: null or a cell address plus an element offset
(possibly negative or out of range, e.g. after pointer arithmetic). -/
inductive Ptr where
  | null
  | mk (cell : Nat) (offset : Int)
  deriving DecidableEq, Repr, Inhabited

/-- Raw pointer arithmetic shifts the element offset; null stays null. -/
def Ptr.add : Ptr → Int → Ptr
  | .null, _ => .null
  | .mk cell off, delta => .mk cell (off + delta)

/-- A heap cell: payload words and a liveness bit.  Freed cells remain in the
heap as tombstones (`alive = false`) so stale references are detectable. -/
structure Cell where
  payload : List Nat
  alive : Bool
  deriving DecidableEq, Repr, Inhabited

/-- A borrowed view descriptor. -/
structure View where
  owner : Token
  target : Nat
  offset : Nat
  length : Nat
  readonly : Bool
  deriving DecidableEq, Repr, Inhabited

/-- Slot state for a `Box`-owning local: never initialized, uniquely owning a
cell, moved out, or freed. -/
inductive SlotState where
  | empty
  | owns (cell : Nat)
  | moved
  | freed
  deriving DecidableEq, Repr, Inhabited

/-- Runtime values on the operand stack.  Box handles do not appear as stack
values; they are owned by slots only. -/
inductive Val where
  | int (n : Nat)
  | ptr (p : Ptr)
  | view (v : View)
  deriving DecidableEq, Repr, Inhabited

/-- The type of a runtime value. -/
def valTy : Val → Ty
  | .int _ => .int
  | .ptr _ => .ptr
  | .view _ => .view

/-- Replace the `i`-th entry of a list, failing if out of bounds. -/
def setAt : List α → Nat → α → Option (List α)
  | [], _, _ => none
  | _ :: xs, 0, v => some (v :: xs)
  | x :: xs, i + 1, v =>
      match setAt xs i v with
      | some xs' => some (x :: xs')
      | none => none

/-! ## Memory operations -/

/-- Check that an owner token is currently live. -/
def checkToken (heap : List Cell) (frames : List Nat) : Token → OpResult Unit
  | .frame id => if id ∈ frames then .ok () else .trap .danglingPointer
  | .box cell =>
      match heap[cell]? with
      | none => .trap .danglingPointer
      | some c => if c.alive then .ok () else .trap .useAfterFree

/-- Resolve a cell address, distinguishing dangling (no such address) from
freed (tombstoned cell). -/
def checkCell (heap : List Cell) (cell : Nat) : OpResult Cell :=
  match heap[cell]? with
  | none => .trap .danglingPointer
  | some c => if c.alive then .ok c else .trap .useAfterFree

/-- Check an integer element offset against a cell payload length. -/
def checkCellOffset (c : Cell) (off : Int) : OpResult Nat :=
  if 0 ≤ off then
    let n := off.toNat
    if n < c.payload.length then .ok n else .trap .bounds
  else .trap .bounds

/-- Update one cell in the heap, preserving its position. -/
def updateCell (heap : List Cell) (cell : Nat) (f : Cell → Cell) :
    Option (List Cell) :=
  match heap[cell]? with
  | none => none
  | some c => setAt heap cell (f c)

/-- Load through a raw pointer. -/
def ptrLoad (heap : List Cell) (p : Ptr) : OpResult Val :=
  match p with
  | .null => .trap .nullPointer
  | .mk cell off =>
      match heap[cell]? with
      | none => .trap .danglingPointer
      | some c =>
          if !c.alive then .trap .useAfterFree
          else
            match checkCellOffset c off with
            | .trap r => .trap r
            | .ok n =>
                match c.payload[n]? with
                | some x => .ok (.int x)
                | none => .trap .bounds

/-- Store through a raw pointer, returning the updated heap. -/
def ptrStore (heap : List Cell) (p : Ptr) (val : Nat) :
    OpResult (List Cell) :=
  match p with
  | .null => .trap .nullPointer
  | .mk cell off =>
      match heap[cell]? with
      | none => .trap .danglingPointer
      | some c =>
          if !c.alive then .trap .useAfterFree
          else
            match checkCellOffset c off with
            | .trap r => .trap r
            | .ok n =>
                match setAt c.payload n val with
                | none => .trap .bounds
                | some payload' =>
                    match updateCell heap cell (fun c => { c with payload := payload' }) with
                    | some heap' => .ok heap'
                    | none => .trap .invalidOperation

/-- Resolve the cell uniquely owned by a slot. -/
def boxCellOfSlot (slots : List SlotState) (slot : Nat) : OpResult Nat :=
  match slots[slot]? with
  | some (.owns cell) => .ok cell
  | some .moved => .trap .useAfterFree
  | some .freed => .trap .useAfterFree
  | some .empty => .trap .slotUninitialized
  | none => .trap .invalidOperation

/-- Allocate a box cell of `size` zero words and bind it to an empty slot. -/
def allocSlot (heap : List Cell) (slots : List SlotState) (slot size : Nat) :
    OpResult (List Cell × List SlotState) :=
  match slots[slot]? with
  | some .empty =>
      let cell := heap.length
      match setAt slots slot (.owns cell) with
      | none => .trap .invalidOperation
      | some slots' =>
          .ok (heap ++ [{ payload := List.replicate size 0, alive := true }], slots')
  | some _ => .trap .slotOccupied
  | none => .trap .invalidOperation

/-- Move box ownership from `src` to an empty `dst`; `src` becomes a moved
tombstone. -/
def moveSlot (slots : List SlotState) (src dst : Nat) :
    OpResult (List SlotState) :=
  match slots[src]? with
  | some (.owns cell) =>
      match slots[dst]? with
      | some .empty =>
          match setAt slots src .moved with
          | none => .trap .invalidOperation
          | some slots1 =>
              match setAt slots1 dst (.owns cell) with
              | none => .trap .invalidOperation
              | some slots2 => .ok slots2
      | some _ => .trap .slotOccupied
      | none => .trap .invalidOperation
  | some .moved => .trap .moveAfterMove
  | some .freed => .trap .useAfterFree
  | some .empty => .trap .slotUninitialized
  | none => .trap .invalidOperation

/-- Free the box owned by `slot`, tombstoning both the slot and the heap cell. -/
def freeSlot (heap : List Cell) (slots : List SlotState) (slot : Nat) :
    OpResult (List Cell × List SlotState) :=
  match slots[slot]? with
  | some (.owns cell) =>
      match heap[cell]? with
      | none => .trap .danglingPointer
      | some c =>
          if c.alive then
            match setAt slots slot .freed with
            | none => .trap .invalidOperation
            | some slots' =>
                match updateCell heap cell (fun c => { c with alive := false }) with
                | some heap' => .ok (heap', slots')
                | none => .trap .danglingPointer
          else .trap .doubleFree
  | some .freed => .trap .doubleFree
  | some .moved => .trap .useAfterFree
  | some .empty => .trap .slotUninitialized
  | none => .trap .invalidOperation

/-- Load a word from the box owned by `slot` at index `idx`. -/
def boxLoad (heap : List Cell) (slots : List SlotState) (slot idx : Nat) :
    OpResult Val :=
  match boxCellOfSlot slots slot with
  | .trap r => .trap r
  | .ok cell =>
      match checkCell heap cell with
      | .trap r => .trap r
      | .ok c =>
          match c.payload[idx]? with
          | some x => .ok (.int x)
          | none => .trap .bounds

/-- Store a word through the box owned by `slot`, returning the updated heap. -/
def boxStore (heap : List Cell) (slots : List SlotState) (slot idx val : Nat) :
    OpResult (List Cell) :=
  match boxCellOfSlot slots slot with
  | .trap r => .trap r
  | .ok cell =>
      match checkCell heap cell with
      | .trap r => .trap r
      | .ok c =>
          match setAt c.payload idx val with
          | none => .trap .bounds
          | some payload' =>
              match updateCell heap cell (fun c => { c with payload := payload' }) with
              | some heap' => .ok heap'
              | none => .trap .danglingPointer

/-- Validate a view creation: owner token live, target cell live, owner/target
agreement for box-owned views, and `offset + length` within the target payload. -/
def checkMakeView (heap : List Cell) (frames : List Nat) (owner : Token)
    (target offset length : Nat) : OpResult Unit :=
  match checkToken heap frames owner with
  | .trap r => .trap r
  | .ok () =>
      let ownerMatches : Bool :=
        match owner with
        | .box cell => target == cell
        | .frame _ => true
      if !ownerMatches then .trap .danglingPointer
      else
        match checkCell heap target with
        | .trap r => .trap r
        | .ok c =>
            if offset + length ≤ c.payload.length then .ok ()
            else .trap .bounds

/-- Resolve a view descriptor to its live target cell after checking owner and
target liveness. -/
def resolveView (heap : List Cell) (frames : List Nat) (v : View) :
    OpResult Cell :=
  match checkToken heap frames v.owner with
  | .trap r => .trap r
  | .ok () => checkCell heap v.target

/-- Read one word through a view; checks liveness, view length, underlying
payload bound, and traps `.bounds` out of range. -/
def viewRead (heap : List Cell) (frames : List Nat) (v : View) (idx : Nat) :
    OpResult Val :=
  match resolveView heap frames v with
  | .trap r => .trap r
  | .ok c =>
      if idx < v.length ∧ v.offset + idx < c.payload.length then
        match c.payload[v.offset + idx]? with
        | some x => .ok (.int x)
        | none => .trap .bounds
      else .trap .bounds

/-- Write one word through a view; checks liveness, read-only mutability, view
length and underlying payload bound, returning the updated heap. -/
def viewWrite (heap : List Cell) (frames : List Nat) (v : View)
    (idx val : Nat) : OpResult (List Cell) :=
  match resolveView heap frames v with
  | .trap r => .trap r
  | .ok c =>
      if v.readonly then .trap .readOnlyView
      else if idx < v.length ∧ v.offset + idx < c.payload.length then
        match setAt c.payload (v.offset + idx) val with
        | none => .trap .bounds
        | some payload' =>
            match updateCell heap v.target (fun c => { c with payload := payload' }) with
            | some heap' => .ok heap'
            | none => .trap .danglingPointer
      else .trap .bounds

/-! ## Instructions, typing, and machine states -/

/-- Memory stack-machine instructions. -/
inductive Instr where
  | pushInt (n : Nat)
  | pushNull
  | allocBox (slot size : Nat)
  | moveBox (src dst : Nat)
  | freeBox (slot : Nat)
  | boxLoad (slot idx : Nat)
  | boxStore (slot idx : Nat)
  | ptrAdd (delta : Int)
  | ptrDeref
  | ptrStore
  | makeView (owner : Token) (target offset length : Nat) (readonly : Bool)
  | viewRead
  | viewWrite
  | pop
  | ret
  deriving DecidableEq, Repr, Inhabited

/-- A program body with its static stack-type certificate and slot count. -/
structure Program where
  code : Array Instr
  stackTypes : Array (List Ty)
  slotCount : Nat
  retTy : Ty

/-- The next sequential program counter is in bounds with the given stack type. -/
def NextAt (P : Program) (pc : Nat) (s : List Ty) : Prop :=
  pc + 1 < P.code.size ∧ P.stackTypes[pc + 1]? = some s

/-- Static type rule for one instruction at `pc` with incoming stack type `s`. -/
def InstrTyped (P : Program) (pc : Nat) (instr : Instr) (s : List Ty) : Prop :=
  match instr with
  | .pushInt _ => NextAt P pc (.int :: s)
  | .pushNull => NextAt P pc (.ptr :: s)
  | .allocBox slot _ => slot < P.slotCount ∧ NextAt P pc s
  | .moveBox src dst => src < P.slotCount ∧ dst < P.slotCount ∧ NextAt P pc s
  | .freeBox slot => slot < P.slotCount ∧ NextAt P pc s
  | .boxLoad slot _ => slot < P.slotCount ∧ NextAt P pc (.int :: s)
  | .boxStore slot _ =>
      slot < P.slotCount ∧ ∃ tail, s = .int :: tail ∧ NextAt P pc tail
  | .ptrAdd _ => ∃ tail, s = .ptr :: tail ∧ NextAt P pc (.ptr :: tail)
  | .ptrDeref => ∃ tail, s = .ptr :: tail ∧ NextAt P pc (.int :: tail)
  | .ptrStore => ∃ tail, s = .int :: .ptr :: tail ∧ NextAt P pc tail
  | .makeView _ _ _ _ _ => NextAt P pc (.view :: s)
  | .viewRead =>
      ∃ tail, s = .int :: .view :: tail ∧ NextAt P pc (.int :: tail)
  | .viewWrite =>
      ∃ tail, s = .int :: .int :: .view :: tail ∧ NextAt P pc tail
  | .pop => ∃ ty tail, s = ty :: tail ∧ NextAt P pc tail
  | .ret => s = [P.retTy]

/-- Program well-formedness: the stack-type certificate covers the body and
every in-bounds instruction is typed by it. -/
def Program.WellTyped (P : Program) : Prop :=
  P.stackTypes.size = P.code.size + 1 ∧
  (∀ pc instr s, pc < P.code.size → P.code[pc]? = some instr →
      P.stackTypes[pc]? = some s → InstrTyped P pc instr s)

/-- Stack values have a type stack pointwise. -/
inductive TypedVals : List Val → List Ty → Prop where
  | nil : TypedVals [] []
  | cons {v vs t ts} : valTy v = t → TypedVals vs ts →
      TypedVals (v :: vs) (t :: ts)

/-- A cell address is owned by exactly one slot when some slot carries `.owns c`. -/
def OwnedBy (slots : List SlotState) (cell : Nat) : Prop :=
  ∃ i : Nat, slots[i]? = some (.owns cell)

/-- Heap/slot ownership invariant: every live cell is owned by some slot, every
owning slot points to a live cell, and no cell is owned by two slots. -/
def HeapSlotsOk (heap : List Cell) (slots : List SlotState) : Prop :=
  (∀ (cell : Nat) (c : Cell), heap[cell]? = some c → c.alive = true →
      OwnedBy slots cell) ∧
  (∀ (i : Nat) (cell : Nat), slots[i]? = some (.owns cell) →
      ∃ c : Cell, heap[cell]? = some c ∧ c.alive = true) ∧
  (∀ (i j : Nat) (cell : Nat), i ≠ j → slots[i]? = some (.owns cell) →
      slots[j]? = some (.owns cell) → False)

/-- Machine state: running with pc/stack/slots/heap/frame tokens, or halted at
a returned value or an explicit trap reason. -/
inductive State where
  | running (pc : Nat) (stack : List Val) (slots : List SlotState)
      (heap : List Cell) (frames : List Nat)
  | returned (v : Val)
  | trapped (reason : TrapReason)
  deriving DecidableEq, Repr

/-- State well-formedness relative to a program certificate and the ownership
invariant. -/
def State.WellTyped (P : Program) : State → Prop
  | .running pc stack slots heap _frames =>
      pc < P.code.size ∧
      (∃ s, P.stackTypes[pc]? = some s ∧ TypedVals stack s) ∧
      slots.length = P.slotCount ∧
      HeapSlotsOk heap slots
  | .returned v => valTy v = P.retTy
  | .trapped _ => True

/-- Execute one instruction.  Every instruction returns `some` (either a
running state or an explicit trap); `none` is reserved for a pathological
out-of-range program counter in `Program.step`. -/
def stepInstr (pc : Nat) (instr : Instr)
    (stack : List Val) (slots : List SlotState) (heap : List Cell)
    (frames : List Nat) : Option State :=
  match instr with
  | .pushInt n =>
      some (.running (pc + 1) (.int n :: stack) slots heap frames)
  | .pushNull =>
      some (.running (pc + 1) (.ptr .null :: stack) slots heap frames)
  | .allocBox slot size =>
      match allocSlot heap slots slot size with
      | .ok (heap', slots') =>
          some (.running (pc + 1) stack slots' heap' frames)
      | .trap r => some (.trapped r)
  | .moveBox src dst =>
      match moveSlot slots src dst with
      | .ok slots' => some (.running (pc + 1) stack slots' heap frames)
      | .trap r => some (.trapped r)
  | .freeBox slot =>
      match freeSlot heap slots slot with
      | .ok (heap', slots') =>
          some (.running (pc + 1) stack slots' heap' frames)
      | .trap r => some (.trapped r)
  | .boxLoad slot idx =>
      match boxLoad heap slots slot idx with
      | .ok v => some (.running (pc + 1) (v :: stack) slots heap frames)
      | .trap r => some (.trapped r)
  | .boxStore slot idx =>
      match stack with
      | .int val :: rest =>
          match boxStore heap slots slot idx val with
          | .ok heap' => some (.running (pc + 1) rest slots heap' frames)
          | .trap r => some (.trapped r)
      | _ => some (.trapped .invalidOperation)
  | .ptrAdd delta =>
      match stack with
      | .ptr p :: rest =>
          some (.running (pc + 1) (.ptr (p.add delta) :: rest) slots heap frames)
      | _ => some (.trapped .invalidOperation)
  | .ptrDeref =>
      match stack with
      | .ptr p :: rest =>
          match ptrLoad heap p with
          | .ok v => some (.running (pc + 1) (v :: rest) slots heap frames)
          | .trap r => some (.trapped r)
      | _ => some (.trapped .invalidOperation)
  | .ptrStore =>
      match stack with
      | .int val :: .ptr p :: rest =>
          match ptrStore heap p val with
          | .ok heap' => some (.running (pc + 1) rest slots heap' frames)
          | .trap r => some (.trapped r)
      | _ => some (.trapped .invalidOperation)
  | .makeView owner target offset length readonly =>
      match checkMakeView heap frames owner target offset length with
      | .ok () =>
          let v : View := ⟨owner, target, offset, length, readonly⟩
          some (.running (pc + 1) (.view v :: stack) slots heap frames)
      | .trap r => some (.trapped r)
  | .viewRead =>
      match stack with
      | .int idx :: .view v :: rest =>
          match viewRead heap frames v idx with
          | .ok w => some (.running (pc + 1) (w :: rest) slots heap frames)
          | .trap r => some (.trapped r)
      | _ => some (.trapped .invalidOperation)
  | .viewWrite =>
      match stack with
      | .int val :: .int idx :: .view v :: rest =>
          match viewWrite heap frames v idx val with
          | .ok heap' => some (.running (pc + 1) rest slots heap' frames)
          | .trap r => some (.trapped r)
      | _ => some (.trapped .invalidOperation)
  | .pop =>
      match stack with
      | _ :: rest => some (.running (pc + 1) rest slots heap frames)
      | [] => some (.trapped .invalidOperation)
  | .ret =>
      match stack with
      | [v] => some (.returned v)
      | _ => some (.trapped .invalidOperation)

/-- One deterministic small step of a program. -/
def Program.step (P : Program) : State → Option State
  | .running pc stack slots heap frames =>
      match P.code[pc]? with
      | some instr => stepInstr pc instr stack slots heap frames
      | none => none
  | .returned _ => none
  | .trapped _ => none

/-- Execute at most `n` steps, stopping early on a stuck/halted state. -/
def runSteps (P : Program) : Nat → State → State
  | 0, s => s
  | n + 1, s =>
      match P.step s with
      | some s' => runSteps P n s'
      | none => s

/-! ## Executable sanity checks (`#guard`) -/

def liveCell (payload : List Nat) : Cell :=
  { payload := payload, alive := true }

def deadCell (payload : List Nat) : Cell :=
  { payload := payload, alive := false }

#guard ptrLoad [liveCell [7]] (.null) = .trap .nullPointer
#guard ptrLoad [] (.mk 0 0) = .trap .danglingPointer
#guard ptrLoad [deadCell [7]] (.mk 0 0) = .trap .useAfterFree
#guard ptrLoad [liveCell [7]] (.mk 0 (-1)) = .trap .bounds
#guard ptrLoad [liveCell [7]] (.mk 0 1) = .trap .bounds
#guard ptrLoad [liveCell [7]] (.mk 0 0) = .ok (.int 7)
#guard ptrLoad [liveCell [7]] ((Ptr.mk 0 0).add 1) = .trap .bounds
#guard ptrLoad [liveCell [7]] ((Ptr.null).add 1) = .trap .nullPointer

#guard allocSlot [] [.empty] 0 2 = .ok ([liveCell [0, 0]], [.owns 0])
#guard freeSlot [liveCell [1]] [.owns 0] 0 = .ok ([deadCell [1]], [.freed])
#guard freeSlot [deadCell [1]] [.freed] 0 = .trap .doubleFree
#guard freeSlot [liveCell [1]] [.moved] 0 = .trap .useAfterFree
#guard moveSlot [.owns 0, .empty] 0 1 = .ok ([.moved, .owns 0])
#guard moveSlot [.moved, .empty] 0 1 = .trap .moveAfterMove
#guard moveSlot [.freed, .empty] 0 1 = .trap .useAfterFree
#guard boxLoad [liveCell [4, 5]] [.owns 0] 0 1 = .ok (.int 5)
#guard boxLoad [liveCell [4, 5]] [.owns 0] 0 2 = .trap .bounds
#guard boxLoad [deadCell [4, 5]] [.owns 0] 0 0 = .trap .useAfterFree
#guard boxLoad [] [.freed] 0 0 = .trap .useAfterFree
#guard boxStore [liveCell [4, 5]] [.owns 0] 0 1 9 =
  .ok [liveCell [4, 9]]

def liveView (readonly : Bool) : View :=
  { owner := .box 0, target := 0, offset := 0, length := 2, readonly := readonly }

def liveFramesView (readonly : Bool) : View :=
  { owner := .frame 7, target := 0, offset := 1, length := 2, readonly := readonly }

#guard viewRead [liveCell [4, 5, 6]] [] (liveView false) 1 = .ok (.int 5)
#guard viewRead [liveCell [4, 5, 6]] [] (liveView false) 2 = .trap .bounds
#guard viewRead [deadCell [4, 5, 6]] [] (liveView false) 0 = .trap .useAfterFree
#guard viewRead [liveCell [4, 5, 6]] [7] (liveFramesView false) 1 = .ok (.int 6)
#guard viewRead [liveCell [4, 5, 6]] [] (liveFramesView false) 0 =
  .trap .danglingPointer
#guard viewWrite [liveCell [4, 5, 6]] [] (liveView true) 0 9 = .trap .readOnlyView
#guard viewWrite [liveCell [4, 5, 6]] [] (liveView false) 0 9 =
  .ok [liveCell [9, 5, 6]]
#guard viewWrite [liveCell [4, 5, 6]] [] (liveView false) 2 9 = .trap .bounds
#guard checkMakeView [liveCell [4, 5]] [] (Token.box 0) 0 0 2 = .ok ()
#guard checkMakeView [liveCell [4, 5]] [] (Token.box 0) 0 0 3 = .trap .bounds

/-- Smoke-test program: allocate a box, store 41, load it, return the load. -/
def boxProgram : Program :=
  { code := #[.allocBox 0 1, .pushInt 41, .boxStore 0 0, .boxLoad 0 0, .ret]
    stackTypes := #[[], [], [.int], [], [.int], [.int]]
    slotCount := 1
    retTy := .int }

#guard runSteps boxProgram 5 (.running 0 [] [.empty] [] []) =
  .returned (.int 41)

/-- Smoke-test program: allocate, make a view, free the box, then read through
the now-dangling view; the final state must be an explicit use-after-free trap. -/
def freedViewProgram : Program :=
  { code := #[.allocBox 0 1, .pushInt 9, .boxStore 0 0,
              .makeView (.box 0) 0 0 1 false, .freeBox 0,
              .pushInt 0, .viewRead, .ret]
    stackTypes := #[[], [], [.int], [], [.view], [],
                    [.int, .view], [.int], [.int]]
    slotCount := 1
    retTy := .int }

#guard runSteps freedViewProgram 8 (.running 0 [] [.empty] [] []) =
  .trapped .useAfterFree

end Lore.Memory
