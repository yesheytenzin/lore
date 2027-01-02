import RiscvDecode

/-!
# Small-step RISC-V machine semantics for the decoded instruction subset

This module pairs the word decoder in `RiscvDecode.lean` with an executable
small-step machine model for the RV64I subset emitted by `RiscvEncode.lean`.
The abstraction boundary is explicit:

* Thirty-two 64-bit integer registers (`Fin 32 → BitVec 64`).  Register `x0`
  is hardwired to zero: `getReg` always returns zero for `x0`, and `setReg`
  ignores writes to `x0`.
* A program counter `pc : Nat` counted in bytes.  Sequential instructions
  advance by 4 bytes; control-flow targets wrap modulo `2^64` and use
  sign-extended 12/13/21-bit immediates.  (The model assumes the program
  counter itself does not overflow the address space on sequential `pc + 4`;
  branch/jump targets always wrap modulo `2^64`.)
* Byte-addressed little-endian memory `Nat → BitVec 8`, with explicit 32-bit
  and 64-bit little-endian reads/writes.  Unaligned accesses are modelled as
  bytewise little-endian accesses (hardware misalignment traps are outside the
  model), and addresses are not checked against a mapped region.
* `ecall` is an abstract syscall event: it records the `a7` (`x17`) value in
  the `syscalls` log and advances `pc` by 4, without modelling privilege mode
  or kernel effects.  `ebreak` records a `Trap.breakpoint` event in the `traps`
  log and advances `pc` by 4; trap delivery/handlers are not modelled.
* Addressing and arithmetic use 64-bit wrapping (`BitVec` / modulo `2^64`).
  Loads/stores use the decoded 12-bit immediate field as a byte offset, as
  specified by RV64I; note that the `RiscvEncode.ld`/`lw`/`sd`/`sw` helpers
  divide their `off` argument by the access width before encoding that field.

All proofs are constructive and complete.
-/

namespace Lore.RiscvSemantics

open Lore.RiscvEncode
open Lore.RiscvDecode

abbrev U64 := BitVec 64
abbrev U32 := BitVec 32
abbrev U8 := BitVec 8
abbrev Mem := Nat → U8

/-- ABI syscall-number register `a7` (`x17`). -/
def a7 : Reg := ⟨17, by decide⟩

/-! ## Register file with hardwired `x0` -/

def getReg (rf : Fin 32 → U64) (r : Reg) : U64 :=
  if r.num == 0 then 0#64 else rf ⟨r.num, r.h⟩

def setReg (rf : Fin 32 → U64) (r : Reg) (v : U64) : Fin 32 → U64 :=
  if r.num == 0 then rf
  else fun i => if i = ⟨r.num, r.h⟩ then v else rf i

theorem getReg_x0 (rf : Fin 32 → U64) : getReg rf x0 = 0#64 := by
  simp [getReg, x0]

theorem getReg_zero_of_num_zero (rf : Fin 32 → U64) {r : Reg} (h : r.num = 0) :
    getReg rf r = 0#64 := by
  simp [getReg, h]

theorem setReg_x0 (rf : Fin 32 → U64) (v : U64) : setReg rf x0 v = rf := by
  funext i
  simp [setReg, x0]

theorem setReg_zero_of_num_zero (rf : Fin 32 → U64) {r : Reg} (v : U64)
    (h : r.num = 0) : setReg rf r v = rf := by
  simp [setReg, h]

theorem getReg_setReg_same (rf : Fin 32 → U64) {r : Reg} (v : U64)
    (h : r.num ≠ 0) : getReg (setReg rf r v) r = v := by
  simp [getReg, setReg, h]

theorem reg_fin_ne {a b : Reg} (h : a ≠ b) :
    (⟨a.num, a.h⟩ : Fin 32) ≠ ⟨b.num, b.h⟩ := by
  intro he
  apply h
  cases a with
  | mk an ah =>
    cases b with
    | mk bn bh =>
      have hv : an = bn := by
        have hval := congrArg Fin.val he
        simpa using hval
      subst hv
      rfl

theorem getReg_setReg_other (rf : Fin 32 → U64) {r r' : Reg} (v : U64)
    (h : r' ≠ r) : getReg (setReg rf r v) r' = getReg rf r' := by
  by_cases hr : r.num = 0
  · simp [setReg, hr]
  · by_cases hr' : r'.num = 0
    · simp [getReg, hr']
    · have hfin : (⟨r'.num, r'.h⟩ : Fin 32) ≠ ⟨r.num, r.h⟩ := reg_fin_ne h
      have hnr : ¬ r.num == 0 := by simpa using hr
      have hnr' : ¬ r'.num == 0 := by simpa using hr'
      simp [getReg, setReg, hr, hnr, hnr', hfin]

theorem getReg_setReg_x0 (rf : Fin 32 → U64) (r : Reg) (v : U64) :
    getReg (setReg rf r v) x0 = 0#64 := getReg_x0 _

/-- `x0` remains hardwired zero after any write. -/
theorem setReg_preserves_x0 (rf : Fin 32 → U64) (r : Reg) (v : U64) :
    getReg (setReg rf r v) x0 = 0#64 := getReg_setReg_x0 rf r v

/-! ## Little-endian memory -/

def byteOf (n : Nat) (i : Nat) : U8 := BitVec.ofNat 8 (n / 256 ^ i)

def write64 (mem : Mem) (addr : Nat) (v : U64) : Mem :=
  fun a =>
    if addr ≤ a ∧ a < addr + 8 then byteOf v.toNat (a - addr) else mem a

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

def write32 (mem : Mem) (addr : Nat) (v : U32) : Mem :=
  fun a =>
    if addr ≤ a ∧ a < addr + 4 then byteOf v.toNat (a - addr) else mem a

def read32 (mem : Mem) (addr : Nat) : U32 :=
  BitVec.ofNat 32 (
    (mem addr).toNat
    + 256 * (mem (addr + 1)).toNat
    + 65536 * (mem (addr + 2)).toNat
    + 16777216 * (mem (addr + 3)).toNat)

def low32 (v : U64) : U32 := BitVec.ofNat 32 v.toNat

abbrev U16 := BitVec 16

def low8 (v : U64) : U8 := BitVec.ofNat 8 v.toNat
def low16 (v : U64) : U16 := BitVec.ofNat 16 v.toNat

def write8 (mem : Mem) (addr : Nat) (v : U8) : Mem :=
  fun a => if a = addr then v else mem a

def read8 (mem : Mem) (addr : Nat) : U8 := mem addr

def write16 (mem : Mem) (addr : Nat) (v : U16) : Mem :=
  fun a =>
    if addr ≤ a ∧ a < addr + 2 then byteOf v.toNat (a - addr) else mem a

def read16 (mem : Mem) (addr : Nat) : U16 :=
  BitVec.ofNat 16 ((mem addr).toNat + 256 * (mem (addr + 1)).toNat)

theorem write64_at (mem : Mem) (addr : Nat) (v : U64) (i : Nat) (hi : i < 8) :
    write64 mem addr v (addr + i) = byteOf v.toNat i := by
  unfold write64
  have hcond : addr ≤ addr + i ∧ addr + i < addr + 8 := by omega
  have hsub : addr + i - addr = i := by omega
  simp [hcond, hsub]

theorem write32_at (mem : Mem) (addr : Nat) (v : U32) (i : Nat) (hi : i < 4) :
    write32 mem addr v (addr + i) = byteOf v.toNat i := by
  unfold write32
  have hcond : addr ≤ addr + i ∧ addr + i < addr + 4 := by omega
  have hsub : addr + i - addr = i := by omega
  simp [hcond, hsub]

theorem read64_write64 (mem : Mem) (addr : Nat) (v : U64) :
    read64 (write64 mem addr v) addr = v := by
  have h0 : write64 mem addr v addr = byteOf v.toNat 0 := by
    simpa using write64_at mem addr v 0 (by decide)
  have h1 : write64 mem addr v (addr + 1) = byteOf v.toNat 1 :=
    write64_at mem addr v 1 (by decide)
  have h2 : write64 mem addr v (addr + 2) = byteOf v.toNat 2 :=
    write64_at mem addr v 2 (by decide)
  have h3 : write64 mem addr v (addr + 3) = byteOf v.toNat 3 :=
    write64_at mem addr v 3 (by decide)
  have h4 : write64 mem addr v (addr + 4) = byteOf v.toNat 4 :=
    write64_at mem addr v 4 (by decide)
  have h5 : write64 mem addr v (addr + 5) = byteOf v.toNat 5 :=
    write64_at mem addr v 5 (by decide)
  have h6 : write64 mem addr v (addr + 6) = byteOf v.toNat 6 :=
    write64_at mem addr v 6 (by decide)
  have h7 : write64 mem addr v (addr + 7) = byteOf v.toNat 7 :=
    write64_at mem addr v 7 (by decide)
  apply BitVec.eq_of_toNat_eq
  simp only [read64, h0, h1, h2, h3, h4, h5, h6, h7,
    byteOf, BitVec.toNat_ofNat]
  have hv : v.toNat < 18446744073709551616 := v.isLt
  omega

theorem read32_write32 (mem : Mem) (addr : Nat) (v : U32) :
    read32 (write32 mem addr v) addr = v := by
  have h0 : write32 mem addr v addr = byteOf v.toNat 0 := by
    simpa using write32_at mem addr v 0 (by decide)
  have h1 : write32 mem addr v (addr + 1) = byteOf v.toNat 1 :=
    write32_at mem addr v 1 (by decide)
  have h2 : write32 mem addr v (addr + 2) = byteOf v.toNat 2 :=
    write32_at mem addr v 2 (by decide)
  have h3 : write32 mem addr v (addr + 3) = byteOf v.toNat 3 :=
    write32_at mem addr v 3 (by decide)
  apply BitVec.eq_of_toNat_eq
  simp only [read32, h0, h1, h2, h3, byteOf, BitVec.toNat_ofNat]
  have hv : v.toNat < 4294967296 := v.isLt
  omega

/-! ## Sign extension and effective addresses -/

/-- Sign-extend the low 12 bits to a 64-bit unsigned value. -/
def sext12 (imm : Nat) : Nat :=
  let u := imm % 4096
  if u < 2048 then u else u + (18446744073709551616 - 4096)

/-- Sign-extend the low 13-bit branch immediate to a 64-bit unsigned value. -/
def sext13 (imm : Nat) : Nat :=
  let u := imm % 8192
  if u < 4096 then u else u + (18446744073709551616 - 8192)

/-- Sign-extend the low 21-bit jump immediate to a 64-bit unsigned value. -/
def sext21 (imm : Nat) : Nat :=
  let u := imm % 2097152
  if u < 1048576 then u else u + (18446744073709551616 - 2097152)

/-- Sign-extend the low 32 bits to a 64-bit unsigned value. -/
def sext32 (v : Nat) : Nat :=
  let u := v % 4294967296
  if u < 2147483648 then u else u + (18446744073709551616 - 4294967296)

theorem sext12_lt (imm : Nat) : sext12 imm < 18446744073709551616 := by
  unfold sext12
  have hlt := Nat.mod_lt imm (by decide : 0 < 4096)
  by_cases h : imm % 4096 < 2048
  · simp [h]; omega
  · simp [h]; omega

theorem sext13_lt (imm : Nat) : sext13 imm < 18446744073709551616 := by
  unfold sext13
  have hlt := Nat.mod_lt imm (by decide : 0 < 8192)
  by_cases h : imm % 8192 < 4096
  · simp [h]; omega
  · simp [h]; omega

theorem sext21_lt (imm : Nat) : sext21 imm < 18446744073709551616 := by
  unfold sext21
  have hlt := Nat.mod_lt imm (by decide : 0 < 2097152)
  by_cases h : imm % 2097152 < 1048576
  · simp [h]; omega
  · simp [h]; omega

theorem sext32_lt (v : Nat) : sext32 v < 18446744073709551616 := by
  unfold sext32
  have hlt := Nat.mod_lt v (by decide : 0 < 4294967296)
  by_cases h : v % 4294967296 < 2147483648
  · simp [h]; omega
  · simp [h]; omega

theorem sext12_of_lt_2048 {imm : Nat} (h : imm < 2048) :
    sext12 imm = imm := by
  unfold sext12
  have hm : imm % 4096 = imm := Nat.mod_eq_of_lt (by omega)
  simp [hm, h]

theorem sext13_of_lt_4096 {imm : Nat} (h : imm < 4096) :
    sext13 imm = imm := by
  unfold sext13
  have hm : imm % 8192 = imm := Nat.mod_eq_of_lt (by omega)
  simp [hm, h]

theorem sext21_of_lt_1048576 {imm : Nat} (h : imm < 1048576) :
    sext21 imm = imm := by
  unfold sext21
  have hm : imm % 2097152 = imm := Nat.mod_eq_of_lt (by omega)
  simp [hm, h]

/-- Effective address `base + signExtend(imm12)`, wrapped to 64 bits. -/
def effAddr (base : U64) (imm : Nat) : Nat :=
  (base.toNat + sext12 imm) % 18446744073709551616

theorem effAddr_lt (base : U64) (imm : Nat) :
    effAddr base imm < 18446744073709551616 :=
  Nat.mod_lt _ (by decide)

/-- Branch target wrapping modulo `2^64`. -/
def branchTarget (pc imm13 : Nat) : Nat :=
  (pc + sext13 imm13) % 18446744073709551616

/-- `jal` target wrapping modulo `2^64`. -/
def jumpTarget (pc imm21 : Nat) : Nat :=
  (pc + sext21 imm21) % 18446744073709551616

def clearLowBit (n : Nat) : Nat := (n / 2) * 2

/-- `jalr` target: `(rs1 + signExtend(imm12)) & ~1`, wrapped to 64 bits. -/
def jalrTarget (base : U64) (imm : Nat) : Nat :=
  clearLowBit ((base.toNat + sext12 imm) % 18446744073709551616)

theorem clearLowBit_even (n : Nat) : clearLowBit n % 2 = 0 := by
  unfold clearLowBit
  omega

theorem jalrTarget_even (base : U64) (imm : Nat) :
    jalrTarget base imm % 2 = 0 :=
  clearLowBit_even _

theorem branchTarget_forward (pc imm : Nat) (himm : imm < 4096) :
    branchTarget pc imm = (pc + imm) % 18446744073709551616 := by
  unfold branchTarget
  rw [sext13_of_lt_4096 himm]

theorem branchTarget_backward (pc imm : Nat)
    (hlo : 4096 ≤ imm % 8192) :
    branchTarget pc imm =
      (pc + (imm % 8192) + (18446744073709551616 - 8192)) %
        18446744073709551616 := by
  unfold branchTarget sext13
  have hlt : imm % 8192 < 8192 := Nat.mod_lt _ (by decide)
  have hnlt : ¬ imm % 8192 < 4096 := by omega
  simp [hnlt]
  omega

theorem branchTarget_wrap_example :
    branchTarget 18446744073709551612 8 = 4 := by
  decide

theorem branchTarget_negative_example :
    branchTarget 100 8190 = 98 := by
  decide

theorem jumpTarget_forward (pc imm : Nat) (himm : imm < 1048576) :
    jumpTarget pc imm = (pc + imm) % 18446744073709551616 := by
  unfold jumpTarget
  rw [sext21_of_lt_1048576 himm]

theorem jumpTarget_backward (pc imm : Nat)
    (hlo : 1048576 ≤ imm % 2097152) :
    jumpTarget pc imm =
      (pc + (imm % 2097152) + (18446744073709551616 - 2097152)) %
        18446744073709551616 := by
  unfold jumpTarget sext21
  have hlt : imm % 2097152 < 2097152 := Nat.mod_lt _ (by decide)
  have hnlt : ¬ imm % 2097152 < 1048576 := by omega
  simp [hnlt]
  omega

theorem jumpTarget_wrap_example :
    jumpTarget 18446744073709551616 2097148 = 18446744073709551612 := by
  decide

/-- Decoded U-type immediate shifted into the upper 32 bits and sign extended. -/
def upperImm (imm20 : Nat) : Nat :=
  sext32 ((imm20 % 1048576) * 4096)

theorem upperImm_lt (imm20 : Nat) : upperImm imm20 < 18446744073709551616 :=
  sext32_lt _

theorem upperImm_small {imm20 : Nat} (h : imm20 < 524288) :
    upperImm imm20 = (imm20 % 1048576) * 4096 := by
  unfold upperImm sext32
  have hmod : (imm20 % 1048576) * 4096 < 2147483648 := by
    have hm := Nat.mod_lt imm20 (by decide : 0 < 1048576)
    omega
  have hmod2 : ((imm20 % 1048576) * 4096) % 4294967296 =
      (imm20 % 1048576) * 4096 := Nat.mod_eq_of_lt (by omega)
  simp [hmod, hmod2]

/-- Boolean result as a 64-bit `0`/`1` word. -/
def boolU64 (b : Bool) : U64 := BitVec.ofNat 64 (if b then 1 else 0)

/-- High 64 bits of the signed 128-bit product (RV64M `mulh`). -/
def smulhVal (a b : U64) : U64 :=
  BitVec.ofInt 64 ((a.toInt * b.toInt) / 18446744073709551616)

/-- High 64 bits of the unsigned 128-bit product (RV64M `mulhu`). -/
def mulhuVal (a b : U64) : U64 :=
  BitVec.ofNat 64 ((a.toNat * b.toNat) / 18446744073709551616)

/-- High 64 bits of the signed-by-unsigned product (RV64M `mulhsu`). -/
def mulhsuVal (a b : U64) : U64 :=
  BitVec.ofInt 64 ((a.toInt * Int.ofNat b.toNat) / 18446744073709551616)

/-- Integer division truncating toward zero (same convention as the IR
    interpreter and the RV64M `div`/`rem` instructions). -/
def intTruncDiv (a b : Int) : Int :=
  let q := a.natAbs / b.natAbs
  if (a < 0) == (b < 0) then Int.ofNat q else -Int.ofNat q

/-- Integer remainder associated with `intTruncDiv`. -/
def intTruncRem (a b : Int) : Int :=
  a - intTruncDiv a b * b

def int64MinBits : U64 := BitVec.ofNat 64 9223372036854775808
def int64NegOneBits : U64 := BitVec.ofNat 64 18446744073709551615

/-! ## Machine state and instruction semantics -/

inductive Trap where
  | breakpoint
  deriving DecidableEq, Repr

structure Machine where
  regs : Fin 32 → U64
  pc : Nat
  mem : Mem
  syscalls : List U64
  traps : List Trap

def initial (pc : Nat := 0) : Machine :=
  { regs := fun _ => 0#64
    pc := pc
    mem := fun _ => 0#8
    syscalls := []
    traps := [] }

/-- Execute one decoded instruction. -/
def stepInstr (m : Machine) : Instr → Option Machine
  | .add rd rs1 rs2 =>
    let v := getReg m.regs rs1 + getReg m.regs rs2
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .sub rd rs1 rs2 =>
    let v := getReg m.regs rs1 - getReg m.regs rs2
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .and_ rd rs1 rs2 =>
    let v := getReg m.regs rs1 &&& getReg m.regs rs2
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .or_ rd rs1 rs2 =>
    let v := getReg m.regs rs1 ||| getReg m.regs rs2
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .xor_ rd rs1 rs2 =>
    let v := getReg m.regs rs1 ^^^ getReg m.regs rs2
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .sll rd rs1 rs2 =>
    let v := BitVec.shiftLeft (getReg m.regs rs1)
      ((getReg m.regs rs2).toNat % 64)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .srl rd rs1 rs2 =>
    let v := BitVec.ushiftRight (getReg m.regs rs1)
      ((getReg m.regs rs2).toNat % 64)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .sra rd rs1 rs2 =>
    let v := BitVec.sshiftRight (getReg m.regs rs1)
      ((getReg m.regs rs2).toNat % 64)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .slt rd rs1 rs2 =>
    let v := boolU64 (BitVec.slt (getReg m.regs rs1) (getReg m.regs rs2))
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .sltu rd rs1 rs2 =>
    let v := boolU64 (BitVec.ult (getReg m.regs rs1) (getReg m.regs rs2))
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .mul rd rs1 rs2 =>
    let v := getReg m.regs rs1 * getReg m.regs rs2
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .mulh rd rs1 rs2 =>
    let v := smulhVal (getReg m.regs rs1) (getReg m.regs rs2)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .mulhsu rd rs1 rs2 =>
    let v := mulhsuVal (getReg m.regs rs1) (getReg m.regs rs2)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .mulhu rd rs1 rs2 =>
    let v := mulhuVal (getReg m.regs rs1) (getReg m.regs rs2)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .div rd rs1 rs2 =>
    let a := getReg m.regs rs1
    let b := getReg m.regs rs2
    let v :=
      if b.toNat == 0 then int64NegOneBits
      else if a == int64MinBits ∧ b == int64NegOneBits then int64MinBits
      else BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .divu rd rs1 rs2 =>
    let a := getReg m.regs rs1
    let b := getReg m.regs rs2
    let v :=
      if b.toNat == 0 then int64NegOneBits
      else BitVec.ofNat 64 (a.toNat / b.toNat)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .rem rd rs1 rs2 =>
    let a := getReg m.regs rs1
    let b := getReg m.regs rs2
    let v :=
      if b.toNat == 0 then a
      else if a == int64MinBits ∧ b == int64NegOneBits then 0#64
      else BitVec.ofInt 64 (intTruncRem a.toInt b.toInt)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .remu rd rs1 rs2 =>
    let a := getReg m.regs rs1
    let b := getReg m.regs rs2
    let v :=
      if b.toNat == 0 then a
      else BitVec.ofNat 64 (a.toNat % b.toNat)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .addi rd rs1 imm =>
    let v := getReg m.regs rs1 + BitVec.ofNat 64 (sext12 imm)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .xori rd rs1 imm =>
    let v := getReg m.regs rs1 ^^^ BitVec.ofNat 64 (sext12 imm)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .ori rd rs1 imm =>
    let v := getReg m.regs rs1 ||| BitVec.ofNat 64 (sext12 imm)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .andi rd rs1 imm =>
    let v := getReg m.regs rs1 &&& BitVec.ofNat 64 (sext12 imm)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .slli rd rs1 shamt =>
    let v := BitVec.shiftLeft (getReg m.regs rs1) (shamt % 64)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .srli rd rs1 shamt =>
    let v := BitVec.ushiftRight (getReg m.regs rs1) (shamt % 64)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .srai rd rs1 shamt =>
    let v := BitVec.sshiftRight (getReg m.regs rs1) (shamt % 64)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .ld rd rs1 off =>
    let addr := effAddr (getReg m.regs rs1) off
    let v := read64 m.mem addr
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .lw rd rs1 off =>
    let addr := effAddr (getReg m.regs rs1) off
    let v := BitVec.signExtend 64 (read32 m.mem addr)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .lwu rd rs1 off =>
    let addr := effAddr (getReg m.regs rs1) off
    let v := BitVec.zeroExtend 64 (read32 m.mem addr)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .lh rd rs1 off =>
    let addr := effAddr (getReg m.regs rs1) off
    let v := BitVec.signExtend 64 (read16 m.mem addr)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .lhu rd rs1 off =>
    let addr := effAddr (getReg m.regs rs1) off
    let v := BitVec.zeroExtend 64 (read16 m.mem addr)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .lb rd rs1 off =>
    let addr := effAddr (getReg m.regs rs1) off
    let v := BitVec.signExtend 64 (read8 m.mem addr)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .lbu rd rs1 off =>
    let addr := effAddr (getReg m.regs rs1) off
    let v := BitVec.zeroExtend 64 (read8 m.mem addr)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .jalr rd rs1 imm =>
    let ret := BitVec.ofNat 64 (m.pc + 4)
    let target := jalrTarget (getReg m.regs rs1) imm
    some { m with regs := setReg m.regs rd ret, pc := target }
  | .sd rs2 rs1 off =>
    let addr := effAddr (getReg m.regs rs1) off
    let mem := write64 m.mem addr (getReg m.regs rs2)
    some { m with mem := mem, pc := m.pc + 4 }
  | .sw rs2 rs1 off =>
    let addr := effAddr (getReg m.regs rs1) off
    let mem := write32 m.mem addr (low32 (getReg m.regs rs2))
    some { m with mem := mem, pc := m.pc + 4 }
  | .sh rs2 rs1 off =>
    let addr := effAddr (getReg m.regs rs1) off
    let mem := write16 m.mem addr (low16 (getReg m.regs rs2))
    some { m with mem := mem, pc := m.pc + 4 }
  | .sb rs2 rs1 off =>
    let addr := effAddr (getReg m.regs rs1) off
    let mem := write8 m.mem addr (low8 (getReg m.regs rs2))
    some { m with mem := mem, pc := m.pc + 4 }
  | .beq rs1 rs2 imm =>
    let taken := getReg m.regs rs1 == getReg m.regs rs2
    let pc' := if taken then branchTarget m.pc imm else m.pc + 4
    some { m with pc := pc' }
  | .bne rs1 rs2 imm =>
    let taken := getReg m.regs rs1 != getReg m.regs rs2
    let pc' := if taken then branchTarget m.pc imm else m.pc + 4
    some { m with pc := pc' }
  | .blt rs1 rs2 imm =>
    let taken := BitVec.slt (getReg m.regs rs1) (getReg m.regs rs2)
    let pc' := if taken then branchTarget m.pc imm else m.pc + 4
    some { m with pc := pc' }
  | .bge rs1 rs2 imm =>
    let taken := !BitVec.slt (getReg m.regs rs1) (getReg m.regs rs2)
    let pc' := if taken then branchTarget m.pc imm else m.pc + 4
    some { m with pc := pc' }
  | .bltu rs1 rs2 imm =>
    let taken := BitVec.ult (getReg m.regs rs1) (getReg m.regs rs2)
    let pc' := if taken then branchTarget m.pc imm else m.pc + 4
    some { m with pc := pc' }
  | .bgeu rs1 rs2 imm =>
    let taken := !BitVec.ult (getReg m.regs rs1) (getReg m.regs rs2)
    let pc' := if taken then branchTarget m.pc imm else m.pc + 4
    some { m with pc := pc' }
  | .lui rd imm20 =>
    let v := BitVec.ofNat 64 (upperImm imm20)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .auipc rd imm20 =>
    let v := BitVec.ofNat 64 ((m.pc + upperImm imm20) % 18446744073709551616)
    some { m with regs := setReg m.regs rd v, pc := m.pc + 4 }
  | .jal rd imm =>
    let ret := BitVec.ofNat 64 (m.pc + 4)
    let target := jumpTarget m.pc imm
    some { m with regs := setReg m.regs rd ret, pc := target }
  | .ecall =>
    some { m with
      syscalls := getReg m.regs a7 :: m.syscalls
      pc := m.pc + 4 }
  | .ebreak =>
    some { m with traps := .breakpoint :: m.traps, pc := m.pc + 4 }

/-- Execute the first decoded instruction word in a byte stream. -/
def stepBytes (bs : Bytes) (m : Machine) : Option Machine :=
  match decode bs with
  | some (instr, _rest) => stepInstr m instr
  | none => none

theorem stepBytes_eq_stepInstr_of_decode {bs : Bytes} {i : Instr} {rest : Bytes}
    (h : decode bs = some (i, rest)) (m : Machine) :
    stepBytes bs m = stepInstr m i := by
  simp [stepBytes, h]

/-! ## Per-instruction decode-to-semantics theorems -/

theorem stepBytes_add (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.add rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rs1 + getReg m.regs rs2)
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_add rd rs1 rs2 []) m

theorem stepBytes_sub (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.sub rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rs1 - getReg m.regs rs2)
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_sub rd rs1 rs2 []) m

theorem stepBytes_and_ (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.and_ rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rs1 &&& getReg m.regs rs2)
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_and_ rd rs1 rs2 []) m

theorem stepBytes_or_ (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.or_ rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rs1 ||| getReg m.regs rs2)
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_or_ rd rs1 rs2 []) m

theorem stepBytes_xor_ (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.xor_ rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rs1 ^^^ getReg m.regs rs2)
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_xor_ rd rs1 rs2 []) m

theorem stepBytes_sll (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.sll rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.shiftLeft (getReg m.regs rs1)
            ((getReg m.regs rs2).toNat % 64))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_sll rd rs1 rs2 []) m

theorem stepBytes_srl (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.srl rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.ushiftRight (getReg m.regs rs1)
            ((getReg m.regs rs2).toNat % 64))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_srl rd rs1 rs2 []) m

theorem stepBytes_sra (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.sra rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.sshiftRight (getReg m.regs rs1)
            ((getReg m.regs rs2).toNat % 64))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_sra rd rs1 rs2 []) m

theorem stepBytes_slt (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.slt rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (boolU64 (BitVec.slt (getReg m.regs rs1) (getReg m.regs rs2)))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_slt rd rs1 rs2 []) m

theorem stepBytes_sltu (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.sltu rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (boolU64 (BitVec.ult (getReg m.regs rs1) (getReg m.regs rs2)))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_sltu rd rs1 rs2 []) m

theorem stepBytes_mul (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.mul rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rs1 * getReg m.regs rs2)
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_mul rd rs1 rs2 []) m

theorem stepBytes_mulh (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.mulh rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (smulhVal (getReg m.regs rs1) (getReg m.regs rs2))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_mulh rd rs1 rs2 []) m

theorem stepBytes_mulhsu (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.mulhsu rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (mulhsuVal (getReg m.regs rs1) (getReg m.regs rs2))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_mulhsu rd rs1 rs2 []) m

theorem stepBytes_mulhu (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.mulhu rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (mulhuVal (getReg m.regs rs1) (getReg m.regs rs2))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_mulhu rd rs1 rs2 []) m

theorem stepBytes_div (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.div rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (let a := getReg m.regs rs1
           let b := getReg m.regs rs2
           if b.toNat == 0 then int64NegOneBits
           else if a == int64MinBits ∧ b == int64NegOneBits then int64MinBits
           else BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_div rd rs1 rs2 []) m

theorem stepBytes_divu (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.divu rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (let a := getReg m.regs rs1
           let b := getReg m.regs rs2
           if b.toNat == 0 then int64NegOneBits
           else BitVec.ofNat 64 (a.toNat / b.toNat))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_divu rd rs1 rs2 []) m

theorem stepBytes_rem (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.rem rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (let a := getReg m.regs rs1
           let b := getReg m.regs rs2
           if b.toNat == 0 then a
           else if a == int64MinBits ∧ b == int64NegOneBits then 0#64
           else BitVec.ofInt 64 (intTruncRem a.toInt b.toInt))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_rem rd rs1 rs2 []) m

theorem stepBytes_remu (rd rs1 rs2 : Reg) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.remu rd rs1 rs2)) m =
      some { m with
        regs := setReg m.regs rd
          (let a := getReg m.regs rs1
           let b := getReg m.regs rs2
           if b.toNat == 0 then a
           else BitVec.ofNat 64 (a.toNat % b.toNat))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_remu rd rs1 rs2 []) m

theorem stepBytes_addi (rd rs1 : Reg) (imm : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.addi rd rs1 imm)) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rs1 + BitVec.ofNat 64 (sext12 (imm % 4096)))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_addi rd rs1 imm []) m

theorem stepBytes_xori (rd rs1 : Reg) (imm : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.xori rd rs1 imm)) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rs1 ^^^ BitVec.ofNat 64 (sext12 (imm % 4096)))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_xori rd rs1 imm []) m

theorem stepBytes_ori (rd rs1 : Reg) (imm : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.ori rd rs1 imm)) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rs1 ||| BitVec.ofNat 64 (sext12 (imm % 4096)))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_ori rd rs1 imm []) m

theorem stepBytes_andi (rd rs1 : Reg) (imm : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.andi rd rs1 imm)) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rs1 &&& BitVec.ofNat 64 (sext12 (imm % 4096)))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_andi rd rs1 imm []) m

theorem stepBytes_slli (rd rs1 : Reg) (shamt : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.slli rd rs1 shamt)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.shiftLeft (getReg m.regs rs1) (shamt % 64))
        pc := m.pc + 4 } := by
  simpa [stepInstr, Nat.mod_mod] using
    stepBytes_eq_stepInstr_of_decode (decode_slli rd rs1 shamt []) m

theorem stepBytes_srli (rd rs1 : Reg) (shamt : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.srli rd rs1 shamt)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.ushiftRight (getReg m.regs rs1) (shamt % 64))
        pc := m.pc + 4 } := by
  simpa [stepInstr, Nat.mod_mod] using
    stepBytes_eq_stepInstr_of_decode (decode_srli rd rs1 shamt []) m

theorem stepBytes_srai (rd rs1 : Reg) (shamt : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.srai rd rs1 shamt)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.sshiftRight (getReg m.regs rs1) (shamt % 64))
        pc := m.pc + 4 } := by
  simpa [stepInstr, Nat.mod_mod] using
    stepBytes_eq_stepInstr_of_decode (decode_srai rd rs1 shamt []) m

theorem stepBytes_ld (rd rs1 : Reg) (off : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.ld rd rs1 off)) m =
      some { m with
        regs := setReg m.regs rd
          (read64 m.mem (effAddr (getReg m.regs rs1) (off % 4096)))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_ld rd rs1 off []) m

theorem stepBytes_lw (rd rs1 : Reg) (off : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.lw rd rs1 off)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.signExtend 64
            (read32 m.mem (effAddr (getReg m.regs rs1) (off % 4096))))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_lw rd rs1 off []) m

theorem stepBytes_lwu (rd rs1 : Reg) (off : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.lwu rd rs1 off)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.zeroExtend 64
            (read32 m.mem (effAddr (getReg m.regs rs1) (off % 4096))))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_lwu rd rs1 off []) m

theorem stepBytes_lh (rd rs1 : Reg) (off : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.lh rd rs1 off)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.signExtend 64
            (read16 m.mem (effAddr (getReg m.regs rs1) (off % 4096))))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_lh rd rs1 off []) m

theorem stepBytes_lhu (rd rs1 : Reg) (off : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.lhu rd rs1 off)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.zeroExtend 64
            (read16 m.mem (effAddr (getReg m.regs rs1) (off % 4096))))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_lhu rd rs1 off []) m

theorem stepBytes_lb (rd rs1 : Reg) (off : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.lb rd rs1 off)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.signExtend 64
            (read8 m.mem (effAddr (getReg m.regs rs1) (off % 4096))))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_lb rd rs1 off []) m

theorem stepBytes_lbu (rd rs1 : Reg) (off : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.lbu rd rs1 off)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.zeroExtend 64
            (read8 m.mem (effAddr (getReg m.regs rs1) (off % 4096))))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_lbu rd rs1 off []) m

theorem stepBytes_jalr (rd rs1 : Reg) (imm : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.jalr rd rs1 imm)) m =
      some { m with
        regs := setReg m.regs rd (BitVec.ofNat 64 (m.pc + 4))
        pc := jalrTarget (getReg m.regs rs1) (imm % 4096) } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_jalr rd rs1 imm []) m

theorem stepBytes_sd (rs2 rs1 : Reg) (off : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.sd rs2 rs1 off)) m =
      some { m with
        mem := write64 m.mem
          (effAddr (getReg m.regs rs1) (off % 4096))
          (getReg m.regs rs2)
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_sd rs2 rs1 off []) m

theorem stepBytes_sw (rs2 rs1 : Reg) (off : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.sw rs2 rs1 off)) m =
      some { m with
        mem := write32 m.mem
          (effAddr (getReg m.regs rs1) (off % 4096))
          (low32 (getReg m.regs rs2))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_sw rs2 rs1 off []) m

theorem stepBytes_sh (rs2 rs1 : Reg) (off : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.sh rs2 rs1 off)) m =
      some { m with
        mem := write16 m.mem
          (effAddr (getReg m.regs rs1) (off % 4096))
          (low16 (getReg m.regs rs2))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_sh rs2 rs1 off []) m

theorem stepBytes_sb (rs2 rs1 : Reg) (off : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.sb rs2 rs1 off)) m =
      some { m with
        mem := write8 m.mem
          (effAddr (getReg m.regs rs1) (off % 4096))
          (low8 (getReg m.regs rs2))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_sb rs2 rs1 off []) m

theorem stepBytes_beq (rs1 rs2 : Reg) (imm : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.beq rs1 rs2 imm)) m =
      some { m with
        pc := if getReg m.regs rs1 == getReg m.regs rs2 then
          branchTarget m.pc (((imm / 2) % 4096) * 2) else m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_beq rs1 rs2 imm []) m

theorem stepBytes_bne (rs1 rs2 : Reg) (imm : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.bne rs1 rs2 imm)) m =
      some { m with
        pc := if getReg m.regs rs1 != getReg m.regs rs2 then
          branchTarget m.pc (((imm / 2) % 4096) * 2) else m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_bne rs1 rs2 imm []) m

theorem stepBytes_blt (rs1 rs2 : Reg) (imm : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.blt rs1 rs2 imm)) m =
      some { m with
        pc := if BitVec.slt (getReg m.regs rs1) (getReg m.regs rs2) then
          branchTarget m.pc (((imm / 2) % 4096) * 2) else m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_blt rs1 rs2 imm []) m

theorem stepBytes_bge (rs1 rs2 : Reg) (imm : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.bge rs1 rs2 imm)) m =
      some { m with
        pc := if !BitVec.slt (getReg m.regs rs1) (getReg m.regs rs2) then
          branchTarget m.pc (((imm / 2) % 4096) * 2) else m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_bge rs1 rs2 imm []) m

theorem stepBytes_bltu (rs1 rs2 : Reg) (imm : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.bltu rs1 rs2 imm)) m =
      some { m with
        pc := if BitVec.ult (getReg m.regs rs1) (getReg m.regs rs2) then
          branchTarget m.pc (((imm / 2) % 4096) * 2) else m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_bltu rs1 rs2 imm []) m

theorem stepBytes_bgeu (rs1 rs2 : Reg) (imm : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.bgeu rs1 rs2 imm)) m =
      some { m with
        pc := if !BitVec.ult (getReg m.regs rs1) (getReg m.regs rs2) then
          branchTarget m.pc (((imm / 2) % 4096) * 2) else m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_bgeu rs1 rs2 imm []) m

theorem stepBytes_lui (rd : Reg) (imm20 : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.lui rd imm20)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.ofNat 64 (upperImm (imm20 % 1048576)))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_lui rd imm20 []) m

theorem stepBytes_auipc (rd : Reg) (imm20 : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.auipc rd imm20)) m =
      some { m with
        regs := setReg m.regs rd
          (BitVec.ofNat 64
            ((m.pc + upperImm (imm20 % 1048576)) % 18446744073709551616))
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_auipc rd imm20 []) m

theorem stepBytes_jal (rd : Reg) (imm : Nat) (m : Machine) :
    stepBytes (wordBytes (Lore.RiscvEncode.jal rd imm)) m =
      some { m with
        regs := setReg m.regs rd (BitVec.ofNat 64 (m.pc + 4))
        pc := jumpTarget m.pc (((imm / 2) % 1048576) * 2) } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_jal rd imm []) m

theorem stepBytes_ecall (m : Machine) :
    stepBytes (wordBytes Lore.RiscvEncode.ecall) m =
      some { m with
        syscalls := getReg m.regs a7 :: m.syscalls
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_ecall []) m

theorem stepBytes_ebreak (m : Machine) :
    stepBytes (wordBytes Lore.RiscvEncode.ebreak) m =
      some { m with
        traps := .breakpoint :: m.traps
        pc := m.pc + 4 } := by
  simpa [stepInstr] using
    stepBytes_eq_stepInstr_of_decode (decode_ebreak []) m

/-! ## Invariants and composition -/

/-- Every single step keeps `x0` hardwired to zero. -/
theorem step_preserves_x0 {m : Machine} {i : Instr} {m' : Machine}
    (h : stepInstr m i = some m') :
    getReg m'.regs x0 = 0#64 := by
  exact getReg_x0 m'.regs

/-- `x0` is zero in the initial machine. -/
theorem initial_x0 (pc : Nat) : getReg (initial pc).regs x0 = 0#64 :=
  getReg_x0 _

/-- Writing a non-`x0` destination leaves all other registers unchanged. -/
theorem step_regs_other_unchanged (rf : Fin 32 → U64) {rd r : Reg} (v : U64)
    (h : r ≠ rd) : getReg (setReg rf rd v) r = getReg rf r :=
  getReg_setReg_other rf v h

/-- Composition: `addi tmp, rs1, 1` then `add rd, tmp, rs2` computes
`rd = rs1 + 1 + rs2` with two 4-byte PC advances. -/
theorem compose_addi_add (tmp rd rs1 rs2 : Reg) (m : Machine)
    (htmp0 : tmp.num ≠ 0) (hrd0 : rd.num ≠ 0)
    (htmp1 : tmp ≠ rs1) (htmp2 : tmp ≠ rs2)
    (hrd1 : rd ≠ rs1) (hrd2 : rd ≠ rs2) :
    ∃ m1 m2,
      stepBytes (wordBytes (Lore.RiscvEncode.addi tmp rs1 1)) m = some m1 ∧
      stepBytes (wordBytes (Lore.RiscvEncode.add rd tmp rs2)) m1 = some m2 ∧
      getReg m2.regs rd =
        getReg m.regs rs1 + BitVec.ofNat 64 (sext12 1) + getReg m.regs rs2 ∧
      getReg m2.regs rs1 = getReg m.regs rs1 ∧
      getReg m2.regs rs2 = getReg m.regs rs2 ∧
      m2.pc = m.pc + 8 := by
  let v1 := getReg m.regs rs1 + BitVec.ofNat 64 (sext12 1)
  let m1 : Machine :=
    { m with regs := setReg m.regs tmp v1, pc := m.pc + 4 }
  have hrs1_ne_tmp : rs1 ≠ tmp := fun h => htmp1 h.symm
  have hrs2_ne_tmp : rs2 ≠ tmp := fun h => htmp2 h.symm
  have h1 : stepBytes (wordBytes (Lore.RiscvEncode.addi tmp rs1 1)) m = some m1 := by
    simpa [m1, v1, stepBytes_addi] using
      stepBytes_addi tmp rs1 1 m
  have hrs1_1 : getReg m1.regs rs1 = getReg m.regs rs1 :=
    getReg_setReg_other m.regs v1 hrs1_ne_tmp
  have hrs2_1 : getReg m1.regs rs2 = getReg m.regs rs2 :=
    getReg_setReg_other m.regs v1 hrs2_ne_tmp
  have htmp_1 : getReg m1.regs tmp = v1 :=
    getReg_setReg_same m.regs v1 htmp0
  let v2 := getReg m1.regs tmp + getReg m1.regs rs2
  let m2 : Machine :=
    { m1 with regs := setReg m1.regs rd v2, pc := m1.pc + 4 }
  have h2 : stepBytes (wordBytes (Lore.RiscvEncode.add rd tmp rs2)) m1 = some m2 := by
    simpa [m2, v2, stepBytes_add] using
      stepBytes_add rd tmp rs2 m1
  have hrd_2 : getReg m2.regs rd = v2 :=
    getReg_setReg_same m1.regs v2 hrd0
  refine ⟨m1, m2, h1, h2, ?_, ?_, ?_, ?_⟩
  · rw [hrd_2]
    show getReg m1.regs tmp + getReg m1.regs rs2 =
      getReg m.regs rs1 + BitVec.ofNat 64 (sext12 1) + getReg m.regs rs2
    rw [htmp_1, hrs2_1]
  · have hrs1_ne_rd : rs1 ≠ rd := fun h => hrd1 h.symm
    have hreg1 : getReg m2.regs rs1 = getReg m1.regs rs1 :=
      getReg_setReg_other m1.regs v2 hrs1_ne_rd
    rw [hreg1, hrs1_1]
  · have hrs2_ne_rd : rs2 ≠ rd := fun h => hrd2 h.symm
    have hreg2 : getReg m2.regs rs2 = getReg m1.regs rs2 :=
      getReg_setReg_other m1.regs v2 hrs2_ne_rd
    rw [hreg2, hrs2_1]
  · show m1.pc + 4 = m.pc + 8
    simp [m1]

/-- Composition: storing a register with `sd` and loading it back with `ld`
using the same base and offset restores the stored value and advances PC by 8. -/
theorem compose_sd_ld_roundtrip (rs2 rd rs1 : Reg) (off : Nat) (m : Machine)
    (hrd0 : rd.num ≠ 0) (hrd_rs1 : rd ≠ rs1) :
    ∃ m1 m2,
      stepBytes (wordBytes (Lore.RiscvEncode.sd rs2 rs1 off)) m = some m1 ∧
      stepBytes (wordBytes (Lore.RiscvEncode.ld rd rs1 off)) m1 = some m2 ∧
      getReg m2.regs rd = getReg m.regs rs2 ∧
      getReg m2.regs rs1 = getReg m.regs rs1 ∧
      m2.mem = m1.mem ∧
      m2.pc = m.pc + 8 := by
  let addr := effAddr (getReg m.regs rs1) (off % 4096)
  let m1 : Machine :=
    { m with mem := write64 m.mem addr (getReg m.regs rs2), pc := m.pc + 4 }
  have h1 : stepBytes (wordBytes (Lore.RiscvEncode.sd rs2 rs1 off)) m = some m1 := by
    simpa [m1, addr, stepBytes_sd] using stepBytes_sd rs2 rs1 off m
  have hbase1 : getReg m1.regs rs1 = getReg m.regs rs1 := by
    simp [m1]
  have haddr1 : effAddr (getReg m1.regs rs1) (off % 4096) = addr := by
    simp [addr, hbase1]
  let v := read64 m1.mem addr
  have hv : v = getReg m.regs rs2 := by
    simp [v, m1, addr, read64_write64]
  let m2 : Machine :=
    { m1 with regs := setReg m1.regs rd v, pc := m1.pc + 4 }
  have h2 : stepBytes (wordBytes (Lore.RiscvEncode.ld rd rs1 off)) m1 = some m2 := by
    simpa [m2, v, haddr1, stepBytes_ld] using stepBytes_ld rd rs1 off m1
  refine ⟨m1, m2, h1, h2, ?_, ?_, ?_, ?_⟩
  · have hrd : getReg m2.regs rd = v :=
      getReg_setReg_same m1.regs v hrd0
    rw [hrd, hv]
  · have hrs1_ne_rd : rs1 ≠ rd := fun h => hrd_rs1 h.symm
    have hrz : getReg m2.regs rs1 = getReg m1.regs rs1 :=
      getReg_setReg_other m1.regs v hrs1_ne_rd
    rw [hrz, hbase1]
  · simp [m2]
  · show m1.pc + 4 = m.pc + 8
    simp [m1]

end Lore.RiscvSemantics
