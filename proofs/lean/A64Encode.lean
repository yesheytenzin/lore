import Std

namespace Lore.A64Encode

/-- AArch64 general-purpose register number (0..31; 31 is XZR/SP context-dependent). -/
structure Reg where
  num : Nat
  h : num < 32
  deriving Repr, DecidableEq

def x0 : Reg := ⟨0, by decide⟩
def x1 : Reg := ⟨1, by decide⟩
def x2 : Reg := ⟨2, by decide⟩
def x3 : Reg := ⟨3, by decide⟩
def x4 : Reg := ⟨4, by decide⟩
def x5 : Reg := ⟨5, by decide⟩
def x6 : Reg := ⟨6, by decide⟩
def x7 : Reg := ⟨7, by decide⟩
def x8 : Reg := ⟨8, by decide⟩
def x9 : Reg := ⟨9, by decide⟩
def x10 : Reg := ⟨10, by decide⟩
def x11 : Reg := ⟨11, by decide⟩
def x12 : Reg := ⟨12, by decide⟩
def x13 : Reg := ⟨13, by decide⟩
def x14 : Reg := ⟨14, by decide⟩
def x15 : Reg := ⟨15, by decide⟩
def x16 : Reg := ⟨16, by decide⟩
def x17 : Reg := ⟨17, by decide⟩
def x18 : Reg := ⟨18, by decide⟩
def x19 : Reg := ⟨19, by decide⟩
def x20 : Reg := ⟨20, by decide⟩
def x21 : Reg := ⟨21, by decide⟩
def x29 : Reg := ⟨29, by decide⟩
def x30 : Reg := ⟨30, by decide⟩
def xzr : Reg := ⟨31, by decide⟩

/-- Conditional branch condition codes. -/
inductive Cond where
  | eq | ne | cs | cc | mi | pl | vs | vc
  | hi | ls | ge | lt | gt | le
  deriving DecidableEq, Repr, Inhabited

def condCode : Cond → Nat
  | .eq => 0 | .ne => 1 | .cs => 2 | .cc => 3
  | .mi => 4 | .pl => 5 | .vs => 6 | .vc => 7
  | .hi => 8 | .ls => 9 | .ge => 10 | .lt => 11
  | .gt => 12 | .le => 13

theorem condCode_lt (c : Cond) : condCode c < 16 := by
  cases c <;> decide

/-- Invert an AArch64 condition code (`eq` <-> `ne`, `lt` <-> `ge`, ...). -/
def invertCond : Cond → Cond
  | .eq => .ne | .ne => .eq
  | .cs => .cc | .cc => .cs
  | .mi => .pl | .pl => .mi
  | .vs => .vc | .vc => .vs
  | .hi => .ls | .ls => .hi
  | .ge => .lt | .lt => .ge
  | .gt => .le | .le => .gt

theorem invertCond_involutive (c : Cond) : invertCond (invertCond c) = c := by
  cases c <;> rfl

/-- A 32-bit instruction word, represented as Nat by specification. -/
def IsWord (n : Nat) : Prop := n < 4294967296

abbrev WordBytes := List Nat

def allBytes (xs : WordBytes) : Prop := ∀ b ∈ xs, b < 256
def size (xs : WordBytes) : Nat := xs.length

theorem allBytes_cons_of (b : Nat) (xs : WordBytes) :
    allBytes (b :: xs) ↔ b < 256 ∧ allBytes xs := by
  constructor
  · intro h
    constructor
    · apply h; simp
    · intro x hx; apply h; simp [hx]
  · rintro ⟨hb, hxs⟩ x hx
    simp at hx
    rcases hx with rfl | hx
    · exact hb
    · exact hxs x hx

/-- Little-endian 4-byte encoding of an AArch64 instruction word. -/
def wordBytes (w : Nat) : WordBytes :=
  [w % 256, (w / 256) % 256, (w / 65536) % 256, (w / 16777216) % 256]

theorem wordBytes_allBytes (w : Nat) : allBytes (wordBytes w) := by
  unfold wordBytes
  rw [allBytes_cons_of, allBytes_cons_of, allBytes_cons_of, allBytes_cons_of]
  refine ⟨?_, ?_, ?_, ?_, by simp [allBytes]⟩ <;>
    exact Nat.mod_lt _ (by decide)

theorem wordBytes_size (w : Nat) : size (wordBytes w) = 4 := by
  simp [size, wordBytes]

/-- `movz xd, #imm16, lsl #(hw*16)` (64-bit). -/
def movzX (rd : Reg) (imm16 : Nat) (hw : Nat) : Nat :=
  3531603968 + (hw % 4) * 2097152 + (imm16 % 65536) * 32 + rd.num

theorem movzX_isWord (rd : Reg) (imm16 : Nat) (hw : Nat) :
    IsWord (movzX rd imm16 hw) := by
  unfold IsWord movzX
  have hw' : hw % 4 < 4 := Nat.mod_lt _ (by decide)
  have hi : imm16 % 65536 < 65536 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

/-- `movk xd, #imm16, lsl #(hw*16)` (64-bit). -/
def movkX (rd : Reg) (imm16 : Nat) (hw : Nat) : Nat :=
  4068474880 + (hw % 4) * 2097152 + (imm16 % 65536) * 32 + rd.num

theorem movkX_isWord (rd : Reg) (imm16 : Nat) (hw : Nat) :
    IsWord (movkX rd imm16 hw) := by
  unfold IsWord movkX
  have hw' : hw % 4 < 4 := Nat.mod_lt _ (by decide)
  have hi : imm16 % 65536 < 65536 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

/-- `mov xd, xm` encoded as `orr xd, xzr, xm`. -/
def movX (rd rm : Reg) : Nat :=
  2852127712 + rm.num * 65536 + rd.num

theorem movX_isWord (rd rm : Reg) : IsWord (movX rd rm) := by
  unfold IsWord movX
  have hd := rd.h
  have hm := rm.h
  omega

/-- `add xd, xn, #imm12`. -/
def addImmX (rd rn : Reg) (imm12 : Nat) : Nat :=
  2432696320 + (imm12 % 4096) * 1024 + rn.num * 32 + rd.num

theorem addImmX_isWord (rd rn : Reg) (imm12 : Nat) :
    IsWord (addImmX rd rn imm12) := by
  unfold IsWord addImmX
  have hi : imm12 % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have hd := rd.h
  have hn := rn.h
  omega

/-- `sub xd, xn, #imm12`. -/
def subImmX (rd rn : Reg) (imm12 : Nat) : Nat :=
  3506438144 + (imm12 % 4096) * 1024 + rn.num * 32 + rd.num

theorem subImmX_isWord (rd rn : Reg) (imm12 : Nat) :
    IsWord (subImmX rd rn imm12) := by
  unfold IsWord subImmX
  have hi : imm12 % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have hd := rd.h
  have hn := rn.h
  omega

/-- `add xd, xn, xm` (shifted-register add, LSL #0). -/
def addRegX (rd rn rm : Reg) : Nat :=
  2332033024 + rm.num * 65536 + rn.num * 32 + rd.num

theorem addRegX_isWord (rd rn rm : Reg) : IsWord (addRegX rd rn rm) := by
  unfold IsWord addRegX
  have hd := rd.h
  have hn := rn.h
  have hm := rm.h
  omega

/-- `sub xd, xn, xm` (shifted-register subtract, LSL #0). -/
def subRegX (rd rn rm : Reg) : Nat :=
  3405774848 + rm.num * 65536 + rn.num * 32 + rd.num

theorem subRegX_isWord (rd rn rm : Reg) : IsWord (subRegX rd rn rm) := by
  unfold IsWord subRegX
  have hd := rd.h
  have hn := rn.h
  have hm := rm.h
  omega

/-- `and xd, xn, xm` (shifted-register logical, LSL #0). -/
def andRegX (rd rn rm : Reg) : Nat :=
  2315255808 + rm.num * 65536 + rn.num * 32 + rd.num

theorem andRegX_isWord (rd rn rm : Reg) : IsWord (andRegX rd rn rm) := by
  unfold IsWord andRegX
  have hd := rd.h
  have hn := rn.h
  have hm := rm.h
  omega

/-- `orr xd, xn, xm` (shifted-register logical, LSL #0). -/
def orrRegX (rd rn rm : Reg) : Nat :=
  2852126720 + rm.num * 65536 + rn.num * 32 + rd.num

theorem orrRegX_isWord (rd rn rm : Reg) : IsWord (orrRegX rd rn rm) := by
  unfold IsWord orrRegX
  have hd := rd.h
  have hn := rn.h
  have hm := rm.h
  omega

/-- `eor xd, xn, xm` (shifted-register logical, LSL #0). -/
def eorRegX (rd rn rm : Reg) : Nat :=
  3388997632 + rm.num * 65536 + rn.num * 32 + rd.num

theorem eorRegX_isWord (rd rn rm : Reg) : IsWord (eorRegX rd rn rm) := by
  unfold IsWord eorRegX
  have hd := rd.h
  have hn := rn.h
  have hm := rm.h
  omega

/-- `ldr xt, [xn, #(off mod 32768)]` (unsigned-offset 64-bit load, scaled by 8). -/
def ldrXImm (rt rn : Reg) (off : Nat) : Nat :=
  4181721088 + ((off / 8) % 4096) * 1024 + rn.num * 32 + rt.num

theorem ldrXImm_isWord (rt rn : Reg) (off : Nat) : IsWord (ldrXImm rt rn off) := by
  unfold IsWord ldrXImm
  have hi : (off / 8) % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have ht := rt.h
  have hn := rn.h
  omega

/-- `str xt, [xn, #(off mod 32768)]` (unsigned-offset 64-bit store, scaled by 8). -/
def strXImm (rt rn : Reg) (off : Nat) : Nat :=
  4177526784 + ((off / 8) % 4096) * 1024 + rn.num * 32 + rt.num

theorem strXImm_isWord (rt rn : Reg) (off : Nat) : IsWord (strXImm rt rn off) := by
  unfold IsWord strXImm
  have hi : (off / 8) % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have ht := rt.h
  have hn := rn.h
  omega

/-- Unconditional branch `b label` with signed imm26 relative offset. -/
private def maskBits (v mod : Int) : Nat :=
  Int.toNat (((v % mod) + mod) % mod)

/-- Unconditional branch `b label` with signed imm26 relative offset. -/
def bRel (disp : Int) : Nat :=
  335544320 + maskBits (disp / 4) 67108864

/-- `bl label`. -/
def blRel (disp : Int) : Nat :=
  2483027968 + maskBits (disp / 4) 67108864

/-- `b.cond label` with signed imm19 relative offset. -/
def bCondRel (cond : Cond) (disp : Int) : Nat :=
  1409286144 + maskBits (disp / 4) 524288 * 32 + condCode cond

/-- `ret` (returns to X30). -/
def ret : Nat := 3596551104

theorem ret_isWord : IsWord ret := by simp [IsWord, ret]

/-- `svc #imm16` (syscall). -/
def svc (imm16 : Nat) : Nat :=
  3556769793 + (imm16 % 65536) * 32

theorem svc_isWord (imm16 : Nat) : IsWord (svc imm16) := by
  unfold IsWord svc
  have hi : imm16 % 65536 < 65536 := Nat.mod_lt _ (by decide)
  omega

/-- `adds xd, xn, xm` (shifted-register add setting NZCV). -/
def addsRegX (rd rn rm : Reg) : Nat :=
  2868903936 + rm.num * 65536 + rn.num * 32 + rd.num

theorem addsRegX_isWord (rd rn rm : Reg) : IsWord (addsRegX rd rn rm) := by
  unfold IsWord addsRegX
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  omega

/-- `subs xd, xn, xm` (shifted-register subtract setting NZCV). -/
def subsRegX (rd rn rm : Reg) : Nat :=
  3942645760 + rm.num * 65536 + rn.num * 32 + rd.num

theorem subsRegX_isWord (rd rn rm : Reg) : IsWord (subsRegX rd rn rm) := by
  unfold IsWord subsRegX
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  omega

/-- `mul xd, xn, xm` (encoded as `madd xd, xn, xm, xzr`). -/
def mulX (rd rn rm : Reg) : Nat :=
  2600500224 + rm.num * 65536 + rn.num * 32 + rd.num

theorem mulX_isWord (rd rn rm : Reg) : IsWord (mulX rd rn rm) := by
  unfold IsWord mulX
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  omega

/-- `msub xd, xn, xm, xa` (`xd = xa - xn * xm`). -/
def msubX (rd rn rm ra : Reg) : Nat :=
  2600501248 + rm.num * 65536 + ra.num * 1024 + rn.num * 32 + rd.num

theorem msubX_isWord (rd rn rm ra : Reg) : IsWord (msubX rd rn rm ra) := by
  unfold IsWord msubX
  have hd := rd.h; have hn := rn.h; have hm := rm.h; have ha := ra.h
  omega

/-- `smulh xd, xn, xm` (signed high 64 bits of the 128-bit product). -/
def smulhX (rd rn rm : Reg) : Nat :=
  2604694528 + rm.num * 65536 + rn.num * 32 + rd.num

theorem smulhX_isWord (rd rn rm : Reg) : IsWord (smulhX rd rn rm) := by
  unfold IsWord smulhX
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  omega

/-- `udiv xd, xn, xm` (unsigned divide; N/A divisor in hardware, guarded). -/
def udivX (rd rn rm : Reg) : Nat :=
  2596276224 + rm.num * 65536 + rn.num * 32 + rd.num

theorem udivX_isWord (rd rn rm : Reg) : IsWord (udivX rd rn rm) := by
  unfold IsWord udivX
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  omega

/-- `sdiv xd, xn, xm` (signed divide; guarded against zero and min divided by -1). -/
def sdivX (rd rn rm : Reg) : Nat :=
  2596277248 + rm.num * 65536 + rn.num * 32 + rd.num

theorem sdivX_isWord (rd rn rm : Reg) : IsWord (sdivX rd rn rm) := by
  unfold IsWord sdivX
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  omega

/-- `csel xd, xn, xm, cond` (conditional select). -/
def cselX (rd rn rm : Reg) (cond : Cond) : Nat :=
  2592079872 + rm.num * 65536 + condCode cond * 4096 + rn.num * 32 + rd.num

theorem cselX_isWord (rd rn rm : Reg) (cond : Cond) :
    IsWord (cselX rd rn rm cond) := by
  unfold IsWord cselX
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  have hc := condCode_lt cond
  omega

/-- `csinc xd, xn, xm, cond` (conditional select, incrementing else branch). -/
def csincX (rd rn rm : Reg) (cond : Cond) : Nat :=
  2592080896 + rm.num * 65536 + condCode cond * 4096 + rn.num * 32 + rd.num

theorem csincX_isWord (rd rn rm : Reg) (cond : Cond) :
    IsWord (csincX rd rn rm cond) := by
  unfold IsWord csincX
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  have hc := condCode_lt cond
  omega

/-- `cset xd, cond` (alias of `csinc xd, xzr, xzr, invert cond`). -/
def csetX (rd : Reg) (cond : Cond) : Nat :=
  csincX rd xzr xzr (invertCond cond)

theorem csetX_isWord (rd : Reg) (cond : Cond) : IsWord (csetX rd cond) :=
  csincX_isWord rd xzr xzr (invertCond cond)

/-- `asr xd, xn, #63` (arithmetic shift right by 63; sign extension). -/
def asr63X (rd rn : Reg) : Nat :=
  2474638336 + rn.num * 32 + rd.num

theorem asr63X_isWord (rd rn : Reg) : IsWord (asr63X rd rn) := by
  unfold IsWord asr63X
  have hd := rd.h; have hn := rn.h
  omega

/-- `udf #0` (permanent undefined instruction used as explicit trap). -/
def udf : Nat := 0

theorem udf_isWord : IsWord udf := by unfold IsWord udf; decide

private theorem maskBits_lt (v m : Int) (hm : 0 < m) :
    maskBits v m < Int.toNat m := by
  unfold maskBits
  have hnonneg : 0 ≤ ((v % m) + m) % m :=
    Int.emod_nonneg _ (by omega)
  have hlt : ((v % m) + m) % m < m :=
    Int.emod_lt_of_pos _ hm
  rw [Int.toNat_lt hnonneg, Int.toNat_of_nonneg (by omega : 0 ≤ m)]
  exact hlt

theorem bRel_isWord (disp : Int) : IsWord (bRel disp) := by
  unfold IsWord bRel
  have hm : maskBits (disp / 4) 67108864 < 67108864 := by
    simpa using maskBits_lt (disp / 4) 67108864 (by decide)
  omega

theorem blRel_isWord (disp : Int) : IsWord (blRel disp) := by
  unfold IsWord blRel
  have hm : maskBits (disp / 4) 67108864 < 67108864 := by
    simpa using maskBits_lt (disp / 4) 67108864 (by decide)
  omega

theorem bCondRel_isWord (c : Cond) (disp : Int) : IsWord (bCondRel c disp) := by
  unfold IsWord bCondRel
  have hm : maskBits (disp / 4) 524288 < 524288 := by
    simpa using maskBits_lt (disp / 4) 524288 (by decide)
  have hc := condCode_lt c
  omega

theorem bRel_top (disp : Int) : bRel disp / 67108864 = 5 := by
  unfold bRel
  have hm : maskBits (disp / 4) 67108864 < 67108864 := by
    simpa using maskBits_lt (disp / 4) 67108864 (by decide)
  omega

theorem blRel_top (disp : Int) : blRel disp / 67108864 = 37 := by
  unfold blRel
  have hm : maskBits (disp / 4) 67108864 < 67108864 := by
    simpa using maskBits_lt (disp / 4) 67108864 (by decide)
  omega

theorem bCondRel_top (c : Cond) (disp : Int) :
    bCondRel c disp / 16777216 = 84 := by
  unfold bCondRel
  have hm : maskBits (disp / 4) 524288 < 524288 := by
    simpa using maskBits_lt (disp / 4) 524288 (by decide)
  have hc := condCode_lt c
  omega

theorem bCondRel_mod16 (c : Cond) (disp : Int) :
    bCondRel c disp % 16 = condCode c := by
  unfold bCondRel
  have hc := condCode_lt c
  omega

/-- The canonical `b.cond +4` word used by internal trap guards encodes
    imm19 = 1, so the modelled target is `pc + 4 + 4`. -/
theorem bCondRel_imm_one (c : Cond) :
    (bCondRel c 4 / 32) % 524288 = 1 := by
  unfold bCondRel
  have hc := condCode_lt c
  have hm : maskBits (4 / 4) 524288 = 1 := by unfold maskBits; decide
  rw [hm]
  omega

/-- Concrete well-formedness corollaries: each encoded word is < 2^32 and
    serializes to exactly four byte values. -/
theorem movzX_bytes (rd : Reg) (imm16 hw : Nat) :
    IsWord (movzX rd imm16 hw) ∧ size (wordBytes (movzX rd imm16 hw)) = 4 :=
  ⟨movzX_isWord rd imm16 hw, wordBytes_size _⟩

theorem ldrXImm_bytes (rt rn : Reg) (off : Nat) :
    IsWord (ldrXImm rt rn off) ∧ allBytes (wordBytes (ldrXImm rt rn off)) :=
  ⟨ldrXImm_isWord rt rn off, wordBytes_allBytes _⟩

end Lore.A64Encode

open Lore.A64Encode

#guard movzX x1 0x1234 1 == 0xD2A24681
#guard movkX x2 0xabcd 2 == 0xF2D579A2
#guard movX x3 x4 == 0xAA0403E3
#guard addImmX x5 x6 42 == 0x9100A8C5
#guard subImmX x7 x8 7 == 0xD1001D07
#guard addRegX x9 x10 x11 == 0x8B0B0149
#guard subRegX x12 x13 x14 == 0xCB0E01AC
#guard andRegX x15 x0 x1 == 0x8A01000F
#guard orrRegX x12 x0 x1 == 0xAA01000C
#guard eorRegX x9 x10 x11 == 0xCA0B0149
#guard ldrXImm x2 x3 16 == 0xF9400862
#guard strXImm x2 x3 24 == 0xF9000C62
#guard bRel 16 == 0x14000004
#guard blRel 16 == 0x94000004
#guard bCondRel .eq 16 == 0x54000080
#guard ret == 0xD65F03C0
#guard svc 0 == 0xD4000001
#guard addsRegX x2 x0 x1 == 0xAB010002
#guard subsRegX xzr x1 xzr == 0xEB1F003F
#guard mulX x2 x0 x1 == 0x9B017C02
#guard msubX x2 x2 x1 x0 == 0x9B018042
#guard smulhX x3 x0 x1 == 0x9B417C03
#guard udivX x2 x0 x1 == 0x9AC10802
#guard sdivX x2 x0 x1 == 0x9AC10C02
#guard cselX x2 x0 x1 .eq == 0x9A810002
#guard csincX x2 xzr xzr .ne == 0x9A9F17E2
#guard csetX x2 .eq == 0x9A9F17E2
#guard asr63X x4 x2 == 0x937FFC44
#guard udf == 0
