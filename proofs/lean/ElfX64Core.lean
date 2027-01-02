import IrJson

namespace Lore.ElfX64

open Lore.IrJson

/-! A self-contained x86-64 machine-code assembler and Linux ELF64 static
executable emitter for the scalar/string subset of the Lore IR consumed by
`X64Emit.lean`.  It emits raw bytes directly: no assembler, linker, compiler,
or libc is involved. -/

structure FixRel where
  off : Nat
  target : String
deriving Repr, Inhabited

structure FixAbs where
  off : Nat
  target : String
deriving Repr, Inhabited

structure Asm where
  buf : Array UInt8 := #[]
  labels : Array (String × Nat) := #[]
  rels : Array FixRel := #[]
  abss : Array FixAbs := #[]
deriving Repr, Inhabited

/-- Fixed load base for the non-PIE static ELF64 executable. -/
def baseVaddr : Nat := 0x400000

/-- Page size used for segment alignment. -/
def pageSize : Nat := 0x1000

/-- Round `n` up to a multiple of `a` (left unchanged when `a` is zero). -/
def alignUp (n a : Nat) : Nat :=
  if a == 0 then n else ((n + a - 1) / a) * a

/-- ELF64 file header size in bytes. -/
def elfEhdrSize : Nat := 64
/-- ELF64 program header entry size in bytes. -/
def elfPhdrSize : Nat := 56
/-- Number of PT_LOAD program headers emitted: RX and RW. -/
def elfPhnum : Nat := 2
/-- Bytes reserved at the start of the image for the header and phdrs. -/
def elfHeaderReserve : Nat := elfEhdrSize + elfPhnum * elfPhdrSize
/-- File offset of program header `i`. -/
def elfPhdrOff (i : Nat) : Nat := elfEhdrSize + elfPhdrSize * i
/-- `PF_R | PF_X` (5) for the read/execute segment. -/
def elfRxFlags : Nat := 5
/-- `PF_R | PF_W` (6) for the read/write segment. -/
def elfRwFlags : Nat := 6

private def u32ModInt : Int := 4294967296
private def u64ModInt : Int := 18446744073709551616

private def u32Of (n : Int) : Nat :=
  let r := n % u32ModInt
  (if r < 0 then r + u32ModInt else r).toNat

private def u64Of (n : Int) : Nat :=
  let r := n % u64ModInt
  (if r < 0 then r + u64ModInt else r).toNat

private def u32Bytes (n : Int) : List Nat :=
  let u := u32Of n
  [u % 256, (u / 256) % 256, (u / 65536) % 256, (u / 16777216) % 256]

private def u64Bytes (n : Int) : List Nat :=
  let u := u64Of n
  [ u % 256
  , (u / 256) % 256
  , (u / 65536) % 256
  , (u / 16777216) % 256
  , (u / 4294967296) % 256
  , (u / 1099511627776) % 256
  , (u / 281474976710656) % 256
  , (u / 72057594037927936) % 256 ]

private def addBytes (a : Asm) (xs : List Nat) : Asm :=
  { a with
    buf := xs.foldl (fun (acc : Array UInt8) (b : Nat) =>
      acc.push (UInt8.ofNat (b % 256))) a.buf }

private def addLabel (a : Asm) (name : String) : Asm :=
  { a with labels := a.labels.push (name, a.buf.size) }

private def addLabelAt (a : Asm) (name : String) (off : Nat) : Asm :=
  { a with labels := a.labels.push (name, off) }

private def emitU32 (a : Asm) (n : Int) : Asm := addBytes a (u32Bytes n)
private def emitU64 (a : Asm) (n : Int) : Asm := addBytes a (u64Bytes n)

private def emitRel (a : Asm) (op : List Nat) (target : String) : Asm :=
  let off := a.buf.size + op.length
  let a' := addBytes a (op ++ [0, 0, 0, 0])
  { a' with rels := a'.rels.push { off := off, target := target } }

private def emitAbs64 (a : Asm) (target : String) : Asm :=
  let off := a.buf.size
  let a' := addBytes a [0, 0, 0, 0, 0, 0, 0, 0]
  { a' with abss := a'.abss.push { off := off, target := target } }

private def rex (w r x b : Bool) : Nat :=
  0x40 + (if w then 8 else 0) + (if r then 4 else 0) +
    (if x then 2 else 0) + (if b then 1 else 0)

private def modrmRR (reg rm : Nat) : Nat :=
  0xC0 + ((reg % 8) <<< 3) + (rm % 8)

private def modrmMem (reg base : Nat) (disp : Int) : List Nat :=
  let rm := base % 8
  let modrm := 0x80 + ((reg % 8) <<< 3) + rm
  let sib := if rm == 4 then [0x24] else []
  [modrm] ++ sib ++ u32Bytes disp

-- Registers
private def rax : Nat := 0
private def rcx : Nat := 1
private def rdx : Nat := 2
private def rsp : Nat := 4
private def rbp : Nat := 5
private def rsi : Nat := 6
private def rdi : Nat := 7
private def r8 : Nat := 8
private def r9 : Nat := 9
private def r10 : Nat := 10
private def r11 : Nat := 11

/-- Heap arena reserved in the RW BSS segment for aggregate values. -/
def x64HeapBytes : Nat := 16 * 1024 * 1024

private def movRR (a : Asm) (dst src : Nat) : Asm :=
  addBytes a [rex true (src >= 8) false (dst >= 8), 0x89, modrmRR src dst]

private def movRR32 (a : Asm) (dst src : Nat) : Asm :=
  addBytes a [rex false (src >= 8) false (dst >= 8), 0x89, modrmRR src dst]

private def movImm64 (a : Asm) (reg : Nat) (v : Nat) : Asm :=
  addBytes a ([rex true false false (reg >= 8), 0xB8 + (reg % 8)] ++
    u64Bytes (Int.ofNat v))

private def movImm32 (a : Asm) (reg : Nat) (v : Nat) : Asm :=
  addBytes a ([rex false false false (reg >= 8), 0xB8 + (reg % 8)] ++
    u32Bytes (Int.ofNat v))

private def movAbsLabel (a : Asm) (reg : Nat) (target : String) : Asm :=
  let off := a.buf.size + 2
  let a' := addBytes a [rex true false false (reg >= 8), 0xB8 + (reg % 8)]
  let a'' := addBytes a' [0, 0, 0, 0, 0, 0, 0, 0]
  { a'' with abss := a''.abss.push { off := off, target := target } }

private def pushR (a : Asm) (reg : Nat) : Asm :=
  if reg >= 8 then addBytes a [0x41, 0x50 + (reg % 8)]
  else addBytes a [0x50 + reg]

private def popR (a : Asm) (reg : Nat) : Asm :=
  if reg >= 8 then addBytes a [0x41, 0x58 + (reg % 8)]
  else addBytes a [0x58 + reg]

private def aluRR (a : Asm) (w : Bool) (opcode : Nat) (dst src : Nat) : Asm :=
  addBytes a [rex w (src >= 8) false (dst >= 8), opcode, modrmRR src dst]

private def imulRR (a : Asm) (w : Bool) (dst src : Nat) : Asm :=
  addBytes a [rex w (dst >= 8) false (src >= 8), 0x0F, 0xAF,
    modrmRR dst src]

private def testRR (a : Asm) (r1 r2 : Nat) : Asm :=
  addBytes a [rex true (r2 >= 8) false (r1 >= 8), 0x85, modrmRR r2 r1]

private def aluUnary (a : Asm) (w : Bool) (subop reg : Nat) : Asm :=
  addBytes a [rex w false false (reg >= 8), 0xF7,
    0xC0 + (subop <<< 3) + (reg % 8)]

private def negR (a : Asm) (w : Bool) (reg : Nat) : Asm := aluUnary a w 3 reg
private def notR (a : Asm) (w : Bool) (reg : Nat) : Asm := aluUnary a w 2 reg
private def divR (a : Asm) (w : Bool) (reg : Nat) : Asm := aluUnary a w 6 reg
private def idivR (a : Asm) (w : Bool) (reg : Nat) : Asm := aluUnary a w 7 reg

private def shiftCl (a : Asm) (w : Bool) (subop reg : Nat) : Asm :=
  addBytes a [rex w false false (reg >= 8), 0xD3,
    0xC0 + (subop <<< 3) + (reg % 8)]

private def aluImm32 (a : Asm) (w : Bool) (subop reg : Nat) (imm : Int) : Asm :=
  addBytes a ([rex w false false (reg >= 8), 0x81,
    0xC0 + (subop <<< 3) + (reg % 8)] ++ u32Bytes imm)

private def addImm8Reg8 (a : Asm) (subop reg imm8 : Nat) : Asm :=
  addBytes a [rex false false false (reg >= 8), 0x80,
    0xC0 + (subop <<< 3) + (reg % 8), imm8 % 256]

private def memOp (a : Asm) (w : Bool) (opcode : List Nat)
    (reg base : Nat) (disp : Int) : Asm :=
  addBytes a ([rex w (reg >= 8) false (base >= 8)] ++ opcode ++
    modrmMem reg base disp)

private def movLoadMem64 (a : Asm) (dst base : Nat) (disp : Int) : Asm :=
  memOp a true [0x8B] dst base disp

private def movStoreMem64 (a : Asm) (src base : Nat) (disp : Int) : Asm :=
  memOp a true [0x89] src base disp

private def movStoreMem8 (a : Asm) (src8 base : Nat) (disp : Int) : Asm :=
  memOp a false [0x88] src8 base disp

private def movLoadMem8Z (a : Asm) (dst32 base : Nat) (disp : Int) : Asm :=
  memOp a false [0x0F, 0xB6] dst32 base disp

private def leaMem (a : Asm) (dst base : Nat) (disp : Int) : Asm :=
  memOp a true [0x8D] dst base disp

private def aluMem64 (a : Asm) (opcode reg base : Nat) (disp : Int) : Asm :=
  addBytes a ([rex true (reg >= 8) false (base >= 8), opcode] ++
    modrmMem reg base disp)

private def jmpL (a : Asm) (target : String) : Asm := emitRel a [0xE9] target
private def callL (a : Asm) (target : String) : Asm := emitRel a [0xE8] target
private def jccL (a : Asm) (cc : Nat) (target : String) : Asm :=
  emitRel a [0x0F, 0x80 + cc] target

private def setccAL (a : Asm) (cc : Nat) : Asm :=
  addBytes a [0x0F, 0x90 + cc, 0xC0]

private def setccCL (a : Asm) (cc : Nat) : Asm :=
  addBytes a [0x0F, 0x90 + cc, 0xC1]

private def movzbAlRax (a : Asm) : Asm :=
  addBytes a [0x48, 0x0F, 0xB6, 0xC0]

private def movzbClRcx (a : Asm) : Asm :=
  addBytes a [0x0F, 0xB6, 0xC9]

private def movsxd (a : Asm) (dst src : Nat) : Asm :=
  addBytes a [rex true (dst >= 8) false (src >= 8), 0x63, modrmRR dst src]

private def shrImm (a : Asm) (w : Bool) (reg : Nat) (imm : Nat) : Asm :=
  addBytes a [rex w false false (reg >= 8), 0xC1,
    0xC0 + (5 <<< 3) + (reg % 8), imm % 256]

private def shlImm (a : Asm) (w : Bool) (reg : Nat) (imm : Nat) : Asm :=
  addBytes a [rex w false false (reg >= 8), 0xC1,
    0xC0 + (4 <<< 3) + (reg % 8), imm % 256]

private def sarImm (a : Asm) (w : Bool) (reg : Nat) (imm : Nat) : Asm :=
  addBytes a [rex w false false (reg >= 8), 0xC1,
    0xC0 + (7 <<< 3) + (reg % 8), imm % 256]

private def movsxRaxAl (a : Asm) : Asm :=
  addBytes a [0x48, 0x0F, 0xBE, 0xC0]

private def movsxRaxAx (a : Asm) : Asm :=
  addBytes a [0x48, 0x0F, 0xBF, 0xC0]

private def movzxEaxAl (a : Asm) : Asm :=
  addBytes a [0x0F, 0xB6, 0xC0]

private def movzxEaxAx (a : Asm) : Asm :=
  addBytes a [0x0F, 0xB7, 0xC0]

private def movqXmm0Rax (a : Asm) : Asm :=
  addBytes a [0x66, 0x48, 0x0F, 0x6E, 0xC0]

private def movqXmm1Rcx (a : Asm) : Asm :=
  addBytes a [0x66, 0x48, 0x0F, 0x6E, 0xC9]

private def movqRaxXmm0 (a : Asm) : Asm :=
  addBytes a [0x66, 0x48, 0x0F, 0x7E, 0xC0]

private def sseXmm0Xmm1 (a : Asm) (opcode : Nat) : Asm :=
  addBytes a [0xF2, 0x0F, opcode, 0xC1]

private def ucomisdXmm0Xmm1 (a : Asm) : Asm :=
  addBytes a [0x66, 0x0F, 0x2E, 0xC1]

private def cqo (a : Asm) : Asm := addBytes a [0x48, 0x99]
private def cdq (a : Asm) : Asm := addBytes a [0x99]
private def retInsn (a : Asm) : Asm := addBytes a [0xC3]
private def syscallInsn (a : Asm) : Asm := addBytes a [0x0F, 0x05]
private def ud2Insn (a : Asm) : Asm := addBytes a [0x0F, 0x0B]

private def pushImm (a : Asm) (v : Nat) : Asm :=
  let a' := movImm64 a rax v
  pushR a' rax

private def canonicalize (a : Asm) (kind : TypeKind) : Asm :=
  match kind with
  | .i32 => movsxd a rax rax
  | .u32 => movRR32 a rax rax
  | _ => a

private def kindAt (m : Module) (idx : Nat) : Except String TypeKind := do
  match m.types.get? idx with
  | some t => pure t.kind
  | none => throw s!"type index {idx} is outside the type table"

private def typeAt (m : Module) (idx : Nat) : Except String IrType := do
  match m.types.get? idx with
  | some t => pure t
  | none => throw s!"type index {idx} is outside the type table"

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

private def requireInteger (kind : TypeKind) (what : String) :
    Except String Unit :=
  if isIntegerKind kind then pure ()
  else throw s!"{what} requires an integer type, got {kindName kind}"

private def fnLabel (fi : Nat) : String := s!"lore_fn_{fi}"
private def irLabel (fi idx : Nat) : String := s!"lore_fn_{fi}_lbl_{idx}"
private def strDataLabel (i : Nat) : String := s!"lore_str_data_{i}"
private def strDescLabel (i : Nat) : String := s!"lore_str_desc_{i}"
private def globalLabel (i : Nat) : String := s!"lore_global_{i}"

private def asciiBytes (s : String) : List Nat :=
  s.toList.map (fun c => c.toNat)

private def rtMsgAssert : String := "lang: runtime error: assertion failed\n"
private def rtMsgContract : String :=
  "lang: runtime error [R0004]: contract violation\n"
private def rtMsgOverflow : String :=
  "lang: runtime error [R0002]: integer overflow\n"
private def rtMsgDivzero : String :=
  "lang: runtime error [R0003]: divide by zero\n"
private def rtMsgBounds : String :=
  "lang: runtime error [R0001]: index out of bounds\n"
private def rtMsgCast : String :=
  "lang: runtime error [R0002]: cast out of range\n"
private def rtMsgOom : String :=
  "lang: runtime error: out of memory\n"
private def rtMsgNull : String :=
  "lang: runtime error [R0005]: null pointer dereference\n"
private def rtMsgDanglingView : String :=
  "lang: runtime error [R0007]: dangling view reference\n"
private def rtMsgReadonlyView : String :=
  "lang: runtime error [R0008]: mutation through read-only view\n"

private def boxCellMagic : Nat := 5498704127461382193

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

private def i64Bits (v : Int) : Nat := u64Of v

private def i32PushValue (v : Int) : Nat :=
  let lo := i64Bits v % 4294967296
  if lo >= 2147483648 then lo + 18446744069414584320 else lo

-- ---------------------------------------------------------------------------
-- Runtime helpers (syscall-only, no libc)
-- ---------------------------------------------------------------------------

private def emitRuntimeViewValidate (a0 : Asm) : Asm := Id.run do
  let a := a0
  -- view_validate: rdi = descriptor, rsi = require mutable (0/1)
  let a := addLabel a "lore_rt_view_validate"
  let a := testRR a rdi rdi
  let a := jccL a 4 "lore_rt_trap_dangling" -- jz null descriptor
  let a := movLoadMem64 a rcx rdi 16 -- flags
  let a := testRR a rsi rsi
  let a := jccL a 4 "lore_rt_vv_mut_ok" -- jz no mut requirement
  let a := aluImm32 a true 4 rcx 1 -- and rcx, 1
  let a := testRR a rcx rcx
  let a := jccL a 4 "lore_rt_trap_readonly"
  let a := movLoadMem64 a rcx rdi 16
  let a := addLabel a "lore_rt_vv_mut_ok"
  let a := movLoadMem64 a rdx rdi 0 -- target address
  let a := testRR a rdx rdx
  let a := jccL a 4 "lore_rt_trap_dangling"
  let a := movRR a r8 rcx
  let a := shrImm a true r8 1
  let a := aluImm32 a true 4 r8 3
  let a := movImm32 a r9 1
  let a := aluRR a true 0x39 r8 r9
  let a := jccL a 4 "lore_rt_vv_local"
  let a := movImm32 a r9 2
  let a := aluRR a true 0x39 r8 r9
  let a := jccL a 4 "lore_rt_vv_box"
  let a := retInsn a
  let a := addLabel a "lore_rt_vv_local"
  let a := movLoadMem64 a rdx rdi 24
  let a := testRR a rdx rdx
  let a := jccL a 4 "lore_rt_trap_dangling"
  let a := movLoadMem64 a r8 rdx 0
  let a := testRR a r8 r8
  let a := jccL a 4 "lore_rt_trap_dangling"
  let a := aluRR a true 0x39 rdx rsp
  let a := jccL a 2 "lore_rt_trap_dangling" -- jb
  let a := retInsn a
  let a := addLabel a "lore_rt_vv_box"
  let a := movLoadMem64 a r8 rdi 24
  let a := testRR a r8 r8
  let a := jccL a 4 "lore_rt_trap_dangling"
  let a := movLoadMem64 a r8 r8 0
  let a := movImm64 a r9 boxCellMagic
  let a := aluRR a true 0x39 r8 r9
  let a := jccL a 5 "lore_rt_trap_dangling" -- jne
  let a := retInsn a

  return a

private def emitRuntimeCode (a0 : Asm) : Asm := Id.run do
  let a := a0

  -- lore_rt_fatal: rdi=msg ptr, rsi=len, rdx=exit code
  let a := addLabel a "lore_rt_fatal"
  let a := movRR a r8 rdi
  let a := movRR a r9 rsi
  let a := movRR a r10 rdx
  let a := movImm32 a rdi 2
  let a := movRR a rsi r8
  let a := movRR a rdx r9
  let a := movImm32 a rax 1
  let a := syscallInsn a
  let a := movImm32 a rax 231
  let a := movRR32 a rdi r10
  let a := syscallInsn a
  let a := ud2Insn a

  -- trap_overflow
  let a := addLabel a "lore_rt_trap_overflow"
  let a := movAbsLabel a rdi "lore_rt_msg_overflow"
  let a := movImm32 a rsi rtMsgOverflow.toList.length
  let a := movImm32 a rdx 101
  let a := jmpL a "lore_rt_fatal"

  -- trap_divzero
  let a := addLabel a "lore_rt_trap_divzero"
  let a := movAbsLabel a rdi "lore_rt_msg_divzero"
  let a := movImm32 a rsi rtMsgDivzero.toList.length
  let a := movImm32 a rdx 101
  let a := jmpL a "lore_rt_fatal"

  -- trap_bounds
  let a := addLabel a "lore_rt_trap_bounds"
  let a := movAbsLabel a rdi "lore_rt_msg_bounds"
  let a := movImm32 a rsi rtMsgBounds.toList.length
  let a := movImm32 a rdx 101
  let a := jmpL a "lore_rt_fatal"

  -- trap_cast
  let a := addLabel a "lore_rt_trap_cast"
  let a := movAbsLabel a rdi "lore_rt_msg_cast"
  let a := movImm32 a rsi rtMsgCast.toList.length
  let a := movImm32 a rdx 101
  let a := jmpL a "lore_rt_fatal"

  -- trap_oom
  let a := addLabel a "lore_rt_trap_oom"
  let a := movAbsLabel a rdi "lore_rt_msg_oom"
  let a := movImm32 a rsi rtMsgOom.toList.length
  let a := movImm32 a rdx 1
  let a := jmpL a "lore_rt_fatal"

  -- alloc: rdi = requested bytes; returns rax = 8-byte aligned pointer.
  -- Bump allocation over the zero-initialized RW heap arena.
  let a := addLabel a "lore_rt_alloc"
  let a := aluImm32 a true 0 rdi 7
  let a := shrImm a true rdi 3
  let a := shlImm a true rdi 3
  let a := movAbsLabel a rcx "lore_heap_cur"
  let a := movLoadMem64 a rdx rcx 0
  let a := movRR a rax rdx
  let a := aluRR a true 0x01 rax rdi
  -- catch 64-bit wrap of old + size
  let a := jccL a 2 "lore_rt_trap_oom" -- jb
  let a := movAbsLabel a r8 "lore_heap_limit"
  let a := aluRR a true 0x39 rax r8 -- cmp rax, limit
  let a := jccL a 7 "lore_rt_trap_oom" -- ja
  let a := movStoreMem64 a rax rcx 0
  let a := movRR a rax rdx
  let a := retInsn a

  -- trap_null
  let a := addLabel a "lore_rt_trap_null"
  let a := movAbsLabel a rdi "lore_rt_msg_null"
  let a := movImm32 a rsi rtMsgNull.toList.length
  let a := movImm32 a rdx 101
  let a := jmpL a "lore_rt_fatal"

  -- trap_dangling_view
  let a := addLabel a "lore_rt_trap_dangling"
  let a := movAbsLabel a rdi "lore_rt_msg_dangling"
  let a := movImm32 a rsi rtMsgDanglingView.toList.length
  let a := movImm32 a rdx 101
  let a := jmpL a "lore_rt_fatal"

  -- trap_readonly_view
  let a := addLabel a "lore_rt_trap_readonly"
  let a := movAbsLabel a rdi "lore_rt_msg_readonly"
  let a := movImm32 a rsi rtMsgReadonlyView.toList.length
  let a := movImm32 a rdx 101
  let a := jmpL a "lore_rt_fatal"

  let a := emitRuntimeViewValidate a

  -- write_str: rdi=descriptor, esi=fd
  let a := addLabel a "lore_rt_write_str"
  let a := movRR a r8 rdi
  let a := movRR32 a rdi rsi
  let a := movLoadMem64 a rsi r8 0
  let a := movLoadMem64 a rdx r8 8
  let a := movImm32 a rax 1
  let a := syscallInsn a
  let a := retInsn a

  -- print_str
  let a := addLabel a "lore_rt_print_str"
  let a := movImm32 a rsi 1
  let a := jmpL a "lore_rt_write_str"

  -- eprint_str
  let a := addLabel a "lore_rt_eprint_str"
  let a := movImm32 a rsi 2
  let a := jmpL a "lore_rt_write_str"

  -- print_nl
  let a := addLabel a "lore_rt_print_nl"
  let a := movImm32 a rdi 1
  let a := movAbsLabel a rsi "lore_rt_lit_nl"
  let a := movImm32 a rdx 1
  let a := movImm32 a rax 1
  let a := syscallInsn a
  let a := retInsn a

  -- eprint_nl
  let a := addLabel a "lore_rt_eprint_nl"
  let a := movImm32 a rdi 2
  let a := movAbsLabel a rsi "lore_rt_lit_nl"
  let a := movImm32 a rdx 1
  let a := movImm32 a rax 1
  let a := syscallInsn a
  let a := retInsn a

  -- print_u64
  let a := addLabel a "lore_rt_print_u64"
  let a := aluImm32 a true 5 rsp 40
  let a := movRR a rax rdi
  let a := leaMem a rsi rsp 40
  let a := movImm32 a rcx 10
  let a := addLabel a "lore_rt_pu64_loop"
  let a := aluRR a false 0x31 rdx rdx
  let a := divR a true rcx
  let a := addImm8Reg8 a 0 rdx 48
  let a := aluImm32 a true 5 rsi 1
  let a := movStoreMem8 a rdx rsi 0
  let a := testRR a rax rax
  let a := jccL a 5 "lore_rt_pu64_loop" -- jnz
  let a := leaMem a rdx rsp 40
  let a := aluRR a true 0x29 rdx rsi -- sub rdx, rsi
  let a := movImm32 a rdi 1
  let a := movImm32 a rax 1
  let a := syscallInsn a
  let a := aluImm32 a true 0 rsp 40
  let a := retInsn a

  -- print_i64
  let a := addLabel a "lore_rt_print_i64"
  let a := testRR a rdi rdi
  let a := jccL a 9 "lore_rt_pi64_pos" -- jns
  let a := movRR a r8 rdi
  let a := movImm32 a rdi 1
  let a := movAbsLabel a rsi "lore_rt_lit_minus"
  let a := movImm32 a rdx 1
  let a := movImm32 a rax 1
  let a := syscallInsn a
  let a := movRR a rdi r8
  let a := negR a true rdi
  let a := addLabel a "lore_rt_pi64_pos"
  let a := jmpL a "lore_rt_print_u64"

  -- print_u32
  let a := addLabel a "lore_rt_print_u32"
  let a := movRR32 a rdi rdi
  let a := jmpL a "lore_rt_print_u64"

  -- print_i32
  let a := addLabel a "lore_rt_print_i32"
  let a := movsxd a rdi rdi
  let a := jmpL a "lore_rt_print_i64"

  -- print_bool
  let a := addLabel a "lore_rt_print_bool"
  let a := testRR a rdi rdi
  let a := jccL a 4 "lore_rt_pb_false" -- jz
  let a := movAbsLabel a rsi "lore_rt_lit_true"
  let a := movImm32 a rdx 4
  let a := jmpL a "lore_rt_pb_write"
  let a := addLabel a "lore_rt_pb_false"
  let a := movAbsLabel a rsi "lore_rt_lit_false"
  let a := movImm32 a rdx 5
  let a := addLabel a "lore_rt_pb_write"
  let a := movImm32 a rdi 1
  let a := movImm32 a rax 1
  let a := syscallInsn a
  let a := retInsn a

  -- assert
  let a := addLabel a "lore_rt_assert"
  let a := testRR a rdi rdi
  let a := jccL a 5 "lore_rt_assert_ok"
  let a := movAbsLabel a rdi "lore_rt_msg_assert"
  let a := movImm32 a rsi rtMsgAssert.toList.length
  let a := movImm32 a rdx 1
  let a := jmpL a "lore_rt_fatal"
  let a := addLabel a "lore_rt_assert_ok"
  let a := retInsn a

  -- contract
  let a := addLabel a "lore_rt_contract"
  let a := testRR a rdi rdi
  let a := jccL a 5 "lore_rt_contract_ok"
  let a := movAbsLabel a rdi "lore_rt_msg_contract"
  let a := movImm32 a rsi rtMsgContract.toList.length
  let a := movImm32 a rdx 101
  let a := jmpL a "lore_rt_fatal"
  let a := addLabel a "lore_rt_contract_ok"
  let a := retInsn a

  -- str_len
  let a := addLabel a "lore_rt_str_len"
  let a := movLoadMem64 a rax rdi 8
  let a := movRR32 a rax rax
  let a := retInsn a

  -- str_eq
  let a := addLabel a "lore_rt_str_eq"
  let a := movLoadMem64 a rcx rdi 8
  let a := aluMem64 a 0x3B rcx rsi 8
  let a := jccL a 5 "lore_rt_seq_no"
  let a := movLoadMem64 a r8 rdi 0
  let a := movLoadMem64 a r9 rsi 0
  let a := testRR a rcx rcx
  let a := jccL a 4 "lore_rt_seq_yes"
  let a := addLabel a "lore_rt_seq_loop"
  let a := movLoadMem8Z a rax r8 0
  let a := movLoadMem8Z a rdx r9 0
  let a := aluRR a false 0x39 rax rdx -- cmp eax, edx
  let a := jccL a 5 "lore_rt_seq_no"
  let a := aluImm32 a true 0 r8 1
  let a := aluImm32 a true 0 r9 1
  let a := aluImm32 a true 5 rcx 1
  let a := jccL a 5 "lore_rt_seq_loop"
  let a := addLabel a "lore_rt_seq_yes"
  let a := movImm32 a rax 1
  let a := retInsn a
  let a := addLabel a "lore_rt_seq_no"
  let a := aluRR a false 0x31 rax rax
  let a := retInsn a

  -- str_cmp
  let a := addLabel a "lore_rt_str_cmp"
  let a := movLoadMem64 a r10 rdi 8
  let a := movLoadMem64 a r11 rsi 8
  let a := movRR a rcx r10
  let a := aluRR a true 0x39 rcx r11
  let a := jccL a 6 "lore_rt_sc_minok" -- jbe
  let a := movRR a rcx r11
  let a := addLabel a "lore_rt_sc_minok"
  let a := movLoadMem64 a r8 rdi 0
  let a := movLoadMem64 a r9 rsi 0
  let a := testRR a rcx rcx
  let a := jccL a 4 "lore_rt_sc_tail"
  let a := addLabel a "lore_rt_sc_loop"
  let a := movLoadMem8Z a rax r8 0
  let a := movLoadMem8Z a rdx r9 0
  let a := aluRR a false 0x39 rax rdx
  let a := jccL a 2 "lore_rt_sc_less" -- jb
  let a := jccL a 7 "lore_rt_sc_greater" -- ja
  let a := aluImm32 a true 0 r8 1
  let a := aluImm32 a true 0 r9 1
  let a := aluImm32 a true 5 rcx 1
  let a := jccL a 5 "lore_rt_sc_loop"
  let a := addLabel a "lore_rt_sc_tail"
  let a := aluRR a true 0x39 r10 r11
  let a := jccL a 2 "lore_rt_sc_less"
  let a := jccL a 7 "lore_rt_sc_greater"
  let a := aluRR a false 0x31 rax rax
  let a := retInsn a
  let a := addLabel a "lore_rt_sc_less"
  let a := movImm64 a rax 18446744073709551615
  let a := retInsn a
  let a := addLabel a "lore_rt_sc_greater"
  let a := movImm32 a rax 1
  let a := retInsn a

  return a

-- ---------------------------------------------------------------------------
-- IR instruction emission
-- ---------------------------------------------------------------------------

private def emitAddSubMul (a : Asm) (op : Opcode) (kind : TypeKind) :
    Except String Asm := do
  requireInteger kind "integer arithmetic"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let a := popR a rcx
  let a := popR a rax
  let a := match op with
    | .add => aluRR a is64 0x01 rax rcx
    | .sub => aluRR a is64 0x29 rax rcx
    | .mul => imulRR a is64 rax rcx
    | _ => aluRR a is64 0x01 rax rcx
  let a := if signed then jccL a 0 "lore_rt_trap_overflow" else a
  let a := canonicalize a kind
  let a := pushR a rax
  pure a

private def emitPtrArith (a0 : Asm) (op : Opcode) : Except String Asm := do
  -- Our heap/local/global storage is uniformly 8-byte cells, so pointer
  -- arithmetic scales the integer index by 8 bytes and skips overflow traps.
  let a := popR a0 rcx
  let a := popR a rax
  let a := shlImm a true rcx 3
  let a := match op with
    | .add => aluRR a true 0x01 rax rcx
    | .sub => aluRR a true 0x29 rax rcx
    | _ => a
  pure (pushR a rax)

private def emitF64Binop (a0 : Asm) (op : Opcode) : Except String Asm := do
  let opcode ← match op with
    | .add => pure 0x58
    | .sub => pure 0x5C
    | .mul => pure 0x59
    | .div => pure 0x5E
    | _ => throw s!"f64 arithmetic does not support {repr op}"
  let a := popR a0 rcx
  let a := popR a rax
  let a := movqXmm0Rax a
  let a := movqXmm1Rcx a
  let a := sseXmm0Xmm1 a opcode
  let a := movqRaxXmm0 a
  pure (pushR a rax)

private def emitDivMod (a0 : Asm) (op : Opcode) (kind : TypeKind)
    (fi idx : Nat) : Except String Asm := do
  requireInteger kind "div/mod"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let okLabel := s!"lore_fn_{fi}_divok_{idx}"
  let a := popR a0 rcx
  let a := popR a rax
  let a := testRR a rcx rcx
  let a := jccL a 4 "lore_rt_trap_divzero"
  let a := if signed then
      let minBits := if is64 then 9223372036854775808 else 18446744071562067968
      let a := movImm64 a rdx minBits
      let a := aluRR a true 0x39 rax rdx -- cmp rax, rdx
      let a := jccL a 5 okLabel
      let a := aluImm32 a true 7 rcx 0xFFFFFFFF -- cmp rcx, -1
      let a := jccL a 5 okLabel
      let a := jmpL a "lore_rt_trap_overflow"
      let a := addLabel a okLabel
      let a := if is64 then cqo a else cdq a
      idivR a is64 rcx
    else
      let a := aluRR a false 0x31 rdx rdx
      divR a is64 rcx
  let a := if op == .mod then
      if is64 then movRR a rax rdx else movRR32 a rax rdx
    else a
  let a := canonicalize a kind
  let a := pushR a rax
  pure a

private def ccForCmp (op : Opcode) (signed : Bool) : Except String Nat :=
  match op with
  | .eq => pure 4
  | .ne => pure 5
  | .lt => pure (if signed then 0xC else 2)
  | .le => pure (if signed then 0xE else 6)
  | .gt => pure (if signed then 0xF else 7)
  | .ge => pure (if signed then 0xD else 3)
  | _ => throw "internal error: not a comparison opcode"

private def emitCompare (a : Asm) (op : Opcode) (kind : TypeKind) :
    Except String Asm := do
  if kind == .str then
    let a := popR a rcx
    let a := popR a rax
    let a := movRR a rdi rax
    let a := movRR a rsi rcx
    if op == .eq || op == .ne then
      let a := callL a "lore_rt_str_eq"
      let a := if op == .ne then aluImm32 a true 6 rax 1 else a
      let a := pushR a rax
      pure a
    else
      let cc ← ccForCmp op true
      let a := callL a "lore_rt_str_cmp"
      let a := testRR a rax rax
      let a := setccAL a cc
      let a := movzbAlRax a
      let a := pushR a rax
      pure a
  else if kind == .f64 then
    let a := popR a rcx
    let a := popR a rax
    let a := movqXmm0Rax a
    let a := movqXmm1Rcx a
    let a := ucomisdXmm0Xmm1 a
    match op with
    | .eq =>
      let a := setccAL a 4
      let a := setccCL a 0xB -- setnp (ordered)
      let a := movzbAlRax a
      let a := movzbClRcx a
      let a := aluRR a false 0x21 rax rcx -- and
      pure (pushR a rax)
    | .ne =>
      let a := setccAL a 5
      let a := setccCL a 0xA -- setp
      let a := movzbAlRax a
      let a := movzbClRcx a
      let a := aluRR a false 0x09 rax rcx -- or
      pure (pushR a rax)
    | .lt =>
      let a := setccAL a 2 -- setb
      let a := setccCL a 0xB -- setnp
      let a := movzbAlRax a
      let a := movzbClRcx a
      let a := aluRR a false 0x21 rax rcx
      pure (pushR a rax)
    | .le =>
      let a := setccAL a 6 -- setbe
      let a := setccCL a 0xB -- setnp
      let a := movzbAlRax a
      let a := movzbClRcx a
      let a := aluRR a false 0x21 rax rcx
      pure (pushR a rax)
    | .gt =>
      let a := setccAL a 7 -- seta
      let a := movzbAlRax a
      pure (pushR a rax)
    | .ge =>
      let a := setccAL a 3 -- setae
      let a := movzbAlRax a
      pure (pushR a rax)
    | _ => throw s!"f64 comparison is unsupported for {repr op}"
  else if kind == .bool then
    if op != .eq && op != .ne then
      throw s!"bool comparison only supports eq/ne, got {repr op}"
    let cc ← ccForCmp op false
    let a := popR a rcx
    let a := popR a rax
    let a := aluRR a false 0x39 rax rcx
    let a := setccAL a cc
    let a := movzbAlRax a
    let a := pushR a rax
    pure a
  else if isIntegerKind kind then
    let is64 := is64Kind kind
    let signed := isSignedKind kind
    let cc ← ccForCmp op signed
    let a := popR a rcx
    let a := popR a rax
    let a := aluRR a is64 0x39 rax rcx
    let a := setccAL a cc
    let a := movzbAlRax a
    let a := pushR a rax
    pure a
  else
    throw s!"comparison is unsupported for type {kindName kind}"

private def expectArity (name : String) (got want : Nat) :
    Except String Unit :=
  if got != want then
    throw s!"builtin {name} expects {want} argument(s), got {got}"
  else pure ()

private def builtinCall (a : Asm) (id argc : Nat) : Except String Asm := do
  match id with
  | 0 => do
    expectArity "print_str" argc 1
    pure (callL (popR a rdi) "lore_rt_print_str")
  | 1 => do
    expectArity "print_i32" argc 1
    pure (callL (popR a rdi) "lore_rt_print_i32")
  | 2 => do
    expectArity "print_i64" argc 1
    pure (callL (popR a rdi) "lore_rt_print_i64")
  | 3 => do
    expectArity "print_u32" argc 1
    pure (callL (popR a rdi) "lore_rt_print_u32")
  | 4 => do
    expectArity "print_u64" argc 1
    pure (callL (popR a rdi) "lore_rt_print_u64")
  | 5 => do
    expectArity "print_bool" argc 1
    pure (callL (popR a rdi) "lore_rt_print_bool")
  | 6 => do
    expectArity "print_nl" argc 0
    pure (callL a "lore_rt_print_nl")
  | 7 => do
    expectArity "eprint_str" argc 1
    pure (callL (popR a rdi) "lore_rt_eprint_str")
  | 8 => do
    expectArity "eprint_nl" argc 0
    pure (callL a "lore_rt_eprint_nl")
  | 9 => do
    expectArity "assert" argc 1
    pure (callL (popR a rdi) "lore_rt_assert")
  | 10 => do
    expectArity "str_len" argc 1
    let a := popR a rdi
    let a := callL a "lore_rt_str_len"
    pure (pushR a rax)
  | 73 => do
    expectArity "contract" argc 1
    pure (callL (popR a rdi) "lore_rt_contract")
  | _ => throw s!"unsupported CALL_BUILTIN id {id} (argc {argc})"

private def externSymbol (fi : Nat) (fn : Function) : String :=
  match fn.name with
  | some nm => s!"lore_extern_{fi}_{nm}"
  | none => s!"lore_extern_{fi}"

private def emitCall (a : Asm) (m : Module) (ins : Instr) :
    Except String Asm := do
  let callee ← match m.functions.get? ins.a with
    | some f => pure f
    | none => throw s!"call target {ins.a} is outside the function table"
  let n := callee.params.size
  let sym := if callee.isExtern then externSymbol ins.a callee
    else fnLabel ins.a
  let argRegs : Array Nat := #[rdi, rsi, rdx, rcx, r8, r9]
  let mut a := a
  let regCount := if n < 6 then n else 6
  for k in [:regCount] do
    let off := 8 * (n - 1 - k)
    let reg := argRegs[k]!
    a := movLoadMem64 a reg rsp (Int.ofNat off)
  if n > 6 then
    let extra := n - 6
    a := aluImm32 a true 5 rsp (Int.ofNat (8 * extra))
    for j in [:extra] do
      let srcOff := 8 * extra + 8 * (n - 1 - (6 + j))
      let dstOff := 8 * j
      a := movLoadMem64 a r11 rsp (Int.ofNat srcOff)
      a := movStoreMem64 a r11 rsp (Int.ofNat dstOff)
  a := callL a sym
  let popBytes := if n > 6 then 8 * (2 * n - 6) else 8 * n
  if popBytes > 0 then
    a := aluImm32 a true 0 rsp (Int.ofNat popBytes)
  let retKind ← kindAt m callee.retType
  if retKind != .void then
    a := pushR a rax
  pure a

private def castKindIsSigned : Nat → Bool
  | 2 | 3 | 4 | 5 | 10 => true
  | _ => false

private def castKindWidth : Nat → Nat
  | 2 => 8
  | 3 => 16
  | 4 => 32
  | 5 => 64
  | 6 => 8
  | 7 => 16
  | 8 => 32
  | 9 => 64
  | 10 => 64
  | 11 => 64
  | _ => 0

private def emitRangeCheck (a0 : Asm) (srcKind dstKind : Nat) : Except String Asm := do
  let sw := castKindWidth srcKind
  let dw := castKindWidth dstKind
  if sw == 0 || dw == 0 then
    throw s!"cast uses unsupported integer kind (source {srcKind}, target {dstKind})"
  let sSigned := castKindIsSigned srcKind
  let dSigned := castKindIsSigned dstKind
  let a := a0
  if sSigned && dSigned then
    if dw < 64 then
      let maxV := 2 ^ (dw - 1) - 1
      let minV := 18446744073709551616 - 2 ^ (dw - 1)
      let a := movImm64 a r8 maxV
      let a := aluRR a true 0x39 rax r8 -- cmp rax, max
      let a := jccL a 0xF "lore_rt_trap_cast" -- jg
      let a := movImm64 a r8 minV
      let a := aluRR a true 0x39 rax r8
      pure (jccL a 0xC "lore_rt_trap_cast") -- jl
    else pure a
  else if sSigned && !dSigned then
    let a := testRR a rax rax
    let a := jccL a 8 "lore_rt_trap_cast" -- js: negative
    if dw < 64 then
      let maxV := 2 ^ dw - 1
      let a := movImm64 a r8 maxV
      let a := aluRR a true 0x39 rax r8
      pure (jccL a 7 "lore_rt_trap_cast") -- ja
    else pure a
  else if !sSigned && dSigned then
    let maxV := if dw == 64 then 2 ^ 63 - 1 else 2 ^ (dw - 1) - 1
    let a := movImm64 a r8 maxV
    let a := aluRR a true 0x39 rax r8
    pure (jccL a 7 "lore_rt_trap_cast") -- ja
  else
    if dw < 64 then
      let maxV := 2 ^ dw - 1
      let a := movImm64 a r8 maxV
      let a := aluRR a true 0x39 rax r8
      pure (jccL a 7 "lore_rt_trap_cast")
    else pure a

private def emitCast (a0 : Asm) (ins : Instr) : Except String Asm := do
  let srcKind := ins.b % 256
  let dstKind := ins.a
  let unchecked := (ins.b &&& 0x100) != 0
  let a := popR a0 rax
  let a ← if unchecked then pure a
    else emitRangeCheck a srcKind dstKind
  let a := match dstKind with
    | 2 => movsxRaxAl a
    | 3 => movsxRaxAx a
    | 4 => movsxd a rax rax
    | 5 => a
    | 6 => movzxEaxAl a
    | 7 => movzxEaxAx a
    | 8 => movRR32 a rax rax
    | 9 | 10 | 11 => a
    | _ => a
  pure (pushR a rax)

private def emitInstr (m : Module) (fi : Nat) (fn : Function) (idx : Nat)
    (ins : Instr) (a0 : Asm) : Except String Asm := do
  let a := a0
  match ins.op with
  | .nop => pure a
  | .label => pure (addLabel a (irLabel fi ins.a))
  | .pushI32 => pure (pushImm a (i32PushValue ins.i64))
  | .pushI64 => pure (pushImm a (i64Bits ins.i64))
  | .pushU32 => pure (pushImm a (ins.u64 % 4294967296))
  | .pushU64 => pure (pushImm a (ins.u64 % 18446744073709551616))
  | .pushBool => pure (pushImm a (if ins.u64 != 0 then 1 else 0))
  | .pushF64 =>
    pure (pushImm a (ins.f64Bits % 18446744073709551616))
  | .pushStr =>
    let a := movAbsLabel a rax (strDescLabel ins.a)
    pure (pushR a rax)
  | .loadLocal =>
    if ins.a >= fn.locals.size then
      throw s!"load_local index {ins.a} out of range"
    let a := movLoadMem64 a rax rbp (-(Int.ofNat (8 * (ins.a + 1))))
    pure (pushR a rax)
  | .storeLocal =>
    if ins.a >= fn.locals.size then
      throw s!"store_local index {ins.a} out of range"
    let a := popR a rax
    pure (movStoreMem64 a rax rbp (-(Int.ofNat (8 * (ins.a + 1)))))
  | .loadGlobal =>
    if ins.a >= m.globals.size then
      throw s!"load_global index {ins.a} out of range"
    let a := movAbsLabel a rcx (globalLabel ins.a)
    let a := movLoadMem64 a rax rcx 0
    pure (pushR a rax)
  | .storeGlobal =>
    if ins.a >= m.globals.size then
      throw s!"store_global index {ins.a} out of range"
    let a := popR a rax
    let a := movAbsLabel a rcx (globalLabel ins.a)
    pure (movStoreMem64 a rax rcx 0)
  | .dup =>
    let a := popR a rax
    let a := pushR a rax
    pure (pushR a rax)
  | .pop => pure (aluImm32 a true 0 rsp 8)
  | .add | .sub | .mul =>
    let k ← kindAt m ins.type
    if k == .f64 then emitF64Binop a ins.op
    else if (ins.op == .add || ins.op == .sub) && ins.a == 1 then
      emitPtrArith a ins.op
    else emitAddSubMul a ins.op k
  | .div =>
    let k ← kindAt m ins.type
    if k == .f64 then emitF64Binop a ins.op else emitDivMod a ins.op k fi idx
  | .mod =>
    let k ← kindAt m ins.type
    emitDivMod a ins.op k fi idx
  | .neg =>
    let k ← kindAt m ins.type
    if k == .f64 then
      let a := popR a rax
      let a := movImm64 a rcx 9223372036854775808
      let a := aluRR a true 0x31 rax rcx
      pure (pushR a rax)
    else do
      requireInteger k "neg"
      let signed := isSignedKind k
      let is64 := is64Kind k
      let a := popR a rax
      let a := negR a is64 rax
      let a := if signed then jccL a 0 "lore_rt_trap_overflow" else a
      let a := canonicalize a k
      pure (pushR a rax)
  | .not =>
    let k ← kindAt m ins.type
    if k != .bool then throw s!"not requires bool, got {kindName k}"
    let a := popR a rax
    let a := aluImm32 a true 6 rax 1
    pure (pushR a rax)
  | .bitnot =>
    let k ← kindAt m ins.type
    requireInteger k "bitnot"
    let a := popR a rax
    let a := notR a (is64Kind k) rax
    let a := canonicalize a k
    pure (pushR a rax)
  | .bitand | .bitor | .bitxor | .shl | .shr =>
    let k ← kindAt m ins.type
    requireInteger k "bitwise/shift operation"
    let is64 := is64Kind k
    let signed := isSignedKind k
    let a := popR a rcx
    let a := popR a rax
    let a := match ins.op with
      | .bitand => aluRR a is64 0x21 rax rcx
      | .bitor => aluRR a is64 0x09 rax rcx
      | .bitxor => aluRR a is64 0x31 rax rcx
      | .shl => shiftCl a is64 4 rax
      | .shr => shiftCl a is64 (if signed then 7 else 5) rax
      | _ => a
    let a := canonicalize a k
    pure (pushR a rax)
  | .eq | .ne | .lt | .le | .gt | .ge =>
    let k ← kindAt m ins.type
    emitCompare a ins.op k
  | .jmp => pure (jmpL a (irLabel fi ins.a))
  | .jz =>
    let a := popR a rax
    let a := testRR a rax rax
    pure (jccL a 4 (irLabel fi ins.a))
  | .jnz =>
    let a := popR a rax
    let a := testRR a rax rax
    pure (jccL a 5 (irLabel fi ins.a))
  | .call => emitCall a m ins
  | .callBuiltin => builtinCall a ins.a ins.b
  | .ret =>
    let k ← kindAt m ins.type
    let a := if k == .void then a else popR a rax
    let a := movRR a rsp rbp
    let a := popR a rbp
    pure (retInsn a)
  | .strLen =>
    let a := popR a rdi
    let a := callL a "lore_rt_str_len"
    pure (pushR a rax)
  | .strGet =>
    let a := popR a rcx -- index
    let a := popR a rdx -- string descriptor
    let a := movLoadMem64 a r8 rdx 8 -- length
    let a := aluRR a true 0x39 rcx r8 -- cmp index, length
    let a := jccL a 3 "lore_rt_trap_bounds" -- jae
    let a := movLoadMem64 a rax rdx 0 -- data pointer
    let a := aluRR a true 0x01 rax rcx
    let a := movLoadMem8Z a rax rax 0
    pure (pushR a rax)
  | .cast => emitCast a ins
  | .arrayNew =>
    let count := ins.a
    let words := if count == 0 then 1 else count
    let a := movImm64 a rdi (8 * words)
    let a := callL a "lore_rt_alloc"
    let a := movRR a r8 rax
    let mut acc := a
    for k in [:count] do
      acc := movLoadMem64 acc rax rsp (Int.ofNat (8 * (count - 1 - k)))
      acc := movStoreMem64 acc rax r8 (Int.ofNat (8 * k))
    let a := if count > 0 then aluImm32 acc true 0 rsp (Int.ofNat (8 * count)) else acc
    pure (pushR a r8)
  | .arrayGet =>
    let t ← typeAt m ins.type
    if t.kind != .array then throw "array.get requires an array type"
    if t.len < 0 then throw "array type has negative length"
    let len := t.len.toNat
    let a := popR a rcx -- index
    let a := popR a rdx -- array pointer
    let a := movImm64 a r8 len
    let a := aluRR a true 0x39 rcx r8 -- cmp index, len
    let a := jccL a 3 "lore_rt_trap_bounds" -- jae
    let a := shlImm a true rcx 3
    let a := aluRR a true 0x01 rcx rdx
    let a := movLoadMem64 a rax rcx 0
    pure (pushR a rax)
  | .arraySet =>
    let t ← typeAt m ins.type
    if t.kind != .array then throw "array.set requires an array type"
    if t.len < 0 then throw "array type has negative length"
    let len := t.len.toNat
    let words := if len == 0 then 1 else len
    let a := popR a rdx -- value
    let a := popR a rcx -- index
    let a := popR a rsi -- array pointer
    let a := movRR a r9 rcx
    let a := movRR a r10 rdx
    let a := movRR a r11 rsi
    let a := movImm64 a r8 len
    let a := aluRR a true 0x39 r9 r8
    let a := jccL a 3 "lore_rt_trap_bounds"
    let a := movImm64 a rdi (8 * words)
    let a := callL a "lore_rt_alloc"
    let a := movRR a r8 rax
    let mut acc := a
    for k in [:len] do
      acc := movLoadMem64 acc rax r11 (Int.ofNat (8 * k))
      acc := movStoreMem64 acc rax r8 (Int.ofNat (8 * k))
    let a := movRR acc rax r9
    let a := shlImm a true rax 3
    let a := aluRR a true 0x01 rax r8
    let a := movStoreMem64 a r10 rax 0
    pure (pushR a r8)
  | .structNew =>
    let count := ins.a
    let words := if count == 0 then 1 else count
    let a := movImm64 a rdi (8 * words)
    let a := callL a "lore_rt_alloc"
    let a := movRR a r8 rax
    let mut acc := a
    for k in [:count] do
      acc := movLoadMem64 acc rax rsp (Int.ofNat (8 * (count - 1 - k)))
      acc := movStoreMem64 acc rax r8 (Int.ofNat (8 * k))
    let a := if count > 0 then aluImm32 acc true 0 rsp (Int.ofNat (8 * count)) else acc
    pure (pushR a r8)
  | .structGet =>
    let t ← typeAt m ins.type
    if t.kind != .struct then throw "struct.get requires a struct type"
    if ins.a >= t.fields.size then throw "struct.get field index out of range"
    let a := popR a rax
    let a := movLoadMem64 a rax rax (Int.ofNat (8 * ins.a))
    pure (pushR a rax)
  | .structSet =>
    let t ← typeAt m ins.type
    if t.kind != .struct then throw "struct.set requires a struct type"
    if ins.a >= t.fields.size then throw "struct.set field index out of range"
    let words := if t.fields.size == 0 then 1 else t.fields.size
    let a := popR a rdx -- value
    let a := popR a rsi -- struct pointer
    let a := movRR a r11 rsi
    let a := movRR a r9 rdx
    let a := movImm64 a rdi (8 * words)
    let a := callL a "lore_rt_alloc"
    let a := movRR a r8 rax
    let mut acc := a
    for k in [:t.fields.size] do
      acc := movLoadMem64 acc rax r11 (Int.ofNat (8 * k))
      acc := movStoreMem64 acc rax r8 (Int.ofNat (8 * k))
    let a := movStoreMem64 acc r9 r8 (Int.ofNat (8 * ins.a))
    pure (pushR a r8)
  | .enumNew =>
    let t ← typeAt m ins.type
    if t.kind != .enum then throw "enum.new requires an enum type"
    if ins.a >= t.variants.size then throw "enum.new variant index out of range"
    let count := ins.b
    let words := 1 + count
    let a := movImm64 a rdi (8 * words)
    let a := callL a "lore_rt_alloc"
    let a := movRR a r8 rax
    let a := movImm64 a rax ins.a
    let a := movStoreMem64 a rax r8 0
    let mut acc := a
    for k in [:count] do
      acc := movLoadMem64 acc rax rsp (Int.ofNat (8 * (count - 1 - k)))
      acc := movStoreMem64 acc rax r8 (Int.ofNat (8 * (1 + k)))
    let a := if count > 0 then aluImm32 acc true 0 rsp (Int.ofNat (8 * count)) else acc
    pure (pushR a r8)
  | .enumTag =>
    let a := popR a rax
    let a := movLoadMem64 a rax rax 0
    let a := movsxd a rax rax
    pure (pushR a rax)
  | .enumPayload =>
    let a := popR a rax
    let a := movLoadMem64 a rax rax (Int.ofNat (8 * (1 + ins.b)))
    pure (pushR a rax)
  | .boxNew =>
    let a := popR a r10
    let a := movImm32 a rdi 24
    let a := callL a "lore_rt_alloc"
    let a := movRR a r8 rax
    let a := movImm64 a r9 boxCellMagic
    let a := movStoreMem64 a r9 r8 0
    let a := movStoreMem64 a r10 r8 16
    let a := leaMem a rax r8 16
    pure (pushR a rax)
  | .boxGet =>
    let a := popR a rax
    let a := movLoadMem64 a rax rax 0
    pure (pushR a rax)
  | .boxSet =>
    let a := popR a r10
    let a := popR a rax
    let a := movStoreMem64 a r10 rax 0
    pure (pushR a r10)
  | .boxFree =>
    let a := popR a rax
    let a := testRR a rax rax
    let a := jccL a 4 "lore_rt_trap_dangling"
    let a := aluRR a false 0x31 rdx rdx
    let a := movStoreMem64 a rdx rax (-16)
    pure a
  | .laddrLocal =>
    if ins.a >= fn.locals.size then
      throw s!"laddr_local index {ins.a} out of range"
    let a := leaMem a rax rbp (-(Int.ofNat (8 * (ins.a + 1))))
    pure (pushR a rax)
  | .laddrGlobal =>
    if ins.a >= m.globals.size then
      throw s!"laddr_global index {ins.a} out of range"
    let a := movAbsLabel a rax (globalLabel ins.a)
    pure (pushR a rax)
  | .lfieldAddr =>
    let t ← typeAt m ins.type
    if t.kind != .struct then throw "lfield.addr requires a struct type"
    if ins.a >= t.fields.size then throw "lfield.addr field out of range"
    let a := popR a rax
    let a := movLoadMem64 a rax rax 0
    let a := leaMem a rax rax (Int.ofNat (8 * ins.a))
    pure (pushR a rax)
  | .larrayAddr =>
    let t ← typeAt m ins.type
    if t.kind != .array then throw "larray.addr requires an array type"
    if t.len < 0 then throw "array type has negative length"
    let len := t.len.toNat
    let a := popR a r10
    let a := popR a rax
    let a := movLoadMem64 a rax rax 0
    let a := movImm64 a r8 len
    let a := aluRR a true 0x39 r10 r8
    let a := jccL a 3 "lore_rt_trap_bounds"
    let a := shlImm a true r10 3
    let a := aluRR a true 0x01 r10 rax
    pure (pushR a r10)
  | .ptrLoad =>
    let a := popR a rax
    let a := testRR a rax rax
    let a := jccL a 4 "lore_rt_trap_null"
    let a := movLoadMem64 a rax rax 0
    pure (pushR a rax)
  | .ptrStore =>
    let a := popR a r10
    let a := popR a rax
    let a := testRR a rax rax
    let a := jccL a 4 "lore_rt_trap_null"
    let a := movStoreMem64 a r10 rax 0
    pure (pushR a r10)
  | .viewNew =>
    let kind := ins.u64
    let a := popR a r10
    let a := popR a r11
    let a := movImm32 a rdi 32
    let a := callL a "lore_rt_alloc"
    let a := movRR a r8 rax
    let a := movStoreMem64 a r10 r8 0
    let a := movImm64 a rax ins.a
    let a := movStoreMem64 a rax r8 8
    if kind == 3 then
      let a := testRR a r11 r11
      let a := jccL a 4 "lore_rt_trap_dangling"
      let a := movLoadMem64 a rdx r11 16
      let a := movImm64 a rcx 18446744073709551614
      let a := aluRR a true 0x21 rdx rcx
      let a := if ins.b != 0 then aluImm32 a true 1 rdx 1 else a
      let a := movStoreMem64 a rdx r8 16
      let a := movLoadMem64 a rdx r11 24
      let a := movStoreMem64 a rdx r8 24
      pure (pushR a r8)
    else
      let flags := (kind <<< 1) + (if ins.b != 0 then 1 else 0)
      let a := movImm64 a rax flags
      let a := movStoreMem64 a rax r8 16
      if kind == 2 then
        let a := testRR a r11 r11
        let a := jccL a 4 "lore_rt_trap_dangling"
        let a := aluImm32 a true 5 r11 16
        let a := movStoreMem64 a r11 r8 24
        pure (pushR a r8)
      else if kind == 1 then
        let a := testRR a r11 r11
        let a := jccL a 4 "lore_rt_trap_dangling"
        let a := movStoreMem64 a r11 r8 24
        pure (pushR a r8)
      else
        let a := aluRR a false 0x31 rdx rdx
        let a := movStoreMem64 a rdx r8 24
        pure (pushR a r8)
  | .viewGet =>
    let a := popR a rdi
    let a := movImm32 a rsi 0
    let a := callL a "lore_rt_view_validate"
    let a := movLoadMem64 a rax rdi 0
    let a := movLoadMem64 a rax rax 0
    pure (pushR a rax)
  | .viewSet =>
    let a := popR a r10
    let a := popR a rdi
    let a := movImm32 a rsi 1
    let a := callL a "lore_rt_view_validate"
    let a := movLoadMem64 a rcx rdi 0
    let a := movStoreMem64 a r10 rcx 0
    pure (pushR a r10)
  | .viewTarget =>
    let a := popR a rdi
    let a := movImm32 a rsi (if ins.a != 0 then 1 else 0)
    let a := callL a "lore_rt_view_validate"
    let a := movLoadMem64 a rax rdi 0
    pure (pushR a rax)
  | .viewIndexAddr =>
    let a := popR a r10
    let a := popR a rdi
    let a := movImm32 a rsi (if ins.a != 0 then 1 else 0)
    let a := callL a "lore_rt_view_validate"
    let a := movLoadMem64 a r8 rdi 8
    let a := aluRR a true 0x39 r10 r8
    let a := jccL a 3 "lore_rt_trap_bounds"
    let a := movLoadMem64 a rax rdi 0
    let a := movLoadMem64 a rax rax 0
    let a := shlImm a true r10 3
    let a := aluRR a true 0x01 r10 rax
    pure (pushR a r10)
  | .viewIndexGet =>
    let a := popR a r10
    let a := popR a rdi
    let a := movImm32 a rsi 0
    let a := callL a "lore_rt_view_validate"
    let a := movLoadMem64 a r8 rdi 8
    let a := aluRR a true 0x39 r10 r8
    let a := jccL a 3 "lore_rt_trap_bounds"
    let a := movLoadMem64 a rax rdi 0
    let a := movLoadMem64 a rax rax 0
    let a := shlImm a true r10 3
    let a := aluRR a true 0x01 r10 rax
    let a := movLoadMem64 a rax r10 0
    pure (pushR a rax)
  | .viewIndexSet =>
    let a := popR a r11
    let a := popR a r10
    let a := popR a rdi
    let a := movImm32 a rsi 1
    let a := callL a "lore_rt_view_validate"
    let a := movLoadMem64 a r8 rdi 8
    let a := aluRR a true 0x39 r10 r8
    let a := jccL a 3 "lore_rt_trap_bounds"
    let a := movLoadMem64 a rax rdi 0
    let a := movLoadMem64 a rax rax 0
    let a := shlImm a true r10 3
    let a := aluRR a true 0x01 r10 rax
    let a := movStoreMem64 a r11 r10 0
    pure (pushR a r11)
  | .fnAddr =>
    let callee ← match m.functions.get? ins.a with
      | some f => pure f
      | none => throw s!"fn_addr target {ins.a} is outside the function table"
    let sym := if callee.isExtern then externSymbol ins.a callee
      else fnLabel ins.a
    let a := movAbsLabel a rax sym
    pure (pushR a rax)

private def emitFunction (m : Module) (fi : Nat) (fn : Function)
    (a0 : Asm) : Except String Asm := do
  if fn.isExtern then pure a0 else do
    let sym := fnLabel fi
    let nLocals := fn.locals.size
    let frameSize := ((nLocals * 8 + 15) / 16) * 16
    let mut a := addLabel a0 sym
    a := pushR a rbp
    a := movRR a rbp rsp
    if frameSize > 0 then
      a := aluImm32 a true 5 rsp (Int.ofNat frameSize)
    let argRegs : Array Nat := #[rdi, rsi, rdx, rcx, r8, r9]
    let regCount := if fn.params.size < 6 then fn.params.size else 6
    for k in [:regCount] do
      let reg := argRegs[k]!
      a := movStoreMem64 a reg rbp (-(Int.ofNat (8 * (k + 1))))
    if fn.params.size > 6 then
      for k in [6:fn.params.size] do
        let srcOff := 16 + 8 * (k - 6)
        a := movLoadMem64 a rax rbp (Int.ofNat srcOff)
        a := movStoreMem64 a rax rbp (-(Int.ofNat (8 * (k + 1))))
    let mut idx := 0
    for ins in fn.instrs do
      a ← match emitInstr m fi fn idx ins a with
        | .ok v => pure v
        | .error e => throw s!"in function {sym} (IR instruction {idx}): {e}"
      idx := idx + 1
    a := aluRR a false 0x31 rax rax
    a := movRR a rsp rbp
    a := popR a rbp
    a := retInsn a
    pure a

private def findMainIndex (m : Module) : Option Nat := Id.run do
  let mut res : Option Nat := none
  let mut i := 0
  for fn in m.functions do
    if res.isNone && !fn.isExtern && fn.name == some "main" then
      res := some i
    i := i + 1
  return res

private def emitStart (m : Module) (mainIdx : Nat) (a0 : Asm) :
    Except String Asm := do
  let mainFn := m.functions[mainIdx]!
  let a := addLabel a0 "_start"
  let a := aluRR a false 0x31 rbp rbp
  let a := aluImm32 a true 4 rsp (Int.ofNat (u32Of (-16)))
  let a ← if m.hasInit then
      match m.functions.get? m.initFunc with
      | some _ => pure (callL a (fnLabel m.initFunc))
      | none => throw "init function index is outside the function table"
    else pure a
  let a := callL a (fnLabel mainIdx)
  let retKind ← kindAt m mainFn.retType
  let a := if retKind == .void then aluRR a false 0x31 rdi rdi
    else movRR32 a rdi rax
  let a := movImm32 a rax 231
  pure (syscallInsn a)

-- ---------------------------------------------------------------------------
-- Data, ELF header, and fixups
-- ---------------------------------------------------------------------------

private def emitRodata (m : Module) (a0 : Asm) : Except String Asm := do
  let mut a := a0
  -- Runtime literals and trap messages.
  a := addLabel a "lore_rt_lit_nl"
  a := addBytes a [10]
  a := addLabel a "lore_rt_lit_minus"
  a := addBytes a [45]
  a := addLabel a "lore_rt_lit_true"
  a := addBytes a (asciiBytes "true")
  a := addLabel a "lore_rt_lit_false"
  a := addBytes a (asciiBytes "false")
  a := addLabel a "lore_rt_msg_assert"
  a := addBytes a (asciiBytes rtMsgAssert)
  a := addLabel a "lore_rt_msg_contract"
  a := addBytes a (asciiBytes rtMsgContract)
  a := addLabel a "lore_rt_msg_overflow"
  a := addBytes a (asciiBytes rtMsgOverflow)
  a := addLabel a "lore_rt_msg_divzero"
  a := addBytes a (asciiBytes rtMsgDivzero)
  a := addLabel a "lore_rt_msg_bounds"
  a := addBytes a (asciiBytes rtMsgBounds)
  a := addLabel a "lore_rt_msg_cast"
  a := addBytes a (asciiBytes rtMsgCast)
  a := addLabel a "lore_rt_msg_oom"
  a := addBytes a (asciiBytes rtMsgOom)
  a := addLabel a "lore_rt_msg_null"
  a := addBytes a (asciiBytes rtMsgNull)
  a := addLabel a "lore_rt_msg_dangling"
  a := addBytes a (asciiBytes rtMsgDanglingView)
  a := addLabel a "lore_rt_msg_readonly"
  a := addBytes a (asciiBytes rtMsgReadonlyView)
  -- Module string payloads.
  for i in [:m.strings.size] do
    let str := m.strings[i]!
    let bytes ← match decodeHexBytes str.hex with
      | .ok b => pure b
      | .error e => throw s!"string {i}: {e}"
    let target := alignUp a.buf.size 8
    a := addBytes a (List.replicate (target - a.buf.size) 0)
    a := addLabel a (strDataLabel i)
    if bytes.isEmpty then
      a := addBytes a [0]
    else
      a := addBytes a bytes
  pure a

private def emitDataSection (m : Module) (a0 : Asm) : Asm := Id.run do
  let dataOff := alignUp a0.buf.size pageSize
  let a := addBytes a0 (List.replicate (dataOff - a0.buf.size) 0)
  let mut a := a
  for i in [:m.strings.size] do
    let str := m.strings[i]!
    a := addLabel a (strDescLabel i)
    a := emitAbs64 a (strDataLabel i)
    a := emitU64 a (Int.ofNat str.len)
  -- Heap bump pointer lives in the writable file data and starts at the
  -- zero-initialized BSS heap arena.
  a := addLabel a "lore_heap_cur"
  a := emitAbs64 a "lore_heap_base"
  let bssStart := a.buf.size
  for i in [:m.globals.size] do
    a := addLabelAt a (globalLabel i) (bssStart + 8 * i)
  let heapBase := bssStart + 8 * m.globals.size
  let heapLimit := heapBase + x64HeapBytes
  a := addLabelAt a "lore_heap_base" heapBase
  a := addLabelAt a "lore_heap_limit" heapLimit
  pure a

private partial def findLabel (xs : List (String × Nat)) (name : String) :
    Option Nat :=
  match xs with
  | [] => none
  | (n, off) :: rest => if n == name then some off else findLabel rest name

private def findLabelE (labels : Array (String × Nat)) (name : String) :
    Except String Nat :=
  match findLabel labels.toList name with
  | some off => pure off
  | none => throw s!"undefined symbol '{name}'"

private def setBytes (buf : Array UInt8) (off : Nat) (bs : List Nat) :
    Array UInt8 :=
  let rec go (idx : Nat) (b : Array UInt8) (xs : List Nat) : Array UInt8 :=
    match xs with
    | [] => b
    | x :: rest =>
      go (idx + 1) (b.set! idx (UInt8.ofNat (x % 256))) rest
  go off buf bs

private def resolveRels (labels : Array (String × Nat)) (buf : Array UInt8)
    (fixes : List FixRel) : Except String (Array UInt8) :=
  match fixes with
  | [] => pure buf
  | f :: rest => do
    let target ← findLabelE labels f.target
    let disp : Int := Int.ofNat target - Int.ofNat (f.off + 4)
    let buf' := setBytes buf f.off (u32Bytes disp)
    resolveRels labels buf' rest

private def resolveAbss (labels : Array (String × Nat)) (buf : Array UInt8)
    (fixes : List FixAbs) : Except String (Array UInt8) :=
  match fixes with
  | [] => pure buf
  | f :: rest => do
    let target ← findLabelE labels f.target
    let addr : Int := Int.ofNat (baseVaddr + target)
    let buf' := setBytes buf f.off (u64Bytes addr)
    resolveAbss labels buf' rest

private def putHeaderByte (buf : Array UInt8) (off : Nat) (v : Nat) :
    Array UInt8 :=
  buf.set! off (UInt8.ofNat (v % 256))

private def putHeaderBytes (buf : Array UInt8) (off : Nat) (bs : List Nat) :
    Array UInt8 := setBytes buf off bs

private def putU16 (buf : Array UInt8) (off : Nat) (v : Nat) : Array UInt8 :=
  setBytes buf off [v % 256, (v / 256) % 256]

private def putU32 (buf : Array UInt8) (off : Nat) (v : Nat) : Array UInt8 :=
  setBytes buf off (u32Bytes (Int.ofNat v))

private def putU64 (buf : Array UInt8) (off : Nat) (v : Nat) : Array UInt8 :=
  setBytes buf off (u64Bytes (Int.ofNat v))

private def putPhdr (buf : Array UInt8) (off pType pFlags : Nat)
    (pOffset pVaddr pFilesz pMemsz pAlign : Nat) : Array UInt8 :=
  let b := putU32 buf off pType
  let b := putU32 b (off + 4) pFlags
  let b := putU64 b (off + 8) pOffset
  let b := putU64 b (off + 16) pVaddr
  let b := putU64 b (off + 24) pVaddr
  let b := putU64 b (off + 32) pFilesz
  let b := putU64 b (off + 40) pMemsz
  putU64 b (off + 48) pAlign

def emitExecutable (m : Module) : Except String ByteArray := do
  let mainIdx ← match findMainIndex m with
    | some i => pure i
    | none => throw "module has no non-extern main function"
  -- Reserve the 64-byte ELF header and two 56-byte program headers.
  let a0 : Asm := { buf := (List.replicate elfHeaderReserve (0 : UInt8)).toArray }
  let a1 := emitRuntimeCode a0
  let mut a := a1
  for i in [:m.functions.size] do
    let fn := m.functions[i]!
    a ← emitFunction m i fn a
  let a2 ← emitStart m mainIdx a
  let a3 ← emitRodata m a2
  let rxEnd := a3.buf.size
  let a4 := emitDataSection m a3
  let dataOff := alignUp rxEnd pageSize
  let dataFileBytes := a4.buf.size - dataOff
  let bssBytes := 8 * m.globals.size + x64HeapBytes
  let startOff ← findLabelE a4.labels "_start"
  let entry := baseVaddr + startOff
  let mut buf := a4.buf
  -- ELF header
  buf := putHeaderBytes buf 0
    [0x7F, 0x45, 0x4C, 0x46, 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0]
  buf := putU16 buf 0x10 2      -- ET_EXEC
  buf := putU16 buf 0x12 62     -- EM_X86_64
  buf := putU32 buf 0x14 1      -- EV_CURRENT
  buf := putU64 buf 0x18 entry
  buf := putU64 buf 0x20 elfEhdrSize -- e_phoff
  buf := putU64 buf 0x28 0      -- e_shoff
  buf := putU32 buf 0x30 0      -- e_flags
  buf := putU16 buf 0x34 elfEhdrSize -- e_ehsize
  buf := putU16 buf 0x36 elfPhdrSize -- e_phentsize
  buf := putU16 buf 0x38 elfPhnum    -- e_phnum
  buf := putU16 buf 0x3A 0
  buf := putU16 buf 0x3C 0
  buf := putU16 buf 0x3E 0
  -- PT_LOAD RX: headers + code + rodata
  buf := putPhdr buf (elfPhdrOff 0) 1 elfRxFlags 0 baseVaddr rxEnd rxEnd pageSize
  -- PT_LOAD RW: string descriptors + zero data + bss globals
  buf := putPhdr buf (elfPhdrOff 1) 1 elfRwFlags dataOff (baseVaddr + dataOff)
    dataFileBytes (dataFileBytes + bssBytes) pageSize
  -- Apply symbol fixups.
  buf ← resolveRels a4.labels buf a4.rels.toList
  buf ← resolveAbss a4.labels buf a4.abss.toList
  pure (ByteArray.mk buf)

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
      IO.eprintln s!"elfx64: {e}"
      return 1
  let input ← match inp with
    | some path => IO.FS.readFile path
    | none =>
      let stdin ← IO.getStdin
      readStdinAll stdin ""
  match parseModule input with
  | .error e =>
    IO.eprintln s!"elfx64: IR parse error: {e}"
    return 1
  | .ok mod =>
    match emitExecutable mod with
    | .error e =>
      IO.eprintln s!"elfx64: emit error: {e}"
      return 1
    | .ok bytes =>
      match outp with
      | some path =>
        IO.FS.writeBinFile path bytes
        return 0
      | none =>
        IO.eprintln "elfx64: --output is required for binary output"
        return 1

end Lore.ElfX64
