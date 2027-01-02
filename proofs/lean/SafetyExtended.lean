import SemanticsExtended

/-!
# Safety proofs for the extended Lore IR semantics

This file proves progress and preservation for `SemanticsExtended.Program`:
well-typed running configurations always take a deterministic step (to either a
running, returned, or explicitly trapped state), and every successful step
preserves well-typedness.  Trapping is explicit in `State.trapped (reason)`.

Scope and abstraction:
* Strings are byte payloads with derived lengths; `str_get` traps `.bounds`
  when the index is negative or at least the length.  The result type of
  `str_len`/`str_get` is `u32` as in the real IR (`BitVec.ofNat` truncates a
  length to 32 bits; lengths in the model are finite lists and no theorem
  claims anything about descriptors larger than `2^32 - 1`).
* Integer casts follow `evalCast`: checked casts trap `.castOverflow` outside
  the destination signed/unsigned range; unchecked casts wrap modulo the
  destination width (two's complement).  Casts are between the four integer
  types only.
* `f64` arithmetic delegates to Lean `Float` (trusted runtime primitive for
  IEEE-754 binary64 round-to-nearest).  There is no proof that `Float`
  operations match a hardware FPU bit-for-bit; comparisons, classification and
  negation are bit-exact functions of the 64-bit pattern.
* Arrays are immutable functional values with a well-formedness invariant
  carrying the element type.  `array_get`/`array_set` trap `.bounds` on
  negative or out-of-range indices; negative signed indices are traps.
* Function calls and builtins still use deterministic type-preserving oracles
  whose well-formedness is a premise of `Program.WellTyped`; actual frames,
  allocation, pointers/views, and the runtime implementation are out of scope.
-/

namespace Lore.SemanticsExt

/-! ## Basic list and typing lemmas -/

theorem TypedVals.length {vs ts} (h : TypedVals vs ts) :
    vs.length = ts.length := by
  induction h with
  | nil => rfl
  | cons _ _ _ ih => simp [ih]

theorem TypedVals.get?_val {vs ts} (h : TypedVals vs ts) {i : Nat} {t : Ty}
    (ht : ts[i]? = some t) :
    ∃ v, vs[i]? = some v ∧ valTy v = t ∧ Val.WellFormed v := by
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

theorem TypedVals.cons_inv {vs : List Val} {t : Ty} {ts : List Ty}
    (h : TypedVals vs (t :: ts)) :
    ∃ v rest, vs = v :: rest ∧ valTy v = t ∧ Val.WellFormed v ∧
      TypedVals rest ts := by
  cases h with
  | cons hv hwf htail => exact ⟨_, _, rfl, hv, hwf, htail⟩

theorem TypedVals.append_inv {xs ys : List Val} {ts1 ts2 : List Ty}
    (h : TypedVals (xs ++ ys) (ts1 ++ ts2))
    (hlen : xs.length = ts1.length) :
    TypedVals xs ts1 ∧ TypedVals ys ts2 := by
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

theorem TypedVals.setAt_some {vs ts} (h : TypedVals vs ts)
    {i : Nat} {v : Val} {t : Ty}
    (ht : ts[i]? = some t) (hv : valTy v = t) (hwf : Val.WellFormed v) :
    ∃ vs', setAt vs i v = some vs' ∧ TypedVals vs' ts := by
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

theorem TypedVals.singleton {vs : List Val} {t : Ty}
    (h : TypedVals vs [t]) :
    ∃ v, vs = [v] ∧ valTy v = t ∧ Val.WellFormed v := by
  cases h with
  | cons hv hwf htail =>
      cases htail
      exact ⟨_, rfl, hv, hwf⟩

theorem TypedVals.elemsWellFormed_of_all {vs : List Val} {ts : List Ty}
    (h : TypedVals vs ts) :
    ∀ {ty : Ty}, (∀ x ∈ ts, x = ty) → ElemsWellFormed ty vs := by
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

theorem ElemsWellFormed.get? {ty : Ty} {elems : List Val}
    (h : ElemsWellFormed ty elems) {i : Nat} {v : Val}
    (hv : elems[i]? = some v) :
    valTy v = ty ∧ Val.WellFormed v := by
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

theorem elemsWellFormed_setAt {ty : Ty} {elems : List Val}
    (h : ElemsWellFormed ty elems) {i : Nat} {val : Val} {elems' : List Val}
    (hset : setAt elems i val = some elems')
    (hvty : valTy val = ty) (hwf : Val.WellFormed val) :
    ElemsWellFormed ty elems' := by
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

/-! ## Operation soundness lemmas -/

theorem unaryResult_result {op ty rty} (h : unaryResult op ty = some rty) :
    rty = ty := by
  cases op <;> cases ty <;> simp [unaryResult] at h <;> subst h <;> rfl

theorem binaryResult_result {op ty rty} (h : binaryResult op ty = some rty) :
    rty = ty := by
  cases op <;> cases ty <;> simp [binaryResult, isF64BinOp] at h <;> subst h <;> rfl

theorem cmpResult_bool {op ty rty} (h : cmpResult op ty = some rty) :
    rty = .bool := by
  cases op <;> cases ty <;> simp [cmpResult] at h <;> subst h <;> rfl

theorem evalUnary_spec {op ty v rty}
    (ht : valTy v = ty) (hr : unaryResult op ty = some rty) :
    ∃ w, evalUnary op v = some w ∧ valTy w = rty ∧ Val.WellFormed w := by
  cases op <;> cases ty <;> simp [unaryResult] at hr
  all_goals
    subst hr
    cases v <;> simp [valTy] at ht
    exact ⟨_, rfl, rfl, by constructor⟩

theorem evalBinary_spec {op ty a b rty}
    (ha : valTy a = ty) (hb : valTy b = ty)
    (hr : binaryResult op ty = some rty) :
    ∃ w, evalBinary op a b = some w ∧ valTy w = rty ∧ Val.WellFormed w := by
  cases ty with
  | bool | str | array _ => simp [binaryResult] at hr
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
  | f64 =>
      have hrty : rty = .f64 := binaryResult_result hr
      subst hrty
      cases a with
      | f64 aBits =>
          cases b with
          | f64 bBits =>
              cases op <;> simp [binaryResult, isF64BinOp] at hr
              · exact ⟨.f64 (f64AddBits aBits bBits),
                  by simp [evalBinary, f64Binary?], rfl, .f64 _⟩
              · exact ⟨.f64 (f64SubBits aBits bBits),
                  by simp [evalBinary, f64Binary?], rfl, .f64 _⟩
              · exact ⟨.f64 (f64MulBits aBits bBits),
                  by simp [evalBinary, f64Binary?], rfl, .f64 _⟩
              · exact ⟨.f64 (f64DivBits aBits bBits),
                  by simp [evalBinary, f64Binary?], rfl, .f64 _⟩
              all_goals simp [binaryResult, isF64BinOp] at hr
          | bool _ => simp [valTy] at hb
          | i32 _ => simp [valTy] at hb
          | i64 _ => simp [valTy] at hb
          | u32 _ => simp [valTy] at hb
          | u64 _ => simp [valTy] at hb
          | str _ => simp [valTy] at hb
          | arr _ _ => simp [valTy] at hb
      | bool _ => simp [valTy] at ha
      | i32 _ => simp [valTy] at ha
      | i64 _ => simp [valTy] at ha
      | u32 _ => simp [valTy] at ha
      | u64 _ => simp [valTy] at ha
      | str _ => simp [valTy] at ha
      | arr _ _ => simp [valTy] at ha

theorem evalCmp_spec {op ty a b rty}
    (ha : valTy a = ty) (hb : valTy b = ty)
    (hr : cmpResult op ty = some rty) :
    ∃ w, evalCmp op a b = some w ∧ valTy w = rty ∧ Val.WellFormed w := by
  have hrbool := cmpResult_bool hr
  subst hrbool
  cases ty with
  | array _ => simp [cmpResult] at hr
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
  | f64 =>
      cases a with
      | f64 x =>
          cases b with
          | f64 y =>
              cases op
              · exact ⟨Val.bool (evalF64Cmp .eq x y), by simp [evalCmp], rfl, .bool _⟩
              · exact ⟨Val.bool (evalF64Cmp .ne x y), by simp [evalCmp], rfl, .bool _⟩
              · exact ⟨Val.bool (evalF64Cmp .lt x y), by simp [evalCmp], rfl, .bool _⟩
              · exact ⟨Val.bool (evalF64Cmp .le x y), by simp [evalCmp], rfl, .bool _⟩
              · exact ⟨Val.bool (evalF64Cmp .gt x y), by simp [evalCmp], rfl, .bool _⟩
              · exact ⟨Val.bool (evalF64Cmp .ge x y), by simp [evalCmp], rfl, .bool _⟩
          | _ => simp [valTy] at hb
      | _ => simp [valTy] at ha
  | str =>
      cases a with
      | str x =>
          cases b with
          | str y =>
              cases op
              · exact ⟨Val.bool (evalStrCmp .eq x y), by simp [evalCmp], rfl, .bool _⟩
              · exact ⟨Val.bool (evalStrCmp .ne x y), by simp [evalCmp], rfl, .bool _⟩
              · exact ⟨Val.bool (evalStrCmp .lt x y), by simp [evalCmp], rfl, .bool _⟩
              · exact ⟨Val.bool (evalStrCmp .le x y), by simp [evalCmp], rfl, .bool _⟩
              · exact ⟨Val.bool (evalStrCmp .gt x y), by simp [evalCmp], rfl, .bool _⟩
              · exact ⟨Val.bool (evalStrCmp .ge x y), by simp [evalCmp], rfl, .bool _⟩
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

theorem arr_inv {v : Val} {ty : Ty} (ht : valTy v = .array ty)
    (hwf : Val.WellFormed v) :
    ∃ elems, v = .arr ty elems ∧ ElemsWellFormed ty elems := by
  cases v with
  | arr te elems =>
      simp [valTy] at ht
      subst ht
      cases hwf with
      | arr hE => exact ⟨elems, rfl, hE⟩
  | bool _ => simp [valTy] at ht
  | i32 _ => simp [valTy] at ht
  | i64 _ => simp [valTy] at ht
  | u32 _ => simp [valTy] at ht
  | u64 _ => simp [valTy] at ht
  | f64 _ => simp [valTy] at ht
  | str _ => simp [valTy] at ht

theorem valAsInt_exists_of_isInt {v : Val} {ty : Ty}
    (ht : valTy v = ty) (hi : ty.isInt = true) :
    ∃ n : Int, valAsInt v = some n := by
  cases ty <;> simp [Ty.isInt] at hi
  all_goals
    cases v <;> simp [valTy] at ht
    exact ⟨_, rfl⟩

theorem encodeInt_sound {ty : Ty} {n : Int} {w : Val}
    (h : encodeInt ty n = some w) :
    valTy w = ty ∧ Val.WellFormed w := by
  cases ty <;> simp [encodeInt] at h
  all_goals
    subst h
    exact ⟨rfl, by constructor⟩

theorem evalCast_ok_sound {fromTy toTy : Ty} {checked : Bool} {v w : Val}
    (h : evalCast fromTy toTy checked v = .ok w) :
    valTy w = toTy ∧ Val.WellFormed w := by
  unfold evalCast at h
  split at h
  · cases h
  · split at h
    · cases h
    · split at h
      · cases h
      · split at h
        · rename_i w' heq
          cases h
          exact encodeInt_sound heq
        · cases h

theorem evalNarrowCast_ok_sound {fromTy toTy : Ty} {nk : NarrowKind}
    {checked : Bool} {v w : Val}
    (h : evalNarrowCast fromTy toTy nk checked v = .ok w) :
    valTy w = toTy ∧ Val.WellFormed w := by
  unfold evalNarrowCast at h
  split at h
  · cases h
  · split at h
    · cases h
    · split at h
      · cases h
      · split at h
        · rename_i w' heq
          cases h
          exact encodeInt_sound heq
        · cases h

theorem strGetAt_ok_sound {s : StrDesc} {n : Int} {w : Val}
    (h : strGetAt s n = .ok w) :
    valTy w = .u32 ∧ Val.WellFormed w := by
  unfold strGetAt at h
  split at h
  · cases h
  · split at h
    · split at h
      · rename_i byte _
        cases h
        exact ⟨rfl, by constructor⟩
      · cases h
    · cases h

theorem evalStrLen_ok_sound {v w : Val}
    (h : evalStrLen v = .ok w) :
    valTy w = .u32 ∧ Val.WellFormed w := by
  cases v <;> simp [evalStrLen] at h
  cases h
  exact ⟨rfl, by constructor⟩

theorem evalStrGet_ok_sound {str idx w : Val}
    (h : evalStrGet str idx = .ok w) :
    valTy w = .u32 ∧ Val.WellFormed w := by
  unfold evalStrGet at h
  split at h
  · rename_i s heqstr
    split at h
    · rename_i n _
      exact strGetAt_ok_sound h
    · cases h
  · cases h

theorem arrayGetAt_ok_sound {elems : List Val} {elemTy : Ty} {n : Int} {w : Val}
    (hE : ElemsWellFormed elemTy elems)
    (h : arrayGetAt elems n = .ok w) :
    valTy w = elemTy ∧ Val.WellFormed w := by
  unfold arrayGetAt at h
  split at h
  · cases h
  · split at h
    · split at h
      · rename_i v hvget
        cases h
        exact ElemsWellFormed.get? hE hvget
      · cases h
    · cases h

theorem evalArrayGet_ok_sound {elems : List Val} {elemTy : Ty} {idx w : Val}
    (hE : ElemsWellFormed elemTy elems)
    (h : evalArrayGet elems idx = .ok w) :
    valTy w = elemTy ∧ Val.WellFormed w := by
  unfold evalArrayGet at h
  split at h
  · rename_i n _
    exact arrayGetAt_ok_sound hE h
  · cases h

theorem evalArraySet_ok_sound {elemTy : Ty} {elems : List Val}
    {idx val w : Val}
    (hE : ElemsWellFormed elemTy elems)
    (hvalTy : valTy val = elemTy) (hvalWF : Val.WellFormed val)
    (h : evalArraySet elemTy elems idx val = .ok w) :
    valTy w = .array elemTy ∧ Val.WellFormed w := by
  unfold evalArraySet at h
  split at h
  · cases h
  · rename_i n _
    split at h
    · cases h
    · split at h
      · split at h
        · rename_i elems' hset
          cases h
          exact ⟨rfl, Val.WellFormed.arr
            (elemsWellFormed_setAt hE hset hvalTy hvalWF)⟩
        · cases h
      · cases h

/-! ## Program/state well-typedness and instruction safety -/

def State.wellTyped_running {P : Program} {pc : Nat}
    {stack locals globals : List Val} {s : List Ty}
    (hpc : pc < P.code.size)
    (hst : P.stackTypes[pc]? = some s)
    (hs : TypedVals stack s)
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    State.WellTyped P (.running pc stack locals globals) :=
  ⟨hpc, ⟨s, hst, hs⟩, hl, hg⟩

/-- One instruction is total on well-typed inputs and preserves
well-typedness of every result state, including explicit traps. -/
theorem instr_safe {P : Program} {pc : Nat} {instr : Instr} {s : List Ty}
    {stack locals globals : List Val}
    (hP : P.WellTyped)
    (ht : InstrTyped P pc instr s)
    (hs : TypedVals stack s)
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    (∃ st', stepInstr P pc instr stack locals globals = some st') ∧
    (∀ st', stepInstr P pc instr stack locals globals = some st' →
      State.WellTyped P st') := by
  rcases hP with ⟨_, _, hpCall, hpBuiltin⟩
  cases instr with
  | nop =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc .nop stack locals globals =
          some (.running (pc + 1) stack locals globals) := by simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hs hl hg
  | label id =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.label id) stack locals globals =
          some (.running (pc + 1) stack locals globals) := by simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hs hl hg
  | pushBool b =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushBool b) stack locals globals =
          some (.running (pc + 1) (.bool b :: stack) locals globals) := by
        simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons (v := .bool b) rfl (.bool b) hs) hl hg
  | pushI32 v =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushI32 v) stack locals globals =
          some (.running (pc + 1) (.i32 v :: stack) locals globals) := by
        simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons (v := .i32 v) rfl (.i32 v) hs) hl hg
  | pushI64 v =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushI64 v) stack locals globals =
          some (.running (pc + 1) (.i64 v :: stack) locals globals) := by
        simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons (v := .i64 v) rfl (.i64 v) hs) hl hg
  | pushU32 v =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushU32 v) stack locals globals =
          some (.running (pc + 1) (.u32 v :: stack) locals globals) := by
        simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons (v := .u32 v) rfl (.u32 v) hs) hl hg
  | pushU64 v =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushU64 v) stack locals globals =
          some (.running (pc + 1) (.u64 v :: stack) locals globals) := by
        simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons (v := .u64 v) rfl (.u64 v) hs) hl hg
  | pushF64 bits =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushF64 bits) stack locals globals =
          some (.running (pc + 1) (.f64 bits :: stack) locals globals) := by
        simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons (v := .f64 bits) rfl (.f64 bits) hs) hl hg
  | pushStr str =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hpc, hsty⟩ := ht
      have hstep : stepInstr P pc (.pushStr str) stack locals globals =
          some (.running (pc + 1) (.str str :: stack) locals globals) := by
        simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons (v := .str str) rfl (.str str) hs) hl hg
  | loadLocal idx ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hidx, hpc, hsty⟩ := ht
      obtain ⟨v, hvget, hvty, hwf⟩ := TypedVals.get?_val hl hidx
      have hstep : stepInstr P pc (.loadLocal idx ty) stack locals globals =
          some (.running (pc + 1) (v :: stack) locals globals) := by
        simp [stepInstr, hvget]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hvty hwf hs) hl hg
  | storeLocal idx ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hidx, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hwf, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨locals', hset, hl'⟩ := TypedVals.setAt_some hl hidx hvty hwf
      have hstep : stepInstr P pc (.storeLocal idx ty) stack locals globals =
          some (.running (pc + 1) rest locals' globals) := by
        simp [stepInstr, hstackEq, hset]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hrest hl' hg
  | loadGlobal idx ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hidx, hpc, hsty⟩ := ht
      obtain ⟨v, hvget, hvty, hwf⟩ := TypedVals.get?_val hg hidx
      have hstep : stepInstr P pc (.loadGlobal idx ty) stack locals globals =
          some (.running (pc + 1) (v :: stack) locals globals) := by
        simp [stepInstr, hvget]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hvty hwf hs) hl hg
  | storeGlobal idx ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hidx, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hwf, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨globals', hset, hg'⟩ := TypedVals.setAt_some hg hidx hvty hwf
      have hstep : stepInstr P pc (.storeGlobal idx ty) stack locals globals =
          some (.running (pc + 1) rest locals globals') := by
        simp [stepInstr, hstackEq, hset]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hrest hl hg'
  | unary op ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, rty, hsEq, hres, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, _hwf, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨w, heval, hwty, hwwf⟩ := evalUnary_spec hvty hres
      have hstep : stepInstr P pc (.unary op ty) stack locals globals =
          some (.running (pc + 1) (w :: rest) locals globals) := by
        simp [stepInstr, hstackEq, heval]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hwty hwwf hrest) hl hg
  | binary op ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, rty, hsEq, hres, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v2, rest1, hstackEq, hv2ty, _hwf2, hrest1⟩ := TypedVals.cons_inv hs
      obtain ⟨v1, rest, hrestEq, hv1ty, _hwf1, hrest⟩ := TypedVals.cons_inv hrest1
      have hstackEq2 : stack = v2 :: v1 :: rest := by rw [hstackEq, hrestEq]
      obtain ⟨w, heval, hwty, hwwf⟩ := evalBinary_spec hv1ty hv2ty hres
      have hstep : stepInstr P pc (.binary op ty) stack locals globals =
          some (.running (pc + 1) (w :: rest) locals globals) := by
        simp [stepInstr, hstackEq2, heval]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hwty hwwf hrest) hl hg
  | cmp op ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, rty, hsEq, hres, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v2, rest1, hstackEq, hv2ty, _hwf2, hrest1⟩ := TypedVals.cons_inv hs
      obtain ⟨v1, rest, hrestEq, hv1ty, _hwf1, hrest⟩ := TypedVals.cons_inv hrest1
      have hstackEq2 : stack = v2 :: v1 :: rest := by rw [hstackEq, hrestEq]
      obtain ⟨w, heval, hwty, hwwf⟩ := evalCmp_spec hv1ty hv2ty hres
      have hstep : stepInstr P pc (.cmp op ty) stack locals globals =
          some (.running (pc + 1) (w :: rest) locals globals) := by
        simp [stepInstr, hstackEq2, heval]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hwty hwwf hrest) hl hg
  | strLen =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hwf, hrest⟩ := TypedVals.cons_inv hs
      cases v <;> simp [valTy] at hvty
      rename_i str
      have hstep : stepInstr P pc .strLen stack locals globals =
          some (.running (pc + 1)
            (.u32 (BitVec.ofNat 32 str.len) :: rest) locals globals) := by
        simp [stepInstr, hstackEq, evalStrLen]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons (v := .u32 (BitVec.ofNat 32 str.len))
          rfl (.u32 _) hrest) hl hg
  | strGet idxTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hidxint, hpc, hsty⟩ := ht
      subst s
      obtain ⟨idx, rest1, hstackEq, hidxty, _hidxwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨str, rest, hrestEq, hstrty, hstrwf, hrest⟩ :=
        TypedVals.cons_inv hrest1
      have hstackEq2 : stack = idx :: str :: rest := by rw [hstackEq, hrestEq]
      cases str <;> simp [valTy] at hstrty
      rename_i sdesc
      obtain ⟨n, hval⟩ := valAsInt_exists_of_isInt hidxty hidxint
      cases hres : strGetAt sdesc n with
      | ok w =>
          obtain ⟨hwty, hwwf⟩ := strGetAt_ok_sound hres
          have hstep : stepInstr P pc (.strGet idxTy) stack locals globals =
              some (.running (pc + 1) (w :: rest) locals globals) := by
            simp [stepInstr, hstackEq2, evalStrGet, hval, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl hg
      | trap r =>
          have hstep : stepInstr P pc (.strGet idxTy) stack locals globals =
              some (.trapped r) := by
            simp [stepInstr, hstackEq2, evalStrGet, hval, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | cast fromTy toTy checked =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, _hcast, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, _hvty, _hwf, hrest⟩ := TypedVals.cons_inv hs
      cases hres : evalCast fromTy toTy checked v with
      | ok w =>
          obtain ⟨hwty, hwwf⟩ := evalCast_ok_sound hres
          have hstep : stepInstr P pc (.cast fromTy toTy checked)
              stack locals globals =
              some (.running (pc + 1) (w :: rest) locals globals) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl hg
      | trap r =>
          have hstep : stepInstr P pc (.cast fromTy toTy checked)
              stack locals globals = some (.trapped r) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | narrowCast fromTy toTy nk checked =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, _hcast, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, _hvty, _hwf, hrest⟩ := TypedVals.cons_inv hs
      cases hres : evalNarrowCast fromTy toTy nk checked v with
      | ok w =>
          obtain ⟨hwty, hwwf⟩ := evalNarrowCast_ok_sound hres
          have hstep : stepInstr P pc (.narrowCast fromTy toTy nk checked)
              stack locals globals =
              some (.running (pc + 1) (w :: rest) locals globals) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl hg
      | trap r =>
          have hstep : stepInstr P pc (.narrowCast fromTy toTy nk checked)
              stack locals globals = some (.trapped r) := by
            simp [stepInstr, hstackEq, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | arrayNew elemTy len =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      have hlen : len ≤ stack.length := by
        rw [TypedVals.length hs]
        simp [List.length_append, List.length_replicate]
        omega
      obtain ⟨args, rest, hpop⟩ := popN_total len stack hlen
      obtain ⟨argsLen, stackEq⟩ := popN_spec hpop
      have argsLen' : args.length = (List.replicate len elemTy).length := by
        simpa using argsLen
      have hparts : TypedVals args (List.replicate len elemTy) ∧
          TypedVals rest tail := by
        apply TypedVals.append_inv
          (xs := args) (ys := rest)
          (ts1 := List.replicate len elemTy) (ts2 := tail)
        · rwa [← stackEq]
        · exact argsLen'
      have hEW : ElemsWellFormed elemTy args :=
        TypedVals.elemsWellFormed_of_all hparts.1
          (fun x hx => mem_replicate_eq hx)
      have hstep : stepInstr P pc (.arrayNew elemTy len)
          stack locals globals =
          some (.running (pc + 1) (.arr elemTy args :: rest)
            locals globals) := by
        simp [stepInstr, hpop]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons (v := .arr elemTy args) rfl
          (.arr hEW) hparts.2) hl hg
  | arrayLen elemTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hwf, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨elems, rfl, _hE⟩ := arr_inv hvty hwf
      have hstep : stepInstr P pc (.arrayLen elemTy) stack locals globals =
          some (.running (pc + 1)
            (.u64 (BitVec.ofNat 64 elems.length) :: rest) locals globals) := by
        simp [stepInstr, hstackEq]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons (v := .u64 (BitVec.ofNat 64 elems.length))
          rfl (.u64 _) hrest) hl hg
  | arrayGet elemTy idxTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hidxint, hpc, hsty⟩ := ht
      subst s
      obtain ⟨idx, rest1, hstackEq, hidxty, _hidxwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨arr, rest, hrestEq, harrty, harrwf, hrest⟩ :=
        TypedVals.cons_inv hrest1
      have hstackEq2 : stack = idx :: arr :: rest := by rw [hstackEq, hrestEq]
      obtain ⟨elems, rfl, hE⟩ := arr_inv harrty harrwf
      obtain ⟨n, hval⟩ := valAsInt_exists_of_isInt hidxty hidxint
      cases hres : arrayGetAt elems n with
      | ok w =>
          obtain ⟨hwty, hwwf⟩ := arrayGetAt_ok_sound hE hres
          have hstep : stepInstr P pc (.arrayGet elemTy idxTy)
              stack locals globals =
              some (.running (pc + 1) (w :: rest) locals globals) := by
            simp [stepInstr, hstackEq2, evalArrayGet, hval, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl hg
      | trap r =>
          have hstep : stepInstr P pc (.arrayGet elemTy idxTy)
              stack locals globals = some (.trapped r) := by
            simp [stepInstr, hstackEq2, evalArrayGet, hval, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | arraySet elemTy idxTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, _hidxint, hpc, hsty⟩ := ht
      subst s
      obtain ⟨val, rest1, hstackEq, hvalty, hvalwf, hrest1⟩ :=
        TypedVals.cons_inv hs
      obtain ⟨idx, rest2, hrestEq1, _hidxty, _hidxwf, hrest2⟩ :=
        TypedVals.cons_inv hrest1
      obtain ⟨arr, rest, hrestEq2, harrty, harrwf, hrest⟩ :=
        TypedVals.cons_inv hrest2
      have hstackEq3 : stack = val :: idx :: arr :: rest := by
        rw [hstackEq, hrestEq1, hrestEq2]
      obtain ⟨elems, rfl, hE⟩ := arr_inv harrty harrwf
      cases hres : evalArraySet elemTy elems idx val with
      | ok w =>
          obtain ⟨hwty, hwwf⟩ :=
            evalArraySet_ok_sound hE hvalty hvalwf hres
          have hstep : stepInstr P pc (.arraySet elemTy idxTy)
              stack locals globals =
              some (.running (pc + 1) (w :: rest) locals globals) := by
            simp [stepInstr, hstackEq3, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty
            (TypedVals.cons hwty hwwf hrest) hl hg
      | trap r =>
          have hstep : stepInstr P pc (.arraySet elemTy idxTy)
              stack locals globals = some (.trapped r) := by
            simp [stepInstr, hstackEq3, hres]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact trivial
  | dup =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨ty, tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hwf, hrest⟩ := TypedVals.cons_inv hs
      have hstep : stepInstr P pc .dup stack locals globals =
          some (.running (pc + 1) (v :: v :: rest) locals globals) := by
        simp [stepInstr, hstackEq]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hvty hwf (TypedVals.cons hvty hwf hrest)) hl hg
  | pop =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨ty, tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, _hvty, _hwf, hrest⟩ := TypedVals.cons_inv hs
      have hstep : stepInstr P pc .pop stack locals globals =
          some (.running (pc + 1) rest locals globals) := by
        simp [stepInstr, hstackEq]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty hrest hl hg
  | jmp target =>
      simp only [InstrTyped, TargetAt] at ht
      obtain ⟨htgt, htsty⟩ := ht
      have hstep : stepInstr P pc (.jmp target) stack locals globals =
          some (.running target stack locals globals) := by simp [stepInstr]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running htgt htsty hs hl hg
  | jz target =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, htarget, hnext⟩ := ht
      obtain ⟨htgt, htsty⟩ := htarget
      obtain ⟨hpc, hsty⟩ := hnext
      have hs' : TypedVals stack (.bool :: tail) := by
        rw [hsEq] at hs
        exact hs
      obtain ⟨v, rest, hstackEq, hvty, hwf, hrest⟩ := TypedVals.cons_inv hs'
      cases v <;> simp [valTy] at hvty
      rename_i b
      cases b with
      | false =>
          have hstep : stepInstr P pc (.jz target) stack locals globals =
              some (.running target rest locals globals) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running htgt htsty hrest hl hg
      | true =>
          have hstep : stepInstr P pc (.jz target) stack locals globals =
              some (.running (pc + 1) rest locals globals) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty hrest hl hg
  | jnz target =>
      simp only [InstrTyped] at ht
      obtain ⟨tail, hsEq, htarget, hnext⟩ := ht
      obtain ⟨htgt, htsty⟩ := htarget
      obtain ⟨hpc, hsty⟩ := hnext
      have hs' : TypedVals stack (.bool :: tail) := by
        rw [hsEq] at hs
        exact hs
      obtain ⟨v, rest, hstackEq, hvty, hwf, hrest⟩ := TypedVals.cons_inv hs'
      cases v <;> simp [valTy] at hvty
      rename_i b
      cases b with
      | false =>
          have hstep : stepInstr P pc (.jnz target) stack locals globals =
              some (.running (pc + 1) rest locals globals) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running hpc hsty hrest hl hg
      | true =>
          have hstep : stepInstr P pc (.jnz target) stack locals globals =
              some (.running target rest locals globals) := by
            simp [stepInstr, hstackEq]
          refine ⟨⟨_, hstep⟩, ?_⟩
          intro st' hst
          rw [hstep] at hst
          cases hst
          exact State.wellTyped_running htgt htsty hrest hl hg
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
      have hparts : TypedVals args argTys ∧ TypedVals rest tail := by
        apply TypedVals.append_inv (xs := args) (ys := rest)
          (ts1 := argTys) (ts2 := tail)
        · rwa [← stackEq]
        · exact argsLen
      obtain ⟨hresTy, hresWF⟩ := hpCall f argTys retTy args hparts.1
      have hstep : stepInstr P pc (.call f argTys retTy) stack locals globals =
          some (.running (pc + 1)
            (P.callFn f argTys retTy args :: rest) locals globals) := by
        simp [stepInstr, hpop]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hresTy hresWF hparts.2) hl hg
  | callBuiltin f argTys retTy =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hpc, hsty⟩ := ht
      subst s
      have hlen : argTys.length ≤ stack.length := by
        rw [TypedVals.length hs]
        simp only [List.length_append]
        omega
      obtain ⟨args, rest, hpop⟩ := popN_total argTys.length stack hlen
      obtain ⟨argsLen, stackEq⟩ := popN_spec hpop
      have hparts : TypedVals args argTys ∧ TypedVals rest tail := by
        apply TypedVals.append_inv (xs := args) (ys := rest)
          (ts1 := argTys) (ts2 := tail)
        · rwa [← stackEq]
        · exact argsLen
      obtain ⟨hresTy, hresWF⟩ := hpBuiltin f argTys retTy args hparts.1
      have hstep : stepInstr P pc (.callBuiltin f argTys retTy)
          stack locals globals =
          some (.running (pc + 1)
            (P.builtinFn f argTys retTy args :: rest) locals globals) := by
        simp [stepInstr, hpop]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hresTy hresWF hparts.2) hl hg
  | ret =>
      simp only [InstrTyped] at ht
      subst s
      obtain ⟨v, hstackEq, hvty, hwf⟩ := TypedVals.singleton hs
      have hstep : stepInstr P pc .ret stack locals globals =
          some (.returned v) := by
        simp [stepInstr, hstackEq]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact ⟨hvty, hwf⟩

theorem progress_running {P : Program} {pc : Nat}
    {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hs : State.WellTyped P (.running pc stack locals globals)) :
    ∃ st', P.step (.running pc stack locals globals) = some st' := by
  rcases hs with ⟨hpc, ⟨s, hsty, hstack⟩, hl, hg⟩
  obtain ⟨instr, hcode⟩ := array_get?_some_of_lt P.code hpc
  have htyped : InstrTyped P pc instr s := hP.2.1 pc instr s hpc hcode hsty
  obtain ⟨st', hstepInstr⟩ := (instr_safe hP htyped hstack hl hg).1
  exact ⟨st', by simp [Program.step, hcode, hstepInstr]⟩

/-- Progress: every well-typed running configuration can take a step,
possibly to an explicit trap state. -/
theorem progress {P : Program} {st : State}
    (hP : P.WellTyped) (hs : State.WellTyped P st)
    (hrun : ∃ pc stack locals globals, st = .running pc stack locals globals) :
    ∃ st', P.step st = some st' := by
  rcases hrun with ⟨pc, stack, locals, globals, rfl⟩
  exact progress_running hP hs

/-- Preservation: every step from a well-typed configuration stays well typed
(returned and explicitly trapped states are well typed). -/
theorem preservation {P : Program} {st st' : State}
    (hP : P.WellTyped) (hs : State.WellTyped P st)
    (hstep : P.step st = some st') :
    State.WellTyped P st' := by
  cases st with
  | returned v => simp [Program.step] at hstep
  | trapped r => simp [Program.step] at hstep
  | running pc stack locals globals =>
      rcases hs with ⟨hpc, ⟨s, hsty, hstack⟩, hl, hg⟩
      obtain ⟨instr, hcode⟩ := array_get?_some_of_lt P.code hpc
      have htyped : InstrTyped P pc instr s := hP.2.1 pc instr s hpc hcode hsty
      have hstepInstr : stepInstr P pc instr stack locals globals = some st' := by
        simpa [Program.step, hcode] using hstep
      exact (instr_safe hP htyped hstack hl hg).2 st' hstepInstr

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

/-! ## Representative operation corollaries -/

theorem str_len_safe {P : Program} {pc : Nat} {tail : List Ty}
    {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.u32 :: tail))
    (hs : TypedVals stack (.str :: tail))
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc .strLen stack locals globals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc .strLen (.str :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem str_get_safe {P : Program} {pc : Nat} {idxTy : Ty} {tail : List Ty}
    {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hidx : idxTy.isInt = true)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.u32 :: tail))
    (hs : TypedVals stack (idxTy :: .str :: tail))
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc (.strGet idxTy) stack locals globals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.strGet idxTy) (idxTy :: .str :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hidx, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem cast_safe {P : Program} {pc : Nat} {fromTy toTy : Ty}
    {checked : Bool} {tail : List Ty} {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hcast : castResult fromTy toTy = some toTy)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (toTy :: tail))
    (hs : TypedVals stack (fromTy :: tail))
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc (.cast fromTy toTy checked) stack locals globals =
      some st' ∧ State.WellTyped P st' := by
  have ht : InstrTyped P pc (.cast fromTy toTy checked) (fromTy :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hcast, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem narrow_cast_safe {P : Program} {pc : Nat} {fromTy toTy : Ty}
    {nk : NarrowKind} {checked : Bool} {tail : List Ty}
    {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hcast : narrowCastResult fromTy toTy nk = some toTy)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (toTy :: tail))
    (hs : TypedVals stack (fromTy :: tail))
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc (.narrowCast fromTy toTy nk checked) stack locals globals =
      some st' ∧ State.WellTyped P st' := by
  have ht : InstrTyped P pc (.narrowCast fromTy toTy nk checked)
      (fromTy :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hcast, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem f64_binary_safe {P : Program} {pc : Nat} {op : BinOp} {tail : List Ty}
    {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hop : isF64BinOp op = true)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.f64 :: tail))
    (hs : TypedVals stack (.f64 :: .f64 :: tail))
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc (.binary op .f64) stack locals globals = some st' ∧
      State.WellTyped P st' := by
  have hres : binaryResult op .f64 = some .f64 := by
    simp [binaryResult, hop]
  have ht : InstrTyped P pc (.binary op .f64) (.f64 :: .f64 :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, .f64, rfl, hres, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem f64_cmp_safe {P : Program} {pc : Nat} {op : CmpOp} {tail : List Ty}
    {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.bool :: tail))
    (hs : TypedVals stack (.f64 :: .f64 :: tail))
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc (.cmp op .f64) stack locals globals = some st' ∧
      State.WellTyped P st' := by
  have hres : cmpResult op .f64 = some .bool := by
    cases op <;> rfl
  have ht : InstrTyped P pc (.cmp op .f64) (.f64 :: .f64 :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, .bool, rfl, hres, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem array_new_safe {P : Program} {pc : Nat} {elemTy : Ty} {len : Nat}
    {tail : List Ty} {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.array elemTy :: tail))
    (hs : TypedVals stack (List.replicate len elemTy ++ tail))
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc (.arrayNew elemTy len) stack locals globals =
      some st' ∧ State.WellTyped P st' := by
  have ht : InstrTyped P pc (.arrayNew elemTy len)
      (List.replicate len elemTy ++ tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem array_get_safe {P : Program} {pc : Nat} {elemTy idxTy : Ty}
    {tail : List Ty} {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hidx : idxTy.isInt = true)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (elemTy :: tail))
    (hs : TypedVals stack (idxTy :: .array elemTy :: tail))
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc (.arrayGet elemTy idxTy) stack locals globals =
      some st' ∧ State.WellTyped P st' := by
  have ht : InstrTyped P pc (.arrayGet elemTy idxTy)
      (idxTy :: .array elemTy :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hidx, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem array_set_safe {P : Program} {pc : Nat} {elemTy idxTy : Ty}
    {tail : List Ty} {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hidx : idxTy.isInt = true)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.array elemTy :: tail))
    (hs : TypedVals stack (elemTy :: idxTy :: .array elemTy :: tail))
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc (.arraySet elemTy idxTy) stack locals globals =
      some st' ∧ State.WellTyped P st' := by
  have ht : InstrTyped P pc (.arraySet elemTy idxTy)
      (elemTy :: idxTy :: .array elemTy :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hidx, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

/-! ## Concrete executable trap and result lemmas -/

theorem str_get_oob_traps :
    evalStrGet (.str ⟨[104, 105]⟩) (.u64 (BitVec.ofNat 64 2)) =
      .trap .bounds := by
  rfl

theorem str_get_negative_traps :
    evalStrGet (.str ⟨[104, 105]⟩) (.i64 (BitVec.ofInt 64 (-1))) =
      .trap .bounds := by
  rfl

theorem checked_cast_overflow_traps :
    evalCast .i64 .i32 true (.i64 (BitVec.ofInt 64 2147483648)) =
      .trap .castOverflow := by
  rfl

theorem unchecked_cast_wraps :
    evalCast .i64 .i32 false (.i64 (BitVec.ofInt 64 2147483648)) =
      .ok (.i32 (BitVec.ofInt 32 (-2147483648))) := by
  rfl

theorem narrow_checked_overflow_traps :
    evalNarrowCast .i64 .u32 .u16 true (.i64 (BitVec.ofInt 64 65536)) =
      .trap .castOverflow := by
  rfl

theorem narrow_unchecked_wraps :
    evalNarrowCast .i64 .i32 .i8 false (.i64 (BitVec.ofInt 64 200)) =
      .ok (.i32 (BitVec.ofInt 32 (-56))) := by
  rfl

theorem array_get_oob_traps :
    evalArrayGet [.i32 (BitVec.ofInt 32 4)] (.u64 (BitVec.ofNat 64 1)) =
      .trap .bounds := by
  rfl

theorem array_get_negative_traps :
    evalArrayGet [.i32 (BitVec.ofInt 32 4)] (.i64 (BitVec.ofInt 64 (-1))) =
      .trap .bounds := by
  rfl

theorem f64_nan_cmp_eq_false :
    evalCmp .eq (.f64 (BitVec.ofNat 64 0x7ff8000000000000))
      (.f64 (BitVec.ofNat 64 0x7ff8000000000000)) = some (.bool false) := by
  rfl

theorem f64_nan_cmp_le_false :
    evalCmp .le (.f64 (BitVec.ofNat 64 0x7ff8000000000000))
      (.f64 (BitVec.ofNat 64 0x3ff0000000000000)) = some (.bool false) := by
  rfl

end Lore.SemanticsExt
