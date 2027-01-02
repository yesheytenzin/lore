import MemorySemantics

/-!
# Machine-checked progress, preservation, and memory-safety theorems

This file proves safety for the lifecycle/memory model in
`MemorySemantics.lean`:

* every well-typed running configuration takes a deterministic step
  (`progress`), never silently stuck;
* every step preserves well-typedness and the heap/slot ownership invariant
  (`preservation`, `preservation_multi`);
* invalid memory accesses trap with explicit reasons rather than returning
  data: null/dangling/freed raw pointer loads and stores, out-of-bounds raw
  pointer offsets, use-after-free / use-after-move / double-free box
  operations, dangling/freed/read-only/out-of-bounds views;
* any successful load observes a live, in-bounds cell, and any successful
  write modifies only a live cell through a mutable in-bounds view/pointer;
* successful `alloc`/`move`/`free`/write steps preserve the ownership invariant,
  so no cell becomes owned by two slots and freed cells never become owned
  again.

The proofs are relative to the abstract machine in `MemorySemantics.lean`; see
its "Honest scope" section for what is and is not modelled.
-/

namespace Lore.Memory

/-! ## Basic list and typing lemmas -/

theorem TypedVals.length {vs ts} (h : TypedVals vs ts) :
    vs.length = ts.length := by
  induction h with
  | nil => rfl
  | cons _ _ ih => simp [ih]

theorem TypedVals.cons_inv {vs : List Val} {t : Ty} {ts : List Ty}
    (h : TypedVals vs (t :: ts)) :
    ∃ v rest, vs = v :: rest ∧ valTy v = t ∧ TypedVals rest ts := by
  cases h with
  | cons hv htail => exact ⟨_, _, rfl, hv, htail⟩

theorem TypedVals.singleton {vs : List Val} {t : Ty}
    (h : TypedVals vs [t]) :
    ∃ v, vs = [v] ∧ valTy v = t := by
  cases h with
  | cons hv htail =>
      cases htail
      exact ⟨_, rfl, hv⟩

theorem getElem?_some_lt {α : Type} {l : List α} {i : Nat} {x : α}
    (h : l[i]? = some x) : i < l.length := by
  by_cases hlt : i < l.length
  · exact hlt
  · exfalso
    have hnone : l[i]? = none := List.getElem?_eq_none (Nat.le_of_not_lt hlt)
    rw [hnone] at h
    cases h

theorem getElem?_eq_none_of_ge {α : Type} {l : List α} {i : Nat}
    (h : l.length ≤ i) : l[i]? = none :=
  List.getElem?_eq_none h

theorem getElem?_singleton {α : Type} (x : α) (i : Nat) :
    ([x] : List α)[i]? = if i = 0 then some x else none := by
  cases i with
  | zero => simp
  | succ i => simp

theorem setAt_length {α : Type} {l l' : List α} {i : Nat} {v : α}
    (h : setAt l i v = some l') : l'.length = l.length := by
  induction l generalizing i l' with
  | nil => simp [setAt] at h
  | cons x xs ih =>
      cases i with
      | zero =>
          simp only [setAt, Option.some.injEq] at h
          subst h
          rfl
      | succ i =>
          simp only [setAt] at h
          cases hset : setAt xs i v with
          | none => simp [hset] at h
          | some ys =>
              simp only [hset, Option.some.injEq] at h
              subst h
              simp [ih hset]

theorem setAt_get?_same {α : Type} {l l' : List α} {i : Nat} {v : α}
    (h : setAt l i v = some l') : l'[i]? = some v := by
  induction l generalizing i l' with
  | nil => simp [setAt] at h
  | cons x xs ih =>
      cases i with
      | zero =>
          simp only [setAt, Option.some.injEq] at h
          subst h
          simp
      | succ i =>
          simp only [setAt] at h
          cases hset : setAt xs i v with
          | none => simp [hset] at h
          | some ys =>
              simp only [hset, Option.some.injEq] at h
              subst h
              simp [ih hset]

theorem setAt_get?_ne {α : Type} {l l' : List α} {i : Nat} {v : α}
    (h : setAt l i v = some l') {j : Nat} (hne : j ≠ i) :
    l'[j]? = l[j]? := by
  induction l generalizing i j l' with
  | nil => simp [setAt] at h
  | cons x xs ih =>
      cases i with
      | zero =>
          cases j with
          | zero => exact absurd rfl hne
          | succ j =>
              simp only [setAt, Option.some.injEq] at h
              subst h
              simp
      | succ i =>
          simp only [setAt] at h
          cases hset : setAt xs i v with
          | none => simp [hset] at h
          | some ys =>
              simp only [hset, Option.some.injEq] at h
              subst h
              cases j with
              | zero => simp
              | succ j =>
                  simp only [List.getElem?_cons_succ]
                  exact ih hset (by omega)

theorem setAt_exists {α : Type} (l : List α) {i : Nat} {v : α}
    (h : i < l.length) : ∃ l', setAt l i v = some l' := by
  induction l generalizing i with
  | nil => exact absurd h (Nat.not_lt_zero i)
  | cons x xs ih =>
      cases i with
      | zero => exact ⟨v :: xs, rfl⟩
      | succ i =>
          simp only [List.length_cons, Nat.succ_lt_succ_iff] at h
          obtain ⟨xs', hset⟩ := ih h
          exact ⟨x :: xs', by simp [setAt, hset]⟩

theorem slot_owns_setAt_cases {slots slots' : List SlotState} {i : Nat}
    {s : SlotState} (hset : setAt slots i s = some slots')
    {j : Nat} {cell : Nat} (hj : slots'[j]? = some (.owns cell)) :
    (j = i ∧ s = .owns cell) ∨ (j ≠ i ∧ slots[j]? = some (.owns cell)) := by
  by_cases hji : j = i
  · left
    refine ⟨hji, ?_⟩
    subst hji
    have hs := setAt_get?_same hset
    rw [hs] at hj
    exact Option.some.inj hj
  · right
    refine ⟨hji, ?_⟩
    rwa [setAt_get?_ne hset hji] at hj

theorem setAt_preserves_owns {slots slots' : List SlotState} {i : Nat}
    {s : SlotState} (hset : setAt slots i s = some slots')
    {j : Nat} {cell : Nat} (hji : j ≠ i)
    (hj : slots[j]? = some (.owns cell)) :
    slots'[j]? = some (.owns cell) := by
  rw [setAt_get?_ne hset hji]
  exact hj

theorem OwnedBy_setAt_other {slots slots' : List SlotState} {i : Nat}
    {s : SlotState} (hset : setAt slots i s = some slots')
    {cell : Nat} (hown : OwnedBy slots cell)
    (hnot : ∀ j, slots[j]? = some (.owns cell) → j ≠ i) :
    OwnedBy slots' cell := by
  rcases hown with ⟨j, hj⟩
  have hji : j ≠ i := hnot j hj
  exact ⟨j, setAt_preserves_owns hset hji hj⟩

/-- A live cell in a heap produced by appending one fresh cell is either an old
live cell (at an old address) or the fresh cell at `heap.length`. -/
theorem getElem?_append_one {α : Type} {l : List α} {x y : α} {i : Nat}
    (h : (l ++ [x])[i]? = some y) :
    (i < l.length ∧ l[i]? = some y) ∨ (i = l.length ∧ y = x) := by
  by_cases hlt : i < l.length
  · left
    refine ⟨hlt, ?_⟩
    rwa [List.getElem?_append hlt] at h
  · right
    have hge : l.length ≤ i := Nat.le_of_not_lt hlt
    rw [List.getElem?_append_right hge] at h
    rw [getElem?_singleton] at h
    by_cases hi : i - l.length = 0
    · simp [hi] at h
      have hieq : i = l.length := by omega
      exact ⟨hieq, h.symm⟩
    · simp [hi] at h

/-! ## Heap/slot ownership invariant preservation -/

theorem heapSlotsOk_owns_lt {heap slots} (hok : HeapSlotsOk heap slots)
    {i : Nat} {cell : Nat} (hi : slots[i]? = some (.owns cell)) : cell < heap.length := by
  rcases hok.2.1 i cell hi with ⟨c, hget, _⟩
  exact getElem?_some_lt hget

theorem HeapSlotsOk_alloc {heap slots slot size slots' newHeap}
    (hok : HeapSlotsOk heap slots)
    (hslot : slots[slot]? = some .empty)
    (hset : setAt slots slot (.owns heap.length) = some slots')
    (hheap : newHeap = heap ++ [{ payload := List.replicate size 0, alive := true }]) :
    HeapSlotsOk newHeap slots' := by
  subst hheap
  let newCell : Cell := { payload := List.replicate size 0, alive := true }
  refine ⟨?_, ?_, ?_⟩
  · intro cell c hget halive
    rcases getElem?_append_one hget with ⟨_, hold⟩ | ⟨heq, hceq⟩
    · have hown := hok.1 cell c hold halive
      rcases hown with ⟨j, hj⟩
      have hne : j ≠ slot := by
        intro hjeq
        subst hjeq
        rw [hslot] at hj
        cases hj
      exact ⟨j, setAt_preserves_owns hset hne hj⟩
    · subst heq
      subst hceq
      refine ⟨slot, ?_⟩
      rw [setAt_get?_same hset]
  · intro i cell hi
    rcases slot_owns_setAt_cases hset hi with ⟨rfl, hs⟩ | ⟨_, hold⟩
    · injection hs with hcell
      subst hcell
      refine ⟨newCell, ?_, rfl⟩
      rw [List.getElem?_append_right (Nat.le_refl heap.length)]
      simp [getElem?_singleton]
    · rcases hok.2.1 i cell hold with ⟨c, hget, halive⟩
      have hlt := getElem?_some_lt hget
      refine ⟨c, ?_, halive⟩
      rw [List.getElem?_append hlt]
      exact hget
  · intro i j cell hne hi hj
    rcases slot_owns_setAt_cases hset hi with ⟨rfl, hsi⟩ | ⟨hine, holdi⟩
    · injection hsi with hcell
      subst hcell
      rcases slot_owns_setAt_cases hset hj with ⟨hjeq, _⟩ | ⟨_, holdj⟩
      · exact hne (by omega)
      · have hlt := heapSlotsOk_owns_lt hok holdj
        exact absurd hlt (Nat.lt_irrefl _)
    · rcases slot_owns_setAt_cases hset hj with ⟨rfl, hsj⟩ | ⟨_, holdj⟩
      · injection hsj with hcell
        subst hcell
        have hlt := heapSlotsOk_owns_lt hok holdi
        exact absurd hlt (Nat.lt_irrefl _)
      · exact hok.2.2 i j cell hne holdi holdj

theorem HeapSlotsOk_move {heap slots src dst cell slots'}
    (hok : HeapSlotsOk heap slots)
    (hsrc : slots[src]? = some (.owns cell))
    (hdst : slots[dst]? = some .empty)
    (hset1 : setAt slots src .moved = some slots1)
    (hset2 : setAt slots1 dst (.owns cell) = some slots') :
    HeapSlotsOk heap slots' := by
  have hsrcNeDst : src ≠ dst := by
    intro heq
    subst heq
    rw [hsrc] at hdst
    cases hdst
  refine ⟨?_, ?_, ?_⟩
  · intro c0 c hget halive
    rcases hok.1 c0 c hget halive with ⟨j, hj⟩
    by_cases hjsrc : j = src
    · subst j
      -- this cell is `cell`; its ownership moves to dst
      have hceq : c0 = cell := by
        rw [hsrc] at hj
        injection hj with hEq
        injection hEq with hcell
        -- hj gives some (.owns cell) = some (.owns c0)
        exact hcell.symm
      subst hceq
      refine ⟨dst, ?_⟩
      rw [setAt_get?_same hset2]
      -- need slots1[dst]? = some .empty to use setAt_get?_ne? Actually
      -- setAt_get?_ne requires j ≠ dst: dst ≠ src (since hsrcNeDst), yes for
      -- first setAt on src.
      -- Wait setAt_get?_same hset2 gives slots'[dst]? = some (.owns cell)
      -- directly! The rfl closes after exact? above goal is slots'[dst]? = some (.owns c0)
    · -- j ≠ src; pass through both updates, using j ≠ dst because old slot j owns cell and dst was empty
      have hjdst : j ≠ dst := by
        intro hjeq
        subst j
        rw [hdst] at hj
        cases hj
      have hj1 : slots1[j]? = some (.owns c0) :=
        setAt_preserves_owns hset1 hjsrc hj
      exact ⟨j, setAt_preserves_owns hset2 hjdst hj1⟩
  · intro i cell0 hi
    by_cases hidst : i = dst
    · subst i
      rw [setAt_get?_same hset2] at hi
      -- hi: some (.owns cell) = some (.owns cell0)
      injection hi with hEq
      injection hEq with hcell
      subst hcell
      exact hok.2.1 src cell hsrc
    · have hi1 : slots1[i]? = some (.owns cell0) := by
        rwa [setAt_get?_ne hset2 hidst] at hi
      rcases slot_owns_setAt_cases hset1 hi1 with ⟨rfl, hs⟩ | ⟨_, holdi⟩
      · cases hs -- source became .moved, cannot own
      · exact hok.2.1 i cell0 holdi
  · intro i j cell0 hne hi hj
    by_cases hidst_i : i = dst
    · subst i
      rw [setAt_get?_same hset2] at hi
      injection hi with hEq
      injection hEq with hcell
      subst hcell
      -- j owns same cell in slots'; j = dst? no; so j had old ownership, must be src
      have hjdst : j ≠ dst := fun h => hne h.symm
      have hj1 : slots1[j]? = some (.owns cell) := by
        rwa [setAt_get?_ne hset2 hjdst] at hj
      -- if j = src, slot1[src]? = moved, contradiction; else old slot j owns cell, uniqueness with src
      by_cases hjsrc : j = src
      · subst j
        rw [setAt_get?_same hset1] at hj1
        cases hj1
      · have holdj : slots[j]? = some (.owns cell) := by
          rwa [setAt_get?_ne hset1 hjsrc] at hj1
        exact hok.2.2 src j cell (fun h => hjsrc h.symm) hsrc holdj
    · have hi1 : slots1[i]? = some (.owns cell0) := by
        rwa [setAt_get?_ne hset2 hidst_i] at hi
      rcases slot_owns_setAt_cases hset1 hi1 with ⟨rfl, hs⟩ | ⟨hine, holdi⟩
      · cases hs
      · by_cases hidst_j : j = dst
        · subst j
          rw [setAt_get?_same hset2] at hj
          injection hj with hEq
          injection hEq with hcell
          subst hcell
          -- i old owns cell, src old owns cell, i ≠ src, contradiction with uniqueness
          exact hok.2.2 i src cell hine holdi hsrc
        · have hj1 : slots1[j]? = some (.owns cell0) := by
            rwa [setAt_get?_ne hset2 hidst_j] at hj
          rcases slot_owns_setAt_cases hset1 hj1 with ⟨rfl, hs⟩ | ⟨_, holdj⟩
          · cases hs
          · exact hok.2.2 i j cell0 hne holdi holdj

theorem HeapSlotsOk_free {heap slots slot cell c slots' heap'}
    (hok : HeapSlotsOk heap slots)
    (hslot : slots[slot]? = some (.owns cell))
    (hget : heap[cell]? = some c)
    (hsetSlot : setAt slots slot .freed = some slots')
    (hsetHeap : setAt heap cell { c with alive := false } = some heap') :
    HeapSlotsOk heap' slots' := by
  refine ⟨?_, ?_, ?_⟩
  · intro d c' hget' halive'
    by_cases hdc : d = cell
    · subst d
      rw [setAt_get?_same hsetHeap] at hget'
      injection hget' with hEq
      subst hEq
      simp at halive'
    · have hold : heap[d]? = some c' := by
        rwa [setAt_get?_ne hsetHeap hdc] at hget'
      rcases hok.1 d c' hold halive' with ⟨j, hj⟩
      have hjs : j ≠ slot := by
        intro hjeq
        subst j
        rw [hslot] at hj
        injection hj with hEq
        injection hEq with hcell
        subst hcell
        exact hdc rfl
      exact ⟨j, setAt_preserves_owns hsetSlot hjs hj⟩
  · intro i d hi
    by_cases his : i = slot
    · subst i
      rw [setAt_get?_same hsetSlot] at hi
      cases hi
    · have hiold : slots[i]? = some (.owns d) := by
        rwa [setAt_get?_ne hsetSlot his] at hi
      have hneCell : d ≠ cell := by
        intro hdeq
        subst hdeq
        exact hok.2.2 i slot d his hiold hslot
      rcases hok.2.1 i d hiold with ⟨c', hc', halive'⟩
      have hc'get : heap'[d]? = some c' := by
        rw [setAt_get?_ne hsetHeap hneCell]
        exact hc'
      exact ⟨c', hc'get, halive'⟩
  · intro i j d hne hi hj
    have his : i ≠ slot := by
      intro heq
      subst i
      rw [setAt_get?_same hsetSlot] at hi
      cases hi
    have hjs : j ≠ slot := by
      intro heq
      subst j
      rw [setAt_get?_same hsetSlot] at hj
      cases hj
    have hiold : slots[i]? = some (.owns d) := by
      rwa [setAt_get?_ne hsetSlot his] at hi
    have hjold : slots[j]? = some (.owns d) := by
      rwa [setAt_get?_ne hsetSlot hjs] at hj
    exact hok.2.2 i j d hne hiold hjold


/-! ## Memory operation soundness and preservation lemmas -/

theorem updateCell_payload_spec {heap heap' : List Cell} {cell : Nat}
    {payload : List Nat}
    (h : updateCell heap cell (fun c => { c with payload := payload }) = some heap') :
    ∃ c0 : Cell, heap[cell]? = some c0 ∧
      heap'[cell]? = some { c0 with payload := payload } ∧
      ∀ d : Nat, d ≠ cell → heap'[d]? = heap[d]? := by
  unfold updateCell at h
  cases hget : heap[cell]? with
  | none => simp [hget] at h
  | some c0 =>
      simp only [hget] at h
      refine ⟨c0, rfl, ?_, ?_⟩
      · exact setAt_get?_same h
      · intro d hdc
        exact setAt_get?_ne h hdc

theorem HeapSlotsOk_updatePayload {heap heap' : List Cell} {slots : List SlotState}
    {cell : Nat} {payload : List Nat}
    (hok : HeapSlotsOk heap slots)
    (h : updateCell heap cell (fun c => { c with payload := payload }) = some heap') :
    HeapSlotsOk heap' slots := by
  rcases updateCell_payload_spec h with ⟨c0, hgetCell, hgetSame, hne⟩
  refine ⟨?_, ?_, hok.2.2⟩
  · intro d c hget halive
    by_cases hdc : d = cell
    · subst d
      rw [hgetSame] at hget
      injection hget with hEq
      subst hEq
      have hc0alive : c0.alive = true := by simpa using halive
      exact hok.1 cell c0 hgetCell hc0alive
    · rw [hne d hdc] at hget
      exact hok.1 d c hget halive
  · intro i d hi
    rcases hok.2.1 i d hi with ⟨c, hgetc, halive⟩
    by_cases hdc : d = cell
    · subst d
      have hcc0 : c = c0 := by
        rw [hgetc] at hgetCell
        exact Option.some.inj hgetCell
      subst hcc0
      refine ⟨{ c with payload := payload }, ?_, ?_⟩
      · rw [hgetSame]
      · simpa using halive
    · refine ⟨c, ?_, halive⟩
      rw [hne d hdc]
      exact hgetc

theorem allocSlot_preserves {heap slots slot size heap' slots'}
    (hok : HeapSlotsOk heap slots)
    (h : allocSlot heap slots slot size = .ok (heap', slots')) :
    slots'.length = slots.length ∧ HeapSlotsOk heap' slots' := by
  unfold allocSlot at h
  cases hslot : slots[slot]? with
  | none => simp [hslot] at h
  | some s =>
      cases s with
      | empty =>
          simp [hslot] at h
          cases hset : setAt slots slot (.owns heap.length) with
          | none => simp [hset] at h
          | some slots1 =>
              simp only [hset] at h
              cases h
              have hlen : slots'.length = slots.length := setAt_length hset
              refine ⟨hlen, ?_⟩
              exact HeapSlotsOk_alloc hok hslot hset rfl
      | owns cell => simp [hslot] at h
      | moved => simp [hslot] at h
      | freed => simp [hslot] at h

theorem moveSlot_preserves {slots src dst slots'} {heap : List Cell}
    (hok : HeapSlotsOk heap slots)
    (h : moveSlot slots src dst = .ok slots') :
    slots'.length = slots.length ∧ HeapSlotsOk heap slots' := by
  unfold moveSlot at h
  cases hsrc : slots[src]? with
  | none => simp [hsrc] at h
  | some ss =>
      cases ss with
      | owns cell =>
          cases hdst : slots[dst]? with
          | none => simp [hsrc, hdst] at h
          | some ds =>
              cases ds with
              | empty =>
                  simp only [hsrc, hdst] at h
                  cases hset1 : setAt slots src .moved with
                  | none => simp [hset1] at h
                  | some slots1 =>
                      simp only [hset1] at h
                      cases hset2 : setAt slots1 dst (.owns cell) with
                      | none => simp [hset2] at h
                      | some slots2 =>
                          simp only [hset2] at h
                          injection h with hEq
                          subst hEq
                          have hlen1 : slots1.length = slots.length := setAt_length hset1
                          have hlen2 : slots2.length = slots1.length := setAt_length hset2
                          refine ⟨by omega, ?_⟩
                          exact HeapSlotsOk_move hok hsrc hdst hset1 hset2
              | owns _ => simp [hsrc, hdst] at h
              | moved => simp [hsrc, hdst] at h
              | freed => simp [hsrc, hdst] at h
      | moved => simp [hsrc] at h
      | freed => simp [hsrc] at h
      | empty => simp [hsrc] at h

theorem freeSlot_preserves {heap slots slot heap' slots'}
    (hok : HeapSlotsOk heap slots)
    (h : freeSlot heap slots slot = .ok (heap', slots')) :
    slots'.length = slots.length ∧ HeapSlotsOk heap' slots' := by
  unfold freeSlot at h
  cases hslot : slots[slot]? with
  | none => simp [hslot] at h
  | some ss =>
      cases ss with
      | owns cell =>
          simp only [hslot] at h
          cases hget : heap[cell]? with
          | none => simp [hget] at h
          | some c =>
              simp only [hget] at h
              cases halive : c.alive with
              | false => simp [halive] at h
              | true =>
                  simp [halive] at h
                  cases hsetSlot : setAt slots slot .freed with
                  | none => simp [hsetSlot] at h
                  | some slots1 =>
                      simp only [hsetSlot] at h
                      cases hupd : updateCell heap cell (fun c => { c with alive := false }) with
                      | none => simp [hupd] at h
                      | some heap1 =>
                          simp only [hupd] at h
                          cases h
                          have hupdSet : setAt heap cell { c with alive := false } = some heap' := by
                            unfold updateCell at hupd
                            rw [hget] at hupd
                            exact hupd
                          have hlen : slots'.length = slots.length := setAt_length hsetSlot
                          refine ⟨hlen, ?_⟩
                          exact HeapSlotsOk_free hok hslot hget hsetSlot hupdSet
      | freed => simp [hslot] at h
      | moved => simp [hslot] at h
      | empty => simp [hslot] at h

theorem boxStore_preserves {heap slots slot idx val heap'}
    (hok : HeapSlotsOk heap slots)
    (h : boxStore heap slots slot idx val = .ok heap') :
    HeapSlotsOk heap' slots := by
  unfold boxStore at h
  cases hcell : boxCellOfSlot slots slot with
  | trap r => simp [hcell] at h
  | ok cell =>
      simp only [hcell] at h
      cases hcheck : checkCell heap cell with
      | trap r => simp [hcheck] at h
      | ok c =>
          simp only [hcheck] at h
          cases hset : setAt c.payload idx val with
          | none => simp [hset] at h
          | some payload =>
              simp only [hset] at h
              cases hupd : updateCell heap cell (fun c => { c with payload := payload }) with
              | none => simp [hupd] at h
              | some heap1 =>
                  simp only [hupd] at h
                  cases h
                  exact HeapSlotsOk_updatePayload hok hupd

theorem ptrStore_preserves {heap slots p val heap'}
    (hok : HeapSlotsOk heap slots)
    (h : ptrStore heap p val = .ok heap') :
    HeapSlotsOk heap' slots := by
  cases p with
  | null => simp [ptrStore] at h
  | mk cell off =>
      simp only [ptrStore] at h
      cases hget : heap[cell]? with
      | none => simp [hget] at h
      | some c =>
          simp only [hget] at h
          cases halive : c.alive with
          | false => simp [halive] at h
          | true =>
              simp [halive] at h
              cases hoff : checkCellOffset c off with
              | trap r => simp [hoff] at h
              | ok n =>
                  simp only [hoff] at h
                  cases hset : setAt c.payload n val with
                  | none => simp [hset] at h
                  | some payload =>
                      simp only [hset] at h
                      cases hupd : updateCell heap cell
                          (fun c => { c with payload := payload }) with
                      | none => simp [hupd] at h
                      | some heap1 =>
                          simp only [hupd] at h
                          cases h
                          exact HeapSlotsOk_updatePayload hok hupd

theorem viewWrite_preserves {heap slots frames v idx val heap'}
    (hok : HeapSlotsOk heap slots)
    (h : viewWrite heap frames v idx val = .ok heap') :
    HeapSlotsOk heap' slots := by
  unfold viewWrite at h
  cases hres : resolveView heap frames v with
  | trap r => simp [hres] at h
  | ok c =>
      simp only [hres] at h
      cases hro : v.readonly with
      | true => simp [hro] at h
      | false =>
          simp only [hro, Bool.false_eq_true, if_false] at h
          by_cases hb : idx < v.length ∧ v.offset + idx < c.payload.length
          · simp only [hb, if_true] at h
            cases hset : setAt c.payload (v.offset + idx) val with
            | none => simp [hset] at h
            | some payload =>
                simp only [hset] at h
                cases hupd : updateCell heap v.target
                    (fun c => { c with payload := payload }) with
                | none => simp [hupd] at h
                | some heap1 =>
                    simp only [hupd] at h
                    cases h
                    exact HeapSlotsOk_updatePayload hok hupd
          · simp [hb] at h


theorem boxLoad_ok_type {heap slots slot idx v}
    (h : boxLoad heap slots slot idx = .ok v) : valTy v = .int := by
  unfold boxLoad at h
  cases hcell : boxCellOfSlot slots slot with
  | trap r => simp [hcell] at h
  | ok cell =>
      simp only [hcell] at h
      cases hcheck : checkCell heap cell with
      | trap r => simp [hcheck] at h
      | ok c =>
          simp only [hcheck] at h
          cases hget : c.payload[idx]? with
          | none => simp [hget] at h
          | some x =>
              simp only [hget] at h
              injection h with hEq
              subst hEq
              rfl

theorem ptrLoad_ok_type {heap p v}
    (h : ptrLoad heap p = .ok v) : valTy v = .int := by
  cases p with
  | null => simp [ptrLoad] at h
  | mk cell off =>
      simp only [ptrLoad] at h
      cases hget : heap[cell]? with
      | none => simp [hget] at h
      | some c =>
          simp only [hget] at h
          cases halive : c.alive with
          | false => simp [halive] at h
          | true =>
              simp [halive] at h
              cases hoff : checkCellOffset c off with
              | trap r => simp [hoff] at h
              | ok n =>
                  simp only [hoff] at h
                  cases hpay : c.payload[n]? with
                  | none => simp [hpay] at h
                  | some x =>
                      simp only [hpay] at h
                      injection h with hEq
                      subst hEq
                      rfl

theorem viewRead_ok_type {heap frames v idx w}
    (h : viewRead heap frames v idx = .ok w) : valTy w = .int := by
  unfold viewRead at h
  cases hres : resolveView heap frames v with
  | trap r => simp [hres] at h
  | ok c =>
      simp only [hres] at h
      by_cases hb : idx < v.length ∧ v.offset + idx < c.payload.length
      · simp only [hb, if_true] at h
        cases hpay : c.payload[v.offset + idx]? with
        | none => simp [hpay] at h
        | some x =>
            simp only [hpay] at h
            injection h with hEq
            subst hEq
            rfl
      · simp [hb] at h

/-- Running-state constructor for well-typed configurations. -/
def State.wellTyped_running {P : Program} {pc : Nat}
    {stack : List Val} {slots : List SlotState} {heap : List Cell}
    {frames : List Nat} {s : List Ty}
    (hpc : pc < P.code.size)
    (hst : P.stackTypes[pc]? = some s)
    (hs : TypedVals stack s)
    (hlen : slots.length = P.slotCount)
    (hok : HeapSlotsOk heap slots) :
    State.WellTyped P (.running pc stack slots heap frames) :=
  ⟨hpc, ⟨s, hst, hs⟩, hlen, hok⟩

/-- Every single instruction is total on well-typed configurations and either
steps to a well-typed running state, returns a well-typed value, or enters an
explicit trap state. -/
theorem instr_safe {P : Program} {pc : Nat} {instr : Instr} {s : List Ty}
    {stack : List Val} {slots : List SlotState} {heap : List Cell}
    {frames : List Nat}
    (ht : InstrTyped P pc instr s)
    (hs : TypedVals stack s)
    (hlen : slots.length = P.slotCount)
    (hok : HeapSlotsOk heap slots) :
    (∃ st', stepInstr pc instr stack slots heap frames = some st') ∧
    (∀ st', stepInstr pc instr stack slots heap frames = some st' →
      State.WellTyped P st') := by
  cases instr with
  | pushInt n =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr pc (.pushInt n) stack slots heap frames =
          some (.running (pc + 1) (.int n :: stack) slots heap frames) := by
        simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty (TypedVals.cons rfl hs) hlen hok
  | pushNull =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr pc .pushNull stack slots heap frames =
          some (.running (pc + 1) (.ptr .null :: stack) slots heap frames) := by
        simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty (TypedVals.cons rfl hs) hlen hok
  | allocBox slot size =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨_hsl, hpc, hsty⟩ := ht
      cases hres : allocSlot heap slots slot size with
      | ok pair =>
          rcases pair with ⟨heap', slots'⟩
          have hstep : stepInstr pc (.allocBox slot size) stack slots heap frames =
              some (.running (pc + 1) stack slots' heap' frames) := by
            simp [stepInstr, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          obtain ⟨hlen', hok'⟩ := allocSlot_preserves hok hres
          exact State.wellTyped_running hpc hsty hs (hlen'.trans hlen) hok'
      | trap r =>
          have hstep : stepInstr pc (.allocBox slot size) stack slots heap frames =
              some (.trapped r) := by
            simp [stepInstr, hres]
          exact ⟨⟨_, hstep⟩, fun st' hst => by
            rw [hstep] at hst; cases hst; exact trivial⟩
  | moveBox src dst =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨_hsrc, _hdst, hpc, hsty⟩ := ht
      cases hres : moveSlot slots src dst with
      | ok slots' =>
          have hstep : stepInstr pc (.moveBox src dst) stack slots heap frames =
              some (.running (pc + 1) stack slots' heap frames) := by
            simp [stepInstr, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          obtain ⟨hlen', hok'⟩ := moveSlot_preserves hok hres
          exact State.wellTyped_running hpc hsty hs (hlen'.trans hlen) hok'
      | trap r =>
          have hstep : stepInstr pc (.moveBox src dst) stack slots heap frames =
              some (.trapped r) := by
            simp [stepInstr, hres]
          exact ⟨⟨_, hstep⟩, fun st' hst => by
            rw [hstep] at hst; cases hst; exact trivial⟩
  | freeBox slot =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨_hslot, hpc, hsty⟩ := ht
      cases hres : freeSlot heap slots slot with
      | ok pair =>
          rcases pair with ⟨heap', slots'⟩
          have hstep : stepInstr pc (.freeBox slot) stack slots heap frames =
              some (.running (pc + 1) stack slots' heap' frames) := by
            simp [stepInstr, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          obtain ⟨hlen', hok'⟩ := freeSlot_preserves hok hres
          exact State.wellTyped_running hpc hsty hs (hlen'.trans hlen) hok'
      | trap r =>
          have hstep : stepInstr pc (.freeBox slot) stack slots heap frames =
              some (.trapped r) := by
            simp [stepInstr, hres]
          exact ⟨⟨_, hstep⟩, fun st' hst => by
            rw [hstep] at hst; cases hst; exact trivial⟩
  | boxLoad slot idx =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨_hslot, hpc, hsty⟩ := ht
      cases hres : boxLoad heap slots slot idx with
      | ok v =>
          have hvty := boxLoad_ok_type hres
          have hstep : stepInstr pc (.boxLoad slot idx) stack slots heap frames =
              some (.running (pc + 1) (v :: stack) slots heap frames) := by
            simp [stepInstr, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hvty hs) hlen hok
      | trap r =>
          have hstep : stepInstr pc (.boxLoad slot idx) stack slots heap frames =
              some (.trapped r) := by
            simp [stepInstr, hres]
          exact ⟨⟨_, hstep⟩, fun st' hst => by
            rw [hstep] at hst; cases hst; exact trivial⟩
  | boxStore slot idx =>
      simp only [InstrTyped] at ht
      obtain ⟨_hslot, tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨val, rest, hstack, hvty, hrest⟩ := TypedVals.cons_inv hs
      cases val with
      | int n =>
          cases hres : boxStore heap slots slot idx n with
          | ok heap' =>
              have hstep : stepInstr pc (.boxStore slot idx)
                  stack slots heap frames =
                  some (.running (pc + 1) rest slots heap' frames) := by
                simp [stepInstr, hstack, hres]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst
              rw [hstep] at hst
              cases hst
              exact State.wellTyped_running hpc hsty hrest hlen
                (boxStore_preserves hok hres)
          | trap r =>
              have hstep : stepInstr pc (.boxStore slot idx)
                  stack slots heap frames = some (.trapped r) := by
                simp [stepInstr, hstack, hres]
              exact ⟨⟨_, hstep⟩, fun st' hst => by
                rw [hstep] at hst; cases hst; exact trivial⟩
      | ptr _ => simp [valTy] at hvty
      | view _ => simp [valTy] at hvty
  | ptrAdd delta =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨p, rest, hstack, hpTy, hrest⟩ := TypedVals.cons_inv hs
      cases p with
      | ptr ptrVal =>
          have hstep : stepInstr pc (.ptrAdd delta) stack slots heap frames =
              some (.running (pc + 1) (.ptr (ptrVal.add delta) :: rest)
                slots heap frames) := by
            simp [stepInstr, hstack]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons rfl hrest) hlen hok
      | int _ => simp [valTy] at hpTy
      | view _ => simp [valTy] at hpTy
  | ptrDeref =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨p, rest, hstack, hpTy, hrest⟩ := TypedVals.cons_inv hs
      cases p with
      | ptr ptrVal =>
          cases hres : ptrLoad heap ptrVal with
          | ok v =>
              have hvty := ptrLoad_ok_type hres
              have hstep : stepInstr pc .ptrDeref stack slots heap frames =
                  some (.running (pc + 1) (v :: rest) slots heap frames) := by
                simp [stepInstr, hstack, hres]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst
              rw [hstep] at hst
              cases hst
              exact State.wellTyped_running hpc hsty
                (TypedVals.cons hvty hrest) hlen hok
          | trap r =>
              have hstep : stepInstr pc .ptrDeref stack slots heap frames =
                  some (.trapped r) := by
                simp [stepInstr, hstack, hres]
              exact ⟨⟨_, hstep⟩, fun st' hst => by
                rw [hstep] at hst; cases hst; exact trivial⟩
      | int _ => simp [valTy] at hpTy
      | view _ => simp [valTy] at hpTy
  | ptrStore =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨val, rest1, hstack, hvalTy, hrest1⟩ := TypedVals.cons_inv hs
      obtain ⟨p, rest, hrestEq, hpTy, hrest⟩ := TypedVals.cons_inv hrest1
      have hstack2 : stack = val :: p :: rest := by rw [hstack, hrestEq]
      cases val with
      | int n =>
          cases p with
          | ptr ptrVal =>
              cases hres : ptrStore heap ptrVal n with
              | ok heap' =>
                  have hstep : stepInstr pc .ptrStore stack slots heap frames =
                      some (.running (pc + 1) rest slots heap' frames) := by
                    simp [stepInstr, hstack2, hres]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst
                  rw [hstep] at hst
                  cases hst
                  exact State.wellTyped_running hpc hsty hrest hlen
                    (ptrStore_preserves hok hres)
              | trap r =>
                  have hstep : stepInstr pc .ptrStore stack slots heap frames =
                      some (.trapped r) := by
                    simp [stepInstr, hstack2, hres]
                  exact ⟨⟨_, hstep⟩, fun st' hst => by
                    rw [hstep] at hst; cases hst; exact trivial⟩
          | int _ => simp [valTy] at hpTy
          | view _ => simp [valTy] at hpTy
      | ptr _ => simp [valTy] at hvalTy
      | view _ => simp [valTy] at hvalTy
  | makeView owner target offset length readonly =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      cases hres : checkMakeView heap frames owner target offset length with
      | ok u =>
          cases u
          have hstep : stepInstr pc
              (.makeView owner target offset length readonly)
              stack slots heap frames =
              some (.running (pc + 1)
                (.view ⟨owner, target, offset, length, readonly⟩ :: stack)
                slots heap frames) := by
            simp [stepInstr, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons rfl hs) hlen hok
      | trap r =>
          have hstep : stepInstr pc
              (.makeView owner target offset length readonly)
              stack slots heap frames = some (.trapped r) := by
            simp [stepInstr, hres]
          exact ⟨⟨_, hstep⟩, fun st' hst => by
            rw [hstep] at hst; cases hst; exact trivial⟩
  | viewRead =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨idx, rest1, hstack, hidxTy, hrest1⟩ := TypedVals.cons_inv hs
      obtain ⟨v, rest, hrestEq, hvTy, hrest⟩ := TypedVals.cons_inv hrest1
      have hstack2 : stack = idx :: v :: rest := by rw [hstack, hrestEq]
      cases idx with
      | int n =>
          cases v with
          | view viewVal =>
              cases hres : viewRead heap frames viewVal n with
              | ok w =>
                  have hwty := viewRead_ok_type hres
                  have hstep : stepInstr pc .viewRead stack slots heap frames =
                      some (.running (pc + 1) (w :: rest) slots heap frames) := by
                    simp [stepInstr, hstack2, hres]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst
                  rw [hstep] at hst
                  cases hst
                  exact State.wellTyped_running hpc hsty
                    (TypedVals.cons hwty hrest) hlen hok
              | trap r =>
                  have hstep : stepInstr pc .viewRead stack slots heap frames =
                      some (.trapped r) := by
                    simp [stepInstr, hstack2, hres]
                  exact ⟨⟨_, hstep⟩, fun st' hst => by
                    rw [hstep] at hst; cases hst; exact trivial⟩
          | int _ => simp [valTy] at hvTy
          | ptr _ => simp [valTy] at hvTy
      | ptr _ => simp [valTy] at hidxTy
      | view _ => simp [valTy] at hidxTy
  | viewWrite =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨val, rest1, hstack, hvalTy, hrest1⟩ := TypedVals.cons_inv hs
      obtain ⟨idx, rest2, hrestEq1, hidxTy, hrest2⟩ := TypedVals.cons_inv hrest1
      obtain ⟨v, rest, hrestEq2, hvTy, hrest⟩ := TypedVals.cons_inv hrest2
      have hstack3 : stack = val :: idx :: v :: rest := by
        rw [hstack, hrestEq1, hrestEq2]
      cases val with
      | int nval =>
          cases idx with
          | int nidx =>
              cases v with
              | view viewVal =>
                  cases hres : viewWrite heap frames viewVal nidx nval with
                  | ok heap' =>
                      have hstep : stepInstr pc .viewWrite stack slots heap frames =
                          some (.running (pc + 1) rest slots heap' frames) := by
                        simp [stepInstr, hstack3, hres]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst
                      rw [hstep] at hst
                      cases hst
                      exact State.wellTyped_running hpc hsty hrest hlen
                        (viewWrite_preserves hok hres)
                  | trap r =>
                      have hstep : stepInstr pc .viewWrite stack slots heap frames =
                          some (.trapped r) := by
                        simp [stepInstr, hstack3, hres]
                      exact ⟨⟨_, hstep⟩, fun st' hst => by
                        rw [hstep] at hst; cases hst; exact trivial⟩
              | int _ => simp [valTy] at hvTy
              | ptr _ => simp [valTy] at hvTy
          | ptr _ => simp [valTy] at hidxTy
          | view _ => simp [valTy] at hidxTy
      | ptr _ => simp [valTy] at hvalTy
      | view _ => simp [valTy] at hvalTy
  | pop =>
      simp only [InstrTyped] at ht
      obtain ⟨ty, tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstack, _hvTy, hrest⟩ := TypedVals.cons_inv hs
      have hstep : stepInstr pc .pop stack slots heap frames =
          some (.running (pc + 1) rest slots heap frames) := by
        simp [stepInstr, hstack]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hrest hlen hok
  | ret =>
      simp only [InstrTyped] at ht
      subst s
      obtain ⟨v, hstack, hvty⟩ := TypedVals.singleton hs
      have hstep : stepInstr pc .ret stack slots heap frames =
          some (.returned v) := by
        simp [stepInstr, hstack]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact hvty


/-! ## Progress, preservation, and determinism -/

theorem array_get?_some_of_lt {α : Type} (a : Array α) {i : Nat}
    (h : i < a.size) : ∃ x, a[i]? = some x :=
  ⟨a[i], Array.getElem?_eq_getElem a i h⟩

theorem progress_running {P : Program} {pc : Nat} {stack : List Val}
    {slots : List SlotState} {heap : List Cell} {frames : List Nat}
    (hP : P.WellTyped)
    (hs : State.WellTyped P (.running pc stack slots heap frames)) :
    ∃ st', P.step (.running pc stack slots heap frames) = some st' := by
  rcases hs with ⟨hpc, ⟨s, hsty, hstack⟩, hlen, hok⟩
  obtain ⟨instr, hcode⟩ := array_get?_some_of_lt P.code hpc
  have ht : InstrTyped P pc instr s := hP.2 pc instr s hpc hcode hsty
  obtain ⟨st', hstepInstr⟩ := (instr_safe (frames := frames) ht hstack hlen hok).1
  exact ⟨st', by simp [Program.step, hcode, hstepInstr]⟩

/-- Progress: every well-typed running configuration takes a deterministic
step, possibly to an explicit trap state. -/
theorem progress {P : Program} {st : State}
    (hP : P.WellTyped) (hs : State.WellTyped P st)
    (hrun : ∃ pc stack slots heap frames, st = .running pc stack slots heap frames) :
    ∃ st', P.step st = some st' := by
  rcases hrun with ⟨pc, stack, slots, heap, frames, rfl⟩
  exact progress_running hP hs

/-- Preservation: every step from a well-typed configuration stays well typed
(including explicit trap states), preserving the heap/slot ownership invariant. -/
theorem preservation {P : Program} {st st' : State}
    (hP : P.WellTyped) (hs : State.WellTyped P st)
    (hstep : P.step st = some st') :
    State.WellTyped P st' := by
  cases st with
  | returned v => simp [Program.step] at hstep
  | trapped r => simp [Program.step] at hstep
  | running pc stack slots heap frames =>
      rcases hs with ⟨hpc, ⟨s, hsty, hstack⟩, hlen, hok⟩
      obtain ⟨instr, hcode⟩ := array_get?_some_of_lt P.code hpc
      have ht : InstrTyped P pc instr s := hP.2 pc instr s hpc hcode hsty
      have hstepInstr : stepInstr pc instr stack slots heap frames = some st' := by
        simpa [Program.step, hcode] using hstep
      exact (instr_safe ht hstack hlen hok).2 st' hstepInstr

/-- Reflexive-transitive closure of the small-step relation. -/
inductive Steps (P : Program) : State → State → Prop where
  | refl (s : State) : Steps P s s
  | step {s s' t : State} : P.step s = some s' → Steps P s' t → Steps P s t

/-- Multi-step preservation by induction on the step derivation. -/
theorem preservation_multi {P : Program} {st st' : State}
    (hP : P.WellTyped) (hs : State.WellTyped P st)
    (hrun : Steps P st st') :
    State.WellTyped P st' := by
  induction hrun with
  | refl => exact hs
  | step hstep _ ih => exact ih (preservation hP hs hstep)

/-- The small-step function is deterministic. -/
theorem step_deterministic {P : Program} {st s1 s2 : State}
    (h1 : P.step st = some s1) (h2 : P.step st = some s2) : s1 = s2 := by
  rw [h1] at h2
  exact Option.some.inj h2

/-! ## Explicit invalid-memory trap theorems -/

theorem ptrLoad_null_traps (heap : List Cell) :
    ptrLoad heap .null = .trap .nullPointer := rfl

theorem ptrStore_null_traps (heap : List Cell) (val : Nat) :
    ptrStore heap .null val = .trap .nullPointer := rfl

theorem ptrLoad_dangling_traps {heap : List Cell} {cell : Nat} {off : Int}
    (h : heap[cell]? = none) :
    ptrLoad heap (.mk cell off) = .trap .danglingPointer := by
  simp [ptrLoad, h]

theorem ptrStore_dangling_traps {heap : List Cell} {cell : Nat} {off : Int}
    {val : Nat} (h : heap[cell]? = none) :
    ptrStore heap (.mk cell off) val = .trap .danglingPointer := by
  simp [ptrStore, h]

theorem ptrLoad_freed_traps {heap : List Cell} {cell : Nat} {off : Int}
    {c : Cell} (hget : heap[cell]? = some c) (hdead : c.alive = false) :
    ptrLoad heap (.mk cell off) = .trap .useAfterFree := by
  simp [ptrLoad, hget, hdead]

theorem ptrStore_freed_traps {heap : List Cell} {cell : Nat} {off : Int}
    {val : Nat} {c : Cell} (hget : heap[cell]? = some c)
    (hdead : c.alive = false) :
    ptrStore heap (.mk cell off) val = .trap .useAfterFree := by
  simp [ptrStore, hget, hdead]

theorem ptrLoad_oob_traps {heap : List Cell} {cell : Nat} {off : Int}
    {c : Cell} (hget : heap[cell]? = some c) (halive : c.alive = true)
    (hoob : checkCellOffset c off = .trap .bounds) :
    ptrLoad heap (.mk cell off) = .trap .bounds := by
  simp [ptrLoad, hget, halive, hoob]

theorem ptrStore_oob_traps {heap : List Cell} {cell : Nat} {off : Int}
    {val : Nat} {c : Cell} (hget : heap[cell]? = some c)
    (halive : c.alive = true)
    (hoob : checkCellOffset c off = .trap .bounds) :
    ptrStore heap (.mk cell off) val = .trap .bounds := by
  simp [ptrStore, hget, halive, hoob]

theorem ptrLoad_negative_offset_traps {heap : List Cell} {cell : Nat}
    {off : Int} {c : Cell} (hget : heap[cell]? = some c)
    (halive : c.alive = true) (hneg : off < 0) :
    ptrLoad heap (.mk cell off) = .trap .bounds := by
  apply ptrLoad_oob_traps hget halive
  have hnot : ¬ (0 ≤ off) := by omega
  simp [checkCellOffset, hnot]

theorem boxLoad_freed_slot_traps {heap : List Cell} {slots : List SlotState}
    {slot idx : Nat} (hslot : slots[slot]? = some .freed) :
    boxLoad heap slots slot idx = .trap .useAfterFree := by
  simp [boxLoad, boxCellOfSlot, hslot]

theorem boxLoad_moved_slot_traps {heap : List Cell} {slots : List SlotState}
    {slot idx : Nat} (hslot : slots[slot]? = some .moved) :
    boxLoad heap slots slot idx = .trap .useAfterFree := by
  simp [boxLoad, boxCellOfSlot, hslot]

theorem boxStore_freed_slot_traps {heap : List Cell} {slots : List SlotState}
    {slot idx val : Nat} (hslot : slots[slot]? = some .freed) :
    boxStore heap slots slot idx val = .trap .useAfterFree := by
  simp [boxStore, boxCellOfSlot, hslot]

theorem boxStore_moved_slot_traps {heap : List Cell} {slots : List SlotState}
    {slot idx val : Nat} (hslot : slots[slot]? = some .moved) :
    boxStore heap slots slot idx val = .trap .useAfterFree := by
  simp [boxStore, boxCellOfSlot, hslot]

theorem boxLoad_freed_cell_traps {heap : List Cell} {slots : List SlotState}
    {slot cell idx : Nat} {c : Cell}
    (hslot : slots[slot]? = some (.owns cell))
    (hget : heap[cell]? = some c) (hdead : c.alive = false) :
    boxLoad heap slots slot idx = .trap .useAfterFree := by
  simp [boxLoad, boxCellOfSlot, hslot, checkCell, hget, hdead]

theorem boxStore_freed_cell_traps {heap : List Cell} {slots : List SlotState}
    {slot cell idx val : Nat} {c : Cell}
    (hslot : slots[slot]? = some (.owns cell))
    (hget : heap[cell]? = some c) (hdead : c.alive = false) :
    boxStore heap slots slot idx val = .trap .useAfterFree := by
  simp [boxStore, boxCellOfSlot, hslot, checkCell, hget, hdead]

theorem boxLoad_bounds_traps {heap : List Cell} {slots : List SlotState}
    {slot cell idx : Nat} {c : Cell}
    (hslot : slots[slot]? = some (.owns cell))
    (hget : heap[cell]? = some c) (halive : c.alive = true)
    (hbounds : c.payload.length ≤ idx) :
    boxLoad heap slots slot idx = .trap .bounds := by
  have hnone : c.payload[idx]? = none := List.getElem?_eq_none hbounds
  simp [boxLoad, boxCellOfSlot, hslot, checkCell, hget, halive, hnone]

theorem freeSlot_freed_traps {heap : List Cell} {slots : List SlotState}
    {slot : Nat} (hslot : slots[slot]? = some .freed) :
    freeSlot heap slots slot = .trap .doubleFree := by
  simp [freeSlot, hslot]

theorem freeSlot_moved_traps {heap : List Cell} {slots : List SlotState}
    {slot : Nat} (hslot : slots[slot]? = some .moved) :
    freeSlot heap slots slot = .trap .useAfterFree := by
  simp [freeSlot, hslot]

theorem freeSlot_dead_cell_traps {heap : List Cell} {slots : List SlotState}
    {slot cell : Nat} {c : Cell}
    (hslot : slots[slot]? = some (.owns cell))
    (hget : heap[cell]? = some c) (hdead : c.alive = false) :
    freeSlot heap slots slot = .trap .doubleFree := by
  simp [freeSlot, hslot, hget, hdead]

theorem moveSlot_moved_src_traps {slots : List SlotState} {src dst : Nat}
    (hsrc : slots[src]? = some .moved) :
    moveSlot slots src dst = .trap .moveAfterMove := by
  simp [moveSlot, hsrc]

theorem moveSlot_freed_src_traps {slots : List SlotState} {src dst : Nat}
    (hsrc : slots[src]? = some .freed) :
    moveSlot slots src dst = .trap .useAfterFree := by
  simp [moveSlot, hsrc]

theorem viewRead_dead_frame_traps {heap : List Cell} {frames : List Nat}
    {v : View} {idx : Nat} {id : Nat}
    (howner : v.owner = .frame id) (hnot : id ∉ frames) :
    viewRead heap frames v idx = .trap .danglingPointer := by
  simp [viewRead, resolveView, checkToken, howner, hnot]

theorem viewWrite_dead_frame_traps {heap : List Cell} {frames : List Nat}
    {v : View} {idx val : Nat} {id : Nat}
    (howner : v.owner = .frame id) (hnot : id ∉ frames) :
    viewWrite heap frames v idx val = .trap .danglingPointer := by
  simp [viewWrite, resolveView, checkToken, howner, hnot]

theorem viewRead_freed_box_owner_traps {heap : List Cell} {frames : List Nat}
    {v : View} {idx cell : Nat} {c : Cell}
    (howner : v.owner = .box cell) (hget : heap[cell]? = some c)
    (hdead : c.alive = false) :
    viewRead heap frames v idx = .trap .useAfterFree := by
  simp [viewRead, resolveView, checkToken, howner, hget, hdead]

theorem viewWrite_freed_box_owner_traps {heap : List Cell} {frames : List Nat}
    {v : View} {idx val cell : Nat} {c : Cell}
    (howner : v.owner = .box cell) (hget : heap[cell]? = some c)
    (hdead : c.alive = false) :
    viewWrite heap frames v idx val = .trap .useAfterFree := by
  simp [viewWrite, resolveView, checkToken, howner, hget, hdead]

theorem viewRead_dangling_target_traps {heap : List Cell} {frames : List Nat}
    {v : View} {idx : Nat}
    (howner : checkToken heap frames v.owner = .ok ())
    (htarget : heap[v.target]? = none) :
    viewRead heap frames v idx = .trap .danglingPointer := by
  simp [viewRead, resolveView, howner, checkCell, htarget]

theorem viewRead_freed_target_traps {heap : List Cell} {frames : List Nat}
    {v : View} {idx : Nat} {c : Cell}
    (howner : checkToken heap frames v.owner = .ok ())
    (htarget : heap[v.target]? = some c) (hdead : c.alive = false) :
    viewRead heap frames v idx = .trap .useAfterFree := by
  simp [viewRead, resolveView, howner, checkCell, htarget, hdead]

theorem viewRead_oob_traps {heap : List Cell} {frames : List Nat}
    {v : View} {idx : Nat} {c : Cell}
    (howner : checkToken heap frames v.owner = .ok ())
    (htarget : checkCell heap v.target = .ok c)
    (hb : ¬ (idx < v.length ∧ v.offset + idx < c.payload.length)) :
    viewRead heap frames v idx = .trap .bounds := by
  simp [viewRead, resolveView, howner, htarget, hb]

theorem viewWrite_readonly_traps {heap : List Cell} {frames : List Nat}
    {v : View} {idx val : Nat} {c : Cell}
    (howner : checkToken heap frames v.owner = .ok ())
    (htarget : checkCell heap v.target = .ok c)
    (hro : v.readonly = true) :
    viewWrite heap frames v idx val = .trap .readOnlyView := by
  simp [viewWrite, resolveView, howner, htarget, hro]

theorem viewWrite_oob_traps {heap : List Cell} {frames : List Nat}
    {v : View} {idx val : Nat} {c : Cell}
    (howner : checkToken heap frames v.owner = .ok ())
    (htarget : checkCell heap v.target = .ok c)
    (hro : v.readonly = false)
    (hb : ¬ (idx < v.length ∧ v.offset + idx < c.payload.length)) :
    viewWrite heap frames v idx val = .trap .bounds := by
  simp [viewWrite, resolveView, howner, htarget, hro, hb]

/-! ## Successful-access validity lemmas -/

/-- A successful raw-pointer load observes a live cell at a checked, in-bounds
element offset; it can never return a value from freed/dangling memory. -/
theorem ptrLoad_ok_valid {heap : List Cell} {p : Ptr} {v : Val}
    (h : ptrLoad heap p = .ok v) :
    ∃ (cell : Nat) (off : Int) (c : Cell) (n : Nat) (word : Nat),
      p = Ptr.mk cell off ∧ heap[cell]? = some c ∧ c.alive = true ∧
      checkCellOffset c off = .ok n ∧ c.payload[n]? = some word ∧
      v = .int word := by
  cases p with
  | null => simp [ptrLoad] at h
  | mk cell off =>
      simp only [ptrLoad] at h
      cases hget : heap[cell]? with
      | none => simp [hget] at h
      | some c =>
          simp only [hget] at h
          cases halive : c.alive with
          | false => simp [halive] at h
          | true =>
              simp [halive] at h
              cases hoff : checkCellOffset c off with
              | trap r => simp [hoff] at h
              | ok n =>
                  simp only [hoff] at h
                  cases hpay : c.payload[n]? with
                  | none => simp [hpay] at h
                  | some word =>
                      simp only [hpay] at h
                      injection h with hEq
                      subst hEq
                      exact ⟨cell, off, c, n, word, rfl, hget, halive, hoff,
                        hpay, rfl⟩

/-- A successful view read observes a live target cell through a valid owner
token with both descriptor length and underlying payload bounds checked. -/
theorem viewRead_ok_valid {heap : List Cell} {frames : List Nat}
    {v : View} {idx : Nat} {w : Val}
    (h : viewRead heap frames v idx = .ok w) :
    ∃ (c : Cell) (word : Nat), resolveView heap frames v = .ok c ∧
      idx < v.length ∧ v.offset + idx < c.payload.length ∧
      c.payload[v.offset + idx]? = some word ∧ w = .int word := by
  unfold viewRead at h
  cases hres : resolveView heap frames v with
  | trap r => simp [hres] at h
  | ok c =>
      simp only [hres] at h
      by_cases hb : idx < v.length ∧ v.offset + idx < c.payload.length
      · simp only [hb, if_true] at h
        cases hpay : c.payload[v.offset + idx]? with
        | none => simp [hpay] at h
        | some word =>
            simp only [hpay] at h
            injection h with hEq
            subst hEq
            exact ⟨c, word, rfl, hb.1, hb.2, hpay, rfl⟩
      · simp [hb] at h

/-- A successful view write only happens for a live, mutable, in-bounds view. -/
theorem viewWrite_ok_valid {heap : List Cell} {frames : List Nat}
    {v : View} {idx val : Nat} {heap' : List Cell}
    (h : viewWrite heap frames v idx val = .ok heap') :
    ∃ c : Cell, resolveView heap frames v = .ok c ∧ v.readonly = false ∧
      idx < v.length ∧ v.offset + idx < c.payload.length := by
  unfold viewWrite at h
  cases hres : resolveView heap frames v with
  | trap r => simp [hres] at h
  | ok c =>
      simp only [hres] at h
      cases hro : v.readonly with
      | true => simp [hro] at h
      | false =>
          simp only [hro, Bool.false_eq_true, if_false] at h
          by_cases hb : idx < v.length ∧ v.offset + idx < c.payload.length
          · simp only [hb, if_true] at h
            cases hset : setAt c.payload (v.offset + idx) val with
            | none => simp [hset] at h
            | some payload =>
                simp only [hset] at h
                cases hupd : updateCell heap v.target
                    (fun c => { c with payload := payload }) with
                | none => simp [hupd] at h
                | some heap1 =>
                    simp only [hupd] at h
                    injection h with hEq
                    subst hEq
                    exact ⟨c, rfl, rfl, hb.1, hb.2⟩
          · simp [hb] at h

/-! ## Machine-step trap corollaries -/

theorem step_ptr_deref_null_traps {pc : Nat} {stack : List Val}
    {slots : List SlotState} {heap : List Cell} {frames : List Nat} :
    stepInstr pc .ptrDeref (.ptr .null :: stack) slots heap frames =
      some (.trapped .nullPointer) := by
  simp [stepInstr, ptrLoad]

theorem step_ptr_deref_freed_traps {pc : Nat} {stack : List Val}
    {slots : List SlotState} {heap : List Cell} {frames : List Nat}
    {cell : Nat} {off : Int} {c : Cell}
    (hget : heap[cell]? = some c) (hdead : c.alive = false) :
    stepInstr pc .ptrDeref (.ptr (.mk cell off) :: stack) slots heap frames =
      some (.trapped .useAfterFree) := by
  simp [stepInstr, ptrLoad, hget, hdead]

theorem step_free_freed_traps {pc : Nat} {stack : List Val}
    {slots : List SlotState} {heap : List Cell} {frames : List Nat}
    {slot : Nat} (hslot : slots[slot]? = some .freed) :
    stepInstr pc (.freeBox slot) stack slots heap frames =
      some (.trapped .doubleFree) := by
  simp [stepInstr, freeSlot, hslot]

theorem step_view_write_readonly_traps {pc : Nat} {stack : List Val}
    {slots : List SlotState} {heap : List Cell} {frames : List Nat}
    {v : View} {idx val : Nat} {c : Cell}
    (howner : checkToken heap frames v.owner = .ok ())
    (htarget : checkCell heap v.target = .ok c)
    (hro : v.readonly = true) :
    stepInstr pc .viewWrite
        (.int val :: .int idx :: .view v :: stack) slots heap frames =
      some (.trapped .readOnlyView) := by
  simp [stepInstr, viewWrite, resolveView, howner, htarget, hro]

end Lore.Memory
