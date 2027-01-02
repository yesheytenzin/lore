import ContractSemantics

/-!
# Machine-checked contract and refinement soundness properties

This file proves the safety properties of the model in `ContractSemantics.lean`:

* runtime checks trap on false, ill-typed, and missing-predicate states;
* `requires`, `ensures`, refinement construction, and `decreases` non-negativity
  checks fail closed with the contract-violation trap code;
* bounded-domain classification is sound: `proved` means the predicate holds
  on every compliant state in the finite domain, and `failed` has a
  counterexample;
* a status-sound obligation whose status is `proved` is never false on a
  compliant state;
* waivers require a justification, preserve site identity, can only produce
  `waived`, and can never promote an obligation to `proved`;
* obligation identity binding is deterministic and source-order collisions
  receive distinct deterministic ordinals;
* a modeled counted loop with a strictly decreasing natural measure cannot
  time out when given the initial measure as fuel.

There are no proof placeholders and no additional trusted axioms.
-/

namespace Lore.Contracts

/-! ## Runtime checking -/

theorem runtimeCheck_passes_on_true {s p}
    (h : evalPred s p = some true) :
    checkPredicate s p = .ok s := by
  simp [checkPredicate, h]

theorem runtimeCheck_traps_on_false {s p}
    (h : evalPred s p = some false) :
    checkPredicate s p = .trapped contractViolationCode := by
  simp [checkPredicate, h]

theorem runtimeCheck_traps_on_type_error {s p}
    (h : evalPred s p = none) :
    checkPredicate s p = .trapped contractViolationCode := by
  simp [checkPredicate, h]

/-- Every non-`true` predicate evaluation fails closed as a trap. -/
theorem runtimeCheck_fail_closed {s p}
    (h : evalPred s p ≠ some true) :
    checkPredicate s p = .trapped contractViolationCode := by
  unfold checkPredicate
  split
  · rename_i htrue
    exact absurd htrue h
  · rfl

theorem checkPredicate_ok_state {s p s'}
    (h : checkPredicate s p = .ok s') : s' = s := by
  cases hp : evalPred s p with
  | none => simp [checkPredicate, hp] at h
  | some b =>
      cases b with
      | false => simp [checkPredicate, hp] at h
      | true =>
          simp [checkPredicate, hp] at h
          exact h.symm

theorem checkPredicate_ok_eval {s p s'}
    (h : checkPredicate s p = .ok s') : evalPred s p = some true := by
  cases hp : evalPred s p with
  | none => simp [checkPredicate, hp] at h
  | some b =>
      cases b with
      | false => simp [checkPredicate, hp] at h
      | true => rfl

theorem requires_traps_on_false {s p}
    (h : evalPred s p = some false) :
    checkRequires s p = .trapped contractViolationCode :=
  runtimeCheck_traps_on_false h

theorem ensures_traps_on_false {s result p}
    (h : evalPred (("result", result) :: s) p = some false) :
    checkEnsures s result p = .trapped contractViolationCode :=
  runtimeCheck_traps_on_false h

theorem refinement_traps_on_false {r s self}
    (h : evalPred (("self", self) :: s) r.predicate = some false) :
    checkRefinement r s self = .trapped contractViolationCode :=
  runtimeCheck_traps_on_false h

theorem checkAll_ok_sound {s ps s'}
    (h : checkAll s ps = .ok s') :
    s' = s ∧ ∀ p ∈ ps, evalPred s p = some true := by
  induction ps generalizing s with
  | nil =>
      simp [checkAll] at h
      subst h
      exact ⟨rfl, by simp⟩
  | cons p ps ih =>
      unfold checkAll at h
      cases hp : checkPredicate s p with
      | trapped c => simp [hp] at h
      | ok s1 =>
          have hs1 : s1 = s := checkPredicate_ok_state hp
          have hpred : evalPred s p = some true := checkPredicate_ok_eval hp
          have htail : checkAll s1 ps = .ok s' := by simpa [hp] using h
          subst hs1
          obtain ⟨hs', hps⟩ := ih htail
          refine ⟨hs', ?_⟩
          intro q hq
          rcases List.mem_cons.mp hq with rfl | hq'
          · exact hpred
          · exact hps q hq'

/-- A false predicate anywhere in a conjunction traps the runtime check. -/
theorem checkAll_traps_on_false {s ps p}
    (hmem : p ∈ ps) (hfalse : evalPred s p = some false) :
    ∃ code, checkAll s ps = .trapped code := by
  induction ps generalizing s with
  | nil => simp at hmem
  | cons q qs ih =>
      rcases List.mem_cons.mp hmem with rfl | hmem'
      · refine ⟨contractViolationCode, ?_⟩
        simp [checkAll, runtimeCheck_traps_on_false hfalse]
      · unfold checkAll
        cases hq : checkPredicate s q with
        | trapped c => exact ⟨c, by simp [hq]⟩
        | ok s1 =>
            have hs1 : s1 = s := checkPredicate_ok_state hq
            subst hs1
            simpa [hq] using ih hmem' hfalse

theorem decreases_ok_nonnegative {s measure n}
    (h : evalExpr s measure = some (.int n)) (hn : 0 ≤ n) :
    checkDecreases s measure = .ok s := by
  simp [checkDecreases, h, hn]

theorem decreases_traps_on_negative {s measure n}
    (h : evalExpr s measure = some (.int n)) (hn : n < 0) :
    checkDecreases s measure = .trapped contractViolationCode := by
  have hnot : ¬ (0 ≤ n) := by omega
  simp [checkDecreases, h, hnot]

theorem decreases_traps_on_non_integer {s measure v}
    (h : evalExpr s measure = some v)
    (hnotint : ∀ n, v ≠ .int n) :
    checkDecreases s measure = .trapped contractViolationCode := by
  cases v with
  | int n => exact absurd rfl (hnotint n)
  | bool b => simp [checkDecreases, h]

/-! ## Bounded-domain predicate classification -/

private theorem list_all_true_mem {α : Type} {f : α → Bool} :
    ∀ {l : List α}, l.all f = true → ∀ a ∈ l, f a = true
  | [], _, _, ha => by simp at ha
  | x :: xs, h, a, ha => by
      simp only [List.all_cons, Bool.and_eq_true] at h
      rcases List.mem_cons.mp ha with rfl | hmem
      · exact h.1
      · exact list_all_true_mem h.2 a hmem

private theorem list_any_true {α : Type} {f : α → Bool} :
    ∀ {l : List α}, l.any f = true → ∃ a ∈ l, f a = true
  | [], h => by simp at h
  | x :: xs, h => by
      simp only [List.any_cons, Bool.or_eq_true] at h
      rcases h with hx | hxs
      · exact ⟨x, by simp, hx⟩
      · obtain ⟨a, ha, hfa⟩ := list_any_true hxs
        exact ⟨a, by simp [ha], hfa⟩

private theorem list_all_of_forall {α : Type} {f : α → Bool} :
    ∀ {l : List α}, (∀ a ∈ l, f a = true) → l.all f = true
  | [], _ => rfl
  | x :: xs, h => by
      simp only [List.all_cons, Bool.and_eq_true]
      exact ⟨h x (by simp), list_all_of_forall (fun a ha => h a (by simp [ha]))⟩

private theorem isTrue?_iff (o : Option Bool) :
    isTrue? o = true ↔ o = some true := by
  cases o with
  | none => simp [isTrue?]
  | some b => cases b <;> simp [isTrue?]

private theorem isFalse?_iff (o : Option Bool) :
    isFalse? o = true ↔ o = some false := by
  cases o with
  | none => simp [isFalse?]
  | some b => cases b <;> simp [isFalse?]

/-- `proved` from bounded classification means every state in the nonempty
domain satisfies the predicate. -/
theorem classify_proved_sound {domain p}
    (h : classify domain p = .proved) :
    ∀ s ∈ domain, evalPred s p = some true := by
  unfold classify at h
  split at h
  · simp at h
  · split at h
    · rename_i hall
      intro s hs
      exact (isTrue?_iff _).1 (list_all_true_mem hall s hs)
    · split at h <;> simp at h

/-- `failed` from bounded classification has a concrete counterexample in the
domain. -/
theorem classify_failed_sound {domain p}
    (h : classify domain p = .failed) :
    ∃ s ∈ domain, evalPred s p = some false := by
  unfold classify at h
  split at h
  · simp at h
  · split at h
    · simp at h
    · split at h
      · rename_i hany
        obtain ⟨s, hs, hf⟩ := list_any_true hany
        exact ⟨s, hs, (isFalse?_iff _).1 hf⟩
      · simp at h

/-- Classification over states satisfying the assumptions is sound for every
compliant state in the original domain. -/
theorem classifyWithAssumptions_proved_sound
    {domain assumptions p}
    (h : classifyWithAssumptions domain assumptions p = .proved)
    {s} (hdom : s ∈ domain)
    (hassume : SatisfiesAssumptions assumptions s) :
    evalPred s p = some true := by
  apply classify_proved_sound h
  unfold compliantDomain
  have hall : assumptions.all
      (fun q => isTrue? (evalPred s q)) = true := by
    apply list_all_of_forall
    intro q hq
    exact (isTrue?_iff _).2 (hassume q hq)
  exact List.mem_filter.mpr ⟨hdom, hall⟩

theorem classifyWithAssumptions_failed_sound
    {domain assumptions p}
    (h : classifyWithAssumptions domain assumptions p = .failed) :
    ∃ s ∈ domain, SatisfiesAssumptions assumptions s ∧
      evalPred s p = some false := by
  unfold classifyWithAssumptions compliantDomain at h
  obtain ⟨s, hs, hfalse⟩ := classify_failed_sound h
  have hparts := (List.mem_filter.mp hs)
  have hdom : s ∈ domain := hparts.1
  have hall : assumptions.all
      (fun q => isTrue? (evalPred s q)) = true := hparts.2
  have hassume : SatisfiesAssumptions assumptions s := by
    intro q hq
    have hqtrue : isTrue? (evalPred s q) = true :=
      list_all_true_mem hall q hq
    exact (isTrue?_iff _).1 hqtrue
  exact ⟨s, hdom, hassume, hfalse⟩

/-- Semantic soundness condition attached to an obligation status over a
bounded domain. -/
def StatusSound (o : Obligation) (domain : List State) : Prop :=
  match o.status with
  | .proved =>
      ∀ s ∈ domain, SatisfiesAssumptions o.assumptions s →
        evalPred s o.formula = some true
  | .runtimeChecked =>
      ∀ s, evalPred s o.formula = some false →
        checkPredicate s o.formula = .trapped contractViolationCode
  | .failed =>
      ∃ s ∈ domain, SatisfiesAssumptions o.assumptions s ∧
        evalPred s o.formula = some false
  | .unproved => True
  | .waived => True

private theorem verdictStatus_eq_proved_iff (v : Verdict) :
    verdictStatus v = .proved ↔ v = .proved := by
  cases v <;> simp [verdictStatus]

/-- The main no-silent-false theorem: a status-sound obligation marked
`proved` evaluates true on every compliant state in its bounded domain. -/
theorem proved_obligation_never_false {o : Obligation} {domain : List State}
    {s : State}
    (hsound : StatusSound o domain)
    (hstatus : o.status = .proved)
    (hmem : s ∈ domain)
    (hassume : SatisfiesAssumptions o.assumptions s) :
    evalPred s o.formula = some true := by
  unfold StatusSound at hsound
  rw [hstatus] at hsound
  exact hsound s hmem hassume

/-- Every obligation produced by bounded classification satisfies
`StatusSound`. -/
theorem classifiedObligation_statusSound (site : Site) (ordinal : Nat)
    (assumptions : List Expr) (formula : Expr) (domain : List State) :
    StatusSound (mkClassifiedObligation site ordinal assumptions formula domain)
      domain := by
  unfold mkClassifiedObligation mkObligation
  unfold StatusSound
  dsimp only
  cases hv : classifyWithAssumptions domain assumptions formula with
  | proved =>
      simp only [verdictStatus]
      exact fun s hdom hassume =>
        classifyWithAssumptions_proved_sound (by simp [hv]) hdom hassume
  | failed =>
      simp only [verdictStatus]
      exact classifyWithAssumptions_failed_sound (by simp [hv])
  | unknown =>
      simp only [verdictStatus]
      intro s hfalse
      exact runtimeCheck_traps_on_false hfalse

theorem classifiedObligation_proved_sound {site ordinal assumptions formula domain s}
    (hstatus : (mkClassifiedObligation site ordinal assumptions formula domain).status
      = .proved)
    (hdom : s ∈ domain)
    (hassume : SatisfiesAssumptions assumptions s) :
    evalPred s formula = some true := by
  have hsound := classifiedObligation_statusSound site ordinal assumptions
    formula domain
  exact proved_obligation_never_false hsound hstatus hdom hassume

/-! ## Obligation identity and site binding -/

theorem bindSitesAux_fields {prior sites : List Site} {id : ObligationId}
    (h : id ∈ bindSitesAux prior sites) :
    ∃ s ∈ sites,
      id.defId = s.defId ∧ id.spanOffset = s.spanOffset ∧
      id.kind = s.kind ∧ id.context = s.context := by
  induction sites generalizing prior with
  | nil => simp [bindSitesAux] at h
  | cons s rest ih =>
      simp only [bindSitesAux, List.mem_cons] at h
      rcases h with hhead | htail
      · subst hhead
        exact ⟨s, by simp, by simp [ObligationId.ofSite]⟩
      · obtain ⟨t, ht, hf⟩ := ih htail
        exact ⟨t, by simp [ht], hf⟩

theorem bindSites_fields {sites : List Site} {id : ObligationId}
    (h : id ∈ bindSites sites) :
    ∃ s ∈ sites,
      id.defId = s.defId ∧ id.spanOffset = s.spanOffset ∧
      id.kind = s.kind ∧ id.context = s.context :=
  bindSitesAux_fields h

theorem bindSitesAux_length (prior : List Site) :
    ∀ sites : List Site, (bindSitesAux prior sites).length = sites.length
  | [] => rfl
  | _ :: rest => by
      simp [bindSitesAux, bindSitesAux_length ( _ :: prior) rest]

theorem bindSites_length (sites : List Site) :
    (bindSites sites).length = sites.length :=
  bindSitesAux_length [] sites

theorem bindObligation_id_matches_site (o : Obligation) (ordinal : Nat) :
    let b := bindObligation o ordinal
    b.id.defId = o.site.defId ∧ b.id.spanOffset = o.site.spanOffset ∧
      b.id.kind = o.site.kind ∧ b.id.context = o.site.context := by
  simp [bindObligation, ObligationId.ofSite]

theorem bindObligation_preserves_status (o : Obligation) (ordinal : Nat) :
    (bindObligation o ordinal).status = o.status :=
  rfl

theorem bindObligation_preserves_site (o : Obligation) (ordinal : Nat) :
    (bindObligation o ordinal).site = o.site :=
  rfl

theorem bindObligation_id_deterministic {o1 o2 : Obligation} {n1 n2 : Nat}
    (ho : o1.site = o2.site) (hn : n1 = n2) :
    (bindObligation o1 n1).id = (bindObligation o2 n2).id := by
  simp [bindObligation, ObligationId.ofSite, ho, hn]

theorem bindSites_deterministic {a b : List Site} (h : a = b) :
    bindSites a = bindSites b := by
  rw [h]

/-- Two equal sites in source order receive deterministic ordinals 0 and 1. -/
theorem bindSites_two_equal_sites (s : Site) :
    bindSites [s, s] =
      [ObligationId.ofSite s 0, ObligationId.ofSite s 1] := by
  simp [bindSites, bindSitesAux, countSame]

theorem bindSites_duplicate_ids_distinct (s : Site) :
    ObligationId.ofSite s 0 ≠ ObligationId.ofSite s 1 := by
  intro h
  simp [ObligationId.ofSite] at h

/-- Collision ordinals from source order are unique for the duplicate pair. -/
theorem bindSites_two_equal_sites_distinct_ids (s : Site) :
    (bindSites [s, s]).length = 2 ∧
      (bindSites [s, s]).get? 0 ≠ (bindSites [s, s]).get? 1 := by
  rw [bindSites_two_equal_sites]
  constructor
  · rfl
  · intro h
    simp at h
    exact bindSites_duplicate_ids_distinct s h

/-! ## Waivers and status policy -/

theorem applyWaiver_rejects_empty_reason {w : Waiver} {o : Obligation}
    (h : w.reason.isEmpty = true) :
    applyWaiver w o = .error "waiver missing justification" := by
  simp [applyWaiver, h]

theorem applyWaiver_matching_sets_waived {w : Waiver} {o : Obligation}
    (hreason : w.reason.isEmpty = false) (hid : w.id = o.id) :
    applyWaiver w o = .ok { o with status := .waived } := by
  simp [applyWaiver, hreason, hid]

theorem applyWaiver_nonmatching_preserves {w : Waiver} {o : Obligation}
    (hreason : w.reason.isEmpty = false) (hid : w.id ≠ o.id) :
    applyWaiver w o = .ok o := by
  simp [applyWaiver, hreason, hid]

theorem applyWaiver_matching_preserves_identity {w : Waiver} {o : Obligation}
    (hreason : w.reason.isEmpty = false) (hid : w.id = o.id) :
    ∃ o', applyWaiver w o = .ok o' ∧ o'.id = o.id ∧ o'.site = o.site ∧
      o'.formula = o.formula ∧ o'.assumptions = o.assumptions ∧
      o'.status = .waived := by
  refine ⟨{ o with status := .waived }, ?_, rfl, rfl, rfl, rfl, rfl⟩
  exact applyWaiver_matching_sets_waived hreason hid

theorem waived_not_proved : Status.isProved .waived = false := rfl

/-- A waiver never promotes any obligation to `proved`: if the output is
proved, the input was already proved. -/
theorem applyWaiver_never_proves {w : Waiver} {o o' : Obligation}
    (h : applyWaiver w o = .ok o')
    (hp : o'.status = .proved) : o.status = .proved := by
  cases hr : w.reason.isEmpty with
  | true => simp [applyWaiver, hr] at h
  | false =>
      by_cases hid : w.id = o.id
      · simp [applyWaiver, hr, hid] at h
        cases h
        simp at hp
      · simp [applyWaiver, hr, hid] at h
        cases h
        exact hp

/-- Waiving a matched obligation can never leave it marked `proved`, and it
cannot change the obligation identity. -/
theorem waiver_cannot_masquerade_as_proved {w : Waiver} {o : Obligation}
    (hreason : w.reason.isEmpty = false) (hid : w.id = o.id) :
    ∃ o', applyWaiver w o = .ok o' ∧ o'.status = .waived ∧
      Status.isProved o'.status = false ∧ o'.status ≠ .proved ∧
      o'.id = o.id ∧ o'.site = o.site := by
  refine ⟨{ o with status := .waived }, ?_, rfl, waived_not_proved, ?_, rfl, rfl⟩
  · exact applyWaiver_matching_sets_waived hreason hid
  · simp

theorem summarize_proved_eq_countStatus (os : List Obligation) :
    (summarize os).proved = countStatus .proved os := rfl

/-- Exact count of proved obligations only tracks status `proved`. -/
theorem countStatus_proved_step {o : Obligation} {os : List Obligation} :
    countStatus .proved (o :: os) =
      (if o.status = .proved then 1 else 0) + countStatus .proved os := rfl

/-- Application of a matched waiver yields a `waived` obligation that is not
counted as `proved` in the summary of the singleton list. -/
theorem waived_summary_not_proved {w : Waiver} {o : Obligation}
    (hreason : w.reason.isEmpty = false) (hid : w.id = o.id) :
    ∃ o', applyWaiver w o = .ok o' ∧
      (summarize [o']).proved = 0 ∧ (summarize [o']).waived = 1 := by
  refine ⟨{ o with status := .waived }, ?_, ?_, ?_⟩
  · exact applyWaiver_matching_sets_waived hreason hid
  · simp [summarize, countStatus, Status.isProved]
  · simp [summarize, countStatus]

/-! ## Termination measure for modeled loops -/

/-- With enough fuel (at least the current non-negative measure), a strictly
decreasing loop measure cannot time out. -/
theorem loopRun_terminates_with_fuel {guard : Nat → Bool} {body : Nat → Nat}
    (hdec : ∀ m, guard m = true → body m < m) :
    ∀ fuel m, m ≤ fuel → loopRun guard body fuel m ≠ .timeout := by
  intro fuel
  induction fuel with
  | zero =>
      intro m hm
      by_cases hg : guard m = true
      · have hlt := hdec m hg
        omega
      · have hg' : guard m = false := by
          cases h : guard m <;> simp_all
        simp [loopRun, hg']
  | succ fuel ih =>
      intro m hm
      by_cases hg : guard m = true
      · simp only [loopRun, hg, if_true]
        have hlt := hdec m hg
        exact ih (body m) (by omega)
      · have hg' : guard m = false := by
          cases h : guard m <;> simp_all
        simp [loopRun, hg']

/-- Terminating a modeled loop: initial fuel equal to the measure plus strict
decrease of the measure on every guard-true iteration implies exit, not
timeout. -/
theorem measured_loop_terminates {guard : Nat → Bool} {body : Nat → Nat}
    (hdec : ∀ m, guard m = true → body m < m) (m : Nat) :
    loopRun guard body m m ≠ .timeout :=
  loopRun_terminates_with_fuel hdec m m (Nat.le_refl m)

/-- A guard-false state exits immediately even with zero fuel. -/
theorem loopRun_guard_false_exits {guard : Nat → Bool} {body : Nat → Nat}
    {fuel m : Nat} (hg : guard m = false) :
    loopRun guard body fuel m = .exited m := by
  cases fuel <;> simp [loopRun, hg]

/-- Concrete countdown loop terminates at measure zero. -/
theorem countdown_loop_terminates :
    loopRun (fun m => decide (0 < m)) (fun m => m - 1) 5 5 = .exited 0 := by
  decide

/-! ## Machine-checked executable sanity checks (`#guard`) -/

private def s1 : State := [("x", .int 4)]
private def pTrue : Expr := .lt (.int 0) (.var "x")
private def pFalse : Expr := .lt (.var "x") (.int 0)

#guard evalPred s1 pTrue = some true
#guard evalPred s1 pFalse = some false
#guard checkPredicate s1 pFalse = .trapped contractViolationCode
#guard checkPredicate s1 (.var "nope") = .trapped contractViolationCode
#guard checkRequires s1 pTrue = .ok s1
#guard checkEnsures s1 (.int 4) (.eq (.var "result") (.int 4)) =
  .ok (("result", .int 4) :: s1)
#guard classify [s1] pTrue = .proved
#guard classify [s1, s1] pFalse = .failed

private def siteA : Site :=
  { defId := 1, spanOffset := 9, kind := .ensures, context := 0 }

private def oA : Obligation :=
  mkObligation siteA 0 .proved pTrue [] "f"

private def wA : Waiver := { id := oA.id, reason := "reviewed" }

private def waiverResult : Except String Obligation := applyWaiver wA oA

private def waivedFlag : Bool :=
  match waiverResult with
  | .ok o => o.status = .waived && o.id = oA.id && !Status.isProved o.status
  | .error _ => false

#guard waivedFlag
#guard bindSites [siteA, siteA] =
  [ObligationId.ofSite siteA 0, ObligationId.ofSite siteA 1]
#guard (bindObligation oA 3).id = ObligationId.ofSite siteA 3
#guard loopRun (fun m => decide (0 < m)) (fun m => m - 1) 4 4 = .exited 0
#guard checkDecreases s1 (.int (-2)) = .trapped contractViolationCode
#guard checkDecreases s1 (.int 0) = .ok s1


/-! ## Compositional summary soundness -/

theorem checkSummary_sound {domain : List State} {sm : CallSummary}
    (h : checkSummary domain sm = true) :
    ∀ st ∈ domain, SatisfiesAssumptions sm.pre st →
      ∀ p ∈ sm.post, evalPred st p = some true := by
  intro st hdom hpre p hpost
  unfold checkSummary at h
  have hst : st ∈ compliantDomain domain sm.pre := by
    unfold compliantDomain
    apply List.mem_filter.mpr
    refine ⟨hdom, ?_⟩
    apply List.all_eq_true.mpr
    intro q hq
    exact (isTrue?_iff (evalPred st q)).2 (hpre q hq)
  have hall := List.all_eq_true.mp h
  have hst2 := hall st hst
  have hp := List.all_eq_true.mp hst2 p hpost
  exact (isTrue?_iff (evalPred st p)).1 hp

theorem checkImplies_sound {domain : List State} {assumptions : List Expr}
    {goal : Expr} (h : checkImplies domain assumptions goal = true) :
    ∀ st ∈ domain, SatisfiesAssumptions assumptions st →
      evalPred st goal = some true := by
  intro st hdom hassume
  unfold checkImplies at h
  have hst : st ∈ compliantDomain domain assumptions := by
    unfold compliantDomain
    apply List.mem_filter.mpr
    refine ⟨hdom, ?_⟩
    apply List.all_eq_true.mpr
    intro q hq
    exact (isTrue?_iff (evalPred st q)).2 (hassume q hq)
  have hall := List.all_eq_true.mp h
  exact (isTrue?_iff (evalPred st goal)).1 (hall st hst)

theorem checkCallRequires_sound {domain : List State}
    {callerFacts : List Expr} {callee : CallSummary}
    (h : checkCallRequires domain callerFacts callee = true) :
    ∀ st ∈ domain, SatisfiesAssumptions callerFacts st →
      SatisfiesAssumptions callee.pre st := by
  intro st hdom hcaller q hq
  unfold checkCallRequires at h
  have hqcheck : checkImplies domain callerFacts q = true := by
    have hall := List.all_eq_true.mp h
    exact hall q hq
  exact checkImplies_sound hqcheck st hdom hcaller

/-- Compositional call composition: if a callee summary is valid over a domain
and a caller's facts establish the callee precondition over that domain, then
every callee postcondition holds at the call site. -/
theorem compose_call_sound {domain : List State} {callerFacts : List Expr}
    {callee : CallSummary}
    (hcallee : checkSummary domain callee = true)
    (hreq : checkCallRequires domain callerFacts callee = true) :
    ∀ st ∈ domain, SatisfiesAssumptions callerFacts st →
      ∀ p ∈ callee.post, evalPred st p = some true := by
  intro st hdom hcaller p hp
  exact checkSummary_sound hcallee st hdom
    (checkCallRequires_sound hreq st hdom hcaller) p hp

theorem runCallContract_ok_props {s : State} {pre post : List Expr}
    {result : Value} {s' : State}
    (h : runCallContract s pre result post = .ok s') :
    s' = s ∧
    (∀ p ∈ pre, evalPred s p = some true) ∧
    (∀ q ∈ post, evalPred (("result", result) :: s) q = some true) := by
  unfold runCallContract at h
  cases hpre : checkAll s pre with
  | trapped c => simp [hpre] at h
  | ok s1 =>
      have hpreprops := checkAll_ok_sound hpre
      simp only [hpre] at h
      cases hpost : checkAll (("result", result) :: s1) post with
      | trapped c => simp [hpost] at h
      | ok s2 =>
          simp only [hpost, RuntimeResult.ok.injEq] at h
          subst h
          have hpostprops := checkAll_ok_sound hpost
          refine ⟨rfl, hpreprops.2, ?_⟩
          intro q hq
          have hqtrue : evalPred (("result", result) :: s1) q = some true :=
            hpostprops.2 q hq
          rw [hpreprops.1] at hqtrue
          exact hqtrue

theorem runCallContract_fail_closed {s : State} {pre post : List Expr}
    {result : Value}
    (h : runCallContract s pre result post ≠ .ok s) :
    ∃ c, runCallContract s pre result post = .trapped c := by
  unfold runCallContract at *
  cases hpre : checkAll s pre with
  | trapped c => exact ⟨c, by simp [hpre]⟩
  | ok s1 =>
      simp only [hpre] at h ⊢
      cases hpost : checkAll (("result", result) :: s1) post with
      | trapped c => exact ⟨c, by simp [hpost]⟩
      | ok s2 =>
          simp [hpost] at h

end Lore.Contracts
