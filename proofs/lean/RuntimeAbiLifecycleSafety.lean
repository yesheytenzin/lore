import RuntimeAbi
import RuntimeAbiSafety
import RuntimeAbiLifecycle

/-!
# Machine-checked lifecycle/accounting contracts for `RuntimeAbiLifecycle`

This module proves the fail-closed contracts of the executable allocator and
handle-table transition models in `RuntimeAbiLifecycle.lean`:

* allocator success returns a 16-byte aligned payload, rounds `size == 0` to a
  16-byte capacity, adds the rounded capacity to `live_bytes`/`alloc_bytes`,
  updates `peak_live_bytes`, increments `alloc_count`, and preserves the heap
  accounting invariant; a freed same-capacity block is reused in place without
  bumping the cursor; null allocation failure leaves the state unchanged;
* freeing a live block subtracts its capacity from `live_bytes` and increments
  `free_count`; freeing an already-free block only increments
  `double_free_count`; freeing NULL is a no-op; invalid pointers fail closed;
  `lang_rt_str_free` succeeds only for an exact live block start and otherwise
  returns `-EINVAL` without touching state;
* handle token encoding/decoding round-trips universally for every valid v6
  handle, not only concrete guards; insertion preserves the table invariant and
  yields a token whose decoded handle acquires the inserted object; full/failed
  insertion is unchanged; acquisition succeeds only for a live entry with
  matching 31-bit generation and otherwise fails closed; release clears the
  entry and advances the slot generation modulo `2^31`, after which the
  released token is rejected by acquisition, while malformed/stale/wrong-object
  releases leave the table unchanged.

The scope remains the model boundary stated in `RuntimeAbiLifecycle.lean`: no
refinement of the assembly runtime, chunk geometry/free-list splitting/
coalescing/magazines/realloc, object refcounts/callbacks, table locking, memory
aliasing, or the kernel is claimed.
-/

namespace Lore.RuntimeAbiLifecycle

open Lore.RuntimeAbi

/-! ## Handle token encode/decode round-trip -/

/-- Low-order decomposition of the 20-bit v6 slot field. -/
theorem encodeHandleRaw_decomp (s g : Nat)
    (_hs : s < 1048576) (hg : g < 2 ^ 31) :
    encodeHandleRaw { gen := g, slot := s } =
      s % 4096 + g * 4096 + ((s / 4096) % 16) * (2 ^ 43) +
        ((s / 65536) % 16) * (2 ^ 47) := by
  unfold encodeHandleRaw handleBaseSlots handleExtShift handleExt2Shift handleGenMod
  dsimp
  rw [Nat.mod_eq_of_lt hg]

theorem decodeSlotRaw_encodeHandleRaw (s g : Nat)
    (hs : s < 1048576) (hg : g < 2 ^ 31) :
    decodeSlotRaw (encodeHandleRaw { gen := g, slot := s }) = s := by
  rw [encodeHandleRaw_decomp s g hs hg]
  unfold decodeSlotRaw handleBaseSlots handleExtShift handleExt2Shift
  generalize h0 : s % 4096 = s0
  generalize h1 : (s / 4096) % 16 = s1
  generalize h2 : (s / 65536) % 16 = s2
  have hsdec : s = s0 + s1 * 4096 + s2 * 65536 := by omega
  have hs0 : s0 < 4096 := by rw [← h0]; exact Nat.mod_lt _ (by decide)
  have hs1 : s1 < 16 := by rw [← h1]; exact Nat.mod_lt _ (by decide)
  have hs2 : s2 < 16 := by rw [← h2]; exact Nat.mod_lt _ (by decide)
  have hq1 :
      (s0 + g * 4096 + s1 * 8796093022208 + s2 * 140737488355328) / 4096 =
        g + s1 * 2147483648 + s2 * 34359738368 := by
    have hre :
        s0 + g * 4096 + s1 * 8796093022208 + s2 * 140737488355328 =
          s0 + 4096 * (g + s1 * 2147483648 + s2 * 34359738368) := by omega
    rw [hre, Nat.add_mul_div_left _ _ (by decide : 0 < 4096)]
    rw [Nat.div_eq_of_lt hs0]
    simp
  have hq2 :
      (s0 + g * 4096 + s1 * 8796093022208 + s2 * 140737488355328) /
          8796093022208 = s1 + s2 * 16 := by
    have hlow_lt : s0 + g * 4096 < 8796093022208 := by omega
    have hre :
        s0 + g * 4096 + s1 * 8796093022208 + s2 * 140737488355328 =
          (s0 + g * 4096) + 8796093022208 * (s1 + s2 * 16) := by omega
    rw [hre, Nat.add_mul_div_left _ _ (by decide : 0 < 8796093022208)]
    rw [Nat.div_eq_of_lt hlow_lt]
    simp
  have hq3 :
      (s0 + g * 4096 + s1 * 8796093022208 + s2 * 140737488355328) /
          140737488355328 = s2 := by
    have hlow_lt :
        s0 + g * 4096 + s1 * 8796093022208 < 140737488355328 := by omega
    have hre :
        s0 + g * 4096 + s1 * 8796093022208 + s2 * 140737488355328 =
          (s0 + g * 4096 + s1 * 8796093022208) +
            140737488355328 * s2 := by omega
    rw [hre, Nat.add_mul_div_left _ _ (by decide : 0 < 140737488355328)]
    rw [Nat.div_eq_of_lt hlow_lt]
    simp
  have hsel1 :
      ((s0 + g * 4096 + s1 * 8796093022208 + s2 * 140737488355328) /
          8796093022208) % 16 = s1 := by
    rw [hq2]
    have hre : s1 + s2 * 16 = s1 + 16 * s2 := by omega
    rw [hre, Nat.add_mul_mod_self_left]
    exact Nat.mod_eq_of_lt hs1
  have hsel2 :
      ((s0 + g * 4096 + s1 * 8796093022208 + s2 * 140737488355328) /
          140737488355328) % 16 = s2 := by
    rw [hq3]
    exact Nat.mod_eq_of_lt hs2
  have hmod :
      (s0 + g * 4096 + s1 * 8796093022208 + s2 * 140737488355328) % 4096 =
        s0 := by
    have hre :
        s0 + g * 4096 + s1 * 8796093022208 + s2 * 140737488355328 =
          s0 + 4096 * (g + s1 * 2147483648 + s2 * 34359738368) := by omega
    rw [hre, Nat.add_mul_mod_self_left]
    exact Nat.mod_eq_of_lt hs0
  rw [hsel1, hsel2, hmod, ← hsdec]

theorem decodeGenRaw_encodeHandleRaw (s g : Nat)
    (hs : s < 1048576) (hg : g < 2 ^ 31) :
    decodeGenRaw (encodeHandleRaw { gen := g, slot := s }) = g := by
  rw [encodeHandleRaw_decomp s g hs hg]
  unfold decodeGenRaw handleBaseSlots handleGenMod
  generalize h0 : s % 4096 = s0
  generalize h1 : (s / 4096) % 16 = s1
  generalize h2 : (s / 65536) % 16 = s2
  clear h1 h2
  have hs0 : s0 < 4096 := by rw [← h0]; exact Nat.mod_lt _ (by decide)
  have hq :
      (s0 + g * 4096 + s1 * 8796093022208 + s2 * 140737488355328) / 4096 =
        g + s1 * 2147483648 + s2 * 34359738368 := by
    have hre :
        s0 + g * 4096 + s1 * 8796093022208 + s2 * 140737488355328 =
          s0 + 4096 * (g + s1 * 2147483648 + s2 * 34359738368) := by omega
    rw [hre, Nat.add_mul_div_left _ _ (by decide : 0 < 4096)]
    rw [Nat.div_eq_of_lt hs0]
    simp
  have hmod :
      (g + s1 * 2147483648 + s2 * 34359738368) % 2147483648 = g := by
    have hre :
        g + s1 * 2147483648 + s2 * 34359738368 =
          g + 2147483648 * (s1 + s2 * 16) := by omega
    rw [hre, Nat.add_mul_mod_self_left]
    exact Nat.mod_eq_of_lt hg
  rw [hq, hmod]

/-- Universal valid-handle token round-trip (closes the concrete-guard-only
gap documented for `RuntimeAbi`): every handle in the v6 (generation, slot)
field range encodes to a token below `2^51` that decodes back to itself. -/
theorem decodeHandle_encodeHandleRaw {h : Handle} (hv : h.Valid) :
    decodeHandle (encodeHandleRaw h) = some h := by
  have hlt : encodeHandleRaw h < 2 ^ 51 := encodeHandleRaw_valid_lt hv
  have hg : h.gen < 2 ^ 31 := by
    have hv1 : h.gen < handleGenMod := hv.1
    unfold handleGenMod at hv1
    exact hv1
  have hs : h.slot < 1048576 := hv.2
  have hslot :
      decodeSlotRaw (encodeHandleRaw { gen := h.gen, slot := h.slot }) = h.slot :=
    decodeSlotRaw_encodeHandleRaw h.slot h.gen hs hg
  have hgen :
      decodeGenRaw (encodeHandleRaw { gen := h.gen, slot := h.slot }) = h.gen :=
    decodeGenRaw_encodeHandleRaw h.slot h.gen hs hg
  unfold decodeHandle
  rw [if_pos hlt]
  have hslot' : decodeSlotRaw (encodeHandleRaw h) = h.slot := by
    simpa using hslot
  have hgen' : decodeGenRaw (encodeHandleRaw h) = h.gen := by
    simpa using hgen
  rw [hslot', hgen']

theorem encodeHandleRaw_validDecode {h : Handle} (hv : h.Valid) :
    ∃ token, encodeHandle h = some token ∧
      token < 2 ^ 51 ∧ decodeHandle token = some h := by
  refine ⟨encodeHandleRaw h, encodeHandle_ok hv, encodeHandleRaw_valid_lt hv,
    decodeHandle_encodeHandleRaw hv⟩

/-! ## Handle-table helper lemmas -/

theorem firstAbsent_spec : ∀ (es : List HandleEntry) (slot : Nat),
    firstAbsent es = some slot →
    slot < es.length ∧ ∃ e, es[slot]? = some e ∧ e.present = false := by
  intro es
  induction es with
  | nil =>
      intro slot h
      simp [firstAbsent] at h
  | cons e es ih =>
      intro slot h
      unfold firstAbsent at h
      by_cases hpresent : e.present = false
      · simp [hpresent] at h
        subst h
        exact ⟨by simp, e, by simp, hpresent⟩
      · have hnot : (!e.present) = false := by
          cases hb : e.present <;> simp_all
        simp [hnot] at h
        cases hrec : firstAbsent es with
        | none => rw [hrec] at h; simp at h
        | some i =>
            rw [hrec] at h
            simp only [Option.some.injEq] at h
            subst h
            have ⟨hlt, e0, hget, hpres⟩ := ih i hrec
            refine ⟨?_, e0, ?_, hpres⟩
            · simp only [List.length_cons]; omega
            · rw [List.getElem?_cons_succ]
              exact hget

theorem firstAbsent_none_all_present : ∀ (es : List HandleEntry),
    firstAbsent es = none → ∀ e ∈ es, e.present = true := by
  intro es
  induction es with
  | nil => intro _ e he; simp at he
  | cons e es ih =>
      intro h x hx
      unfold firstAbsent at h
      by_cases hp : (!e.present) = true
      · simp [hp] at h
      · have hnp : e.present = true := by
          cases hb : e.present <;> simp_all
        simp only [hp, if_false] at h
        cases hrec : firstAbsent es with
        | none =>
            rw [hrec] at h
            simp only [Option.some.injEq] at h
            have hx' : x = e ∨ x ∈ es := by simpa using hx
            rcases hx' with rfl | hmem
            · exact hnp
            · exact ih hrec x hmem
        | some i => rw [hrec] at h; simp at h

theorem setEntryAt_length : ∀ (slot : Nat) (entry : HandleEntry)
    (es : List HandleEntry), slot < es.length →
    (setEntryAt slot entry es).length = es.length := by
  intro slot entry es
  induction es generalizing slot with
  | nil => intro h; simp only [List.length_nil] at h; omega
  | cons e es ih =>
      intro h
      unfold setEntryAt
      by_cases hs : slot = 0
      · simp [hs]
      · simp only [hs, if_false]
        have hlt : slot - 1 < es.length := by
          have : slot < es.length + 1 := h
          omega
        simp [ih (slot - 1) hlt]

theorem setEntryAt_getElem?_self : ∀ (slot : Nat) (entry : HandleEntry)
    (es : List HandleEntry), slot < es.length →
    (setEntryAt slot entry es)[slot]? = some entry := by
  intro slot entry es
  induction es generalizing slot with
  | nil => intro h; simp only [List.length_nil] at h; omega
  | cons e es ih =>
      intro h
      unfold setEntryAt
      by_cases hs : slot = 0
      · subst hs
        simp
      · simp only [hs, if_false]
        have hlt : slot - 1 < es.length := by
          have : slot < es.length + 1 := h
          omega
        by_cases hs1 : slot = 0
        · exact absurd hs1 hs
        · have hsucc : slot = (slot - 1) + 1 := by omega
          rw [hsucc, List.getElem?_cons_succ]
          exact ih (slot - 1) hlt

theorem setEntryAt_mem : ∀ (slot : Nat) (entry : HandleEntry)
    (es : List HandleEntry) (x : HandleEntry),
    x ∈ setEntryAt slot entry es → x = entry ∨ x ∈ es := by
  intro slot entry es
  induction es generalizing slot with
  | nil => intro x hx; simp [setEntryAt] at hx
  | cons e es ih =>
      intro x hx
      unfold setEntryAt at hx
      by_cases hs : slot = 0
      · simp [hs] at hx
        rcases hx with rfl | hmem
        · exact Or.inl rfl
        · exact Or.inr (List.mem_cons_of_mem e hmem)
      · simp only [hs, if_false] at hx
        rcases List.mem_cons.mp hx with rfl | hmem
        · exact Or.inr (by simp)
        · rcases ih (slot - 1) x hmem with rfl | hin
          · exact Or.inl rfl
          · exact Or.inr (List.mem_cons_of_mem e hin)

theorem growHandleCap_props {cap newCap : Nat}
    (h : growHandleCap cap = some newCap) :
    cap < newCap ∧ newCap ≤ handleMaxSlots := by
  unfold growHandleCap handleMaxSlots at h
  by_cases h0 : cap = 0
  · simp [h0] at h
    subst h
    subst h0
    refine ⟨by decide, by decide⟩
  · by_cases hlt : cap < 1048576
    · simp only [h0, if_false, hlt, if_true, Option.some.injEq] at h
      subst h
      have hmin : min (cap * 2) 1048576 ≤ 1048576 := Nat.min_le_right _ _
      have hstrict : cap < min (cap * 2) 1048576 := by
        by_cases h2 : cap * 2 ≤ 1048576
        · rw [Nat.min_eq_left h2]; omega
        · rw [Nat.min_eq_right (by omega)]; omega
      exact ⟨hstrict, hmin⟩
    · have hnot : ¬ cap < 1048576 := hlt
      simp [h0, hnot] at h

/-! ## Handle insert/acquire/release contracts -/

theorem mem_of_getElem? {α : Type} {l : List α} {i : Nat} {x : α}
    (h : l[i]? = some x) : x ∈ l := by
  induction l generalizing i with
  | nil => simp at h
  | cons y ys ih =>
      cases i with
      | zero =>
          simp only [List.getElem?_cons_zero, Option.some.injEq] at h
          subst h
          simp
      | succ i =>
          simp only [List.getElem?_cons_succ] at h
          exact List.mem_cons_of_mem y (ih h)

theorem getElem?_lt {α : Type} {l : List α} {i : Nat} {x : α}
    (h : l[i]? = some x) : i < l.length := by
  induction l generalizing i with
  | nil => simp at h
  | cons y ys ih =>
      cases i with
      | zero => simp
      | succ i =>
          simp only [List.getElem?_cons_succ] at h
          simp only [List.length_cons]
          exact Nat.succ_lt_succ (ih h)

theorem encodeHandle_some_eq {h : Handle} {token : Nat}
    (hget : encodeHandle h = some token) :
    token = encodeHandleRaw h ∧ h.Valid := by
  unfold encodeHandle at hget
  by_cases hv : h.gen < handleGenMod ∧ h.slot < handleMaxSlots
  · simp only [hv, if_true] at hget
    injection hget with hEq
    exact ⟨hEq.symm, hv⟩
  · simp [hv] at hget

theorem handleInsert_ok_props {t t' : HandleTable} {obj token : Nat}
    (ht : t.WellFormed) (h : handleInsert t obj = .ok token t') :
    t'.WellFormed ∧ token < 2 ^ 51 ∧
    ∃ hh : Handle, decodeHandle token = some hh ∧ hh.Valid ∧
      lookupHandle t'.cap t'.entries hh = some obj := by
  rcases ht with ⟨hcapMax, hcapShape, hlen, hgens⟩
  unfold handleInsert at h
  cases hfa : firstAbsent t.entries with
  | some slot =>
      simp only [hfa] at h
      cases hget : t.entries[slot]? with
      | none => simp [hget] at h
      | some e =>
          simp only [hget] at h
          cases henc : encodeHandle { gen := e.gen, slot := slot } with
          | none => simp [henc] at h
          | some tok =>
              simp only [henc] at h
              injection h with htok hstate
              subst htok
              subst hstate
              have hspec := firstAbsent_spec t.entries slot hfa
              have hslotLen : slot < t.entries.length := hspec.1
              have hmemE : e ∈ t.entries := mem_of_getElem? hget
              have hegen : e.gen < handleGenMod := hgens e hmemE
              have hh_valid : ({ gen := e.gen, slot := slot } : Handle).Valid := by
                unfold Handle.Valid
                refine ⟨hegen, ?_⟩
                show slot < handleMaxSlots
                omega
              have hencProps := encodeHandle_some_eq henc
              have htokEq : tok = encodeHandleRaw { gen := e.gen, slot := slot } :=
                hencProps.1
              have htokenLt : tok < 2 ^ 51 := by
                rw [htokEq]
                exact encodeHandleRaw_valid_lt hh_valid
              have hdec : decodeHandle tok = some { gen := e.gen, slot := slot } := by
                rw [htokEq]
                exact decodeHandle_encodeHandleRaw hh_valid
              have hnewEntry :
                  (setEntryAt slot
                    { e with present := true, objectId := obj } t.entries)[slot]? =
                      some { e with present := true, objectId := obj } := by
                exact setEntryAt_getElem?_self slot _ t.entries hslotLen
              have hlook :
                  lookupHandle t.cap
                    (setEntryAt slot
                      { e with present := true, objectId := obj } t.entries)
                    { gen := e.gen, slot := slot } = some obj := by
                have hcond : e.gen < handleGenMod ∧ slot < t.cap ∧
                    t.cap ≤ handleMaxSlots := by omega
                unfold lookupHandle
                simp only [hcond, if_true]
                rw [hnewEntry]
                simp
              refine ⟨⟨hcapMax, hcapShape, ?_, ?_⟩, htokenLt,
                { gen := e.gen, slot := slot }, hdec, hh_valid, ?_⟩
              · show (setEntryAt slot
                    { e with present := true, objectId := obj } t.entries).length =
                    t.cap
                rw [setEntryAt_length slot _ t.entries hslotLen, hlen]
              · intro x hx
                rcases setEntryAt_mem slot
                    { e with present := true, objectId := obj } t.entries x hx with
                  rfl | hxold
                · exact hegen
                · exact hgens x hxold
              · exact hlook
  | none =>
      simp only [hfa] at h
      cases hgrow : growHandleCap t.cap with
      | none => simp [hgrow] at h
      | some newCap =>
          simp only [hgrow] at h
          cases henc : encodeHandle { gen := 0, slot := t.cap } with
          | none => simp [henc] at h
          | some tok =>
              simp only [henc] at h
              injection h with htok hstate
              subst htok
              subst hstate
              have hgrowProps := growHandleCap_props hgrow
              have hcapLt : t.cap < newCap := hgrowProps.1
              have hnewMax : newCap ≤ handleMaxSlots := hgrowProps.2
              have hh_valid : ({ gen := 0, slot := t.cap } : Handle).Valid := by
                unfold Handle.Valid
                refine ⟨?_, ?_⟩
                · show (0 : Nat) < handleGenMod
                  decide
                · show t.cap < handleMaxSlots
                  omega
              have hencProps := encodeHandle_some_eq henc
              have htokEq : tok = encodeHandleRaw { gen := 0, slot := t.cap } :=
                hencProps.1
              have htokenLt : tok < 2 ^ 51 := by
                rw [htokEq]
                exact encodeHandleRaw_valid_lt hh_valid
              have hdec : decodeHandle tok = some { gen := 0, slot := t.cap } := by
                rw [htokEq]
                exact decodeHandle_encodeHandleRaw hh_valid
              have hentriesLen :
                  (t.entries ++ List.replicate (newCap - t.cap) emptyHandleEntry).length =
                    newCap := by
                rw [List.length_append, hlen, List.length_replicate]
                omega
              have hslotLen :
                  t.cap < (t.entries ++ List.replicate
                    (newCap - t.cap) emptyHandleEntry).length := by omega
              have hnewEntry :
                  (setEntryAt t.cap
                    { present := true, objectId := obj, gen := 0 }
                    (t.entries ++ List.replicate
                      (newCap - t.cap) emptyHandleEntry))[t.cap]? =
                      some { present := true, objectId := obj, gen := 0 } := by
                exact setEntryAt_getElem?_self t.cap _ _ hslotLen
              have hlook :
                  lookupHandle newCap
                    (setEntryAt t.cap
                      { present := true, objectId := obj, gen := 0 }
                      (t.entries ++ List.replicate
                        (newCap - t.cap) emptyHandleEntry))
                    { gen := 0, slot := t.cap } = some obj := by
                have hcond : (0 : Nat) < handleGenMod ∧ t.cap < newCap ∧
                    newCap ≤ handleMaxSlots := by
                  refine ⟨by decide, hcapLt, hnewMax⟩
                unfold lookupHandle
                simp only [hcond, if_true]
                rw [hnewEntry]
                simp
              refine ⟨⟨hnewMax, ?_, ?_, ?_⟩, htokenLt,
                { gen := 0, slot := t.cap }, hdec, hh_valid, ?_⟩
              · show newCap = 0 ∨ handleBaseSlots ≤ newCap
                by_cases h0 : t.cap = 0
                · have hgcap : newCap = handleBaseSlots := by
                    have hcopy := hgrow
                    unfold growHandleCap at hcopy
                    rw [h0] at hcopy
                    simp at hcopy
                    exact hcopy.symm
                  rw [hgcap]
                  exact Or.inr (Nat.le_refl _)
                · have hlt : t.cap < handleMaxSlots := by omega
                  have hgcap : newCap = min (t.cap * 2) handleMaxSlots := by
                    have hcopy := hgrow
                    unfold growHandleCap at hcopy
                    simp only [h0, if_false, hlt, if_true,
                      Option.some.injEq] at hcopy
                    exact hcopy.symm
                  rw [hgcap]
                  have hbase : handleBaseSlots ≤ t.cap := by
                    rcases hcapShape with hz | hb
                    · exact absurd hz h0
                    · exact hb
                  have hle : handleBaseSlots ≤
                      min (t.cap * 2) handleMaxSlots :=
                    Nat.le_min.mpr ⟨by omega, by decide⟩
                  exact Or.inr hle
              · show (setEntryAt t.cap
                    { present := true, objectId := obj, gen := 0 }
                    (t.entries ++ List.replicate
                      (newCap - t.cap) emptyHandleEntry)).length = newCap
                rw [setEntryAt_length _ _ _ hslotLen, hentriesLen]
              · intro x hx
                rcases setEntryAt_mem t.cap
                    { present := true, objectId := obj, gen := 0 }
                    (t.entries ++ List.replicate
                      (newCap - t.cap) emptyHandleEntry) x hx with
                  rfl | hxold
                · show (0 : Nat) < handleGenMod
                  decide
                · rcases List.mem_append.mp hxold with hxOld | hxRep
                  · exact hgens x hxOld
                  · have hmemRep := List.mem_replicate.mp hxRep
                    have hxEq : x = emptyHandleEntry := hmemRep.2
                    rw [hxEq]
                    show (0 : Nat) < handleGenMod
                    decide
              · exact hlook

theorem handleInsert_full_unchanged {t t' : HandleTable} {obj : Nat}
    (h : handleInsert t obj = .full t') : t' = t := by
  unfold handleInsert at h
  cases hfa : firstAbsent t.entries with
  | some slot =>
      simp only [hfa] at h
      cases hget : t.entries[slot]? with
      | none =>
          simp only [hget] at h
          injection h with ht
          exact ht.symm
      | some e =>
          simp only [hget] at h
          cases henc : encodeHandle { gen := e.gen, slot := slot } with
          | some tok => simp [henc] at h
          | none =>
              simp only [henc] at h
              injection h with ht
              exact ht.symm
  | none =>
      simp only [hfa] at h
      cases hgrow : growHandleCap t.cap with
      | none =>
          simp only [hgrow] at h
          injection h with ht
          exact ht.symm
      | some newCap =>
          simp only [hgrow] at h
          cases henc : encodeHandle { gen := 0, slot := t.cap } with
          | some tok => simp [henc] at h
          | none =>
              simp only [henc] at h
              injection h with ht
              exact ht.symm


theorem handleAcquire_ok_props {t t' : HandleTable} {token obj : Nat}
    (h : handleAcquire t token = .ok obj t') :
    t' = t ∧
    ∃ hh, decodeHandle token = some hh ∧ hh.Valid ∧
      ∃ e, t.entries[hh.slot]? = some e ∧ e.present = true ∧
        e.gen = hh.gen ∧ e.objectId = obj ∧
        lookupHandle t.cap t.entries hh = some obj := by
  unfold handleAcquire at h
  cases hd : decodeHandle token with
  | none => simp [hd] at h
  | some hh =>
      simp only [hd] at h
      cases hl : lookupHandle t.cap t.entries hh with
      | none => simp [hl] at h
      | some o =>
          simp only [hl] at h
          injection h with ho ht
          subst ho
          subst ht
          have hprops := lookupHandle_accept_props hl
          rcases hprops with ⟨hgen, _hslotCap, _hcapMax, hslotMax, e, hget,
            hpresent, hegen, hobj⟩
          exact ⟨rfl, hh, rfl, ⟨hgen, hslotMax⟩, e, hget, hpresent,
            hegen, hobj, hl⟩

theorem handleAcquire_invalid_unchanged {t t' : HandleTable} {token : Nat}
    (h : handleAcquire t token = .invalid t') : t' = t := by
  unfold handleAcquire at h
  cases hd : decodeHandle token with
  | none =>
      simp only [hd] at h
      injection h with ht
      exact ht.symm
  | some hh =>
      simp only [hd] at h
      cases hl : lookupHandle t.cap t.entries hh with
      | none =>
          simp only [hl] at h
          injection h with ht
          exact ht.symm
      | some obj => simp [hl] at h

theorem handleRelease_ok_token_stale {t t' : HandleTable} {token expected : Nat}
    (h : handleRelease t token expected = .ok t') :
    ∀ hh : Handle, decodeHandle token = some hh →
      lookupHandle t'.cap t'.entries hh = none := by
  unfold handleRelease at h
  cases hd : decodeHandle token with
  | none => simp [hd] at h
  | some hh0 =>
      simp only [hd] at h
      by_cases hcond : hh0.gen < handleGenMod ∧ hh0.slot < t.cap ∧
          t.cap ≤ handleMaxSlots
      · rw [if_pos hcond] at h
        cases hget : t.entries[hh0.slot]? with
        | none => simp [hget] at h
        | some e =>
            simp only [hget] at h
            by_cases he : e.present = true ∧ e.objectId = expected ∧
                e.gen = hh0.gen
            · rw [if_pos he] at h
              injection h with hstate
              subst hstate
              intro hh hdec
              have hhEq : hh = hh0 := by
                injection hdec with hEq
                exact hEq.symm
              subst hh
              have hslotLen : hh0.slot < t.entries.length := getElem?_lt hget
              have hnew := setEntryAt_getElem?_self hh0.slot
                (releasedEntry e) t.entries hslotLen
              unfold lookupHandle
              simp only [hcond, if_true]
              rw [hnew]
              unfold releasedEntry
              simp
            · rw [if_neg he] at h
              simp at h
      · rw [if_neg hcond] at h
        simp at h

theorem handleRelease_ok_props {t t' : HandleTable} {token expected : Nat}
    (ht : t.WellFormed) (h : handleRelease t token expected = .ok t') :
    t'.WellFormed ∧ t'.cap = t.cap ∧
      ∃ hh : Handle, ∃ e : HandleEntry,
        decodeHandle token = some hh ∧ hh.Valid ∧
        t.entries[hh.slot]? = some e ∧ e.present = true ∧
        e.objectId = expected ∧ e.gen = hh.gen ∧
        t'.entries[hh.slot]? = some (releasedEntry e) ∧
        lookupHandle t'.cap t'.entries hh = none := by
  have hstale0 := handleRelease_ok_token_stale h
  rcases ht with ⟨hcapMax, hcapShape, hlen, hgens⟩
  unfold handleRelease at h
  cases hd : decodeHandle token with
  | none => simp [hd] at h
  | some hh =>
      simp only [hd] at h
      have hstale := hstale0 hh hd
      by_cases hcond : hh.gen < handleGenMod ∧ hh.slot < t.cap ∧
          t.cap ≤ handleMaxSlots
      · rw [if_pos hcond] at h
        cases hget : t.entries[hh.slot]? with
        | none => simp [hget] at h
        | some e =>
            simp only [hget] at h
            by_cases he : e.present = true ∧ e.objectId = expected ∧
                e.gen = hh.gen
            · rw [if_pos he] at h
              injection h with hstate
              subst hstate
              have hslotLen : hh.slot < t.entries.length := by omega
              have hhValid : hh.Valid := ⟨hcond.1, by omega⟩
              have hnewLen : (setEntryAt hh.slot (releasedEntry e)
                  t.entries).length = t.cap := by
                rw [setEntryAt_length hh.slot _ t.entries hslotLen, hlen]
              have hnewGet : (setEntryAt hh.slot (releasedEntry e)
                  t.entries)[hh.slot]? = some (releasedEntry e) :=
                setEntryAt_getElem?_self hh.slot _ t.entries hslotLen
              have hwf : HandleTable.WellFormed
                  { t with entries := setEntryAt hh.slot (releasedEntry e) t.entries } := by
                refine ⟨hcapMax, hcapShape, hnewLen, ?_⟩
                intro x hx
                rcases setEntryAt_mem hh.slot (releasedEntry e)
                    t.entries x hx with rfl | hxold
                · unfold releasedEntry
                  exact nextGeneration_lt e.gen
                · exact hgens x hxold
              exact ⟨hwf, rfl, hh, e, rfl, hhValid, hget, he.1, he.2.1,
                he.2.2, hnewGet, hstale⟩
            · rw [if_neg he] at h
              simp at h
      · rw [if_neg hcond] at h
        simp at h

theorem handleRelease_invalid_unchanged {t t' : HandleTable}
    {token expected : Nat}
    (h : handleRelease t token expected = .invalid t') : t' = t := by
  unfold handleRelease at h
  cases hd : decodeHandle token with
  | none =>
      simp only [hd] at h
      injection h with ht
      exact ht.symm
  | some hh =>
      simp only [hd] at h
      by_cases hcond : hh.gen < handleGenMod ∧ hh.slot < t.cap ∧
          t.cap ≤ handleMaxSlots
      · rw [if_pos hcond] at h
        cases hget : t.entries[hh.slot]? with
        | none =>
            simp only [hget] at h
            injection h with ht
            exact ht.symm
        | some e =>
            simp only [hget] at h
            by_cases he : e.present = true ∧ e.objectId = expected ∧
                e.gen = hh.gen
            · rw [if_pos he] at h
              simp at h
            · rw [if_neg he] at h
              injection h with ht
              exact ht.symm
      · rw [if_neg hcond] at h
        injection h with ht
        exact ht.symm

theorem handleAcquire_after_release_invalid {t t' : HandleTable}
    {token expected : Nat}
    (h : handleRelease t token expected = .ok t') :
    handleAcquire t' token = .invalid t' := by
  unfold handleAcquire
  cases hd : decodeHandle token with
  | none => rfl
  | some hh =>
      have hstale := handleRelease_ok_token_stale h hh hd
      simp only [hd, hstale]


/-! ## Allocator lifecycle contracts -/

theorem takeReusable_spec {cap : Nat} {bs : List HeapBlock}
    {found : HeapBlock} {rest : List HeapBlock}
    (h : takeReusable cap bs = some (found, rest)) :
    found ∈ bs ∧ found.live = false ∧ found.capacity = cap ∧
    (∀ x ∈ rest, x ∈ bs) ∧
    blockLiveSum bs = blockLiveSum rest := by
  induction bs generalizing found rest with
  | nil => simp [takeReusable] at h
  | cons b bs ih =>
      unfold takeReusable at h
      by_cases hb : (!b.live && b.capacity = cap) = true
      · simp only [hb, if_true, Option.some.injEq, Prod.mk.injEq] at h
        rcases h with ⟨hfound, hrest⟩
        subst hfound
        subst hrest
        have hbparts : b.live = false ∧ b.capacity = cap := by
          simpa using hb
        have hlive : b.live = false := hbparts.1
        have hcap : b.capacity = cap := hbparts.2
        refine ⟨?_, hlive, hcap, ?_, ?_⟩
        · simp
        · intro x hx; exact List.mem_cons_of_mem b hx
        · simp [blockLiveSum, hlive]
      · simp only [hb, if_false] at h
        cases hrec : takeReusable cap bs with
        | none => rw [hrec] at h; simp at h
        | some pair =>
            rcases pair with ⟨f0, r0⟩
            rw [hrec] at h
            simp only [Option.some.injEq, Prod.mk.injEq] at h
            rcases h with ⟨hf, hr⟩
            subst hf
            subst hr
            have ihs := ih hrec
            rcases ihs with ⟨hmem, hfalse, hcap, hsub, hsum⟩
            refine ⟨?_, hfalse, hcap, ?_, ?_⟩
            · exact List.mem_cons_of_mem b hmem
            · intro x hx
              rcases List.mem_cons.mp hx with rfl | hmem0
              · simp
              · exact List.mem_cons_of_mem b (hsub x hmem0)
            · simp [blockLiveSum, hsum]

theorem freeBlockById_spec {ptr : Nat} {bs blocks' : List HeapBlock}
    {old : HeapBlock}
    (h : freeBlockById ptr bs = some (blocks', old)) :
    old ∈ bs ∧ old.addr = ptr ∧
    (∀ x ∈ blocks', ∃ y ∈ bs, x.addr = y.addr ∧ x.capacity = y.capacity) ∧
    blockLiveSum bs = blockLiveSum blocks' +
      (if old.live then old.capacity else 0) := by
  induction bs generalizing blocks' old with
  | nil => simp [freeBlockById] at h
  | cons b bs ih =>
      unfold freeBlockById at h
      by_cases hb : b.addr = ptr
      · simp only [hb, if_true, Option.some.injEq, Prod.mk.injEq] at h
        rcases h with ⟨hblocks, hold⟩
        subst hblocks
        subst hold
        refine ⟨?_, hb, ?_, ?_⟩
        · simp
        · intro x hx
          rcases List.mem_cons.mp hx with hhead | hmem
          · refine ⟨b, by simp, ?_, ?_⟩
            · rw [hhead]
              exact hb.symm
            · rw [hhead]
          · exact ⟨x, List.mem_cons_of_mem b hmem, rfl, rfl⟩
        · simp [blockLiveSum]
          by_cases hl : b.live <;> simp [hl, Nat.add_comm]
      · simp only [hb, if_false] at h
        cases hrec : freeBlockById ptr bs with
        | none => rw [hrec] at h; simp at h
        | some pair =>
            rcases pair with ⟨b0, old0⟩
            rw [hrec] at h
            simp only [Option.some.injEq, Prod.mk.injEq] at h
            rcases h with ⟨hblocks, hold⟩
            subst hblocks
            subst hold
            have ihs := ih hrec
            rcases ihs with ⟨hmem, haddr, hmap, hsum⟩
            refine ⟨?_, haddr, ?_, ?_⟩
            · exact List.mem_cons_of_mem b hmem
            · intro x hx
              rcases List.mem_cons.mp hx with hhead | hmem0
              · exact ⟨b, by simp, by rw [hhead], by rw [hhead]⟩
              · rcases hmap x hmem0 with ⟨y, hy, ha, hc⟩
                exact ⟨y, List.mem_cons_of_mem b hy, ha, hc⟩
            · simp [blockLiveSum, hsum]
              omega

theorem allocState_null_unchanged {s s' : HeapState} {size : Nat}
    (h : allocState s size = .null s') : s' = s := by
  unfold allocState at h
  cases ha : alignUp16 size with
  | none =>
      simp only [ha] at h
      injection h with hs
      exact hs.symm
  | some cap =>
      simp only [ha] at h
      cases ht : takeReusable cap s.blocks with
      | some pair =>
          rcases pair with ⟨b, rest⟩
          simp [ht] at h
      | none =>
          simp only [ht] at h
          by_cases hcond : s.nextAddr % heapAlignment = 0 ∧
              s.nextAddr + heapHeaderBytes + cap ≤ maxU64
          · rw [if_pos hcond] at h
            simp [AllocOutcome.ok] at h
          · rw [if_neg hcond] at h
            simp only [AllocOutcome.null.injEq] at h
            exact h.symm

theorem allocState_ok_props {s s' : HeapState} {size addr : Nat}
    (hs : s.WellFormed) (h : allocState s size = .ok addr s') :
    s'.WellFormed ∧
    ∃ cap : Nat,
      alignUp16 size = some cap ∧ size ≤ cap ∧
      cap % heapAlignment = 0 ∧ heapAlignment ≤ cap ∧
      addr % heapAlignment = 0 ∧
      s'.liveBytes = s.liveBytes + cap ∧
      s'.allocCount = s.allocCount + 1 ∧
      s'.allocBytes = s.allocBytes + cap ∧
      s'.peakLiveBytes = max s.peakLiveBytes s'.liveBytes ∧
      s'.freeCount = s.freeCount ∧
      s'.doubleFreeCount = s.doubleFreeCount ∧
      ((∃ b ∈ s.blocks, b.addr = addr ∧ b.live = false ∧ b.capacity = cap) ∧
        s'.nextAddr = s.nextAddr
       ∨
       (addr = s.nextAddr + heapHeaderBytes ∧
        s'.nextAddr = addr + cap ∧
        (∀ b ∈ s.blocks, b.addr ≠ addr))) := by
  rcases hs with ⟨hlive, _hpeak, hnext, hblocksInv, hbound⟩
  unfold allocState at h
  cases ha : alignUp16 size with
  | none => simp [ha] at h
  | some cap =>
      simp only [ha] at h
      have hacap := alignUp16_ok_props ha
      rcases hacap with ⟨hcap16, hcapMod, hsizeLe, _hcapMax⟩
      cases ht : takeReusable cap s.blocks with
      | some pair =>
          rcases pair with ⟨b, rest⟩
          simp only [ht] at h
          injection h with haddr hstate
          subst haddr
          subst hstate
          have hspec := takeReusable_spec ht
          rcases hspec with ⟨hmem, hblive, hbcap, hsubset, hsum⟩
          have hbInv := hblocksInv b hmem
          rcases hbInv with ⟨hbCapMod, hbCap16, hbAddrMod⟩
          have hbBound := hbound b hmem
          have hsumNew :
              blockLiveSum ({ b with live := true } :: rest) =
                b.capacity + blockLiveSum rest := by
            simp [blockLiveSum]
          have hliveNew : s.liveBytes + b.capacity = blockLiveSum
              ({ b with live := true } :: rest) := by
            rw [hlive, hsum, hsumNew]
            omega
          have hwfNew : ({ s with
              blocks := { b with live := true } :: rest
              liveBytes := s.liveBytes + b.capacity
              peakLiveBytes := max s.peakLiveBytes (s.liveBytes + b.capacity)
              allocCount := s.allocCount + 1
              allocBytes := s.allocBytes + b.capacity } : HeapState).WellFormed := by
            refine ⟨hliveNew, ?_, hnext, ?_, ?_⟩
            · exact Nat.le_max_right _ _
            · intro x hx
              rcases List.mem_cons.mp hx with rfl | hxrest
              · exact ⟨hbCapMod, hbCap16, hbAddrMod⟩
              · exact hblocksInv x (hsubset x hxrest)
            · intro x hx
              rcases List.mem_cons.mp hx with rfl | hxrest
              · exact hbBound
              · exact hbound x (hsubset x hxrest)
          refine ⟨hwfNew, cap, rfl, hsizeLe, hcapMod, hcap16,
            hbAddrMod, ?_, rfl, ?_, rfl, rfl, rfl, ?_⟩
          · rw [hbcap]
          · rw [hbcap]
          · exact Or.inl ⟨⟨b, hmem, rfl, hblive, hbcap⟩, rfl⟩
      | none =>
          simp only [ht] at h
          by_cases hcond : s.nextAddr % heapAlignment = 0 ∧
              s.nextAddr + heapHeaderBytes + cap ≤ maxU64
          · rw [if_pos hcond] at h
            injection h with haddr hstate
            subst haddr
            subst hstate
            have hnextMod : s.nextAddr % heapAlignment = 0 := hcond.1
            have haddrMod : (s.nextAddr + heapHeaderBytes) % heapAlignment = 0 := by
              unfold heapHeaderBytes heapAlignment at hnextMod ⊢
              omega
            have hnewNextMod :
                (s.nextAddr + heapHeaderBytes + cap) % heapAlignment = 0 := by
              unfold heapAlignment at haddrMod ⊢
              omega
            let newBlock : HeapBlock :=
              { addr := s.nextAddr + heapHeaderBytes
                capacity := cap
                live := true }
            have hsumNew : blockLiveSum (newBlock :: s.blocks) =
                cap + blockLiveSum s.blocks := by
              simp [blockLiveSum, newBlock]
            have hliveNew : s.liveBytes + cap = blockLiveSum
                (newBlock :: s.blocks) := by
              rw [hsumNew, ← hlive]
              omega
            have hwfNew : ({ s with
                blocks := newBlock :: s.blocks
                nextAddr := s.nextAddr + heapHeaderBytes + cap
                liveBytes := s.liveBytes + cap
                peakLiveBytes := max s.peakLiveBytes (s.liveBytes + cap)
                allocCount := s.allocCount + 1
                allocBytes := s.allocBytes + cap } : HeapState).WellFormed := by
              refine ⟨hliveNew, ?_, hnewNextMod, ?_, ?_⟩
              · exact Nat.le_max_right _ _
              · intro x hx
                rcases List.mem_cons.mp hx with rfl | hxold
                · exact ⟨hcapMod, hcap16, haddrMod⟩
                · exact hblocksInv x hxold
              · intro x hx
                rcases List.mem_cons.mp hx with rfl | hxold
                · show (newBlock.addr + newBlock.capacity ≤
                    s.nextAddr + heapHeaderBytes + cap)
                  simp [newBlock]
                · have hb := hbound x hxold
                  have hle : s.nextAddr ≤ s.nextAddr + heapHeaderBytes + cap := by
                    omega
                  exact Nat.le_trans hb hle
            refine ⟨hwfNew, cap, rfl, hsizeLe, hcapMod, hcap16,
              haddrMod, rfl, rfl, rfl, rfl, rfl, rfl, ?_⟩
            refine Or.inr ⟨rfl, rfl, ?_⟩
            intro b hmem hEq
            have hbBound := hbound b hmem
            unfold heapHeaderBytes at hEq
            omega
          · rw [if_neg hcond] at h
            simp at h

theorem freeState_null_unchanged {s s' : HeapState}
    (h : freeState s none = .nullNoop s') : s' = s := by
  unfold freeState at h
  injection h with hs
  exact hs.symm

theorem freeState_invalid_unchanged {s s' : HeapState} {p : Nat}
    (h : freeState s (some p) = .invalid s') : s' = s := by
  unfold freeState at h
  cases hfb : freeBlockById p s.blocks with
  | none =>
      simp only [hfb] at h
      injection h with hs
      exact hs.symm
  | some pair =>
      rcases pair with ⟨blocks', old⟩
      simp only [hfb] at h
      split at h <;> simp_all

theorem freeState_freed_props {s s' : HeapState} {p : Nat}
    (hs : s.WellFormed)
    (h : freeState s (some p) = .freed s') :
    s'.WellFormed ∧
    ∃ b ∈ s.blocks, b.addr = p ∧ b.live = true ∧
      s'.liveBytes = s.liveBytes - b.capacity ∧
      s'.freeCount = s.freeCount + 1 ∧
      s'.doubleFreeCount = s.doubleFreeCount ∧
      s'.nextAddr = s.nextAddr := by
  rcases hs with ⟨hlive, hpeak, hnext, hblocksInv, hbound⟩
  unfold freeState at h
  cases hfb : freeBlockById p s.blocks with
  | none => simp [hfb] at h
  | some pair =>
      rcases pair with ⟨blocks', old⟩
      simp only [hfb] at h
      by_cases hliveOld : old.live = true
      · rw [if_pos hliveOld] at h
        injection h with hstate
        subst hstate
        have hspec := freeBlockById_spec hfb
        rcases hspec with ⟨hmem, haddr, hmap, hsum⟩
        have hsum' : blockLiveSum s.blocks =
            blockLiveSum blocks' + old.capacity := by
          simpa [hliveOld] using hsum
        have hliveNew : s.liveBytes - old.capacity =
            blockLiveSum blocks' := by omega
        have hwfNew : ({ s with
            blocks := blocks'
            liveBytes := s.liveBytes - old.capacity
            freeCount := s.freeCount + 1 } : HeapState).WellFormed := by
          refine ⟨hliveNew, ?_, hnext, ?_, ?_⟩
          · exact Nat.le_trans (Nat.sub_le s.liveBytes old.capacity) hpeak
          · intro x hx
            rcases hmap x hx with ⟨y, hy, ha, hc⟩
            have hyInv := hblocksInv y hy
            rw [ha, hc]
            exact hyInv
          · intro x hx
            rcases hmap x hx with ⟨y, hy, ha, hc⟩
            have hyBound := hbound y hy
            rw [← ha, ← hc] at hyBound
            simpa using hyBound
        exact ⟨hwfNew, old, hmem, haddr, hliveOld, rfl, rfl, rfl, rfl⟩
      · rw [if_neg hliveOld] at h
        simp [FreeOutcome.freed] at h

theorem freeState_doubleFree_props {s s' : HeapState} {p : Nat}
    (hs : s.WellFormed)
    (h : freeState s (some p) = .doubleFree s') :
    s'.WellFormed ∧
    s'.doubleFreeCount = s.doubleFreeCount + 1 ∧
    s'.liveBytes = s.liveBytes ∧
    s'.freeCount = s.freeCount ∧
    s'.nextAddr = s.nextAddr ∧
    ∃ b ∈ s.blocks, b.addr = p ∧ b.live = false := by
  rcases hs with ⟨hlive, hpeak, hnext, hblocksInv, hbound⟩
  unfold freeState at h
  cases hfb : freeBlockById p s.blocks with
  | none => simp [hfb] at h
  | some pair =>
      rcases pair with ⟨blocks', old⟩
      simp only [hfb] at h
      by_cases hliveOld : old.live = true
      · rw [if_pos hliveOld] at h
        simp [FreeOutcome.doubleFree] at h
      · have hfalse : old.live = false := by
          cases hb : old.live <;> simp_all
        rw [if_neg hliveOld] at h
        injection h with hstate
        subst hstate
        have hspec := freeBlockById_spec hfb
        rcases hspec with ⟨hmem, haddr, _hmap, _hsum⟩
        have hwfNew : ({ s with
            doubleFreeCount := s.doubleFreeCount + 1 } : HeapState).WellFormed := by
          exact ⟨hlive, hpeak, hnext, hblocksInv, hbound⟩
        exact ⟨hwfNew, rfl, rfl, rfl, rfl, old, hmem, haddr, hfalse⟩

theorem strFreeState_ok_props {s s' : HeapState} {ptr : Nat}
    (hs : s.WellFormed)
    (h : strFreeState s ptr = (0, s')) :
    s'.WellFormed ∧
    ∃ b ∈ s.blocks, b.addr = ptr ∧ b.live = true ∧
      s'.liveBytes = s.liveBytes - b.capacity ∧
      s'.freeCount = s.freeCount + 1 := by
  rcases hs with ⟨hlive, hpeak, hnext, hblocksInv, hbound⟩
  unfold strFreeState at h
  cases hfb : freeBlockById ptr s.blocks with
  | none =>
      simp only [hfb] at h
      injection h with hzero _
      unfold errEINVAL at hzero
      omega
  | some pair =>
      rcases pair with ⟨blocks', old⟩
      simp only [hfb] at h
      by_cases hliveOld : old.live = true
      · rw [if_pos hliveOld] at h
        injection h with hzero hstate
        subst hstate
        have hspec := freeBlockById_spec hfb
        rcases hspec with ⟨hmem, haddr, hmap, hsum⟩
        have hsum' : blockLiveSum s.blocks =
            blockLiveSum blocks' + old.capacity := by
          simpa [hliveOld] using hsum
        have hliveNew : s.liveBytes - old.capacity =
            blockLiveSum blocks' := by omega
        have hwfNew : ({ s with
            blocks := blocks'
            liveBytes := s.liveBytes - old.capacity
            freeCount := s.freeCount + 1 } : HeapState).WellFormed := by
          refine ⟨hliveNew, ?_, hnext, ?_, ?_⟩
          · exact Nat.le_trans (Nat.sub_le s.liveBytes old.capacity) hpeak
          · intro x hx
            rcases hmap x hx with ⟨y, hy, ha, hc⟩
            have hyInv := hblocksInv y hy
            rw [ha, hc]
            exact hyInv
          · intro x hx
            rcases hmap x hx with ⟨y, hy, ha, hc⟩
            have hyBound := hbound y hy
            rw [← ha, ← hc] at hyBound
            simpa using hyBound
        exact ⟨hwfNew, old, hmem, haddr, hliveOld, rfl, rfl⟩
      · rw [if_neg hliveOld] at h
        injection h with hneg _
        unfold errEINVAL at hneg
        omega

theorem strFreeState_invalid_unchanged {s s' : HeapState} {ptr : Nat}
    (h : strFreeState s ptr = (errEINVAL, s')) : s' = s := by
  unfold strFreeState at h
  cases hfb : freeBlockById ptr s.blocks with
  | none =>
      simp only [hfb] at h
      injection h with _ h2
      exact h2.symm
  | some pair =>
      rcases pair with ⟨blocks', old⟩
      simp only [hfb] at h
      by_cases hliveOld : old.live = true
      · rw [if_pos hliveOld] at h
        injection h with hzero _
        unfold errEINVAL at hzero
        omega
      · rw [if_neg hliveOld] at h
        injection h with _ h2
        exact h2.symm

/-! ## Contract predicate soundness -/

theorem heapStateContract_sound {s : HeapState} (h : s.Contract = true) :
    s.WellFormed := by
  unfold HeapState.Contract at h
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq,
    List.all_eq_true] at h
  rcases h with ⟨⟨⟨h1, h2⟩, h3⟩, h4⟩
  refine ⟨h1, h2, h3, ?_, ?_⟩
  · intro b hb
    rcases h4 b hb with ⟨⟨⟨c1, c2⟩, c3⟩, _c4⟩
    exact ⟨c1, c2, c3⟩
  · intro b hb
    exact (h4 b hb).2

theorem handleTableContract_sound {t : HandleTable}
    (h : t.Contract = true) : t.WellFormed := by
  unfold HandleTable.Contract at h
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq,
    Bool.or_eq_true, List.all_eq_true] at h
  rcases h with ⟨⟨⟨h1, h2⟩, h3⟩, h4⟩
  refine ⟨h1, ?_, h3, ?_⟩
  · rcases h2 with h0 | hb
    · exact Or.inl h0
    · exact Or.inr hb
  · intro e he
    exact h4 e he

theorem emptyHeap_contract : HeapState.empty.Contract = true := by decide

theorem emptyHandleTable_contract : HandleTable.empty.Contract = true := by decide

/-! ## Executable transition scenarios (`#guard` checks) -/

def allocReuseScenarioOk : Bool :=
  match allocState HeapState.empty 32 with
  | .ok addr s1 =>
      addr == 4112 && s1.liveBytes == 32 && s1.peakLiveBytes == 32 &&
      s1.allocCount == 1 && s1.allocBytes == 32 && s1.nextAddr == 4144 &&
      s1.Contract &&
      match freeState s1 (some addr) with
      | .freed s2 =>
          s2.liveBytes == 0 && s2.freeCount == 1 && s2.Contract &&
          match freeState s2 (some addr) with
          | .doubleFree s2b =>
              s2b.liveBytes == 0 && s2b.freeCount == 1 &&
              s2b.doubleFreeCount == 1 && s2b.Contract &&
              match allocState s2b 32 with
              | .ok addr2 s3 =>
                  addr2 == addr && s3.liveBytes == 32 &&
                  s3.allocCount == 2 && s3.allocBytes == 64 &&
                  s3.freeCount == 1 && s3.doubleFreeCount == 1 &&
                  s3.nextAddr == s1.nextAddr && s3.Contract
              | .null _ => false
          | _ => false
      | _ => false
  | .null _ => false

def handleReuseScenarioOk : Bool :=
  match handleInsert HandleTable.empty 42 with
  | .ok tok1 t1 =>
      tok1 == 0 && t1.cap == 4096 && t1.entries.length == 4096 &&
      t1.Contract &&
      (match handleAcquire t1 tok1 with
       | .ok obj _ => obj == 42
       | .invalid _ => false) &&
      (match handleRelease t1 tok1 42 with
       | .ok t2 =>
           t2.cap == t1.cap && t2.entries.length == 4096 && t2.Contract &&
           (match handleAcquire t2 tok1 with
            | .invalid _ => true
            | .ok _ _ => false) &&
           (match handleInsert t2 43 with
            | .ok tok2 t3 =>
                tok2 == 4096 && t3.Contract &&
                (match handleAcquire t3 tok2 with
                 | .ok obj _ => obj == 43
                 | .invalid _ => false) &&
                (match handleAcquire t3 tok1 with
                 | .invalid _ => true
                 | .ok _ _ => false)
            | .full _ => false)
       | .invalid _ => false)
  | .full _ => false

#guard allocReuseScenarioOk
#guard handleReuseScenarioOk
#guard allocState HeapState.empty 0 == .ok 4112
  { blocks := [{ addr := 4112, capacity := 16, live := true }]
    nextAddr := 4128
    liveBytes := 16
    peakLiveBytes := 16
    allocCount := 1
    freeCount := 0
    doubleFreeCount := 0
    allocBytes := 16 }
#guard allocState HeapState.empty 1 == .ok 4112
  { blocks := [{ addr := 4112, capacity := 16, live := true }]
    nextAddr := 4128
    liveBytes := 16
    peakLiveBytes := 16
    allocCount := 1
    freeCount := 0
    doubleFreeCount := 0
    allocBytes := 16 }
def lifecycleGuard1 : Bool := match allocState HeapState.empty 17 with
  | .ok addr s => addr == 4112 && s.liveBytes == 32 && s.nextAddr == 4144 &&
      s.blocks == [{ addr := 4112, capacity := 32, live := true }]
  | .null _ => false
#guard lifecycleGuard1
def lifecycleGuard2 : Bool := match allocState HeapState.empty maxU64 with
  | .null s => s == HeapState.empty
  | .ok _ _ => false
#guard lifecycleGuard2
def lifecycleGuard3 : Bool := match allocState HeapState.empty (maxU64 - 16) with
  | .null s => s == HeapState.empty
  | .ok _ _ => false
#guard lifecycleGuard3
def lifecycleGuard4 : Bool := match allocState HeapState.empty (maxU64 - 4127) with
  | .ok addr s => addr == 4112 && s.liveBytes == maxU64 - 4127 &&
      s.nextAddr == maxU64 - 15
  | .null _ => false
#guard lifecycleGuard4
def lifecycleGuard5 : Bool := match allocState HeapState.empty 32 with
  | .ok _addr s1 =>
      match freeState s1 none with
      | .nullNoop s => s == s1
      | _ => false
  | .null _ => false
#guard lifecycleGuard5
def lifecycleGuard6 : Bool := match allocState HeapState.empty 32 with
  | .ok addr s1 =>
      match freeState s1 (some (addr + 1)) with
      | .invalid s => s == s1
      | _ => false
  | .null _ => false
#guard lifecycleGuard6
def lifecycleGuard7 : Bool := match allocState HeapState.empty 32 with
  | .ok addr s1 =>
      match strFreeState s1 addr with
      | (0, s2) => s2.liveBytes == 0 && s2.freeCount == 1 && s2.Contract
      | _ => false
  | .null _ => false
#guard lifecycleGuard7
def lifecycleGuard8 : Bool := match allocState HeapState.empty 32 with
  | .ok addr s1 =>
      match strFreeState s1 (addr + 1) with
      | (-22, s2) => s2 == s1
      | _ => false
  | .null _ => false
#guard lifecycleGuard8
def lifecycleGuard9 : Bool := match allocState HeapState.empty 32 with
  | .ok addr s1 =>
      match freeState s1 (some addr) with
      | .freed s2 =>
          match strFreeState s2 addr with
          | (-22, s3) => s3 == s2 &&
              s3.doubleFreeCount == s2.doubleFreeCount
          | _ => false
      | _ => false
  | .null _ => false
#guard lifecycleGuard9
def lifecycleGuard10 : Bool := match allocState HeapState.empty 4096 with
  | .ok addr s1 =>
      match freeState s1 (some addr) with
      | .freed s2 =>
          match allocState s2 4096 with
          | .ok addr2 s3 => addr2 == addr && s3.liveBytes == 4096 &&
              s3.allocCount == 2 && s3.nextAddr == s1.nextAddr
          | .null _ => false
      | _ => false
  | .null _ => false
#guard lifecycleGuard10
#guard decodeHandle (encodeHandleRaw ⟨3, 70000⟩) == some { gen := 3, slot := 70000 }
#guard decodeHandle (encodeHandleRaw ⟨handleGenMod - 1, handleMaxSlots - 1⟩) ==
  some { gen := handleGenMod - 1, slot := handleMaxSlots - 1 }
#guard decodeHandle (2 ^ 51) == none
def lifecycleGuard11 : Bool := match handleInsert HandleTable.empty 7 with
  | .ok tok t =>
      tok == 0 && t.Contract &&
      (match handleAcquire t (encodeHandleRaw { gen := 7, slot := 0 }) with
       | .invalid _ => true
       | .ok _ _ => false) &&
      (match handleRelease t tok 8 with
       | .invalid t2 => t2 == t
       | .ok _ => false)
  | .full _ => false
#guard lifecycleGuard11
def lifecycleGuard12 : Bool := match handleInsert HandleTable.empty 7 with
  | .ok tok t1 =>
      match handleRelease t1 tok 7 with
      | .ok t2 =>
          match handleInsert t2 8 with
          | .ok tok2 t3 => tok2 == 4096 &&
              (match handleAcquire t3 tok2 with
               | .ok obj _ => obj == 8
               | .invalid _ => false) &&
              (match handleAcquire t3 tok with
               | .invalid _ => true
               | .ok _ _ => false)
          | .full _ => false
      | .invalid _ => false
  | .full _ => false
#guard lifecycleGuard12
def lifecycleGuard13 : Bool := match handleInsert
    (HandleTable.mk handleMaxSlots [HandleEntry.mk true 0 0]) 1 with
  | .full t => t.cap == handleMaxSlots && t.entries.length == 1
  | .ok _ _ => false
#guard lifecycleGuard13
#guard growHandleCap handleMaxSlots == none
#guard growHandleCap 524288 == some handleMaxSlots
#guard growHandleCap 0 == some handleBaseSlots
/-! ## Futex wait/wake contracts -/

theorem futexWait_mismatch_unchanged {s : FutexState} {expected : Nat}
    (hvalid : expected ≤ maxFutexWord ∧ s.word ≤ maxFutexWord)
    (hne : expected ≠ s.word) :
    futexWait s expected = .mismatch s := by
  unfold futexWait
  have hnot : ¬ (expected > maxFutexWord ∨ s.word > maxFutexWord) := by omega
  rw [if_neg hnot, if_neg hne]

theorem futexWait_invalid_unchanged {s : FutexState} {expected : Nat}
    (hinv : ¬ (expected ≤ maxFutexWord ∧ s.word ≤ maxFutexWord)) :
    futexWait s expected = .invalid s := by
  unfold futexWait
  have hgt : expected > maxFutexWord ∨ s.word > maxFutexWord := by omega
  rw [if_pos hgt]

theorem futexWait_parked_props {s : FutexState} {expected : Nat}
    (hvalid : expected ≤ maxFutexWord ∧ s.word ≤ maxFutexWord)
    (heq : expected = s.word) :
    futexWait s expected = .parked { s with waiters := s.waiters + 1 } ∧
    (match futexWait s expected with
     | .parked s' => s'.word = s.word ∧ s'.waiters = s.waiters + 1
     | _ => False) := by
  unfold futexWait
  have hnot : ¬ (expected > maxFutexWord ∨ s.word > maxFutexWord) := by omega
  rw [if_neg hnot, if_pos heq]
  exact ⟨rfl, by simp⟩

theorem futexWake_zero_unchanged (s : FutexState) (hw : s.word ≤ maxFutexWord) :
    futexWake s 0 = .woke 0 s := by
  unfold futexWake
  have hnot : ¬ (s.word > maxFutexWord) := by omega
  rw [if_neg hnot]
  simp

theorem futexWake_invalid_unchanged {s : FutexState} {count : Nat}
    (h : s.word > maxFutexWord) :
    futexWake s count = .invalid s := by
  unfold futexWake
  rw [if_pos h]

theorem futexWake_conserves {s s' : FutexState} {count woke : Nat}
    (h : futexWake s count = .woke woke s') :
    s'.word = s.word ∧ woke = min count s.waiters ∧
    s'.waiters + woke = s.waiters ∧ woke ≤ count ∧ s'.waiters ≤ s.waiters := by
  unfold futexWake at h
  split at h
  · contradiction
  · rename_i hnot
    simp only [FutexWakeOutcome.woke.injEq, Prod.mk.injEq] at h
    rcases h with ⟨rfl, rfl⟩
    have hle1 : min count s.waiters ≤ count := Nat.min_le_left _ _
    have hle2 : min count s.waiters ≤ s.waiters := Nat.min_le_right _ _
    have hsub : s.waiters - min count s.waiters + min count s.waiters = s.waiters := by
      have : min count s.waiters ≤ s.waiters := hle2
      omega
    refine ⟨rfl, rfl, ?_, hle1, ?_⟩
    · simpa using hsub
    · exact Nat.sub_le _ _

theorem futexWake_never_overwakes {s s' : FutexState} {count woke : Nat}
    (h : futexWake s count = .woke woke s') : woke ≤ count ∧ woke ≤ s.waiters := by
  have hc := futexWake_conserves h
  exact ⟨hc.2.2.2.1, by have := hc.2.1; omega⟩

theorem futexWake_then_empty_sequence :
    futexWake { word := 7, waiters := 2 } 5 =
      .woke 2 { word := 7, waiters := 0 } := by decide

/-! ## Startup and exit contracts -/

theorem startup_mismatch_aborts_unchanged {s : StartupState}
    (h : s.linkedAbi ≠ abiVersion) :
    startupCheck s = .abort s := by
  unfold startupCheck
  rw [if_neg h]

theorem startup_accept_ready {s : StartupState}
    (h : s.linkedAbi = abiVersion) :
    startupCheck s = .ready { s with ready := true } := by
  unfold startupCheck
  rw [if_pos h]

theorem startup_abort_keeps_not_ready {s s' : StartupState}
    (h : startupCheck s = .abort s') : s' = s ∧ s'.ready = s.ready := by
  unfold startupCheck at h
  split at h
  · contradiction
  · simp at h
    subst h
    exact ⟨rfl, rfl⟩

theorem exitStatusFor_ok {α : Type} (v : α) :
    exitStatusFor (.ok v : AbiResult α) = 0 := rfl

theorem exitStatusFor_trap {α : Type} (c : TrapCode) :
    exitStatusFor (.trap c : AbiResult α) = 101 := by
  unfold exitStatusFor trapExitCode
  rfl

theorem exitStatusFor_fatal {α : Type} (msg : String) :
    exitStatusFor (.fatal msg : AbiResult α) = 1 := by
  unfold exitStatusFor fatalExitCode
  rfl

theorem exit_group_request_all_arches (status : Nat) :
    exitGroupRequest .x86_64 status = some (231, status) ∧
    exitGroupRequest .arm64 status = some (94, status) ∧
    exitGroupRequest .riscv64 status = some (94, status) := by
  simp [exitGroupRequest, syscallNumber]

#guard futexWait { word := 1, waiters := 0 } 1 == .parked { word := 1, waiters := 1 }
#guard futexWait { word := 1, waiters := 0 } 2 == .mismatch { word := 1, waiters := 0 }
#guard futexWait { word := 2 ^ 32, waiters := 0 } 0 == .invalid { word := 2 ^ 32, waiters := 0 }
#guard futexWake { word := 7, waiters := 2 } 1 == .woke 1 { word := 7, waiters := 1 }
#guard futexWake { word := 7, waiters := 2 } 5 == .woke 2 { word := 7, waiters := 0 }
#guard futexWake { word := 7, waiters := 0 } 3 == .woke 0 { word := 7, waiters := 0 }
#guard futexWake { word := 7, waiters := 2 } 0 == .woke 0 { word := 7, waiters := 2 }
#guard startupCheck { linkedAbi := 6, ready := false } == .ready { linkedAbi := 6, ready := true }
#guard startupCheck { linkedAbi := 5, ready := false } == .abort { linkedAbi := 5, ready := false }
#guard exitStatusFor (.ok 42 : AbiResult Nat) == 0
#guard exitStatusFor (.trap .r0001 : AbiResult Nat) == 101
#guard exitStatusFor (.fatal "x" : AbiResult Nat) == 1
#guard exitGroupRequest .riscv64 7 == some (94, 7)


end Lore.RuntimeAbiLifecycle
