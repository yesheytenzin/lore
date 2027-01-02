/-!
# Extended Lore IR stack-machine semantics

This module extends the scalar stack-machine model in `Semantics.lean` with the
value/type features needed for the next verified slice:

* strings as descriptor values (a byte payload with derived length), with
  `str_len` and bounds-checked `str_get` (out-of-bounds index produces an
  explicit `.trapped .bounds` state, never a silent default);
* checked and unchecked integer casts between `i32`/`i64`/`u32`/`u64`:
  checked casts trap with `.castOverflow` when the source integer is outside
  the destination range; unchecked casts wrap modulo the destination width;
* `f64` values as 64-bit patterns.  Comparisons, zero/NaN/Inf classification
  and negation are bit-exact functions of the pattern.  Arithmetic (`+`, `-`,
  `*`, `/`) is delegated to Lean's `Float` (IEEE binary64 round-to-nearest,
  with the standard NaN/Inf rules); only its type and totality are proved here,
  not an IEEE bit-level correctness theorem;
* homogeneous arrays (`array Ty`) with `arrayNew`/`arrayLen`/`arrayGet`/
  `arraySet`; negative or out-of-range indices trap with `.bounds`, and the
  element-type invariant of arrays is part of well-formedness.

All malformed untyped stack operations still return `none`; every well-typed
operation is total and returns either a running state or an explicit trap.
Safety proofs are in `SafetyExtended.lean`.
-/

namespace Lore.SemanticsExt

/-- Extended source-level stack-machine types. -/
inductive Ty where
  | bool
  | i32
  | i64
  | u32
  | u64
  | f64
  | str
  | array (elem : Ty)
  deriving DecidableEq, Repr, Inhabited

/-- Integer type classifiers used by casts and array/string indices. -/
def Ty.isInt : Ty → Bool
  | .i32 | .i64 | .u32 | .u64 => true
  | _ => false

def Ty.intWidth : Ty → Nat
  | .i32 | .u32 => 32
  | .i64 | .u64 => 64
  | _ => 0

def Ty.isSignedInt : Ty → Bool
  | .i32 | .i64 => true
  | _ => false

/-- Static result type of an integer cast between `fromTy` and `toTy`. -/
def castResult (fromTy toTy : Ty) : Option Ty :=
  if fromTy.isInt && toTy.isInt then some toTy else none

/-- A string descriptor: length is derived from the byte payload. -/
structure StrDesc where
  data : List UInt8
  deriving DecidableEq, Repr

def StrDesc.len (s : StrDesc) : Nat := s.data.length

def StrDesc.get? (s : StrDesc) (i : Nat) : Option UInt8 := s.data[i]?

/-- Runtime values.  `arr elemTy elems` is well-formed only when every element
has type `elemTy` and is itself well-formed. -/
inductive Val where
  | bool (b : Bool)
  | i32 (v : BitVec 32)
  | i64 (v : BitVec 64)
  | u32 (v : BitVec 32)
  | u64 (v : BitVec 64)
  | f64 (bits : BitVec 64)
  | str (s : StrDesc)
  | arr (elemTy : Ty) (elems : List Val)

/-- The type of a runtime value. -/
def valTy : Val → Ty
  | .bool _ => .bool
  | .i32 _ => .i32
  | .i64 _ => .i64
  | .u32 _ => .u32
  | .u64 _ => .u64
  | .f64 _ => .f64
  | .str _ => .str
  | .arr ty _ => .array ty

mutual
/-- Well-formed runtime values: scalars are always well-formed; an array value
carries a proof that all its elements have the declared element type. -/
inductive Val.WellFormed : Val → Prop
  | bool (b : Bool) : Val.WellFormed (.bool b)
  | i32 (v : BitVec 32) : Val.WellFormed (.i32 v)
  | i64 (v : BitVec 64) : Val.WellFormed (.i64 v)
  | u32 (v : BitVec 32) : Val.WellFormed (.u32 v)
  | u64 (v : BitVec 64) : Val.WellFormed (.u64 v)
  | f64 (bits : BitVec 64) : Val.WellFormed (.f64 bits)
  | str (s : StrDesc) : Val.WellFormed (.str s)
  | arr {ty : Ty} {elems : List Val} :
      ElemsWellFormed ty elems → Val.WellFormed (.arr ty elems)

/-- Every element in the list has value type `ty` and is well-formed. -/
inductive ElemsWellFormed : Ty → List Val → Prop
  | nil (ty : Ty) : ElemsWellFormed ty []
  | cons {ty v vs} : valTy v = ty → Val.WellFormed v →
      ElemsWellFormed ty vs → ElemsWellFormed ty (v :: vs)
end

/-- The type of the top of a value stack, if any. -/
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
  | .neg, .f64 => some .f64
  | .not, .bool => some .bool
  | .bitnot, .i32 => some .i32
  | .bitnot, .i64 => some .i64
  | .bitnot, .u32 => some .u32
  | .bitnot, .u64 => some .u64
  | _, _ => none

/-- Floating-point binary operations implemented by the model. -/
def isF64BinOp : BinOp → Bool
  | .add | .sub | .mul | .div => true
  | _ => false

/-- Static result type of a binary arithmetic/bitwise operation. -/
def binaryResult : BinOp → Ty → Option Ty
  | _, .i32 => some .i32
  | _, .i64 => some .i64
  | _, .u32 => some .u32
  | _, .u64 => some .u64
  | op, .f64 => if isF64BinOp op then some .f64 else none
  | _, .bool => none
  | _, _ => none

/-- Static result type of a comparison; comparisons always produce `bool`.
Arrays are not directly comparable with `cmp`; their elements must be read. -/
def cmpResult : CmpOp → Ty → Option Ty
  | .eq, .bool => some .bool
  | .eq, .i32 => some .bool
  | .eq, .i64 => some .bool
  | .eq, .u32 => some .bool
  | .eq, .u64 => some .bool
  | .eq, .f64 => some .bool
  | .eq, .str => some .bool
  | .ne, .bool => some .bool
  | .ne, .i32 => some .bool
  | .ne, .i64 => some .bool
  | .ne, .u32 => some .bool
  | .ne, .u64 => some .bool
  | .ne, .f64 => some .bool
  | .ne, .str => some .bool
  | .lt, .i32 => some .bool
  | .lt, .i64 => some .bool
  | .lt, .u32 => some .bool
  | .lt, .u64 => some .bool
  | .lt, .f64 => some .bool
  | .lt, .str => some .bool
  | .le, .i32 => some .bool
  | .le, .i64 => some .bool
  | .le, .u32 => some .bool
  | .le, .u64 => some .bool
  | .le, .f64 => some .bool
  | .le, .str => some .bool
  | .gt, .i32 => some .bool
  | .gt, .i64 => some .bool
  | .gt, .u32 => some .bool
  | .gt, .u64 => some .bool
  | .gt, .f64 => some .bool
  | .gt, .str => some .bool
  | .ge, .i32 => some .bool
  | .ge, .i64 => some .bool
  | .ge, .u32 => some .bool
  | .ge, .u64 => some .bool
  | .ge, .f64 => some .bool
  | .ge, .str => some .bool
  | _, _ => none

/-! ## Bit-vector integer operations -/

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

/-! ## Floating-point `f64` model

Arithmetic is modelled by IEEE-754 binary64 operations on `Float`.  The
operations `Float.toUInt64`/`UInt64.toFloat` and Float arithmetic are Lean
runtime primitives; the safety proof only uses that they are total and return
a value of type `f64`.  Comparisons and classification are bit-exact functions
on the 64-bit pattern and are executable by kernel reduction.
-/

def f64SignMask : BitVec 64 := BitVec.ofNat 64 (2 ^ 63)
def f64ExpMask : BitVec 64 := BitVec.ofNat 64 (2047 * 2 ^ 52)
def f64FracMask : BitVec 64 := BitVec.ofNat 64 (2 ^ 52 - 1)

def bitsToFloat (bits : BitVec 64) : Float :=
  (UInt64.ofNat bits.toNat).toFloat

def floatToBits (f : Float) : BitVec 64 :=
  BitVec.ofNat 64 f.toUInt64.toNat

/-- `f64` sign bit (1 means negative). -/
def f64Sign (a : BitVec 64) : Bool :=
  decide (a.toNat ≥ 2 ^ 63)

/-- Unsigned 11-bit exponent field. -/
def f64Exponent (a : BitVec 64) : Nat :=
  (a.toNat / 2 ^ 52) % 2048

/-- 52-bit fraction field. -/
def f64Fraction (a : BitVec 64) : Nat :=
  a.toNat % 2 ^ 52

/-- IEEE-754 NaN: exponent all ones and non-zero fraction. -/
def f64IsNaN (a : BitVec 64) : Bool :=
  f64Exponent a == 2047 && f64Fraction a != 0

/-- IEEE-754 infinity: exponent all ones and zero fraction. -/
def f64IsInf (a : BitVec 64) : Bool :=
  f64Exponent a == 2047 && f64Fraction a == 0

/-- Zero, ignoring sign (both `+0.0` and `-0.0`). -/
def f64IsZero (a : BitVec 64) : Bool :=
  f64Exponent a == 0 && f64Fraction a == 0

/-- IEEE equality on bit patterns: NaN compares unequal to everything and
`-0.0` equals `+0.0`. -/
def f64EqBits (a b : BitVec 64) : Bool :=
  if f64IsNaN a || f64IsNaN b then false
  else if f64IsZero a && f64IsZero b then true
  else a.toNat == b.toNat

/-- IEEE strict less-than on bit patterns, without NaN (returns false when
either operand is NaN). -/
def f64LtBits (a b : BitVec 64) : Bool :=
  if f64IsNaN a || f64IsNaN b then false
  else if f64IsZero a && f64IsZero b then false
  else
    let an := f64Sign a
    let bn := f64Sign b
    if an && !bn then true
    else if !an && bn then false
    else if !an then decide (a.toNat < b.toNat)
    else decide (b.toNat < a.toNat)

def f64LeBits (a b : BitVec 64) : Bool :=
  f64LtBits a b || f64EqBits a b

/-- IEEE-754 comparison (`lt`, `le`, `gt`, `ge`, `eq`, `ne`) with NaN
propagation: all ordered comparisons with NaN are false, `ne` is true. -/
def evalF64Cmp (op : CmpOp) (a b : BitVec 64) : Bool :=
  match op with
  | .eq => f64EqBits a b
  | .ne => !(f64EqBits a b)
  | .lt => f64LtBits a b
  | .le => f64LeBits a b
  | .gt => f64LtBits b a
  | .ge => f64LeBits b a

/-- IEEE-754 negation flips the sign bit, including on NaN and zero. -/
def f64NegBits (a : BitVec 64) : BitVec 64 := a ^^^ f64SignMask

/-- IEEE-754 binary64 arithmetic (delegated to Lean's `Float`). -/
def f64AddBits (a b : BitVec 64) : BitVec 64 :=
  floatToBits (bitsToFloat a + bitsToFloat b)

def f64SubBits (a b : BitVec 64) : BitVec 64 :=
  floatToBits (bitsToFloat a - bitsToFloat b)

def f64MulBits (a b : BitVec 64) : BitVec 64 :=
  floatToBits (bitsToFloat a * bitsToFloat b)

def f64DivBits (a b : BitVec 64) : BitVec 64 :=
  floatToBits (bitsToFloat a / bitsToFloat b)

def f64Binary? (op : BinOp) (a b : BitVec 64) : Option (BitVec 64) :=
  match op with
  | .add => some (f64AddBits a b)
  | .sub => some (f64SubBits a b)
  | .mul => some (f64MulBits a b)
  | .div => some (f64DivBits a b)
  | _ => none

/-! ## String byte comparison -/

/-- Unsigned lexicographic comparison of byte lists. -/
def bytesLt : List UInt8 → List UInt8 → Bool
  | [], [] => false
  | [], _ :: _ => true
  | _ :: _, [] => false
  | x :: xs, y :: ys =>
      if x < y then true else if y < x then false else bytesLt xs ys

/-! ## Runtime operations -/

/-- Integer interpretation of scalar values, respecting signedness. -/
def valAsInt : Val → Option Int
  | .i32 v => some v.toInt
  | .i64 v => some v.toInt
  | .u32 v => some (Int.ofNat v.toNat)
  | .u64 v => some (Int.ofNat v.toNat)
  | _ => none

/-- Runtime unary operation. -/
def evalUnary : UnOp → Val → Option Val
  | .neg, .i32 a => some (.i32 (-a))
  | .neg, .i64 a => some (.i64 (-a))
  | .neg, .f64 a => some (.f64 (f64NegBits a))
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
  | .f64 a, .f64 b =>
      match f64Binary? op a b with
      | some r => some (.f64 r)
      | none => none
  | _, _ => none

/-- Runtime equality on two values of the same type. -/
def valEq? : Val → Val → Option Bool
  | .bool a, .bool b => some (a == b)
  | .i32 a, .i32 b => some (a == b)
  | .i64 a, .i64 b => some (a == b)
  | .u32 a, .u32 b => some (a == b)
  | .u64 a, .u64 b => some (a == b)
  | .f64 a, .f64 b => some (f64EqBits a b)
  | .str a, .str b => some (a.data == b.data)
  | _, _ => none

/-- Runtime strict ordering on two values of the same comparable type. -/
def valLt? : Val → Val → Option Bool
  | .i32 a, .i32 b => some (decide (a.toInt < b.toInt))
  | .i64 a, .i64 b => some (decide (a.toInt < b.toInt))
  | .u32 a, .u32 b => some (decide (a.toNat < b.toNat))
  | .u64 a, .u64 b => some (decide (a.toNat < b.toNat))
  | .f64 a, .f64 b => some (f64LtBits a b)
  | .str a, .str b => some (bytesLt a.data b.data)
  | _, _ => none

/-- String comparison using unsigned lexicographic byte order. -/
def evalStrCmp (op : CmpOp) (a b : StrDesc) : Bool :=
  match op with
  | .eq => a.data == b.data
  | .ne => !(a.data == b.data)
  | .lt => bytesLt a.data b.data
  | .le => bytesLt a.data b.data || a.data == b.data
  | .gt => bytesLt b.data a.data
  | .ge => bytesLt b.data a.data || a.data == b.data

/-- Runtime comparison operation.  `f64` uses IEEE NaN-aware comparisons and
strings use unsigned lexicographic byte comparisons. -/
def evalCmp (op : CmpOp) (a b : Val) : Option Val :=
  match a, b with
  | .f64 x, .f64 y => some (.bool (evalF64Cmp op x y))
  | .str x, .str y => some (.bool (evalStrCmp op x y))
  | _, _ =>
      match op with
      | .eq => (valEq? a b).map Val.bool
      | .ne => (valEq? a b).map (fun x => Val.bool (!x))
      | .lt => (valLt? a b).map Val.bool
      | .le => (valLt? b a).map (fun x => Val.bool (!x))
      | .gt => (valLt? b a).map Val.bool
      | .ge => (valLt? a b).map (fun x => Val.bool (!x))

/-! ## Explicit traps and cast semantics -/

inductive TrapReason where
  | bounds
  | castOverflow
  | invalidOperation
  | invalidCast
  deriving DecidableEq, Repr

/-- Result of a potentially trapping operation. -/
inductive OpResult (α : Type) where
  | ok (x : α)
  | trap (reason : TrapReason)

mutual
/-- Executable Boolean equality on values (used by concrete `#guard` tests). -/
def valEqBool : Val → Val → Bool
  | .bool a, .bool b => a == b
  | .i32 a, .i32 b => a == b
  | .i64 a, .i64 b => a == b
  | .u32 a, .u32 b => a == b
  | .u64 a, .u64 b => a == b
  | .f64 a, .f64 b => a == b
  | .str a, .str b => a == b
  | .arr t1 xs, .arr t2 ys => t1 == t2 && listValEqBool xs ys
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

/-- `2^n` as an integer. -/
def pow2Int (n : Nat) : Int := Int.ofNat (2 ^ n)

/-- Does source integer `n` fit in destination type `ty`? -/
def intInRange (ty : Ty) (n : Int) : Bool :=
  let w := ty.intWidth
  if ty.isSignedInt then
    let half := pow2Int (w - 1)
    decide (-half ≤ n && n ≤ half - 1)
  else
    let lim := pow2Int w
    decide (0 ≤ n && n < lim)

/-- Encode integer `n` into the two's-complement representation of `ty`. -/
def encodeInt : Ty → Int → Option Val
  | .i32, n => some (.i32 (BitVec.ofInt 32 n))
  | .i64, n => some (.i64 (BitVec.ofInt 64 n))
  | .u32, n => some (.u32 (BitVec.ofInt 32 n))
  | .u64, n => some (.u64 (BitVec.ofInt 64 n))
  | _, _ => none

/-- Checked/unchecked integer cast.  A checked cast traps if the source
integer value is outside the destination range; an unchecked cast wraps modulo
the destination width.  Non-integer source/destination is an invalid cast trap
(which is statically excluded for well-typed programs). -/
def evalCast (fromTy toTy : Ty) (checked : Bool) (v : Val) : OpResult Val :=
  if !(fromTy.isInt && toTy.isInt) then .trap .invalidCast
  else
    match valAsInt v with
    | none => .trap .invalidCast
    | some n =>
        if checked && !intInRange toTy n then .trap .castOverflow
        else
          match encodeInt toTy n with
          | some w => .ok w
          | none => .trap .invalidCast

/-- Narrow frontend integer cast targets (`i8`/`i16`/`u8`/`u16`).  Real IR
stores narrow values in an `i32` (signed narrow) or `u32` (unsigned narrow)
slot after sign/zero extension; the target kind is carried separately in the
`cast` instruction. -/
inductive NarrowKind where
  | i8
  | i16
  | u8
  | u16
  deriving DecidableEq, Repr, Inhabited

/-- IR storage slot type for a narrow integer target. -/
def NarrowKind.storageTy : NarrowKind → Ty
  | .i8 | .i16 => .i32
  | .u8 | .u16 => .u32

def NarrowKind.isSigned : NarrowKind → Bool
  | .i8 | .i16 => true
  | .u8 | .u16 => false

def NarrowKind.bitWidth : NarrowKind → Nat
  | .i8 | .u8 => 8
  | .i16 | .u16 => 16

/-- Does source integer `n` fit in the narrow destination kind? -/
def NarrowKind.inRange (nk : NarrowKind) (n : Int) : Bool :=
  match nk with
  | .i8 => decide (-128 ≤ n ∧ n ≤ 127)
  | .i16 => decide (-32768 ≤ n ∧ n ≤ 32767)
  | .u8 => decide (0 ≤ n ∧ n ≤ 255)
  | .u16 => decide (0 ≤ n ∧ n ≤ 65535)

/-- Two's-complement wrapping to a narrow width, then sign/zero extension to
the storage slot value. -/
def NarrowKind.wrap (nk : NarrowKind) (n : Int) : Int :=
  match nk with
  | .i8 => (BitVec.ofInt 8 n).toInt
  | .i16 => (BitVec.ofInt 16 n).toInt
  | .u8 => Int.ofNat (BitVec.ofInt 8 n).toNat
  | .u16 => Int.ofNat (BitVec.ofInt 16 n).toNat

/-- Static result type of a narrow cast. -/
def narrowCastResult (fromTy toTy : Ty) (nk : NarrowKind) : Option Ty :=
  if fromTy.isInt && nk.storageTy == toTy then some toTy else none

/-- Checked/unchecked narrow integer cast.  A checked cast traps if the source
integer value is outside the narrow target range; an unchecked cast wraps to
the narrow width and sign/zero extends into the storage slot. -/
def evalNarrowCast (fromTy toTy : Ty) (nk : NarrowKind) (checked : Bool)
    (v : Val) : OpResult Val :=
  if !(fromTy.isInt && nk.storageTy == toTy) then .trap .invalidCast
  else
    match valAsInt v with
    | none => .trap .invalidCast
    | some n =>
        if checked && !nk.inRange n then .trap .castOverflow
        else
          match encodeInt toTy (nk.wrap n) with
          | some w => .ok w
          | none => .trap .invalidCast

/-- Bounds-checked string byte access. -/
def strGetAt (s : StrDesc) (n : Int) : OpResult Val :=
  if n < 0 then .trap .bounds
  else if n.toNat < s.len then
    match s.get? n.toNat with
    | some byte => .ok (.u32 (BitVec.ofNat 32 byte.toNat))
    | none => .trap .bounds
  else .trap .bounds

/-- `str_len`: descriptor length as `u32` (matching the real IR result type). -/
def evalStrLen : Val → OpResult Val
  | .str s => .ok (.u32 (BitVec.ofNat 32 s.len))
  | _ => .trap .invalidOperation

/-- `str_get`: index must be a non-negative integer within the descriptor. -/
def evalStrGet (str idx : Val) : OpResult Val :=
  match str with
  | .str s =>
      match valAsInt idx with
      | some n => strGetAt s n
      | none => .trap .invalidOperation
  | _ => .trap .invalidOperation

/-- Bounds-checked array element access. -/
def arrayGetAt (elems : List Val) (n : Int) : OpResult Val :=
  if n < 0 then .trap .bounds
  else if n.toNat < elems.length then
    match elems[n.toNat]? with
    | some v => .ok v
    | none => .trap .bounds
  else .trap .bounds

def evalArrayGet (elems : List Val) (idx : Val) : OpResult Val :=
  match valAsInt idx with
  | some n => arrayGetAt elems n
  | none => .trap .invalidOperation

/-- Replace the `i`-th entry of a list, failing if the index is out of bounds. -/
def setAt : List α → Nat → α → Option (List α)
  | [], _, _ => none
  | _ :: xs, 0, v => some (v :: xs)
  | x :: xs, i + 1, v =>
      match setAt xs i v with
      | some xs' => some (x :: xs')
      | none => none

/-- `array_set`: functional update, trapping on out-of-range indices. -/
def evalArraySet (elemTy : Ty) (elems : List Val) (idx val : Val) : OpResult Val :=
  match valAsInt idx with
  | none => .trap .invalidOperation
  | some n =>
      if n < 0 then .trap .bounds
      else if n.toNat < elems.length then
        match setAt elems n.toNat val with
        | some elems' => .ok (.arr elemTy elems')
        | none => .trap .bounds
      else .trap .bounds

/-- Pop `n` values from the top of a stack, returning them in top-first order. -/
def popN : Nat → List Val → Option (List Val × List Val)
  | 0, l => some ([], l)
  | _ + 1, [] => none
  | n + 1, x :: xs =>
      match popN n xs with
      | some (ys, rest) => some (x :: ys, rest)
      | none => none

/-! ## Instructions, typing rules, and states -/

/-- Extended instruction set.  Stack order is head = top of stack. -/
inductive Instr where
  | nop
  | label (id : Nat)
  | pushBool (b : Bool)
  | pushI32 (v : BitVec 32)
  | pushI64 (v : BitVec 64)
  | pushU32 (v : BitVec 32)
  | pushU64 (v : BitVec 64)
  | pushF64 (bits : BitVec 64)
  | pushStr (s : StrDesc)
  | loadLocal (idx : Nat) (ty : Ty)
  | storeLocal (idx : Nat) (ty : Ty)
  | loadGlobal (idx : Nat) (ty : Ty)
  | storeGlobal (idx : Nat) (ty : Ty)
  | unary (op : UnOp) (ty : Ty)
  | binary (op : BinOp) (ty : Ty)
  | cmp (op : CmpOp) (ty : Ty)
  | strLen
  | strGet (idxTy : Ty)
  | cast (fromTy toTy : Ty) (checked : Bool)
  | narrowCast (fromTy toTy : Ty) (nk : NarrowKind) (checked : Bool)
  | arrayNew (elemTy : Ty) (len : Nat)
  | arrayLen (elemTy : Ty)
  | arrayGet (elemTy idxTy : Ty)
  | arraySet (elemTy idxTy : Ty)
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

/-- Machine state with explicit trap reason. -/
inductive State where
  | running (pc : Nat) (stack locals globals : List Val)
  | returned (v : Val)
  | trapped (reason : TrapReason)

/-- A value stack has a type stack pointwise and all values are well formed. -/
inductive TypedVals : List Val → List Ty → Prop where
  | nil : TypedVals [] []
  | cons {v vs t ts} : valTy v = t → Val.WellFormed v →
      TypedVals vs ts → TypedVals (v :: vs) (t :: ts)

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
  | .pushF64 _ => NextAt P pc (.f64 :: s)
  | .pushStr _ => NextAt P pc (.str :: s)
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
  | .strLen =>
      ∃ tail, s = .str :: tail ∧ NextAt P pc (.u32 :: tail)
  | .strGet idxTy =>
      ∃ tail, s = idxTy :: .str :: tail ∧ idxTy.isInt = true ∧
        NextAt P pc (.u32 :: tail)
  | .cast fromTy toTy _ =>
      ∃ tail, s = fromTy :: tail ∧ castResult fromTy toTy = some toTy ∧
        NextAt P pc (toTy :: tail)
  | .narrowCast fromTy toTy nk _ =>
      ∃ tail, s = fromTy :: tail ∧ narrowCastResult fromTy toTy nk = some toTy ∧
        NextAt P pc (toTy :: tail)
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
every in-bounds instruction is typed by it, and call oracles return values of
the declared type and are well-formed. -/
def Program.WellTyped (P : Program) : Prop :=
  P.stackTypes.size = P.code.size + 1 ∧
  (∀ pc instr s, pc < P.code.size → P.code[pc]? = some instr →
      P.stackTypes[pc]? = some s → InstrTyped P pc instr s) ∧
  (∀ f argTys retTy args, TypedVals args argTys →
      valTy (P.callFn f argTys retTy args) = retTy ∧
      Val.WellFormed (P.callFn f argTys retTy args)) ∧
  (∀ f argTys retTy args, TypedVals args argTys →
      valTy (P.builtinFn f argTys retTy args) = retTy ∧
      Val.WellFormed (P.builtinFn f argTys retTy args))

/-- State well-typedness relative to a program certificate. -/
def State.WellTyped (P : Program) : State → Prop
  | .running pc stack locals globals =>
      pc < P.code.size ∧
      (∃ s, P.stackTypes[pc]? = some s ∧ TypedVals stack s) ∧
      TypedVals locals P.localTys ∧
      TypedVals globals P.globalTys
  | .returned v => valTy v = P.retTy ∧ Val.WellFormed v
  | .trapped _ => True

/-- Execute one instruction.  Well-typed inputs always return `some`, possibly
an explicit `.trapped reason`.  `none` is reserved for malformed untyped input
(stack underflow, wrong runtime constructor, out-of-bounds local/global). -/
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
  | .pushF64 bits => some (.running (pc + 1) (.f64 bits :: stack) locals globals)
  | .pushStr s => some (.running (pc + 1) (.str s :: stack) locals globals)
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
  | .strLen =>
      match stack with
      | v :: rest =>
          match evalStrLen v with
          | .ok w => some (.running (pc + 1) (w :: rest) locals globals)
          | .trap r => some (.trapped r)
      | [] => none
  | .strGet _ =>
      match stack with
      | idx :: str :: rest =>
          match evalStrGet str idx with
          | .ok w => some (.running (pc + 1) (w :: rest) locals globals)
          | .trap r => some (.trapped r)
      | _ => none
  | .cast fromTy toTy checked =>
      match stack with
      | v :: rest =>
          match evalCast fromTy toTy checked v with
          | .ok w => some (.running (pc + 1) (w :: rest) locals globals)
          | .trap r => some (.trapped r)
      | [] => none
  | .narrowCast fromTy toTy nk checked =>
      match stack with
      | v :: rest =>
          match evalNarrowCast fromTy toTy nk checked v with
          | .ok w => some (.running (pc + 1) (w :: rest) locals globals)
          | .trap r => some (.trapped r)
      | [] => none
  | .arrayNew elemTy len =>
      match popN len stack with
      | some (args, rest) =>
          some (.running (pc + 1) (.arr elemTy args :: rest) locals globals)
      | none => none
  | .arrayLen elemTy =>
      match stack with
      | v :: rest =>
          match v with
          | .arr te elems =>
              if te = elemTy then
                some (.running (pc + 1)
                  (.u64 (BitVec.ofNat 64 elems.length) :: rest) locals globals)
              else some (.trapped .invalidOperation)
          | _ => none
      | [] => none
  | .arrayGet elemTy _ =>
      match stack with
      | idx :: arr :: rest =>
          match arr with
          | .arr te elems =>
              if te = elemTy then
                match evalArrayGet elems idx with
                | .ok w => some (.running (pc + 1) (w :: rest) locals globals)
                | .trap r => some (.trapped r)
              else some (.trapped .invalidOperation)
          | _ => none
      | _ => none
  | .arraySet elemTy _ =>
      match stack with
      | val :: idx :: arr :: rest =>
          match arr with
          | .arr te elems =>
              if te = elemTy then
                match evalArraySet elemTy elems idx val with
                | .ok w => some (.running (pc + 1) (w :: rest) locals globals)
                | .trap r => some (.trapped r)
              else some (.trapped .invalidOperation)
          | _ => none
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
  | .trapped _ => none

/-- Execute at most `n` steps, stopping early on a stuck/halted state. -/
def runSteps (P : Program) : Nat → State → State
  | 0, s => s
  | n + 1, s =>
      match P.step s with
      | some s' => runSteps P n s'
      | none => s

/-! ## Executable sanity checks

The examples below are kernel-reducible `#guard` checks over concrete values;
no `Float` arithmetic is evaluated in the kernel (only the bit-exact
classification/comparison and the string/cast/array semantics).
-/

def sampleStr : StrDesc := ⟨[104, 105]⟩ -- "hi"

#guard evalStrLen (.str sampleStr) == .ok (.u32 (BitVec.ofNat 32 2))
#guard evalStrGet (.str sampleStr) (.u64 (BitVec.ofNat 64 1)) ==
  .ok (.u32 (BitVec.ofNat 32 105))
#guard evalStrGet (.str sampleStr) (.u64 (BitVec.ofNat 64 2)) == .trap .bounds
#guard evalStrGet (.str sampleStr) (.i64 (BitVec.ofInt 64 (-1))) == .trap .bounds

#guard evalCast .i64 .i32 true (.i64 (BitVec.ofInt 64 7)) ==
  .ok (.i32 (BitVec.ofInt 32 7))
#guard evalCast .i64 .i32 true (.i64 (BitVec.ofInt 64 2147483648)) ==
  .trap .castOverflow
#guard evalCast .i64 .i32 false (.i64 (BitVec.ofInt 64 2147483648)) ==
  .ok (.i32 (BitVec.ofInt 32 (-2147483648)))
#guard evalCast .u32 .i32 true (.u32 (BitVec.ofNat 32 4294967295)) ==
  .trap .castOverflow
#guard evalCast .i32 .u32 true (.i32 (BitVec.ofInt 32 (-1))) ==
  .trap .castOverflow
#guard evalCast .i32 .u64 false (.i32 (BitVec.ofInt 32 (-1))) ==
  .ok (.u64 (BitVec.ofInt 64 (-1)))

#guard evalNarrowCast .i64 .u32 .u16 true (.i64 (BitVec.ofInt 64 300)) ==
  .ok (.u32 (BitVec.ofNat 32 300))
#guard evalNarrowCast .i64 .u32 .u16 true (.i64 (BitVec.ofInt 64 70000)) ==
  .trap .castOverflow
#guard evalNarrowCast .i64 .u32 .u16 false (.i64 (BitVec.ofInt 64 70000)) ==
  .ok (.u32 (BitVec.ofNat 32 4464))
#guard evalNarrowCast .i64 .i32 .i8 true (.i64 (BitVec.ofInt 64 128)) ==
  .trap .castOverflow
#guard evalNarrowCast .i64 .i32 .i8 false (.i64 (BitVec.ofInt 64 200)) ==
  .ok (.i32 (BitVec.ofInt 32 (-56)))
#guard evalNarrowCast .i64 .u32 .u8 false (.i64 (BitVec.ofInt 64 (-1))) ==
  .ok (.u32 (BitVec.ofNat 32 255))
#guard evalNarrowCast .i64 .i32 .i16 true (.i64 (BitVec.ofInt 64 (-32768))) ==
  .ok (.i32 (BitVec.ofInt 32 (-32768)))
#guard evalNarrowCast .i64 .u64 .u16 true (.i64 (BitVec.ofInt 64 1)) ==
  .trap .invalidCast
#guard evalArrayGet [.i32 (BitVec.ofInt 32 4)] (.u64 (BitVec.ofNat 64 0)) ==
  .ok (.i32 (BitVec.ofInt 32 4))
#guard evalArrayGet [.i32 (BitVec.ofInt 32 4)] (.u64 (BitVec.ofNat 64 1)) ==
  .trap .bounds
#guard evalArrayGet [.i32 (BitVec.ofInt 32 4)] (.i64 (BitVec.ofInt 64 (-1))) ==
  .trap .bounds
#guard evalArraySet .i32 [.i32 (BitVec.ofInt 32 4)] (.u64 (BitVec.ofNat 64 0))
    (.i32 (BitVec.ofInt 32 9)) ==
  .ok (.arr .i32 [.i32 (BitVec.ofInt 32 9)])

def nanBits : BitVec 64 := BitVec.ofNat 64 0x7ff8000000000000
def posZero : BitVec 64 := BitVec.ofNat 64 0
def negZero : BitVec 64 := BitVec.ofNat 64 (2 ^ 63)
def oneBits : BitVec 64 := BitVec.ofNat 64 0x3ff0000000000000
def twoBits : BitVec 64 := BitVec.ofNat 64 0x4000000000000000

def infBits : BitVec 64 := BitVec.ofNat 64 0x7ff0000000000000

#guard f64IsNaN nanBits == true
#guard f64IsInf infBits == true
#guard f64Exponent nanBits == 2047
#guard f64IsZero posZero && f64IsZero negZero
#guard evalCmp .eq (.f64 nanBits) (.f64 nanBits) == some (.bool false)
#guard evalCmp .ne (.f64 nanBits) (.f64 oneBits) == some (.bool true)
#guard evalCmp .eq (.f64 posZero) (.f64 negZero) == some (.bool true)
#guard evalCmp .lt (.f64 oneBits) (.f64 twoBits) == some (.bool true)
#guard evalCmp .lt (.f64 nanBits) (.f64 oneBits) == some (.bool false)
#guard evalUnary .neg (.f64 oneBits) ==
  some (.f64 (BitVec.ofNat 64 0xbff0000000000000))
#guard evalCmp .lt (.str ⟨[97]⟩) (.str ⟨[98]⟩) == some (.bool true)
#guard evalCmp .eq (.str ⟨[97]⟩) (.str ⟨[97]⟩) == some (.bool true)

end Lore.SemanticsExt
