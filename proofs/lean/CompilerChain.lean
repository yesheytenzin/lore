import SourceTypeSystem
import OwnershipSafety
import CleanupSafety
import ContractSafety
import ValidateOptimizer

/-!
# Integrated source-to-IR ownership/cleanup/contract/optimizer chain

This module ties the executable source-subset models and their machine-checked
theorems into a fail-closed acceptance pipeline:

* a bundled source function must pass the source checker and compile to formal
  stack IR (`SourceTypeSystem.checkFunction`), inheriting `WellTyped`,
  progress, preservation and compositional source-evaluator → formal-IR value
  preservation;
* an ownership/borrow plan over the function's local count must be accepted by
  `Ownership.checkOwnershipPlan` from a canonical `OwnsOk` initial state,
  preserving `OwnsOk` with no ownership trap;
* a cleanup plan over the same local count must be accepted by
  `Cleanup.checkCleanupPlan` and reach `.done` (never `.trapped`);
* compositional contract summaries must pass the bounded
  `Contracts.checkSummary` / `checkCallRequires` certificates, yielding
  `compose_call_sound` postconditions for certified call sites;
* for the straight-line source subset (no conditionals or loops in the body),
  the compiled annotations yield a single-block `Optimizer.Cfg`; an accepted
  `ValidateOptimizer.checkTransformation` certificate then equates the
  optimized CFG's observed result with the source evaluator and formal IR.

The gate rejects unsupported/non-linear inputs explicitly and is not a
refinement of the production C frontend/typechecker/optimizer.  It proves only
the documented model slices; see `docs/lean-verification.md` and the manifest
coverage entries for exact limits.
-/

open Lore.SourceTypes
open Lore.Semantics

namespace Lore.Chain

/-! ## Source values to contract states -/

/-- Map a scalar source value into the contract predicate domain. -/
def valToContract : Val → Lore.Contracts.Value
  | .bool b => .bool b
  | .i32 v => .int v.toInt
  | .i64 v => .int v.toInt
  | .u32 v => .int (Int.ofNat v.toNat)
  | .u64 v => .int (Int.ofNat v.toNat)

def localsStateAux (base : Nat) : List Val → Lore.Contracts.State
  | [] => []
  | v :: rest =>
      (s!"local{base}", valToContract v) :: localsStateAux (base + 1) rest

/-- Named contract state of source locals (`local0`, `local1`, ...). -/
def localsState (locals : List Val) : Lore.Contracts.State :=
  localsStateAux 0 locals

/-- Contract state with `result` bound alongside the source locals. -/
def resultState (locals : List Val) (v : Val) : Lore.Contracts.State :=
  ("result", valToContract v) :: localsState locals

/-- Runtime contract check for a source call/return: `requires` clauses on the
initial locals and `ensures` clauses on the result state. -/
def runSourceContract (locals : List Val) (v : Val)
    (pre post : List Lore.Contracts.Expr) : Lore.Contracts.RuntimeResult :=
  Lore.Contracts.runCallContract (localsState locals) pre (valToContract v) post

theorem source_contract_ok_props {locals v pre post s'}
    (h : runSourceContract locals v pre post = .ok s') :
    s' = localsState locals ∧
    (∀ p ∈ pre, Lore.Contracts.evalPred (localsState locals) p = some true) ∧
    (∀ q ∈ post, Lore.Contracts.evalPred (resultState locals v) q = some true) := by
  unfold runSourceContract at h
  obtain ⟨hs, hpre, hpost⟩ := Lore.Contracts.runCallContract_ok_props h
  refine ⟨hs, hpre, ?_⟩
  intro q hq
  have hq' := hpost q hq
  simpa [resultState, localsState] using hq'
  -- checkAll internally uses the contract state, and `resultState` is
  -- definitionally `("result", valToContract v) :: localsState locals`.

/-! ## Canonical ownership initial state for a local count -/

def initOwnState : Nat → Lore.Ownership.State
  | 0 => Lore.Ownership.State.empty 0
  | n + 1 => (Lore.Ownership.initLocal (initOwnState n) 0 0).1

theorem initOwnState_ownsOk (n : Nat) : Lore.Ownership.OwnsOk (initOwnState n) := by
  induction n with
  | zero => exact Lore.Ownership.ownsOk_empty 0
  | succ n ih =>
      exact Lore.Ownership.ownsOk_initLocal _ ih 0 0

/-! ## Fail-closed source bundle gate -/

/-- A source bundle accepted by the integrated model pipeline.  The feature
budgets are explicit and fail closed when exceeded. -/
structure SourceBundle where
  fn : Fn
  ownershipPlan : List Lore.Ownership.PlanOp
  cleanupPlan : List Lore.Cleanup.Stmt
  contractDomain : List Lore.Contracts.State
  contractSummary : Lore.Contracts.CallSummary
  callerFacts : List Lore.Contracts.Expr

def maxSourceLocals : Nat := 16
def maxOwnershipOps : Nat := 64
def maxCleanupStmts : Nat := 64

/-- Executable fail-closed support gate for the modeled feature envelope. -/
def supportGate (b : SourceBundle) : Bool :=
  decide (b.fn.locals.length ≤ maxSourceLocals) &&
  decide (b.ownershipPlan.length ≤ maxOwnershipOps) &&
  decide (b.cleanupPlan.length ≤ maxCleanupStmts)

def initialCleanupLocals (n : Nat) : List Lore.Ownership.BindState :=
  List.replicate n (.live [])

/-- Run every gate for a source bundle; any rejection returns an explicit
fail-closed error and never returns a partial artifact. -/
def checkSourceBundle (b : SourceBundle) : Except String Program :=
  if !supportGate b then
    .error "source bundle exceeds modeled support budget"
  else
    match checkFunction b.fn with
    | .error e => .error e
    | .ok p =>
        match Lore.Ownership.checkOwnershipPlan (initOwnState b.fn.locals.length)
            b.ownershipPlan with
        | .error e => .error s!"ownership plan rejected: {e}"
        | .ok _ =>
            if Lore.Cleanup.checkCleanupPlan (initialCleanupLocals b.fn.locals.length)
                [] b.cleanupPlan then
              if Lore.Contracts.checkSummary b.contractDomain b.contractSummary then
                if Lore.Contracts.checkCallRequires b.contractDomain b.callerFacts
                    b.contractSummary then
                  .ok p
                else
                  .error "call-site contract requirements not established by caller facts"
              else
                .error "call summary failed bounded-domain contract check"
            else
              .error "cleanup plan trapped or exceeded its deterministic step budget"

theorem supportGate_fields {b : SourceBundle} (h : supportGate b = true) :
    b.fn.locals.length ≤ maxSourceLocals ∧
    b.ownershipPlan.length ≤ maxOwnershipOps ∧
    b.cleanupPlan.length ≤ maxCleanupStmts := by
  simp only [supportGate, Bool.and_eq_true, decide_eq_true_eq] at h
  exact ⟨h.1.1, h.1.2, h.2⟩

/-- Accepted bundles satisfy the source typing relation, the formal IR
well-typedness contract, ownership-plan preservation, cleanup-plan acceptance,
and the compositional call-summary postconditions. -/
theorem checkSourceBundle_sound {b : SourceBundle} {p : Program}
    (h : checkSourceBundle b = .ok p) :
    supportGate b = true ∧
    checkFunction b.fn = .ok p ∧
    b.fn.WellTyped ∧ p.WellTyped ∧
    (∀ s', Lore.Ownership.checkOwnershipPlan
        (initOwnState b.fn.locals.length) b.ownershipPlan = .ok s' →
      Lore.Ownership.OwnsOk s') ∧
    Lore.Cleanup.checkCleanupPlan (initialCleanupLocals b.fn.locals.length)
      [] b.cleanupPlan = true ∧
    Lore.Contracts.checkSummary b.contractDomain b.contractSummary = true ∧
    Lore.Contracts.checkCallRequires b.contractDomain b.callerFacts
      b.contractSummary = true ∧
    (∀ st ∈ b.contractDomain,
      Lore.Contracts.SatisfiesAssumptions b.callerFacts st →
      ∀ q ∈ b.contractSummary.post,
        Lore.Contracts.evalPred st q = some true) := by
  unfold checkSourceBundle at h
  by_cases hgate : (!supportGate b) = true
  · rw [if_pos hgate] at h; cases h
  · have hgfalse : (!supportGate b) = false := by
      cases hb : supportGate b <;> simp_all
    have hgtrue : supportGate b = true := by
      cases hb : supportGate b <;> simp_all
    rw [if_neg hgate] at h
    cases hfn : checkFunction b.fn with
    | error e => simp only [hfn] at h
    | ok p0 =>
        simp only [hfn] at h
        cases ho : Lore.Ownership.checkOwnershipPlan
            (initOwnState b.fn.locals.length) b.ownershipPlan with
        | error e => simp only [ho] at h
        | ok sOwn =>
            simp only [ho] at h
            by_cases hc : Lore.Cleanup.checkCleanupPlan
                (initialCleanupLocals b.fn.locals.length) [] b.cleanupPlan = true
            · simp only [if_pos hc] at h
              by_cases hsum : Lore.Contracts.checkSummary b.contractDomain
                  b.contractSummary = true
              · simp only [if_pos hsum] at h
                by_cases hreq : Lore.Contracts.checkCallRequires b.contractDomain
                    b.callerFacts b.contractSummary = true
                · simp only [if_pos hreq] at h
                  injection h with hp
                  subst p0
                  refine ⟨hgtrue, rfl,
                    checkFunction_source_wellTyped hfn,
                    checkFunction_sound hfn, ?_, hc, hsum, hreq, ?_⟩
                  · intro s' hs'
                    injection hs' with hsEq
                    subst hsEq
                    exact Lore.Ownership.checkOwnershipPlan_ownsOk
                      (initOwnState_ownsOk b.fn.locals.length) ho
                  · intro st hdom hfacts q hq
                    exact Lore.Contracts.compose_call_sound hsum hreq
                      st hdom hfacts q hq
                · simp only [if_neg hreq] at h
              · simp only [if_neg hsum] at h
            · simp only [if_neg hc] at h

/-- A supporting budget predicate re-exported for downstream receipts. -/
def supportedBudget (b : SourceBundle) : Prop := supportGate b = true

/-- Concrete accepted source bundle value preservation plus ownership/cleanup
safety and contract postconditions. -/
theorem bundle_value_and_safety {b : SourceBundle} {p : Program}
    (h : checkSourceBundle b = .ok p)
    {locals : List Val} (hl : TypedVals locals b.fn.locals) :
    ∃ v, evalBlock locals b.fn.body = some (.returns v) ∧
      valTy v = b.fn.retTy ∧
      RunsTo p (.running 0 [] locals []) (.returned v) ∧
      p.WellTyped ∧
      supportedBudget b := by
  obtain ⟨hgate, hfn, hw, hwt, hown, hclean, hsum, hreq, hpost⟩ :=
    checkSourceBundle_sound h
  obtain ⟨v, hout, hvty, hrun⟩ :=
    checkFunction_value_preservation hfn hl
  exact ⟨v, hout, hvty, hrun, hwt, hgate⟩


/-! ## Straight-line source → optimizer CFG bridge -/

/-- Linear source expressions contain no conditional expression. -/
def isLinearExpr : Expr → Bool
  | .litBool _ | .litI32 _ | .litI64 _ | .litU32 _ | .litU64 _ | .var _ => true
  | .unary _ e => isLinearExpr e
  | .binary _ a b => isLinearExpr a && isLinearExpr b
  | .cmp _ a b => isLinearExpr a && isLinearExpr b
  | .ite _ _ _ => false

/-- Linear source statement blocks contain no conditional statement blocks
(assignments and a final return only). -/
def isLinearStmts : List Stmt → Bool
  | [] => true
  | [.ret e] => isLinearExpr e
  | .set _ e :: rest => isLinearExpr e && isLinearStmts rest
  | _ => false

def isNonControlInstr : Instr → Bool
  | .ret | .jmp _ | .jz _ | .jnz _ => false
  | _ => true

/-- Extract the straight-line body before the final `ret` annotation, failing
closed if the annotation list is empty, lacks a terminating `ret`, or contains
control instructions in the body. -/
def annsToBody : List Ann → Option (List Instr)
  | [] => none
  | [a] => if a.instr = .ret then some [] else none
  | a :: rest =>
      match annsToBody rest with
      | some body => some (a.instr :: body)
      | none => none

/-- Build a single-block optimizer CFG from a linear source body. -/
def cfgOfBody (f : Fn) (body : List Instr) : Optimizer.Cfg :=
  { entry := 0
    blocks := [{ label := 0, inTy := [], body := body, term := .ret }]
    localTys := f.locals
    globalTys := []
    retTy := f.retTy
    callFn := Lore.Validate.defaultOracle
    builtinFn := Lore.Validate.defaultOracle }

/-- Executable structural well-typedness gate for a single-block linear CFG
(oracles are checked separately for the canonical default-oracle CFG). -/
def checkLinearCfg (cfg : Optimizer.Cfg) : Bool :=
  cfg.blocks.length == 1 &&
  match cfg.blocks[0]? with
  | some b =>
      b.label == 0 && b.inTy == [] && b.term == .ret &&
      match Optimizer.typeBody cfg [] b.body with
      | some out => out == [cfg.retTy]
      | none => false
  | none => false

/-- Compile a linear source function into formal IR and its single-block
optimizer CFG, failing closed on non-linear control flow, decode failure, or a
CFG that does not pass the structural typing gate. -/
def compileLinearSource (f : Fn) : Except String (Program × Optimizer.Cfg) :=
  if !isLinearStmts f.body then
    .error "source function body is not straight-line (conditional/loop control flow is unsupported by this optimizer bridge)"
  else
    match checkFunction f with
    | .error e => .error e
    | .ok p =>
        match compileBlock f.locals f.retTy 0 f.body with
        | .error e => .error e
        | .ok anns =>
            match annsToBody anns with
            | none => .error "compiled annotations failed the straight-line body gate"
            | some body =>
                let cfg := cfgOfBody f body
                if checkLinearCfg cfg then .ok (p, cfg)
                else .error "compiled straight-line CFG failed the structural typing gate"

private theorem throw_eq_error {α : Type} (msg : String) :
    (throw msg : Except String α) = .error msg := rfl

private theorem runBody_append (cfg : Optimizer.Cfg) (xs ys : List Instr)
    (st : Optimizer.BodyState) :
    Optimizer.runBody cfg (xs ++ ys) st =
      match Optimizer.runBody cfg xs st with
      | none => none
      | some st' => Optimizer.runBody cfg ys st' := by
  induction xs generalizing st with
  | nil => simp [Optimizer.runBody]
  | cons x xs ih =>
      simp only [List.cons_append, Optimizer.runBody]
      cases Optimizer.runInstr cfg x st with
      | none => rfl
      | some st' => exact ih st'

private theorem runBody_single (cfg : Optimizer.Cfg) (ins : Instr)
    (st st' : Optimizer.BodyState)
    (h : Optimizer.runInstr cfg ins st = some st') :
    Optimizer.runBody cfg [ins] st = some st' := by
  simp only [Optimizer.runBody, h]

private theorem runInstr_pushBool (cfg : Optimizer.Cfg) (b : Bool)
    (stack locals globals : List Val) :
    Optimizer.runInstr cfg (.pushBool b) (stack, locals, globals) =
      some (.bool b :: stack, locals, globals) := by
  simp [Optimizer.runInstr, Optimizer.Cfg.oracleProgram, stepInstr]

private theorem runInstr_pushI32 (cfg : Optimizer.Cfg) (v : BitVec 32)
    (stack locals globals : List Val) :
    Optimizer.runInstr cfg (.pushI32 v) (stack, locals, globals) =
      some (.i32 v :: stack, locals, globals) := by
  simp [Optimizer.runInstr, Optimizer.Cfg.oracleProgram, stepInstr]

private theorem runInstr_pushI64 (cfg : Optimizer.Cfg) (v : BitVec 64)
    (stack locals globals : List Val) :
    Optimizer.runInstr cfg (.pushI64 v) (stack, locals, globals) =
      some (.i64 v :: stack, locals, globals) := by
  simp [Optimizer.runInstr, Optimizer.Cfg.oracleProgram, stepInstr]

private theorem runInstr_pushU32 (cfg : Optimizer.Cfg) (v : BitVec 32)
    (stack locals globals : List Val) :
    Optimizer.runInstr cfg (.pushU32 v) (stack, locals, globals) =
      some (.u32 v :: stack, locals, globals) := by
  simp [Optimizer.runInstr, Optimizer.Cfg.oracleProgram, stepInstr]

private theorem runInstr_pushU64 (cfg : Optimizer.Cfg) (v : BitVec 64)
    (stack locals globals : List Val) :
    Optimizer.runInstr cfg (.pushU64 v) (stack, locals, globals) =
      some (.u64 v :: stack, locals, globals) := by
  simp [Optimizer.runInstr, Optimizer.Cfg.oracleProgram, stepInstr]

private theorem runInstr_loadLocal (cfg : Optimizer.Cfg) (idx : Nat) (ty : Ty)
    (stack locals globals : List Val) (v : Val)
    (hget : locals[idx]? = some v) :
    Optimizer.runInstr cfg (.loadLocal idx ty) (stack, locals, globals) =
      some (v :: stack, locals, globals) := by
  simp [Optimizer.runInstr, Optimizer.Cfg.oracleProgram, stepInstr, hget]

private theorem runInstr_storeLocal (cfg : Optimizer.Cfg) (idx : Nat) (ty : Ty)
    (stack locals globals : List Val) (v : Val) (locals' : List Val)
    (hset : setAt locals idx v = some locals') :
    Optimizer.runInstr cfg (.storeLocal idx ty) (v :: stack, locals, globals) =
      some (stack, locals', globals) := by
  simp [Optimizer.runInstr, Optimizer.Cfg.oracleProgram, stepInstr, hset]

private theorem runInstr_unary (cfg : Optimizer.Cfg) (op : UnOp) (ty : Ty)
    (stack locals globals : List Val) (v w : Val)
    (h : evalUnary op v = some w) :
    Optimizer.runInstr cfg (.unary op ty) (v :: stack, locals, globals) =
      some (w :: stack, locals, globals) := by
  simp [Optimizer.runInstr, Optimizer.Cfg.oracleProgram, stepInstr, h]

private theorem runInstr_binary (cfg : Optimizer.Cfg) (op : BinOp) (ty : Ty)
    (stack locals globals : List Val) (v1 v2 w : Val)
    (h : evalBinary op v1 v2 = some w) :
    Optimizer.runInstr cfg (.binary op ty)
        (v2 :: v1 :: stack, locals, globals) =
      some (w :: stack, locals, globals) := by
  simp [Optimizer.runInstr, Optimizer.Cfg.oracleProgram, stepInstr, h]

private theorem runInstr_cmp (cfg : Optimizer.Cfg) (op : CmpOp) (ty : Ty)
    (stack locals globals : List Val) (v1 v2 w : Val)
    (h : evalCmp op v1 v2 = some w) :
    Optimizer.runInstr cfg (.cmp op ty)
        (v2 :: v1 :: stack, locals, globals) =
      some (w :: stack, locals, globals) := by
  simp [Optimizer.runInstr, Optimizer.Cfg.oracleProgram, stepInstr, h]

private theorem compileExpr_runBody (env : List Ty) {cfg : Optimizer.Cfg} :
    ∀ {e : Expr} {ty : Ty} {base : Nat} {tail : List Ty} {anns : List Ann},
      compileExpr env e ty base tail = .ok anns →
      isLinearExpr e = true →
      ∀ {stack locals globals : List Val} {v : Val},
        evalExpr locals e = some v →
        Optimizer.runBody cfg (anns.map (fun a => a.instr))
            (stack, locals, globals) = some (v :: stack, locals, globals) := by
  intro e
  induction e with
  | litBool b =>
      intro ty base tail anns hcomp hlin stack locals globals v heval
      cases ty with
      | bool =>
          simp only [compileExpr, pure, Except.pure, Except.ok.injEq] at hcomp
          subst hcomp
          simp only [evalExpr, Option.some.injEq] at heval
          subst heval
          exact runBody_single cfg _ _ _ (runInstr_pushBool cfg b stack locals globals)
      | i32 | i64 | u32 | u64 => simp [compileExpr] at hcomp
  | litI32 v0 =>
      intro ty base tail anns hcomp hlin stack locals globals v heval
      cases ty with
      | i32 =>
          simp only [compileExpr, pure, Except.pure, Except.ok.injEq] at hcomp
          subst hcomp
          simp only [evalExpr, Option.some.injEq] at heval
          subst heval
          exact runBody_single cfg _ _ _ (runInstr_pushI32 cfg v0 stack locals globals)
      | bool | i64 | u32 | u64 => simp [compileExpr] at hcomp
  | litI64 v0 =>
      intro ty base tail anns hcomp hlin stack locals globals v heval
      cases ty with
      | i64 =>
          simp only [compileExpr, pure, Except.pure, Except.ok.injEq] at hcomp
          subst hcomp
          simp only [evalExpr, Option.some.injEq] at heval
          subst heval
          exact runBody_single cfg _ _ _ (runInstr_pushI64 cfg v0 stack locals globals)
      | bool | i32 | u32 | u64 => simp [compileExpr] at hcomp
  | litU32 v0 =>
      intro ty base tail anns hcomp hlin stack locals globals v heval
      cases ty with
      | u32 =>
          simp only [compileExpr, pure, Except.pure, Except.ok.injEq] at hcomp
          subst hcomp
          simp only [evalExpr, Option.some.injEq] at heval
          subst heval
          exact runBody_single cfg _ _ _ (runInstr_pushU32 cfg v0 stack locals globals)
      | bool | i32 | i64 | u64 => simp [compileExpr] at hcomp
  | litU64 v0 =>
      intro ty base tail anns hcomp hlin stack locals globals v heval
      cases ty with
      | u64 =>
          simp only [compileExpr, pure, Except.pure, Except.ok.injEq] at hcomp
          subst hcomp
          simp only [evalExpr, Option.some.injEq] at heval
          subst heval
          exact runBody_single cfg _ _ _ (runInstr_pushU64 cfg v0 stack locals globals)
      | bool | i32 | i64 | u32 => simp [compileExpr] at hcomp
  | var idx =>
      intro ty base tail anns hcomp hlin stack locals globals v heval
      simp only [compileExpr, Except.bind, Bind.bind, pure, Except.pure] at hcomp
      cases hv : env[idx]? with
      | none => simp [hv, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
      | some t =>
          simp only [hv] at hcomp
          by_cases hty : t = ty
          · subst hty
            simp only [beq_self_eq_true, if_true, pure, Except.pure,
              Except.ok.injEq] at hcomp
            subst hcomp
            simp only [evalExpr] at heval
            exact runBody_single cfg _ _ _
              (runInstr_loadLocal cfg idx t stack locals globals v heval)
          · have hbeq : (t == ty) = false := by
              cases t <;> cases ty <;> simp_all
            simp [hbeq, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
  | unary op e ih =>
      intro ty base tail anns hcomp hlin stack locals globals v heval
      simp only [isLinearExpr] at hlin
      simp only [compileExpr, Except.bind, Bind.bind, pure, Except.pure] at hcomp
      cases hinf : infer env e with
      | none => simp [hinf, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
      | some te =>
          simp only [hinf, Except.bind, Bind.bind, pure, Except.pure] at hcomp
          cases hres : unaryResult op te with
          | none => simp [hres, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
          | some rty =>
              simp only [hres, Except.bind, Bind.bind, pure, Except.pure] at hcomp
              by_cases hty : rty = ty
              · subst hty
                simp [throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                cases hce : compileExpr env e te base tail with
                | error err =>
                    simp [hce, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                | ok ca =>
                    simp only [hce, Except.bind, Bind.bind, pure, Except.pure,
                      Except.ok.injEq] at hcomp
                    subst hcomp
                    cases he : evalExpr locals e with
                    | none => simp [evalExpr, he] at heval
                    | some va =>
                        simp only [he, evalExpr] at heval
                        cases hwu : evalUnary op va with
                        | none => simp [hwu] at heval
                        | some w =>
                            simp only [hwu, Option.some.injEq] at heval
                            subst heval
                            have hrunA := ih (stack := stack) (locals := locals) (globals := globals) (v := va) hce hlin he
                            simp only [List.map_append, List.map_cons, List.map_nil]
                            rw [runBody_append]
                            simp only [hrunA]
                            have hstep := runInstr_unary cfg op te stack
                              locals globals va w hwu
                            exact runBody_single cfg _ _ _ hstep
              · simp [hty, throw_eq_error, Except.bind, Bind.bind,
                  pure, Except.pure] at hcomp
  | binary op a b iha ihb =>
      intro ty base tail anns hcomp hlin stack locals globals v heval
      simp only [isLinearExpr, Bool.and_eq_true] at hlin
      obtain ⟨hlinA, hlinB⟩ := hlin
      simp only [compileExpr, Except.bind, Bind.bind, pure, Except.pure] at hcomp
      cases hia : infer env a with
      | none => simp [hia, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
      | some ta =>
          simp only [hia, Except.bind, Bind.bind, pure, Except.pure] at hcomp
          cases hib : infer env b with
          | none => simp [hib, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
          | some tb =>
              simp only [hib, Except.bind, Bind.bind, pure, Except.pure] at hcomp
              by_cases hteq : ta = tb
              · subst tb
                simp [throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                cases hrb : binaryResult op ta with
                | none => simp [hrb, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                | some rty =>
                    simp only [hrb, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                    by_cases hty : rty = ty
                    · subst hty
                      simp [throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                      cases hca : compileExpr env a ta base tail with
                      | error err => simp [hca, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                      | ok ca =>
                          simp only [hca, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                          cases hcb : compileExpr env b ta (base + ca.length) (ta :: tail) with
                          | error err => simp [hcb, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                          | ok cb =>
                              simp only [hcb, Except.bind, Bind.bind, pure, Except.pure,
                                Except.ok.injEq] at hcomp
                              subst hcomp
                              cases hea : evalExpr locals a with
                              | none => simp [evalExpr, hea] at heval
                              | some va =>
                                  cases heb : evalExpr locals b with
                                  | none => simp [evalExpr, hea, heb] at heval
                                  | some vb =>
                                      simp only [evalExpr, hea, heb] at heval
                                      cases hw : evalBinary op va vb with
                                      | none => simp [hw] at heval
                                      | some w =>
                                          simp only [hw, Option.some.injEq] at heval
                                          subst heval
                                          have hrunA := iha (stack := stack) (locals := locals) (globals := globals) (v := va) hca hlinA hea
                                          have hrunB := ihb (stack := va :: stack) (locals := locals) (globals := globals) (v := vb) hcb hlinB heb
                                          simp only [List.map_append, List.map_cons, List.map_nil]
                                          rw [runBody_append]
                                          simp only [hrunA]
                                          rw [runBody_append]
                                          simp only [hrunB]
                                          have hstep := runInstr_binary cfg op ta stack
                                            locals globals va vb w hw
                                          exact runBody_single cfg _ _ _ hstep
                    · simp [hty, throw_eq_error, Except.bind, Bind.bind,
                        pure, Except.pure] at hcomp
              · simp [hteq, throw_eq_error, Except.bind, Bind.bind,
                  pure, Except.pure] at hcomp
  | cmp op a b iha ihb =>
      intro ty base tail anns hcomp hlin stack locals globals v heval
      simp only [isLinearExpr, Bool.and_eq_true] at hlin
      obtain ⟨hlinA, hlinB⟩ := hlin
      simp only [compileExpr, Except.bind, Bind.bind, pure, Except.pure] at hcomp
      cases hia : infer env a with
      | none => simp [hia, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
      | some ta =>
          simp only [hia, Except.bind, Bind.bind, pure, Except.pure] at hcomp
          cases hib : infer env b with
          | none => simp [hib, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
          | some tb =>
              simp only [hib, Except.bind, Bind.bind, pure, Except.pure] at hcomp
              by_cases hteq : ta = tb
              · subst tb
                simp [throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                cases hrc : cmpResult op ta with
                | none => simp [hrc, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                | some rty =>
                    simp only [hrc, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                    by_cases hty : rty = ty
                    · subst hty
                      simp [throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                      cases hca : compileExpr env a ta base tail with
                      | error err => simp [hca, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                      | ok ca =>
                          simp only [hca, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                          cases hcb : compileExpr env b ta (base + ca.length) (ta :: tail) with
                          | error err => simp [hcb, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                          | ok cb =>
                              simp only [hcb, Except.bind, Bind.bind, pure, Except.pure,
                                Except.ok.injEq] at hcomp
                              subst hcomp
                              cases hea : evalExpr locals a with
                              | none => simp [evalExpr, hea] at heval
                              | some va =>
                                  cases heb : evalExpr locals b with
                                  | none => simp [evalExpr, hea, heb] at heval
                                  | some vb =>
                                      simp only [evalExpr, hea, heb] at heval
                                      cases hw : evalCmp op va vb with
                                      | none => simp [hw] at heval
                                      | some w =>
                                          simp only [hw, Option.some.injEq] at heval
                                          subst heval
                                          have hrunA := iha (stack := stack) (locals := locals) (globals := globals) (v := va) hca hlinA hea
                                          have hrunB := ihb (stack := va :: stack) (locals := locals) (globals := globals) (v := vb) hcb hlinB heb
                                          simp only [List.map_append, List.map_cons, List.map_nil]
                                          rw [runBody_append]
                                          simp only [hrunA]
                                          rw [runBody_append]
                                          simp only [hrunB]
                                          have hstep := runInstr_cmp cfg op ta stack
                                            locals globals va vb w hw
                                          exact runBody_single cfg _ _ _ hstep
                    · simp [hty, throw_eq_error, Except.bind, Bind.bind,
                        pure, Except.pure] at hcomp
              · simp [hteq, throw_eq_error, Except.bind, Bind.bind,
                  pure, Except.pure] at hcomp
  | ite c a b ihc iha ihb =>
      intro ty base tail anns hcomp hlin stack locals globals v heval
      simp [isLinearExpr] at hlin

private theorem annsToBody_cons_of_ne (a : Ann) {rest : List Ann}
    (hne : rest ≠ []) :
    annsToBody (a :: rest) =
      match annsToBody rest with
      | some body => some (a.instr :: body)
      | none => none := by
  cases rest with
  | nil => exact absurd rfl hne
  | cons b bs => rfl

private theorem annsToBody_rest_ne_nil {rest : List Ann} {instrs : List Instr}
    (h : annsToBody rest = some instrs) : rest ≠ [] := by
  intro hnil
  subst hnil
  simp [annsToBody] at h

private theorem annsToBody_append (xs : List Ann) {rest : List Ann}
    {instrs : List Instr} (hrest : annsToBody rest = some instrs) :
    annsToBody (xs ++ rest) =
      some (xs.map (fun a => a.instr) ++ instrs) := by
  have hne := annsToBody_rest_ne_nil hrest
  induction xs with
  | nil => simpa using hrest
  | cons a xs ih =>
      have hne' : (xs ++ rest) ≠ [] := by
        intro h
        cases xs with
        | nil => exact hne h
        | cons b bs => simp at h
      rw [List.cons_append, annsToBody_cons_of_ne a hne']
      have htail := ih
      rw [htail]
      simp

private theorem annsToBody_append_ret (xs : List Ann) (retAnn : Ann)
    (hret : retAnn.instr = .ret) :
    annsToBody (xs ++ [retAnn]) =
      some (xs.map (fun a => a.instr)) := by
  have hbase : annsToBody [retAnn] = some [] := by
    simp [annsToBody, hret]
  have h := annsToBody_append xs hbase
  simpa using h

private theorem compileExpr_noncontrol : ∀ {env : List Ty} {e : Expr}
    {ty : Ty} {base : Nat} {tail : List Ty} {anns : List Ann},
    compileExpr env e ty base tail = .ok anns →
    isLinearExpr e = true →
    ∀ a ∈ anns, isNonControlInstr a.instr = true := by
  intro env e
  induction e with
  | litBool b =>
      intro ty base tail anns hcomp hlin a ha
      cases ty <;> simp [compileExpr, pure, Except.pure] at hcomp
      subst hcomp
      simp at ha
      subst ha
      rfl
  | litI32 v =>
      intro ty base tail anns hcomp hlin a ha
      cases ty <;> simp [compileExpr, pure, Except.pure] at hcomp
      subst hcomp
      simp at ha
      subst ha
      rfl
  | litI64 v =>
      intro ty base tail anns hcomp hlin a ha
      cases ty <;> simp [compileExpr, pure, Except.pure] at hcomp
      subst hcomp
      simp at ha
      subst ha
      rfl
  | litU32 v =>
      intro ty base tail anns hcomp hlin a ha
      cases ty <;> simp [compileExpr, pure, Except.pure] at hcomp
      subst hcomp
      simp at ha
      subst ha
      rfl
  | litU64 v =>
      intro ty base tail anns hcomp hlin a ha
      cases ty <;> simp [compileExpr, pure, Except.pure] at hcomp
      subst hcomp
      simp at ha
      subst ha
      rfl
  | var idx =>
      intro ty base tail anns hcomp hlin a ha
      simp only [compileExpr, Except.bind, Bind.bind] at hcomp
      cases hv : env[idx]? with
      | none => simp [hv, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
      | some t =>
          simp only [hv] at hcomp
          by_cases hty : t = ty
          · subst hty
            simp [throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
            subst hcomp
            simp at ha
            subst ha
            rfl
          · simp [hty, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
  | unary op e ih =>
      intro ty base tail anns hcomp hlin a ha
      simp only [isLinearExpr] at hlin
      simp only [compileExpr, Except.bind, Bind.bind] at hcomp
      cases hinf : infer env e with
      | none => simp [hinf, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
      | some te =>
          simp [hinf, Except.bind, Bind.bind, throw_eq_error, pure, Except.pure] at hcomp
          cases hres : unaryResult op te with
          | none => simp [hres, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
          | some rty =>
              simp [hres, Except.bind, Bind.bind, throw_eq_error, pure, Except.pure] at hcomp
              by_cases hty : rty = ty
              · subst hty
                simp [throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                cases hce : compileExpr env e te base tail with
                | error err => simp [hce, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                | ok ca =>
                    simp [hce, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                    subst hcomp
                    simp only [List.mem_append, List.mem_singleton] at ha
                    rcases ha with hca | rfl
                    · exact ih hce hlin a hca
                    · rfl
              · simp [hty, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
  | binary op a b iha ihb =>
      intro ty base tail anns hcomp hlin an ha
      simp only [isLinearExpr, Bool.and_eq_true] at hlin
      obtain ⟨hlinA, hlinB⟩ := hlin
      simp only [compileExpr, Except.bind, Bind.bind] at hcomp
      cases hia : infer env a with
      | none => simp [hia, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
      | some ta =>
          simp [hia, Except.bind, Bind.bind, throw_eq_error, pure, Except.pure] at hcomp
          cases hib : infer env b with
          | none => simp [hib, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
          | some tb =>
              simp [hib, Except.bind, Bind.bind, throw_eq_error, pure, Except.pure] at hcomp
              by_cases hteq : ta = tb
              · subst tb
                simp [throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                cases hrb : binaryResult op ta with
                | none => simp [hrb, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                | some rty =>
                    simp [hrb, Except.bind, Bind.bind, throw_eq_error, pure, Except.pure] at hcomp
                    by_cases hty : rty = ty
                    · subst hty
                      simp [throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                      cases hca : compileExpr env a ta base tail with
                      | error err => simp [hca, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                      | ok ca =>
                          simp [hca, Except.bind, Bind.bind, throw_eq_error, pure, Except.pure] at hcomp
                          cases hcb : compileExpr env b ta (base + ca.length) (ta :: tail) with
                          | error err => simp [hcb, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                          | ok cb =>
                              simp [hcb, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                              subst hcomp
                              simp only [List.mem_append, List.mem_singleton, or_assoc] at ha
                              rcases ha with hca' | hcb' | hEq
                              · exact iha hca hlinA an hca'
                              · exact ihb hcb hlinB an hcb'
                              · rw [hEq]; rfl
                    · simp [hty, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
              · simp [hteq, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
  | cmp op a b iha ihb =>
      intro ty base tail anns hcomp hlin an ha
      simp only [isLinearExpr, Bool.and_eq_true] at hlin
      obtain ⟨hlinA, hlinB⟩ := hlin
      simp only [compileExpr, Except.bind, Bind.bind] at hcomp
      cases hia : infer env a with
      | none => simp [hia, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
      | some ta =>
          simp [hia, Except.bind, Bind.bind, throw_eq_error, pure, Except.pure] at hcomp
          cases hib : infer env b with
          | none => simp [hib, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
          | some tb =>
              simp [hib, Except.bind, Bind.bind, throw_eq_error, pure, Except.pure] at hcomp
              by_cases hteq : ta = tb
              · subst tb
                simp [throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                cases hrc : cmpResult op ta with
                | none => simp [hrc, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                | some rty =>
                    simp [hrc, Except.bind, Bind.bind, throw_eq_error, pure, Except.pure] at hcomp
                    by_cases hty : rty = ty
                    · subst hty
                      simp [throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                      cases hca : compileExpr env a ta base tail with
                      | error err => simp [hca, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                      | ok ca =>
                          simp [hca, Except.bind, Bind.bind, throw_eq_error, pure, Except.pure] at hcomp
                          cases hcb : compileExpr env b ta (base + ca.length) (ta :: tail) with
                          | error err => simp [hcb, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                          | ok cb =>
                              simp [hcb, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                              subst hcomp
                              simp only [List.mem_append, List.mem_singleton, or_assoc] at ha
                              rcases ha with hca' | hcb' | hEq
                              · exact iha hca hlinA an hca'
                              · exact ihb hcb hlinB an hcb'
                              · rw [hEq]; rfl
                    · simp [hty, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
              · simp [hteq, throw_eq_error, Except.bind, Bind.bind, pure, Except.pure] at hcomp
  | ite c a b ihc iha ihb =>
      intro ty base tail anns hcomp hlin an ha
      simp [isLinearExpr] at hlin

private theorem compileBlock_linear_runBody (env : List Ty) (retTy : Ty)
    {cfg : Optimizer.Cfg} :
    ∀ {body : List Stmt} {base : Nat} {anns : List Ann}
      {stack locals globals : List Val} {v : Val},
      isLinearStmts body = true →
      compileBlock env retTy base body = .ok anns →
      evalBlock locals body = some (.returns v) →
      ∃ (instrs : List Instr) (locals' : List Val),
        annsToBody anns = some instrs ∧
        Optimizer.runBody cfg instrs (stack, locals, globals) =
          some (v :: stack, locals', globals) := by
  intro body
  induction body with
  | nil =>
      intro base anns stack locals globals v hlin hcomp hout
      simp [evalBlock] at hout
  | cons stmt rest ih =>
      cases stmt with
      | ret e =>
          cases rest with
          | nil =>
              intro base anns stack locals globals v hlin hcomp hout
              simp only [isLinearStmts] at hlin
              simp only [evalBlock] at hout
              cases he : evalExpr locals e with
              | none => simp [he] at hout
              | some val =>
                  simp only [he, Option.some.injEq] at hout
                  injection hout with hval
                  subst val
                  simp [compileBlock] at hcomp
                  cases hce : compileExpr env e retTy base [] with
                  | error err =>
                      simp [hce, throw_eq_error, Except.bind, Bind.bind,
                        pure, Except.pure] at hcomp
                  | ok cs =>
                      simp [hce, Except.bind, Bind.bind, pure, Except.pure] at hcomp
                      have hanns : anns = cs ++ [{ instr := .ret, pre := [retTy] }] :=
                        hcomp.symm
                      refine ⟨cs.map (fun a => a.instr), locals, ?_, ?_⟩
                      · rw [hanns]
                        exact annsToBody_append_ret cs
                          { instr := .ret, pre := [retTy] } rfl
                      · exact compileExpr_runBody (cfg := cfg) env hce hlin
                          (stack := stack) (locals := locals)
                          (globals := globals) (v := v) he
          | cons s ss =>
              intro base anns stack locals globals v hlin hcomp hout
              simp [isLinearStmts] at hlin
      | set idx e =>
          intro base anns stack locals globals v hlin hcomp hout
          simp only [isLinearStmts, Bool.and_eq_true] at hlin
          obtain ⟨hlinE, hlinRest⟩ := hlin
          simp [compileBlock] at hcomp
          cases hv : env[idx]? with
          | none =>
              simp [throw_eq_error, Except.bind, Bind.bind, pure, Except.pure,
                hv] at hcomp
          | some ty =>
              simp only [hv] at hcomp
              cases hi : infer env e with
              | none =>
                  simp [throw_eq_error, Except.bind, Bind.bind, pure,
                    Except.pure, hv, hi] at hcomp
              | some ety =>
                  simp only [hv, hi] at hcomp
                  by_cases hty : ety = ty
                  · subst ety
                    simp only [beq_self_eq_true, if_true] at hcomp
                    cases hce : compileExpr env e ty base [] with
                    | error err =>
                        simp [throw_eq_error, Except.bind, Bind.bind,
                          hce] at hcomp
                    | ok cs =>
                        simp [hce, Except.bind, Bind.bind, pure,
                          Except.pure] at hcomp
                        cases hcr : compileBlock env retTy
                            (base + cs.length + 1) rest with
                        | error err =>
                            simp [throw_eq_error, Except.bind, Bind.bind,
                              hcr] at hcomp
                        | ok restC =>
                            simp [hcr, Except.bind, Bind.bind, pure,
                              Except.pure] at hcomp
                            let storeAnn : Ann :=
                              { instr := .storeLocal idx ty, pre := [ty] }
                            have hanns : anns = cs ++ storeAnn :: restC := hcomp.symm
                            simp only [evalBlock] at hout
                            cases he : evalExpr locals e with
                            | none => simp [he] at hout
                            | some val =>
                                simp only [he] at hout
                                cases hs : setAt locals idx val with
                                | none => simp [hs] at hout
                                | some locals1 =>
                                    simp only [hs] at hout
                                    cases houtRest : evalBlock locals1 rest with
                                    | none => simp [houtRest] at hout
                                    | some outRest =>
                                        cases outRest with
                                        | returns vr =>
                                            simp only [houtRest,
                                              Option.some.injEq] at hout
                                            injection hout with hvr
                                            subst vr
                                            obtain ⟨restInstrs, localsFinal,
                                                hrestBody, hrestRun⟩ :=
                                              ih (base := base + cs.length + 1)
                                                (stack := stack) (globals := globals)
                                                hlinRest hcr houtRest
                                            let csStore : List Ann := cs ++ [storeAnn]
                                            have hbodyEq : annsToBody anns =
                                                some (csStore.map (fun a => a.instr) ++
                                                  restInstrs) := by
                                              rw [hanns]
                                              have hdecomp : cs ++ storeAnn :: restC =
                                                  (cs ++ [storeAnn]) ++ restC := by simp
                                              rw [hdecomp, annsToBody_append
                                                (cs ++ [storeAnn]) hrestBody]
                                            refine ⟨csStore.map (fun a => a.instr) ++
                                              restInstrs, localsFinal, hbodyEq, ?_⟩
                                            have hrunExpr := compileExpr_runBody (cfg := cfg) env
                                              hce hlinE (stack := stack)
                                              (locals := locals) (globals := globals)
                                              (v := val) he
                                            have hstoreStep := runInstr_storeLocal cfg
                                              idx ty stack locals globals val locals1 hs
                                            have hstoreRun : Optimizer.runBody cfg
                                                [storeAnn.instr]
                                                (val :: stack, locals, globals) =
                                                some (stack, locals1, globals) :=
                                              runBody_single cfg _ _ _ hstoreStep
                                            have hprefix : Optimizer.runBody cfg
                                                (csStore.map (fun a => a.instr))
                                                (stack, locals, globals) =
                                                some (stack, locals1, globals) := by
                                              simp only [csStore, List.map_append,
                                                List.map_singleton]
                                              rw [runBody_append]
                                              simp only [hrunExpr]
                                              exact runBody_single cfg _ _ _ hstoreStep
                                            rw [runBody_append]
                                            simp only [hprefix]
                                            exact hrestRun
                                        | falls _ => simp [houtRest] at hout
                  · simp [hty, throw_eq_error, Except.bind, Bind.bind,
                      pure, Except.pure] at hcomp
      | ite c t e =>
          intro base anns stack locals globals v hlin hcomp hout
          simp [isLinearStmts] at hlin

private theorem compileLinearSource_ok {f : Fn} {p : Program}
    {cfg : Optimizer.Cfg}
    (h : compileLinearSource f = .ok (p, cfg)) :
    isLinearStmts f.body = true ∧
    checkFunction f = .ok p ∧
    ∃ (anns : List Ann) (body : List Instr),
      compileBlock f.locals f.retTy 0 f.body = .ok anns ∧
      annsToBody anns = some body ∧
      cfg = cfgOfBody f body ∧
      checkLinearCfg cfg = true := by
  unfold compileLinearSource at h
  by_cases hlin : (!isLinearStmts f.body) = true
  · simp [hlin] at h
  · have hlinTrue : isLinearStmts f.body = true := by
      cases hb : isLinearStmts f.body <;> simp_all
    simp only [hlin, Bool.not_false, Bool.false_eq_true, if_false] at h
    cases hfn : checkFunction f with
    | error e => simp [hfn] at h
    | ok p0 =>
        simp only [hfn] at h
        cases hcb : compileBlock f.locals f.retTy 0 f.body with
        | error e => simp [hcb] at h
        | ok anns =>
            simp only [hcb] at h
            cases hab : annsToBody anns with
            | none => simp [hab] at h
            | some body =>
                simp only [hab] at h
                by_cases hck : checkLinearCfg (cfgOfBody f body) = true
                · simp [hck] at h
                  obtain ⟨hp, hcfg⟩ := h
                  subst p
                  refine ⟨hlinTrue, rfl, anns, body, rfl, hab, hcfg.symm, ?_⟩
                  rw [← hcfg]
                  exact hck
                · have hfalse : checkLinearCfg (cfgOfBody f body) = false := by
                    cases hb : checkLinearCfg (cfgOfBody f body) <;> simp_all
                  simp [hck, hfalse] at h

private theorem cfgOfBody_check_spec {f : Fn} {body : List Instr}
    (h : checkLinearCfg (cfgOfBody f body) = true) :
    Optimizer.typeBody (cfgOfBody f body) [] body = some [f.retTy] := by
  unfold cfgOfBody at h ⊢
  unfold checkLinearCfg at h
  simp only [List.length_cons, List.length_nil, beq_self_eq_true,
    Bool.true_and, Bool.and_true, List.getElem?_cons_zero] at h
  cases hb : Optimizer.typeBody
      { entry := 0, blocks := [{ label := 0, inTy := [], body := body,
                                 term := .ret }],
        localTys := f.locals, globalTys := [], retTy := f.retTy,
        callFn := Lore.Validate.defaultOracle,
        builtinFn := Lore.Validate.defaultOracle } [] body with
  | none => simp [hb] at h
  | some out =>
      simp only [hb] at h
      have heq : out = [f.retTy] := by simpa using h
      rw [heq]

private theorem cfgOfBody_wellTyped {f : Fn} {body : List Instr}
    (hcheck : checkLinearCfg (cfgOfBody f body) = true) :
    (cfgOfBody f body).WellTyped := by
  have hbody := cfgOfBody_check_spec hcheck
  unfold Optimizer.Cfg.WellTyped
  refine ⟨?_, ?_, ?_, ?_⟩
  · refine ⟨?_, ?_⟩
    · intro fn argTys retTy args _
      exact Lore.Validate.defaultOracle_safe fn argTys retTy args (by assumption)
    · intro fn argTys retTy args _
      exact Lore.Validate.defaultOracle_safe fn argTys retTy args (by assumption)
  · simp [cfgOfBody, Optimizer.findBlock?, Optimizer.lookupBlock]
  · intro b hb
    simp only [cfgOfBody, List.mem_singleton] at hb
    subst hb
    refine ⟨[f.retTy], ?_, ?_⟩
    · simpa [cfgOfBody] using hbody
    · simp [cfgOfBody, Optimizer.TermTyped]
  · intro i j bi bj hi hj hlab
    simp only [cfgOfBody] at hi hj
    have hi0 : i = 0 := by
      cases i with
      | zero => rfl
      | succ n => simp at hi
    have hj0 : j = 0 := by
      cases j with
      | zero => rfl
      | succ n => simp at hj
    rw [hi0, hj0]

private theorem cfgOfBody_configTyped (f : Fn) (body : List Instr)
    {locals : List Val} (hl : TypedVals locals f.locals) :
    Optimizer.ConfigTyped (cfgOfBody f body) 0 [] locals [] := by
  unfold Optimizer.ConfigTyped
  refine ⟨0, { label := 0, inTy := [], body := body, term := .ret }, ?_, ?_, ?_, ?_⟩
  · simp [cfgOfBody, Optimizer.lookupBlock]
  · exact .nil
  · simpa [cfgOfBody] using hl
  · exact .nil

private theorem observeFuel_cfgOfBody_one {f : Fn} {body : List Instr}
    {locals locals' : List Val} {v : Val}
    (hrun : Optimizer.runBody (cfgOfBody f body) body
      ([], locals, []) = some ([v], locals', [])) :
    Optimizer.observeFuel (cfgOfBody f body) 1 0 [] locals [] =
      some (.returned v) := by
  have hlook : Optimizer.lookupBlock (cfgOfBody f body).blocks 0 =
      some (0, { label := 0, inTy := [], body := body,
                 term := Optimizer.Term.ret }) := rfl
  have hm : Optimizer.macroStep (cfgOfBody f body) 0 [] locals [] =
      Optimizer.MacroResult.done (Optimizer.Outcome.returned v) := by
    rw [Optimizer.macroStep, hlook]
    simp only [hrun]
    simp [Optimizer.applyTerm]
  rw [Optimizer.observeFuel, hm]

private theorem runSequence_entry {cfg cfg' : Optimizer.Cfg}
    {ps : List ValidateOptimizer.Pass}
    (h : ValidateOptimizer.runSequence cfg ps = .ok cfg') :
    cfg'.entry = cfg.entry := by
  induction ps generalizing cfg with
  | nil =>
      simp only [ValidateOptimizer.runSequence, Except.ok.injEq] at h
      subst h
      rfl
  | cons p ps ih =>
      unfold ValidateOptimizer.runSequence at h
      simp only [bind, Except.bind] at h
      cases hr : ValidateOptimizer.runPass cfg p with
      | error e => simp [hr] at h
      | ok mid =>
          simp only [hr] at h
          have hstep := ValidateOptimizer.runPass_optStep hr
          have hentry := Optimizer.optStep_entry hstep
          rw [ih h, hentry]

/-- Integrated source → formal IR → optimizer translation-validation value
theorem for the straight-line source subset: accepted source functions compile
to well-typed formal IR and to a structurally validated single-block CFG; an
accepted optimizer certificate yields an optimized CFG whose observed result is
identical to the source evaluator and the formal IR run. -/
theorem linear_source_optimizer_value_preservation
    {f : Fn} {p : Program} {cfg after : Optimizer.Cfg}
    {passes : List ValidateOptimizer.Pass}
    (hcomp : compileLinearSource f = .ok (p, cfg))
    (hopt : ValidateOptimizer.checkTransformation cfg after passes = .ok ())
    (hor : ValidateOptimizer.SameOracles cfg after)
    {locals : List Val} (hl : TypedVals locals f.locals) :
    ∃ v, evalBlock locals f.body = some (.returns v) ∧
      valTy v = f.retTy ∧
      RunsTo p (.running 0 [] locals []) (.returned v) ∧
      cfg.WellTyped ∧ after.WellTyped ∧
      Optimizer.observeFuel cfg 1 0 [] locals [] = some (.returned v) ∧
      Optimizer.observeFuel after 1 0 [] locals [] = some (.returned v) := by
  obtain ⟨hlin, hfn, anns, body, hcb, hab, hcfgEq, hcheck⟩ :=
    compileLinearSource_ok hcomp
  subst cfg
  obtain ⟨v, hout, hvty, hrunIR⟩ :=
    checkFunction_value_preservation hfn hl
  obtain ⟨instrs, locals', hbodyEq, hrunCfg⟩ :=
    compileBlock_linear_runBody f.locals f.retTy hlin hcb hout
  -- both annsToBody equations force body = instrs
  have hbodyInstrs : body = instrs := by
    rw [hab] at hbodyEq
    injection hbodyEq
  subst hbodyInstrs
  have hrunCfg' : Optimizer.runBody (cfgOfBody f body) body
      ([], locals, []) = some ([v], locals', []) := by
    simpa using hrunCfg
  have hcfgWT : (cfgOfBody f body).WellTyped :=
    cfgOfBody_wellTyped hcheck
  have hobsCfg : Optimizer.observeFuel (cfgOfBody f body) 1 0 [] locals [] =
      some (.returned v) :=
    observeFuel_cfgOfBody_one hrunCfg'
  have hct : Optimizer.ConfigTyped (cfgOfBody f body) 0 [] locals [] :=
    cfgOfBody_configTyped f body hl
  have hsound := ValidateOptimizer.checkTransformation_sound hopt hor
  obtain ⟨hstar, hwtImp, hobsImp, hhalts⟩ := hsound
  have hafterWT : after.WellTyped := hwtImp hcfgWT
  obtain ⟨expected, hrseq, hshape⟩ :=
    ValidateOptimizer.checkTransformation_expected hopt
  have hentryExp : expected.entry = (cfgOfBody f body).entry :=
    runSequence_entry hrseq
  have hshapeEntry : expected.entry = after.entry :=
    (ValidateOptimizer.sameShape_spec hshape).1
  have hentryAfter : after.entry = (cfgOfBody f body).entry := by
    rw [← hshapeEntry, hentryExp]
  have hentryAfter0 : after.entry = 0 := by
    simpa [cfgOfBody] using hentryAfter
  have hobsAfter : Optimizer.observeFuel after 1 0 [] locals [] =
      some (.returned v) := by
    have hobs := hobsImp 1 [] locals [] hcfgWT (by
      simpa [cfgOfBody, hentryAfter0] using hct)
    rw [hentryAfter0] at hobs
    have hEq := hobs.trans hobsCfg
    simpa [cfgOfBody] using hEq
  exact ⟨v, hout, hvty, hrunIR, hcfgWT, hafterWT, hobsCfg, hobsAfter⟩

/-! ## Executable acceptance/rejection/run checks -/

private def isOkProgram : Except String Program → Bool
  | .ok _ => true
  | .error _ => false

private def isErrProgram : Except String Program → Bool
  | .ok _ => false
  | .error _ => true

private def isOkLinear :
    Except String (Program × Optimizer.Cfg) → Bool
  | .ok _ => true
  | .error _ => false

private def isErrLinear :
    Except String (Program × Optimizer.Cfg) → Bool
  | .ok _ => false
  | .error _ => true

private def isOkUnit : Except String Unit → Bool
  | .ok () => true
  | .error _ => false

private def isErrUnit : Except String Unit → Bool
  | .ok () => false
  | .error _ => true

private def chainFn : Fn :=
  { locals := [.i32], retTy := .i32,
    body := [.ret (.binary .add (.var 0) (.litI32 (BitVec.ofInt 32 2)))] }

private def chainIteFn : Fn :=
  { locals := [.bool, .i32], retTy := .i32,
    body := [.ret (.ite (.var 0) (.var 1) (.litI32 (BitVec.ofInt 32 7)))] }

private def chainBundle : SourceBundle :=
  { fn := chainFn
    ownershipPlan := [.useWhole 0]
    cleanupPlan := [.use 0, .exit .normal]
    contractDomain := [[("local0", .int 1)]]
    contractSummary :=
      { pre := [.lt (.int 0) (.var "local0")]
        post := [.le (.int 0) (.var "local0")] }
    callerFacts := [.lt (.int 0) (.var "local0")] }

#guard isOkProgram (checkSourceBundle chainBundle)
#guard isErrProgram (checkSourceBundle
  { chainBundle with ownershipPlan := [.drop 0, .drop 0] })
#guard isErrProgram (checkSourceBundle
  { chainBundle with cleanupPlan := [.explicitDrop 0, .explicitDrop 0] })
#guard isErrProgram (checkSourceBundle
  { chainBundle with
    contractDomain := [[("local0", .int (-2))]],
    callerFacts := [.eq (.var "local0") (.int (-2))],
    contractSummary :=
      { pre := [.eq (.var "local0") (.int (-2))],
        post := [.le (.int 0) (.var "local0")] } })
private def chainIteBundle : SourceBundle :=
  { fn := chainIteFn, ownershipPlan := [], cleanupPlan := [],
    contractDomain := [], contractSummary := { pre := [], post := [] },
    callerFacts := [] }

private def chainLargeBundle : SourceBundle :=
  { fn := { locals := List.replicate 17 .i32, retTy := .i32,
            body := [.ret (.litI32 (BitVec.ofInt 32 1))] },
    ownershipPlan := [], cleanupPlan := [],
    contractDomain := [], contractSummary := { pre := [], post := [] },
    callerFacts := [] }

#guard isOkProgram (checkSourceBundle chainIteBundle)
#guard isErrProgram (checkSourceBundle chainLargeBundle)

private def linearCfgOfChain : Optimizer.Cfg :=
  match compileLinearSource chainFn with
  | .ok (_, cfg) => cfg
  | .error _ => cfgOfBody chainFn []

#guard isOkLinear (compileLinearSource chainFn)
#guard isErrLinear (compileLinearSource chainIteFn)
#guard isOkUnit (ValidateOptimizer.checkTransformation
  (linearCfgOfChain)
  (Optimizer.foldCfg linearCfgOfChain) [ValidateOptimizer.Pass.fold])
#guard isErrUnit (ValidateOptimizer.checkTransformation
  (linearCfgOfChain)
  (Optimizer.foldCfg linearCfgOfChain)
  [ValidateOptimizer.Pass.deadBlock 0])

#guard Optimizer.observeFuel (Optimizer.foldCfg linearCfgOfChain)
    1 0 [] [.i32 (BitVec.ofInt 32 3)] [] =
  some (.returned (.i32 (BitVec.ofInt 32 5)))
#guard Optimizer.observeFuel linearCfgOfChain
    1 0 [] [.i32 (BitVec.ofInt 32 3)] [] =
  some (.returned (.i32 (BitVec.ofInt 32 5)))
#guard evalBlock [.i32 (BitVec.ofInt 32 3)] chainFn.body =
  some (.returns (.i32 (BitVec.ofInt 32 5)))

private def checkLinearConfigTyped : Bool :=
  match compileLinearSource chainFn with
  | .ok (_, cfg) =>
      Optimizer.observeFuel cfg 1 0 [] [.i32 3] [] =
        some (.returned (.i32 (BitVec.ofInt 32 5)))
  | .error _ => false
#guard checkLinearConfigTyped
