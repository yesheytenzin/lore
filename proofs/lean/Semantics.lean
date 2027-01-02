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

The definitions are restated in `Safety.lean` so that both files can be checked
standalone with the project command `lean <file>.lean`.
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

/-! ## Executable sanity check

`2 + 3` on `i32`, returning the result.  Checked by evaluation (`#guard`). -/

def addProgram : Program :=
  { code := #[.pushI32 (BitVec.ofInt 32 2),
              .pushI32 (BitVec.ofInt 32 3),
              .binary .add .i32,
              .ret]
    stackTypes := #[[], [.i32], [.i32, .i32], [.i32], []]
    localTys := []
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

#guard runSteps addProgram 4 (.running 0 [] [] []) =
  .returned (.i32 (BitVec.ofInt 32 5))

theorem addProgram_returns_five :
    runSteps addProgram 4 (.running 0 [] [] []) =
      .returned (.i32 (BitVec.ofInt 32 5)) := by
  decide

end Lore.Semantics
