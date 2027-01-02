import MemorySemantics

/-!
# Executable ownership, borrowing, view-lifetime and partial-move model

This module extends the memory slice in `MemorySemantics.lean` with a
self-contained, executable abstract machine for the source-level ownership and
borrowing rules of the safe Lore core (`spec/07-memory.md`, `spec/05-statements.md`):

* bindings owned by lexical frames, with `.uninit`, `.live fields` (an atomic
  value when `fields = []`, or an aggregate with per-field `.present` /
  `.moved` / `.dropped` state), `.boxed cell`, `.moved` and `.dropped` states;
* whole-value moves (`moveSlot`) and field moves (`moveField`) that leave
  tombstones and reject use-after-move/whole-use-after-partial-move;
* explicit drops (`dropSlot`) and box frees (`freeBoxSlot`) that tombstone a
  binding and its heap cell and reject double-drop/double-free;
* borrowed views (`borrowView`, `viewRead`, `viewWrite`, `endBorrow`) carrying
  an origin (a frame slot or a heap box), shared/exclusive loan tracking,
  read-only rejection, lifetime invalidation after owner drop/free/frame exit,
  and a return check (`returnView`) rejecting views whose origin belongs to the
  escaping frame while accepting views of outer/parameter frames;
* `frameExit` deactivating a frame only when no loan on that frame is live.

`OwnershipSafety.lean` contains the machine-checked exclusion, preservation,
progress, escape-rejection, partial-move/drop and MemorySemantics bridge
theorems.  The scope is still a model: see the "Honest scope" notes in
`OwnershipSafety.lean` and `docs/lean-verification.md`.
-/

namespace Lore.Ownership

open Lore.Memory

/-- Explicit ownership/borrowing trap reasons. -/
inductive Trap where
  | useAfterMove
  | useAfterFree
  | doubleFree
  | doubleDrop
  | uninitialized
  | slotOccupied
  | borrowConflict
  | moveBorrowed
  | dropBorrowed
  | ownerEscaped
  | danglingView
  | readOnlyView
  | bounds
  | invalidIndex
  deriving DecidableEq, Repr, Inhabited

inductive OwnResult (α : Type) where
  | ok (x : α)
  | trap (reason : Trap)
  deriving DecidableEq, Repr

/-- Per-field state of a partially moved/dropped aggregate binding. -/
inductive FieldState where
  | present
  | moved
  | dropped
  deriving DecidableEq, Repr, Inhabited

/-- State of one local binding. -/
inductive BindState where
  | uninit
  | live (fields : List FieldState)
  | boxed (cell : Nat)
  | moved
  | dropped
  deriving DecidableEq, Repr, Inhabited

/-- True when every aggregate field is still present (atomic values have an
empty field list and are always whole-live). -/
def BindState.wholeLive : BindState → Bool
  | .live fields => fields.all (fun f => decide (f = .present))
  | .boxed _ => true
  | _ => false

/-- True when the binding still carries some initialized value, including a
partially moved aggregate. -/
def BindState.isLive : BindState → Bool
  | .live _ => true
  | .boxed _ => true
  | _ => false

/-- True when a binding may be (re)initialized by a move. -/
def BindState.canInit : BindState → Bool
  | .uninit => true
  | .moved => true
  | .dropped => true
  | _ => false

/-- A binding belongs to a lexical frame. -/
structure Binding where
  frame : Nat
  state : BindState
  deriving DecidableEq, Repr, Inhabited

/-- Origin of a loan/view: a slot in a frame or a heap box allocated in a
frame. -/
inductive Origin where
  | slot (frame : Nat) (idx : Nat)
  | box (frame : Nat) (cell : Nat)
  deriving DecidableEq, Repr, Inhabited

def Origin.frame : Origin → Nat
  | .slot f _ => f
  | .box f _ => f

def Origin.slot? : Origin → Option Nat
  | .slot _ idx => some idx
  | .box _ _ => none

inductive LoanKind where
  | shared
  | exclusive
  deriving DecidableEq, Repr, Inhabited

structure Loan where
  id : Nat
  owner : Origin
  kind : LoanKind
  deriving DecidableEq, Repr, Inhabited

structure View where
  loanId : Nat
  owner : Origin
  readonly : Bool
  length : Nat
  deriving DecidableEq, Repr, Inhabited

/-- Ownership/borrow state: heap cells, bindings, active lexical frames, active
loans and live view descriptors. -/
structure State where
  heap : List Cell
  slots : List Binding
  activeFrames : List Nat
  loans : List Loan
  views : List View
  nextLoan : Nat
  deriving DecidableEq, Repr, Inhabited

def State.empty (frame : Nat) : State :=
  { heap := [], slots := [], activeFrames := [frame], loans := [], views := [],
    nextLoan := 0 }

def inFrames (fs : List Nat) (f : Nat) : Bool := decide (f ∈ fs)

def frameActive (s : State) (f : Nat) : Bool := inFrames s.activeFrames f

def cellAlive (heap : List Cell) (cell : Nat) : Bool :=
  match heap[cell]? with
  | some c => c.alive
  | none => false

/-- A slot is live for whole-value access: active frame, whole-live binding,
and, for boxes, a live heap cell. -/
def slotWholeLive (s : State) (idx : Nat) : Bool :=
  match s.slots[idx]? with
  | none => false
  | some b =>
      frameActive s b.frame &&
      b.state.wholeLive &&
      match b.state with
      | .boxed cell => cellAlive s.heap cell
      | _ => true

/-- Origin liveness: a frame slot must be whole-live in an active frame; a box
origin requires the allocating frame active and the heap cell alive. -/
def originLive (s : State) : Origin → Bool
  | .slot f idx =>
      frameActive s f &&
      match s.slots[idx]? with
      | none => false
      | some b => decide (b.frame = f) && b.state.wholeLive &&
          match b.state with
          | .boxed cell => cellAlive s.heap cell
          | _ => true
  | .box f cell =>
      frameActive s f && cellAlive s.heap cell

/-- Ownership origin of a slot binding. -/
def slotOrigin (s : State) (idx : Nat) : Option Origin :=
  match s.slots[idx]? with
  | none => none
  | some b =>
      match b.state with
      | .boxed cell => some (.box b.frame cell)
      | .live _ => some (.slot b.frame idx)
      | _ => none

/-- True when an existing loan targets the given origin. -/
def hasLoanOn (s : State) (o : Origin) : Bool :=
  s.loans.any (fun l => decide (l.owner = o))

/-- True when an existing loan targets a slot's origin (including its box cell). -/
def slotBorrowed (s : State) (idx : Nat) : Bool :=
  match slotOrigin s idx with
  | none => false
  | some o => hasLoanOn s o

/-- Conflict check for a new loan on `owner`.  A shared loan conflicts with an
existing exclusive loan; an exclusive loan conflicts with any existing loan on
the same origin. -/
def borrowConflicts (s : State) (owner : Origin) (readonly : Bool) : Bool :=
  s.loans.any (fun l =>
    decide (l.owner = owner) &&
    (if readonly then decide (l.kind = .exclusive) else true))

/-- Freshly initialize a new local binding (empty field list = atomic). -/
def initLocal (s : State) (frame : Nat) (fieldCount : Nat) :
    State × Nat :=
  let fields := List.replicate fieldCount .present
  let idx := s.slots.length
  ({ s with slots := s.slots ++ [{ frame := frame, state := .live fields }] }, idx)

/-- Initialize a local as an empty/uninitialized binding. -/
def declLocal (s : State) (frame : Nat) : State × Nat :=
  let idx := s.slots.length
  ({ s with slots := s.slots ++ [{ frame := frame, state := .uninit }] }, idx)

/-- Move an entire whole-live binding from `src` to a reinitializable `dst`.
Loans on the source reject the move. -/
def moveSlot (s : State) (src dst : Nat) : OwnResult State :=
  match s.slots[src]? with
  | none => .trap .invalidIndex
  | some sb =>
      if !frameActive s sb.frame then .trap .useAfterMove
      else if !sb.state.wholeLive then
        match sb.state with
        | .live _ => .trap .useAfterMove
        | .boxed cell => if cellAlive s.heap cell then .trap .useAfterMove else .trap .useAfterFree
        | .moved => .trap .useAfterMove
        | .dropped => .trap .useAfterMove
        | .uninit => .trap .uninitialized
      else if slotBorrowed s src then .trap .moveBorrowed
      else if src = dst then .trap .slotOccupied
      else
        match s.slots[dst]? with
        | none => .trap .invalidIndex
        | some db =>
            if !frameActive s db.frame then .trap .invalidIndex
            else if !db.state.canInit then .trap .slotOccupied
            else
              match setAt s.slots src { sb with state := .moved } with
              | none => .trap .invalidIndex
              | some slots1 =>
                  match setAt slots1 dst { db with state := sb.state } with
                  | none => .trap .invalidIndex
                  | some slots2 => .ok { s with slots := slots2 }

/-- Move one field out of an aggregate binding into a reinitializable `dst`.
Other fields remain present; the moved field becomes `.moved`. -/
def moveField (s : State) (src : Nat) (field : Nat) (dst : Nat) :
    OwnResult State :=
  match s.slots[src]? with
  | none => .trap .invalidIndex
  | some sb =>
      if !frameActive s sb.frame then .trap .useAfterMove
      else if slotBorrowed s src then .trap .moveBorrowed
      else if src = dst then .trap .slotOccupied
      else
        match sb.state with
        | .live fields =>
            match fields[field]? with
            | none => .trap .invalidIndex
            | some fs =>
                match fs with
                | .present =>
                    match s.slots[dst]? with
                    | none => .trap .invalidIndex
                    | some db =>
                        if !frameActive s db.frame then .trap .invalidIndex
                        else if !db.state.canInit then .trap .slotOccupied
                        else
                          match setAt fields field .moved with
                          | none => .trap .invalidIndex
                          | some fields' =>
                              match setAt s.slots src { sb with state := .live fields' } with
                              | none => .trap .invalidIndex
                              | some slots1 =>
                                  match setAt slots1 dst { db with state := .live [] } with
                                  | none => .trap .invalidIndex
                                  | some slots2 => .ok { s with slots := slots2 }
                | .moved => .trap .useAfterMove
                | .dropped => .trap .useAfterMove
        | .boxed cell =>
            if cellAlive s.heap cell then .trap .invalidIndex else .trap .useAfterFree
        | .uninit => .trap .uninitialized
        | .moved => .trap .useAfterMove
        | .dropped => .trap .useAfterMove

/-- Use a whole binding (read/move source/argument): requires whole-live. -/
def useWhole (s : State) (slot : Nat) : OwnResult Unit :=
  match s.slots[slot]? with
  | none => .trap .invalidIndex
  | some b =>
      if !frameActive s b.frame then .trap .useAfterMove
      else
        match b.state with
        | .live fields =>
            if fields.all (fun f => decide (f = .present)) then .ok ()
            else .trap .useAfterMove
        | .boxed cell => if cellAlive s.heap cell then .ok () else .trap .useAfterFree
        | .uninit => .trap .uninitialized
        | .moved => .trap .useAfterMove
        | .dropped => .trap .useAfterMove

/-- Use one field of an aggregate binding.  A present field remains usable even
if another field was already moved out. -/
def useField (s : State) (slot field : Nat) : OwnResult Unit :=
  match s.slots[slot]? with
  | none => .trap .invalidIndex
  | some b =>
      if !frameActive s b.frame then .trap .useAfterMove
      else
        match b.state with
        | .live fields =>
            match fields[field]? with
            | none => .trap .invalidIndex
            | some .present => .ok ()
            | some .moved => .trap .useAfterMove
            | some .dropped => .trap .useAfterMove
        | .boxed cell => if cellAlive s.heap cell then .ok () else .trap .useAfterFree
        | .uninit => .trap .uninitialized
        | .moved => .trap .useAfterMove
        | .dropped => .trap .useAfterMove

/-- Indices of fields still present, in declaration order. -/
def presentFieldIndices : List FieldState → List Nat
  | [] => []
  | f :: rest =>
      let tail := presentFieldIndices rest
      match f with
      | .present => 0 :: tail.map (· + 1)
      | _ => tail.map (· + 1)

/-- Replace one heap cell with a dead tombstone. -/
def killCell (heap : List Cell) (cell : Nat) : Option (List Cell) :=
  match heap[cell]? with
  | none => none
  | some c => setAt heap cell { c with alive := false }

/-- Explicit drop of a binding: drops all remaining present fields in
declaration order (returned as indices), marks the binding dropped, and for a
box frees its heap cell. -/
def dropSlot (s : State) (slot : Nat) : OwnResult (State × List Nat) :=
  match s.slots[slot]? with
  | none => .trap .invalidIndex
  | some b =>
      if !frameActive s b.frame then .trap .invalidIndex
      else if slotBorrowed s slot then .trap .dropBorrowed
      else
        match b.state with
        | .live fields =>
            match setAt s.slots slot { b with state := .dropped } with
            | none => .trap .invalidIndex
            | some slots' =>
                .ok ({ s with slots := slots' }, presentFieldIndices fields)
        | .boxed cell =>
            match s.heap[cell]? with
            | none => .trap .doubleFree
            | some c =>
                if !c.alive then .trap .doubleFree
                else
                  match killCell s.heap cell with
                  | none => .trap .doubleFree
                  | some heap' =>
                      match setAt s.slots slot { b with state := .dropped } with
                      | none => .trap .invalidIndex
                      | some slots' => .ok ({ s with heap := heap', slots := slots' }, [])
        | .uninit => .trap .uninitialized
        | .moved => .trap .useAfterMove
        | .dropped => .trap .doubleDrop

/-- Free a box binding, tombstoning the slot and the heap cell. -/
def freeBoxSlot (s : State) (slot : Nat) : OwnResult State :=
  match s.slots[slot]? with
  | none => .trap .invalidIndex
  | some b =>
      if !frameActive s b.frame then .trap .invalidIndex
      else if slotBorrowed s slot then .trap .dropBorrowed
      else
        match b.state with
        | .boxed cell =>
            match s.heap[cell]? with
            | none => .trap .doubleFree
            | some c =>
                if !c.alive then .trap .doubleFree
                else
                  match killCell s.heap cell with
                  | none => .trap .doubleFree
                  | some heap' =>
                      match setAt s.slots slot { b with state := .dropped } with
                      | none => .trap .invalidIndex
                      | some slots' => .ok { s with heap := heap', slots := slots' }
        | .dropped => .trap .doubleFree
        | .moved => .trap .useAfterMove
        | .uninit => .trap .uninitialized
        | .live _ => .trap .invalidIndex

/-- Borrow a view of `owner`.  `readonly = true` creates a shared loan,
`readonly = false` an exclusive loan. -/
def borrowView (s : State) (owner : Origin) (readonly : Bool) (length : Nat) :
    OwnResult (State × Nat) :=
  if !originLive s owner then .trap .danglingView
  else if borrowConflicts s owner readonly then .trap .borrowConflict
  else
    let loanId := s.nextLoan
    let vid := s.views.length
    let kind : LoanKind := if readonly then .shared else .exclusive
    let loan : Loan := { id := loanId, owner := owner, kind := kind }
    let view : View := { loanId := loanId, owner := owner,
                         readonly := readonly, length := length }
    .ok ({ s with loans := s.loans ++ [loan], views := s.views ++ [view],
                   nextLoan := s.nextLoan + 1 }, vid)

/-- Check that a view still has an active loan and a live origin. -/
def checkView (s : State) (vid : Nat) : OwnResult View :=
  match s.views[vid]? with
  | none => .trap .invalidIndex
  | some v =>
      if !(s.loans.any (fun l => decide (l.id = v.loanId))) then
        .trap .danglingView
      else if !originLive s v.owner then .trap .danglingView
      else .ok v

def viewRead (s : State) (vid idx : Nat) : OwnResult Unit :=
  match checkView s vid with
  | .trap r => .trap r
  | .ok v => if idx < v.length then .ok () else .trap .bounds

def viewWrite (s : State) (vid idx : Nat) : OwnResult Unit :=
  match checkView s vid with
  | .trap r => .trap r
  | .ok v =>
      if v.readonly then .trap .readOnlyView
      else if idx < v.length then .ok () else .trap .bounds

/-- End a loan (last use of its view); using the view afterwards traps as
dangling. -/
def endBorrow (s : State) (loanId : Nat) : OwnResult State :=
  if s.loans.any (fun l => decide (l.id = loanId)) then
    .ok { s with loans := s.loans.filter (fun l => decide (l.id ≠ loanId)) }
  else .trap .danglingView

/-- Frame-return escape check: a view may be returned only when its origin is
not owned by the escaping frame and the origin is still live. -/
def returnView (s : State) (currentFrame vid : Nat) : OwnResult Unit :=
  match s.views[vid]? with
  | none => .trap .invalidIndex
  | some v =>
      if decide (v.owner.frame = currentFrame) then .trap .ownerEscaped
      else if !originLive s v.owner then .trap .danglingView
      else .ok ()

/-- Exit a lexical frame: rejected while any loan belongs to a binding/box of
that frame; otherwise the frame is removed from the active-frame list, making
all views of frame-local origins dangling. -/
def frameExit (s : State) (f : Nat) : OwnResult State :=
  if !frameActive s f then .trap .invalidIndex
  else if s.loans.any (fun l => decide (l.owner.frame = f)) then
    .trap .dropBorrowed
  else .ok { s with activeFrames := s.activeFrames.filter (fun g => decide (g ≠ f)) }

/-! ## Executable `#guard` examples -/

def s0 : State := State.empty 0

-- Basic move and use-after-move.
def sMove : State :=
  let (s1, a) := initLocal s0 0 0
  let (s2, b) := declLocal s1 0
  match moveSlot s2 a b with
  | .ok s3 => s3
  | .trap _ => s2

#guard useWhole sMove 0 = .trap .useAfterMove
#guard useWhole sMove 1 = .ok ()
#guard moveSlot sMove 0 1 = .trap .useAfterMove

-- Partial move of a two-field aggregate.
def sAgg : State :=
  let (s1, a) := initLocal s0 0 2
  let s2 := (declLocal s1 0).1
  match moveField s2 a 1 1 with
  | .ok s3 => s3
  | .trap _ => s2

#guard useField sAgg 0 0 = .ok ()
#guard useField sAgg 0 1 = .trap .useAfterMove
#guard useWhole sAgg 0 = .trap .useAfterMove

def guardPartialDrop : Bool :=
  match dropSlot sAgg 0 with
  | .ok (_, dropped) => decide (dropped = [0])
  | .trap _ => false
#guard guardPartialDrop

-- Double drop / double free.
def guardDoubleDrop : Bool :=
  match dropSlot sAgg 0 with
  | .ok (sDropped, _) =>
      match dropSlot sDropped 0 with
      | .trap r => decide (r = .doubleDrop)
      | .ok _ => false
  | .trap _ => false
#guard guardDoubleDrop

def sBox : State :=
  { heap := [{ payload := [7], alive := true }],
    slots := [{ frame := 0, state := .boxed 0 }],
    activeFrames := [0], loans := [], views := [], nextLoan := 0 }

def sFreed : State :=
  match freeBoxSlot sBox 0 with
  | .ok s => s
  | .trap _ => sBox

#guard freeBoxSlot sFreed 0 = .trap .doubleFree
#guard freeBoxSlot sBox 0 = OwnResult.ok
  ({ sBox with heap := [{ payload := [7], alive := false }],
               slots := [{ frame := 0, state := .dropped }] } : State)

-- View creation, read/write, read-only rejection, borrow conflicts and
-- lifetime invalidation after free/drop/frame exit.
def sView : State :=
  match borrowView sBox (.box 0 0) true 1 with
  | .ok (s, _) => s
  | .trap _ => sBox

#guard viewRead sView 0 0 = .ok ()
#guard viewRead sView 0 1 = .trap .bounds
#guard viewWrite sView 0 0 = .trap .readOnlyView

def guardBorrowConflict : Bool :=
  match borrowView sView (.box 0 0) false 1 with
  | .ok _ => false
  | .trap r => decide (r = .borrowConflict)
#guard guardBorrowConflict

def guardFreeBorrowed : Bool :=
  match freeBoxSlot sView 0 with
  | .ok _ => false
  | .trap r => decide (r = .dropBorrowed)
#guard guardFreeBorrowed

def guardEndBorrowDangles : Bool :=
  match endBorrow sView 0 with
  | .ok sEnded =>
      match viewRead sEnded 0 0 with
      | .trap r => decide (r = .danglingView)
      | .ok _ => false
  | .trap _ => false
#guard guardEndBorrowDangles

-- Owner escape: local origin is rejected on return; parameter/outer frame is
-- accepted.
def sTwoFrames : State :=
  let (s1, localIdx) := initLocal ({ s0 with activeFrames := [0, 1] }) 1 0
  let (s2, _) := initLocal s1 0 0
  match borrowView s2 (.slot 1 localIdx) true 1 with
  | .ok (s, _) => s
  | .trap _ => s2

#guard returnView sTwoFrames 1 0 = .trap .ownerEscaped

def guardParamEscapeOk : Bool :=
  match borrowView sTwoFrames (.slot 0 1) true 1 with
  | .ok (s, vid) =>
      match returnView s 1 vid with
      | .ok () => true
      | .trap _ => false
  | .trap _ => false
#guard guardParamEscapeOk

-- Frame exit rejected while a frame-local loan is live; after ending loans
-- the view becomes dangling.
def guardExitBorrowed : Bool :=
  match frameExit sTwoFrames 1 with
  | .ok _ => false
  | .trap r => decide (r = .dropBorrowed)
#guard guardExitBorrowed

def guardExitDangles : Bool :=
  match endBorrow sTwoFrames 0 with
  | .ok sEnded =>
      match frameExit sEnded 1 with
      | .ok sExited =>
          match viewRead sExited 0 0 with
          | .trap r => decide (r = .danglingView)
          | .ok _ => false
      | .trap _ => false
  | .trap _ => false
#guard guardExitDangles


/-! ## Fail-closed ownership/borrow plan checker -/

inductive PlanOp where
  | initLocal (frame : Nat) (fieldCount : Nat)
  | declUninit (frame : Nat)
  | move (src dst : Nat)
  | moveField (src field dst : Nat)
  | drop (slot : Nat)
  | dropBox (slot : Nat)
  | borrow (owner : Origin) (readonly : Bool) (length : Nat)
  | read (vid idx : Nat)
  | write (vid idx : Nat)
  | endBorrow (loanId : Nat)
  | useWhole (slot : Nat)
  | useField (slot field : Nat)
  | returnCheck (curFrame vid : Nat)
  | exitFrame (frame : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- Execute one plan operation, preserving current slot/view numbering. New
slots/views are appended by the underlying model operations. -/
def runPlanOp (s : State) : PlanOp → OwnResult State
  | .initLocal frame fields => .ok (initLocal s frame fields).1
  | .declUninit frame => .ok (declLocal s frame).1
  | .move src dst => moveSlot s src dst
  | .moveField src field dst => moveField s src field dst
  | .drop slot =>
      match dropSlot s slot with
      | .ok (s', _) => .ok s'
      | .trap r => .trap r
  | .dropBox slot => freeBoxSlot s slot
  | .borrow owner ro len =>
      match borrowView s owner ro len with
      | .ok (s', _) => .ok s'
      | .trap r => .trap r
  | .read vid idx =>
      match viewRead s vid idx with
      | .ok () => .ok s
      | .trap r => .trap r
  | .write vid idx =>
      match viewWrite s vid idx with
      | .ok () => .ok s
      | .trap r => .trap r
  | .endBorrow loanId => endBorrow s loanId
  | .useWhole slot =>
      match useWhole s slot with
      | .ok () => .ok s
      | .trap r => .trap r
  | .useField slot field =>
      match useField s slot field with
      | .ok () => .ok s
      | .trap r => .trap r
  | .returnCheck curFrame vid =>
      match returnView s curFrame vid with
      | .ok () => .ok s
      | .trap r => .trap r
  | .exitFrame frame => frameExit s frame

/-- Run an ownership/borrow plan to completion; any trap aborts the whole plan
with an explicit error (fail closed). -/
def checkOwnershipPlan (s : State) : List PlanOp → Except String State
  | [] => .ok s
  | op :: rest =>
      match runPlanOp s op with
      | .ok s' => checkOwnershipPlan s' rest
      | .trap r => .error s!"ownership plan trapped: {repr r}"

/-! ### Executable plan checks -/

private def planOk : Except String State → Bool
  | .ok _ => true
  | .error _ => false

private def planRejected : Except String State → Bool
  | .ok _ => false
  | .error _ => true

private def validAggregatePlan : List PlanOp :=
  [ .initLocal 0 2
  , .borrow (.slot 0 0) true 1
  , .read 0 0
  , .endBorrow 0
  , .declUninit 0
  , .moveField 0 1 1
  , .useField 0 0
  , .useWhole 1
  , .drop 0
  ]

#guard planOk (checkOwnershipPlan s0 validAggregatePlan)
#guard planRejected (checkOwnershipPlan s0
  [.initLocal 0 2, .drop 0, .drop 0])
#guard planRejected (checkOwnershipPlan s0
  [.initLocal 0 0, .declUninit 0, .move 0 1, .useWhole 0])
#guard planRejected (checkOwnershipPlan s0
  [.initLocal 0 0, .borrow (.slot 0 0) true 1,
   .borrow (.slot 0 0) false 1])
#guard planRejected (checkOwnershipPlan s0
  [.initLocal 0 0, .borrow (.slot 0 0) true 1, .write 0 0])
#guard planRejected (checkOwnershipPlan s0
  [.initLocal 0 0, .borrow (.slot 0 0) true 1, .read 0 1])
#guard planRejected (checkOwnershipPlan s0
  [.initLocal 0 0, .borrow (.slot 0 0) true 1, .exitFrame 0])
#guard planRejected (checkOwnershipPlan s0
  [.initLocal 0 0, .borrow (.slot 0 0) true 1, .returnCheck 0 0])
end Lore.Ownership
