/-!
# Aggregate and pattern-matching semantics for the Lore IR

This module extends the verified stack-machine slice with aggregates and
pattern matching:

* structs described by a type environment with explicit field byte offsets
  (`struct id`, `TypeEnv.structFields?`, `fieldOffsets`, `fieldOffset?`);
* arrays with runtime length and bounds-checked `arrayNew`/`arrayLen`/
  `arrayGet`/`arraySet`;
* enums/tagged unions with a tag and payload list, checked against the enum's
  declared variants (`TypeEnv.enumVariants?`), plus tag validity checks;
* patterns (wildcard, binding, scalar literal, struct destructuring, enum
  variant payload destructuring) with defensive matching, static pattern
  typing (`Pattern.bindTypes`), and conservative exhaustiveness
  (`PatternsExhaustive`);
* scalar unary/binary/comparison operations and `assert` used by real match
  lowering, plus single-slot `enumPayloadAt` payload extraction;
* explicit runtime traps: `.bounds` for negative/out-of-range array indices,
  `.invalidField` for bad struct field access/destructuring, `.invalidTag` for
  invalid or mismatched enum tags, `.noMatch` for a non-matching arm in an
  unproved/untyped match, `.assertFailed` for a false `assert`, and
  `.invalidOperation` for malformed untyped values.

Well-formed runtime values (`Val.WellFormed`) carry the structural invariant
that struct fields, array elements, and enum tag/payload agree with the type
environment.  Well-typed configurations cannot get stuck: every instruction
either steps to a running/returned state or to an explicit trap.  Proofs are in
`AggregateSafety.lean`.

Limitations (deliberately out of scope in this slice):
* The type environment is flat (no recursive/mutually recursive type
  definitions by name) and struct layout uses deterministic slot byte widths.
* Pattern matching has no guards and exhaustiveness is conservative (it accepts
  irrefutable patterns, complete bool literal cases, and complete per-tag enum
  patterns with irrefutable payload subpatterns; it rejects some exhaustive
  combinations that would need matrix/decision-tree reasoning).
* Heap allocation, ownership/drop of aggregate payloads, aliasing/mutation in
  place, and runtime code generation are not modelled here.
-/

namespace Lore.SemanticsAgg

/-- Scalar and aggregate types.  Aggregate shapes are looked up by id in a
`TypeEnv`. -/
inductive Ty where
  | bool
  | i32
  | i64
  | u32
  | u64
  | struct (id : Nat)
  | array (elem : Ty)
  | enum (id : Nat)
  deriving DecidableEq, Repr, Inhabited

/-- Static definition table for struct fields and enum variant payloads. -/
structure TypeEnv where
  structs : List (Nat × List Ty)
  enums : List (Nat × List (List Ty))
  deriving DecidableEq, Repr

def lookupNat {α : Type} (id : Nat) : List (Nat × α) → Option α
  | [] => none
  | (k, v) :: rest => if k == id then some v else lookupNat id rest

def TypeEnv.structFields? (env : TypeEnv) (id : Nat) : Option (List Ty) :=
  lookupNat id env.structs

def TypeEnv.enumVariants? (env : TypeEnv) (id : Nat) : Option (List (List Ty)) :=
  lookupNat id env.enums

/-- Fixed slot byte widths used for struct field offsets.  Scalars have their
natural widths; aggregate handles/descriptors are 8/16 bytes in this model. -/
def Ty.byteWidth : Ty → Nat
  | .bool => 1
  | .i32 => 4
  | .u32 => 4
  | .i64 => 8
  | .u64 => 8
  | .struct _ => 8
  | .array _ => 16
  | .enum _ => 16

/-- Cumulative byte offsets of a struct's fields, starting at `base`. -/
def fieldOffsetsFrom (base : Nat) : List Ty → List Nat
  | [] => []
  | t :: ts => base :: fieldOffsetsFrom (base + t.byteWidth) ts

def fieldOffsets (fields : List Ty) : List Nat :=
  fieldOffsetsFrom 0 fields

/-- Byte offset of field `idx`, or `none` if `idx` is out of range. -/
def fieldOffset? (fields : List Ty) (idx : Nat) : Option Nat :=
  (fieldOffsets fields)[idx]?

/-- Is an integer type usable as an array index? -/
def Ty.isInt : Ty → Bool
  | .i32 | .i64 | .u32 | .u64 => true
  | _ => false

def Ty.intWidth : Ty → Nat
  | .i32 | .u32 => 32
  | .i64 | .u64 => 64
  | _ => 0

/-- Runtime values.  Aggregate values carry the descriptor id/element type
needed to check consistency with the type environment and each other. -/
inductive Val where
  | bool (b : Bool)
  | i32 (v : BitVec 32)
  | i64 (v : BitVec 64)
  | u32 (v : BitVec 32)
  | u64 (v : BitVec 64)
  | struct (id : Nat) (fields : List Val)
  | arr (elemTy : Ty) (elems : List Val)
  | enum (id : Nat) (tag : Nat) (payload : List Val)
  deriving Repr

/-- The runtime type of a value. -/
def valTy : Val → Ty
  | .bool _ => .bool
  | .i32 _ => .i32
  | .i64 _ => .i64
  | .u32 _ => .u32
  | .u64 _ => .u64
  | .struct id _ => .struct id
  | .arr elemTy _ => .array elemTy
  | .enum id _ _ => .enum id

mutual
/-- Well-formed runtime values relative to a type environment. -/
inductive Val.WellFormed (env : TypeEnv) : Val → Prop
  | bool (b : Bool) : Val.WellFormed env (.bool b)
  | i32 (v : BitVec 32) : Val.WellFormed env (.i32 v)
  | i64 (v : BitVec 64) : Val.WellFormed env (.i64 v)
  | u32 (v : BitVec 32) : Val.WellFormed env (.u32 v)
  | u64 (v : BitVec 64) : Val.WellFormed env (.u64 v)
  | struct {id : Nat} {fields : List Val} {fts : List Ty} :
      env.structFields? id = some fts →
      FieldsWellFormed env fts fields →
      Val.WellFormed env (.struct id fields)
  | arr {elemTy : Ty} {elems : List Val} :
      ElemsWellFormed env elemTy elems →
      Val.WellFormed env (.arr elemTy elems)
  | enum {id : Nat} {tag : Nat} {payload : List Val}
      {variants : List (List Ty)} {payloadTys : List Ty} :
      env.enumVariants? id = some variants →
      variants[tag]? = some payloadTys →
      FieldsWellFormed env payloadTys payload →
      Val.WellFormed env (.enum id tag payload)

/-- Struct fields/enum payload: each value has the corresponding field type
and is itself well formed. -/
inductive FieldsWellFormed (env : TypeEnv) : List Ty → List Val → Prop
  | nil : FieldsWellFormed env [] []
  | cons {t : Ty} {ts : List Ty} {v : Val} {vs : List Val} :
      valTy v = t → Val.WellFormed env v →
      FieldsWellFormed env ts vs → FieldsWellFormed env (t :: ts) (v :: vs)

/-- Homogeneous array elements. -/
inductive ElemsWellFormed (env : TypeEnv) : Ty → List Val → Prop
  | nil (elemTy : Ty) : ElemsWellFormed env elemTy []
  | cons {elemTy : Ty} {v : Val} {vs : List Val} :
      valTy v = elemTy → Val.WellFormed env v →
      ElemsWellFormed env elemTy vs → ElemsWellFormed env elemTy (v :: vs)
end

/-- A value stack is typed pointwise and every value is well formed. -/
inductive TypedVals (env : TypeEnv) : List Val → List Ty → Prop where
  | nil : TypedVals env [] []
  | cons {v vs t ts} : valTy v = t → Val.WellFormed env v →
      TypedVals env vs ts → TypedVals env (v :: vs) (t :: ts)

/-- Explicit runtime trap reasons. -/
inductive TrapReason where
  | bounds
  | invalidTag
  | invalidField
  | invalidOperation
  | noMatch
  | assertFailed
  deriving DecidableEq, Repr

/-- Result of a potentially trapping operation. -/
inductive OpResult (α : Type) where
  | ok (x : α)
  | trap (reason : TrapReason)

mutual
/-- Executable structural equality on values (for concrete `#guard` checks). -/
def valEqBool : Val → Val → Bool
  | .bool a, .bool b => a == b
  | .i32 a, .i32 b => a == b
  | .i64 a, .i64 b => a == b
  | .u32 a, .u32 b => a == b
  | .u64 a, .u64 b => a == b
  | .struct i1 fs1, .struct i2 fs2 => i1 == i2 && listValEqBool fs1 fs2
  | .arr t1 xs, .arr t2 ys => t1 == t2 && listValEqBool xs ys
  | .enum i1 t1 ps1, .enum i2 t2 ps2 =>
      i1 == i2 && t1 == t2 && listValEqBool ps1 ps2
  | _, _ => false

def listValEqBool : List Val → List Val → Bool
  | [], [] => true
  | x :: xs, y :: ys => valEqBool x y && listValEqBool xs ys
  | _, _ => false
end

instance : BEq Val := ⟨valEqBool⟩

instance [BEq α] : BEq (OpResult α) where
  beq
  | .ok x, .ok y => x == y
  | .trap r1, .trap r2 => r1 == r2
  | _, _ => false

/-! ## Scalar operations

The real IR lowers pattern tests and surrounding computations into scalar
arithmetic/comparisons (`eq`, `lt`, arithmetic, unary ops) on the core machine
types.  These mirror the scalar core model in `SemanticsExtended.lean`, limited
to the scalar types present in this aggregate model (`bool`/`i32`/`i64`/`u32`/
`u64`). -/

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
  | _, .i32 => some .bool
  | _, .i64 => some .bool
  | _, .u32 => some .bool
  | _, .u64 => some .bool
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

def evalUnary : UnOp → Val → Option Val
  | .neg, .i32 a => some (.i32 (-a))
  | .neg, .i64 a => some (.i64 (-a))
  | .not, .bool b => some (.bool (!b))
  | .bitnot, .i32 a => some (.i32 (~~~a))
  | .bitnot, .i64 a => some (.i64 (~~~a))
  | .bitnot, .u32 a => some (.u32 (~~~a))
  | .bitnot, .u64 a => some (.u64 (~~~a))
  | _, _ => none

def evalBinary (op : BinOp) : Val → Val → Option Val
  | .i32 a, .i32 b => some (.i32 (bvBinary op a b))
  | .i64 a, .i64 b => some (.i64 (bvBinary op a b))
  | .u32 a, .u32 b => some (.u32 (bvBinary op a b))
  | .u64 a, .u64 b => some (.u64 (bvBinary op a b))
  | _, _ => none

def valEq? : Val → Val → Option Bool
  | .bool a, .bool b => some (a == b)
  | .i32 a, .i32 b => some (a == b)
  | .i64 a, .i64 b => some (a == b)
  | .u32 a, .u32 b => some (a == b)
  | .u64 a, .u64 b => some (a == b)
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

/-! ## Integer encoding and array index interpretation -/

def valAsInt : Val → Option Int
  | .i32 v => some v.toInt
  | .i64 v => some v.toInt
  | .u32 v => some (Int.ofNat v.toNat)
  | .u64 v => some (Int.ofNat v.toNat)
  | _ => none

/-- Replace the `i`-th entry of a list, failing if out of bounds. -/
def setAt : List α → Nat → α → Option (List α)
  | [], _, _ => none
  | _ :: xs, 0, v => some (v :: xs)
  | x :: xs, i + 1, v =>
      match setAt xs i v with
      | some xs' => some (x :: xs')
      | none => none

def popN : Nat → List Val → Option (List Val × List Val)
  | 0, l => some ([], l)
  | _ + 1, [] => none
  | n + 1, x :: xs =>
      match popN n xs with
      | some (ys, rest) => some (x :: ys, rest)
      | none => none

/-! ## Aggregate operations -/

mutual
/-- Executable check corresponding to `Val.WellFormed` / `FieldsWellFormed`. -/
def wellFormedBool (env : TypeEnv) : Val → Bool
  | .bool _ => true
  | .i32 _ => true
  | .i64 _ => true
  | .u32 _ => true
  | .u64 _ => true
  | .struct id fields =>
      match env.structFields? id with
      | none => false
      | some fts => fieldsWellFormedBool env fts fields
  | .arr elemTy elems => elemsWellFormedBool env elemTy elems
  | .enum id tag payload =>
      match env.enumVariants? id with
      | none => false
      | some variants =>
          match variants[tag]? with
          | none => false
          | some payloadTys => fieldsWellFormedBool env payloadTys payload

def fieldsWellFormedBool (env : TypeEnv) : List Ty → List Val → Bool
  | [], [] => true
  | t :: ts, v :: vs =>
      valTy v == t && wellFormedBool env v && fieldsWellFormedBool env ts vs
  | _, _ => false

def elemsWellFormedBool (env : TypeEnv) (elemTy : Ty) : List Val → Bool
  | [] => true
  | v :: vs =>
      valTy v == elemTy && wellFormedBool env v &&
        elemsWellFormedBool env elemTy vs
end

/-- Validate and construct a struct value from field values. -/
def evalStructNew (env : TypeEnv) (id : Nat) (fields : List Val) : OpResult Val :=
  match env.structFields? id with
  | none => .trap .invalidField
  | some fts =>
      if fields.length == fts.length then
        if fieldsWellFormedBool env fts fields then
          .ok (.struct id fields)
        else .trap .invalidField
      else .trap .invalidField

/-- Bounds/type-checked struct field read. -/
def evalStructGet (env : TypeEnv) (id : Nat) (fieldIdx : Nat) (v : Val) :
    OpResult Val :=
  match v with
  | .struct vid fields =>
      if id != vid then .trap .invalidField
      else
        match env.structFields? id with
        | none => .trap .invalidField
        | some fts =>
            match fieldOffset? fts fieldIdx with
            | none => .trap .invalidField
            | some _offset =>
                match fields[fieldIdx]? with
                | some w => .ok w
                | none => .trap .invalidField
  | _ => .trap .invalidField

/-- Functional struct field update with the same field-offset check. -/
def evalStructSet (env : TypeEnv) (id : Nat) (fieldIdx : Nat)
    (newVal : Val) (v : Val) : OpResult Val :=
  match v with
  | .struct vid fields =>
      if id != vid then .trap .invalidField
      else
        match env.structFields? id with
        | none => .trap .invalidField
        | some fts =>
            match fieldOffset? fts fieldIdx with
            | none => .trap .invalidField
            | some _offset =>
                match fts[fieldIdx]? with
                | none => .trap .invalidField
                | some fieldTy =>
                    if valTy newVal != fieldTy then .trap .invalidField
                    else if !(wellFormedBool env newVal) then .trap .invalidField
                    else
                      match setAt fields fieldIdx newVal with
                      | some fields' => .ok (.struct id fields')
                      | none => .trap .invalidField
  | _ => .trap .invalidField

/-- Validate and construct an array value. -/
def evalArrayNew (env : TypeEnv) (elemTy : Ty) (elems : List Val) : OpResult Val :=
  if elemsWellFormedBool env elemTy elems then .ok (.arr elemTy elems)
  else .trap .invalidOperation

def evalArrayLen (elemTy : Ty) (v : Val) : OpResult Val :=
  match v with
  | .arr te elems =>
      if te = elemTy then .ok (.u64 (BitVec.ofNat 64 elems.length))
      else .trap .invalidOperation
  | _ => .trap .invalidOperation

def arrayGetAt (elems : List Val) (n : Int) : OpResult Val :=
  if n < 0 then .trap .bounds
  else if n.toNat < elems.length then
    match elems[n.toNat]? with
    | some v => .ok v
    | none => .trap .bounds
  else .trap .bounds

def evalArrayGet (elemTy : Ty) (elems : List Val) (idx : Val) : OpResult Val :=
  match valAsInt idx with
  | none => .trap .invalidOperation
  | some n => arrayGetAt elems n

/-- Functional array update, checking index bounds and the element type. -/
def evalArraySet (env : TypeEnv) (elemTy : Ty) (elems : List Val)
    (idx val : Val) : OpResult Val :=
  match valAsInt idx with
  | none => .trap .invalidOperation
  | some n =>
      if n < 0 then .trap .bounds
      else if n.toNat < elems.length then
        if valTy val != elemTy then .trap .invalidOperation
        else if !(wellFormedBool env val) then .trap .invalidOperation
        else
          match setAt elems n.toNat val with
          | some elems' => .ok (.arr elemTy elems')
          | none => .trap .bounds
      else .trap .bounds

/-- Validate and construct an enum value. -/
def evalEnumNew (env : TypeEnv) (id : Nat) (tag : Nat)
    (payload : List Val) : OpResult Val :=
  match env.enumVariants? id with
  | none => .trap .invalidTag
  | some variants =>
      match variants[tag]? with
      | none => .trap .invalidTag
      | some payloadTys =>
          if fieldsWellFormedBool env payloadTys payload then
            .ok (.enum id tag payload)
          else .trap .invalidTag

/-- Read an enum's tag after checking tag validity. -/
def evalEnumTag (env : TypeEnv) (id : Nat) (v : Val) : OpResult Val :=
  match v with
  | .enum vid tag _ =>
      if vid != id then .trap .invalidTag
      else
        match env.enumVariants? id with
        | none => .trap .invalidTag
        | some variants =>
            if tag < variants.length then
              .ok (.i32 (BitVec.ofNat 32 tag))
            else .trap .invalidTag
  | _ => .trap .invalidTag

/-- Extract an enum variant payload by expected tag; a tag mismatch or invalid
tag traps `.invalidTag` (patterns use the defensive `matchPattern` instead). -/
def evalEnumPayload (env : TypeEnv) (id : Nat) (tag : Nat) (v : Val) :
    OpResult (List Val) :=
  match v with
  | .enum vid rtag payload =>
      if vid != id then .trap .invalidTag
      else
        match env.enumVariants? id with
        | none => .trap .invalidTag
        | some variants =>
            match variants[tag]? with
            | none => .trap .invalidTag
            | some payloadTys =>
                if rtag != tag then .trap .invalidTag
                else if payload.length == payloadTys.length then .ok payload
                else .trap .invalidTag
  | _ => .trap .invalidTag

/-- Extract the `idx`-th payload value of a specific enum variant.  This is the
real IR `enum.payload a=variant b=payload_index` operation; unlike
`evalEnumPayload` it selects one payload slot and traps on an invalid tag or
payload index. -/
def evalEnumPayloadAt (env : TypeEnv) (id : Nat) (tag : Nat) (idx : Nat)
    (v : Val) : OpResult Val :=
  match evalEnumPayload env id tag v with
  | .ok payload =>
      match payload[idx]? with
      | some w => .ok w
      | none => .trap .invalidTag
  | .trap r => .trap r

/-! ## Patterns -/

/-- Surface pattern syntax.  Bindings are positional: a `bind` contributes the
scrutinee (or nested payload/field value) to the binding list in left-to-right
order; match arm targets receive them pushed onto the stack in that order. -/
inductive Pattern where
  | wildcard
  | bind
  | boolLit (b : Bool)
  | i32Lit (v : BitVec 32)
  | i64Lit (v : BitVec 64)
  | u32Lit (v : BitVec 32)
  | u64Lit (v : BitVec 64)
  | structPat (id : Nat) (fields : List Pattern)
  | variantPat (id : Nat) (tag : Nat) (payload : List Pattern)
  deriving Repr

mutual
/-- Static pattern typing: given the scrutinee type, return the types of bound
values in left-to-right order, or `none` if the pattern is ill-typed. -/
def Pattern.bindTypes (env : TypeEnv) : Ty → Pattern → Option (List Ty)
  | ty, .wildcard => some []
  | ty, .bind => some [ty]
  | ty, .boolLit _ => match ty with | .bool => some [] | _ => none
  | ty, .i32Lit _ => match ty with | .i32 => some [] | _ => none
  | ty, .i64Lit _ => match ty with | .i64 => some [] | _ => none
  | ty, .u32Lit _ => match ty with | .u32 => some [] | _ => none
  | ty, .u64Lit _ => match ty with | .u64 => some [] | _ => none
  | ty, .structPat id ps =>
      match ty, env.structFields? id with
      | .struct id', some fts =>
          if id == id' then Pattern.bindTypesList env fts ps else none
      | _, _ => none
  | ty, .variantPat id tag ps =>
      match ty, env.enumVariants? id with
      | .enum id', some variants =>
          if id == id' then
            match variants[tag]? with
            | some payloadTys => Pattern.bindTypesList env payloadTys ps
            | none => none
          else none
      | _, _ => none
termination_by ty p => sizeOf p

def Pattern.bindTypesList (env : TypeEnv) : List Ty → List Pattern → Option (List Ty)
  | [], [] => some []
  | t :: ts, p :: ps =>
      match Pattern.bindTypes env t p, Pattern.bindTypesList env ts ps with
      | some a, some b => some (a ++ b)
      | _, _ => none
  | _, _ => none
termination_by tys ps => sizeOf ps
end

mutual
/-- A single pattern is irrefutable for a type if it matches every well-formed
value of that type (and binds only well-typed values). -/
def Pattern.irrefutable (env : TypeEnv) : Ty → Pattern → Bool
  | _, .wildcard => true
  | _, .bind => true
  | _, .boolLit _ => false
  | _, .i32Lit _ => false
  | _, .i64Lit _ => false
  | _, .u32Lit _ => false
  | _, .u64Lit _ => false
  | ty, .structPat id ps =>
      match ty, env.structFields? id with
      | .struct id', some fts =>
          id == id' && Pattern.listIrrefutable env fts ps
      | _, _ => false
  | ty, .variantPat id tag ps =>
      match ty, env.enumVariants? id with
      | .enum id', some [payloadTys] =>
          id == id' && tag == 0 && Pattern.listIrrefutable env payloadTys ps
      | _, _ => false
termination_by ty p => sizeOf p

def Pattern.listIrrefutable (env : TypeEnv) : List Ty → List Pattern → Bool
  | [], [] => true
  | t :: ts, p :: ps =>
      Pattern.irrefutable env t p && Pattern.listIrrefutable env ts ps
  | _, _ => false
termination_by tys ps => sizeOf ps
end

def patternCoversBool (b : Bool) (p : Pattern) : Bool :=
  match p with
  | .boolLit b' => b == b'
  | _ => false

def patternCoversTag (env : TypeEnv) (id : Nat) (tag : Nat)
    (payloadTys : List Ty) (p : Pattern) : Bool :=
  match p with
  | .variantPat pid ptag ps =>
      pid == id && ptag == tag && Pattern.listIrrefutable env payloadTys ps
  | _ => false

def tagsCoveredAux (env : TypeEnv) (id : Nat) (pats : List Pattern) :
    Nat → List (List Ty) → Bool
  | _, [] => true
  | tag, payloadTys :: rest =>
      pats.any (patternCoversTag env id tag payloadTys) &&
        tagsCoveredAux env id pats (tag + 1) rest

def tagsCovered (env : TypeEnv) (id : Nat) (pats : List Pattern)
    (variants : List (List Ty)) : Bool :=
  tagsCoveredAux env id pats 0 variants

/-- Conservative exhaustiveness check for a pattern list at a scrutinee type.
It is sound (proved in `AggregateSafety.lean`) but intentionally incomplete. -/
def PatternsExhaustive (env : TypeEnv) (ty : Ty) (pats : List Pattern) : Bool :=
  if pats.any (fun p => Pattern.irrefutable env ty p) then true
  else
    match ty with
    | .enum id =>
        match env.enumVariants? id with
        | none => false
        | some variants => tagsCovered env id pats variants
    | .bool =>
        pats.any (patternCoversBool true) && pats.any (patternCoversBool false)
    | _ => false

/-- Outcome of matching one pattern or an arm list. -/
inductive MatchResult where
  | matched (vals : List Val)
  | noMatch
  | trapped (reason : TrapReason)
  deriving Repr

/-- Descriptor consistency check for a scrutinee before matching. -/
def checkScrutinee (env : TypeEnv) (ty : Ty) (v : Val) : Option TrapReason :=
  match ty, v with
  | .bool, .bool _ => none
  | .i32, .i32 _ => none
  | .i64, .i64 _ => none
  | .u32, .u32 _ => none
  | .u64, .u64 _ => none
  | .struct id, .struct vid _ => if id == vid then none else some .invalidField
  | .array elemTy, .arr te _ => if elemTy == te then none else some .invalidOperation
  | .enum id, .enum vid tag _ =>
      if id != vid then some .invalidTag
      else
        match env.enumVariants? id with
        | none => some .invalidTag
        | some variants =>
            if tag < variants.length then none else some .invalidTag
  | _, _ => some .invalidOperation

def enumTagValid (env : TypeEnv) (id : Nat) (tag : Nat) : Bool :=
  match env.enumVariants? id with
  | none => false
  | some variants => decide (tag < variants.length)

mutual
/-- Defensive pattern matching.  A mismatch returns `.noMatch` so later arms can
run; malformed descriptors or invalid enum tags trap explicitly. -/
def matchPattern (env : TypeEnv) : Ty → Pattern → Val → MatchResult
  | ty, p, v =>
    match p with
    | .wildcard =>
        match checkScrutinee env ty v with
        | none => .matched []
        | some r => .trapped r
    | .bind =>
        match checkScrutinee env ty v with
        | none => .matched [v]
        | some r => .trapped r
    | .boolLit b =>
        match v with
        | .bool b' => if b == b' then .matched [] else .noMatch
        | _ => .noMatch
    | .i32Lit x =>
        match v with
        | .i32 y => if x == y then .matched [] else .noMatch
        | _ => .noMatch
    | .i64Lit x =>
        match v with
        | .i64 y => if x == y then .matched [] else .noMatch
        | _ => .noMatch
    | .u32Lit x =>
        match v with
        | .u32 y => if x == y then .matched [] else .noMatch
        | _ => .noMatch
    | .u64Lit x =>
        match v with
        | .u64 y => if x == y then .matched [] else .noMatch
        | _ => .noMatch
    | .structPat id subs =>
        match v with
        | .struct vid fields =>
            if id != vid then .noMatch
            else if fields.length != subs.length then .trapped .invalidField
            else matchPatternList env fields subs
        | _ => .noMatch
    | .variantPat id tag subs =>
        match v with
        | .enum vid rtag payload =>
            if id != vid then .noMatch
            else if !(enumTagValid env id rtag) then .trapped .invalidTag
            else
              match env.enumVariants? id with
              | none => .trapped .invalidTag
              | some variants =>
                  match variants[tag]? with
                  | none => .trapped .invalidTag
                  | some payloadTys =>
                      if rtag != tag then .noMatch
                      else if payload.length != subs.length then .trapped .invalidTag
                      else matchPatternList env payload subs
        | _ => .noMatch


termination_by ty p v => sizeOf p
def matchPatternList (env : TypeEnv) : List Val → List Pattern → MatchResult
  | [], [] => .matched []
  | v :: vs, p :: ps =>
      match matchPattern env (valTy v) p v with
      | .matched bs =>
          match matchPatternList env vs ps with
          | .matched bs' => .matched (bs ++ bs')
          | .noMatch => .noMatch
          | .trapped r => .trapped r
      | .noMatch => .noMatch
      | .trapped r => .trapped r
  | _, _ => .trapped .invalidField
termination_by vs ps => sizeOf ps
end

instance : BEq MatchResult where
  beq
  | .matched a, .matched b => listValEqBool a b
  | .noMatch, .noMatch => true
  | .trapped r1, .trapped r2 => r1 == r2
  | _, _ => false

/-- Outcome of executing an arm list. -/
inductive ArmResult where
  | matched (vals : List Val) (target : Nat)
  | noMatch
  | trapped (reason : TrapReason)
  deriving Repr

def execMatchArms (env : TypeEnv) (ty : Ty) (scrutinee : Val) :
    List (Pattern × Nat) → ArmResult
  | [] => .noMatch
  | (p, target) :: rest =>
      match matchPattern env ty p scrutinee with
      | .matched vals => .matched vals target
      | .noMatch => execMatchArms env ty scrutinee rest
      | .trapped r => .trapped r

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
  | unary (op : UnOp) (ty : Ty)
  | binary (op : BinOp) (ty : Ty)
  | cmp (op : CmpOp) (ty : Ty)
  | assert
  | dup
  | pop
  | jmp (target : Nat)
  | jz (target : Nat)
  | jnz (target : Nat)
  | structNew (id : Nat)
  | structGet (id : Nat) (fieldIdx : Nat)
  | structSet (id : Nat) (fieldIdx : Nat)
  | arrayNew (elemTy : Ty) (len : Nat)
  | arrayLen (elemTy : Ty)
  | arrayGet (elemTy idxTy : Ty)
  | arraySet (elemTy idxTy : Ty)
  | enumNew (id : Nat) (tag : Nat)
  | enumTag (id : Nat)
  | enumPayload (id : Nat) (tag : Nat)
  | enumPayloadAt (id : Nat) (tag : Nat) (idx : Nat)
  | matchArms (scrutTy : Ty) (arms : List (Pattern × Nat))
  | call (f : Nat) (argTys : List Ty) (retTy : Ty)
  | ret
  deriving Repr

mutual
/-- A canonical well-formed value for a type, used by the validator's default
type-preserving call oracle.  Constructs nested structs/enums up to `fuel`;
returns `none` when the type environment lacks a needed definition. -/
def defaultValList (env : TypeEnv) : Nat → List Ty → Option (List Val)
  | _, [] => some []
  | 0, _ :: _ => none
  | fuel + 1, t :: ts =>
      match defaultVal env fuel t, defaultValList env fuel ts with
      | some v, some vs => some (v :: vs)
      | _, _ => none
termination_by fuel _ => fuel

def defaultVal (env : TypeEnv) : Nat → Ty → Option Val
  | 0, _ => none
  | fuel + 1, .bool => some (.bool false)
  | fuel + 1, .i32 => some (.i32 (BitVec.ofInt 32 0))
  | fuel + 1, .i64 => some (.i64 (BitVec.ofInt 64 0))
  | fuel + 1, .u32 => some (.u32 (BitVec.ofNat 32 0))
  | fuel + 1, .u64 => some (.u64 (BitVec.ofNat 64 0))
  | fuel + 1, .array elem => some (.arr elem [])
  | fuel + 1, .struct id =>
      match env.structFields? id with
      | some fts =>
          match defaultValList env fuel fts with
          | some fs => some (.struct id fs)
          | none => none
      | none => none
  | fuel + 1, .enum id =>
      match env.enumVariants? id with
      | some variants =>
          match variants[0]? with
          | some pts =>
              match defaultValList env fuel pts with
              | some payload => some (.enum id 0 payload)
              | none => none
          | none => none
      | none => none
termination_by fuel _ => fuel
end

structure Program where
  env : TypeEnv
  code : Array Instr
  stackTypes : Array (List Ty)
  localTys : List Ty
  retTy : Ty
  callFn : Nat → List Ty → Ty → List Val → OpResult Val

inductive State where
  | running (pc : Nat) (stack locals : List Val)
  | returned (v : Val)
  | trapped (reason : TrapReason)
  deriving Repr

instance : BEq State where
  beq
  | .running p1 s1 l1, .running p2 s2 l2 =>
      p1 == p2 && s1 == s2 && l1 == l2
  | .returned v1, .returned v2 => v1 == v2
  | .trapped r1, .trapped r2 => r1 == r2
  | _, _ => false

def NextAt (P : Program) (pc : Nat) (s : List Ty) : Prop :=
  pc + 1 < P.code.size ∧ P.stackTypes[pc + 1]? = some s

def TargetAt (P : Program) (target : Nat) (s : List Ty) : Prop :=
  target < P.code.size ∧ P.stackTypes[target]? = some s

/-- Static type rule for one instruction. -/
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
  | .unary op ty =>
      ∃ tail rty, s = ty :: tail ∧ unaryResult op ty = some rty ∧
        NextAt P pc (rty :: tail)
  | .binary op ty =>
      ∃ tail rty, s = ty :: ty :: tail ∧ binaryResult op ty = some rty ∧
        NextAt P pc (rty :: tail)
  | .cmp op ty =>
      ∃ tail rty, s = ty :: ty :: tail ∧ cmpResult op ty = some rty ∧
        NextAt P pc (rty :: tail)
  | .assert =>
      ∃ tail, s = .bool :: tail ∧ NextAt P pc tail
  | .dup =>
      ∃ ty tail, s = ty :: tail ∧ NextAt P pc (ty :: ty :: tail)
  | .pop =>
      ∃ ty tail, s = ty :: tail ∧ NextAt P pc tail
  | .jmp target => TargetAt P target s
  | .jz target =>
      ∃ tail, s = .bool :: tail ∧ TargetAt P target tail ∧ NextAt P pc tail
  | .jnz target =>
      ∃ tail, s = .bool :: tail ∧ TargetAt P target tail ∧ NextAt P pc tail
  | .structNew id =>
      ∃ tail fts, P.env.structFields? id = some fts ∧
        s = fts ++ tail ∧ NextAt P pc (.struct id :: tail)
  | .structGet id fieldIdx =>
      ∃ tail fts fieldTy offset,
        P.env.structFields? id = some fts ∧
        fts[fieldIdx]? = some fieldTy ∧
        fieldOffset? fts fieldIdx = some offset ∧
        s = .struct id :: tail ∧ NextAt P pc (fieldTy :: tail)
  | .structSet id fieldIdx =>
      ∃ tail fts fieldTy offset,
        P.env.structFields? id = some fts ∧
        fts[fieldIdx]? = some fieldTy ∧
        fieldOffset? fts fieldIdx = some offset ∧
        s = fieldTy :: .struct id :: tail ∧ NextAt P pc (.struct id :: tail)
  | .arrayNew elemTy len =>
      ∃ tail, s = List.replicate len elemTy ++ tail ∧
        NextAt P pc (.array elemTy :: tail)
  | .arrayLen elemTy =>
      ∃ tail, s = .array elemTy :: tail ∧ NextAt P pc (.u64 :: tail)
  | .arrayGet elemTy idxTy =>
      ∃ tail, s = idxTy :: .array elemTy :: tail ∧ idxTy.isInt = true ∧
        NextAt P pc (elemTy :: tail)
  | .arraySet elemTy idxTy =>
      ∃ tail, s = elemTy :: idxTy :: .array elemTy :: tail ∧ idxTy.isInt = true ∧
        NextAt P pc (.array elemTy :: tail)
  | .enumNew id tag =>
      ∃ tail variants payloadTys,
        P.env.enumVariants? id = some variants ∧
        variants[tag]? = some payloadTys ∧
        s = payloadTys ++ tail ∧ NextAt P pc (.enum id :: tail)
  | .enumTag id =>
      ∃ tail, s = .enum id :: tail ∧ NextAt P pc (.i32 :: tail)
  | .enumPayload id tag =>
      ∃ tail variants payloadTys,
        P.env.enumVariants? id = some variants ∧
        variants[tag]? = some payloadTys ∧
        s = .enum id :: tail ∧ NextAt P pc (payloadTys ++ tail)
  | .enumPayloadAt id tag idx =>
      ∃ tail variants payloadTys fieldTy,
        P.env.enumVariants? id = some variants ∧
        variants[tag]? = some payloadTys ∧
        payloadTys[idx]? = some fieldTy ∧
        s = .enum id :: tail ∧ NextAt P pc (fieldTy :: tail)
  | .matchArms scrutTy arms =>
      ∃ tail,
        s = scrutTy :: tail ∧
        PatternsExhaustive P.env scrutTy (arms.map (fun arm => arm.1)) = true ∧
        (∀ arm ∈ arms, ∃ bts,
          Pattern.bindTypes P.env scrutTy arm.1 = some bts ∧
          TargetAt P arm.2 (bts ++ tail))
  | .call _ argTys retTy =>
      ∃ tail, s = argTys ++ tail ∧ NextAt P pc (retTy :: tail)
  | .ret => s = [P.retTy]

def Program.WellTyped (P : Program) : Prop :=
  P.stackTypes.size = P.code.size + 1 ∧
  (∀ pc instr s, pc < P.code.size → P.code[pc]? = some instr →
      P.stackTypes[pc]? = some s → InstrTyped P pc instr s) ∧
  (∀ f argTys retTy args, TypedVals P.env args argTys →
      ∀ v, P.callFn f argTys retTy args = .ok v →
        valTy v = retTy ∧ Val.WellFormed P.env v)

def State.WellTyped (P : Program) : State → Prop
  | .running pc stack locals =>
      pc < P.code.size ∧
      (∃ s, P.stackTypes[pc]? = some s ∧ TypedVals P.env stack s) ∧
      TypedVals P.env locals P.localTys
  | .returned v => valTy v = P.retTy ∧ Val.WellFormed P.env v
  | .trapped _ => True

/-- Execute one instruction.  `none` means malformed untyped input (stack
underflow, invalid local index, non-boolean branch); well-typed configurations
always return `some`, possibly with an explicit `.trapped reason`. -/
def stepInstr (P : Program) (pc : Nat) (instr : Instr)
    (stack locals : List Val) : Option State :=
  match instr with
  | .nop => some (.running (pc + 1) stack locals)
  | .label _ => some (.running (pc + 1) stack locals)
  | .pushBool b => some (.running (pc + 1) (.bool b :: stack) locals)
  | .pushI32 v => some (.running (pc + 1) (.i32 v :: stack) locals)
  | .pushI64 v => some (.running (pc + 1) (.i64 v :: stack) locals)
  | .pushU32 v => some (.running (pc + 1) (.u32 v :: stack) locals)
  | .pushU64 v => some (.running (pc + 1) (.u64 v :: stack) locals)
  | .loadLocal idx _ =>
      match locals[idx]? with
      | some v => some (.running (pc + 1) (v :: stack) locals)
      | none => none
  | .storeLocal idx _ =>
      match stack with
      | [] => none
      | v :: rest =>
          match setAt locals idx v with
          | some locals' => some (.running (pc + 1) rest locals')
          | none => none
  | .unary op _ =>
      match stack with
      | [] => none
      | v :: rest =>
          match evalUnary op v with
          | some w => some (.running (pc + 1) (w :: rest) locals)
          | none => none
  | .binary op _ =>
      match stack with
      | v2 :: v1 :: rest =>
          match evalBinary op v1 v2 with
          | some w => some (.running (pc + 1) (w :: rest) locals)
          | none => none
      | _ => none
  | .cmp op _ =>
      match stack with
      | v2 :: v1 :: rest =>
          match evalCmp op v1 v2 with
          | some w => some (.running (pc + 1) (w :: rest) locals)
          | none => none
      | _ => none
  | .assert =>
      match stack with
      | .bool true :: rest => some (.running (pc + 1) rest locals)
      | .bool false :: _ => some (.trapped .assertFailed)
      | _ => none
  | .dup =>
      match stack with
      | v :: rest => some (.running (pc + 1) (v :: v :: rest) locals)
      | [] => none
  | .pop =>
      match stack with
      | _ :: rest => some (.running (pc + 1) rest locals)
      | [] => none
  | .jmp target => some (.running target stack locals)
  | .jz target =>
      match stack with
      | .bool b :: rest =>
          some (.running (if b then pc + 1 else target) rest locals)
      | _ => none
  | .jnz target =>
      match stack with
      | .bool b :: rest =>
          some (.running (if b then target else pc + 1) rest locals)
      | _ => none
  | .structNew id =>
      match P.env.structFields? id with
      | none => some (.trapped .invalidField)
      | some fts =>
          match popN fts.length stack with
          | some (fields, rest) =>
              match evalStructNew P.env id fields with
              | .ok w => some (.running (pc + 1) (w :: rest) locals)
              | .trap r => some (.trapped r)
          | none => none
  | .structGet id fieldIdx =>
      match stack with
      | v :: rest =>
          match evalStructGet P.env id fieldIdx v with
          | .ok w => some (.running (pc + 1) (w :: rest) locals)
          | .trap r => some (.trapped r)
      | [] => none
  | .structSet id fieldIdx =>
      match stack with
      | newVal :: sval :: rest =>
          match evalStructSet P.env id fieldIdx newVal sval with
          | .ok w => some (.running (pc + 1) (w :: rest) locals)
          | .trap r => some (.trapped r)
      | _ => none
  | .arrayNew elemTy len =>
      match popN len stack with
      | some (elems, rest) =>
          match evalArrayNew P.env elemTy elems with
          | .ok w => some (.running (pc + 1) (w :: rest) locals)
          | .trap r => some (.trapped r)
      | none => none
  | .arrayLen elemTy =>
      match stack with
      | v :: rest =>
          match evalArrayLen elemTy v with
          | .ok w => some (.running (pc + 1) (w :: rest) locals)
          | .trap r => some (.trapped r)
      | [] => none
  | .arrayGet elemTy _idxTy =>
      match stack with
      | idx :: arr :: rest =>
          match arr with
          | .arr te elems =>
              if te = elemTy then
                match evalArrayGet elemTy elems idx with
                | .ok w => some (.running (pc + 1) (w :: rest) locals)
                | .trap r => some (.trapped r)
              else some (.trapped .invalidOperation)
          | _ => some (.trapped .invalidOperation)
      | _ => none
  | .arraySet elemTy _idxTy =>
      match stack with
      | val :: idx :: arr :: rest =>
          match arr with
          | .arr te elems =>
              if te = elemTy then
                match evalArraySet P.env elemTy elems idx val with
                | .ok w => some (.running (pc + 1) (w :: rest) locals)
                | .trap r => some (.trapped r)
              else some (.trapped .invalidOperation)
          | _ => some (.trapped .invalidOperation)
      | _ => none
  | .enumNew id tag =>
      match P.env.enumVariants? id with
      | none => some (.trapped .invalidTag)
      | some variants =>
          match variants[tag]? with
          | none => some (.trapped .invalidTag)
          | some payloadTys =>
              match popN payloadTys.length stack with
              | some (payload, rest) =>
                  match evalEnumNew P.env id tag payload with
                  | .ok w => some (.running (pc + 1) (w :: rest) locals)
                  | .trap r => some (.trapped r)
              | none => none
  | .enumTag id =>
      match stack with
      | v :: rest =>
          match evalEnumTag P.env id v with
          | .ok w => some (.running (pc + 1) (w :: rest) locals)
          | .trap r => some (.trapped r)
      | [] => none
  | .enumPayload id tag =>
      match stack with
      | v :: rest =>
          match evalEnumPayload P.env id tag v with
          | .ok payload => some (.running (pc + 1) (payload ++ rest) locals)
          | .trap r => some (.trapped r)
      | [] => none
  | .enumPayloadAt id tag idx =>
      match stack with
      | v :: rest =>
          match evalEnumPayloadAt P.env id tag idx v with
          | .ok w => some (.running (pc + 1) (w :: rest) locals)
          | .trap r => some (.trapped r)
      | [] => none
  | .matchArms scrutTy arms =>
      match stack with
      | scrutinee :: rest =>
          match execMatchArms P.env scrutTy scrutinee arms with
          | .matched vals target =>
              some (.running target (vals ++ rest) locals)
          | .noMatch => some (.trapped .noMatch)
          | .trapped r => some (.trapped r)
      | [] => none
  | .call f argTys retTy =>
      match popN argTys.length stack with
      | some (args, rest) =>
          match P.callFn f argTys retTy args with
          | .ok v => some (.running (pc + 1) (v :: rest) locals)
          | .trap r => some (.trapped r)
      | none => none
  | .ret =>
      match stack with
      | [v] => some (.returned v)
      | _ => none

def Program.step (P : Program) : State → Option State
  | .running pc stack locals =>
      match P.code[pc]? with
      | some instr => stepInstr P pc instr stack locals
      | none => none
  | .returned _ => none
  | .trapped _ => none

def runSteps (P : Program) : Nat → State → State
  | 0, s => s
  | n + 1, s =>
      match P.step s with
      | some s' => runSteps P n s'
      | none => s

/-! ## Concrete executable examples (`#guard`) -/

def sampleEnv : TypeEnv :=
  { structs := [(0, [.i32, .i64])],
    enums := [(1, [[], [.i32], [.i64, .i32]])] }

#guard fieldOffsets [.i32, .i64] == [0, 4]
#guard fieldOffset? [.i32, .i64] 1 == some 4
#guard fieldOffset? [.i32, .i64] 2 == none
#guard fieldOffset? [.bool, .i32, .i64] 2 == some 5

def sampleStruct : Val :=
  .struct 0 [.i32 (BitVec.ofInt 32 7), .i64 (BitVec.ofInt 64 9)]

#guard valTy sampleStruct == .struct 0
#guard wellFormedBool sampleEnv sampleStruct == true
#guard evalStructGet sampleEnv 0 1 sampleStruct ==
  .ok (.i64 (BitVec.ofInt 64 9))
#guard evalStructGet sampleEnv 0 2 sampleStruct == .trap .invalidField
#guard evalStructGet sampleEnv 0 0 (.i32 (BitVec.ofInt 32 1)) ==
  .trap .invalidField
#guard evalStructNew sampleEnv 0 [.i32 (BitVec.ofInt 32 1),
    .i64 (BitVec.ofInt 64 2)] ==
  .ok (.struct 0 [.i32 (BitVec.ofInt 32 1), .i64 (BitVec.ofInt 64 2)])

def sampleArr : Val :=
  .arr .i32 [.i32 (BitVec.ofInt 32 4), .i32 (BitVec.ofInt 32 5)]

#guard evalArrayLen .i32 sampleArr == .ok (.u64 (BitVec.ofNat 64 2))
#guard evalArrayGet .i32 [.i32 (BitVec.ofInt 32 4), .i32 (BitVec.ofInt 32 5)]
    (.u64 (BitVec.ofNat 64 1)) == .ok (.i32 (BitVec.ofInt 32 5))
#guard evalArrayGet .i32 [.i32 (BitVec.ofInt 32 4)]
    (.u64 (BitVec.ofNat 64 1)) == .trap .bounds
#guard evalArrayGet .i32 [.i32 (BitVec.ofInt 32 4)]
    (.i64 (BitVec.ofInt 64 (-1))) == .trap .bounds
#guard evalArrayNew sampleEnv .u32 [.u32 (BitVec.ofNat 32 1)] ==
  .ok (.arr .u32 [.u32 (BitVec.ofNat 32 1)])
#guard evalArraySet sampleEnv .i32 [.i32 (BitVec.ofInt 32 4),
    .i32 (BitVec.ofInt 32 5)] (.u64 (BitVec.ofNat 64 0))
    (.i32 (BitVec.ofInt 32 9)) ==
  .ok (.arr .i32 [.i32 (BitVec.ofInt 32 9), .i32 (BitVec.ofInt 32 5)])
#guard evalArraySet sampleEnv .i32 [.i32 (BitVec.ofInt 32 4)]
    (.u64 (BitVec.ofNat 64 1)) (.i32 (BitVec.ofInt 32 9)) == .trap .bounds

def someEnum : Val := .enum 1 0 []
def someI32 : Val := .enum 1 1 [.i32 (BitVec.ofInt 32 42)]

#guard evalEnumNew sampleEnv 1 1 [.i32 (BitVec.ofInt 32 42)] == .ok someI32
#guard evalEnumNew sampleEnv 1 9 [] == .trap .invalidTag
#guard evalEnumTag sampleEnv 1 someI32 == .ok (.i32 (BitVec.ofNat 32 1))
#guard evalEnumTag sampleEnv 1 (.enum 1 9 []) == .trap .invalidTag
#guard evalEnumPayload sampleEnv 1 1 someI32 == .ok [.i32 (BitVec.ofInt 32 42)]
#guard evalEnumPayload sampleEnv 1 0 someI32 == .trap .invalidTag
#guard evalEnumPayloadAt sampleEnv 1 1 0 someI32 == .ok (.i32 (BitVec.ofInt 32 42))
#guard evalEnumPayloadAt sampleEnv 1 1 1 someI32 == .trap .invalidTag
#guard evalEnumPayloadAt sampleEnv 1 0 0 someI32 == .trap .invalidTag

#guard evalCmp .eq (.i32 (BitVec.ofInt 32 3)) (.i32 (BitVec.ofInt 32 3)) ==
  some (.bool true)
#guard evalCmp .lt (.i32 (BitVec.ofInt 32 (-1))) (.i32 (BitVec.ofInt 32 0)) ==
  some (.bool true)
#guard evalBinary .add (.i32 (BitVec.ofInt 32 2)) (.i32 (BitVec.ofInt 32 3)) ==
  some (.i32 (BitVec.ofInt 32 5))
#guard evalUnary .neg (.i64 (BitVec.ofInt 64 7)) ==
  some (.i64 (BitVec.ofInt 64 (-7)))

#guard matchPattern sampleEnv (.enum 1) (.variantPat 1 1 [.bind]) someI32 ==
  .matched [.i32 (BitVec.ofInt 32 42)]
#guard matchPattern sampleEnv (.enum 1) (.variantPat 1 0 []) someI32 ==
  .noMatch
#guard matchPattern sampleEnv (.enum 1) (.variantPat 1 1 [.wildcard]) someI32 ==
  .matched []
#guard matchPattern sampleEnv (.enum 1) (.variantPat 1 1 []) someI32 ==
  .trapped .invalidTag

#guard PatternsExhaustive sampleEnv (.enum 1)
  [.variantPat 1 0 [], .variantPat 1 1 [.bind],
   .variantPat 1 2 [.bind, .bind]] == true
#guard PatternsExhaustive sampleEnv (.enum 1)
  [.variantPat 1 0 [], .variantPat 1 1 [.bind]] == false
#guard PatternsExhaustive sampleEnv (.bool) [.boolLit true, .boolLit false] == true
#guard PatternsExhaustive sampleEnv (.bool) [.boolLit true] == false
#guard PatternsExhaustive sampleEnv (.struct 0) [.structPat 0 [.bind, .wildcard]] == true
#guard matchPattern sampleEnv (.struct 0)
    (.structPat 0 [.i32Lit (BitVec.ofInt 32 7), .bind])
    sampleStruct == .matched [.i64 (BitVec.ofInt 64 9)]

def structProgram : Program :=
  { env := sampleEnv,
    code := #[.pushI64 (BitVec.ofInt 64 9),
              .pushI32 (BitVec.ofInt 32 7),
              .structNew 0,
              .structGet 0 1,
              .ret],
    stackTypes := #[[], [.i64], [.i32, .i64], [.struct 0], [.i64], [.i64]],
    localTys := [],
    retTy := .i64,
    callFn := fun _ _ _ _ => .trap .invalidOperation }

#guard runSteps structProgram 5 (.running 0 [] []) ==
  .returned (.i64 (BitVec.ofInt 64 9))

end Lore.SemanticsAgg
