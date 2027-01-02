import Safety

/-!
# SSA / register-IR model, executable semantics, and structural validator

This module models the register/SSA IR described by `src/ir/ssa.h` for the
scalar core value types (`bool`, `i32`, `i64`, `u32`, `u64`).  The C compiler
does not currently expose an SSA emission flag or an SSA JSON schema: SSA is an
internal IR built by `lang_ssa_build_module`/`lang_ssa_convert_function` in
`src/ir/ssa.c` and consumed by the direct backend.  This Lean module is
therefore a formal model of that register-IR shape, not a decoder for an
emitted SSA artifact and not a refinement of `src/ir/ssa.c`:

* typed virtual registers with parameters, straight-line register instructions
  (constants, copy, unary/binary/comparison, local/global load/store, and
  abstract typed calls), explicit block parameters (`phi`-like nodes carrying
  predecessor/value pairs), and explicit `jmp`/`brIf`/`ret` terminators;
* an executable block-step semantics with parallel phi evaluation on entry,
  explicit environment/local/global state, and an observation function with a
  fuel/step budget returning a value, trap, or timeout (`none`);
* an executable structural validator (`validateFunction`) checking unique
  block labels, unique virtual-register definitions, result/operand typing,
  local/global index/type consistency, well-formed predecessor lists for phi
  nodes, terminator target/type consistency, and absence of phi nodes in the
  entry block.

The machine-checked soundness results in this file are:

* `validateFunction_sound`: accepted functions satisfy `WellFormed`;
* `evalInstr_typed` / `runBody_typed`: a well-typed instruction/body preserves
  environment/local/global typing (or fails closed with `none`);
* `applyPhis_typed`: parallel phi entry preserves environment typing;
* `stepBlock_typed`: a well-formed function maps a well-typed block state to
  a well-typed returned/next state (or fails closed with `none`).

Out of scope / honest limits:
* no dominance analysis is performed by `validateFunction`; executable
  semantics fails closed (`none`) if a use is not present in the runtime
  environment, and the typing preservation theorem is conditional on the
  environment containing all declared virtual registers;
* calls use abstract deterministic oracles with a type-preservation premise,
  not interprocedural callee semantics;
* the model covers the scalar core value subset only; strings, aggregates,
  f64, narrow casts, traps metadata beyond abstract failure, liveness,
  interference, register allocation, spilling, and lowering to machine code
  are not modelled here.
-/

namespace Lore.SsaIr

open Lore.Semantics

/-- One register-IR operation.  Value-producing operations require a
destination register; store operations are effects with no destination. -/
inductive Op where
  | constBool (b : Bool)
  | constI32 (v : BitVec 32)
  | constI64 (v : BitVec 64)
  | constU32 (v : BitVec 32)
  | constU64 (v : BitVec 64)
  | copy (src : Nat) (ty : Ty)
  | unary (op : UnOp) (src : Nat) (ty : Ty)
  | binary (op : BinOp) (a b : Nat) (ty : Ty)
  | cmp (op : CmpOp) (a b : Nat) (ty : Ty)
  | loadLocal (idx : Nat) (ty : Ty)
  | storeLocal (idx : Nat) (src : Nat) (ty : Ty)
  | loadGlobal (idx : Nat) (ty : Ty)
  | storeGlobal (idx : Nat) (src : Nat) (ty : Ty)
  | call (f : Nat) (args : List Nat) (argTys : List Ty) (retTy : Ty)
  | callBuiltin (f : Nat) (args : List Nat) (argTys : List Ty) (retTy : Ty)
  deriving DecidableEq, Repr, Inhabited

/-- A straight-line register instruction with an optional destination. -/
structure Instr where
  dest : Option Nat
  op : Op
  deriving DecidableEq, Repr, Inhabited

/-- Explicit block terminators (`brIf` branches on a `bool` register). -/
inductive Term where
  | jmp (target : Nat)
  | brIf (cond : Nat) (thenTarget elseTarget : Nat)
  | ret (value : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- A phi-like block parameter: one incoming value register per predecessor
block label. -/
structure Phi where
  dest : Nat
  ty : Ty
  incoming : List (Nat × Nat)
  deriving DecidableEq, Repr, Inhabited

/-- One SSA basic block. -/
structure Block where
  label : Nat
  phis : List Phi
  body : List Instr
  term : Term
  deriving DecidableEq, Repr, Inhabited

/-- An SSA function over the scalar core value types. -/
structure Function where
  entry : Nat
  params : List (Nat × Ty)
  blocks : List Block
  localTys : List Ty
  globalTys : List Ty
  retTy : Ty
  deriving DecidableEq, Repr, Inhabited

/-- Abstract deterministic call/builtin oracles, matching the formal stack IR
convention. -/
structure Oracles where
  callFn : Nat → List Ty → Ty → List Val → Val
  builtinFn : Nat → List Ty → Ty → List Val → Val

/-- Static result type of a register operation.  `none` denotes an effectful
store operation or an operation with no defined result on the given type. -/
def resultTyOfOp : Op → Option Ty
  | .constBool _ => some .bool
  | .constI32 _ => some .i32
  | .constI64 _ => some .i64
  | .constU32 _ => some .u32
  | .constU64 _ => some .u64
  | .copy _ ty => some ty
  | .unary op _ ty => unaryResult op ty
  | .binary op _ _ ty => binaryResult op ty
  | .cmp op _ _ ty => cmpResult op ty
  | .loadLocal _ ty => some ty
  | .storeLocal _ _ _ => none
  | .loadGlobal _ ty => some ty
  | .storeGlobal _ _ _ => none
  | .call _ _ _ retTy => some retTy
  | .callBuiltin _ _ _ retTy => some retTy

/-- All virtual-register uses of an operation in source operand order. -/
def usesOfOp : Op → List Nat
  | .constBool _ | .constI32 _ | .constI64 _ | .constU32 _ | .constU64 _ => []
  | .copy src _ => [src]
  | .unary _ src _ => [src]
  | .binary _ a b _ => [a, b]
  | .cmp _ a b _ => [a, b]
  | .loadLocal _ _ => []
  | .storeLocal _ src _ => [src]
  | .loadGlobal _ _ => []
  | .storeGlobal _ src _ => [src]
  | .call _ args _ _ => args
  | .callBuiltin _ args _ _ => args

def listJoin {α : Type} : List (List α) → List α
  | [] => []
  | x :: xs => x ++ listJoin xs

def has (x : Nat) : List Nat → Bool
  | [] => false
  | y :: ys => if y = x then true else has x ys

theorem has_eq_true_iff (x : Nat) (xs : List Nat) :
    has x xs = true ↔ x ∈ xs := by
  induction xs with
  | nil => simp [has]
  | cons y ys ih =>
      by_cases h : y = x
      · subst h
        simp [has]
      · have hxy : x ≠ y := fun hx => h hx.symm
        simp [has, hxy, h, ih]

def nodupList : List Nat → Bool
  | [] => true
  | x :: xs => !(has x xs) && nodupList xs

theorem nodupList_tail {x : Nat} {xs : List Nat}
    (h : nodupList (x :: xs) = true) : nodupList xs = true := by
  simp [nodupList] at h
  exact h.2

theorem nodupList_head_not_mem {x : Nat} {xs : List Nat}
    (h : nodupList (x :: xs) = true) : x ∉ xs := by
  intro hx
  have hh : has x xs = true := (has_eq_true_iff x xs).mpr hx
  simp [nodupList, hh] at h

def findIncoming : List (Nat × Nat) → Nat → Option Nat
  | [], _ => none
  | (k, v) :: rest, pred => if k = pred then some v else findIncoming rest pred

theorem findIncoming_mem {xs : List (Nat × Nat)} {pred v : Nat}
    (h : findIncoming xs pred = some v) : (pred, v) ∈ xs := by
  induction xs with
  | nil => simp [findIncoming] at h
  | cons kv rest ih =>
      rcases kv with ⟨k, w⟩
      by_cases hk : k = pred
      · subst hk
        simp [findIncoming] at h
        simp [h]
      · simp [findIncoming, hk] at h
        exact List.mem_cons_of_mem _ (ih h)

theorem isSome_exists {α : Type} {o : Option α} (h : o.isSome = true) :
    ∃ x, o = some x := by
  cases o with
  | none => simp at h
  | some x => exact ⟨x, rfl⟩

theorem mem_listJoin {α : Type} {x : α} {ls : List (List α)} :
    x ∈ listJoin ls ↔ ∃ l ∈ ls, x ∈ l := by
  induction ls with
  | nil => simp [listJoin]
  | cons l rest ih =>
      simp only [listJoin, List.mem_append, ih, List.mem_cons]
      constructor
      · intro h
        cases h with
        | inl hx => exact ⟨l, Or.inl rfl, hx⟩
        | inr h => rcases h with ⟨l', hl', hx⟩
                   exact ⟨l', Or.inr hl', hx⟩
      · intro h
        rcases h with ⟨l', hl' | hl', hx⟩
        · subst hl'; exact Or.inl hx
        · exact Or.inr ⟨l', hl', hx⟩

def lookupTy : List (Nat × Ty) → Nat → Option Ty
  | [], _ => none
  | (v, ty) :: rest, x => if v = x then some ty else lookupTy rest x

def bodyDefs : List Instr → List (Nat × Ty)
  | [] => []
  | i :: rest =>
      (match i.dest, resultTyOfOp i.op with
        | some d, some ty => [(d, ty)]
        | _, _ => []) ++ bodyDefs rest

def blockDefs (b : Block) : List (Nat × Ty) :=
  b.phis.map (fun p => (p.dest, p.ty)) ++ bodyDefs b.body

def defsOf (fn : Function) : List (Nat × Ty) :=
  fn.params ++ listJoin (fn.blocks.map blockDefs)

theorem mem_bodyDefs_instr {body : List Instr} {ins : Instr} {d : Nat} {ty : Ty}
    (hins : ins ∈ body) (hd : ins.dest = some d)
    (hty : resultTyOfOp ins.op = some ty) : (d, ty) ∈ bodyDefs body := by
  induction body with
  | nil => cases hins
  | cons i rest ih =>
      simp only [List.mem_cons] at hins
      cases hins with
      | inl heq =>
          subst heq
          simp [bodyDefs, hd, hty]
      | inr htail =>
          simp [bodyDefs]
          right
          exact ih htail

theorem mem_blockDefs_phi {b : Block} {p : Phi} (hp : p ∈ b.phis) :
    (p.dest, p.ty) ∈ blockDefs b := by
  simp only [blockDefs, List.mem_append]
  left
  exact List.mem_map.mpr ⟨p, hp, rfl⟩

theorem mem_blockDefs_instr {b : Block} {ins : Instr} {d : Nat} {ty : Ty}
    (hins : ins ∈ b.body) (hd : ins.dest = some d)
    (hty : resultTyOfOp ins.op = some ty) : (d, ty) ∈ blockDefs b := by
  simp only [blockDefs, List.mem_append]
  right
  exact mem_bodyDefs_instr hins hd hty

theorem mem_defsOf_block {fn : Function} {b : Block} (hb : b ∈ fn.blocks) :
    ∀ x ∈ blockDefs b, x ∈ defsOf fn := by
  intro x hx
  simp only [defsOf, List.mem_append]
  right
  rw [mem_listJoin]
  exact ⟨blockDefs b, List.mem_map.mpr ⟨b, hb, rfl⟩, hx⟩

def findBlock? (fn : Function) (label : Nat) : Option Block :=
  fn.blocks.find? (fun b => b.label == label)

def termSuccessors : Term → List Nat
  | .jmp target => [target]
  | .brIf _ t e => [t, e]
  | .ret _ => []

def predLabels (fn : Function) (label : Nat) : List Nat :=
  fn.blocks.filterMap (fun b =>
    if (termSuccessors b.term).contains label then some b.label else none)

def sameLabels (xs ys : List Nat) : Bool :=
  xs.all (fun x => ys.contains x) && ys.all (fun y => xs.contains y)

def argsTyped (lookup : Nat → Option Ty) : List Nat → List Ty → Bool
  | [], [] => true
  | a :: as, t :: ts => lookup a == some t && argsTyped lookup as ts
  | _, _ => false

/-- Operand/local/global/call-argument type check for one operation. -/
def opTyped (fn : Function) (lookup : Nat → Option Ty) : Op → Bool
  | .constBool _ | .constI32 _ | .constI64 _ | .constU32 _ | .constU64 _ => true
  | .copy src ty => lookup src == some ty
  | .unary op src ty =>
      lookup src == some ty && (unaryResult op ty).isSome
  | .binary op a b ty =>
      lookup a == some ty && lookup b == some ty && (binaryResult op ty).isSome
  | .cmp op a b ty =>
      lookup a == some ty && lookup b == some ty && (cmpResult op ty).isSome
  | .loadLocal idx ty => fn.localTys[idx]? == some ty
  | .storeLocal idx src ty =>
      fn.localTys[idx]? == some ty && lookup src == some ty
  | .loadGlobal idx ty => fn.globalTys[idx]? == some ty
  | .storeGlobal idx src ty =>
      fn.globalTys[idx]? == some ty && lookup src == some ty
  | .call _ args argTys _ => argsTyped lookup args argTys
  | .callBuiltin _ args argTys _ => argsTyped lookup args argTys

def destConsistent (i : Instr) : Bool :=
  match resultTyOfOp i.op with
  | some _ => i.dest.isSome
  | none => i.dest.isNone

def noSelfUse (i : Instr) : Bool :=
  match i.dest with
  | some d => !(usesOfOp i.op).contains d
  | none => true

def instrOk (fn : Function) (lookup : Nat → Option Ty) (i : Instr) : Bool :=
  destConsistent i && noSelfUse i && opTyped fn lookup i.op

def phiIncomingTyped (lookup : Nat → Option Ty) (p : Phi) : Bool :=
  p.incoming.all (fun kv => lookup kv.2 == some p.ty)

def phiPredOk (fn : Function) (b : Block) (p : Phi) : Bool :=
  let ins := p.incoming.map (fun kv => kv.1)
  nodupList ins && sameLabels ins (predLabels fn b.label)

def termOk (fn : Function) (lookup : Nat → Option Ty) : Term → Bool
  | .jmp target => (findBlock? fn target).isSome
  | .brIf cond t e =>
      lookup cond == some .bool &&
        (findBlock? fn t).isSome && (findBlock? fn e).isSome
  | .ret value => lookup value == some fn.retTy

def entryNoPhis (fn : Function) : Bool :=
  match findBlock? fn fn.entry with
  | some b => b.phis.isEmpty
  | none => false

/-- Executable fail-closed structural validator. -/
def checkFunction (fn : Function) : Bool :=
  nodupList (fn.blocks.map (fun b => b.label)) &&
  entryNoPhis fn &&
  nodupList ((defsOf fn).map Prod.fst) &&
  fn.blocks.all (fun b =>
    b.phis.all (fun p =>
      phiPredOk fn b p &&
      phiIncomingTyped (lookupTy (defsOf fn)) p) &&
    b.body.all (instrOk fn (lookupTy (defsOf fn))) &&
    termOk fn (lookupTy (defsOf fn)) b.term)

/-- Structural well-formedness of the SSA function (no dominance relation is
included; see the module scope note). -/
def WellFormed (fn : Function) : Prop :=
  checkFunction fn = true

def validateFunction (fn : Function) : Except String Unit :=
  if checkFunction fn then
    .ok ()
  else
    .error "SSA function failed structural/type validation"

theorem validateFunction_sound {fn : Function}
    (h : validateFunction fn = .ok ()) : WellFormed fn := by
  unfold validateFunction at h
  by_cases hc : checkFunction fn = true
  · exact hc
  · simp [hc] at h

/-! ## Executable semantics -/

/-- Runtime virtual-register environment. -/
abbrev Env := Nat → Option Val

def Env.set (env : Env) (v : Nat) (val : Val) : Env :=
  fun x => if x = v then some val else env x

/-- Environment typing relative to a register definition table. -/
def EnvTyped (defs : List (Nat × Ty)) (env : Env) : Prop :=
  ∀ v ty, lookupTy defs v = some ty → ∃ val, env v = some val ∧ valTy val = ty

theorem lookupTy_cons_self (v : Nat) (ty : Ty) (rest : List (Nat × Ty)) :
    lookupTy ((v, ty) :: rest) v = some ty := by
  simp [lookupTy]

theorem lookupTy_cons_other {v x : Nat} {ty : Ty} {rest : List (Nat × Ty)}
    (h : v ≠ x) : lookupTy ((v, ty) :: rest) x = lookupTy rest x := by
  simp [lookupTy, h]

theorem lookupTy_nodup_unique {defs : List (Nat × Ty)}
    (hn : nodupList (defs.map Prod.fst) = true) {v : Nat} {t1 t2 : Ty}
    (h1 : lookupTy defs v = some t1) (h2 : lookupTy defs v = some t2) :
    t1 = t2 := by
  induction defs with
  | nil => simp [lookupTy] at h1
  | cons p rest ih =>
      rcases p with ⟨w, ty⟩
      simp only [List.map_cons] at hn
      by_cases hw : w = v
      · subst hw
        simp [lookupTy] at h1 h2
        exact h1.symm.trans h2
      · simp [lookupTy, hw] at h1 h2
        exact ih (nodupList_tail hn) h1 h2

theorem lookupTy_of_mem_nodup {defs : List (Nat × Ty)}
    (hn : nodupList (defs.map Prod.fst) = true) {v : Nat} {ty : Ty}
    (hm : (v, ty) ∈ defs) : lookupTy defs v = some ty := by
  induction defs with
  | nil => cases hm
  | cons p rest ih =>
      rcases p with ⟨w, t⟩
      simp only [List.map_cons] at hn
      simp only [List.mem_cons] at hm
      rcases hm with hhead | htail
      · cases hhead
        simp [lookupTy]
      · have hwv : w ≠ v := by
          intro hEq
          have hm : v ∈ rest.map Prod.fst :=
            List.mem_map.mpr ⟨(v, ty), htail, rfl⟩
          rw [← hEq] at hm
          exact nodupList_head_not_mem hn hm
        simp [lookupTy, hwv]
        exact ih (nodupList_tail hn) htail

theorem EnvTyped.set_preserves {defs : List (Nat × Ty)} {env : Env}
    (hT : EnvTyped defs env) {d : Nat} {ty : Ty}
    (hl : lookupTy defs d = some ty) {val : Val} (hv : valTy val = ty) :
    EnvTyped defs (env.set d val) := by
  intro v t hget
  by_cases hvd : v = d
  · subst hvd
    have hty : ty = t := by
      rw [hl] at hget
      simp at hget
      exact hget
    exact ⟨val, by simp [Env.set], by rw [← hty]; exact hv⟩
  · obtain ⟨val', hval', hty'⟩ := hT v t hget
    refine ⟨val', ?_, hty'⟩
    simp [Env.set, hvd, hval']

/-- A state environment is typed over every declared register definition. -/
def MachineTyped (fn : Function) (env : Env) (locals globals : List Val) : Prop :=
  EnvTyped (defsOf fn) env ∧
  TypedVals locals fn.localTys ∧
  TypedVals globals fn.globalTys

/-- Evaluate a list of register operands in source order. -/
def evalUses (env : Env) : List Nat → Option (List Val)
  | [] => some []
  | v :: vs =>
      match env v, evalUses env vs with
      | some x, some xs => some (x :: xs)
      | _, _ => none

/-- Collect phi assignments in parallel: all right-hand sides are read from
the incoming environment before any destinations are written. -/
def collectPhis (env : Env) (pred : Nat) : List Phi → Option (List (Nat × Val))
  | [] => some []
  | p :: ps =>
      match findIncoming p.incoming pred with
      | none => none
      | some src =>
          match env src with
          | none => none
          | some v =>
              match collectPhis env pred ps with
              | none => none
              | some assigns => some ((p.dest, v) :: assigns)

def applyAssigns (env : Env) : List (Nat × Val) → Env
  | [] => env
  | (d, v) :: rest => applyAssigns (env.set d v) rest

def applyPhis (env : Env) (pred : Nat) (phis : List Phi) : Option Env :=
  match collectPhis env pred phis with
  | none => none
  | some assigns => some (applyAssigns env assigns)

def applyPhisEntry (env : Env) (pred : Option Nat) (phis : List Phi) : Option Env :=
  match phis with
  | [] => some env
  | _ => match pred with
    | some p => applyPhis env p phis
    | none => none

/-- Execute one register operation, returning its optional result value and
the updated locals/globals (value-producing operations return `some`). -/
def execOp (oracles : Oracles) (env : Env) (locals globals : List Val) :
    Op → Option (Option Val × List Val × List Val)
  | .constBool b => some (some (.bool b), locals, globals)
  | .constI32 v => some (some (.i32 v), locals, globals)
  | .constI64 v => some (some (.i64 v), locals, globals)
  | .constU32 v => some (some (.u32 v), locals, globals)
  | .constU64 v => some (some (.u64 v), locals, globals)
  | .copy src _ =>
      match env src with
      | some v => some (some v, locals, globals)
      | none => none
  | .unary op src _ =>
      match env src with
      | some v =>
          match evalUnary op v with
          | some w => some (some w, locals, globals)
          | none => none
      | none => none
  | .binary op a b _ =>
      match env a, env b with
      | some va, some vb =>
          match evalBinary op va vb with
          | some w => some (some w, locals, globals)
          | none => none
      | _, _ => none
  | .cmp op a b _ =>
      match env a, env b with
      | some va, some vb =>
          match evalCmp op va vb with
          | some w => some (some w, locals, globals)
          | none => none
      | _, _ => none
  | .loadLocal idx _ =>
      match locals[idx]? with
      | some v => some (some v, locals, globals)
      | none => none
  | .storeLocal idx src _ =>
      match env src with
      | some v =>
          match setAt locals idx v with
          | some locals' => some (none, locals', globals)
          | none => none
      | none => none
  | .loadGlobal idx _ =>
      match globals[idx]? with
      | some v => some (some v, locals, globals)
      | none => none
  | .storeGlobal idx src _ =>
      match env src with
      | some v =>
          match setAt globals idx v with
          | some globals' => some (none, locals, globals')
          | none => none
      | none => none
  | .call f args argTys retTy =>
      match evalUses env args with
      | some vals => some (some (oracles.callFn f argTys retTy vals), locals, globals)
      | none => none
  | .callBuiltin f args argTys retTy =>
      match evalUses env args with
      | some vals =>
          some (some (oracles.builtinFn f argTys retTy vals), locals, globals)
      | none => none

def execInstr (oracles : Oracles) (env : Env) (locals globals : List Val)
    (ins : Instr) : Option (Env × List Val × List Val) :=
  match execOp oracles env locals globals ins.op with
  | none => none
  | some (res?, locals', globals') =>
      match ins.dest, res? with
      | none, none => some (env, locals', globals')
      | some d, some v => some (env.set d v, locals', globals')
      | _, _ => none

def runBody (oracles : Oracles) (env : Env) :
    List Instr → List Val → List Val → Option (Env × List Val × List Val)
  | [], locals, globals => some (env, locals, globals)
  | ins :: rest, locals, globals =>
      match execInstr oracles env locals globals ins with
      | none => none
      | some (env', locals', globals') =>
          runBody oracles env' rest locals' globals'

/-- Program outcome observable at the block-step level. -/
inductive Outcome where
  | returned (v : Val)
  | trapped
  deriving DecidableEq, Repr

/-- Execution state: a block entry with its predecessor label, or a halted
result.  Stuck/faulting states are represented by `none` from `stepBlock`. -/
inductive State where
  | entering (pred : Option Nat) (label : Nat) (env : Env)
      (locals globals : List Val)
  | returned (v : Val)
  | trapped

/-- Execute one whole block: parallel phi entry, straight-line body, and
terminator. -/
def stepBlock (oracles : Oracles) (fn : Function) : State → Option State
  | .returned v => some (.returned v)
  | .trapped => some (.trapped)
  | .entering pred label env locals globals =>
      match findBlock? fn label with
      | none => none
      | some b =>
          match applyPhisEntry env pred b.phis with
          | none => none
          | some env1 =>
              match runBody oracles env1 b.body locals globals with
              | none => none
              | some (env2, locals2, globals2) =>
                  match b.term with
                  | .ret value =>
                      match env2 value with
                      | some v => some (.returned v)
                      | none => none
                  | .jmp target =>
                      some (.entering (some b.label) target env2 locals2 globals2)
                  | .brIf cond t e =>
                      match env2 cond with
                      | some (.bool true) =>
                          some (.entering (some b.label) t env2 locals2 globals2)
                      | some (.bool false) =>
                          some (.entering (some b.label) e env2 locals2 globals2)
                      | _ => none

/-- Observe a function from its entry block (with no predecessor label,
parameters loaded into the environment by the caller) for at most `fuel`
block steps. -/
def observeFuel (oracles : Oracles) (fn : Function) :
    Nat → State → Option Outcome
  | 0, _ => none
  | _ + 1, .returned v => some (.returned v)
  | _ + 1, .trapped => some .trapped
  | n + 1, st =>
      match stepBlock oracles fn st with
      | none => some .trapped
      | some st' => observeFuel oracles fn n st'

/-! ## Executable structural checks -/

def addFn : Function :=
  { entry := 0
    params := [(0, .i32), (1, .i32)]
    blocks :=
      [ { label := 0
          phis := []
          body :=
            [ { dest := some 2, op := .binary .add 0 1 .i32 } ]
          term := .ret 2 } ]
    localTys := []
    globalTys := []
    retTy := .i32 }

#guard checkFunction addFn = true

def addOracles : Oracles :=
  { callFn := fun _ _ retTy _ =>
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

def addInitialEnv : Env
  | 0 => some (.i32 (BitVec.ofInt 32 2))
  | 1 => some (.i32 (BitVec.ofInt 32 3))
  | _ => none

#guard observeFuel addOracles addFn 2
    (.entering none 0 addInitialEnv [] []) =
  some (.returned (.i32 (BitVec.ofInt 32 5)))

-- Duplicate definition of vreg 2 is rejected.
def dupDefFn : Function :=
  { addFn with
    blocks :=
      [ { label := 0
          phis := []
          body :=
            [ { dest := some 2, op := .binary .add 0 1 .i32 }
            , { dest := some 2, op := .binary .add 0 1 .i32 } ]
          term := .ret 2 } ] }

#guard checkFunction dupDefFn = false

-- Type mismatch in a binary operand is rejected.
def badTypeFn : Function :=
  { addFn with
    blocks :=
      [ { label := 0
          phis := []
          body :=
            [ { dest := some 2, op := .binary .add 0 1 .i64 } ]
          term := .ret 2 } ] }

#guard checkFunction badTypeFn = false

-- A phi node requires one incoming entry per predecessor and matching types.
def diamondFn : Function :=
  { entry := 0
    params := [(0, .bool)]
    blocks :=
      [ { label := 0
          phis := []
          body := []
          term := .brIf 0 1 2 }
      , { label := 1
          phis := []
          body := [ { dest := some 1, op := .constI32 (BitVec.ofInt 32 10) } ]
          term := .jmp 3 }
      , { label := 2
          phis := []
          body := [ { dest := some 2, op := .constI32 (BitVec.ofInt 32 20) } ]
          term := .jmp 3 }
      , { label := 3
          phis := [ { dest := 3, ty := .i32, incoming := [(1, 1), (2, 2)] } ]
          body := []
          term := .ret 3 } ]
    localTys := []
    globalTys := []
    retTy := .i32 }

#guard checkFunction diamondFn = true

def trueEnv : Env
  | 0 => some (.bool true)
  | _ => none
def falseEnv : Env
  | 0 => some (.bool false)
  | _ => none

#guard observeFuel addOracles diamondFn 4
    (.entering none 0 trueEnv [] []) =
  some (.returned (.i32 (BitVec.ofInt 32 10)))

#guard observeFuel addOracles diamondFn 4
    (.entering none 0 falseEnv [] []) =
  some (.returned (.i32 (BitVec.ofInt 32 20)))

-- Missing predecessor in a phi is rejected.
def badPhiFn : Function :=
  { diamondFn with
    blocks :=
      [ { label := 0, phis := [], body := [], term := .brIf 0 1 2 }
      , { label := 1, phis := [],
          body := [ { dest := some 1, op := .constI32 (BitVec.ofInt 32 10) } ],
          term := .jmp 3 }
      , { label := 2, phis := [],
          body := [ { dest := some 2, op := .constI32 (BitVec.ofInt 32 20) } ],
          term := .jmp 3 }
      , { label := 3, phis := [ { dest := 3, ty := .i32, incoming := [(1, 1)] } ],
          body := [], term := .ret 3 } ] }

#guard checkFunction badPhiFn = false

-- Entry phi nodes are rejected.
def entryPhiFn : Function :=
  { addFn with
    blocks :=
      [ { label := 0
          phis := [ { dest := 3, ty := .i32, incoming := [(0, 0)] } ]
          body := [ { dest := some 2, op := .binary .add 0 1 .i32 } ]
          term := .ret 2 } ] }

#guard checkFunction entryPhiFn = false

-- An out-of-range terminator target is rejected.
def badTargetFn : Function :=
  { addFn with
    blocks :=
      [ { label := 0, phis := [], body := [], term := .jmp 9 } ] }

#guard checkFunction badTargetFn = false

-- Local store/load typing is checked against the local type table.
def localStoreFn : Function :=
  { entry := 0
    params := [(0, .i32)]
    blocks :=
      [ { label := 0
          phis := []
          body :=
            [ { dest := none, op := .storeLocal 0 0 .i32 }
            , { dest := some 1, op := .loadLocal 0 .i32 } ]
          term := .ret 1 } ]
    localTys := [.i32]
    globalTys := []
    retTy := .i32 }

#guard checkFunction localStoreFn = true

#guard observeFuel addOracles localStoreFn 2
    (.entering none 0 addInitialEnv [.i32 (BitVec.ofInt 32 0)] []) =
  some (.returned (.i32 (BitVec.ofInt 32 2)))

def badLocalFn : Function :=
  { localStoreFn with localTys := [.i64] }

#guard checkFunction badLocalFn = false

-- Failed execution (missing operand in environment) fails closed as a trap.
def missingEnv : Env := fun _ => none

#guard observeFuel addOracles addFn 2 (.entering none 0 missingEnv [] []) =
  some .trapped

/-! ## Machine-checked typing preservation -/

/-- Typing preservation for an argument list under a typed environment. -/
theorem evalUses_typed' {defs : List (Nat × Ty)} {env : Env}
    (hT : EnvTyped defs env) {args : List Nat} {tys : List Ty}
    {vals : List Val} (h : evalUses env args = some vals)
    (hargs : argsTyped (lookupTy defs) args tys = true) :
    TypedVals vals tys := by
  induction args generalizing tys vals with
  | nil =>
      cases tys with
      | nil => simp [evalUses] at h; subst h; exact TypedVals.nil
      | cons t ts => simp [argsTyped] at hargs
  | cons a as ih =>
      cases tys with
      | nil => simp [argsTyped] at hargs
      | cons t ts =>
          simp only [argsTyped, Bool.and_eq_true, beq_iff_eq] at hargs
          obtain ⟨ha, has⟩ := hargs
          unfold evalUses at h
          cases hval : env a with
          | none => simp [hval] at h
          | some x =>
              cases hrest : evalUses env as with
              | none => simp [hval, hrest] at h
              | some xs =>
                  simp [hval, hrest] at h
                  subst h
                  have hx : valTy x = t := by
                    obtain ⟨vx, hvx, htx⟩ := hT a t ha
                    rw [hval] at hvx
                    simp at hvx
                    subst hvx
                    exact htx
                  exact TypedVals.cons hx (ih hrest has)

/-- Typing preservation for one register operation. -/
theorem execOp_typed {oracles : Oracles} {fn : Function}
    (hO : (∀ f argTys retTy vals, TypedVals vals argTys →
        valTy (oracles.callFn f argTys retTy vals) = retTy) ∧
      (∀ f argTys retTy vals, TypedVals vals argTys →
        valTy (oracles.builtinFn f argTys retTy vals) = retTy))
    {env : Env} {locals globals : List Val} {op : Op}
    (hl : EnvTyped (defsOf fn) env)
    (hlo : TypedVals locals fn.localTys)
    (hgl : TypedVals globals fn.globalTys)
    (hop : opTyped fn (lookupTy (defsOf fn)) op = true)
    {res? : Option Val} {locals' globals' : List Val}
    (he : execOp oracles env locals globals op =
      some (res?, locals', globals')) :
    (match res? with
      | some v => ∃ ty, resultTyOfOp op = some ty ∧ valTy v = ty
      | none => resultTyOfOp op = none) ∧
    TypedVals locals' fn.localTys ∧
    TypedVals globals' fn.globalTys := by
  cases op with
  | constBool b =>
      simp [execOp] at he; rcases he with ⟨rfl, rfl, rfl⟩
      exact ⟨⟨.bool, rfl, rfl⟩, hlo, hgl⟩
  | constI32 v =>
      simp [execOp] at he; rcases he with ⟨rfl, rfl, rfl⟩
      exact ⟨⟨.i32, rfl, rfl⟩, hlo, hgl⟩
  | constI64 v =>
      simp [execOp] at he; rcases he with ⟨rfl, rfl, rfl⟩
      exact ⟨⟨.i64, rfl, rfl⟩, hlo, hgl⟩
  | constU32 v =>
      simp [execOp] at he; rcases he with ⟨rfl, rfl, rfl⟩
      exact ⟨⟨.u32, rfl, rfl⟩, hlo, hgl⟩
  | constU64 v =>
      simp [execOp] at he; rcases he with ⟨rfl, rfl, rfl⟩
      exact ⟨⟨.u64, rfl, rfl⟩, hlo, hgl⟩
  | copy src ty =>
      simp only [opTyped, beq_iff_eq] at hop
      unfold execOp at he
      cases hv : env src with
      | none => simp [hv] at he
      | some v =>
          simp [hv] at he
          rcases he with ⟨rfl, rfl, rfl⟩
          obtain ⟨val, hval, hty⟩ := hl src ty hop
          simp [hv] at hval
          subst hval
          exact ⟨⟨ty, rfl, hty⟩, hlo, hgl⟩
  | unary op src ty =>
      simp only [opTyped, Bool.and_eq_true, beq_iff_eq] at hop
      obtain ⟨hsrc, hres⟩ := hop
      unfold execOp at he
      cases hv : env src with
      | none => simp [hv] at he
      | some v =>
          cases hu : evalUnary op v with
          | none => simp [hv, hu] at he
          | some w =>
              simp [hv, hu] at he
              rcases he with ⟨rfl, rfl, rfl⟩
              obtain ⟨val, hval, hty⟩ := hl src ty hsrc
              simp [hv] at hval
              subst hval
              obtain ⟨rty, hrr⟩ := isSome_exists hres
              obtain ⟨w', hw', hwty⟩ := evalUnary_spec hty hrr
              simp [hu] at hw'
              subst hw'
              exact ⟨⟨rty, by simp [resultTyOfOp, hrr], hwty⟩, hlo, hgl⟩
  | binary op a b ty =>
      simp only [opTyped, Bool.and_eq_true, beq_iff_eq] at hop
      obtain ⟨⟨ha, hb⟩, hres⟩ := hop
      unfold execOp at he
      cases hva : env a with
      | none => simp [hva] at he
      | some va =>
          cases hvb : env b with
          | none => simp [hva, hvb] at he
          | some vb =>
              cases hr : evalBinary op va vb with
              | none => simp [hva, hvb, hr] at he
              | some w =>
                  simp [hva, hvb, hr] at he
                  rcases he with ⟨rfl, rfl, rfl⟩
                  obtain ⟨x, hx, hxt⟩ := hl a ty ha
                  simp [hva] at hx; subst hx
                  obtain ⟨y, hy, hyt⟩ := hl b ty hb
                  simp [hvb] at hy; subst hy
                  obtain ⟨rty, hrr⟩ := isSome_exists hres
                  obtain ⟨w', hw', hwty⟩ := evalBinary_spec hxt hyt hrr
                  simp [hr] at hw'
                  subst hw'
                  exact ⟨⟨rty, by simp [resultTyOfOp, hrr], hwty⟩, hlo, hgl⟩
  | cmp op a b ty =>
      simp only [opTyped, Bool.and_eq_true, beq_iff_eq] at hop
      obtain ⟨⟨ha, hb⟩, hres⟩ := hop
      unfold execOp at he
      cases hva : env a with
      | none => simp [hva] at he
      | some va =>
          cases hvb : env b with
          | none => simp [hva, hvb] at he
          | some vb =>
              cases hr : evalCmp op va vb with
              | none => simp [hva, hvb, hr] at he
              | some w =>
                  simp [hva, hvb, hr] at he
                  rcases he with ⟨rfl, rfl, rfl⟩
                  obtain ⟨x, hx, hxt⟩ := hl a ty ha
                  simp [hva] at hx; subst hx
                  obtain ⟨y, hy, hyt⟩ := hl b ty hb
                  simp [hvb] at hy; subst hy
                  obtain ⟨rty, hrr⟩ := isSome_exists hres
                  obtain ⟨w', hw', hwty⟩ := evalCmp_spec hxt hyt hrr
                  simp [hr] at hw'
                  subst hw'
                  exact ⟨⟨rty, by simp [resultTyOfOp, hrr], hwty⟩, hlo, hgl⟩
  | loadLocal idx ty =>
      simp only [opTyped, beq_iff_eq] at hop
      unfold execOp at he
      cases hget : locals[idx]? with
      | none => simp [hget] at he
      | some v =>
          simp [hget] at he
          rcases he with ⟨rfl, rfl, rfl⟩
          obtain ⟨vv, hvv, hty⟩ := TypedVals.get?_val hlo hop
          simp [hget] at hvv; subst hvv
          exact ⟨⟨ty, rfl, hty⟩, hlo, hgl⟩
  | storeLocal idx src ty =>
      simp only [opTyped, Bool.and_eq_true, beq_iff_eq] at hop
      obtain ⟨hidx, hsrc⟩ := hop
      unfold execOp at he
      cases hv : env src with
      | none => simp [hv] at he
      | some v =>
          cases hs : setAt locals idx v with
          | none => simp [hv, hs] at he
          | some locals' =>
              simp [hv, hs] at he
              rcases he with ⟨rfl, rfl, rfl⟩
              obtain ⟨val, hval, hty⟩ := hl src ty hsrc
              simp [hv] at hval; subst hval
              obtain ⟨locals'', hset, hlo'⟩ := TypedVals.setAt_some hlo hidx hty
              simp [hs] at hset; subst hset
              exact ⟨by simp [resultTyOfOp], hlo', hgl⟩
  | loadGlobal idx ty =>
      simp only [opTyped, beq_iff_eq] at hop
      unfold execOp at he
      cases hget : globals[idx]? with
      | none => simp [hget] at he
      | some v =>
          simp [hget] at he
          rcases he with ⟨rfl, rfl, rfl⟩
          obtain ⟨vv, hvv, hty⟩ := TypedVals.get?_val hgl hop
          simp [hget] at hvv; subst hvv
          exact ⟨⟨ty, rfl, hty⟩, hlo, hgl⟩
  | storeGlobal idx src ty =>
      simp only [opTyped, Bool.and_eq_true, beq_iff_eq] at hop
      obtain ⟨hidx, hsrc⟩ := hop
      unfold execOp at he
      cases hv : env src with
      | none => simp [hv] at he
      | some v =>
          cases hs : setAt globals idx v with
          | none => simp [hv, hs] at he
          | some globals' =>
              simp [hv, hs] at he
              rcases he with ⟨rfl, rfl, rfl⟩
              obtain ⟨val, hval, hty⟩ := hl src ty hsrc
              simp [hv] at hval; subst hval
              obtain ⟨globals'', hset, hgl'⟩ := TypedVals.setAt_some hgl hidx hty
              simp [hs] at hset; subst hset
              exact ⟨by simp [resultTyOfOp], hlo, hgl'⟩
  | call f args argTys retTy =>
      simp only [opTyped] at hop
      unfold execOp at he
      cases hu : evalUses env args with
      | none => simp [hu] at he
      | some vals =>
          simp [hu] at he
          rcases he with ⟨rfl, rfl, rfl⟩
          have htv : TypedVals vals argTys := evalUses_typed' hl hu hop
          exact ⟨⟨retTy, rfl, hO.1 f argTys retTy vals htv⟩, hlo, hgl⟩
  | callBuiltin f args argTys retTy =>
      simp only [opTyped] at hop
      unfold execOp at he
      cases hu : evalUses env args with
      | none => simp [hu] at he
      | some vals =>
          simp [hu] at he
          rcases he with ⟨rfl, rfl, rfl⟩
          have htv : TypedVals vals argTys := evalUses_typed' hl hu hop
          exact ⟨⟨retTy, rfl, hO.2 f argTys retTy vals htv⟩, hlo, hgl⟩

/-! ## Block-step typing preservation for numbered registers -/

/-- Numbered restriction used for the final preservation theorem: every
declared register has a unique definition and the instruction destination is
present in the table. -/
theorem execInstr_typed' {oracles : Oracles} {fn : Function}
    (hO : (∀ f argTys retTy vals, TypedVals vals argTys →
        valTy (oracles.callFn f argTys retTy vals) = retTy) ∧
      (∀ f argTys retTy vals, TypedVals vals argTys →
        valTy (oracles.builtinFn f argTys retTy vals) = retTy))
    {env : Env} {locals globals : List Val} {ins : Instr}
    (hn : nodupList ((defsOf fn).map Prod.fst) = true)
    (hmem : ∀ d ty, ins.dest = some d → resultTyOfOp ins.op = some ty →
      (d, ty) ∈ defsOf fn)
    (hl : EnvTyped (defsOf fn) env)
    (hlo : TypedVals locals fn.localTys)
    (hgl : TypedVals globals fn.globalTys)
    (hok : instrOk fn (lookupTy (defsOf fn)) ins = true)
    {env' : Env} {locals' globals' : List Val}
    (he : execInstr oracles env locals globals ins =
      some (env', locals', globals')) :
    EnvTyped (defsOf fn) env' ∧
    TypedVals locals' fn.localTys ∧
    TypedVals globals' fn.globalTys := by
  simp only [instrOk, Bool.and_eq_true] at hok
  obtain ⟨⟨hdest, _hself⟩, hop⟩ := hok
  unfold execInstr at he
  cases ho : execOp oracles env locals globals ins.op with
  | none => rw [ho] at he; simp at he
  | some triple =>
      rcases triple with ⟨res?, loc1, glb1⟩
      rw [ho] at he
      obtain ⟨hres, hlo1, hgl1⟩ := execOp_typed hO hl hlo hgl hop ho
      cases hd : ins.dest with
      | none =>
          simp only [hd] at he
          cases res? with
          | none =>
              simp at he
              rcases he with ⟨rfl, rfl, rfl⟩
              exact ⟨hl, hlo1, hgl1⟩
          | some v => simp at he
      | some d =>
          cases hrt : resultTyOfOp ins.op with
          | none =>
              simp [destConsistent, hrt, hd] at hdest
          | some ty =>
              cases res? with
              | none => simp [hrt] at hres
              | some v =>
                  simp only [hd] at he
                  simp at he
                  rcases he with ⟨henv, hloc, hglb⟩
                  subst henv
                  subst hloc
                  subst hglb
                  have hvty : valTy v = ty := by
                    rcases hres with ⟨ty', hty', hvty'⟩
                    rw [hrt] at hty'
                    have heq : ty = ty' := Option.some.inj hty'
                    rw [← heq] at hvty'
                    exact hvty'
                  have hmem' : (d, ty) ∈ defsOf fn := hmem d ty hd hrt
                  have hlkd : lookupTy (defsOf fn) d = some ty :=
                    lookupTy_of_mem_nodup hn hmem'
                  exact ⟨EnvTyped.set_preserves hl hlkd hvty, hlo1, hgl1⟩

/-- A block body preserves typing when every instruction is well typed and its
destination is present in the definition table. -/
theorem runBody_typed {oracles : Oracles} {fn : Function}
    (hO : (∀ f argTys retTy vals, TypedVals vals argTys →
        valTy (oracles.callFn f argTys retTy vals) = retTy) ∧
      (∀ f argTys retTy vals, TypedVals vals argTys →
        valTy (oracles.builtinFn f argTys retTy vals) = retTy))
    (hn : nodupList ((defsOf fn).map Prod.fst) = true)
    (hbody : ∀ ins ∈ body, instrOk fn (lookupTy (defsOf fn)) ins = true ∧
      ∀ d ty, ins.dest = some d → resultTyOfOp ins.op = some ty →
        (d, ty) ∈ defsOf fn) :
    ∀ {env : Env} {locals globals : List Val} {env' : Env}
      {locals' globals' : List Val},
      EnvTyped (defsOf fn) env →
      TypedVals locals fn.localTys →
      TypedVals globals fn.globalTys →
      runBody oracles env body locals globals = some (env', locals', globals') →
      EnvTyped (defsOf fn) env' ∧
      TypedVals locals' fn.localTys ∧
      TypedVals globals' fn.globalTys := by
  induction body with
  | nil =>
      intro env locals globals env' locals' globals' hl hlo hgl h
      simp [runBody] at h
      rcases h with ⟨rfl, rfl, rfl⟩
      exact ⟨hl, hlo, hgl⟩
  | cons ins rest ih =>
      intro env locals globals env' locals' globals' hl hlo hgl h
      have hhead := hbody ins (by simp)
      have htail : ∀ x ∈ rest, instrOk fn (lookupTy (defsOf fn)) x = true ∧
          ∀ d ty, x.dest = some d → resultTyOfOp x.op = some ty →
            (d, ty) ∈ defsOf fn := by
        intro x hx
        exact hbody x (by simp [hx])
      simp only [runBody] at h
      cases hi : execInstr oracles env locals globals ins with
      | none => rw [hi] at h; simp at h
      | some triple =>
          rcases triple with ⟨env1, loc1, glb1⟩
          rw [hi] at h
          obtain ⟨hl1, hlo1, hgl1⟩ :=
            execInstr_typed' hO hn hhead.2 hl hlo hgl hhead.1 hi
          exact ih htail hl1 hlo1 hgl1 h

/-- Assignments produced by `collectPhis` are typed at each destination's
declared phi type. -/
theorem collectPhis_typed {defs : List (Nat × Ty)} {env : Env}
    (hl : EnvTyped defs env) {pred : Nat} {phis : List Phi}
    (hty : ∀ p ∈ phis, phiIncomingTyped (lookupTy defs) p = true)
    (hdst : ∀ p ∈ phis, lookupTy defs p.dest = some p.ty)
    {assigns : List (Nat × Val)}
    (h : collectPhis env pred phis = some assigns) :
    ∀ (d : Nat) (v : Val), (d, v) ∈ assigns →
      ∃ ty, lookupTy defs d = some ty ∧ valTy v = ty := by
  induction phis generalizing assigns with
  | nil =>
      simp [collectPhis] at h
      subst h
      intro d v hv
      cases hv
  | cons p ps ih =>
      have hp_in : phiIncomingTyped (lookupTy defs) p = true := hty p (by simp)
      have hp_dst : lookupTy defs p.dest = some p.ty := hdst p (by simp)
      simp only [phiIncomingTyped, List.all_eq_true] at hp_in
      unfold collectPhis at h
      cases hfind : findIncoming p.incoming pred with
      | none =>
          rw [hfind] at h
          simp at h
      | some src =>
          rw [hfind] at h
          dsimp only at h
          cases hv : env src with
          | none =>
              rw [hv] at h
              simp at h
          | some val =>
              rw [hv] at h
              dsimp only at h
              cases hrest : collectPhis env pred ps with
              | none =>
                  rw [hrest] at h
                  simp at h
              | some rest =>
                  rw [hrest] at h
                  dsimp only at h
                  have hEq : ((p.dest, val) :: rest) = assigns :=
                    Option.some.inj h
                  subst hEq
                  have hmem : (pred, src) ∈ p.incoming := findIncoming_mem hfind
                  have hkvty : lookupTy defs src = some p.ty := by
                    have hh := hp_in (pred, src) hmem
                    simpa using hh
                  have hvalty : valTy val = p.ty := by
                    obtain ⟨vv, hvv, htyv⟩ := hl src p.ty hkvty
                    rw [hv] at hvv
                    simp at hvv
                    subst hvv
                    exact htyv
                  intro d v hvmem
                  simp only [List.mem_cons] at hvmem
                  cases hvmem with
                  | inl heq =>
                      cases heq
                      exact ⟨p.ty, hp_dst, hvalty⟩
                  | inr htail =>
                      exact ih (fun q hq => hty q (by simp [hq]))
                        (fun q hq => hdst q (by simp [hq])) hrest d v htail

theorem applyAssigns_typed {defs : List (Nat × Ty)} {env : Env}
    (hl : EnvTyped defs env) {assigns : List (Nat × Val)}
    (ha : ∀ d v, (d, v) ∈ assigns →
      ∃ ty, lookupTy defs d = some ty ∧ valTy v = ty) :
    EnvTyped defs (applyAssigns env assigns) := by
  induction assigns generalizing env with
  | nil => exact hl
  | cons av rest ih =>
      rcases av with ⟨d, v⟩
      obtain ⟨ty, hlk, hvy⟩ := ha d v (by simp)
      have he := EnvTyped.set_preserves hl hlk hvy
      apply ih he
      intro d' v' hv'
      exact ha d' v' (by simp [hv'])

/-- Parallel phi entry preserves environment typing when all incoming values
are typed at the phi type and each destination is declared with that type. -/
theorem applyPhis_typed {defs : List (Nat × Ty)} {env : Env}
    (hl : EnvTyped defs env) {pred : Nat} {phis : List Phi}
    (hty : ∀ p ∈ phis, phiIncomingTyped (lookupTy defs) p = true)
    (hdest : ∀ p ∈ phis, lookupTy defs p.dest = some p.ty)
    {env' : Env} (h : applyPhis env pred phis = some env') :
    EnvTyped defs env' := by
  unfold applyPhis at h
  cases hc : collectPhis env pred phis with
  | none => rw [hc] at h; simp at h
  | some assigns =>
      rw [hc] at h
      have heq := Option.some.inj h
      subst heq
      exact applyAssigns_typed hl (collectPhis_typed hl hty hdest hc)


/-! ## Block-step preservation -/

/-- Typed call/builtin oracles preserve the declared result type. -/
def OraclesTyped (oracles : Oracles) : Prop :=
  (∀ f argTys retTy vals, TypedVals vals argTys →
      valTy (oracles.callFn f argTys retTy vals) = retTy) ∧
  (∀ f argTys retTy vals, TypedVals vals argTys →
      valTy (oracles.builtinFn f argTys retTy vals) = retTy)

/-- Typing invariant for executions states. -/
def StateTyped (fn : Function) : State → Prop
  | .entering _ label env locals globals =>
      (∃ b, findBlock? fn label = some b) ∧
      EnvTyped (defsOf fn) env ∧
      TypedVals locals fn.localTys ∧
      TypedVals globals fn.globalTys
  | .returned v => valTy v = fn.retTy
  | .trapped => True

theorem findBlock?_mem {fn : Function} {label : Nat} {b : Block}
    (h : findBlock? fn label = some b) : b ∈ fn.blocks := by
  unfold findBlock? at h
  exact List.mem_of_find?_eq_some h

theorem findBlock?_some_exists {fn : Function} {label : Nat}
    (h : (findBlock? fn label).isSome = true) : ∃ b, findBlock? fn label = some b := by
  cases hb : findBlock? fn label with
  | none => simp [hb] at h
  | some b => exact ⟨b, rfl⟩

theorem checkFunction_nodup {fn : Function} (h : WellFormed fn) :
    nodupList ((defsOf fn).map Prod.fst) = true := by
  unfold WellFormed at h
  unfold checkFunction at h
  simp only [Bool.and_eq_true] at h
  exact h.1.2

theorem checkFunction_block_props {fn : Function} (h : WellFormed fn)
    {b : Block} (hb : b ∈ fn.blocks) :
    (∀ p ∈ b.phis, phiIncomingTyped (lookupTy (defsOf fn)) p = true) ∧
    (∀ i ∈ b.body, instrOk fn (lookupTy (defsOf fn)) i = true) ∧
    termOk fn (lookupTy (defsOf fn)) b.term = true := by
  unfold WellFormed at h
  unfold checkFunction at h
  simp only [Bool.and_eq_true, List.all_eq_true] at h
  have hall := h.2 b hb
  simp only [Bool.and_eq_true, List.all_eq_true] at hall
  exact ⟨fun p hp => (hall.1.1 p hp).2, hall.1.2, hall.2⟩

theorem termOk_jmp {fn : Function} {lookup : Nat → Option Ty} {target : Nat}
    (h : termOk fn lookup (.jmp target) = true) :
    (findBlock? fn target).isSome = true := by
  simp [termOk] at h
  exact h

theorem termOk_brIf {fn : Function} {lookup : Nat → Option Ty}
    {cond t e : Nat} (h : termOk fn lookup (.brIf cond t e) = true) :
    lookup cond = some .bool ∧ (findBlock? fn t).isSome = true ∧
      (findBlock? fn e).isSome = true := by
  simp only [termOk, Bool.and_eq_true, beq_iff_eq] at h
  obtain ⟨⟨hc, ht⟩, he⟩ := h
  exact ⟨hc, ht, he⟩

theorem termOk_ret {fn : Function} {lookup : Nat → Option Ty} {value : Nat}
    (h : termOk fn lookup (.ret value) = true) :
    lookup value = some fn.retTy := by
  simp only [termOk, beq_iff_eq] at h
  exact h

theorem stepBlock_typed {oracles : Oracles} {fn : Function}
    (hWF : WellFormed fn) (hO : OraclesTyped oracles)
    {st st' : State} (hT : StateTyped fn st)
    (hs : stepBlock oracles fn st = some st') : StateTyped fn st' := by
  cases st with
  | returned v =>
      unfold stepBlock at hs
      simp at hs
      subst hs
      exact hT
  | trapped =>
      unfold stepBlock at hs
      simp at hs
      subst hs
      exact trivial
  | entering pred label env locals globals =>
      unfold StateTyped at hT
      obtain ⟨_, hl, hlo, hgl⟩ := hT
      unfold stepBlock at hs
      cases hb : findBlock? fn label with
      | none => simp [hb] at hs
      | some b =>
          simp only [hb] at hs
          have hbprops := checkFunction_block_props hWF (findBlock?_mem hb)
          obtain ⟨hphi_all, hbody_all, hterm_all⟩ := hbprops
          cases hp : applyPhisEntry env pred b.phis with
          | none => simp [hp] at hs
          | some env1 =>
              simp only [hp] at hs
              have hl1 : EnvTyped (defsOf fn) env1 := by
                cases hbp : b.phis with
                | nil =>
                    rw [hbp] at hp
                    simp only [applyPhisEntry] at hp
                    have heq := Option.some.inj hp
                    subst heq
                    exact hl
                | cons p ps =>
                    rw [hbp] at hp
                    simp only [applyPhisEntry] at hp
                    cases pred with
                    | none => simp at hp
                    | some pr =>
                        simp only at hp
                        have hpt : ∀ q ∈ p :: ps,
                            phiIncomingTyped (lookupTy (defsOf fn)) q = true := by
                          intro q hq
                          exact hphi_all q (by rw [hbp]; exact hq)
                        have hdst : ∀ q ∈ p :: ps,
                            lookupTy (defsOf fn) q.dest = some q.ty := by
                          intro q hq
                          have hmem0 : (q.dest, q.ty) ∈ blockDefs b :=
                            mem_blockDefs_phi (by rw [hbp]; exact hq)
                          have hmem1 : (q.dest, q.ty) ∈ defsOf fn :=
                            mem_defsOf_block (findBlock?_mem hb) _ hmem0
                          exact lookupTy_of_mem_nodup (checkFunction_nodup hWF) hmem1
                        exact applyPhis_typed hl hpt hdst hp
              cases hr : runBody oracles env1 b.body locals globals with
              | none => simp [hr] at hs
              | some triple =>
                  rcases triple with ⟨env2, loc2, glb2⟩
                  simp only [hr] at hs
                  have hbodyfacts : ∀ ins ∈ b.body,
                      instrOk fn (lookupTy (defsOf fn)) ins = true ∧
                      ∀ d ty, ins.dest = some d → resultTyOfOp ins.op = some ty →
                        (d, ty) ∈ defsOf fn := by
                    intro ins hins
                    refine ⟨hbody_all ins hins, ?_⟩
                    intro d ty hd hty
                    have hmem0 := mem_blockDefs_instr hins hd hty
                    exact mem_defsOf_block (findBlock?_mem hb) _ hmem0
                  obtain ⟨hl2, hlo2, hgl2⟩ :=
                    runBody_typed hO (checkFunction_nodup hWF) hbodyfacts hl1 hlo hgl hr
                  cases ht : b.term with
                  | ret value =>
                      simp only [ht] at hterm_all
                      have hget : lookupTy (defsOf fn) value = some fn.retTy :=
                        termOk_ret hterm_all
                      obtain ⟨v, hv, hvty⟩ := hl2 value fn.retTy hget
                      simp only [ht, hv] at hs
                      have heq := Option.some.inj hs
                      subst heq
                      exact hvty
                  | jmp target =>
                      simp only [ht] at hterm_all
                      have hsome : (findBlock? fn target).isSome = true :=
                        termOk_jmp hterm_all
                      obtain ⟨b', hb'⟩ := findBlock?_some_exists hsome
                      simp only [ht] at hs
                      have heq := Option.some.inj hs
                      subst heq
                      exact ⟨⟨b', hb'⟩, hl2, hlo2, hgl2⟩
                  | brIf cond t e =>
                      simp only [ht] at hterm_all
                      obtain ⟨hcond, htgt, hetgt⟩ := termOk_brIf hterm_all
                      obtain ⟨v, hv, hvty⟩ := hl2 cond .bool hcond
                      have hvbool : ∃ bb, v = .bool bb := by
                        cases v with
                        | bool b => exact ⟨b, rfl⟩
                        | i32 _ => simp [valTy] at hvty
                        | i64 _ => simp [valTy] at hvty
                        | u32 _ => simp [valTy] at hvty
                        | u64 _ => simp [valTy] at hvty
                      rcases hvbool with ⟨bb, rfl⟩
                      cases bb with
                      | true =>
                          obtain ⟨b', hb'⟩ := findBlock?_some_exists htgt
                          simp [ht, hv] at hs
                          subst hs
                          exact ⟨⟨b', hb'⟩, hl2, hlo2, hgl2⟩
                      | false =>
                          obtain ⟨b', hb'⟩ := findBlock?_some_exists hetgt
                          simp [ht, hv] at hs
                          subst hs
                          exact ⟨⟨b', hb'⟩, hl2, hlo2, hgl2⟩

end Lore.SsaIr
