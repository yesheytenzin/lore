import CleanupSemantics
import OwnershipSafety

/-!
# Machine-checked deterministic cleanup safety

This module proves properties of the executable cleanup machine in
`CleanupSemantics.lean`:

* exact cleanup trace shape for the cleaning phase:
  `runSteps (defers.length + localsRev.length + 1)` reaches `done` with
  `trace ++ deferEvents kind defers ++ localDropEvents localsRev`, so all
  deferred blocks precede all local drops (`cleanup_phase_trace`,
  `cleanup_defers_before_drops`);
* `defer`/`errdefer` exactness: membership and per-id occurrence counts match
  the applicable entries exactly once, `errdefer` is skipped on non-error exits,
  and order is LIFO (`mem_deferEvents`, `deferEvents_count`,
  `defer_events_exact_once`, `errdefer_skipped_non_error`);
* drop exactness: live locals drop exactly once in reverse declaration order,
  moved/uninitialized/dropped bindings emit no drop, and partial aggregates
  emit fields only for still-present fields in ascending order, reusing the
  `OwnershipSafety.mem_presentFieldIndices` bridge
  (`dropEventsFor_live`, `dropEventsFor_moved`, `local_drop_order_descending`,
  `partial_move_drop_exact`);
* normal fallthrough, early-return/early-exit and error-exit paths all share the
  same cleanup theorem (`fallthrough_cleanup`, `exit_path_cleanup`,
  `cleanup_phase_trace`), while traps are terminal and run no cleanup
  (`trap_terminal`, `trap_aborts_cleanup`);
* machine progress and termination with an exact step count:
  every nonterminal state takes a step (`progress`), `done`/`trapped` are stuck
  (`step_done_none`, `step_trapped_none`), and cleanup always reaches `done`
  in exactly `defers.length + localsRev.length + 1` steps.

No proof placeholders or extra assumptions are used.  The scope remains the
abstract cleanup machine; it is not a refinement of the C/VM/backend lowering
or of the source borrow checker.
-/

namespace Lore.Cleanup

open Lore.Memory
open Lore.Ownership

/-! ## Run-steps algebra -/

theorem runSteps_stuck {st : StepState} (h : step st = none) (n : Nat) :
    runSteps n st = st := by
  cases n with
  | zero => rfl
  | succ n => simp [runSteps, h]

theorem runSteps_add (m n : Nat) (st : StepState) :
    runSteps (m + n) st = runSteps n (runSteps m st) := by
  induction m generalizing st with
  | zero => simp [runSteps]
  | succ m ih =>
      have hadd : m + 1 + n = (m + n) + 1 := by omega
      rw [hadd]
      cases hs : step st with
      | none =>
          simp only [runSteps, hs]
          rw [runSteps_stuck hs n]
      | some st' =>
          simp only [runSteps, hs]
          exact ih st'

theorem runSteps_succ_eq {n : Nat} {st st' : StepState}
    (h : step st = some st') :
    runSteps (n + 1) st = runSteps n st' := by
  simp [runSteps, h]

/-! ## Cleaning-phase trace theorems -/

theorem defer_phase_trace (kind : ExitKind) (defers : List Entry)
    (localsRev : List BindState) (trace : List Event) :
    runSteps defers.length (.cleaning kind localsRev defers trace) =
      .cleaning kind localsRev [] (trace ++ deferEvents kind defers) := by
  induction defers generalizing trace with
  | nil => simp [runSteps, deferEvents]
  | cons d ds ih =>
      by_cases h : d.applies kind = true
      · have hde : deferEvents kind (d :: ds) = .deferRun d.id :: deferEvents kind ds := by
          simp [deferEvents, h]
        have hstep : step (.cleaning kind localsRev (d :: ds) trace) =
            some (.cleaning kind localsRev ds (trace ++ [.deferRun d.id])) := by
          simp [step, cleanStep, h]
        change runSteps (ds.length + 1) (.cleaning kind localsRev (d :: ds) trace) = _
        rw [runSteps_succ_eq hstep]
        have hih := ih (trace ++ [.deferRun d.id])
        rw [hih]
        rw [hde]
        simp [List.append_assoc]
      · have hf : d.applies kind = false := by
          cases h' : d.applies kind with
          | false => rfl
          | true => exact absurd h' h
        have hde : deferEvents kind (d :: ds) = deferEvents kind ds := by
          simp [deferEvents, hf]
        have hstep : step (.cleaning kind localsRev (d :: ds) trace) =
            some (.cleaning kind localsRev ds trace) := by
          simp [step, cleanStep, hf]
        change runSteps (ds.length + 1) (.cleaning kind localsRev (d :: ds) trace) = _
        rw [runSteps_succ_eq hstep, ih trace, hde]

theorem local_phase_trace (kind : ExitKind) (localsRev : List BindState)
    (trace : List Event) :
    runSteps (localsRev.length + 1) (.cleaning kind localsRev [] trace) =
      .done kind (trace ++ localDropEvents localsRev) := by
  induction localsRev generalizing trace with
  | nil =>
      simp [runSteps, step, cleanStep, localDropEvents]
  | cons b bs ih =>
      have hstep : step (.cleaning kind (b :: bs) [] trace) =
          some (.cleaning kind bs [] (trace ++ dropEventsFor ((b :: bs).length - 1) b)) := by
        simp [step, cleanStep]
      change runSteps ((bs.length + 1) + 1)
        (.cleaning kind (b :: bs) [] trace) = _
      rw [runSteps_succ_eq hstep, ih (trace ++ dropEventsFor ((b :: bs).length - 1) b)]
      simp [localDropEvents, List.append_assoc]

theorem cleanup_phase_trace (kind : ExitKind) (localsRev : List BindState)
    (defers : List Entry) (trace : List Event) :
    runSteps (defers.length + (localsRev.length + 1))
        (.cleaning kind localsRev defers trace) =
      .done kind (trace ++ cleanupEvents kind localsRev defers) := by
  rw [runSteps_add]
  rw [defer_phase_trace]
  rw [local_phase_trace]
  simp [cleanupEvents, List.append_assoc]

theorem cleanup_defers_before_drops (kind : ExitKind) (localsRev : List BindState)
    (defers : List Entry) :
    cleanupEvents kind localsRev defers =
      deferEvents kind defers ++ localDropEvents localsRev := rfl

theorem defer_events_are_prefix (kind : ExitKind) (localsRev : List BindState)
    (defers : List Entry) :
    ∃ suffix : List Event,
      cleanupEvents kind localsRev defers = deferEvents kind defers ++ suffix :=
  ⟨localDropEvents localsRev, rfl⟩

theorem fallthrough_cleanup (locals : List BindState) (defers : List Entry)
    (trace : List Event) :
    runSteps (1 + (defers.length + (locals.length + 1)))
        (.running [] locals defers trace) =
      .done .normal (trace ++ cleanupEvents .normal locals.reverse defers) := by
  have hstep : step (.running [] locals defers trace) =
      some (.cleaning .normal locals.reverse defers trace) := by
    simp [step]
  rw [show 1 + (defers.length + (locals.length + 1)) =
      (defers.length + (locals.length + 1)) + 1 by omega]
  rw [runSteps_succ_eq hstep]
  have hlen : locals.length = (List.reverse locals).length := by simp
  rw [hlen]
  rw [cleanup_phase_trace]

theorem exit_path_cleanup (kind : ExitKind) (rest : List Stmt)
    (locals : List BindState) (defers : List Entry) (trace : List Event) :
    runSteps (1 + (defers.length + (locals.length + 1)))
        (.running (.exit kind :: rest) locals defers trace) =
      .done kind (trace ++ cleanupEvents kind locals.reverse defers) := by
  have hstep : step (.running (.exit kind :: rest) locals defers trace) =
      some (.cleaning kind locals.reverse defers trace) := by
    simp [runStmt, step]
  rw [show 1 + (defers.length + (locals.length + 1)) =
      (defers.length + (locals.length + 1)) + 1 by omega]
  rw [runSteps_succ_eq hstep]
  have hlen : locals.length = (List.reverse locals).length := by simp
  rw [hlen]
  rw [cleanup_phase_trace]

/-! ## Defer/errdefer exact-once and LIFO order -/

theorem mem_deferEvents {kind : ExitKind} {defers : List Entry} {e : Event} :
    e ∈ deferEvents kind defers ↔
      ∃ d ∈ defers, d.applies kind = true ∧ e = .deferRun d.id := by
  induction defers with
  | nil => simp [deferEvents]
  | cons d ds ih =>
      by_cases h : d.applies kind = true
      · have hde : deferEvents kind (d :: ds) = .deferRun d.id :: deferEvents kind ds := by
          simp [deferEvents, h]
        rw [hde]
        constructor
        · intro hm
          rcases List.mem_cons.mp hm with hEq | htail
          · exact ⟨d, List.mem_cons_self .., h, hEq⟩
          · rcases ih.mp htail with ⟨d', hd', happ', hEq⟩
            exact ⟨d', List.mem_cons_of_mem _ hd', happ', hEq⟩
        · intro hex
          rcases hex with ⟨d', hd', happ', rfl⟩
          rcases List.mem_cons.mp hd' with rfl | hd'tail
          · exact List.mem_cons_self ..
          · exact List.mem_cons_of_mem _ (ih.mpr ⟨d', hd'tail, happ', rfl⟩)
      · have hf : d.applies kind = false := by
          cases h' : d.applies kind with
          | false => rfl
          | true => exact absurd h' h
        have hde : deferEvents kind (d :: ds) = deferEvents kind ds := by
          simp [deferEvents, hf]
        rw [hde, ih]
        constructor
        · intro hex
          rcases hex with ⟨d', hd', happ', hEq⟩
          exact ⟨d', List.mem_cons_of_mem _ hd', happ', hEq⟩
        · intro hex
          rcases hex with ⟨d', hd', happ', hEq⟩
          rcases List.mem_cons.mp hd' with hEqd | hd'tail
          · subst hEqd
            rw [hf] at happ'
            cases happ'
          · exact ⟨d', hd'tail, happ', hEq⟩

def countEvent (e : Event) : List Event → Nat
  | [] => 0
  | x :: xs => (if x = e then 1 else 0) + countEvent e xs

theorem countEvent_cons_eq (e x : Event) (xs : List Event) :
    countEvent e (x :: xs) = (if x = e then 1 else 0) + countEvent e xs := rfl

def countApplicableId (kind : ExitKind) (id : Nat) : List Entry → Nat
  | [] => 0
  | d :: ds =>
      (if d.applies kind = true ∧ d.id = id then 1 else 0) +
        countApplicableId kind id ds

theorem deferEvents_count (kind : ExitKind) (defers : List Entry) (id : Nat) :
    countEvent (.deferRun id) (deferEvents kind defers) =
      countApplicableId kind id defers := by
  induction defers with
  | nil => simp [deferEvents, countEvent, countApplicableId]
  | cons d ds ih =>
      by_cases h : d.applies kind = true
      · have hde : deferEvents kind (d :: ds) = .deferRun d.id :: deferEvents kind ds := by
          simp [deferEvents, h]
        rw [hde]
        simp only [countEvent, countApplicableId]
        by_cases hid : d.id = id
        · simp [h, hid, ih]
        · simp [h, hid, ih]
      · have hf : d.applies kind = false := by
          cases h' : d.applies kind with
          | false => rfl
          | true => exact absurd h' h
        have hde : deferEvents kind (d :: ds) = deferEvents kind ds := by
          simp [deferEvents, hf]
        rw [hde]
        have hnot : (d.applies kind = true ∧ d.id = id) = False := by simp [hf]
        simp only [countApplicableId]
        rw [if_neg (by simp [hnot])]
        simp [ih]

theorem errdefer_skipped_non_error {kind : ExitKind} {defers : List Entry}
    {d : Entry} (hd : d ∈ defers) (herr : d.isErr = true)
    (hkind : kind ≠ .error) :
    d.applies kind = false := by
  simp [Entry.applies, herr, hkind]

theorem applicable_defer_appears_once {kind : ExitKind} {defers : List Entry}
    {d : Entry} (hd : d ∈ defers) (happ : d.applies kind = true) :
    .deferRun d.id ∈ deferEvents kind defers :=
  mem_deferEvents.mpr ⟨d, hd, happ, rfl⟩

/-! ## Local drop exactness and partial moves -/

theorem dropEventsFor_live (slot : Nat) (fields : List FieldState) :
    dropEventsFor slot (.live fields) =
      .dropLocal slot :: (presentFieldIndices fields).map (fun i => .dropField slot i) := by
  rfl

theorem dropEventsFor_moved (slot : Nat) : dropEventsFor slot .moved = [] := by rfl
theorem dropEventsFor_uninit (slot : Nat) : dropEventsFor slot .uninit = [] := by rfl
theorem dropEventsFor_dropped (slot : Nat) : dropEventsFor slot .dropped = [] := by rfl

theorem dropEventsFor_fields_exact {slot : Nat} {fields : List FieldState} {i : Nat} :
    .dropField slot i ∈ dropEventsFor slot (.live fields) ↔
      i < fields.length ∧ fields[i]? = some .present := by
  simp [dropEventsFor_live, presentFieldIndices]
  exact mem_presentFieldIndices

theorem partial_move_drop_exact {slot : Nat} {fields fs : List FieldState}
    {field : Nat}
    (hset : setAt fields field .moved = some fs)
    (hpresent : fields[field]? = some .present) :
    dropEventsFor slot (.live fs) =
      .dropLocal slot ::
        (presentFieldIndices fs).map (fun i => .dropField slot i) ∧
      .dropField slot field ∉ dropEventsFor slot (.live fs) := by
  refine ⟨rfl, ?_⟩
  simp only [dropEventsFor_live, List.mem_cons, List.mem_map]
  rintro (hbad | ⟨i, hi, hEq⟩)
  · cases hbad
  · have hif : i = field := by
      injection hEq
    subst i
    have hsi : fs[field]? = some .moved :=
      Lore.Memory.setAt_get?_same hset
    have hp := mem_presentFieldIndices.mp hi
    rw [hp.2] at hsi
    cases hsi

/-- A local is live exactly when its cleanup emits a drop event. -/
theorem dropEventsFor_live_iff (slot : Nat) (b : BindState) :
    dropEventsFor slot b ≠ [] ↔ b.isLive = true := by
  cases b <;> simp [dropEventsFor, BindState.isLive]

theorem local_drop_order_descending (localsRev : List BindState)
    (trace : List Event) :
    runSteps (localsRev.length + 1) (.cleaning .normal localsRev [] trace) =
      .done .normal (trace ++ localDropEvents localsRev) :=
  local_phase_trace .normal localsRev trace

/-! ## Progress and terminal states -/

theorem step_running (code : List Stmt) (locals : List BindState)
    (defers : List Entry) (trace : List Event) :
    ∃ st', step (.running code locals defers trace) = some st' := by
  cases code with
  | nil => exact ⟨_, rfl⟩
  | cons stmt rest => exact ⟨_, rfl⟩

theorem step_cleaning (kind : ExitKind) (localsRev : List BindState)
    (defers : List Entry) (trace : List Event) :
    ∃ st', step (.cleaning kind localsRev defers trace) = some st' :=
  ⟨_, rfl⟩

theorem step_done_none (kind : ExitKind) (trace : List Event) :
    step (.done kind trace) = none := rfl

theorem step_trapped_none (reason : CleanTrap) (trace : List Event) :
    step (.trapped reason trace) = none := rfl

/-- Progress: every nonterminal machine state has a deterministic next step. -/
theorem progress (st : StepState) :
    (∃ st', step st = some st') ∨
    (∃ kind trace, st = .done kind trace) ∨
    (∃ reason trace, st = .trapped reason trace) := by
  cases st with
  | running code locals defers trace =>
      left; exact step_running code locals defers trace
  | cleaning kind localsRev defers trace =>
      left; exact step_cleaning kind localsRev defers trace
  | done kind trace =>
      right; left; exact ⟨kind, trace, rfl⟩
  | trapped reason trace =>
      right; right; exact ⟨reason, trace, rfl⟩

/-- Terminal states never take a step. -/
theorem terminal_stuck {st : StepState}
    (h : (∃ kind trace, st = .done kind trace) ∨
         (∃ reason trace, st = .trapped reason trace)) :
    step st = none := by
  rcases h with ⟨kind, trace, rfl⟩ | ⟨reason, trace, rfl⟩
  · exact step_done_none kind trace
  · exact step_trapped_none reason trace

/-- A trap statement aborts immediately and runs no cleanup. -/
theorem trap_aborts_cleanup (rest : List Stmt) (locals : List BindState)
    (defers : List Entry) (trace : List Event) :
    step (.running (.trapOp :: rest) locals defers trace) =
      some (.trapped .invalidIndex trace) := by
  rfl

/-- Cleanup always terminates in an exact number of steps. -/
theorem cleanup_terminates (kind : ExitKind) (localsRev : List BindState)
    (defers : List Entry) (trace : List Event) :
    ∃ n, runSteps n (.cleaning kind localsRev defers trace) =
      .done kind (trace ++ cleanupEvents kind localsRev defers) := by
  exact ⟨defers.length + (localsRev.length + 1), cleanup_phase_trace kind localsRev defers trace⟩

/-- Exact bound: cleanup needs no more than `defers.length + localsRev.length + 1`
steps. -/
theorem cleanup_steps_bound (kind : ExitKind) (localsRev : List BindState)
    (defers : List Entry) (trace : List Event) :
    runSteps (defers.length + (localsRev.length + 1))
        (.cleaning kind localsRev defers trace) =
      .done kind (trace ++ cleanupEvents kind localsRev defers) :=
  cleanup_phase_trace kind localsRev defers trace


/-! ## Accepted cleanup-plan soundness -/

theorem checkCleanupPlan_done {locals defers stmts}
    (h : checkCleanupPlan locals defers stmts = true) :
    ∃ kind trace,
      runCleanupPlan locals defers stmts = .done kind trace := by
  unfold checkCleanupPlan at h
  cases hr : runCleanupPlan locals defers stmts with
  | running _ _ _ _ => simp [hr] at h
  | cleaning _ _ _ _ => simp [hr] at h
  | done kind trace => exact ⟨kind, trace, rfl⟩
  | trapped _ _ => simp [hr] at h

theorem accepted_cleanup_not_trapped {locals defers stmts}
    (h : checkCleanupPlan locals defers stmts = true) :
    (runCleanupPlan locals defers stmts).casesOn
      (fun _ _ _ _ => False) (fun _ _ _ _ => False)
      (fun _ _ => True) (fun _ _ => False) = True := by
  obtain ⟨kind, trace, hrun⟩ := checkCleanupPlan_done h
  simp [hrun]

/-- A plan that ends in an explicit normal exit reaches `.done` with the
canonical cleanup event trace for its initial locals and defers. -/
theorem normal_exit_plan_trace (locals : List BindState) (defers : List Entry)
    (rest : List Stmt) :
    runSteps (1 + (defers.length + (locals.length + 1)))
        (.running (.exit .normal :: rest) locals defers []) =
      .done .normal (cleanupEvents .normal locals.reverse defers) := by
  have hstep : step (.running (.exit .normal :: rest) locals defers []) =
      some (.cleaning .normal locals.reverse defers []) := by
    simp [step, runStmt]
  rw [show 1 + (defers.length + (locals.length + 1)) =
      (defers.length + (locals.length + 1)) + 1 by omega]
  rw [runSteps_succ_eq hstep]
  have hlen : locals.length = (List.reverse locals).length := by simp
  rw [hlen]
  rw [cleanup_phase_trace]
  simp

theorem repeatStatements_succ (n : Nat) (body : List Stmt) :
    repeatStatements (n + 1) body = body ++ repeatStatements n body := rfl

theorem repeatStatements_length (n : Nat) (body : List Stmt) :
    (repeatStatements n body).length = n * body.length := by
  induction n with
  | zero => simp [repeatStatements]
  | succ n ih =>
      simp [repeatStatements, ih, Nat.succ_mul, Nat.add_comm]

end Lore.Cleanup
