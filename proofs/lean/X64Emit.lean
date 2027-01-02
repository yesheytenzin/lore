import IrJson

namespace Lore.X64Emit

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

private def u64Mask : Nat := 18446744073709551615
private def u32Mod : Nat := 4294967296
private def u64Mod : Nat := 18446744073709551616
private def i32Sign : Nat := 2147483648
private def i32SignExtendAdd : Nat := 18446744069414584320 -- 0xffffffff00000000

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

private def sanitizeIdent (s : String) : String :=
  let keep (c : Char) : Bool :=
    ('a' ≤ c && c ≤ 'z') || ('A' ≤ c && c ≤ 'Z') ||
    ('0' ≤ c && c ≤ '9') || c == '_'
  let cs := s.toList.filter keep
  let out := String.mk cs
  if out.isEmpty then "f" else out

private def fnSymbol (fi : Nat) (fn : Function) : String :=
  let base := match fn.name with
    | some n => sanitizeIdent n
    | none => "f"
  s!"lore_fn_{fi}_{base}"

private def labelName (fi : Nat) (label : Nat) : String :=
  s!".Llore_fn_{fi}_lbl_{label}"

private def pushImm (v : Nat) : String :=
  s!"\tmovabsq ${u64Hex v}, %rax\n\tpushq %rax\n"

private def canonicalize (kind : TypeKind) : String :=
  match kind with
  | .i32 => "\tmovslq %eax, %rax\n"
  | .u32 => "\tmovl %eax, %eax\n"
  | _ => ""

private def requireInteger (kind : TypeKind) (what : String) : Except String Unit :=
  if isIntegerKind kind then pure ()
  else throw s!"{what} requires an integer type, got {kindName kind}"

private def emitAddSubMul (op : Opcode) (kind : TypeKind) : Except String String := do
  requireInteger kind "integer arithmetic"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let regA := if is64 then "%rax" else "%eax"
  let regC := if is64 then "%rcx" else "%ecx"
  let mnem :=
    match op with
    | .add => if is64 then "addq" else "addl"
    | .sub => if is64 then "subq" else "subl"
    | .mul => if is64 then "imulq" else "imull"
    | _ => "addq"
  let trap := if signed then "\tjo lore_rt_trap_overflow\n" else ""
  let can := canonicalize kind
  pure <| "\tpopq %rcx\n\tpopq %rax\n" ++
    s!"\t{mnem} {regC}, {regA}\n" ++ trap ++ can ++ "\tpushq %rax\n"

private def emitNeg (kind : TypeKind) : Except String String := do
  requireInteger kind "neg"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let regA := if is64 then "%rax" else "%eax"
  let mnem := if is64 then "negq" else "negl"
  let trap := if signed then "\tjo lore_rt_trap_overflow\n" else ""
  pure <| "\tpopq %rax\n" ++ s!"\t{mnem} {regA}\n" ++ trap ++
    canonicalize kind ++ "\tpushq %rax\n"

private def emitBitNot (kind : TypeKind) : Except String String := do
  requireInteger kind "bitnot"
  let is64 := is64Kind kind
  let regA := if is64 then "%rax" else "%eax"
  let mnem := if is64 then "notq" else "notl"
  pure <| "\tpopq %rax\n" ++ s!"\t{mnem} {regA}\n" ++
    canonicalize kind ++ "\tpushq %rax\n"

private def emitDivMod (op : Opcode) (kind : TypeKind) (fi idx : Nat) :
    Except String String := do
  requireInteger kind "div/mod"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let okLabel := s!".Llore_div_ok_{fi}_{idx}"
  let mut out := "\tpopq %rcx\n\tpopq %rax\n"
  out := out ++ "\ttestq %rcx, %rcx\n\tje lore_rt_trap_divzero\n"
  if signed then
    let minBits := if is64 then 9223372036854775808 else 18446744071562067968
    out := out ++ s!"\tmovabsq ${u64Hex minBits}, %rdx\n"
    out := out ++ "\tcmpq %rdx, %rax\n" ++ s!"\tjne {okLabel}\n"
    out := out ++ "\tcmpq $-1, %rcx\n" ++ s!"\tjne {okLabel}\n"
    out := out ++ "\tjmp lore_rt_trap_overflow\n" ++ s!"{okLabel}:\n"
    if is64 then
      out := out ++ "\tcqto\n\tidivq %rcx\n"
    else
      out := out ++ "\tcltd\n\tidivl %ecx\n"
  else
    out := out ++ "\txorl %edx, %edx\n"
    if is64 then out := out ++ "\tdivq %rcx\n"
    else out := out ++ "\tdivl %ecx\n"
  if op == .mod then
    if is64 then out := out ++ "\tmovq %rdx, %rax\n"
    else out := out ++ "\tmovl %edx, %eax\n"
  out := out ++ canonicalize kind ++ "\tpushq %rax\n"
  pure out

private def emitBitwiseShift (op : Opcode) (kind : TypeKind) :
    Except String String := do
  requireInteger kind "bitwise/shift operation"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let regA := if is64 then "%rax" else "%eax"
  let mnem :=
    match op with
    | .bitand => if is64 then "andq" else "andl"
    | .bitor => if is64 then "orq" else "orl"
    | .bitxor => if is64 then "xorq" else "xorl"
    | .shl => if is64 then "shlq" else "shll"
    | .shr =>
      if signed then (if is64 then "sarq" else "sarl")
      else (if is64 then "shrq" else "shrl")
    | _ => "andq"
  let can := canonicalize kind
  match op with
  | .shl | .shr =>
    pure <| "\tpopq %rcx\n\tpopq %rax\n" ++
      s!"\t{mnem} %cl, {regA}\n" ++ can ++ "\tpushq %rax\n"
  | _ =>
    let regC := if is64 then "%rcx" else "%ecx"
    pure <| "\tpopq %rcx\n\tpopq %rax\n" ++
      s!"\t{mnem} {regC}, {regA}\n" ++ can ++ "\tpushq %rax\n"

private def comparisonSetcc (op : Opcode) (signed : Bool) : Except String String :=
  match op with
  | .eq => pure "sete"
  | .ne => pure "setne"
  | .lt => pure (if signed then "setl" else "setb")
  | .le => pure (if signed then "setle" else "setbe")
  | .gt => pure (if signed then "setg" else "seta")
  | .ge => pure (if signed then "setge" else "setae")
  | _ => throw "internal error: not a comparison opcode"

private def emitCompare (op : Opcode) (kind : TypeKind) :
    Except String String := do
  if kind == .str then
    let mut out := "\tpopq %rcx\n\tpopq %rax\n\tmovq %rax, %rdi\n\tmovq %rcx, %rsi\n"
    if op == .eq || op == .ne then
      out := out ++ "\tcall lore_rt_str_eq\n"
      if op == .ne then out := out ++ "\txorq $1, %rax\n"
    else
      let cc ← comparisonSetcc op true
      out := out ++ "\tcall lore_rt_str_cmp\n\tcmpq $0, %rax\n"
      out := out ++ s!"\t{cc} %al\n\tmovzbq %al, %rax\n"
    out := out ++ "\tpushq %rax\n"
    pure out
  else if kind == .bool then
    if op != .eq && op != .ne then
      throw s!"bool comparison only supports eq/ne, got {repr op}"
    let cc ← comparisonSetcc op false
    pure <| "\tpopq %rcx\n\tpopq %rax\n\tcmpl %ecx, %eax\n" ++
      s!"\t{cc} %al\n\tmovzbq %al, %rax\n\tpushq %rax\n"
  else if isIntegerKind kind then
    let is64 := is64Kind kind
    let signed := isSignedKind kind
    let cc ← comparisonSetcc op signed
    let cmp := if is64 then "\tcmpq %rcx, %rax\n" else "\tcmpl %ecx, %eax\n"
    pure <| "\tpopq %rcx\n\tpopq %rax\n" ++ cmp ++
      s!"\t{cc} %al\n\tmovzbq %al, %rax\n\tpushq %rax\n"
  else
    throw s!"comparison is unsupported for type {kindName kind}"

private def expectArity (name : String) (got want : Nat) : Except String Unit :=
  if got != want then
    throw s!"builtin {name} expects {want} argument(s), got {got}"
  else pure ()

private def builtinCall (id argc : Nat) : Except String String := do
  match id with
  | 0 => do
    expectArity "print_str" argc 1
    pure "\tpopq %rdi\n\tcall lore_rt_print_str\n"
  | 1 => do
    expectArity "print_i32" argc 1
    pure "\tpopq %rdi\n\tcall lore_rt_print_i32\n"
  | 2 => do
    expectArity "print_i64" argc 1
    pure "\tpopq %rdi\n\tcall lore_rt_print_i64\n"
  | 3 => do
    expectArity "print_u32" argc 1
    pure "\tpopq %rdi\n\tcall lore_rt_print_u32\n"
  | 4 => do
    expectArity "print_u64" argc 1
    pure "\tpopq %rdi\n\tcall lore_rt_print_u64\n"
  | 5 => do
    expectArity "print_bool" argc 1
    pure "\tpopq %rdi\n\tcall lore_rt_print_bool\n"
  | 6 => do
    expectArity "print_nl" argc 0
    pure "\tcall lore_rt_print_nl\n"
  | 7 => do
    expectArity "eprint_str" argc 1
    pure "\tpopq %rdi\n\tcall lore_rt_eprint_str\n"
  | 8 => do
    expectArity "eprint_nl" argc 0
    pure "\tcall lore_rt_eprint_nl\n"
  | 9 => do
    expectArity "assert" argc 1
    pure "\tpopq %rdi\n\tcall lore_rt_assert\n"
  | 10 => do
    expectArity "str_len" argc 1
    pure "\tpopq %rdi\n\tcall lore_rt_str_len\n\tpushq %rax\n"
  | 65 => do
    expectArity "contract" argc 1
    pure "\tpopq %rdi\n\tcall lore_rt_contract\n"
  | _ => throw s!"unsupported CALL_BUILTIN id {id} (argc {argc})"

private def emitCall (m : Module) (ins : Instr) : Except String String := do
  let callee ← match m.functions.get? ins.a with
    | some f => pure f
    | none => throw s!"call target {ins.a} is outside the function table"
  let n := callee.params.size
  if n > 6 then
    throw s!"call to function with {n} parameters is unsupported (max 6 in Lean x64 slice)"
  let sym := if callee.isExtern then
      match callee.name with
      | some nm => nm
      | none => s!"lore_extern_{ins.a}"
    else fnSymbol ins.a callee
  let regs : Array String := #["%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"]
  let mut out := ""
  for k in [:n] do
    let off := 8 * (n - 1 - k)
    out := out ++ s!"\tmovq {off}(%rsp), {regs[k]!}\n"
  if n > 0 then
    out := out ++ s!"\taddq ${8 * n}, %rsp\n"
  out := out ++ s!"\tcall {sym}\n"
  let retKind ← kindAt m callee.retType
  if retKind != .void then
    out := out ++ "\tpushq %rax\n"
  pure out

private def emitInstr (m : Module) (fi : Nat) (fn : Function) (idx : Nat) (ins : Instr) :
    Except String String := do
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
    pure s!"\tleaq lore_str_desc_{ins.a}(%rip), %rax\n\tpushq %rax\n"
  | .loadLocal =>
    if ins.a >= fn.locals.size then
      throw s!"load_local index {ins.a} out of range"
    pure s!"\tmovq -{8 * (ins.a + 1)}(%rbp), %rax\n\tpushq %rax\n"
  | .storeLocal =>
    if ins.a >= fn.locals.size then
      throw s!"store_local index {ins.a} out of range"
    pure s!"\tpopq %rax\n\tmovq %rax, -{8 * (ins.a + 1)}(%rbp)\n"
  | .loadGlobal =>
    if ins.a >= m.globals.size then
      throw s!"load_global index {ins.a} out of range"
    pure s!"\tmovq lore_global_{ins.a}(%rip), %rax\n\tpushq %rax\n"
  | .storeGlobal =>
    if ins.a >= m.globals.size then
      throw s!"store_global index {ins.a} out of range"
    pure s!"\tpopq %rax\n\tmovq %rax, lore_global_{ins.a}(%rip)\n"
  | .dup => pure "\tmovq (%rsp), %rax\n\tpushq %rax\n"
  | .pop => pure "\taddq $8, %rsp\n"
  | .add | .sub | .mul =>
    let k ← kindAt m ins.type
    emitAddSubMul ins.op k
  | .div | .mod =>
    let k ← kindAt m ins.type
    emitDivMod ins.op k fi idx
  | .neg =>
    let k ← kindAt m ins.type
    emitNeg k
  | .not =>
    let k ← kindAt m ins.type
    if k != .bool then throw s!"not requires bool, got {kindName k}"
    pure "\tpopq %rax\n\txorq $1, %rax\n\tpushq %rax\n"
  | .bitnot =>
    let k ← kindAt m ins.type
    emitBitNot k
  | .bitand | .bitor | .bitxor | .shl | .shr =>
    let k ← kindAt m ins.type
    emitBitwiseShift ins.op k
  | .eq | .ne | .lt | .le | .gt | .ge =>
    let k ← kindAt m ins.type
    emitCompare ins.op k
  | .jmp => pure s!"\tjmp {labelName fi ins.a}\n"
  | .jz => pure s!"\tpopq %rax\n\ttestq %rax, %rax\n\tje {labelName fi ins.a}\n"
  | .jnz => pure s!"\tpopq %rax\n\ttestq %rax, %rax\n\tjne {labelName fi ins.a}\n"
  | .call => emitCall m ins
  | .callBuiltin => builtinCall ins.a ins.b
  | .ret =>
    let k ← kindAt m ins.type
    if k == .void then
      pure "\tmovq %rbp, %rsp\n\tpopq %rbp\n\tret\n"
    else
      pure "\tpopq %rax\n\tmovq %rbp, %rsp\n\tpopq %rbp\n\tret\n"
  | .strLen =>
    pure "\tpopq %rdi\n\tcall lore_rt_str_len\n\tpushq %rax\n"
  | .fnAddr =>
    let callee ← match m.functions.get? ins.a with
      | some f => pure f
      | none => throw s!"fn_addr target {ins.a} is outside the function table"
    let sym := if callee.isExtern then
        match callee.name with
        | some nm => nm
        | none => s!"lore_extern_{ins.a}"
      else fnSymbol ins.a callee
    pure s!"\tleaq {sym}(%rip), %rax\n\tpushq %rax\n"
  | other =>
    throw s!"unsupported IR instruction {repr other} (line {ins.line}:{ins.col})"

private def emitFunction (m : Module) (fi : Nat) (fn : Function) :
    Except String String := do
  if fn.isExtern then pure "" else do
    let sym := fnSymbol fi fn
    let nLocals := fn.locals.size
    let frameSize := ((nLocals * 8 + 15) / 16) * 16
    let mut out := ""
    out := out ++ s!"\t.p2align 4\n\t.type {sym}, @function\n{sym}:\n"
    out := out ++ "\tpushq %rbp\n\tmovq %rsp, %rbp\n"
    if frameSize > 0 then
      out := out ++ s!"\tsubq ${frameSize}, %rsp\n"
    if fn.params.size > 6 then
      throw s!"function {sym} has {fn.params.size} parameters (max 6 in Lean x64 slice)"
    let argRegs : Array String := #["%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"]
    for k in [:fn.params.size] do
      out := out ++ s!"\tmovq {argRegs[k]!}, -{8 * (k + 1)}(%rbp)\n"
    let mut idx := 0
    for ins in fn.instrs do
      let chunk ← match emitInstr m fi fn idx ins with
        | .ok s => pure s
        | .error e => throw s!"in function {sym} (IR instruction {idx}): {e}"
      out := out ++ chunk
      idx := idx + 1
    out := out ++ "\txorl %eax, %eax\n\tmovq %rbp, %rsp\n\tpopq %rbp\n\tret\n"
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
    "\txorl %ebp, %ebp\n\tandq $-16, %rsp\n"
  if m.hasInit then
    match m.functions.get? m.initFunc with
    | some initFn =>
      out := out ++ s!"\tcall {fnSymbol m.initFunc initFn}\n"
    | none => throw "init function index is outside the function table"
  out := out ++ s!"\tcall {mainSym}\n"
  let retKind ← kindAt m mainFn.retType
  if retKind == .void then
    out := out ++ "\txorl %edi, %edi\n"
  else
    out := out ++ "\tmovl %eax, %edi\n"
  out := out ++ "\tmovl $231, %eax\n\tsyscall\n"
  pure out

private def runtimeAsm : String := joinLines [
  "\t.section .rodata",
  "lore_rt_lit_nl: .byte 10",
  "lore_rt_lit_minus: .byte 45",
  "lore_rt_lit_true: .ascii \"true\"",
  ".equ lore_rt_lit_true_len, . - lore_rt_lit_true",
  "lore_rt_lit_false: .ascii \"false\"",
  ".equ lore_rt_lit_false_len, . - lore_rt_lit_false",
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
  "\tmovq %rdi, %r8",
  "\tmovq %rsi, %r9",
  "\tmovq %rdx, %r10",
  "\tmovl $2, %edi",
  "\tmovq %r8, %rsi",
  "\tmovq %r9, %rdx",
  "\tmovl $1, %eax",
  "\tsyscall",
  "\tmovl $231, %eax",
  "\tmovl %r10d, %edi",
  "\tsyscall",
  "\tud2",
  "",
  "lore_rt_trap_overflow:",
  "\tleaq lore_rt_msg_overflow(%rip), %rdi",
  "\tmovl $lore_rt_msg_overflow_len, %esi",
  "\tmovl $101, %edx",
  "\tjmp lore_rt_fatal",
  "",
  "lore_rt_trap_divzero:",
  "\tleaq lore_rt_msg_divzero(%rip), %rdi",
  "\tmovl $lore_rt_msg_divzero_len, %esi",
  "\tmovl $101, %edx",
  "\tjmp lore_rt_fatal",
  "",
  "lore_rt_write_str:",
  "\tmovq %rdi, %r8",
  "\tmovl %esi, %edi",
  "\tmovq (%r8), %rsi",
  "\tmovq 8(%r8), %rdx",
  "\tmovl $1, %eax",
  "\tsyscall",
  "\tret",
  "",
  "lore_rt_print_str:",
  "\tmovl $1, %esi",
  "\tjmp lore_rt_write_str",
  "",
  "lore_rt_eprint_str:",
  "\tmovl $2, %esi",
  "\tjmp lore_rt_write_str",
  "",
  "lore_rt_print_nl:",
  "\tmovl $1, %edi",
  "\tleaq lore_rt_lit_nl(%rip), %rsi",
  "\tmovl $1, %edx",
  "\tmovl $1, %eax",
  "\tsyscall",
  "\tret",
  "",
  "lore_rt_eprint_nl:",
  "\tmovl $2, %edi",
  "\tleaq lore_rt_lit_nl(%rip), %rsi",
  "\tmovl $1, %edx",
  "\tmovl $1, %eax",
  "\tsyscall",
  "\tret",
  "",
  "lore_rt_print_u64:",
  "\tsubq $40, %rsp",
  "\tmovq %rdi, %rax",
  "\tleaq 40(%rsp), %rsi",
  "\tmovl $10, %ecx",
  ".Lrt_pu64_loop:",
  "\txorl %edx, %edx",
  "\tdivq %rcx",
  "\taddb $48, %dl",
  "\tdecq %rsi",
  "\tmovb %dl, (%rsi)",
  "\ttestq %rax, %rax",
  "\tjne .Lrt_pu64_loop",
  "\tleaq 40(%rsp), %rdx",
  "\tsubq %rsi, %rdx",
  "\tmovl $1, %edi",
  "\tmovl $1, %eax",
  "\tsyscall",
  "\taddq $40, %rsp",
  "\tret",
  "",
  "lore_rt_print_i64:",
  "\ttestq %rdi, %rdi",
  "\tjns .Lrt_pi64_pos",
  "\tmovq %rdi, %r8",
  "\tmovl $1, %edi",
  "\tleaq lore_rt_lit_minus(%rip), %rsi",
  "\tmovl $1, %edx",
  "\tmovl $1, %eax",
  "\tsyscall",
  "\tmovq %r8, %rdi",
  "\tnegq %rdi",
  ".Lrt_pi64_pos:",
  "\tjmp lore_rt_print_u64",
  "",
  "lore_rt_print_u32:",
  "\tmovl %edi, %edi",
  "\tjmp lore_rt_print_u64",
  "",
  "lore_rt_print_i32:",
  "\tmovslq %edi, %rdi",
  "\tjmp lore_rt_print_i64",
  "",
  "lore_rt_print_bool:",
  "\ttestq %rdi, %rdi",
  "\tjz .Lrt_pb_false",
  "\tleaq lore_rt_lit_true(%rip), %rsi",
  "\tmovl $lore_rt_lit_true_len, %edx",
  "\tjmp .Lrt_pb_write",
  ".Lrt_pb_false:",
  "\tleaq lore_rt_lit_false(%rip), %rsi",
  "\tmovl $lore_rt_lit_false_len, %edx",
  ".Lrt_pb_write:",
  "\tmovl $1, %edi",
  "\tmovl $1, %eax",
  "\tsyscall",
  "\tret",
  "",
  "lore_rt_assert:",
  "\ttestq %rdi, %rdi",
  "\tjnz .Lrt_assert_ok",
  "\tleaq lore_rt_msg_assert(%rip), %rdi",
  "\tmovl $lore_rt_msg_assert_len, %esi",
  "\tmovl $1, %edx",
  "\tjmp lore_rt_fatal",
  ".Lrt_assert_ok:",
  "\tret",
  "",
  "lore_rt_contract:",
  "\ttestq %rdi, %rdi",
  "\tjnz .Lrt_contract_ok",
  "\tleaq lore_rt_msg_contract(%rip), %rdi",
  "\tmovl $lore_rt_msg_contract_len, %esi",
  "\tmovl $101, %edx",
  "\tjmp lore_rt_fatal",
  ".Lrt_contract_ok:",
  "\tret",
  "",
  "lore_rt_str_len:",
  "\tmovq 8(%rdi), %rax",
  "\tmovl %eax, %eax",
  "\tret",
  "",
  "lore_rt_str_eq:",
  "\tmovq 8(%rdi), %rcx",
  "\tcmpq 8(%rsi), %rcx",
  "\tjne .Lrt_seq_no",
  "\tmovq (%rdi), %r8",
  "\tmovq (%rsi), %r9",
  "\ttestq %rcx, %rcx",
  "\tjz .Lrt_seq_yes",
  ".Lrt_seq_loop:",
  "\tmovzbl (%r8), %eax",
  "\tmovzbl (%r9), %edx",
  "\tcmpl %edx, %eax",
  "\tjne .Lrt_seq_no",
  "\tincq %r8",
  "\tincq %r9",
  "\tdecq %rcx",
  "\tjnz .Lrt_seq_loop",
  ".Lrt_seq_yes:",
  "\tmovl $1, %eax",
  "\tret",
  ".Lrt_seq_no:",
  "\txorl %eax, %eax",
  "\tret",
  "",
  "lore_rt_str_cmp:",
  "\tmovq 8(%rdi), %r10",
  "\tmovq 8(%rsi), %r11",
  "\tmovq %r10, %rcx",
  "\tcmpq %r11, %rcx",
  "\tjbe .Lrt_sc_minok",
  "\tmovq %r11, %rcx",
  ".Lrt_sc_minok:",
  "\tmovq (%rdi), %r8",
  "\tmovq (%rsi), %r9",
  "\ttestq %rcx, %rcx",
  "\tjz .Lrt_sc_tail",
  ".Lrt_sc_loop:",
  "\tmovzbl (%r8), %eax",
  "\tmovzbl (%r9), %edx",
  "\tcmpl %edx, %eax",
  "\tjb .Lrt_sc_less",
  "\tja .Lrt_sc_greater",
  "\tincq %r8",
  "\tincq %r9",
  "\tdecq %rcx",
  "\tjnz .Lrt_sc_loop",
  ".Lrt_sc_tail:",
  "\tcmpq %r11, %r10",
  "\tjb .Lrt_sc_less",
  "\tja .Lrt_sc_greater",
  "\txorl %eax, %eax",
  "\tret",
  ".Lrt_sc_less:",
  "\tmovq $-1, %rax",
  "\tret",
  ".Lrt_sc_greater:",
  "\tmovl $1, %eax",
  "\tret"
]

def emitModule (m : Module) : Except String String := do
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
      IO.eprintln s!"x64emit: {e}"
      return 1
  let input ← match inp with
    | some path => IO.FS.readFile path
    | none =>
      let stdin ← IO.getStdin
      readStdinAll stdin ""
  match parseModule input with
  | .error e =>
    IO.eprintln s!"x64emit: IR parse error: {e}"
    return 1
  | .ok mod =>
    match emitModule mod with
    | .error e =>
      IO.eprintln s!"x64emit: emit error: {e}"
      return 1
    | .ok asm =>
      match outp with
      | some path => IO.FS.writeFile path asm
      | none => IO.print asm
      return 0

end Lore.X64Emit

def main (args : List String) : IO UInt32 := Lore.X64Emit.runCli args
