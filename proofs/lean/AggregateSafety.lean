import AggregateSemantics

/-!
# Machine-checked safety for aggregates and pattern matching

This file proves progress and preservation for `AggregateSemantics.Program`.
Every well-typed running configuration can take a deterministic step (possibly
to an explicit trap), and every step preserves well-typedness.  The aggregate
operations and pattern matcher are proved sound: well-typed aggregate
construction/access cannot silently produce ill-typed values, bounds/field/tag
errors trap explicitly, and conservative exhaustiveness implies that some arm
matches every well-formed value.
-/

namespace Lore.SemanticsAgg

/-! ## Generic list and stack lemmas -/

theorem fieldOffsetsFrom_length : ∀ (base : Nat) (tys : List Ty),
    (fieldOffsetsFrom base tys).length = tys.length
  | _, [] => rfl
  | base, t :: ts => by
      simp [fieldOffsetsFrom, fieldOffsetsFrom_length]

theorem fieldOffsets_length (tys : List Ty) :
    (fieldOffsets tys).length = tys.length :=
  fieldOffsetsFrom_length 0 tys

theorem mem_of_getElem? {α : Type} {l : List α} {i : Nat} {v : α}
    (h : l[i]? = some v) : v ∈ l := by
  induction l generalizing i with
  | nil => simp at h
  | cons x xs ih =>
      cases i with
      | zero =>
          simp only [List.getElem?_cons_zero, Option.some.injEq] at h
          subst h
          simp
      | succ i =>
          simp only [List.getElem?_cons_succ] at h
          exact List.mem_cons_of_mem x (ih h)

theorem exists_of_any_true {α : Type} {p : α → Bool} {l : List α}
    (h : l.any p = true) : ∃ x ∈ l, p x = true := by
  induction l with
  | nil => simp at h
  | cons x xs ih =>
      simp only [List.any_cons, Bool.or_eq_true] at h
      cases h with
      | inl hx => exact ⟨x, by simp, hx⟩
      | inr hxs =>
          obtain ⟨y, hy, hpy⟩ := ih hxs
          exact ⟨y, by simp [hy], hpy⟩

theorem TypedVals.length {env : TypeEnv} {vs : List Val} {ts : List Ty} (h : TypedVals env vs ts) :
    vs.length = ts.length := by
  induction h with
  | nil => rfl
  | cons _ _ _ ih => simp [ih]

theorem TypedVals.append {env vs1 vs2 ts1 ts2}
    (h1 : TypedVals env vs1 ts1) (h2 : TypedVals env vs2 ts2) :
    TypedVals env (vs1 ++ vs2) (ts1 ++ ts2) := by
  induction h1 with
  | nil => simpa using h2
  | cons hv hwf _ ih => simpa using TypedVals.cons hv hwf ih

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

theorem TypedVals.get?_val {env : TypeEnv} {vs : List Val} {ts : List Ty} (h : TypedVals env vs ts) {i : Nat} {t : Ty}
    (ht : ts[i]? = some t) :
    ∃ v, vs[i]? = some v ∧ valTy v = t ∧ Val.WellFormed env v := by
  induction h generalizing i with
  | nil => simp at ht
  | cons hv hwf _htail ih =>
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

theorem TypedVals.get?_ty {env : TypeEnv} {vs : List Val} {ts : List Ty} (h : TypedVals env vs ts) {i : Nat} {v : Val}
    (hv : vs[i]? = some v) :
    ∃ t, ts[i]? = some t ∧ valTy v = t ∧ Val.WellFormed env v := by
  induction h generalizing i with
  | nil => cases hv
  | cons hvhead hwfhead _ ih =>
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

theorem TypedVals.setAt_some {env : TypeEnv} {vs : List Val} {ts : List Ty} (h : TypedVals env vs ts)
    {i : Nat} {v : Val} {t : Ty}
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
  | cons hv hwf _htail ih =>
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
  | cons hv hwf _ ih => exact FieldsWellFormed.cons hv hwf ih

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

theorem array_get?_some_of_lt {α : Type} (a : Array α) {i : Nat}
    (h : i < a.size) : ∃ x, a[i]? = some x :=
  ⟨a[i], Array.getElem?_eq_getElem a i h⟩

/-! ## Well-formedness lemmas -/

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
                  exact ElemsWellFormed.cons hvhead hwfhead
                    (ih htail hs hvty hwf)

theorem List.getElem?_some_lt {α : Type} {l : List α} {i : Nat} {v : α}
    (h : l[i]? = some v) : i < l.length := by
  induction l generalizing i with
  | nil => simp at h
  | cons x xs ih =>
      cases i with
      | zero => simp
      | succ i =>
          simp only [List.getElem?_cons_succ] at h
          simp only [List.length_cons]
          exact Nat.succ_lt_succ (ih h)

/-! ## Executable well-formedness check soundness -/

mutual
theorem wellFormedBool_sound (env : TypeEnv) : (v : Val) →
    wellFormedBool env v = true → Val.WellFormed env v
  | .bool b, _ => Val.WellFormed.bool b
  | .i32 v, _ => Val.WellFormed.i32 v
  | .i64 v, _ => Val.WellFormed.i64 v
  | .u32 v, _ => Val.WellFormed.u32 v
  | .u64 v, _ => Val.WellFormed.u64 v
  | .struct id fields, h => by
      have h' : wellFormedBool env (.struct id fields) = true := h
      unfold wellFormedBool at h'
      cases hlook : env.structFields? id with
      | none => simp [hlook] at h'
      | some fts =>
          simp only [hlook] at h'
          exact Val.WellFormed.struct hlook
            (fieldsWellFormedBool_sound env fts fields h')
  | .arr elemTy elems, h => by
      have h' : wellFormedBool env (.arr elemTy elems) = true := h
      unfold wellFormedBool at h'
      exact Val.WellFormed.arr
        (elemsWellFormedBool_sound env elemTy elems h')
  | .enum id tag payload, h => by
      have h' : wellFormedBool env (.enum id tag payload) = true := h
      unfold wellFormedBool at h'
      cases hlook : env.enumVariants? id with
      | none => simp [hlook] at h'
      | some variants =>
          cases hgt : variants[tag]? with
          | none => simp [hlook, hgt] at h'
          | some payloadTys =>
              simp only [hlook, hgt] at h'
              exact Val.WellFormed.enum hlook hgt
                (fieldsWellFormedBool_sound env payloadTys payload h')
termination_by v => sizeOf v

theorem fieldsWellFormedBool_sound (env : TypeEnv) : (tys : List Ty) → (vals : List Val) →
    fieldsWellFormedBool env tys vals = true → FieldsWellFormed env tys vals
  | [], [], _ => FieldsWellFormed.nil
  | t :: ts, v :: vs, h => by
      simp only [fieldsWellFormedBool, Bool.and_eq_true, beq_iff_eq] at h
      exact FieldsWellFormed.cons h.1.1 (wellFormedBool_sound env v h.1.2)
        (fieldsWellFormedBool_sound env ts vs h.2)
  | [], _ :: _, h => by simp [fieldsWellFormedBool] at h
  | _ :: _, [], h => by simp [fieldsWellFormedBool] at h
termination_by tys vals => sizeOf vals

theorem elemsWellFormedBool_sound (env : TypeEnv) (elemTy : Ty) :
    (vals : List Val) → elemsWellFormedBool env elemTy vals = true →
      ElemsWellFormed env elemTy vals
  | [], _ => ElemsWellFormed.nil elemTy
  | v :: vs, h => by
      simp only [elemsWellFormedBool, Bool.and_eq_true, beq_iff_eq] at h
      exact ElemsWellFormed.cons h.1.1 (wellFormedBool_sound env v h.1.2)
        (elemsWellFormedBool_sound env elemTy vs h.2)
termination_by vals => sizeOf vals
end


/-! ## Checks for scrutinees and enum tag validity -/

theorem checkScrutinee_none {env : TypeEnv} : (ty : Ty) → (v : Val) →
    valTy v = ty → Val.WellFormed env v → checkScrutinee env ty v = none
  | ty, .bool _, hvty, _ => by
      have hty : ty = .bool := by rw [← hvty]; rfl
      subst hty; rfl
  | ty, .i32 _, hvty, _ => by
      have hty : ty = .i32 := by rw [← hvty]; rfl
      subst hty; rfl
  | ty, .i64 _, hvty, _ => by
      have hty : ty = .i64 := by rw [← hvty]; rfl
      subst hty; rfl
  | ty, .u32 _, hvty, _ => by
      have hty : ty = .u32 := by rw [← hvty]; rfl
      subst hty; rfl
  | ty, .u64 _, hvty, _ => by
      have hty : ty = .u64 := by rw [← hvty]; rfl
      subst hty; rfl
  | ty, .struct id fields, hvty, _hwf => by
      have hty : ty = .struct id := by rw [← hvty]; rfl
      subst hty
      simp [checkScrutinee]
  | ty, .arr elemTy elems, hvty, _hwf => by
      have hty : ty = .array elemTy := by rw [← hvty]; rfl
      subst hty
      simp [checkScrutinee]
  | ty, .enum id tag payload, hvty, hwf => by
      have hty : ty = .enum id := by rw [← hvty]; rfl
      subst hty
      cases hwf with
      | enum hlook hgt _ =>
          have hlt := List.getElem?_some_lt hgt
          simp [checkScrutinee, hlook, hlt]

theorem enumTagValid_true_of_wellFormed {env : TypeEnv} {id tag : Nat}
    {payload : List Val} (hwf : Val.WellFormed env (.enum id tag payload)) :
    enumTagValid env id tag = true := by
  cases hwf with
  | enum hlook hgt _ =>
      unfold enumTagValid
      simp only [hlook]
      exact decide_eq_true (List.getElem?_some_lt hgt)

theorem wellFormed_struct_fields {env : TypeEnv} {id : Nat} {fields : List Val}
    {fts : List Ty} (hlook : env.structFields? id = some fts)
    (hwf : Val.WellFormed env (.struct id fields)) :
    FieldsWellFormed env fts fields := by
  cases hwf with
  | struct hlook2 hFF =>
      rw [hlook] at hlook2
      injection hlook2 with hEq
      cases hEq
      exact hFF

theorem wellFormed_enum_inv {env : TypeEnv} {id tag : Nat} {payload : List Val}
    (hwf : Val.WellFormed env (.enum id tag payload)) :
    ∃ variants payloadTys,
      env.enumVariants? id = some variants ∧
      variants[tag]? = some payloadTys ∧
      FieldsWellFormed env payloadTys payload := by
  cases hwf with
  | enum hlook hgt hFF => exact ⟨_, _, hlook, hgt, hFF⟩

/-! ## Aggregate operation soundness -/

theorem evalStructNew_ok_sound {env : TypeEnv} {id : Nat} {fields : List Val}
    {w : Val} (h : evalStructNew env id fields = .ok w) :
    valTy w = .struct id ∧ Val.WellFormed env w := by
  unfold evalStructNew at h
  cases hlook : env.structFields? id with
  | none => simp [hlook] at h
  | some fts =>
      simp only [hlook] at h
      split at h
      · rename_i hlen
        split at h
        · rename_i hb
          cases h
          exact ⟨rfl, Val.WellFormed.struct hlook
            (fieldsWellFormedBool_sound env fts fields hb)⟩
        · cases h
      · cases h

theorem evalStructGet_ok_sound {env : TypeEnv} {id idx : Nat} {v w : Val}
    {fts : List Ty} {fieldTy : Ty} {offset : Nat}
    (hlook : env.structFields? id = some fts)
    (hfts : fts[idx]? = some fieldTy)
    (hoff : fieldOffset? fts idx = some offset)
    (hvty : valTy v = .struct id) (hwf : Val.WellFormed env v)
    (h : evalStructGet env id idx v = .ok w) :
    valTy w = fieldTy ∧ Val.WellFormed env w := by
  cases v with
  | struct vid fields =>
      simp only [valTy] at hvty
      injection hvty with hvid
      subst hvid
      have hFF := wellFormed_struct_fields hlook hwf
      obtain ⟨w0, hget, hty, hwfw⟩ :=
        FieldsWellFormed.get?_ty hFF hfts
      simp only [evalStructGet, hlook, hoff, hget, bne_self_eq_false,
        Bool.false_eq_true, ↓reduceIte] at h
      injection h with hw
      subst hw
      exact ⟨hty, hwfw⟩
  | _ => simp [valTy] at hvty

mutual
/-- Completeness of the executable well-formedness check. -/
theorem wellFormedBool_complete (env : TypeEnv) : (v : Val) →
    Val.WellFormed env v → wellFormedBool env v = true
  | .bool _, _ => by simp [wellFormedBool]
  | .i32 _, _ => by simp [wellFormedBool]
  | .i64 _, _ => by simp [wellFormedBool]
  | .u32 _, _ => by simp [wellFormedBool]
  | .u64 _, _ => by simp [wellFormedBool]
  | .struct id fields, hwf => by
      cases hwf with
      | struct hlook hFF =>
          unfold wellFormedBool
          simp only [hlook]
          exact fieldsWellFormedBool_complete env _ fields hFF
  | .arr elemTy elems, hwf => by
      cases hwf with
      | arr hE =>
          unfold wellFormedBool
          exact elemsWellFormedBool_complete env elemTy elems hE
  | .enum id tag payload, hwf => by
      cases hwf with
      | enum hlook hgt hFF =>
          unfold wellFormedBool
          simp only [hlook, hgt]
          exact fieldsWellFormedBool_complete env _ payload hFF
termination_by v => sizeOf v

theorem fieldsWellFormedBool_complete (env : TypeEnv) : (tys : List Ty) →
    (vals : List Val) → FieldsWellFormed env tys vals →
    fieldsWellFormedBool env tys vals = true
  | [], [], FieldsWellFormed.nil => by simp [fieldsWellFormedBool]
  | t :: ts, v :: vs, FieldsWellFormed.cons hv hwf htail => by
      simp only [fieldsWellFormedBool, hv, wellFormedBool_complete env v hwf,
        fieldsWellFormedBool_complete env ts vs htail, Bool.and_true, beq_iff_eq]
termination_by tys vals => sizeOf vals

theorem elemsWellFormedBool_complete (env : TypeEnv) (elemTy : Ty) :
    (vals : List Val) → ElemsWellFormed env elemTy vals →
    elemsWellFormedBool env elemTy vals = true
  | [], ElemsWellFormed.nil _ => by simp [elemsWellFormedBool]
  | v :: vs, ElemsWellFormed.cons hv hwf htail => by
      simp only [elemsWellFormedBool, hv, wellFormedBool_complete env v hwf,
        elemsWellFormedBool_complete env elemTy vs htail, Bool.and_true, beq_iff_eq]
termination_by vals => sizeOf vals
end

theorem evalStructSet_ok_sound {env : TypeEnv} {id idx : Nat} {newVal v w : Val}
    {fts : List Ty} {fieldTy : Ty} {offset : Nat}
    (hlook : env.structFields? id = some fts)
    (hfts : fts[idx]? = some fieldTy)
    (hoff : fieldOffset? fts idx = some offset)
    (hvty : valTy v = .struct id) (hwf : Val.WellFormed env v)
    (hnewty : valTy newVal = fieldTy)
    (hnewwf : Val.WellFormed env newVal)
    (h : evalStructSet env id idx newVal v = .ok w) :
    valTy w = .struct id ∧ Val.WellFormed env w := by
  cases v with
  | struct vid fields =>
      simp only [valTy] at hvty
      injection hvty with hvid
      subst hvid
      have hFF := wellFormed_struct_fields hlook hwf
      have hb := wellFormedBool_complete env newVal hnewwf
      have hneq : (valTy newVal != fieldTy) = false := by
        simp [hnewty]
      unfold evalStructSet at h
      simp only [hlook, hoff, hfts, hneq, hb, bne_self_eq_false,
        Bool.not_true, Bool.false_eq_true, ↓reduceIte] at h
      cases hs : setAt fields idx newVal with
      | none => simp [hs] at h
      | some fields' =>
          simp only [hs] at h
          cases h
          exact ⟨rfl, Val.WellFormed.struct hlook
            (FieldsWellFormed.setAt_some hFF hfts hnewty hnewwf hs)⟩
  | _ => simp [valTy] at hvty

theorem evalArrayNew_ok_sound {env : TypeEnv} {elemTy : Ty} {elems : List Val}
    {w : Val} (h : evalArrayNew env elemTy elems = .ok w) :
    valTy w = .array elemTy ∧ Val.WellFormed env w := by
  unfold evalArrayNew at h
  split at h
  · rename_i hb
    cases h
    exact ⟨rfl, Val.WellFormed.arr
      (elemsWellFormedBool_sound env elemTy elems hb)⟩
  · cases h

theorem evalArrayLen_ok_sound {elemTy : Ty} {v w : Val}
    (hvty : valTy v = .array elemTy) (h : evalArrayLen elemTy v = .ok w) :
    valTy w = .u64 ∧ Val.WellFormed env w := by
  cases v with
  | arr te elems =>
      simp only [valTy] at hvty
      injection hvty with hte
      subst hte
      simp only [evalArrayLen] at h
      cases h
      exact ⟨rfl, Val.WellFormed.u64 _⟩
  | _ => simp [valTy] at hvty

theorem arrayGetAt_ok_sound {env : TypeEnv} {elemTy : Ty} {elems : List Val}
    {n : Int} {w : Val} (hE : ElemsWellFormed env elemTy elems)
    (h : arrayGetAt elems n = .ok w) :
    valTy w = elemTy ∧ Val.WellFormed env w := by
  unfold arrayGetAt at h
  split at h
  · cases h
  · split at h
    · split at h
      · rename_i hv
        cases h
        exact ElemsWellFormed.get? hE hv
      · cases h
    · cases h

theorem evalArrayGet_ok_sound {env : TypeEnv} {elemTy : Ty} {elems : List Val}
    {idx w : Val} (hE : ElemsWellFormed env elemTy elems)
    (h : evalArrayGet elemTy elems idx = .ok w) :
    valTy w = elemTy ∧ Val.WellFormed env w := by
  unfold evalArrayGet at h
  cases hi : valAsInt idx with
  | none => simp [hi] at h
  | some n =>
      simp only [hi] at h
      exact arrayGetAt_ok_sound hE h

theorem evalArraySet_ok_sound {env : TypeEnv} {elemTy : Ty} {elems : List Val}
    {idx val w : Val}
    (hE : ElemsWellFormed env elemTy elems)
    (hvalty : valTy val = elemTy) (hvalwf : Val.WellFormed env val)
    (h : evalArraySet env elemTy elems idx val = .ok w) :
    valTy w = .array elemTy ∧ Val.WellFormed env w := by
  have hb := wellFormedBool_complete env val hvalwf
  have hneq : (valTy val != elemTy) = false := by simp [hvalty]
  unfold evalArraySet at h
  cases hi : valAsInt idx with
  | none => simp [hi] at h
  | some n =>
      simp only [hi] at h
      split at h
      · cases h
      · split at h
        · simp only [hneq, hb, Bool.not_true, Bool.false_eq_true,
            ↓reduceIte] at h
          cases hs : setAt elems n.toNat val with
          | none => simp [hs] at h
          | some elems' =>
              simp only [hs] at h
              cases h
              exact ⟨rfl, Val.WellFormed.arr
                (ElemsWellFormed.setAt_some hE hs hvalty hvalwf)⟩
        · cases h

theorem evalEnumNew_ok_sound {env : TypeEnv} {id tag : Nat}
    {payload : List Val} {w : Val}
    (h : evalEnumNew env id tag payload = .ok w) :
    valTy w = .enum id ∧ Val.WellFormed env w := by
  unfold evalEnumNew at h
  cases hlook : env.enumVariants? id with
  | none => simp [hlook] at h
  | some variants =>
      simp only [hlook] at h
      cases hgt : variants[tag]? with
      | none => simp [hgt] at h
      | some payloadTys =>
          simp only [hgt] at h
          split at h
          · rename_i hb
            cases h
            exact ⟨rfl, Val.WellFormed.enum hlook hgt
              (fieldsWellFormedBool_sound env payloadTys payload hb)⟩
          · cases h

theorem evalEnumTag_ok_sound {env : TypeEnv} {id : Nat} {v w : Val}
    (hvty : valTy v = .enum id) (hwf : Val.WellFormed env v)
    (h : evalEnumTag env id v = .ok w) :
    valTy w = .i32 ∧ Val.WellFormed env w := by
  cases v with
  | enum vid tag payload =>
      simp only [valTy] at hvty
      injection hvty with hvid
      subst hvid
      cases hwf with
      | enum hlook hgt _ =>
          have hlt : tag < _ := List.getElem?_some_lt hgt
          unfold evalEnumTag at h
          simp [hlook, hlt, bne_self_eq_false] at h
          cases h
          exact ⟨rfl, Val.WellFormed.i32 _⟩
  | _ => simp [valTy] at hvty

theorem evalEnumPayload_ok_sound {env : TypeEnv} {id tag : Nat} {v : Val}
    {payload : List Val} {variants : List (List Ty)} {payloadTys : List Ty}
    (hlook : env.enumVariants? id = some variants)
    (hgt : variants[tag]? = some payloadTys)
    (hvty : valTy v = .enum id) (hwf : Val.WellFormed env v)
    (h : evalEnumPayload env id tag v = .ok payload) :
    TypedVals env payload payloadTys := by
  cases v with
  | enum vid rtag p =>
      simp only [valTy] at hvty
      injection hvty with hvid
      subst hvid
      obtain ⟨variants2, payloadTys2, hlook2, hgt2, hFF⟩ :=
        wellFormed_enum_inv hwf
      rw [hlook] at hlook2
      injection hlook2 with hvEq
      cases hvEq
      by_cases hEq : rtag = tag
      · subst rtag
        rw [hgt] at hgt2
        injection hgt2 with hpEq
        cases hpEq
        have hTV := hFF.toTypedVals
        unfold evalEnumPayload at h
        simp [hlook, hgt, bne_self_eq_false] at h
        split at h
        · cases h
          exact hTV
        · cases h
      · unfold evalEnumPayload at h
        simp [hlook, hgt, hEq, bne_self_eq_false] at h
  | _ => simp [valTy] at hvty

theorem evalEnumPayloadAt_ok_sound {env : TypeEnv} {id tag idx : Nat} {fieldTy : Ty}
    {v w : Val} {variants : List (List Ty)} {payloadTys : List Ty}
    (hlook : env.enumVariants? id = some variants)
    (hgt : variants[tag]? = some payloadTys)
    (hidx : payloadTys[idx]? = some fieldTy)
    (hvty : valTy v = .enum id) (hwf : Val.WellFormed env v)
    (h : evalEnumPayloadAt env id tag idx v = .ok w) :
    valTy w = fieldTy ∧ Val.WellFormed env w := by
  unfold evalEnumPayloadAt at h
  cases hep : evalEnumPayload env id tag v with
  | trap r => simp [hep] at h
  | ok payload =>
      simp only [hep] at h
      cases hget : payload[idx]? with
      | none => simp [hget] at h
      | some x =>
          simp only [hget] at h
          injection h with hxw
          subst hxw
          have hTV := evalEnumPayload_ok_sound hlook hgt hvty hwf hep
          obtain ⟨x', hx', hty, hwf'⟩ := TypedVals.get?_val hTV hidx
          rw [hget] at hx'
          injection hx' with hEq
          subst hEq
          exact ⟨hty, hwf'⟩

/-! ## Scalar operation soundness -/

theorem evalUnary_spec (env : TypeEnv) {op ty v rty}
    (ht : valTy v = ty) (hr : unaryResult op ty = some rty) :
    ∃ w, evalUnary op v = some w ∧ valTy w = rty ∧ Val.WellFormed env w := by
  cases op <;> cases ty <;> simp [unaryResult] at hr
  all_goals
    subst hr
    cases v <;> simp [valTy] at ht
    exact ⟨_, rfl, rfl, by constructor⟩

theorem evalBinary_spec (env : TypeEnv) {op ty a b rty}
    (ha : valTy a = ty) (hb : valTy b = ty)
    (hr : binaryResult op ty = some rty) :
    ∃ w, evalBinary op a b = some w ∧ valTy w = rty ∧ Val.WellFormed env w := by
  cases ty with
  | bool | struct _ | array _ | enum _ => simp [binaryResult] at hr
  | i32 =>
      simp [binaryResult] at hr
      subst hr
      cases a <;> simp [valTy] at ha
      cases b <;> simp [valTy] at hb
      exact ⟨_, rfl, rfl, by constructor⟩
  | i64 =>
      simp [binaryResult] at hr
      subst hr
      cases a <;> simp [valTy] at ha
      cases b <;> simp [valTy] at hb
      exact ⟨_, rfl, rfl, by constructor⟩
  | u32 =>
      simp [binaryResult] at hr
      subst hr
      cases a <;> simp [valTy] at ha
      cases b <;> simp [valTy] at hb
      exact ⟨_, rfl, rfl, by constructor⟩
  | u64 =>
      simp [binaryResult] at hr
      subst hr
      cases a <;> simp [valTy] at ha
      cases b <;> simp [valTy] at hb
      exact ⟨_, rfl, rfl, by constructor⟩

theorem evalCmp_spec (env : TypeEnv) {op ty a b rty}
    (ha : valTy a = ty) (hb : valTy b = ty)
    (hr : cmpResult op ty = some rty) :
    ∃ w, evalCmp op a b = some w ∧ valTy w = rty ∧ Val.WellFormed env w := by
  have hbool : rty = .bool := by
    cases op <;> cases ty <;> simp [cmpResult] at hr <;> subst hr <;> rfl
  subst hbool
  cases ty with
  | struct _ | array _ | enum _ => simp [cmpResult] at hr
  | bool =>
      cases a with
      | bool b1 =>
          cases b with
          | bool b2 =>
              cases op <;> simp [cmpResult] at hr
              · exact ⟨Val.bool (b1 == b2), by simp [evalCmp, valEq?], rfl, .bool _⟩
              · exact ⟨Val.bool (!(b1 == b2)), by simp [evalCmp, valEq?], rfl, .bool _⟩
              all_goals simp [cmpResult] at hr
          | _ => simp [valTy] at hb
      | _ => simp [valTy] at ha
  | i32 =>
      cases a with
      | i32 x =>
          cases b with
          | i32 y =>
              cases op
              · exact ⟨Val.bool (x == y), by simp [evalCmp, valEq?], rfl, .bool _⟩
              · exact ⟨Val.bool (!(x == y)), by simp [evalCmp, valEq?], rfl, .bool _⟩
              · exact ⟨Val.bool (decide (x.toInt < y.toInt)), by simp [evalCmp, valLt?], rfl, .bool _⟩
              · exact ⟨Val.bool (!decide (y.toInt < x.toInt)), by simp [evalCmp, valLt?], rfl, .bool _⟩
              · exact ⟨Val.bool (decide (y.toInt < x.toInt)), by simp [evalCmp, valLt?], rfl, .bool _⟩
              · exact ⟨Val.bool (!decide (x.toInt < y.toInt)), by simp [evalCmp, valLt?], rfl, .bool _⟩
          | _ => simp [valTy] at hb
      | _ => simp [valTy] at ha
  | i64 =>
      cases a with
      | i64 x =>
          cases b with
          | i64 y =>
              cases op
              · exact ⟨Val.bool (x == y), by simp [evalCmp, valEq?], rfl, .bool _⟩
              · exact ⟨Val.bool (!(x == y)), by simp [evalCmp, valEq?], rfl, .bool _⟩
              · exact ⟨Val.bool (decide (x.toInt < y.toInt)), by simp [evalCmp, valLt?], rfl, .bool _⟩
              · exact ⟨Val.bool (!decide (y.toInt < x.toInt)), by simp [evalCmp, valLt?], rfl, .bool _⟩
              · exact ⟨Val.bool (decide (y.toInt < x.toInt)), by simp [evalCmp, valLt?], rfl, .bool _⟩
              · exact ⟨Val.bool (!decide (x.toInt < y.toInt)), by simp [evalCmp, valLt?], rfl, .bool _⟩
          | _ => simp [valTy] at hb
      | _ => simp [valTy] at ha
  | u32 =>
      cases a with
      | u32 x =>
          cases b with
          | u32 y =>
              cases op
              · exact ⟨Val.bool (x == y), by simp [evalCmp, valEq?], rfl, .bool _⟩
              · exact ⟨Val.bool (!(x == y)), by simp [evalCmp, valEq?], rfl, .bool _⟩
              · exact ⟨Val.bool (decide (x.toNat < y.toNat)), by simp [evalCmp, valLt?], rfl, .bool _⟩
              · exact ⟨Val.bool (!decide (y.toNat < x.toNat)), by simp [evalCmp, valLt?], rfl, .bool _⟩
              · exact ⟨Val.bool (decide (y.toNat < x.toNat)), by simp [evalCmp, valLt?], rfl, .bool _⟩
              · exact ⟨Val.bool (!decide (x.toNat < y.toNat)), by simp [evalCmp, valLt?], rfl, .bool _⟩
          | _ => simp [valTy] at hb
      | _ => simp [valTy] at ha
  | u64 =>
      cases a with
      | u64 x =>
          cases b with
          | u64 y =>
              cases op
              · exact ⟨Val.bool (x == y), by simp [evalCmp, valEq?], rfl, .bool _⟩
              · exact ⟨Val.bool (!(x == y)), by simp [evalCmp, valEq?], rfl, .bool _⟩
              · exact ⟨Val.bool (decide (x.toNat < y.toNat)), by simp [evalCmp, valLt?], rfl, .bool _⟩
              · exact ⟨Val.bool (!decide (y.toNat < x.toNat)), by simp [evalCmp, valLt?], rfl, .bool _⟩
              · exact ⟨Val.bool (decide (y.toNat < x.toNat)), by simp [evalCmp, valLt?], rfl, .bool _⟩
              · exact ⟨Val.bool (!decide (x.toNat < y.toNat)), by simp [evalCmp, valLt?], rfl, .bool _⟩
          | _ => simp [valTy] at hb
      | _ => simp [valTy] at ha

/-! ## Pattern matching soundness -/

theorem bindTypesList_some_length (env : TypeEnv) :
    (tys : List Ty) → (ps : List Pattern) → (bts : List Ty) →
    Pattern.bindTypesList env tys ps = some bts → tys.length = ps.length := by
  intro tys ps bts h
  induction ps generalizing tys bts with
  | nil =>
      cases tys with
      | nil =>
          simp [Pattern.bindTypesList] at h
          subst bts
          rfl
      | cons _ _ => simp [Pattern.bindTypesList] at h
  | cons p ps ih =>
      cases tys with
      | nil => simp [Pattern.bindTypesList] at h
      | cons t ts =>
          simp only [Pattern.bindTypesList] at h
          cases ha : Pattern.bindTypes env t p with
          | none => simp [ha] at h
          | some a =>
              cases hb : Pattern.bindTypesList env ts ps with
              | none => simp [ha, hb] at h
              | some b =>
                  simp only [ha, hb, Option.some.injEq] at h
                  have hlen := ih ts b hb
                  simp [hlen]

/-- The semantic property guaranteed by matching a typed, well-formed value. -/
def MatchSound (env : TypeEnv) (bts : List Ty) : MatchResult → Prop
  | .matched vals => TypedVals env vals bts
  | .noMatch => True
  | .trapped _ => False

mutual
theorem matchPattern_sound (env : TypeEnv) : (ty : Ty) → (p : Pattern) → (v : Val) →
    (bts : List Ty) → Pattern.bindTypes env ty p = some bts →
    valTy v = ty → Val.WellFormed env v →
    MatchSound env bts (matchPattern env ty p v)
  | ty, .wildcard, v, bts, hbt, hvty, hwf => by
      unfold Pattern.bindTypes at hbt; simp only [Option.some.injEq] at hbt
      subst bts
      simp only [matchPattern, checkScrutinee_none ty v hvty hwf]
      unfold MatchSound
      exact TypedVals.nil
  | ty, .bind, v, bts, hbt, hvty, hwf => by
      unfold Pattern.bindTypes at hbt; simp only [Option.some.injEq] at hbt
      subst bts
      simp only [matchPattern, checkScrutinee_none ty v hvty hwf]
      unfold MatchSound
      exact TypedVals.cons hvty hwf TypedVals.nil
  | ty, .boolLit b, v, bts, hbt, hvty, hwf => by
      cases ty <;> simp [Pattern.bindTypes] at hbt
      subst bts
      cases v <;> simp [valTy] at hvty
      simp only [matchPattern]
      split
      · unfold MatchSound
        exact TypedVals.nil
      · trivial
  | ty, .i32Lit x, v, bts, hbt, hvty, hwf => by
      cases ty <;> simp [Pattern.bindTypes] at hbt
      subst bts
      cases v <;> simp [valTy] at hvty
      simp only [matchPattern]
      split
      · unfold MatchSound
        exact TypedVals.nil
      · trivial
  | ty, .i64Lit x, v, bts, hbt, hvty, hwf => by
      cases ty <;> simp [Pattern.bindTypes] at hbt
      subst bts
      cases v <;> simp [valTy] at hvty
      simp only [matchPattern]
      split
      · unfold MatchSound
        exact TypedVals.nil
      · trivial
  | ty, .u32Lit x, v, bts, hbt, hvty, hwf => by
      cases ty <;> simp [Pattern.bindTypes] at hbt
      subst bts
      cases v <;> simp [valTy] at hvty
      simp only [matchPattern]
      split
      · unfold MatchSound
        exact TypedVals.nil
      · trivial
  | ty, .u64Lit x, v, bts, hbt, hvty, hwf => by
      cases ty <;> simp [Pattern.bindTypes] at hbt
      subst bts
      cases v <;> simp [valTy] at hvty
      simp only [matchPattern]
      split
      · unfold MatchSound
        exact TypedVals.nil
      · trivial
  | ty, .structPat id subs, v, bts, hbt, hvty, hwf => by
      unfold Pattern.bindTypes at hbt
      cases ty with
      | struct tid =>
          cases hl : env.structFields? id with
          | none => simp [hl] at hbt
          | some fts =>
              simp only [hl] at hbt
              by_cases hEq : id = tid
              · subst hEq
                have hbt' : Pattern.bindTypesList env fts subs = some bts := by
                  simpa [hl] using hbt
                cases v with
                | struct vid fields =>
                    simp only [valTy] at hvty
                    injection hvty with hvid
                    subst vid
                    have hFF := wellFormed_struct_fields hl hwf
                    have hlenT : fts.length = subs.length :=
                      bindTypesList_some_length env fts subs bts hbt'
                    have hlenV : fields.length = fts.length :=
                      FieldsWellFormed.length hFF
                    have hlenEq : fields.length = subs.length :=
                      hlenV.trans hlenT
                    have hne1 : (id != id) = false := by simp
                    have hne2 : (fields.length != subs.length) = false := by
                      simp [hlenEq]
                    simp only [matchPattern, hne1, hne2, Bool.false_eq_true,
                      ↓reduceIte]
                    exact matchPatternList_sound env fts subs fields bts hbt'
                      (hFF.toTypedVals)
                | _ => simp [valTy] at hvty
              · have hEqb : (id == tid) = false := by
                  simpa [beq_eq_false_iff_ne] using hEq
                simp [hl, hEqb] at hbt
      | _ => simp [Pattern.bindTypes] at hbt
  | ty, .variantPat id tag subs, v, bts, hbt, hvty, hwf => by
      unfold Pattern.bindTypes at hbt
      cases ty with
      | enum tid =>
          cases hl : env.enumVariants? id with
          | none => simp [hl] at hbt
          | some variants =>
              simp only [hl] at hbt
              by_cases hEq : id = tid
              · subst hEq
                cases hv : variants[tag]? with
                | none => simp [hv] at hbt
                | some payloadTys =>
                    simp only [hv] at hbt
                    have hbt' : Pattern.bindTypesList env payloadTys subs = some bts := by
                      simpa [hl, hv] using hbt
                    cases v with
                    | enum vid rtag payload =>
                        simp only [valTy] at hvty
                        injection hvty with hvid
                        subst vid
                        obtain ⟨variants2, payloadTys2, hlook2, hgt2, hFF⟩ :=
                          wellFormed_enum_inv hwf
                        rw [hl] at hlook2
                        injection hlook2 with hvEq
                        cases hvEq
                        have hvalid : enumTagValid env id rtag = true :=
                          enumTagValid_true_of_wellFormed hwf
                        have hlenT : payloadTys.length = subs.length :=
                          bindTypesList_some_length env payloadTys subs bts hbt'
                        by_cases htag : rtag = tag
                        · rw [htag] at hgt2
                          rw [hv] at hgt2
                          injection hgt2 with hpEq
                          cases hpEq
                          have hlenP : payload.length = payloadTys.length :=
                            FieldsWellFormed.length hFF
                          have hlenEq : payload.length = subs.length :=
                            hlenP.trans hlenT
                          have hne1 : (id != id) = false := by simp
                          have hne2 : (rtag != tag) = false := by simp [htag]
                          have hne3 : (payload.length != subs.length) = false := by
                            simp [hlenEq]
                          simp only [matchPattern, hvalid, Bool.not_true,
                            Bool.false_eq_true, ↓reduceIte, hne1, hne2, hne3,
                            hl, hv]
                          exact matchPatternList_sound env payloadTys subs payload
                            bts hbt' hFF.toTypedVals
                        · have hneq : (rtag != tag) = true := by
                            simp [bne_iff_ne, htag]
                          have hne1 : (id != id) = false := by simp
                          simp only [matchPattern, hvalid, Bool.not_true,
                            Bool.false_eq_true, ↓reduceIte, hne1,
                            hl, hv, hneq]
                          trivial
                    | _ => simp [valTy] at hvty
              · have hEqb : (id == tid) = false := by
                  simpa [beq_eq_false_iff_ne] using hEq
                simp [hl, hEqb] at hbt
      | _ => simp [Pattern.bindTypes] at hbt
termination_by ty p v bts _ _ _ => sizeOf p

theorem matchPatternList_sound (env : TypeEnv) :
    (tys : List Ty) → (ps : List Pattern) → (vs : List Val) → (bts : List Ty) →
    Pattern.bindTypesList env tys ps = some bts → TypedVals env vs tys →
    MatchSound env bts (matchPatternList env vs ps)
  | [], [], [], bts, hbt, _ => by
      unfold Pattern.bindTypesList at hbt
      simp only [Option.some.injEq] at hbt
      subst bts
      unfold matchPatternList
      unfold MatchSound
      exact TypedVals.nil
  | [], [], _ :: _, _, _, htv => by
      cases htv
  | [], _ :: _, _, _, hbt, _ => by simp [Pattern.bindTypesList] at hbt
  | _ :: _, [], _, _, hbt, _ => by simp [Pattern.bindTypesList] at hbt
  | _ :: _, _ :: _, [], _, _, htv => by
      cases htv
  | t :: ts, p :: ps, v :: vs, bts, hbt, htv => by
      unfold Pattern.bindTypesList at hbt
      cases ha : Pattern.bindTypes env t p with
      | none => simp [ha] at hbt
      | some a =>
          cases hb : Pattern.bindTypesList env ts ps with
          | none => simp [ha, hb] at hbt
          | some b =>
              simp only [ha, hb, Option.some.injEq] at hbt
              subst bts
              cases htv with
              | cons hvty hwf htail =>
                  have h1 := matchPattern_sound env t p v a ha hvty hwf
                  have h1' : MatchSound env a (matchPattern env (valTy v) p v) := by
                    rw [hvty]
                    exact h1
                  unfold matchPatternList
                  unfold MatchSound at h1' ⊢
                  cases hres : matchPattern env (valTy v) p v with
                  | matched bs =>
                      simp only [hres] at h1' ⊢
                      have h2 := matchPatternList_sound env ts ps vs b hb htail
                      unfold MatchSound at h2
                      cases hres2 : matchPatternList env vs ps with
                      | matched bs' =>
                          simp only [hres2] at h2 ⊢
                          exact TypedVals.append h1' h2
                      | noMatch => simp [hres2] at h2 ⊢
                      | trapped r => simp [hres2] at h2
                  | noMatch => simp [hres] at h1' ⊢
                  | trapped r => simp [hres] at h1' 
termination_by tys ps vs bts _ _ => sizeOf ps
end

/-! ## Exhaustiveness soundness -/

theorem listIrrefutable_length (env : TypeEnv) :
    (tys : List Ty) → (ps : List Pattern) →
    Pattern.listIrrefutable env tys ps = true → tys.length = ps.length := by
  intro tys ps h
  induction ps generalizing tys with
  | nil =>
      cases tys with
      | nil => rfl
      | cons _ _ => simp [Pattern.listIrrefutable] at h
  | cons p ps ih =>
      cases tys with
      | nil => simp [Pattern.listIrrefutable] at h
      | cons t ts =>
          unfold Pattern.listIrrefutable at h
          simp only [Bool.and_eq_true] at h
          have hlen := ih ts h.2
          simp [hlen]

mutual
theorem irrefutable_match (env : TypeEnv) : (ty : Ty) → (p : Pattern) → (v : Val) →
    Pattern.irrefutable env ty p = true → valTy v = ty → Val.WellFormed env v →
    ∃ vals, matchPattern env ty p v = .matched vals
  | ty, .wildcard, v, _, hvty, hwf => by
      simp only [matchPattern, checkScrutinee_none ty v hvty hwf]
      exact ⟨[], rfl⟩
  | ty, .bind, v, _, hvty, hwf => by
      simp only [matchPattern, checkScrutinee_none ty v hvty hwf]
      exact ⟨[v], rfl⟩
  | ty, .boolLit _, _, hirr, _, _ => by
      simp [Pattern.irrefutable] at hirr
  | ty, .i32Lit _, _, hirr, _, _ => by
      simp [Pattern.irrefutable] at hirr
  | ty, .i64Lit _, _, hirr, _, _ => by
      simp [Pattern.irrefutable] at hirr
  | ty, .u32Lit _, _, hirr, _, _ => by
      simp [Pattern.irrefutable] at hirr
  | ty, .u64Lit _, _, hirr, _, _ => by
      simp [Pattern.irrefutable] at hirr
  | ty, .structPat id subs, v, hirr, hvty, hwf => by
      unfold Pattern.irrefutable at hirr
      cases ty with
      | struct tid =>
          cases hl : env.structFields? id with
          | none => simp [hl] at hirr
          | some fts =>
              simp only [hl] at hirr
              simp only [Bool.and_eq_true, beq_iff_eq] at hirr
              rcases hirr with ⟨hid, hsub⟩
              subst hid
              have hlenT := listIrrefutable_length env fts subs hsub
              cases v with
              | struct vid fields =>
                  simp only [valTy] at hvty
                  injection hvty with hvid
                  subst vid
                  have hFF := wellFormed_struct_fields hl hwf
                  have hlenV := FieldsWellFormed.length hFF
                  have hlenEq : fields.length = subs.length := hlenV.trans hlenT
                  obtain ⟨vals, hlist⟩ :=
                    listIrrefutable_match env fts subs fields hsub hFF.toTypedVals
                  have hne1 : (id != id) = false := by simp
                  have hne2 : (fields.length != subs.length) = false := by
                    simp [hlenEq]
                  simp only [matchPattern, hne1, hne2, Bool.false_eq_true,
                    ↓reduceIte]
                  exact ⟨vals, hlist⟩
              | _ => simp [valTy] at hvty
      | _ => simp [Pattern.irrefutable] at hirr
  | ty, .variantPat id tag subs, v, hirr, hvty, hwf => by
      unfold Pattern.irrefutable at hirr
      cases ty with
      | enum tid =>
          cases hl : env.enumVariants? id with
          | none => simp [hl] at hirr
          | some variants =>
              cases variants with
              | nil => simp [hl] at hirr
              | cons payloadTys rest =>
                  cases rest with
                  | cons _ _ => simp [hl] at hirr
                  | nil =>
                      simp only [hl] at hirr
                      simp only [Bool.and_eq_true, beq_iff_eq] at hirr
                      rcases hirr with ⟨⟨hid, htag⟩, hsub⟩
                      subst hid
                      subst htag
                      cases v with
                      | enum vid rtag payload =>
                          simp only [valTy] at hvty
                          injection hvty with hvid
                          subst vid
                          obtain ⟨variants2, payloadTys2, hl2, hgt2, hFF⟩ :=
                            wellFormed_enum_inv hwf
                          rw [hl] at hl2
                          injection hl2 with hvEq
                          cases hvEq
                          have hvalid : enumTagValid env id rtag = true :=
                            enumTagValid_true_of_wellFormed hwf
                          cases rtag with
                          | zero =>
                              injection hgt2 with hpEq
                              cases hpEq
                              have hlenT := listIrrefutable_length env payloadTys subs hsub
                              have hlenP := FieldsWellFormed.length hFF
                              have hlenEq : payload.length = subs.length :=
                                hlenP.trans hlenT
                              obtain ⟨vals, hlist⟩ :=
                                listIrrefutable_match env payloadTys subs payload
                                  hsub hFF.toTypedVals
                              have hne1 : (id != id) = false := by simp
                              have hne2 : (0 != 0) = false := by simp
                              have hne3 : (payload.length != subs.length) = false := by
                                simp [hlenEq]
                              simp only [matchPattern, hvalid, Bool.not_true,
                                Bool.false_eq_true, ↓reduceIte, hne1, hl,
                                hne2, hne3]
                              exact ⟨vals, hlist⟩
                          | succ rtag' =>
                              simp at hgt2
                      | _ => simp [valTy] at hvty
      | _ => simp [Pattern.irrefutable] at hirr
termination_by ty p v _ _ _ => sizeOf p

theorem listIrrefutable_match (env : TypeEnv) :
    (tys : List Ty) → (ps : List Pattern) → (vs : List Val) →
    Pattern.listIrrefutable env tys ps = true → TypedVals env vs tys →
    ∃ vals, matchPatternList env vs ps = .matched vals
  | [], [], [], _, _ => by
      simp only [matchPatternList]
      exact ⟨[], rfl⟩
  | [], [], _ :: _, _, htv => by cases htv
  | [], _ :: _, _, h, _ => by simp [Pattern.listIrrefutable] at h
  | _ :: _, [], _, h, _ => by simp [Pattern.listIrrefutable] at h
  | _ :: _, _ :: _, [], _, htv => by cases htv
  | t :: ts, p :: ps, v :: vs, hirr, htv => by
      unfold Pattern.listIrrefutable at hirr
      simp only [Bool.and_eq_true] at hirr
      cases htv with
      | cons hvty hwf htail =>
          obtain ⟨bs, hbs⟩ :=
            irrefutable_match env t p v hirr.1 hvty hwf
          have hbsv : matchPattern env (valTy v) p v = .matched bs := by
            rw [hvty]
            exact hbs
          obtain ⟨bs', hbs'⟩ :=
            listIrrefutable_match env ts ps vs hirr.2 htail
          unfold matchPatternList
          simp only [hbsv, hbs']
          exact ⟨bs ++ bs', rfl⟩
termination_by tys ps vs _ _ => sizeOf ps
end

theorem patternCoversTag_spec {env : TypeEnv} {id tag : Nat} {payloadTys : List Ty}
    {p : Pattern} (h : patternCoversTag env id tag payloadTys p = true) :
    ∃ subs, p = .variantPat id tag subs ∧
      Pattern.listIrrefutable env payloadTys subs = true := by
  cases p with
  | variantPat pid ptag subs =>
      simp only [patternCoversTag, Bool.and_eq_true, beq_iff_eq] at h
      rcases h with ⟨⟨hpid, hptag⟩, hirr⟩
      subst hpid
      subst hptag
      exact ⟨subs, rfl, hirr⟩
  | _ => simp [patternCoversTag] at h

theorem tagsCoveredAux_sound (env : TypeEnv) (id : Nat) (pats : List Pattern) :
    (start : Nat) → (variants : List (List Ty)) → (rel : Nat) →
    (payloadTys : List Ty) →
    tagsCoveredAux env id pats start variants = true →
    variants[rel]? = some payloadTys →
    ∃ p ∈ pats, patternCoversTag env id (start + rel) payloadTys p = true := by
  intro start variants rel payloadTys hcov hgt
  induction variants generalizing start rel with
  | nil => simp at hgt
  | cons hd rest ih =>
      unfold tagsCoveredAux at hcov
      simp only [Bool.and_eq_true] at hcov
      cases rel with
      | zero =>
          simp only [List.getElem?_cons_zero, Option.some.injEq] at hgt
          subst hgt
          have h0 : start + 0 = start := by omega
          rw [h0]
          exact exists_of_any_true hcov.1
      | succ rel' =>
          simp only [List.getElem?_cons_succ] at hgt
          obtain ⟨p, hp, hcovp⟩ := ih (start + 1) rel' hcov.2 hgt
          refine ⟨p, hp, ?_⟩
          have heq : start + (rel' + 1) = start + 1 + rel' := by omega
          rw [heq]
          exact hcovp

theorem tagsCovered_witness {env : TypeEnv} {id : Nat} {pats : List Pattern}
    {variants : List (List Ty)} {tag : Nat} {payloadTys : List Ty}
    (hcov : tagsCovered env id pats variants = true)
    (hgt : variants[tag]? = some payloadTys) :
    ∃ p ∈ pats, patternCoversTag env id tag payloadTys p = true := by
  unfold tagsCovered at hcov
  have h := tagsCoveredAux_sound env id pats 0 variants tag payloadTys hcov hgt
  have hz : 0 + tag = tag := Nat.zero_add tag
  rw [hz] at h
  exact h

theorem variantPattern_matches {env : TypeEnv} {id tag : Nat} {subs : List Pattern}
    {variants : List (List Ty)} {payloadTys : List Ty} {payload : List Val}
    (hlook : env.enumVariants? id = some variants)
    (hgt : variants[tag]? = some payloadTys)
    (hsub : Pattern.listIrrefutable env payloadTys subs = true)
    (hFF : FieldsWellFormed env payloadTys payload) :
    ∃ vals,
      matchPattern env (.enum id) (.variantPat id tag subs)
        (.enum id tag payload) = .matched vals := by
  have hvalid : enumTagValid env id tag = true :=
    enumTagValid_true_of_wellFormed
      (Val.WellFormed.enum hlook hgt hFF)
  have hlenT := listIrrefutable_length env payloadTys subs hsub
  have hlenP := FieldsWellFormed.length hFF
  have hlenEq : payload.length = subs.length := hlenP.trans hlenT
  obtain ⟨vals, hlist⟩ :=
    listIrrefutable_match env payloadTys subs payload hsub hFF.toTypedVals
  have hne1 : (id != id) = false := by simp
  have hne2 : (tag != tag) = false := by simp
  have hne3 : (payload.length != subs.length) = false := by simp [hlenEq]
  simp only [matchPattern, hvalid, Bool.not_true, Bool.false_eq_true,
    ↓reduceIte, hne1, hlook, hgt, hne2, hne3]
  exact ⟨vals, hlist⟩

/-- Soundness of conservative exhaustiveness: every well-formed value of the
scrutinee type matches at least one arm pattern. -/
theorem patternsExhaustive_sound {env : TypeEnv} {ty : Ty} {pats : List Pattern}
    {v : Val} (hex : PatternsExhaustive env ty pats = true)
    (hvty : valTy v = ty) (hwf : Val.WellFormed env v) :
    ∃ p ∈ pats, ∃ vals, matchPattern env ty p v = .matched vals := by
  unfold PatternsExhaustive at hex
  by_cases hany : pats.any (fun p => Pattern.irrefutable env ty p) = true
  · simp only [if_pos hany] at hex
    obtain ⟨p, hp, hirr⟩ := exists_of_any_true hany
    obtain ⟨vals, hm⟩ := irrefutable_match env ty p v hirr hvty hwf
    exact ⟨p, hp, vals, hm⟩
  · simp only [if_neg hany] at hex
    cases ty with
    | enum id =>
        cases hl : env.enumVariants? id with
        | none => simp [hl] at hex
        | some variants =>
            simp only [hl] at hex
            cases v with
            | enum vid tag payload =>
                simp only [valTy] at hvty
                injection hvty with hvid
                subst vid
                obtain ⟨variants2, payloadTys, hl2, hgt2, hFF⟩ :=
                  wellFormed_enum_inv hwf
                rw [hl] at hl2
                injection hl2 with hvEq
                cases hvEq
                obtain ⟨p, hp, hpcover⟩ := tagsCovered_witness hex hgt2
                obtain ⟨subs, hpEq, hsub⟩ := patternCoversTag_spec hpcover
                subst hpEq
                obtain ⟨vals, hm⟩ :=
                  variantPattern_matches hl hgt2 hsub hFF
                exact ⟨_, hp, vals, hm⟩
            | _ => simp [valTy] at hvty
    | bool =>
        simp only [Bool.and_eq_true] at hex
        cases v with
        | bool b =>
            have hanyb : pats.any (patternCoversBool b) = true := by
              cases b with
              | false => exact hex.2
              | true => exact hex.1
            obtain ⟨p, hp, hcover⟩ := exists_of_any_true hanyb
            have hpLit : ∃ b', p = .boolLit b' ∧ b = b' := by
              cases p with
              | boolLit b' =>
                  simp only [patternCoversBool] at hcover
                  have hEq : b = b' := by simpa using hcover
                  exact ⟨b', rfl, hEq⟩
              | _ => simp [patternCoversBool] at hcover
            obtain ⟨b', hpEq, hEq⟩ := hpLit
            subst hpEq
            subst hEq
            refine ⟨.boolLit b, hp, [], ?_⟩
            simp only [matchPattern]
            simp
        | _ => simp [valTy] at hvty
    | i32 => simp at hex
    | i64 => simp at hex
    | u32 => simp at hex
    | u64 => simp at hex
    | struct _ => simp at hex
    | array _ => simp at hex

theorem exists_arm_of_mem_map_fst {p : Pattern} {arms : List (Pattern × Nat)}
    (h : p ∈ arms.map (fun arm => arm.1)) :
    ∃ target, (p, target) ∈ arms := by
  induction arms with
  | nil => simp at h
  | cons arm rest ih =>
      rcases arm with ⟨q, t⟩
      simp only [List.map_cons, List.mem_cons] at h
      cases h with
      | inl hpq =>
          subst hpq
          exact ⟨t, by simp⟩
      | inr hrest =>
          obtain ⟨t', ht'⟩ := ih hrest
          exact ⟨t', by simp [ht']⟩

theorem execMatchArms_spec {env : TypeEnv} {ty : Ty} {scrutinee : Val}
    (hvty : valTy scrutinee = ty) (hwf : Val.WellFormed env scrutinee) :
    (arms : List (Pattern × Nat)) →
    (∀ arm ∈ arms, ∃ bts, Pattern.bindTypes env ty arm.1 = some bts) →
    (∃ p target vals, (p, target) ∈ arms ∧
      matchPattern env ty p scrutinee = .matched vals) →
    ∃ vals target p bts,
      execMatchArms env ty scrutinee arms = .matched vals target ∧
      (p, target) ∈ arms ∧
      Pattern.bindTypes env ty p = some bts ∧
      TypedVals env vals bts := by
  intro arms htyped hexists
  revert htyped hexists
  induction arms with
  | nil =>
      intro _ hexists
      rcases hexists with ⟨_, _, _, hmem, _⟩
      simp at hmem
  | cons arm rest ih =>
      intro htyped hexists
      rcases arm with ⟨p, t⟩
      obtain ⟨bts, hbt⟩ := htyped (p, t) (by simp)
      have hres := matchPattern_sound env ty p scrutinee bts hbt hvty hwf
      unfold MatchSound at hres
      cases hpm : matchPattern env ty p scrutinee with
      | matched bs =>
          rw [hpm] at hres
          refine ⟨bs, t, p, bts, ?_, by simp, hbt, hres⟩
          simp only [execMatchArms, hpm]
      | noMatch =>
          have htypedRest : ∀ a ∈ rest, ∃ bts, Pattern.bindTypes env ty a.1 = some bts := by
            intro a ha
            exact htyped a (by simp [ha])
          have hexistsRest : ∃ p' target vals, (p', target) ∈ rest ∧
              matchPattern env ty p' scrutinee = .matched vals := by
            rcases hexists with ⟨p', target', vals', hmem, hmat⟩
            simp only [List.mem_cons] at hmem
            cases hmem with
            | inl hEq =>
                injection hEq with hpEq htEq
                subst hpEq
                subst htEq
                rw [hpm] at hmat
                cases hmat
            | inr hmemRest =>
                exact ⟨p', target', vals', hmemRest, hmat⟩
          obtain ⟨vals, target, p', bts', hexec, hmem, hbt', hTV⟩ :=
            ih htypedRest hexistsRest
          refine ⟨vals, target, p', bts', ?_, by simp [hmem], hbt', hTV⟩
          simp only [execMatchArms, hpm]
          exact hexec
      | trapped r =>
          rw [hpm] at hres
          exact False.elim hres

theorem arr_inv {env : TypeEnv} {v : Val} {elemTy : Ty}
    (ht : valTy v = .array elemTy) (hwf : Val.WellFormed env v) :
    ∃ elems, v = .arr elemTy elems ∧ ElemsWellFormed env elemTy elems := by
  cases v with
  | arr te elems =>
      simp only [valTy] at ht
      injection ht with hte
      subst hte
      cases hwf with
      | arr hE => exact ⟨elems, rfl, hE⟩
  | _ => simp [valTy] at ht

theorem defaultVal_spec (env : TypeEnv) (fuel : Nat) :
    (∀ tys vs, defaultValList env fuel tys = some vs →
      vs.length = tys.length ∧ FieldsWellFormed env tys vs) ∧
    (∀ ty v, defaultVal env fuel ty = some v →
      valTy v = ty ∧ Val.WellFormed env v) := by
  induction fuel with
  | zero =>
      constructor
      · intro tys vs h
        cases tys with
        | nil =>
            simp [defaultValList] at h
            subst h
            exact ⟨rfl, FieldsWellFormed.nil⟩
        | cons t ts => simp [defaultValList] at h
      · intro ty v h
        cases ty <;> simp [defaultVal] at h
  | succ fuel ih =>
      rcases ih with ⟨ihList, ihVal⟩
      constructor
      · intro tys vs h
        cases tys with
        | nil =>
            simp [defaultValList] at h
            subst h
            exact ⟨rfl, FieldsWellFormed.nil⟩
        | cons t ts =>
            simp only [defaultValList] at h
            cases hv : defaultVal env fuel t with
            | none => simp [hv] at h
            | some v =>
                cases hvs : defaultValList env fuel ts with
                | none => simp [hv, hvs] at h
                | some vs' =>
                    simp [hv, hvs] at h
                    subst vs
                    obtain ⟨hvty, hvwf⟩ := ihVal t v hv
                    obtain ⟨hlen, hfw⟩ := ihList ts vs' hvs
                    exact ⟨by simp [hlen], FieldsWellFormed.cons hvty hvwf hfw⟩
      · intro ty v h
        cases ty with
        | bool =>
            simp [defaultVal] at h
            subst h
            exact ⟨rfl, Val.WellFormed.bool false⟩
        | i32 =>
            simp [defaultVal] at h
            subst h
            exact ⟨rfl, Val.WellFormed.i32 _⟩
        | i64 =>
            simp [defaultVal] at h
            subst h
            exact ⟨rfl, Val.WellFormed.i64 _⟩
        | u32 =>
            simp [defaultVal] at h
            subst h
            exact ⟨rfl, Val.WellFormed.u32 _⟩
        | u64 =>
            simp [defaultVal] at h
            subst h
            exact ⟨rfl, Val.WellFormed.u64 _⟩
        | array elem =>
            simp [defaultVal] at h
            subst h
            exact ⟨rfl, Val.WellFormed.arr (ElemsWellFormed.nil elem)⟩
        | struct id =>
            simp only [defaultVal] at h
            cases hlook : env.structFields? id with
            | none => simp [hlook] at h
            | some fts =>
                cases hlist : defaultValList env fuel fts with
                | none => simp [hlook, hlist] at h
                | some fs =>
                    simp [hlook, hlist] at h
                    subst v
                    obtain ⟨_, hfw⟩ := ihList fts fs hlist
                    exact ⟨rfl, Val.WellFormed.struct hlook hfw⟩
        | enum id =>
            simp only [defaultVal] at h
            cases hvar : env.enumVariants? id with
            | none => simp [hvar] at h
            | some variants =>
                cases h0 : variants[0]? with
                | none => simp [hvar, h0] at h
                | some pts =>
                    cases hlist : defaultValList env fuel pts with
                    | none => simp [hvar, h0, hlist] at h
                    | some payload =>
                        simp [hvar, h0, hlist] at h
                        subst v
                        obtain ⟨_, hfw⟩ := ihList pts payload hlist
                        exact ⟨rfl, Val.WellFormed.enum hvar h0 hfw⟩

theorem State.wellTyped_running {P : Program} {pc : Nat}
    {stack locals : List Val} {s : List Ty}
    (hpc : pc < P.code.size)
    (hst : P.stackTypes[pc]? = some s)
    (hs : TypedVals P.env stack s)
    (hl : TypedVals P.env locals P.localTys) :
    State.WellTyped P (.running pc stack locals) :=
  ⟨hpc, ⟨s, hst, hs⟩, hl⟩

/-! ## Instruction safety, progress, and preservation -/

theorem instr_safe {P : Program} {pc : Nat} {instr : Instr} {s : List Ty}
    {stack locals : List Val}
    (hP : P.WellTyped)
    (ht : InstrTyped P pc instr s)
    (hs : TypedVals P.env stack s)
    (hl : TypedVals P.env locals P.localTys) :
    (∃ st', stepInstr P pc instr stack locals = some st') ∧
    (∀ st', stepInstr P pc instr stack locals = some st' →
      State.WellTyped P st') := by
  rcases hP with ⟨_, htypedCode, hcall⟩
  cases instr with
  | nop =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc .nop stack locals =
          some (.running (pc + 1) stack locals) := by simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hs hl
  | label id =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.label id) stack locals =
          some (.running (pc + 1) stack locals) := by simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hs hl
  | pushBool b =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushBool b) stack locals =
          some (.running (pc + 1) (.bool b :: stack) locals) := by simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.bool b) hs) hl
  | pushI32 v =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushI32 v) stack locals =
          some (.running (pc + 1) (.i32 v :: stack) locals) := by simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.i32 v) hs) hl
  | pushI64 v =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushI64 v) stack locals =
          some (.running (pc + 1) (.i64 v :: stack) locals) := by simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.i64 v) hs) hl
  | pushU32 v =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushU32 v) stack locals =
          some (.running (pc + 1) (.u32 v :: stack) locals) := by simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.u32 v) hs) hl
  | pushU64 v =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushU64 v) stack locals =
          some (.running (pc + 1) (.u64 v :: stack) locals) := by simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.u64 v) hs) hl
  | loadLocal idx ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hidx, hpc, hsty⟩ := ht
      obtain ⟨v, hvget, hvty, hvwf⟩ := TypedVals.get?_val hl hidx
      have hstep : stepInstr P pc (.loadLocal idx ty) stack locals =
          some (.running (pc + 1) (v :: stack) locals) := by
        simp [stepInstr, hvget]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hvty hvwf hs) hl
  | storeLocal idx ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hidx, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨locals', hset, hl'⟩ := TypedVals.setAt_some hl hidx hvty hvwf
      have hstep : stepInstr P pc (.storeLocal idx ty) stack locals =
          some (.running (pc + 1) rest locals') := by
        simp [stepInstr, hstackEq, hset]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hrest hl'
  | unary op ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, rty, hsEq, hres, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, _hvwf, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨w, heval, hwty, hwwf⟩ := evalUnary_spec P.env hvty hres
      have hstep : stepInstr P pc (.unary op ty) stack locals =
          some (.running (pc + 1) (w :: rest) locals) := by
        simp [stepInstr, hstackEq, heval]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hwty hwwf hrest) hl
  | binary op ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, rty, hsEq, hres, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v2, rest1, hstackEq, hv2ty, _hwf2, hrest1⟩ := TypedVals.cons_inv hs
      obtain ⟨v1, rest, hrestEq, hv1ty, _hwf1, hrest⟩ := TypedVals.cons_inv hrest1
      have hstackEq2 : stack = v2 :: v1 :: rest := by rw [hstackEq, hrestEq]
      obtain ⟨w, heval, hwty, hwwf⟩ := evalBinary_spec P.env hv1ty hv2ty hres
      have hstep : stepInstr P pc (.binary op ty) stack locals =
          some (.running (pc + 1) (w :: rest) locals) := by
        simp [stepInstr, hstackEq2, heval]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hwty hwwf hrest) hl
  | cmp op ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, rty, hsEq, hres, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v2, rest1, hstackEq, hv2ty, _hwf2, hrest1⟩ := TypedVals.cons_inv hs
      obtain ⟨v1, rest, hrestEq, hv1ty, _hwf1, hrest⟩ := TypedVals.cons_inv hrest1
      have hstackEq2 : stack = v2 :: v1 :: rest := by rw [hstackEq, hrestEq]
      obtain ⟨w, heval, hwty, hwwf⟩ := evalCmp_spec P.env hv1ty hv2ty hres
      have hstep : stepInstr P pc (.cmp op ty) stack locals =
          some (.running (pc + 1) (w :: rest) locals) := by
        simp [stepInstr, hstackEq2, heval]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hwty hwwf hrest) hl
  | assert =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, _hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases v <;> simp [valTy] at hvty
      rename_i b
      cases b with
      | true =>
          have hstep : stepInstr P pc .assert stack locals =
              some (.running (pc + 1) rest locals) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty hrest hl
      | false =>
          have hstep : stepInstr P pc .assert stack locals =
              some (.trapped .assertFailed) := by
            simp [stepInstr, hstackEq]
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
      have hstep : stepInstr P pc .dup stack locals =
          some (.running (pc + 1) (v :: v :: rest) locals) := by
        simp [stepInstr, hstackEq]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hvty hvwf (TypedVals.cons hvty hvwf hrest)) hl
  | pop =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨ty, tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, _hvty, _hvwf, hrest⟩ := TypedVals.cons_inv hs
      have hstep : stepInstr P pc .pop stack locals =
          some (.running (pc + 1) rest locals) := by
        simp [stepInstr, hstackEq]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hrest hl
  | jmp target =>
      simp only [InstrTyped, TargetAt] at ht
      obtain ⟨htgt, htsty⟩ := ht
      have hstep : stepInstr P pc (.jmp target) stack locals =
          some (.running target stack locals) := by simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running htgt htsty hs hl
  | jz target =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, htarget, hnext⟩ := ht
      obtain ⟨htgt, htsty⟩ := htarget
      obtain ⟨hpc, hsty⟩ := hnext
      have hs' : TypedVals P.env stack (.bool :: tail) := by
        rw [hsEq] at hs
        exact hs
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs'
      cases v <;> simp [valTy] at hvty
      rename_i b
      cases b with
      | false =>
          have hstep : stepInstr P pc (.jz target) stack locals =
              some (.running target rest locals) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running htgt htsty hrest hl
      | true =>
          have hstep : stepInstr P pc (.jz target) stack locals =
              some (.running (pc + 1) rest locals) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty hrest hl
  | jnz target =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, htarget, hnext⟩ := ht
      obtain ⟨htgt, htsty⟩ := htarget
      obtain ⟨hpc, hsty⟩ := hnext
      have hs' : TypedVals P.env stack (.bool :: tail) := by
        rw [hsEq] at hs
        exact hs
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs'
      cases v <;> simp [valTy] at hvty
      rename_i b
      cases b with
      | false =>
          have hstep : stepInstr P pc (.jnz target) stack locals =
              some (.running (pc + 1) rest locals) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty hrest hl
      | true =>
          have hstep : stepInstr P pc (.jnz target) stack locals =
              some (.running target rest locals) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running htgt htsty hrest hl
  | structNew id =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, fts, hlook, hsEq, hpc, hsty⟩ := ht
      subst s
      have hlen : fts.length ≤ stack.length := by
        rw [TypedVals.length hs]
        simp only [List.length_append]
        omega
      obtain ⟨fields, rest, hpop⟩ := popN_total fts.length stack hlen
      obtain ⟨argsLen, stackEq⟩ := popN_spec hpop
      have hparts : TypedVals P.env fields fts ∧ TypedVals P.env rest tail := by
        apply TypedVals.append_inv (xs := fields) (ys := rest)
          (ts1 := fts) (ts2 := tail)
        · rwa [← stackEq]
        · exact argsLen
      have hFF := TypedVals.fieldsWellFormed hparts.1
      have hlenEq : fields.length = fts.length := TypedVals.length hparts.1
      have hb := fieldsWellFormedBool_complete P.env fts fields hFF
      have heval : evalStructNew P.env id fields = .ok (.struct id fields) := by
        unfold evalStructNew
        simp [hlook, hlenEq, hb]
      have hstep : stepInstr P pc (.structNew id) stack locals =
          some (.running (pc + 1) (.struct id fields :: rest) locals) := by
        simp [stepInstr, hlook, hpop, heval]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.struct hlook hFF) hparts.2) hl
  | structGet id fieldIdx =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, fts, fieldTy, offset, hlook, hfts, hoff, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases hres : evalStructGet P.env id fieldIdx v with
      | ok w =>
          obtain ⟨hwty, hwwf⟩ :=
            evalStructGet_ok_sound hlook hfts hoff hvty hvwf hres
          have hstep : stepInstr P pc (.structGet id fieldIdx) stack locals =
              some (.running (pc + 1) (w :: rest) locals) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl
      | trap r =>
          have hstep : stepInstr P pc (.structGet id fieldIdx) stack locals =
              some (.trapped r) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | structSet id fieldIdx =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, fts, fieldTy, offset, hlook, hfts, hoff, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨newVal, rest1, hstackEq1, hnewty, hnewwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨v, rest, hrestEq, hvty, hvwf, hrest⟩ :=
        TypedVals.cons_inv hrest1
      have hstackEq : stack = newVal :: v :: rest := by
        rw [hstackEq1, hrestEq]
      cases hres : evalStructSet P.env id fieldIdx newVal v with
      | ok w =>
          obtain ⟨hwty, hwwf⟩ :=
            evalStructSet_ok_sound hlook hfts hoff hvty hvwf hnewty hnewwf hres
          have hstep : stepInstr P pc (.structSet id fieldIdx) stack locals =
              some (.running (pc + 1) (w :: rest) locals) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl
      | trap r =>
          have hstep : stepInstr P pc (.structSet id fieldIdx) stack locals =
              some (.trapped r) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | arrayNew elemTy len =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      have hlen : len ≤ stack.length := by
        rw [TypedVals.length hs]
        simp only [List.length_append, List.length_replicate]
        omega
      obtain ⟨elems, rest, hpop⟩ := popN_total len stack hlen
      obtain ⟨argsLen, stackEq⟩ := popN_spec hpop
      have hrepLen : elems.length = (List.replicate len elemTy).length := by
        simpa using argsLen
      have hparts : TypedVals P.env elems (List.replicate len elemTy) ∧
          TypedVals P.env rest tail := by
        apply TypedVals.append_inv (xs := elems) (ys := rest)
          (ts1 := List.replicate len elemTy) (ts2 := tail)
        · rwa [← stackEq]
        · exact hrepLen
      have hEW := TypedVals.elemsWellFormed_of_all hparts.1
        (fun x hx => mem_replicate_eq hx)
      have hb := elemsWellFormedBool_complete P.env elemTy elems hEW
      have heval : evalArrayNew P.env elemTy elems = .ok (.arr elemTy elems) := by
        unfold evalArrayNew
        simp [hb]
      have hstep : stepInstr P pc (.arrayNew elemTy len) stack locals =
          some (.running (pc + 1) (.arr elemTy elems :: rest) locals) := by
        simp [stepInstr, hpop, heval]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.arr hEW) hparts.2) hl
  | arrayLen elemTy =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases hres : evalArrayLen elemTy v with
      | ok w =>
          obtain ⟨hwty, hwwf⟩ := evalArrayLen_ok_sound hvty hres
          have hstep : stepInstr P pc (.arrayLen elemTy) stack locals =
              some (.running (pc + 1) (w :: rest) locals) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl
      | trap r =>
          have hstep : stepInstr P pc (.arrayLen elemTy) stack locals =
              some (.trapped r) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | arrayGet elemTy idxTy =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, _hidxint, hpc, hsty⟩ := ht
      subst s
      obtain ⟨idx, rest1, hstackEq, _hidxty, _idxwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨arr, rest, hrestEq, harrty, harrwf, hrest⟩ :=
        TypedVals.cons_inv hrest1
      have hstackEq2 : stack = idx :: arr :: rest := by
        rw [hstackEq, hrestEq]
      obtain ⟨elems, rfl, hE⟩ := arr_inv harrty harrwf
      cases hres : evalArrayGet elemTy elems idx with
      | ok w =>
          obtain ⟨hwty, hwwf⟩ := evalArrayGet_ok_sound hE hres
          have hstep : stepInstr P pc (.arrayGet elemTy idxTy) stack locals =
              some (.running (pc + 1) (w :: rest) locals) := by
            simp [stepInstr, hstackEq2, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl
      | trap r =>
          have hstep : stepInstr P pc (.arrayGet elemTy idxTy) stack locals =
              some (.trapped r) := by
            simp [stepInstr, hstackEq2, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | arraySet elemTy idxTy =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, _hidxint, hpc, hsty⟩ := ht
      subst s
      obtain ⟨val, rest1, hstackEq, hvalty, hvalwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨idx, rest2, hrestEq1, _hidxty, _idxwf, hrest2⟩ :=
        TypedVals.cons_inv hrest1
      obtain ⟨arr, rest, hrestEq2, harrty, harrwf, hrest⟩ :=
        TypedVals.cons_inv hrest2
      have hstackEq3 : stack = val :: idx :: arr :: rest := by
        rw [hstackEq, hrestEq1, hrestEq2]
      obtain ⟨elems, rfl, hE⟩ := arr_inv harrty harrwf
      cases hres : evalArraySet P.env elemTy elems idx val with
      | ok w =>
          obtain ⟨hwty, hwwf⟩ :=
            evalArraySet_ok_sound hE hvalty hvalwf hres
          have hstep : stepInstr P pc (.arraySet elemTy idxTy) stack locals =
              some (.running (pc + 1) (w :: rest) locals) := by
            simp [stepInstr, hstackEq3, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl
      | trap r =>
          have hstep : stepInstr P pc (.arraySet elemTy idxTy) stack locals =
              some (.trapped r) := by
            simp [stepInstr, hstackEq3, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | enumNew id tag =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, variants, payloadTys, hlook, hgt, hsEq, hpc, hsty⟩ := ht
      subst s
      have hlen : payloadTys.length ≤ stack.length := by
        rw [TypedVals.length hs]
        simp only [List.length_append]
        omega
      obtain ⟨payload, rest, hpop⟩ := popN_total payloadTys.length stack hlen
      obtain ⟨argsLen, stackEq⟩ := popN_spec hpop
      have hparts : TypedVals P.env payload payloadTys ∧
          TypedVals P.env rest tail := by
        apply TypedVals.append_inv (xs := payload) (ys := rest)
          (ts1 := payloadTys) (ts2 := tail)
        · rwa [← stackEq]
        · exact argsLen
      have hFF := TypedVals.fieldsWellFormed hparts.1
      have hb := fieldsWellFormedBool_complete P.env payloadTys payload hFF
      have heval : evalEnumNew P.env id tag payload = .ok (.enum id tag payload) := by
        unfold evalEnumNew
        simp [hlook, hgt, hb]
      have hstep : stepInstr P pc (.enumNew id tag) stack locals =
          some (.running (pc + 1) (.enum id tag payload :: rest) locals) := by
        simp [stepInstr, hlook, hgt, hpop, heval]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons rfl (Val.WellFormed.enum hlook hgt hFF) hparts.2) hl
  | enumTag id =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases hres : evalEnumTag P.env id v with
      | ok w =>
          obtain ⟨hwty, hwwf⟩ := evalEnumTag_ok_sound hvty hvwf hres
          have hstep : stepInstr P pc (.enumTag id) stack locals =
              some (.running (pc + 1) (w :: rest) locals) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl
      | trap r =>
          have hstep : stepInstr P pc (.enumTag id) stack locals =
              some (.trapped r) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | enumPayload id tag =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, variants, payloadTys, hlook, hgt, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases hres : evalEnumPayload P.env id tag v with
      | ok payload =>
          have hTV : TypedVals P.env payload payloadTys :=
            evalEnumPayload_ok_sound hlook hgt hvty hvwf hres
          have hstep : stepInstr P pc (.enumPayload id tag) stack locals =
              some (.running (pc + 1) (payload ++ rest) locals) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.append hTV hrest) hl
      | trap r =>
          have hstep : stepInstr P pc (.enumPayload id tag) stack locals =
              some (.trapped r) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | enumPayloadAt id tag idx =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, variants, payloadTys, fieldTy, hlook, hgt, hidx, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hvwf, hrest⟩ := TypedVals.cons_inv hs
      cases hres : evalEnumPayloadAt P.env id tag idx v with
      | ok w =>
          obtain ⟨hwty, hwwf⟩ :=
            evalEnumPayloadAt_ok_sound hlook hgt hidx hvty hvwf hres
          have hstep : stepInstr P pc (.enumPayloadAt id tag idx) stack locals =
              some (.running (pc + 1) (w :: rest) locals) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl
      | trap r =>
          have hstep : stepInstr P pc (.enumPayloadAt id tag idx) stack locals =
              some (.trapped r) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | matchArms scrutTy arms =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, hexh, harms⟩ := ht
      subst s
      obtain ⟨scrutinee, rest, hstackEq, hvty, hvwf, hrest⟩ :=
        TypedVals.cons_inv hs
      have hmemEx : ∃ p target vals, (p, target) ∈ arms ∧
          matchPattern P.env scrutTy p scrutinee = .matched vals := by
        obtain ⟨p, hpMap, vals, hmat⟩ :=
          patternsExhaustive_sound hexh hvty hvwf
        obtain ⟨target, hmem⟩ := exists_arm_of_mem_map_fst hpMap
        exact ⟨p, target, vals, hmem, hmat⟩
      have htypedArms : ∀ arm ∈ arms, ∃ bts,
          Pattern.bindTypes P.env scrutTy arm.1 = some bts := by
        intro arm harm
        obtain ⟨bts, hbt, _target⟩ := harms arm harm
        exact ⟨bts, hbt⟩
      obtain ⟨vals, target, p, bts, hexec, hmem, hbt, hTV⟩ :=
        execMatchArms_spec (env := P.env) (ty := scrutTy)
          (scrutinee := scrutinee) hvty hvwf arms htypedArms hmemEx
      obtain ⟨bts', hbt', htgt⟩ := harms (p, target) hmem
      have hbEq : bts' = bts := by
        rw [hbt] at hbt'
        injection hbt' with h
        exact h.symm
      subst hbEq
      have hstep : stepInstr P pc (.matchArms scrutTy arms) stack locals =
          some (.running target (vals ++ rest) locals) := by
        simp [stepInstr, hstackEq, hexec]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running htgt.1 htgt.2
        (TypedVals.append hTV hrest) hl
  | call f argTys retTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      have hlen : argTys.length ≤ stack.length := by
        rw [TypedVals.length hs]
        simp only [List.length_append]
        omega
      obtain ⟨args, rest, hpop⟩ := popN_total argTys.length stack hlen
      obtain ⟨argsLen, stackEq⟩ := popN_spec hpop
      have hparts : TypedVals P.env args argTys ∧ TypedVals P.env rest tail := by
        apply TypedVals.append_inv (xs := args) (ys := rest)
          (ts1 := argTys) (ts2 := tail)
        · rwa [← stackEq]
        · exact argsLen
      cases hres : P.callFn f argTys retTy args with
      | ok v =>
          obtain ⟨hresTy, hresWF⟩ := hcall f argTys retTy args hparts.1 v hres
          have hstep : stepInstr P pc (.call f argTys retTy) stack locals =
              some (.running (pc + 1) (v :: rest) locals) := by
            simp [stepInstr, hpop, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hresTy hresWF hparts.2) hl
      | trap r =>
          have hstep : stepInstr P pc (.call f argTys retTy) stack locals =
              some (.trapped r) := by
            simp [stepInstr, hpop, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | ret =>
      simp only [InstrTyped] at ht
      subst s
      obtain ⟨v, hstackEq, hvty, hvwf⟩ := TypedVals.singleton hs
      have hstep : stepInstr P pc .ret stack locals = some (.returned v) := by
        simp [stepInstr, hstackEq]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact ⟨hvty, hvwf⟩

theorem progress_running {P : Program} {pc : Nat} {stack locals : List Val}
    (hP : P.WellTyped)
    (hs : State.WellTyped P (.running pc stack locals)) :
    ∃ st', P.step (.running pc stack locals) = some st' := by
  rcases hs with ⟨hpc, ⟨s, hsty, hstack⟩, hloc⟩
  obtain ⟨instr, hcode⟩ := array_get?_some_of_lt P.code hpc
  have htyped : InstrTyped P pc instr s := hP.2.1 pc instr s hpc hcode hsty
  obtain ⟨st', hstepInstr⟩ := (instr_safe hP htyped hstack hloc).1
  exact ⟨st', by simp [Program.step, hcode, hstepInstr]⟩

/-- Progress: every well-typed running configuration can take a deterministic
step, possibly to an explicit trap state. -/
theorem progress {P : Program} {st : State}
    (hP : P.WellTyped) (hs : State.WellTyped P st)
    (hrun : ∃ pc stack locals, st = .running pc stack locals) :
    ∃ st', P.step st = some st' := by
  rcases hrun with ⟨pc, stack, locals, rfl⟩
  exact progress_running hP hs

/-- Preservation: every step from a well-typed configuration stays well typed
(running, returned, and explicitly trapped states are all well typed). -/
theorem preservation {P : Program} {st st' : State}
    (hP : P.WellTyped) (hs : State.WellTyped P st)
    (hstep : P.step st = some st') :
    State.WellTyped P st' := by
  cases st with
  | returned v => simp [Program.step] at hstep
  | trapped r => simp [Program.step] at hstep
  | running pc stack locals =>
      rcases hs with ⟨hpc, ⟨s, hsty, hstack⟩, hloc⟩
      obtain ⟨instr, hcode⟩ := array_get?_some_of_lt P.code hpc
      have htyped : InstrTyped P pc instr s := hP.2.1 pc instr s hpc hcode hsty
      have hstepInstr : stepInstr P pc instr stack locals = some st' := by
        simpa [Program.step, hcode] using hstep
      exact (instr_safe hP htyped hstack hloc).2 st' hstepInstr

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

/-! ## Representative aggregate/pattern operation corollaries -/

theorem struct_new_safe {P : Program} {pc : Nat} {id : Nat} {tail : List Ty}
    {stack locals : List Val} {fts : List Ty}
    (hP : P.WellTyped)
    (hlook : P.env.structFields? id = some fts)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.struct id :: tail))
    (hs : TypedVals P.env stack (fts ++ tail))
    (hl : TypedVals P.env locals P.localTys) :
    ∃ st', stepInstr P pc (.structNew id) stack locals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.structNew id) (fts ++ tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, fts, hlook, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem struct_get_safe {P : Program} {pc : Nat} {id idx : Nat} {tail : List Ty}
    {stack locals : List Val} {fts : List Ty} {fieldTy : Ty} {offset : Nat}
    (hP : P.WellTyped)
    (hlook : P.env.structFields? id = some fts)
    (hfts : fts[idx]? = some fieldTy)
    (hoff : fieldOffset? fts idx = some offset)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (fieldTy :: tail))
    (hs : TypedVals P.env stack (.struct id :: tail))
    (hl : TypedVals P.env locals P.localTys) :
    ∃ st', stepInstr P pc (.structGet id idx) stack locals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.structGet id idx) (.struct id :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, fts, fieldTy, offset, hlook, hfts, hoff, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem struct_set_safe {P : Program} {pc : Nat} {id idx : Nat} {tail : List Ty}
    {stack locals : List Val} {fts : List Ty} {fieldTy : Ty} {offset : Nat}
    (hP : P.WellTyped)
    (hlook : P.env.structFields? id = some fts)
    (hfts : fts[idx]? = some fieldTy)
    (hoff : fieldOffset? fts idx = some offset)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.struct id :: tail))
    (hs : TypedVals P.env stack (fieldTy :: .struct id :: tail))
    (hl : TypedVals P.env locals P.localTys) :
    ∃ st', stepInstr P pc (.structSet id idx) stack locals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.structSet id idx)
      (fieldTy :: .struct id :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, fts, fieldTy, offset, hlook, hfts, hoff, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem array_new_safe {P : Program} {pc : Nat} {elemTy : Ty} {len : Nat}
    {tail : List Ty} {stack locals : List Val}
    (hP : P.WellTyped)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.array elemTy :: tail))
    (hs : TypedVals P.env stack (List.replicate len elemTy ++ tail))
    (hl : TypedVals P.env locals P.localTys) :
    ∃ st', stepInstr P pc (.arrayNew elemTy len) stack locals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.arrayNew elemTy len)
      (List.replicate len elemTy ++ tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem array_len_safe {P : Program} {pc : Nat} {elemTy : Ty} {tail : List Ty}
    {stack locals : List Val}
    (hP : P.WellTyped)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.u64 :: tail))
    (hs : TypedVals P.env stack (.array elemTy :: tail))
    (hl : TypedVals P.env locals P.localTys) :
    ∃ st', stepInstr P pc (.arrayLen elemTy) stack locals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.arrayLen elemTy) (.array elemTy :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem array_get_safe {P : Program} {pc : Nat} {elemTy idxTy : Ty}
    {tail : List Ty} {stack locals : List Val}
    (hP : P.WellTyped)
    (hidx : idxTy.isInt = true)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (elemTy :: tail))
    (hs : TypedVals P.env stack (idxTy :: .array elemTy :: tail))
    (hl : TypedVals P.env locals P.localTys) :
    ∃ st', stepInstr P pc (.arrayGet elemTy idxTy) stack locals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.arrayGet elemTy idxTy)
      (idxTy :: .array elemTy :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hidx, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem array_set_safe {P : Program} {pc : Nat} {elemTy idxTy : Ty}
    {tail : List Ty} {stack locals : List Val}
    (hP : P.WellTyped)
    (hidx : idxTy.isInt = true)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.array elemTy :: tail))
    (hs : TypedVals P.env stack (elemTy :: idxTy :: .array elemTy :: tail))
    (hl : TypedVals P.env locals P.localTys) :
    ∃ st', stepInstr P pc (.arraySet elemTy idxTy) stack locals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.arraySet elemTy idxTy)
      (elemTy :: idxTy :: .array elemTy :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hidx, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem enum_new_safe {P : Program} {pc : Nat} {id tag : Nat}
    {tail : List Ty} {stack locals : List Val}
    {variants : List (List Ty)} {payloadTys : List Ty}
    (hP : P.WellTyped)
    (hlook : P.env.enumVariants? id = some variants)
    (hgt : variants[tag]? = some payloadTys)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.enum id :: tail))
    (hs : TypedVals P.env stack (payloadTys ++ tail))
    (hl : TypedVals P.env locals P.localTys) :
    ∃ st', stepInstr P pc (.enumNew id tag) stack locals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.enumNew id tag) (payloadTys ++ tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, variants, payloadTys, hlook, hgt, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem enum_tag_safe {P : Program} {pc : Nat} {id : Nat} {tail : List Ty}
    {stack locals : List Val}
    (hP : P.WellTyped)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.i32 :: tail))
    (hs : TypedVals P.env stack (.enum id :: tail))
    (hl : TypedVals P.env locals P.localTys) :
    ∃ st', stepInstr P pc (.enumTag id) stack locals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.enumTag id) (.enum id :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem enum_payload_safe {P : Program} {pc : Nat} {id tag : Nat}
    {tail : List Ty} {stack locals : List Val}
    {variants : List (List Ty)} {payloadTys : List Ty}
    (hP : P.WellTyped)
    (hlook : P.env.enumVariants? id = some variants)
    (hgt : variants[tag]? = some payloadTys)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (payloadTys ++ tail))
    (hs : TypedVals P.env stack (.enum id :: tail))
    (hl : TypedVals P.env locals P.localTys) :
    ∃ st', stepInstr P pc (.enumPayload id tag) stack locals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.enumPayload id tag) (.enum id :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, variants, payloadTys, hlook, hgt, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem enum_payload_at_safe {P : Program} {pc : Nat} {id tag idx : Nat}
    {tail : List Ty} {stack locals : List Val}
    {variants : List (List Ty)} {payloadTys : List Ty} {fieldTy : Ty}
    (hP : P.WellTyped)
    (hlook : P.env.enumVariants? id = some variants)
    (hgt : variants[tag]? = some payloadTys)
    (hidx : payloadTys[idx]? = some fieldTy)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (fieldTy :: tail))
    (hs : TypedVals P.env stack (.enum id :: tail))
    (hl : TypedVals P.env locals P.localTys) :
    ∃ st', stepInstr P pc (.enumPayloadAt id tag idx) stack locals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.enumPayloadAt id tag idx) (.enum id :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, variants, payloadTys, fieldTy, hlook, hgt, hidx, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem assert_safe {P : Program} {pc : Nat} {tail : List Ty}
    {stack locals : List Val}
    (hP : P.WellTyped)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some tail)
    (hs : TypedVals P.env stack (.bool :: tail))
    (hl : TypedVals P.env locals P.localTys) :
    ∃ st', stepInstr P pc .assert stack locals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc .assert (.bool :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem match_arms_safe {P : Program} {pc : Nat} {scrutTy : Ty}
    {arms : List (Pattern × Nat)} {tail : List Ty}
    {stack locals : List Val}
    (hP : P.WellTyped)
    (hexh : PatternsExhaustive P.env scrutTy
      (arms.map (fun arm => arm.1)) = true)
    (harms : ∀ arm ∈ arms, ∃ bts,
      Pattern.bindTypes P.env scrutTy arm.1 = some bts ∧
      TargetAt P arm.2 (bts ++ tail))
    (hs : TypedVals P.env stack (scrutTy :: tail))
    (hl : TypedVals P.env locals P.localTys) :
    ∃ st', stepInstr P pc (.matchArms scrutTy arms) stack locals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.matchArms scrutTy arms) (scrutTy :: tail) := by
    simp only [InstrTyped]
    exact ⟨tail, rfl, hexh, harms⟩
  have hsafe := instr_safe hP ht hs hl
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

/-! ## Concrete trap and matching corollaries -/

theorem struct_get_oob_traps :
    evalStructGet sampleEnv 0 2 sampleStruct = .trap .invalidField := by
  rfl

theorem struct_get_wrong_id_traps :
    evalStructGet sampleEnv 1 0 sampleStruct = .trap .invalidField := by
  rfl

theorem struct_set_oob_traps :
    evalStructSet sampleEnv 0 2 (.i64 (BitVec.ofInt 64 1)) sampleStruct =
      .trap .invalidField := by
  rfl

theorem array_get_oob_traps :
    evalArrayGet .i32 [.i32 (BitVec.ofInt 32 4)]
      (.u64 (BitVec.ofNat 64 1)) = .trap .bounds := by
  rfl

theorem array_get_negative_traps :
    evalArrayGet .i32 [.i32 (BitVec.ofInt 32 4)]
      (.i64 (BitVec.ofInt 64 (-1))) = .trap .bounds := by
  rfl

theorem array_set_oob_traps :
    evalArraySet sampleEnv .i32 [.i32 (BitVec.ofInt 32 4)]
      (.u64 (BitVec.ofNat 64 1)) (.i32 (BitVec.ofInt 32 9)) =
      .trap .bounds := by
  rfl

theorem enum_new_invalid_tag_traps :
    evalEnumNew sampleEnv 1 9 [] = .trap .invalidTag := by
  rfl

theorem enum_tag_invalid_traps :
    evalEnumTag sampleEnv 1 (.enum 1 9 []) = .trap .invalidTag := by
  rfl

theorem enum_payload_mismatch_traps :
    evalEnumPayload sampleEnv 1 0 someI32 = .trap .invalidTag := by
  rfl

theorem match_invalid_enum_tag_traps :
    matchPattern sampleEnv (.enum 1) .wildcard (.enum 1 9 []) =
      .trapped .invalidTag := by
  rfl

theorem match_nonexhaustive_no_match :
    execMatchArms sampleEnv .bool (.bool true) [(.boolLit false, 0)] =
      .noMatch := by
  rfl

theorem match_second_arm_selected :
    execMatchArms sampleEnv .bool (.bool true)
      [(.boolLit false, 0), (.boolLit true, 4)] = .matched [] 4 := by
  rfl

theorem enum_exhaustive_patterns_check :
    PatternsExhaustive sampleEnv (.enum 1)
      [.variantPat 1 0 [], .variantPat 1 1 [.bind],
       .variantPat 1 2 [.bind, .bind]] = true := by
  rfl

theorem enum_missing_variant_not_exhaustive :
    PatternsExhaustive sampleEnv (.enum 1)
      [.variantPat 1 0 [], .variantPat 1 1 [.bind]] = false := by
  rfl

theorem struct_program_returns_nine :
    runSteps structProgram 5 (.running 0 [] []) =
      .returned (.i64 (BitVec.ofInt 64 9)) := by
  rfl

end Lore.SemanticsAgg
