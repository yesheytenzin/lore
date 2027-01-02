/-!
# Real-IR-shaped memory/box/pointer/view semantics

This module defines a small-step stack-machine model shaped like the memory
subset of real `lore-ir` JSON: scalar `bool`/`i32`/`i64`/`u32`/`u64` values,
fixed-length arrays, structs, `Box` cells, raw pointers and borrowed views.
Handles (box handles, pointers and view descriptors) occupy `i64` slots, as in
the real compiler IR; operations check the runtime handle shape and trap on
invalid/dangling/freed access, read-only view writes, and out-of-bounds
indices instead of getting stuck.

The model is an abstract typing/trap-contract slice: heap cells are single
values addressed by monotone indices, local/global/field/array paths are
modelled structurally rather than as byte addresses, pointer arithmetic
modifies an element offset that must be zero to resolve, and allocator reuse,
OOM, byte layouts, threads and interprocedural frames are outside this slice.
-/

namespace Lore.MemoryIr

/-- Memory-IR scalar/aggregate types. -/
inductive Ty where
  | bool
  | i32
  | i64
  | u32
  | u64
  | struct (id : Nat)
  | array (elem : Ty) (len : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- Static struct field tables (in source/IR field order). -/
structure TypeEnv where
  structs : List (Nat × List Ty)
  deriving DecidableEq, Repr

def lookupNat {α : Type} (id : Nat) : List (Nat × α) → Option α
  | [] => none
  | (k, v) :: rest => if k == id then some v else lookupNat id rest

def TypeEnv.structFields? (env : TypeEnv) (id : Nat) : Option (List Ty) :=
  lookupNat id env.structs

/-- A root storage location: a local, a global, or a heap cell. -/
inductive Root where
  | local (idx : Nat)
  | global (idx : Nat)
  | cell (idx : Nat)
  deriving DecidableEq, Repr

/-- A path step into a struct field or fixed-length array element. -/
inductive Step where
  | field (idx : Nat)
  | index (idx : Nat)
  deriving DecidableEq, Repr

/-- Raw pointer value: null or a root plus path and element offset. -/
structure Ptr where
  root : Option Root
  steps : List Step
  offset : Int
  deriving DecidableEq, Repr

def Ptr.null : Ptr := { root := none, steps := [], offset := 0 }

/-- Borrowed-view descriptor pointing at a place. -/
structure View where
  target : Ptr
  offset : Nat
  length : Nat
  readonly : Bool
  deriving DecidableEq, Repr

/-- Runtime values.  Box handles/pointers/views all have static type `i64`. -/
inductive Val where
  | bool (b : Bool)
  | i32 (v : BitVec 32)
  | i64 (v : BitVec 64)
  | u32 (v : BitVec 32)
  | u64 (v : BitVec 64)
  | struct (id : Nat) (fields : List Val)
  | arr (elem : Ty) (len : Nat) (elems : List Val)
  | ptr (p : Ptr)
  | view (v : View)
  deriving Repr

/-- The static type of a runtime value. -/
def valTy : Val → Ty
  | .bool _ => .bool
  | .i32 _ => .i32
  | .i64 _ => .i64
  | .u32 _ => .u32
  | .u64 _ => .u64
  | .struct id _ => .struct id
  | .arr elem len _ => .array elem len
  | .ptr _ => .i64
  | .view _ => .i64

mutual
/-- Well-formed values relative to the struct table. -/
inductive Val.WellFormed (env : TypeEnv) : Val → Prop
  | bool (b : Bool) : Val.WellFormed env (.bool b)
  | i32 (v : BitVec 32) : Val.WellFormed env (.i32 v)
  | i64 (v : BitVec 64) : Val.WellFormed env (.i64 v)
  | u32 (v : BitVec 32) : Val.WellFormed env (.u32 v)
  | u64 (v : BitVec 64) : Val.WellFormed env (.u64 v)
  | ptr (p : Ptr) : Val.WellFormed env (.ptr p)
  | view (v : View) : Val.WellFormed env (.view v)
  | struct {id : Nat} {fields : List Val} {fts : List Ty} :
      env.structFields? id = some fts →
      FieldsWellFormed env fts fields →
      Val.WellFormed env (.struct id fields)
  | arr {elem : Ty} {len : Nat} {elems : List Val} :
      elems.length = len →
      ElemsWellFormed env elem elems →
      Val.WellFormed env (.arr elem len elems)

inductive FieldsWellFormed (env : TypeEnv) : List Ty → List Val → Prop
  | nil : FieldsWellFormed env [] []
  | cons {t : Ty} {ts : List Ty} {v : Val} {vs : List Val} :
      valTy v = t → Val.WellFormed env v →
      FieldsWellFormed env ts vs → FieldsWellFormed env (t :: ts) (v :: vs)

inductive ElemsWellFormed (env : TypeEnv) : Ty → List Val → Prop
  | nil (elem : Ty) : ElemsWellFormed env elem []
  | cons {elem : Ty} {v : Val} {vs : List Val} :
      valTy v = elem → Val.WellFormed env v →
      ElemsWellFormed env elem vs → ElemsWellFormed env elem (v :: vs)
end

/-- Stack/list values are typed pointwise and well formed. -/
inductive TypedVals (env : TypeEnv) : List Val → List Ty → Prop where
  | nil : TypedVals env [] []
  | cons {v vs t ts} : valTy v = t → Val.WellFormed env v →
      TypedVals env vs ts → TypedVals env (v :: vs) (t :: ts)

/-- Explicit trap reasons. -/
inductive TrapReason where
  | bounds
  | castOverflow
  | nullPointer
  | danglingPointer
  | useAfterFree
  | doubleFree
  | readOnlyView
  | invalidField
  | invalidCast
  | invalidOperation
  | assertFailed
  deriving DecidableEq, Repr

inductive OpResult (α : Type) where
  | ok (x : α)
  | trap (reason : TrapReason)
  deriving Repr

/-- A heap cell stores one value and a liveness bit. -/
structure Cell where
  value : Val
  alive : Bool
  deriving Repr

/-- Replace the `i`-th list entry. -/
def setAt : List α → Nat → α → Option (List α)
  | [], _, _ => none
  | _ :: xs, 0, v => some (v :: xs)
  | x :: xs, i + 1, v =>
      match setAt xs i v with
      | some xs' => some (x :: xs')
      | none => none

/-- Walk a field/index path through a value. -/
def getPath (v : Val) : List Step → Option Val
  | [] => some v
  | .field i :: rest =>
      match v with
      | .struct _ fields =>
          match fields[i]? with
          | some w => getPath w rest
          | none => none
      | _ => none
  | .index i :: rest =>
      match v with
      | .arr _ _ elems =>
          match elems[i]? with
          | some w => getPath w rest
          | none => none
      | _ => none

/-- Replace the value at a field/index path. -/
def setPath (v : Val) : List Step → Val → Option Val
  | [], newV => some newV
  | .field i :: rest, newV =>
      match v with
      | .struct id fields =>
          match fields[i]? with
          | some old =>
              match setPath old rest newV with
              | some w =>
                  match setAt fields i w with
                  | some fields' => some (.struct id fields')
                  | none => none
              | none => none
          | none => none
      | _ => none
  | .index i :: rest, newV =>
      match v with
      | .arr elem len elems =>
          match elems[i]? with
          | some old =>
              match setPath old rest newV with
              | some w =>
                  match setAt elems i w with
                  | some elems' => some (.arr elem len elems')
                  | none => none
              | none => none
          | none => none
      | _ => none

/-- Pop `n` values from the top of a list, top-first. -/
def popN : Nat → List Val → Option (List Val × List Val)
  | 0, l => some ([], l)
  | _ + 1, [] => none
  | n + 1, x :: xs =>
      match popN n xs with
      | some (ys, rest) => some (x :: ys, rest)
      | none => none

/-- Integer interpretation of scalar values. -/
def valAsInt : Val → Option Int
  | .i32 v => some v.toInt
  | .i64 v => some v.toInt
  | .u32 v => some (Int.ofNat v.toNat)
  | .u64 v => some (Int.ofNat v.toNat)
  | _ => none

def pow2Int (n : Nat) : Int := Int.ofNat (2 ^ n)

def intInRange (ty : Ty) (n : Int) : Bool :=
  match ty with
  | .i32 => decide (-(pow2Int 31) ≤ n ∧ n ≤ pow2Int 31 - 1)
  | .i64 => decide (-(pow2Int 63) ≤ n ∧ n ≤ pow2Int 63 - 1)
  | .u32 => decide (0 ≤ n ∧ n < pow2Int 32)
  | .u64 => decide (0 ≤ n ∧ n < pow2Int 64)
  | _ => false

def encodeInt : Ty → Int → Option Val
  | .i32, n => some (.i32 (BitVec.ofInt 32 n))
  | .i64, n => some (.i64 (BitVec.ofInt 64 n))
  | .u32, n => some (.u32 (BitVec.ofInt 32 n))
  | .u64, n => some (.u64 (BitVec.ofInt 64 n))
  | _, _ => none

/-- Checked/unchecked 32/64-bit integer cast. -/
def evalCast (fromTy toTy : Ty) (checked : Bool) (v : Val) : OpResult Val :=
  match valAsInt v with
  | none => .trap .invalidOperation
  | some n =>
      if checked && !intInRange toTy n then .trap .castOverflow
      else
        match encodeInt toTy n with
        | some w => .ok w
        | none => .trap .invalidCast

def Ty.isInt : Ty → Bool
  | .i32 | .i64 | .u32 | .u64 => true
  | _ => false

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

def unaryResult : UnOp → Ty → Option Ty
  | .neg, .i32 => some .i32
  | .neg, .i64 => some .i64
  | .not, .bool => some .bool
  | .bitnot, .i32 => some .i32
  | .bitnot, .i64 => some .i64
  | .bitnot, .u32 => some .u32
  | .bitnot, .u64 => some .u64
  | _, _ => none

def binaryResult : BinOp → Ty → Option Ty
  | _, .i32 => some .i32
  | _, .i64 => some .i64
  | _, .u32 => some .u32
  | _, .u64 => some .u64
  | _, _ => none

def cmpResult : CmpOp → Ty → Option Ty
  | .eq, .bool => some .bool
  | .ne, .bool => some .bool
  | .eq, .i32 => some .bool
  | .ne, .i32 => some .bool
  | .eq, .i64 => some .bool
  | .ne, .i64 => some .bool
  | .eq, .u32 => some .bool
  | .ne, .u32 => some .bool
  | .eq, .u64 => some .bool
  | .ne, .u64 => some .bool
  | .lt, .i32 => some .bool
  | .le, .i32 => some .bool
  | .gt, .i32 => some .bool
  | .ge, .i32 => some .bool
  | .lt, .i64 => some .bool
  | .le, .i64 => some .bool
  | .gt, .i64 => some .bool
  | .ge, .i64 => some .bool
  | .lt, .u32 => some .bool
  | .le, .u32 => some .bool
  | .gt, .u32 => some .bool
  | .ge, .u32 => some .bool
  | .lt, .u64 => some .bool
  | .le, .u64 => some .bool
  | .gt, .u64 => some .bool
  | .ge, .u64 => some .bool
  | _, _ => none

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

/-- Unary operations on scalars; non-scalar handles trap. -/
def evalUnary (op : UnOp) (v : Val) : Option Val :=
  match op, v with
  | .neg, .i32 a => some (.i32 (-a))
  | .neg, .i64 a => some (.i64 (-a))
  | .not, .bool b => some (.bool (!b))
  | .bitnot, .i32 a => some (.i32 (~~~a))
  | .bitnot, .i64 a => some (.i64 (~~~a))
  | .bitnot, .u32 a => some (.u32 (~~~a))
  | .bitnot, .u64 a => some (.u64 (~~~a))
  | _, _ => none

/-- Binary operations on scalars; pointer `i64` add/sub adjusts the offset. -/
def evalBinary (op : BinOp) (a b : Val) : Option Val :=
  match a, b with
  | .i32 x, .i32 y => some (.i32 (bvBinary op x y))
  | .i64 x, .i64 y => some (.i64 (bvBinary op x y))
  | .u32 x, .u32 y => some (.u32 (bvBinary op x y))
  | .u64 x, .u64 y => some (.u64 (bvBinary op x y))
  | .ptr p, .i64 n =>
      match op with
      | .add => some (.ptr { p with offset := p.offset + n.toInt })
      | .sub => some (.ptr { p with offset := p.offset - n.toInt })
      | _ => none
  | .i64 n, .ptr p =>
      match op with
      | .add => some (.ptr { p with offset := p.offset + n.toInt })
      | _ => none
  | _, _ => none

def valEq? : Val → Val → Option Bool
  | .bool a, .bool b => some (a == b)
  | .i32 a, .i32 b => some (a == b)
  | .i64 a, .i64 b => some (a == b)
  | .u32 a, .u32 b => some (a == b)
  | .u64 a, .u64 b => some (a == b)
  | .ptr a, .ptr b => some (a == b)
  | .view a, .view b => some (a == b)
  | _, _ => none

def valLt? : Val → Val → Option Bool
  | .i32 a, .i32 b => some (decide (a.toInt < b.toInt))
  | .i64 a, .i64 b => some (decide (a.toInt < b.toInt))
  | .u32 a, .u32 b => some (decide (a.toNat < b.toNat))
  | .u64 a, .u64 b => some (decide (a.toNat < b.toNat))
  | _, _ => none

def evalCmp (op : CmpOp) (a b : Val) : Option Val :=
  match op with
  | .eq => (valEq? a b).map Val.bool
  | .ne => (valEq? a b).map (fun x => Val.bool (!x))
  | .lt => (valLt? a b).map Val.bool
  | .le => (valLt? b a).map (fun x => Val.bool (!x))
  | .gt => (valLt? b a).map Val.bool
  | .ge => (valLt? a b).map (fun x => Val.bool (!x))

/-! ## Pointer/view resolution and mutation helpers -/

/-- Read a root value from locals/globals/heap. -/
def getRoot (locals globals : List Val) (heap : List Cell) :
    Root → OpResult Val
  | .local i =>
      match locals[i]? with
      | some v => .ok v
      | none => .trap .invalidOperation
  | .global i =>
      match globals[i]? with
      | some v => .ok v
      | none => .trap .invalidOperation
  | .cell i =>
      match heap[i]? with
      | none => .trap .danglingPointer
      | some c => if c.alive then .ok c.value else .trap .useAfterFree

/-- Resolve a pointer to its current value; null/invalid/offseted pointers trap. -/
def readPtr (locals globals : List Val) (heap : List Cell) (p : Ptr) :
    OpResult Val :=
  match p.root with
  | none => .trap .nullPointer
  | some r =>
      if p.offset != 0 then .trap .bounds
      else
        match getRoot locals globals heap r with
        | .trap why => .trap why
        | .ok v =>
            match getPath v p.steps with
            | some w => .ok w
            | none => .trap .bounds

/-- Update the root value in locals/globals/heap. -/
def setRoot (locals globals : List Val) (heap : List Cell) :
    Root → Val → OpResult (List Val × List Val × List Cell)
  | .local i, v =>
      match setAt locals i v with
      | some locals' => .ok (locals', globals, heap)
      | none => .trap .invalidOperation
  | .global i, v =>
      match setAt globals i v with
      | some globals' => .ok (locals, globals', heap)
      | none => .trap .invalidOperation
  | .cell i, v =>
      match heap[i]? with
      | none => .trap .danglingPointer
      | some c =>
          if !c.alive then .trap .useAfterFree
          else
            match setAt heap i { c with value := v } with
            | some heap' => .ok (locals, globals, heap')
            | none => .trap .danglingPointer

/-- Write a value through a pointer at its current path. -/
def writePtr (locals globals : List Val) (heap : List Cell)
    (p : Ptr) (newV : Val) : OpResult (List Val × List Val × List Cell) :=
  match p.root with
  | none => .trap .nullPointer
  | some r =>
      if p.offset != 0 then .trap .bounds
      else
        match getRoot locals globals heap r with
        | .trap why => .trap why
        | .ok rootV =>
            match setPath rootV p.steps newV with
            | some rootV' => setRoot locals globals heap r rootV'
            | none => .trap .bounds

/-! ## Instructions, static typing, and small-step semantics -/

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
  | cast (fromTy toTy : Ty) (checked : Bool)
  | dup
  | pop
  | jmp (target : Nat)
  | jz (target : Nat)
  | jnz (target : Nat)
  | structNew (id : Nat)
  | structGet (id : Nat) (fieldIdx : Nat)
  | structSet (id : Nat) (fieldIdx : Nat)
  | arrayNew (elemTy : Ty) (len : Nat)
  | arrayGet (elemTy : Ty) (idxTy : Ty)
  | arraySet (elemTy : Ty) (idxTy : Ty)
  | laddrLocal (idx : Nat)
  | laddrGlobal (idx : Nat)
  | lfieldAddr (id : Nat) (fieldIdx : Nat)
  | larrayAddr (elemTy : Ty) (len : Nat)
  | ptrLoad (ty : Ty)
  | ptrStore (ty : Ty)
  | boxNew (elemTy : Ty)
  | boxGet (elemTy : Ty)
  | boxSet (elemTy : Ty)
  | boxFree
  | viewNew (ty : Ty) (len : Nat) (readonly : Bool)
  | viewGet (ty : Ty)
  | viewSet (ty : Ty)
  | viewTarget (requireMut : Bool)
  | viewIndexAddr (elemTy : Ty) (requireMut : Bool)
  | viewIndexGet (elemTy : Ty)
  | viewIndexSet (elemTy : Ty)
  | builtinVoid (f : Nat) (argTys : List Ty)
  | builtinRet (f : Nat) (argTys : List Ty) (retTy : Ty)
  | ret
  deriving Repr

structure Program where
  env : TypeEnv
  code : Array Instr
  stackTypes : Array (List Ty)
  localTys : List Ty
  globalTys : List Ty
  retTy : Ty

inductive State where
  | running (pc : Nat) (stack locals globals : List Val) (heap : List Cell)
  | returned (v : Val)
  | trapped (reason : TrapReason)
  deriving Repr

def NextAt (P : Program) (pc : Nat) (s : List Ty) : Prop :=
  pc + 1 < P.code.size ∧ P.stackTypes[pc + 1]? = some s

def TargetAt (P : Program) (target : Nat) (s : List Ty) : Prop :=
  target < P.code.size ∧ P.stackTypes[target]? = some s

/-- Static instruction typing rules. -/
def InstrTyped (P : Program) (pc : Nat) (instr : Instr) (s : List Ty) : Prop :=
  match instr with
  | .nop => NextAt P pc s
  | .label _ => NextAt P pc s
  | .pushBool _ => NextAt P pc (.bool :: s)
  | .pushI32 _ => NextAt P pc (.i32 :: s)
  | .pushI64 _ => NextAt P pc (.i64 :: s)
  | .pushU32 _ => NextAt P pc (.u32 :: s)
  | .pushU64 _ => NextAt P pc (.u64 :: s)
  | .loadLocal idx ty => P.localTys[idx]? = some ty ∧ NextAt P pc (ty :: s)
  | .storeLocal idx ty =>
      ∃ tail, s = ty :: tail ∧ P.localTys[idx]? = some ty ∧ NextAt P pc tail
  | .loadGlobal idx ty => P.globalTys[idx]? = some ty ∧ NextAt P pc (ty :: s)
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
  | .cast fromTy toTy _ =>
      ∃ tail, s = fromTy :: tail ∧ fromTy.isInt = true ∧ toTy.isInt = true ∧
        NextAt P pc (toTy :: tail)
  | .dup => ∃ ty tail, s = ty :: tail ∧ NextAt P pc (ty :: ty :: tail)
  | .pop => ∃ ty tail, s = ty :: tail ∧ NextAt P pc tail
  | .jmp target => TargetAt P target s
  | .jz target => ∃ tail, s = .bool :: tail ∧ TargetAt P target tail ∧ NextAt P pc tail
  | .jnz target => ∃ tail, s = .bool :: tail ∧ TargetAt P target tail ∧ NextAt P pc tail
  | .structNew id =>
      ∃ tail fts, P.env.structFields? id = some fts ∧
        s = fts ++ tail ∧ NextAt P pc (.struct id :: tail)
  | .structGet id fieldIdx =>
      ∃ tail fts fieldTy, P.env.structFields? id = some fts ∧
        fts[fieldIdx]? = some fieldTy ∧
        s = .struct id :: tail ∧ NextAt P pc (fieldTy :: tail)
  | .structSet id fieldIdx =>
      ∃ tail fts fieldTy, P.env.structFields? id = some fts ∧
        fts[fieldIdx]? = some fieldTy ∧
        s = fieldTy :: .struct id :: tail ∧ NextAt P pc (.struct id :: tail)
  | .arrayNew elemTy len =>
      ∃ tail, s = List.replicate len elemTy ++ tail ∧
        NextAt P pc (.array elemTy len :: tail)
  | .arrayGet elemTy idxTy =>
      ∃ tail len', s = idxTy :: .array elemTy len' :: tail ∧ idxTy.isInt = true ∧
        NextAt P pc (elemTy :: tail)
  | .arraySet elemTy idxTy =>
      ∃ tail len', s = elemTy :: idxTy :: .array elemTy len' :: tail ∧
        idxTy.isInt = true ∧ NextAt P pc (.array elemTy len' :: tail)
  | .laddrLocal idx => idx < P.localTys.length ∧ NextAt P pc (.i64 :: s)
  | .laddrGlobal idx => idx < P.globalTys.length ∧ NextAt P pc (.i64 :: s)
  | .lfieldAddr id fieldIdx =>
      ∃ fts, P.env.structFields? id = some fts ∧ fieldIdx < fts.length ∧
        ∃ tail, s = .i64 :: tail ∧ NextAt P pc (.i64 :: tail)
  | .larrayAddr elemTy len =>
      ∃ tail idxTy, s = idxTy :: .i64 :: tail ∧ idxTy.isInt = true ∧
        NextAt P pc (.i64 :: tail)
  | .ptrLoad ty =>
      ∃ tail, s = .i64 :: tail ∧ NextAt P pc (ty :: tail)
  | .ptrStore ty =>
      ∃ tail, s = ty :: .i64 :: tail ∧ NextAt P pc (ty :: tail)
  | .boxNew elemTy =>
      ∃ tail, s = elemTy :: tail ∧ NextAt P pc (.i64 :: tail)
  | .boxGet elemTy =>
      ∃ tail, s = .i64 :: tail ∧ NextAt P pc (elemTy :: tail)
  | .boxSet elemTy =>
      ∃ tail, s = elemTy :: .i64 :: tail ∧ NextAt P pc (.i64 :: tail)
  | .boxFree =>
      ∃ tail, s = .i64 :: tail ∧ NextAt P pc tail
  | .viewNew ty len readonly =>
      ∃ tail, s = .i64 :: .i64 :: tail ∧ NextAt P pc (.i64 :: tail)
  | .viewGet ty =>
      ∃ tail, s = .i64 :: tail ∧ NextAt P pc (ty :: tail)
  | .viewSet ty =>
      ∃ tail, s = ty :: .i64 :: tail ∧ NextAt P pc (ty :: tail)
  | .viewTarget _ =>
      ∃ tail, s = .i64 :: tail ∧ NextAt P pc (.i64 :: tail)
  | .viewIndexAddr elemTy _ =>
      ∃ tail idxTy, s = idxTy :: .i64 :: tail ∧ idxTy.isInt = true ∧
        NextAt P pc (.i64 :: tail)
  | .viewIndexGet elemTy =>
      ∃ tail idxTy, s = idxTy :: .i64 :: tail ∧ idxTy.isInt = true ∧
        NextAt P pc (elemTy :: tail)
  | .viewIndexSet elemTy =>
      ∃ tail idxTy, s = elemTy :: idxTy :: .i64 :: tail ∧ idxTy.isInt = true ∧
        NextAt P pc (elemTy :: tail)
  | .builtinVoid _ argTys =>
      ∃ tail, s = argTys ++ tail ∧ NextAt P pc tail
  | .builtinRet _ argTys retTy =>
      ∃ tail, s = argTys ++ tail ∧ NextAt P pc (retTy :: tail)
  | .ret => s = [P.retTy]

/-- Program well-formedness: static stack certificate covers every instruction. -/
def Program.WellTyped (P : Program) : Prop :=
  P.stackTypes.size = P.code.size + 1 ∧
  (∀ pc instr s, pc < P.code.size → P.code[pc]? = some instr →
      P.stackTypes[pc]? = some s → InstrTyped P pc instr s)

/-- Live heap cells hold well-formed values. -/
def HeapWellFormed (env : TypeEnv) (heap : List Cell) : Prop :=
  ∀ (i : Nat) (c : Cell), heap[i]? = some c → c.alive = true →
    Val.WellFormed env c.value

/-- State well-typedness relative to a program certificate. -/
def State.WellTyped (P : Program) : State → Prop
  | .running pc stack locals globals heap =>
      pc < P.code.size ∧
      (∃ s, P.stackTypes[pc]? = some s ∧ TypedVals P.env stack s) ∧
      TypedVals P.env locals P.localTys ∧
      TypedVals P.env globals P.globalTys ∧
      HeapWellFormed P.env heap
  | .returned v => valTy v = P.retTy ∧ Val.WellFormed P.env v
  | .trapped _ => True

/-- A zero value for the scalar return types accepted for builtins. -/
def zeroVal : Ty → Option Val
  | .bool => some (.bool false)
  | .i32 => some (.i32 (BitVec.ofInt 32 0))
  | .i64 => some (.i64 (BitVec.ofInt 64 0))
  | .u32 => some (.u32 (BitVec.ofNat 32 0))
  | .u64 => some (.u64 (BitVec.ofNat 64 0))
  | _ => none

/-- Execute one instruction.  Well-typed configurations always step (possibly
to an explicit trap); `none` is reserved for malformed untyped input. -/
def stepInstr (P : Program) (pc : Nat) (instr : Instr)
    (stack locals globals : List Val) (heap : List Cell) : Option State :=
  match instr with
  | .nop => some (.running (pc + 1) stack locals globals heap)
  | .label _ => some (.running (pc + 1) stack locals globals heap)
  | .pushBool b => some (.running (pc + 1) (.bool b :: stack) locals globals heap)
  | .pushI32 v => some (.running (pc + 1) (.i32 v :: stack) locals globals heap)
  | .pushI64 v => some (.running (pc + 1) (.i64 v :: stack) locals globals heap)
  | .pushU32 v => some (.running (pc + 1) (.u32 v :: stack) locals globals heap)
  | .pushU64 v => some (.running (pc + 1) (.u64 v :: stack) locals globals heap)
  | .loadLocal idx _ =>
      match locals[idx]? with
      | some v => some (.running (pc + 1) (v :: stack) locals globals heap)
      | none => none
  | .storeLocal idx _ =>
      match stack with
      | [] => none
      | v :: rest =>
          match setAt locals idx v with
          | some locals' => some (.running (pc + 1) rest locals' globals heap)
          | none => none
  | .loadGlobal idx _ =>
      match globals[idx]? with
      | some v => some (.running (pc + 1) (v :: stack) locals globals heap)
      | none => none
  | .storeGlobal idx _ =>
      match stack with
      | [] => none
      | v :: rest =>
          match setAt globals idx v with
          | some globals' => some (.running (pc + 1) rest locals globals' heap)
          | none => none
  | .unary op _ =>
      match stack with
      | [] => none
      | v :: rest =>
          match evalUnary op v with
          | some w => some (.running (pc + 1) (w :: rest) locals globals heap)
          | none => some (.trapped .invalidOperation)
  | .binary op _ =>
      match stack with
      | v2 :: v1 :: rest =>
          match evalBinary op v1 v2 with
          | some w => some (.running (pc + 1) (w :: rest) locals globals heap)
          | none => some (.trapped .invalidOperation)
      | _ => none
  | .cmp op _ =>
      match stack with
      | v2 :: v1 :: rest =>
          match evalCmp op v1 v2 with
          | some w => some (.running (pc + 1) (w :: rest) locals globals heap)
          | none => some (.trapped .invalidOperation)
      | _ => none
  | .cast fromTy toTy checked =>
      match stack with
      | v :: rest =>
          match evalCast fromTy toTy checked v with
          | .ok w => some (.running (pc + 1) (w :: rest) locals globals heap)
          | .trap r => some (.trapped r)
      | [] => none
  | .dup =>
      match stack with
      | v :: rest => some (.running (pc + 1) (v :: v :: rest) locals globals heap)
      | [] => none
  | .pop =>
      match stack with
      | _ :: rest => some (.running (pc + 1) rest locals globals heap)
      | [] => none
  | .jmp target => some (.running target stack locals globals heap)
  | .jz target =>
      match stack with
      | .bool b :: rest =>
          some (.running (if b then pc + 1 else target) rest locals globals heap)
      | _ => some (.trapped .invalidOperation)
  | .jnz target =>
      match stack with
      | .bool b :: rest =>
          some (.running (if b then target else pc + 1) rest locals globals heap)
      | _ => some (.trapped .invalidOperation)
  | .structNew id =>
      match P.env.structFields? id with
      | none => some (.trapped .invalidField)
      | some fts =>
          match popN fts.length stack with
          | none => none
          | some (fields, rest) =>
              some (.running (pc + 1) (.struct id fields :: rest) locals globals heap)
  | .structGet id fieldIdx =>
      match stack with
      | v :: rest =>
          match v with
          | .struct vid fields =>
              if vid != id then some (.trapped .invalidField)
              else
                match fields[fieldIdx]? with
                | some w => some (.running (pc + 1) (w :: rest) locals globals heap)
                | none => some (.trapped .invalidField)
          | _ => some (.trapped .invalidField)
      | [] => none
  | .structSet id fieldIdx =>
      match stack with
      | newVal :: sval :: rest =>
          match sval with
          | .struct vid fields =>
              if vid != id then some (.trapped .invalidField)
              else
                match fields[fieldIdx]?, valTy newVal with
                | some old, ft =>
                    if ft != valTy old then some (.trapped .invalidField)
                    else
                      match setAt fields fieldIdx newVal with
                      | some fields' =>
                          some (.running (pc + 1) (.struct id fields' :: rest)
                            locals globals heap)
                      | none => some (.trapped .invalidField)
                | _, _ => some (.trapped .invalidField)
          | _ => some (.trapped .invalidField)
      | _ => none
  | .arrayNew elemTy len =>
      match popN len stack with
      | none => none
      | some (elems, rest) =>
          some (.running (pc + 1) (.arr elemTy len elems :: rest)
            locals globals heap)
  | .arrayGet elemTy _ =>
      match stack with
      | idx :: arr :: rest =>
          match arr with
          | .arr e len elems =>
              if e != elemTy then some (.trapped .invalidOperation)
              else
                match valAsInt idx with
                | none => some (.trapped .invalidOperation)
                | some n =>
                    if 0 ≤ n && n.toNat < elems.length then
                      match elems[n.toNat]? with
                      | some w => some (.running (pc + 1) (w :: rest)
                          locals globals heap)
                      | none => some (.trapped .bounds)
                    else some (.trapped .bounds)
          | _ => some (.trapped .invalidOperation)
      | _ => none
  | .arraySet elemTy _ =>
      match stack with
      | val :: idx :: arr :: rest =>
          match arr with
          | .arr e len elems =>
              if e != elemTy then some (.trapped .invalidOperation)
              else if valTy val != elemTy then some (.trapped .invalidOperation)
              else
                match valAsInt idx with
                | none => some (.trapped .invalidOperation)
                | some n =>
                    if 0 ≤ n && n.toNat < elems.length then
                      match setAt elems n.toNat val with
                      | some elems' => some (.running (pc + 1)
                          (.arr elemTy len elems' :: rest) locals globals heap)
                      | none => some (.trapped .bounds)
                    else some (.trapped .bounds)
          | _ => some (.trapped .invalidOperation)
      | _ => none
  | .laddrLocal idx =>
      if idx < locals.length then
        some (.running (pc + 1)
          (.ptr { root := some (.local idx), steps := [], offset := 0 } :: stack)
          locals globals heap)
      else some (.trapped .invalidOperation)
  | .laddrGlobal idx =>
      if idx < globals.length then
        some (.running (pc + 1)
          (.ptr { root := some (.global idx), steps := [], offset := 0 } :: stack)
          locals globals heap)
      else some (.trapped .invalidOperation)
  | .lfieldAddr id fieldIdx =>
      match stack with
      | v :: rest =>
          match v with
          | .ptr p =>
              if p.offset != 0 then some (.trapped .bounds)
              else
                match readPtr locals globals heap p with
                | .ok cur =>
                    match cur with
                    | .struct vid fields =>
                        if vid != id then some (.trapped .invalidField)
                        else if fieldIdx < fields.length then
                          some (.running (pc + 1)
                            (.ptr { p with steps := p.steps ++ [.field fieldIdx] } :: rest)
                            locals globals heap)
                        else some (.trapped .invalidField)
                    | _ => some (.trapped .invalidField)
                | .trap r => some (.trapped r)
          | _ => some (.trapped .invalidOperation)
      | [] => none
  | .larrayAddr elemTy _ =>
      match stack with
      | idx :: v :: rest =>
          match v with
          | .ptr p =>
              if p.offset != 0 then some (.trapped .bounds)
              else
                match valAsInt idx, readPtr locals globals heap p with
                | some n, .ok cur =>
                    match cur with
                    | .arr e len elems =>
                        if e != elemTy then some (.trapped .invalidOperation)
                        else if 0 ≤ n && n.toNat < elems.length then
                          some (.running (pc + 1)
                            (.ptr { p with steps := p.steps ++ [.index n.toNat] } :: rest)
                            locals globals heap)
                        else some (.trapped .bounds)
                    | _ => some (.trapped .invalidOperation)
                | _, .trap r => some (.trapped r)
                | _, _ => some (.trapped .invalidOperation)
          | _ => some (.trapped .invalidOperation)
      | _ => none
  | .ptrLoad ty =>
      match stack with
      | v :: rest =>
          match v with
          | .ptr p =>
              match readPtr locals globals heap p with
              | .ok w =>
                  if valTy w != ty then some (.trapped .invalidOperation)
                  else some (.running (pc + 1) (w :: rest) locals globals heap)
              | .trap r => some (.trapped r)
          | _ => some (.trapped .invalidOperation)
      | [] => none
  | .ptrStore ty =>
      match stack with
      | val :: v :: rest =>
          match v with
          | .ptr p =>
              if valTy val != ty then some (.trapped .invalidOperation)
              else
                match readPtr locals globals heap p with
                | .ok old =>
                    if valTy old != valTy val then some (.trapped .invalidOperation)
                    else
                      match writePtr locals globals heap p val with
                      | .ok (locals', globals', heap') =>
                          some (.running (pc + 1) (val :: rest)
                            locals' globals' heap')
                      | .trap r => some (.trapped r)
                | .trap r => some (.trapped r)
          | _ => some (.trapped .invalidOperation)
      | _ => none
  | .boxNew elemTy =>
      match stack with
      | val :: rest =>
          if valTy val != elemTy then some (.trapped .invalidOperation)
          else
            let cellIdx := heap.length
            let heap' := heap ++ [{ value := val, alive := true }]
            some (.running (pc + 1)
              (.ptr { root := some (.cell cellIdx), steps := [], offset := 0 } :: rest)
              locals globals heap')
      | [] => none
  | .boxGet elemTy =>
      match stack with
      | h :: rest =>
          match h with
          | .ptr p =>
              match p.root with
              | some (.cell cellIdx) =>
                  if p.steps != [] || p.offset != 0 then
                    some (.trapped .invalidOperation)
                  else
                    match heap[cellIdx]? with
                    | none => some (.trapped .danglingPointer)
                    | some c =>
                        if !c.alive then some (.trapped .useAfterFree)
                        else if valTy c.value != elemTy then
                          some (.trapped .invalidOperation)
                        else some (.running (pc + 1) (c.value :: rest)
                          locals globals heap)
              | _ => some (.trapped .invalidOperation)
          | _ => some (.trapped .invalidOperation)
      | [] => none
  | .boxSet elemTy =>
      match stack with
      | val :: h :: rest =>
          match h with
          | .ptr p =>
              match p.root with
              | some (.cell cellIdx) =>
                  if p.steps != [] || p.offset != 0 then
                    some (.trapped .invalidOperation)
                  else if valTy val != elemTy then
                    some (.trapped .invalidOperation)
                  else
                    match heap[cellIdx]? with
                    | none => some (.trapped .danglingPointer)
                    | some c =>
                        if !c.alive then some (.trapped .useAfterFree)
                        else
                          match setAt heap cellIdx { c with value := val } with
                          | some heap' =>
                              some (.running (pc + 1) (h :: rest)
                                locals globals heap')
                          | none => some (.trapped .danglingPointer)
              | _ => some (.trapped .invalidOperation)
          | _ => some (.trapped .invalidOperation)
      | _ => none
  | .boxFree =>
      match stack with
      | h :: rest =>
          match h with
          | .ptr p =>
              match p.root with
              | some (.cell cellIdx) =>
                  if p.steps != [] || p.offset != 0 then
                    some (.trapped .invalidOperation)
                  else
                    match heap[cellIdx]? with
                    | none => some (.trapped .danglingPointer)
                    | some c =>
                        if !c.alive then some (.trapped .doubleFree)
                        else
                          match setAt heap cellIdx { c with alive := false } with
                          | some heap' =>
                              some (.running (pc + 1) rest locals globals heap')
                          | none => some (.trapped .danglingPointer)
              | _ => some (.trapped .invalidOperation)
          | _ => some (.trapped .invalidOperation)
      | [] => none
  | .viewNew ty len readonly =>
      match stack with
      | target :: owner :: rest =>
          match target with
          | .ptr p =>
              match readPtr locals globals heap p with
              | .trap r => some (.trapped r)
              | .ok _ =>
                  match owner with
                  | .ptr op =>
                      match op.root with
                      | some (.cell ci) =>
                          match heap[ci]? with
                          | some c =>
                              if !c.alive then some (.trapped .useAfterFree)
                              else some (.running (pc + 1)
                                (.view { target := p, offset := 0, length := len,
                                         readonly := readonly } :: rest)
                                locals globals heap)
                          | none => some (.trapped .danglingPointer)
                      | _ => some (.running (pc + 1)
                          (.view { target := p, offset := 0, length := len,
                                   readonly := readonly } :: rest)
                          locals globals heap)
                  | _ => some (.running (pc + 1)
                      (.view { target := p, offset := 0, length := len,
                               readonly := readonly } :: rest)
                      locals globals heap)
          | _ => some (.trapped .invalidOperation)
      | _ => none
  | .viewGet ty =>
      match stack with
      | h :: rest =>
          match h with
          | .view v =>
              match readPtr locals globals heap v.target with
              | .ok w =>
                  if valTy w != ty then some (.trapped .invalidOperation)
                  else some (.running (pc + 1) (w :: rest) locals globals heap)
              | .trap r => some (.trapped r)
          | _ => some (.trapped .invalidOperation)
      | [] => none
  | .viewSet ty =>
      match stack with
      | val :: h :: rest =>
          match h with
          | .view v =>
              if v.readonly then some (.trapped .readOnlyView)
              else if valTy val != ty then some (.trapped .invalidOperation)
              else
                match readPtr locals globals heap v.target with
                | .ok old =>
                    if valTy old != valTy val then
                      some (.trapped .invalidOperation)
                    else
                      match writePtr locals globals heap v.target val with
                      | .ok (locals', globals', heap') =>
                          some (.running (pc + 1) (val :: rest)
                            locals' globals' heap')
                      | .trap r => some (.trapped r)
                | .trap r => some (.trapped r)
          | _ => some (.trapped .invalidOperation)
      | _ => none
  | .viewTarget requireMut =>
      match stack with
      | h :: rest =>
          match h with
          | .view v =>
              if requireMut && v.readonly then some (.trapped .readOnlyView)
              else some (.running (pc + 1) (.ptr v.target :: rest)
                locals globals heap)
          | _ => some (.trapped .invalidOperation)
      | [] => none
  | .viewIndexAddr elemTy requireMut =>
      match stack with
      | idx :: h :: rest =>
          match h with
          | .view v =>
              if requireMut && v.readonly then some (.trapped .readOnlyView)
              else
                match valAsInt idx, readPtr locals globals heap v.target with
                | some n, .ok cur =>
                    match cur with
                    | .arr e len elems =>
                        if e != elemTy then some (.trapped .invalidOperation)
                        else if 0 ≤ n && n.toNat < elems.length &&
                            n.toNat < v.length then
                          some (.running (pc + 1)
                            (.ptr { v.target with
                                    steps := v.target.steps ++ [.index n.toNat] } :: rest)
                            locals globals heap)
                        else some (.trapped .bounds)
                    | _ => some (.trapped .invalidOperation)
                | _, .trap r => some (.trapped r)
                | _, _ => some (.trapped .invalidOperation)
          | _ => some (.trapped .invalidOperation)
      | _ => none
  | .viewIndexGet elemTy =>
      match stack with
      | idx :: h :: rest =>
          match h with
          | .view v =>
              match valAsInt idx, readPtr locals globals heap v.target with
              | some n, .ok cur =>
                  match cur with
                  | .arr e len elems =>
                      if e != elemTy then some (.trapped .invalidOperation)
                      else if 0 ≤ n && n.toNat < elems.length &&
                          n.toNat < v.length then
                        match elems[n.toNat]? with
                        | some w =>
                            if valTy w != elemTy then
                              some (.trapped .invalidOperation)
                            else some (.running (pc + 1) (w :: rest)
                              locals globals heap)
                        | none => some (.trapped .bounds)
                      else some (.trapped .bounds)
                  | _ => some (.trapped .invalidOperation)
              | _, .trap r => some (.trapped r)
              | _, _ => some (.trapped .invalidOperation)
          | _ => some (.trapped .invalidOperation)
      | _ => none
  | .viewIndexSet elemTy =>
      match stack with
      | val :: idx :: h :: rest =>
          match h with
          | .view v =>
              if v.readonly then some (.trapped .readOnlyView)
              else if valTy val != elemTy then some (.trapped .invalidOperation)
              else
                match valAsInt idx, readPtr locals globals heap v.target with
                | some n, .ok cur =>
                    match cur with
                    | .arr e len elems =>
                        if e != elemTy then some (.trapped .invalidOperation)
                        else if 0 ≤ n && n.toNat < elems.length &&
                            n.toNat < v.length then
                          match elems[n.toNat]? with
                          | some old =>
                              if valTy old != elemTy then
                                some (.trapped .invalidOperation)
                              else
                                match setAt elems n.toNat val with
                                | some elems' =>
                                    match writePtr locals globals heap v.target
                                        (.arr elemTy len elems') with
                                    | .ok (locals', globals', heap') =>
                                        some (.running (pc + 1) (val :: rest)
                                          locals' globals' heap')
                                    | .trap r => some (.trapped r)
                                | none => some (.trapped .bounds)
                          | none => some (.trapped .bounds)
                        else some (.trapped .bounds)
                    | _ => some (.trapped .invalidOperation)
                | _, .trap r => some (.trapped r)
                | _, _ => some (.trapped .invalidOperation)
          | _ => some (.trapped .invalidOperation)
      | _ => none
  | .builtinVoid _f argTys =>
      match popN argTys.length stack with
      | none => none
      | some (_args, rest) =>
          some (.running (pc + 1) rest locals globals heap)
  | .builtinRet _ argTys retTy =>
      match popN argTys.length stack with
      | none => none
      | some (_args, rest) =>
          match zeroVal retTy with
          | some w => some (.running (pc + 1) (w :: rest) locals globals heap)
          | none => some (.trapped .invalidOperation)
  | .ret =>
      match stack with
      | [v] => some (.returned v)
      | _ => none

def Program.step (P : Program) : State → Option State
  | .running pc stack locals globals heap =>
      match P.code[pc]? with
      | some instr => stepInstr P pc instr stack locals globals heap
      | none => none
  | .returned _ => none
  | .trapped _ => none

/-- Execute at most `n` steps. -/
def runSteps (P : Program) : Nat → State → State
  | 0, s => s
  | n + 1, s =>
      match P.step s with
      | some s' => runSteps P n s'
      | none => s

end Lore.MemoryIr
