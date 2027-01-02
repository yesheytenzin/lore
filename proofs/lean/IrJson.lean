import Lean

namespace Lore.IrJson

open Lean

inductive TypeKind where
  | void
  | bool
  | i32
  | i64
  | u32
  | u64
  | f64
  | str
  | array
  | struct
  | enum
  deriving DecidableEq, Repr, Inhabited

inductive Opcode where
  | nop | label
  | pushI32 | pushI64 | pushU32 | pushU64 | pushBool | pushF64 | pushStr
  | fnAddr
  | loadLocal | storeLocal | loadGlobal | storeGlobal
  | arrayNew | arrayGet | arraySet | strLen | strGet | cast
  | neg | not | bitnot
  | add | sub | mul | div | mod | bitand | bitor | bitxor | shl | shr
  | eq | ne | lt | le | gt | ge
  | dup | pop | jmp | jz | jnz | call | callBuiltin | ret
  | structNew | structGet | structSet | enumNew | enumTag | enumPayload
  | boxNew | boxGet | boxSet | boxFree
  | laddrLocal | laddrGlobal | lfieldAddr | larrayAddr | ptrLoad | ptrStore
  | viewNew | viewGet | viewSet | viewTarget | viewIndexAddr | viewIndexGet
  | viewIndexSet
  deriving DecidableEq, Repr, Inhabited

private def decodeTypeKind (n : Nat) : Except String TypeKind :=
  match n with
  | 0 => .ok .void
  | 1 => .ok .bool
  | 2 => .ok .i32
  | 3 => .ok .i64
  | 4 => .ok .u32
  | 5 => .ok .u64
  | 6 => .ok .f64
  | 7 => .ok .str
  | 8 => .ok .array
  | 9 => .ok .struct
  | 10 => .ok .enum
  | _ => .error s!"unknown type kind {n}"

private def typeKindTag : TypeKind → Nat
  | .void => 0
  | .bool => 1
  | .i32 => 2
  | .i64 => 3
  | .u32 => 4
  | .u64 => 5
  | .f64 => 6
  | .str => 7
  | .array => 8
  | .struct => 9
  | .enum => 10

private def decodeOpcode (n : Nat) : Except String Opcode :=
  match n with
  | 0 => .ok .nop
  | 1 => .ok .label
  | 2 => .ok .pushI32
  | 3 => .ok .pushI64
  | 4 => .ok .pushU32
  | 5 => .ok .pushU64
  | 6 => .ok .pushBool
  | 7 => .ok .pushF64
  | 8 => .ok .pushStr
  | 9 => .ok .fnAddr
  | 10 => .ok .loadLocal
  | 11 => .ok .storeLocal
  | 12 => .ok .loadGlobal
  | 13 => .ok .storeGlobal
  | 14 => .ok .arrayNew
  | 15 => .ok .arrayGet
  | 16 => .ok .arraySet
  | 17 => .ok .strLen
  | 18 => .ok .strGet
  | 19 => .ok .cast
  | 20 => .ok .neg
  | 21 => .ok .not
  | 22 => .ok .bitnot
  | 23 => .ok .add
  | 24 => .ok .sub
  | 25 => .ok .mul
  | 26 => .ok .div
  | 27 => .ok .mod
  | 28 => .ok .bitand
  | 29 => .ok .bitor
  | 30 => .ok .bitxor
  | 31 => .ok .shl
  | 32 => .ok .shr
  | 33 => .ok .eq
  | 34 => .ok .ne
  | 35 => .ok .lt
  | 36 => .ok .le
  | 37 => .ok .gt
  | 38 => .ok .ge
  | 39 => .ok .dup
  | 40 => .ok .pop
  | 41 => .ok .jmp
  | 42 => .ok .jz
  | 43 => .ok .jnz
  | 44 => .ok .call
  | 45 => .ok .callBuiltin
  | 46 => .ok .ret
  | 47 => .ok .structNew
  | 48 => .ok .structGet
  | 49 => .ok .structSet
  | 50 => .ok .enumNew
  | 51 => .ok .enumTag
  | 52 => .ok .enumPayload
  | 53 => .ok .boxNew
  | 54 => .ok .boxGet
  | 55 => .ok .boxSet
  | 56 => .ok .boxFree
  | 57 => .ok .laddrLocal
  | 58 => .ok .laddrGlobal
  | 59 => .ok .lfieldAddr
  | 60 => .ok .larrayAddr
  | 61 => .ok .ptrLoad
  | 62 => .ok .ptrStore
  | 63 => .ok .viewNew
  | 64 => .ok .viewGet
  | 65 => .ok .viewSet
  | 66 => .ok .viewTarget
  | 67 => .ok .viewIndexAddr
  | 68 => .ok .viewIndexGet
  | 69 => .ok .viewIndexSet
  | _ => .error s!"unknown instruction opcode {n}"

structure Field where
  name : Option String
  type : Nat
  deriving Repr, Inhabited

structure Variant where
  name : Option String
  payloadTypes : Array Nat
  deriving Repr, Inhabited

structure NativeSlot where
  offset : Nat
  width : Nat
  shift : Nat
  isSigned : Nat
  deriving Repr, Inhabited

structure IrType where
  kind : TypeKind
  elem : Nat
  len : Int
  name : Option String
  fields : Array Field
  variants : Array Variant
  enumPacking : Nat
  enumPayloadBits : Nat
  layoutValid : Nat
  layoutSize : Nat
  layoutAlign : Nat
  layoutStride : Nat
  fieldOffsets : Array Nat
  nativeValid : Nat
  nativeElemWidth : Nat
  nativeWords : Nat
  nativeFields : Array NativeSlot
  deriving Repr, Inhabited

structure IrString where
  len : Nat
  hex : String
  deriving Repr, Inhabited

structure Global where
  name : Option String
  type : Nat
  deriving Repr, Inhabited

structure Local where
  name : Option String
  type : Nat
  deriving Repr, Inhabited

structure Instr where
  op : Opcode
  type : Nat
  a : Nat
  b : Nat
  i64 : Int
  u64 : Nat
  f64Bits : Nat
  line : Nat
  col : Nat
  deriving Repr, Inhabited

structure Function where
  name : Option String
  isExtern : Bool
  retType : Nat
  declLine : Nat
  nLabels : Nat
  params : Array Nat
  locals : Array Local
  instrs : Array Instr
  deriving Repr, Inhabited

structure Module where
  hasInit : Bool
  initFunc : Nat
  sourcePath : Option String
  types : Array IrType
  strings : Array IrString
  globals : Array Global
  functions : Array Function
  deriving Repr, Inhabited

private def getField (j : Json) (key : String) : Except String Json :=
  j.getObjVal? key

private def natField (j : Json) (key : String) : Except String Nat := do
  let value ← getField j key
  Json.getNat? value

private def intField (j : Json) (key : String) : Except String Int := do
  let value ← getField j key
  Json.getInt? value

private def stringField (j : Json) (key : String) : Except String String := do
  let value ← getField j key
  Json.getStr? value

private def boolField (j : Json) (key : String) : Except String Bool := do
  let value ← getField j key
  Json.getBool? value

private def nullableStringField (j : Json) (key : String) :
    Except String (Option String) := do
  let value ← getField j key
  match value with
  | .null => pure none
  | _ => return some (← Json.getStr? value)

private def arrayField (j : Json) (key : String)
    (decode : Json → Except String α) : Except String (Array α) := do
  let value ← getField j key
  let values ← Json.getArr? value
  values.mapM decode

private def natArrayField (j : Json) (key : String) :
    Except String (Array Nat) :=
  arrayField j key Json.getNat?

private def decodeField (j : Json) : Except String Field := do
  return {
    name := (← nullableStringField j "name")
    type := (← natField j "type")
  }

private def decodeVariant (j : Json) : Except String Variant := do
  return {
    name := (← nullableStringField j "name")
    payloadTypes := (← natArrayField j "payload_types")
  }

private def decodeNativeSlot (j : Json) : Except String NativeSlot := do
  return {
    offset := (← natField j "offset")
    width := (← natField j "width")
    shift := (← natField j "shift")
    isSigned := (← natField j "is_signed")
  }

private def decodeType (j : Json) : Except String IrType := do
  return {
    kind := (← natField j "kind" >>= decodeTypeKind)
    elem := (← natField j "elem")
    len := (← intField j "len")
    name := (← nullableStringField j "name")
    fields := (← arrayField j "fields" decodeField)
    variants := (← arrayField j "variants" decodeVariant)
    enumPacking := (← natField j "enum_packing")
    enumPayloadBits := (← natField j "enum_payload_bits")
    layoutValid := (← natField j "layout_valid")
    layoutSize := (← natField j "layout_size")
    layoutAlign := (← natField j "layout_align")
    layoutStride := (← natField j "layout_stride")
    fieldOffsets := (← natArrayField j "field_offsets")
    nativeValid := (← natField j "native_valid")
    nativeElemWidth := (← natField j "native_elem_width")
    nativeWords := (← natField j "native_words")
    nativeFields := (← arrayField j "native_fields" decodeNativeSlot)
  }

private def decodeString (j : Json) : Except String IrString := do
  return {
    len := (← natField j "len")
    hex := (← stringField j "hex")
  }

private def decodeGlobal (j : Json) : Except String Global := do
  return {
    name := (← nullableStringField j "name")
    type := (← natField j "type")
  }

private def decodeLocal (j : Json) : Except String Local := do
  return {
    name := (← nullableStringField j "name")
    type := (← natField j "type")
  }

private def decodeInstr (j : Json) : Except String Instr := do
  return {
    op := (← natField j "op" >>= decodeOpcode)
    type := (← natField j "type")
    a := (← natField j "a")
    b := (← natField j "b")
    i64 := (← intField j "i64")
    u64 := (← natField j "u64")
    f64Bits := (← natField j "f64_bits")
    line := (← natField j "line")
    col := (← natField j "col")
  }

private def decodeFunction (j : Json) : Except String Function := do
  return {
    name := (← nullableStringField j "name")
    isExtern := (← boolField j "is_extern")
    retType := (← natField j "ret_type")
    declLine := (← natField j "decl_line")
    nLabels := (← natField j "n_labels")
    params := (← natArrayField j "params")
    locals := (← arrayField j "locals" decodeLocal)
    instrs := (← arrayField j "instrs" decodeInstr)
  }

private def u32Max : Nat := 4294967295
private def u64Max : Nat := 18446744073709551615
private def i64Min : Int := -9223372036854775808
private def i64Max : Int := 9223372036854775807
private def noIndex : Nat := u32Max
private def builtinCount : Nat := 75

private def checkTypeIndex (types : Array IrType) (index : Nat) :
    Except String Unit := do
  if index >= types.size then
    throw s!"type index {index} is outside the module type table"

private def checkFunctionIndex (functions : Array Function) (index : Nat) :
    Except String Unit := do
  if index >= functions.size then
    throw s!"function index {index} is outside the module function table"

private def checkU32 (label : String) (value : Nat) : Except String Unit := do
  if value > u32Max then
    throw s!"{label} exceeds u32"

private def checkU64 (label : String) (value : Nat) : Except String Unit := do
  if value > u64Max then
    throw s!"{label} exceeds u64"

private def decodeHexNibble (c : Char) : Option Nat :=
  if '0' ≤ c && c ≤ '9' then
    some (c.toNat - '0'.toNat)
  else if 'a' ≤ c && c ≤ 'f' then
    some (c.toNat - 'a'.toNat + 10)
  else if 'A' ≤ c && c ≤ 'F' then
    some (c.toNat - 'A'.toNat + 10)
  else
    none

/-- Decode an even-length hexadecimal byte string into its byte list.
Fail-closed on odd length and non-hex digits. -/
def decodeHex (hex : String) : Except String (List UInt8) :=
  let chars := hex.toList.toArray
  if chars.size % 2 != 0 then
    .error "string hex payload has an odd number of digits"
  else
    let rec go (fuel i : Nat) (acc : List UInt8) : Except String (List UInt8) :=
      match fuel with
      | 0 => .error "string payload is too long to decode"
      | fuel + 1 =>
          if i >= chars.size then
            .ok acc.reverse
          else
            match decodeHexNibble chars[i]!, decodeHexNibble chars[i + 1]! with
            | some hi, some lo =>
                go fuel (i + 2) (UInt8.ofNat (hi * 16 + lo) :: acc)
            | _, _ => .error "string payload contains a non-hex digit"
    go (chars.size + 1) 0 []

private def validateHexString (s : IrString) : Except String Unit := do
  let chars := s.hex.toList.toArray
  if chars.size % 2 != 0 then
    throw "string hex payload has an odd number of digits"
  if s.len != chars.size / 2 then
    throw "string length does not match its hex payload"
  for c in chars do
    if (decodeHexNibble c).isNone then
      throw "string payload contains a non-hex digit"

private def validateModule (m : Module) : Except String Unit := do
  checkU32 "init function index" m.initFunc
  if m.types.size < 8 then
    throw "type table is missing primitive types"
  for i in [:8] do
    if typeKindTag m.types[i]!.kind != i then
      throw s!"primitive type {i} has the wrong kind"
  if m.hasInit then
    checkFunctionIndex m.functions m.initFunc
  for s in m.strings do
    checkU64 "string length" s.len
    validateHexString s
  for t in m.types do
    checkU32 "array element type" t.elem
    checkU64 "type layout size" t.layoutSize
    checkU64 "type layout alignment" t.layoutAlign
    checkU64 "type layout stride" t.layoutStride
    checkU64 "type native words" t.nativeWords
    if t.kind == .array then
      checkTypeIndex m.types t.elem
      if t.len < 0 then
        throw "array type has a negative length"
    if t.enumPacking > 3 then
      throw "unknown enum packing"
    if t.layoutValid > 1 || t.nativeValid > 1 then
      throw "layout-valid flags must be zero or one"
    if t.enumPayloadBits > 255 || t.nativeElemWidth > 255 then
      throw "type metadata exceeds its encoded byte width"
    if t.layoutValid == 1 && t.fieldOffsets.size != t.fields.size then
      throw "field offset count does not match field count"
    if t.nativeValid == 1 && t.nativeFields.size != t.fields.size then
      throw "native field count does not match field count"
    for field in t.fields do
      checkU32 "field type" field.type
      checkTypeIndex m.types field.type
    for variant in t.variants do
      for payloadType in variant.payloadTypes do
        checkU32 "enum payload type" payloadType
        checkTypeIndex m.types payloadType
    for offset in t.fieldOffsets do
      checkU64 "field offset" offset
    for slot in t.nativeFields do
      checkU64 "native field offset" slot.offset
      if slot.width > 255 || slot.shift > 255 || slot.isSigned > 255 then
        throw "native field metadata exceeds its encoded byte width"
  for g in m.globals do
    checkU32 "global type" g.type
    checkTypeIndex m.types g.type
  for fn in m.functions do
    checkU32 "function return type" fn.retType
    checkU32 "function declaration line" fn.declLine
    checkU32 "function label count" fn.nLabels
    checkTypeIndex m.types fn.retType
    if !fn.isExtern && fn.params.size > fn.locals.size then
      throw "function has fewer locals than parameters"
    for i in [:fn.params.size] do
      checkU32 "parameter type" fn.params[i]!
      checkTypeIndex m.types fn.params[i]!
      if !fn.isExtern && fn.params[i]! != fn.locals[i]!.type then
        throw "parameter type does not match its leading local"
    for loc in fn.locals do
      checkU32 "local type" loc.type
      checkTypeIndex m.types loc.type
    for instr in fn.instrs do
      checkU32 "instruction type" instr.type
      checkU32 "instruction operand a" instr.a
      checkU32 "instruction operand b" instr.b
      checkU32 "instruction line" instr.line
      checkU32 "instruction column" instr.col
      if instr.i64 < i64Min || instr.i64 > i64Max then
        throw "instruction i64 operand is outside i64"
      if instr.u64 > u64Max || instr.f64Bits > u64Max then
        throw "instruction unsigned operand is outside u64"
      if instr.type != noIndex then
        checkTypeIndex m.types instr.type
      if instr.op == .pushStr && instr.a >= m.strings.size then
        throw "string instruction index is outside the string table"
      if instr.op == .fnAddr || instr.op == .call then
        checkFunctionIndex m.functions instr.a
      if instr.op == .loadLocal || instr.op == .storeLocal ||
          instr.op == .laddrLocal then
        if instr.a >= fn.locals.size then
          throw "local instruction index is outside the local table"
      if instr.op == .loadGlobal || instr.op == .storeGlobal ||
          instr.op == .laddrGlobal then
        if instr.a >= m.globals.size then
          throw "global instruction index is outside the global table"
      if instr.op == .callBuiltin && instr.a >= builtinCount then
        throw "builtin instruction index is outside the builtin table"
      if instr.op == .label || instr.op == .jmp || instr.op == .jz ||
          instr.op == .jnz then
        if instr.a >= fn.nLabels then
          throw "label instruction index is outside the function label table"

def decodeModule (j : Json) : Except String Module := do
  let schema ← stringField j "schema"
  if schema != "lore-ir" then
    throw s!"unsupported IR schema '{schema}'"
  let version ← natField j "version"
  if version != 1 then
    throw s!"unsupported lore-ir schema version {version}"
  let module : Module := {
    hasInit := (← boolField j "has_init")
    initFunc := (← natField j "init_func")
    sourcePath := (← nullableStringField j "source_path")
    types := (← arrayField j "types" decodeType)
    strings := (← arrayField j "strings" decodeString)
    globals := (← arrayField j "globals" decodeGlobal)
    functions := (← arrayField j "functions" decodeFunction)
  }
  validateModule module
  return module

def parseModule (input : String) : Except String Module := do
  let json ← Json.parse input
  decodeModule json

def run : IO Unit := do
  let stdin ← IO.getStdin
  let input ← stdin.getLine
  match parseModule input with
  | .ok _ => pure ()
  | .error message => throw (IO.userError message)

end Lore.IrJson

def runCli : IO Unit := Lore.IrJson.run

def rejectsInvalidVersion : Bool :=
  match Lore.IrJson.parseModule "{\"schema\":\"lore-ir\",\"version\":2}" with
  | .error _ => true
  | .ok _ => false

def rejectsMalformedJson : Bool :=
  match Lore.IrJson.parseModule "{" with
  | .error _ => true
  | .ok _ => false

#guard rejectsInvalidVersion
#guard rejectsMalformedJson
