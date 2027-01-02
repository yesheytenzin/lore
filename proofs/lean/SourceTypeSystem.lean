import Validate
import Init.Data.Array.Lemmas

/-!
# Source-level typing, statements, early returns and executable checker

This module models a small imperative Lore source subset with:

* all five scalar types (`bool`, `i32`, `i64`, `u32`, `u64`) and literals,
* generic unary, binary and comparison operations matching
  `Lore.Semantics.unaryResult`/`binaryResult`/`cmpResult`,
* `if`/`then`/`else` expressions,
* statement blocks with local assignment (`set`), early `return`, and
  nested conditional statement blocks (early-return control flow), and a
  terminating-path condition (`blockReturns`) so accepted functions return on
  every path,
* an executable type checker (`infer` for expressions, `checkBlock` for
  statement blocks) tied to inductive typing relations (`ExprHasTy`,
  `BlockHasTy`), and a compiler into the formal stack-machine IR of
  `Semantics.lean`.

The main results are:

* `infer_sound`: executable expression inference is witnessed by
  `ExprHasTy`.
* `checkBlock_sound`: executable statement-block acceptance is witnessed by
  `BlockHasTy`.
* `checkFunction_sound`: an accepted source function compiles to a
  `Lore.Semantics.Program` satisfying `Lore.Semantics.Program.WellTyped`.
* `checkFunction_source_wellTyped`: acceptance implies the source typing
  relation plus the all-paths-return condition.
* `checkFunction_progress` and `checkFunction_preservation`: accepted source
  functions inherit formal progress and preservation from `Safety.lean`.
* `evalExpr_typed` / `evalBlock_returns`: the executable source evaluator is
  total and type-preserving on well-typed expressions/blocks, and always
  returns on all-return blocks.
* `compileExpr_runs` / `compileBlock_runs` / `checkFunction_value_preservation`:
  accepted source functions are compiled to formal IR that runs to the same
  returned value as the source evaluator (`RunsTo` over actual
  `Lore.Semantics.Program.step`) for every well-typed initial local state.

Scope and honesty: this is a standalone model of a source subset and its
translation to the existing formal IR, and acceptance is gated by the proved
IR stack/type validator (`Validate.checkRaw_sound`).  It is not a refinement
of the production C frontend/type checker in `src/frontend`, does not model
ownership/borrowing, views/loans, aggregates, tuples, fixed arrays, enums,
strings, floats, casts, calls, contracts or FFI, and does not prove anything
about the production compiler's observable values.  The value-preservation
theorem relates the executable source evaluator in this module to the formal
`Semantics.Program` produced by `compileRaw`.
-/

namespace Lore.SourceTypes

open Lore.Semantics

private theorem throw_eq_error {α : Type} (msg : String) :
    (throw msg : Except String α) = .error msg := rfl

/-! ## Source syntax and inductive typing relation -/

inductive Expr where
  | litBool (b : Bool)
  | litI32 (v : BitVec 32)
  | litI64 (v : BitVec 64)
  | litU32 (v : BitVec 32)
  | litU64 (v : BitVec 64)
  | var (idx : Nat)
  | unary (op : UnOp) (e : Expr)
  | binary (op : BinOp) (a b : Expr)
  | cmp (op : CmpOp) (a b : Expr)
  | ite (c a b : Expr)
  deriving DecidableEq, Repr, Inhabited

/-- Inductive expression typing relation `ExprHasTy env e ty`. -/
inductive ExprHasTy : List Ty → Expr → Ty → Prop where
  | litBool {env : List Ty} {b : Bool} :
      ExprHasTy env (.litBool b) .bool
  | litI32 {env : List Ty} {v : BitVec 32} :
      ExprHasTy env (.litI32 v) .i32
  | litI64 {env : List Ty} {v : BitVec 64} :
      ExprHasTy env (.litI64 v) .i64
  | litU32 {env : List Ty} {v : BitVec 32} :
      ExprHasTy env (.litU32 v) .u32
  | litU64 {env : List Ty} {v : BitVec 64} :
      ExprHasTy env (.litU64 v) .u64
  | var {env : List Ty} {idx : Nat} {ty : Ty} :
      env[idx]? = some ty → ExprHasTy env (.var idx) ty
  | unary {env : List Ty} {op : UnOp} {e : Expr} {ty rty : Ty} :
      ExprHasTy env e ty → unaryResult op ty = some rty →
      ExprHasTy env (.unary op e) rty
  | binary {env : List Ty} {op : BinOp} {a b : Expr} {ty rty : Ty} :
      ExprHasTy env a ty → ExprHasTy env b ty →
      binaryResult op ty = some rty →
      ExprHasTy env (.binary op a b) rty
  | cmp {env : List Ty} {op : CmpOp} {a b : Expr} {ty rty : Ty} :
      ExprHasTy env a ty → ExprHasTy env b ty →
      cmpResult op ty = some rty →
      ExprHasTy env (.cmp op a b) rty
  | ite {env : List Ty} {c a b : Expr} {ty : Ty} :
      ExprHasTy env c .bool → ExprHasTy env a ty → ExprHasTy env b ty →
      ExprHasTy env (.ite c a b) ty

/-- Executable type inference for source expressions. -/
def infer (env : List Ty) : Expr → Option Ty
  | .litBool _ => some .bool
  | .litI32 _ => some .i32
  | .litI64 _ => some .i64
  | .litU32 _ => some .u32
  | .litU64 _ => some .u64
  | .var idx => env[idx]?
  | .unary op e =>
      match infer env e with
      | some ty => unaryResult op ty
      | none => none
  | .binary op a b =>
      match infer env a, infer env b with
      | some ta, some tb => if ta == tb then binaryResult op ta else none
      | _, _ => none
  | .cmp op a b =>
      match infer env a, infer env b with
      | some ta, some tb => if ta == tb then cmpResult op ta else none
      | _, _ => none
  | .ite c a b =>
      match infer env c, infer env a, infer env b with
      | some .bool, some ta, some tb => if ta == tb then some ta else none
      | _, _, _ => none

private theorem ty_eq_bool_of_beq_false {a b : Ty} (h : (a == b) = false) : a ≠ b := by
  intro heq
  subst heq
  simp at h

theorem infer_sound {env : List Ty} {e : Expr} {ty : Ty}
    (h : infer env e = some ty) : ExprHasTy env e ty := by
  induction e generalizing ty with
  | litBool b => simp [infer] at h; subst h; exact .litBool
  | litI32 v => simp [infer] at h; subst h; exact .litI32
  | litI64 v => simp [infer] at h; subst h; exact .litI64
  | litU32 v => simp [infer] at h; subst h; exact .litU32
  | litU64 v => simp [infer] at h; subst h; exact .litU64
  | var idx => simpa [infer] using h |> fun hv => ExprHasTy.var hv
  | unary op e ih =>
      simp only [infer] at h
      cases he : infer env e with
      | none => simp [he] at h
      | some ty0 =>
          simp [he] at h
          exact .unary (ih he) h
  | binary op a b iha ihb =>
      simp only [infer] at h
      cases ha : infer env a with
      | none => simp [ha] at h
      | some ta =>
          cases hb : infer env b with
          | none => simp [ha, hb] at h
          | some tb =>
              simp only [ha, hb] at h
              by_cases hteq : ta = tb
              · subst hteq
                simp only [beq_self_eq_true, if_true] at h
                cases hr : binaryResult op ta with
                | none => simp [hr] at h
                | some rty =>
                    simp [hr] at h
                    subst h
                    exact .binary (iha ha) (ihb hb) hr
              · have hbeq : (ta == tb) = false := by
                  cases ta <;> cases tb <;> simp_all
                simp [hbeq] at h
  | cmp op a b iha ihb =>
      simp only [infer] at h
      cases ha : infer env a with
      | none => simp [ha] at h
      | some ta =>
          cases hb : infer env b with
          | none => simp [ha, hb] at h
          | some tb =>
              simp only [ha, hb] at h
              by_cases hteq : ta = tb
              · subst hteq
                simp only [beq_self_eq_true, if_true] at h
                cases hr : cmpResult op ta with
                | none => simp [hr] at h
                | some rty =>
                    simp [hr] at h
                    subst h
                    exact .cmp (iha ha) (ihb hb) hr
              · have hbeq : (ta == tb) = false := by
                  cases ta <;> cases tb <;> simp_all
                simp [hbeq] at h
  | ite c a b ihc iha ihb =>
      simp only [infer] at h
      cases hc : infer env c with
      | none => simp [hc] at h
      | some tc =>
          cases ha : infer env a with
          | none => simp [hc, ha] at h
          | some ta =>
              cases hb : infer env b with
              | none => simp [hc, ha, hb] at h
              | some tb =>
                  simp only [hc, ha, hb] at h
                  cases tc with
                  | bool =>
                      by_cases hteq : ta = tb
                      · subst hteq
                        simp only [beq_self_eq_true, if_true] at h
                        cases h
                        exact .ite (ihc hc) (iha ha) (ihb hb)
                      · have hbeq : (ta == tb) = false := by
                          cases ta <;> cases tb <;> simp_all
                        simp [hbeq] at h
                  | i32 | i64 | u32 | u64 => simp at h

/-! ## Statement language and typing relation -/

/-- Statements: local assignment, early return, and nested conditional
statement blocks.  A `ret` may only appear as the last statement of a block
(enforced by `BlockHasTy`/`checkBlock`). -/
inductive Stmt where
  | set (idx : Nat) (e : Expr)
  | ret (e : Expr)
  | ite (c : Expr) (t e : List Stmt)
  deriving Repr, Inhabited

/-- Inductive typing relation for source statement blocks. -/
inductive BlockHasTy (env : List Ty) (retTy : Ty) : List Stmt → Prop where
  | nil : BlockHasTy env retTy []
  | ret {e : Expr} :
      ExprHasTy env e retTy → BlockHasTy env retTy [.ret e]
  | set {idx : Nat} {e : Expr} {rest : List Stmt} {ty : Ty} :
      env[idx]? = some ty → ExprHasTy env e ty →
      BlockHasTy env retTy rest →
      BlockHasTy env retTy (.set idx e :: rest)
  | ite {c : Expr} {t e rest : List Stmt} :
      ExprHasTy env c .bool →
      BlockHasTy env retTy t → BlockHasTy env retTy e →
      BlockHasTy env retTy rest →
      BlockHasTy env retTy (.ite c t e :: rest)

/-- Executable statement-block checker. -/
def checkBlock (env : List Ty) (retTy : Ty) : List Stmt → Bool
  | [] => true
  | [.ret e] =>
      match infer env e with
      | some ty => ty == retTy
      | none => false
  | .set idx e :: rest =>
      match env[idx]?, infer env e with
      | some ty, some ety => (ty == ety) && checkBlock env retTy rest
      | _, _ => false
  | .ite c t e :: rest =>
      match infer env c with
      | some .bool =>
          checkBlock env retTy t && checkBlock env retTy e &&
            checkBlock env retTy rest
      | _ => false
  | _ => false
termination_by body => sizeOf body

theorem checkBlock_sound (env : List Ty) (retTy : Ty) :
    (body : List Stmt) → checkBlock env retTy body = true →
      BlockHasTy env retTy body
  | [], _ => .nil
  | [.ret e], h => by
      simp only [checkBlock] at h
      cases hi : infer env e with
      | none => simp [hi] at h
      | some ty =>
          simp only [hi] at h
          have htyeq : ty = retTy := by simpa using h
          subst htyeq
          exact .ret (infer_sound hi)
  | .set idx e :: rest, h => by
      simp only [checkBlock] at h
      cases hv : env[idx]? with
      | none => simp [hv] at h
      | some ty =>
          cases hi : infer env e with
          | none => simp [hv, hi] at h
          | some ety =>
              simp only [hv, hi, Bool.and_eq_true] at h
              rcases h with ⟨heq, hrest⟩
              have htyeq : ty = ety := by simpa using heq
              subst htyeq
              exact .set hv (infer_sound hi) (checkBlock_sound env retTy rest hrest)
  | .ite c t e :: rest, h => by
      simp only [checkBlock] at h
      cases hi : infer env c with
      | none => simp [hi] at h
      | some tc =>
          cases tc with
          | i32 | i64 | u32 | u64 => simp [hi] at h
          | bool =>
              simp only [hi, Bool.and_eq_true] at h
              rcases h with ⟨⟨ht, he⟩, hrest⟩
              exact .ite (infer_sound hi)
                (checkBlock_sound env retTy t ht)
                (checkBlock_sound env retTy e he)
                (checkBlock_sound env retTy rest hrest)
  | .ret _ :: _ :: _, h => by simp [checkBlock] at h
termination_by body => sizeOf body

/-- A source function: typed locals, return type and a statement body. -/
structure Fn where
  locals : List Ty
  retTy : Ty
  body : List Stmt
  deriving Repr

/-- Every statement path returns (`ret`) rather than falling off the end. -/
def blockReturns : List Stmt → Bool
  | [] => false
  | .ret _ :: _ => true
  | .set _ _ :: rest => blockReturns rest
  | .ite _ t e :: rest =>
      (blockReturns t || blockReturns rest) &&
        (blockReturns e || blockReturns rest)

/-- Formal well-typedness of a source function. -/
def Fn.WellTyped (f : Fn) : Prop :=
  BlockHasTy f.locals f.retTy f.body ∧ blockReturns f.body = true

/-! ## Executable source semantics -/

/-- Evaluate a source expression under a list of local values.  Ill-typed or
malformed configurations return `none`. -/
def evalExpr (locals : List Val) : Expr → Option Val
  | .litBool b => some (.bool b)
  | .litI32 v => some (.i32 v)
  | .litI64 v => some (.i64 v)
  | .litU32 v => some (.u32 v)
  | .litU64 v => some (.u64 v)
  | .var idx => locals[idx]?
  | .unary op e =>
      match evalExpr locals e with
      | some v => evalUnary op v
      | none => none
  | .binary op a b =>
      match evalExpr locals a, evalExpr locals b with
      | some va, some vb => evalBinary op va vb
      | _, _ => none
  | .cmp op a b =>
      match evalExpr locals a, evalExpr locals b with
      | some va, some vb => evalCmp op va vb
      | _, _ => none
  | .ite c a b =>
      match evalExpr locals c with
      | some (.bool true) => evalExpr locals a
      | some (.bool false) => evalExpr locals b
      | _ => none

/-- Outcome of executing a source statement block. -/
inductive BlockOut where
  | falls (locals : List Val)
  | returns (v : Val)
  deriving DecidableEq, Repr, Inhabited

/-- Evaluate a source statement block. -/
def evalBlock (locals : List Val) : List Stmt → Option BlockOut
  | [] => some (.falls locals)
  | .set idx e :: rest =>
      match evalExpr locals e with
      | none => none
      | some v =>
          match setAt locals idx v with
          | none => none
          | some locals' => evalBlock locals' rest
  | .ret e :: _ =>
      match evalExpr locals e with
      | none => none
      | some v => some (.returns v)
  | .ite c t e :: rest =>
      match evalExpr locals c with
      | some (.bool true) =>
          match evalBlock locals t with
          | some (.returns v) => some (.returns v)
          | some (.falls locals') => evalBlock locals' rest
          | none => none
      | some (.bool false) =>
          match evalBlock locals e with
          | some (.returns v) => some (.returns v)
          | some (.falls locals') => evalBlock locals' rest
          | none => none
      | _ => none

/-! ## Evaluator type soundness -/

private theorem typedVals_get? {vals : List Val} {tys : List Ty}
    (h : TypedVals vals tys) {i : Nat} {ty : Ty} (hi : tys[i]? = some ty) :
    ∃ v, vals[i]? = some v ∧ valTy v = ty := by
  induction h generalizing i with
  | nil => cases i <;> simp at hi
  | @cons v vs t ts hv _ ih =>
      cases i with
      | zero =>
          simp only [List.getElem?_cons_zero] at hi
          cases hi
          exact ⟨v, by simp, by simpa using hv⟩
      | succ n =>
          simp only [List.getElem?_cons_succ] at hi
          obtain ⟨w, hw, hwty⟩ := ih hi
          exact ⟨w, by simp [hw], hwty⟩

private theorem evalUnary_typed {op : UnOp} {v : Val} {ty rty : Ty}
    (hv : valTy v = ty) (hr : unaryResult op ty = some rty) :
    ∃ w, evalUnary op v = some w ∧ valTy w = rty := by
  cases v <;> simp [valTy] at hv
  all_goals
    subst hv
    cases op <;> simp_all [unaryResult, evalUnary, valTy]

private theorem evalBinary_typed {op : BinOp} {v1 v2 : Val} {ty rty : Ty}
    (h1 : valTy v1 = ty) (h2 : valTy v2 = ty)
    (hr : binaryResult op ty = some rty) :
    ∃ w, evalBinary op v1 v2 = some w ∧ valTy w = rty := by
  cases v1 <;> simp [valTy] at h1
  all_goals
    subst h1
    cases v2 <;> simp [valTy] at h2
    all_goals
      try subst h2
      cases op <;> simp_all [binaryResult, evalBinary, valTy, bvBinary]

private theorem evalCmp_typed {op : CmpOp} {v1 v2 : Val} {ty rty : Ty}
    (h1 : valTy v1 = ty) (h2 : valTy v2 = ty)
    (hr : cmpResult op ty = some rty) :
    ∃ w, evalCmp op v1 v2 = some w ∧ valTy w = rty := by
  cases v1 <;> simp [valTy] at h1
  all_goals
    subst h1
    cases v2 <;> simp [valTy] at h2
    all_goals
      try subst h2
      cases op <;> simp_all [cmpResult, evalCmp, valEq?, valLt?, valTy]

theorem evalExpr_typed {env : List Ty} {locals : List Val} {e : Expr} {ty : Ty}
    (h : ExprHasTy env e ty) (hl : TypedVals locals env) :
    ∃ v, evalExpr locals e = some v ∧ valTy v = ty := by
  induction h with
  | @litBool b =>
      exact ⟨.bool b, rfl, rfl⟩
  | @litI32 v =>
      exact ⟨.i32 v, rfl, rfl⟩
  | @litI64 v =>
      exact ⟨.i64 v, rfl, rfl⟩
  | @litU32 v =>
      exact ⟨.u32 v, rfl, rfl⟩
  | @litU64 v =>
      exact ⟨.u64 v, rfl, rfl⟩
  | @var idx ty hv =>
      obtain ⟨v, hget, hty⟩ := typedVals_get? hl hv
      exact ⟨v, by simp [evalExpr, hget], hty⟩
  | @unary op e ty rty _ hr ih =>
      obtain ⟨v, hv, hvty⟩ := ih
      obtain ⟨w, hw, hwty⟩ := evalUnary_typed hvty hr
      exact ⟨w, by simp [evalExpr, hv, hw], hwty⟩
  | @binary op a b ty rty ha hb hr iha ihb =>
      obtain ⟨va, hva, hvaty⟩ := iha
      obtain ⟨vb, hvb, hvbty⟩ := ihb
      obtain ⟨w, hw, hwty⟩ := evalBinary_typed hvaty hvbty hr
      exact ⟨w, by simp [evalExpr, hva, hvb, hw], hwty⟩
  | @cmp op a b ty rty ha hb hr iha ihb =>
      obtain ⟨va, hva, hvaty⟩ := iha
      obtain ⟨vb, hvb, hvbty⟩ := ihb
      obtain ⟨w, hw, hwty⟩ := evalCmp_typed hvaty hvbty hr
      exact ⟨w, by simp [evalExpr, hva, hvb, hw], hwty⟩
  | @ite c a b ty hc ha hb ihc iha ihb =>
      obtain ⟨vc, hvc, hvcTy⟩ := ihc
      cases vc with
      | bool b =>
          cases b
          · obtain ⟨v, hv, hvty⟩ := ihb
            exact ⟨v, by simp [evalExpr, hvc, hv], hvty⟩
          · obtain ⟨v, hv, hvty⟩ := iha
            exact ⟨v, by simp [evalExpr, hvc, hv], hvty⟩
      | i32 | i64 | u32 | u64 => simp [valTy] at hvcTy

private theorem typedVals_length {vals : List Val} {tys : List Ty}
    (h : TypedVals vals tys) : vals.length = tys.length := by
  induction h with
  | nil => rfl
  | cons _ _ ih => simp [ih]

private theorem setAt_exists_of_lt {l : List Val} {i : Nat} {v : Val}
    (hi : i < l.length) : ∃ l', setAt l i v = some l' := by
  induction l generalizing i with
  | nil => exact absurd hi (Nat.not_lt_zero i)
  | cons x xs ih =>
      cases i with
      | zero => exact ⟨v :: xs, rfl⟩
      | succ n =>
          simp only [List.length_cons, Nat.succ_lt_succ_iff] at hi
          obtain ⟨xs', h⟩ := ih hi
          exact ⟨x :: xs', by simp [setAt, h]⟩

private theorem getElem?_some_lt {α : Type} {l : List α} {i : Nat} {x : α}
    (h : l[i]? = some x) : i < l.length := by
  by_cases hlt : i < l.length
  · exact hlt
  · have hnone : l[i]? = none := List.getElem?_eq_none_iff.mpr (Nat.le_of_not_lt hlt)
    rw [hnone] at h
    contradiction

private theorem setAt_typed {vals : List Val} {tys : List Ty}
    (hl : TypedVals vals tys) {i : Nat} {ty : Ty} {v : Val}
    (hi : tys[i]? = some ty) (hv : valTy v = ty) {vals' : List Val}
    (hset : setAt vals i v = some vals') : TypedVals vals' tys := by
  induction hl generalizing i ty vals' with
  | nil => cases i <;> simp at hi
  | @cons val valsRest t ts hval hrest ih =>
      cases i with
      | zero =>
          simp only [List.getElem?_cons_zero] at hi
          cases hi
          simp only [setAt] at hset
          injection hset with hvals'
          subst hvals'
          exact .cons hv hrest
      | succ n =>
          simp only [List.getElem?_cons_succ] at hi
          simp only [setAt] at hset
          cases htail : setAt valsRest n v with
          | none => rw [htail] at hset; simp at hset
          | some vtail =>
              rw [htail] at hset
              simp only [Option.some.injEq] at hset
              subst hset
              exact .cons hval (ih hi hv htail)

private theorem setAt_typed_some {vals : List Val} {tys : List Ty}
    (hl : TypedVals vals tys) {i : Nat} {ty : Ty} {v : Val}
    (hi : tys[i]? = some ty) (hv : valTy v = ty) :
    ∃ vals', setAt vals i v = some vals' ∧ TypedVals vals' tys := by
  have hltTy : i < tys.length := getElem?_some_lt hi
  have hlen : vals.length = tys.length := typedVals_length hl
  have hlt : i < vals.length := by rw [hlen]; exact hltTy
  obtain ⟨vals', hset⟩ := setAt_exists_of_lt hlt
  exact ⟨vals', hset, setAt_typed hl hi hv hset⟩

private theorem evalBlock_typed_aux {env : List Ty} {retTy : Ty}
    {body : List Stmt} (h : BlockHasTy env retTy body) :
    ∀ {locals : List Val}, TypedVals locals env →
      ∃ out, evalBlock locals body = some out ∧
        match out with
        | .falls locals' => TypedVals locals' env
        | .returns v => valTy v = retTy := by
  induction h with
  | nil =>
      intro locals hl
      exact ⟨.falls locals, by simp [evalBlock], hl⟩
  | ret he =>
      intro locals hl
      obtain ⟨v, hv, hvty⟩ := evalExpr_typed he hl
      exact ⟨.returns v, by simp [evalBlock, hv], hvty⟩
  | @set idx e rest ty henv he _ ihrest =>
      intro locals hl
      obtain ⟨v, hv, hvty⟩ := evalExpr_typed he hl
      obtain ⟨locals', hset, hl'⟩ := setAt_typed_some hl henv hvty
      obtain ⟨out, hout, hprop⟩ := ihrest hl'
      refine ⟨out, ?_, hprop⟩
      simp [evalBlock, hv, hset, hout]
  | @ite c t e rest hc _ _ _ iht ihe ihr =>
      intro locals hl
      obtain ⟨vc, hvc, hvcTy⟩ := evalExpr_typed hc hl
      cases vc with
      | bool b =>
          cases b
          · obtain ⟨outE, houtE, hpropE⟩ := ihe hl
            cases outE with
            | returns v => exact ⟨.returns v, by simp [evalBlock, hvc, houtE], hpropE⟩
            | falls locals' =>
                obtain ⟨outR, houtR, hpropR⟩ := ihr hpropE
                exact ⟨outR, by simp [evalBlock, hvc, houtE, houtR], hpropR⟩
          · obtain ⟨outT, houtT, hpropT⟩ := iht hl
            cases outT with
            | returns v => exact ⟨.returns v, by simp [evalBlock, hvc, houtT], hpropT⟩
            | falls locals' =>
                obtain ⟨outR, houtR, hpropR⟩ := ihr hpropT
                exact ⟨outR, by simp [evalBlock, hvc, houtT, houtR], hpropR⟩
      | i32 | i64 | u32 | u64 => simp [valTy] at hvcTy

theorem evalBlock_typed {env : List Ty} {retTy : Ty} {body : List Stmt}
    (h : BlockHasTy env retTy body) {locals : List Val}
    (hl : TypedVals locals env) :
    ∃ out, evalBlock locals body = some out ∧
      match out with
      | .falls locals' => TypedVals locals' env
      | .returns v => valTy v = retTy :=
  evalBlock_typed_aux h hl

theorem checkBlock_sound_accepts {env : List Ty} {retTy : Ty} {body : List Stmt}
    (h : checkBlock env retTy body = true) : BlockHasTy env retTy body :=
  checkBlock_sound env retTy body h

theorem evalBlock_returns {env : List Ty} {retTy : Ty} {body : List Stmt}
    (h : BlockHasTy env retTy body) {locals : List Val}
    (hl : TypedVals locals env) (hret : blockReturns body = true) :
    ∃ v, evalBlock locals body = some (.returns v) ∧ valTy v = retTy := by
  induction h generalizing locals with
  | nil => simp [blockReturns] at hret
  | ret he =>
      obtain ⟨v, hv, hvty⟩ := evalExpr_typed he hl
      exact ⟨v, by simp [evalBlock, hv], hvty⟩
  | @set idx e rest ty henv he _ ihrest =>
      simp only [blockReturns] at hret
      obtain ⟨v, hv, hvty⟩ := evalExpr_typed he hl
      obtain ⟨locals', hset, hl'⟩ := setAt_typed_some hl henv hvty
      obtain ⟨v', hout, hv'ty⟩ := ihrest hl' hret
      exact ⟨v', by simp [evalBlock, hv, hset, hout], hv'ty⟩
  | @ite c t e rest hc ht he hr iht ihe ihr =>
      simp only [blockReturns, Bool.and_eq_true, Bool.or_eq_true] at hret
      rcases hret with ⟨hretT, hretE⟩
      obtain ⟨vc, hvc, hvcTy⟩ := evalExpr_typed hc hl
      cases vc with
      | bool b =>
          cases b
          · have helse : blockReturns e = true ∨ blockReturns rest = true := hretE
            cases helse with
            | inl hE =>
                obtain ⟨v, houtE, hvty⟩ := ihe hl hE
                exact ⟨v, by simp [evalBlock, hvc, houtE], hvty⟩
            | inr hR =>
                obtain ⟨outE, houtE, hpropE⟩ := evalBlock_typed he hl
                cases outE with
                | returns v => exact ⟨v, by simp [evalBlock, hvc, houtE], hpropE⟩
                | falls locals' =>
                    obtain ⟨v, houtR, hvty⟩ := ihr hpropE hR
                    exact ⟨v, by simp [evalBlock, hvc, houtE, houtR], hvty⟩
          · have hthen : blockReturns t = true ∨ blockReturns rest = true := hretT
            cases hthen with
            | inl hT =>
                obtain ⟨v, houtT, hvty⟩ := iht hl hT
                exact ⟨v, by simp [evalBlock, hvc, houtT], hvty⟩
            | inr hR =>
                obtain ⟨outT, houtT, hpropT⟩ := evalBlock_typed ht hl
                cases outT with
                | returns v => exact ⟨v, by simp [evalBlock, hvc, houtT], hpropT⟩
                | falls locals' =>
                    obtain ⟨v, houtR, hvty⟩ := ihr hpropT hR
                    exact ⟨v, by simp [evalBlock, hvc, houtT, houtR], hvty⟩
      | i32 | i64 | u32 | u64 => simp [valTy] at hvcTy

/-! ## Compilation into the formal stack-machine IR -/

/-- One emitted instruction paired with its pre-instruction stack type. -/
structure Ann where
  instr : Instr
  pre : List Ty
  deriving Repr

/-- Compile an expression expected to have type `ty`, starting at code index
`base` with stack suffix `tail`.  Branches use absolute instruction
addresses computed from the compiled branch lengths. -/
def compileExpr (env : List Ty) : (e : Expr) → (ty : Ty) → (base : Nat) →
    (tail : List Ty) → Except String (List Ann)
  | .litBool b, .bool, _, tail => pure [{ instr := .pushBool b, pre := tail }]
  | .litI32 v, .i32, _, tail => pure [{ instr := .pushI32 v, pre := tail }]
  | .litI64 v, .i64, _, tail => pure [{ instr := .pushI64 v, pre := tail }]
  | .litU32 v, .u32, _, tail => pure [{ instr := .pushU32 v, pre := tail }]
  | .litU64 v, .u64, _, tail => pure [{ instr := .pushU64 v, pre := tail }]
  | .var idx, ty, _, tail => do
      match env[idx]? with
      | some t =>
          if t == ty then pure [{ instr := .loadLocal idx ty, pre := tail }]
          else throw s!"variable {idx} has type {repr t}, expected {repr ty}"
      | none => throw s!"variable {idx} is out of range"
  | .unary op e, ty, base, tail => do
      let te ← match infer env e with
        | some t => pure t
        | none => throw "unary operand is ill-typed"
      let rty ← match unaryResult op te with
        | some r => pure r
        | none => throw "unary operation is undefined on operand type"
      if rty != ty then throw "unary result type mismatch"
      let cs ← compileExpr env e te base tail
      pure (cs ++ [{ instr := .unary op te, pre := te :: tail }])
  | .binary op a b, ty, base, tail => do
      let ta ← match infer env a with
        | some t => pure t
        | none => throw "binary left operand is ill-typed"
      let tb ← match infer env b with
        | some t => pure t
        | none => throw "binary right operand is ill-typed"
      if ta != tb then throw "binary operands have different types"
      let rty ← match binaryResult op ta with
        | some r => pure r
        | none => throw "binary operation is undefined on operand type"
      if rty != ty then throw "binary result type mismatch"
      let ca ← compileExpr env a ta base tail
      let cb ← compileExpr env b tb (base + ca.length) (ta :: tail)
      pure (ca ++ cb ++ [{ instr := .binary op ta, pre := ta :: ta :: tail }])
  | .cmp op a b, ty, base, tail => do
      let ta ← match infer env a with
        | some t => pure t
        | none => throw "comparison left operand is ill-typed"
      let tb ← match infer env b with
        | some t => pure t
        | none => throw "comparison right operand is ill-typed"
      if ta != tb then throw "comparison operands have different types"
      let rty ← match cmpResult op ta with
        | some r => pure r
        | none => throw "comparison operation is undefined on operand type"
      if rty != ty then throw "comparison result type mismatch"
      let ca ← compileExpr env a ta base tail
      let cb ← compileExpr env b tb (base + ca.length) (ta :: tail)
      pure (ca ++ cb ++ [{ instr := .cmp op ta, pre := ta :: ta :: tail }])
  | .ite c a b, ty, base, tail => do
      let cc ← compileExpr env c .bool base tail
      let ca ← compileExpr env a ty (base + cc.length + 1) tail
      let cb ← compileExpr env b ty (base + cc.length + ca.length + 2) tail
      let elsePc := base + cc.length + ca.length + 2
      let endPc := elsePc + cb.length
      pure (cc ++
        [{ instr := .jz elsePc, pre := .bool :: tail }] ++
        ca ++
        [{ instr := .jmp endPc, pre := ty :: tail }] ++
        cb)
  | e, ty, _, _ => throw s!"expression {repr e} cannot be compiled at type {repr ty}"

/-- Compile a structured source statement block into annotated formal IR
instructions starting at `base`.  Branch jump targets are absolute. -/
def compileBlock (env : List Ty) (retTy : Ty) (base : Nat) :
    (body : List Stmt) → Except String (List Ann)
  | [] => pure []
  | [Stmt.ret e] => do
      let cs ← compileExpr env e retTy base []
      pure (cs ++ [{ instr := .ret, pre := [retTy] }])
  | Stmt.set idx e :: rest => do
      let ty ← match env[idx]? with
        | some t => pure t
        | none => throw s!"assigned local {idx} is out of range"
      let ety ← match infer env e with
        | some t => pure t
        | none => throw "assigned expression is ill-typed"
      if ety != ty then throw "assigned expression type does not match local"
      let cs ← compileExpr env e ty base []
      let restC ← compileBlock env retTy (base + cs.length + 1) rest
      pure (cs ++ [{ instr := .storeLocal idx ty, pre := [ty] }] ++ restC)
  | Stmt.ite c t e :: rest => do
      let cc ← compileExpr env c .bool base []
      let thenBase := base + cc.length + 1
      let thenAnns ← compileBlock env retTy thenBase t
      let thenJmp := !(blockReturns t)
      let elseBase := thenBase + thenAnns.length + (if thenJmp then 1 else 0)
      let elseAnns ← compileBlock env retTy elseBase e
      let elseJmp := !(blockReturns e)
      let restBase := elseBase + elseAnns.length + (if elseJmp then 1 else 0)
      let restAnns ← compileBlock env retTy restBase rest
      let jzAnn : Ann := { instr := .jz elseBase, pre := [.bool] }
      let thenPart : List Ann :=
        thenAnns ++ (if thenJmp then [{ instr := .jmp restBase, pre := [] }] else [])
      let elsePart : List Ann :=
        elseAnns ++ (if elseJmp then [{ instr := .jmp restBase, pre := [] }] else [])
      pure (cc ++ [jzAnn] ++ thenPart ++ elsePart ++ restAnns)
  | Stmt.ret _ :: _ :: _ => throw "statements after return are not supported"
termination_by body => sizeOf body

/-- Compile a source function into the executable raw validator record. -/
def compileRaw (f : Fn) : Except String Lore.Validate.Raw := do
  let anns ← compileBlock f.locals f.retTy 0 f.body
  pure {
    code := (List.map (fun (a : Ann) => a.instr) anns).toArray
    stackTypes := ((List.map (fun (a : Ann) => a.pre) anns) ++ [[]]).toArray
    localTys := f.locals
    globalTys := []
    retTy := f.retTy
  }

/-- Executable source checker: require a well-typed all-returning statement
block, compile to the formal IR and require the proved IR stack/type validator
to accept the result. -/
def checkFunction (f : Fn) : Except String Program :=
  match checkBlock f.locals f.retTy f.body with
  | false => .error "source statement block is ill-typed"
  | true =>
      match blockReturns f.body with
      | false => .error "function may fall through without returning"
      | true =>
          match compileRaw f with
          | .error e => .error e
          | .ok raw =>
              match Lore.Validate.checkRaw raw with
              | false => .error "compiled IR failed the stack/type validator"
              | true => .ok raw.toProgram

theorem checkFunction_source_wellTyped {f : Fn} {p : Program}
    (h : checkFunction f = .ok p) : f.WellTyped := by
  unfold checkFunction at h
  cases hcheck : checkBlock f.locals f.retTy f.body with
  | false => rw [hcheck] at h; simp at h
  | true =>
      rw [hcheck] at h
      cases hret : blockReturns f.body with
      | false => simp [hret] at h
      | true =>
          simp [hret] at h
          exact ⟨checkBlock_sound f.locals f.retTy f.body hcheck, hret⟩

theorem checkFunction_sound {f : Fn} {p : Program}
    (h : checkFunction f = .ok p) : p.WellTyped := by
  unfold checkFunction at h
  cases hcheck : checkBlock f.locals f.retTy f.body with
  | false => rw [hcheck] at h; simp at h
  | true =>
      rw [hcheck] at h
      cases hret : blockReturns f.body with
      | false => simp [hret] at h
      | true =>
          simp [hret] at h
          split at h
          · simp at h
          · rename_i raw _hcomp
            split at h
            · simp at h
            · rename_i hvalid
              injection h with hp
              subst hp
              exact Lore.Validate.checkRaw_sound hvalid

theorem checkFunction_progress {f : Fn} {p : Program}
    (h : checkFunction f = .ok p)
    {pc : Nat} {stack locals globals : List Val}
    (hs : State.WellTyped p (.running pc stack locals globals)) :
    ∃ st', p.step (.running pc stack locals globals) = some st' :=
  progress (checkFunction_sound h) hs ⟨pc, stack, locals, globals, rfl⟩

theorem checkFunction_preservation {f : Fn} {p : Program}
    (h : checkFunction f = .ok p) {st st' : State}
    (hs : State.WellTyped p st) (hstep : p.step st = some st') :
    State.WellTyped p st' :=
  preservation (checkFunction_sound h) hs hstep

/-! ## Compositional value preservation from source to formal IR -/

/-- Reflexive-transitive closure of the formal `Semantics.Program.step`
relation. -/
inductive RunsTo (P : Program) : State → State → Prop where
  | refl (s : State) : RunsTo P s s
  | step {s t u : State} : P.step s = some t → RunsTo P t u → RunsTo P s u

/-- An annotation list `anns` is laid out at address `base` in `P`'s code:
every present annotation has its instruction at `base + index`. -/
def CodeAt (P : Program) (base : Nat) (anns : List Ann) : Prop :=
  ∀ (i : Nat) (a : Ann), anns[i]? = some a → P.code[base + i]? = some a.instr

private theorem list_getElem?_append_left {α : Type} {a b : List α}
    {i : Nat} {x : α} (h : a[i]? = some x) : (a ++ b)[i]? = some x := by
  have hi : i < a.length := getElem?_some_lt h
  exact (List.getElem?_append hi).trans h

private theorem list_getElem?_append_right {α : Type} {a b : List α}
    {i : Nat} {x : α} (h : b[i]? = some x) :
    (a ++ b)[a.length + i]? = some x := by
  rw [List.getElem?_append_right (by omega)]
  rw [Nat.add_sub_cancel_left]
  exact h

private theorem codeAt_append_left {P : Program} {base : Nat}
    {a b : List Ann} (h : CodeAt P base (a ++ b)) :
    CodeAt P base a := by
  intro i x hx
  exact h i x (list_getElem?_append_left hx)

private theorem codeAt_append_right {P : Program} {base : Nat}
    {a b : List Ann} (h : CodeAt P base (a ++ b)) :
    CodeAt P (base + a.length) b := by
  intro i x hx
  have hxfull := list_getElem?_append_right (a := a) (b := b) hx
  have hcode := h (a.length + i) x hxfull
  have haddr : base + (a.length + i) = (base + a.length) + i := by
    rw [Nat.add_assoc]
  simpa [haddr] using hcode

private theorem codeAt_base_congr {P : Program} {l : List Ann} {b1 b2 : Nat}
    (h : b1 = b2) (hc : CodeAt P b1 l) : CodeAt P b2 l := by
  subst h
  exact hc

private theorem CodeAt.single {P : Program} {base : Nat} {a : Ann}
    (h : P.code[base]? = some a.instr) : CodeAt P base [a] := by
  intro i x hx
  cases i with
  | zero =>
      simp only [List.getElem?_cons_zero, Option.some.injEq] at hx
      subst hx
      simpa using h
  | succ n => simp at hx

private theorem RunsTo.single {P : Program} {s t : State}
    (h : P.step s = some t) : RunsTo P s t :=
  RunsTo.step h (RunsTo.refl t)

private theorem RunsTo.trans {P : Program} {a b c : State}
    (hab : RunsTo P a b) (hbc : RunsTo P b c) : RunsTo P a c := by
  induction hab with
  | refl _ => exact hbc
  | step hs _ ih => exact RunsTo.step hs (ih hbc)

private theorem runOne {P : Program} {pc : Nat}
    {stack locals globals : List Val} {instr : Instr} {s' : State}
    (hcode : P.code[pc]? = some instr)
    (hstep : stepInstr P pc instr stack locals globals = some s') :
    RunsTo P (.running pc stack locals globals) s' := by
  apply RunsTo.single
  simp [Program.step, hcode, hstep]

private theorem runs_one_pushBool {P : Program} {base : Nat} {stack locals globals : List Val}
    {b : Bool} (hcode : P.code[base]? = some (.pushBool b)) :
    RunsTo P (.running base stack locals globals)
      (.running (base + 1) (.bool b :: stack) locals globals) := by
  apply runOne hcode
  simp [stepInstr]

private theorem runs_one_pushI32 {P : Program} {base : Nat} {stack locals globals : List Val}
    {v : BitVec 32} (hcode : P.code[base]? = some (.pushI32 v)) :
    RunsTo P (.running base stack locals globals)
      (.running (base + 1) (.i32 v :: stack) locals globals) := by
  apply runOne hcode
  simp [stepInstr]

private theorem runs_one_pushI64 {P : Program} {base : Nat} {stack locals globals : List Val}
    {v : BitVec 64} (hcode : P.code[base]? = some (.pushI64 v)) :
    RunsTo P (.running base stack locals globals)
      (.running (base + 1) (.i64 v :: stack) locals globals) := by
  apply runOne hcode
  simp [stepInstr]

private theorem runs_one_pushU32 {P : Program} {base : Nat} {stack locals globals : List Val}
    {v : BitVec 32} (hcode : P.code[base]? = some (.pushU32 v)) :
    RunsTo P (.running base stack locals globals)
      (.running (base + 1) (.u32 v :: stack) locals globals) := by
  apply runOne hcode
  simp [stepInstr]

private theorem runs_one_pushU64 {P : Program} {base : Nat} {stack locals globals : List Val}
    {v : BitVec 64} (hcode : P.code[base]? = some (.pushU64 v)) :
    RunsTo P (.running base stack locals globals)
      (.running (base + 1) (.u64 v :: stack) locals globals) := by
  apply runOne hcode
  simp [stepInstr]

theorem compileExpr_runs {env : List Ty} {e : Expr} {ty : Ty}
    {base : Nat} {tail : List Ty} {anns : List Ann} {P : Program}
    {stack locals globals : List Val} {v : Val}
    (hcomp : compileExpr env e ty base tail = .ok anns)
    (hat : CodeAt P base anns)
    (heval : evalExpr locals e = some v) :
    RunsTo P (.running base stack locals globals)
      (.running (base + anns.length) (v :: stack) locals globals) := by
  induction e generalizing env ty base tail anns stack locals v with
  | litBool b =>
      cases ty with
      | bool =>
          simp [compileExpr] at hcomp
          injection hcomp with hanns
          subst hanns
          simp [evalExpr] at heval
          subst heval
          have hcode : P.code[base]? = some (.pushBool b) := by
            simpa using hat (i := 0) (a := { instr := .pushBool b, pre := tail }) rfl
          simpa using runs_one_pushBool hcode
      | i32 | i64 | u32 | u64 => simp [compileExpr] at hcomp
  | litI32 v0 =>
      cases ty with
      | i32 =>
          simp [compileExpr] at hcomp
          injection hcomp with hanns
          subst hanns
          simp [evalExpr] at heval
          subst heval
          have hcode : P.code[base]? = some (.pushI32 v0) := by
            simpa using hat (i := 0) (a := { instr := .pushI32 v0, pre := tail }) rfl
          simpa using runs_one_pushI32 hcode
      | bool | i64 | u32 | u64 => simp [compileExpr] at hcomp
  | litI64 v0 =>
      cases ty with
      | i64 =>
          simp [compileExpr] at hcomp
          injection hcomp with hanns
          subst hanns
          simp [evalExpr] at heval
          subst heval
          have hcode : P.code[base]? = some (.pushI64 v0) := by
            simpa using hat (i := 0) (a := { instr := .pushI64 v0, pre := tail }) rfl
          simpa using runs_one_pushI64 hcode
      | bool | i32 | u32 | u64 => simp [compileExpr] at hcomp
  | litU32 v0 =>
      cases ty with
      | u32 =>
          simp [compileExpr] at hcomp
          injection hcomp with hanns
          subst hanns
          simp [evalExpr] at heval
          subst heval
          have hcode : P.code[base]? = some (.pushU32 v0) := by
            simpa using hat (i := 0) (a := { instr := .pushU32 v0, pre := tail }) rfl
          simpa using runs_one_pushU32 hcode
      | bool | i32 | i64 | u64 => simp [compileExpr] at hcomp
  | litU64 v0 =>
      cases ty with
      | u64 =>
          simp [compileExpr] at hcomp
          injection hcomp with hanns
          subst hanns
          simp [evalExpr] at heval
          subst heval
          have hcode : P.code[base]? = some (.pushU64 v0) := by
            simpa using hat (i := 0) (a := { instr := .pushU64 v0, pre := tail }) rfl
          simpa using runs_one_pushU64 hcode
      | bool | i32 | i64 | u32 => simp [compileExpr] at hcomp
  | var idx =>
      simp [compileExpr] at hcomp
      cases hv : env[idx]? with
      | none => simp [hv] at hcomp
      | some t =>
          simp only [hv] at hcomp
          by_cases hty : t = ty
          · subst hty
            simp only [beq_self_eq_true, if_true] at hcomp
            injection hcomp with hanns
            subst hanns
            simp [evalExpr] at heval
            have hload : locals[idx]? = some v := heval
            have hcode : P.code[base]? = some (.loadLocal idx t) := by
              simpa using hat (i := 0) (a := { instr := .loadLocal idx t, pre := tail }) rfl
            have hstep : stepInstr P base (.loadLocal idx t) stack locals globals =
                some (.running (base + 1) (v :: stack) locals globals) := by
              simp [stepInstr, hload]
            simpa using runOne hcode hstep
          · have hbeq : (t == ty) = false := by
              cases t <;> cases ty <;> simp_all
            simp [throw_eq_error, Except.bind, Bind.bind, hty] at hcomp
  | unary op e ih =>
      simp [compileExpr] at hcomp
      cases hinf : infer env e with
      | none => simp [throw_eq_error, Except.bind, Bind.bind, hinf] at hcomp
      | some te =>
          simp [hinf, Except.bind, Bind.bind] at hcomp
          cases hres : unaryResult op te with
          | none => simp [throw_eq_error, Except.bind, Bind.bind, hres] at hcomp
          | some rty =>
              simp [hres, Except.bind, Bind.bind] at hcomp
              by_cases hty : rty = ty
              · subst hty
                simp only [beq_self_eq_true, if_true] at hcomp
                cases hce : compileExpr env e te base tail with
                | error err => simp [throw_eq_error, Except.bind, Bind.bind, hce] at hcomp
                | ok ca =>
                    simp [hce, Except.bind, Bind.bind] at hcomp
                    injection hcomp with hanns
                    subst hanns
                    cases he : evalExpr locals e with
                    | none => simp [evalExpr, he] at heval
                    | some va =>
                        simp only [he, evalExpr] at heval
                        let uAnn : Ann := { instr := .unary op te, pre := te :: tail }
                        let uList : List Ann := [uAnn]
                        have hhat : CodeAt P base (ca ++ uList) := hat
                        have hcaHat : CodeAt P base ca := codeAt_append_left hhat
                        have htailCode : CodeAt P (base + ca.length) uList :=
                          codeAt_append_right hhat
                        have hrunA := ih (env := env) (ty := te) (base := base)
                          (tail := tail) (anns := ca) (stack := stack)
                          (locals := locals) (v := va) hce hcaHat he
                        have hcode : P.code[base + ca.length]? = some (.unary op te) := by
                          simpa [uList, uAnn] using htailCode (i := 0) (a := uAnn) rfl
                        have hstep : stepInstr P (base + ca.length) (.unary op te)
                            (va :: stack) locals globals =
                            some (.running (base + ca.length + 1) (v :: stack) locals globals) := by
                          simp [stepInstr, heval]
                        have hrunB := runOne hcode hstep
                        have hcomb := RunsTo.trans hrunA hrunB
                        have haddr : base + (ca ++ uList).length = base + ca.length + 1 := by
                          simp [uList]; omega
                        simpa [uList, uAnn, haddr] using hcomb
              · have hbeq : (rty == ty) = false := by
                  cases rty <;> cases ty <;> simp_all
                simp [throw_eq_error, Except.bind, Bind.bind, hty] at hcomp
  | binary op a b iha ihb =>
      simp [compileExpr] at hcomp
      cases hia : infer env a with
      | none => simp [throw_eq_error, Except.bind, Bind.bind, hia] at hcomp
      | some ta =>
          simp [hia, Except.bind, Bind.bind] at hcomp
          cases hib : infer env b with
          | none => simp [throw_eq_error, Except.bind, Bind.bind, hib] at hcomp
          | some tb =>
              simp [hib, Except.bind, Bind.bind] at hcomp
              by_cases hteq : ta = tb
              · subst hteq
                simp only [beq_self_eq_true, if_true] at hcomp
                cases hrb : binaryResult op ta with
                | none => simp [throw_eq_error, Except.bind, Bind.bind, hrb] at hcomp
                | some rty =>
                    simp [hrb, Except.bind, Bind.bind] at hcomp
                    by_cases hty : rty = ty
                    · subst hty
                      simp only [beq_self_eq_true, if_true] at hcomp
                      cases hca : compileExpr env a ta base tail with
                      | error err => simp [throw_eq_error, Except.bind, Bind.bind, hca] at hcomp
                      | ok ca =>
                          simp [hca, Except.bind, Bind.bind] at hcomp
                          cases hcb : compileExpr env b ta (base + ca.length) (ta :: tail) with
                          | error err => simp_all [throw_eq_error, Except.bind, Bind.bind]
                          | ok cb =>
                              simp [hcb, Except.bind, Bind.bind] at hcomp
                              injection hcomp with hanns
                              subst hanns
                              cases hea : evalExpr locals a with
                              | none => simp [evalExpr, hea] at heval
                              | some va =>
                                  cases heb : evalExpr locals b with
                                  | none => simp [evalExpr, hea, heb] at heval
                                  | some vb =>
                                      simp only [evalExpr, hea, heb] at heval
                                      let hann : List Ann :=
                                        [{ instr := .binary op ta, pre := ta :: ta :: tail }]
                                      have hhatA : CodeAt P base (ca ++ (cb ++ hann)) := by
                                        intro i a hx
                                        exact hat i a (by simpa [List.append_assoc, hann] using hx)
                                      have hcaHat : CodeAt P base ca :=
                                        codeAt_append_left (a := ca) (b := cb ++ hann) hhatA
                                      have hcaB : CodeAt P (base + ca.length) (cb ++ hann) :=
                                        codeAt_append_right (a := ca) (b := cb ++ hann) hhatA
                                      have hcbHat : CodeAt P (base + ca.length) cb :=
                                        codeAt_append_left (a := cb) (b := hann) hcaB
                                      have hannHat : CodeAt P (base + ca.length + cb.length) hann :=
                                        codeAt_append_right (a := cb) (b := hann) hcaB
                                      have hrunA := iha (env := env) (ty := ta) (base := base)
                                        (tail := tail) (anns := ca) (stack := stack)
                                        (locals := locals) (v := va) hca hcaHat hea
                                      have hrunB := ihb (env := env) (ty := ta)
                                        (base := base + ca.length) (tail := ta :: tail)
                                        (anns := cb) (stack := va :: stack)
                                        (locals := locals) (v := vb) hcb hcbHat heb
                                      have hcode : P.code[base + ca.length + cb.length]? =
                                          some (.binary op ta) := by
                                        have h0 := hannHat (i := 0) (a :=
                                          { instr := .binary op ta, pre := ta :: ta :: tail }) rfl
                                        have haddr : (base + ca.length + cb.length) + 0 =
                                            (base + ca.length) + (cb.length + 0) := by omega
                                        simpa [haddr] using h0
                                      have hstep : stepInstr P (base + ca.length + cb.length)
                                          (.binary op ta) (vb :: va :: stack) locals globals =
                                          some (.running (base + ca.length + cb.length + 1)
                                            (v :: stack) locals globals) := by
                                        simp [stepInstr, heval]
                                      have hrunC := runOne hcode hstep
                                      have hcomb1 := RunsTo.trans hrunA hrunB
                                      have hcomb2 := RunsTo.trans hcomb1 hrunC
                                      have hlen : (ca ++ (cb ++ hann)).length =
                                          ca.length + (cb.length + 1) := by simp [hann]
                                      have haddr : base + (ca ++ (cb ++ hann)).length =
                                          base + ca.length + cb.length + 1 := by rw [hlen]; omega
                                      change RunsTo P (State.running base stack locals globals)
                                        (State.running (base + (ca ++ (cb ++ hann)).length)
                                          (v :: stack) locals globals)
                                      rw [haddr]
                                      exact hcomb2
                    · have hbeq : (rty == ty) = false := by
                        cases rty <;> cases ty <;> simp_all
                      simp [throw_eq_error, Except.bind, Bind.bind, hty] at hcomp
              · have hbeq : (ta == tb) = false := by
                  cases ta <;> cases tb <;> simp_all
                simp [throw_eq_error, Except.bind, Bind.bind, hteq] at hcomp
  | cmp op a b iha ihb =>
      simp [compileExpr] at hcomp
      cases hia : infer env a with
      | none => simp [throw_eq_error, Except.bind, Bind.bind, hia] at hcomp
      | some ta =>
          simp [hia, Except.bind, Bind.bind] at hcomp
          cases hib : infer env b with
          | none => simp [throw_eq_error, Except.bind, Bind.bind, hib] at hcomp
          | some tb =>
              simp [hib, Except.bind, Bind.bind] at hcomp
              by_cases hteq : ta = tb
              · subst hteq
                simp only [beq_self_eq_true, if_true] at hcomp
                cases hrb : cmpResult op ta with
                | none => simp [throw_eq_error, Except.bind, Bind.bind, hrb] at hcomp
                | some rty =>
                    simp [hrb, Except.bind, Bind.bind] at hcomp
                    by_cases hty : rty = ty
                    · subst hty
                      simp only [beq_self_eq_true, if_true] at hcomp
                      cases hca : compileExpr env a ta base tail with
                      | error err => simp [throw_eq_error, Except.bind, Bind.bind, hca] at hcomp
                      | ok ca =>
                          simp [hca, Except.bind, Bind.bind] at hcomp
                          cases hcb : compileExpr env b ta (base + ca.length) (ta :: tail) with
                          | error err => simp_all [throw_eq_error, Except.bind, Bind.bind]
                          | ok cb =>
                              simp [hcb, Except.bind, Bind.bind] at hcomp
                              injection hcomp with hanns
                              subst hanns
                              cases hea : evalExpr locals a with
                              | none => simp [evalExpr, hea] at heval
                              | some va =>
                                  cases heb : evalExpr locals b with
                                  | none => simp [evalExpr, hea, heb] at heval
                                  | some vb =>
                                      simp only [evalExpr, hea, heb] at heval
                                      let hann : List Ann :=
                                        [{ instr := .cmp op ta, pre := ta :: ta :: tail }]
                                      have hhatA : CodeAt P base (ca ++ (cb ++ hann)) := by
                                        intro i a hx
                                        exact hat i a (by simpa [List.append_assoc, hann] using hx)
                                      have hcaHat : CodeAt P base ca :=
                                        codeAt_append_left (a := ca) (b := cb ++ hann) hhatA
                                      have hcaB : CodeAt P (base + ca.length) (cb ++ hann) :=
                                        codeAt_append_right (a := ca) (b := cb ++ hann) hhatA
                                      have hcbHat : CodeAt P (base + ca.length) cb :=
                                        codeAt_append_left (a := cb) (b := hann) hcaB
                                      have hannHat : CodeAt P (base + ca.length + cb.length) hann :=
                                        codeAt_append_right (a := cb) (b := hann) hcaB
                                      have hrunA := iha (env := env) (ty := ta) (base := base)
                                        (tail := tail) (anns := ca) (stack := stack)
                                        (locals := locals) (v := va) hca hcaHat hea
                                      have hrunB := ihb (env := env) (ty := ta)
                                        (base := base + ca.length) (tail := ta :: tail)
                                        (anns := cb) (stack := va :: stack)
                                        (locals := locals) (v := vb) hcb hcbHat heb
                                      have hcode : P.code[base + ca.length + cb.length]? =
                                          some (.cmp op ta) := by
                                        have h0 := hannHat (i := 0) (a :=
                                          { instr := .cmp op ta, pre := ta :: ta :: tail }) rfl
                                        have haddr : (base + ca.length + cb.length) + 0 =
                                            (base + ca.length) + (cb.length + 0) := by omega
                                        simpa [haddr] using h0
                                      have hstep : stepInstr P (base + ca.length + cb.length)
                                          (.cmp op ta) (vb :: va :: stack) locals globals =
                                          some (.running (base + ca.length + cb.length + 1)
                                            (v :: stack) locals globals) := by
                                        simp [stepInstr, heval]
                                      have hrunC := runOne hcode hstep
                                      have hcomb1 := RunsTo.trans hrunA hrunB
                                      have hcomb2 := RunsTo.trans hcomb1 hrunC
                                      have hlen : (ca ++ (cb ++ hann)).length =
                                          ca.length + (cb.length + 1) := by simp [hann]
                                      have haddr : base + (ca ++ (cb ++ hann)).length =
                                          base + ca.length + cb.length + 1 := by rw [hlen]; omega
                                      change RunsTo P (State.running base stack locals globals)
                                        (State.running (base + (ca ++ (cb ++ hann)).length)
                                          (v :: stack) locals globals)
                                      rw [haddr]
                                      exact hcomb2
                    · have hbeq : (rty == ty) = false := by
                        cases rty <;> cases ty <;> simp_all
                      simp [throw_eq_error, Except.bind, Bind.bind, hty] at hcomp
              · have hbeq : (ta == tb) = false := by
                  cases ta <;> cases tb <;> simp_all
                simp [throw_eq_error, Except.bind, Bind.bind, hteq] at hcomp
  | ite c a b ihc iha ihb =>
      simp [compileExpr] at hcomp
      cases hcc : compileExpr env c .bool base tail with
      | error err => simp [throw_eq_error, Except.bind, Bind.bind, hcc] at hcomp
      | ok cc =>
          simp [hcc, Except.bind, Bind.bind] at hcomp
          cases hca : compileExpr env a ty (base + cc.length + 1) tail with
          | error err => simp [throw_eq_error, Except.bind, Bind.bind, hca] at hcomp
          | ok ca =>
              simp [hca, Except.bind, Bind.bind] at hcomp
              cases hcb : compileExpr env b ty
                  (base + cc.length + ca.length + 2) tail with
              | error err => simp [throw_eq_error, Except.bind, Bind.bind, hcb] at hcomp
              | ok cb =>
                  simp_all [hcb, Except.bind, Bind.bind]
                  injection hcomp with hanns
                  subst hanns
                  cases hec : evalExpr locals c with
                  | none => simp [evalExpr, hec] at heval
                  | some vc =>
                      cases vc with
                      | bool bc =>
                          cases bc
                          · -- false branch: execute c, then jz to else branch
                            simp only [evalExpr, hec] at heval
                            let hann : List Ann :=
                              [{ instr := .jz (base + cc.length + ca.length + 2), pre := .bool :: tail }]
                            let hjmpAnn : Ann :=
                              { instr := .jmp (base + cc.length + ca.length + 2 + cb.length),
                                pre := ty :: tail }
                            have hhat : CodeAt P base
                                (cc ++ (hann ++ (ca ++ ([hjmpAnn] ++ cb)))) := by
                              intro i a hx
                              exact hat i a (by simpa [List.append_assoc, hann, hjmpAnn] using hx)
                            have hccHat : CodeAt P base cc :=
                              codeAt_append_left (a := cc)
                                (b := hann ++ (ca ++ ([hjmpAnn] ++ cb))) hhat
                            have hrest1 : CodeAt P (base + cc.length)
                                (hann ++ (ca ++ ([hjmpAnn] ++ cb))) :=
                              codeAt_append_right (a := cc)
                                (b := hann ++ (ca ++ ([hjmpAnn] ++ cb))) hhat
                            have hccHat' : CodeAt P base cc := hccHat
                            have hjzHat : CodeAt P (base + cc.length) hann :=
                              codeAt_append_left (a := hann)
                                (b := ca ++ ([hjmpAnn] ++ cb)) hrest1
                            have hrest2 : CodeAt P (base + cc.length + hann.length)
                                (ca ++ ([hjmpAnn] ++ cb)) :=
                              codeAt_append_right (a := hann)
                                (b := ca ++ ([hjmpAnn] ++ cb)) hrest1
                            have hrest2' : CodeAt P (base + cc.length + 1)
                                (ca ++ ([hjmpAnn] ++ cb)) :=
                              codeAt_base_congr (by simp [hann]) hrest2
                            have hcaHat : CodeAt P (base + cc.length + 1) ca :=
                              codeAt_append_left (a := ca)
                                (b := [hjmpAnn] ++ cb) hrest2'
                            have hrest3 : CodeAt P (base + cc.length + 1 + ca.length)
                                ([hjmpAnn] ++ cb) :=
                              codeAt_append_right (a := ca)
                                (b := [hjmpAnn] ++ cb) hrest2'
                            have hcbHat0 : CodeAt P (base + cc.length + 1 + ca.length + [hjmpAnn].length)
                                cb := codeAt_append_right (a := [hjmpAnn])
                                (b := cb) hrest3
                            have hcbHat : CodeAt P (base + cc.length + ca.length + 2) cb :=
                              codeAt_base_congr (by simp [hjmpAnn] <;> omega) hcbHat0
                            -- run condition
                            have hrunC := ihc (env := env) (ty := .bool) (base := base)
                              (tail := tail) (anns := cc) (stack := stack)
                              (locals := locals) (v := .bool false) hcc hccHat' hec
                            have hjzCode : P.code[base + cc.length]? =
                                some (.jz (base + cc.length + ca.length + 2)) := by
                              have h0 := hjzHat (i := 0) (a :=
                                { instr := .jz (base + cc.length + ca.length + 2),
                                  pre := .bool :: tail }) rfl
                              have haddr : base + cc.length + 0 =
                                  base + (cc.length + 0) := by omega
                              simpa [haddr] using h0
                            have hjzStep : stepInstr P (base + cc.length)
                                (.jz (base + cc.length + ca.length + 2))
                                (.bool false :: stack) locals globals =
                                some (.running (base + cc.length + ca.length + 2)
                                  stack locals globals) := by
                              simp [stepInstr]
                            have hrunJz := runOne hjzCode hjzStep
                            have hrunE := ihb (env := env) (ty := ty)
                              (base := base + cc.length + ca.length + 2)
                              (tail := tail) (anns := cb) (stack := stack)
                              (locals := locals) (v := v) hcb hcbHat heval
                            have hcomb1 := RunsTo.trans hrunC hrunJz
                            have hcomb2 := RunsTo.trans hcomb1 hrunE
                            have haddr : base + (cc ++ (hann ++ (ca ++ ([hjmpAnn] ++ cb)))).length =
                                base + cc.length + ca.length + 2 + cb.length := by
                              simp [hann, hjmpAnn]; omega
                            change RunsTo P (State.running base stack locals globals)
                              (State.running (base + (cc ++ (hann ++ (ca ++ ([hjmpAnn] ++ cb)))).length)
                                (v :: stack) locals globals)
                            rw [haddr]
                            exact hcomb2
                          · -- true branch: execute c, then jz fallthrough, then a, then jmp
                            simp only [evalExpr, hec] at heval
                            let hann : List Ann :=
                              [{ instr := .jz (base + cc.length + ca.length + 2), pre := .bool :: tail }]
                            let hjmpAnn : Ann :=
                              { instr := .jmp (base + cc.length + ca.length + 2 + cb.length),
                                pre := ty :: tail }
                            have hhat : CodeAt P base
                                (cc ++ (hann ++ (ca ++ ([hjmpAnn] ++ cb)))) := by
                              intro i a hx
                              exact hat i a (by simpa [List.append_assoc, hann, hjmpAnn] using hx)
                            have hccHat : CodeAt P base cc :=
                              codeAt_append_left (a := cc)
                                (b := hann ++ (ca ++ ([hjmpAnn] ++ cb))) hhat
                            have hrest1 : CodeAt P (base + cc.length)
                                (hann ++ (ca ++ ([hjmpAnn] ++ cb))) :=
                              codeAt_append_right (a := cc)
                                (b := hann ++ (ca ++ ([hjmpAnn] ++ cb))) hhat
                            have hccHat' : CodeAt P base cc := hccHat
                            have hjzHat : CodeAt P (base + cc.length) hann :=
                              codeAt_append_left (a := hann)
                                (b := ca ++ ([hjmpAnn] ++ cb)) hrest1
                            have hrest2 : CodeAt P (base + cc.length + hann.length)
                                (ca ++ ([hjmpAnn] ++ cb)) :=
                              codeAt_append_right (a := hann)
                                (b := ca ++ ([hjmpAnn] ++ cb)) hrest1
                            have hrest2' : CodeAt P (base + cc.length + 1)
                                (ca ++ ([hjmpAnn] ++ cb)) :=
                              codeAt_base_congr (by simp [hann]) hrest2
                            have hcaHat : CodeAt P (base + cc.length + 1) ca :=
                              codeAt_append_left (a := ca)
                                (b := [hjmpAnn] ++ cb) hrest2'
                            have hrest3 : CodeAt P (base + cc.length + 1 + ca.length)
                                ([hjmpAnn] ++ cb) :=
                              codeAt_append_right (a := ca)
                                (b := [hjmpAnn] ++ cb) hrest2'
                            have hjmpHat0 : CodeAt P (base + cc.length + 1 + ca.length)
                                [hjmpAnn] := codeAt_append_left (a := [hjmpAnn])
                                (b := cb) hrest3
                            have hjmpHat : CodeAt P (base + cc.length + 1 + ca.length)
                                [hjmpAnn] := hjmpHat0
                            have hrunC := ihc (env := env) (ty := .bool) (base := base)
                              (tail := tail) (anns := cc) (stack := stack)
                              (locals := locals) (v := .bool true) hcc hccHat' hec
                            have hjzCode : P.code[base + cc.length]? =
                                some (.jz (base + cc.length + ca.length + 2)) := by
                              have h0 := hjzHat (i := 0) (a :=
                                { instr := .jz (base + cc.length + ca.length + 2),
                                  pre := .bool :: tail }) rfl
                              have haddr : base + cc.length + 0 =
                                  base + (cc.length + 0) := by omega
                              simpa [haddr] using h0
                            have hjzStep : stepInstr P (base + cc.length)
                                (.jz (base + cc.length + ca.length + 2))
                                (.bool true :: stack) locals globals =
                                some (.running (base + cc.length + 1)
                                  stack locals globals) := by
                              simp [stepInstr]
                            have hrunJz := runOne hjzCode hjzStep
                            have hrunA := iha (env := env) (ty := ty)
                              (base := base + cc.length + 1)
                              (tail := tail) (anns := ca) (stack := stack)
                              (locals := locals) (v := v) hca hcaHat heval
                            have hjmpCode : P.code[base + cc.length + 1 + ca.length]? =
                                some (.jmp (base + cc.length + ca.length + 2 + cb.length)) := by
                              have h0 := hjmpHat (i := 0) (a :=
                                { instr := .jmp (base + cc.length + ca.length + 2 + cb.length),
                                  pre := ty :: tail }) rfl
                              have haddr : base + cc.length + 1 + ca.length + 0 =
                                  (base + cc.length + 1) + (ca.length + 0) := by omega
                              simpa [haddr] using h0
                            have hjmpStep : stepInstr P (base + cc.length + 1 + ca.length)
                                (.jmp (base + cc.length + ca.length + 2 + cb.length))
                                (v :: stack) locals globals =
                                some (.running (base + cc.length + ca.length + 2 + cb.length)
                                  (v :: stack) locals globals) := by
                              simp [stepInstr]
                            have hrunJmp := runOne hjmpCode hjmpStep
                            have hcomb1 := RunsTo.trans hrunC hrunJz
                            have hcomb2 := RunsTo.trans hcomb1 hrunA
                            have hcomb3 := RunsTo.trans hcomb2 hrunJmp
                            have haddr : base + (cc ++ (hann ++ (ca ++ ([hjmpAnn] ++ cb)))).length =
                                base + cc.length + ca.length + 2 + cb.length := by
                              simp [hann, hjmpAnn]; omega
                            change RunsTo P (State.running base stack locals globals)
                              (State.running (base + (cc ++ (hann ++ (ca ++ ([hjmpAnn] ++ cb)))).length)
                                (v :: stack) locals globals)
                            rw [haddr]
                            exact hcomb3
                      | i32 | i64 | u32 | u64 =>
                          simp [evalExpr, hec] at heval

private theorem blockReturns_false_of_evalBlock_falls :
    (body : List Stmt) → ∀ {locals : List Val} {l : List Val},
      evalBlock locals body = some (.falls l) → blockReturns body = false
  | [], _, _, _ => by simp [blockReturns]
  | [Stmt.ret e], locals, l, hout => by
      simp only [evalBlock] at hout
      cases he : evalExpr locals e with
      | none => simp [he] at hout
      | some v => simp [he] at hout
  | Stmt.set idx e :: rest, locals, l, hout => by
      simp only [evalBlock] at hout
      cases he : evalExpr locals e with
      | none => simp [he] at hout
      | some v =>
          cases hs : setAt locals idx v with
          | none => simp [he, hs] at hout
          | some locals' =>
              simp only [he, hs] at hout
              have hrest := blockReturns_false_of_evalBlock_falls rest hout
              simpa [blockReturns] using hrest
  | Stmt.ite c t e :: rest, locals, l, hout => by
      simp only [evalBlock] at hout
      cases hc : evalExpr locals c with
      | none => simp [hc] at hout
      | some vc =>
          cases vc with
          | i32 | i64 | u32 | u64 => simp [hc] at hout
          | bool bc =>
              cases bc
              · simp only [hc] at hout
                cases ho : evalBlock locals e with
                | none => simp [ho] at hout
                | some oe =>
                    cases oe with
                    | returns v => simp [ho] at hout
                    | falls le =>
                        simp only [ho] at hout
                        have hR := blockReturns_false_of_evalBlock_falls rest hout
                        have hE := blockReturns_false_of_evalBlock_falls e ho
                        simp [blockReturns, hE, hR]
              · simp only [hc] at hout
                cases ho : evalBlock locals t with
                | none => simp [ho] at hout
                | some ot =>
                    cases ot with
                    | returns v => simp [ho] at hout
                    | falls lt =>
                        simp only [ho] at hout
                        have hR := blockReturns_false_of_evalBlock_falls rest hout
                        have hT := blockReturns_false_of_evalBlock_falls t ho
                        simp [blockReturns, hT, hR]
  | Stmt.ret e :: _ :: _, locals, l, hout => by
      simp only [evalBlock] at hout
      cases he : evalExpr locals e with
      | none => simp [he] at hout
      | some v => simp [he] at hout
termination_by body => sizeOf body

theorem compileBlock_runs (env : List Ty) (retTy : Ty) :
    (P : Program) → (base : Nat) → (body : List Stmt) → (anns : List Ann) →
    (locals globals : List Val) → (out : BlockOut) →
    compileBlock env retTy base body = .ok anns →
    CodeAt P base anns →
    evalBlock locals body = some out →
    match out with
    | .returns v => RunsTo P (.running base [] locals globals) (.returned v)
    | .falls l => RunsTo P (.running base [] locals globals)
        (.running (base + anns.length) [] l globals)
  | P, base, [], anns, locals, globals, out, hcomp, hat, hout => by
      simp [compileBlock] at hcomp
      injection hcomp with hanns
      subst hanns
      simp [evalBlock] at hout
      cases hout
      simpa using RunsTo.refl (P := P) (State.running base [] locals globals)
  | P, base, [Stmt.ret e], anns, locals, globals, out, hcomp, hat, hout => by
      simp [compileBlock] at hcomp
      cases hce : compileExpr env e retTy base [] with
      | error err => simp [throw_eq_error, Except.bind, Bind.bind, hce] at hcomp
      | ok cs =>
          simp [hce, Except.bind, Bind.bind] at hcomp
          injection hcomp with hanns
          let retAnn : Ann := { instr := .ret, pre := [retTy] }
          let retList : List Ann := [retAnn]
          have hhat : CodeAt P base (cs ++ retList) := by
            intro i a hx
            exact hat i a (by simpa [← hanns, retList, retAnn, List.append_assoc] using hx)
          have hcsHat : CodeAt P base cs := codeAt_append_left (a := cs) (b := retList) hhat
          have hretHat : CodeAt P (base + cs.length) retList :=
            codeAt_append_right (a := cs) (b := retList) hhat
          simp [evalBlock] at hout
          cases he : evalExpr locals e with
          | none => simp [he] at hout
          | some v =>
              simp only [he] at hout
              injection hout with houtv
              subst out
              have hrunE := compileExpr_runs (env := env) (e := e) (ty := retTy)
                (base := base) (tail := []) (anns := cs) (P := P)
                (stack := []) (locals := locals) (globals := globals) (v := v)
                hce hcsHat he
              have hcodeRet : P.code[base + cs.length]? = some .ret := by
                simpa [retList, retAnn] using hretHat (i := 0) (a := retAnn) rfl
              have hstepRet : stepInstr P (base + cs.length) .ret [v] locals globals =
                  some (.returned v) := by simp [stepInstr]
              have hrunRet := runOne hcodeRet hstepRet
              have hcomb := RunsTo.trans hrunE hrunRet
              have hlen : (cs ++ retList).length = cs.length + 1 := by simp [retList]
              have haddr : base + anns.length = base + cs.length + 1 := by
                rw [← hanns, hlen]
                omega
              rw [haddr]
              exact hcomb
  | P, base, Stmt.set idx e :: rest, anns, locals, globals, out, hcomp, hat, hout => by
      simp [compileBlock] at hcomp
      cases hv : env[idx]? with
      | none => simp [throw_eq_error, Except.bind, Bind.bind, hv] at hcomp
      | some ty =>
          simp only [hv] at hcomp
          cases hi : infer env e with
          | none => simp [throw_eq_error, Except.bind, Bind.bind, hv, hi] at hcomp
          | some ety =>
              simp only [hv, hi] at hcomp
              by_cases hty : ety = ty
              · subst ety
                simp only [beq_self_eq_true, if_true] at hcomp
                cases hce : compileExpr env e ty base [] with
                | error err => simp [throw_eq_error, Except.bind, Bind.bind, hce] at hcomp
                | ok cs =>
                    simp [hce, Except.bind, Bind.bind] at hcomp
                    cases hcr : compileBlock env retTy (base + cs.length + 1) rest with
                    | error err => simp [throw_eq_error, Except.bind, Bind.bind, hcr] at hcomp
                    | ok restC =>
                        simp [hcr, Except.bind, Bind.bind] at hcomp
                        injection hcomp with hanns
                        let storeAnn : Ann := { instr := .storeLocal idx ty, pre := [ty] }
                        let storeList : List Ann := [storeAnn]
                        have hhat : CodeAt P base (cs ++ (storeList ++ restC)) := by
                          intro i a hx
                          exact hat i a (by simpa [← hanns, storeList, storeAnn, List.append_assoc] using hx)
                        have hcsHat : CodeAt P base cs :=
                          codeAt_append_left (a := cs) (b := storeList ++ restC) hhat
                        have hrest0 : CodeAt P (base + cs.length) (storeList ++ restC) :=
                          codeAt_append_right (a := cs) (b := storeList ++ restC) hhat
                        have hstoreHat : CodeAt P (base + cs.length) storeList :=
                          codeAt_append_left (a := storeList) (b := restC) hrest0
                        have hrestHat0 : CodeAt P (base + cs.length + storeList.length) restC :=
                          codeAt_append_right (a := storeList) (b := restC) hrest0
                        have hrestHat : CodeAt P (base + cs.length + 1) restC := by
                          have hb : base + cs.length + storeList.length = base + cs.length + 1 := by
                            simp [storeList]
                          rw [hb] at hrestHat0
                          exact hrestHat0
                        simp [evalBlock] at hout
                        cases he : evalExpr locals e with
                        | none => simp [he] at hout
                        | some v =>
                            simp only [he] at hout
                            cases hs : setAt locals idx v with
                            | none => simp [hs] at hout
                            | some locals' =>
                                simp only [hs] at hout
                                have hrunE := compileExpr_runs (env := env) (e := e) (ty := ty)
                                  (base := base) (tail := []) (anns := cs) (P := P)
                                  (stack := []) (locals := locals) (globals := globals) (v := v)
                                  hce hcsHat he
                                have hcodeStore : P.code[base + cs.length]? =
                                    some (.storeLocal idx ty) := by
                                  simpa [storeList, storeAnn] using
                                    hstoreHat (i := 0) (a := storeAnn) rfl
                                have hstepStore : stepInstr P (base + cs.length)
                                    (.storeLocal idx ty) [v] locals globals =
                                    some (.running (base + cs.length + 1) [] locals' globals) := by
                                  simp [stepInstr, hs]
                                have hrunStore := runOne hcodeStore hstepStore
                                have hcomb1 := RunsTo.trans hrunE hrunStore
                                cases out with
                                | returns rv =>
                                    have hrunRest : RunsTo P
                                        (.running (base + cs.length + 1) [] locals' globals)
                                        (.returned rv) :=
                                      compileBlock_runs env retTy P
                                        (base + cs.length + 1) rest restC locals' globals
                                        (.returns rv) hcr hrestHat hout
                                    have hcomb2 := RunsTo.trans hcomb1 hrunRest
                                    have hlen : (cs ++ (storeList ++ restC)).length =
                                        cs.length + 1 + restC.length := by
                                      simp [storeList] <;> omega
                                    have haddr : base + anns.length =
                                        base + cs.length + 1 + restC.length := by
                                      simp only [← hanns, List.length_append, List.length_cons, List.length_nil, storeList] <;> omega
                                    rw [haddr]
                                    exact hcomb2
                                | falls l =>
                                    have hrunRest : RunsTo P
                                        (.running (base + cs.length + 1) [] locals' globals)
                                        (.running (base + cs.length + 1 +
                                          restC.length) [] l globals) :=
                                      compileBlock_runs env retTy P
                                        (base + cs.length + 1) rest restC locals' globals
                                        (.falls l) hcr hrestHat hout
                                    have hcomb2 := RunsTo.trans hcomb1 hrunRest
                                    have hlen : (cs ++ (storeList ++ restC)).length =
                                        cs.length + 1 + restC.length := by
                                      simp [storeList] <;> omega
                                    have haddr : base + anns.length =
                                        base + cs.length + 1 + restC.length := by
                                      simp only [← hanns, List.length_append, List.length_cons, List.length_nil, storeList] <;> omega
                                    rw [haddr]
                                    exact hcomb2
              · have hbeq : (ety == ty) = false := by
                  cases ety <;> cases ty <;> simp_all
                simp [throw_eq_error, Except.bind, Bind.bind, hbeq, hty] at hcomp
  | P, base, Stmt.ite c t e :: rest, anns, locals, globals, out, hcomp, hat, hout => by
      simp [compileBlock] at hcomp
      cases hcc : compileExpr env c .bool base [] with
      | error err => simp [throw_eq_error, Except.bind, Bind.bind, hcc] at hcomp
      | ok cc =>
          simp [hcc, Except.bind, Bind.bind] at hcomp
          cases hthen : compileBlock env retTy (base + cc.length + 1) t with
          | error err => simp [throw_eq_error, Except.bind, Bind.bind, hthen] at hcomp
          | ok thenAnns =>
              simp [hthen, Except.bind, Bind.bind] at hcomp
              let elseBase : Nat := base + cc.length + 1 + thenAnns.length +
                (if blockReturns t = false then 1 else 0)
              cases helse : compileBlock env retTy elseBase e with
              | error err => simp [throw_eq_error, Except.bind, Bind.bind, helse] at hcomp
              | ok elseAnns =>
                  simp [helse, Except.bind, Bind.bind] at hcomp
                  let restBase : Nat := elseBase + elseAnns.length +
                    (if blockReturns e = false then 1 else 0)
                  cases hrest : compileBlock env retTy restBase rest with
                  | error err => simp [throw_eq_error, Except.bind, Bind.bind, hrest] at hcomp
                  | ok restAnns =>
                      simp [hrest, Except.bind, Bind.bind] at hcomp
                      injection hcomp with hanns
                      let jzAnn : Ann := { instr := .jz elseBase, pre := [.bool] }
                      let jzList : List Ann := [jzAnn]
                      let thenJmpList : List Ann :=
                        if blockReturns t = false then
                          [{ instr := .jmp restBase, pre := [] }]
                        else []
                      let elseJmpList : List Ann :=
                        if blockReturns e = false then
                          [{ instr := .jmp restBase, pre := [] }]
                        else []
                      have hhat : CodeAt P base
                          (cc ++ (jzList ++ (thenAnns ++
                            (thenJmpList ++ (elseAnns ++ (elseJmpList ++ restAnns)))))) := by
                        intro i a hx
                        exact hat i a (by
                          simpa [← hanns, jzList, jzAnn, thenJmpList, elseJmpList,
                            List.append_assoc] using hx)
                      have hccHat : CodeAt P base cc :=
                        codeAt_append_left (a := cc)
                          (b := jzList ++ (thenAnns ++ (thenJmpList ++
                            (elseAnns ++ (elseJmpList ++ restAnns))))) hhat
                      have hrest0 : CodeAt P (base + cc.length)
                          (jzList ++ (thenAnns ++ (thenJmpList ++
                            (elseAnns ++ (elseJmpList ++ restAnns))))) :=
                        codeAt_append_right (a := cc)
                          (b := jzList ++ (thenAnns ++ (thenJmpList ++
                            (elseAnns ++ (elseJmpList ++ restAnns))))) hhat
                      have hjzHat : CodeAt P (base + cc.length) jzList :=
                        codeAt_append_left (a := jzList)
                          (b := thenAnns ++ (thenJmpList ++
                            (elseAnns ++ (elseJmpList ++ restAnns)))) hrest0
                      have hrest1_0 : CodeAt P (base + cc.length + jzList.length)
                          (thenAnns ++ (thenJmpList ++
                            (elseAnns ++ (elseJmpList ++ restAnns)))) :=
                        codeAt_append_right (a := jzList)
                          (b := thenAnns ++ (thenJmpList ++
                            (elseAnns ++ (elseJmpList ++ restAnns)))) hrest0
                      have hrest1 : CodeAt P (base + cc.length + 1)
                          (thenAnns ++ (thenJmpList ++
                            (elseAnns ++ (elseJmpList ++ restAnns)))) := by
                        have hb : base + cc.length + jzList.length =
                            base + cc.length + 1 := by simp [jzList]
                        exact codeAt_base_congr hb hrest1_0
                      have hthenHat : CodeAt P (base + cc.length + 1) thenAnns :=
                        codeAt_append_left (a := thenAnns)
                          (b := thenJmpList ++ (elseAnns ++
                            (elseJmpList ++ restAnns))) hrest1
                      have hrestThen0 : CodeAt P (base + cc.length + 1 + thenAnns.length)
                          (thenJmpList ++ (elseAnns ++ (elseJmpList ++ restAnns))) :=
                        codeAt_append_right (a := thenAnns)
                          (b := thenJmpList ++ (elseAnns ++
                            (elseJmpList ++ restAnns))) hrest1
                      have hthenJmpHat : CodeAt P (base + cc.length + 1 + thenAnns.length)
                          thenJmpList :=
                        codeAt_append_left (a := thenJmpList)
                          (b := elseAnns ++ (elseJmpList ++ restAnns)) hrestThen0
                      have hrestAfterThen0 : CodeAt P
                          (base + cc.length + 1 + thenAnns.length + thenJmpList.length)
                          (elseAnns ++ (elseJmpList ++ restAnns)) :=
                        codeAt_append_right (a := thenJmpList)
                          (b := elseAnns ++ (elseJmpList ++ restAnns)) hrestThen0
                      have hlenThen : thenJmpList.length =
                          (if blockReturns t = false then 1 else 0) := by
                        by_cases h : blockReturns t = false <;> simp [thenJmpList, h]
                      have hrestElse : CodeAt P elseBase
                          (elseAnns ++ (elseJmpList ++ restAnns)) := by
                        have hb : base + cc.length + 1 + thenAnns.length +
                            thenJmpList.length = elseBase := by
                          rw [hlenThen]
                        exact codeAt_base_congr hb hrestAfterThen0
                      have helseHat : CodeAt P elseBase elseAnns :=
                        codeAt_append_left (a := elseAnns)
                          (b := elseJmpList ++ restAnns) hrestElse
                      have hrestElse0 : CodeAt P (elseBase + elseAnns.length)
                          (elseJmpList ++ restAnns) :=
                        codeAt_append_right (a := elseAnns)
                          (b := elseJmpList ++ restAnns) hrestElse
                      have helseJmpHat : CodeAt P (elseBase + elseAnns.length)
                          elseJmpList :=
                        codeAt_append_left (a := elseJmpList) (b := restAnns) hrestElse0
                      have hrestFinal0 : CodeAt P
                          (elseBase + elseAnns.length + elseJmpList.length) restAnns :=
                        codeAt_append_right (a := elseJmpList) (b := restAnns) hrestElse0
                      have hlenElse : elseJmpList.length =
                          (if blockReturns e = false then 1 else 0) := by
                        by_cases h : blockReturns e = false <;> simp [elseJmpList, h]
                      have hrestHat : CodeAt P restBase restAnns := by
                        have hb : elseBase + elseAnns.length +
                            elseJmpList.length = restBase := by
                          rw [hlenElse]
                        exact codeAt_base_congr hb hrestFinal0
                      simp [evalBlock] at hout
                      cases hec : evalExpr locals c with
                      | none => simp [hec] at hout
                      | some vc =>
                          cases vc with
                          | i32 | i64 | u32 | u64 => simp [hec] at hout
                          | bool bc =>
                              cases bc
                              · -- false branch
                                simp only [hec] at hout
                                have hrunC := compileExpr_runs (env := env) (e := c) (ty := .bool)
                                  (base := base) (tail := []) (anns := cc) (P := P)
                                  (stack := []) (locals := locals) (globals := globals)
                                  (v := .bool false) hcc hccHat hec
                                have hjzCode : P.code[base + cc.length]? =
                                    some (.jz elseBase) := by
                                  have h0 := hjzHat 0 jzAnn (by simp [jzList])
                                  simpa [jzList, jzAnn] using h0
                                have hjzStep : stepInstr P (base + cc.length)
                                    (.jz elseBase) (.bool false :: []) locals globals =
                                    some (.running elseBase [] locals globals) := by
                                  simp [stepInstr]
                                have hrunJz := runOne hjzCode hjzStep
                                cases houtE : evalBlock locals e with
                                | none => simp [houtE] at hout
                                | some outE =>
                                    simp only [houtE] at hout
                                    cases outE with
                                    | returns rv =>
                                        simp only at hout
                                        cases hout
                                        have hrunE : RunsTo P
                                            (.running elseBase [] locals globals)
                                            (.returned rv) :=
                                          compileBlock_runs env retTy P elseBase e elseAnns
                                            locals globals (.returns rv) helse helseHat houtE
                                        have hcomb1 := RunsTo.trans hrunC hrunJz
                                        exact RunsTo.trans hcomb1 hrunE
                                    | falls localsE =>
                                        simp only [houtE] at hout
                                        have hrunE : RunsTo P
                                            (.running elseBase [] locals globals)
                                            (.running (elseBase + elseAnns.length)
                                              [] localsE globals) :=
                                          compileBlock_runs env retTy P elseBase e elseAnns
                                            locals globals (.falls localsE) helse helseHat houtE
                                        have hnoRet : blockReturns e = false :=
                                          blockReturns_false_of_evalBlock_falls e houtE
                                        have hjmpListEq : elseJmpList =
                                            [{ instr := .jmp restBase, pre := [] }] := by
                                          simp [elseJmpList, hnoRet]
                                        let jmpAnn : Ann :=
                                          { instr := .jmp restBase, pre := [] }
                                        have hjmpHat : CodeAt P (elseBase + elseAnns.length)
                                            [jmpAnn] := by
                                          have h := helseJmpHat
                                          rw [hjmpListEq] at h
                                          exact h
                                        have hjmpCode : P.code[elseBase + elseAnns.length]? =
                                            some (.jmp restBase) := by
                                          have h0 := hjmpHat 0 jmpAnn (by simp)
                                          simpa [jmpAnn] using h0
                                        have hjmpStep : stepInstr P
                                            (elseBase + elseAnns.length) (.jmp restBase)
                                            [] localsE globals =
                                            some (.running restBase [] localsE globals) := by
                                          simp [stepInstr]
                                        have hrunJmp := runOne hjmpCode hjmpStep
                                        have hcomb1 := RunsTo.trans hrunC hrunJz
                                        have hcomb2 := RunsTo.trans hcomb1 hrunE
                                        have hcomb3 := RunsTo.trans hcomb2 hrunJmp
                                        cases out with
                                        | returns rv =>
                                            have hrunRest : RunsTo P
                                                (.running restBase [] localsE globals)
                                                (.returned rv) :=
                                              compileBlock_runs env retTy P restBase rest
                                                restAnns localsE globals (.returns rv)
                                                hrest hrestHat hout
                                            exact RunsTo.trans hcomb3 hrunRest
                                        | falls l =>
                                            have hrunRest : RunsTo P
                                                (.running restBase [] localsE globals)
                                                (.running (restBase + restAnns.length)
                                                  [] l globals) :=
                                              compileBlock_runs env retTy P restBase rest
                                                restAnns localsE globals (.falls l)
                                                hrest hrestHat hout
                                            have hcomb4 := RunsTo.trans hcomb3 hrunRest
                                            have hfinal : restBase + restAnns.length =
                                                base + anns.length := by
                                              rw [← hanns]
                                              simp only [restBase, elseBase, jzList,
                                                thenJmpList, elseJmpList, hnoRet,
                                                List.length_append, List.length_cons,
                                                List.length_nil, List.append_assoc]
                                              by_cases ht : blockReturns t = false <;>
                                                simp [ht] <;> omega
                                            rw [← hfinal]
                                            exact hcomb4
                              · -- true branch
                                simp only [hec] at hout
                                have hrunC := compileExpr_runs (env := env) (e := c) (ty := .bool)
                                  (base := base) (tail := []) (anns := cc) (P := P)
                                  (stack := []) (locals := locals) (globals := globals)
                                  (v := .bool true) hcc hccHat hec
                                have hjzCode : P.code[base + cc.length]? =
                                    some (.jz elseBase) := by
                                  have h0 := hjzHat 0 jzAnn (by simp [jzList])
                                  simpa [jzList, jzAnn] using h0
                                have hjzStep : stepInstr P (base + cc.length)
                                    (.jz elseBase) (.bool true :: []) locals globals =
                                    some (.running (base + cc.length + 1)
                                      [] locals globals) := by
                                  simp [stepInstr]
                                have hrunJz := runOne hjzCode hjzStep
                                cases houtT : evalBlock locals t with
                                | none => simp [houtT] at hout
                                | some outT =>
                                    simp only [houtT] at hout
                                    cases outT with
                                    | returns rv =>
                                        simp only at hout
                                        cases hout
                                        have hrunT : RunsTo P
                                            (.running (base + cc.length + 1) []
                                              locals globals)
                                            (.returned rv) :=
                                          compileBlock_runs env retTy P
                                            (base + cc.length + 1) t thenAnns
                                            locals globals (.returns rv)
                                            hthen hthenHat houtT
                                        have hcomb1 := RunsTo.trans hrunC hrunJz
                                        exact RunsTo.trans hcomb1 hrunT
                                    | falls localsT =>
                                        simp only [houtT] at hout
                                        have hrunT : RunsTo P
                                            (.running (base + cc.length + 1) []
                                              locals globals)
                                            (.running (base + cc.length + 1 +
                                              thenAnns.length) [] localsT globals) :=
                                          compileBlock_runs env retTy P
                                            (base + cc.length + 1) t thenAnns
                                            locals globals (.falls localsT)
                                            hthen hthenHat houtT
                                        have hnoRet : blockReturns t = false :=
                                          blockReturns_false_of_evalBlock_falls t houtT
                                        have hjmpListEq : thenJmpList =
                                            [{ instr := .jmp restBase, pre := [] }] := by
                                          simp [thenJmpList, hnoRet]
                                        let jmpAnn : Ann :=
                                          { instr := .jmp restBase, pre := [] }
                                        have hjmpHat : CodeAt P
                                            (base + cc.length + 1 + thenAnns.length)
                                            [jmpAnn] := by
                                          have h := hthenJmpHat
                                          rw [hjmpListEq] at h
                                          exact h
                                        have hjmpCode : P.code[base + cc.length + 1 +
                                            thenAnns.length]? = some (.jmp restBase) := by
                                          have h0 := hjmpHat 0 jmpAnn (by simp)
                                          simpa [jmpAnn] using h0
                                        have hjmpStep : stepInstr P
                                            (base + cc.length + 1 + thenAnns.length)
                                            (.jmp restBase) [] localsT globals =
                                            some (.running restBase [] localsT globals) := by
                                          simp [stepInstr]
                                        have hrunJmp := runOne hjmpCode hjmpStep
                                        have hcomb1 := RunsTo.trans hrunC hrunJz
                                        have hcomb2 := RunsTo.trans hcomb1 hrunT
                                        have hcomb3 := RunsTo.trans hcomb2 hrunJmp
                                        cases out with
                                        | returns rv =>
                                            have hrunRest : RunsTo P
                                                (.running restBase [] localsT globals)
                                                (.returned rv) :=
                                              compileBlock_runs env retTy P restBase rest
                                                restAnns localsT globals (.returns rv)
                                                hrest hrestHat hout
                                            exact RunsTo.trans hcomb3 hrunRest
                                        | falls l =>
                                            have hrunRest : RunsTo P
                                                (.running restBase [] localsT globals)
                                                (.running (restBase + restAnns.length)
                                                  [] l globals) :=
                                              compileBlock_runs env retTy P restBase rest
                                                restAnns localsT globals (.falls l)
                                                hrest hrestHat hout
                                            have hcomb4 := RunsTo.trans hcomb3 hrunRest
                                            have hfinal : restBase + restAnns.length =
                                                base + anns.length := by
                                              rw [← hanns]
                                              simp only [restBase, elseBase, jzList,
                                                thenJmpList, elseJmpList, hnoRet,
                                                List.length_append, List.length_cons,
                                                List.length_nil, List.append_assoc]
                                              by_cases he : blockReturns e = false <;>
                                                simp [he] <;> omega
                                            rw [← hfinal]
                                            exact hcomb4
  | P, base, Stmt.ret _ :: _ :: _, anns, locals, globals, out, hcomp, hat, hout => by
      simp [compileBlock] at hcomp

private theorem codeAt_anns_array {P : Program} {anns : List Ann}
    (hcode : P.code = (List.map (fun (a : Ann) => a.instr) anns).toArray) :
    CodeAt P 0 anns := by
  intro i a hi
  have hmap : (List.map (fun (x : Ann) => x.instr) anns)[i]? = some a.instr := by
    rw [List.getElem?_map, hi]
    rfl
  have harr : ((List.map (fun (x : Ann) => x.instr) anns).toArray)[i]? =
      some a.instr := by
    rw [Array.getElem?_eq_data_get?, Array.data_toArray, List.get?_eq_getElem?]
    exact hmap
  simpa [hcode] using harr

theorem checkFunction_value_preservation {f : Fn} {p : Program}
    (h : checkFunction f = .ok p) {locals : List Val}
    (hl : TypedVals locals f.locals) :
    ∃ v, evalBlock locals f.body = some (.returns v) ∧ valTy v = f.retTy ∧
      RunsTo p (.running 0 [] locals []) (.returned v) := by
  unfold checkFunction at h
  cases hck : checkBlock f.locals f.retTy f.body with
  | false => rw [hck] at h; simp at h
  | true =>
      rw [hck] at h
      cases hret : blockReturns f.body with
      | false => simp [hret] at h
      | true =>
          simp [hret] at h
          unfold compileRaw at h
          cases hb : compileBlock f.locals f.retTy 0 f.body with
          | error err => simp [throw_eq_error, Except.bind, Bind.bind, hb] at h
          | ok anns =>
              simp [hb, Except.bind, Bind.bind, Except.pure, pure] at h
              cases hvalid : Lore.Validate.checkRaw
                  ( { code := (List.map (fun (a : Ann) => a.instr) anns).toArray
                      stackTypes := ((List.map (fun (a : Ann) => a.pre) anns) ++ [[]]).toArray
                      localTys := f.locals
                      globalTys := []
                      retTy := f.retTy } : Lore.Validate.Raw) with
              | false =>
                  simp [throw_eq_error, Except.bind, Bind.bind, Except.pure, hvalid] at h
              | true =>
                  simp [hvalid, Except.bind, Bind.bind, Except.pure, pure] at h
                  -- extract source return value
                  have hty : BlockHasTy f.locals f.retTy f.body :=
                    checkBlock_sound f.locals f.retTy f.body hck
                  obtain ⟨v, hout, hvty⟩ := evalBlock_returns hty hl hret
                  refine ⟨v, hout, hvty, ?_⟩
                  -- code layout
                  have hcode : (Lore.Validate.Raw.toProgram
                      { code := (List.map (fun (a : Ann) => a.instr) anns).toArray
                        stackTypes := ((List.map (fun (a : Ann) => a.pre) anns) ++ [[]]).toArray
                        localTys := f.locals
                        globalTys := []
                        retTy := f.retTy }).code =
                      (List.map (fun (a : Ann) => a.instr) anns).toArray := rfl
                  have hat : CodeAt (Lore.Validate.Raw.toProgram
                      { code := (List.map (fun (a : Ann) => a.instr) anns).toArray
                        stackTypes := ((List.map (fun (a : Ann) => a.pre) anns) ++ [[]]).toArray
                        localTys := f.locals
                        globalTys := []
                        retTy := f.retTy }) 0 anns :=
                    codeAt_anns_array hcode
                  have hrun := compileBlock_runs f.locals f.retTy
                    (Lore.Validate.Raw.toProgram
                      { code := (List.map (fun (a : Ann) => a.instr) anns).toArray
                        stackTypes := ((List.map (fun (a : Ann) => a.pre) anns) ++ [[]]).toArray
                        localTys := f.locals
                        globalTys := []
                        retTy := f.retTy })
                    0 f.body anns locals [] (.returns v) hb hat hout
                  rw [← h]
                  exact hrun

theorem compileBlock_runs_accepted {env : List Ty} {retTy : Ty} {P : Program}
    {base : Nat} {body : List Stmt} {anns : List Ann}
    {locals globals : List Val} {out : BlockOut}
    (hcomp : compileBlock env retTy base body = .ok anns)
    (hat : CodeAt P base anns)
    (hout : evalBlock locals body = some out) :
    match out with
    | .returns v => RunsTo P (.running base [] locals globals) (.returned v)
    | .falls l => RunsTo P (.running base [] locals globals)
        (.running (base + anns.length) [] l globals) := by
  cases out with
  | returns v =>
      exact compileBlock_runs env retTy P base body anns locals globals
        (.returns v) hcomp hat hout
  | falls l =>
      exact compileBlock_runs env retTy P base body anns locals globals
        (.falls l) hcomp hat hout

/-! ## Executable checks -/

private def sampleAdd : Fn :=
  { locals := [.i32], retTy := .i32,
    body := [.ret (.binary .add (.var 0) (.litI32 (BitVec.ofInt 32 2)))] }

private def sampleIte : Fn :=
  { locals := [.bool, .i32], retTy := .i32,
    body := [.ret (.ite (.var 0) (.var 1) (.litI32 (BitVec.ofInt 32 7)))] }

private def sampleEarlyReturn : Fn :=
  { locals := [.bool, .i64], retTy := .i64,
    body :=
      [ .set 1 (.litI64 (BitVec.ofInt 64 40))
      , .ite (.var 0)
          [.set 1 (.binary .add (.var 1) (.litI64 (BitVec.ofInt 64 2)))]
          [.set 1 (.binary .sub (.var 1) (.litI64 (BitVec.ofInt 64 10)))]
      , .ret (.var 1) ] }

private def sampleU32Cmp : Fn :=
  { locals := [.u32, .u32], retTy := .bool,
    body := [.ret (.cmp .lt (.var 0) (.var 1))] }

private def sampleBad : Fn :=
  { locals := [.bool], retTy := .i32,
    body := [.ret (.binary .add (.var 0) (.litI32 (BitVec.ofInt 32 1)))] }

private def sampleBadNoReturn : Fn :=
  { locals := [], retTy := .i32,
    body := [.set 0 (.litI32 (BitVec.ofInt 32 1))] }

private def sampleBadTrailing : Fn :=
  { locals := [], retTy := .i32,
    body := [.ret (.litI32 (BitVec.ofInt 32 1)), .ret (.litI32 (BitVec.ofInt 32 2))] }

private def accepted (f : Fn) : Bool :=
  match checkFunction f with
  | .ok _ => true
  | .error _ => false

#guard infer [.i32] (.binary .add (.var 0) (.litI32 3)) = some .i32
#guard infer [.bool] (.binary .add (.var 0) (.litI32 3)) = none
#guard infer [] (.litI32 1) = some .i32
#guard infer [.u64] (.unary .bitnot (.var 0)) = some .u64
#guard infer [.i64] (.cmp .le (.var 0) (.litI64 4)) = some .bool
#guard accepted sampleAdd
#guard accepted sampleIte
#guard accepted sampleEarlyReturn
#guard accepted sampleU32Cmp
#guard !accepted sampleBad
#guard !accepted sampleBadNoReturn
#guard !accepted sampleBadTrailing
#guard checkBlock [.bool, .i32] .i32
  [.set 1 (.ite (.var 0) (.litI32 2) (.litI32 3)), .ret (.var 1)] = true
#guard checkBlock [.bool] .i32 [.ret (.var 0)] = false

private def runAddSample : Bool :=
  match checkFunction sampleAdd with
  | .ok p =>
      runSteps p 6 (.running 0 [] [.i32 3] []) =
        .returned (.i32 (BitVec.ofInt 32 5))
  | .error _ => false

private def runIteSample : Bool :=
  match checkFunction sampleIte with
  | .ok p =>
      runSteps p 12 (.running 0 [] [.bool true, .i32 9] []) =
        .returned (.i32 (BitVec.ofInt 32 9)) &&
      runSteps p 12 (.running 0 [] [.bool false, .i32 9] []) =
        .returned (.i32 (BitVec.ofInt 32 7))
  | .error _ => false

private def runEarlyReturnSample : Bool :=
  match checkFunction sampleEarlyReturn with
  | .ok p =>
      (match evalBlock [.bool true, .i64 0] sampleEarlyReturn.body with
       | some (.returns v) =>
           valTy v = .i64 &&
           runSteps p 30 (.running 0 [] [.bool true, .i64 0] []) = .returned v
       | _ => false) &&
      (match evalBlock [.bool false, .i64 0] sampleEarlyReturn.body with
       | some (.returns v) =>
           valTy v = .i64 &&
           runSteps p 30 (.running 0 [] [.bool false, .i64 0] []) = .returned v
       | _ => false)
  | .error _ => false

#guard runAddSample
#guard runIteSample
#guard runEarlyReturnSample
/-! ## Fixed arrays, tuples and enums (aggregate source layer)

This section extends the source model with finite fixed-length arrays, tuples
and enums (tagged payloads).  It is a standalone, executable typing/evaluation
layer over `Lore.Semantics.Val` scalar leaves; it models the aggregate shapes
and failure modes (out-of-bounds array index, tuple projection out of range,
missing enum variant, payload tag mismatch) without claiming a refinement of
the C aggregate lowering.  All failures return `none` (fail closed).
-/

inductive ATy where
  | scalar (ty : Ty)
  | tuple (elems : List ATy)
  | array (elem : ATy) (len : Nat)
  | enum (variants : List ATy)
  deriving Repr, Inhabited

inductive AVal where
  | scalar (v : Val)
  | tuple (vals : List AVal)
  | array (vals : List AVal)
  | enum (tag : Nat) (payload : List AVal)
  deriving Repr, Inhabited

mutual
def ATy.beq : ATy → ATy → Bool
  | .scalar a, .scalar b => a == b
  | .tuple as, .tuple bs => ATyList.beq as bs
  | .array a n, .array b m => decide (n = m) && ATy.beq a b
  | .enum as, .enum bs => ATyList.beq as bs
  | _, _ => false
termination_by a b => sizeOf a + sizeOf b

def ATyList.beq : List ATy → List ATy → Bool
  | [], [] => true
  | a :: as, b :: bs => ATy.beq a b && ATyList.beq as bs
  | _, _ => false
termination_by xs ys => sizeOf xs + sizeOf ys
end

theorem ATy.beq_sound {a b : ATy} (h : ATy.beq a b = true) : a = b := by
  cases a with
  | scalar sa =>
      cases b with
      | scalar sb =>
          simp only [ATy.beq] at h
          cases sa <;> cases sb <;> simp_all
      | tuple _ | array _ _ | enum _ => simp [ATy.beq] at h
  | tuple as =>
      cases b with
      | tuple bs =>
          simp only [ATy.beq] at h
          rw [ATyList.beq_sound h]
      | scalar _ | array _ _ | enum _ => simp [ATy.beq] at h
  | array ae al =>
      cases b with
      | array be bl =>
          simp only [ATy.beq, Bool.and_eq_true, decide_eq_true_eq] at h
          rw [h.1, ATy.beq_sound h.2]
      | scalar _ | tuple _ | enum _ => simp [ATy.beq] at h
  | enum as =>
      cases b with
      | enum bs =>
          simp only [ATy.beq] at h
          rw [ATyList.beq_sound h]
      | scalar _ | tuple _ | array _ _ => simp [ATy.beq] at h
where
  ATyList.beq_sound : ∀ {xs ys : List ATy}, ATyList.beq xs ys = true → xs = ys
    | [], [], _ => rfl
    | a :: as, b :: bs, h => by
        simp only [ATyList.beq, Bool.and_eq_true] at h
        have h1 := ATy.beq_sound h.1
        have h2 := ATyList.beq_sound h.2
        rw [h1, h2]
    | [], _ :: _, h => by simp [ATyList.beq] at h
    | _ :: _, [], h => by simp [ATyList.beq] at h

mutual
inductive AValsHaveTy : List AVal → List ATy → Prop where
  | nil : AValsHaveTy [] []
  | cons {v vs t ts} :
      AValHasTy v t → AValsHaveTy vs ts → AValsHaveTy (v :: vs) (t :: ts)

inductive AValHasTy : AVal → ATy → Prop where
  | scalar {v ty} : valTy v = ty → AValHasTy (.scalar v) (.scalar ty)
  | tuple {vs ts} : AValsHaveTy vs ts → AValHasTy (.tuple vs) (.tuple ts)
  | array {vs elem len} :
      AValsHaveTy vs (List.replicate len elem) →
      AValHasTy (.array vs) (.array elem len)
  | enum {tag payload variants vt} :
      variants[tag]? = some vt → AValHasTy (.tuple payload) vt →
      AValHasTy (.enum tag payload) (.enum variants)
end

inductive AExpr where
  | lit (v : Val)
  | var (idx : Nat)
  | unary (op : UnOp) (e : AExpr)
  | binary (op : BinOp) (a b : AExpr)
  | cmp (op : CmpOp) (a b : AExpr)
  | tuple (es : List AExpr)
  | arrayLit (elem : ATy) (es : List AExpr)
  | arrayRepeat (elem : ATy) (n : Nat) (e : AExpr)
  | enum (variants : List ATy) (tag : Nat) (args : List AExpr)
  | proj (idx : Nat) (e : AExpr)
  | index (arr : AExpr) (idx : AExpr)
  | tag (e : AExpr)
  | payload (tag : Nat) (e : AExpr)
  deriving Repr, Inhabited

mutual
  def inferAList (env : List ATy) : List AExpr → Option (List ATy)
    | [] => some []
    | e :: es =>
        match inferA env e, inferAList env es with
        | some t, some ts => some (t :: ts)
        | _, _ => none

  def inferA (env : List ATy) : AExpr → Option ATy
    | .lit v => some (.scalar (valTy v))
    | .var idx => env[idx]?
    | .unary op e =>
        match inferA env e with
        | some (.scalar ty) =>
            match unaryResult op ty with
            | some rty => some (.scalar rty)
            | none => none
        | _ => none
    | .binary op a b =>
        match inferA env a, inferA env b with
        | some (.scalar ta), some (.scalar tb) =>
            if ta == tb then
              match binaryResult op ta with
              | some rty => some (.scalar rty)
              | none => none
            else none
        | _, _ => none
    | .cmp op a b =>
        match inferA env a, inferA env b with
        | some (.scalar ta), some (.scalar tb) =>
            if ta == tb then
              match cmpResult op ta with
              | some rty => some (.scalar rty)
              | none => none
            else none
        | _, _ => none
    | .tuple es =>
        match inferAList env es with
        | some ts => some (.tuple ts)
        | none => none
    | .arrayLit elem es =>
        match inferAList env es with
        | some ts =>
            if ts.all (fun t => ATy.beq t elem) then
              some (.array elem ts.length)
            else none
        | none => none
    | .arrayRepeat elem n e =>
        match inferA env e with
        | some t => if ATy.beq t elem then some (.array elem n) else none
        | none => none
    | .enum variants tag args =>
        match variants[tag]? with
        | none => none
        | some vt =>
            match inferAList env args with
            | some ts => if ATy.beq (.tuple ts) vt then some (.enum variants) else none
            | none => none
    | .proj idx e =>
        match inferA env e with
        | some (.tuple elems) =>
            match elems[idx]? with
            | some t => some t
            | none => none
        | _ => none
    | .index arr idx =>
        match inferA env arr, inferA env idx with
        | some (.array elem _), some (.scalar _) => some elem
        | _, _ => none
    | .tag e =>
        match inferA env e with
        | some (.enum _) => some (.scalar .u32)
        | _ => none
    | .payload tag e =>
        match inferA env e with
        | some (.enum variants) =>
            match variants[tag]? with
            | some vt => some vt
            | none => none
        | _ => none
end

def scalarIndexOf : Val → Option Nat
  | .u32 v => some v.toNat
  | .u64 v => some v.toNat
  | _ => none

mutual
  def evalAList (locals : List AVal) : List AExpr → Option (List AVal)
    | [] => some []
    | e :: es =>
        match evalA locals e, evalAList locals es with
        | some v, some vs => some (v :: vs)
        | _, _ => none

  def evalA (locals : List AVal) : AExpr → Option AVal
    | .lit v => some (.scalar v)
    | .var idx => locals[idx]?
    | .unary op e =>
        match evalA locals e with
        | some (.scalar v) =>
            match evalUnary op v with
            | some w => some (.scalar w)
            | none => none
        | _ => none
    | .binary op a b =>
        match evalA locals a, evalA locals b with
        | some (.scalar va), some (.scalar vb) =>
            match evalBinary op va vb with
            | some w => some (.scalar w)
            | none => none
        | _, _ => none
    | .cmp op a b =>
        match evalA locals a, evalA locals b with
        | some (.scalar va), some (.scalar vb) =>
            match evalCmp op va vb with
            | some w => some (.scalar w)
            | none => none
        | _, _ => none
    | .tuple es =>
        match evalAList locals es with
        | some vs => some (.tuple vs)
        | none => none
    | .arrayLit _ es =>
        match evalAList locals es with
        | some vs => some (.array vs)
        | none => none
    | .arrayRepeat _ n e =>
        match evalA locals e with
        | some v => some (.array (List.replicate n v))
        | none => none
    | .enum _ tag args =>
        match evalAList locals args with
        | some vs => some (.enum tag vs)
        | none => none
    | .proj idx e =>
        match evalA locals e with
        | some (.tuple vs) =>
            match vs[idx]? with
            | some v => some v
            | none => none
        | _ => none
    | .index arr idx =>
        match evalA locals arr, evalA locals idx with
        | some (.array vs), some (.scalar iv) =>
            match scalarIndexOf iv with
            | some i =>
                match vs[i]? with
                | some v => some v
                | none => none
            | none => none
        | _, _ => none
    | .tag e =>
        match evalA locals e with
        | some (.enum tag _) => some (.scalar (.u32 (BitVec.ofNat 32 tag)))
        | _ => none
    | .payload tag e =>
        match evalA locals e with
        | some (.enum actual payload) =>
            if actual = tag then some (.tuple payload) else none
        | _ => none
end

inductive ATypedVals : List AVal → List ATy → Prop where
  | nil : ATypedVals [] []
  | cons {v vs t ts} :
      AValHasTy v t → ATypedVals vs ts → ATypedVals (v :: vs) (t :: ts)

theorem avalsHaveTy_to_atypedVals : {vs : List AVal} → {ts : List ATy} →
    AValsHaveTy vs ts → ATypedVals vs ts
  | [], [], .nil => .nil
  | _ :: _, _ :: _, .cons hv hrest =>
      .cons hv (avalsHaveTy_to_atypedVals hrest)

private theorem atypedVals_get? {vals : List AVal} {tys : List ATy}
    (h : ATypedVals vals tys) {i : Nat} {ty : ATy}
    (hi : tys[i]? = some ty) :
    ∃ v, vals[i]? = some v ∧ AValHasTy v ty := by
  induction h generalizing i with
  | nil => cases i <;> simp at hi
  | @cons v vs t ts hv _ ih =>
      cases i with
      | zero =>
          simp only [List.getElem?_cons_zero] at hi
          cases hi
          exact ⟨v, by simp, hv⟩
      | succ n =>
          simp only [List.getElem?_cons_succ] at hi
          obtain ⟨w, hw, hwty⟩ := ih hi
          exact ⟨w, by simp [hw], hwty⟩

private theorem list_all_true_mem' {α : Type} {p : α → Bool} {l : List α} {x : α}
    (h : l.all p = true) (hx : x ∈ l) : p x = true := by
  induction l with
  | nil => cases hx
  | cons a as ih =>
      simp only [List.all_cons, Bool.and_eq_true] at h
      rcases List.mem_cons.mp hx with rfl | hmem
      · exact h.1
      · exact ih h.2 hmem

private theorem avalsHaveTy_replicate_get? {vs : List AVal} {elem : ATy} {len : Nat}
    (h : AValsHaveTy vs (List.replicate len elem)) {i : Nat} {v : AVal}
    (hi : vs[i]? = some v) : AValHasTy v elem := by
  induction len generalizing vs i with
  | zero =>
      cases h
      simp at hi
  | succ n ih =>
      change AValsHaveTy vs (elem :: List.replicate n elem) at h
      cases h with
      | cons hv0 hrest =>
          cases i with
          | zero =>
              simp only [List.getElem?_cons_zero] at hi
              cases hi
              exact hv0
          | succ k =>
              simp only [List.getElem?_cons_succ] at hi
              exact ih hrest hi

private theorem avalsHaveTy_get? {vs : List AVal} {ts : List ATy}
    (h : AValsHaveTy vs ts) {i : Nat} {t : ATy} {v : AVal}
    (ht : ts[i]? = some t) (hv : vs[i]? = some v) : AValHasTy v t := by
  have h' := avalsHaveTy_to_atypedVals h
  obtain ⟨w, hw, hwty⟩ := atypedVals_get? h' ht
  rw [hv] at hw
  cases hw
  exact hwty

mutual
theorem evalA_typed (env : List ATy) {locals : List AVal}
    (hl : ATypedVals locals env) (e : AExpr) {ty : ATy}
    (hinf : inferA env e = some ty) :
    ∀ {v : AVal}, evalA locals e = some v → AValHasTy v ty := by
  intro v hev
  cases e with
  | lit val =>
      simp only [inferA, Option.some.injEq] at hinf
      simp only [evalA, Option.some.injEq] at hev
      subst hinf; subst hev
      exact .scalar rfl
  | var idx =>
      simp only [inferA] at hinf
      simp only [evalA] at hev
      obtain ⟨w, hw, hwty⟩ := atypedVals_get? hl hinf
      rw [hw] at hev
      cases hev
      exact hwty
  | unary op e0 =>
      simp only [inferA] at hinf
      cases hie : inferA env e0 with
      | none => simp [hie] at hinf
      | some t =>
          cases t with
          | scalar sty =>
              simp only [hie] at hinf
              cases hres : unaryResult op sty with
              | none => simp [hres] at hinf
              | some rty =>
                  simp only [hres, Option.some.injEq] at hinf
                  subst hinf
                  simp only [evalA] at hev
                  cases hve : evalA locals e0 with
                  | none => simp [hve] at hev
                  | some av =>
                      cases av with
                      | scalar v0 =>
                          have hv0 : valTy v0 = sty := by
                            have h := evalA_typed env hl e0 hie hve
                            cases h with
                            | scalar hty => exact hty
                          simp only [hve] at hev
                          obtain ⟨w, hw, hwty⟩ := evalUnary_typed hv0 hres
                          simp only [hve, evalA, hw, Option.some.injEq] at hev
                          subst hev
                          exact .scalar hwty
                      | tuple _ | array _ | enum _ _ => simp [hve] at hev
          | tuple _ | array _ | enum _ => simp [hie] at hinf
  | binary op a b =>
      simp only [inferA] at hinf
      cases hia : inferA env a with
      | none => simp [hia] at hinf
      | some ta =>
          cases hb : inferA env b with
          | none => simp [hia, hb] at hinf
          | some tb =>
              cases ta with
              | scalar sta =>
                  cases tb with
                  | scalar stb =>
                      simp only [hia, hb] at hinf
                      by_cases hteq : sta = stb
                      · subst sta
                        simp only [beq_self_eq_true, if_true] at hinf
                        cases hbr : binaryResult op stb with
                        | none => simp [hbr] at hinf
                        | some rty =>
                            simp only [hbr, Option.some.injEq] at hinf
                            subst hinf
                            simp only [evalA] at hev
                            cases hva : evalA locals a with
                            | none => simp [hva] at hev
                            | some va =>
                                cases hvb : evalA locals b with
                                | none => simp [hva, hvb] at hev
                                | some vb =>
                                    simp only [hva, hvb] at hev
                                    cases va with
                                    | scalar sva =>
                                        cases vb with
                                        | scalar svb =>
                                            have ha := evalA_typed env hl a hia hva
                                            have hb' := evalA_typed env hl b hb hvb
                                            cases ha with
                                            | scalar htya =>
                                                cases hb' with
                                                | scalar htyb =>
                                                    obtain ⟨w, hw, hwty⟩ := evalBinary_typed htya htyb hbr
                                                    simp only [hva, hvb, hw, Option.some.injEq] at hev
                                                    subst hev
                                                    exact .scalar hwty
                                        | tuple _ | array _ | enum _ _ => simp [evalA] at hev
                                    | tuple _ | array _ | enum _ _ => simp [evalA] at hev
                      · have hbeq : (sta == stb) = false := by
                          cases sta <;> cases stb <;> simp_all
                        simp [hbeq] at hinf
                  | tuple _ | array _ | enum _ => simp [hia, hb] at hinf
              | tuple _ | array _ | enum _ => simp [hia, hb] at hinf
  | cmp op a b =>
      simp only [inferA] at hinf
      cases hia : inferA env a with
      | none => simp [hia] at hinf
      | some ta =>
          cases hb : inferA env b with
          | none => simp [hia, hb] at hinf
          | some tb =>
              cases ta with
              | scalar sta =>
                  cases tb with
                  | scalar stb =>
                      simp only [hia, hb] at hinf
                      by_cases hteq : sta = stb
                      · subst sta
                        simp only [beq_self_eq_true, if_true] at hinf
                        cases hcr : cmpResult op stb with
                        | none => simp [hcr] at hinf
                        | some rty =>
                            simp only [hcr, Option.some.injEq] at hinf
                            subst hinf
                            simp only [evalA] at hev
                            cases hva : evalA locals a with
                            | none => simp [hva] at hev
                            | some va =>
                                cases hvb : evalA locals b with
                                | none => simp [hva, hvb] at hev
                                | some vb =>
                                    simp only [hva, hvb] at hev
                                    cases va with
                                    | scalar sva =>
                                        cases vb with
                                        | scalar svb =>
                                            have ha := evalA_typed env hl a hia hva
                                            have hb' := evalA_typed env hl b hb hvb
                                            cases ha with
                                            | scalar htya =>
                                                cases hb' with
                                                | scalar htyb =>
                                                    obtain ⟨w, hw, hwty⟩ := evalCmp_typed htya htyb hcr
                                                    simp only [hva, hvb, hw, Option.some.injEq] at hev
                                                    subst hev
                                                    exact .scalar hwty
                                        | tuple _ | array _ | enum _ _ => simp [evalA] at hev
                                    | tuple _ | array _ | enum _ _ => simp [evalA] at hev
                      · have hbeq : (sta == stb) = false := by
                          cases sta <;> cases stb <;> simp_all
                        simp [hbeq] at hinf
                  | tuple _ | array _ | enum _ => simp [hia, hb] at hinf
              | tuple _ | array _ | enum _ => simp [hia, hb] at hinf
  | tuple es =>
      simp only [inferA] at hinf
      cases hil : inferAList env es with
      | none => simp [hil] at hinf
      | some ts =>
          simp only [hil, Option.some.injEq] at hinf
          subst hinf
          simp only [evalA] at hev
          cases hvl : evalAList locals es with
          | none => simp [hvl] at hev
          | some vs =>
              simp only [hvl, Option.some.injEq] at hev
              subst hev
              exact .tuple (evalAList_typed env hl es hil hvl)
  | arrayLit elem es =>
      simp only [inferA] at hinf
      cases hil : inferAList env es with
      | none => simp [hil] at hinf
      | some ts =>
          simp only [hil] at hinf
          by_cases hall : ts.all (fun t => ATy.beq t elem) = true
          · simp only [hall, if_true, Option.some.injEq] at hinf
            subst hinf
            simp only [evalA] at hev
            cases hvl : evalAList locals es with
            | none => simp [hvl] at hev
            | some vs =>
                simp only [hvl, Option.some.injEq] at hev
                subst hev
                have hvs := evalAList_typed env hl es hil hvl
                have heq : ts = List.replicate ts.length elem := by
                  apply List.eq_replicate_of_mem
                  intro t ht
                  have hb := list_all_true_mem' hall ht
                  exact ATy.beq_sound hb
                have hvs' : AValsHaveTy vs (List.replicate ts.length elem) := by
                  rw [← heq]
                  exact hvs
                exact AValHasTy.array (elem := elem) (len := ts.length) hvs'
          · have hfalse : ts.all (fun t => ATy.beq t elem) = false := by
              cases hb : ts.all (fun t => ATy.beq t elem) <;> simp_all
            simp [hfalse] at hinf
  | arrayRepeat elem n e0 =>
      simp only [inferA] at hinf
      cases hie : inferA env e0 with
      | none => simp [hie] at hinf
      | some t =>
          simp only [hie] at hinf
          by_cases hbeq : ATy.beq t elem = true
          · have htEq := ATy.beq_sound hbeq
            simp only [hbeq, if_true, Option.some.injEq] at hinf
            subst hinf
            simp only [evalA] at hev
            cases hve : evalA locals e0 with
            | none => simp [hve] at hev
            | some v0 =>
                simp only [hve, Option.some.injEq] at hev
                subst hev
                have hv0 := evalA_typed env hl e0 hie hve
                rw [htEq] at hv0
                have hrep : AValsHaveTy (List.replicate n v0)
                    (List.replicate n elem) := by
                  induction n with
                  | zero => exact .nil
                  | succ k ihrep => exact .cons hv0 ihrep
                exact .array hrep
          · have hfalse : ATy.beq t elem = false := by
              cases hb : ATy.beq t elem <;> simp_all
            simp [hfalse] at hinf
  | enum variants tag args =>
      simp only [inferA] at hinf
      cases hvt : variants[tag]? with
      | none => simp [hvt] at hinf
      | some vt =>
          simp only [hvt] at hinf
          cases hil : inferAList env args with
          | none => simp [hil] at hinf
          | some ts =>
              simp only [hil] at hinf
              by_cases hbeq : ATy.beq (.tuple ts) vt = true
              · simp only [hbeq, if_true, Option.some.injEq] at hinf
                subst hinf
                simp only [evalA] at hev
                cases hvl : evalAList locals args with
                | none => simp [hvl] at hev
                | some vs =>
                    simp only [hvl, Option.some.injEq] at hev
                    subst hev
                    have hvs := evalAList_typed env hl args hil hvl
                    have hEq := ATy.beq_sound hbeq
                    rw [← hEq] at hvt
                    exact .enum hvt (.tuple hvs)
              · have hfalse : ATy.beq (.tuple ts) vt = false := by
                  cases hb : ATy.beq (.tuple ts) vt <;> simp_all
                simp [hfalse] at hinf
  | proj idx e0 =>
      simp only [inferA] at hinf
      cases hie : inferA env e0 with
      | none => simp [hie] at hinf
      | some t =>
          cases t with
          | tuple elems =>
              simp only [hie] at hinf
              cases hget : elems[idx]? with
              | none => simp [hget] at hinf
              | some ty0 =>
                  simp only [hget, Option.some.injEq] at hinf
                  subst hinf
                  simp only [evalA] at hev
                  cases hve : evalA locals e0 with
                  | none => simp [hve] at hev
                  | some av =>
                      cases av with
                      | tuple vs =>
                          have hval : AValHasTy (.tuple vs) (.tuple elems) :=
                            evalA_typed env hl e0 hie hve
                          cases hval with
                          | tuple hvs =>
                              simp only [hve] at hev
                              cases hvsidx : vs[idx]? with
                              | none => simp [hvsidx] at hev
                              | some v0 =>
                                  simp only [hvsidx, Option.some.injEq] at hev
                                  subst hev
                                  exact avalsHaveTy_get? hvs hget hvsidx
                      | scalar _ | array _ | enum _ _ => simp [hve] at hev
          | scalar _ | array _ | enum _ => simp [hie] at hinf
  | index arr idx =>
      simp only [inferA] at hinf
      cases harr : inferA env arr with
      | none => simp [harr] at hinf
      | some ta =>
          cases hidx : inferA env idx with
          | none => simp [harr, hidx] at hinf
          | some ti =>
              cases ta with
              | array elem len =>
                  cases ti with
                  | scalar _ =>
                      simp only [harr, hidx, Option.some.injEq] at hinf
                      subst hinf
                      simp only [evalA] at hev
                      cases hva : evalA locals arr with
                      | none => simp [hva] at hev
                      | some av =>
                          cases hvi : evalA locals idx with
                          | none => simp [hva, hvi] at hev
                          | some iv =>
                              cases av with
                              | array vs =>
                                  cases iv with
                                  | scalar sv =>
                                      have hvs := evalA_typed env hl arr harr hva
                                      cases hvs with
                                      | array hrep =>
                                          simp only [hva, hvi] at hev
                                          cases hi : scalarIndexOf sv with
                                          | none => simp [hi] at hev
                                          | some k =>
                                              simp only [hi] at hev
                                              cases hget : vs[k]? with
                                              | none => simp [hget] at hev
                                              | some v0 =>
                                                  simp only [hget, Option.some.injEq] at hev
                                                  subst hev
                                                  exact avalsHaveTy_replicate_get? hrep hget
                                  | tuple _ | array _ | enum _ _ => simp [hvi] at hev
                              | scalar _ | tuple _ | enum _ _ => simp [hva] at hev
                  | tuple _ | array _ | enum _ => simp [harr, hidx] at hinf
              | scalar _ | tuple _ | enum _ => simp [harr, hidx] at hinf
  | tag e0 =>
      simp only [inferA] at hinf
      cases hie : inferA env e0 with
      | none => simp [hie] at hinf
      | some t =>
          cases t with
          | enum variants =>
              simp only [hie, Option.some.injEq] at hinf
              subst hinf
              simp only [evalA] at hev
              cases hve : evalA locals e0 with
              | none => simp [hve] at hev
              | some av =>
                  cases av with
                  | enum tag payload =>
                      simp only [hve, Option.some.injEq] at hev
                      subst hev
                      exact .scalar rfl
                  | scalar _ | tuple _ | array _ => simp [hve] at hev
          | scalar _ | tuple _ | array _ => simp [hie] at hinf
  | payload tag e0 =>
      simp only [inferA] at hinf
      cases hie : inferA env e0 with
      | none => simp [hie] at hinf
      | some t =>
          cases t with
          | enum variants =>
              simp only [hie] at hinf
              cases hvt : variants[tag]? with
              | none => simp [hvt] at hinf
              | some vt =>
                  simp only [hvt, Option.some.injEq] at hinf
                  subst hinf
                  simp only [evalA] at hev
                  cases hve : evalA locals e0 with
                  | none => simp [hve] at hev
                  | some av =>
                      cases av with
                      | enum actual payload =>
                          have hval : AValHasTy (.enum actual payload) (.enum variants) :=
                            evalA_typed env hl e0 hie hve
                          cases hval with
                          | enum hvt' hpay =>
                              simp only [hve] at hev
                              by_cases heq : actual = tag
                              · subst heq
                                simp only [if_true, Option.some.injEq] at hev
                                subst hev
                                rw [hvt] at hvt'
                                cases hvt'
                                exact hpay
                              · have hfalse : (actual = tag) = false := by simp [heq]
                                simp [hfalse] at hev
                      | scalar _ | tuple _ | array _ => simp [hve] at hev
          | scalar _ | tuple _ | array _ => simp [hie] at hinf
termination_by sizeOf e

theorem evalAList_typed (env : List ATy) {locals : List AVal}
    (hl : ATypedVals locals env) (es : List AExpr) {tys : List ATy}
    (hinf : inferAList env es = some tys) :
    ∀ {vs : List AVal}, evalAList locals es = some vs → AValsHaveTy vs tys := by
  intro vs hev
  cases es with
  | nil =>
      simp only [inferAList, Option.some.injEq] at hinf
      subst hinf
      simp only [evalAList, Option.some.injEq] at hev
      subst hev
      exact .nil
  | cons e es =>
      simp only [inferAList] at hinf
      cases hie : inferA env e with
      | none => simp [hie] at hinf
      | some te =>
          cases hil : inferAList env es with
          | none => simp [hie, hil] at hinf
          | some ts =>
              simp only [hie, hil, Option.some.injEq] at hinf
              subst hinf
              simp only [evalAList] at hev
              cases hve : evalA locals e with
              | none => simp [hve] at hev
              | some ve =>
                  cases hvl : evalAList locals es with
                  | none => simp [hve, hvl] at hev
                  | some vls =>
                      simp only [hve, hvl, Option.some.injEq] at hev
                      subst hev
                      exact .cons (evalA_typed env hl e hie hve)
                        (evalAList_typed env hl es hil hvl)
termination_by sizeOf es
end

/-! ### Executable aggregate-layer checks -/

private def optATyEq (o : Option ATy) (expected : ATy) : Bool :=
  match o with
  | some t => ATy.beq t expected
  | none => false

private def sampleTupleTy : ATy := .tuple [.scalar .i32, .scalar .bool]

private def sampleTupleVal : AVal :=
  .tuple [.scalar (.i32 (BitVec.ofInt 32 7)), .scalar (.bool true)]

private def sampleAggEnv : List ATy :=
  [ .array (.scalar .i32) 3
  , .enum [.tuple [], .tuple [.scalar .i32]]
  , sampleTupleTy ]

private def sampleAggLocals : List AVal :=
  [ .array [.scalar (.i32 1), .scalar (.i32 2), .scalar (.i32 3)]
  , .enum 1 [.scalar (.i32 9)]
  , sampleTupleVal ]

#guard optATyEq (inferA sampleAggEnv (.index (.var 0) (.lit (.u32 2)))) (.scalar .i32)
#guard optATyEq (inferA sampleAggEnv (.index (.var 0) (.lit (.u32 3)))) (.scalar .i32)
#guard (evalA sampleAggLocals (.index (.var 0) (.lit (.u32 2)))).isSome
#guard (evalA sampleAggLocals (.index (.var 0) (.lit (.u32 3)))).isNone
#guard optATyEq (inferA sampleAggEnv (.proj 1 (.var 2))) (.scalar .bool)
#guard (inferA sampleAggEnv (.proj 5 (.var 2))).isNone
#guard optATyEq (inferA sampleAggEnv (.tag (.var 1))) (.scalar .u32)
#guard optATyEq (inferA sampleAggEnv (.payload 1 (.var 1))) (.tuple [.scalar .i32])
#guard optATyEq (inferA sampleAggEnv (.payload 0 (.var 1))) (.tuple [])
#guard optATyEq (inferA sampleAggEnv (.arrayLit (.scalar .i32)
  [.lit (.i32 1), .lit (.i32 2), .lit (.i32 3)])) (.array (.scalar .i32) 3)
#guard (inferA sampleAggEnv (.arrayLit (.scalar .i32)
  [.lit (.i32 1), .lit (.bool true)])).isNone
#guard optATyEq (inferA sampleAggEnv (.arrayRepeat (.scalar .i32) 4 (.lit (.i32 1))))
  (.array (.scalar .i32) 4)
#guard (evalA sampleAggLocals (.proj 0 (.var 2))).isSome
#guard (evalA sampleAggLocals (.payload 0 (.var 1))).isNone

private def guardEnumTagValue : Bool :=
  match evalA sampleAggLocals (.tag (.var 1)) with
  | some (.scalar (.u32 v)) => v.toNat = 1
  | _ => false
#guard guardEnumTagValue

private def guardTupleScalarValue : Bool :=
  match evalA sampleAggLocals (.proj 0 (.var 2)) with
  | some (.scalar (.i32 v)) => v.toInt = 7
  | _ => false
#guard guardTupleScalarValue

private def guardArrayElementValue : Bool :=
  match evalA sampleAggLocals (.index (.var 0) (.lit (.u32 1))) with
  | some (.scalar (.i32 v)) => v.toInt = 2
  | _ => false
#guard guardArrayElementValue


/-! ## Loops with `break`/`continue` (fuel-bounded source extension)

The loop layer extends the imperative statement subset with `while` loops,
`break` and `continue`.  It is deliberately fuel-bounded: fuel exhaustion
returns an explicit `.timeout` state (no claim of termination for arbitrary
loops), while all non-timeout outcomes preserve the source typing invariants.
The checker enforces that `break`/`continue` occur only inside a loop and
rejects ill-typed conditions/bodies/trailing returns.
-/

inductive LStmt where
  | set (idx : Nat) (e : Expr)
  | ret (e : Expr)
  | ite (c : Expr) (t e : List LStmt)
  | loop (c : Expr) (body : List LStmt)
  | brk
  | cont
  deriving Repr, Inhabited

inductive LBlockHasTy : Nat → List Ty → Ty → List LStmt → Prop where
  | nil {depth env retTy} : LBlockHasTy depth env retTy []
  | ret {depth env retTy e} :
      ExprHasTy env e retTy → LBlockHasTy depth env retTy [.ret e]
  | set {depth env retTy idx e rest ty} :
      env[idx]? = some ty → ExprHasTy env e ty →
      LBlockHasTy depth env retTy rest →
      LBlockHasTy depth env retTy (.set idx e :: rest)
  | ite {depth env retTy c t e rest} :
      ExprHasTy env c .bool →
      LBlockHasTy depth env retTy t → LBlockHasTy depth env retTy e →
      LBlockHasTy depth env retTy rest →
      LBlockHasTy depth env retTy (.ite c t e :: rest)
  | loop {depth env retTy c body rest} :
      ExprHasTy env c .bool →
      LBlockHasTy (depth + 1) env retTy body →
      LBlockHasTy depth env retTy rest →
      LBlockHasTy depth env retTy (.loop c body :: rest)
  | brk {depth env retTy rest} :
      0 < depth → LBlockHasTy depth env retTy rest →
      LBlockHasTy depth env retTy (.brk :: rest)
  | cont {depth env retTy rest} :
      0 < depth → LBlockHasTy depth env retTy rest →
      LBlockHasTy depth env retTy (.cont :: rest)

def checkLBlock (depth : Nat) (env : List Ty) (retTy : Ty) : List LStmt → Bool
  | [] => true
  | [.ret e] =>
      match infer env e with
      | some ty => ty == retTy
      | none => false
  | .set idx e :: rest =>
      match env[idx]?, infer env e with
      | some ty, some ety => (ty == ety) && checkLBlock depth env retTy rest
      | _, _ => false
  | .ite c t e :: rest =>
      match infer env c with
      | some .bool =>
          checkLBlock depth env retTy t && checkLBlock depth env retTy e &&
            checkLBlock depth env retTy rest
      | _ => false
  | .loop c body :: rest =>
      match infer env c with
      | some .bool =>
          checkLBlock (depth + 1) env retTy body &&
            checkLBlock depth env retTy rest
      | _ => false
  | .brk :: rest =>
      decide (0 < depth) && checkLBlock depth env retTy rest
  | .cont :: rest =>
      decide (0 < depth) && checkLBlock depth env retTy rest
  | _ => false
termination_by body => sizeOf body

theorem checkLBlock_sound (depth : Nat) (env : List Ty) (retTy : Ty) :
    (body : List LStmt) → checkLBlock depth env retTy body = true →
      LBlockHasTy depth env retTy body
  | [], _ => .nil
  | [.ret e], h => by
      simp only [checkLBlock] at h
      cases hi : infer env e with
      | none => simp [hi] at h
      | some ty =>
          simp only [hi] at h
          have htyeq : ty = retTy := by simpa using h
          subst htyeq
          exact .ret (infer_sound hi)
  | .set idx e :: rest, h => by
      simp only [checkLBlock] at h
      cases hv : env[idx]? with
      | none => simp [hv] at h
      | some ty =>
          cases hi : infer env e with
          | none => simp [hv, hi] at h
          | some ety =>
              simp only [hv, hi, Bool.and_eq_true] at h
              rcases h with ⟨heq, hrest⟩
              have htyeq : ty = ety := by simpa using heq
              subst htyeq
              exact .set hv (infer_sound hi)
                (checkLBlock_sound depth env retTy rest hrest)
  | .ite c t e :: rest, h => by
      simp only [checkLBlock] at h
      cases hi : infer env c with
      | none => simp [hi] at h
      | some tc =>
          cases tc with
          | i32 | i64 | u32 | u64 => simp [hi] at h
          | bool =>
              simp only [hi, Bool.and_eq_true] at h
              rcases h with ⟨⟨ht, he⟩, hrest⟩
              exact .ite (infer_sound hi)
                (checkLBlock_sound depth env retTy t ht)
                (checkLBlock_sound depth env retTy e he)
                (checkLBlock_sound depth env retTy rest hrest)
  | .loop c body :: rest, h => by
      simp only [checkLBlock] at h
      cases hi : infer env c with
      | none => simp [hi] at h
      | some tc =>
          cases tc with
          | i32 | i64 | u32 | u64 => simp [hi] at h
          | bool =>
              simp only [hi, Bool.and_eq_true] at h
              rcases h with ⟨hbody, hrest⟩
              exact .loop (infer_sound hi)
                (checkLBlock_sound (depth + 1) env retTy body hbody)
                (checkLBlock_sound depth env retTy rest hrest)
  | .brk :: rest, h => by
      simp only [checkLBlock, Bool.and_eq_true] at h
      rcases h with ⟨hd, hrest⟩
      exact .brk (by simpa using hd)
        (checkLBlock_sound depth env retTy rest hrest)
  | .cont :: rest, h => by
      simp only [checkLBlock, Bool.and_eq_true] at h
      rcases h with ⟨hd, hrest⟩
      exact .cont (by simpa using hd)
        (checkLBlock_sound depth env retTy rest hrest)
  | .ret _ :: _ :: _, h => by simp [checkLBlock] at h
termination_by body => sizeOf body

inductive LOut where
  | falls (locals : List Val)
  | returns (v : Val)
  | broke (locals : List Val)
  | continued (locals : List Val)
  | timeout (locals : List Val)
  deriving Repr

def LOutTyped (env : List Ty) (retTy : Ty) : LOut → Prop
  | .falls l => TypedVals l env
  | .returns v => valTy v = retTy
  | .broke l => TypedVals l env
  | .continued l => TypedVals l env
  | .timeout l => TypedVals l env

mutual
def evalLBlock : Nat → List Val → List LStmt → Option LOut
  | 0, locals, _ => some (.timeout locals)
  | _ + 1, locals, [] => some (.falls locals)
  | n + 1, locals, .set idx e :: rest =>
      match evalExpr locals e with
      | none => none
      | some v =>
          match setAt locals idx v with
          | none => none
          | some locals' => evalLBlock n locals' rest
  | _ + 1, locals, .ret e :: _ =>
      match evalExpr locals e with
      | none => none
      | some v => some (.returns v)
  | n + 1, locals, .ite c t e :: rest =>
      match evalExpr locals c with
      | some (.bool true) =>
          match evalLBlock n locals t with
          | some (.falls l') => evalLBlock n l' rest
          | some o => some o
          | none => none
      | some (.bool false) =>
          match evalLBlock n locals e with
          | some (.falls l') => evalLBlock n l' rest
          | some o => some o
          | none => none
      | _ => none
  | n + 1, locals, .loop c body :: rest =>
      evalLWhile n locals c body rest
  | _ + 1, locals, .brk :: _ => some (.broke locals)
  | _ + 1, locals, .cont :: _ => some (.continued locals)
termination_by fuel _ _ => fuel

def evalLWhile : Nat → List Val → Expr → List LStmt → List LStmt → Option LOut
  | 0, locals, _, _, _ => some (.timeout locals)
  | n + 1, locals, c, body, rest =>
      match evalExpr locals c with
      | some (.bool true) =>
          match evalLBlock n locals body with
          | some (.falls l') => evalLWhile n l' c body rest
          | some (.continued l') => evalLWhile n l' c body rest
          | some (.broke l') => evalLBlock n l' rest
          | some (.returns v) => some (.returns v)
          | some (.timeout l') => some (.timeout l')
          | none => none
      | some (.bool false) => evalLBlock n locals rest
      | _ => none
termination_by fuel _ _ _ _ => fuel
end

theorem evalLBlock_typed (fuel : Nat) :
    (∀ {depth : Nat} {env : List Ty} {retTy : Ty} {body : List LStmt},
      LBlockHasTy depth env retTy body →
      ∀ {locals : List Val} {out : LOut},
        TypedVals locals env →
        evalLBlock fuel locals body = some out →
        LOutTyped env retTy out) ∧
    (∀ {depth : Nat} {env : List Ty} {retTy : Ty} {c : Expr}
       {body rest : List LStmt},
      ExprHasTy env c .bool →
      LBlockHasTy (depth + 1) env retTy body →
      LBlockHasTy depth env retTy rest →
      ∀ {locals : List Val} {out : LOut},
        TypedVals locals env →
        evalLWhile fuel locals c body rest = some out →
        LOutTyped env retTy out) := by
  induction fuel with
  | zero =>
      constructor
      · intro depth env retTy body _ locals out hl hev
        simp only [evalLBlock, Option.some.injEq] at hev
        subst hev
        exact hl
      · intro depth env retTy c body rest _ _ _ locals out hl hev
        simp only [evalLWhile, Option.some.injEq] at hev
        subst hev
        exact hl
  | succ n ih =>
      constructor
      · intro depth env retTy body hbody
        cases hbody with
        | nil =>
            intro locals out hl hev
            simp only [evalLBlock, Option.some.injEq] at hev
            subst hev
            exact hl
        | @ret _ _ _ e he =>
            intro locals out hl hev
            obtain ⟨v, hv, hvty⟩ := evalExpr_typed he hl
            simp only [evalLBlock, hv, Option.some.injEq] at hev
            subst hev
            exact hvty
        | @set _ _ _ idx e rest ty henv he hrest =>
            intro locals out hl hev
            obtain ⟨v, hv, hvty⟩ := evalExpr_typed he hl
            obtain ⟨locals', hset, hl'⟩ := setAt_typed_some hl henv hvty
            simp only [evalLBlock, hv, hset] at hev
            exact ih.1 hrest hl' hev
        | @ite _ _ _ c t e rest hc ht he hrest =>
            intro locals out hl hev
            obtain ⟨vc, hvc, hvcTy⟩ := evalExpr_typed hc hl
            cases vc with
            | bool b =>
                cases b
                · simp only [evalLBlock, hvc] at hev
                  cases houtE : evalLBlock n locals e with
                  | none => simp [houtE] at hev
                  | some outE =>
                      simp only [houtE] at hev
                      cases outE with
                      | falls l' =>
                          have hl' : TypedVals l' env := by
                            have h := ih.1 he hl houtE
                            simpa [LOutTyped] using h
                          exact ih.1 hrest hl' hev
                      | returns v =>
                          simp only [Option.some.injEq] at hev
                          subst hev
                          exact ih.1 he hl houtE
                      | broke l' =>
                          simp only [Option.some.injEq] at hev
                          subst hev
                          exact ih.1 he hl houtE
                      | continued l' =>
                          simp only [Option.some.injEq] at hev
                          subst hev
                          exact ih.1 he hl houtE
                      | timeout l' =>
                          simp only [Option.some.injEq] at hev
                          subst hev
                          exact ih.1 he hl houtE
                · simp only [evalLBlock, hvc] at hev
                  cases houtT : evalLBlock n locals t with
                  | none => simp [houtT] at hev
                  | some outT =>
                      simp only [houtT] at hev
                      cases outT with
                      | falls l' =>
                          have hl' : TypedVals l' env := by
                            have h := ih.1 ht hl houtT
                            simpa [LOutTyped] using h
                          exact ih.1 hrest hl' hev
                      | returns v =>
                          simp only [Option.some.injEq] at hev
                          subst hev
                          exact ih.1 ht hl houtT
                      | broke l' =>
                          simp only [Option.some.injEq] at hev
                          subst hev
                          exact ih.1 ht hl houtT
                      | continued l' =>
                          simp only [Option.some.injEq] at hev
                          subst hev
                          exact ih.1 ht hl houtT
                      | timeout l' =>
                          simp only [Option.some.injEq] at hev
                          subst hev
                          exact ih.1 ht hl houtT
            | i32 | i64 | u32 | u64 => simp [valTy] at hvcTy
        | @loop _ _ _ c body rest hc hbody hrest =>
            intro locals out hl hev
            simp only [evalLBlock] at hev
            exact ih.2 hc hbody hrest hl hev
        | @brk _ _ _ rest hd hrest =>
            intro locals out hl hev
            simp only [evalLBlock, Option.some.injEq] at hev
            subst hev
            exact hl
        | @cont _ _ _ rest hd hrest =>
            intro locals out hl hev
            simp only [evalLBlock, Option.some.injEq] at hev
            subst hev
            exact hl
      · intro depth env retTy c body rest hc hbody hrest locals out hl hev
        simp only [evalLWhile] at hev
        obtain ⟨vc, hvc, hvcTy⟩ := evalExpr_typed hc hl
        cases vc with
        | bool b =>
            cases b
            · simp only [hvc] at hev
              exact ih.1 hrest hl hev
            · simp only [hvc] at hev
              cases hout : evalLBlock n locals body with
              | none => simp [hout] at hev
              | some outB =>
                  have houtTyped := ih.1 hbody hl hout
                  simp only [hout] at hev
                  cases outB with
                  | falls l' =>
                      exact ih.2 hc hbody hrest
                        (by simpa [LOutTyped] using houtTyped) hev
                  | continued l' =>
                      exact ih.2 hc hbody hrest
                        (by simpa [LOutTyped] using houtTyped) hev
                  | broke l' =>
                      exact ih.1 hrest
                        (by simpa [LOutTyped] using houtTyped) hev
                  | returns v =>
                      simp only [Option.some.injEq] at hev
                      subst hev
                      exact houtTyped
                  | timeout l' =>
                      simp only [Option.some.injEq] at hev
                      subst hev
                      exact houtTyped
        | i32 | i64 | u32 | u64 => simp [valTy] at hvcTy

/-! ### Executable loop checks -/

private def sumToThree : List LStmt :=
  [ .set 0 (.litI32 (BitVec.ofInt 32 0))
  , .set 1 (.litI32 (BitVec.ofInt 32 3))
  , .loop (.cmp .gt (.var 1) (.litI32 (BitVec.ofInt 32 0)))
      [ .set 0 (.binary .add (.var 0) (.var 1))
      , .set 1 (.binary .sub (.var 1) (.litI32 (BitVec.ofInt 32 1)))
      , .ite (.cmp .eq (.var 1) (.litI32 (BitVec.ofInt 32 1)))
          [.cont] [] ]
  , .ret (.var 0) ]

private def sumWithBreak : List LStmt :=
  [ .set 0 (.litI32 (BitVec.ofInt 32 0))
  , .set 1 (.litI32 (BitVec.ofInt 32 0))
  , .loop (.cmp .lt (.var 1) (.litI32 (BitVec.ofInt 32 10)))
      [ .set 1 (.binary .add (.var 1) (.litI32 (BitVec.ofInt 32 1)))
      , .set 0 (.binary .add (.var 0) (.var 1))
      , .ite (.cmp .eq (.var 1) (.litI32 (BitVec.ofInt 32 4)))
          [.brk] [] ]
  , .ret (.var 0) ]

#guard checkLBlock 0 [.i32, .i32] .i32 sumToThree = true
#guard checkLBlock 0 [.i32, .i32] .i32 sumWithBreak = true
#guard checkLBlock 0 [.i32] .i32 [.brk] = false
#guard checkLBlock 0 [.i32] .i32 [.cont] = false
#guard checkLBlock 0 [.i32] .i32 [.loop (.litBool true) [.brk]] = true

private def guardSumToThree : Bool :=
  match evalLBlock 50 [.i32 0, .i32 0]
      [ .set 0 (.litI32 0), .set 1 (.litI32 3)
      , .loop (.cmp .gt (.var 1) (.litI32 0))
          [ .set 0 (.binary .add (.var 0) (.var 1))
          , .set 1 (.binary .sub (.var 1) (.litI32 1))
          , .ite (.cmp .eq (.var 1) (.litI32 1)) [.cont] [] ]
      , .ret (.var 0) ] with
  | some (.returns (.i32 v)) => v.toInt = 6
  | _ => false
#guard guardSumToThree

private def guardSumWithBreak : Bool :=
  match evalLBlock 50 [.i32 0, .i32 0]
      [ .set 0 (.litI32 0), .set 1 (.litI32 0)
      , .loop (.cmp .lt (.var 1) (.litI32 10))
          [ .set 1 (.binary .add (.var 1) (.litI32 1))
          , .set 0 (.binary .add (.var 0) (.var 1))
          , .ite (.cmp .eq (.var 1) (.litI32 4)) [.brk] [] ]
      , .ret (.var 0) ] with
  | some (.returns (.i32 v)) => v.toInt = 10
  | _ => false
#guard guardSumWithBreak

private def guardLoopTimeout : Bool :=
  match evalLBlock 0 [] [.loop (.litBool true) []] with
  | some (.timeout _) => true
  | _ => false
#guard guardLoopTimeout

end Lore.SourceTypes
