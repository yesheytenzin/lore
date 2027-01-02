/-!
# Lore IR stack-machine core semantics

This file defines a self-contained, executable model of the typed stack-machine
core used by the Lore IR (`proofs/lean/IrJson.lean`).

Covered:
* Values of types `bool`, `i32`, `i64`, `u32`, `u64` (integers are `BitVec`s
  with modulo-width arithmetic, so overflow wraps).
* Constants, local/global load and store, unary/binary arithmetic, bitwise and
  shift operations, comparisons, `dup`/`pop`, labels/no-ops, direct and
  conditional jumps, `ret`, and abstract deterministic `call`/`callBuiltin`.
* A deterministic small-step transition relation on machine states, with
  explicit non-stuck behaviour for well-typed configurations (proved in
  `Safety.lean`).

Out of scope (modelled only abstractly here, or intentionally omitted):
* Aggregates (`struct`/`array`/`enum`/`box`/views), pointers/lvalues, strings,
  floats, casts, and memory allocation; those are in the real IR but are not
  needed for the stack-machine control-flow/type-safety core.
* Actual function bodies/call frames: `call` and `callBuiltin` invoke an
  abstract deterministic oracle whose type-safety is a well-formedness premise.
* Signed division/modulo and arithmetic-vs-logical right-shift distinction:
  integer binary ops use the unsigned `BitVec` operations here (comparisons do
  distinguish signed `i32`/`i64` from unsigned `u32`/`u64`).
* Runtime traps beyond returning `none` from a malformed untyped step; a
  well-typed program never reaches such a `none` (progress theorem).
- Linker/ABI details and code generation; see `Abi.lean` and `Backend.lean`.

This file duplicates the core definitions from `Semantics.lean` unchanged so
that both files can be checked standalone with `lean <file>.lean`; the rest of
the file proves type safety (progress/preservation) and representative
instruction corollaries.
-/

namespace Lore.Semantics

/-- Source-level stack-machine types. -/
inductive Ty where
  | bool
  | i32
  | i64
  | u32
  | u64
  deriving DecidableEq, Repr, Inhabited

/-- Runtime values.  Integer types use fixed-width bit vectors. -/
inductive Val where
  | bool (b : Bool)
  | i32 (v : BitVec 32)
  | i64 (v : BitVec 64)
  | u32 (v : BitVec 32)
  | u64 (v : BitVec 64)
  deriving DecidableEq, Repr

/-- The type of a runtime value. -/
def valTy : Val → Ty
  | .bool _ => .bool
  | .i32 _ => .i32
  | .i64 _ => .i64
  | .u32 _ => .u32
  | .u64 _ => .u64

inductive UnOp where
  | neg
  | not
  | bitnot
  deriving DecidableEq, Repr, Inhabited

inductive BinOp where
  | add
  | sub
  | mul
  | div
  | mod
  | bitand
  | bitor
  | bitxor
  | shl
  | shr
  deriving DecidableEq, Repr, Inhabited

inductive CmpOp where
  | eq
  | ne
  | lt
  | le
  | gt
  | ge
  deriving DecidableEq, Repr, Inhabited

/-- Static result type of a unary operation, when defined on the operand type. -/
def unaryResult : UnOp → Ty → Option Ty
  | .neg, .i32 => some .i32
  | .neg, .i64 => some .i64
  | .not, .bool => some .bool
  | .bitnot, .i32 => some .i32
  | .bitnot, .i64 => some .i64
  | .bitnot, .u32 => some .u32
  | .bitnot, .u64 => some .u64
  | _, _ => none

/-- Static result type of a binary arithmetic/bitwise operation. -/
def binaryResult : BinOp → Ty → Option Ty
  | _, .i32 => some .i32
  | _, .i64 => some .i64
  | _, .u32 => some .u32
  | _, .u64 => some .u64
  | _, .bool => none

/-- Static result type of a comparison; comparisons always produce `bool`. -/
def cmpResult : CmpOp → Ty → Option Ty
  | .eq, _ => some .bool
  | .ne, _ => some .bool
  | .lt, .i32 => some .bool
  | .lt, .i64 => some .bool
  | .lt, .u32 => some .bool
  | .lt, .u64 => some .bool
  | .le, .i32 => some .bool
  | .le, .i64 => some .bool
  | .le, .u32 => some .bool
  | .le, .u64 => some .bool
  | .gt, .i32 => some .bool
  | .gt, .i64 => some .bool
  | .gt, .u32 => some .bool
  | .gt, .u64 => some .bool
  | .ge, .i32 => some .bool
  | .ge, .i64 => some .bool
  | .ge, .u32 => some .bool
  | .ge, .u64 => some .bool
  | _, _ => none

/-- Bit-vector binary operations. Division/modulo by zero totalizes to zero;
right shift is logical. -/
def bvBinary (op : BinOp) {n : Nat} (a b : BitVec n) : BitVec n :=
  match op with
  | .add => a + b
  | .sub => a - b
  | .mul => a * b
  | .div => if b.toNat = 0 then 0 else BitVec.udiv a b
  | .mod => if b.toNat = 0 then 0 else BitVec.umod a b
  | .bitand => a &&& b
  | .bitor => a ||| b
  | .bitxor => a ^^^ b
  | .shl => a <<< b.toNat
  | .shr => a >>> b.toNat

/-- Runtime unary operation. -/
def evalUnary : UnOp → Val → Option Val
  | .neg, .i32 a => some (.i32 (-a))
  | .neg, .i64 a => some (.i64 (-a))
  | .not, .bool b => some (.bool (!b))
  | .bitnot, .i32 a => some (.i32 (~~~a))
  | .bitnot, .i64 a => some (.i64 (~~~a))
  | .bitnot, .u32 a => some (.u32 (~~~a))
  | .bitnot, .u64 a => some (.u64 (~~~a))
  | _, _ => none

/-- Runtime binary operation. -/
def evalBinary (op : BinOp) : Val → Val → Option Val
  | .i32 a, .i32 b => some (.i32 (bvBinary op a b))
  | .i64 a, .i64 b => some (.i64 (bvBinary op a b))
  | .u32 a, .u32 b => some (.u32 (bvBinary op a b))
  | .u64 a, .u64 b => some (.u64 (bvBinary op a b))
  | _, _ => none

/-- Runtime equality on two values of the same type. -/
def valEq? : Val → Val → Option Bool
  | .bool a, .bool b => some (a == b)
  | .i32 a, .i32 b => some (a == b)
  | .i64 a, .i64 b => some (a == b)
  | .u32 a, .u32 b => some (a == b)
  | .u64 a, .u64 b => some (a == b)
  | _, _ => none

/-- Runtime ordering on two integers of the same type. -/
def valLt? : Val → Val → Option Bool
  | .i32 a, .i32 b => some (decide (a.toInt < b.toInt))
  | .i64 a, .i64 b => some (decide (a.toInt < b.toInt))
  | .u32 a, .u32 b => some (decide (a.toNat < b.toNat))
  | .u64 a, .u64 b => some (decide (a.toNat < b.toNat))
  | _, _ => none

/-- Runtime comparison operation. -/
def evalCmp (op : CmpOp) (a b : Val) : Option Val :=
  match op with
  | .eq => (valEq? a b).map Val.bool
  | .ne => (valEq? a b).map (fun x => Val.bool (!x))
  | .lt => (valLt? a b).map Val.bool
  | .le => (valLt? b a).map (fun x => Val.bool (!x))
  | .gt => (valLt? b a).map Val.bool
  | .ge => (valLt? a b).map (fun x => Val.bool (!x))

/-- Core instruction set.  Stack order is head = top of stack. -/
inductive Instr where
  | nop
  | label (id : Nat)
  | pushBool (b : Bool)
  | pushI32 (v : BitVec 32)
  | pushI64 (v : BitVec 64)
  | pushU32 (v : BitVec 32)
  | pushU64 (v : BitVec 64)
  | loadLocal (idx : Nat) (ty : Ty)
  | storeLocal (idx : Nat) (ty : Ty)
  | loadGlobal (idx : Nat) (ty : Ty)
  | storeGlobal (idx : Nat) (ty : Ty)
  | unary (op : UnOp) (ty : Ty)
  | binary (op : BinOp) (ty : Ty)
  | cmp (op : CmpOp) (ty : Ty)
  | dup
  | pop
  | jmp (target : Nat)
  | jz (target : Nat)
  | jnz (target : Nat)
  | call (f : Nat) (argTys : List Ty) (retTy : Ty)
  | callBuiltin (f : Nat) (argTys : List Ty) (retTy : Ty)
  | ret
  deriving DecidableEq, Repr, Inhabited

/-- A function body plus its static typing certificate and call oracles. -/
structure Program where
  code : Array Instr
  stackTypes : Array (List Ty)
  localTys : List Ty
  globalTys : List Ty
  retTy : Ty
  callFn : Nat → List Ty → Ty → List Val → Val
  builtinFn : Nat → List Ty → Ty → List Val → Val

/-- Machine state: current instruction, operand stack, locals and globals. -/
inductive State where
  | running (pc : Nat) (stack locals globals : List Val)
  | returned (v : Val)
  | trapped
  deriving DecidableEq, Repr

/-- A value stack has a type stack pointwise. -/
inductive TypedVals : List Val → List Ty → Prop where
  | nil : TypedVals [] []
  | cons {v vs t ts} : valTy v = t → TypedVals vs ts → TypedVals (v :: vs) (t :: ts)

/-- Replace the `i`-th entry of a list, failing if the index is out of bounds. -/
def setAt : List α → Nat → α → Option (List α)
  | [], _, _ => none
  | _ :: xs, 0, v => some (v :: xs)
  | x :: xs, i + 1, v =>
      match setAt xs i v with
      | some xs' => some (x :: xs')
      | none => none

/-- Pop `n` values from the top of a stack, returning them in top-first order. -/
def popN : Nat → List Val → Option (List Val × List Val)
  | 0, l => some ([], l)
  | _ + 1, [] => none
  | n + 1, x :: xs =>
      match popN n xs with
      | some (ys, rest) => some (x :: ys, rest)
      | none => none

/-- The next sequential program counter is in bounds and has the given type stack. -/
def NextAt (P : Program) (pc : Nat) (s : List Ty) : Prop :=
  pc + 1 < P.code.size ∧ P.stackTypes[pc + 1]? = some s

/-- A jump target is in bounds and has the given type stack. -/
def TargetAt (P : Program) (target : Nat) (s : List Ty) : Prop :=
  target < P.code.size ∧ P.stackTypes[target]? = some s

/-- Static type rule for one instruction at `pc` with incoming stack type `s`. -/
def InstrTyped (P : Program) (pc : Nat) (instr : Instr) (s : List Ty) : Prop :=
  match instr with
  | .nop => NextAt P pc s
  | .label _ => NextAt P pc s
  | .pushBool _ => NextAt P pc (.bool :: s)
  | .pushI32 _ => NextAt P pc (.i32 :: s)
  | .pushI64 _ => NextAt P pc (.i64 :: s)
  | .pushU32 _ => NextAt P pc (.u32 :: s)
  | .pushU64 _ => NextAt P pc (.u64 :: s)
  | .loadLocal idx ty =>
      P.localTys[idx]? = some ty ∧ NextAt P pc (ty :: s)
  | .storeLocal idx ty =>
      ∃ tail, s = ty :: tail ∧ P.localTys[idx]? = some ty ∧ NextAt P pc tail
  | .loadGlobal idx ty =>
      P.globalTys[idx]? = some ty ∧ NextAt P pc (ty :: s)
  | .storeGlobal idx ty =>
      ∃ tail, s = ty :: tail ∧ P.globalTys[idx]? = some ty ∧ NextAt P pc tail
  | .unary op ty =>
      ∃ tail rty, s = ty :: tail ∧ unaryResult op ty = some rty ∧
        NextAt P pc (rty :: tail)
  | .binary op ty =>
      ∃ tail rty, s = ty :: ty :: tail ∧ binaryResult op ty = some rty ∧
        NextAt P pc (rty :: tail)
  | .cmp op ty =>
      ∃ tail rty, s = ty :: ty :: tail ∧ cmpResult op ty = some rty ∧
        NextAt P pc (rty :: tail)
  | .dup =>
      ∃ ty tail, s = ty :: tail ∧ NextAt P pc (ty :: ty :: tail)
  | .pop =>
      ∃ ty tail, s = ty :: tail ∧ NextAt P pc tail
  | .jmp target => TargetAt P target s
  | .jz target =>
      ∃ tail, s = .bool :: tail ∧ TargetAt P target tail ∧ NextAt P pc tail
  | .jnz target =>
      ∃ tail, s = .bool :: tail ∧ TargetAt P target tail ∧ NextAt P pc tail
  | .call _ argTys retTy =>
      ∃ tail, s = argTys ++ tail ∧ NextAt P pc (retTy :: tail)
  | .callBuiltin _ argTys retTy =>
      ∃ tail, s = argTys ++ tail ∧ NextAt P pc (retTy :: tail)
  | .ret => s = [P.retTy]

/-- Program well-formedness: the stack-type certificate covers the whole body,
every in-bounds instruction is typed by it, and call oracles are type-safe. -/
def Program.WellTyped (P : Program) : Prop :=
  P.stackTypes.size = P.code.size + 1 ∧
  (∀ pc instr s, pc < P.code.size → P.code[pc]? = some instr →
      P.stackTypes[pc]? = some s → InstrTyped P pc instr s) ∧
  (∀ f argTys retTy args, TypedVals args argTys →
      valTy (P.callFn f argTys retTy args) = retTy) ∧
  (∀ f argTys retTy args, TypedVals args argTys →
      valTy (P.builtinFn f argTys retTy args) = retTy)

/-- State well-typedness relative to a program certificate. -/
def State.WellTyped (P : Program) : State → Prop
  | .running pc stack locals globals =>
      pc < P.code.size ∧
      (∃ s, P.stackTypes[pc]? = some s ∧ TypedVals stack s) ∧
      TypedVals locals P.localTys ∧
      TypedVals globals P.globalTys
  | .returned v => valTy v = P.retTy
  | .trapped => True

/-- Execute one instruction.  Returns `none` on malformed runtime input
(stack underflow, out-of-bounds index, non-boolean branch condition, etc.). -/
def stepInstr (P : Program) (pc : Nat) (instr : Instr)
    (stack locals globals : List Val) : Option State :=
  match instr with
  | .nop => some (.running (pc + 1) stack locals globals)
  | .label _ => some (.running (pc + 1) stack locals globals)
  | .pushBool b => some (.running (pc + 1) (.bool b :: stack) locals globals)
  | .pushI32 v => some (.running (pc + 1) (.i32 v :: stack) locals globals)
  | .pushI64 v => some (.running (pc + 1) (.i64 v :: stack) locals globals)
  | .pushU32 v => some (.running (pc + 1) (.u32 v :: stack) locals globals)
  | .pushU64 v => some (.running (pc + 1) (.u64 v :: stack) locals globals)
  | .loadLocal idx _ =>
      match locals[idx]? with
      | some v => some (.running (pc + 1) (v :: stack) locals globals)
      | none => none
  | .storeLocal idx _ =>
      match stack with
      | [] => none
      | v :: rest =>
          match setAt locals idx v with
          | some locals' => some (.running (pc + 1) rest locals' globals)
          | none => none
  | .loadGlobal idx _ =>
      match globals[idx]? with
      | some v => some (.running (pc + 1) (v :: stack) locals globals)
      | none => none
  | .storeGlobal idx _ =>
      match stack with
      | [] => none
      | v :: rest =>
          match setAt globals idx v with
          | some globals' => some (.running (pc + 1) rest locals globals')
          | none => none
  | .unary op _ =>
      match stack with
      | [] => none
      | v :: rest =>
          match evalUnary op v with
          | some w => some (.running (pc + 1) (w :: rest) locals globals)
          | none => none
  | .binary op _ =>
      match stack with
      | v2 :: v1 :: rest =>
          match evalBinary op v1 v2 with
          | some w => some (.running (pc + 1) (w :: rest) locals globals)
          | none => none
      | _ => none
  | .cmp op _ =>
      match stack with
      | v2 :: v1 :: rest =>
          match evalCmp op v1 v2 with
          | some w => some (.running (pc + 1) (w :: rest) locals globals)
          | none => none
      | _ => none
  | .dup =>
      match stack with
      | v :: rest => some (.running (pc + 1) (v :: v :: rest) locals globals)
      | [] => none
  | .pop =>
      match stack with
      | _ :: rest => some (.running (pc + 1) rest locals globals)
      | [] => none
  | .jmp target => some (.running target stack locals globals)
  | .jz target =>
      match stack with
      | .bool b :: rest =>
          some (.running (if b then pc + 1 else target) rest locals globals)
      | _ => none
  | .jnz target =>
      match stack with
      | .bool b :: rest =>
          some (.running (if b then target else pc + 1) rest locals globals)
      | _ => none
  | .call f argTys retTy =>
      match popN argTys.length stack with
      | some (args, rest) =>
          let result := P.callFn f argTys retTy args
          some (.running (pc + 1) (result :: rest) locals globals)
      | none => none
  | .callBuiltin f argTys retTy =>
      match popN argTys.length stack with
      | some (args, rest) =>
          let result := P.builtinFn f argTys retTy args
          some (.running (pc + 1) (result :: rest) locals globals)
      | none => none
  | .ret =>
      match stack with
      | [v] => some (.returned v)
      | _ => none

/-- One deterministic small step of a program. -/
def Program.step (P : Program) : State → Option State
  | .running pc stack locals globals =>
      match P.code[pc]? with
      | some instr => stepInstr P pc instr stack locals globals
      | none => none
  | .returned _ => none
  | .trapped => none

/-- Execute at most `n` steps, stopping early on a stuck/halted state. -/
def runSteps (P : Program) : Nat → State → State
  | 0, s => s
  | n + 1, s =>
      match P.step s with
      | some s' => runSteps P n s'
      | none => s

/-! ## Basic list/stack lemmas used by the safety proofs -/

theorem TypedVals.length {vs ts} (h : TypedVals vs ts) :
    vs.length = ts.length := by
  induction h with
  | nil => rfl
  | cons _ _ ih => simp [ih]

theorem TypedVals.get?_ty {vs ts} (h : TypedVals vs ts) {i : Nat} {v : Val}
    (hv : vs[i]? = some v) :
    ∃ t, ts[i]? = some t ∧ valTy v = t := by
  induction h generalizing i with
  | nil => cases hv
  | cons hvhead _ ih =>
      cases i with
      | zero =>
          simp only [List.getElem?_cons_zero, Option.some.injEq] at hv
          subst hv
          exact ⟨_, by simp, hvhead⟩
      | succ i =>
          simp only [List.getElem?_cons_succ] at hv
          obtain ⟨t, ht, hty⟩ := ih hv
          exact ⟨t, by simp [ht], hty⟩

theorem TypedVals.get?_val {vs ts} (h : TypedVals vs ts) {i : Nat} {t : Ty}
    (ht : ts[i]? = some t) :
    ∃ v, vs[i]? = some v ∧ valTy v = t := by
  induction h generalizing i with
  | nil => simp at ht
  | cons hvhead _ ih =>
      cases i with
      | zero =>
          simp only [List.getElem?_cons_zero, Option.some.injEq] at ht
          subst ht
          exact ⟨_, by simp, hvhead⟩
      | succ i =>
          simp only [List.getElem?_cons_succ] at ht
          obtain ⟨v, hv, hty⟩ := ih ht
          exact ⟨v, by simp [hv], hty⟩

theorem TypedVals.setAt_some {vs ts} (h : TypedVals vs ts)
    {i : Nat} {v : Val} {t : Ty}
    (ht : ts[i]? = some t) (hv : valTy v = t) :
    ∃ vs', setAt vs i v = some vs' ∧ TypedVals vs' ts := by
  induction h generalizing i v t with
  | nil => simp at ht
  | cons hvhead htail ih =>
      rename_i v0 vs0 t0 ts0
      cases i with
      | zero =>
          simp only [List.getElem?_cons_zero, Option.some.injEq] at ht
          subst ht
          refine ⟨v :: vs0, ?_, ?_⟩
          · rfl
          · exact TypedVals.cons hv htail
      | succ i =>
          simp only [List.getElem?_cons_succ] at ht
          rcases ih ht hv with ⟨vs', hset, htyped⟩
          refine ⟨v0 :: vs', ?_, ?_⟩
          · simp [setAt, hset]
          · exact TypedVals.cons hvhead htyped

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
          | cons hhead htail =>
              obtain ⟨hxs, hys⟩ := ih htail hlen
              exact ⟨TypedVals.cons hhead hxs, hys⟩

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

theorem TypedVals.singleton {vs : List Val} {t : Ty}
    (h : TypedVals vs [t]) : ∃ v, vs = [v] ∧ valTy v = t := by
  cases h with
  | cons hvhead htail =>
      cases htail
      exact ⟨_, rfl, hvhead⟩

theorem unaryResult_result {op ty rty} (h : unaryResult op ty = some rty) :
    rty = ty := by
  cases op <;> cases ty <;> simp [unaryResult] at h <;> subst h <;> rfl

theorem binaryResult_result {op ty rty} (h : binaryResult op ty = some rty) :
    rty = ty := by
  cases ty <;> simp [binaryResult] at h <;> subst h <;> rfl

theorem cmpResult_bool {op ty rty} (h : cmpResult op ty = some rty) :
    rty = .bool := by
  cases op <;> cases ty <;> simp [cmpResult] at h <;> subst h <;> rfl

theorem evalUnary_sound {op ty v w rty}
    (ht : valTy v = ty) (hr : unaryResult op ty = some rty)
    (he : evalUnary op v = some w) : valTy w = rty := by
  cases op <;> cases ty <;> simp [unaryResult] at hr
  · subst hr
    cases v <;> simp [valTy] at ht
    simp [evalUnary] at he
    cases he
    rfl
  · subst hr
    cases v <;> simp [valTy] at ht
    simp [evalUnary] at he
    cases he
    rfl
  · subst hr
    cases v <;> simp [valTy] at ht
    simp [evalUnary] at he
    cases he
    rfl
  · subst hr
    cases v <;> simp [valTy] at ht
    simp [evalUnary] at he
    cases he
    rfl
  · subst hr
    cases v <;> simp [valTy] at ht
    simp [evalUnary] at he
    cases he
    rfl
  · subst hr
    cases v <;> simp [valTy] at ht
    simp [evalUnary] at he
    cases he
    rfl
  · subst hr
    cases v <;> simp [valTy] at ht
    simp [evalUnary] at he
    cases he
    rfl

theorem evalBinary_sound {op ty a b w rty}
    (ha : valTy a = ty) (hb : valTy b = ty)
    (hr : binaryResult op ty = some rty)
    (he : evalBinary op a b = some w) : valTy w = rty := by
  cases ty with
  | bool => simp [binaryResult] at hr
  | i32 =>
      simp [binaryResult] at hr
      subst hr
      cases a <;> simp [valTy] at ha
      cases b <;> simp [valTy] at hb
      simp [evalBinary] at he
      cases he
      rfl
  | i64 =>
      simp [binaryResult] at hr
      subst hr
      cases a <;> simp [valTy] at ha
      cases b <;> simp [valTy] at hb
      simp [evalBinary] at he
      cases he
      rfl
  | u32 =>
      simp [binaryResult] at hr
      subst hr
      cases a <;> simp [valTy] at ha
      cases b <;> simp [valTy] at hb
      simp [evalBinary] at he
      cases he
      rfl
  | u64 =>
      simp [binaryResult] at hr
      subst hr
      cases a <;> simp [valTy] at ha
      cases b <;> simp [valTy] at hb
      simp [evalBinary] at he
      cases he
      rfl

theorem evalCmp_bool {op a b w} (he : evalCmp op a b = some w) :
    ∃ p : Bool, w = .bool p := by
  cases op <;> simp [evalCmp, valEq?, valLt?] at he
  all_goals
    obtain ⟨x, _, hw⟩ := he
    exact ⟨_, hw.symm⟩

theorem evalCmp_sound {op ty a b w rty}
    (hr : cmpResult op ty = some rty)
    (he : evalCmp op a b = some w) : valTy w = rty := by
  have hrbool := cmpResult_bool hr
  subst hrbool
  obtain ⟨p, rfl⟩ := evalCmp_bool he
  rfl

theorem TypedVals.cons_inv {vs : List Val} {t : Ty} {ts : List Ty}
    (h : TypedVals vs (t :: ts)) :
    ∃ v rest, vs = v :: rest ∧ valTy v = t ∧ TypedVals rest ts := by
  cases h with
  | cons hv htail => exact ⟨_, _, rfl, hv, htail⟩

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

theorem evalUnary_spec {op ty v rty}
    (ht : valTy v = ty) (hr : unaryResult op ty = some rty) :
    ∃ w, evalUnary op v = some w ∧ valTy w = rty := by
  cases op <;> cases ty <;> simp [unaryResult] at hr
  all_goals
    subst hr
    cases v <;> simp [valTy] at ht
    exact ⟨_, rfl, rfl⟩

theorem evalBinary_spec {op ty a b rty}
    (ha : valTy a = ty) (hb : valTy b = ty)
    (hr : binaryResult op ty = some rty) :
    ∃ w, evalBinary op a b = some w ∧ valTy w = rty := by
  cases ty with
  | bool => simp [binaryResult] at hr
  | i32 =>
      simp [binaryResult] at hr
      subst hr
      cases a <;> simp [valTy] at ha
      cases b <;> simp [valTy] at hb
      exact ⟨_, rfl, rfl⟩
  | i64 =>
      simp [binaryResult] at hr
      subst hr
      cases a <;> simp [valTy] at ha
      cases b <;> simp [valTy] at hb
      exact ⟨_, rfl, rfl⟩
  | u32 =>
      simp [binaryResult] at hr
      subst hr
      cases a <;> simp [valTy] at ha
      cases b <;> simp [valTy] at hb
      exact ⟨_, rfl, rfl⟩
  | u64 =>
      simp [binaryResult] at hr
      subst hr
      cases a <;> simp [valTy] at ha
      cases b <;> simp [valTy] at hb
      exact ⟨_, rfl, rfl⟩

theorem valEq?_exists {a b : Val} (h : valTy a = valTy b) :
    ∃ p : Bool, valEq? a b = some p := by
  cases a <;> cases b <;> simp [valTy] at h
  all_goals exact ⟨_, rfl⟩

theorem valLt?_exists {a b : Val} (h : valTy a = valTy b)
    (hne : valTy a ≠ .bool) :
    ∃ p : Bool, valLt? a b = some p := by
  cases a <;> cases b <;> simp [valTy] at h hne
  all_goals exact ⟨_, rfl⟩

theorem evalCmp_spec {op ty a b rty}
    (ha : valTy a = ty) (hb : valTy b = ty)
    (hr : cmpResult op ty = some rty) :
    ∃ w, evalCmp op a b = some w ∧ valTy w = rty := by
  have hrbool := cmpResult_bool hr
  subst hrbool
  cases op with
  | eq =>
      obtain ⟨p, hp⟩ := valEq?_exists (a := a) (b := b) (by rw [ha, ← hb])
      exact ⟨.bool p, by simp [evalCmp, hp], rfl⟩
  | ne =>
      obtain ⟨p, hp⟩ := valEq?_exists (a := a) (b := b) (by rw [ha, ← hb])
      exact ⟨.bool (!p), by simp [evalCmp, hp], rfl⟩
  | lt =>
      have hty : ty ≠ .bool := by
        intro hEq; subst hEq; simp [cmpResult] at hr
      have hne : valTy a ≠ .bool := by
        intro hv; apply hty; rw [← ha, hv]
      obtain ⟨p, hp⟩ := valLt?_exists (a := a) (b := b) (by rw [ha, ← hb]) hne
      exact ⟨.bool p, by simp [evalCmp, hp], rfl⟩
  | le =>
      have hty : ty ≠ .bool := by
        intro hEq; subst hEq; simp [cmpResult] at hr
      have hne : valTy b ≠ .bool := by
        intro hv; apply hty; rw [← hb, hv]
      obtain ⟨p, hp⟩ := valLt?_exists (a := b) (b := a) (by rw [hb, ← ha]) hne
      exact ⟨.bool (!p), by simp [evalCmp, hp], rfl⟩
  | gt =>
      have hty : ty ≠ .bool := by
        intro hEq; subst hEq; simp [cmpResult] at hr
      have hne : valTy b ≠ .bool := by
        intro hv; apply hty; rw [← hb, hv]
      obtain ⟨p, hp⟩ := valLt?_exists (a := b) (b := a) (by rw [hb, ← ha]) hne
      exact ⟨.bool p, by simp [evalCmp, hp], rfl⟩
  | ge =>
      have hty : ty ≠ .bool := by
        intro hEq; subst hEq; simp [cmpResult] at hr
      have hne : valTy a ≠ .bool := by
        intro hv; apply hty; rw [← ha, hv]
      obtain ⟨p, hp⟩ := valLt?_exists (a := a) (b := b) (by rw [ha, ← hb]) hne
      exact ⟨.bool (!p), by simp [evalCmp, hp], rfl⟩

theorem array_get?_some_of_lt {α : Type} (a : Array α) {i : Nat}
    (h : i < a.size) : ∃ x, a[i]? = some x :=
  ⟨a[i], Array.getElem?_eq_getElem a i h⟩

theorem valTy_bool_inv {v : Val} (h : valTy v = .bool) :
    ∃ b : Bool, v = .bool b := by
  cases v <;> simp [valTy] at h ⊢

theorem State.wellTyped_running {P : Program} {pc : Nat} {stack locals globals : List Val}
    {s : List Ty}
    (hpc : pc < P.code.size)
    (hst : P.stackTypes[pc]? = some s)
    (hs : TypedVals stack s)
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    State.WellTyped P (.running pc stack locals globals) :=
  ⟨hpc, ⟨s, hst, hs⟩, hl, hg⟩

/-- One instruction is both total on well-typed inputs and preserves
well-typedness of every possible result state. -/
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
      exact State.wellTyped_running hpc hsty (TypedVals.cons rfl hs) hl hg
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
      exact State.wellTyped_running hpc hsty (TypedVals.cons rfl hs) hl hg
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
      exact State.wellTyped_running hpc hsty (TypedVals.cons rfl hs) hl hg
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
      exact State.wellTyped_running hpc hsty (TypedVals.cons rfl hs) hl hg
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
      exact State.wellTyped_running hpc hsty (TypedVals.cons rfl hs) hl hg
  | loadLocal idx ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨hidx, hpc, hsty⟩ := ht
      obtain ⟨v, hvget, hvty⟩ := TypedVals.get?_val hl hidx
      have hstep : stepInstr P pc (.loadLocal idx ty) stack locals globals =
          some (.running (pc + 1) (v :: stack) locals globals) := by
        simp [stepInstr, hvget]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty (TypedVals.cons hvty hs) hl hg
  | storeLocal idx ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hidx, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨locals', hset, hl'⟩ := TypedVals.setAt_some hl hidx hvty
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
      obtain ⟨v, hvget, hvty⟩ := TypedVals.get?_val hg hidx
      have hstep : stepInstr P pc (.loadGlobal idx ty) stack locals globals =
          some (.running (pc + 1) (v :: stack) locals globals) := by
        simp [stepInstr, hvget]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty (TypedVals.cons hvty hs) hl hg
  | storeGlobal idx ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, hsEq, hidx, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨globals', hset, hg'⟩ := TypedVals.setAt_some hg hidx hvty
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
      obtain ⟨v, rest, hstackEq, hvty, hrest⟩ := TypedVals.cons_inv hs
      obtain ⟨w, heval, hwty⟩ := evalUnary_spec hvty hres
      have hstep : stepInstr P pc (.unary op ty) stack locals globals =
          some (.running (pc + 1) (w :: rest) locals globals) := by
        simp [stepInstr, hstackEq, heval]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty (TypedVals.cons hwty hrest) hl hg
  | binary op ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, rty, hsEq, hres, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v2, rest1, hstackEq, hv2ty, hrest1⟩ := TypedVals.cons_inv hs
      obtain ⟨v1, rest, hrestEq, hv1ty, hrest⟩ := TypedVals.cons_inv hrest1
      have hstackEq2 : stack = v2 :: v1 :: rest := by rw [hstackEq, hrestEq]
      obtain ⟨w, heval, hwty⟩ := evalBinary_spec hv1ty hv2ty hres
      have hstep : stepInstr P pc (.binary op ty) stack locals globals =
          some (.running (pc + 1) (w :: rest) locals globals) := by
        simp [stepInstr, hstackEq2, heval]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty (TypedVals.cons hwty hrest) hl hg
  | cmp op ty =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨tail, rty, hsEq, hres, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v2, rest1, hstackEq, hv2ty, hrest1⟩ := TypedVals.cons_inv hs
      obtain ⟨v1, rest, hrestEq, hv1ty, hrest⟩ := TypedVals.cons_inv hrest1
      have hstackEq2 : stack = v2 :: v1 :: rest := by rw [hstackEq, hrestEq]
      obtain ⟨w, heval, hwty⟩ := evalCmp_spec hv1ty hv2ty hres
      have hstep : stepInstr P pc (.cmp op ty) stack locals globals =
          some (.running (pc + 1) (w :: rest) locals globals) := by
        simp [stepInstr, hstackEq2, heval]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty (TypedVals.cons hwty hrest) hl hg
  | dup =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨ty, tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, hvty, hrest⟩ := TypedVals.cons_inv hs
      have hstep : stepInstr P pc .dup stack locals globals =
          some (.running (pc + 1) (v :: v :: rest) locals globals) := by
        simp [stepInstr, hstackEq]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hvty (TypedVals.cons hvty hrest)) hl hg
  | pop =>
      simp only [InstrTyped, NextAt] at ht
      obtain ⟨ty, tail, hsEq, hpc, hsty⟩ := ht
      subst s
      obtain ⟨v, rest, hstackEq, _hvty, hrest⟩ := TypedVals.cons_inv hs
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
      obtain ⟨v, rest, hstackEq, hvty, hrest⟩ := TypedVals.cons_inv hs'
      obtain ⟨b, rfl⟩ := valTy_bool_inv hvty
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
      obtain ⟨v, rest, hstackEq, hvty, hrest⟩ := TypedVals.cons_inv hs'
      obtain ⟨b, rfl⟩ := valTy_bool_inv hvty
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
      have hstack' : TypedVals stack (argTys ++ tail) := hs
      have hparts : TypedVals args argTys ∧ TypedVals rest tail := by
        apply TypedVals.append_inv (xs := args) (ys := rest) (ts1 := argTys) (ts2 := tail)
        · rwa [← stackEq]
        · exact argsLen
      have hresTy : valTy (P.callFn f argTys retTy args) = retTy :=
        hpCall f argTys retTy args hparts.1
      have hstep : stepInstr P pc (.call f argTys retTy) stack locals globals =
          some (.running (pc + 1) (P.callFn f argTys retTy args :: rest)
            locals globals) := by
        simp [stepInstr, hpop]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hresTy hparts.2) hl hg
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
        apply TypedVals.append_inv (xs := args) (ys := rest) (ts1 := argTys) (ts2 := tail)
        · rwa [← stackEq]
        · exact argsLen
      have hresTy : valTy (P.builtinFn f argTys retTy args) = retTy :=
        hpBuiltin f argTys retTy args hparts.1
      have hstep : stepInstr P pc (.callBuiltin f argTys retTy) stack locals globals =
          some (.running (pc + 1) (P.builtinFn f argTys retTy args :: rest)
            locals globals) := by
        simp [stepInstr, hpop]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact State.wellTyped_running hpc hsty
        (TypedVals.cons hresTy hparts.2) hl hg
  | ret =>
      simp only [InstrTyped] at ht
      subst s
      obtain ⟨v, hstackEq, hvty⟩ := TypedVals.singleton hs
      have hstep : stepInstr P pc .ret stack locals globals = some (.returned v) := by
        simp [stepInstr, hstackEq]
      refine ⟨⟨_, hstep⟩, ?_⟩
      intro st' hst
      rw [hstep] at hst
      cases hst
      exact hvty

theorem progress_running {P : Program} {pc : Nat} {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hs : State.WellTyped P (.running pc stack locals globals)) :
    ∃ st', P.step (.running pc stack locals globals) = some st' := by
  rcases hs with ⟨hpc, ⟨s, hsty, hstack⟩, hl, hg⟩
  obtain ⟨instr, hcode⟩ := array_get?_some_of_lt P.code hpc
  have htyped : InstrTyped P pc instr s := hP.2.1 pc instr s hpc hcode hsty
  obtain ⟨st', hstepInstr⟩ := (instr_safe hP htyped hstack hl hg).1
  exact ⟨st', by simp [Program.step, hcode, hstepInstr]⟩

/-- Progress: every well-typed running configuration can take a step. -/
theorem progress {P : Program} {st : State}
    (hP : P.WellTyped) (hs : State.WellTyped P st)
    (hrun : ∃ pc stack locals globals, st = .running pc stack locals globals) :
    ∃ st', P.step st = some st' := by
  rcases hrun with ⟨pc, stack, locals, globals, rfl⟩
  exact progress_running hP hs

/-- Preservation: every step from a well-typed configuration stays well typed. -/
theorem preservation {P : Program} {st st' : State}
    (hP : P.WellTyped) (hs : State.WellTyped P st)
    (hstep : P.step st = some st') :
    State.WellTyped P st' := by
  cases st with
  | returned v => simp [Program.step] at hstep
  | trapped => simp [Program.step] at hstep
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

/-! ## Representative operation corollaries

These instantiate `instr_safe` for the core instruction families to show the
concrete typing/precondition contracts for add, comparison, branch, local
load/store, and return.
-/

theorem binary_add_safe {P : Program} {pc : Nat} {tail : List Ty}
    {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.i32 :: tail))
    (hs : TypedVals stack (.i32 :: .i32 :: tail))
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc (.binary .add .i32) stack locals globals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.binary .add .i32) (.i32 :: .i32 :: tail) := by
    simp only [InstrTyped, NextAt, binaryResult]
    exact ⟨tail, .i32, rfl, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem cmp_eq_safe {P : Program} {pc : Nat} {tail : List Ty}
    {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.bool :: tail))
    (hs : TypedVals stack (.i32 :: .i32 :: tail))
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc (.cmp .eq .i32) stack locals globals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.cmp .eq .i32) (.i32 :: .i32 :: tail) := by
    simp only [InstrTyped, NextAt, cmpResult]
    exact ⟨tail, .bool, rfl, rfl, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem jz_safe {P : Program} {pc target : Nat} {tail : List Ty}
    {stack locals globals : List Val}
    (hP : P.WellTyped)
    (htgt : target < P.code.size)
    (htsty : P.stackTypes[target]? = some tail)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some tail)
    (hs : TypedVals stack (.bool :: tail))
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc (.jz target) stack locals globals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.jz target) (.bool :: tail) := by
    simp only [InstrTyped, NextAt, TargetAt]
    exact ⟨tail, rfl, ⟨htgt, htsty⟩, ⟨hpc, hsty⟩⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem load_local_safe {P : Program} {pc : Nat} {idx : Nat} {tail : List Ty}
    {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hidx : P.localTys[idx]? = some .i32)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some (.i32 :: tail))
    (hs : TypedVals stack tail)
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc (.loadLocal idx .i32) stack locals globals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.loadLocal idx .i32) tail := by
    simp only [InstrTyped, NextAt]
    exact ⟨hidx, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem store_local_safe {P : Program} {pc : Nat} {idx : Nat} {tail : List Ty}
    {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hidx : P.localTys[idx]? = some .i32)
    (hpc : pc + 1 < P.code.size)
    (hsty : P.stackTypes[pc + 1]? = some tail)
    (hs : TypedVals stack (.i32 :: tail))
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc (.storeLocal idx .i32) stack locals globals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc (.storeLocal idx .i32) (.i32 :: tail) := by
    simp only [InstrTyped, NextAt]
    exact ⟨tail, rfl, hidx, hpc, hsty⟩
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

theorem ret_safe {P : Program} {pc : Nat} {stack locals globals : List Val}
    (hP : P.WellTyped)
    (hs : TypedVals stack [P.retTy])
    (hl : TypedVals locals P.localTys)
    (hg : TypedVals globals P.globalTys) :
    ∃ st', stepInstr P pc .ret stack locals globals = some st' ∧
      State.WellTyped P st' := by
  have ht : InstrTyped P pc .ret [P.retTy] := by simp [InstrTyped]
  have hsafe := instr_safe hP ht hs hl hg
  obtain ⟨st', hstep⟩ := hsafe.1
  exact ⟨st', hstep, hsafe.2 st' hstep⟩

end Lore.Semantics
