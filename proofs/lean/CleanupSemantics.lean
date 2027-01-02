import OwnershipSemantics

/-!
# Executable deterministic cleanup semantics (`drop`/`defer`/`errdefer`)

This module defines a self-contained small-step abstract machine for the
normative cleanup rules in `spec/05-statements.md` §05.1/§05.9/§05.10 and
`spec/07-memory.md` §07.2/§07.5:

* a lexical scope has locals (using the `BindState`/`FieldState` ownership
  states from `OwnershipSemantics.lean`), a defer stack recorded newest-first,
  and a chronological event trace;
* statements declare atomic/aggregate/uninitialized locals, initialize, move
  whole values, partially move aggregate fields, explicitly drop, register
  `defer`/`errdefer`, use locals, exit normally/early-return/error, or trap;
* every exit path enters a cleanup phase that runs deferred blocks in LIFO
  declaration order, skipping `errdefer` on non-error exits, then drops each
  still-live local exactly once in reverse declaration order, emitting field
  drops in ascending field order for remaining present fields (moved fields
  are skipped);
* traps abort immediately without running deferred blocks or drops;
* duplicate explicit drops trap as `doubleDrop` and use-after-move/move-of-
  moved/uninitialized use trap explicitly.

`CleanupSafety.lean` proves exact-once/order/trace/termination/progress
theorems for this machine.  Scope limits are documented there and in
`docs/lean-verification.md`.
-/

namespace Lore.Cleanup

open Lore.Memory (setAt)
open Lore.Ownership (BindState FieldState presentFieldIndices)

/-- Scope exit/control path kind. -/
inductive ExitKind where
  | normal
  | earlyReturn
  | error
  deriving DecidableEq, Repr, Inhabited

/-- Cleanup trace events.  `dropField` accompanies an aggregate `dropLocal`. -/
inductive Event where
  | deferRun (id : Nat)
  | dropLocal (slot : Nat)
  | dropField (slot : Nat) (field : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- A registered defer/errdefer action. -/
structure Entry where
  id : Nat
  isErr : Bool
  deriving DecidableEq, Repr, Inhabited

def Entry.applies (kind : ExitKind) (d : Entry) : Bool :=
  (!d.isErr) || decide (kind = .error)

/-- Events for dropping one binding at `slot`: moved/uninitialized/dropped
bindings have no drop obligation; `boxed` drops as one atomic value; a live
aggregate drops its still-present fields in ascending declaration order. -/
def dropEventsFor (slot : Nat) (b : BindState) : List Event :=
  match b with
  | .live fields =>
      .dropLocal slot :: (presentFieldIndices fields).map (fun i => .dropField slot i)
  | .boxed _ => [.dropLocal slot]
  | _ => []

/-- Explicit trap reasons for invalid cleanup-relevant operations. -/
inductive CleanTrap where
  | useAfterMove
  | doubleDrop
  | uninitialized
  | invalidIndex
  deriving DecidableEq, Repr, Inhabited

/-- Executable statement language for one scope. -/
inductive Stmt where
  | decl
  | declAggregate (fields : Nat)
  | declUninit
  | init (slot : Nat)
  | move (src dst : Nat)
  | moveField (src field dst : Nat)
  | explicitDrop (slot : Nat)
  | use (slot : Nat)
  | useField (slot field : Nat)
  | defer (id : Nat)
  | errdefer (id : Nat)
  | exit (kind : ExitKind)
  | trapOp
  deriving DecidableEq, Repr, Inhabited

/-- Machine states.  `cleaning` stores locals in reverse declaration order so
the head is the next reverse-order slot to process. -/
inductive StepState where
  | running (code : List Stmt) (locals : List BindState)
      (defers : List Entry) (trace : List Event)
  | cleaning (kind : ExitKind) (localsRev : List BindState)
      (defers : List Entry) (trace : List Event)
  | done (kind : ExitKind) (trace : List Event)
  | trapped (reason : CleanTrap) (trace : List Event)
  deriving DecidableEq, Repr

/-- Process one statement in a running scope. -/
def runStmt (stmt : Stmt) (rest : List Stmt) (locals : List BindState)
    (defers : List Entry) (trace : List Event) : StepState :=
  match stmt with
  | .decl => .running rest (locals ++ [.live []]) defers trace
  | .declAggregate n =>
      .running rest (locals ++ [.live (List.replicate n .present)]) defers trace
  | .declUninit => .running rest (locals ++ [.uninit]) defers trace
  | .defer id => .running rest locals ({ id := id, isErr := false } :: defers) trace
  | .errdefer id => .running rest locals ({ id := id, isErr := true } :: defers) trace
  | .exit kind => .cleaning kind locals.reverse defers trace
  | .trapOp => .trapped .invalidIndex trace
  | .init slot =>
      match locals[slot]? with
      | none => .trapped .invalidIndex trace
      | some b =>
          if b.canInit then
            match setAt locals slot (.live []) with
            | some l' => .running rest l' defers trace
            | none => .trapped .invalidIndex trace
          else .trapped .useAfterMove trace
  | .move src dst =>
      match locals[src]? with
      | none => .trapped .invalidIndex trace
      | some sb =>
          if !sb.wholeLive then .trapped .useAfterMove trace
          else
            match locals[dst]? with
            | none => .trapped .invalidIndex trace
            | some db =>
                if !db.canInit then .trapped .useAfterMove trace
                else if src = dst then .trapped .invalidIndex trace
                else
                  match setAt locals src .moved with
                  | none => .trapped .invalidIndex trace
                  | some l1 =>
                      match setAt l1 dst sb with
                      | none => .trapped .invalidIndex trace
                      | some l2 => .running rest l2 defers trace
  | .moveField src field dst =>
      match locals[src]? with
      | none => .trapped .invalidIndex trace
      | some sb =>
          match sb with
          | .live fields =>
              match fields[field]? with
              | some .present =>
                  match locals[dst]? with
                  | none => .trapped .invalidIndex trace
                  | some db =>
                      if !db.canInit then .trapped .useAfterMove trace
                      else if src = dst then .trapped .invalidIndex trace
                      else
                        match setAt fields field .moved with
                        | none => .trapped .invalidIndex trace
                        | some fields' =>
                            match setAt locals src (.live fields') with
                            | none => .trapped .invalidIndex trace
                            | some l1 =>
                                match setAt l1 dst (.live []) with
                                | none => .trapped .invalidIndex trace
                                | some l2 => .running rest l2 defers trace
              | some .moved => .trapped .useAfterMove trace
              | some .dropped => .trapped .useAfterMove trace
              | none => .trapped .invalidIndex trace
          | .boxed _ => .trapped .invalidIndex trace
          | .uninit => .trapped .uninitialized trace
          | .moved => .trapped .useAfterMove trace
          | .dropped => .trapped .useAfterMove trace
  | .explicitDrop slot =>
      match locals[slot]? with
      | none => .trapped .invalidIndex trace
      | some b =>
          match b with
          | .live _ | .boxed _ =>
              match setAt locals slot .dropped with
              | some l' => .running rest l' defers (trace ++ dropEventsFor slot b)
              | none => .trapped .invalidIndex trace
          | .uninit => .trapped .uninitialized trace
          | .moved => .trapped .useAfterMove trace
          | .dropped => .trapped .doubleDrop trace
  | .use slot =>
      match locals[slot]? with
      | none => .trapped .invalidIndex trace
      | some b =>
          if b.wholeLive then .running rest locals defers trace
          else
            match b with
            | .uninit => .trapped .uninitialized trace
            | .moved => .trapped .useAfterMove trace
            | .dropped => .trapped .doubleDrop trace
            | .live _ | .boxed _ => .trapped .useAfterMove trace
  | .useField slot field =>
      match locals[slot]? with
      | none => .trapped .invalidIndex trace
      | some b =>
          match b with
          | .live fields =>
              match fields[field]? with
              | some .present => .running rest locals defers trace
              | some .moved => .trapped .useAfterMove trace
              | some .dropped => .trapped .doubleDrop trace
              | none => .trapped .invalidIndex trace
          | .uninit => .trapped .uninitialized trace
          | .moved => .trapped .useAfterMove trace
          | .dropped => .trapped .doubleDrop trace
          | .boxed _ => .running rest locals defers trace

/-- One cleanup step: deferred blocks first (newest-first, skipping non-error
`errdefer` on normal paths), then reverse-order local drops. -/
def cleanStep (kind : ExitKind) (localsRev : List BindState)
    (defers : List Entry) (trace : List Event) : StepState :=
  match defers with
  | d :: ds =>
      if d.applies kind then
        .cleaning kind localsRev ds (trace ++ [.deferRun d.id])
      else
        .cleaning kind localsRev ds trace
  | [] =>
      match localsRev with
      | [] => .done kind trace
      | b :: bs =>
          let slot := localsRev.length - 1
          .cleaning kind bs [] (trace ++ dropEventsFor slot b)

/-- One deterministic small step; `done` and `trapped` are terminal. -/
def step : StepState → Option StepState
  | .running code locals defers trace =>
      match code with
      | [] => some (.cleaning .normal locals.reverse defers trace)
      | stmt :: rest => some (runStmt stmt rest locals defers trace)
  | .cleaning kind localsRev defers trace =>
      some (cleanStep kind localsRev defers trace)
  | .done _ _ => none
  | .trapped _ _ => none

/-- Run at most `n` deterministic steps. -/
def runSteps : Nat → StepState → StepState
  | 0, st => st
  | n + 1, st =>
      match step st with
      | some st' => runSteps n st'
      | none => st

/-! ## Pure cleanup event specification -/

def deferEvents (kind : ExitKind) : List Entry → List Event
  | [] => []
  | d :: ds =>
      let rest := deferEvents kind ds
      if d.applies kind then .deferRun d.id :: rest else rest

def localDropEvents : List BindState → List Event
  | [] => []
  | b :: bs =>
      let slot := (b :: bs).length - 1
      dropEventsFor slot b ++ localDropEvents bs

def cleanupEvents (kind : ExitKind) (localsRev : List BindState)
    (defers : List Entry) : List Event :=
  deferEvents kind defers ++ localDropEvents localsRev

/-! ## Executable `#guard` examples -/

/-- Declare an aggregate of two fields, an initialized atomic local, register
`defer 10`, `errdefer 11`, `defer 12`, partially move field 1 of slot 0 into
slot 1, then fall through normally. -/
def normalProgram : List Stmt :=
  [.declAggregate 2, .declUninit, .defer 10, .errdefer 11, .defer 12,
   .moveField 0 1 1]

def normalFinal : StepState :=
  runSteps 30 (.running normalProgram [] [] [])

#guard normalFinal =
  .done .normal [.deferRun 12, .deferRun 10, .dropLocal 1, .dropLocal 0,
                 .dropField 0 0]

/-- Early return (successful) skips remaining statements and `errdefer`. -/
def earlyReturnProgram : List Stmt :=
  [.declAggregate 1, .defer 1, .errdefer 2, .defer 3, .exit .earlyReturn,
   .decl]

#guard runSteps 20 (.running earlyReturnProgram [] [] []) =
  .done .earlyReturn [.deferRun 3, .deferRun 1, .dropLocal 0, .dropField 0 0]

/-- Error exit runs interleaved `defer`/`errdefer` in LIFO order. -/
def errorProgram : List Stmt :=
  [.declAggregate 1, .defer 1, .errdefer 2, .defer 3, .errdefer 4,
   .exit .error]

#guard runSteps 20 (.running errorProgram [] [] []) =
  .done .error [.deferRun 4, .deferRun 3, .deferRun 2, .deferRun 1,
                .dropLocal 0, .dropField 0 0]

/-- A trap aborts without running any deferred block or drop. -/
def trapProgram : List Stmt :=
  [.decl, .defer 1, .errdefer 2, .trapOp]

#guard runSteps 20 (.running trapProgram [] [] []) =
  .trapped .invalidIndex []

/-- Explicit drop then double drop traps with no second drop event. -/
def doubleDropProgram : List Stmt :=
  [.declAggregate 2, .defer 1, .explicitDrop 0, .explicitDrop 0]

#guard runSteps 20 (.running doubleDropProgram [] [] []) =
  .trapped .doubleDrop [.dropLocal 0, .dropField 0 0, .dropField 0 1]

/-- Move transfers ownership; moved source is skipped at cleanup. -/
def moveProgram : List Stmt :=
  [.decl, .declUninit, .defer 7, .move 0 1]

#guard runSteps 20 (.running moveProgram [] [] []) =
  .done .normal [.deferRun 7, .dropLocal 1]

/-- Use after move and whole-use after partial move trap. -/
def useAfterMoveProgram : List Stmt :=
  [.decl, .decl, .move 0 1, .use 0]

#guard runSteps 10 (.running useAfterMoveProgram [] [] []) =
  .trapped .useAfterMove []

def partialMoveUseProgram : List Stmt :=
  [.declAggregate 2, .decl, .moveField 0 0 1, .useField 0 1, .use 0]

#guard runSteps 10 (.running partialMoveUseProgram [] [] []) =
  .trapped .useAfterMove []

def partialMoveFieldOkProgram : List Stmt :=
  [.declAggregate 2, .declUninit, .moveField 0 0 1, .useField 0 1, .exit .normal]

#guard runSteps 20 (.running partialMoveFieldOkProgram [] [] []) =
  .done .normal [.dropLocal 1, .dropLocal 0, .dropField 0 1]

/-- Explicit drop of a moved binding traps. -/
def dropMovedProgram : List Stmt :=
  [.decl, .decl, .move 0 1, .explicitDrop 0]

#guard runSteps 10 (.running dropMovedProgram [] [] []) =
  .trapped .useAfterMove []

/-- Erredefer only runs on error exits, including early-return success skipping. -/
def errOnlyProgram : List Stmt :=
  [.errdefer 9, .exit .earlyReturn]

#guard runSteps 10 (.running errOnlyProgram [] [] []) =
  .done .earlyReturn []

#guard runSteps 10 (.running errOnlyProgram [] [] []) ≠
  .done .earlyReturn [.deferRun 9]

/-- Direct cleanup-phase step order: all defers before all drops. -/
def cleanupStart : StepState :=
  .cleaning .normal [.live [], .live [.present, .moved]] [{ id := 5, isErr := false }] []

#guard runSteps 10 cleanupStart =
  .done .normal [.deferRun 5, .dropLocal 1, .dropLocal 0, .dropField 0 0]


/-! ## Fail-closed cleanup plan checker and repeat/loop expansion -/

/-- Total step budget sufficient for a statement list of length `n` with
`d` defers over `l` locals (one step per statement plus at most one normal
fallthrough step and the cleaning phase). -/
def planBudget (n d l : Nat) : Nat := n + 1 + (d + ((l + n) + 1))

/-- Deterministically execute a cleanup plan with an explicit budget; results
other than `.done` (trap, timeout, still running) are rejected. -/
def runCleanupPlan (locals : List BindState) (defers : List Entry)
    (stmts : List Stmt) : StepState :=
  runSteps (planBudget stmts.length defers.length locals.length)
    (.running stmts locals defers [])

def checkCleanupPlan (locals : List BindState) (defers : List Entry)
    (stmts : List Stmt) : Bool :=
  match runCleanupPlan locals defers stmts with
  | .done _ _ => true
  | _ => false

/-- Repeat a statement block `n` times (static unrolling model of a bounded
loop/for-range without dynamic `break`; the source loop/break layer is
modelled separately in `SourceTypeSystem`). -/
def repeatStatements : Nat → List Stmt → List Stmt
  | 0, _ => []
  | n + 1, body => body ++ repeatStatements n body

/-- Repeat a single statement `n` times. -/
def repeatStatement (n : Nat) (stmt : Stmt) : List Stmt :=
  List.replicate n stmt

/-! ### Executable cleanup-plan checks -/

#guard checkCleanupPlan [.live []] [] [.use 0, .exit .normal] = true
#guard checkCleanupPlan [.live [], .uninit] [] [.move 0 1] = true
#guard checkCleanupPlan [.live []] [] [.explicitDrop 0, .explicitDrop 0] = false
#guard checkCleanupPlan [.live []] [] [.trapOp] = false
#guard checkCleanupPlan [.live []] [] [.exit .earlyReturn] = true
#guard checkCleanupPlan [.uninit, .live [.present, .present]] [] [.moveField 1 0 0] = true
#guard checkCleanupPlan [.uninit, .live [.present, .present]] []
  [.moveField 1 0 0, .use 1] = false
#guard checkCleanupPlan [.live []] [{ id := 1, isErr := true }] [.exit .normal] = true
#guard checkCleanupPlan [.live []] [{ id := 1, isErr := true }] [.exit .error] = true
#guard (repeatStatement 3 .decl).length = 3
#guard (repeatStatements 2 [.decl, .use 0]).length = 4
#guard checkCleanupPlan [] [] (repeatStatement 4 .decl) = true

end Lore.Cleanup
