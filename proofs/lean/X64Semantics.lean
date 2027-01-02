import Std
import X64Decode

/-!
# Small-step x86-64 machine semantics for the encoded instruction subset

This file pairs the byte decoder in `X64Decode.lean` with an executable
small-step machine model for the instruction subset emitted by
`X64Encode.lean`.  The model is intentionally small and honest about its
abstraction boundary:

* Sixteen 64-bit general-purpose registers (`BitVec 64`), indexed by `Reg`.
* A flags record with CF, ZF, SF, OF and PF, with arithmetic/parity flag
  definitions for the modelled ALU operations.
* Byte-addressed memory `Nat → BitVec 8`; 64-bit loads/stores are explicitly
  little-endian (`write64` / `read64`).
* `rip : Nat` (modelled as a 64-bit/wrapping byte address; branch targets use
  sign-extended 32-bit displacements and wrap modulo `2^64`).
* `syscall` is an abstract interaction: it records the value of `rax` in a
  `syscalls` log and advances `rip` by 2, without modelling kernel effects.
* Memory/code are disjoint in the model: executing a byte sequence is
  `stepBytes bs m`, which decodes `bs` from its start, ignores trailing bytes,
  and applies the decoded instruction at machine state `m`.

All proofs are constructive and complete.
-/

namespace Lore.X64Semantics

open Lore.X64Encode
open Lore.X64Decode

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

/-! ## Flags and arithmetic -/

structure Flags where
  cf : Bool
  zf : Bool
  sf : Bool
  of : Bool
  pf : Bool
  deriving DecidableEq, Repr, Inhabited

def noFlags : Flags :=
  { cf := false, zf := false, sf := false, of := false, pf := false }

/-- Parity flag: true when the low byte has an even number of one bits. -/
def parityFlag (v : U64) : Bool :=
  let n := v.toNat
  (((n / 1) % 2 + (n / 2) % 2 + (n / 4) % 2 + (n / 8) % 2
    + (n / 16) % 2 + (n / 32) % 2 + (n / 64) % 2 + (n / 128) % 2) % 2) == 0

def signBit (v : U64) : Bool :=
  v.toNat / 9223372036854775808 == 1

def zeroBit (v : U64) : Bool :=
  v.toNat == 0

def addFlags (a b r : U64) : Flags :=
  { cf := decide (18446744073709551616 ≤ a.toNat + b.toNat)
    zf := zeroBit r
    sf := signBit r
    of := (signBit a == signBit b) && (signBit r != signBit a)
    pf := parityFlag r }

def adcFlags (a b c r : U64) : Flags :=
  let cin := if c == 0#64 then 0 else 1
  { cf := decide (18446744073709551616 ≤ a.toNat + b.toNat + cin)
    zf := zeroBit r
    sf := signBit r
    of := (signBit a == signBit b) && (signBit r != signBit a)
    pf := parityFlag r }

def subFlags (a b r : U64) : Flags :=
  { cf := decide (a.toNat < b.toNat)
    zf := zeroBit r
    sf := signBit r
    of := (signBit a != signBit b) && (signBit r != signBit a)
    pf := parityFlag r }

def sbbFlags (a b c r : U64) : Flags :=
  let cin := if c == 0#64 then 0 else 1
  { cf := decide (a.toNat < b.toNat + cin)
    zf := zeroBit r
    sf := signBit r
    of := (signBit a != signBit b) && (signBit r != signBit a)
    pf := parityFlag r }

def logicFlags (r : U64) : Flags :=
  { cf := false
    zf := zeroBit r
    sf := signBit r
    of := false
    pf := parityFlag r }

/-- Evaluate the ALU operation, returning the result word and new flags.
    For `cmp` the result word is the subtraction result but callers do not
    write it back to a destination register. -/
def aluEval (op : AluOp) (cf : Bool) (a b : U64) : U64 × Flags :=
  match op with
  | .add => let r := a + b; (r, addFlags a b r)
  | .or  => let r := a ||| b; (r, logicFlags r)
  | .adc =>
      let cin : U64 := if cf then 1#64 else 0#64
      let r := a + b + cin
      (r, adcFlags a b cin r)
  | .sbb =>
      let cin : U64 := if cf then 1#64 else 0#64
      let r := a - b - cin
      (r, sbbFlags a b cin r)
  | .and => let r := a &&& b; (r, logicFlags r)
  | .sub => let r := a - b; (r, subFlags a b r)
  | .xor => let r := a ^^^ b; (r, logicFlags r)
  | .cmp => let r := a - b; (r, subFlags a b r)

/-- Condition-code evaluation for `jcc`. -/
def evalCond (c : Cond) (f : Flags) : Bool :=
  match c with
  | .jo  => f.of
  | .jno => !f.of
  | .jb  => f.cf
  | .jae => !f.cf
  | .je  => f.zf
  | .jne => !f.zf
  | .jbe => f.cf || f.zf
  | .ja  => !f.cf && !f.zf
  | .js  => f.sf
  | .jns => !f.sf
  | .jp  => f.pf
  | .jnp => !f.pf
  | .jl  => f.sf != f.of
  | .jge => f.sf == f.of
  | .jle => f.zf || (f.sf != f.of)
  | .jg  => !f.zf && (f.sf == f.of)

/-! ## Machine state -/

structure Machine where
  regs : Fin 16 → U64
  flags : Flags
  mem : Mem
  rip : Nat
  syscalls : List U64

def getReg (rs : Fin 16 → U64) (r : Reg) : U64 :=
  rs ⟨r.num, r.h⟩

def setReg (rs : Fin 16 → U64) (r : Reg) (v : U64) : Fin 16 → U64 :=
  fun i => if i = ⟨r.num, r.h⟩ then v else rs i

theorem getReg_setReg_same (rs : Fin 16 → U64) (r : Reg) (v : U64) :
    getReg (setReg rs r v) r = v := by
  simp [getReg, setReg]

theorem reg_fin_ne {a b : Reg} (h : a ≠ b) :
    (⟨a.num, a.h⟩ : Fin 16) ≠ ⟨b.num, b.h⟩ := by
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

theorem getReg_setReg_ne (rs : Fin 16 → U64) (r r' : Reg) (v : U64)
    (h : r' ≠ r) :
    getReg (setReg rs r v) r' = getReg rs r' := by
  have hfin : (⟨r'.num, r'.h⟩ : Fin 16) ≠ ⟨r.num, r.h⟩ := reg_fin_ne h
  simp [getReg, setReg, hfin]

theorem setReg_preserves_getReg (rs : Fin 16 → U64) (r r' : Reg) (v : U64)
    (h : r' ≠ r) :
    getReg (setReg rs r v) r' = getReg rs r' :=
  getReg_setReg_ne rs r r' v h

/-- Initial machine with all registers and flags zeroed and empty memory. -/
def initial (rip : Nat := 0) : Machine :=
  { regs := fun _ => 0#64
    flags := noFlags
    mem := fun _ => 0#8
    rip := rip
    syscalls := [] }

/-! ## Branch target calculation -/

/-- Sign-extend the low 32 bits of a displacement into a 64-bit addend. -/
def rel32OffsetNat (disp : Nat) : Nat :=
  let u := disp % 4294967296
  if u < 2147483648 then u
  else u + (18446744073709551616 - 4294967296)

/-- RIP-relative target: `rip + instructionLength + signExtend32(disp)`,
    wrapping modulo `2^64`. -/
def branchTarget (rip len disp : Nat) : Nat :=
  (rip + len + rel32OffsetNat disp) % 18446744073709551616

theorem branchTarget_of_small (rip len disp : Nat)
    (hd : disp < 2147483648)
    (hno : rip + len + disp < 18446744073709551616) :
    branchTarget rip len disp = rip + len + disp := by
  unfold branchTarget rel32OffsetNat
  have hmod : disp % 4294967296 = disp :=
    Nat.mod_eq_of_lt (by omega)
  simp [hmod, hd, Nat.mod_eq_of_lt hno]

/-! ## Additional scalar operations used by the lowering slice -/

/-- Interpret an unsigned 64-bit word as a signed integer. -/
def u64ToInt (v : U64) : Int := v.toInt

/-- Signed 64-bit multiplication overflow predicate matching `imul` CF/OF:
    true iff the mathematical signed product is outside `i64` range. -/
def mulOverflow (a b : U64) : Bool :=
  let p : Int := a.toInt * b.toInt
  decide (p < (-9223372036854775808 : Int) ∨
    p > (9223372036854775807 : Int))

def mulFlags (a b r : U64) : Flags :=
  { cf := mulOverflow a b
    zf := zeroBit r
    sf := signBit r
    of := mulOverflow a b
    pf := parityFlag r }

/-- Low byte of a 64-bit word. -/
def low8 (v : U64) : U8 := BitVec.ofNat 8 v.toNat

/-- Replace the low byte of a 64-bit word, preserving the upper 56 bits. -/
def setLow8 (v : U64) (b : U8) : U64 :=
  BitVec.ofNat 64 ((v.toNat / 256) * 256 + b.toNat)

theorem low8_toNat (v : U64) : (low8 v).toNat = v.toNat % 256 := by
  unfold low8
  rw [BitVec.toNat_ofNat]

theorem low8_setLow8 (v : U64) (b : U8) : low8 (setLow8 v b) = b := by
  apply BitVec.eq_of_toNat_eq
  unfold low8 setLow8
  rw [BitVec.toNat_ofNat, BitVec.toNat_ofNat]
  have hb : b.toNat < 256 := b.isLt
  omega

/-- Integer division truncating toward zero (same convention as x86 `idiv`
    and the real IR interpreter). -/
def intTruncDiv (a b : Int) : Int :=
  let q := a.natAbs / b.natAbs
  if (a < 0) == (b < 0) then Int.ofNat q else -Int.ofNat q

def intTruncRem (a b : Int) : Int :=
  a - intTruncDiv a b * b

/-- Effective address `base + disp` modulo `2^64`. -/
def memAddr (m : Machine) (base : Reg) (disp : Nat) : Nat :=
  (getReg m.regs base + BitVec.ofNat 64 disp).toNat

/-- Signed 128-bit value formed by `rdx:rax`. -/
def signed128 (rdx rax : U64) : Int :=
  let u := rdx.toNat * 18446744073709551616 + rax.toNat
  if u < 170141183460469231731687303715884105728 then Int.ofNat u
  else Int.ofNat u - 340282366920938463463374607431768211456

def fitsSigned64 (v : Int) : Bool :=
  decide (v ≥ (-9223372036854775808 : Int) ∧
    v ≤ (9223372036854775807 : Int))

/-! ## Instruction semantics -/

/-- Execute one decoded instruction.  Encoded lengths match `X64Encode`:
3 for RR, 10 for `mov imm64`, 2 for push/pop/syscall, 1 for ret,
5 for rel32 call/jmp, 6 for jcc rel32. -/
def stepInstr (m : Machine) : Instr → Option Machine
  | .movRR dst src =>
      some { m with
        regs := setReg m.regs dst (getReg m.regs src)
        rip := m.rip + 3 }
  | .aluRR op dst src =>
      let a := getReg m.regs dst
      let b := getReg m.regs src
      let (r, fl) := aluEval op m.flags.cf a b
      let regs := match op with
        | .cmp => m.regs
        | _ => setReg m.regs dst r
      some { m with
        regs := regs
        flags := fl
        rip := m.rip + 3 }
  | .movImm64 dst imm =>
      some { m with
        regs := setReg m.regs dst (BitVec.ofNat 64 imm)
        rip := m.rip + 10 }
  | .pushR r =>
      let sp := getReg m.regs rsp
      let v := getReg m.regs r
      let sp' := sp - 8#64
      some { m with
        regs := setReg m.regs rsp sp'
        mem := write64 m.mem sp'.toNat v
        rip := m.rip + 2 }
  | .popR r =>
      let sp := getReg m.regs rsp
      let v := read64 m.mem sp.toNat
      let sp' := sp + 8#64
      some { m with
        regs := setReg (setReg m.regs r v) rsp sp'
        rip := m.rip + 2 }
  | .retq =>
      let sp := getReg m.regs rsp
      let target := read64 m.mem sp.toNat
      let sp' := sp + 8#64
      some { m with
        regs := setReg m.regs rsp sp'
        rip := target.toNat }
  | .syscall =>
      some { m with
        syscalls := getReg m.regs rax :: m.syscalls
        rip := m.rip + 2 }
  | .callRel32 disp =>
      let sp := getReg m.regs rsp
      let sp' := sp - 8#64
      let retAddr := BitVec.ofNat 64 (m.rip + 5)
      some { m with
        regs := setReg m.regs rsp sp'
        mem := write64 m.mem sp'.toNat retAddr
        rip := branchTarget m.rip 5 disp }
  | .jmpRel32 disp =>
      some { m with rip := branchTarget m.rip 5 disp }
  | .jccRel32 c disp =>
      let next := m.rip + 6
      let rip' := if evalCond c m.flags then branchTarget m.rip 6 disp else next
      some { m with rip := rip' }
  | .imulRR dst src =>
      let a := getReg m.regs dst
      let b := getReg m.regs src
      let r := a * b
      some { m with
        regs := setReg m.regs dst r
        flags := mulFlags a b r
        rip := m.rip + 4 }
  | .movLoadMem dst base disp =>
      let v := read64 m.mem (memAddr m base disp)
      some { m with
        regs := setReg m.regs dst v
        rip := m.rip + 7 }
  | .movStoreMem base src disp =>
      let v := getReg m.regs src
      some { m with
        mem := write64 m.mem (memAddr m base disp) v
        rip := m.rip + 7 }
  | .setccAL c =>
      let b : U8 := if evalCond c m.flags then 1#8 else 0#8
      some { m with
        regs := setReg m.regs rax (setLow8 (getReg m.regs rax) b)
        rip := m.rip + 3 }
  | .movzxRaxAl =>
      let v : U64 := BitVec.ofNat 64 (low8 (getReg m.regs rax)).toNat
      some { m with
        regs := setReg m.regs rax v
        rip := m.rip + 4 }
  | .cqo =>
      let v : U64 := if signBit (getReg m.regs rax) then
          BitVec.ofNat 64 18446744073709551615 else 0#64
      some { m with
        regs := setReg m.regs rdx v
        rip := m.rip + 2 }
  | .divR r =>
      let dividend : Nat :=
        (getReg m.regs rdx).toNat * 18446744073709551616 +
          (getReg m.regs rax).toNat
      let divisor := (getReg m.regs r).toNat
      if divisor = 0 then none
      else
        let q := dividend / divisor
        let rem := dividend % divisor
        if q ≥ 18446744073709551616 then none
        else
          let regs := setReg (setReg m.regs rax (BitVec.ofNat 64 q))
            rdx (BitVec.ofNat 64 rem)
          some { m with regs := regs, rip := m.rip + 3 }
  | .idivR r =>
      let divisor : Int := (getReg m.regs r).toInt
      if divisor = 0 then none
      else
        let dividend := signed128 (getReg m.regs rdx) (getReg m.regs rax)
        let q := intTruncDiv dividend divisor
        let rem := intTruncRem dividend divisor
        if fitsSigned64 q then
          let regs := setReg (setReg m.regs rax (BitVec.ofInt 64 q))
            rdx (BitVec.ofInt 64 rem)
          some { m with regs := regs, rip := m.rip + 3 }
        else none
  | .ud2 => none

/-- Execute an encoded instruction sequence's first instruction, using the
    byte decoder.  Trailing bytes after the decoded instruction are not
    inspected by `stepBytes`; callers can chain steps or use `decode` to track
    them explicitly. -/
def stepBytes (bs : Bytes) (m : Machine) : Option Machine :=
  match decode bs with
  | some (instr, _rest) => stepInstr m instr
  | none => none

theorem stepBytes_eq_stepInstr {bs : Bytes} {instr : Instr} {rest : Bytes}
    (h : decode bs = some (instr, rest)) :
    stepBytes bs m = stepInstr m instr := by
  simp [stepBytes, h]

/-! ## Decode-to-semantics theorems -/

theorem stepBytes_movRR (dst src : Reg) (m : Machine) :
    stepBytes (movRR dst src) m =
      some { m with
        regs := setReg m.regs dst (getReg m.regs src)
        rip := m.rip + 3 } := by
  have hdec : decode (movRR dst src) = some (.movRR dst src, []) := by
    simpa using decode_movRR dst src []
  simp [stepBytes, hdec, stepInstr]

theorem movRR_semantics (dst src : Reg) (m : Machine) (h : dst ≠ rsp) :
    ∃ m', stepBytes (movRR dst src) m = some m' ∧
      getReg m'.regs dst = getReg m.regs src ∧
      getReg m'.regs rsp = getReg m.regs rsp ∧
      m'.rip = m.rip + 3 ∧
      m'.flags = m.flags ∧ m'.mem = m.mem := by
  refine ⟨{ m with
      regs := setReg m.regs dst (getReg m.regs src)
      rip := m.rip + 3 }, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · exact stepBytes_movRR dst src m
  · exact getReg_setReg_same m.regs dst (getReg m.regs src)
  · exact getReg_setReg_ne m.regs dst rsp (getReg m.regs src) (Ne.symm h)
  · rfl
  · rfl
  · rfl

theorem movRR_other_regs_unchanged (dst src r : Reg) (m : Machine)
    (h : r ≠ dst) :
    getReg (setReg m.regs dst (getReg m.regs src)) r = getReg m.regs r :=
  getReg_setReg_ne m.regs dst r (getReg m.regs src) h

theorem stepBytes_aluRR_addr (op : AluOp) (dst src : Reg) (m : Machine) :
    stepBytes (aluRR op dst src) m =
      some { m with
        regs := match op with
          | .cmp => m.regs
          | _ => setReg m.regs dst
              (aluEval op m.flags.cf (getReg m.regs dst) (getReg m.regs src)).1
        flags := (aluEval op m.flags.cf (getReg m.regs dst)
          (getReg m.regs src)).2
        rip := m.rip + 3 } := by
  have hdec : decode (aluRR op dst src) = some (.aluRR op dst src, []) := by
    simpa using decode_aluRR op dst src []
  simp [stepBytes, hdec, stepInstr]

theorem stepBytes_aluRR_add (dst src : Reg) (m : Machine) :
    stepBytes (aluRR .add dst src) m =
      some { m with
        regs := setReg m.regs dst
          (getReg m.regs dst + getReg m.regs src)
        flags := addFlags (getReg m.regs dst) (getReg m.regs src)
          (getReg m.regs dst + getReg m.regs src)
        rip := m.rip + 3 } := by
  have hdec : decode (aluRR .add dst src) = some (.aluRR .add dst src, []) := by
    simpa using decode_aluRR .add dst src []
  simp [stepBytes, hdec, stepInstr, aluEval]

theorem aluRR_add_flags_cf (dst src : Reg) (m : Machine) :
    let a := getReg m.regs dst
    let b := getReg m.regs src
    let m' := { m with
      regs := setReg m.regs dst (a + b)
      flags := addFlags a b (a + b)
      rip := m.rip + 3 }
    stepBytes (aluRR .add dst src) m = some m' ∧
    m'.flags.cf = decide (18446744073709551616 ≤ a.toNat + b.toNat) ∧
    m'.flags.zf = zeroBit (a + b) ∧
    m'.flags.sf = signBit (a + b) ∧
    m'.flags.of = ((signBit a == signBit b) && (signBit (a + b) != signBit a)) := by
  simp [stepBytes_aluRR_add, addFlags]

theorem aluRR_sub_semantics (dst src : Reg) (m : Machine) :
    stepBytes (aluRR .sub dst src) m =
      some { m with
        regs := setReg m.regs dst
          (getReg m.regs dst - getReg m.regs src)
        flags := subFlags (getReg m.regs dst) (getReg m.regs src)
          (getReg m.regs dst - getReg m.regs src)
        rip := m.rip + 3 } := by
  have hdec : decode (aluRR .sub dst src) = some (.aluRR .sub dst src, []) := by
    simpa using decode_aluRR .sub dst src []
  simp [stepBytes, hdec, stepInstr, aluEval]

theorem aluRR_cmp_semantics (dst src : Reg) (m : Machine) :
    stepBytes (aluRR .cmp dst src) m =
      some { m with
        flags := subFlags (getReg m.regs dst) (getReg m.regs src)
          (getReg m.regs dst - getReg m.regs src)
        rip := m.rip + 3 } := by
  have hdec : decode (aluRR .cmp dst src) = some (.aluRR .cmp dst src, []) := by
    simpa using decode_aluRR .cmp dst src []
  simp [stepBytes, hdec, stepInstr, aluEval]

theorem stepBytes_movImm64 (dst : Reg) (v : Nat) (m : Machine) :
    stepBytes (movImm64 dst v) m =
      some { m with
        regs := setReg m.regs dst (BitVec.ofNat 64 (v % 18446744073709551616))
        rip := m.rip + 10 } := by
  have hdec : decode (movImm64 dst v) =
      some (.movImm64 dst (v % 18446744073709551616), []) := by
    simpa using decode_movImm64 dst v []
  simp [stepBytes, hdec, stepInstr]

theorem movImm64_semantics (dst : Reg) (v : Nat) (m : Machine) :
    ∃ m', stepBytes (movImm64 dst v) m = some m' ∧
      getReg m'.regs dst = BitVec.ofNat 64 (v % 18446744073709551616) ∧
      m'.rip = m.rip + 10 ∧
      m'.flags = m.flags ∧ m'.mem = m.mem ∧
      ∀ r : Reg, r ≠ dst → getReg m'.regs r = getReg m.regs r := by
  refine ⟨{ m with
      regs := setReg m.regs dst (BitVec.ofNat 64 (v % 18446744073709551616))
      rip := m.rip + 10 }, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · exact stepBytes_movImm64 dst v m
  · exact getReg_setReg_same _ _ _
  · rfl
  · rfl
  · rfl
  · intro r hr
    exact getReg_setReg_ne m.regs dst r _ hr

theorem stepBytes_pushR (r : Reg) (m : Machine) :
    stepBytes (pushR r) m =
      some { m with
        regs := setReg m.regs rsp (getReg m.regs rsp - 8#64)
        mem := write64 m.mem (getReg m.regs rsp - 8#64).toNat
          (getReg m.regs r)
        rip := m.rip + 2 } := by
  have hdec : decode (pushR r) = some (.pushR r, []) := by
    simpa using decode_pushR r []
  simp [stepBytes, hdec, stepInstr]

theorem pushR_semantics (r : Reg) (m : Machine) :
    ∃ m', stepBytes (pushR r) m = some m' ∧
      getReg m'.regs rsp = getReg m.regs rsp - 8#64 ∧
      read64 m'.mem (getReg m'.regs rsp).toNat = getReg m.regs r ∧
      m'.rip = m.rip + 2 ∧
      m'.flags = m.flags ∧
      m'.syscalls = m.syscalls ∧
      ∀ r' : Reg, r' ≠ rsp → getReg m'.regs r' = getReg m.regs r' := by
  let sp' := getReg m.regs rsp - 8#64
  let m' : Machine :=
    { m with
      regs := setReg m.regs rsp sp'
      mem := write64 m.mem sp'.toNat (getReg m.regs r)
      rip := m.rip + 2 }
  refine ⟨m', ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · exact stepBytes_pushR r m
  · exact getReg_setReg_same m.regs rsp sp'
  · simp [m', sp', getReg_setReg_same, read64_write64]
  · rfl
  · rfl
  · rfl
  · intro r' hr'
    exact getReg_setReg_ne m.regs rsp r' sp' hr'

theorem stepBytes_popR (r : Reg) (m : Machine) :
    stepBytes (popR r) m =
      some { m with
        regs := setReg (setReg m.regs r
          (read64 m.mem (getReg m.regs rsp).toNat)) rsp
          (getReg m.regs rsp + 8#64)
        rip := m.rip + 2 } := by
  have hdec : decode (popR r) = some (.popR r, []) := by
    simpa using decode_popR r []
  simp [stepBytes, hdec, stepInstr]

theorem popR_semantics (r : Reg) (m : Machine) (hr : r ≠ rsp) :
    ∃ m', stepBytes (popR r) m = some m' ∧
      getReg m'.regs rsp = getReg m.regs rsp + 8#64 ∧
      getReg m'.regs r = read64 m.mem (getReg m.regs rsp).toNat ∧
      m'.rip = m.rip + 2 ∧
      m'.flags = m.flags ∧ m'.mem = m.mem ∧
      ∀ r' : Reg, r' ≠ r → r' ≠ rsp →
        getReg m'.regs r' = getReg m.regs r' := by
  let v := read64 m.mem (getReg m.regs rsp).toNat
  let sp' := getReg m.regs rsp + 8#64
  let rs := setReg (setReg m.regs r v) rsp sp'
  let m' : Machine := { m with regs := rs, rip := m.rip + 2 }
  have hrsp : getReg rs rsp = sp' := by
    simp [rs, getReg_setReg_same]
  have hdest : getReg rs r = v := by
    have houter : getReg rs r = getReg (setReg m.regs r v) r :=
      getReg_setReg_ne (setReg m.regs r v) rsp r sp' hr
    have hinner : getReg (setReg m.regs r v) r = v :=
      getReg_setReg_same m.regs r v
    rw [houter, hinner]
  refine ⟨m', ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · exact stepBytes_popR r m
  · exact hrsp
  · exact hdest
  · rfl
  · rfl
  · rfl
  · intro r' hr' hsp
    have houter : getReg rs r' = getReg (setReg m.regs r v) r' :=
      getReg_setReg_ne (setReg m.regs r v) rsp r' sp' hsp
    have hinner : getReg (setReg m.regs r v) r' = getReg m.regs r' :=
      getReg_setReg_ne m.regs r r' v hr'
    show getReg rs r' = getReg m.regs r'
    rw [houter, hinner]

theorem push_pop_roundtrip (r dst : Reg) (m : Machine) (hdst : dst ≠ rsp) :
    ∃ m1 m2, stepBytes (pushR r) m = some m1 ∧
      stepBytes (popR dst) m1 = some m2 ∧
      getReg m2.regs rsp = getReg m.regs rsp ∧
      getReg m2.regs dst = getReg m.regs r ∧
      m2.rip = m.rip + 4 := by
  let sp := getReg m.regs rsp
  let sp' := sp - 8#64
  let v := getReg m.regs r
  let mem1 := write64 m.mem sp'.toNat v
  let rs1 := setReg m.regs rsp sp'
  let m1 : Machine := { m with regs := rs1, mem := mem1, rip := m.rip + 2 }
  let loaded := read64 mem1 sp'.toNat
  let m2 : Machine :=
    { m1 with
      regs := setReg (setReg rs1 dst loaded) rsp (sp' + 8#64)
      rip := m1.rip + 2 }
  have hstep1 : stepBytes (pushR r) m = some m1 := by
    simp [m1, rs1, mem1, sp', v, stepBytes_pushR]
  have hstep2 : stepBytes (popR dst) m1 = some m2 := by
    simp [m2, loaded, m1, rs1, sp', stepBytes_popR, getReg_setReg_same]
  have hloaded : loaded = v := by
    simp [loaded, mem1, read64_write64]
  have hsp : sp' + 8#64 = sp := by
    show (sp - 8#64) + 8#64 = sp
    exact BitVec.sub_add_cancel sp (8#64)
  refine ⟨m1, m2, hstep1, hstep2, ?_, ?_, ?_⟩
  · have h1 : getReg m2.regs rsp = sp' + 8#64 :=
      getReg_setReg_same _ rsp (sp' + 8#64)
    rw [h1, hsp]
  · have houter : getReg m2.regs dst = getReg (setReg rs1 dst loaded) dst := by
      apply getReg_setReg_ne
      exact hdst
    have hinner : getReg (setReg rs1 dst loaded) dst = loaded :=
      getReg_setReg_same rs1 dst loaded
    rw [houter, hinner, hloaded]
  · rfl

theorem stepBytes_retq (m : Machine) :
    stepBytes retq m =
      some { m with
        regs := setReg m.regs rsp (getReg m.regs rsp + 8#64)
        rip := (read64 m.mem (getReg m.regs rsp).toNat).toNat } := by
  have hdec : decode retq = some (.retq, []) := by
    simpa using decode_retq []
  simp [stepBytes, hdec, stepInstr]

theorem retq_semantics (m : Machine) :
    ∃ m', stepBytes retq m = some m' ∧
      m'.rip = (read64 m.mem (getReg m.regs rsp).toNat).toNat ∧
      getReg m'.regs rsp = getReg m.regs rsp + 8#64 ∧
      m'.flags = m.flags ∧ m'.mem = m.mem ∧
      ∀ r : Reg, r ≠ rsp → getReg m'.regs r = getReg m.regs r := by
  refine ⟨{ m with
      regs := setReg m.regs rsp (getReg m.regs rsp + 8#64)
      rip := (read64 m.mem (getReg m.regs rsp).toNat).toNat }, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · exact stepBytes_retq m
  · rfl
  · exact getReg_setReg_same _ _ _
  · rfl
  · rfl
  · intro r hr
    exact getReg_setReg_ne m.regs rsp r _ hr

theorem stepBytes_syscall (m : Machine) :
    stepBytes syscall m =
      some { m with
        syscalls := getReg m.regs rax :: m.syscalls
        rip := m.rip + 2 } := by
  have hdec : decode syscall = some (.syscall, []) := by
    simpa using decode_syscall []
  simp [stepBytes, hdec, stepInstr]

theorem syscall_semantics (m : Machine) :
    ∃ m', stepBytes syscall m = some m' ∧
      m'.rip = m.rip + 2 ∧
      m'.regs = m.regs ∧ m'.flags = m.flags ∧ m'.mem = m.mem ∧
      m'.syscalls = getReg m.regs rax :: m.syscalls := by
  exact ⟨_, stepBytes_syscall m, rfl, rfl, rfl, rfl, rfl⟩

theorem stepBytes_jmpRel32 (disp : Nat) (m : Machine) :
    stepBytes (jmpRel32 disp) m =
      some { m with rip := branchTarget m.rip 5 (disp % 4294967296) } := by
  have hdec : decode (jmpRel32 disp) =
      some (.jmpRel32 (disp % 4294967296), []) := by
    simpa using decode_jmpRel32 disp []
  simp [stepBytes, hdec, stepInstr]

theorem stepBytes_callRel32 (disp : Nat) (m : Machine) :
    stepBytes (callRel32 disp) m =
      some { m with
        regs := setReg m.regs rsp (getReg m.regs rsp - 8#64)
        mem := write64 m.mem (getReg m.regs rsp - 8#64).toNat
          (BitVec.ofNat 64 (m.rip + 5))
        rip := branchTarget m.rip 5 (disp % 4294967296) } := by
  have hdec : decode (callRel32 disp) =
      some (.callRel32 (disp % 4294967296), []) := by
    simpa using decode_callRel32 disp []
  simp [stepBytes, hdec, stepInstr]

theorem callRel32_semantics (disp : Nat) (m : Machine) :
    ∃ m', stepBytes (callRel32 disp) m = some m' ∧
      getReg m'.regs rsp = getReg m.regs rsp - 8#64 ∧
      read64 m'.mem (getReg m'.regs rsp).toNat = BitVec.ofNat 64 (m.rip + 5) ∧
      m'.rip = branchTarget m.rip 5 (disp % 4294967296) := by
  let sp := getReg m.regs rsp
  let sp' := sp - 8#64
  let m' : Machine :=
    { m with
      regs := setReg m.regs rsp sp'
      mem := write64 m.mem sp'.toNat (BitVec.ofNat 64 (m.rip + 5))
      rip := branchTarget m.rip 5 (disp % 4294967296) }
  refine ⟨m', stepBytes_callRel32 disp m, ?_, ?_, rfl⟩
  · exact getReg_setReg_same m.regs rsp sp'
  · simp [m', sp', getReg_setReg_same, read64_write64]

theorem stepBytes_jccRel32 (c : Cond) (disp : Nat) (m : Machine) :
    stepBytes (jccRel32 c disp) m =
      some { m with
        rip := if evalCond c m.flags then
          branchTarget m.rip 6 (disp % 4294967296) else m.rip + 6 } := by
  have hdec : decode (jccRel32 c disp) =
      some (.jccRel32 c (disp % 4294967296), []) := by
    simpa using decode_jccRel32 c disp []
  simp [stepBytes, hdec, stepInstr]

/-! ## Composition examples -/

/-- Running an encoded `mov` then an encoded `add` computes the sum of the
    original destination and source in the destination register. -/
theorem compose_movRR_aluRR_add (tmp dst src : Reg) (m : Machine)
    (htmp : tmp ≠ rsp) (htmpd : tmp ≠ dst) (hdstrsp : dst ≠ rsp) :
    ∃ m1 m2,
      stepBytes (movRR tmp src) m = some m1 ∧
      stepBytes (aluRR .add dst tmp) m1 = some m2 ∧
      getReg m2.regs dst = getReg m.regs dst + getReg m.regs src ∧
      getReg m2.regs rsp = getReg m.regs rsp ∧
      m2.rip = m.rip + 6 := by
  let tmpVal := getReg m.regs src
  let m1 : Machine :=
    { m with regs := setReg m.regs tmp tmpVal, rip := m.rip + 3 }
  let a := getReg m1.regs dst
  let b := getReg m1.regs tmp
  let m2 : Machine :=
    { m1 with
      regs := setReg m1.regs dst (a + b)
      flags := addFlags a b (a + b)
      rip := m1.rip + 3 }
  have hstep1 : stepBytes (movRR tmp src) m = some m1 := by
    simp [m1, tmpVal, stepBytes_movRR]
  have hdstm1 : getReg m1.regs dst = getReg m.regs dst :=
    getReg_setReg_ne m.regs tmp dst tmpVal (fun h => htmpd h.symm)
  have hsrcm1 : getReg m1.regs tmp = getReg m.regs src :=
    getReg_setReg_same m.regs tmp (getReg m.regs src)
  have hstep2 : stepBytes (aluRR .add dst tmp) m1 = some m2 := by
    simp [m2, a, b, stepBytes_aluRR_add]
  refine ⟨m1, m2, hstep1, hstep2, ?_, ?_, ?_⟩
  · show getReg (setReg m1.regs dst (getReg m1.regs dst + getReg m1.regs tmp)) dst =
      getReg m.regs dst + getReg m.regs src
    rw [getReg_setReg_same, hdstm1, hsrcm1]
  · have hdst : getReg m2.regs rsp = getReg m1.regs rsp :=
      getReg_setReg_ne m1.regs dst rsp (getReg m1.regs dst + getReg m1.regs tmp)
        (fun h => hdstrsp h.symm)
    have htmp' : getReg m1.regs rsp = getReg m.regs rsp :=
      getReg_setReg_ne m.regs tmp rsp tmpVal (fun h => htmp h.symm)
    rw [hdst, htmp']
  · show m1.rip + 3 = m.rip + 6
    simp [m1]

/-! ## Semantics of the additional lowering instructions -/

theorem stepBytes_imulRR (dst src : Reg) (m : Machine) :
    stepBytes (imulRR dst src) m =
      some { m with
        regs := setReg m.regs dst
          (getReg m.regs dst * getReg m.regs src)
        flags := mulFlags (getReg m.regs dst) (getReg m.regs src)
          (getReg m.regs dst * getReg m.regs src)
        rip := m.rip + 4 } := by
  have hdec : decode (imulRR dst src) = some (.imulRR dst src, []) := by
    simpa using decode_imulRR dst src []
  simp [stepBytes, hdec, stepInstr]

theorem stepBytes_movLoadMem (dst base : Reg) (disp : Nat) (m : Machine)
    (hbase : base.num % 8 ≠ 4) :
    stepBytes (movLoadMem dst base disp) m =
      some { m with
        regs := setReg m.regs dst
          (read64 m.mem (memAddr m base (disp % 4294967296)))
        rip := m.rip + 7 } := by
  have hdec : decode (movLoadMem dst base disp) =
      some (.movLoadMem dst base (disp % 4294967296), []) := by
    simpa using decode_movLoadMem dst base disp [] hbase
  simp [stepBytes, hdec, stepInstr, memAddr]

theorem stepBytes_movStoreMem (base src : Reg) (disp : Nat) (m : Machine)
    (hbase : base.num % 8 ≠ 4) :
    stepBytes (movStoreMem base src disp) m =
      some { m with
        mem := write64 m.mem (memAddr m base (disp % 4294967296))
          (getReg m.regs src)
        rip := m.rip + 7 } := by
  have hdec : decode (movStoreMem base src disp) =
      some (.movStoreMem base src (disp % 4294967296), []) := by
    simpa using decode_movStoreMem base src disp [] hbase
  simp [stepBytes, hdec, stepInstr, memAddr]

theorem stepBytes_setccAL (c : Cond) (m : Machine) :
    stepBytes (setccAL c) m =
      some { m with
        regs := setReg m.regs rax
          (setLow8 (getReg m.regs rax)
            (if evalCond c m.flags then 1#8 else 0#8))
        rip := m.rip + 3 } := by
  have hdec : decode (setccAL c) = some (.setccAL c, []) := by
    simpa using decode_setccAL c []
  simp [stepBytes, hdec, stepInstr]

theorem stepBytes_movzxRaxAl (m : Machine) :
    stepBytes movzxRaxAl m =
      some { m with
        regs := setReg m.regs rax
          (BitVec.ofNat 64 (low8 (getReg m.regs rax)).toNat)
        rip := m.rip + 4 } := by
  have hdec : decode movzxRaxAl = some (.movzxRaxAl, []) := by
    simpa using decode_movzxRaxAl []
  simp [stepBytes, hdec, stepInstr]

theorem stepBytes_cqo (m : Machine) :
    stepBytes cqo m =
      some { m with
        regs := setReg m.regs rdx
          (if signBit (getReg m.regs rax) then
            BitVec.ofNat 64 18446744073709551615 else 0#64)
        rip := m.rip + 2 } := by
  have hdec : decode cqo = some (.cqo, []) := by
    simpa using decode_cqo []
  simp [stepBytes, hdec, stepInstr]

theorem stepBytes_divR (r : Reg) (m : Machine) :
    stepBytes (divR r) m =
      (let dividend : Nat :=
        (getReg m.regs rdx).toNat * 18446744073709551616 +
          (getReg m.regs rax).toNat
       let divisor := (getReg m.regs r).toNat
       if divisor = 0 then none
       else
         let q := dividend / divisor
         let rem := dividend % divisor
         if q ≥ 18446744073709551616 then none
         else
           let regs := setReg (setReg m.regs rax (BitVec.ofNat 64 q))
             rdx (BitVec.ofNat 64 rem)
           some { m with regs := regs, rip := m.rip + 3 }) := by
  have hdec : decode (divR r) = some (.divR r, []) := by
    simpa using decode_divR r []
  simp [stepBytes, hdec, stepInstr]

theorem stepBytes_idivR (r : Reg) (m : Machine) :
    stepBytes (idivR r) m =
      (let divisor : Int := (getReg m.regs r).toInt
       if divisor = 0 then none
       else
         let dividend := signed128 (getReg m.regs rdx) (getReg m.regs rax)
         let q := intTruncDiv dividend divisor
         let rem := intTruncRem dividend divisor
         if fitsSigned64 q then
           let regs := setReg (setReg m.regs rax (BitVec.ofInt 64 q))
             rdx (BitVec.ofInt 64 rem)
           some { m with regs := regs, rip := m.rip + 3 }
         else none) := by
  have hdec : decode (idivR r) = some (.idivR r, []) := by
    simpa using decode_idivR r []
  simp [stepBytes, hdec, stepInstr]

theorem stepBytes_ud2 (m : Machine) :
    stepBytes ud2 m = none := by
  have hdec : decode ud2 = some (.ud2, []) := by
    simpa using decode_ud2 []
  simp [stepBytes, hdec, stepInstr]

end Lore.X64Semantics
