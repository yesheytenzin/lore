import OwnershipSemantics
import MemorySafety

/-!
# Machine-checked ownership, borrowing, view-lifetime and partial-move safety

This module proves the safety properties of the executable ownership model in
`OwnershipSemantics.lean`:

* move transfer leaves a `.moved` tombstone in the source, so a second move or
  use-after-move traps;
* dropping/freeing tombstones the binding (and box heap cell) and rejects
  double-drop/double-free;
* shared/exclusive loans conflict, reject moving/dropping a borrowed owner,
  and views become dangling after loan end/frame exit; returning a view of the
  escaping frame's local origin is rejected while an outer/parameter origin is
  accepted;
* partial field moves preserve untouched fields, reject whole use and use of
  the moved field, and drop exactly the remaining present fields in declaration
  order;
* box ownership uniqueness is preserved by the state-changing operations, and
  a bridge maps the model into `MemorySemantics`/`MemorySafety` so the existing
  flat-heap liveness/free/raw-pointer trap theorems apply.

No proof placeholders or extra assumptions are used.  The
model is still an abstraction: it does not prove the C/VM ownership checker,
interprocedural borrow propagation, NLL liveness inference, or source parser
diagnostics.
-/

namespace Lore.Ownership

open Lore.Memory

/-! ## Basic helper facts -/

theorem setAt_get_some {α : Type} {l l' : List α} {i : Nat} {v : α}
    (h : setAt l i v = some l') : l'[i]? = some v := by
  exact Lore.Memory.setAt_get?_same h

theorem setAt_get_other {α : Type} {l l' : List α} {i : Nat} {v : α}
    (h : setAt l i v = some l') {j : Nat} (hne : j ≠ i) : l'[j]? = l[j]? := by
  exact Lore.Memory.setAt_get?_ne h hne

theorem setAt_len {α : Type} {l l' : List α} {i : Nat} {v : α}
    (h : setAt l i v = some l') : l'.length = l.length := by
  exact Lore.Memory.setAt_length h

theorem killCell_get_dead {heap heap' : List Cell} {cell : Nat} {c : Cell}
    (hget : heap[cell]? = some c)
    (hkill : killCell heap cell = some heap') :
    heap'[cell]? = some { c with alive := false } ∧
      ∀ j, j ≠ cell → heap'[j]? = heap[j]? := by
  unfold killCell at hkill
  rw [hget] at hkill
  exact ⟨Lore.Memory.setAt_get?_same hkill,
    fun _ hj => Lore.Memory.setAt_get?_ne hkill hj⟩

theorem killCell_length {heap heap' : List Cell} {cell : Nat}
    (h : killCell heap cell = some heap') : heap'.length = heap.length := by
  unfold killCell at h
  cases hget : heap[cell]? with
  | none => simp [hget] at h
  | some c =>
      rw [hget] at h
      exact Lore.Memory.setAt_length h

/-! ## Move/use-after-move exclusion -/

theorem moveSlot_moved_src_traps {s src dst b}
    (hget : s.slots[src]? = some b) (hmoved : b.state = .moved) :
    moveSlot s src dst = .trap .useAfterMove := by
  unfold moveSlot
  rw [hget]
  dsimp only
  by_cases c1 : (!frameActive s b.frame) = true
  · rw [if_pos c1]
  · have hc1 : (!frameActive s b.frame) = false := by simp [c1]
    simp [hc1, hmoved, BindState.wholeLive]

theorem useWhole_moved_traps {s slot b}
    (hget : s.slots[slot]? = some b) (hmoved : b.state = .moved) :
    useWhole s slot = .trap .useAfterMove := by
  unfold useWhole
  rw [hget]
  dsimp only
  by_cases c1 : (!frameActive s b.frame) = true
  · rw [if_pos c1]
  · have hc1 : (!frameActive s b.frame) = false := by simp [c1]
    simp only [hc1, Bool.false_eq_true, if_false]
    simp [hmoved]

theorem useWhole_dropped_traps {s slot b}
    (hget : s.slots[slot]? = some b) (hdropped : b.state = .dropped) :
    useWhole s slot = .trap .useAfterMove := by
  unfold useWhole
  rw [hget]
  dsimp only
  by_cases c1 : (!frameActive s b.frame) = true
  · rw [if_pos c1]
  · have hc1 : (!frameActive s b.frame) = false := by simp [c1]
    simp only [hc1, Bool.false_eq_true, if_false]
    simp [hdropped]

theorem useField_moved_traps {s slot field b}
    (hget : s.slots[slot]? = some b)
    (hstate : ∃ fields, b.state = .live fields ∧ fields[field]? = some .moved) :
    useField s slot field = .trap .useAfterMove := by
  rcases hstate with ⟨fields, hs, hf⟩
  unfold useField
  rw [hget]
  dsimp only
  by_cases c1 : (!frameActive s b.frame) = true
  · rw [if_pos c1]
  · have hc1 : (!frameActive s b.frame) = false := by simp [c1]
    simp only [hc1, Bool.false_eq_true, if_false]
    simp [hs, hf]

theorem moveSlot_ok_src_moved {s s' src dst}
    (h : moveSlot s src dst = .ok s') :
    ∃ sb db, s.slots[src]? = some sb ∧ s.slots[dst]? = some db ∧
      s'.slots[src]? = some { sb with state := .moved } ∧
      s'.slots[dst]? = some { db with state := sb.state } ∧
      s'.heap = s.heap ∧ s'.activeFrames = s.activeFrames ∧
      s'.loans = s.loans ∧ db.state.canInit = true ∧
      ∃ slots1 slots2, setAt s.slots src { sb with state := .moved } = some slots1 ∧
        setAt slots1 dst { db with state := sb.state } = some slots2 ∧
        s' = { s with slots := slots2 } ∧ sb.state.wholeLive = true ∧ src ≠ dst := by
  unfold moveSlot at h
  cases hsrc : s.slots[src]? with
  | none => simp [hsrc] at h
  | some sb =>
      rw [hsrc] at h
      cases hdst : s.slots[dst]? with
      | none => rw [hdst] at h; repeat (first | split at h | cases h)
      | some db =>
          rw [hdst] at h
          simp only [moveSlot] at h
          by_cases c1 : (!frameActive s sb.frame) = true
          · rw [if_pos c1] at h; cases h
          · have hc1 : (!frameActive s sb.frame) = false := by simp [c1]
            simp only [hc1, Bool.false_eq_true, if_false] at h
            by_cases c2 : (!sb.state.wholeLive) = true
            · rw [if_pos c2] at h
              cases hs : sb.state <;> simp only [hs] at h
              all_goals repeat (first | split at h | cases h)
            · have hc2 : (!sb.state.wholeLive) = false := by simp [c2]
              simp only [hc2, Bool.false_eq_true, if_false] at h
              by_cases c3 : slotBorrowed s src = true
              · rw [if_pos c3] at h; cases h
              · have hc3 : slotBorrowed s src = false := by simp [c3]
                simp only [hc3, Bool.false_eq_true, if_false] at h
                by_cases c4 : src = dst
                · rw [if_pos c4] at h; cases h
                · rw [if_neg c4] at h
                  by_cases c5 : (!frameActive s db.frame) = true
                  · rw [if_pos c5] at h; cases h
                  · have hc5 : (!frameActive s db.frame) = false := by simp [c5]
                    simp only [hc5, Bool.false_eq_true, if_false] at h
                    by_cases c6 : (!db.state.canInit) = true
                    · rw [if_pos c6] at h; cases h
                    · have hc6 : (!db.state.canInit) = false := by simp [c6]
                      simp only [hc6, Bool.false_eq_true, if_false] at h
                      have hcanInit : db.state.canInit = true := by
                        cases h' : db.state.canInit <;> simp_all
                      cases hset1 : setAt s.slots src { sb with state := .moved } with
                      | none => simp [hset1] at h
                      | some slots1 =>
                          simp only [hset1] at h
                          cases hset2 : setAt slots1 dst { db with state := sb.state } with
                          | none => simp [hset2] at h
                          | some slots2 =>
                              simp only [hset2] at h
                              injection h with hsEq
                              cases hsEq
                              dsimp only
                              have hwholeSrc : sb.state.wholeLive = true := by
                                cases h' : sb.state.wholeLive <;> simp_all
                              refine ⟨sb, db, rfl, rfl, ?_, ?_, rfl, rfl, rfl, hcanInit,
                                slots1, slots2, hset1, hset2, rfl, hwholeSrc, c4⟩
                              · have hsrc2 : slots2[src]? = slots1[src]? :=
                                  Lore.Memory.setAt_get?_ne hset2 (fun hEq => c4 hEq)
                                rw [hsrc2]
                                exact Lore.Memory.setAt_get?_same hset1
                              · exact Lore.Memory.setAt_get?_same hset2

theorem moveSlot_ok_then_move_traps {s s' src dst dst2}
    (h : moveSlot s src dst = .ok s') :
    moveSlot s' src dst2 = .trap .useAfterMove := by
  rcases moveSlot_ok_src_moved h with
    ⟨sb, db, hsrc, hdst, hsrc', hdst', hh, hf, hl, hci, sl1, sl2, hs1, hs2, hshape, hwhole, hne⟩
  exact moveSlot_moved_src_traps hsrc' rfl

theorem moveSlot_ok_then_use_traps {s s' src dst}
    (h : moveSlot s src dst = .ok s') :
    useWhole s' src = .trap .useAfterMove := by
  rcases moveSlot_ok_src_moved h with
    ⟨sb, db, hsrc, hdst, hsrc', hdst', hh, hf, hl, hci, sl1, sl2, hs1, hs2, hshape, hwhole, hne⟩
  exact useWhole_moved_traps hsrc' rfl

theorem moveSlot_ok_moved_state {s s' src dst}
    (h : moveSlot s src dst = .ok s') :
    ∃ b, s'.slots[src]? = some b ∧ b.state = .moved := by
  rcases moveSlot_ok_src_moved h with
    ⟨sb, db, hsrc, hdst, hsrc', hdst', hh, hf, hl, hci, sl1, sl2, hs1, hs2, hshape, hwhole, hne⟩
  exact ⟨_, hsrc', rfl⟩

/-! ## Double-drop and double-free exclusion -/

theorem dropSlot_ok_slot_dropped {s s' slot fields}
    (h : dropSlot s slot = .ok (s', fields)) :
    ∃ b, s.slots[slot]? = some b ∧
      s'.slots[slot]? = some { b with state := .dropped } ∧
      s'.activeFrames = s.activeFrames ∧ s'.loans = s.loans := by
  unfold dropSlot at h
  cases hslot : s.slots[slot]? with
  | none => simp [hslot] at h
  | some b =>
      rw [hslot] at h
      dsimp only at h
      by_cases c1 : (!frameActive s b.frame) = true
      · rw [if_pos c1] at h; cases h
      · have hc1 : (!frameActive s b.frame) = false := by simp [c1]
        simp only [hc1, Bool.false_eq_true, if_false] at h
        by_cases c2 : slotBorrowed s slot = true
        · rw [if_pos c2] at h; cases h
        · have hc2 : slotBorrowed s slot = false := by simp [c2]
          simp only [hc2, Bool.false_eq_true, if_false] at h
          cases hs : b.state with
          | uninit => simp [hs] at h
          | moved => simp [hs] at h
          | dropped => simp [hs] at h
          | live fs =>
              simp only [hs] at h
              cases hset : setAt s.slots slot { b with state := .dropped } with
              | none => simp [hset] at h
              | some slots' =>
                  simp only [hset] at h
                  injection h with hsEq
                  cases hsEq
                  dsimp only
                  exact ⟨b, rfl, Lore.Memory.setAt_get?_same hset, rfl, rfl⟩
          | boxed cell =>
              simp only [hs] at h
              cases hheap : s.heap[cell]? with
              | none => simp [hheap] at h
              | some c =>
                  simp only [hheap] at h
                  by_cases ca : (!c.alive) = true
                  · rw [if_pos ca] at h; cases h
                  · have hca : (!c.alive) = false := by simp [ca]
                    simp only [hca, Bool.false_eq_true, if_false] at h
                    cases hkill : killCell s.heap cell with
                    | none => simp [hkill] at h
                    | some heap' =>
                        simp only [hkill] at h
                        cases hset : setAt s.slots slot { b with state := .dropped } with
                        | none => simp [hset] at h
                        | some slots' =>
                            simp only [hset] at h
                            injection h with hsEq
                            cases hsEq
                            dsimp only
                            exact ⟨b, rfl, Lore.Memory.setAt_get?_same hset, rfl, rfl⟩

theorem dropSlot_ok_frame_active {s s' slot fields}
    (h : dropSlot s slot = .ok (s', fields)) :
    ∃ b, s.slots[slot]? = some b ∧ frameActive s b.frame = true := by
  unfold dropSlot at h
  cases hslot : s.slots[slot]? with
  | none => simp [hslot] at h
  | some b =>
      rw [hslot] at h
      dsimp only at h
      by_cases c1 : (!frameActive s b.frame) = true
      · rw [if_pos c1] at h; cases h
      · have hf : frameActive s b.frame = true := by
          cases h' : frameActive s b.frame <;> simp_all
        exact ⟨b, rfl, hf⟩

theorem dropSlot_then_drop_traps {s s' slot fields}
    (h : dropSlot s slot = .ok (s', fields)) :
    dropSlot s' slot = .trap .doubleDrop := by
  obtain ⟨b0, hslot0, hframe0⟩ := dropSlot_ok_frame_active h
  obtain ⟨b, hslot, hslot', hframes, hloans⟩ := dropSlot_ok_slot_dropped h
  have hbEq : b = b0 := by
    rw [hslot] at hslot0
    injection hslot0
  subst hbEq
  unfold dropSlot
  rw [hslot']
  have hframe : frameActive s' b.frame = true := by
    unfold frameActive inFrames
    rw [hframes]
    exact hframe0
  have hborrow : slotBorrowed s' slot = false := by
    unfold slotBorrowed slotOrigin
    simp [hslot']
  simp [hframe, hborrow]

theorem freeBoxSlot_ok_frame_active {s s' slot}
    (h : freeBoxSlot s slot = .ok s') :
    ∃ b, s.slots[slot]? = some b ∧ frameActive s b.frame = true := by
  unfold freeBoxSlot at h
  cases hslot : s.slots[slot]? with
  | none => simp [hslot] at h
  | some b =>
      rw [hslot] at h
      dsimp only at h
      by_cases c1 : (!frameActive s b.frame) = true
      · rw [if_pos c1] at h; cases h
      · have hf : frameActive s b.frame = true := by
          cases h' : frameActive s b.frame <;> simp_all
        exact ⟨b, rfl, hf⟩

theorem freeBoxSlot_ok_dropped_slot {s s' slot}
    (h : freeBoxSlot s slot = .ok s') :
    ∃ b, s.slots[slot]? = some b ∧
      s'.slots[slot]? = some { b with state := .dropped } ∧
      s'.activeFrames = s.activeFrames ∧ s'.loans = s.loans := by
  unfold freeBoxSlot at h
  cases hslot : s.slots[slot]? with
  | none => simp [hslot] at h
  | some b =>
      rw [hslot] at h
      dsimp only at h
      by_cases c1 : (!frameActive s b.frame) = true
      · rw [if_pos c1] at h; cases h
      · have hc1 : (!frameActive s b.frame) = false := by simp [c1]
        simp only [hc1, Bool.false_eq_true, if_false] at h
        by_cases c2 : slotBorrowed s slot = true
        · rw [if_pos c2] at h; cases h
        · have hc2 : slotBorrowed s slot = false := by simp [c2]
          simp only [hc2, Bool.false_eq_true, if_false] at h
          cases hs : b.state with
          | uninit => simp [hs] at h
          | moved => simp [hs] at h
          | dropped => simp [hs] at h
          | live fs => simp [hs] at h
          | boxed cell =>
              simp only [hs] at h
              cases hheap : s.heap[cell]? with
              | none => simp [hheap] at h
              | some c =>
                  simp only [hheap] at h
                  by_cases ca : (!c.alive) = true
                  · rw [if_pos ca] at h; cases h
                  · have hca : (!c.alive) = false := by simp [ca]
                    simp only [hca, Bool.false_eq_true, if_false] at h
                    cases hkill : killCell s.heap cell with
                    | none => simp [hkill] at h
                    | some heap' =>
                        simp only [hkill] at h
                        cases hset : setAt s.slots slot { b with state := .dropped } with
                        | none => simp [hset] at h
                        | some slots' =>
                            simp only [hset] at h
                            injection h with hsEq
                            cases hsEq
                            dsimp only
                            exact ⟨b, rfl, Lore.Memory.setAt_get?_same hset, rfl, rfl⟩

theorem freeBoxSlot_then_free_traps {s s' slot}
    (h : freeBoxSlot s slot = .ok s') :
    freeBoxSlot s' slot = .trap .doubleFree := by
  obtain ⟨b0, hslot0, hframe0⟩ := freeBoxSlot_ok_frame_active h
  obtain ⟨b, hslot, hslot', hframes, hloans⟩ := freeBoxSlot_ok_dropped_slot h
  have hbEq : b = b0 := by
    rw [hslot] at hslot0
    injection hslot0
  subst hbEq
  unfold freeBoxSlot
  rw [hslot']
  have hframe : frameActive s' b.frame = true := by
    unfold frameActive inFrames
    rw [hframes]
    exact hframe0
  have hborrow : slotBorrowed s' slot = false := by
    unfold slotBorrowed slotOrigin
    simp [hslot']
  simp [hframe, hborrow]

theorem freeBoxSlot_dead_cell_traps {s slot b cell c}
    (hslot : s.slots[slot]? = some b) (hbox : b.state = .boxed cell)
    (hframe : frameActive s b.frame = true)
    (hborrow : slotBorrowed s slot = false)
    (hheap : s.heap[cell]? = some c) (hdead : c.alive = false) :
    freeBoxSlot s slot = .trap .doubleFree := by
  unfold freeBoxSlot
  rw [hslot]
  simp only [hbox]
  simp [hframe, hborrow, hheap, hdead]

theorem freeBoxSlot_borrowed_traps {s slot b cell}
    (hslot : s.slots[slot]? = some b) (hbox : b.state = .boxed cell)
    (hframe : frameActive s b.frame = true)
    (hborrow : slotBorrowed s slot = true) :
    freeBoxSlot s slot = .trap .dropBorrowed := by
  unfold freeBoxSlot
  rw [hslot]
  simp only [hbox]
  simp [hframe, hborrow]

/-! ## Borrow conflicts and borrowed-owner move/drop rejection -/

theorem borrow_shared_conflicts_exclusive {s owner l length}
    (hl : l ∈ s.loans) (howner : l.owner = owner)
    (hkind : l.kind = .exclusive) (hlive : originLive s owner = true) :
    borrowView s owner true length = .trap .borrowConflict := by
  unfold borrowView
  have hnot : (!originLive s owner) = false := by simp [hlive]
  simp only [hnot, Bool.false_eq_true, if_false]
  have hconf : borrowConflicts s owner true = true := by
    unfold borrowConflicts
    exact List.any_eq_true.mpr ⟨l, hl, by simp [howner, hkind]⟩
  simp [hconf]

theorem borrow_exclusive_conflicts_any {s owner l length}
    (hl : l ∈ s.loans) (howner : l.owner = owner)
    (hlive : originLive s owner = true) :
    borrowView s owner false length = .trap .borrowConflict := by
  unfold borrowView
  have hnot : (!originLive s owner) = false := by simp [hlive]
  simp only [hnot, Bool.false_eq_true, if_false]
  have hconf : borrowConflicts s owner false = true := by
    unfold borrowConflicts
    exact List.any_eq_true.mpr ⟨l, hl, by simp [howner]⟩
  simp [hconf]

theorem borrowView_ok_new_view {s s' owner ro len vid}
    (h : borrowView s owner ro len = .ok (s', vid)) :
    ∃ v, s'.views[vid]? = some v ∧ v.owner = owner ∧ v.loanId = s.nextLoan := by
  unfold borrowView at h
  by_cases c1 : (!originLive s owner) = true
  · rw [if_pos c1] at h; cases h
  · have hc1 : (!originLive s owner) = false := by simp [c1]
    simp only [hc1, Bool.false_eq_true, if_false] at h
    by_cases c2 : borrowConflicts s owner ro = true
    · rw [if_pos c2] at h; cases h
    · have hc2 : borrowConflicts s owner ro = false := by simp [c2]
      simp only [hc2, Bool.false_eq_true, if_false] at h
      injection h with hsEq
      cases hsEq
      dsimp only
      refine ⟨{ loanId := s.nextLoan, owner := owner, readonly := ro, length := len }, ?_, rfl, rfl⟩
      rw [List.getElem?_append_right (Nat.le_refl s.views.length)]
      simp [Lore.Memory.getElem?_singleton]

theorem moveSlot_borrowed_traps {s src dst b}
    (hslot : s.slots[src]? = some b) (hframe : frameActive s b.frame = true)
    (hwhole : b.state.wholeLive = true) (hborrow : slotBorrowed s src = true) :
    moveSlot s src dst = .trap .moveBorrowed := by
  unfold moveSlot
  rw [hslot]
  simp [hframe, hwhole, hborrow]

theorem dropSlot_borrowed_traps {s slot b}
    (hslot : s.slots[slot]? = some b) (hframe : frameActive s b.frame = true)
    (hborrow : slotBorrowed s slot = true) :
    dropSlot s slot = .trap .dropBorrowed := by
  unfold dropSlot
  rw [hslot]
  simp [hframe, hborrow]

/-! ## View liveness and owner-escape rejection -/

theorem checkView_missing_loan_traps {s vid v}
    (hview : s.views[vid]? = some v)
    (hmissing : ¬ ∃ l ∈ s.loans, l.id = v.loanId) :
    checkView s vid = .trap .danglingView := by
  unfold checkView
  rw [hview]
  have hany : s.loans.any (fun l => decide (l.id = v.loanId)) = false := by
    cases h : s.loans.any (fun l => decide (l.id = v.loanId)) with
    | false => rfl
    | true =>
        exfalso
        have := List.any_eq_true.mp h
        rcases this with ⟨l, hl, hdec⟩
        exact hmissing ⟨l, hl, of_decide_eq_true hdec⟩
  have hnot : (!s.loans.any (fun l => decide (l.id = v.loanId))) = true := by simp [hany]
  simp [hnot]

theorem checkView_dead_origin_traps {s vid v}
    (hview : s.views[vid]? = some v)
    (hloan : s.loans.any (fun l => decide (l.id = v.loanId)) = true)
    (hdead : originLive s v.owner = false) :
    checkView s vid = .trap .danglingView := by
  unfold checkView
  rw [hview]
  have hnot : (!s.loans.any (fun l => decide (l.id = v.loanId))) = false := by simp [hloan]
  have hnot2 : (!originLive s v.owner) = true := by simp [hdead]
  simp [hnot, hnot2]

theorem returnView_local_origin_traps {s cur vid v}
    (hview : s.views[vid]? = some v)
    (hown : v.owner.frame = cur) :
    returnView s cur vid = .trap .ownerEscaped := by
  unfold returnView
  rw [hview]
  have hdec : decide (v.owner.frame = cur) = true := decide_eq_true hown
  simp [hdec]

theorem returnView_outer_origin_ok {s cur vid v}
    (hview : s.views[vid]? = some v)
    (hown : v.owner.frame ≠ cur)
    (hlive : originLive s v.owner = true) :
    returnView s cur vid = .ok () := by
  unfold returnView
  rw [hview]
  have hdec : decide (v.owner.frame = cur) = false := decide_eq_false hown
  have hnot : (!originLive s v.owner) = false := by simp [hlive]
  simp [hdec, hnot]

theorem borrow_local_then_return_traps {s s' frame slot length vid}
    (hborrow : borrowView s (.slot frame slot) true length = .ok (s', vid)) :
    returnView s' frame vid = .trap .ownerEscaped := by
  obtain ⟨v, hv, howner, _⟩ := borrowView_ok_new_view hborrow
  exact returnView_local_origin_traps hv (by simp [howner, Origin.frame])

theorem frameExit_removes_frame {s s' f}
    (h : frameExit s f = .ok s') : frameActive s' f = false := by
  unfold frameExit at h
  by_cases c1 : (!frameActive s f) = true
  · rw [if_pos c1] at h; cases h
  · have hc1 : (!frameActive s f) = false := by simp [c1]
    simp only [hc1, Bool.false_eq_true, if_false] at h
    by_cases c2 : s.loans.any (fun l => decide (l.owner.frame = f)) = true
    · rw [if_pos c2] at h; cases h
    · have hc2 : s.loans.any (fun l => decide (l.owner.frame = f)) = false := by simp [c2]
      simp only [hc2, Bool.false_eq_true, if_false] at h
      injection h with hsEq
      cases hsEq
      unfold frameActive inFrames
      have hnotmem : f ∉ s.activeFrames.filter (fun g => !decide (g = f)) := by
        intro hm
        have hmem := List.mem_filter.mp hm
        simp at hmem
      simp [hnotmem]

theorem frameExit_invalidates_origin {s s' f origin}
    (h : frameExit s f = .ok s') (hframe : origin.frame = f) :
    originLive s' origin = false := by
  have hrem := frameExit_removes_frame h
  cases origin with
  | slot fr idx =>
      have hfr : fr = f := by simpa [Origin.frame] using hframe
      subst hfr
      unfold originLive
      simp [hrem]
  | box fr cell =>
      have hfr : fr = f := by simpa [Origin.frame] using hframe
      subst hfr
      unfold originLive
      simp [hrem]

theorem viewWrite_readonly_traps {s : State} {vid idx : Nat} {v : View}
    (hc : checkView s vid = .ok v) (hro : v.readonly = true) :
    viewWrite s vid idx = .trap .readOnlyView := by
  simp [viewWrite, hc, hro]

theorem viewWrite_bounds_traps {s : State} {vid idx : Nat} {v : View}
    (hc : checkView s vid = .ok v) (hro : v.readonly = false)
    (hlen : ¬ idx < v.length) :
    viewWrite s vid idx = .trap .bounds := by
  simp [viewWrite, hc, hro, hlen]

theorem viewRead_bounds_traps {s : State} {vid idx : Nat} {v : View}
    (hc : checkView s vid = .ok v) (hlen : ¬ idx < v.length) :
    viewRead s vid idx = .trap .bounds := by
  simp [viewRead, hc, hlen]

theorem frameExit_view_dangling {s s' f vid v}
    (hexit : frameExit s f = .ok s')
    (hv : s'.views[vid]? = some v) (hown : v.owner.frame = f) :
    viewRead s' vid 0 = .trap .danglingView := by
  have hdead : originLive s' v.owner = false :=
    frameExit_invalidates_origin hexit hown
  unfold viewRead
  cases hany : s'.loans.any (fun l => decide (l.id = v.loanId)) with
  | false =>
      have hck := checkView_missing_loan_traps hv (by
        intro hex
        rcases hex with ⟨l, hl, hid⟩
        have ht : s'.loans.any (fun l => decide (l.id = v.loanId)) = true :=
          List.any_eq_true.mpr ⟨l, hl, by simp [hid]⟩
        rw [hany] at ht
        cases ht)
      simp [hck]
  | true =>
      have hck := checkView_dead_origin_traps hv hany hdead
      simp [hck]

/-! ## Partial moves and exact remaining-field drops -/

theorem mem_presentFieldIndices {fs : List FieldState} {i : Nat} :
    i ∈ presentFieldIndices fs ↔
      i < fs.length ∧ fs[i]? = some .present := by
  induction fs generalizing i with
  | nil => simp [presentFieldIndices]
  | cons f rest ih =>
      cases i with
      | zero =>
          cases f <;> simp [presentFieldIndices]
      | succ j =>
          cases f <;> simp [presentFieldIndices, ih, Nat.succ_lt_succ_iff]

theorem useField_live_ok_present {s slot field b fields}
    (huse : useField s slot field = .ok ())
    (hslot : s.slots[slot]? = some b) (hstate : b.state = .live fields)
    (hframe : frameActive s b.frame = true) :
    fields[field]? = some .present := by
  unfold useField at huse
  rw [hslot] at huse
  dsimp only at huse
  have hc : (!frameActive s b.frame) = false := by simp [hframe]
  simp only [hc, Bool.false_eq_true, if_false, hstate] at huse
  cases hf : fields[field]? with
  | none => simp [hf] at huse
  | some fst =>
      cases fst with
      | present => rfl
      | moved => simp [hf] at huse
      | dropped => simp [hf] at huse

theorem moveField_ok_src_field_moved {s s' src field dst}
    (h : moveField s src field dst = .ok s') :
    ∃ sb fields fields' db,
      s.slots[src]? = some sb ∧ sb.state = .live fields ∧
      frameActive s sb.frame = true ∧
      fields[field]? = some .present ∧
      s.slots[dst]? = some db ∧
      s'.slots[src]? = some { sb with state := .live fields' } ∧
      fields'[field]? = some .moved ∧
      (∀ j, j ≠ field → fields'[j]? = fields[j]?) ∧
      s'.slots[dst]? = some { db with state := .live [] } ∧
      s'.heap = s.heap ∧ s'.activeFrames = s.activeFrames ∧
      s'.loans = s.loans ∧ db.state.canInit = true ∧
      ∃ slots1 slots2, setAt s.slots src { sb with state := .live fields' } = some slots1 ∧
        setAt slots1 dst { db with state := .live [] } = some slots2 ∧
        s' = { s with slots := slots2 } ∧ src ≠ dst := by
  unfold moveField at h
  cases hsrc : s.slots[src]? with
  | none => simp [hsrc] at h
  | some sb =>
      rw [hsrc] at h
      cases hdst : s.slots[dst]? with
      | none =>
          rw [hdst] at h
          simp only [moveField] at h
          by_cases c1 : (!frameActive s sb.frame) = true
          · rw [if_pos c1] at h; cases h
          · have hc1 : (!frameActive s sb.frame) = false := by simp [c1]
            simp only [hc1, Bool.false_eq_true, if_false] at h
            by_cases c2 : slotBorrowed s src = true
            · rw [if_pos c2] at h; cases h
            · have hc2 : slotBorrowed s src = false := by simp [c2]
              simp only [hc2, Bool.false_eq_true, if_false] at h
              by_cases c4 : src = dst
              · rw [if_pos c4] at h; cases h
              · rw [if_neg c4] at h
                cases hs : sb.state <;> simp only [hs] at h
                all_goals repeat (first | split at h | cases h)
      | some db =>
          rw [hdst] at h
          simp only [moveField] at h
          by_cases c1 : (!frameActive s sb.frame) = true
          · rw [if_pos c1] at h; cases h
          · have hc1 : (!frameActive s sb.frame) = false := by simp [c1]
            simp only [hc1, Bool.false_eq_true, if_false] at h
            by_cases c2 : slotBorrowed s src = true
            · rw [if_pos c2] at h; cases h
            · have hc2 : slotBorrowed s src = false := by simp [c2]
              simp only [hc2, Bool.false_eq_true, if_false] at h
              by_cases c4 : src = dst
              · rw [if_pos c4] at h; cases h
              · rw [if_neg c4] at h
                cases hs : sb.state with
                | uninit => simp [hs] at h
                | moved => simp [hs] at h
                | dropped => simp [hs] at h
                | boxed cell =>
                    simp only [hs] at h
                    repeat (first | split at h | cases h)
                | live fields =>
                    simp only [hs] at h
                    cases hf : fields[field]? with
                    | none => simp [hf] at h
                    | some fst =>
                        simp only [hf] at h
                        cases fst with
                        | present =>
                            by_cases c5 : (!frameActive s db.frame) = true
                            · rw [if_pos c5] at h; cases h
                            · have hc5 : (!frameActive s db.frame) = false := by simp [c5]
                              simp only [hc5, Bool.false_eq_true, if_false] at h
                              by_cases c6 : (!db.state.canInit) = true
                              · rw [if_pos c6] at h; cases h
                              · have hc6 : (!db.state.canInit) = false := by simp [c6]
                                simp only [hc6, Bool.false_eq_true, if_false] at h
                                have hcanInit : db.state.canInit = true := by
                                  cases h' : db.state.canInit <;> simp_all
                                cases hsetF : setAt fields field .moved with
                                | none => simp [hsetF] at h
                                | some fields' =>
                                    simp only [hsetF] at h
                                    cases hset1 : setAt s.slots src
                                        { sb with state := .live fields' } with
                                    | none => simp [hset1] at h
                                    | some slots1 =>
                                        simp only [hset1] at h
                                        cases hset2 : setAt slots1 dst
                                            { db with state := .live [] } with
                                        | none => simp [hset2] at h
                                        | some slots2 =>
                                            simp only [hset2] at h
                                            injection h with hsEq
                                            cases hsEq
                                            dsimp only
                                            have hframeSrc : frameActive s sb.frame = true := by
                                              cases h' : frameActive s sb.frame <;> simp_all
                                            refine ⟨sb, fields, fields', db, rfl, hs, hframeSrc, hf, rfl, ?_, ?_, ?_, ?_, rfl, rfl, rfl, hcanInit,
                                              slots1, slots2, hset1, hset2, rfl, c4⟩
                                            · have hsrc2 : slots2[src]? = slots1[src]? :=
                                                Lore.Memory.setAt_get?_ne hset2 (fun hEq => c4 hEq)
                                              rw [hsrc2]
                                              exact Lore.Memory.setAt_get?_same hset1
                                            · exact Lore.Memory.setAt_get?_same hsetF
                                            · intro j hj
                                              exact Lore.Memory.setAt_get?_ne hsetF hj
                                            · exact Lore.Memory.setAt_get?_same hset2
                        | moved => simp at h
                        | dropped => simp at h

theorem moveField_ok_other_field_ok {s s' src field dst j}
    (h : moveField s src field dst = .ok s') (hj : j ≠ field)
    (huse : useField s src j = .ok ()) :
    useField s' src j = .ok () := by
  rcases moveField_ok_src_field_moved h with
    ⟨sb, fields, fields', db, hsrc, hsb, hframe, hf, hdst, hsrc', hf',
     hother, hdst', hheap', hframes', hloans', hcanInit, sl1, sl2, hs1, hs2, hshape, hne⟩
  have hpresent : fields[j]? = some .present :=
    useField_live_ok_present huse hsrc hsb hframe
  have hpres' : fields'[j]? = some .present := by
    rw [hother j hj]
    exact hpresent
  have hframeS' : frameActive s' sb.frame = true := by
    unfold frameActive inFrames
    rw [hframes']
    exact hframe
  have hframe' : (!frameActive s' sb.frame) = false := by simp [hframeS']
  unfold useField
  rw [hsrc']
  dsimp only
  simp [hframe', hsb, hpres']

theorem moveField_ok_src_use_traps {s s' src field dst}
    (h : moveField s src field dst = .ok s') :
    useField s' src field = .trap .useAfterMove := by
  rcases moveField_ok_src_field_moved h with
    ⟨sb, fields, fields', db, hsrc, hsb, hfr, hf, hdst, hsrc', hf', hother, hdst', hheap', hframes', hloans', hcanInit, sl1, sl2, hs1, hs2, hshape, hne⟩
  exact useField_moved_traps hsrc' ⟨fields', rfl, hf'⟩

theorem dropSlot_live_fields_exact {s s' slot b fields dropped}
    (h : dropSlot s slot = .ok (s', dropped))
    (hslot : s.slots[slot]? = some b) (hstate : b.state = .live fields) :
    dropped = presentFieldIndices fields := by
  unfold dropSlot at h
  rw [hslot] at h
  dsimp only at h
  by_cases c1 : (!frameActive s b.frame) = true
  · rw [if_pos c1] at h; cases h
  · have hc1 : (!frameActive s b.frame) = false := by simp [c1]
    simp only [hc1, Bool.false_eq_true, if_false] at h
    by_cases c2 : slotBorrowed s slot = true
    · rw [if_pos c2] at h; cases h
    · have hc2 : slotBorrowed s slot = false := by simp [c2]
      simp only [hc2, Bool.false_eq_true, if_false] at h
      simp only [hstate] at h
      cases hset : setAt s.slots slot { b with state := .dropped } with
      | none => simp [hset] at h
      | some slots' =>
          simp only [hset] at h
          injection h with hp
          injection hp with _ hd
          exact hd.symm


/-! ## Full state shapes for drop/free (used by preservation and the memory bridge) -/

theorem dropSlot_ok_shape {s s' slot dropped}
    (h : dropSlot s slot = .ok (s', dropped)) :
    ∃ b slots', s.slots[slot]? = some b ∧
      setAt s.slots slot { b with state := .dropped } = some slots' ∧
      ((∃ fields, b.state = .live fields ∧ dropped = presentFieldIndices fields ∧
          s' = { s with slots := slots' }) ∨
       (∃ cell c heap', b.state = .boxed cell ∧ s.heap[cell]? = some c ∧
          c.alive = true ∧ killCell s.heap cell = some heap' ∧ dropped = [] ∧
          s' = { s with heap := heap', slots := slots' })) := by
  unfold dropSlot at h
  cases hslot : s.slots[slot]? with
  | none => simp [hslot] at h
  | some b =>
      rw [hslot] at h
      dsimp only at h
      by_cases c1 : (!frameActive s b.frame) = true
      · rw [if_pos c1] at h; cases h
      · have hc1 : (!frameActive s b.frame) = false := by simp [c1]
        simp only [hc1, Bool.false_eq_true, if_false] at h
        by_cases c2 : slotBorrowed s slot = true
        · rw [if_pos c2] at h; cases h
        · have hc2 : slotBorrowed s slot = false := by simp [c2]
          simp only [hc2, Bool.false_eq_true, if_false] at h
          cases hs : b.state with
          | uninit => simp [hs] at h
          | moved => simp [hs] at h
          | dropped => simp [hs] at h
          | live fields =>
              simp only [hs] at h
              cases hset : setAt s.slots slot { b with state := .dropped } with
              | none => simp [hset] at h
              | some slots' =>
                  simp only [hset] at h
                  injection h with hp
                  injection hp with hsEq hdEq
                  refine ⟨b, slots', rfl, hset, Or.inl ⟨fields, hs, hdEq.symm, hsEq.symm⟩⟩
          | boxed cell =>
              simp only [hs] at h
              cases hheap : s.heap[cell]? with
              | none => simp [hheap] at h
              | some c =>
                  simp only [hheap] at h
                  by_cases ca : (!c.alive) = true
                  · rw [if_pos ca] at h; cases h
                  · have hca : (!c.alive) = false := by simp [ca]
                    have halive : c.alive = true := by
                      cases h' : c.alive <;> simp_all
                    simp only [hca, Bool.false_eq_true, if_false] at h
                    cases hkill : killCell s.heap cell with
                    | none => simp [hkill] at h
                    | some heap' =>
                        simp only [hkill] at h
                        cases hset : setAt s.slots slot { b with state := .dropped } with
                        | none => simp [hset] at h
                        | some slots' =>
                            simp only [hset] at h
                            injection h with hp
                            injection hp with hsEq hdEq
                            refine ⟨b, slots', rfl, hset, Or.inr
                              ⟨cell, c, heap', hs, hheap, halive, hkill, hdEq.symm, hsEq.symm⟩⟩

theorem freeBoxSlot_ok_shape {s s' slot}
    (h : freeBoxSlot s slot = .ok s') :
    ∃ b cell slots' heap' c, s.slots[slot]? = some b ∧ b.state = .boxed cell ∧
      s.heap[cell]? = some c ∧ c.alive = true ∧
      killCell s.heap cell = some heap' ∧
      setAt s.slots slot { b with state := .dropped } = some slots' ∧
      s' = { s with heap := heap', slots := slots' } := by
  unfold freeBoxSlot at h
  cases hslot : s.slots[slot]? with
  | none => simp [hslot] at h
  | some b =>
      rw [hslot] at h
      dsimp only at h
      by_cases c1 : (!frameActive s b.frame) = true
      · rw [if_pos c1] at h; cases h
      · have hc1 : (!frameActive s b.frame) = false := by simp [c1]
        simp only [hc1, Bool.false_eq_true, if_false] at h
        by_cases c2 : slotBorrowed s slot = true
        · rw [if_pos c2] at h; cases h
        · have hc2 : slotBorrowed s slot = false := by simp [c2]
          simp only [hc2, Bool.false_eq_true, if_false] at h
          cases hs : b.state with
          | uninit => simp [hs] at h
          | moved => simp [hs] at h
          | dropped => simp [hs] at h
          | live fields => simp [hs] at h
          | boxed cell =>
              simp only [hs] at h
              cases hheap : s.heap[cell]? with
              | none => simp [hheap] at h
              | some c =>
                  simp only [hheap] at h
                  by_cases ca : (!c.alive) = true
                  · rw [if_pos ca] at h; cases h
                  · have hca : (!c.alive) = false := by simp [ca]
                    have halive : c.alive = true := by
                      cases h' : c.alive <;> simp_all
                    simp only [hca, Bool.false_eq_true, if_false] at h
                    cases hkill : killCell s.heap cell with
                    | none => simp [hkill] at h
                    | some heap' =>
                        simp only [hkill] at h
                        cases hset : setAt s.slots slot { b with state := .dropped } with
                        | none => simp [hset] at h
                        | some slots' =>
                            simp only [hset] at h
                            injection h with hsEq
                            refine ⟨b, cell, slots', heap', c, rfl, hs, hheap, halive, hkill, hset, hsEq.symm⟩

/-! ## Box-ownership invariant preservation -/

def OwnsOk (s : State) : Prop :=
  (∀ (cell : Nat) (c : Cell), s.heap[cell]? = some c → c.alive = true →
      ∃ (i : Nat) (b : Binding), s.slots[i]? = some b ∧ b.state = .boxed cell) ∧
  (∀ (i : Nat) (b : Binding) (cell : Nat), s.slots[i]? = some b → b.state = .boxed cell →
      ∃ (c : Cell), s.heap[cell]? = some c ∧ c.alive = true) ∧
  (∀ (i j cell : Nat) (bi bj : Binding), i ≠ j → s.slots[i]? = some bi → s.slots[j]? = some bj →
      bi.state = .boxed cell → bj.state = .boxed cell → False)

theorem ownsOk_congr {s s'} (hok : OwnsOk s)
    (hh : s'.heap = s.heap) (hs : s'.slots = s.slots) : OwnsOk s' := by
  unfold OwnsOk at *
  rw [hh, hs]
  exact hok

theorem canInit_not_boxed {st : BindState} (h : st.canInit = true) (cell : Nat) :
    st ≠ .boxed cell := by
  cases st <;> simp [BindState.canInit] at h ⊢

theorem live_not_boxed (fields : List FieldState) (cell : Nat) :
    BindState.live fields ≠ .boxed cell := by simp

theorem ownsOk_setSlot_nonboxed {s} (hok : OwnsOk s) {i : Nat} {newB : Binding}
    (hnew : ∀ cell, newB.state ≠ .boxed cell)
    (hold : ∀ b, s.slots[i]? = some b → ∀ cell, b.state ≠ .boxed cell)
    {slots'} (hset : setAt s.slots i newB = some slots') :
    OwnsOk { s with slots := slots' } := by
  unfold OwnsOk at *
  rcases hok with ⟨h1, h2, h3⟩
  refine ⟨?_, ?_, ?_⟩
  · intro cell c hc halive
    rcases h1 cell c hc halive with ⟨j, b, hj, hbox⟩
    have hji : j ≠ i := by
      intro hEq; subst hEq
      exact hold b hj cell hbox
    refine ⟨j, b, ?_, hbox⟩
    rw [Lore.Memory.setAt_get?_ne hset hji]
    exact hj
  · intro j b cell hj hjbox
    by_cases hji : j = i
    · subst hji
      have hbi := Lore.Memory.setAt_get?_same hset
      rw [hbi] at hj
      injection hj with hEq
      exact absurd (by simpa [hEq] using hjbox) (hnew cell)
    · have hjb : s.slots[j]? = some b := by
        rw [← Lore.Memory.setAt_get?_ne hset hji]
        exact hj
      exact h2 j b cell hjb hjbox
  · intro i' j cell b1 b2 hne hi hj hb1 hb2
    by_cases hii : i' = i
    · subst hii
      have hbi := Lore.Memory.setAt_get?_same hset
      rw [hbi] at hi
      injection hi with hEq
      exact absurd (by simpa [hEq] using hb1) (hnew cell)
    · by_cases hjj : j = i
      · subst hjj
        have hbi := Lore.Memory.setAt_get?_same hset
        rw [hbi] at hj
        injection hj with hEq
        exact absurd (by simpa [hEq] using hb2) (hnew cell)
      · have hiOld : s.slots[i']? = some b1 := by
          rw [← Lore.Memory.setAt_get?_ne hset hii]
          exact hi
        have hjOld : s.slots[j]? = some b2 := by
          rw [← Lore.Memory.setAt_get?_ne hset hjj]
          exact hj
        exact h3 i' j cell b1 b2 hne hiOld hjOld hb1 hb2

theorem ownsOk_append_nonboxed {s} (hok : OwnsOk s)
    {frame : Nat} {st : BindState} (hnot : ∀ cell, st ≠ .boxed cell) :
    OwnsOk { s with slots := s.slots ++ [{ frame := frame, state := st }] } := by
  unfold OwnsOk at *
  rcases hok with ⟨h1, h2, h3⟩
  refine ⟨?_, ?_, ?_⟩
  · intro cell c hc halive
    rcases h1 cell c hc halive with ⟨j, b, hj, hbox⟩
    refine ⟨j, b, ?_, hbox⟩
    have hjlt : j < s.slots.length := Lore.Memory.getElem?_some_lt hj
    rw [List.getElem?_append hjlt]
    exact hj
  · intro j b cell hj hjbox
    rcases Lore.Memory.getElem?_append_one hj with ⟨_, hold⟩ | ⟨heq, hbeq⟩
    · exact h2 j b cell hold hjbox
    · subst heq; subst hbeq
      exact absurd hjbox (hnot cell)
  · intro i j cell bi bj hne hi hj hbi hbj
    rcases Lore.Memory.getElem?_append_one hi with ⟨_, holdi⟩ | ⟨heqi, hbeqi⟩
    · rcases Lore.Memory.getElem?_append_one hj with ⟨_, holdj⟩ | ⟨heqj, hbeqj⟩
      · exact h3 i j cell bi bj hne holdi holdj hbi hbj
      · subst heqj; subst hbeqj
        exact absurd hbj (hnot cell)
    · subst heqi; subst hbeqi
      exact absurd hbi (hnot cell)

theorem ownsOk_initLocal (s : State) (hok : OwnsOk s) (frame fieldCount : Nat) :
    OwnsOk (initLocal s frame fieldCount).1 := by
  unfold initLocal
  apply ownsOk_append_nonboxed hok
  intro cell
  simp [live_not_boxed]

theorem ownsOk_declLocal (s : State) (hok : OwnsOk s) (frame : Nat) :
    OwnsOk (declLocal s frame).1 := by
  unfold declLocal
  apply ownsOk_append_nonboxed hok
  intro cell h
  cases h

theorem ownsOk_moveSlot {s s' src dst} (hok : OwnsOk s)
    (h : moveSlot s src dst = .ok s') : OwnsOk s' := by
  rcases moveSlot_ok_src_moved h with
    ⟨sb, db, hsrc, hdst, hsrc', hdst', hh, hf, hl, hcanInit, sl1, sl2, hs1, hs2, hshape, hwhole, hne⟩
  rw [hshape]
  unfold OwnsOk at *
  rcases hok with ⟨h1, h2, h3⟩
  have hs2src : sl2[src]? = some { sb with state := .moved } := by
    rw [Lore.Memory.setAt_get?_ne hs2 hne]
    exact Lore.Memory.setAt_get?_same hs1
  have hs2dst : sl2[dst]? = some { db with state := sb.state } :=
    Lore.Memory.setAt_get?_same hs2
  have hs2other : ∀ j, j ≠ dst → j ≠ src → sl2[j]? = s.slots[j]? := by
    intro j hjd hjs
    rw [Lore.Memory.setAt_get?_ne hs2 hjd, Lore.Memory.setAt_get?_ne hs1 hjs]
  refine ⟨?_, ?_, ?_⟩
  · intro cell c hc halive
    rcases h1 cell c hc halive with ⟨j, b, hj, hbox⟩
    by_cases hjd : j = dst
    · exfalso
      have hj' : s.slots[dst]? = some b := by rw [hjd] at hj; exact hj
      rw [hdst] at hj'
      injection hj' with hb
      subst hb
      exact canInit_not_boxed hcanInit cell hbox
    · by_cases hjs : j = src
      · have hbs : b = sb := by
          rw [hjs] at hj
          rw [hsrc] at hj
          exact (Option.some.inj hj).symm
        have hbsBox : sb.state = .boxed cell := by rw [← hbs]; exact hbox
        refine ⟨dst, { db with state := sb.state }, hs2dst, ?_⟩
        exact hbsBox
      · refine ⟨j, b, ?_, hbox⟩
        rw [hs2other j hjd hjs]
        exact hj
  · intro j b cell hj hjbox
    by_cases hjd : j = dst
    · have hbeq : b = { db with state := sb.state } := by
        rw [hjd] at hj
        rw [hs2dst] at hj
        exact (Option.some.inj hj).symm
      rw [hbeq] at hjbox
      dsimp only at hjbox
      exact h2 src sb cell hsrc hjbox
    · by_cases hjs : j = src
      · have hbeq : b = { sb with state := .moved } := by
          rw [hjs] at hj
          rw [hs2src] at hj
          exact (Option.some.inj hj).symm
        rw [hbeq] at hjbox
        simp at hjbox
      · have hjold : s.slots[j]? = some b := by
          rw [hs2other j hjd hjs] at hj
          exact hj
        exact h2 j b cell hjold hjbox
  · intro i j cell bi bj hne hi hj hbi hbj
    by_cases hid : i = dst
    · have hieq : bi = { db with state := sb.state } := by
        rw [hid] at hi
        rw [hs2dst] at hi
        exact (Option.some.inj hi).symm
      have hsbBox : sb.state = .boxed cell := by
        have := hbi
        rw [hieq] at this
        simpa using this
      have hjd : j ≠ dst := fun h => hne (by rw [hid, h])
      by_cases hjs : j = src
      · have hjeq : bj = { sb with state := .moved } := by
          rw [hjs] at hj
          rw [hs2src] at hj
          exact (Option.some.inj hj).symm
        have := hbj
        rw [hjeq] at this
        simp at this
      · have hjold : s.slots[j]? = some bj := by
          rw [hs2other j hjd hjs] at hj
          exact hj
        exact h3 src j cell sb bj (fun h => hjs h.symm) hsrc hjold hsbBox hbj
    · by_cases his : i = src
      · have hieq : bi = { sb with state := .moved } := by
          rw [his] at hi
          rw [hs2src] at hi
          exact (Option.some.inj hi).symm
        have := hbi
        rw [hieq] at this
        simp at this
      · have hiold : s.slots[i]? = some bi := by
          rw [hs2other i hid his] at hi
          exact hi
        by_cases hjd : j = dst
        · have hjeq : bj = { db with state := sb.state } := by
            rw [hjd] at hj
            rw [hs2dst] at hj
            exact (Option.some.inj hj).symm
          have hsbBox : sb.state = .boxed cell := by
            have := hbj
            rw [hjeq] at this
            simpa using this
          exact h3 i src cell bi sb his hiold hsrc hbi hsbBox
        · by_cases hjs : j = src
          · have hjeq : bj = { sb with state := .moved } := by
              rw [hjs] at hj
              rw [hs2src] at hj
              exact (Option.some.inj hj).symm
            have := hbj
            rw [hjeq] at this
            simp at this
          · have hjold : s.slots[j]? = some bj := by
              rw [hs2other j hjd hjs] at hj
              exact hj
            exact h3 i j cell bi bj hne hiold hjold hbi hbj

theorem ownsOk_moveField {s s' src field dst} (hok : OwnsOk s)
    (h : moveField s src field dst = .ok s') : OwnsOk s' := by
  rcases moveField_ok_src_field_moved h with
    ⟨sb, fields, fields', db, hsrc, hsb, hframe, hf, hdst, hsrc', hf',
     hother, hdst', hheap', hframes', hloans', hcanInit, sl1, sl2, hs1, hs2, hshape, hne⟩
  rw [hshape]
  have h1 : OwnsOk { s with slots := sl1 } := by
    apply ownsOk_setSlot_nonboxed (s := s) (i := src)
      (newB := { sb with state := .live fields' }) (slots' := sl1) hok
    · intro cell
      exact live_not_boxed fields' cell
    · intro b hb cell hbox
      rw [hsrc] at hb; injection hb with hEq; subst hEq
      rw [hsb] at hbox
      exact live_not_boxed fields cell hbox
    · exact hs1
  have h2 : OwnsOk { s with slots := sl1 } →
      OwnsOk { { s with slots := sl1 } with slots := sl2 } := by
    intro hok1
    apply ownsOk_setSlot_nonboxed (s := { s with slots := sl1 }) (i := dst)
      (newB := { db with state := .live [] }) (slots' := sl2) hok1
    · intro cell
      exact live_not_boxed [] cell
    · intro b hb cell hbox
      have hbd : b = db := by
        have hne' : dst ≠ src := fun hEq => hne hEq.symm
        rw [Lore.Memory.setAt_get?_ne hs1 hne'] at hb
        rw [hdst] at hb
        exact Option.some.inj hb |>.symm
      subst hbd
      exact canInit_not_boxed hcanInit cell hbox
    · exact hs2
  have hfinal := h2 h1
  simpa [State.slots] using hfinal


theorem ownsOk_killAndDrop {s} (hok : OwnsOk s) {slot cell : Nat} {c : Cell}
    {b : Binding} {heap' : List Cell} {slots' : List Binding}
    (_hslot : s.slots[slot]? = some b) (hbox : b.state = .boxed cell)
    (hheap : s.heap[cell]? = some c) (halive : c.alive = true)
    (hkill : killCell s.heap cell = some heap')
    (hset : setAt s.slots slot { b with state := .dropped } = some slots') :
    OwnsOk { s with heap := heap', slots := slots' } := by
  rcases killCell_get_dead hheap hkill with ⟨hheapDead, hheapOther⟩
  unfold OwnsOk at *
  rcases hok with ⟨h1, h2, h3⟩
  refine ⟨?_, ?_, ?_⟩
  · intro d cd hd hdAlive
    by_cases hdc : d = cell
    · exfalso
      subst hdc
      rw [hheapDead] at hd
      injection hd with hEq
      cases hEq
      simp at hdAlive
    · have hdOld : s.heap[d]? = some cd := by
        rw [hheapOther d hdc] at hd
        exact hd
      rcases h1 d cd hdOld hdAlive with ⟨j, bj, hj, hjbox⟩
      have hjs : j ≠ slot := by
        intro hEq
        subst hEq
        have hbEq : bj = b := by
          rw [hj] at _hslot
          cases _hslot
          rfl
        subst hbEq
        rw [hbox] at hjbox
        injection hjbox with hcellEq
        cases hcellEq
        exact hdc rfl
      refine ⟨j, bj, ?_, hjbox⟩
      rw [Lore.Memory.setAt_get?_ne hset hjs]
      exact hj
  · intro j bj cell0 hj hjbox
    have hjs : j ≠ slot := by
      intro hEq
      subst hEq
      have hslot' := Lore.Memory.setAt_get?_same hset
      rw [hslot'] at hj
      injection hj with hEq2
      cases hEq2
      simp at hjbox
    have hjOld : s.slots[j]? = some bj := by
      rw [Lore.Memory.setAt_get?_ne hset hjs] at hj
      exact hj
    rcases h2 j bj cell0 hjOld hjbox with ⟨c0, hc0, halive0⟩
    have hneCell : cell0 ≠ cell := by
      intro hEq
      subst hEq
      exact h3 j slot cell0 bj b hjs hjOld _hslot hjbox hbox
    refine ⟨c0, ?_, halive0⟩
    rw [hheapOther cell0 hneCell]
    exact hc0
  · intro i j cell0 bi bj hne hi hj hbi hbj
    have his : i ≠ slot := by
      intro hEq
      subst hEq
      have hslot' := Lore.Memory.setAt_get?_same hset
      rw [hslot'] at hi
      injection hi with hEq2
      cases hEq2
      simp at hbi
    have hjs : j ≠ slot := by
      intro hEq
      subst hEq
      have hslot' := Lore.Memory.setAt_get?_same hset
      rw [hslot'] at hj
      injection hj with hEq2
      cases hEq2
      simp at hbj
    have hiOld : s.slots[i]? = some bi := by
      rw [Lore.Memory.setAt_get?_ne hset his] at hi
      exact hi
    have hjOld : s.slots[j]? = some bj := by
      rw [Lore.Memory.setAt_get?_ne hset hjs] at hj
      exact hj
    exact h3 i j cell0 bi bj hne hiOld hjOld hbi hbj

theorem ownsOk_dropSlot {s s' slot dropped} (hok : OwnsOk s)
    (h : dropSlot s slot = .ok (s', dropped)) : OwnsOk s' := by
  rcases dropSlot_ok_shape h with ⟨b, slots', hslot, hset, hcases⟩
  rcases hcases with ⟨fields, hs, _, hs'⟩ | ⟨cell, c, heap', hs, hheap, halive, hkill, _, hs'⟩
  · rw [hs']
    apply ownsOk_setSlot_nonboxed (s := s) (i := slot)
      (newB := { b with state := .dropped }) (slots' := slots') hok
    · intro cell h
      simp at h
    · intro b0 hb cell hbox
      rw [hslot] at hb
      injection hb with hEq
      cases hEq
      rw [hs] at hbox
      exact live_not_boxed fields cell hbox
    · exact hset
  · rw [hs']
    exact ownsOk_killAndDrop hok hslot hs hheap halive hkill hset

theorem ownsOk_freeBoxSlot {s s' slot} (hok : OwnsOk s)
    (h : freeBoxSlot s slot = .ok s') : OwnsOk s' := by
  rcases freeBoxSlot_ok_shape h with
    ⟨b, cell, slots', heap', c, hslot, hbox, hheap, halive, hkill, hset, hs'⟩
  rw [hs']
  exact ownsOk_killAndDrop hok hslot hbox hheap halive hkill hset

theorem borrowView_ok_heap_slots {s s' owner ro len vid}
    (h : borrowView s owner ro len = .ok (s', vid)) :
    s'.heap = s.heap ∧ s'.slots = s.slots := by
  unfold borrowView at h
  by_cases c1 : (!originLive s owner) = true
  · rw [if_pos c1] at h; cases h
  · have hc1 : (!originLive s owner) = false := by simp [c1]
    simp only [hc1, Bool.false_eq_true, if_false] at h
    by_cases c2 : borrowConflicts s owner ro = true
    · rw [if_pos c2] at h; cases h
    · have hc2 : borrowConflicts s owner ro = false := by simp [c2]
      simp only [hc2, Bool.false_eq_true, if_false] at h
      injection h with hsEq
      cases hsEq
      exact ⟨rfl, rfl⟩

theorem ownsOk_borrowView {s s' owner ro len vid} (hok : OwnsOk s)
    (h : borrowView s owner ro len = .ok (s', vid)) : OwnsOk s' := by
  obtain ⟨hh, hs⟩ := borrowView_ok_heap_slots h
  exact ownsOk_congr hok hh hs

theorem endBorrow_ok_heap_slots {s s' loanId}
    (h : endBorrow s loanId = .ok s') :
    s'.heap = s.heap ∧ s'.slots = s.slots := by
  unfold endBorrow at h
  by_cases c : s.loans.any (fun l => decide (l.id = loanId)) = true
  · simp [c] at h
    cases h
    exact ⟨rfl, rfl⟩
  · have hc : s.loans.any (fun l => decide (l.id = loanId)) = false := by
      cases h' : s.loans.any (fun l => decide (l.id = loanId)) <;> simp_all
    simp [hc] at h

theorem ownsOk_endBorrow {s s' loanId} (hok : OwnsOk s)
    (h : endBorrow s loanId = .ok s') : OwnsOk s' := by
  obtain ⟨hh, hs⟩ := endBorrow_ok_heap_slots h
  exact ownsOk_congr hok hh hs

theorem frameExit_ok_heap_slots {s s' f}
    (h : frameExit s f = .ok s') :
    s'.heap = s.heap ∧ s'.slots = s.slots := by
  unfold frameExit at h
  by_cases c1 : (!frameActive s f) = true
  · rw [if_pos c1] at h; cases h
  · have hc1 : (!frameActive s f) = false := by simp [c1]
    simp only [hc1, Bool.false_eq_true, if_false] at h
    by_cases c2 : s.loans.any (fun l => decide (l.owner.frame = f)) = true
    · rw [if_pos c2] at h; cases h
    · have hc2 : s.loans.any (fun l => decide (l.owner.frame = f)) = false := by simp [c2]
      simp only [hc2, Bool.false_eq_true, if_false] at h
      cases h
      exact ⟨rfl, rfl⟩

theorem ownsOk_frameExit {s s' f} (hok : OwnsOk s)
    (h : frameExit s f = .ok s') : OwnsOk s' := by
  obtain ⟨hh, hs⟩ := frameExit_ok_heap_slots h
  exact ownsOk_congr hok hh hs

/-! ## Bridge to `MemorySemantics` / `MemorySafety` -/

def toMemorySlot (b : Binding) : SlotState :=
  match b.state with
  | .boxed cell => .owns cell
  | .moved => .moved
  | .dropped => .freed
  | _ => .empty

def toMemorySlots (s : State) : List SlotState :=
  s.slots.map toMemorySlot

theorem toMemorySlot_owns_iff {b : Binding} {cell : Nat} :
    toMemorySlot b = .owns cell ↔ b.state = .boxed cell := by
  cases hb : b.state with
  | uninit => simp [toMemorySlot, hb]
  | live fields => simp [toMemorySlot, hb]
  | boxed c => simp [toMemorySlot, hb]
  | moved => simp [toMemorySlot, hb]
  | dropped => simp [toMemorySlot, hb]

theorem map_getElem?_some {α β : Type} {l : List α} {f : α → β}
    {i : Nat} {y : β} (h : (l.map f)[i]? = some y) :
    ∃ x, l[i]? = some x ∧ f x = y := by
  induction l generalizing i with
  | nil => simp at h
  | cons a t ih =>
      cases i with
      | zero =>
          simp at h
          exact ⟨a, by simp, h⟩
      | succ i =>
          simp only [List.map_cons, List.getElem?_cons_succ] at h
          rcases ih h with ⟨x, hx, hfx⟩
          exact ⟨x, by simpa using hx, hfx⟩

theorem toMemorySlots_get?_some {s : State} {i : Nat} {b : Binding}
    (h : s.slots[i]? = some b) :
    (toMemorySlots s)[i]? = some (toMemorySlot b) := by
  unfold toMemorySlots
  rw [List.getElem?_map, h]
  rfl

theorem ownsOk_toMemory_heapSlotsOk {s : State} (hok : OwnsOk s) :
    Lore.Memory.HeapSlotsOk s.heap (toMemorySlots s) := by
  unfold OwnsOk at hok
  rcases hok with ⟨h1, h2, h3⟩
  refine ⟨?_, ?_, ?_⟩
  · intro cell c hget halive
    rcases h1 cell c hget halive with ⟨i, b, hbi, hbox⟩
    refine ⟨i, ?_⟩
    rw [toMemorySlots_get?_some hbi]
    simp [toMemorySlot, hbox]
  · intro i cell hown
    unfold toMemorySlots at hown
    rcases map_getElem?_some hown with ⟨b, hbi, hmap⟩
    have hbox : b.state = .boxed cell := toMemorySlot_owns_iff.mp hmap
    exact h2 i b cell hbi hbox
  · intro i j cell hne hi hj
    unfold toMemorySlots at hi hj
    rcases map_getElem?_some hi with ⟨bi, hbi, hmapi⟩
    rcases map_getElem?_some hj with ⟨bj, hbj, hmapj⟩
    have hboxi : bi.state = .boxed cell := toMemorySlot_owns_iff.mp hmapi
    have hboxj : bj.state = .boxed cell := toMemorySlot_owns_iff.mp hmapj
    exact h3 i j cell bi bj hne hbi hbj hboxi hboxj

theorem freeBoxSlot_killed_cell {s s' slot cell}
    (h : freeBoxSlot s slot = .ok s')
    (hslotBox : ∃ b, s.slots[slot]? = some b ∧ b.state = .boxed cell) :
    ∃ c', s'.heap[cell]? = some c' ∧ c'.alive = false := by
  rcases freeBoxSlot_ok_shape h with
    ⟨b, cell', slots', heap', c, hs, hsBox, hheap, halive, hkill, hset, hs'⟩
  rcases hslotBox with ⟨b0, hs0, hbox0⟩
  rw [hs0] at hs
  injection hs with hEq
  cases hEq
  rw [hbox0] at hsBox
  injection hsBox with hcell
  cases hcell
  rcases killCell_get_dead hheap hkill with ⟨hdead, _⟩
  exact ⟨{ c with alive := false }, by rw [hs']; exact hdead, rfl⟩

theorem freeBoxSlot_toMemorySlot_freed {s s' slot}
    (h : freeBoxSlot s slot = .ok s') :
    ∃ b, s.slots[slot]? = some b ∧
      (toMemorySlots s')[slot]? = some .freed := by
  rcases freeBoxSlot_ok_shape h with
    ⟨b, cell, slots', heap', c, hs, hsBox, hheap, halive, hkill, hset, hs'⟩
  refine ⟨b, hs, ?_⟩
  have hslot' : slots'[slot]? = some { b with state := .dropped } :=
    Lore.Memory.setAt_get?_same hset
  rw [hs']
  have hmap := toMemorySlots_get?_some (s := { s with heap := heap', slots := slots' }) hslot'
  simpa [toMemorySlot] using hmap

theorem owned_box_free_memory_double_free_trap {s s' slot}
    (h : freeBoxSlot s slot = .ok s') :
    ∃ (m : List SlotState), m = toMemorySlots s' ∧ m[slot]? = some .freed ∧
      Lore.Memory.freeSlot s'.heap m slot = .trap .doubleFree := by
  rcases freeBoxSlot_toMemorySlot_freed h with ⟨b, _, hfreed⟩
  refine ⟨toMemorySlots s', rfl, hfreed, ?_⟩
  exact Lore.Memory.freeSlot_freed_traps hfreed

theorem owned_box_free_blocks_raw_pointer {s s' slot cell}
    (h : freeBoxSlot s slot = .ok s')
    (hslotBox : ∃ b, s.slots[slot]? = some b ∧ b.state = .boxed cell) :
    ∃ c', s'.heap[cell]? = some c' ∧ c'.alive = false ∧
      Lore.Memory.ptrLoad s'.heap (Lore.Memory.Ptr.mk cell 0) =
        .trap .useAfterFree := by
  rcases freeBoxSlot_killed_cell h hslotBox with ⟨c', hget, hdead⟩
  exact ⟨c', hget, hdead,
    Lore.Memory.ptrLoad_freed_traps (off := (0 : Int)) (c := c') hget hdead⟩


/-! ## Plan preservation and no-trap theorem -/

theorem ownsOk_empty (frame : Nat) : OwnsOk (State.empty frame) := by
  unfold OwnsOk State.empty
  refine ⟨?_, ?_, ?_⟩
  · intro cell c hc _; simp at hc
  · intro i b cell hi _; simp at hi
  · intro i j cell bi bj _ hi _ _ _; simp at hi

theorem runPlanOp_ownsOk {s s' : State} {op : PlanOp}
    (hok : OwnsOk s) (h : runPlanOp s op = .ok s') : OwnsOk s' := by
  cases op with
  | initLocal frame fields =>
      simp only [runPlanOp, OwnResult.ok.injEq] at h
      subst h
      exact ownsOk_initLocal s hok frame fields
  | declUninit frame =>
      simp only [runPlanOp, OwnResult.ok.injEq] at h
      subst h
      exact ownsOk_declLocal s hok frame
  | move src dst =>
      simp only [runPlanOp] at h
      exact ownsOk_moveSlot hok h
  | moveField src field dst =>
      simp only [runPlanOp] at h
      exact ownsOk_moveField hok h
  | drop slot =>
      simp only [runPlanOp] at h
      split at h
      · rename_i s1 dropped hdrop
        simp only [OwnResult.ok.injEq] at h
        subst h
        exact ownsOk_dropSlot hok hdrop
      · cases h
  | dropBox slot =>
      simp only [runPlanOp] at h
      exact ownsOk_freeBoxSlot hok h
  | borrow owner ro len =>
      simp only [runPlanOp] at h
      split at h
      · rename_i s1 vid hb
        simp only [OwnResult.ok.injEq] at h
        subst h
        exact ownsOk_borrowView hok hb
      · cases h
  | read vid idx =>
      simp only [runPlanOp] at h
      split at h
      · rename_i hread
        simp only [OwnResult.ok.injEq] at h
        subst h
        exact hok
      · cases h
  | write vid idx =>
      simp only [runPlanOp] at h
      split at h
      · rename_i hwrite
        simp only [OwnResult.ok.injEq] at h
        subst h
        exact hok
      · cases h
  | endBorrow loanId =>
      simp only [runPlanOp] at h
      exact ownsOk_endBorrow hok h
  | useWhole slot =>
      simp only [runPlanOp] at h
      split at h
      · rename_i huse
        simp only [OwnResult.ok.injEq] at h
        subst h
        exact hok
      · cases h
  | useField slot field =>
      simp only [runPlanOp] at h
      split at h
      · rename_i huse
        simp only [OwnResult.ok.injEq] at h
        subst h
        exact hok
      · cases h
  | returnCheck curFrame vid =>
      simp only [runPlanOp] at h
      split at h
      · rename_i hret
        simp only [OwnResult.ok.injEq] at h
        subst h
        exact hok
      · cases h
  | exitFrame frame =>
      simp only [runPlanOp] at h
      exact ownsOk_frameExit hok h

theorem checkOwnershipPlan_ownsOk {s s' : State} {ops : List PlanOp}
    (hok : OwnsOk s) (h : checkOwnershipPlan s ops = .ok s') : OwnsOk s' := by
  induction ops generalizing s with
  | nil =>
      simp only [checkOwnershipPlan, Except.ok.injEq] at h
      subst h
      exact hok
  | cons op rest ih =>
      simp only [checkOwnershipPlan] at h
      cases hstep : runPlanOp s op with
      | trap r => simp [hstep] at h
      | ok s1 =>
          simp only [hstep] at h
          exact ih (runPlanOp_ownsOk hok hstep) h

/-- An accepted plan over an initially valid state preserves box ownership and
never reaches a trap on the way to its final state. -/
theorem accepted_plan_safe {s s' : State} {ops : List PlanOp}
    (h : checkOwnershipPlan s ops = .ok s') (hok : OwnsOk s) :
    OwnsOk s' ∧ ∃ traceState : State, traceState = s' := by
  exact ⟨checkOwnershipPlan_ownsOk hok h, s', rfl⟩
end Lore.Ownership
