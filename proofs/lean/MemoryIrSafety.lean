import MemoryIrSemantics

/-!
# Progress and preservation for the real-IR memory/box/pointer/view model
-/

namespace Lore.MemoryIr

/-! ## List/typing helpers -/

theorem TypedVals.length {env : TypeEnv} {vs : List Val} {ts : List Ty}
    (h : TypedVals env vs ts) : vs.length = ts.length := by
  induction h with
  | nil => rfl
  | cons _ _ _ ih => simp [ih]

theorem TypedVals.cons_inv {env : TypeEnv} {vs : List Val} {t : Ty} {ts : List Ty}
    (h : TypedVals env vs (t :: ts)) :
    ∃ v rest, vs = v :: rest ∧ valTy v = t ∧ Val.WellFormed env v ∧
      TypedVals env rest ts := by
  cases h with
  | cons hv hwf htail => exact ⟨_, _, rfl, hv, hwf, htail⟩

theorem TypedVals.singleton {env : TypeEnv} {vs : List Val} {t : Ty}
    (h : TypedVals env vs [t]) :
    ∃ v, vs = [v] ∧ valTy v = t ∧ Val.WellFormed env v := by
  cases h with
  | cons hv hwf htail =>
      cases htail
      exact ⟨_, rfl, hv, hwf⟩

theorem TypedVals.get?_val {env : TypeEnv} {vs : List Val} {ts : List Ty}
    (h : TypedVals env vs ts) {i : Nat} {t : Ty} (ht : ts[i]? = some t) :
    ∃ v, vs[i]? = some v ∧ valTy v = t ∧ Val.WellFormed env v := by
  induction h generalizing i with
  | nil => simp at ht
  | cons hv hwf htail ih =>
      rename_i v0 vs0 t0 ts0
      cases i with
      | zero =>
          simp only [List.getElem?_cons_zero, Option.some.injEq] at ht
          subst ht
          exact ⟨v0, by simp, hv, hwf⟩
      | succ i =>
          simp only [List.getElem?_cons_succ] at ht
          obtain ⟨v, hvget, hty, hwf'⟩ := ih ht
          exact ⟨v, by simp [hvget], hty, hwf'⟩

theorem TypedVals.get?_ty {env : TypeEnv} {vs : List Val} {ts : List Ty}
    (h : TypedVals env vs ts) {i : Nat} {v : Val} (hv : vs[i]? = some v) :
    ∃ t, ts[i]? = some t ∧ valTy v = t ∧ Val.WellFormed env v := by
  induction h generalizing i with
  | nil => cases hv
  | cons hvhead hwfhead htail ih =>
      rename_i v0 vs0 t0 ts0
      cases i with
      | zero =>
          simp only [List.getElem?_cons_zero, Option.some.injEq] at hv
          subst hv
          exact ⟨_, by simp, hvhead, hwfhead⟩
      | succ i =>
          simp only [List.getElem?_cons_succ] at hv
          obtain ⟨t, ht, hty, hwf⟩ := ih hv
          exact ⟨t, by simp [ht], hty, hwf⟩

theorem TypedVals.append_inv {env : TypeEnv} {xs ys : List Val} {ts1 ts2 : List Ty}
    (h : TypedVals env (xs ++ ys) (ts1 ++ ts2))
    (hlen : xs.length = ts1.length) :
    TypedVals env xs ts1 ∧ TypedVals env ys ts2 := by
  induction xs generalizing ts1 with
  | nil =>
      cases ts1 with
      | nil => exact ⟨TypedVals.nil, by simpa using h⟩
      | cons _ _ => simp at hlen
  | cons x xs ih =>
      cases ts1 with
      | nil => simp at hlen
      | cons t ts1' =>
          simp only [List.length_cons, Nat.succ.injEq] at hlen
          simp only [List.cons_append] at h
          cases h with
          | cons hhead hwf htail =>
              obtain ⟨hxs, hys⟩ := ih htail hlen
              exact ⟨TypedVals.cons hhead hwf hxs, hys⟩

theorem TypedVals.setAt_some {env : TypeEnv} {vs : List Val} {ts : List Ty}
    (h : TypedVals env vs ts) {i : Nat} {v : Val} {t : Ty}
    (ht : ts[i]? = some t) (hv : valTy v = t) (hwf : Val.WellFormed env v) :
    ∃ vs', setAt vs i v = some vs' ∧ TypedVals env vs' ts := by
  induction h generalizing i v t with
  | nil => simp at ht
  | cons hvhead hwfhead htail ih =>
      rename_i v0 vs0 t0 ts0
      cases i with
      | zero =>
          simp only [List.getElem?_cons_zero, Option.some.injEq] at ht
          subst ht
          refine ⟨v :: vs0, ?_, ?_⟩
          · rfl
          · exact TypedVals.cons hv hwf htail
      | succ i =>
          simp only [List.getElem?_cons_succ] at ht
          rcases ih ht hv hwf with ⟨vs', hset, htyped⟩
          refine ⟨v0 :: vs', ?_, ?_⟩
          · simp [setAt, hset]
          · exact TypedVals.cons hvhead hwfhead htyped

theorem TypedVals.elemsWellFormed_of_all {env : TypeEnv} {vs : List Val} {ts : List Ty}
    (h : TypedVals env vs ts) :
    ∀ {ty : Ty}, (∀ x ∈ ts, x = ty) → ElemsWellFormed env ty vs := by
  induction h with
  | nil => intro ty _; exact ElemsWellFormed.nil ty
  | cons hv hwf htail ih =>
      rename_i v vs0 t ts0
      intro ty hall
      have ht : t = ty := hall t (by simp)
      have hv' : valTy v = ty := hv.trans ht
      have htailAll : ∀ x ∈ ts0, x = ty := by
        intro x hx
        exact hall x (by simp [hx])
      exact ElemsWellFormed.cons hv' hwf (ih htailAll)

theorem TypedVals.fieldsWellFormed {env : TypeEnv} {vs : List Val} {ts : List Ty}
    (h : TypedVals env vs ts) : FieldsWellFormed env ts vs := by
  induction h with
  | nil => exact FieldsWellFormed.nil
  | cons hv hwf htail ih => exact FieldsWellFormed.cons hv hwf ih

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
          cases hs : setAt xs i v with
          | none => simp [hs] at h
          | some ys =>
              simp only [hs, Option.some.injEq] at h
              subst h
              simp [ih hs]

theorem getElem?_some_lt {α : Type} {l : List α} {i : Nat} {v : α}
    (h : l[i]? = some v) : i < l.length := by
  by_cases hlt : i < l.length
  · exact hlt
  · exfalso
    have hnone : l[i]? = none := List.getElem?_eq_none (Nat.le_of_not_lt hlt)
    rw [hnone] at h
    cases h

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

theorem mem_replicate_eq {α : Type} {x a : α} {n : Nat}
    (h : x ∈ List.replicate n a) : x = a := by
  induction n with
  | zero => simp at h
  | succ n ih =>
      rw [List.replicate_succ] at h
      simp only [List.mem_cons] at h
      cases h with
      | inl hx => exact hx
      | inr hx => exact ih hx

theorem popN_spec {n : Nat} {stack args rest : List Val}
    (h : popN n stack = some (args, rest)) :
    args.length = n ∧ stack = args ++ rest := by
  induction n generalizing stack args rest with
  | zero =>
      simp only [popN, Option.some.injEq, Prod.mk.injEq] at h
      obtain ⟨hargs, hstack⟩ := h
      cases hargs
      simpa using hstack
  | succ n ih =>
      cases stack with
      | nil => simp [popN] at h
      | cons x xs =>
          simp only [popN] at h
          cases hp : popN n xs with
          | none => simp [hp] at h
          | some pair =>
              obtain ⟨ys, rest'⟩ := pair
              simp [hp] at h
              obtain ⟨rfl, rfl⟩ := h
              obtain ⟨hlen, heq⟩ := ih hp
              constructor
              · simp [hlen]
              · simp [heq]

theorem popN_total : ∀ (n : Nat) (stack : List Val),
    n ≤ stack.length → ∃ args rest, popN n stack = some (args, rest)
  | 0, stack, _ => ⟨[], stack, rfl⟩
  | n + 1, stack, hlen => by
      cases stack with
      | nil => simp at hlen
      | cons x xs =>
          have hlen' : n ≤ xs.length := by simpa using hlen
          obtain ⟨args, rest, hp⟩ := popN_total n xs hlen'
          exact ⟨x :: args, rest, by simp [popN, hp]⟩

/-! ## Field/element well-formedness helpers -/

theorem FieldsWellFormed.length {env} : {tys : List Ty} → {vals : List Val} →
    FieldsWellFormed env tys vals → vals.length = tys.length
  | [], [], _ => rfl
  | _ :: _, _ :: _, FieldsWellFormed.cons _ _ h =>
      by simp [FieldsWellFormed.length h]

theorem FieldsWellFormed.get?_ty {env : TypeEnv} {tys : List Ty} {vals : List Val}
    (h : FieldsWellFormed env tys vals) {i : Nat} {t : Ty} (ht : tys[i]? = some t) :
    ∃ v, vals[i]? = some v ∧ valTy v = t ∧ Val.WellFormed env v := by
  induction vals generalizing tys i with
  | nil =>
      cases h with
      | nil => simp at ht
  | cons v0 vs0 ih =>
      cases h with
      | cons hv hwf _htail =>
          cases i with
          | zero =>
              simp only [List.getElem?_cons_zero, Option.some.injEq] at ht
              subst ht
              exact ⟨v0, by simp, hv, hwf⟩
          | succ i =>
              simp only [List.getElem?_cons_succ] at ht
              obtain ⟨v, hvget, hty, hwf'⟩ := ih _htail ht
              exact ⟨v, by simp [hvget], hty, hwf'⟩

theorem FieldsWellFormed.get?_val {env : TypeEnv} {tys : List Ty} {vals : List Val}
    (h : FieldsWellFormed env tys vals) {i : Nat} {v : Val} (hv : vals[i]? = some v) :
    ∃ t, tys[i]? = some t ∧ valTy v = t ∧ Val.WellFormed env v := by
  induction vals generalizing tys i with
  | nil =>
      cases h with
      | nil => cases hv
  | cons v0 vs0 ih =>
      cases h with
      | cons hvhead hwfhead htail =>
          cases i with
          | zero =>
              simp only [List.getElem?_cons_zero, Option.some.injEq] at hv
              subst hv
              exact ⟨_, by simp, hvhead, hwfhead⟩
          | succ i =>
              simp only [List.getElem?_cons_succ] at hv
              obtain ⟨t, ht, hty, hwf⟩ := ih htail hv
              exact ⟨t, by simp [ht], hty, hwf⟩

theorem FieldsWellFormed.setAt_some {env : TypeEnv} {tys : List Ty} {vals : List Val}
    (h : FieldsWellFormed env tys vals) {i : Nat} {v : Val} {t : Ty}
    (ht : tys[i]? = some t) (hvty : valTy v = t) (hwf : Val.WellFormed env v)
    {vals' : List Val} (hset : setAt vals i v = some vals') :
    FieldsWellFormed env tys vals' := by
  induction vals generalizing tys i vals' with
  | nil =>
      cases h with
      | nil => simp at ht
  | cons v0 vs0 ih =>
      cases h with
      | cons hvhead hwfhead htail =>
          cases i with
          | zero =>
              simp only [List.getElem?_cons_zero, Option.some.injEq] at ht
              subst ht
              simp only [setAt, Option.some.injEq] at hset
              subst hset
              exact FieldsWellFormed.cons hvty hwf htail
          | succ i =>
              simp only [List.getElem?_cons_succ] at ht
              simp only [setAt] at hset
              cases hs : setAt vs0 i v with
              | none => simp [hs] at hset
              | some vs' =>
                  simp [hs] at hset
                  subst hset
                  exact FieldsWellFormed.cons hvhead hwfhead (ih htail ht hs)

theorem FieldsWellFormed.toTypedVals {env : TypeEnv} {tys : List Ty} {vals : List Val}
    (h : FieldsWellFormed env tys vals) : TypedVals env vals tys := by
  induction vals generalizing tys with
  | nil =>
      cases h with
      | nil => exact TypedVals.nil
  | cons v0 vs0 ih =>
      cases h with
      | cons hv hwf htail => exact TypedVals.cons hv hwf (ih htail)

theorem ElemsWellFormed.get? {env elemTy elems}
    (h : ElemsWellFormed env elemTy elems) {i : Nat} {v : Val}
    (hv : elems[i]? = some v) :
    valTy v = elemTy ∧ Val.WellFormed env v := by
  induction elems generalizing i with
  | nil => cases h; simp at hv
  | cons v0 vs0 ih =>
      cases h with
      | cons hvhead hwf htail =>
          cases i with
          | zero =>
              simp only [List.getElem?_cons_zero, Option.some.injEq] at hv
              subst hv
              exact ⟨hvhead, hwf⟩
          | succ i =>
              simp only [List.getElem?_cons_succ] at hv
              exact ih htail hv

theorem ElemsWellFormed.setAt_some {env elemTy elems}
    (h : ElemsWellFormed env elemTy elems) {i : Nat} {val : Val} {elems' : List Val}
    (hset : setAt elems i val = some elems')
    (hvty : valTy val = elemTy) (hwf : Val.WellFormed env val) :
    ElemsWellFormed env elemTy elems' := by
  induction elems generalizing i val elems' with
  | nil =>
      cases h with
      | nil => simp only [setAt] at hset
  | cons v0 vs0 ih =>
      cases h with
      | cons hvhead hwfhead htail =>
          cases i with
          | zero =>
              simp only [setAt, Option.some.injEq] at hset
              subst hset
              exact ElemsWellFormed.cons hvty hwf htail
          | succ i =>
              simp only [setAt] at hset
              cases hs : setAt vs0 i val with
              | none => simp [hs] at hset
              | some vs' =>
                  simp [hs] at hset
                  subst hset
                  exact ElemsWellFormed.cons hvhead hwfhead (ih htail hs hvty hwf)

/-! ## Path read/write well-formedness -/

theorem getPath_wellFormed {env : TypeEnv} :
    (steps : List Step) → {v w : Val} → Val.WellFormed env v →
    getPath v steps = some w → Val.WellFormed env w
  | [], v, w, _hwf, h => by
      simp [getPath] at h
      subst h
      assumption
  | .field i :: rest, v, w, hwf, h => by
      cases v with
      | struct id fields =>
          cases hwf with
          | struct hlook hfw =>
              simp only [getPath] at h
              cases hg : fields[i]? with
              | none => simp [hg] at h
              | some w0 =>
                  simp [hg] at h
                  obtain ⟨t, ht, hty, hwf0⟩ :=
                    FieldsWellFormed.get?_val hfw hg
                  exact getPath_wellFormed rest hwf0 h
      | _ => simp [getPath] at h
  | .index i :: rest, v, w, hwf, h => by
      cases v with
      | arr elem len elems =>
          cases hwf with
          | arr hlen hE =>
              simp only [getPath] at h
              cases hg : elems[i]? with
              | none => simp [hg] at h
              | some w0 =>
                  simp [hg] at h
                  obtain ⟨_, hwf0⟩ := ElemsWellFormed.get? hE hg
                  exact getPath_wellFormed rest hwf0 h
      | _ => simp [getPath] at h

theorem setPath_preserves {env : TypeEnv} :
    (steps : List Step) → {v old newV v' : Val} →
    Val.WellFormed env v →
    getPath v steps = some old →
    setPath v steps newV = some v' →
    valTy newV = valTy old →
    Val.WellFormed env newV →
    Val.WellFormed env v' ∧ valTy v' = valTy v
  | [], v, old, newV, v', _hwf, hget, hset, hty, hnewwf => by
      simp [getPath] at hget
      subst hget
      simp [setPath] at hset
      subst hset
      exact ⟨hnewwf, hty⟩
  | .field i :: rest, v, old, newV, v', hwf, hget, hset, hty, hnewwf => by
      cases v with
      | struct id fields =>
          cases hwf with
          | struct hlook hfw =>
              simp only [getPath] at hget
              cases hg : fields[i]? with
              | none => simp [hg] at hget
              | some old0 =>
                  simp only [hg] at hget
                  obtain ⟨t, ht, htyold0, hwf0⟩ :=
                    FieldsWellFormed.get?_val hfw hg
                  simp only [setPath, hg] at hset
                  cases hsp : setPath old0 rest newV with
                  | none =>
                      simp [hsp] at hset
                  | some w =>
                      simp [hsp] at hset
                      cases hs : setAt fields i w with
                      | none => simp [hs] at hset
                      | some fields' =>
                          simp only [hs, Option.some.injEq] at hset
                          subst hset
                          obtain ⟨hwfw, hwty⟩ :=
                            setPath_preserves rest hwf0 hget hsp hty hnewwf
                          have hwtyt : valTy w = t := by rw [hwty, htyold0]
                          refine ⟨?_, rfl⟩
                          exact Val.WellFormed.struct hlook
                            (FieldsWellFormed.setAt_some hfw ht hwtyt hwfw hs)
      | _ => simp [getPath] at hget
  | .index i :: rest, v, old, newV, v', hwf, hget, hset, hty, hnewwf => by
      cases v with
      | arr elem len elems =>
          cases hwf with
          | arr hlen hE =>
              simp only [getPath] at hget
              cases hg : elems[i]? with
              | none => simp [hg] at hget
              | some old0 =>
                  simp only [hg] at hget
                  obtain ⟨htyold0, hwf0⟩ := ElemsWellFormed.get? hE hg
                  simp only [setPath, hg] at hset
                  cases hsp : setPath old0 rest newV with
                  | none =>
                      simp [hsp] at hset
                  | some w =>
                      simp [hsp] at hset
                      cases hs : setAt elems i w with
                      | none => simp [hs] at hset
                      | some elems' =>
                          simp only [hs, Option.some.injEq] at hset
                          subst hset
                          obtain ⟨hwfw, hwty⟩ :=
                            setPath_preserves rest hwf0 hget hsp hty hnewwf
                          have hwtye : valTy w = elem := by rw [hwty, htyold0]
                          have hE' : ElemsWellFormed env elem elems' :=
                            ElemsWellFormed.setAt_some hE hs hwtye hwfw
                          have hlen' : elems'.length = len := by
                            rw [setAt_length hs, hlen]
                          exact ⟨Val.WellFormed.arr hlen' hE', rfl⟩
      | _ => simp [getPath] at hget


/-! ## Root update preservation -/

theorem setAt_get?_same {α : Type} {l l' : List α} {k : Nat} {v : α}
    (h : setAt l k v = some l') : l'[k]? = some v := by
  induction l generalizing k l' with
  | nil => simp [setAt] at h
  | cons x xs ih =>
      cases k with
      | zero =>
          simp only [setAt, Option.some.injEq] at h
          subst h; simp
      | succ k =>
          simp only [setAt] at h
          cases hs : setAt xs k v with
          | none => simp [hs] at h
          | some ys =>
              simp only [hs, Option.some.injEq] at h
              subst h; simp [ih hs]

theorem setAt_get?_ne {α : Type} {l l' : List α} {k j : Nat} {v : α}
    (h : setAt l k v = some l') (hne : j ≠ k) : l'[j]? = l[j]? := by
  induction l generalizing k j l' with
  | nil => simp [setAt] at h
  | cons x xs ih =>
      cases k with
      | zero =>
          cases j with
          | zero => exact absurd rfl hne
          | succ j =>
              simp only [setAt, Option.some.injEq] at h
              subst h; simp
      | succ k =>
          simp only [setAt] at h
          cases hs : setAt xs k v with
          | none => simp [hs] at h
          | some ys =>
              simp only [hs, Option.some.injEq] at h
              subst h
              cases j with
              | zero => simp
              | succ j =>
                  simp only [List.getElem?_cons_succ]
                  exact ih hs (by omega)

theorem heapWellFormed_setAt {env : TypeEnv} {heap heap' : List Cell} {i : Nat}
    {c' : Cell} (hh : HeapWellFormed env heap)
    (hset : setAt heap i c' = some heap')
    (hwf : c'.alive = true → Val.WellFormed env c'.value) :
    HeapWellFormed env heap' := by
  intro j c hget halive
  by_cases hji : j = i
  · subst hji
    rw [setAt_get?_same hset] at hget
    injection hget with hc
    subst hc
    exact hwf halive
  · have hold : heap[j]? = some c := by
      rw [setAt_get?_ne hset hji] at hget
      exact hget
    exact hh j c hold halive

theorem update_root_preserves {env : TypeEnv}
    {locals globals locals' globals' : List Val} {localTys globalTys : List Ty}
    {heap heap' : List Cell} {r : Root} {rootV rootV' old newV : Val}
    {steps : List Step}
    (hl : TypedVals env locals localTys)
    (hg : TypedVals env globals globalTys)
    (hroot : getRoot locals globals heap r = .ok rootV)
    (hget : getPath rootV steps = some old)
    (hsetPath : setPath rootV steps newV = some rootV')
    (hty : valTy newV = valTy old)
    (hnwf : Val.WellFormed env newV)
    (hh : HeapWellFormed env heap)
    (hrootSet : setRoot locals globals heap r rootV' =
      .ok (locals', globals', heap')) :
    TypedVals env locals' localTys ∧ TypedVals env globals' globalTys ∧
      HeapWellFormed env heap' := by
  cases r with
  | «local» i =>
      simp only [getRoot] at hroot
      cases hlget : locals[i]? with
      | none => simp [hlget] at hroot
      | some v =>
          simp only [hlget, OpResult.ok.injEq] at hroot
          subst hroot
          obtain ⟨t, ht, htyroot, hwfroot⟩ := TypedVals.get?_ty hl hlget
          have hprev := setPath_preserves steps hwfroot hget hsetPath hty hnwf
          simp only [setRoot] at hrootSet
          cases hset : setAt locals i rootV' with
          | none => simp [hset] at hrootSet
          | some l' =>
              simp only [hset, OpResult.ok.injEq, Prod.mk.injEq] at hrootSet
              obtain ⟨hl', hg', hh'⟩ := hrootSet
              subst hl'
              subst hg'
              subst hh'
              have htyv : valTy rootV' = t := by rw [hprev.2, htyroot]
              obtain ⟨l'', hset2, htyped⟩ :=
                TypedVals.setAt_some hl ht htyv hprev.1
              rw [hset] at hset2
              injection hset2 with heq
              subst heq
              exact ⟨htyped, hg, hh⟩
  | global i =>
      simp only [getRoot] at hroot
      cases hgget : globals[i]? with
      | none => simp [hgget] at hroot
      | some v =>
          simp only [hgget, OpResult.ok.injEq] at hroot
          subst hroot
          obtain ⟨t, ht, htyroot, hwfroot⟩ := TypedVals.get?_ty hg hgget
          have hprev := setPath_preserves steps hwfroot hget hsetPath hty hnwf
          simp only [setRoot] at hrootSet
          cases hset : setAt globals i rootV' with
          | none => simp [hset] at hrootSet
          | some g' =>
              simp only [hset, OpResult.ok.injEq, Prod.mk.injEq] at hrootSet
              obtain ⟨hl', hg', hh'⟩ := hrootSet
              subst hl'
              subst hg'
              subst hh'
              have htyv : valTy rootV' = t := by rw [hprev.2, htyroot]
              obtain ⟨g'', hset2, htyped⟩ :=
                TypedVals.setAt_some hg ht htyv hprev.1
              rw [hset] at hset2
              injection hset2 with heq
              subst heq
              exact ⟨hl, htyped, hh⟩
  | cell i =>
      cases hc : heap[i]? with
      | none => simp [setRoot, hc] at hrootSet
      | some c =>
          rcases c with ⟨cval, calive⟩
          cases calive with
          | false => simp [setRoot, hc] at hrootSet
          | true =>
              cases hset : setAt heap i { value := rootV', alive := true } with
              | none => simp [setRoot, hc, hset] at hrootSet
              | some h' =>
                  simp [setRoot, hc, hset] at hrootSet
                  obtain ⟨hl', hg', hh'⟩ := hrootSet
                  subst hl'
                  subst hg'
                  subst hh'
                  have hrootwf : Val.WellFormed env rootV := by
                    simp [getRoot, hc] at hroot
                    subst hroot
                    exact hh i { value := cval, alive := true } hc rfl
                  have hprev := setPath_preserves steps hrootwf hget hsetPath hty hnwf
                  refine ⟨hl, hg, ?_⟩
                  exact heapWellFormed_setAt hh hset (fun _ => hprev.1)

theorem writePtr_preserves {env : TypeEnv}
    {locals globals locals' globals' : List Val} {localTys globalTys : List Ty}
    {heap heap' : List Cell} {p : Ptr} {old newV : Val}
    (hl : TypedVals env locals localTys)
    (hg : TypedVals env globals globalTys)
    (hread : readPtr locals globals heap p = .ok old)
    (hh : HeapWellFormed env heap)
    (hwrite : writePtr locals globals heap p newV =
      .ok (locals', globals', heap'))
    (hty : valTy newV = valTy old)
    (hnwf : Val.WellFormed env newV) :
    TypedVals env locals' localTys ∧ TypedVals env globals' globalTys ∧
      HeapWellFormed env heap' := by
  unfold readPtr at hread
  unfold writePtr at hwrite
  cases hroot : p.root with
  | none =>
      simp [hroot] at hread
  | some r =>
      simp only [hroot] at hread hwrite
      split at hread
      · cases hread
      rename_i hoffne
      split at hwrite
      · cases hwrite
      rename_i hoffne2
      cases hrootGet : getRoot locals globals heap r with
      | trap why => simp [hrootGet] at hread hwrite
      | ok rootV =>
          simp only [hrootGet] at hread hwrite
          cases hpath : getPath rootV p.steps with
          | none => simp [hpath] at hread
          | some old0 =>
              simp only [hpath, OpResult.ok.injEq] at hread
              subst hread
              cases hsetp : setPath rootV p.steps newV with
              | none => simp [hsetp] at hwrite
              | some rootV' =>
                  simp only [hsetp] at hwrite
                  cases hsetr : setRoot locals globals heap r rootV' with
                  | trap why => simp [hsetr] at hwrite
                  | ok triple =>
                      rcases triple with ⟨l', g', h'⟩
                      simp only [hsetr, OpResult.ok.injEq, Prod.mk.injEq] at hwrite
                      obtain ⟨rfl, rfl, rfl⟩ := hwrite
                      exact update_root_preserves hl hg hrootGet hpath hsetp hty
                        hnwf hh hsetr

/-! ## Operation typing specs -/

theorem unaryResult_spec (env : TypeEnv) {op : UnOp} {ty rty : Ty}
    (hres : unaryResult op ty = some rty)
    {v w : Val} (hvty : valTy v = ty) (hwf : Val.WellFormed env v)
    (heval : evalUnary op v = some w) :
    valTy w = rty ∧ Val.WellFormed env w := by
  cases op with
  | neg =>
      cases ty <;> simp [unaryResult] at hres
      · subst hres
        cases v with
        | i32 a => simp [valTy, evalUnary] at heval; subst heval; exact ⟨rfl, Val.WellFormed.i32 _⟩
        | _ => simp [valTy] at hvty
      · subst hres
        cases v with
        | i64 a => simp [valTy, evalUnary] at heval; subst heval; exact ⟨rfl, Val.WellFormed.i64 _⟩
        | ptr _ => simp [evalUnary] at heval
        | view _ => simp [evalUnary] at heval
        | _ => simp [valTy] at hvty
  | not =>
      cases ty <;> simp [unaryResult] at hres
      subst hres
      cases v with
      | bool b => simp [valTy, evalUnary] at heval; subst heval; exact ⟨rfl, Val.WellFormed.bool _⟩
      | _ => simp [valTy] at hvty
  | bitnot =>
      cases ty <;> simp [unaryResult] at hres
      · subst hres
        cases v with
        | i32 a => simp [valTy, evalUnary] at heval; subst heval; exact ⟨rfl, Val.WellFormed.i32 _⟩
        | _ => simp [valTy] at hvty
      · subst hres
        cases v with
        | i64 a => simp [valTy, evalUnary] at heval; subst heval; exact ⟨rfl, Val.WellFormed.i64 _⟩
        | ptr _ => simp [evalUnary] at heval
        | view _ => simp [evalUnary] at heval
        | _ => simp [valTy] at hvty
      · subst hres
        cases v with
        | u32 a => simp [valTy, evalUnary] at heval; subst heval; exact ⟨rfl, Val.WellFormed.u32 _⟩
        | _ => simp [valTy] at hvty
      · subst hres
        cases v with
        | u64 a => simp [valTy, evalUnary] at heval; subst heval; exact ⟨rfl, Val.WellFormed.u64 _⟩
        | _ => simp [valTy] at hvty

theorem binaryResult_spec (env : TypeEnv) {op : BinOp} {ty rty : Ty}
    (hres : binaryResult op ty = some rty)
    {v1 v2 w : Val} (hv1 : valTy v1 = ty) (hv2 : valTy v2 = ty)
    (hwf1 : Val.WellFormed env v1) (hwf2 : Val.WellFormed env v2)
    (heval : evalBinary op v1 v2 = some w) :
    valTy w = rty ∧ Val.WellFormed env w := by
  cases ty with
  | i32 =>
      have hr : rty = .i32 := by simp [binaryResult] at hres; exact hres.symm
      subst hr
      cases v1 <;> simp [valTy] at hv1
      case i32 a =>
          cases v2 <;> simp [valTy] at hv2
          case i32 b =>
              simp [evalBinary] at heval; subst heval
              exact ⟨rfl, Val.WellFormed.i32 _⟩
  | i64 =>
      have hr : rty = .i64 := by simp [binaryResult] at hres; exact hres.symm
      subst hr
      cases v1 <;> simp [valTy] at hv1
      case i64 a =>
          cases v2 <;> simp [valTy] at hv2
          case i64 b =>
              simp [evalBinary] at heval; subst heval
              exact ⟨rfl, Val.WellFormed.i64 _⟩
          case ptr p =>
              cases op <;> simp [evalBinary] at heval
              · subst heval; exact ⟨rfl, Val.WellFormed.ptr _⟩
          case view v => cases op <;> simp [evalBinary] at heval
      case ptr p =>
          cases v2 <;> simp [valTy] at hv2
          case i64 b =>
              cases op <;> simp [evalBinary] at heval
              · subst heval; exact ⟨rfl, Val.WellFormed.ptr _⟩
              · subst heval; exact ⟨rfl, Val.WellFormed.ptr _⟩
          case ptr q => cases op <;> simp [evalBinary] at heval
          case view v => cases op <;> simp [evalBinary] at heval
      case view v =>
          cases v2 <;> simp [valTy] at hv2
          all_goals cases op <;> simp [evalBinary] at heval
  | u32 =>
      have hr : rty = .u32 := by simp [binaryResult] at hres; exact hres.symm
      subst hr
      cases v1 <;> simp [valTy] at hv1
      case u32 a =>
          cases v2 <;> simp [valTy] at hv2
          case u32 b =>
              simp [evalBinary] at heval; subst heval
              exact ⟨rfl, Val.WellFormed.u32 _⟩
  | u64 =>
      have hr : rty = .u64 := by simp [binaryResult] at hres; exact hres.symm
      subst hr
      cases v1 <;> simp [valTy] at hv1
      case u64 a =>
          cases v2 <;> simp [valTy] at hv2
          case u64 b =>
              simp [evalBinary] at heval; subst heval
              exact ⟨rfl, Val.WellFormed.u64 _⟩
  | bool => simp [binaryResult] at hres
  | struct id => simp [binaryResult] at hres
  | array elem len => simp [binaryResult] at hres

theorem cmpResult_spec (env : TypeEnv) {op : CmpOp} {ty rty : Ty}
    (hres : cmpResult op ty = some rty)
    {v1 v2 w : Val} (hv1 : valTy v1 = ty) (hv2 : valTy v2 = ty)
    (heval : evalCmp op v1 v2 = some w) :
    valTy w = rty ∧ Val.WellFormed env w := by
  have hr : rty = .bool := by
    cases op <;> cases ty <;> simp [cmpResult] at hres
    all_goals exact hres.symm
  subst hr
  cases op with
  | eq =>
      unfold evalCmp at heval
      cases hq : valEq? v1 v2 with
      | none => simp [hq] at heval
      | some b => simp [hq] at heval; subst heval; exact ⟨rfl, Val.WellFormed.bool _⟩
  | ne =>
      unfold evalCmp at heval
      cases hq : valEq? v1 v2 with
      | none => simp [hq] at heval
      | some b => simp [hq] at heval; subst heval; exact ⟨rfl, Val.WellFormed.bool _⟩
  | lt =>
      unfold evalCmp at heval
      cases hq : valLt? v1 v2 with
      | none => simp [hq] at heval
      | some b => simp [hq] at heval; subst heval; exact ⟨rfl, Val.WellFormed.bool _⟩
  | le =>
      unfold evalCmp at heval
      cases hq : valLt? v2 v1 with
      | none => simp [hq] at heval
      | some b => simp [hq] at heval; subst heval; exact ⟨rfl, Val.WellFormed.bool _⟩
  | gt =>
      unfold evalCmp at heval
      cases hq : valLt? v2 v1 with
      | none => simp [hq] at heval
      | some b => simp [hq] at heval; subst heval; exact ⟨rfl, Val.WellFormed.bool _⟩
  | ge =>
      unfold evalCmp at heval
      cases hq : valLt? v1 v2 with
      | none => simp [hq] at heval
      | some b => simp [hq] at heval; subst heval; exact ⟨rfl, Val.WellFormed.bool _⟩

theorem evalCast_ok_spec (env : TypeEnv) {fromTy toTy : Ty} {checked : Bool} {v w : Val}
    (h : evalCast fromTy toTy checked v = .ok w) :
    valTy w = toTy ∧ Val.WellFormed env w := by
  unfold evalCast at h
  cases hv : valAsInt v with
  | none => simp [hv] at h
  | some n =>
      simp only [hv] at h
      split at h
      · cases h
      rename_i hnot
      cases he : encodeInt toTy n with
      | none => simp [he] at h
      | some w' =>
          simp only [he, OpResult.ok.injEq] at h
          subst h
          unfold encodeInt at he
          cases toTy <;> simp [encodeInt] at he
          all_goals
            subst he
            exact ⟨rfl, by constructor⟩

theorem zeroVal_spec (env : TypeEnv) {ty : Ty} {w : Val} (h : zeroVal ty = some w) :
    valTy w = ty ∧ Val.WellFormed env w := by
  cases ty <;> simp [zeroVal] at h
  all_goals
    subst h
    exact ⟨rfl, by constructor⟩

theorem getElem?_append_singleton {α : Type} {l : List α} {x y : α} {i : Nat}
    (h : (l ++ [x])[i]? = some y) :
    (i < l.length ∧ l[i]? = some y) ∨ (i = l.length ∧ y = x) := by
  by_cases hlt : i < l.length
  · left
    refine ⟨hlt, ?_⟩
    rwa [List.getElem?_append hlt] at h
  · right
    have hge : l.length ≤ i := Nat.le_of_not_lt hlt
    rw [List.getElem?_append_right hge] at h
    by_cases hsub : i - l.length = 0
    · simp [hsub] at h
      exact ⟨by omega, h.symm⟩
    · have hpos : 0 < i - l.length := Nat.pos_of_ne_zero hsub
      have hnone : ([x] : List α)[i - l.length]? = none := by
        apply List.getElem?_eq_none
        simp
        omega
      rw [hnone] at h
      cases h

theorem heapWellFormed_append {env : TypeEnv} {heap : List Cell} {v : Val}
    (hh : HeapWellFormed env heap) (hwf : Val.WellFormed env v) :
    HeapWellFormed env (heap ++ [{ value := v, alive := true }]) := by
  intro i c hget halive
  rcases getElem?_append_singleton hget with ⟨_, hold⟩ | ⟨_, rfl⟩
  · exact hh i c hold halive
  · exact hwf

theorem readPtr_wellFormed {env : TypeEnv} {localTys globalTys : List Ty}
    {locals globals : List Val} {heap : List Cell} {p : Ptr} {w : Val}
    (hl : TypedVals env locals localTys)
    (hg : TypedVals env globals globalTys)
    (hh : HeapWellFormed env heap)
    (hread : readPtr locals globals heap p = .ok w) :
    Val.WellFormed env w := by
  unfold readPtr at hread
  cases hroot : p.root with
  | none => simp [hroot] at hread
  | some r =>
      simp only [hroot] at hread
      split at hread
      · cases hread
      rename_i hoffne
      cases hget : getRoot locals globals heap r with
      | trap why => simp [hget] at hread
      | ok rootV =>
          simp only [hget] at hread
          cases hpath : getPath rootV p.steps with
          | none => simp [hpath] at hread
          | some w0 =>
              simp only [hpath, OpResult.ok.injEq] at hread
              subst hread
              have hrootwf : Val.WellFormed env rootV := by
                cases r with
                | «local» i =>
                    simp only [getRoot] at hget
                    cases hg : locals[i]? with
                    | none => simp [hg] at hget
                    | some v =>
                        simp only [hg, OpResult.ok.injEq] at hget
                        subst hget
                        obtain ⟨t, _, _, hwf⟩ := TypedVals.get?_ty hl hg
                        exact hwf
                | global i =>
                    simp only [getRoot] at hget
                    cases hgg : globals[i]? with
                    | none => simp [hgg] at hget
                    | some v =>
                        simp only [hgg, OpResult.ok.injEq] at hget
                        subst hget
                        obtain ⟨t, _, _, hwf⟩ := TypedVals.get?_ty hg hgg
                        exact hwf
                | cell i =>
                    simp only [getRoot] at hget
                    cases hc : heap[i]? with
                    | none => simp [hc] at hget
                    | some c =>
                        rcases c with ⟨cval, calive⟩
                        simp only [hc] at hget
                        cases calive with
                        | false => simp at hget
                        | true =>
                            simp at hget
                            subst hget
                            exact hh i { value := cval, alive := true } hc rfl
              exact getPath_wellFormed p.steps hrootwf hpath

/-- Typed running-state constructor. -/
def State.wellTyped_running {P : Program} {pc : Nat}
    {stack locals globals : List Val} {heap : List Cell} {s : List Ty}
    (hpc : pc < P.code.size)
    (hst : P.stackTypes[pc]? = some s)
    (hs : TypedVals P.env stack s)
    (hl : TypedVals P.env locals P.localTys)
    (hg : TypedVals P.env globals P.globalTys)
    (hh : HeapWellFormed P.env heap) :
    State.WellTyped P (.running pc stack locals globals heap) :=
  ⟨hpc, ⟨s, hst, hs⟩, hl, hg, hh⟩

theorem instr_safe {P : Program} {pc : Nat} {instr : Instr} {s : List Ty}
    {stack locals globals : List Val} {heap : List Cell}
    (hP : P.WellTyped)
    (ht : InstrTyped P pc instr s)
    (hs : TypedVals P.env stack s)
    (hl : TypedVals P.env locals P.localTys)
    (hg : TypedVals P.env globals P.globalTys)
    (hh : HeapWellFormed P.env heap) :
    (∃ st', stepInstr P pc instr stack locals globals heap = some st') ∧
    (∀ st', stepInstr P pc instr stack locals globals heap = some st' →
      State.WellTyped P st') := by
  rcases hP with ⟨_, hcode⟩
  cases instr with
  | nop =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc .nop stack locals globals heap =
          some (.running (pc + 1) stack locals globals heap) := rfl
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hs hl hg hh
  | label id =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.label id) stack locals globals heap =
          some (.running (pc + 1) stack locals globals heap) := rfl
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hs hl hg hh
  | pushBool b =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushBool b) stack locals globals heap =
          some (.running (pc + 1) (.bool b :: stack) locals globals heap) := rfl
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.bool b) hs) hl hg hh
  | pushI32 v =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushI32 v) stack locals globals heap =
          some (.running (pc + 1) (.i32 v :: stack) locals globals heap) := rfl
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.i32 v) hs) hl hg hh
  | pushI64 v =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushI64 v) stack locals globals heap =
          some (.running (pc + 1) (.i64 v :: stack) locals globals heap) := rfl
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.i64 v) hs) hl hg hh
  | pushU32 v =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushU32 v) stack locals globals heap =
          some (.running (pc + 1) (.u32 v :: stack) locals globals heap) := rfl
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.u32 v) hs) hl hg hh
  | pushU64 v =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushU64 v) stack locals globals heap =
          some (.running (pc + 1) (.u64 v :: stack) locals globals heap) := rfl
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.u64 v) hs) hl hg hh
  | loadLocal idx ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hidx, hpc, hsty⟩ := ht
      obtain ⟨v, hvget, hvty, hvwf⟩ := TypedVals.get?_val hl hidx
      have hstep : stepInstr P pc (.loadLocal idx ty) stack locals globals heap =
          some (.running (pc + 1) (v :: stack) locals globals heap) := by
        simp [stepInstr, hvget]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hvty hvwf hs) hl hg hh
  | storeLocal idx ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hidx, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨locals', hset, hl'⟩ := TypedVals.setAt_some hl hidx hvty hvwf
      have hstep : stepInstr P pc (.storeLocal idx ty) stack locals globals heap =
          some (.running (pc + 1) rest locals' globals heap) := by
        simp [stepInstr, hstackEq, hset]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hrest hl' hg hh
  | loadGlobal idx ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hidx, hpc, hsty⟩ := ht
      obtain ⟨v, hvget, hvty, hvwf⟩ := TypedVals.get?_val hg hidx
      have hstep : stepInstr P pc (.loadGlobal idx ty) stack locals globals heap =
          some (.running (pc + 1) (v :: stack) locals globals heap) := by
        simp [stepInstr, hvget]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hvty hvwf hs) hl hg hh
  | storeGlobal idx ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hidx, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨globals', hset, hg'⟩ := TypedVals.setAt_some hg hidx hvty hvwf
      have hstep : stepInstr P pc (.storeGlobal idx ty) stack locals globals heap =
          some (.running (pc + 1) rest locals globals' heap) := by
        simp [stepInstr, hstackEq, hset]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hrest hl hg' hh
  | unary op ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, rty, hsEq, hres, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases heval : evalUnary op v with
      | none =>
          have hstep : stepInstr P pc (.unary op ty) stack locals globals heap =
              some (.trapped .invalidOperation) := by
            simp [stepInstr, hstackEq, heval]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
      | some w =>
          obtain ⟨hwty, hwwf⟩ :=
            unaryResult_spec P.env hres hvty hvwf heval
          have hstep : stepInstr P pc (.unary op ty) stack locals globals heap =
              some (.running (pc + 1) (w :: rest) locals globals heap) := by
            simp [stepInstr, hstackEq, heval]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl hg hh
  | binary op ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, rty, hsEq, hres, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v2, rest1, hstackEq, hv2ty, hwf2, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨v1, rest, hrestEq, hv1ty, hwf1, hrest⟩ :=
        TypedVals.cons_inv hrest1
      have hstackEq2 : stack = v2 :: v1 :: rest := by rw [hstackEq, hrestEq]
      cases heval : evalBinary op v1 v2 with
      | none =>
          have hstep : stepInstr P pc (.binary op ty) stack locals globals heap =
              some (.trapped .invalidOperation) := by
            simp [stepInstr, hstackEq2, heval]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
      | some w =>
          obtain ⟨hwty, hwwf⟩ := binaryResult_spec P.env hres hv1ty hv2ty hwf1 hwf2 heval
          have hstep : stepInstr P pc (.binary op ty) stack locals globals heap =
              some (.running (pc + 1) (w :: rest) locals globals heap) := by
            simp [stepInstr, hstackEq2, heval]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl hg hh
  | cmp op ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, rty, hsEq, hres, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v2, rest1, hstackEq, hv2ty, hwf2, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨v1, rest, hrestEq, hv1ty, hwf1, hrest⟩ :=
        TypedVals.cons_inv hrest1
      have hstackEq2 : stack = v2 :: v1 :: rest := by rw [hstackEq, hrestEq]
      cases heval : evalCmp op v1 v2 with
      | none =>
          have hstep : stepInstr P pc (.cmp op ty) stack locals globals heap =
              some (.trapped .invalidOperation) := by
            simp [stepInstr, hstackEq2, heval]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
      | some w =>
          obtain ⟨hwty, hwwf⟩ := cmpResult_spec P.env hres hv1ty hv2ty heval
          have hstep : stepInstr P pc (.cmp op ty) stack locals globals heap =
              some (.running (pc + 1) (w :: rest) locals globals heap) := by
            simp [stepInstr, hstackEq2, heval]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl hg hh
  | cast fromTy toTy checked =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, _hint1, _hint2, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, _hvty, _hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases heval : evalCast fromTy toTy checked v with
      | ok w =>
          obtain ⟨hwty, hwwf⟩ := evalCast_ok_spec P.env heval
          have hstep : stepInstr P pc (.cast fromTy toTy checked) stack locals
              globals heap = some (.running (pc + 1) (w :: rest) locals globals heap) := by
            simp [stepInstr, hstackEq, heval]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl hg hh
      | trap r =>
          have hstep : stepInstr P pc (.cast fromTy toTy checked) stack locals
              globals heap = some (.trapped r) := by
            simp [stepInstr, hstackEq, heval]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | dup =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨ty, tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      have hstep : stepInstr P pc .dup stack locals globals heap =
          some (.running (pc + 1) (v :: v :: rest) locals globals heap) := by
        simp [stepInstr, hstackEq]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hvty hvwf (TypedVals.cons hvty hvwf hrest)) hl hg hh
  | pop =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨ty, tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      have hstep : stepInstr P pc .pop stack locals globals heap =
          some (.running (pc + 1) rest locals globals heap) := by
        simp [stepInstr, hstackEq]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hrest hl hg hh
  | jmp target =>
      simp only [InstrTyped, NextAt] at ht
      unfold TargetAt at ht
      obtain ⟨htgt, hsty⟩ := ht
      have hstep : stepInstr P pc (.jmp target) stack locals globals heap =
          some (.running target stack locals globals heap) := rfl
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running htgt hsty hs hl hg hh
  | jz target =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, htgt, hnext⟩ := ht
      unfold TargetAt at htgt
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases v with
      | bool b =>
          have hstep : stepInstr P pc (.jz target) stack locals globals heap =
              some (.running (if b then pc + 1 else target) rest locals globals heap) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          cases b with
          | true => exact State.wellTyped_running hnext.1 hnext.2 hrest hl hg hh
          | false => exact State.wellTyped_running htgt.1 htgt.2 hrest hl hg hh
      | _ => simp [valTy] at hvty
  | jnz target =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, htgt, hnext⟩ := ht
      unfold TargetAt at htgt
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases v with
      | bool b =>
          have hstep : stepInstr P pc (.jnz target) stack locals globals heap =
              some (.running (if b then target else pc + 1) rest locals globals heap) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          cases b with
          | true => exact State.wellTyped_running htgt.1 htgt.2 hrest hl hg hh
          | false => exact State.wellTyped_running hnext.1 hnext.2 hrest hl hg hh
      | _ => simp [valTy] at hvty

  | structNew id =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, fts, hlook, hsEq, hpc, hsty⟩ := ht
      subst s
      have hlen : fts.length ≤ stack.length := by
        rw [TypedVals.length hs]
        simp [List.length_append]
        omega
      obtain ⟨fields, rest, hpop⟩ := popN_total fts.length stack hlen
      obtain ⟨argsLen, stackEq⟩ := popN_spec hpop
      have hparts : TypedVals P.env fields fts ∧ TypedVals P.env rest tail :=
        TypedVals.append_inv (by rwa [← stackEq]) argsLen
      have hfw : FieldsWellFormed P.env fts fields :=
        TypedVals.fieldsWellFormed hparts.1
      have hstep : stepInstr P pc (.structNew id) stack locals globals heap =
          some (.running (pc + 1) (.struct id fields :: rest) locals globals heap) := by
        simp [stepInstr, hlook, hpop]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.struct hlook hfw) hparts.2) hl hg hh
  | structGet id fieldIdx =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, fts, fieldTy, hlook, hfield, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases v with
      | struct vid fields =>
          simp only [valTy] at hvty
          cases hvty
          cases hvwf with
          | struct hlook0 hfw =>
              rw [hlook] at hlook0
              cases hlook0
              obtain ⟨w, hwget, hwty, hwwf⟩ := FieldsWellFormed.get?_ty hfw hfield
              have hstep : stepInstr P pc (.structGet id fieldIdx) stack
                  locals globals heap =
                  some (.running (pc + 1) (w :: rest) locals globals heap) := by
                simp [stepInstr, hstackEq, hwget]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst
              rw [hstep] at hst
              cases hst
              exact State.wellTyped_running hpc hsty
                (TypedVals.cons hwty hwwf hrest) hl hg hh
      | _ => simp [valTy] at hvty
  | structSet id fieldIdx =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, fts, fieldTy, hlook, hfield, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨newVal, rest1, hstackEq, hnewty, hnewwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨v, rest, hrestEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hrest1
      have hstackEq2 : stack = newVal :: v :: rest := by rw [hstackEq, hrestEq]
      cases v with
      | struct vid fields =>
          simp only [valTy] at hvty
          cases hvty
          cases hvwf with
          | struct hlook0 hfw =>
              rw [hlook] at hlook0
              cases hlook0
              obtain ⟨old, holdget, holdty, _⟩ := FieldsWellFormed.get?_ty hfw hfield
              have hlen : fieldIdx < fields.length := getElem?_some_lt holdget
              obtain ⟨fields', hset⟩ := setAt_exists fields (v := newVal) hlen
              have htyEq : valTy newVal = valTy old := by
                rw [hnewty, holdty]
              have hstep : stepInstr P pc (.structSet id fieldIdx) stack
                  locals globals heap =
                  some (.running (pc + 1) (.struct id fields' :: rest)
                    locals globals heap) := by
                simp [stepInstr, hstackEq2, holdget, htyEq, hset]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst
              rw [hstep] at hst
              cases hst
              have hfw' : FieldsWellFormed P.env fts fields' :=
                FieldsWellFormed.setAt_some hfw hfield hnewty hnewwf hset
              exact State.wellTyped_running hpc hsty
                (TypedVals.cons rfl (Val.WellFormed.struct hlook hfw') hrest) hl hg hh
      | _ => simp [valTy] at hvty
  | arrayNew elemTy len =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      have hlen : len ≤ stack.length := by
        rw [TypedVals.length hs]
        simp [List.length_append, List.length_replicate]
        omega
      obtain ⟨elems, rest, hpop⟩ := popN_total len stack hlen
      obtain ⟨argsLen, stackEq⟩ := popN_spec hpop
      have argsLen' : elems.length = (List.replicate len elemTy).length := by
        rw [argsLen, List.length_replicate]
      have hparts : TypedVals P.env elems (List.replicate len elemTy) ∧
          TypedVals P.env rest tail :=
        TypedVals.append_inv (by rwa [← stackEq]) argsLen'
      have hE : ElemsWellFormed P.env elemTy elems :=
        TypedVals.elemsWellFormed_of_all hparts.1
          (fun x hx => mem_replicate_eq hx)
      have hlen' : elems.length = len := argsLen
      have hstep : stepInstr P pc (.arrayNew elemTy len) stack
          locals globals heap =
          some (.running (pc + 1) (.arr elemTy len elems :: rest)
            locals globals heap) := by
        simp [stepInstr, hpop]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.arr hlen' hE) hparts.2) hl hg hh
  | arrayGet elemTy idxTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, len', hsEq, hidxint, hpc, hsty⟩ := ht
      subst s
      obtain ⟨idx, rest1, hstackEq, hidxty, hidxwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨arr, rest, hrestEq, harrty, harrwf, hrest⟩ :=
        TypedVals.cons_inv hrest1
      have hstackEq2 : stack = idx :: arr :: rest := by rw [hstackEq, hrestEq]
      cases arr with
      | arr e len elems =>
          simp only [valTy] at harrty
          cases harrty
          cases harrwf with
          | arr hlen hE =>
              cases hidx : valAsInt idx with
              | none =>
                  have hstep : stepInstr P pc (.arrayGet elemTy idxTy) stack
                      locals globals heap =
                      some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq2, hidx]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst
                  rw [hstep] at hst
                  cases hst
                  exact trivial
              | some n =>
                  cases hcond : (decide (0 ≤ n) && decide (n.toNat < elems.length)) with
                  | true =>
                      have hb : 0 ≤ n ∧ n.toNat < elems.length := by
                        simpa using hcond
                      have hlt : n.toNat < elems.length := hb.2
                      have hget : elems[n.toNat]? = some elems[n.toNat] :=
                        List.getElem?_eq_getElem hlt
                      have hstep : stepInstr P pc (.arrayGet elemTy idxTy) stack
                          locals globals heap =
                          some (.running (pc + 1) (elems[n.toNat] :: rest)
                            locals globals heap) := by
                        simp [stepInstr, hstackEq2, hidx, hcond, hget]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst
                      rw [hstep] at hst
                      cases hst
                      have hwtye := (ElemsWellFormed.get? hE hget).1
                      have hwwf := (ElemsWellFormed.get? hE hget).2
                      exact State.wellTyped_running hpc hsty
                        (TypedVals.cons hwtye hwwf hrest) hl hg hh
                  | false =>
                      have hstep : stepInstr P pc (.arrayGet elemTy idxTy) stack
                          locals globals heap =
                          some (.trapped .bounds) := by
                        simp [stepInstr, hstackEq2, hidx, hcond]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst
                      rw [hstep] at hst
                      cases hst
                      exact trivial
      | _ => simp [valTy] at harrty
  | arraySet elemTy idxTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, len', hsEq, hidxint, hpc, hsty⟩ := ht
      subst s
      obtain ⟨val, rest1, hstackEq, hvalty, hvalwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨idx, rest2, hrestEq1, hidxty, hidxwf, hrest2⟩ :=
        TypedVals.cons_inv hrest1
      obtain ⟨arr, rest, hrestEq2, harrty, harrwf, hrest⟩ :=
        TypedVals.cons_inv hrest2
      have hstackEq3 : stack = val :: idx :: arr :: rest := by
        rw [hstackEq, hrestEq1, hrestEq2]
      cases arr with
      | arr e len elems =>
          simp only [valTy] at harrty
          cases harrty
          cases harrwf with
          | arr hlen hE =>
              cases hvalIdx : valAsInt idx with
              | none =>
                  have hstep : stepInstr P pc (.arraySet elemTy idxTy) stack
                      locals globals heap =
                      some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq3, hvalIdx]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst
                  rw [hstep] at hst
                  cases hst
                  exact trivial
              | some n =>
                  cases hcond : (decide (0 ≤ n) && decide (n.toNat < elems.length)) with
                  | true =>
                      have hb : 0 ≤ n ∧ n.toNat < elems.length := by
                        simpa using hcond
                      have hlt : n.toNat < elems.length := hb.2
                      obtain ⟨elems', hset⟩ := setAt_exists elems (v := val) hlt
                      have hstep : stepInstr P pc (.arraySet elemTy idxTy) stack
                          locals globals heap =
                          some (.running (pc + 1)
                            (.arr elemTy len' elems' :: rest) locals globals heap) := by
                        simp [stepInstr, hstackEq3, hvalty, hvalIdx, hcond, hset]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst
                      rw [hstep] at hst
                      cases hst
                      have hE' : ElemsWellFormed P.env elemTy elems' :=
                        ElemsWellFormed.setAt_some hE hset hvalty hvalwf
                      have hlen' : elems'.length = len' := by
                        rw [setAt_length hset, hlen]
                      exact State.wellTyped_running hpc hsty
                        (TypedVals.cons rfl (Val.WellFormed.arr hlen' hE') hrest) hl hg hh
                  | false =>
                      have hstep : stepInstr P pc (.arraySet elemTy idxTy) stack
                          locals globals heap =
                          some (.trapped .bounds) := by
                        simp [stepInstr, hstackEq3, hvalty, hvalIdx, hcond]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst
                      rw [hstep] at hst
                      cases hst
                      exact trivial
      | _ => simp [valTy] at harrty
  | laddrLocal idx =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hidx, hpc, hsty⟩ := ht
      have hlen := TypedVals.length hl
      have hidx' : idx < locals.length := by omega
      have hstep : stepInstr P pc (.laddrLocal idx) stack locals globals heap =
          some (.running (pc + 1)
            (.ptr { root := some (.local idx), steps := [], offset := 0 } :: stack)
            locals globals heap) := by
        simp [stepInstr, hidx']
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.ptr _) hs) hl hg hh
  | laddrGlobal idx =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hidx, hpc, hsty⟩ := ht
      have hlen := TypedVals.length hg
      have hidx' : idx < globals.length := by omega
      have hstep : stepInstr P pc (.laddrGlobal idx) stack locals globals heap =
          some (.running (pc + 1)
            (.ptr { root := some (.global idx), steps := [], offset := 0 } :: stack)
            locals globals heap) := by
        simp [stepInstr, hidx']
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.ptr _) hs) hl hg hh
  | lfieldAddr id fieldIdx =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨fts, hlook, hbound, tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases v with
      | ptr p =>
          cases hoff : (p.offset != 0) with
          | true =>
              have hstep : stepInstr P pc (.lfieldAddr id fieldIdx) stack
                  locals globals heap = some (.trapped .bounds) := by
                simp [stepInstr, hstackEq, hoff]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst
              rw [hstep] at hst; cases hst; exact trivial
          | false =>
              cases hread : readPtr locals globals heap p with
              | trap r =>
                  have hstep : stepInstr P pc (.lfieldAddr id fieldIdx) stack
                      locals globals heap = some (.trapped r) := by
                    simp [stepInstr, hstackEq, hoff, hread]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst
                  rw [hstep] at hst; cases hst; exact trivial
              | ok cur =>
                  cases cur with
                  | struct vid fields =>
                      cases heq : (vid != id) with
                      | true =>
                          have hstep : stepInstr P pc (.lfieldAddr id fieldIdx) stack
                              locals globals heap = some (.trapped .invalidField) := by
                            simp [stepInstr, hstackEq, hoff, hread, heq]
                          refine ⟨⟨_, hstep⟩, ?_⟩
                          intro st' hst
                          rw [hstep] at hst; cases hst; exact trivial
                      | false =>
                          by_cases hb : fieldIdx < fields.length
                          · have hstep : stepInstr P pc (.lfieldAddr id fieldIdx) stack
                                locals globals heap =
                                some (.running (pc + 1)
                                  (.ptr { p with steps := p.steps ++ [.field fieldIdx] } :: rest)
                                  locals globals heap) := by
                              simp [stepInstr, hstackEq, hoff, hread, heq, hb]
                            refine ⟨⟨_, hstep⟩, ?_⟩
                            intro st' hst
                            rw [hstep] at hst; cases hst
                            exact State.wellTyped_running hpc hsty
                              (TypedVals.cons rfl (Val.WellFormed.ptr _) hrest) hl hg hh
                          · have hstep : stepInstr P pc (.lfieldAddr id fieldIdx) stack
                                locals globals heap = some (.trapped .invalidField) := by
                              simp [stepInstr, hstackEq, hoff, hread, heq, hb]
                            refine ⟨⟨_, hstep⟩, ?_⟩
                            intro st' hst
                            rw [hstep] at hst; cases hst; exact trivial
                  | _ =>
                      have hstep : stepInstr P pc (.lfieldAddr id fieldIdx) stack
                          locals globals heap = some (.trapped .invalidField) := by
                        simp [stepInstr, hstackEq, hoff, hread]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst
                      rw [hstep] at hst; cases hst; exact trivial
      | _ =>
          have hstep : stepInstr P pc (.lfieldAddr id fieldIdx) stack
              locals globals heap = some (.trapped .invalidOperation) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst; cases hst; exact trivial
  | larrayAddr elemTy len =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, idxTy, hsEq, hidxint, hpc, hsty⟩ := ht
      subst s
      obtain ⟨idx, rest1, hstackEq, hidxty, hidxwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨v, rest, hrestEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hrest1
      have hstackEq2 : stack = idx :: v :: rest := by rw [hstackEq, hrestEq]
      cases v with
      | ptr p =>
          cases hoff : (p.offset != 0) with
          | true =>
              have hstep : stepInstr P pc (.larrayAddr elemTy len) stack
                  locals globals heap = some (.trapped .bounds) := by
                simp [stepInstr, hstackEq2, hoff]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
          | false =>
              cases hval : valAsInt idx with
              | none =>
                  cases hread : readPtr locals globals heap p with
                  | trap r =>
                      have hstep : stepInstr P pc (.larrayAddr elemTy len) stack
                          locals globals heap = some (.trapped r) := by
                        simp [stepInstr, hstackEq2, hoff, hval, hread]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                  | ok cur =>
                      have hstep : stepInstr P pc (.larrayAddr elemTy len) stack
                          locals globals heap = some (.trapped .invalidOperation) := by
                        simp [stepInstr, hstackEq2, hoff, hval, hread]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | some n =>
                  cases hread : readPtr locals globals heap p with
                  | trap r =>
                      have hstep : stepInstr P pc (.larrayAddr elemTy len) stack
                          locals globals heap = some (.trapped r) := by
                        simp [stepInstr, hstackEq2, hoff, hval, hread]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                  | ok cur =>
                      cases cur with
                      | arr e alen elems =>
                          cases heq : (e != elemTy) with
                          | true =>
                              have hstep : stepInstr P pc (.larrayAddr elemTy len) stack
                                  locals globals heap = some (.trapped .invalidOperation) := by
                                simp [stepInstr, hstackEq2, hoff, hval, hread, heq]
                              refine ⟨⟨_, hstep⟩, ?_⟩
                              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                          | false =>
                              cases hc : (decide (0 ≤ n) && decide (n.toNat < elems.length)) with
                              | true =>
                                  have hstep : stepInstr P pc (.larrayAddr elemTy len) stack
                                      locals globals heap =
                                      some (.running (pc + 1)
                                        (.ptr { p with steps := p.steps ++ [.index n.toNat] } :: rest)
                                        locals globals heap) := by
                                    simp [stepInstr, hstackEq2, hoff, hval, hread, heq, hc]
                                  refine ⟨⟨_, hstep⟩, ?_⟩
                                  intro st' hst; rw [hstep] at hst; cases hst
                                  exact State.wellTyped_running hpc hsty
                                    (TypedVals.cons rfl (Val.WellFormed.ptr _) hrest) hl hg hh
                              | false =>
                                  have hstep : stepInstr P pc (.larrayAddr elemTy len) stack
                                      locals globals heap = some (.trapped .bounds) := by
                                    simp [stepInstr, hstackEq2, hoff, hval, hread, heq, hc]
                                  refine ⟨⟨_, hstep⟩, ?_⟩
                                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                      | _ =>
                          have hstep : stepInstr P pc (.larrayAddr elemTy len) stack
                              locals globals heap = some (.trapped .invalidOperation) := by
                            simp [stepInstr, hstackEq2, hoff, hval, hread]
                          refine ⟨⟨_, hstep⟩, ?_⟩
                          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
      | _ =>
          have hstep : stepInstr P pc (.larrayAddr elemTy len) stack
              locals globals heap = some (.trapped .invalidOperation) := by
            simp [stepInstr, hstackEq2]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
  | ptrLoad ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases v with
      | ptr p =>
          cases hread : readPtr locals globals heap p with
          | trap r =>
              have hstep : stepInstr P pc (.ptrLoad ty) stack locals globals heap =
                  some (.trapped r) := by simp [stepInstr, hstackEq, hread]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
          | ok w =>
              cases hty : (valTy w != ty) with
              | true =>
                  have hstep : stepInstr P pc (.ptrLoad ty) stack locals globals heap =
                      some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq, hread, hty]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | false =>
                  have htyEq : valTy w = ty := by simpa using hty
                  have hwwf := readPtr_wellFormed hl hg hh hread
                  have hstep : stepInstr P pc (.ptrLoad ty) stack locals globals heap =
                      some (.running (pc + 1) (w :: rest) locals globals heap) := by
                    simp [stepInstr, hstackEq, hread, hty]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst
                  exact State.wellTyped_running hpc hsty
                    (TypedVals.cons htyEq hwwf hrest) hl hg hh
      | view v =>
          have hstep : stepInstr P pc (.ptrLoad ty) stack locals globals heap =
              some (.trapped .invalidOperation) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
      | i64 x =>
          have hstep : stepInstr P pc (.ptrLoad ty) stack locals globals heap =
              some (.trapped .invalidOperation) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
      | _ => simp [valTy] at hvty
  | ptrStore ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨val, rest1, hstackEq, hvalty, hvalwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨v, rest, hrestEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hrest1
      have hstackEq2 : stack = val :: v :: rest := by rw [hstackEq, hrestEq]
      cases v with
      | ptr p =>
          have hcond : (valTy val != ty) = false := by simp [hvalty]
          cases hread : readPtr locals globals heap p with
          | trap r =>
              have hstep : stepInstr P pc (.ptrStore ty) stack locals globals heap =
                  some (.trapped r) := by
                simp [stepInstr, hstackEq2, hcond, hread]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
          | ok old =>
              cases hty : (valTy old != valTy val) with
              | true =>
                  have hstep : stepInstr P pc (.ptrStore ty) stack locals globals heap =
                      some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq2, hcond, hread, hty]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | false =>
                  have htyEq : valTy old = valTy val := by simpa using hty
                  cases hwrite : writePtr locals globals heap p val with
                  | trap r =>
                      have hstep : stepInstr P pc (.ptrStore ty) stack locals globals heap =
                          some (.trapped r) := by
                        simp [stepInstr, hstackEq2, hcond, hread, hty, hwrite]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                  | ok triple =>
                      rcases triple with ⟨locals', globals', heap'⟩
                      have hstep : stepInstr P pc (.ptrStore ty) stack locals globals heap =
                          some (.running (pc + 1) (val :: rest) locals' globals' heap') := by
                        simp [stepInstr, hstackEq2, hcond, hread, hty, hwrite]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst
                      have hpres := writePtr_preserves hl hg hread hh hwrite htyEq.symm hvalwf
                      exact State.wellTyped_running hpc hsty
                        (TypedVals.cons hvalty hvalwf hrest) hpres.1 hpres.2.1 hpres.2.2
      | _ =>
          have hstep : stepInstr P pc (.ptrStore ty) stack locals globals heap =
              some (.trapped .invalidOperation) := by
            simp [stepInstr, hstackEq2]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
  | boxNew elemTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨val, rest, hstackEq, hvalty, hvalwf, hrest⟩ := TypedVals.cons_inv hs
      have hcond : (valTy val != elemTy) = false := by simp [hvalty]
      have hstep : stepInstr P pc (.boxNew elemTy) stack locals globals heap =
          some (.running (pc + 1)
            (.ptr { root := some (.cell heap.length), steps := [], offset := 0 } :: rest)
            locals globals (heap ++ [{ value := val, alive := true }])) := by
        simp [stepInstr, hstackEq, hcond]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.ptr _) hrest) hl hg
        (heapWellFormed_append hh hvalwf)
  | boxGet elemTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨h, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases h with
      | ptr p =>
          cases hroot : p.root with
          | none =>
              have hstep : stepInstr P pc (.boxGet elemTy) stack locals globals heap =
                  some (.trapped .invalidOperation) := by
                simp [stepInstr, hstackEq, hroot]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
          | some r =>
              cases r with
              | «local» i =>
                  have hstep : stepInstr P pc (.boxGet elemTy) stack locals globals heap =
                      some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq, hroot]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | global i =>
                  have hstep : stepInstr P pc (.boxGet elemTy) stack locals globals heap =
                      some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq, hroot]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | cell ci =>
                  cases hsne : (p.steps != []) with
                  | true =>
                      have hstep : stepInstr P pc (.boxGet elemTy) stack locals globals heap =
                          some (.trapped .invalidOperation) := by
                        simp [stepInstr, hstackEq, hroot, hsne]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                  | false =>
                      cases hoff : (p.offset != 0) with
                      | true =>
                          have hstep : stepInstr P pc (.boxGet elemTy) stack locals globals heap =
                              some (.trapped .invalidOperation) := by
                            simp [stepInstr, hstackEq, hroot, hsne, hoff]
                          refine ⟨⟨_, hstep⟩, ?_⟩
                          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                      | false =>
                          cases hc : heap[ci]? with
                          | none =>
                              have hstep : stepInstr P pc (.boxGet elemTy) stack locals globals heap =
                                  some (.trapped .danglingPointer) := by
                                simp [stepInstr, hstackEq, hroot, hsne, hoff, hc]
                              refine ⟨⟨_, hstep⟩, ?_⟩
                              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                          | some c =>
                              rcases c with ⟨cval, calive⟩
                              cases calive with
                              | false =>
                                  have hstep : stepInstr P pc (.boxGet elemTy) stack locals globals heap =
                                      some (.trapped .useAfterFree) := by
                                    simp [stepInstr, hstackEq, hroot, hsne, hoff, hc]
                                  refine ⟨⟨_, hstep⟩, ?_⟩
                                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                              | true =>
                                  cases hty : (valTy cval != elemTy) with
                                  | true =>
                                      have hstep : stepInstr P pc (.boxGet elemTy) stack locals globals heap =
                                          some (.trapped .invalidOperation) := by
                                        simp [stepInstr, hstackEq, hroot, hsne, hoff, hc, hty]
                                      refine ⟨⟨_, hstep⟩, ?_⟩
                                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                                  | false =>
                                      have htyEq : valTy cval = elemTy := by simpa using hty
                                      have hcvalwf : Val.WellFormed P.env cval :=
                                        hh ci { value := cval, alive := true } hc rfl
                                      have hstep : stepInstr P pc (.boxGet elemTy) stack locals globals heap =
                                          some (.running (pc + 1) (cval :: rest) locals globals heap) := by
                                        simp [stepInstr, hstackEq, hroot, hsne, hoff, hc, hty]
                                      refine ⟨⟨_, hstep⟩, ?_⟩
                                      intro st' hst; rw [hstep] at hst; cases hst
                                      exact State.wellTyped_running hpc hsty
                                        (TypedVals.cons htyEq hcvalwf hrest) hl hg hh
      | _ =>
          have hstep : stepInstr P pc (.boxGet elemTy) stack locals globals heap =
              some (.trapped .invalidOperation) := by simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
  | boxSet elemTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨val, rest1, hstackEq, hvalty, hvalwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨h, rest, hrestEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hrest1
      have hstackEq2 : stack = val :: h :: rest := by rw [hstackEq, hrestEq]
      cases h with
      | ptr p =>
          have hcondVal : (valTy val != elemTy) = false := by simp [hvalty]
          cases hroot : p.root with
          | none =>
              have hstep : stepInstr P pc (.boxSet elemTy) stack locals globals heap =
                  some (.trapped .invalidOperation) := by
                simp [stepInstr, hstackEq2, hroot]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
          | some r =>
              cases r with
              | «local» i =>
                  have hstep : stepInstr P pc (.boxSet elemTy) stack locals globals heap =
                      some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq2, hroot]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | global i =>
                  have hstep : stepInstr P pc (.boxSet elemTy) stack locals globals heap =
                      some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq2, hroot]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | cell ci =>
                  cases hsne : (p.steps != []) with
                  | true =>
                      have hstep : stepInstr P pc (.boxSet elemTy) stack locals globals heap =
                          some (.trapped .invalidOperation) := by
                        simp [stepInstr, hstackEq2, hroot, hsne]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                  | false =>
                      cases hoff : (p.offset != 0) with
                      | true =>
                          have hstep : stepInstr P pc (.boxSet elemTy) stack locals globals heap =
                              some (.trapped .invalidOperation) := by
                            simp [stepInstr, hstackEq2, hroot, hsne, hoff]
                          refine ⟨⟨_, hstep⟩, ?_⟩
                          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                      | false =>
                          cases hc : heap[ci]? with
                          | none =>
                              have hstep : stepInstr P pc (.boxSet elemTy) stack locals globals heap =
                                  some (.trapped .danglingPointer) := by
                                simp [stepInstr, hstackEq2, hroot, hsne, hoff, hcondVal, hc]
                              refine ⟨⟨_, hstep⟩, ?_⟩
                              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                          | some c =>
                              cases ha : c.alive with
                              | false =>
                                  have hstep : stepInstr P pc (.boxSet elemTy) stack locals globals heap =
                                      some (.trapped .useAfterFree) := by
                                    simp [stepInstr, hstackEq2, hroot, hsne, hoff, hcondVal, hc, ha]
                                  refine ⟨⟨_, hstep⟩, ?_⟩
                                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                              | true =>
                                  have hlen : ci < heap.length := getElem?_some_lt hc
                                  obtain ⟨heap', hset⟩ :=
                                    setAt_exists heap (v := { c with value := val }) hlen
                                  rw [ha] at hset
                                  have hstep : stepInstr P pc (.boxSet elemTy) stack locals globals heap =
                                      some (.running (pc + 1) (.ptr p :: rest) locals globals heap') := by
                                    simp [stepInstr, hstackEq2, hroot, hsne, hoff, hcondVal, hc, ha, hset]
                                  refine ⟨⟨_, hstep⟩, ?_⟩
                                  intro st' hst; rw [hstep] at hst; cases hst
                                  have hheap' : HeapWellFormed P.env heap' := by
                                    apply heapWellFormed_setAt hh hset
                                    intro _
                                    exact hvalwf
                                  exact State.wellTyped_running hpc hsty
                                    (TypedVals.cons rfl (Val.WellFormed.ptr _) hrest) hl hg hheap'
      | _ =>
          have hstep : stepInstr P pc (.boxSet elemTy) stack locals globals heap =
              some (.trapped .invalidOperation) := by simp [stepInstr, hstackEq2]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
  | boxFree =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨h, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases h with
      | ptr p =>
          cases hroot : p.root with
          | none =>
              have hstep : stepInstr P pc .boxFree stack locals globals heap =
                  some (.trapped .invalidOperation) := by
                simp [stepInstr, hstackEq, hroot]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
          | some r =>
              cases r with
              | «local» i =>
                  have hstep : stepInstr P pc .boxFree stack locals globals heap =
                      some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq, hroot]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | global i =>
                  have hstep : stepInstr P pc .boxFree stack locals globals heap =
                      some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq, hroot]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | cell ci =>
                  cases hsne : (p.steps != []) with
                  | true =>
                      have hstep : stepInstr P pc .boxFree stack locals globals heap =
                          some (.trapped .invalidOperation) := by
                        simp [stepInstr, hstackEq, hroot, hsne]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                  | false =>
                      cases hoff : (p.offset != 0) with
                      | true =>
                          have hstep : stepInstr P pc .boxFree stack locals globals heap =
                              some (.trapped .invalidOperation) := by
                            simp [stepInstr, hstackEq, hroot, hsne, hoff]
                          refine ⟨⟨_, hstep⟩, ?_⟩
                          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                      | false =>
                          cases hc : heap[ci]? with
                          | none =>
                              have hstep : stepInstr P pc .boxFree stack locals globals heap =
                                  some (.trapped .danglingPointer) := by
                                simp [stepInstr, hstackEq, hroot, hsne, hoff, hc]
                              refine ⟨⟨_, hstep⟩, ?_⟩
                              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                          | some c =>
                              cases ha : c.alive with
                              | false =>
                                  have hstep : stepInstr P pc .boxFree stack locals globals heap =
                                      some (.trapped .doubleFree) := by
                                    simp [stepInstr, hstackEq, hroot, hsne, hoff, hc, ha]
                                  refine ⟨⟨_, hstep⟩, ?_⟩
                                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                              | true =>
                                  have hlen : ci < heap.length := getElem?_some_lt hc
                                  obtain ⟨heap', hset⟩ :=
                                    setAt_exists heap (v := { c with alive := false }) hlen
                                  have hstep : stepInstr P pc .boxFree stack locals globals heap =
                                      some (.running (pc + 1) rest locals globals heap') := by
                                    simp [stepInstr, hstackEq, hroot, hsne, hoff, hc, ha, hset]
                                  refine ⟨⟨_, hstep⟩, ?_⟩
                                  intro st' hst; rw [hstep] at hst; cases hst
                                  have hheap' : HeapWellFormed P.env heap' := by
                                    apply heapWellFormed_setAt hh hset
                                    intro hcon
                                    simp at hcon
                                  exact State.wellTyped_running hpc hsty
                                    hrest hl hg hheap'
      | _ =>
          have hstep : stepInstr P pc .boxFree stack locals globals heap =
              some (.trapped .invalidOperation) := by simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
  | viewNew ty len readonly =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨target, rest1, hstackEq, htargetTy, htargetWf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨owner, rest, hrestEq, hownerTy, hownerWf, hrest⟩ :=
        TypedVals.cons_inv hrest1
      have hstackEq2 : stack = target :: owner :: rest := by rw [hstackEq, hrestEq]
      cases target with
      | ptr p =>
          cases hread : readPtr locals globals heap p with
          | trap r =>
              have hstep : stepInstr P pc (.viewNew ty len readonly) stack
                  locals globals heap = some (.trapped r) := by
                simp [stepInstr, hstackEq2, hread]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
          | ok cur =>
              cases owner with
              | ptr op =>
                  cases oroot : op.root with
                  | some rr =>
                      cases rr with
                      | «local» i =>
                          have hstep : stepInstr P pc (.viewNew ty len readonly) stack
                              locals globals heap =
                              some (.running (pc + 1)
                                (.view { target := p, offset := 0, length := len,
                                         readonly := readonly } :: rest)
                                locals globals heap) := by
                            simp [stepInstr, hstackEq2, hread, oroot]
                          refine ⟨⟨_, hstep⟩, ?_⟩
                          intro st' hst; rw [hstep] at hst; cases hst
                          exact State.wellTyped_running hpc hsty
                            (TypedVals.cons rfl (Val.WellFormed.view _) hrest) hl hg hh
                      | global i =>
                          have hstep : stepInstr P pc (.viewNew ty len readonly) stack
                              locals globals heap =
                              some (.running (pc + 1)
                                (.view { target := p, offset := 0, length := len,
                                         readonly := readonly } :: rest)
                                locals globals heap) := by
                            simp [stepInstr, hstackEq2, hread, oroot]
                          refine ⟨⟨_, hstep⟩, ?_⟩
                          intro st' hst; rw [hstep] at hst; cases hst
                          exact State.wellTyped_running hpc hsty
                            (TypedVals.cons rfl (Val.WellFormed.view _) hrest) hl hg hh
                      | cell ci =>
                          cases hc : heap[ci]? with
                          | none =>
                              have hstep : stepInstr P pc (.viewNew ty len readonly) stack
                                  locals globals heap = some (.trapped .danglingPointer) := by
                                simp [stepInstr, hstackEq2, hread, oroot, hc]
                              refine ⟨⟨_, hstep⟩, ?_⟩
                              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                          | some c =>
                              cases ha : c.alive with
                              | false =>
                                  have hstep : stepInstr P pc (.viewNew ty len readonly) stack
                                      locals globals heap = some (.trapped .useAfterFree) := by
                                    simp [stepInstr, hstackEq2, hread, oroot, hc, ha]
                                  refine ⟨⟨_, hstep⟩, ?_⟩
                                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                              | true =>
                                  have hstep : stepInstr P pc (.viewNew ty len readonly) stack
                                      locals globals heap =
                                      some (.running (pc + 1)
                                        (.view { target := p, offset := 0, length := len,
                                                 readonly := readonly } :: rest)
                                        locals globals heap) := by
                                    simp [stepInstr, hstackEq2, hread, oroot, hc, ha]
                                  refine ⟨⟨_, hstep⟩, ?_⟩
                                  intro st' hst; rw [hstep] at hst; cases hst
                                  exact State.wellTyped_running hpc hsty
                                    (TypedVals.cons rfl (Val.WellFormed.view _) hrest) hl hg hh
                  | none =>
                      have hstep : stepInstr P pc (.viewNew ty len readonly) stack
                          locals globals heap =
                          some (.running (pc + 1)
                            (.view { target := p, offset := 0, length := len,
                                     readonly := readonly } :: rest)
                            locals globals heap) := by
                        simp [stepInstr, hstackEq2, hread, oroot]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst
                      exact State.wellTyped_running hpc hsty
                        (TypedVals.cons rfl (Val.WellFormed.view _) hrest) hl hg hh
              | _ =>
                  have hstep : stepInstr P pc (.viewNew ty len readonly) stack
                      locals globals heap =
                      some (.running (pc + 1)
                        (.view { target := p, offset := 0, length := len,
                                 readonly := readonly } :: rest)
                        locals globals heap) := by
                    simp [stepInstr, hstackEq2, hread]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst
                  exact State.wellTyped_running hpc hsty
                    (TypedVals.cons rfl (Val.WellFormed.view _) hrest) hl hg hh
      | _ =>
          have hstep : stepInstr P pc (.viewNew ty len readonly) stack
              locals globals heap = some (.trapped .invalidOperation) := by
            simp [stepInstr, hstackEq2]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
  | viewGet ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨h, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases h with
      | view v =>
          cases hread : readPtr locals globals heap v.target with
          | trap r =>
              have hstep : stepInstr P pc (.viewGet ty) stack locals globals heap =
                  some (.trapped r) := by simp [stepInstr, hstackEq, hread]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
          | ok w =>
              cases hty : (valTy w != ty) with
              | true =>
                  have hstep : stepInstr P pc (.viewGet ty) stack locals globals heap =
                      some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq, hread, hty]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | false =>
                  have htyEq : valTy w = ty := by simpa using hty
                  have hwwf := readPtr_wellFormed hl hg hh hread
                  have hstep : stepInstr P pc (.viewGet ty) stack locals globals heap =
                      some (.running (pc + 1) (w :: rest) locals globals heap) := by
                    simp [stepInstr, hstackEq, hread, hty]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst
                  exact State.wellTyped_running hpc hsty
                    (TypedVals.cons htyEq hwwf hrest) hl hg hh
      | _ =>
          have hstep : stepInstr P pc (.viewGet ty) stack locals globals heap =
              some (.trapped .invalidOperation) := by simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
  | viewSet ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨val, rest1, hstackEq, hvalty, hvalwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨h, rest, hrestEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hrest1
      have hstackEq2 : stack = val :: h :: rest := by rw [hstackEq, hrestEq]
      cases h with
      | view v =>
          cases hro : v.readonly with
          | true =>
              have hstep : stepInstr P pc (.viewSet ty) stack locals globals heap =
                  some (.trapped .readOnlyView) := by
                simp [stepInstr, hstackEq2, hro]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
          | false =>
              cases hty : (valTy val != ty) with
              | true =>
                  have hstep : stepInstr P pc (.viewSet ty) stack locals globals heap =
                      some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq2, hro, hty]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | false =>
                  cases hread : readPtr locals globals heap v.target with
                  | trap r =>
                      have hstep : stepInstr P pc (.viewSet ty) stack locals globals heap =
                          some (.trapped r) := by
                        simp [stepInstr, hstackEq2, hro, hty, hread]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                  | ok old =>
                      cases htyold : (valTy old != valTy val) with
                      | true =>
                          have hstep : stepInstr P pc (.viewSet ty) stack locals globals heap =
                              some (.trapped .invalidOperation) := by
                            simp [stepInstr, hstackEq2, hro, hty, hread, htyold]
                          refine ⟨⟨_, hstep⟩, ?_⟩
                          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                      | false =>
                          have htyEq : valTy old = valTy val := by simpa using htyold
                          cases hwrite : writePtr locals globals heap v.target val with
                          | trap r =>
                              have hstep : stepInstr P pc (.viewSet ty) stack
                                  locals globals heap = some (.trapped r) := by
                                simp [stepInstr, hstackEq2, hro, hty, hread, htyold, hwrite]
                              refine ⟨⟨_, hstep⟩, ?_⟩
                              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                          | ok triple =>
                              rcases triple with ⟨locals', globals', heap'⟩
                              have hstep : stepInstr P pc (.viewSet ty) stack
                                  locals globals heap =
                                  some (.running (pc + 1) (val :: rest)
                                    locals' globals' heap') := by
                                simp [stepInstr, hstackEq2, hro, hty, hread, htyold, hwrite]
                              refine ⟨⟨_, hstep⟩, ?_⟩
                              intro st' hst; rw [hstep] at hst; cases hst
                              have hpres := writePtr_preserves hl hg hread hh hwrite htyEq.symm hvalwf
                              exact State.wellTyped_running hpc hsty
                                (TypedVals.cons hvalty hvalwf hrest) hpres.1 hpres.2.1 hpres.2.2
      | _ =>
          have hstep : stepInstr P pc (.viewSet ty) stack locals globals heap =
              some (.trapped .invalidOperation) := by simp [stepInstr, hstackEq2]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
  | viewTarget requireMut =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨h, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases h with
      | view v =>
          cases hm : (requireMut && v.readonly) with
          | true =>
              have hstep : stepInstr P pc (.viewTarget requireMut) stack
                  locals globals heap = some (.trapped .readOnlyView) := by
                simp [stepInstr, hstackEq, hm]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
          | false =>
              have hstep : stepInstr P pc (.viewTarget requireMut) stack
                  locals globals heap =
                  some (.running (pc + 1) (.ptr v.target :: rest) locals globals heap) := by
                simp [stepInstr, hstackEq, hm]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst; rw [hstep] at hst; cases hst
              exact State.wellTyped_running hpc hsty
                (TypedVals.cons rfl (Val.WellFormed.ptr _) hrest) hl hg hh
      | _ =>
          have hstep : stepInstr P pc (.viewTarget requireMut) stack
              locals globals heap = some (.trapped .invalidOperation) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
  | viewIndexAddr elemTy requireMut =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, idxTy, hsEq, hidxint, hpc, hsty⟩ := ht
      subst s
      obtain ⟨idx, rest1, hstackEq, hidxty, hidxwf, hrest1⟩ := TypedVals.cons_inv hs
      obtain ⟨h, rest, hrestEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hrest1
      have hstackEq2 : stack = idx :: h :: rest := by rw [hstackEq, hrestEq]
      cases h with
      | view v =>
          cases hm : (requireMut && v.readonly) with
          | true =>
              have hstep : stepInstr P pc (.viewIndexAddr elemTy requireMut) stack
                  locals globals heap = some (.trapped .readOnlyView) := by
                simp [stepInstr, hstackEq2, hm]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
          | false =>
              cases hval : valAsInt idx with
              | none =>
                  cases hread : readPtr locals globals heap v.target with
                  | trap r =>
                      have hstep : stepInstr P pc (.viewIndexAddr elemTy requireMut) stack
                          locals globals heap = some (.trapped r) := by
                        simp [stepInstr, hstackEq2, hm, hval, hread]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                  | ok cur =>
                      have hstep : stepInstr P pc (.viewIndexAddr elemTy requireMut) stack
                          locals globals heap = some (.trapped .invalidOperation) := by
                        simp [stepInstr, hstackEq2, hm, hval, hread]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | some n =>
                  cases hread : readPtr locals globals heap v.target with
                  | trap r =>
                      have hstep : stepInstr P pc (.viewIndexAddr elemTy requireMut) stack
                          locals globals heap = some (.trapped r) := by
                        simp [stepInstr, hstackEq2, hm, hval, hread]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                  | ok cur =>
                      cases cur with
                      | arr e alen elems =>
                          cases heq : (e != elemTy) with
                          | true =>
                              have hstep : stepInstr P pc (.viewIndexAddr elemTy requireMut) stack
                                  locals globals heap = some (.trapped .invalidOperation) := by
                                simp [stepInstr, hstackEq2, hm, hval, hread, heq]
                              refine ⟨⟨_, hstep⟩, ?_⟩
                              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                          | false =>
                              cases hcond : (decide (0 ≤ n) && decide (n.toNat < elems.length) &&
                                  decide (n.toNat < v.length)) with
                              | true =>
                                  have hstep : stepInstr P pc (.viewIndexAddr elemTy requireMut) stack
                                      locals globals heap =
                                      some (.running (pc + 1)
                                        (.ptr { v.target with steps := v.target.steps ++ [.index n.toNat] } :: rest)
                                        locals globals heap) := by
                                    simp [stepInstr, hstackEq2, hm, hval, hread, heq, hcond]
                                  refine ⟨⟨_, hstep⟩, ?_⟩
                                  intro st' hst; rw [hstep] at hst; cases hst
                                  exact State.wellTyped_running hpc hsty
                                    (TypedVals.cons rfl (Val.WellFormed.ptr _) hrest) hl hg hh
                              | false =>
                                  have hstep : stepInstr P pc (.viewIndexAddr elemTy requireMut) stack
                                      locals globals heap = some (.trapped .bounds) := by
                                    simp [stepInstr, hstackEq2, hm, hval, hread, heq, hcond]
                                  refine ⟨⟨_, hstep⟩, ?_⟩
                                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                      | _ =>
                          have hstep : stepInstr P pc (.viewIndexAddr elemTy requireMut) stack
                              locals globals heap = some (.trapped .invalidOperation) := by
                            simp [stepInstr, hstackEq2, hm, hval, hread]
                          refine ⟨⟨_, hstep⟩, ?_⟩
                          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
      | _ =>
          have hstep : stepInstr P pc (.viewIndexAddr elemTy requireMut) stack
              locals globals heap = some (.trapped .invalidOperation) := by
            simp [stepInstr, hstackEq2]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
  | viewIndexGet elemTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, idxTy, hsEq, hidxint, hpc, hsty⟩ := ht
      subst s
      obtain ⟨idx, rest1, hstackEq, hidxty, hidxwf, hrest1⟩ := TypedVals.cons_inv hs
      obtain ⟨h, rest, hrestEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hrest1
      have hstackEq2 : stack = idx :: h :: rest := by rw [hstackEq, hrestEq]
      cases h with
      | view v =>
          cases hval : valAsInt idx with
          | none =>
              cases hread : readPtr locals globals heap v.target with
              | trap r =>
                  have hstep : stepInstr P pc (.viewIndexGet elemTy) stack
                      locals globals heap = some (.trapped r) := by
                    simp [stepInstr, hstackEq2, hval, hread]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | ok cur =>
                  have hstep : stepInstr P pc (.viewIndexGet elemTy) stack
                      locals globals heap = some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq2, hval, hread]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
          | some n =>
              cases hread : readPtr locals globals heap v.target with
              | trap r =>
                  have hstep : stepInstr P pc (.viewIndexGet elemTy) stack
                      locals globals heap = some (.trapped r) := by
                    simp [stepInstr, hstackEq2, hval, hread]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | ok cur =>
                  cases cur with
                  | arr e alen elems =>
                      cases heq : (e != elemTy) with
                      | true =>
                          have hstep : stepInstr P pc (.viewIndexGet elemTy) stack
                              locals globals heap = some (.trapped .invalidOperation) := by
                            simp [stepInstr, hstackEq2, hval, hread, heq]
                          refine ⟨⟨_, hstep⟩, ?_⟩
                          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                      | false =>
                          have heEq : e = elemTy := by simpa using heq
                          subst e
                          cases hcond : (decide (0 ≤ n) && decide (n.toNat < elems.length) &&
                              decide (n.toNat < v.length)) with
                          | false =>
                              have hstep : stepInstr P pc (.viewIndexGet elemTy) stack
                                  locals globals heap = some (.trapped .bounds) := by
                                simp [stepInstr, hstackEq2, hval, hread, heq, hcond]
                              refine ⟨⟨_, hstep⟩, ?_⟩
                              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                          | true =>
                              have hcond' : (0 ≤ n ∧ n.toNat < elems.length) ∧ n.toNat < v.length := by
                                simpa using hcond
                              have hlt : n.toNat < elems.length := hcond'.1.2
                              have hget : elems[n.toNat]? = some elems[n.toNat] :=
                                List.getElem?_eq_getElem hlt
                              have hcurwf := readPtr_wellFormed hl hg hh hread
                              cases hcurwf with
                              | arr hlen hE =>
                                  have hwty := (ElemsWellFormed.get? hE hget).1
                                  have hwwf := (ElemsWellFormed.get? hE hget).2
                                  have hcondTy : (valTy elems[n.toNat] != elemTy) = false := by
                                    simp [hwty]
                                  have hstep : stepInstr P pc (.viewIndexGet elemTy) stack
                                      locals globals heap =
                                      some (.running (pc + 1) (elems[n.toNat] :: rest)
                                        locals globals heap) := by
                                    simp [stepInstr, hstackEq2, hval, hread, heq, hcond,
                                      hget, hcondTy]
                                  refine ⟨⟨_, hstep⟩, ?_⟩
                                  intro st' hst; rw [hstep] at hst; cases hst
                                  exact State.wellTyped_running hpc hsty
                                    (TypedVals.cons hwty hwwf hrest) hl hg hh
                  | _ =>
                      have hstep : stepInstr P pc (.viewIndexGet elemTy) stack
                          locals globals heap = some (.trapped .invalidOperation) := by
                        simp [stepInstr, hstackEq2, hval, hread]
                      refine ⟨⟨_, hstep⟩, ?_⟩
                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
      | _ =>
          have hstep : stepInstr P pc (.viewIndexGet elemTy) stack
              locals globals heap = some (.trapped .invalidOperation) := by
            simp [stepInstr, hstackEq2]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
  | viewIndexSet elemTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, idxTy, hsEq, hidxint, hpc, hsty⟩ := ht
      subst s
      obtain ⟨val, rest1, hstackEq, hvalty, hvalwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨idx, rest2, hrestEq1, hidxty, hidxwf, hrest2⟩ :=
        TypedVals.cons_inv hrest1
      obtain ⟨h, rest, hrestEq2, hvty, hvwf, hrest⟩ :=
        TypedVals.cons_inv hrest2
      have hstackEq3 : stack = val :: idx :: h :: rest := by
        rw [hstackEq, hrestEq1, hrestEq2]
      cases h with
      | view v =>
          cases hro : v.readonly with
          | true =>
              have hstep : stepInstr P pc (.viewIndexSet elemTy) stack
                  locals globals heap = some (.trapped .readOnlyView) := by
                simp [stepInstr, hstackEq3, hro]
              refine ⟨⟨_, hstep⟩, ?_⟩
              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
          | false =>
              cases hvt : (valTy val != elemTy) with
              | true =>
                  have hstep : stepInstr P pc (.viewIndexSet elemTy) stack
                      locals globals heap = some (.trapped .invalidOperation) := by
                    simp [stepInstr, hstackEq3, hro, hvt]
                  refine ⟨⟨_, hstep⟩, ?_⟩
                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
              | false =>
                  cases hval : valAsInt idx with
                  | none =>
                      cases hread : readPtr locals globals heap v.target with
                      | trap r =>
                          have hstep : stepInstr P pc (.viewIndexSet elemTy) stack
                              locals globals heap = some (.trapped r) := by
                            simp [stepInstr, hstackEq3, hro, hvt, hval, hread]
                          refine ⟨⟨_, hstep⟩, ?_⟩
                          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                      | ok cur =>
                          have hstep : stepInstr P pc (.viewIndexSet elemTy) stack
                              locals globals heap = some (.trapped .invalidOperation) := by
                            simp [stepInstr, hstackEq3, hro, hvt, hval, hread]
                          refine ⟨⟨_, hstep⟩, ?_⟩
                          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                  | some n =>
                      cases hread : readPtr locals globals heap v.target with
                      | trap r =>
                          have hstep : stepInstr P pc (.viewIndexSet elemTy) stack
                              locals globals heap = some (.trapped r) := by
                            simp [stepInstr, hstackEq3, hro, hvt, hval, hread]
                          refine ⟨⟨_, hstep⟩, ?_⟩
                          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                      | ok cur =>
                          cases cur with
                          | arr e alen elems =>
                              cases heq : (e != elemTy) with
                              | true =>
                                  have hstep : stepInstr P pc (.viewIndexSet elemTy) stack
                                      locals globals heap = some (.trapped .invalidOperation) := by
                                    simp [stepInstr, hstackEq3, hro, hvt, hval, hread, heq]
                                  refine ⟨⟨_, hstep⟩, ?_⟩
                                  intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                              | false =>
                                  have heEq : e = elemTy := by simpa using heq
                                  subst e
                                  cases hcond : (decide (0 ≤ n) && decide (n.toNat < elems.length) &&
                                      decide (n.toNat < v.length)) with
                                  | false =>
                                      have hstep : stepInstr P pc (.viewIndexSet elemTy) stack
                                          locals globals heap = some (.trapped .bounds) := by
                                        simp [stepInstr, hstackEq3, hro, hvt, hval, hread, heq, hcond]
                                      refine ⟨⟨_, hstep⟩, ?_⟩
                                      intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                                  | true =>
                                      have hcond' : (0 ≤ n ∧ n.toNat < elems.length) ∧ n.toNat < v.length := by
                                        simpa using hcond
                                      have hlt : n.toNat < elems.length := hcond'.1.2
                                      have hget : elems[n.toNat]? = some elems[n.toNat] :=
                                        List.getElem?_eq_getElem hlt
                                      have hcurwf := readPtr_wellFormed hl hg hh hread
                                      cases hcurwf with
                                      | arr hlen hE =>
                                          have hold := ElemsWellFormed.get? hE hget
                                          have hcondTy : (valTy elems[n.toNat] != elemTy) = false := by
                                            simp [hold.1]
                                          obtain ⟨elems', hset⟩ := setAt_exists elems (v := val) hlt
                                          have hE' : ElemsWellFormed P.env elemTy elems' :=
                                            ElemsWellFormed.setAt_some hE hset hvalty hvalwf
                                          have hlen' : elems'.length = alen := by
                                            rw [setAt_length hset, hlen]
                                          have hnewwf : Val.WellFormed P.env
                                              (.arr elemTy alen elems') :=
                                            Val.WellFormed.arr hlen' hE'
                                          have htyArr : valTy (.arr elemTy alen elems') =
                                              valTy (.arr elemTy alen elems) := rfl
                                          cases hwrite : writePtr locals globals heap v.target
                                              (.arr elemTy alen elems') with
                                          | trap r =>
                                              have hstep : stepInstr P pc (.viewIndexSet elemTy) stack
                                                  locals globals heap = some (.trapped r) := by
                                                simp [stepInstr, hstackEq3, hro, hvt, hval,
                                                  hread, heq, hcond, hget, hcondTy, hset, hwrite]
                                              refine ⟨⟨_, hstep⟩, ?_⟩
                                              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
                                          | ok triple =>
                                              rcases triple with ⟨locals', globals', heap'⟩
                                              have hstep : stepInstr P pc (.viewIndexSet elemTy) stack
                                                  locals globals heap =
                                                  some (.running (pc + 1) (val :: rest)
                                                    locals' globals' heap') := by
                                                simp [stepInstr, hstackEq3, hro, hvt, hval,
                                                  hread, heq, hcond, hget, hcondTy, hset, hwrite]
                                              refine ⟨⟨_, hstep⟩, ?_⟩
                                              intro st' hst; rw [hstep] at hst; cases hst
                                              have hpres := writePtr_preserves hl hg hread hh
                                                hwrite htyArr hnewwf
                                              exact State.wellTyped_running hpc hsty
                                                (TypedVals.cons hvalty hvalwf hrest)
                                                hpres.1 hpres.2.1 hpres.2.2
                          | _ =>
                              have hstep : stepInstr P pc (.viewIndexSet elemTy) stack
                                  locals globals heap = some (.trapped .invalidOperation) := by
                                simp [stepInstr, hstackEq3, hro, hvt, hval, hread]
                              refine ⟨⟨_, hstep⟩, ?_⟩
                              intro st' hst; rw [hstep] at hst; cases hst; exact trivial
      | _ =>
          have hstep : stepInstr P pc (.viewIndexSet elemTy) stack
              locals globals heap = some (.trapped .invalidOperation) := by
            simp [stepInstr, hstackEq3]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
  | builtinVoid f argTys =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      have hlen : argTys.length ≤ stack.length := by
        rw [TypedVals.length hs]
        simp
        omega
      obtain ⟨args, rest, hpop⟩ := popN_total argTys.length stack hlen
      obtain ⟨argsLen, stackEq⟩ := popN_spec hpop
      have hparts : TypedVals P.env args argTys ∧ TypedVals P.env rest tail :=
        TypedVals.append_inv (by rwa [← stackEq]) argsLen
      have hstep : stepInstr P pc (.builtinVoid f argTys) stack locals globals heap =
          some (.running (pc + 1) rest locals globals heap) := by
        simp [stepInstr, hpop]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst; rw [hstep] at hst; cases hst
      exact State.wellTyped_running hpc hsty hparts.2 hl hg hh
  | builtinRet f argTys retTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      have hlen : argTys.length ≤ stack.length := by
        rw [TypedVals.length hs]
        simp
        omega
      obtain ⟨args, rest, hpop⟩ := popN_total argTys.length stack hlen
      obtain ⟨argsLen, stackEq⟩ := popN_spec hpop
      have hparts : TypedVals P.env args argTys ∧ TypedVals P.env rest tail :=
        TypedVals.append_inv (by rwa [← stackEq]) argsLen
      cases hz : zeroVal retTy with
      | none =>
          have hstep : stepInstr P pc (.builtinRet f argTys retTy) stack
              locals globals heap = some (.trapped .invalidOperation) := by
            simp [stepInstr, hpop, hz]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst; exact trivial
      | some w =>
          obtain ⟨hwty, hwwf⟩ := zeroVal_spec P.env hz
          have hstep : stepInstr P pc (.builtinRet f argTys retTy) stack
              locals globals heap =
              some (.running (pc + 1) (w :: rest) locals globals heap) := by
            simp [stepInstr, hpop, hz]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst; rw [hstep] at hst; cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hparts.2) hl hg hh
  | ret =>
      simp only [InstrTyped, NextAt] at ht
      have hsEq : s = [P.retTy] := ht
      subst s
      obtain ⟨v, hvEq, hvty, hvwf⟩ := TypedVals.singleton hs
      have hstep : stepInstr P pc .ret stack locals globals heap =
          some (.returned v) := by
        simp [stepInstr, hvEq]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst; rw [hstep] at hst; cases hst
      exact ⟨hvty, hvwf⟩

theorem array_get?_some_of_lt {α : Type} (a : Array α) {i : Nat}
    (h : i < a.size) : ∃ x, a[i]? = some x :=
  ⟨a[i], Array.getElem?_eq_getElem a i h⟩

theorem progress_running {P : Program} {pc : Nat}
    {stack locals globals : List Val} {heap : List Cell}
    (hP : P.WellTyped)
    (hs : State.WellTyped P (.running pc stack locals globals heap)) :
    ∃ st', P.step (.running pc stack locals globals heap) = some st' := by
  rcases hs with ⟨hpc, ⟨s, hsty, hstack⟩, hloc, hglob, hheap⟩
  obtain ⟨instr, hcode⟩ := array_get?_some_of_lt P.code hpc
  have htyped : InstrTyped P pc instr s := hP.2 pc instr s hpc hcode hsty
  obtain ⟨st', hstep⟩ :=
    (instr_safe hP htyped hstack hloc hglob hheap).1
  exact ⟨st', by simp [Program.step, hcode, hstep]⟩

theorem progress {P : Program} {st : State}
    (hP : P.WellTyped) (hs : State.WellTyped P st)
    (hrun : ∃ pc stack locals globals heap,
      st = .running pc stack locals globals heap) :
    ∃ st', P.step st = some st' := by
  rcases hrun with ⟨pc, stack, locals, globals, heap, rfl⟩
  exact progress_running hP hs

theorem preservation {P : Program} {st st' : State}
    (hP : P.WellTyped) (hs : State.WellTyped P st)
    (hstep : P.step st = some st') :
    State.WellTyped P st' := by
  cases st with
  | returned v => simp [Program.step] at hstep
  | trapped r => simp [Program.step] at hstep
  | running pc stack locals globals heap =>
      rcases hs with ⟨hpc, ⟨s, hsty, hstack⟩, hloc, hglob, hheap⟩
      obtain ⟨instr, hcode⟩ := array_get?_some_of_lt P.code hpc
      have htyped : InstrTyped P pc instr s := hP.2 pc instr s hpc hcode hsty
      have hstepInstr : stepInstr P pc instr stack locals globals heap = some st' := by
        simpa [Program.step, hcode] using hstep
      exact (instr_safe hP htyped hstack hloc hglob hheap).2 st' hstepInstr

end Lore.MemoryIr
