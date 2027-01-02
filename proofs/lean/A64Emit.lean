import IrJson

namespace Lore.A64Emit

open Lore.IrJson

private def joinLines (xs : List String) : String :=
  String.intercalate "\n" xs ++ "\n"

private def hexDigit (n : Nat) : Char :=
  if n < 10 then Char.ofNat ('0'.toNat + n)
  else Char.ofNat ('a'.toNat + (n - 10))

private partial def natToHexLoop (x : Nat) (acc : List Char) : List Char :=
  if x == 0 then acc
  else natToHexLoop (x / 16) (hexDigit (x % 16) :: acc)

private def natToHex (n : Nat) : String :=
  if n == 0 then "0"
  else String.mk (natToHexLoop n [])

private def u32Mod : Nat := 4294967296
private def u64Mod : Nat := 18446744073709551616
private def i32Sign : Nat := 2147483648
private def i32SignExtendAdd : Nat := 18446744069414584320 -- 0xffffffff00000000
private def noIndex : Nat := 4294967295

private def u64Hex (n : Nat) : String :=
  "0x" ++ natToHex (n % u64Mod)

private def i64Bits (v : Int) : Nat :=
  Int.toNat ((v + (u64Mod : Int)) % (u64Mod : Int))

private def hexValue (c : Char) : Option Nat :=
  if '0' ≤ c && c ≤ '9' then some (c.toNat - '0'.toNat)
  else if 'a' ≤ c && c ≤ 'f' then some (c.toNat - 'a'.toNat + 10)
  else if 'A' ≤ c && c ≤ 'F' then some (c.toNat - 'A'.toNat + 10)
  else none

private def decodeHexBytes (hex : String) : Except String (List Nat) := do
  let rec go (cs : List Char) (acc : List Nat) : Except String (List Nat) :=
    match cs with
    | [] => pure acc.reverse
    | a :: b :: rest => do
      let va ← match hexValue a with
        | some v => pure v
        | none => throw s!"invalid hex digit '{a}'"
      let vb ← match hexValue b with
        | some v => pure v
        | none => throw s!"invalid hex digit '{b}'"
      go rest ((va * 16 + vb) :: acc)
    | [_] => throw "odd-length hex string payload"
  go hex.toList []

private def kindName : TypeKind → String
  | .void => "void"
  | .bool => "bool"
  | .i32 => "i32"
  | .i64 => "i64"
  | .u32 => "u32"
  | .u64 => "u64"
  | .f64 => "f64"
  | .str => "str"
  | .array => "array"
  | .struct => "struct"
  | .enum => "enum"

private def isIntegerKind : TypeKind → Bool
  | .i32 | .i64 | .u32 | .u64 => true
  | _ => false

private def isSignedKind : TypeKind → Bool
  | .i32 | .i64 => true
  | _ => false

private def is64Kind : TypeKind → Bool
  | .i64 | .u64 => true
  | _ => false

private def kindAt (m : Module) (idx : Nat) : Except String TypeKind := do
  match m.types.get? idx with
  | some t => pure t.kind
  | none => throw s!"type index {idx} is outside the type table"

private def validateSupportedKind (k : TypeKind) (what : String) :
    Except String Unit :=
  match k with
  | .void | .bool | .i32 | .i64 | .u32 | .u64 | .str => pure ()
  | _ => throw s!"unsupported type {kindName k} in {what}"

private def sanitizeIdent (s : String) : String :=
  let keep (c : Char) : Bool :=
    ('a' ≤ c && c ≤ 'z') || ('A' ≤ c && c ≤ 'Z') ||
    ('0' ≤ c && c ≤ '9') || c == '_'
  let cs := s.toList.filter keep
  let out := String.mk cs
  if out.isEmpty then "f" else out

private def fnSymbol (fi : Nat) (fn : Function) : String :=
  if fn.isExtern then
    match fn.name with
    | some n => n
    | none => s!"lore_extern_{fi}"
  else
    let base := match fn.name with
      | some n => sanitizeIdent n
      | none => "f"
    s!"lore_fn_{fi}_{base}"

private def labelName (fi : Nat) (label : Nat) : String :=
  s!".Llore_a64_fn_{fi}_lbl_{label}"

private def wreg (x : String) : String :=
  match x.toList with
  | 'x' :: rest => "w" ++ String.mk rest
  | _ => x

private def movImm (reg : String) (v : Nat) : String := Id.run do
  let v := v % u64Mod
  let c0 := v % 65536
  let c1 := (v / 65536) % 65536
  let c2 := (v / 4294967296) % 65536
  let c3 := (v / 281474976710656) % 65536
  let mut out := s!"\tmovz {reg}, #0x{natToHex c0}\n"
  if c1 != 0 then
    out := out ++ s!"\tmovk {reg}, #0x{natToHex c1}, lsl #16\n"
  if c2 != 0 then
    out := out ++ s!"\tmovk {reg}, #0x{natToHex c2}, lsl #32\n"
  if c3 != 0 then
    out := out ++ s!"\tmovk {reg}, #0x{natToHex c3}, lsl #48\n"
  return out

private def pushReg (reg : String) : String :=
  s!"\tstr {reg}, [sp, #-16]!\n"

private def popReg (reg : String) : String :=
  s!"\tldr {reg}, [sp], #16\n"

private def pushImm (v : Nat) : String :=
  movImm "x9" v ++ pushReg "x9"

private def loadAddr (reg : String) (sym : String) : String :=
  s!"\tadrp {reg}, {sym}\n\tadd {reg}, {reg}, :lo12:{sym}\n"

private def canonicalize (kind : TypeKind) (x : String) : String :=
  match kind with
  | .i32 => s!"\tsxtw {x}, {wreg x}\n"
  | .u32 => s!"\tmov {wreg x}, {wreg x}\n"
  | _ => ""

private def requireInteger (kind : TypeKind) (what : String) :
    Except String Unit :=
  if isIntegerKind kind then pure ()
  else throw s!"{what} requires an integer type, got {kindName kind}"

private def slotOffset (idx : Nat) : Nat := 8 * (idx + 1)

private def loadSlot (dst : String) (idx : Nat) : String :=
  let off := slotOffset idx
  if off <= 256 then
    s!"\tldur {dst}, [x29, #-{off}]\n"
  else
    movImm "x16" off ++ "\tsub x16, x29, x16\n" ++
      s!"\tldr {dst}, [x16]\n"

private def storeSlot (src : String) (idx : Nat) : String :=
  let off := slotOffset idx
  if off <= 256 then
    s!"\tstur {src}, [x29, #-{off}]\n"
  else
    movImm "x16" off ++ "\tsub x16, x29, x16\n" ++
      s!"\tstr {src}, [x16]\n"

private def subSp (amount : Nat) : String :=
  if amount == 0 then ""
  else if amount <= 4095 then s!"\tsub sp, sp, #{amount}\n"
  else movImm "x16" amount ++ "\tsub sp, sp, x16\n"

private def invertCond : String → String
  | "eq" => "ne"
  | "ne" => "eq"
  | "vs" => "vc"
  | "vc" => "vs"
  | "mi" => "pl"
  | "pl" => "mi"
  | "lo" => "hs"
  | "hs" => "lo"
  | "ls" => "hi"
  | "hi" => "ls"
  | "lt" => "ge"
  | "ge" => "lt"
  | "le" => "gt"
  | "gt" => "le"
  | c => c

private def branchTrap (cond : String) (trapSym : String)
    (fi idx tag : Nat) : String :=
  let skip := s!".Llore_a64_skip_{fi}_{idx}_{tag}"
  s!"\tb.{invertCond cond} {skip}\n\tb {trapSym}\n{skip}:\n"

private def emitAddSubMul (op : Opcode) (kind : TypeKind)
    (fi idx : Nat) : Except String String := do
  requireInteger kind "integer arithmetic"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let pre := popReg "x10" ++ popReg "x9"
  match op with
  | .add =>
    if is64 && signed then
      pure <| pre ++ "\tadds x11, x9, x10\n" ++
        branchTrap "vs" "lore_rt_trap_overflow" fi idx 0 ++ pushReg "x11"
    else if is64 then
      pure <| pre ++ "\tadd x11, x9, x10\n" ++ pushReg "x11"
    else if signed then
      pure <| pre ++ "\tadds w11, w9, w10\n" ++
        branchTrap "vs" "lore_rt_trap_overflow" fi idx 0 ++
        "\tsxtw x11, w11\n" ++ pushReg "x11"
    else
      pure <| pre ++ "\tadd w11, w9, w10\n" ++ pushReg "x11"
  | .sub =>
    if is64 && signed then
      pure <| pre ++ "\tsubs x11, x9, x10\n" ++
        branchTrap "vs" "lore_rt_trap_overflow" fi idx 0 ++ pushReg "x11"
    else if is64 then
      pure <| pre ++ "\tsub x11, x9, x10\n" ++ pushReg "x11"
    else if signed then
      pure <| pre ++ "\tsubs w11, w9, w10\n" ++
        branchTrap "vs" "lore_rt_trap_overflow" fi idx 0 ++
        "\tsxtw x11, w11\n" ++ pushReg "x11"
    else
      pure <| pre ++ "\tsub w11, w9, w10\n" ++ pushReg "x11"
  | .mul =>
    if is64 && signed then
      pure <| pre ++
        "\tmul x11, x9, x10\n\tsmulh x12, x9, x10\n" ++
        "\tasr x13, x11, #63\n\tcmp x12, x13\n" ++
        branchTrap "ne" "lore_rt_trap_overflow" fi idx 0 ++ pushReg "x11"
    else if is64 then
      pure <| pre ++ "\tmul x11, x9, x10\n" ++ pushReg "x11"
    else if signed then
      pure <| pre ++
        "\tmul x11, x9, x10\n\tsxtw x12, w11\n\tcmp x12, x11\n" ++
        branchTrap "ne" "lore_rt_trap_overflow" fi idx 0 ++
        "\tmov x11, x12\n" ++ pushReg "x11"
    else
      pure <| pre ++ "\tmul w11, w9, w10\n" ++ pushReg "x11"
  | _ => throw "internal error: not an add/sub/mul opcode"

private def emitNeg (kind : TypeKind) (fi idx : Nat) :
    Except String String := do
  requireInteger kind "neg"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let pre := popReg "x9"
  if signed then
    if is64 then
      pure <| pre ++ movImm "x12" 9223372036854775808 ++
        "\tcmp x9, x12\n" ++
        branchTrap "eq" "lore_rt_trap_overflow" fi idx 0 ++
        "\tneg x11, x9\n" ++ pushReg "x11"
    else
      pure <| pre ++ movImm "x12" 2147483648 ++
        "\tcmp w9, w12\n" ++
        branchTrap "eq" "lore_rt_trap_overflow" fi idx 0 ++
        "\tneg w11, w9\n\tsxtw x11, w11\n" ++ pushReg "x11"
  else
    let ins := if is64 then "\tneg x11, x9\n" else "\tneg w11, w9\n"
    pure <| pre ++ ins ++ canonicalize kind "x11" ++ pushReg "x11"

private def emitBitNot (kind : TypeKind) : Except String String := do
  requireInteger kind "bitnot"
  let is64 := is64Kind kind
  let ins := if is64 then "\tmvn x11, x9\n" else "\tmvn w11, w9\n"
  pure <| popReg "x9" ++ ins ++ canonicalize kind "x11" ++ pushReg "x11"

private def emitDivMod (op : Opcode) (kind : TypeKind)
    (fi idx : Nat) : Except String String := do
  requireInteger kind "div/mod"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let okLabel := s!".Llore_a64_div_ok_{fi}_{idx}"
  let mut out := popReg "x10" ++ popReg "x9"
  out := out ++ "\tcmp x10, #0\n" ++
    branchTrap "eq" "lore_rt_trap_divzero" fi idx 0
  if signed then
    if is64 then
      out := out ++ movImm "x12" 9223372036854775808
      out := out ++ "\tcmp x9, x12\n\tb.ne " ++ okLabel ++ "\n"
      out := out ++ "\tcmn x10, #1\n" ++
        branchTrap "eq" "lore_rt_trap_overflow" fi idx 1
      out := out ++ okLabel ++ ":\n"
      if op == .mod then
        out := out ++ "\tsdiv x12, x9, x10\n" ++
          "\tmsub x11, x12, x10, x9\n" ++ pushReg "x11"
      else
        out := out ++ "\tsdiv x11, x9, x10\n" ++ pushReg "x11"
    else
      out := out ++ movImm "x12" 2147483648
      out := out ++ "\tcmp w9, w12\n\tb.ne " ++ okLabel ++ "\n"
      out := out ++ "\tcmn w10, #1\n" ++
        branchTrap "eq" "lore_rt_trap_overflow" fi idx 1
      out := out ++ okLabel ++ ":\n"
      if op == .mod then
        out := out ++ "\tsdiv w12, w9, w10\n" ++
          "\tmsub w11, w12, w10, w9\n\tsxtw x11, w11\n" ++ pushReg "x11"
      else
        out := out ++ "\tsdiv w12, w9, w10\n\tsxtw x11, w12\n" ++
          pushReg "x11"
  else
    if is64 then
      if op == .mod then
        out := out ++ "\tudiv x12, x9, x10\n" ++
          "\tmsub x11, x12, x10, x9\n" ++ pushReg "x11"
      else
        out := out ++ "\tudiv x11, x9, x10\n" ++ pushReg "x11"
    else
      if op == .mod then
        out := out ++ "\tudiv w12, w9, w10\n" ++
          "\tmsub w11, w12, w10, w9\n" ++ pushReg "x11"
      else
        out := out ++ "\tudiv w11, w9, w10\n" ++ pushReg "x11"
  pure out

private def emitBitwiseShift (op : Opcode) (kind : TypeKind) :
    Except String String := do
  requireInteger kind "bitwise/shift operation"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let pre := popReg "x10" ++ popReg "x9"
  let body ← match op with
    | .bitand =>
      let i := if is64 then "\tand x11, x9, x10\n"
        else "\tand w11, w9, w10\n"
      pure (i ++ canonicalize kind "x11")
    | .bitor =>
      let i := if is64 then "\torr x11, x9, x10\n"
        else "\torr w11, w9, w10\n"
      pure (i ++ canonicalize kind "x11")
    | .bitxor =>
      let i := if is64 then "\teor x11, x9, x10\n"
        else "\teor w11, w9, w10\n"
      pure (i ++ canonicalize kind "x11")
    | .shl =>
      let mask := if is64 then "\tand x10, x10, #63\n"
        else "\tand x10, x10, #31\n"
      let i := if is64 then "\tlsl x11, x9, x10\n"
        else "\tlsl w11, w9, w10\n"
      pure (mask ++ i ++ canonicalize kind "x11")
    | .shr =>
      let mask := if is64 then "\tand x10, x10, #63\n"
        else "\tand x10, x10, #31\n"
      let i :=
        if is64 then
          if signed then "\tasr x11, x9, x10\n"
          else "\tlsr x11, x9, x10\n"
        else
          if signed then "\tasr w11, w9, w10\n"
          else "\tlsr w11, w9, w10\n"
      pure (mask ++ i ++ canonicalize kind "x11")
    | _ => throw "internal error: not a bitwise/shift opcode"
  pure (pre ++ body ++ pushReg "x11")

private def unsignedCond (op : Opcode) : Except String String :=
  match op with
  | .eq => pure "eq"
  | .ne => pure "ne"
  | .lt => pure "lo"
  | .le => pure "ls"
  | .gt => pure "hi"
  | .ge => pure "hs"
  | _ => throw "internal error: not a comparison opcode"

private def signedCond (op : Opcode) : Except String String :=
  match op with
  | .eq => pure "eq"
  | .ne => pure "ne"
  | .lt => pure "lt"
  | .le => pure "le"
  | .gt => pure "gt"
  | .ge => pure "ge"
  | _ => throw "internal error: not a comparison opcode"

private def emitCompare (op : Opcode) (kind : TypeKind) :
    Except String String := do
  if kind == .str then
    let pre := popReg "x1" ++ popReg "x0"
    if op == .eq || op == .ne then
      let inv := if op == .ne then "\teor x0, x0, #1\n" else ""
      pure <| pre ++ "\tbl lore_rt_str_eq\n" ++ inv ++ pushReg "x0"
    else
      let cc ← signedCond op
      pure <| pre ++ "\tbl lore_rt_str_cmp\n\tcmp x0, #0\n" ++
        s!"\tcset x0, {cc}\n" ++ pushReg "x0"
  else if kind == .bool then
    if op != .eq && op != .ne then
      throw s!"bool comparison only supports eq/ne, got {repr op}"
    let cc ← unsignedCond op
    pure <| popReg "x10" ++ popReg "x9" ++
      s!"\tcmp w9, w10\n\tcset x9, {cc}\n" ++ pushReg "x9"
  else if isIntegerKind kind then
    let cc ← if isSignedKind kind then signedCond op else unsignedCond op
    pure <| popReg "x10" ++ popReg "x9" ++
      s!"\tcmp x9, x10\n\tcset x9, {cc}\n" ++ pushReg "x9"
  else
    throw s!"comparison is unsupported for type {kindName kind}"

private def expectArity (name : String) (got want : Nat) :
    Except String Unit :=
  if got != want then
    throw s!"builtin {name} expects {want} argument(s), got {got}"
  else pure ()

private def builtinCall (fi idx id argc : Nat) : Except String String := do
  match id with
  | 0 => do
    expectArity "print_str" argc 1
    pure <| popReg "x0" ++ "\tbl lore_rt_print_str\n"
  | 1 => do
    expectArity "print_i32" argc 1
    pure <| popReg "x0" ++ "\tbl lore_rt_print_i32\n"
  | 2 => do
    expectArity "print_i64" argc 1
    pure <| popReg "x0" ++ "\tbl lore_rt_print_i64\n"
  | 3 => do
    expectArity "print_u32" argc 1
    pure <| popReg "x0" ++ "\tbl lore_rt_print_u32\n"
  | 4 => do
    expectArity "print_u64" argc 1
    pure <| popReg "x0" ++ "\tbl lore_rt_print_u64\n"
  | 5 => do
    expectArity "print_bool" argc 1
    pure <| popReg "x0" ++ "\tbl lore_rt_print_bool\n"
  | 6 => do
    expectArity "print_nl" argc 0
    pure "\tbl lore_rt_print_nl\n"
  | 7 => do
    expectArity "eprint_str" argc 1
    pure <| popReg "x0" ++ "\tbl lore_rt_eprint_str\n"
  | 8 => do
    expectArity "eprint_nl" argc 0
    pure "\tbl lore_rt_eprint_nl\n"
  | 9 => do
    expectArity "assert" argc 1
    pure <| popReg "x9" ++ "\tcmp x9, #0\n" ++
      branchTrap "eq" "lore_rt_trap_assert" fi idx 0
  | 10 => do
    expectArity "str_len" argc 1
    pure <| popReg "x0" ++ "\tbl lore_rt_str_len\n" ++ pushReg "x0"
  | 65 => do
    expectArity "contract" argc 1
    pure <| popReg "x9" ++ "\tcmp x9, #0\n" ++
      branchTrap "eq" "lore_rt_trap_contract" fi idx 1
  | _ => throw s!"unsupported CALL_BUILTIN id {id} (argc {argc})"

private def emitCall (m : Module) (ins : Instr) : Except String String := do
  let callee ← match m.functions.get? ins.a with
    | some f => pure f
    | none => throw s!"call target {ins.a} is outside the function table"
  let n := callee.params.size
  if n > 8 then
    throw s!"call to function with {n} parameters is unsupported (max 8 in Lean aarch64 slice)"
  let sym := fnSymbol ins.a callee
  let mut out := ""
  for j in [:n] do
    let k := n - 1 - j
    out := out ++ popReg s!"x{k}"
  out := out ++ s!"\tbl {sym}\n"
  let retKind ← kindAt m callee.retType
  if retKind != .void then
    out := out ++ pushReg "x0"
  pure out

private def restoreEpilogue : String :=
  "\tmov sp, x29\n\tldp x29, x30, [sp], #16\n\tret\n"

private def emitInstr (m : Module) (fi : Nat) (fn : Function) (idx : Nat)
    (ins : Instr) : Except String String := do
  match ins.op with
  | .nop => pure ""
  | .label => pure s!"{labelName fi ins.a}:\n"
  | .pushI32 =>
    let lo := i64Bits ins.i64 % u32Mod
    let v := if lo >= i32Sign then lo + i32SignExtendAdd else lo
    pure (pushImm v)
  | .pushI64 => pure (pushImm (i64Bits ins.i64))
  | .pushU32 => pure (pushImm (ins.u64 % u32Mod))
  | .pushU64 => pure (pushImm (ins.u64 % u64Mod))
  | .pushBool => pure (pushImm (if ins.u64 != 0 then 1 else 0))
  | .pushStr =>
    pure <| loadAddr "x9" s!"lore_str_desc_{ins.a}" ++ pushReg "x9"
  | .loadLocal =>
    if ins.a >= fn.locals.size then
      throw s!"load_local index {ins.a} out of range"
    pure <| loadSlot "x9" ins.a ++ pushReg "x9"
  | .storeLocal =>
    if ins.a >= fn.locals.size then
      throw s!"store_local index {ins.a} out of range"
    pure <| popReg "x9" ++ storeSlot "x9" ins.a
  | .loadGlobal =>
    if ins.a >= m.globals.size then
      throw s!"load_global index {ins.a} out of range"
    pure <| loadAddr "x10" s!"lore_global_{ins.a}" ++
      "\tldr x9, [x10]\n" ++ pushReg "x9"
  | .storeGlobal =>
    if ins.a >= m.globals.size then
      throw s!"store_global index {ins.a} out of range"
    pure <| popReg "x9" ++ loadAddr "x10" s!"lore_global_{ins.a}" ++
      "\tstr x9, [x10]\n"
  | .dup => pure "\tldr x9, [sp]\n\tstr x9, [sp, #-16]!\n"
  | .pop => pure "\tadd sp, sp, #16\n"
  | .add | .sub | .mul =>
    let k ← kindAt m ins.type
    emitAddSubMul ins.op k fi idx
  | .div | .mod =>
    let k ← kindAt m ins.type
    emitDivMod ins.op k fi idx
  | .neg =>
    let k ← kindAt m ins.type
    emitNeg k fi idx
  | .not =>
    let k ← kindAt m ins.type
    if k != .bool then throw s!"not requires bool, got {kindName k}"
    pure <| popReg "x9" ++ "\teor x11, x9, #1\n" ++ pushReg "x11"
  | .bitnot =>
    let k ← kindAt m ins.type
    emitBitNot k
  | .bitand | .bitor | .bitxor | .shl | .shr =>
    let k ← kindAt m ins.type
    emitBitwiseShift ins.op k
  | .eq | .ne | .lt | .le | .gt | .ge =>
    let k ← kindAt m ins.type
    emitCompare ins.op k
  | .jmp => pure s!"\tb {labelName fi ins.a}\n"
  | .jz =>
    pure <| popReg "x9" ++ s!"\tcmp x9, #0\n\tb.eq {labelName fi ins.a}\n"
  | .jnz =>
    pure <| popReg "x9" ++ s!"\tcmp x9, #0\n\tb.ne {labelName fi ins.a}\n"
  | .call => emitCall m ins
  | .callBuiltin => builtinCall fi idx ins.a ins.b
  | .ret =>
    let k ← kindAt m ins.type
    if k == .void then
      pure restoreEpilogue
    else
      pure <| popReg "x0" ++ restoreEpilogue
  | .strLen =>
    pure <| popReg "x0" ++ "\tbl lore_rt_str_len\n" ++ pushReg "x0"
  | .fnAddr =>
    let callee ← match m.functions.get? ins.a with
      | some f => pure f
      | none => throw s!"fn_addr target {ins.a} is outside the function table"
    pure <| loadAddr "x9" (fnSymbol ins.a callee) ++ pushReg "x9"
  | other =>
    throw s!"unsupported IR instruction {repr other} (line {ins.line}:{ins.col})"

private def emitFunction (m : Module) (fi : Nat) (fn : Function) :
    Except String String := do
  if fn.isExtern then pure "" else do
    if fn.params.size > 8 then
      throw s!"function {fnSymbol fi fn} has {fn.params.size} parameters (max 8 in Lean aarch64 slice)"
    let sym := fnSymbol fi fn
    let nLocals := fn.locals.size
    let frameSize := ((nLocals * 8 + 15) / 16) * 16
    let mut out := ""
    out := out ++ s!"\t.p2align 4\n\t.type {sym}, @function\n{sym}:\n"
    out := out ++ "\tstp x29, x30, [sp, #-16]!\n\tmov x29, sp\n"
    out := out ++ subSp frameSize
    for k in [:fn.params.size] do
      out := out ++ storeSlot s!"x{k}" k
    let mut idx := 0
    for ins in fn.instrs do
      let chunk ← match emitInstr m fi fn idx ins with
        | .ok s => pure s
        | .error e => throw s!"in function {sym} (IR instruction {idx}): {e}"
      out := out ++ chunk
      idx := idx + 1
    let retKind ← kindAt m fn.retType
    if retKind != .void then
      out := out ++ "\tmov x0, #0\n"
    out := out ++ restoreEpilogue
    pure out

private def emitDataSections (m : Module) : Except String String := do
  let mut ro := "\t.section .rodata\n"
  for i in [:m.strings.size] do
    let str := m.strings[i]!
    let bytes ← match decodeHexBytes str.hex with
      | .ok b => pure b
      | .error e => throw s!"string {i}: {e}"
    ro := ro ++ s!"\t.p2align 3\nlore_str_data_{i}:\n"
    if bytes.isEmpty then
      ro := ro ++ "\t.byte 0\n"
    else
      let parts := bytes.map (fun b => s!"0x{natToHex b}")
      ro := ro ++ s!"\t.byte {String.intercalate ", " parts}\n"
  let mut desc := "\t.section .data\n"
  for i in [:m.strings.size] do
    let str := m.strings[i]!
    desc := desc ++ s!"\t.p2align 3\nlore_str_desc_{i}:\n" ++
      s!"\t.quad lore_str_data_{i}\n\t.quad {str.len}\n"
  let mut bss := "\t.section .bss\n"
  for i in [:m.globals.size] do
    bss := bss ++ s!"\t.p2align 3\nlore_global_{i}:\n\t.zero 8\n"
  pure (ro ++ desc ++ bss)

private def findMainIndex (m : Module) : Option Nat := Id.run do
  let mut res : Option Nat := none
  let mut i := 0
  for fn in m.functions do
    if res.isNone && !fn.isExtern && fn.name == some "main" then
      res := some i
    i := i + 1
  return res

private def emitStart (m : Module) (mainIdx : Nat) : Except String String := do
  let mainFn := m.functions[mainIdx]!
  let mainSym := fnSymbol mainIdx mainFn
  let mut out := "\t.text\n\t.globl _start\n\t.type _start, @function\n_start:\n" ++
    "\tmov x9, sp\n\tand x9, x9, #-16\n\tmov sp, x9\n"
  if m.hasInit then
    match m.functions.get? m.initFunc with
    | some initFn =>
      out := out ++ s!"\tbl {fnSymbol m.initFunc initFn}\n"
    | none => throw "init function index is outside the function table"
  out := out ++ s!"\tbl {mainSym}\n"
  let retKind ← kindAt m mainFn.retType
  if retKind == .void then
    out := out ++ "\tmov x0, #0\n"
  out := out ++ "\tmov x8, #94\n\tsvc #0\n"
  pure out

private def validateModuleSlice (m : Module) : Except String Unit := do
  for g in m.globals do
    let k ← kindAt m g.type
    validateSupportedKind k "global type"
  for fn in m.functions do
    let rk ← kindAt m fn.retType
    validateSupportedKind rk "function return type"
    if fn.params.size > 8 then
      throw s!"function {fnSymbol 0 fn} has {fn.params.size} parameters (max 8 in Lean aarch64 slice)"
    for p in fn.params do
      let k ← kindAt m p
      validateSupportedKind k "function parameter type"
    for loc in fn.locals do
      let k ← kindAt m loc.type
      validateSupportedKind k "local type"
    for ins in fn.instrs do
      if ins.type != noIndex then
        let k ← kindAt m ins.type
        validateSupportedKind k "instruction type"

private def runtimeAsm : String := joinLines [
  "\t.section .rodata",
  "\t.p2align 2",
  "lore_rt_lit_nl: .byte 10",
  "lore_rt_lit_minus: .byte 45",
  "lore_rt_lit_true: .ascii \"true\"",
  "lore_rt_lit_false: .ascii \"false\"",
  "lore_rt_msg_assert: .ascii \"lang: runtime error: assertion failed\\n\"",
  ".equ lore_rt_msg_assert_len, . - lore_rt_msg_assert",
  "lore_rt_msg_contract: .ascii \"lang: runtime error [R0004]: contract violation\\n\"",
  ".equ lore_rt_msg_contract_len, . - lore_rt_msg_contract",
  "lore_rt_msg_overflow: .ascii \"lang: runtime error [R0002]: integer overflow\\n\"",
  ".equ lore_rt_msg_overflow_len, . - lore_rt_msg_overflow",
  "lore_rt_msg_divzero: .ascii \"lang: runtime error [R0003]: divide by zero\\n\"",
  ".equ lore_rt_msg_divzero_len, . - lore_rt_msg_divzero",
  "",
  "\t.text",
  "\t.p2align 4",
  "lore_rt_fatal:",
  "\tmov x9, x0",
  "\tmov x0, #2",
  "\tmov x8, #64",
  "\tsvc #0",
  "\tmov x0, x9",
  "\tmov x8, #94",
  "\tsvc #0",
  "",
  "\t.p2align 2",
  "lore_rt_trap_overflow:",
  "\tadrp x1, lore_rt_msg_overflow",
  "\tadd x1, x1, :lo12:lore_rt_msg_overflow",
  "\tmov x2, #lore_rt_msg_overflow_len",
  "\tmov x0, #101",
  "\tb lore_rt_fatal",
  "",
  "lore_rt_trap_divzero:",
  "\tadrp x1, lore_rt_msg_divzero",
  "\tadd x1, x1, :lo12:lore_rt_msg_divzero",
  "\tmov x2, #lore_rt_msg_divzero_len",
  "\tmov x0, #101",
  "\tb lore_rt_fatal",
  "",
  "lore_rt_trap_assert:",
  "\tadrp x1, lore_rt_msg_assert",
  "\tadd x1, x1, :lo12:lore_rt_msg_assert",
  "\tmov x2, #lore_rt_msg_assert_len",
  "\tmov x0, #1",
  "\tb lore_rt_fatal",
  "",
  "lore_rt_trap_contract:",
  "\tadrp x1, lore_rt_msg_contract",
  "\tadd x1, x1, :lo12:lore_rt_msg_contract",
  "\tmov x2, #lore_rt_msg_contract_len",
  "\tmov x0, #101",
  "\tb lore_rt_fatal",
  "",
  "lore_rt_write_desc:",
  "\tmov x9, x1",
  "\tldr x2, [x0, #8]",
  "\tldr x1, [x0]",
  "\tmov x0, x9",
  "\tmov x8, #64",
  "\tsvc #0",
  "\tret",
  "",
  "lore_rt_print_str:",
  "\tmov x1, #1",
  "\tb lore_rt_write_desc",
  "",
  "lore_rt_eprint_str:",
  "\tmov x1, #2",
  "\tb lore_rt_write_desc",
  "",
  "lore_rt_print_nl:",
  "\tmov x0, #1",
  "\tadrp x1, lore_rt_lit_nl",
  "\tadd x1, x1, :lo12:lore_rt_lit_nl",
  "\tmov x2, #1",
  "\tmov x8, #64",
  "\tsvc #0",
  "\tret",
  "",
  "lore_rt_eprint_nl:",
  "\tmov x0, #2",
  "\tadrp x1, lore_rt_lit_nl",
  "\tadd x1, x1, :lo12:lore_rt_lit_nl",
  "\tmov x2, #1",
  "\tmov x8, #64",
  "\tsvc #0",
  "\tret",
  "",
  "lore_rt_print_u64:",
  "\tsub sp, sp, #48",
  "\tadd x9, sp, #48",
  "\tmov x10, x0",
  "\tmov x12, #10",
  ".Llore_rt_pu64_loop:",
  "\tudiv x11, x10, x12",
  "\tmsub x13, x11, x12, x10",
  "\tadd x13, x13, #48",
  "\tsub x9, x9, #1",
  "\tstrb w13, [x9]",
  "\tmov x10, x11",
  "\tcbnz x10, .Llore_rt_pu64_loop",
  "\tadd x2, sp, #48",
  "\tsub x2, x2, x9",
  "\tmov x1, x9",
  "\tmov x0, #1",
  "\tmov x8, #64",
  "\tsvc #0",
  "\tadd sp, sp, #48",
  "\tret",
  "",
  "lore_rt_print_i64:",
  "\tcmp x0, #0",
  "\tb.ge .Llore_rt_pi64_pos",
  "\tsub sp, sp, #16",
  "\tstr x0, [sp]",
  "\tmov x0, #1",
  "\tadrp x1, lore_rt_lit_minus",
  "\tadd x1, x1, :lo12:lore_rt_lit_minus",
  "\tmov x2, #1",
  "\tmov x8, #64",
  "\tsvc #0",
  "\tldr x0, [sp]",
  "\tadd sp, sp, #16",
  "\tneg x0, x0",
  ".Llore_rt_pi64_pos:",
  "\tb lore_rt_print_u64",
  "",
  "lore_rt_print_u32:",
  "\tmov w0, w0",
  "\tb lore_rt_print_u64",
  "",
  "lore_rt_print_i32:",
  "\tsxtw x0, w0",
  "\tb lore_rt_print_i64",
  "",
  "lore_rt_print_bool:",
  "\tcmp x0, #0",
  "\tb.eq .Llore_rt_pb_false",
  "\tadrp x1, lore_rt_lit_true",
  "\tadd x1, x1, :lo12:lore_rt_lit_true",
  "\tmov x2, #4",
  "\tb .Llore_rt_pb_write",
  ".Llore_rt_pb_false:",
  "\tadrp x1, lore_rt_lit_false",
  "\tadd x1, x1, :lo12:lore_rt_lit_false",
  "\tmov x2, #5",
  ".Llore_rt_pb_write:",
  "\tmov x0, #1",
  "\tmov x8, #64",
  "\tsvc #0",
  "\tret",
  "",
  "lore_rt_str_len:",
  "\tldr x0, [x0, #8]",
  "\tmov w0, w0",
  "\tret",
  "",
  "lore_rt_str_eq:",
  "\tldr x9, [x0]",
  "\tldr x10, [x0, #8]",
  "\tldr x11, [x1]",
  "\tldr x12, [x1, #8]",
  "\tcmp x10, x12",
  "\tb.ne .Llore_rt_seq_no",
  "\tcbz x10, .Llore_rt_seq_yes",
  ".Llore_rt_seq_loop:",
  "\tldrb w13, [x9]",
  "\tldrb w14, [x11]",
  "\tcmp w13, w14",
  "\tb.ne .Llore_rt_seq_no",
  "\tadd x9, x9, #1",
  "\tadd x11, x11, #1",
  "\tsub x10, x10, #1",
  "\tcbnz x10, .Llore_rt_seq_loop",
  ".Llore_rt_seq_yes:",
  "\tmov x0, #1",
  "\tret",
  ".Llore_rt_seq_no:",
  "\tmov x0, #0",
  "\tret",
  "",
  "lore_rt_str_cmp:",
  "\tldr x9, [x0]",
  "\tldr x10, [x0, #8]",
  "\tldr x11, [x1]",
  "\tldr x12, [x1, #8]",
  "\tmov x13, x10",
  "\tcmp x10, x12",
  "\tb.ls .Llore_rt_sc_minok",
  "\tmov x13, x12",
  ".Llore_rt_sc_minok:",
  "\tcbz x13, .Llore_rt_sc_tail",
  ".Llore_rt_sc_loop:",
  "\tldrb w14, [x9]",
  "\tldrb w15, [x11]",
  "\tcmp w14, w15",
  "\tb.lo .Llore_rt_sc_less",
  "\tb.hi .Llore_rt_sc_greater",
  "\tadd x9, x9, #1",
  "\tadd x11, x11, #1",
  "\tsub x13, x13, #1",
  "\tcbnz x13, .Llore_rt_sc_loop",
  ".Llore_rt_sc_tail:",
  "\tcmp x10, x12",
  "\tb.lo .Llore_rt_sc_less",
  "\tb.hi .Llore_rt_sc_greater",
  "\tmov x0, #0",
  "\tret",
  ".Llore_rt_sc_less:",
  "\tmov x0, #0",
  "\tsub x0, x0, #1",
  "\tret",
  ".Llore_rt_sc_greater:",
  "\tmov x0, #1",
  "\tret"
]

def emitModule (m : Module) : Except String String := do
  validateModuleSlice m
  let mainIdx ← match findMainIndex m with
    | some i => pure i
    | none => throw "module has no non-extern main function"
  let data ← emitDataSections m
  let mut funcs := "\t.text\n"
  for i in [:m.functions.size] do
    let fn := m.functions[i]!
    if !fn.isExtern then
      let chunk ← emitFunction m i fn
      funcs := funcs ++ chunk
  let start ← emitStart m mainIdx
  pure (data ++ runtimeAsm ++ funcs ++ start ++
    "\t.section .note.GNU-stack,\"\",@progbits\n")

private def parseCliArgs (args : List String) :
    Except String (Option String × Option String) :=
  let rec go (xs : List String) (inp out : Option String) :
      Except String (Option String × Option String) :=
    match xs with
    | [] => .ok (inp, out)
    | "--input" :: f :: rest => go rest (some f) out
    | "--output" :: f :: rest => go rest inp (some f)
    | "--input" :: [] => .error "missing value for --input"
    | "--output" :: [] => .error "missing value for --output"
    | a :: _ => .error s!"unknown argument '{a}'"
  go args none none

private partial def readStdinAll (strm : IO.FS.Stream) (acc : String) : IO String := do
  let line ← strm.getLine
  if line.isEmpty then pure acc
  else readStdinAll strm (acc ++ line)

def runCli (args : List String) : IO UInt32 := do
  let (inp, outp) ← match parseCliArgs args with
    | .ok v => pure v
    | .error e =>
      IO.eprintln s!"a64emit: {e}"
      return 1
  let input ← match inp with
    | some path => IO.FS.readFile path
    | none =>
      let stdin ← IO.getStdin
      readStdinAll stdin ""
  match parseModule input with
  | .error e =>
    IO.eprintln s!"a64emit: IR parse error: {e}"
    return 1
  | .ok mod =>
    match emitModule mod with
    | .error e =>
      IO.eprintln s!"a64emit: emit error: {e}"
      return 1
    | .ok asm =>
      match outp with
      | some path => IO.FS.writeFile path asm
      | none => IO.print asm
      return 0

end Lore.A64Emit

def main (args : List String) : IO UInt32 := Lore.A64Emit.runCli args
