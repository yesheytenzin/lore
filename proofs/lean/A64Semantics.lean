import Std
import A64Decode

/-!
# Small-step AArch64 machine semantics for the encoded instruction subset

This file pairs the word/byte decoder in `A64Decode.lean` with an executable
small-step machine model for the subset emitted by `A64Encode.lean`.

Modelling assumptions:

* 31 general-purpose registers `x0..x30` plus a separate stack pointer `sp`.
  Register number 31 reads as zero (`xzr`) and discards writes in GPR contexts;
  in `add`/`sub` immediate and load/store base contexts it reads/writes `sp`.
* NZCV condition flags.  The encoded subset contains only non-flag-setting
  instructions, so every instruction preserves NZCV; `b.cond` evaluates it.
* Byte-addressed memory `Nat → BitVec 8`; 64-bit loads/stores are explicitly
  little-endian (`write64` / `read64`).
* `pc : Nat`, advanced by 4 for non-branch instructions and wrapped modulo
  `2^64` for branch targets using sign-extended immediate fields.
* `svc #imm16` is an abstract syscall event: it records `(imm16, x8)` in a log
  and advances `pc` by 4, without modelling exception entry or kernel effects.
* `ret` reads `x30` directly into `pc` without checking alignment or trapping.

All proofs are constructive and complete.
-/

namespace Lore.A64Semantics

open Lore.A64Encode
open Lore.A64Decode

abbrev U64 := BitVec 64
abbrev U8 := BitVec 8
abbrev Mem := Nat → U8

/-! ## Memory: byte-addressed with explicit little-endian 64-bit accesses -/

/-- Byte `i` (counting from the least significant) of a 64-bit word. -/
def byteOf (v : U64) (i : Nat) : U8 :=
  BitVec.ofNat 8 (v.toNat / 256 ^ i)

/-- Write a 64-bit word little-endian at byte address `addr`. -/
def write64 (mem : Mem) (addr : Nat) (v : U64) : Mem :=
  fun a =>
    if addr ≤ a ∧ a < addr + 8 then
      byteOf v (a - addr)
    else
      mem a

/-- Read a 64-bit little-endian word from byte address `addr`. -/
def read64 (mem : Mem) (addr : Nat) : U64 :=
  BitVec.ofNat 64 (
    (mem addr).toNat
    + 256 * (mem (addr + 1)).toNat
    + 65536 * (mem (addr + 2)).toNat
    + 16777216 * (mem (addr + 3)).toNat
    + 4294967296 * (mem (addr + 4)).toNat
    + 1099511627776 * (mem (addr + 5)).toNat
    + 281474976710656 * (mem (addr + 6)).toNat
    + 72057594037927936 * (mem (addr + 7)).toNat)

theorem write64_at (mem : Mem) (addr : Nat) (v : U64) (i : Nat) (hi : i < 8) :
    write64 mem addr v (addr + i) = byteOf v i := by
  unfold write64
  have hcond : addr ≤ addr + i ∧ addr + i < addr + 8 := by omega
  have hsub : addr + i - addr = i := by omega
  simp [hcond, hsub]

theorem read64_write64 (mem : Mem) (addr : Nat) (v : U64) :
    read64 (write64 mem addr v) addr = v := by
  have h0 : write64 mem addr v addr = byteOf v 0 := by
    simpa using write64_at mem addr v 0 (by decide)
  have h1 : write64 mem addr v (addr + 1) = byteOf v 1 :=
    write64_at mem addr v 1 (by decide)
  have h2 : write64 mem addr v (addr + 2) = byteOf v 2 :=
    write64_at mem addr v 2 (by decide)
  have h3 : write64 mem addr v (addr + 3) = byteOf v 3 :=
    write64_at mem addr v 3 (by decide)
  have h4 : write64 mem addr v (addr + 4) = byteOf v 4 :=
    write64_at mem addr v 4 (by decide)
  have h5 : write64 mem addr v (addr + 5) = byteOf v 5 :=
    write64_at mem addr v 5 (by decide)
  have h6 : write64 mem addr v (addr + 6) = byteOf v 6 :=
    write64_at mem addr v 6 (by decide)
  have h7 : write64 mem addr v (addr + 7) = byteOf v 7 :=
    write64_at mem addr v 7 (by decide)
  apply BitVec.eq_of_toNat_eq
  simp only [read64, h0, h1, h2, h3, h4, h5, h6, h7,
    byteOf, BitVec.toNat_ofNat]
  have hv : v.toNat < 18446744073709551616 := v.isLt
  omega

/-! ## Registers, SP/XZR contexts, and flags -/

/-- Read a GPR in a GPR context (`num = 31` reads as XZR = 0). -/
def getReg (rs : Fin 31 → U64) (r : Reg) : U64 :=
  if h : r.num < 31 then rs ⟨r.num, h⟩ else 0#64

/-- Write a GPR in a GPR context (`num = 31` discards the write). -/
def setReg (rs : Fin 31 → U64) (r : Reg) (v : U64) : Fin 31 → U64 :=
  if h : r.num < 31 then
    fun i => if i = ⟨r.num, h⟩ then v else rs i
  else rs

/-- Read a register in an SP-capable context (`num = 31` reads SP). -/
def readSP (rs : Fin 31 → U64) (sp : U64) (r : Reg) : U64 :=
  if h : r.num < 31 then rs ⟨r.num, h⟩ else sp

/-- Write a register in an SP-capable context (`num = 31` writes SP). -/
def writeSP (rs : Fin 31 → U64) (sp : U64) (r : Reg) (v : U64) :
    (Fin 31 → U64) × U64 :=
  if r.num < 31 then (setReg rs r v, sp) else (rs, v)

theorem reg_num_eq_of_num_eq {a b : Reg} (h : a.num = b.num) : a = b := by
  cases a with
  | mk an ah =>
    cases b with
    | mk bn bh =>
      simp only at h
      subst h
      rfl

theorem reg_num_ne_of_ne {a b : Reg} (h : a ≠ b) : a.num ≠ b.num := by
  intro hn
  apply h
  exact reg_num_eq_of_num_eq hn

theorem getReg_xzr (rs : Fin 31 → U64) : getReg rs xzr = 0#64 := by
  simp [getReg, xzr]

theorem setReg_xzr (rs : Fin 31 → U64) (v : U64) :
    setReg rs xzr v = rs := by
  funext i
  simp [setReg, xzr]

theorem writeSP_xzr (rs : Fin 31 → U64) (sp : U64) (v : U64) :
    writeSP rs sp xzr v = (rs, v) := by
  simp [writeSP, xzr]

theorem writeSP_xzr_snd (rs : Fin 31 → U64) (sp : U64) (v : U64) :
    (writeSP rs sp xzr v).2 = v := by
  rw [writeSP_xzr]

theorem getReg_setReg_same (rs : Fin 31 → U64) (r : Reg) (v : U64)
    (hr : r.num < 31) :
    getReg (setReg rs r v) r = v := by
  have hlt : r.num < 31 := hr
  simp only [getReg, setReg, hlt, dite_true, ite_true]

theorem getReg_setReg_ne (rs : Fin 31 → U64) (r r' : Reg) (v : U64)
    (h : r' ≠ r) :
    getReg (setReg rs r v) r' = getReg rs r' := by
  have hnum : r'.num ≠ r.num := reg_num_ne_of_ne h
  by_cases hlt : r.num < 31
  · by_cases hlt' : r'.num < 31
    · have hfin : (⟨r'.num, hlt'⟩ : Fin 31) ≠ ⟨r.num, hlt⟩ := by
        intro he
        exact hnum (congrArg Fin.val he)
      simp [getReg, setReg, hlt, hlt', hfin]
    · have hboth : r'.num = 31 := by
        have h32 := r'.h
        omega
      simp [getReg, hlt', hboth]
  · simp [setReg, hlt]

theorem writeSP_of_lt (rs : Fin 31 → U64) (sp : U64) (r : Reg) (v : U64)
    (h : r.num < 31) :
    (writeSP rs sp r v).1 = setReg rs r v ∧ (writeSP rs sp r v).2 = sp := by
  simp [writeSP, h]

/-- NZCV condition flags. -/
structure NZCV where
  n : Bool
  z : Bool
  c : Bool
  v : Bool
  deriving DecidableEq, Repr, Inhabited

def noFlags : NZCV :=
  { n := false, z := false, c := false, v := false }

/-- Sign bit of a 64-bit word. -/
def signBit (v : U64) : Bool :=
  v.toNat / 9223372036854775808 == 1

/-- NZCV produced by a 64-bit `adds`. Carry is unsigned carry-out and
    overflow is the signed two's-complement overflow condition. -/
def addNZCV (a b : U64) : NZCV :=
  let r := a + b
  { n := signBit r
    z := r.toNat == 0
    c := decide (18446744073709551616 ≤ a.toNat + b.toNat)
    v := (signBit a == signBit b) && (signBit r != signBit a) }

/-- NZCV produced by a 64-bit `subs` (`cmp`). AArch64 carry is NOT borrow:
    `c = (a >= b)` unsigned. -/
def subNZCV (a b : U64) : NZCV :=
  let r := a - b
  { n := signBit r
    z := r.toNat == 0
    c := decide (a.toNat ≥ b.toNat)
    v := (signBit a != signBit b) && (signBit r != signBit a) }

/-- Sign-extension of the low word as produced by `asr xd, xn, #63`. -/
def signExtend63 (v : U64) : U64 :=
  if signBit v then BitVec.ofNat 64 18446744073709551615 else 0#64

/-- High 64 bits of the signed 128-bit product (`smulh`). -/
def smulhVal (a b : U64) : U64 :=
  BitVec.ofInt 64 ((a.toInt * b.toInt) / 18446744073709551616)

/-- Signed 64-bit multiplication overflow predicate. -/
def mulOverflow (a b : U64) : Bool :=
  let p : Int := a.toInt * b.toInt
  decide (p < (-9223372036854775808 : Int) ∨
    p > (9223372036854775807 : Int))

/-- Integer division truncating toward zero (same convention as the IR
    interpreter and x86 `idiv`). -/
def intTruncDiv (a b : Int) : Int :=
  let q := a.natAbs / b.natAbs
  if (a < 0) == (b < 0) then Int.ofNat q else -Int.ofNat q

/-- Integer remainder associated with `intTruncDiv`. -/
def intTruncRem (a b : Int) : Int :=
  a - intTruncDiv a b * b

/-- Whether an integer fits in signed 64 bits. -/
def fitsSigned64 (v : Int) : Bool :=
  decide (v ≥ (-9223372036854775808 : Int) ∧
    v ≤ (9223372036854775807 : Int))

/-- AArch64 condition-code evaluation over NZCV. -/
def evalCond (cond : Cond) (f : NZCV) : Bool :=
  match cond with
  | .eq => f.z
  | .ne => !f.z
  | .cs => f.c
  | .cc => !f.c
  | .mi => f.n
  | .pl => !f.n
  | .vs => f.v
  | .vc => !f.v
  | .hi => f.c && !f.z
  | .ls => !f.c || f.z
  | .ge => f.n == f.v
  | .lt => f.n != f.v
  | .gt => !f.z && (f.n == f.v)
  | .le => f.z || (f.n != f.v)

/-! ## MOVZ / MOVK lane values -/

/-- Lane shift in bits for `hw` in `0..3`. -/
def laneShift (hw : Nat) : Nat := (hw % 4) * 16

/-- `2^(lane shift)`, the size of the selected 16-bit lane in values. -/
def laneSpan (hw : Nat) : Nat := 2 ^ laneShift hw

/-- Zero-fill into the selected lane: `movz xd, #imm16, lsl #(hw*16)`. -/
def movzVal (imm16 hw : Nat) : U64 :=
  BitVec.ofNat 64 ((imm16 % 65536) * laneSpan hw)

/-- Replace the selected 16-bit lane, preserving the other three lanes:
    `movk xd, #imm16, lsl #(hw*16)`. -/
def movkVal (old : U64) (imm16 hw : Nat) : U64 :=
  let span := laneSpan hw
  let low := old.toNat % span
  let high := (old.toNat / (span * 65536)) * (span * 65536)
  BitVec.ofNat 64 (low + (imm16 % 65536) * span + high)

theorem laneSpan_pos (hw : Nat) : 0 < laneSpan hw := by
  unfold laneSpan
  exact Nat.pow_pos (by decide : 0 < 2)

private theorem laneProduct_lt (a hw : Nat) (ha : a < 65536) :
    a * laneSpan hw < 18446744073709551616 := by
  have hmod : hw % 4 < 4 := Nat.mod_lt _ (by decide)
  have hcases : hw % 4 = 0 ∨ hw % 4 = 1 ∨ hw % 4 = 2 ∨ hw % 4 = 3 := by omega
  rcases hcases with h | h | h | h <;>
    simp [laneSpan, laneShift, h] <;>
    omega

theorem movzVal_toNat (imm16 hw : Nat) :
    (movzVal imm16 hw).toNat = (imm16 % 65536) * laneSpan hw := by
  have hlt := laneProduct_lt (imm16 % 65536) hw (Nat.mod_lt _ (by decide))
  unfold movzVal
  simp only [BitVec.toNat_ofNat]
  exact Nat.mod_eq_of_lt hlt

theorem movkVal_movzVal_same_lane (a b hw : Nat) :
    movkVal (movzVal a hw) b hw = movzVal b hw := by
  apply BitVec.eq_of_toNat_eq
  have hspanPos : 0 < laneSpan hw := laneSpan_pos hw
  have ha : a % 65536 < 65536 := Nat.mod_lt _ (by decide)
  have hb : b % 65536 < 65536 := Nat.mod_lt _ (by decide)
  have hprodLtB := laneProduct_lt (b % 65536) hw hb
  have hlow : ((movzVal a hw).toNat) % laneSpan hw = 0 := by
    rw [movzVal_toNat]
    exact Nat.mod_eq_zero_of_dvd ⟨a % 65536, by rw [Nat.mul_comm]⟩
  have hdiv : ((movzVal a hw).toNat / (laneSpan hw * 65536)) = 0 := by
    rw [movzVal_toNat]
    apply Nat.div_eq_of_lt
    have hlt2 : (a % 65536) * laneSpan hw < 65536 * laneSpan hw := by
      apply Nat.mul_lt_mul_of_pos_right ha hspanPos
    omega
  unfold movkVal
  simp only [hlow, hdiv, Nat.zero_mul, Nat.zero_add]
  have hmod : ((b % 65536) * laneSpan hw) % 18446744073709551616 =
      (b % 65536) * laneSpan hw := Nat.mod_eq_of_lt hprodLtB
  simp only [BitVec.toNat_ofNat, hmod, movzVal_toNat]
  simp only [Nat.add_zero]
  exact Nat.mod_eq_of_lt hprodLtB

/-! ## Branch offsets and machine state -/

/-- Sign-extended branch byte displacement from an `imm` field of `bits` bits,
    represented modulo `2^64`. -/
def signedOffset (bits imm : Nat) : Nat :=
  let v := imm % 2 ^ bits
  let raw := v * 4
  if v < 2 ^ (bits - 1) then raw
  else raw + (18446744073709551616 - 2 ^ (bits + 2))

/-- Branch target: `pc + 4 + signExtend(imm) * 4`, wrapping modulo `2^64`. -/
def branchTarget (pc bits imm : Nat) : Nat :=
  (pc + 4 + signedOffset bits imm) % 18446744073709551616

theorem signedOffset_pos (bits imm : Nat)
    (hsign : imm % 2 ^ bits < 2 ^ (bits - 1)) :
    signedOffset bits imm = (imm % 2 ^ bits) * 4 := by
  unfold signedOffset
  simp only [hsign, ite_true]

theorem branchTarget_small (pc bits imm : Nat)
    (hsign : imm % 2 ^ bits < 2 ^ (bits - 1))
    (hno : pc + 4 + (imm % 2 ^ bits) * 4 < 18446744073709551616) :
    branchTarget pc bits imm = pc + 4 + (imm % 2 ^ bits) * 4 := by
  unfold branchTarget
  rw [signedOffset_pos bits imm hsign, Nat.mod_eq_of_lt hno]

structure Machine where
  regs : Fin 31 → U64
  sp : U64
  flags : NZCV
  mem : Mem
  pc : Nat
  syscalls : List (Nat × U64)

/-- Initial machine with all registers/SP/flags/memory zeroed, empty log. -/
def initial (pc : Nat := 0) : Machine :=
  { regs := fun _ => 0#64
    sp := 0#64
    flags := noFlags
    mem := fun _ => 0#8
    pc := pc
    syscalls := [] }

/-! ## Small-step instruction semantics -/

/-- Execute one decoded instruction. -/
def stepInstr (m : Machine) : Instr → Option Machine
  | .movz rd imm16 hw =>
      some { m with
        regs := setReg m.regs rd (movzVal imm16 hw)
        pc := m.pc + 4 }
  | .movk rd imm16 hw =>
      some { m with
        regs := setReg m.regs rd
          (movkVal (getReg m.regs rd) imm16 hw)
        pc := m.pc + 4 }
  | .mov rd rm =>
      some { m with
        regs := setReg m.regs rd (getReg m.regs rm)
        pc := m.pc + 4 }
  | .addImm rd rn imm12 =>
      let r := readSP m.regs m.sp rn + BitVec.ofNat 64 (imm12 % 4096)
      let w := writeSP m.regs m.sp rd r
      some { m with regs := w.1, sp := w.2, pc := m.pc + 4 }
  | .subImm rd rn imm12 =>
      let r := readSP m.regs m.sp rn - BitVec.ofNat 64 (imm12 % 4096)
      let w := writeSP m.regs m.sp rd r
      some { m with regs := w.1, sp := w.2, pc := m.pc + 4 }
  | .addReg rd rn rm =>
      some { m with
        regs := setReg m.regs rd (getReg m.regs rn + getReg m.regs rm)
        pc := m.pc + 4 }
  | .subReg rd rn rm =>
      some { m with
        regs := setReg m.regs rd (getReg m.regs rn - getReg m.regs rm)
        pc := m.pc + 4 }
  | .andReg rd rn rm =>
      some { m with
        regs := setReg m.regs rd (getReg m.regs rn &&& getReg m.regs rm)
        pc := m.pc + 4 }
  | .orrReg rd rn rm =>
      some { m with
        regs := setReg m.regs rd (getReg m.regs rn ||| getReg m.regs rm)
        pc := m.pc + 4 }
  | .eorReg rd rn rm =>
      some { m with
        regs := setReg m.regs rd (getReg m.regs rn ^^^ getReg m.regs rm)
        pc := m.pc + 4 }
  | .ldr rt rn off =>
      let addr := (readSP m.regs m.sp rn + BitVec.ofNat 64 off).toNat
      some { m with
        regs := setReg m.regs rt (read64 m.mem addr)
        pc := m.pc + 4 }
  | .str rt rn off =>
      let addr := (readSP m.regs m.sp rn + BitVec.ofNat 64 off).toNat
      some { m with
        mem := write64 m.mem addr (getReg m.regs rt)
        pc := m.pc + 4 }
  | .b imm26 =>
      some { m with pc := branchTarget m.pc 26 imm26 }
  | .bl imm26 =>
      some { m with
        regs := setReg m.regs x30 (BitVec.ofNat 64 (m.pc + 4))
        pc := branchTarget m.pc 26 imm26 }
  | .bCond cond imm19 =>
      let pc' := if evalCond cond m.flags then
        branchTarget m.pc 19 imm19
      else m.pc + 4
      some { m with pc := pc' }
  | .ret =>
      some { m with pc := (getReg m.regs x30).toNat }
  | .svc imm16 =>
      some { m with
        syscalls := (imm16 % 65536, getReg m.regs x8) :: m.syscalls
        pc := m.pc + 4 }
  | .addsReg rd rn rm =>
      let a := getReg m.regs rn
      let b := getReg m.regs rm
      some { m with
        regs := setReg m.regs rd (a + b)
        flags := addNZCV a b
        pc := m.pc + 4 }
  | .subsReg rd rn rm =>
      let a := getReg m.regs rn
      let b := getReg m.regs rm
      some { m with
        regs := setReg m.regs rd (a - b)
        flags := subNZCV a b
        pc := m.pc + 4 }
  | .mul rd rn rm =>
      some { m with
        regs := setReg m.regs rd (getReg m.regs rn * getReg m.regs rm)
        pc := m.pc + 4 }
  | .msub rd rn rm ra =>
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs ra - getReg m.regs rn * getReg m.regs rm)
        pc := m.pc + 4 }
  | .smulh rd rn rm =>
      some { m with
        regs := setReg m.regs rd (smulhVal (getReg m.regs rn) (getReg m.regs rm))
        pc := m.pc + 4 }
  | .udiv rd rn rm =>
      let a := getReg m.regs rn
      let b := getReg m.regs rm
      some { m with
        regs := setReg m.regs rd (BitVec.ofNat 64 (a.toNat / b.toNat))
        pc := m.pc + 4 }
  | .sdiv rd rn rm =>
      some { m with
        regs := setReg m.regs rd
          (BitVec.ofInt 64 (intTruncDiv (getReg m.regs rn).toInt (getReg m.regs rm).toInt))
        pc := m.pc + 4 }
  | .csel rd rn rm cond =>
      some { m with
        regs := setReg m.regs rd
          (if evalCond cond m.flags then getReg m.regs rn else getReg m.regs rm)
        pc := m.pc + 4 }
  | .csinc rd rn rm cond =>
      some { m with
        regs := setReg m.regs rd
          (if evalCond cond m.flags then getReg m.regs rn
           else getReg m.regs rm + 1#64)
        pc := m.pc + 4 }
  | .asr63 rd rn =>
      some { m with
        regs := setReg m.regs rd (signExtend63 (getReg m.regs rn))
        pc := m.pc + 4 }
  | .udf => none

/-- Execute the first decoded instruction in a byte stream. -/
def stepBytes (bs : Bytes) (m : Machine) : Option Machine :=
  match decodeBytes bs with
  | some (instr, _rest) => stepInstr m instr
  | none => none

/-- Execute an encoded 32-bit instruction word (serialized little-endian). -/
def stepWord (w : Nat) (m : Machine) : Option Machine :=
  stepBytes (wordBytes w) m

theorem stepBytes_eq_stepInstr {bs : Bytes} {instr : Instr} {rest : Bytes}
    (h : decodeBytes bs = some (instr, rest)) :
    stepBytes bs m = stepInstr m instr := by
  simp [stepBytes, h]

/-! ## Decode-to-semantics equations -/

theorem stepWord_movz (rd : Reg) (imm16 hw : Nat) (m : Machine) :
    stepWord (movzX rd imm16 hw) m =
      some { m with
        regs := setReg m.regs rd (movzVal (imm16 % 65536) (hw % 4))
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (movzX rd imm16 hw)) =
      some (.movz rd (imm16 % 65536) (hw % 4), []) := by
    simpa using decodeBytes_movz rd imm16 hw []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_movk (rd : Reg) (imm16 hw : Nat) (m : Machine) :
    stepWord (movkX rd imm16 hw) m =
      some { m with
        regs := setReg m.regs rd
          (movkVal (getReg m.regs rd) (imm16 % 65536) (hw % 4))
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (movkX rd imm16 hw)) =
      some (.movk rd (imm16 % 65536) (hw % 4), []) := by
    simpa using decodeBytes_movk rd imm16 hw []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_mov (rd rm : Reg) (m : Machine) :
    stepWord (movX rd rm) m =
      some { m with
        regs := setReg m.regs rd (getReg m.regs rm)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (movX rd rm)) = some (.mov rd rm, []) := by
    simpa using decodeBytes_mov rd rm []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_addImm (rd rn : Reg) (imm12 : Nat) (m : Machine) :
    stepWord (addImmX rd rn imm12) m =
      some { m with
        regs := (writeSP m.regs m.sp rd
          (readSP m.regs m.sp rn + BitVec.ofNat 64 (imm12 % 4096))).1
        sp := (writeSP m.regs m.sp rd
          (readSP m.regs m.sp rn + BitVec.ofNat 64 (imm12 % 4096))).2
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (addImmX rd rn imm12)) =
      some (.addImm rd rn (imm12 % 4096), []) := by
    simpa using decodeBytes_addImm rd rn imm12 []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_subImm (rd rn : Reg) (imm12 : Nat) (m : Machine) :
    stepWord (subImmX rd rn imm12) m =
      some { m with
        regs := (writeSP m.regs m.sp rd
          (readSP m.regs m.sp rn - BitVec.ofNat 64 (imm12 % 4096))).1
        sp := (writeSP m.regs m.sp rd
          (readSP m.regs m.sp rn - BitVec.ofNat 64 (imm12 % 4096))).2
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (subImmX rd rn imm12)) =
      some (.subImm rd rn (imm12 % 4096), []) := by
    simpa using decodeBytes_subImm rd rn imm12 []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_addReg (rd rn rm : Reg) (m : Machine) :
    stepWord (addRegX rd rn rm) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rn + getReg m.regs rm)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (addRegX rd rn rm)) =
      some (.addReg rd rn rm, []) := by
    simpa using decodeBytes_addReg rd rn rm []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_subReg (rd rn rm : Reg) (m : Machine) :
    stepWord (subRegX rd rn rm) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rn - getReg m.regs rm)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (subRegX rd rn rm)) =
      some (.subReg rd rn rm, []) := by
    simpa using decodeBytes_subReg rd rn rm []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_andReg (rd rn rm : Reg) (m : Machine) :
    stepWord (andRegX rd rn rm) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rn &&& getReg m.regs rm)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (andRegX rd rn rm)) =
      some (.andReg rd rn rm, []) := by
    simpa using decodeBytes_andReg rd rn rm []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_orrReg (rd rn rm : Reg) (m : Machine) (hrn : rn.num ≠ 31) :
    stepWord (orrRegX rd rn rm) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rn ||| getReg m.regs rm)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (orrRegX rd rn rm)) =
      some (.orrReg rd rn rm, []) := by
    simpa using decodeBytes_orrReg rd rn rm hrn []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_orrReg_xzr (rd rm : Reg) (m : Machine) :
    stepWord (orrRegX rd xzr rm) m =
      some { m with
        regs := setReg m.regs rd (getReg m.regs rm)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (orrRegX rd xzr rm)) =
      some (.mov rd rm, []) := by
    simpa using decodeBytes_orrReg_xzr rd rm []
  simp [stepWord, stepBytes, hdec, stepInstr, getReg_xzr]

theorem stepWord_eorReg (rd rn rm : Reg) (m : Machine) :
    stepWord (eorRegX rd rn rm) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rn ^^^ getReg m.regs rm)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (eorRegX rd rn rm)) =
      some (.eorReg rd rn rm, []) := by
    simpa using decodeBytes_eorReg rd rn rm []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_ldr (rt rn : Reg) (off : Nat) (m : Machine) :
    stepWord (ldrXImm rt rn off) m =
      some { m with
        regs := setReg m.regs rt
          (read64 m.mem
            ((readSP m.regs m.sp rn +
              BitVec.ofNat 64 (((off / 8) % 4096) * 8)).toNat))
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (ldrXImm rt rn off)) =
      some (.ldr rt rn (((off / 8) % 4096) * 8), []) := by
    simpa using decodeBytes_ldr rt rn off []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_str (rt rn : Reg) (off : Nat) (m : Machine) :
    stepWord (strXImm rt rn off) m =
      some { m with
        mem := write64 m.mem
          ((readSP m.regs m.sp rn +
            BitVec.ofNat 64 (((off / 8) % 4096) * 8)).toNat)
          (getReg m.regs rt)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (strXImm rt rn off)) =
      some (.str rt rn (((off / 8) % 4096) * 8), []) := by
    simpa using decodeBytes_str rt rn off []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_b (disp : Int) (m : Machine) :
    stepWord (bRel disp) m =
      some { m with pc := branchTarget m.pc 26 (bRel disp % 67108864) } := by
  have hdec : decodeBytes (wordBytes (bRel disp)) =
      some (.b (bRel disp % 67108864), []) := by
    simpa using decodeBytes_b disp []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_bl (disp : Int) (m : Machine) :
    stepWord (blRel disp) m =
      some { m with
        regs := setReg m.regs x30 (BitVec.ofNat 64 (m.pc + 4))
        pc := branchTarget m.pc 26 (blRel disp % 67108864) } := by
  have hdec : decodeBytes (wordBytes (blRel disp)) =
      some (.bl (blRel disp % 67108864), []) := by
    simpa using decodeBytes_bl disp []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_bCond (c : Cond) (disp : Int) (m : Machine) :
    stepWord (bCondRel c disp) m =
      some { m with
        pc := if evalCond c m.flags then
          branchTarget m.pc 19 ((bCondRel c disp / 32) % 524288)
        else m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (bCondRel c disp)) =
      some (.bCond c ((bCondRel c disp / 32) % 524288), []) := by
    simpa using decodeBytes_bCond c disp []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_ret (m : Machine) :
    stepWord ret m =
      some { m with pc := (getReg m.regs x30).toNat } := by
  have hdec : decodeBytes (wordBytes ret) = some (.ret, []) := by
    simpa using decodeBytes_ret []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_svc (imm16 : Nat) (m : Machine) :
    stepWord (svc imm16) m =
      some { m with
        syscalls := (imm16 % 65536, getReg m.regs x8) :: m.syscalls
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (svc imm16)) =
      some (.svc (imm16 % 65536), []) := by
    simpa using decodeBytes_svc imm16 []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_addsReg (rd rn rm : Reg) (m : Machine) :
    stepWord (addsRegX rd rn rm) m =
      some { m with
        regs := setReg m.regs rd (getReg m.regs rn + getReg m.regs rm)
        flags := addNZCV (getReg m.regs rn) (getReg m.regs rm)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (addsRegX rd rn rm)) =
      some (.addsReg rd rn rm, []) := by
    simpa using decodeBytes_addsReg rd rn rm []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_subsReg (rd rn rm : Reg) (m : Machine) :
    stepWord (subsRegX rd rn rm) m =
      some { m with
        regs := setReg m.regs rd (getReg m.regs rn - getReg m.regs rm)
        flags := subNZCV (getReg m.regs rn) (getReg m.regs rm)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (subsRegX rd rn rm)) =
      some (.subsReg rd rn rm, []) := by
    simpa using decodeBytes_subsReg rd rn rm []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_mul (rd rn rm : Reg) (m : Machine) :
    stepWord (mulX rd rn rm) m =
      some { m with
        regs := setReg m.regs rd (getReg m.regs rn * getReg m.regs rm)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (mulX rd rn rm)) =
      some (.mul rd rn rm, []) := by
    simpa using decodeBytes_mul rd rn rm []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_msub (rd rn rm ra : Reg) (m : Machine) :
    stepWord (msubX rd rn rm ra) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs ra - getReg m.regs rn * getReg m.regs rm)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (msubX rd rn rm ra)) =
      some (.msub rd rn rm ra, []) := by
    simpa using decodeBytes_msub rd rn rm ra []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_smulh (rd rn rm : Reg) (m : Machine) :
    stepWord (smulhX rd rn rm) m =
      some { m with
        regs := setReg m.regs rd (smulhVal (getReg m.regs rn) (getReg m.regs rm))
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (smulhX rd rn rm)) =
      some (.smulh rd rn rm, []) := by
    simpa using decodeBytes_smulh rd rn rm []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_udiv (rd rn rm : Reg) (m : Machine) :
    stepWord (udivX rd rn rm) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.ofNat 64
            ((getReg m.regs rn).toNat / (getReg m.regs rm).toNat))
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (udivX rd rn rm)) =
      some (.udiv rd rn rm, []) := by
    simpa using decodeBytes_udiv rd rn rm []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_sdiv (rd rn rm : Reg) (m : Machine) :
    stepWord (sdivX rd rn rm) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.ofInt 64
            (intTruncDiv (getReg m.regs rn).toInt (getReg m.regs rm).toInt))
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (sdivX rd rn rm)) =
      some (.sdiv rd rn rm, []) := by
    simpa using decodeBytes_sdiv rd rn rm []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_csel (rd rn rm : Reg) (cond : Cond) (m : Machine) :
    stepWord (cselX rd rn rm cond) m =
      some { m with
        regs := setReg m.regs rd
          (if evalCond cond m.flags then getReg m.regs rn else getReg m.regs rm)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (cselX rd rn rm cond)) =
      some (.csel rd rn rm cond, []) := by
    simpa using decodeBytes_csel rd rn rm cond []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_csinc (rd rn rm : Reg) (cond : Cond) (m : Machine) :
    stepWord (csincX rd rn rm cond) m =
      some { m with
        regs := setReg m.regs rd
          (if evalCond cond m.flags then getReg m.regs rn
           else getReg m.regs rm + 1#64)
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (csincX rd rn rm cond)) =
      some (.csinc rd rn rm cond, []) := by
    simpa using decodeBytes_csinc rd rn rm cond []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_asr63 (rd rn : Reg) (m : Machine) :
    stepWord (asr63X rd rn) m =
      some { m with
        regs := setReg m.regs rd (signExtend63 (getReg m.regs rn))
        pc := m.pc + 4 } := by
  have hdec : decodeBytes (wordBytes (asr63X rd rn)) =
      some (.asr63 rd rn, []) := by
    simpa using decodeBytes_asr63 rd rn []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem stepWord_udf (m : Machine) : stepWord udf m = none := by
  have hdec : decodeBytes (wordBytes udf) = some (.udf, []) := by
    simpa using decodeBytes_udf []
  simp [stepWord, stepBytes, hdec, stepInstr]

theorem evalCond_invert (c : Cond) (f : NZCV) :
    evalCond (invertCond c) f = !evalCond c f := by
  cases f with
  | mk fn fz fc fv =>
    cases c <;> cases fn <;> cases fz <;> cases fc <;> cases fv <;> rfl

/-! ## Per-instruction semantic theorems -/

theorem movz_semantics (rd : Reg) (imm16 hw : Nat) (m : Machine)
    (hrd : rd.num < 31) :
    ∃ m', stepWord (movzX rd imm16 hw) m = some m' ∧
      getReg m'.regs rd = movzVal (imm16 % 65536) (hw % 4) ∧
      m'.pc = m.pc + 4 ∧
      m'.flags = m.flags ∧ m'.mem = m.mem ∧ m'.sp = m.sp ∧
      ∀ r : Reg, r ≠ rd → getReg m'.regs r = getReg m.regs r := by
  let m' : Machine :=
    { m with
      regs := setReg m.regs rd (movzVal (imm16 % 65536) (hw % 4))
      pc := m.pc + 4 }
  refine ⟨m', ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · exact stepWord_movz rd imm16 hw m
  · exact getReg_setReg_same m.regs rd _ hrd
  · rfl
  · rfl
  · rfl
  · rfl
  · intro r hr
    exact getReg_setReg_ne m.regs rd r _ hr

theorem movk_semantics (rd : Reg) (imm16 hw : Nat) (m : Machine)
    (hrd : rd.num < 31) :
    ∃ m', stepWord (movkX rd imm16 hw) m = some m' ∧
      getReg m'.regs rd =
        movkVal (getReg m.regs rd) (imm16 % 65536) (hw % 4) ∧
      m'.pc = m.pc + 4 ∧
      m'.flags = m.flags ∧ m'.mem = m.mem ∧ m'.sp = m.sp ∧
      ∀ r : Reg, r ≠ rd → getReg m'.regs r = getReg m.regs r := by
  let m' : Machine :=
    { m with
      regs := setReg m.regs rd
        (movkVal (getReg m.regs rd) (imm16 % 65536) (hw % 4))
      pc := m.pc + 4 }
  refine ⟨m', ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · exact stepWord_movk rd imm16 hw m
  · exact getReg_setReg_same m.regs rd _ hrd
  · rfl
  · rfl
  · rfl
  · rfl
  · intro r hr
    exact getReg_setReg_ne m.regs rd r _ hr

theorem mov_semantics (rd rm : Reg) (m : Machine) (hrd : rd.num < 31) :
    ∃ m', stepWord (movX rd rm) m = some m' ∧
      getReg m'.regs rd = getReg m.regs rm ∧
      m'.pc = m.pc + 4 ∧
      m'.flags = m.flags ∧ m'.mem = m.mem ∧ m'.sp = m.sp ∧
      ∀ r : Reg, r ≠ rd → getReg m'.regs r = getReg m.regs r := by
  let m' : Machine :=
    { m with
      regs := setReg m.regs rd (getReg m.regs rm)
      pc := m.pc + 4 }
  refine ⟨m', ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · exact stepWord_mov rd rm m
  · exact getReg_setReg_same m.regs rd _ hrd
  · rfl
  · rfl
  · rfl
  · rfl
  · intro r hr
    exact getReg_setReg_ne m.regs rd r _ hr

theorem mov_xzr_discarded (rm : Reg) (m : Machine) :
    ∃ m', stepWord (movX xzr rm) m = some m' ∧
      m'.regs = m.regs ∧ m'.pc = m.pc + 4 ∧
      getReg m'.regs xzr = 0#64 := by
  refine ⟨_, stepWord_mov xzr rm m, ?_, rfl, getReg_xzr _⟩
  show setReg m.regs xzr (getReg m.regs rm) = m.regs
  exact setReg_xzr m.regs _

theorem addImm_semantics (rd rn : Reg) (imm12 : Nat) (m : Machine) :
    ∃ m',
      stepWord (addImmX rd rn imm12) m = some m' ∧
      getReg m'.regs rd =
        (if rd.num < 31 then
          readSP m.regs m.sp rn + BitVec.ofNat 64 (imm12 % 4096)
        else 0#64) ∧
      (rd.num = 31 →
        m'.sp = readSP m.regs m.sp rn + BitVec.ofNat 64 (imm12 % 4096)) ∧
      m'.pc = m.pc + 4 ∧
      m'.flags = m.flags ∧ m'.mem = m.mem ∧
      (∀ r : Reg, r ≠ rd → getReg m'.regs r = getReg m.regs r) := by
  let val := readSP m.regs m.sp rn + BitVec.ofNat 64 (imm12 % 4096)
  let w := writeSP m.regs m.sp rd val
  let m' : Machine := { m with regs := w.1, sp := w.2, pc := m.pc + 4 }
  refine ⟨m', stepWord_addImm rd rn imm12 m, ?_, ?_, rfl, rfl, rfl, ?_⟩
  · by_cases hr : rd.num < 31
    · have hw : w.1 = setReg m.regs rd val ∧ w.2 = m.sp :=
        writeSP_of_lt m.regs m.sp rd val hr
      have hget : getReg m'.regs rd = val := by
        show getReg w.1 rd = val
        rw [hw.1]
        exact getReg_setReg_same m.regs rd val hr
      simp [hr, hget]
    · have hreg : getReg m'.regs rd = 0#64 := by
        have hnum : rd.num = 31 := by have := rd.h; omega
        have hx : rd = xzr := reg_num_eq_of_num_eq hnum
        rw [hx]
        exact getReg_xzr m'.regs
      simp [hr, hreg]
  · intro h31
    have hx : rd = xzr := reg_num_eq_of_num_eq h31
    show w.2 = val
    rw [show w = writeSP m.regs m.sp rd val from rfl, hx]
    exact writeSP_xzr_snd m.regs m.sp val
  · intro r hr
    by_cases hlt : rd.num < 31
    · have hw := writeSP_of_lt m.regs m.sp rd val hlt
      show getReg w.1 r = getReg m.regs r
      rw [hw.1]
      exact getReg_setReg_ne m.regs rd r val hr
    · have hnum : rd.num = 31 := by have := rd.h; omega
      have hx : rd = xzr := reg_num_eq_of_num_eq hnum
      show getReg w.1 r = getReg m.regs r
      rw [show w = writeSP m.regs m.sp rd val from rfl, hx, writeSP_xzr]

theorem subImm_semantics (rd rn : Reg) (imm12 : Nat) (m : Machine) :
    ∃ m',
      stepWord (subImmX rd rn imm12) m = some m' ∧
      getReg m'.regs rd =
        (if rd.num < 31 then
          readSP m.regs m.sp rn - BitVec.ofNat 64 (imm12 % 4096)
        else 0#64) ∧
      (rd.num = 31 →
        m'.sp = readSP m.regs m.sp rn - BitVec.ofNat 64 (imm12 % 4096)) ∧
      m'.pc = m.pc + 4 ∧
      m'.flags = m.flags ∧ m'.mem = m.mem ∧
      (∀ r : Reg, r ≠ rd → getReg m'.regs r = getReg m.regs r) := by
  let val := readSP m.regs m.sp rn - BitVec.ofNat 64 (imm12 % 4096)
  let w := writeSP m.regs m.sp rd val
  let m' : Machine := { m with regs := w.1, sp := w.2, pc := m.pc + 4 }
  refine ⟨m', stepWord_subImm rd rn imm12 m, ?_, ?_, rfl, rfl, rfl, ?_⟩
  · by_cases hr : rd.num < 31
    · have hw : w.1 = setReg m.regs rd val ∧ w.2 = m.sp :=
        writeSP_of_lt m.regs m.sp rd val hr
      have hget : getReg m'.regs rd = val := by
        show getReg w.1 rd = val
        rw [hw.1]
        exact getReg_setReg_same m.regs rd val hr
      simp [hr, hget]
    · have hreg : getReg m'.regs rd = 0#64 := by
        have hnum : rd.num = 31 := by have := rd.h; omega
        have hx : rd = xzr := reg_num_eq_of_num_eq hnum
        rw [hx]
        exact getReg_xzr m'.regs
      simp [hr, hreg]
  · intro h31
    have hx : rd = xzr := reg_num_eq_of_num_eq h31
    show w.2 = val
    rw [show w = writeSP m.regs m.sp rd val from rfl, hx]
    exact writeSP_xzr_snd m.regs m.sp val
  · intro r hr
    by_cases hlt : rd.num < 31
    · have hw := writeSP_of_lt m.regs m.sp rd val hlt
      show getReg w.1 r = getReg m.regs r
      rw [hw.1]
      exact getReg_setReg_ne m.regs rd r val hr
    · have hnum : rd.num = 31 := by have := rd.h; omega
      have hx : rd = xzr := reg_num_eq_of_num_eq hnum
      show getReg w.1 r = getReg m.regs r
      rw [show w = writeSP m.regs m.sp rd val from rfl, hx, writeSP_xzr]

theorem addReg_semantics (rd rn rm : Reg) (m : Machine)
    (hrd : rd.num < 31) :
    ∃ m', stepWord (addRegX rd rn rm) m = some m' ∧
      getReg m'.regs rd = getReg m.regs rn + getReg m.regs rm ∧
      m'.pc = m.pc + 4 ∧ m'.flags = m.flags ∧ m'.mem = m.mem ∧
      ∀ r : Reg, r ≠ rd → getReg m'.regs r = getReg m.regs r := by
  let m' : Machine :=
    { m with
      regs := setReg m.regs rd (getReg m.regs rn + getReg m.regs rm)
      pc := m.pc + 4 }
  refine ⟨m', stepWord_addReg rd rn rm m, ?_, rfl, rfl, rfl, ?_⟩
  · exact getReg_setReg_same m.regs rd _ hrd
  · intro r hr
    exact getReg_setReg_ne m.regs rd r _ hr

theorem subReg_semantics (rd rn rm : Reg) (m : Machine)
    (hrd : rd.num < 31) :
    ∃ m', stepWord (subRegX rd rn rm) m = some m' ∧
      getReg m'.regs rd = getReg m.regs rn - getReg m.regs rm ∧
      m'.pc = m.pc + 4 ∧ m'.flags = m.flags ∧ m'.mem = m.mem ∧
      ∀ r : Reg, r ≠ rd → getReg m'.regs r = getReg m.regs r := by
  let m' : Machine :=
    { m with
      regs := setReg m.regs rd (getReg m.regs rn - getReg m.regs rm)
      pc := m.pc + 4 }
  refine ⟨m', stepWord_subReg rd rn rm m, ?_, rfl, rfl, rfl, ?_⟩
  · exact getReg_setReg_same m.regs rd _ hrd
  · intro r hr
    exact getReg_setReg_ne m.regs rd r _ hr

theorem andReg_semantics (rd rn rm : Reg) (m : Machine)
    (hrd : rd.num < 31) :
    ∃ m', stepWord (andRegX rd rn rm) m = some m' ∧
      getReg m'.regs rd = (getReg m.regs rn &&& getReg m.regs rm) ∧
      m'.pc = m.pc + 4 ∧ m'.flags = m.flags ∧ m'.mem = m.mem ∧
      ∀ r : Reg, r ≠ rd → getReg m'.regs r = getReg m.regs r := by
  let m' : Machine :=
    { m with
      regs := setReg m.regs rd (getReg m.regs rn &&& getReg m.regs rm)
      pc := m.pc + 4 }
  refine ⟨m', stepWord_andReg rd rn rm m, ?_, rfl, rfl, rfl, ?_⟩
  · exact getReg_setReg_same m.regs rd _ hrd
  · intro r hr
    exact getReg_setReg_ne m.regs rd r _ hr

theorem orrReg_semantics (rd rn rm : Reg) (m : Machine)
    (hrd : rd.num < 31) (hrn : rn.num ≠ 31) :
    ∃ m', stepWord (orrRegX rd rn rm) m = some m' ∧
      getReg m'.regs rd = (getReg m.regs rn ||| getReg m.regs rm) ∧
      m'.pc = m.pc + 4 ∧ m'.flags = m.flags ∧ m'.mem = m.mem ∧
      ∀ r : Reg, r ≠ rd → getReg m'.regs r = getReg m.regs r := by
  let m' : Machine :=
    { m with
      regs := setReg m.regs rd (getReg m.regs rn ||| getReg m.regs rm)
      pc := m.pc + 4 }
  refine ⟨m', stepWord_orrReg rd rn rm m hrn, ?_, rfl, rfl, rfl, ?_⟩
  · exact getReg_setReg_same m.regs rd _ hrd
  · intro r hr
    exact getReg_setReg_ne m.regs rd r _ hr

theorem eorReg_semantics (rd rn rm : Reg) (m : Machine)
    (hrd : rd.num < 31) :
    ∃ m', stepWord (eorRegX rd rn rm) m = some m' ∧
      getReg m'.regs rd = (getReg m.regs rn ^^^ getReg m.regs rm) ∧
      m'.pc = m.pc + 4 ∧ m'.flags = m.flags ∧ m'.mem = m.mem ∧
      ∀ r : Reg, r ≠ rd → getReg m'.regs r = getReg m.regs r := by
  let m' : Machine :=
    { m with
      regs := setReg m.regs rd (getReg m.regs rn ^^^ getReg m.regs rm)
      pc := m.pc + 4 }
  refine ⟨m', stepWord_eorReg rd rn rm m, ?_, rfl, rfl, rfl, ?_⟩
  · exact getReg_setReg_same m.regs rd _ hrd
  · intro r hr
    exact getReg_setReg_ne m.regs rd r _ hr

/-! ## Load/store address and memory theorems -/

theorem ldr_semantics (rt rn : Reg) (off : Nat) (m : Machine)
    (hrt : rt.num < 31) :
    ∃ m',
      stepWord (ldrXImm rt rn off) m = some m' ∧
      getReg m'.regs rt =
        read64 m.mem
          ((readSP m.regs m.sp rn +
            BitVec.ofNat 64 (((off / 8) % 4096) * 8)).toNat) ∧
      m'.pc = m.pc + 4 ∧
      m'.flags = m.flags ∧ m'.mem = m.mem ∧ m'.sp = m.sp ∧
      ∀ r : Reg, r ≠ rt → getReg m'.regs r = getReg m.regs r := by
  let addr := (readSP m.regs m.sp rn +
    BitVec.ofNat 64 (((off / 8) % 4096) * 8)).toNat
  let m' : Machine :=
    { m with regs := setReg m.regs rt (read64 m.mem addr), pc := m.pc + 4 }
  refine ⟨m', stepWord_ldr rt rn off m, ?_, rfl, rfl, rfl, rfl, ?_⟩
  · exact getReg_setReg_same m.regs rt (read64 m.mem addr) hrt
  · intro r hr
    exact getReg_setReg_ne m.regs rt r (read64 m.mem addr) hr

theorem str_semantics (rt rn : Reg) (off : Nat) (m : Machine) :
    ∃ m',
      stepWord (strXImm rt rn off) m = some m' ∧
      read64 m'.mem
          ((readSP m.regs m.sp rn +
            BitVec.ofNat 64 (((off / 8) % 4096) * 8)).toNat) =
        getReg m.regs rt ∧
      m'.pc = m.pc + 4 ∧
      m'.flags = m.flags ∧ m'.regs = m.regs ∧ m'.sp = m.sp ∧
      m'.syscalls = m.syscalls := by
  let addr := (readSP m.regs m.sp rn +
    BitVec.ofNat 64 (((off / 8) % 4096) * 8)).toNat
  let m' : Machine :=
    { m with mem := write64 m.mem addr (getReg m.regs rt), pc := m.pc + 4 }
  refine ⟨m', stepWord_str rt rn off m, ?_, rfl, rfl, rfl, rfl, rfl⟩
  · exact read64_write64 m.mem addr (getReg m.regs rt)

/-! ## Branch, call/link, return, and syscall theorems -/

theorem b_semantics (disp : Int) (m : Machine) :
    ∃ m', stepWord (bRel disp) m = some m' ∧
      m'.pc = branchTarget m.pc 26 (bRel disp % 67108864) ∧
      m'.regs = m.regs ∧ m'.sp = m.sp ∧
      m'.flags = m.flags ∧ m'.mem = m.mem ∧ m'.syscalls = m.syscalls := by
  exact ⟨_, stepWord_b disp m, rfl, rfl, rfl, rfl, rfl, rfl⟩

theorem bl_semantics (disp : Int) (m : Machine) :
    ∃ m', stepWord (blRel disp) m = some m' ∧
      m'.pc = branchTarget m.pc 26 (blRel disp % 67108864) ∧
      getReg m'.regs x30 = BitVec.ofNat 64 (m.pc + 4) ∧
      m'.regs = setReg m.regs x30 (BitVec.ofNat 64 (m.pc + 4)) ∧
      m'.sp = m.sp ∧ m'.flags = m.flags ∧ m'.mem = m.mem ∧
      ∀ r : Reg, r ≠ x30 → getReg m'.regs r = getReg m.regs r := by
  let m' : Machine :=
    { m with
      regs := setReg m.regs x30 (BitVec.ofNat 64 (m.pc + 4))
      pc := branchTarget m.pc 26 (blRel disp % 67108864) }
  refine ⟨m', stepWord_bl disp m, rfl, ?_, rfl, rfl, rfl, rfl, ?_⟩
  · exact getReg_setReg_same m.regs x30 _ (by decide : x30.num < 31)
  · intro r hr
    exact getReg_setReg_ne m.regs x30 r _ hr

theorem bCond_semantics (c : Cond) (disp : Int) (m : Machine) :
    ∃ m', stepWord (bCondRel c disp) m = some m' ∧
      m'.pc = (if evalCond c m.flags then
        branchTarget m.pc 19 ((bCondRel c disp / 32) % 524288)
      else m.pc + 4) ∧
      m'.regs = m.regs ∧ m'.sp = m.sp ∧
      m'.flags = m.flags ∧ m'.mem = m.mem ∧ m'.syscalls = m.syscalls := by
  exact ⟨_, stepWord_bCond c disp m, rfl, rfl, rfl, rfl, rfl, rfl⟩

theorem bCond_taken_semantics (c : Cond) (disp : Int) (m : Machine)
    (h : evalCond c m.flags = true) :
    ∃ m', stepWord (bCondRel c disp) m = some m' ∧
      m'.pc = branchTarget m.pc 19 ((bCondRel c disp / 32) % 524288) := by
  rcases bCond_semantics c disp m with ⟨m', hstep, hpc, _⟩
  refine ⟨m', hstep, ?_⟩
  simpa [h] using hpc

theorem bCond_not_taken_semantics (c : Cond) (disp : Int) (m : Machine)
    (h : evalCond c m.flags = false) :
    ∃ m', stepWord (bCondRel c disp) m = some m' ∧
      m'.pc = m.pc + 4 := by
  rcases bCond_semantics c disp m with ⟨m', hstep, hpc, _⟩
  refine ⟨m', hstep, ?_⟩
  simpa [h] using hpc

theorem ret_semantics (m : Machine) :
    ∃ m', stepWord ret m = some m' ∧
      m'.pc = (getReg m.regs x30).toNat ∧
      m'.regs = m.regs ∧ m'.sp = m.sp ∧
      m'.flags = m.flags ∧ m'.mem = m.mem ∧ m'.syscalls = m.syscalls := by
  exact ⟨_, stepWord_ret m, rfl, rfl, rfl, rfl, rfl, rfl⟩

theorem svc_semantics (imm16 : Nat) (m : Machine) :
    ∃ m', stepWord (svc imm16) m = some m' ∧
      m'.syscalls = (imm16 % 65536, getReg m.regs x8) :: m.syscalls ∧
      m'.pc = m.pc + 4 ∧
      m'.regs = m.regs ∧ m'.sp = m.sp ∧
      m'.flags = m.flags ∧ m'.mem = m.mem := by
  exact ⟨_, stepWord_svc imm16 m, rfl, rfl, rfl, rfl, rfl, rfl⟩

/-! ## Composition and round-trip invariants -/

/-- `movz` followed by `movk` in the same lane yields the second immediate in
    that lane, zero elsewhere, and advances PC by two 4-byte instructions. -/
theorem movz_movk_composition (rd : Reg) (imm16a imm16b hw : Nat) (m : Machine)
    (hrd : rd.num < 31) :
    ∃ m1 m2,
      stepWord (movzX rd imm16a hw) m = some m1 ∧
      stepWord (movkX rd imm16b hw) m1 = some m2 ∧
      getReg m2.regs rd = movzVal (imm16b % 65536) (hw % 4) ∧
      m2.pc = m.pc + 8 ∧
      m2.flags = m.flags ∧ m2.mem = m.mem ∧ m2.sp = m.sp := by
  let va := movzVal (imm16a % 65536) (hw % 4)
  let m1 : Machine :=
    { m with regs := setReg m.regs rd va, pc := m.pc + 4 }
  let vb := movkVal (getReg m1.regs rd) (imm16b % 65536) (hw % 4)
  let m2 : Machine :=
    { m1 with regs := setReg m1.regs rd vb, pc := m1.pc + 4 }
  have hstep1 : stepWord (movzX rd imm16a hw) m = some m1 :=
    stepWord_movz rd imm16a hw m
  have hget1 : getReg m1.regs rd = va :=
    getReg_setReg_same m.regs rd va hrd
  have hstep2 : stepWord (movkX rd imm16b hw) m1 = some m2 :=
    stepWord_movk rd imm16b hw m1
  have hvb : vb = movzVal (imm16b % 65536) (hw % 4) := by
    show movkVal (getReg m1.regs rd) (imm16b % 65536) (hw % 4) = _
    rw [hget1]
    exact movkVal_movzVal_same_lane (imm16a % 65536) (imm16b % 65536) (hw % 4)
  refine ⟨m1, m2, hstep1, hstep2, ?_, ?_, rfl, rfl, rfl⟩
  · show getReg (setReg m1.regs rd vb) rd = _
    rw [getReg_setReg_same m1.regs rd vb hrd, hvb]
  · show m1.pc + 4 = m.pc + 8
    simp [m1]

/-- A `str` followed by an `ldr` at the same base/offset reads back the stored
    value and advances PC by 8. -/
theorem str_ldr_roundtrip (base src dst : Reg) (off : Nat) (m : Machine)
    (hdst : dst.num < 31) :
    ∃ m1 m2,
      stepWord (strXImm src base off) m = some m1 ∧
      stepWord (ldrXImm dst base off) m1 = some m2 ∧
      getReg m2.regs dst = getReg m.regs src ∧
      m2.pc = m.pc + 8 ∧
      m2.flags = m.flags ∧ m2.sp = m.sp := by
  let addr := (readSP m.regs m.sp base +
    BitVec.ofNat 64 (((off / 8) % 4096) * 8)).toNat
  let m1 : Machine :=
    { m with mem := write64 m.mem addr (getReg m.regs src), pc := m.pc + 4 }
  let m2 : Machine :=
    { m1 with regs := setReg m1.regs dst (read64 m1.mem addr),
              pc := m1.pc + 4 }
  have hstep1 : stepWord (strXImm src base off) m = some m1 :=
    stepWord_str src base off m
  have hstep2 : stepWord (ldrXImm dst base off) m1 = some m2 := by
    simpa [m2, m1, addr] using stepWord_ldr dst base off m1
  have hread : read64 m1.mem addr = getReg m.regs src := by
    show read64 (write64 m.mem addr (getReg m.regs src)) addr = _
    exact read64_write64 m.mem addr (getReg m.regs src)
  refine ⟨m1, m2, hstep1, hstep2, ?_, ?_, rfl, rfl⟩
  · show getReg (setReg m1.regs dst (read64 m1.mem addr)) dst = _
    rw [getReg_setReg_same m1.regs dst _ hdst, hread]
  · show m1.pc + 4 = m.pc + 8
    simp [m1]

/-- Decoder-to-step advance invariant: every successfully decoded 4-byte
    instruction leaves the remainder after exactly four consumed bytes and
    steps according to the decoded instruction. -/
theorem stepBytes_decode_advance {bs rest : Bytes} {instr : Instr}
    (m : Machine) (h : decodeBytes bs = some (instr, rest)) :
    bs.length = rest.length + 4 ∧ stepBytes bs m = stepInstr m instr :=
  ⟨decodeBytes_advance h, stepBytes_eq_stepInstr h⟩

-- Concrete lane sanity checks for the little-endian MOVZ/MOVK value model.
#guard (movzVal 0x1234 0).toNat == 0x1234
#guard (movzVal 0x1234 1).toNat == 0x12340000
#guard (movkVal (movzVal 0x5678 1) 0x1234 0).toNat == 0x56781234
#guard (movkVal (movzVal 0x5678 1) 0xabcd 1).toNat == 0xabcd0000
#guard evalCond .eq noFlags == false
#guard evalCond .ne noFlags == true
#guard branchTarget 0 26 0 == 4
#guard signedOffset 26 67108863 == 18446744073709551612
#guard evalCond .eq { n := false, z := true, c := true, v := false } == true
#guard evalCond .cc { n := false, z := true, c := false, v := false } == true
#guard signExtend63 (BitVec.ofNat 64 18446744073709551615) == BitVec.ofNat 64 18446744073709551615
#guard signExtend63 (1#64) == 0#64
#guard smulhVal (BitVec.ofInt 64 (-1)) (BitVec.ofInt 64 (-1)) == 0#64
#guard smulhVal (BitVec.ofInt 64 (-2)) (BitVec.ofInt 64 3) == BitVec.ofNat 64 18446744073709551615

end Lore.A64Semantics
