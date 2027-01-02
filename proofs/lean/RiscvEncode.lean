import Std

namespace Lore.RiscvEncode

/-- RISC-V general-purpose register number (x0..x31). -/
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
def x10 : Reg := ⟨10, by decide⟩
def x11 : Reg := ⟨11, by decide⟩
def x12 : Reg := ⟨12, by decide⟩
def ra : Reg := ⟨1, by decide⟩
def sp : Reg := ⟨2, by decide⟩
def t0 : Reg := ⟨5, by decide⟩
def a0 : Reg := ⟨10, by decide⟩
def a1 : Reg := ⟨11, by decide⟩
def a2 : Reg := ⟨12, by decide⟩

/-- A 32-bit RISC-V instruction word, represented as Nat by specification. -/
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

theorem allBytes_append {xs ys : WordBytes} (hx : allBytes xs) (hy : allBytes ys) :
    allBytes (xs ++ ys) := by
  intro b hb
  simp at hb
  rcases hb with h | h
  · exact hx b h
  · exact hy b h

/-- Little-endian 4-byte serialization of a RISC-V instruction word. -/
def wordBytes (w : Nat) : WordBytes :=
  [w % 256, (w / 256) % 256, (w / 65536) % 256, (w / 16777216) % 256]

theorem wordBytes_allBytes (w : Nat) : allBytes (wordBytes w) := by
  unfold wordBytes
  rw [allBytes_cons_of, allBytes_cons_of, allBytes_cons_of, allBytes_cons_of]
  refine ⟨?_, ?_, ?_, ?_, by simp [allBytes]⟩ <;>
    exact Nat.mod_lt _ (by decide)

theorem wordBytes_size (w : Nat) : size (wordBytes w) = 4 := by
  simp [size, wordBytes]

/-- Base opcodes. -/
def opRType : Nat := 51      -- 0x33
def opILoad : Nat := 3       -- 0x03
def opIAlu : Nat := 19       -- 0x13
def opSStore : Nat := 35     -- 0x23
def opBranch : Nat := 99     -- 0x63
def opJalr : Nat := 103      -- 0x67
def opJal : Nat := 111       -- 0x6F
def opLui : Nat := 55        -- 0x37
def opAuipc : Nat := 23      -- 0x17
def opSystem : Nat := 115    -- 0x73

/-- R-type: funct7 | rs2 | rs1 | funct3 | rd | opcode. -/
def encodeR (funct7 : Nat) (rs2 rs1 funct3 : Nat) (rd : Reg) (opcode : Nat) : Nat :=
  (funct7 % 128) * 33554432 + (rs2 % 32) * 1048576 + (rs1 % 32) * 32768 +
    (funct3 % 8) * 4096 + rd.num * 128 + opcode % 128

theorem encodeR_isWord (funct7 rs2 rs1 funct3 : Nat) (rd : Reg) (opcode : Nat)
    (hop : opcode % 128 < 128) : IsWord (encodeR funct7 rs2 rs1 funct3 rd opcode) := by
  unfold IsWord encodeR
  have h7 : funct7 % 128 < 128 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : funct3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

/-- R-type ALU ops. -/
def add (rd rs1 rs2 : Reg) : Nat := encodeR 0 rs2.num rs1.num 0 rd opRType
def sub (rd rs1 rs2 : Reg) : Nat := encodeR 32 rs2.num rs1.num 0 rd opRType
def and_ (rd rs1 rs2 : Reg) : Nat := encodeR 0 rs2.num rs1.num 7 rd opRType
def or_ (rd rs1 rs2 : Reg) : Nat := encodeR 0 rs2.num rs1.num 6 rd opRType
def xor_ (rd rs1 rs2 : Reg) : Nat := encodeR 0 rs2.num rs1.num 4 rd opRType
def sll (rd rs1 rs2 : Reg) : Nat := encodeR 0 rs2.num rs1.num 1 rd opRType
def srl (rd rs1 rs2 : Reg) : Nat := encodeR 0 rs2.num rs1.num 5 rd opRType
def sra (rd rs1 rs2 : Reg) : Nat := encodeR 32 rs2.num rs1.num 5 rd opRType
def slt (rd rs1 rs2 : Reg) : Nat := encodeR 0 rs2.num rs1.num 2 rd opRType
def sltu (rd rs1 rs2 : Reg) : Nat := encodeR 0 rs2.num rs1.num 3 rd opRType

/-- RV64M multiply/divide/remainder extension words (`funct7 = 0000001`).
    These are used by the bounded lowering slice for `mul`/`div`/`mod`; the
    rest of the encoder remains RV64I base instructions. -/
def mul (rd rs1 rs2 : Reg) : Nat := encodeR 1 rs2.num rs1.num 0 rd opRType
def mulh (rd rs1 rs2 : Reg) : Nat := encodeR 1 rs2.num rs1.num 1 rd opRType
def mulhsu (rd rs1 rs2 : Reg) : Nat := encodeR 1 rs2.num rs1.num 2 rd opRType
def mulhu (rd rs1 rs2 : Reg) : Nat := encodeR 1 rs2.num rs1.num 3 rd opRType
def div (rd rs1 rs2 : Reg) : Nat := encodeR 1 rs2.num rs1.num 4 rd opRType
def divu (rd rs1 rs2 : Reg) : Nat := encodeR 1 rs2.num rs1.num 5 rd opRType
def rem (rd rs1 rs2 : Reg) : Nat := encodeR 1 rs2.num rs1.num 6 rd opRType
def remu (rd rs1 rs2 : Reg) : Nat := encodeR 1 rs2.num rs1.num 7 rd opRType

/-- I-type: imm[11:0] | rs1 | funct3 | rd | opcode. -/
def encodeI (imm12 : Nat) (rs1 funct3 : Nat) (rd : Reg) (opcode : Nat) : Nat :=
  (imm12 % 4096) * 1048576 + (rs1 % 32) * 32768 + (funct3 % 8) * 4096 +
    rd.num * 128 + opcode % 128

theorem encodeI_isWord (imm12 rs1 funct3 : Nat) (rd : Reg) (opcode : Nat)
    (hop : opcode % 128 < 128) : IsWord (encodeI imm12 rs1 funct3 rd opcode) := by
  unfold IsWord encodeI
  have hi : imm12 % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : funct3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

def addi (rd rs1 : Reg) (imm : Nat) : Nat := encodeI imm rs1.num 0 rd opIAlu
def xori (rd rs1 : Reg) (imm : Nat) : Nat := encodeI imm rs1.num 4 rd opIAlu
def ori (rd rs1 : Reg) (imm : Nat) : Nat := encodeI imm rs1.num 6 rd opIAlu
def andi (rd rs1 : Reg) (imm : Nat) : Nat := encodeI imm rs1.num 7 rd opIAlu
/-- RV64I logical shift left by immediate (`shamt[5:0]`). -/
def slli (rd rs1 : Reg) (shamt : Nat) : Nat :=
  encodeI (shamt % 64) rs1.num 1 rd opIAlu
/-- RV64I logical shift right by immediate (`shamt[5:0]`). -/
def srli (rd rs1 : Reg) (shamt : Nat) : Nat :=
  encodeI (shamt % 64) rs1.num 5 rd opIAlu
/-- RV64I arithmetic shift right by immediate: `funct6 = 010000`,
    `shamt[5:0]`; bit 10 of the 12-bit I-immediate is set (`+1024`). -/
def srai (rd rs1 : Reg) (shamt : Nat) : Nat :=
  encodeI (1024 + shamt % 64) rs1.num 5 rd opIAlu
/-- RV64I loads use the 12-bit immediate as a byte offset (sign-extended). -/
def lb (rd rs1 : Reg) (off : Nat) : Nat := encodeI off rs1.num 0 rd opILoad
def lh (rd rs1 : Reg) (off : Nat) : Nat := encodeI off rs1.num 1 rd opILoad
def lw (rd rs1 : Reg) (off : Nat) : Nat := encodeI off rs1.num 2 rd opILoad
def ld (rd rs1 : Reg) (off : Nat) : Nat := encodeI off rs1.num 3 rd opILoad
def lbu (rd rs1 : Reg) (off : Nat) : Nat := encodeI off rs1.num 4 rd opILoad
def lhu (rd rs1 : Reg) (off : Nat) : Nat := encodeI off rs1.num 5 rd opILoad
def lwu (rd rs1 : Reg) (off : Nat) : Nat := encodeI off rs1.num 6 rd opILoad
def jalr (rd rs1 : Reg) (imm : Nat) : Nat := encodeI imm rs1.num 0 rd opJalr

/-- S-type: imm[11:5] | rs2 | rs1 | funct3 | imm[4:0] | opcode. -/
def encodeS (imm12 rs2 rs1 funct3 : Nat) (opcode : Nat) : Nat :=
  ((imm12 / 32) % 128) * 33554432 + (rs2 % 32) * 1048576 + (rs1 % 32) * 32768 +
    (funct3 % 8) * 4096 + (imm12 % 32) * 128 + opcode % 128

theorem encodeS_isWord (imm12 rs2 rs1 funct3 : Nat) (opcode : Nat)
    (hop : opcode % 128 < 128) : IsWord (encodeS imm12 rs2 rs1 funct3 opcode) := by
  unfold IsWord encodeS
  have hi5 : (imm12 / 32) % 128 < 128 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : funct3 % 8 < 8 := Nat.mod_lt _ (by decide)
  omega

/-- RV64I stores use the 12-bit immediate as a byte offset (sign-extended). -/
def sb (rs2 rs1 : Reg) (off : Nat) : Nat := encodeS off rs2.num rs1.num 0 opSStore
def sh (rs2 rs1 : Reg) (off : Nat) : Nat := encodeS off rs2.num rs1.num 1 opSStore
def sw (rs2 rs1 : Reg) (off : Nat) : Nat := encodeS off rs2.num rs1.num 2 opSStore
def sd (rs2 rs1 : Reg) (off : Nat) : Nat := encodeS off rs2.num rs1.num 3 opSStore

/-- B-type: imm[12] | imm[10:5] | rs2 | rs1 | funct3 | imm[4:1] | imm[11] | opcode. -/
def encodeB (imm13 rs2 rs1 funct3 : Nat) (opcode : Nat) : Nat :=
  ((imm13 / 4096) % 2) * 2147483648 +
    ((imm13 / 32) % 64) * 33554432 + (rs2 % 32) * 1048576 +
    (rs1 % 32) * 32768 + (funct3 % 8) * 4096 +
    ((imm13 / 2) % 16) * 256 + ((imm13 / 2048) % 2) * 128 + opcode % 128

theorem encodeB_isWord (imm13 rs2 rs1 funct3 : Nat) (opcode : Nat)
    (hop : opcode % 128 < 128) : IsWord (encodeB imm13 rs2 rs1 funct3 opcode) := by
  unfold IsWord encodeB
  have ha : (imm13 / 4096) % 2 < 2 := Nat.mod_lt _ (by decide)
  have hb : (imm13 / 32) % 64 < 64 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : funct3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hc : (imm13 / 2) % 16 < 16 := Nat.mod_lt _ (by decide)
  have hd : (imm13 / 2048) % 2 < 2 := Nat.mod_lt _ (by decide)
  omega

def beq (rs1 rs2 : Reg) (imm : Nat) : Nat := encodeB imm rs2.num rs1.num 0 opBranch
def bne (rs1 rs2 : Reg) (imm : Nat) : Nat := encodeB imm rs2.num rs1.num 1 opBranch
def blt (rs1 rs2 : Reg) (imm : Nat) : Nat := encodeB imm rs2.num rs1.num 4 opBranch
def bge (rs1 rs2 : Reg) (imm : Nat) : Nat := encodeB imm rs2.num rs1.num 5 opBranch
def bltu (rs1 rs2 : Reg) (imm : Nat) : Nat := encodeB imm rs2.num rs1.num 6 opBranch
def bgeu (rs1 rs2 : Reg) (imm : Nat) : Nat := encodeB imm rs2.num rs1.num 7 opBranch

/-- U-type: imm20 | rd | opcode. -/
def encodeU (imm20 : Nat) (rd : Reg) (opcode : Nat) : Nat :=
  (imm20 % 1048576) * 4096 + rd.num * 128 + opcode % 128

theorem encodeU_isWord (imm20 : Nat) (rd : Reg) (opcode : Nat)
    (hop : opcode % 128 < 128) : IsWord (encodeU imm20 rd opcode) := by
  unfold IsWord encodeU
  have hi : imm20 % 1048576 < 1048576 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

def lui (rd : Reg) (imm20 : Nat) : Nat := encodeU imm20 rd opLui
def auipc (rd : Reg) (imm20 : Nat) : Nat := encodeU imm20 rd opAuipc

/-- J-type: imm[20] | imm[10:1] | imm[11] | imm[19:12] | rd | opcode. -/
def encodeJ (imm21 : Nat) (rd : Reg) (opcode : Nat) : Nat :=
  ((imm21 / 1048576) % 2) * 2147483648 +
    ((imm21 / 2) % 1024) * 2097152 + ((imm21 / 2048) % 2) * 1048576 +
    ((imm21 / 4096) % 256) * 4096 + rd.num * 128 + opcode % 128

theorem encodeJ_isWord (imm21 : Nat) (rd : Reg) (opcode : Nat)
    (hop : opcode % 128 < 128) : IsWord (encodeJ imm21 rd opcode) := by
  unfold IsWord encodeJ
  have ha : (imm21 / 1048576) % 2 < 2 := Nat.mod_lt _ (by decide)
  have hb : (imm21 / 2) % 1024 < 1024 := Nat.mod_lt _ (by decide)
  have hc : (imm21 / 2048) % 2 < 2 := Nat.mod_lt _ (by decide)
  have hd : (imm21 / 4096) % 256 < 256 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

def jal (rd : Reg) (imm : Nat) : Nat := encodeJ imm rd opJal
def ecall : Nat := opSystem
def ebreak : Nat := encodeI 1 x0.num 0 x0 opSystem

theorem ecall_isWord : IsWord ecall := by simp [IsWord, ecall, opSystem]
theorem ebreak_isWord : IsWord ebreak :=
  encodeI_isWord 1 x0.num 0 x0 opSystem (by decide)

/-- Concrete word-bounds corollaries for representative instructions. -/
theorem add_isWord (rd rs1 rs2 : Reg) : IsWord (add rd rs1 rs2) :=
  encodeR_isWord 0 rs2.num rs1.num 0 rd opRType (by decide)

theorem mul_isWord (rd rs1 rs2 : Reg) : IsWord (mul rd rs1 rs2) :=
  encodeR_isWord 1 rs2.num rs1.num 0 rd opRType (by decide)

theorem div_isWord (rd rs1 rs2 : Reg) : IsWord (div rd rs1 rs2) :=
  encodeR_isWord 1 rs2.num rs1.num 4 rd opRType (by decide)

theorem divu_isWord (rd rs1 rs2 : Reg) : IsWord (divu rd rs1 rs2) :=
  encodeR_isWord 1 rs2.num rs1.num 5 rd opRType (by decide)

theorem rem_isWord (rd rs1 rs2 : Reg) : IsWord (rem rd rs1 rs2) :=
  encodeR_isWord 1 rs2.num rs1.num 6 rd opRType (by decide)

theorem remu_isWord (rd rs1 rs2 : Reg) : IsWord (remu rd rs1 rs2) :=
  encodeR_isWord 1 rs2.num rs1.num 7 rd opRType (by decide)

theorem addi_isWord (rd rs1 : Reg) (imm : Nat) : IsWord (addi rd rs1 imm) :=
  encodeI_isWord imm rs1.num 0 rd opIAlu (by decide)

theorem sd_isWord (rs2 rs1 : Reg) (off : Nat) : IsWord (sd rs2 rs1 off) :=
  encodeS_isWord off rs2.num rs1.num 3 opSStore (by decide)

theorem sb_isWord (rs2 rs1 : Reg) (off : Nat) : IsWord (sb rs2 rs1 off) :=
  encodeS_isWord off rs2.num rs1.num 0 opSStore (by decide)

theorem sh_isWord (rs2 rs1 : Reg) (off : Nat) : IsWord (sh rs2 rs1 off) :=
  encodeS_isWord off rs2.num rs1.num 1 opSStore (by decide)

theorem sw_isWord (rs2 rs1 : Reg) (off : Nat) : IsWord (sw rs2 rs1 off) :=
  encodeS_isWord off rs2.num rs1.num 2 opSStore (by decide)

theorem jal_isWord (rd : Reg) (imm : Nat) : IsWord (jal rd imm) :=
  encodeJ_isWord imm rd opJal (by decide)

theorem xori_isWord (rd rs1 : Reg) (imm : Nat) : IsWord (xori rd rs1 imm) :=
  encodeI_isWord imm rs1.num 4 rd opIAlu (by decide)

theorem ori_isWord (rd rs1 : Reg) (imm : Nat) : IsWord (ori rd rs1 imm) :=
  encodeI_isWord imm rs1.num 6 rd opIAlu (by decide)

theorem andi_isWord (rd rs1 : Reg) (imm : Nat) : IsWord (andi rd rs1 imm) :=
  encodeI_isWord imm rs1.num 7 rd opIAlu (by decide)

theorem slli_isWord (rd rs1 : Reg) (shamt : Nat) : IsWord (slli rd rs1 shamt) :=
  encodeI_isWord (shamt % 64) rs1.num 1 rd opIAlu (by decide)

theorem srli_isWord (rd rs1 : Reg) (shamt : Nat) : IsWord (srli rd rs1 shamt) :=
  encodeI_isWord (shamt % 64) rs1.num 5 rd opIAlu (by decide)

theorem srai_isWord (rd rs1 : Reg) (shamt : Nat) : IsWord (srai rd rs1 shamt) :=
  encodeI_isWord (1024 + shamt % 64) rs1.num 5 rd opIAlu (by decide)

theorem lb_isWord (rd rs1 : Reg) (off : Nat) : IsWord (lb rd rs1 off) :=
  encodeI_isWord off rs1.num 0 rd opILoad (by decide)

theorem lh_isWord (rd rs1 : Reg) (off : Nat) : IsWord (lh rd rs1 off) :=
  encodeI_isWord off rs1.num 1 rd opILoad (by decide)

theorem lw_isWord (rd rs1 : Reg) (off : Nat) : IsWord (lw rd rs1 off) :=
  encodeI_isWord off rs1.num 2 rd opILoad (by decide)

theorem ld_isWord (rd rs1 : Reg) (off : Nat) : IsWord (ld rd rs1 off) :=
  encodeI_isWord off rs1.num 3 rd opILoad (by decide)

theorem lbu_isWord (rd rs1 : Reg) (off : Nat) : IsWord (lbu rd rs1 off) :=
  encodeI_isWord off rs1.num 4 rd opILoad (by decide)

theorem lhu_isWord (rd rs1 : Reg) (off : Nat) : IsWord (lhu rd rs1 off) :=
  encodeI_isWord off rs1.num 5 rd opILoad (by decide)

theorem lwu_isWord (rd rs1 : Reg) (off : Nat) : IsWord (lwu rd rs1 off) :=
  encodeI_isWord off rs1.num 6 rd opILoad (by decide)

theorem jalr_isWord (rd rs1 : Reg) (imm : Nat) : IsWord (jalr rd rs1 imm) :=
  encodeI_isWord imm rs1.num 0 rd opJalr (by decide)

theorem bltu_isWord (rs1 rs2 : Reg) (imm : Nat) : IsWord (bltu rs1 rs2 imm) :=
  encodeB_isWord imm rs2.num rs1.num 6 opBranch (by decide)

theorem bgeu_isWord (rs1 rs2 : Reg) (imm : Nat) : IsWord (bgeu rs1 rs2 imm) :=
  encodeB_isWord imm rs2.num rs1.num 7 opBranch (by decide)

theorem lui_isWord (rd : Reg) (imm20 : Nat) : IsWord (lui rd imm20) :=
  encodeU_isWord imm20 rd opLui (by decide)

theorem auipc_isWord (rd : Reg) (imm20 : Nat) : IsWord (auipc rd imm20) :=
  encodeU_isWord imm20 rd opAuipc (by decide)

#guard add x1 x2 x3 % 128 == 51
#guard addi x1 x2 42 % 4096 == ((42 * 1048576 + 2 * 32768 + 0 + 1 * 128 + 19) % 4096)
#guard ecall == 0x00000073
#guard ebreak == 0x00100073
#guard ld x10 x2 8 == 0x00813503
#guard sd x10 x2 8 == 0x00a13423
#guard slli t0 a0 3 == 0x00351293
#guard srai a0 a0 5 == 0x40555513
#guard bltu a0 a1 8 == 0x00b56463

end Lore.RiscvEncode
