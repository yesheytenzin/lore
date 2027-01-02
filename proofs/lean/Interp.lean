import IrJson

/-!
# Executable interpreter for the Lore typed stack-machine IR

`Interp.lean` imports `IrJson` and executes the real `lang build --emit=ir-json`
output (schema `lore-ir` version 1).  It is a deliberately small reference
interpreter: scalar values are 64-bit canonical slots, strings are byte
strings, and unsupported IR features fail with an explicit error instead of
being ignored.

## CLI protocol

Run from `proofs/lean`:

    lean --run Interp.lean [--exit-code-file PATH] < program.ir.json

* Program stdout is written verbatim to the interpreter's stdout.
* Program `eprint_*` output and runtime trap diagnostics are written verbatim
  to stderr.
* The interpreter process exits with the guest program's exit code (the low
  8 bits of `main`'s return value; traps use the native runtime codes 101 for
  `R0001`/`R0002`/`R0003`/`R0004` and 1 for assertion failure).
* If `--exit-code-file PATH` is given, the same decimal exit code is also
  written to `PATH` followed by a newline.
* Decoder, validation, or unsupported-feature errors print
  `lang-interp: error: ...` to stderr, write `125` to an exit-code file when
  requested, and exit with status 125.
-/

namespace Lore.Interp

open Lore.IrJson

/-- A runtime value.  Scalars carry the 64-bit canonical slot bits and the IR
type index that describes their representation; strings carry their bytes. -/
inductive Value where
  | scalar (bits : UInt64) (ty : Nat) : Value
  | str (bytes : ByteArray) (ty : Nat) : Value
  | arr (elems : Array Value) (ty : Nat) : Value
  deriving Inhabited

def Value.withType (v : Value) (ty : Nat) : Value :=
  match v with
  | .scalar bits _ => .scalar bits ty
  | .str bytes _ => .str bytes ty
  | .arr elems _ => .arr elems ty

/-- Result of a partially-defined arithmetic/cast operation: either a canonical
64-bit slot value or a runtime trap code with its exact native diagnostic. -/
inductive Calc where
  | ok (bits : UInt64) : Calc
  | trap (code : UInt8) (msg : String) : Calc
  deriving Repr, DecidableEq, Inhabited

def trapMsgBounds : String :=
  "lang: runtime error [R0001]: index out of bounds\n"

def trapMsgOverflow : String :=
  "lang: runtime error [R0002]: integer overflow\n"

def trapMsgCast : String :=
  "lang: runtime error [R0002]: cast out of range\n"

def trapMsgDivZero : String :=
  "lang: runtime error [R0003]: divide by zero\n"

def trapMsgAssert : String :=
  "lang: runtime error: assertion failed\n"

def trapMsgContract : String :=
  "lang: runtime error [R0004]: contract violation\n"

def trapBounds : Calc := .trap 101 trapMsgBounds
def trapOverflow : Calc := .trap 101 trapMsgOverflow
def trapCast : Calc := .trap 101 trapMsgCast
def trapDivZero : Calc := .trap 101 trapMsgDivZero

private def pow2 (n : Nat) : Nat := 2 ^ n

/-- Convert an `Int` to its low 64-bit two's-complement pattern. -/
def intToBits (v : Int) : UInt64 :=
  if v >= 0 then
    UInt64.ofNat v.toNat
  else
    UInt64.ofNat (v + (18446744073709551616 : Int)).toNat

/-- Interpret the low `width` bits of a slot as a signed integer. -/
def bitsToSigned (width : Nat) (bits : UInt64) : Int :=
  let masked := if width == 32 then bits &&& 0xffffffff else bits
  let n := masked.toNat
  if width == 32 then
    if n < pow2 31 then Int.ofNat n else Int.ofNat n - (4294967296 : Int)
  else
    if n < pow2 63 then Int.ofNat n else Int.ofNat n - (18446744073709551616 : Int)

def bitsToUnsigned (width : Nat) (bits : UInt64) : Nat :=
  if width == 32 then (bits &&& 0xffffffff).toNat else bits.toNat

def signExtend32 (bits : UInt64) : UInt64 :=
  if (bits &&& 0x80000000) != 0 then
    bits ||| 0xffffffff00000000
  else
    bits &&& 0xffffffff

def signExtendWidth (width : Nat) (bits : UInt64) : UInt64 :=
  if width == 64 then bits
  else
    let mask := UInt64.ofNat (pow2 width - 1)
    let trunc := bits &&& mask
    let signBit := UInt64.ofNat (pow2 (width - 1))
    if (trunc &&& signBit) != 0 then trunc ||| (0xffffffffffffffff ^^^ mask)
    else trunc

def canonical (kind : TypeKind) (bits : UInt64) : UInt64 :=
  match kind with
  | .i32 => signExtend32 bits
  | .u32 => bits &&& 0xffffffff
  | .i64 => bits
  | .u64 => bits
  | .bool => if bits != 0 then 1 else 0
  | _ => bits

def kindWidth : TypeKind → Nat
  | .i32 | .u32 => 32
  | _ => 64

def kindSigned : TypeKind → Bool
  | .i32 | .i64 => true
  | _ => false

def kindIsInteger : TypeKind → Bool
  | .i32 | .i64 | .u32 | .u64 => true
  | _ => false

def signedMin (width : Nat) : Int :=
  -(Int.ofNat (pow2 (width - 1)))

def signedMax (width : Nat) : Int :=
  Int.ofNat (pow2 (width - 1) - 1)

def fitsSigned (width : Nat) (v : Int) : Bool :=
  v >= signedMin width && v <= signedMax width

/-- C-style integer division truncating toward zero. -/
def truncDiv (a b : Int) : Int :=
  let q := a.natAbs / b.natAbs
  if (a < 0) == (b < 0) then Int.ofNat q else -Int.ofNat q

def truncRem (a b : Int) : Int :=
  a - truncDiv a b * b

private def arithShiftRight (width : Nat) (bits : UInt64) (s : Nat) : UInt64 :=
  if width == 64 then
    if s == 0 then bits
    else
      let shifted := bits >>> UInt64.ofNat s
      let sign := (bits >>> 63) &&& 1
      if sign == 0 then shifted
      else
        let lowMask := UInt64.ofNat (pow2 s - 1)
        shifted ||| (lowMask <<< UInt64.ofNat (64 - s))
  else
    let b := bits &&& 0xffffffff
    if s == 0 then b
    else
      let shifted := b >>> UInt64.ofNat s
      let sign := (b >>> 31) &&& 1
      if sign == 0 then shifted
      else
        let lowMask := UInt64.ofNat (pow2 s - 1)
        shifted ||| (lowMask <<< UInt64.ofNat (32 - s))

def f64BitsToFloat (bits : UInt64) : Float :=
  (UInt64.ofNat bits.toNat).toFloat

def floatToF64Bits (f : Float) : UInt64 := f.toUInt64

/-- Numeric/logical/bitwise/shift arithmetic on canonical slots.  The caller
handles string `+` and string comparisons separately. -/
def evalArith (kind : TypeKind) (op : Opcode) (lhs rhs : UInt64) :
    Except String Calc := do
  if kind == .f64 then
    let a := f64BitsToFloat lhs
    let b := f64BitsToFloat rhs
    match op with
    | .add => return .ok (floatToF64Bits (a + b))
    | .sub => return .ok (floatToF64Bits (a - b))
    | .mul => return .ok (floatToF64Bits (a * b))
    | .div => return .ok (floatToF64Bits (a / b))
    | _ => throw s!"arithmetic opcode {repr op} is not defined on f64"
  if !kindIsInteger kind then
    throw s!"arithmetic opcode {repr op} requires an integer type, got {repr kind}"
  let width := kindWidth kind
  let signed := kindSigned kind
  match op with
  | .add =>
    if signed then
      let r := bitsToSigned width lhs + bitsToSigned width rhs
      if fitsSigned width r then pure (.ok (intToBits r)) else pure trapOverflow
    else
      pure (.ok (canonical kind (lhs + rhs)))
  | .sub =>
    if signed then
      let r := bitsToSigned width lhs - bitsToSigned width rhs
      if fitsSigned width r then pure (.ok (intToBits r)) else pure trapOverflow
    else
      pure (.ok (canonical kind (lhs - rhs)))
  | .mul =>
    if signed then
      let r := bitsToSigned width lhs * bitsToSigned width rhs
      if fitsSigned width r then pure (.ok (intToBits r)) else pure trapOverflow
    else
      pure (.ok (canonical kind (lhs * rhs)))
  | .div | .mod =>
    let aU := bitsToUnsigned width lhs
    let bU := bitsToUnsigned width rhs
    if bU == 0 then pure trapDivZero
    else if signed then
      let a := bitsToSigned width lhs
      let b := bitsToSigned width rhs
      if a == signedMin width && b == -1 then pure trapOverflow
      else
        let r := if op == .div then truncDiv a b else truncRem a b
        if fitsSigned width r then pure (.ok (intToBits r)) else pure trapOverflow
    else
      let r := if op == .div then aU / bU else aU % bU
      pure (.ok (canonical kind (UInt64.ofNat r)))
  | .bitand =>
    pure (.ok (canonical kind (lhs &&& rhs)))
  | .bitor =>
    pure (.ok (canonical kind (lhs ||| rhs)))
  | .bitxor =>
    pure (.ok (canonical kind (UInt64.xor lhs rhs)))
  | .shl =>
    let s := rhs.toNat % width
    let shifted :=
      if width == 32 then
        ((lhs &&& 0xffffffff) <<< UInt64.ofNat s) &&& 0xffffffff
      else
        lhs <<< UInt64.ofNat s
    pure (.ok (canonical kind shifted))
  | .shr =>
    let s := rhs.toNat % width
    if signed then
      pure (.ok (canonical kind (arithShiftRight width lhs s)))
    else
      let shifted :=
        if width == 32 then
          ((lhs &&& 0xffffffff) >>> UInt64.ofNat s) &&& 0xffffffff
        else
          lhs >>> UInt64.ofNat s
      pure (.ok (canonical kind shifted))
  | _ => throw s!"unsupported arithmetic opcode {repr op}"

def evalNeg (kind : TypeKind) (bits : UInt64) : Except String Calc := do
  if kind == .f64 then
    pure (.ok (UInt64.xor bits 0x8000000000000000))
  else
  if !kindIsInteger kind then
    throw s!"neg requires an integer type, got {repr kind}"
  let width := kindWidth kind
  if kindSigned kind then
    let r := -bitsToSigned width bits
    if fitsSigned width r then pure (.ok (intToBits r)) else pure trapOverflow
  else
    pure (.ok (canonical kind (0 - bits)))

def evalBitNot (kind : TypeKind) (bits : UInt64) : Except String Calc := do
  if !kindIsInteger kind then
    throw s!"bitnot requires an integer type, got {repr kind}"
  pure (.ok (canonical kind (UInt64.xor bits 0xffffffffffffffff)))

def evalNot (bits : UInt64) : UInt64 :=
  if bits == 0 then 1 else 0

def evalCompare (kind : TypeKind) (op : Opcode) (lhs rhs : UInt64) :
    Except String Bool := do
  match op with
  | .eq | .ne | .lt | .le | .gt | .ge => pure ()
  | _ => throw s!"not a comparison opcode: {repr op}"
  match kind with
  | .bool | .i32 | .i64 | .u32 | .u64 =>
    let cmp : Int :=
      if kindSigned kind then
        let a := bitsToSigned (kindWidth kind) lhs
        let b := bitsToSigned (kindWidth kind) rhs
        if a < b then -1 else if a > b then 1 else 0
      else
        let a := bitsToUnsigned (kindWidth kind) lhs
        let b := bitsToUnsigned (kindWidth kind) rhs
        if a < b then -1 else if a > b then 1 else 0
    pure <| match op with
      | .eq => cmp == 0
      | .ne => cmp != 0
      | .lt => cmp < 0
      | .le => cmp <= 0
      | .gt => cmp > 0
      | .ge => cmp >= 0
      | _ => false
  | .f64 =>
    let a := f64BitsToFloat lhs
    let b := f64BitsToFloat rhs
    pure <| match op with
      | .eq => a == b
      | .ne => a != b
      | .lt => a < b
      | .le => a <= b
      | .gt => a > b
      | .ge => a >= b
      | _ => false
  | _ => throw s!"comparison requires a scalar type, got {repr kind}"

/-- Unsigned byte-wise lexicographic comparison, matching native `str.cmp`. -/
partial def compareBytesAux (a b : Array UInt8) (i : Nat) : Int :=
  if i >= a.size || i >= b.size then
    if a.size < b.size then -1
    else if a.size > b.size then 1
    else 0
  else
    let x := a[i]!
    let y := b[i]!
    if x < y then -1
    else if x > y then 1
    else compareBytesAux a b (i + 1)

def compareBytes (a b : ByteArray) : Int :=
  compareBytesAux a.data b.data 0

def compareStrings (op : Opcode) (a b : ByteArray) : Except String Bool := do
  let cmp := compareBytes a b
  match op with
  | .eq => pure (cmp == 0)
  | .ne => pure (cmp != 0)
  | .lt => pure (cmp < 0)
  | .le => pure (cmp <= 0)
  | .gt => pure (cmp > 0)
  | .ge => pure (cmp >= 0)
  | _ => throw s!"unsupported string comparison opcode {repr op}"

/-! ## Casts -/

def isLangIntegerKind (k : Nat) : Bool :=
  k == 2 || k == 3 || k == 4 || k == 5 || k == 6 || k == 7 ||
    k == 8 || k == 9 || k == 10 || k == 11

def langKindIsInteger (k : Nat) : Bool := isLangIntegerKind k

def langKindSigned (k : Nat) : Bool :=
  k == 2 || k == 3 || k == 4 || k == 5 || k == 10

def langKindBits : Nat → Nat
  | 2 | 6 => 8
  | 3 | 7 => 16
  | 4 | 8 => 32
  | _ => 64

def langIrKindOfTypeKind : TypeKind → Nat
  | .void => 0
  | .bool => 1
  | .i32 => 4
  | .i64 => 5
  | .u32 => 8
  | .u64 => 9
  | .f64 => 13
  | .str => 14
  | .array => 16
  | .struct => 15
  | .enum => 15

def langKindOfTypeIndex (m : Module) (ty : Nat) : Nat :=
  match m.types[ty]? with
  | some t => langIrKindOfTypeKind t.kind
  | none => 0

def isStoredCastKind (k : Nat) : Bool :=
  k == 1 || k == 12 || k == 13 || isLangIntegerKind k

/-- Mirrors `lang_ir_cast_kind`: valid stored primitive kind wins, otherwise
fall back to the IR type table. -/
def castKind (m : Module) (irType : Nat) (stored : Nat) : Nat :=
  let k := stored % 256
  if isStoredCastKind k then k else langKindOfTypeIndex m irType

def castLossless (src dst : Nat) : Bool :=
  if !isLangIntegerKind src || !isLangIntegerKind dst then false
  else if src == dst then true
  else
    let sb := langKindBits src
    let db := langKindBits dst
    let ss := langKindSigned src
    let ds := langKindSigned dst
    if ss == ds then sb <= db
    else if !ss && ds then sb < db
    else false

def castRangeOk (srcKind dstKind : Nat) (bits : UInt64) : Bool :=
  let dstBits := langKindBits dstKind
  if langKindSigned srcKind then
    let v := bitsToSigned 64 bits
    if !langKindSigned dstKind then
      if v < 0 then false
      else if dstBits >= 64 then true
      else v <= Int.ofNat (pow2 dstBits - 1)
    else
      let lo := -(Int.ofNat (pow2 (dstBits - 1)))
      let hi := Int.ofNat (pow2 (dstBits - 1) - 1)
      v >= lo && v <= hi
  else
    let u := bits.toNat
    if dstBits >= 64 then true else u <= pow2 dstBits - 1

/-- Checked/unchecked cast conversion.  The destination IR type drives the
canonical slot representation; target kind carries narrow signedness. -/
def evalCast (m : Module) (srcIrType srcStored dstIrType targetKind : Nat)
    (bits : UInt64) : Except String Calc := do
  let srcKind := castKind m srcIrType srcStored
  let dstKind := castKind m dstIrType targetKind
  let unchecked := (srcStored &&& 0x100) != 0
  if langKindIsInteger srcKind && langKindIsInteger dstKind &&
      !unchecked && !castLossless srcKind dstKind then
    if !castRangeOk srcKind dstKind bits then return trapCast
  let target := targetKind % 256
  let narrow := target == 2 || target == 3 || target == 6 || target == 7
  if narrow then
    let r :=
      match target with
      | 6 => bits &&& 0xff
      | 7 => bits &&& 0xffff
      | 2 => signExtendWidth 8 bits
      | _ => signExtendWidth 16 bits
    return .ok r
  if srcIrType == dstIrType then
    return .ok bits
  let dstKindIr ← match m.types[dstIrType]? with
    | some t => pure t.kind
    | none => throw s!"cast destination type {dstIrType} out of range"
  match dstKindIr with
  | .bool => return .ok (if bits != 0 then 1 else 0)
  | .i32 => return .ok (signExtend32 bits)
  | .u32 => return .ok (bits &&& 0xffffffff)
  | .i64 => return .ok bits
  | .u64 => return .ok bits
  | .str => throw "cast to str is not supported"
  | _ => throw s!"cast to {repr dstKindIr} is not supported"

/-! ## Module helpers -/

def kindAt (m : Module) (ty : Nat) : Except String TypeKind :=
  match m.types[ty]? with
  | some t => pure t.kind
  | none => throw s!"type index {ty} out of range"

def defaultForType (m : Module) (ty : Nat) : Value :=
  match m.types[ty]? with
  | some t =>
    match t.kind with
    | .str => .str ByteArray.empty ty
    | .array => .arr #[] ty
    | _ => .scalar 0 ty
  | none => .scalar 0 ty

def decodeHex (hex : String) : Except String ByteArray := do
  let bytes ← Lore.IrJson.decodeHex hex
  pure (bytes.foldl (fun acc b => acc.push b) ByteArray.empty)

private def functionName (fn : Function) : String :=
  fn.name.getD "<anonymous>"

private def buildLabels (fn : Function) : Array (Option Nat) := Id.run do
  let mut labels := Array.mkArray fn.nLabels none
  for i in [:fn.instrs.size] do
    let ins := fn.instrs[i]!
    if ins.op == .label && ins.a < labels.size then
      labels := labels.set! ins.a (some i)
  return labels

structure Env where
  globals : Array Value
  out : ByteArray
  err : ByteArray
  deriving Inhabited

inductive Outcome where
  | returned (val : Option Value) : Outcome
  | trapped (code : UInt8) : Outcome
  deriving Inhabited

structure FrameResult where
  env : Env
  outcome : Outcome
  deriving Inhabited

structure FrameState where
  stack : Array Value
  locals : Array Value
  env : Env
  deriving Inhabited

structure ProgramResult where
  exitCode : UInt8
  stdout : ByteArray
  stderr : ByteArray
  trapped : Bool := false
  deriving Inhabited

private def trapFrame (st : FrameState) (code : UInt8) (msg : String) : FrameResult :=
  { env := { st.env with err := st.env.err ++ msg.toUTF8 }
    outcome := .trapped code }

private def popValue (_m : Module) (fn : Function) (pc : Nat) (st : FrameState) :
    Except String (Value × FrameState) := do
  match st.stack.back? with
  | none => throw s!"function {functionName fn} instruction {pc}: stack underflow"
  | some v => pure (v, { st with stack := st.stack.pop })

private def popValues (_m : Module) (fn : Function) (pc : Nat) (count : Nat)
    (st : FrameState) : Except String (Array Value × FrameState) := do
  if count > st.stack.size then
    throw s!"function {functionName fn} instruction {pc}: stack underflow (need {count})"
  let start := st.stack.size - count
  let args := st.stack.extract start st.stack.size
  pure (args, { st with stack := st.stack.extract 0 start })

private def needScalar (_m : Module) (fn : Function) (pc : Nat) (what : String)
    (v : Value) : Except String UInt64 :=
  match v with
  | .scalar bits _ => pure bits
  | .str _ _ =>
    throw s!"function {functionName fn} instruction {pc}: {what} expects scalar, got str"
  | .arr _ _ =>
    throw s!"function {functionName fn} instruction {pc}: {what} expects scalar, got array"

private def needStr (_m : Module) (fn : Function) (pc : Nat) (what : String)
    (v : Value) : Except String ByteArray :=
  match v with
  | .str bytes _ => pure bytes
  | .scalar _ _ =>
    throw s!"function {functionName fn} instruction {pc}: {what} expects str, got scalar"
  | .arr _ _ =>
    throw s!"function {functionName fn} instruction {pc}: {what} expects str, got array"

private def appendOut (st : FrameState) (bytes : ByteArray) : FrameState :=
  { st with env := { st.env with out := st.env.out ++ bytes } }

private def appendErr (st : FrameState) (bytes : ByteArray) : FrameState :=
  { st with env := { st.env with err := st.env.err ++ bytes } }

private def appendOutStr (st : FrameState) (s : String) : FrameState :=
  appendOut st s.toUTF8

private def appendErrStr (st : FrameState) (s : String) : FrameState :=
  appendErr st s.toUTF8

private def formatSigned (width : Nat) (bits : UInt64) : String :=
  toString (bitsToSigned width bits)

private def printBoolText : String := "true"
private def printBoolFalseText : String := "false"

private def currentKind (m : Module) (fn : Function) (pc : Nat) (ty : Nat) :
    Except String TypeKind := do
  match m.types[ty]? with
  | some t => pure t.kind
  | none => throw s!"function {functionName fn} instruction {pc}: type index {ty} out of range"

private def failAt {α : Type} (fn : Function) (pc : Nat) (op : Opcode) (msg : String) :
    Except String α :=
  .error s!"function {functionName fn} instruction {pc} ({reprStr op}): {msg}"

mutual
partial def runFn (m : Module) (fnIdx : Nat) (args : Array Value) (env : Env) :
    Except String FrameResult := do
  let fn ← match m.functions[fnIdx]? with
    | some f => pure f
    | none => throw s!"function index {fnIdx} out of range"
  if fn.isExtern then
    throw s!"extern function {functionName fn} is not supported by the Lean interpreter"
  if args.size != fn.params.size then
    throw s!"function {functionName fn}: expected {fn.params.size} arguments, got {args.size}"
  let mut locals := fn.locals.map (fun loc => defaultForType m loc.type)
  for i in [:args.size] do
    if i < locals.size then
      locals := locals.set! i (args[i]!.withType fn.locals[i]!.type)
  let labels := buildLabels fn
  let st : FrameState := { stack := #[], locals := locals, env := env }
  runLoop m fnIdx fn labels 0 st

partial def runLoop (m : Module) (fnIdx : Nat) (fn : Function)
    (labels : Array (Option Nat)) (pc : Nat) (st : FrameState) :
    Except String FrameResult := do
  if pc >= fn.instrs.size then
    if fn.retType == 0 then
      pure ({ env := st.env, outcome := .returned none } : FrameResult)
    else
      throw s!"function {functionName fn}: fell off end without returning a value"
  else do
    let ins := fn.instrs[pc]!
    let next (newSt : FrameState) : Except String FrameResult :=
      runLoop m fnIdx fn labels (pc + 1) newSt
    match ins.op with
    | .nop | .label =>
      next st
    | .pushI32 =>
      let raw := intToBits ins.i64
      let bits := signExtend32 raw
      next { st with stack := st.stack.push (.scalar bits ins.type) }
    | .pushI64 =>
      let bits := intToBits ins.i64
      next { st with stack := st.stack.push (.scalar bits ins.type) }
    | .pushU32 =>
      let bits := (UInt64.ofNat ins.u64) &&& 0xffffffff
      next { st with stack := st.stack.push (.scalar bits ins.type) }
    | .pushU64 =>
      let bits := UInt64.ofNat ins.u64
      next { st with stack := st.stack.push (.scalar bits ins.type) }
    | .pushBool =>
      let bits : UInt64 := if ins.u64 != 0 then 1 else 0
      next { st with stack := st.stack.push (.scalar bits ins.type) }
    | .pushF64 =>
      let bits := UInt64.ofNat ins.f64Bits
      next { st with stack := st.stack.push (.scalar bits ins.type) }
    | .pushStr =>
      let s ← match m.strings[ins.a]? with
        | some s => pure s
        | none => failAt fn pc ins.op s!"string index {ins.a} out of range"
      let bytes ← match decodeHex s.hex with
        | .ok b => pure b
        | .error e => failAt fn pc ins.op e
      next { st with stack := st.stack.push (.str bytes ins.type) }
    | .loadLocal =>
      let v ← match st.locals[ins.a]? with
        | some v => pure v
        | none => failAt fn pc ins.op s!"local index {ins.a} out of range"
      next { st with stack := st.stack.push v }
    | .storeLocal =>
      let (v, st1) ← popValue m fn pc st
      if ins.a >= st1.locals.size then failAt fn pc ins.op s!"local index {ins.a} out of range"
      else
        let ty := fn.locals[ins.a]!.type
        next { st1 with locals := st1.locals.set! ins.a (v.withType ty) }
    | .loadGlobal =>
      let v ← match st.env.globals[ins.a]? with
        | some v => pure v
        | none => failAt fn pc ins.op s!"global index {ins.a} out of range"
      next { st with stack := st.stack.push v }
    | .storeGlobal =>
      let (v, st1) ← popValue m fn pc st
      let g ← match m.globals[ins.a]? with
        | some g => pure g
        | none => failAt fn pc ins.op s!"global index {ins.a} out of range"
      if ins.a >= st1.env.globals.size then
        failAt fn pc ins.op s!"global index {ins.a} out of range"
      else
        let globals := st1.env.globals.set! ins.a (v.withType g.type)
        next { st1 with env := { st1.env with globals := globals } }
    | .dup =>
      match st.stack.back? with
      | none => failAt fn pc ins.op "dup on empty stack"
      | some v => next { st with stack := st.stack.push v }
    | .pop =>
      let (_, st1) ← popValue m fn pc st
      next st1
    | .neg =>
      let (v, st1) ← popValue m fn pc st
      let bits ← needScalar m fn pc "neg" v
      let kind ← currentKind m fn pc ins.type
      match ← evalNeg kind bits with
      | .ok r => next { st1 with stack := st1.stack.push (.scalar r ins.type) }
      | .trap c msg => pure (trapFrame st1 c msg)
    | .not =>
      let (v, st1) ← popValue m fn pc st
      let bits ← needScalar m fn pc "not" v
      let r := evalNot bits
      next { st1 with stack := st1.stack.push (.scalar r ins.type) }
    | .bitnot =>
      let (v, st1) ← popValue m fn pc st
      let bits ← needScalar m fn pc "bitnot" v
      let kind ← currentKind m fn pc ins.type
      match ← evalBitNot kind bits with
      | .ok r => next { st1 with stack := st1.stack.push (.scalar r ins.type) }
      | .trap c msg => pure (trapFrame st1 c msg)
    | .add =>
      let (rhsV, st1) ← popValue m fn pc st
      let (lhsV, st2) ← popValue m fn pc st1
      let kind ← currentKind m fn pc ins.type
      if kind == .str then
        let lhs ← needStr m fn pc "string +" lhsV
        let rhs ← needStr m fn pc "string +" rhsV
        next { st2 with stack := st2.stack.push (.str (lhs ++ rhs) ins.type) }
      else
        let lhs ← needScalar m fn pc "add" lhsV
        let rhs ← needScalar m fn pc "add" rhsV
        match ← evalArith kind ins.op lhs rhs with
        | .ok r => next { st2 with stack := st2.stack.push (.scalar r ins.type) }
        | .trap c msg => pure (trapFrame st2 c msg)
    | .sub | .mul | .div | .mod | .bitand | .bitor | .bitxor | .shl | .shr =>
      let (rhsV, st1) ← popValue m fn pc st
      let (lhsV, st2) ← popValue m fn pc st1
      let kind ← currentKind m fn pc ins.type
      let lhs ← needScalar m fn pc (reprStr ins.op) lhsV
      let rhs ← needScalar m fn pc (reprStr ins.op) rhsV
      match ← evalArith kind ins.op lhs rhs with
      | .ok r => next { st2 with stack := st2.stack.push (.scalar r ins.type) }
      | .trap c msg => pure (trapFrame st2 c msg)
    | .eq | .ne | .lt | .le | .gt | .ge =>
      let (rhsV, st1) ← popValue m fn pc st
      let (lhsV, st2) ← popValue m fn pc st1
      let kind ← currentKind m fn pc ins.type
      let result ←
        if kind == .str then
          let lhs ← needStr m fn pc "string comparison" lhsV
          let rhs ← needStr m fn pc "string comparison" rhsV
          compareStrings ins.op lhs rhs
        else
          let lhs ← needScalar m fn pc "comparison" lhsV
          let rhs ← needScalar m fn pc "comparison" rhsV
          evalCompare kind ins.op lhs rhs
      let bit : UInt64 := if result then 1 else 0
      -- Comparisons always produce bool (primitive type index 1).
      next { st2 with stack := st2.stack.push (.scalar bit 1) }
    | .cast =>
      let (v, st1) ← popValue m fn pc st
      match v with
      | .str bytes _ =>
        let dstKindIr ← currentKind m fn pc ins.type
        if dstKindIr == .str then
          next { st1 with stack := st1.stack.push (.str bytes ins.type) }
        else
          failAt fn pc ins.op "cast from str to scalar is not supported"
      | .scalar bits srcTy =>
        match ← evalCast m srcTy ins.b ins.type ins.a bits with
        | .ok r => next { st1 with stack := st1.stack.push (.scalar r ins.type) }
        | .trap c msg => pure (trapFrame st1 c msg)
      | .arr _ _ =>
        failAt fn pc ins.op "cast of aggregate value is not supported"
    | .jmp =>
      let target ← match labels[ins.a]? with
        | some (some pos) => pure pos
        | _ => failAt fn pc ins.op s!"jump target label {ins.a} is undefined"
      let _ := st
      runLoop m fnIdx fn labels target st
    | .jz | .jnz =>
      let (v, st1) ← popValue m fn pc st
      let bits ← needScalar m fn pc "branch condition" v
      let take := if ins.op == .jz then bits == 0 else bits != 0
      if take then
        let target ← match labels[ins.a]? with
          | some (some pos) => pure pos
          | _ => failAt fn pc ins.op s!"jump target label {ins.a} is undefined"
        runLoop m fnIdx fn labels target st1
      else
        next st1
    | .call =>
      let callee ← match m.functions[ins.a]? with
        | some f => pure f
        | none => failAt fn pc ins.op s!"call target {ins.a} out of range"
      let (callArgs, st1) ← popValues m fn pc ins.b st
      if callArgs.size != callee.params.size then
        failAt fn pc ins.op s!"call to {functionName callee} passed {callArgs.size} args, expected {callee.params.size}"
      let res ← runFn m ins.a callArgs st1.env
      match res.outcome with
      | .trapped code =>
        pure ({ env := res.env, outcome := .trapped code } : FrameResult)
      | .returned rv =>
        let st2 : FrameState := { st1 with env := res.env }
        let st3 ←
          if callee.retType == 0 then pure st2
          else
            match rv with
            | some v => pure { st2 with stack := st2.stack.push (v.withType callee.retType) }
            | none => failAt fn pc ins.op s!"callee {functionName callee} returned no value"
        next st3
    | .callBuiltin =>
      let (args, st1) ← popValues m fn pc ins.b st
      let failArity (want : Nat) : Except String FrameResult :=
        failAt fn pc ins.op s!"builtin {ins.a} expects {want} args, got {args.size}"
      let arg (i : Nat) : Except String Value :=
        match args[i]? with
        | some v => pure v
        | none => failAt fn pc ins.op s!"builtin {ins.a} missing argument {i}"
      match ins.a with
      | 0 => -- print_str
        if args.size != 1 then failArity 1 else
          let s ← needStr m fn pc "print_str" (← arg 0)
          next (appendOut st1 s)
      | 1 => -- print_i32
        if args.size != 1 then failArity 1 else
          let bits ← needScalar m fn pc "print_i32" (← arg 0)
          next (appendOutStr st1 (formatSigned 32 bits))
      | 2 => -- print_i64
        if args.size != 1 then failArity 1 else
          let bits ← needScalar m fn pc "print_i64" (← arg 0)
          next (appendOutStr st1 (formatSigned 64 bits))
      | 3 => -- print_u32
        if args.size != 1 then failArity 1 else
          let bits ← needScalar m fn pc "print_u32" (← arg 0)
          next (appendOutStr st1 (toString (bitsToUnsigned 32 bits)))
      | 4 => -- print_u64
        if args.size != 1 then failArity 1 else
          let bits ← needScalar m fn pc "print_u64" (← arg 0)
          next (appendOutStr st1 (toString bits.toNat))
      | 5 => -- print_bool
        if args.size != 1 then failArity 1 else
          let bits ← needScalar m fn pc "print_bool" (← arg 0)
          let text := if bits != 0 then printBoolText else printBoolFalseText
          next (appendOutStr st1 text)
      | 6 => -- print_nl
        if args.size != 0 then failArity 0 else
          next (appendOutStr st1 "\n")
      | 7 => -- eprint_str
        if args.size != 1 then failArity 1 else
          let s ← needStr m fn pc "eprint_str" (← arg 0)
          next (appendErr st1 s)
      | 8 => -- eprint_nl
        if args.size != 0 then failArity 0 else
          next (appendErrStr st1 "\n")
      | 9 => -- assert
        if args.size != 1 then failArity 1 else
          let bits ← needScalar m fn pc "assert" (← arg 0)
          if bits == 0 then pure (trapFrame st1 1 trapMsgAssert)
          else next st1
      | 10 => -- str_len
        if args.size != 1 then failArity 1 else
          let s ← needStr m fn pc "str_len" (← arg 0)
          let len := UInt64.ofNat s.size
          next { st1 with stack := st1.stack.push (.scalar len 5) }
      | 11 => -- str_concat
        if args.size != 2 then failArity 2 else
          let a ← needStr m fn pc "str_concat" (← arg 0)
          let b ← needStr m fn pc "str_concat" (← arg 1)
          next { st1 with stack := st1.stack.push (.str (a ++ b) 7) }
      | 73 => -- contract check
        if args.size != 1 then failArity 1 else
          let bits ← needScalar m fn pc "contract" (← arg 0)
          if bits == 0 then pure (trapFrame st1 101 trapMsgContract)
          else next st1
      | _ => failAt fn pc ins.op s!"unsupported builtin id {ins.a}"
    | .strLen =>
      let (v, st1) ← popValue m fn pc st
      let s ← needStr m fn pc "str_len" v
      let len := UInt64.ofNat s.size
      next { st1 with stack := st1.stack.push (.scalar len 4) }
    | .strGet =>
      let (idxV, st1) ← popValue m fn pc st
      let (strV, st2) ← popValue m fn pc st1
      let s ← needStr m fn pc "str_get" strV
      let idx ← needScalar m fn pc "str_get" idxV
      if idx >= UInt64.ofNat s.size then
        pure (trapFrame st2 101 trapMsgBounds)
      else
        let byte := s.get! idx.toNat
        next { st2 with stack := st2.stack.push (.scalar (UInt64.ofNat byte.toNat) 4) }
    | .arrayNew =>
      let (elems, st1) ← popValues m fn pc ins.a st
      next { st1 with stack := st1.stack.push (.arr elems ins.type) }
    | .arrayGet =>
      let (idxV, st1) ← popValue m fn pc st
      let (arrV, st2) ← popValue m fn pc st1
      let idx ← needScalar m fn pc "array_get" idxV
      let elems ← match arrV with
        | .arr elems _ => pure elems
        | _ => failAt fn pc ins.op "array_get expects array operand"
      if idx >= UInt64.ofNat elems.size then
        pure (trapFrame st2 101 trapMsgBounds)
      else
        let elemTy ← match m.types[ins.type]? with
          | some t => pure t.elem
          | none => failAt fn pc ins.op s!"array_get type {ins.type} out of range"
        let v := elems[idx.toNat]!.withType elemTy
        next { st2 with stack := st2.stack.push v }
    | .arraySet =>
      let (valV, st1) ← popValue m fn pc st
      let (idxV, st2) ← popValue m fn pc st1
      let (arrV, st3) ← popValue m fn pc st2
      let idx ← needScalar m fn pc "array_set" idxV
      let elems ← match arrV with
        | .arr elems _ => pure elems
        | _ => failAt fn pc ins.op "array_set expects array operand"
      if idx >= UInt64.ofNat elems.size then
        pure (trapFrame st3 101 trapMsgBounds)
      else
        let elemTy ← match m.types[ins.type]? with
          | some t => pure t.elem
          | none => failAt fn pc ins.op s!"array_set type {ins.type} out of range"
        let elems' := elems.set! idx.toNat (valV.withType elemTy)
        next { st3 with stack := st3.stack.push (.arr elems' ins.type) }
    | .ret =>
      if ins.type == 0 then
        pure ({ env := st.env, outcome := .returned none } : FrameResult)
      else
        let (v, st1) ← popValue m fn pc st
        pure ({ env := st1.env, outcome := .returned (some v) } : FrameResult)
    | other =>
      failAt fn pc ins.op s!"unsupported opcode {reprStr other}"
end

private partial def findMainIndexGo (m : Module) (i : Nat) : Option Nat :=
  if i >= m.functions.size then none
  else
    match m.functions[i]!.name with
    | some "main" => some i
    | _ => findMainIndexGo m (i + 1)

private def findMainIndex (m : Module) : Option Nat :=
  findMainIndexGo m 0

/-- Run a decoded module: optional initializer, then `main`. -/
def runModule (m : Module) : Except String ProgramResult := do
  let mainIdx ← match findMainIndex m with
    | some i => pure i
    | none => throw "module has no main function"
  let globals := m.globals.map (fun g => defaultForType m g.type)
  let env0 : Env := { globals := globals, out := ByteArray.empty, err := ByteArray.empty }
  let mut env := env0
  if m.hasInit then
    let initRes ← runFn m m.initFunc #[] env
    match initRes.outcome with
    | .trapped code =>
      return {
        exitCode := code
        stdout := initRes.env.out
        stderr := initRes.env.err
        trapped := true
      }
    | .returned _ => env := initRes.env
  let res ← runFn m mainIdx #[] env
  match res.outcome with
  | .trapped code =>
    return {
      exitCode := code
      stdout := res.env.out
      stderr := res.env.err
      trapped := true
    }
  | .returned rv =>
    let code : Nat :=
      match rv with
      | none => 0
      | some (.scalar bits _) => (bits &&& 0xff).toNat
      | some (.str _ _) => 0
      | some (.arr _ _) => 0
    return {
      exitCode := UInt8.ofNat code
      stdout := res.env.out
      stderr := res.env.err
      trapped := false
    }

/-- Decode and execute an ir-json payload in one pure step (useful for tests). -/
def runJson (input : String) : Except String ProgramResult := do
  let m ← parseModule input
  runModule m

/-! ## CLI -/

partial def readStdinAll : IO ByteArray := do
  let stdin ← IO.getStdin
  let rec loop (acc : ByteArray) : IO ByteArray := do
    let chunk ← stdin.read 65536
    if chunk.isEmpty then pure acc
    else loop (acc ++ chunk)
  loop ByteArray.empty

def parseArgs : List String → Except String (Option String)
  | [] => .ok none
  | "--exit-code-file" :: path :: rest =>
    match parseArgs rest with
    | .error e => .error e
    | .ok none => .ok (some path)
    | .ok (some _) => .error "--exit-code-file specified more than once"
  | ["--exit-code-file"] => .error "--exit-code-file requires a path"
  | arg :: _ => .error s!"unknown argument '{arg}'"

private def writeCodeFile (path? : Option String) (code : UInt8) : IO Unit := do
  match path? with
  | none => pure ()
  | some path => IO.FS.writeFile path (toString code.toNat ++ "\n")

private def cliError (msg : String) (codeFile? : Option String) : IO α := do
  IO.eprintln s!"lang-interp: error: {msg}"
  writeCodeFile codeFile? 125
  let stderr ← IO.getStderr
  stderr.flush
  IO.Process.exit 125

private def runCli (codeFile? : Option String) : IO Unit := do
  let inputBytes ← readStdinAll
  let input ← match String.fromUTF8? inputBytes with
    | some s => pure s
    | none => cliError "stdin is not valid UTF-8 JSON" codeFile?
  let result ← match runJson input with
    | .ok r => pure r
    | .error e => cliError e codeFile?
  let stdout ← IO.getStdout
  let stderr ← IO.getStderr
  stdout.write result.stdout
  stdout.flush
  stderr.write result.stderr
  stderr.flush
  writeCodeFile codeFile? result.exitCode
  IO.Process.exit result.exitCode

def cli (args : List String) : IO Unit := do
  match parseArgs args with
  | .error e => cliError e none
  | .ok codeFile? => runCli codeFile?

end Lore.Interp

def main (args : List String) : IO Unit := Lore.Interp.cli args

/-! ## Unit checks (compiled/evaluated by `lean Interp.lean`) -/

private def isOkBits (e : Except String Lore.Interp.Calc) (want : UInt64) : Bool :=
  match e with
  | .ok (.ok bits) => bits == want
  | _ => false

private def isTrapCode (e : Except String Lore.Interp.Calc) (want : UInt8) : Bool :=
  match e with
  | .ok (.trap code _) => code == want
  | _ => false

private def isOkBytes (e : Except String ByteArray) (want : ByteArray) : Bool :=
  match e with
  | .ok bytes => Lore.Interp.compareBytes bytes want == 0
  | _ => false

#guard Lore.Interp.compareBytes "abc".toUTF8 "abd".toUTF8 < 0
#guard Lore.Interp.compareBytes "abc".toUTF8 "abc".toUTF8 == 0
#guard Lore.Interp.compareBytes "ab".toUTF8 "abc".toUTF8 < 0
#guard Lore.Interp.truncDiv (-7) 2 == -3
#guard Lore.Interp.truncRem (-7) 2 == -1
#guard Lore.Interp.truncDiv 7 (-2) == -3
#guard Lore.Interp.truncRem 7 (-2) == 1
#guard Lore.Interp.bitsToSigned 32 (Lore.Interp.intToBits (-5)) == -5
#guard Lore.Interp.bitsToSigned 64 (Lore.Interp.intToBits (-5)) == -5
#guard isTrapCode (Lore.Interp.evalArith .i32 .div 0x80000000 0xffffffffffffffff) 101
#guard isTrapCode (Lore.Interp.evalArith .i32 .add 0x7fffffff 1) 101
#guard isOkBits (Lore.Interp.evalArith .u32 .add 0xffffffff 1) 0
#guard isOkBits (Lore.Interp.evalArith .i64 .sub 0 1) 0xffffffffffffffff
#guard isOkBits (Lore.Interp.evalArith .i32 .shr 0xfffffff0 4) 0xffffffffffffffff
#guard isOkBits (Lore.Interp.evalArith .u32 .shr 0xfffffff0 4) 0x0fffffff
#guard isOkBits (Lore.Interp.evalArith .u32 .shl 0x80000000 1) 0
#guard isOkBits (Lore.Interp.evalArith .i64 .div
  (Lore.Interp.intToBits (-7)) 2) (Lore.Interp.intToBits (-3))
#guard isOkBits (Lore.Interp.evalArith .i64 .mod
  (Lore.Interp.intToBits (-7)) 2) (Lore.Interp.intToBits (-1))
#guard isOkBytes (Lore.Interp.decodeHex "610a") ("a\n".toUTF8)
#guard isTrapCode (Lore.Interp.evalCast (default : Lore.IrJson.Module) 3 5 5 9
  (Lore.Interp.intToBits (-1))) 101
#guard isOkBits (Lore.Interp.evalCast (default : Lore.IrJson.Module) 5 8 5 9
  (Lore.Interp.intToBits 4000000000)) 4000000000
