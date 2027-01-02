import OptimizerProofs

/-!
# Machine-checked translation validation for the core optimizer passes

The C optimizer in `src/ir/optimize.c` is not exposed as a Lean-checkable
certificate producer and is not refined by this file.  Instead, this module
provides an executable *translation-validation checker* for the documented
scalar core-CFG optimizer pass subset modeled in `OptimizerSemantics.lean`:

`Pass` certificates name one of the already-proved transformations (constant
folding/algebraic identities, intra-block copy propagation, dead pure
instruction elimination, unused-local store elimination, branch cleanup,
jump/fallthrough cleanup, or unreachable-block neutralization).  A candidate
output CFG is accepted only when:

1. every certificate pass's executable side condition holds on its input
   (`cfgLoads idx cfg = false` for unused-local store elimination, and a
   conservative no-incoming-edge test for unreachable-block deletion);
2. replaying the certified pass sequence from the input produces structural
   fields byte-for-byte identical to the candidate output's `entry`, `blocks`,
   `localTys`, `globalTys`, and `retTy`; and
3. the checker rejects any mismatch, missing side condition, or unsupported
   shape with an explicit error (fail closed).

Because call/builtin oracle fields are functions, executable equality checks
structure only; the soundness theorem takes oracle agreement
(`SameOracles before after`) as an explicit premise.  Under that premise,
`checkTransformation_sound` proves that an accepted transformation lies in the
reflexive-transitive closure `Star OptStep`, preserves `WellTyped`, and
preserves observed behavior (returned values, traps/faults, nontermination,
and fuel bounds) by reusing `OptimizerProofs.lean`.

Limits: this validates only the modeled basic-block pass subset and only when
the candidate is a pass-replay result with matching structure; it is not a
refinement of `src/ir/optimize.c`, not an SSA/register-allocation checker, and
does not validate cross-block dataflow, CSE, inlining, loops, or arbitrary
optimizer output that is not produced by the certified subset.
-/

namespace Lore.ValidateOptimizer

open Lore.Semantics
open Lore.Optimizer

/-- Structural pass certificate for the documented optimizer subset. -/
inductive Pass where
  | fold
  | copyProp
  | deadPure
  | elimUnusedStore (idx : Nat)
  | branchCleanup
  | flowCleanup
  | deadBlock (label : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- Structural equality of CFG fields (excluding the call/builtin oracles). -/
def sameShape (a b : Cfg) : Bool :=
  decide (a.entry = b.entry ∧ a.blocks = b.blocks ∧
    a.localTys = b.localTys ∧ a.globalTys = b.globalTys ∧
    a.retTy = b.retTy)

theorem sameShape_spec {a b : Cfg} (h : sameShape a b = true) :
    a.entry = b.entry ∧ a.blocks = b.blocks ∧
    a.localTys = b.localTys ∧ a.globalTys = b.globalTys ∧
    a.retTy = b.retTy := by
  exact of_decide_eq_true h

/-- Oracle equality premise for executable structural validation. -/
def SameOracles (a b : Cfg) : Prop :=
  a.callFn = b.callFn ∧ a.builtinFn = b.builtinFn

theorem eq_of_sameShape_sameOracles {a b : Cfg}
    (hs : sameShape a b = true) (ho : SameOracles a b) : a = b := by
  have h := sameShape_spec hs
  cases a
  cases b
  simp only [Cfg.mk.injEq]
  exact ⟨h.1, h.2.1, h.2.2.1, h.2.2.2.1, h.2.2.2.2, ho.1, ho.2⟩

/-! ## Conservative executable unreachable-block side condition -/

def cfgTermTargets : Term → List Nat
  | .jmp t => [t]
  | .jz t => [t]
  | .jnz t => [t]
  | .ret => []
  | .fall => []

/-- Conservative edge test matching both explicit terminator targets and the
fallthrough position (the model's `Edge.fall` relation includes the layout
fallthrough edge). -/
def blockHasEdgeTo (cfg : Cfg) (b : Block) (d : Nat) : Bool :=
  (cfgTermTargets b.term).contains d ||
    match fallBlock? cfg b.label with
    | some nb => nb.label == d
    | none => false

/-- Fail-closed syntactic non-entry/no-incoming test.  This is stricter than
needed for some unreachable blocks but is directly checkable and proved sound
for `Reachable`. -/
def noIncomingEdge (cfg : Cfg) (d : Nat) : Bool :=
  (!(cfg.entry == d)) &&
    cfg.blocks.all (fun b => !(blockHasEdgeTo cfg b d))

theorem findBlock?_label {cfg : Cfg} {l : Nat} {b : Block}
    (h : findBlock? cfg l = some b) : b.label = l := by
  obtain ⟨i, hl⟩ := findBlock?_spec h
  exact (lookupBlock_spec hl).2

theorem lookupBlock_mem {blocks : List Block} {id i : Nat} {b : Block}
    (h : lookupBlock blocks id = some (i, b)) : b ∈ blocks := by
  induction blocks generalizing i with
  | nil => simp [lookupBlock] at h
  | cons x xs ih =>
      unfold lookupBlock at h
      by_cases hx : x.label = id
      · simp only [hx, if_true, Option.some.injEq, Prod.mk.injEq] at h
        rcases h with ⟨rfl, rfl⟩
        simp
      · simp only [hx, if_false] at h
        cases hl : lookupBlock xs id with
        | none => simp [hl] at h
        | some p =>
            rcases p with ⟨j, y⟩
            simp only [hl, Option.some.injEq, Prod.mk.injEq] at h
            rcases h with ⟨_, hyb⟩
            subst hyb
            exact List.mem_cons_of_mem _ (ih hl)

theorem findBlock?_mem {cfg : Cfg} {l : Nat} {b : Block}
    (h : findBlock? cfg l = some b) : b ∈ cfg.blocks := by
  obtain ⟨i, hl⟩ := findBlock?_spec h
  exact lookupBlock_mem hl

theorem edge_hasEdgeTo {cfg : Cfg} {l l' : Nat} (h : Edge cfg l l') :
    ∃ b, findBlock? cfg l = some b ∧ blockHasEdgeTo cfg b l' = true := by
  cases h with
  | jmp hfind hterm =>
      exact ⟨_, hfind, by simp [blockHasEdgeTo, cfgTermTargets, hterm]⟩
  | fall hfind hfall =>
      rename_i b nb
      refine ⟨b, hfind, ?_⟩
      have hlbl : b.label = _ := findBlock?_label hfind
      simp [blockHasEdgeTo, hlbl, hfall]
  | jzTarget hfind hterm =>
      rename_i target
      exact ⟨target, hfind, by simp [blockHasEdgeTo, cfgTermTargets, hterm]⟩
  | jzFall hfind hterm hfall =>
      rename_i b nb target
      refine ⟨b, hfind, ?_⟩
      have hlbl : b.label = _ := findBlock?_label hfind
      simp [blockHasEdgeTo, cfgTermTargets, hterm, hlbl, hfall]
  | jnzTarget hfind hterm =>
      rename_i target
      exact ⟨target, hfind, by simp [blockHasEdgeTo, cfgTermTargets, hterm]⟩
  | jnzFall hfind hterm hfall =>
      rename_i b nb target
      refine ⟨b, hfind, ?_⟩
      have hlbl : b.label = _ := findBlock?_label hfind
      simp [blockHasEdgeTo, cfgTermTargets, hterm, hlbl, hfall]

theorem all_false_of_mem {α : Type} {l : List α} {p : α → Bool} {x : α}
    (hx : x ∈ l) (hp : p x = false) : l.all p = false := by
  induction l with
  | nil => cases hx
  | cons a as ih =>
      simp only [List.mem_cons] at hx
      cases hx with
      | inl heq =>
          subst heq
          simp [hp]
      | inr htail =>
          simp [ih htail]

theorem noIncomingEdge_not_reachable {cfg : Cfg} {d : Nat}
    (h : noIncomingEdge cfg d = true) : ¬ Reachable cfg d := by
  intro hr
  have hfalse : noIncomingEdge cfg d = false := by
    induction hr with
    | entry =>
        unfold noIncomingEdge
        simp
    | @step l l' _hrl hedge _ihl =>
        obtain ⟨b, hfind, hhas⟩ := edge_hasEdgeTo hedge
        have hmem : b ∈ cfg.blocks := findBlock?_mem hfind
        have hall : cfg.blocks.all (fun x => !(blockHasEdgeTo cfg x l')) = false :=
          all_false_of_mem hmem (by simp [hhas])
        unfold noIncomingEdge
        simp [hall]
  rw [hfalse] at h
  simp at h

/-! ## Executable pass replay and validation -/

def runPass (cfg : Cfg) : Pass → Except String Cfg
  | .fold => .ok (foldCfg cfg)
  | .copyProp => .ok (copyPropCfg cfg)
  | .deadPure => .ok (deadPureCfg cfg)
  | .elimUnusedStore idx =>
      if cfgLoads idx cfg = true then
        .error "elimUnusedStore requires an unused local"
      else
        .ok (elimUnusedStoreCfg idx cfg)
  | .branchCleanup => .ok (branchCleanupCfg cfg)
  | .flowCleanup => .ok (flowCleanupCfg cfg)
  | .deadBlock d =>
      if noIncomingEdge cfg d = true then
        .ok (deleteBlock cfg d)
      else
        .error "deadBlock requires a block with no incoming edge"

theorem runPass_optStep {cfg cfg' : Cfg} {p : Pass}
    (h : runPass cfg p = .ok cfg') : OptStep cfg cfg' := by
  cases p with
  | fold =>
      simp only [runPass, Except.ok.injEq] at h
      subst h
      exact OptStep.fold cfg
  | copyProp =>
      simp only [runPass, Except.ok.injEq] at h
      subst h
      exact OptStep.copyProp cfg
  | deadPure =>
      simp only [runPass, Except.ok.injEq] at h
      subst h
      exact OptStep.deadPure cfg
  | elimUnusedStore idx =>
      unfold runPass at h
      by_cases hl : cfgLoads idx cfg = true
      · simp [hl] at h
      · have hf : cfgLoads idx cfg = false := by
          cases hb : cfgLoads idx cfg <;> simp_all
        simp only [hf, Bool.false_eq_true, if_false, Except.ok.injEq] at h
        subst h
        exact OptStep.elimUnusedStore cfg idx hf
  | branchCleanup =>
      simp only [runPass, Except.ok.injEq] at h
      subst h
      exact OptStep.branchCleanup cfg
  | flowCleanup =>
      simp only [runPass, Except.ok.injEq] at h
      subst h
      exact OptStep.flowCleanup cfg
  | deadBlock d =>
      unfold runPass at h
      by_cases hd : noIncomingEdge cfg d = true
      · simp only [hd, if_true, Except.ok.injEq] at h
        subst h
        exact OptStep.deadBlock cfg d (noIncomingEdge_not_reachable hd)
      · simp [hd] at h

theorem runPass_oracles {cfg cfg' : Cfg} {p : Pass}
    (h : runPass cfg p = .ok cfg') :
    cfg'.callFn = cfg.callFn ∧ cfg'.builtinFn = cfg.builtinFn := by
  cases p with
  | fold => simp [runPass] at h; subst h; exact ⟨rfl, rfl⟩
  | copyProp => simp [runPass] at h; subst h; exact ⟨rfl, rfl⟩
  | deadPure => simp [runPass] at h; subst h; exact ⟨rfl, rfl⟩
  | elimUnusedStore idx =>
      unfold runPass at h
      by_cases hl : cfgLoads idx cfg = true
      · simp [hl] at h
      · simp only [hl, if_false, Except.ok.injEq] at h
        subst h
        exact ⟨rfl, rfl⟩
  | branchCleanup => simp [runPass] at h; subst h; exact ⟨rfl, rfl⟩
  | flowCleanup => simp [runPass] at h; subst h; exact ⟨rfl, rfl⟩
  | deadBlock d =>
      unfold runPass at h
      by_cases hd : noIncomingEdge cfg d = true
      · simp only [hd, if_true, Except.ok.injEq] at h
        subst h
        exact ⟨rfl, rfl⟩
      · simp [hd] at h

def runSequence (cfg : Cfg) : List Pass → Except String Cfg
  | [] => .ok cfg
  | p :: ps => do
      let mid ← runPass cfg p
      runSequence mid ps

theorem runSequence_optStep {cfg cfg' : Cfg} {ps : List Pass}
    (h : runSequence cfg ps = .ok cfg') : Star OptStep cfg cfg' := by
  induction ps generalizing cfg with
  | nil =>
      simp only [runSequence, Except.ok.injEq] at h
      subst h
      exact Star.refl cfg
  | cons p ps ih =>
      unfold runSequence at h
      simp only [bind, Except.bind] at h
      cases hr : runPass cfg p with
      | error e => simp [hr] at h
      | ok mid =>
          simp only [hr, Except.ok.injEq] at h
          exact Star.step (runPass_optStep hr) (ih h)

theorem runSequence_oracles {cfg cfg' : Cfg} {ps : List Pass}
    (h : runSequence cfg ps = .ok cfg') :
    cfg'.callFn = cfg.callFn ∧ cfg'.builtinFn = cfg.builtinFn := by
  induction ps generalizing cfg with
  | nil =>
      simp only [runSequence, Except.ok.injEq] at h
      subst h
      exact ⟨rfl, rfl⟩
  | cons p ps ih =>
      unfold runSequence at h
      simp only [bind, Except.bind] at h
      cases hr : runPass cfg p with
      | error e => simp [hr] at h
      | ok mid =>
          simp only [hr, Except.ok.injEq] at h
          have hm := runPass_oracles hr
          have ht := ih h
          exact ⟨ht.1.trans hm.1, ht.2.trans hm.2⟩

/-- Validate that `after` is exactly the result of replaying the certified
pass sequence on `before` (structural fields), failing closed otherwise. -/
def checkTransformation (before after : Cfg) (ps : List Pass) : Except String Unit := do
  let expected ← runSequence before ps
  if sameShape expected after = true then
    pure ()
  else
    throw "candidate output does not match certified pass replay"

theorem checkTransformation_expected {before after : Cfg} {ps : List Pass}
    (h : checkTransformation before after ps = .ok ()) :
    ∃ expected, runSequence before ps = .ok expected ∧
      sameShape expected after = true := by
  unfold checkTransformation at h
  simp only [bind, Except.bind] at h
  cases hr : runSequence before ps with
  | error e => simp [hr] at h
  | ok expected =>
      simp only [hr] at h
      by_cases hs : sameShape expected after = true
      · exact ⟨expected, rfl, hs⟩
      · simp [hs] at h

/-- Accepted translation validation certificates are sound: the candidate is
in the finite composition closure of the proved optimizer passes, preserves
well-typedness, and preserves all observations (returned value, trap/fault,
nontermination, fuel/step bounds) on well-typed configurations. -/
theorem checkTransformation_sound {before after : Cfg} {ps : List Pass}
    (h : checkTransformation before after ps = .ok ())
    (ho : SameOracles before after) :
    Star OptStep before after ∧
    (before.WellTyped → after.WellTyped) ∧
    (∀ (fuel : Nat) (stack locals globals : List Val),
      before.WellTyped →
      ConfigTyped before before.entry stack locals globals →
      observeFuel after fuel after.entry stack locals globals =
        observeFuel before fuel before.entry stack locals globals) ∧
    (∀ (fuel : Nat) (stack locals globals : List Val) (o : Outcome),
      before.WellTyped →
      ConfigTyped before before.entry stack locals globals →
      (HaltsWithin after fuel after.entry stack locals globals o ↔
        HaltsWithin before fuel before.entry stack locals globals o)) := by
  obtain ⟨expected, hr, hs⟩ := checkTransformation_expected h
  have hstar : Star OptStep before expected := runSequence_optStep hr
  have hor := runSequence_oracles hr
  have heq : after = expected := by
    have hshape := sameShape_spec hs
    have hoExpCall : expected.callFn = after.callFn := by
      rw [hor.1, ho.1]
    have hoExpBuiltin : expected.builtinFn = after.builtinFn := by
      rw [hor.2, ho.2]
    cases expected
    cases after
    simp only [Cfg.mk.injEq]
    exact ⟨hshape.1.symm, hshape.2.1.symm, hshape.2.2.1.symm,
      hshape.2.2.2.1.symm, hshape.2.2.2.2.symm, hoExpCall.symm, hoExpBuiltin.symm⟩
  subst heq
  refine ⟨hstar, ?_, ?_, ?_⟩
  · intro hwt
    exact star_wellTyped hstar hwt
  · intro fuel stack locals globals hwt hc
    exact star_observes hstar hwt fuel stack locals globals hc
  · intro fuel stack locals globals o hwt hc
    exact star_haltsWithin_iff hstar hwt fuel stack locals globals hc o

/-! ## Executable sanity checks -/

def isOkCfg : Except String Cfg → Bool
  | .ok _ => true
  | .error _ => false

def isOkUnit : Except String Unit → Bool
  | .ok () => true
  | .error _ => false

def isErrUnit : Except String Unit → Bool
  | .error _ => true
  | .ok () => false

def vSampleCfg (blocks : List Block) : Cfg :=
  { entry := 0
    blocks := blocks
    localTys := [.i32, .i32]
    globalTys := []
    retTy := .i32
    callFn := fun _ _ retTy _ =>
      match retTy with
      | .bool => .bool false
      | .i32 => .i32 0
      | .i64 => .i64 0
      | .u32 => .u32 0
      | .u64 => .u64 0
    builtinFn := fun _ _ retTy _ =>
      match retTy with
      | .bool => .bool false
      | .i32 => .i32 0
      | .i64 => .i64 0
      | .u32 => .u32 0
      | .u64 => .u64 0 }

def foldCfgSample : Cfg :=
  vSampleCfg
    [ { label := 0
        inTy := []
        body :=
          [ .pushI32 (BitVec.ofInt 32 2)
          , .pushI32 (BitVec.ofInt 32 3)
          , .binary .add .i32 ]
        term := .ret } ]

def foldResult : Cfg := foldCfg foldCfgSample

#guard isOkUnit (checkTransformation foldCfgSample foldResult [Pass.fold]) = true
#guard isOkCfg (runPass foldCfgSample .fold) = true
#guard sameShape foldResult (foldCfg foldCfgSample) = true
#guard isErrUnit (checkTransformation foldCfgSample foldCfgSample [Pass.fold]) = true

def unusedStoreCfg : Cfg :=
  vSampleCfg
    [ { label := 0
        inTy := [.i32]
        body := [.storeLocal 0 .i32, .pushI32 (BitVec.ofInt 32 9)]
        term := .ret } ]

#guard isOkCfg (runPass unusedStoreCfg (.elimUnusedStore 0)) = true

def loadedCfg : Cfg :=
  vSampleCfg
    [ { label := 0
        inTy := []
        body := [.loadLocal 0 .i32]
        term := .ret } ]

#guard isOkCfg (runPass loadedCfg (.elimUnusedStore 0)) = false

def unreachableFirstCfg : Cfg :=
  { vSampleCfg
      [ { label := 0
          inTy := []
          body := [.pushI32 (BitVec.ofInt 32 1)]
          term := .ret }
      , { label := 1
          inTy := []
          body := [.pushI32 (BitVec.ofInt 32 2)]
          term := .ret } ] with
    entry := 1 }

#guard noIncomingEdge unreachableFirstCfg 0 = true
#guard isOkCfg (runPass unreachableFirstCfg (.deadBlock 0)) = true
#guard noIncomingEdge unreachableFirstCfg 1 = false
#guard isOkCfg (runPass unreachableFirstCfg (.deadBlock 1)) = false

def seqResult : Cfg :=
  let a := foldCfg foldCfgSample
  let b := deadPureCfg a
  b

#guard isOkUnit (checkTransformation foldCfgSample seqResult
  [Pass.fold, Pass.deadPure]) = true
#guard isOkUnit (checkTransformation foldCfgSample foldResult
  [Pass.copyProp]) = false

-- A two-step dead-pure cleanup on a concrete block.
def deadPureCfgSample : Cfg :=
  vSampleCfg
    [ { label := 0
        inTy := []
        body := [.pushI32 1, .pop, .pushI32 2, .pop,
                 .pushI32 (BitVec.ofInt 32 7)]
        term := .ret } ]

#guard isOkUnit (checkTransformation deadPureCfgSample
  (deadPureCfg deadPureCfgSample) [Pass.deadPure]) = true

end Lore.ValidateOptimizer
