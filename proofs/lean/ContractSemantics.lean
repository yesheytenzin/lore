/-!
# Lore contract and refinement obligation model

This module is an executable, self-contained model of the contract/refinement
obligation layer used by `lang verify` (`src/verify/verify.c`,
`spec/contracts.md` §13):

* contract clauses (`requires`, `ensures`, `invariant`, `decreases`,
  `refinement`),
* obligation statuses (`proved`, `runtimeChecked`, `unproved`, `failed`,
  `waived`),
* pure predicate evaluation over a finite, deterministic state (a named-value
  list with first-match lookup),
* runtime check outcomes (a false or ill-typed predicate traps with the
  registered `R0004` contract-violation family code),
* deterministic obligation identity and site binding with source-order
  ordinal collision handling,
* waiver application and status summaries,
* a small bounded exhaustiveness classifier over a finite state domain,
* and a modeled counted loop with an explicit strict-decrease measure.

`ContractSafety.lean` proves the soundness properties for these definitions.
-/

namespace Lore.Contracts

/-- Contract/refinement clause kind. -/
inductive ClauseKind where
  | requires
  | ensures
  | invariant
  | decreases
  | refinement
  deriving DecidableEq, Repr, Inhabited

/-- Obligation status reported by `lang verify`. -/
inductive Status where
  | proved
  | runtimeChecked
  | unproved
  | failed
  | waived
  deriving DecidableEq, Repr, Inhabited

/-- Only `proved` counts as a static proof. -/
def Status.isProved : Status → Bool
  | .proved => true
  | _ => false

/-- Registered contract-violation trap family (`R0004`). -/
def contractViolationCode : Nat := 4

/-- Pure scalar values in the contract predicate language. -/
inductive Value where
  | int (v : Int)
  | bool (b : Bool)
  deriving DecidableEq, Repr, Inhabited

abbrev Name := String

/-- A bounded deterministic state: a finite ordered list of named values.
Lookup is first-match, so `setVar` shadows deterministically. -/
abbrev State := List (Name × Value)

/-- Deterministic first-match variable lookup. -/
def lookup (s : State) (x : Name) : Option Value :=
  match s with
  | [] => none
  | (k, v) :: rest => if k = x then some v else lookup rest x

/-- Deterministic shadowing update. -/
def setVar (s : State) (x : Name) (v : Value) : State :=
  (x, v) :: s

/-- Bounded state predicate used by tests and bounded-domain classification. -/
def State.boundedBy (s : State) (bound : Nat) : Prop :=
  s.length ≤ bound

/-- Pure contract/refinement predicate expressions. -/
inductive Expr where
  | int (v : Int)
  | bool (b : Bool)
  | var (name : Name)
  | add (a b : Expr)
  | sub (a b : Expr)
  | lt (a b : Expr)
  | le (a b : Expr)
  | eq (a b : Expr)
  | and (a b : Expr)
  | or (a b : Expr)
  | not (a : Expr)
  deriving DecidableEq, Repr, Inhabited

/-- Pure deterministic expression evaluation. Ill-typed or unbound operations
return `none` (never a guessed value). -/
def evalExpr (s : State) : Expr → Option Value
  | .int v => some (.int v)
  | .bool b => some (.bool b)
  | .var x => lookup s x
  | .add a b =>
      match evalExpr s a, evalExpr s b with
      | some (.int x), some (.int y) => some (.int (x + y))
      | _, _ => none
  | .sub a b =>
      match evalExpr s a, evalExpr s b with
      | some (.int x), some (.int y) => some (.int (x - y))
      | _, _ => none
  | .lt a b =>
      match evalExpr s a, evalExpr s b with
      | some (.int x), some (.int y) => some (.bool (decide (x < y)))
      | _, _ => none
  | .le a b =>
      match evalExpr s a, evalExpr s b with
      | some (.int x), some (.int y) => some (.bool (decide (x ≤ y)))
      | _, _ => none
  | .eq a b =>
      match evalExpr s a, evalExpr s b with
      | some x, some y => some (.bool (decide (x = y)))
      | _, _ => none
  | .and a b =>
      match evalExpr s a, evalExpr s b with
      | some (.bool x), some (.bool y) => some (.bool (x && y))
      | _, _ => none
  | .or a b =>
      match evalExpr s a, evalExpr s b with
      | some (.bool x), some (.bool y) => some (.bool (x || y))
      | _, _ => none
  | .not a =>
      match evalExpr s a with
      | some (.bool x) => some (.bool (!x))
      | _ => none

/-- Evaluate a contract predicate; non-boolean or ill-typed results are `none`. -/
def evalPred (s : State) (p : Expr) : Option Bool :=
  match evalExpr s p with
  | some (.bool b) => some b
  | _ => none

/-- Runtime check result. `ok` carries the unchanged state; `trapped` carries
the registered trap code. -/
inductive RuntimeResult where
  | ok (s : State)
  | trapped (code : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- Runtime contract check. True passes, false traps, and `none` fails closed
as a trap. -/
def checkPredicate (s : State) (p : Expr) : RuntimeResult :=
  match evalPred s p with
  | some true => .ok s
  | _ => .trapped contractViolationCode

/-- Conjunction of runtime checks; stops at the first trap. -/
def checkAll (s : State) : List Expr → RuntimeResult
  | [] => .ok s
  | p :: ps =>
      match checkPredicate s p with
      | .ok s' => checkAll s' ps
      | .trapped code => .trapped code

/-- Runtime `requires` check at function entry. -/
def checkRequires (s : State) (p : Expr) : RuntimeResult :=
  checkPredicate s p

/-- Runtime `ensures` check with `result` bound in the return state. -/
def checkEnsures (s : State) (result : Value) (p : Expr) : RuntimeResult :=
  checkPredicate (("result", result) :: s) p

/-- Runtime `decreases` check: the measure must evaluate to a non-negative
integer on entry; everything else fails closed. -/
def checkDecreases (s : State) (measure : Expr) : RuntimeResult :=
  match evalExpr s measure with
  | some (.int n) => if 0 ≤ n then .ok s else .trapped contractViolationCode
  | _ => .trapped contractViolationCode

/-- Refinement predicate checked at construction/boundary with `self` bound. -/
structure Refinement where
  name : String
  predicate : Expr
  deriving DecidableEq, Repr, Inhabited

def checkRefinement (r : Refinement) (s : State) (self : Value) : RuntimeResult :=
  checkPredicate (("self", self) :: s) r.predicate

/-- A state satisfies a list of assumed clause predicates. -/
def SatisfiesAssumptions (assumptions : List Expr) (s : State) : Prop :=
  ∀ p ∈ assumptions, evalPred s p = some true

/-- Stable site key: item identity, clause kind, source span offset, and
canonicalized instantiation context. It deliberately excludes body text. -/
structure Site where
  defId : Nat
  spanOffset : Nat
  kind : ClauseKind
  context : Nat
  deriving DecidableEq, Repr, Inhabited

/-- Deterministic obligation identity: site key plus source-order ordinal for
duplicate sites. -/
structure ObligationId where
  defId : Nat
  spanOffset : Nat
  kind : ClauseKind
  context : Nat
  ordinal : Nat
  deriving DecidableEq, Repr, Inhabited

def ObligationId.ofSite (site : Site) (ordinal : Nat) : ObligationId :=
  { defId := site.defId
    spanOffset := site.spanOffset
    kind := site.kind
    context := site.context
    ordinal := ordinal }

/-- Number of prior equal sites; this is the deterministic source-order
collision ordinal. -/
def countSame (s : Site) : List Site → Nat
  | [] => 0
  | x :: xs => (if x = s then 1 else 0) + countSame s xs

/-- Bind a source-order list of sites to stable identities. The accumulator
holds earlier sites (reversed order does not affect `countSame`). -/
def bindSitesAux (prior : List Site) : List Site → List ObligationId
  | [] => []
  | s :: rest =>
      ObligationId.ofSite s (countSame s prior) ::
        bindSitesAux (s :: prior) rest

def bindSites (sites : List Site) : List ObligationId :=
  bindSitesAux [] sites

/-- A proof/check obligation record. -/
structure Obligation where
  id : ObligationId
  site : Site
  status : Status
  formula : Expr
  assumptions : List Expr
  subject : String
  deriving DecidableEq, Repr, Inhabited

/-- Re-derive the identity of an obligation from its site and ordinal while
preserving every other field. -/
def bindObligation (o : Obligation) (ordinal : Nat) : Obligation :=
  { o with id := ObligationId.ofSite o.site ordinal }

/-- Bounded exhaustiveness verdict over a finite deterministic state domain. -/
inductive Verdict where
  | proved
  | failed
  | unknown
  deriving DecidableEq, Repr, Inhabited

def isTrue? : Option Bool → Bool
  | some true => true
  | _ => false

def isFalse? : Option Bool → Bool
  | some false => true
  | _ => false

def allStatesTrue (domain : List State) (p : Expr) : Bool :=
  domain.all (fun s => isTrue? (evalPred s p))

def anyStateFalse (domain : List State) (p : Expr) : Bool :=
  domain.any (fun s => isFalse? (evalPred s p))

/-- Classify a predicate over a bounded nonempty state domain. An empty
domain is never treated as a proof. -/
def classify (domain : List State) (p : Expr) : Verdict :=
  if domain.isEmpty then
    .unknown
  else if allStatesTrue domain p then
    .proved
  else if anyStateFalse domain p then
    .failed
  else
    .unknown

/-- Restrict a bounded domain to states satisfying the clause assumptions. -/
def compliantDomain (domain : List State) (assumptions : List Expr) : List State :=
  domain.filter (fun s =>
    assumptions.all (fun q => isTrue? (evalPred s q)))

def classifyWithAssumptions (domain : List State) (assumptions : List Expr)
    (p : Expr) : Verdict :=
  classify (compliantDomain domain assumptions) p

def verdictStatus : Verdict → Status
  | .proved => .proved
  | .failed => .failed
  | .unknown => .runtimeChecked

def mkObligation (site : Site) (ordinal : Nat) (status : Status)
    (formula : Expr) (assumptions : List Expr) (subject : String) : Obligation :=
  { id := ObligationId.ofSite site ordinal
    site := site
    status := status
    formula := formula
    assumptions := assumptions
    subject := subject }

def mkClassifiedObligation (site : Site) (ordinal : Nat)
    (assumptions : List Expr) (formula : Expr) (domain : List State) : Obligation :=
  mkObligation site ordinal
    (verdictStatus (classifyWithAssumptions domain assumptions formula))
    formula assumptions ""

/-- A waiver must name an obligation identity and carry a nonempty
justification. -/
structure Waiver where
  id : ObligationId
  reason : String
  deriving DecidableEq, Repr, Inhabited

def validWaiver (w : Waiver) : Bool :=
  !w.reason.isEmpty

/-- Apply one waiver. Missing justification is a usage error; matching a
site replaces the obligation status with `waived`, never with `proved`. -/
def applyWaiver (w : Waiver) (o : Obligation) : Except String Obligation :=
  if w.reason.isEmpty then
    .error "waiver missing justification"
  else if w.id = o.id then
    .ok { o with status := .waived }
  else
    .ok o

/-- Deterministic status counts used by `lang verify` summaries. -/
structure Summary where
  proved : Nat
  runtimeChecked : Nat
  unproved : Nat
  failed : Nat
  waived : Nat
  deriving DecidableEq, Repr, Inhabited

def countStatus (st : Status) : List Obligation → Nat
  | [] => 0
  | o :: os => (if o.status = st then 1 else 0) + countStatus st os

def summarize (os : List Obligation) : Summary :=
  { proved := countStatus .proved os
    runtimeChecked := countStatus .runtimeChecked os
    unproved := countStatus .unproved os
    failed := countStatus .failed os
    waived := countStatus .waived os }

/-- Modeled loop outcome with explicit fuel. `timeout` means the loop was still
running when fuel ran out. -/
inductive LoopOutcome where
  | exited (measure : Nat)
  | timeout
  deriving DecidableEq, Repr, Inhabited

/-- Execute a counted loop for at most `fuel` iterations. `guard` tests the
current non-negative measure and `body` returns the next measure. -/
def loopRun (guard : Nat → Bool) (body : Nat → Nat) : Nat → Nat → LoopOutcome
  | 0, m => if guard m then .timeout else .exited m
  | fuel + 1, m =>
      if guard m then loopRun guard body fuel (body m) else .exited m

/-! ## Executable sanity checks (`#guard`) -/

private def sampleState : State := [("x", .int 5), ("y", .int 0)]
private def xPositive : Expr := .lt (.int 0) (.var "x")
private def xNegative : Expr := .lt (.var "x") (.int 0)

#guard evalPred sampleState xPositive = some true
#guard evalPred sampleState xNegative = some false
#guard evalPred sampleState (.var "missing") = none
#guard checkPredicate sampleState xNegative =
  .trapped contractViolationCode
#guard checkPredicate sampleState (.var "missing") =
  .trapped contractViolationCode
#guard checkEnsures sampleState (.int 5)
  (.eq (.var "result") (.int 5)) = .ok (("result", .int 5) :: sampleState)
#guard checkDecreases sampleState (.int (-1)) =
  .trapped contractViolationCode
#guard checkDecreases sampleState (.int 3) = .ok sampleState

private def provedDomain : List State := [sampleState]
private def falseDomain : List State := [sampleState, [("x", .int (-1))]]

#guard classify provedDomain xPositive = .proved
#guard classify falseDomain xNegative = .failed
#guard classify [] xPositive = .unknown

private def sampleSite : Site :=
  { defId := 7, spanOffset := 12, kind := .requires, context := 0 }

#guard bindSites [sampleSite, sampleSite] =
  [ObligationId.ofSite sampleSite 0, ObligationId.ofSite sampleSite 1]
#guard bindSites [sampleSite] = [ObligationId.ofSite sampleSite 0]

private def provedObligation : Obligation :=
  mkClassifiedObligation sampleSite 0 [] xPositive provedDomain

#guard provedObligation.status = .proved
#guard provedObligation.id = ObligationId.ofSite sampleSite 0

private def sampleWaiver : Waiver :=
  { id := provedObligation.id, reason := "test waiver" }

private def waiverBecameWaived : Bool :=
  match applyWaiver sampleWaiver provedObligation with
  | .ok o => o.status = .waived && !Status.isProved o.status
  | .error _ => false

private def emptyReasonRejected : Bool :=
  match applyWaiver { id := provedObligation.id, reason := "" }
      provedObligation with
  | .error _ => true
  | .ok _ => false

#guard waiverBecameWaived
#guard emptyReasonRejected

#guard summarize [provedObligation] =
  { proved := 1, runtimeChecked := 0, unproved := 0, failed := 0, waived := 0 }

def countdownGuard (m : Nat) : Bool := decide (0 < m)
def countdownBody (m : Nat) : Nat := m - 1

#guard loopRun countdownGuard countdownBody 3 3 = .exited 0
#guard loopRun countdownGuard countdownBody 0 3 = .timeout


/-! ## Compositional call summaries and interprocedural certificates -/

/-- A function contract summary: a list of precondition facts and a list of
postcondition facts (postconditions may mention `result`). -/
structure CallSummary where
  pre : List Expr
  post : List Expr
  deriving DecidableEq, Repr, Inhabited

/-- Check that a summary holds on every compliant state in a bounded domain:
all `pre` predicates are true on entry, and every `post` predicate is true on
the same state (postconditions over state facts; result conditions are checked
separately by `runCallContract`). -/
def checkSummary (domain : List State) (sm : CallSummary) : Bool :=
  (compliantDomain domain sm.pre).all (fun st =>
    sm.post.all (fun p => isTrue? (evalPred st p)))

/-- Check that `assumptions` imply `goal` over every state in the bounded
domain that satisfies the assumptions. -/
def checkImplies (domain : List State) (assumptions : List Expr)
    (goal : Expr) : Bool :=
  (compliantDomain domain assumptions).all (fun st =>
    isTrue? (evalPred st goal))

/-- Check that a caller's available facts establish every precondition of a
callee summary at a call site (over a bounded domain). -/
def checkCallRequires (domain : List State) (callerFacts : List Expr)
    (callee : CallSummary) : Bool :=
  callee.pre.all (fun q => checkImplies domain callerFacts q)

/-- Runtime check for a call boundary: check callee preconditions on entry,
then check postconditions with `result` bound, returning the original state
unchanged on success and the contract-violation trap otherwise. -/
def runCallContract (s : State) (pre : List Expr) (result : Value)
    (post : List Expr) : RuntimeResult :=
  match checkAll s pre with
  | .trapped c => .trapped c
  | .ok s1 =>
      match checkAll (("result", result) :: s1) post with
      | .trapped c => .trapped c
      | .ok _ => .ok s

/-! ### Executable summary/contract checks -/

private def summaryPre : Expr := .lt (.int 0) (.var "n")
private def summaryPost : Expr := .le (.var "n") (.var "limit")
private def summaryDomain : List State :=
  [ [("n", .int 1), ("limit", .int 4)]
  , [("n", .int 5), ("limit", .int 4)]
  , [("n", .int (-1)), ("limit", .int 4)] ]

private def summary : CallSummary :=
  { pre := [summaryPre], post := [summaryPost] }

#guard checkSummary [ [("n", .int 1), ("limit", .int 4)] ] summary = true
#guard checkSummary summaryDomain summary = false
#guard checkCallRequires summaryDomain [summaryPre] summary = true
#guard checkCallRequires
  [ [("n", .int 1), ("limit", .int 4)] ] []
  { pre := [.eq (.var "n") (.var "n")], post := [] } = true
#guard checkImplies summaryDomain [summaryPre] summaryPost = false
#guard checkImplies [ [("n", .int 1), ("limit", .int 4)] ]
  [summaryPre] summaryPost = true
#guard runCallContract [("n", .int 1), ("limit", .int 4)]
  [summaryPre] (.int 3) [.le (.var "result") (.var "limit")] =
  .ok [("n", .int 1), ("limit", .int 4)]
#guard runCallContract [("n", .int 1), ("limit", .int 4)]
  [summaryPre] (.int 9) [.le (.var "result") (.var "limit")] =
  .trapped contractViolationCode
#guard runCallContract [("n", .int (-1)), ("limit", .int 4)]
  [summaryPre] (.int 1) [.le (.var "result") (.var "limit")] =
  .trapped contractViolationCode
end Lore.Contracts
