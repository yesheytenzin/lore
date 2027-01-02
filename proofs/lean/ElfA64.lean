import IrJson

namespace Lore.ElfA64

open Lore.IrJson

/-- AArch64 general-purpose register number (0..31; 31 is XZR/SP context-dependent). -/
structure Reg where
  num : Nat
  h : num < 32
  deriving Repr, DecidableEq

private def x0 : Reg := ⟨0, by decide⟩
private def x1 : Reg := ⟨1, by decide⟩
private def x2 : Reg := ⟨2, by decide⟩
private def x3 : Reg := ⟨3, by decide⟩
private def x4 : Reg := ⟨4, by decide⟩
private def x5 : Reg := ⟨5, by decide⟩
private def x6 : Reg := ⟨6, by decide⟩
private def x7 : Reg := ⟨7, by decide⟩
private def x8 : Reg := ⟨8, by decide⟩
private def x9 : Reg := ⟨9, by decide⟩
private def x10 : Reg := ⟨10, by decide⟩
private def x11 : Reg := ⟨11, by decide⟩
private def x12 : Reg := ⟨12, by decide⟩
private def x29 : Reg := ⟨29, by decide⟩
private def x30 : Reg := ⟨30, by decide⟩
private def xzr : Reg := ⟨31, by decide⟩

/-- Conditional branch condition codes. -/
private inductive Cond where
  | eq | ne | cs | cc | mi | pl | vs | vc
  | hi | ls | ge | lt | gt | le
  deriving DecidableEq, Repr, Inhabited

private def condCode : Cond → Nat
  | .eq => 0 | .ne => 1 | .cs => 2 | .cc => 3
  | .mi => 4 | .pl => 5 | .vs => 6 | .vc => 7
  | .hi => 8 | .ls => 9 | .ge => 10 | .lt => 11
  | .gt => 12 | .le => 13

/-- Little-endian 4-byte encoding of a 32-bit instruction word. -/
private def wordBytes (w : Nat) : List Nat :=
  [w % 256, (w / 256) % 256, (w / 65536) % 256, (w / 16777216) % 256]

/-! A self-contained AArch64 machine-code assembler and Linux ELF64 static
executable emitter for the scalar/string subset of the Lore IR consumed by
`A64Emit.lean`.  It emits raw bytes directly: no assembler, linker, compiler,
or libc is involved. -/

inductive BranchKind where
  | b
  | bl
  | bcond (cond : Cond)
deriving Repr, Inhabited

structure BranchFix where
  off : Nat
  target : String
  kind : BranchKind
deriving Repr, Inhabited

structure CodeAbsFix where
  off : Nat
  rdNum : Nat
  target : String
deriving Repr, Inhabited

structure DataAbsFix where
  off : Nat
  target : String
deriving Repr, Inhabited

structure Asm where
  buf : Array UInt8 := #[]
  labels : Array (String × Nat) := #[]
  branches : Array BranchFix := #[]
  codeAbss : Array CodeAbsFix := #[]
  dataAbss : Array DataAbsFix := #[]
deriving Repr, Inhabited

private def baseVaddr : Nat := 0x400000
private def pageSize : Nat := 0x1000
private def u64Mod : Nat := 18446744073709551616
private def i32Sign : Nat := 2147483648
private def i32SignExtendAdd : Nat := 18446744069414584320 -- 0xffffffff00000000
private def noIndex : Nat := 4294967295

private def sp : Reg := ⟨31, by decide⟩
private def x13 : Reg := ⟨13, by decide⟩
private def x14 : Reg := ⟨14, by decide⟩
private def x15 : Reg := ⟨15, by decide⟩
private def x16 : Reg := ⟨16, by decide⟩

private instance : Inhabited Reg := ⟨x0⟩

private def argRegs : Array Reg := #[x0, x1, x2, x3, x4, x5, x6, x7]

private def alignUp (n a : Nat) : Nat :=
  if a == 0 then n else ((n + a - 1) / a) * a

private def u64Of (n : Int) : Nat :=
  let r := n % (u64Mod : Int)
  (if r < 0 then r + (u64Mod : Int) else r).toNat

private def u32Bytes (n : Int) : List Nat :=
  let r := n % (4294967296 : Int)
  let u := (if r < 0 then r + (4294967296 : Int) else r).toNat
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

-- ---------------------------------------------------------------------------
-- AArch64 instruction-word encoders not already in A64Encode.lean
-- ---------------------------------------------------------------------------

/-- `movz xd, #imm16, lsl #(hw*16)` (64-bit). -/
private def movzX (rd : Reg) (imm16 hw : Nat) : Nat :=
  0xD2800000 + (hw % 4) * 2097152 + (imm16 % 65536) * 32 + rd.num

/-- `movk xd, #imm16, lsl #(hw*16)` (64-bit). -/
private def movkX (rd : Reg) (imm16 hw : Nat) : Nat :=
  0xF2800000 + (hw % 4) * 2097152 + (imm16 % 65536) * 32 + rd.num

/-- `movz xd, #imm16, lsl #(hw*16)` with an unchecked raw register number. -/
private def movzXNum (rd imm16 hw : Nat) : Nat :=
  0xD2800000 + (hw % 4) * 2097152 + (imm16 % 65536) * 32 + rd % 32

/-- `movk xd, #imm16, lsl #(hw*16)` with an unchecked raw register number. -/
private def movkXNum (rd imm16 hw : Nat) : Nat :=
  0xF2800000 + (hw % 4) * 2097152 + (imm16 % 65536) * 32 + rd % 32

/-- `mov xd, xm` encoded as `orr xd, xzr, xm`. -/
private def movX (rd rm : Reg) : Nat :=
  0xAA0003E0 + rm.num * 65536 + rd.num

/-- `add xd, xn, #imm12`. -/
private def addImmX (rd rn : Reg) (imm12 : Nat) : Nat :=
  0x91000000 + (imm12 % 4096) * 1024 + rn.num * 32 + rd.num

/-- `sub xd, xn, #imm12`. -/
private def subImmX (rd rn : Reg) (imm12 : Nat) : Nat :=
  0xD1000000 + (imm12 % 4096) * 1024 + rn.num * 32 + rd.num

/-- `add xd, xn, xm` (shifted-register add, LSL #0). -/
private def addRegX (rd rn rm : Reg) : Nat :=
  0x8B000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `sub xd, xn, xm` (shifted-register subtract, LSL #0). -/
private def subRegX (rd rn rm : Reg) : Nat :=
  0xCB000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `and xd, xn, xm` (shifted-register logical, LSL #0). -/
private def andRegX (rd rn rm : Reg) : Nat :=
  0x8A000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `orr xd, xn, xm` (shifted-register logical, LSL #0). -/
private def orrRegX (rd rn rm : Reg) : Nat :=
  0xAA000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `eor xd, xn, xm` (shifted-register logical, LSL #0). -/
private def eorRegX (rd rn rm : Reg) : Nat :=
  0xCA000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `ldr xt, [xn, #(off mod 32768)]` (unsigned-offset 64-bit load, scaled by 8). -/
private def ldrXImm (rt rn : Reg) (off : Nat) : Nat :=
  0xF9400000 + ((off / 8) % 4096) * 1024 + rn.num * 32 + rt.num

/-- `str xt, [xn, #(off mod 32768)]` (unsigned-offset 64-bit store, scaled by 8). -/
private def strXImm (rt rn : Reg) (off : Nat) : Nat :=
  0xF9000000 + ((off / 8) % 4096) * 1024 + rn.num * 32 + rt.num

/-- `ret` (returns to X30). -/
private def ret : Nat := 0xD65F03C0

/-- `svc #imm16` (syscall). -/
private def svc (imm16 : Nat) : Nat :=
  0xD4000001 + (imm16 % 65536) * 32

/-- 32-bit `mov wd, wm` encoded as `orr wd, wzr, wm`. -/
private def movW (rd rm : Reg) : Nat :=
  0x2A0003E0 + rm.num * 65536 + rd.num

/-- `add wd, wn, wm` (shifted-register add, LSL #0). -/
private def addReg32 (rd rn rm : Reg) : Nat :=
  0x0B000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `sub wd, wn, wm` (shifted-register subtract, LSL #0). -/
private def subReg32 (rd rn rm : Reg) : Nat :=
  0x4B000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `adds xd, xn, xm`. -/
private def addsRegX (rd rn rm : Reg) : Nat :=
  0xAB000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `subs xd, xn, xm`. -/
private def subsRegX (rd rn rm : Reg) : Nat :=
  0xEB000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `adds wd, wn, wm`. -/
private def addsReg32 (rd rn rm : Reg) : Nat :=
  0x2B000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `subs wd, wn, wm`. -/
private def subsReg32 (rd rn rm : Reg) : Nat :=
  0x6B000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `and wd, wn, wm`. -/
private def andReg32 (rd rn rm : Reg) : Nat :=
  0x0A000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `orr wd, wn, wm`. -/
private def orrReg32 (rd rn rm : Reg) : Nat :=
  0x2A000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `eor wd, wn, wm`. -/
private def eorReg32 (rd rn rm : Reg) : Nat :=
  0x4A000000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `lsl xd, xn, xm` (variable shift). -/
private def lslRegX (rd rn rm : Reg) : Nat :=
  0x9AC02000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `lsr xd, xn, xm` (variable shift). -/
private def lsrRegX (rd rn rm : Reg) : Nat :=
  0x9AC02400 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `asr xd, xn, xm` (variable shift). -/
private def asrRegX (rd rn rm : Reg) : Nat :=
  0x9AC02800 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `lsl wd, wn, wm` (variable shift). -/
private def lslRegW (rd rn rm : Reg) : Nat :=
  0x1AC02000 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `lsr wd, wn, wm` (variable shift). -/
private def lsrRegW (rd rn rm : Reg) : Nat :=
  0x1AC02400 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `asr wd, wn, wm` (variable shift). -/
private def asrRegW (rd rn rm : Reg) : Nat :=
  0x1AC02800 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `mvn xd, xm` encoded as `orn xd, xzr, xm`. -/
private def mvnX (rd rm : Reg) : Nat :=
  0xAA2003E0 + rm.num * 65536 + rd.num

/-- `mvn wd, wm` encoded as `orn wd, wzr, wm`. -/
private def mvnW (rd rm : Reg) : Nat :=
  0x2A2003E0 + rm.num * 65536 + rd.num

/-- `mul xd, xn, xm` encoded as `madd xd, xn, xm, xzr`. -/
private def mulX (rd rn rm : Reg) : Nat :=
  0x9B007C00 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `mul wd, wn, wm` encoded as `madd wd, wn, wm, wzr`. -/
private def mulW (rd rn rm : Reg) : Nat :=
  0x1B007C00 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `smulh xd, xn, xm`. -/
private def smulhX (rd rn rm : Reg) : Nat :=
  0x9B407C00 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `sdiv xd, xn, xm`. -/
private def sdivX (rd rn rm : Reg) : Nat :=
  0x9AC00C00 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `sdiv wd, wn, wm`. -/
private def sdivW (rd rn rm : Reg) : Nat :=
  0x1AC00C00 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `udiv xd, xn, xm`. -/
private def udivX (rd rn rm : Reg) : Nat :=
  0x9AC00800 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `udiv wd, wn, wm`. -/
private def udivW (rd rn rm : Reg) : Nat :=
  0x1AC00800 + rm.num * 65536 + rn.num * 32 + rd.num

/-- `msub xd, xn, xm, xa` computes `xa - xn * xm`. -/
private def msubX (rd rn rm ra : Reg) : Nat :=
  0x9B008000 + rm.num * 65536 + ra.num * 1024 + rn.num * 32 + rd.num

/-- `msub wd, wn, wm, wa` computes `wa - wn * wm`. -/
private def msubW (rd rn rm ra : Reg) : Nat :=
  0x1B008000 + rm.num * 65536 + ra.num * 1024 + rn.num * 32 + rd.num

/-- `sbfm xd, xn, #immr, #imms`. -/
private def sbfmX (rd rn : Reg) (immr imms : Nat) : Nat :=
  0x93400000 + (immr % 64) * 65536 + (imms % 64) * 1024 +
    rn.num * 32 + rd.num

/-- `sxtw xd, wn`. -/
private def sxtwX (rd rn : Reg) : Nat := sbfmX rd rn 0 31

/-- `asr xd, xn, #shift`. -/
private def asrImmX (rd rn : Reg) (shift : Nat) : Nat :=
  sbfmX rd rn shift 63

/-- `cmp xn, xm` encoded as `subs xzr, xn, xm`. -/
private def cmpX (rn rm : Reg) : Nat := subsRegX xzr rn rm

/-- `cmp wn, wm` encoded as `subs wzr, wn, wm`. -/
private def cmpW (rn rm : Reg) : Nat := subsReg32 xzr rn rm

/-- `ldrb wt, [xn]`. -/
private def ldrbW (rt rn : Reg) : Nat :=
  0x39400000 + rn.num * 32 + rt.num

/-- `strb wt, [xn]`. -/
private def strbW (rt rn : Reg) : Nat :=
  0x39000000 + rn.num * 32 + rt.num

private def invertCond : Cond → Cond
  | .eq => .ne | .ne => .eq
  | .cs => .cc | .cc => .cs
  | .mi => .pl | .pl => .mi
  | .vs => .vc | .vc => .vs
  | .hi => .ls | .ls => .hi
  | .ge => .lt | .lt => .ge
  | .gt => .le | .le => .gt

/-- `cset xd, cond` encoded as `csinc xd, xzr, xzr, !cond`. -/
private def csetX (rd : Reg) (cond : Cond) : Nat :=
  0x9A9F07E0 + condCode (invertCond cond) * 4096 + rd.num

/-- `and x9, x9, #0xfffffffffffffff0` (bitmask immediate). -/
private def andX9Align16 : Nat := 0x927CED29

-- ---------------------------------------------------------------------------
-- Byte buffer and fixups
-- ---------------------------------------------------------------------------

private def addBytes (a : Asm) (xs : List Nat) : Asm :=
  { a with
    buf := xs.foldl (fun (acc : Array UInt8) (b : Nat) =>
      acc.push (UInt8.ofNat (b % 256))) a.buf }

private def addLabel (a : Asm) (name : String) : Asm :=
  { a with labels := a.labels.push (name, a.buf.size) }

private def addLabelAt (a : Asm) (name : String) (off : Nat) : Asm :=
  { a with labels := a.labels.push (name, off) }

private def emitWord (a : Asm) (word : Nat) : Asm :=
  addBytes a (wordBytes word)

private def emitB (a : Asm) (target : String) : Asm :=
  let off := a.buf.size
  let a1 := emitWord a 0
  { a1 with branches := a1.branches.push { off := off, target := target, kind := .b } }

private def emitBL (a : Asm) (target : String) : Asm :=
  let off := a.buf.size
  let a1 := emitWord a 0
  { a1 with branches := a1.branches.push { off := off, target := target, kind := .bl } }

private def emitBCond (a : Asm) (cond : Cond) (target : String) : Asm :=
  let off := a.buf.size
  let a1 := emitWord a 0
  { a1 with branches := a1.branches.push { off := off, target := target, kind := .bcond cond } }

private def emitMovImm (a : Asm) (rd : Reg) (v : Nat) : Asm :=
  let v := v % u64Mod
  let c0 := v % 65536
  let c1 := (v / 65536) % 65536
  let c2 := (v / 4294967296) % 65536
  let c3 := (v / 281474976710656) % 65536
  let a1 := emitWord a (movzX rd c0 0)
  let a2 := if c1 != 0 then emitWord a1 (movkX rd c1 1) else a1
  let a3 := if c2 != 0 then emitWord a2 (movkX rd c2 2) else a2
  if c3 != 0 then emitWord a3 (movkX rd c3 3) else a3

private def emitAbsLabel (a : Asm) (rd : Reg) (target : String) : Asm :=
  let off := a.buf.size
  let a1 := emitWord a (movzX rd 0 0)
  let a2 := emitWord a1 (movkX rd 0 1)
  let a3 := emitWord a2 (movkX rd 0 2)
  let a4 := emitWord a3 (movkX rd 0 3)
  { a4 with codeAbss := a4.codeAbss.push { off := off, rdNum := rd.num, target := target } }

private def emitDataAbs64 (a : Asm) (target : String) : Asm :=
  let off := a.buf.size
  let a1 := addBytes a [0, 0, 0, 0, 0, 0, 0, 0]
  { a1 with dataAbss := a1.dataAbss.push { off := off, target := target } }

private def emitU64 (a : Asm) (v : Nat) : Asm :=
  addBytes a (u64Bytes (Int.ofNat v))

private def emitPush (a : Asm) (r : Reg) : Asm :=
  let a1 := emitWord a (subImmX sp sp 16)
  emitWord a1 (strXImm r sp 0)

private def emitPop (a : Asm) (r : Reg) : Asm :=
  let a1 := emitWord a (ldrXImm r sp 0)
  emitWord a1 (addImmX sp sp 16)

private def emitPushImm (a : Asm) (v : Nat) : Asm :=
  emitPush (emitMovImm a x9 v) x9

private def emitSubSp (a : Asm) (amount : Nat) : Asm :=
  if amount == 0 then a
  else if amount <= 4095 then emitWord a (subImmX sp sp amount)
  else
    let a1 := emitMovImm a x16 amount
    emitWord a1 (subRegX sp sp x16)

private def emitLoadSlot (a : Asm) (dst : Reg) (idx : Nat) : Asm :=
  let off := 8 * (idx + 1)
  let a1 := if off <= 4095 then emitWord a (subImmX x16 x29 off)
    else
      let b := emitMovImm a x16 off
      emitWord b (subRegX x16 x29 x16)
  emitWord a1 (ldrXImm dst x16 0)

private def emitStoreSlot (a : Asm) (src : Reg) (idx : Nat) : Asm :=
  let off := 8 * (idx + 1)
  let a1 := if off <= 4095 then emitWord a (subImmX x16 x29 off)
    else
      let b := emitMovImm a x16 off
      emitWord b (subRegX x16 x29 x16)
  emitWord a1 (strXImm src x16 0)

private def emitCanonicalize (a : Asm) (kind : TypeKind) (r : Reg) : Asm :=
  match kind with
  | .i32 => emitWord a (sxtwX r r)
  | .u32 => emitWord a (movW r r)
  | _ => a

private def emitBranchTrap (a : Asm) (cond : Cond) (trapTarget : String)
    (skipName : String) : Asm :=
  let a1 := emitBCond a (invertCond cond) skipName
  let a2 := emitB a1 trapTarget
  addLabel a2 skipName

private def emitEpilogue (a : Asm) : Asm :=
  let a1 := emitWord a (addImmX sp x29 0)
  let a2 := emitWord a1 (ldrXImm x30 sp 0)
  let a3 := emitWord a2 (ldrXImm x29 sp 8)
  let a4 := emitWord a3 (addImmX sp sp 16)
  emitWord a4 ret

private def fnLabel (fi : Nat) : String := s!"lore_fn_{fi}"
private def irLabel (fi idx : Nat) : String := s!"lore_lbl_{fi}_{idx}"
private def strDataLabel (i : Nat) : String := s!"lore_str_data_{i}"
private def strDescLabel (i : Nat) : String := s!"lore_str_desc_{i}"
private def globalLabel (i : Nat) : String := s!"lore_global_{i}"
private def skipName (fi idx tag : Nat) : String :=
  s!"lore_skip_{fi}_{idx}_{tag}"

private def asciiBytes (s : String) : List Nat :=
  s.toList.map (fun c => c.toNat)

private def rtMsgAssert : String := "lang: runtime error: assertion failed\n"
private def rtMsgContract : String :=
  "lang: runtime error [R0004]: contract violation\n"
private def rtMsgOverflow : String :=
  "lang: runtime error [R0002]: integer overflow\n"
private def rtMsgDivzero : String :=
  "lang: runtime error [R0003]: divide by zero\n"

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
  if lo >= i32Sign then lo + i32SignExtendAdd else lo

-- ---------------------------------------------------------------------------
-- Runtime helpers (syscall-only, no libc)
-- ---------------------------------------------------------------------------

private def emitRuntimeCode (a0 : Asm) : Asm := Id.run do
  let mut a := a0

  -- lore_rt_fatal: x0=exit code, x1=message pointer, x2=message length.
  a := addLabel a "lore_rt_fatal"
  a := emitWord a (movX x9 x0)
  a := emitMovImm a x0 2
  a := emitMovImm a x8 64
  a := emitWord a (svc 0)
  a := emitWord a (movX x0 x9)
  a := emitMovImm a x8 94
  a := emitWord a (svc 0)

  a := addLabel a "lore_rt_trap_overflow"
  a := emitAbsLabel a x1 "lore_rt_msg_overflow"
  a := emitMovImm a x2 rtMsgOverflow.toList.length
  a := emitMovImm a x0 101
  a := emitB a "lore_rt_fatal"

  a := addLabel a "lore_rt_trap_divzero"
  a := emitAbsLabel a x1 "lore_rt_msg_divzero"
  a := emitMovImm a x2 rtMsgDivzero.toList.length
  a := emitMovImm a x0 101
  a := emitB a "lore_rt_fatal"

  a := addLabel a "lore_rt_trap_assert"
  a := emitAbsLabel a x1 "lore_rt_msg_assert"
  a := emitMovImm a x2 rtMsgAssert.toList.length
  a := emitMovImm a x0 1
  a := emitB a "lore_rt_fatal"

  a := addLabel a "lore_rt_trap_contract"
  a := emitAbsLabel a x1 "lore_rt_msg_contract"
  a := emitMovImm a x2 rtMsgContract.toList.length
  a := emitMovImm a x0 101
  a := emitB a "lore_rt_fatal"

  -- write_desc: x0=descriptor pointer, x1=fd.
  a := addLabel a "lore_rt_write_desc"
  a := emitWord a (movX x9 x1)
  a := emitWord a (ldrXImm x2 x0 8)
  a := emitWord a (ldrXImm x1 x0 0)
  a := emitWord a (movX x0 x9)
  a := emitMovImm a x8 64
  a := emitWord a (svc 0)
  a := emitWord a ret

  a := addLabel a "lore_rt_print_str"
  a := emitMovImm a x1 1
  a := emitB a "lore_rt_write_desc"

  a := addLabel a "lore_rt_eprint_str"
  a := emitMovImm a x1 2
  a := emitB a "lore_rt_write_desc"

  a := addLabel a "lore_rt_print_nl"
  a := emitMovImm a x0 1
  a := emitAbsLabel a x1 "lore_rt_lit_nl"
  a := emitMovImm a x2 1
  a := emitMovImm a x8 64
  a := emitWord a (svc 0)
  a := emitWord a ret

  a := addLabel a "lore_rt_eprint_nl"
  a := emitMovImm a x0 2
  a := emitAbsLabel a x1 "lore_rt_lit_nl"
  a := emitMovImm a x2 1
  a := emitMovImm a x8 64
  a := emitWord a (svc 0)
  a := emitWord a ret

  -- print_u64
  a := addLabel a "lore_rt_print_u64"
  a := emitWord a (subImmX sp sp 48)
  a := emitWord a (addImmX x9 sp 48)
  a := emitWord a (movX x10 x0)
  a := emitMovImm a x12 10
  a := addLabel a "lore_rt_pu64_loop"
  a := emitWord a (udivX x11 x10 x12)
  a := emitWord a (msubX x13 x11 x12 x10)
  a := emitWord a (addImmX x13 x13 48)
  a := emitWord a (subImmX x9 x9 1)
  a := emitWord a (strbW x13 x9)
  a := emitWord a (movX x10 x11)
  a := emitWord a (cmpX x10 xzr)
  a := emitBCond a .ne "lore_rt_pu64_loop"
  a := emitWord a (addImmX x2 sp 48)
  a := emitWord a (subRegX x2 x2 x9)
  a := emitWord a (movX x1 x9)
  a := emitMovImm a x0 1
  a := emitMovImm a x8 64
  a := emitWord a (svc 0)
  a := emitWord a (addImmX sp sp 48)
  a := emitWord a ret

  -- print_i64
  a := addLabel a "lore_rt_print_i64"
  a := emitWord a (cmpX x0 xzr)
  a := emitBCond a .ge "lore_rt_pi64_pos"
  a := emitWord a (subImmX sp sp 16)
  a := emitWord a (strXImm x0 sp 0)
  a := emitMovImm a x0 1
  a := emitAbsLabel a x1 "lore_rt_lit_minus"
  a := emitMovImm a x2 1
  a := emitMovImm a x8 64
  a := emitWord a (svc 0)
  a := emitWord a (ldrXImm x0 sp 0)
  a := emitWord a (addImmX sp sp 16)
  a := emitWord a (subRegX x0 xzr x0)
  a := addLabel a "lore_rt_pi64_pos"
  a := emitB a "lore_rt_print_u64"

  a := addLabel a "lore_rt_print_u32"
  a := emitWord a (movW x0 x0)
  a := emitB a "lore_rt_print_u64"

  a := addLabel a "lore_rt_print_i32"
  a := emitWord a (sxtwX x0 x0)
  a := emitB a "lore_rt_print_i64"

  a := addLabel a "lore_rt_print_bool"
  a := emitWord a (cmpX x0 xzr)
  a := emitBCond a .eq "lore_rt_pb_false"
  a := emitAbsLabel a x1 "lore_rt_lit_true"
  a := emitMovImm a x2 4
  a := emitB a "lore_rt_pb_write"
  a := addLabel a "lore_rt_pb_false"
  a := emitAbsLabel a x1 "lore_rt_lit_false"
  a := emitMovImm a x2 5
  a := addLabel a "lore_rt_pb_write"
  a := emitMovImm a x0 1
  a := emitMovImm a x8 64
  a := emitWord a (svc 0)
  a := emitWord a ret

  -- str_len
  a := addLabel a "lore_rt_str_len"
  a := emitWord a (ldrXImm x0 x0 8)
  a := emitWord a (movW x0 x0)
  a := emitWord a ret

  -- str_eq
  a := addLabel a "lore_rt_str_eq"
  a := emitWord a (ldrXImm x9 x0 0)
  a := emitWord a (ldrXImm x10 x0 8)
  a := emitWord a (ldrXImm x11 x1 0)
  a := emitWord a (ldrXImm x12 x1 8)
  a := emitWord a (cmpX x10 x12)
  a := emitBCond a .ne "lore_rt_seq_no"
  a := emitWord a (cmpX x10 xzr)
  a := emitBCond a .eq "lore_rt_seq_yes"
  a := addLabel a "lore_rt_seq_loop"
  a := emitWord a (ldrbW x13 x9)
  a := emitWord a (ldrbW x14 x11)
  a := emitWord a (cmpW x13 x14)
  a := emitBCond a .ne "lore_rt_seq_no"
  a := emitWord a (addImmX x9 x9 1)
  a := emitWord a (addImmX x11 x11 1)
  a := emitWord a (subImmX x10 x10 1)
  a := emitWord a (cmpX x10 xzr)
  a := emitBCond a .ne "lore_rt_seq_loop"
  a := addLabel a "lore_rt_seq_yes"
  a := emitMovImm a x0 1
  a := emitWord a ret
  a := addLabel a "lore_rt_seq_no"
  a := emitMovImm a x0 0
  a := emitWord a ret

  -- str_cmp
  a := addLabel a "lore_rt_str_cmp"
  a := emitWord a (ldrXImm x9 x0 0)
  a := emitWord a (ldrXImm x10 x0 8)
  a := emitWord a (ldrXImm x11 x1 0)
  a := emitWord a (ldrXImm x12 x1 8)
  a := emitWord a (movX x13 x10)
  a := emitWord a (cmpX x10 x12)
  a := emitBCond a .ls "lore_rt_sc_minok"
  a := emitWord a (movX x13 x12)
  a := addLabel a "lore_rt_sc_minok"
  a := emitWord a (cmpX x13 xzr)
  a := emitBCond a .eq "lore_rt_sc_tail"
  a := addLabel a "lore_rt_sc_loop"
  a := emitWord a (ldrbW x14 x9)
  a := emitWord a (ldrbW x15 x11)
  a := emitWord a (cmpW x14 x15)
  a := emitBCond a .cc "lore_rt_sc_less"
  a := emitBCond a .hi "lore_rt_sc_greater"
  a := emitWord a (addImmX x9 x9 1)
  a := emitWord a (addImmX x11 x11 1)
  a := emitWord a (subImmX x13 x13 1)
  a := emitWord a (cmpX x13 xzr)
  a := emitBCond a .ne "lore_rt_sc_loop"
  a := addLabel a "lore_rt_sc_tail"
  a := emitWord a (cmpX x10 x12)
  a := emitBCond a .cc "lore_rt_sc_less"
  a := emitBCond a .hi "lore_rt_sc_greater"
  a := emitMovImm a x0 0
  a := emitWord a ret
  a := addLabel a "lore_rt_sc_less"
  a := emitMovImm a x0 0
  a := emitWord a (subImmX x0 x0 1)
  a := emitWord a ret
  a := addLabel a "lore_rt_sc_greater"
  a := emitMovImm a x0 1
  a := emitWord a ret

  return a

-- ---------------------------------------------------------------------------
-- Type helpers
-- ---------------------------------------------------------------------------

private def kindAt (m : Module) (idx : Nat) : Except String TypeKind := do
  match m.types.get? idx with
  | some t => pure t.kind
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

-- ---------------------------------------------------------------------------
-- IR instruction emission
-- ---------------------------------------------------------------------------

private def emitAddSubMul (a0 : Asm) (op : Opcode) (kind : TypeKind)
    (fi idx : Nat) : Except String Asm := do
  requireInteger kind "integer arithmetic"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let a := emitPop a0 x10
  let a := emitPop a x9
  match op with
  | .add =>
    if is64 && signed then
      let a := emitWord a (addsRegX x11 x9 x10)
      let a := emitBranchTrap a .vs "lore_rt_trap_overflow"
        (skipName fi idx 0)
      pure (emitPush a x11)
    else if is64 then
      pure (emitPush (emitWord a (addRegX x11 x9 x10)) x11)
    else if signed then
      let a := emitWord a (addsReg32 x11 x9 x10)
      let a := emitBranchTrap a .vs "lore_rt_trap_overflow"
        (skipName fi idx 0)
      let a := emitWord a (sxtwX x11 x11)
      pure (emitPush a x11)
    else
      pure (emitPush (emitWord a (addReg32 x11 x9 x10)) x11)
  | .sub =>
    if is64 && signed then
      let a := emitWord a (subsRegX x11 x9 x10)
      let a := emitBranchTrap a .vs "lore_rt_trap_overflow"
        (skipName fi idx 0)
      pure (emitPush a x11)
    else if is64 then
      pure (emitPush (emitWord a (subRegX x11 x9 x10)) x11)
    else if signed then
      let a := emitWord a (subsReg32 x11 x9 x10)
      let a := emitBranchTrap a .vs "lore_rt_trap_overflow"
        (skipName fi idx 0)
      let a := emitWord a (sxtwX x11 x11)
      pure (emitPush a x11)
    else
      pure (emitPush (emitWord a (subReg32 x11 x9 x10)) x11)
  | .mul =>
    if is64 && signed then
      let a := emitWord a (mulX x11 x9 x10)
      let a := emitWord a (smulhX x12 x9 x10)
      let a := emitWord a (asrImmX x13 x11 63)
      let a := emitWord a (cmpX x12 x13)
      let a := emitBranchTrap a .ne "lore_rt_trap_overflow"
        (skipName fi idx 0)
      pure (emitPush a x11)
    else if is64 then
      pure (emitPush (emitWord a (mulX x11 x9 x10)) x11)
    else if signed then
      let a := emitWord a (mulX x11 x9 x10)
      let a := emitWord a (sxtwX x12 x11)
      let a := emitWord a (cmpX x12 x11)
      let a := emitBranchTrap a .ne "lore_rt_trap_overflow"
        (skipName fi idx 0)
      let a := emitWord a (movX x11 x12)
      pure (emitPush a x11)
    else
      pure (emitPush (emitWord a (mulW x11 x9 x10)) x11)
  | _ => throw "internal error: not an add/sub/mul opcode"

private def emitNeg (a0 : Asm) (kind : TypeKind) (fi idx : Nat) :
    Except String Asm := do
  requireInteger kind "neg"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let a := emitPop a0 x9
  if signed then
    if is64 then
      let a := emitMovImm a x12 9223372036854775808
      let a := emitWord a (cmpX x9 x12)
      let a := emitBranchTrap a .eq "lore_rt_trap_overflow"
        (skipName fi idx 0)
      let a := emitWord a (subRegX x11 xzr x9)
      pure (emitPush a x11)
    else
      let a := emitMovImm a x12 2147483648
      let a := emitWord a (cmpW x9 x12)
      let a := emitBranchTrap a .eq "lore_rt_trap_overflow"
        (skipName fi idx 0)
      let a := emitWord a (subReg32 x11 xzr x9)
      let a := emitWord a (sxtwX x11 x11)
      pure (emitPush a x11)
  else
    let a := if is64 then emitWord a (subRegX x11 xzr x9)
      else emitWord a (subReg32 x11 xzr x9)
    let a := emitCanonicalize a kind x11
    pure (emitPush a x11)

private def emitBitNot (a0 : Asm) (kind : TypeKind) :
    Except String Asm := do
  requireInteger kind "bitnot"
  let a := emitPop a0 x9
  let a := if is64Kind kind then emitWord a (mvnX x11 x9)
    else emitWord a (mvnW x11 x9)
  let a := emitCanonicalize a kind x11
  pure (emitPush a x11)

private def emitDivMod (a0 : Asm) (op : Opcode) (kind : TypeKind)
    (fi idx : Nat) : Except String Asm := do
  requireInteger kind "div/mod"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let okLabel := s!"lore_divok_{fi}_{idx}"
  let mut a := emitPop a0 x10
  a := emitPop a x9
  a := emitWord a (cmpX x10 xzr)
  a := emitBranchTrap a .eq "lore_rt_trap_divzero" (skipName fi idx 0)
  if signed then
    if is64 then
      a := emitMovImm a x12 9223372036854775808
      a := emitWord a (cmpX x9 x12)
      a := emitBCond a .ne okLabel
      a := emitMovImm a x12 18446744073709551615
      a := emitWord a (cmpX x10 x12)
      a := emitBranchTrap a .eq "lore_rt_trap_overflow"
        (skipName fi idx 1)
      a := addLabel a okLabel
      if op == .mod then
        a := emitWord a (sdivX x12 x9 x10)
        a := emitWord a (msubX x11 x12 x10 x9)
        pure (emitPush a x11)
      else
        a := emitWord a (sdivX x11 x9 x10)
        pure (emitPush a x11)
    else
      a := emitMovImm a x12 2147483648
      a := emitWord a (cmpW x9 x12)
      a := emitBCond a .ne okLabel
      a := emitMovImm a x12 4294967295
      a := emitWord a (cmpW x10 x12)
      a := emitBranchTrap a .eq "lore_rt_trap_overflow"
        (skipName fi idx 1)
      a := addLabel a okLabel
      if op == .mod then
        a := emitWord a (sdivW x12 x9 x10)
        a := emitWord a (msubW x11 x12 x10 x9)
        a := emitWord a (sxtwX x11 x11)
        pure (emitPush a x11)
      else
        a := emitWord a (sdivW x12 x9 x10)
        a := emitWord a (sxtwX x11 x12)
        pure (emitPush a x11)
  else
    if is64 then
      if op == .mod then
        a := emitWord a (udivX x12 x9 x10)
        a := emitWord a (msubX x11 x12 x10 x9)
        pure (emitPush a x11)
      else
        a := emitWord a (udivX x11 x9 x10)
        pure (emitPush a x11)
    else
      if op == .mod then
        a := emitWord a (udivW x12 x9 x10)
        a := emitWord a (msubW x11 x12 x10 x9)
        pure (emitPush a x11)
      else
        a := emitWord a (udivW x11 x9 x10)
        pure (emitPush a x11)

private def emitBitwiseShift (a0 : Asm) (op : Opcode) (kind : TypeKind) :
    Except String Asm := do
  requireInteger kind "bitwise/shift operation"
  let is64 := is64Kind kind
  let signed := isSignedKind kind
  let a := emitPop a0 x10
  let a := emitPop a x9
  let a ← match op with
    | .bitand =>
      if is64 then pure (emitWord a (andRegX x11 x9 x10))
      else pure (emitWord a (andReg32 x11 x9 x10))
    | .bitor =>
      if is64 then pure (emitWord a (orrRegX x11 x9 x10))
      else pure (emitWord a (orrReg32 x11 x9 x10))
    | .bitxor =>
      if is64 then pure (emitWord a (eorRegX x11 x9 x10))
      else pure (emitWord a (eorReg32 x11 x9 x10))
    | .shl =>
      if is64 then pure (emitWord a (lslRegX x11 x9 x10))
      else pure (emitWord a (lslRegW x11 x9 x10))
    | .shr =>
      if is64 then
        if signed then pure (emitWord a (asrRegX x11 x9 x10))
        else pure (emitWord a (lsrRegX x11 x9 x10))
      else
        if signed then pure (emitWord a (asrRegW x11 x9 x10))
        else pure (emitWord a (lsrRegW x11 x9 x10))
    | _ => throw "internal error: not a bitwise/shift opcode"
  let a := emitCanonicalize a kind x11
  pure (emitPush a x11)

private def unsignedCond (op : Opcode) : Except String Cond :=
  match op with
  | .eq => pure .eq
  | .ne => pure .ne
  | .lt => pure .cc
  | .le => pure .ls
  | .gt => pure .hi
  | .ge => pure .cs
  | _ => throw "internal error: not a comparison opcode"

private def signedCond (op : Opcode) : Except String Cond :=
  match op with
  | .eq => pure .eq
  | .ne => pure .ne
  | .lt => pure .lt
  | .le => pure .le
  | .gt => pure .gt
  | .ge => pure .ge
  | _ => throw "internal error: not a comparison opcode"

private def emitCompare (a0 : Asm) (op : Opcode) (kind : TypeKind) :
    Except String Asm := do
  if kind == .str then
    let a := emitPop a0 x1
    let a := emitPop a x0
    if op == .eq || op == .ne then
      let a := emitBL a "lore_rt_str_eq"
      let a := if op == .ne then
          let a := emitMovImm a x9 1
          emitWord a (eorRegX x0 x0 x9)
        else a
      pure (emitPush a x0)
    else
      let cnd ← signedCond op
      let a := emitBL a "lore_rt_str_cmp"
      let a := emitWord a (cmpX x0 xzr)
      let a := emitWord a (csetX x0 cnd)
      pure (emitPush a x0)
  else if kind == .bool then
    if op != .eq && op != .ne then
      throw s!"bool comparison only supports eq/ne, got {repr op}"
    let cnd ← unsignedCond op
    let a := emitPop a0 x10
    let a := emitPop a x9
    let a := emitWord a (cmpW x9 x10)
    let a := emitWord a (csetX x9 cnd)
    pure (emitPush a x9)
  else if isIntegerKind kind then
    let cnd ← if isSignedKind kind then signedCond op else unsignedCond op
    let a := emitPop a0 x10
    let a := emitPop a x9
    let a := emitWord a (cmpX x9 x10)
    let a := emitWord a (csetX x9 cnd)
    pure (emitPush a x9)
  else
    throw s!"comparison is unsupported for type {kindName kind}"

private def expectArity (name : String) (got want : Nat) :
    Except String Unit :=
  if got != want then
    throw s!"builtin {name} expects {want} argument(s), got {got}"
  else pure ()

private def builtinCall (a0 : Asm) (fi idx id argc : Nat) :
    Except String Asm := do
  match id with
  | 0 => do
    expectArity "print_str" argc 1
    pure (emitBL (emitPop a0 x0) "lore_rt_print_str")
  | 1 => do
    expectArity "print_i32" argc 1
    pure (emitBL (emitPop a0 x0) "lore_rt_print_i32")
  | 2 => do
    expectArity "print_i64" argc 1
    pure (emitBL (emitPop a0 x0) "lore_rt_print_i64")
  | 3 => do
    expectArity "print_u32" argc 1
    pure (emitBL (emitPop a0 x0) "lore_rt_print_u32")
  | 4 => do
    expectArity "print_u64" argc 1
    pure (emitBL (emitPop a0 x0) "lore_rt_print_u64")
  | 5 => do
    expectArity "print_bool" argc 1
    pure (emitBL (emitPop a0 x0) "lore_rt_print_bool")
  | 6 => do
    expectArity "print_nl" argc 0
    pure (emitBL a0 "lore_rt_print_nl")
  | 7 => do
    expectArity "eprint_str" argc 1
    pure (emitBL (emitPop a0 x0) "lore_rt_eprint_str")
  | 8 => do
    expectArity "eprint_nl" argc 0
    pure (emitBL a0 "lore_rt_eprint_nl")
  | 9 => do
    expectArity "assert" argc 1
    let a := emitPop a0 x9
    let a := emitWord a (cmpX x9 xzr)
    pure (emitBranchTrap a .eq "lore_rt_trap_assert" (skipName fi idx 0))
  | 10 => do
    expectArity "str_len" argc 1
    let a := emitBL (emitPop a0 x0) "lore_rt_str_len"
    pure (emitPush a x0)
  | 65 => do
    expectArity "contract" argc 1
    let a := emitPop a0 x9
    let a := emitWord a (cmpX x9 xzr)
    pure (emitBranchTrap a .eq "lore_rt_trap_contract" (skipName fi idx 1))
  | _ => throw s!"unsupported CALL_BUILTIN id {id} (argc {argc})"

private def emitCall (a0 : Asm) (m : Module) (ins : Instr) :
    Except String Asm := do
  let callee ← match m.functions.get? ins.a with
    | some f => pure f
    | none => throw s!"call target {ins.a} is outside the function table"
  if callee.isExtern then
    throw s!"unsupported external call to function index {ins.a} in direct ELF"
  let n := callee.params.size
  if n > 8 then
    throw s!"call to function with {n} parameters is unsupported (max 8 in Lean aarch64 slice)"
  let mut a := a0
  for j in [:n] do
    let k := n - 1 - j
    a := emitPop a (argRegs[k]!)
  a := emitBL a (fnLabel ins.a)
  let retKind ← kindAt m callee.retType
  if retKind != .void then
    a := emitPush a x0
  pure a

private def emitInstr (m : Module) (fi : Nat) (fn : Function) (idx : Nat)
    (ins : Instr) (a0 : Asm) : Except String Asm := do
  let a := a0
  match ins.op with
  | .nop => pure a
  | .label => pure (addLabel a (irLabel fi ins.a))
  | .pushI32 => pure (emitPushImm a (i32PushValue ins.i64))
  | .pushI64 => pure (emitPushImm a (i64Bits ins.i64))
  | .pushU32 => pure (emitPushImm a (ins.u64 % 4294967296))
  | .pushU64 => pure (emitPushImm a (ins.u64 % u64Mod))
  | .pushBool => pure (emitPushImm a (if ins.u64 != 0 then 1 else 0))
  | .pushStr =>
    pure (emitPush (emitAbsLabel a x9 (strDescLabel ins.a)) x9)
  | .loadLocal =>
    if ins.a >= fn.locals.size then
      throw s!"load_local index {ins.a} out of range"
    let a := emitLoadSlot a x9 ins.a
    pure (emitPush a x9)
  | .storeLocal =>
    if ins.a >= fn.locals.size then
      throw s!"store_local index {ins.a} out of range"
    let a := emitPop a x9
    pure (emitStoreSlot a x9 ins.a)
  | .loadGlobal =>
    if ins.a >= m.globals.size then
      throw s!"load_global index {ins.a} out of range"
    let a := emitAbsLabel a x10 (globalLabel ins.a)
    let a := emitWord a (ldrXImm x9 x10 0)
    pure (emitPush a x9)
  | .storeGlobal =>
    if ins.a >= m.globals.size then
      throw s!"store_global index {ins.a} out of range"
    let a := emitPop a x9
    let a := emitAbsLabel a x10 (globalLabel ins.a)
    pure (emitWord a (strXImm x9 x10 0))
  | .dup =>
    let a := emitWord a (ldrXImm x9 sp 0)
    pure (emitPush a x9)
  | .pop => pure (emitWord a (addImmX sp sp 16))
  | .add | .sub | .mul =>
    let k ← kindAt m ins.type
    emitAddSubMul a ins.op k fi idx
  | .div | .mod =>
    let k ← kindAt m ins.type
    emitDivMod a ins.op k fi idx
  | .neg =>
    let k ← kindAt m ins.type
    emitNeg a k fi idx
  | .not =>
    let k ← kindAt m ins.type
    if k != .bool then throw s!"not requires bool, got {kindName k}"
    let a := emitPop a x9
    let a := emitMovImm a x10 1
    let a := emitWord a (eorRegX x11 x9 x10)
    pure (emitPush a x11)
  | .bitnot =>
    let k ← kindAt m ins.type
    emitBitNot a k
  | .bitand | .bitor | .bitxor | .shl | .shr =>
    let k ← kindAt m ins.type
    emitBitwiseShift a ins.op k
  | .eq | .ne | .lt | .le | .gt | .ge =>
    let k ← kindAt m ins.type
    emitCompare a ins.op k
  | .jmp => pure (emitB a (irLabel fi ins.a))
  | .jz =>
    let a := emitPop a x9
    let a := emitWord a (cmpX x9 xzr)
    pure (emitBCond a .eq (irLabel fi ins.a))
  | .jnz =>
    let a := emitPop a x9
    let a := emitWord a (cmpX x9 xzr)
    pure (emitBCond a .ne (irLabel fi ins.a))
  | .call => emitCall a m ins
  | .callBuiltin => builtinCall a fi idx ins.a ins.b
  | .ret =>
    let k ← kindAt m ins.type
    let a := if k == .void then a else emitPop a x0
    pure (emitEpilogue a)
  | .strLen =>
    let a := emitBL (emitPop a x0) "lore_rt_str_len"
    pure (emitPush a x0)
  | .fnAddr =>
    let callee ← match m.functions.get? ins.a with
      | some f => pure f
      | none => throw s!"fn_addr target {ins.a} is outside the function table"
    if callee.isExtern then
      throw s!"unsupported fn_addr to extern function index {ins.a}"
    let a := emitAbsLabel a x9 (fnLabel ins.a)
    pure (emitPush a x9)
  | other =>
    throw s!"unsupported IR instruction {repr other} (line {ins.line}:{ins.col})"

private def emitFunction (m : Module) (fi : Nat) (fn : Function)
    (a0 : Asm) : Except String Asm := do
  if fn.isExtern then pure a0 else do
    if fn.params.size > 8 then
      throw s!"function {fnLabel fi} has {fn.params.size} parameters (max 8 in Lean aarch64 slice)"
    let nLocals := fn.locals.size
    let frameSize := ((nLocals * 8 + 15) / 16) * 16
    let mut a := addLabel a0 (fnLabel fi)
    a := emitWord a (subImmX sp sp 16)
    a := emitWord a (strXImm x30 sp 0)
    a := emitWord a (strXImm x29 sp 8)
    a := emitWord a (addImmX x29 sp 0)
    a := emitSubSp a frameSize
    for k in [:fn.params.size] do
      a := emitStoreSlot a (argRegs[k]!) k
    let mut idx := 0
    for ins in fn.instrs do
      a ← match emitInstr m fi fn idx ins a with
        | .ok v => pure v
        | .error e => throw s!"in function {fnLabel fi} (IR instruction {idx}): {e}"
      idx := idx + 1
    let retKind ← kindAt m fn.retType
    if retKind != .void then
      a := emitMovImm a x0 0
    pure (emitEpilogue a)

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
  let a := emitWord a (addImmX x9 sp 0)
  let a := emitWord a andX9Align16
  let a := emitWord a (addImmX sp x9 0)
  let a ← if m.hasInit then
      match m.functions.get? m.initFunc with
      | some initFn =>
        if initFn.isExtern then
          throw "unsupported extern init function in direct ELF"
        else pure (emitBL a (fnLabel m.initFunc))
      | none => throw "init function index is outside the function table"
    else pure a
  let a := emitBL a (fnLabel mainIdx)
  let retKind ← kindAt m mainFn.retType
  let a := if retKind == .void then emitMovImm a x0 0 else a
  let a := emitMovImm a x8 94
  pure (emitWord a (svc 0))

private def emitRodata (m : Module) (a0 : Asm) : Except String Asm := do
  let mut a := a0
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
  let mut a := addBytes a0 (List.replicate (dataOff - a0.buf.size) 0)
  for i in [:m.strings.size] do
    let str := m.strings[i]!
    a := addLabel a (strDescLabel i)
    a := emitDataAbs64 a (strDataLabel i)
    a := emitU64 a str.len
  -- Reserve real file bytes so the RW segment always has a file payload.
  a := addBytes a (List.replicate 16 0)
  let bssStart := a.buf.size
  for i in [:m.globals.size] do
    a := addLabelAt a (globalLabel i) (bssStart + 8 * i)
  return a

-- ---------------------------------------------------------------------------
-- Fixup resolution and ELF writer
-- ---------------------------------------------------------------------------

private def findLabel (xs : List (String × Nat)) (name : String) :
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

private def branchImmValue (fromOff toOff bits : Nat) :
    Except String Nat := do
  let diff := if toOff >= fromOff then toOff - fromOff else fromOff - toOff
  if diff % 4 != 0 then
    throw s!"branch target offset {toOff} from {fromOff} is not 4-byte aligned"
  let words := diff / 4
  let half := 2 ^ (bits - 1)
  if words >= half then
    throw "branch target is out of range"
  let modulus := 2 ^ bits
  if toOff >= fromOff then
    pure (words % modulus)
  else
    pure ((modulus - (words % modulus)) % modulus)

private def resolveBranches (labels : Array (String × Nat))
    (buf : Array UInt8) (fixes : List BranchFix) :
    Except String (Array UInt8) :=
  match fixes with
  | [] => pure buf
  | f :: rest => do
    let target ← findLabelE labels f.target
    let word ← match f.kind with
      | .b => do
        let imm ← branchImmValue f.off target 26
        pure (0x14000000 + imm)
      | .bl => do
        let imm ← branchImmValue f.off target 26
        pure (0x94000000 + imm)
      | .bcond cond => do
        let imm ← branchImmValue f.off target 19
        pure (0x54000000 + imm * 32 + condCode cond)
    let buf' := setBytes buf f.off (wordBytes word)
    resolveBranches labels buf' rest

private def resolveCodeAbss (labels : Array (String × Nat))
    (buf : Array UInt8) (fixes : List CodeAbsFix) :
    Except String (Array UInt8) :=
  match fixes with
  | [] => pure buf
  | f :: rest => do
    let target ← findLabelE labels f.target
    let addr := baseVaddr + target
    let c0 := addr % 65536
    let c1 := (addr / 65536) % 65536
    let c2 := (addr / 4294967296) % 65536
    let c3 := (addr / 281474976710656) % 65536
    let buf := setBytes buf f.off (wordBytes (movzXNum f.rdNum c0 0))
    let buf := setBytes buf (f.off + 4) (wordBytes (movkXNum f.rdNum c1 1))
    let buf := setBytes buf (f.off + 8) (wordBytes (movkXNum f.rdNum c2 2))
    let buf := setBytes buf (f.off + 12) (wordBytes (movkXNum f.rdNum c3 3))
    resolveCodeAbss labels buf rest

private def resolveDataAbss (labels : Array (String × Nat))
    (buf : Array UInt8) (fixes : List DataAbsFix) :
    Except String (Array UInt8) :=
  match fixes with
  | [] => pure buf
  | f :: rest => do
    let target ← findLabelE labels f.target
    let addr : Int := Int.ofNat (baseVaddr + target)
    let buf' := setBytes buf f.off (u64Bytes addr)
    resolveDataAbss labels buf' rest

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

private def validateModuleSlice (m : Module) : Except String Unit := do
  let validateKind (k : TypeKind) (what : String) : Except String Unit :=
    match k with
    | .void | .bool | .i32 | .i64 | .u32 | .u64 | .str => pure ()
    | _ => throw s!"unsupported type {kindName k} in {what}"
  for g in m.globals do
    let k ← kindAt m g.type
    validateKind k "global type"
  for fn in m.functions do
    let rk ← kindAt m fn.retType
    validateKind rk "function return type"
    if fn.params.size > 8 then
      throw s!"function has {fn.params.size} parameters (max 8 in Lean aarch64 slice)"
    for p in fn.params do
      let k ← kindAt m p
      validateKind k "function parameter type"
    for loc in fn.locals do
      let k ← kindAt m loc.type
      validateKind k "local type"
    for ins in fn.instrs do
      if ins.type != noIndex then
        let k ← kindAt m ins.type
        validateKind k "instruction type"

def emitExecutable (m : Module) : Except String ByteArray := do
  validateModuleSlice m
  let mainIdx ← match findMainIndex m with
    | some i => pure i
    | none => throw "module has no non-extern main function"
  -- Reserve the 64-byte ELF header and two 56-byte program headers.
  let a0 : Asm := { buf := (List.replicate 176 (0 : UInt8)).toArray }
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
  let bssBytes := 8 * m.globals.size
  let startOff ← findLabelE a4.labels "_start"
  let entry := baseVaddr + startOff
  let mut buf := a4.buf
  -- ELF header
  buf := putHeaderBytes buf 0
    [0x7F, 0x45, 0x4C, 0x46, 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0]
  buf := putU16 buf 0x10 2        -- ET_EXEC
  buf := putU16 buf 0x12 183      -- EM_AARCH64
  buf := putU32 buf 0x14 1        -- EV_CURRENT
  buf := putU64 buf 0x18 entry
  buf := putU64 buf 0x20 64       -- e_phoff
  buf := putU64 buf 0x28 0        -- e_shoff
  buf := putU32 buf 0x30 0        -- e_flags
  buf := putU16 buf 0x34 64       -- e_ehsize
  buf := putU16 buf 0x36 56       -- e_phentsize
  buf := putU16 buf 0x38 2        -- e_phnum
  buf := putU16 buf 0x3A 0
  buf := putU16 buf 0x3C 0
  buf := putU16 buf 0x3E 0
  -- PT_LOAD RX: headers + code + rodata
  buf := putPhdr buf 64 1 5 0 baseVaddr rxEnd rxEnd pageSize
  -- PT_LOAD RW: string descriptors + zero data + bss globals
  buf := putPhdr buf 120 1 6 dataOff (baseVaddr + dataOff)
    dataFileBytes (dataFileBytes + bssBytes) pageSize
  -- Apply all static fixups; no runtime relocations remain.
  buf ← resolveBranches a4.labels buf a4.branches.toList
  buf ← resolveCodeAbss a4.labels buf a4.codeAbss.toList
  buf ← resolveDataAbss a4.labels buf a4.dataAbss.toList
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

private partial def readStdinAll (strm : IO.FS.Stream) (acc : String) :
    IO String := do
  let line ← strm.getLine
  if line.isEmpty then pure acc
  else readStdinAll strm (acc ++ line)

def runCli (args : List String) : IO UInt32 := do
  let (inp, outp) ← match parseCliArgs args with
    | .ok v => pure v
    | .error e =>
      IO.eprintln s!"elfa64: {e}"
      return 1
  let input ← match inp with
    | some path => IO.FS.readFile path
    | none =>
      let stdin ← IO.getStdin
      readStdinAll stdin ""
  match parseModule input with
  | .error e =>
    IO.eprintln s!"elfa64: IR parse error: {e}"
    return 1
  | .ok mod =>
    match emitExecutable mod with
    | .error e =>
      IO.eprintln s!"elfa64: emit error: {e}"
      return 1
    | .ok bytes =>
      match outp with
      | some path =>
        IO.FS.writeBinFile path bytes
        return 0
      | none =>
        IO.eprintln "elfa64: --output is required for binary output"
        return 1

end Lore.ElfA64

def main (args : List String) : IO UInt32 := Lore.ElfA64.runCli args
