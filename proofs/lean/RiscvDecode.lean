import RiscvEncode

/-!
# Decoder for the RISC-V instruction words emitted by `RiscvEncode.lean`

This module defines a strict decoder for the RV64I instruction subset produced
by `RiscvEncode.lean`:

* R-type ALU (`opcode 0x33`): `add`, `sub`, `and`, `or`, `xor`, `sll`, `srl`,
  `sra`, `slt`, `sltu`;
* I-type ALU/load/jump (`opcode 0x13`, `0x03`, `0x67`): `addi`, `ld`, `lw`,
  `jalr`;
* S-type stores (`opcode 0x23`): `sd`, `sw`;
* B-type branches (`opcode 0x63`): `beq`, `bne`, `blt`, `bge`;
* U-type upper immediates (`opcode 0x37`, `0x17`): `lui`, `auipc`;
* J-type jump (`opcode 0x6F`): `jal`;
* system words (`opcode 0x73`): exactly `ecall` and `ebreak`.

The decoder operates on little-endian byte lists, consumes exactly four bytes,
and returns the unconsumed suffix so exact consumption is part of every
round-trip theorem.  The immediate fields of `ld`/`lw`/`sd`/`sw` are the raw
12-bit instruction immediate; the scaling convention of the `RiscvEncode`
helpers is recovered exactly by `*_encode*` field lemmas.  Unsupported opcodes,
funct3/funct7 combinations, and non-canonical system words fail closed (`none`).
-/

namespace Lore.RiscvDecode

open Lore.RiscvEncode

abbrev Bytes := List Nat

/-- Read one 32-bit little-endian instruction word, validating byte ranges. -/
def readWordBytes (bs : Bytes) : Option (Nat × Bytes) :=
  match bs with
  | b0 :: b1 :: b2 :: b3 :: rest =>
    if b0 < 256 ∧ b1 < 256 ∧ b2 < 256 ∧ b3 < 256 then
      some (b0 + 256 * b1 + 65536 * b2 + 16777216 * b3, rest)
    else none
  | _ => none

theorem readWordBytes_wordBytes (w : Nat) (rest : Bytes) :
    readWordBytes (wordBytes w ++ rest) =
      some (w % 4294967296, rest) := by
  have h0 : w % 256 < 256 := Nat.mod_lt _ (by decide)
  have h1 : (w / 256) % 256 < 256 := Nat.mod_lt _ (by decide)
  have h2 : (w / 65536) % 256 < 256 := Nat.mod_lt _ (by decide)
  have h3 : (w / 16777216) % 256 < 256 := Nat.mod_lt _ (by decide)
  unfold readWordBytes wordBytes
  simp [h0, h1, h2, h3]
  omega

theorem readWordBytes_consumes_four {bs : Bytes} {w : Nat} {rest : Bytes}
    (h : readWordBytes bs = some (w, rest)) :
    bs.length = rest.length + 4 := by
  cases bs with
  | nil => simp [readWordBytes] at h
  | cons b0 r1 =>
    cases r1 with
    | nil => simp [readWordBytes] at h
    | cons b1 r2 =>
      cases r2 with
      | nil => simp [readWordBytes] at h
      | cons b2 r3 =>
        cases r3 with
        | nil => simp [readWordBytes] at h
        | cons b3 rest' =>
          by_cases hc : b0 < 256 ∧ b1 < 256 ∧ b2 < 256 ∧ b3 < 256
          · simp only [readWordBytes, hc, ite_true, Option.some.injEq,
              Prod.mk.injEq] at h
            rcases h with ⟨_, rfl⟩
            simp
          · simp [readWordBytes, hc] at h

theorem readWordBytes_word_lt {bs : Bytes} {w : Nat} {rest : Bytes}
    (h : readWordBytes bs = some (w, rest)) :
    w < 4294967296 := by
  cases bs with
  | nil => simp [readWordBytes] at h
  | cons b0 r1 =>
    cases r1 with
    | nil => simp [readWordBytes] at h
    | cons b1 r2 =>
      cases r2 with
      | nil => simp [readWordBytes] at h
      | cons b2 r3 =>
        cases r3 with
        | nil => simp [readWordBytes] at h
        | cons b3 rest' =>
          by_cases hc : b0 < 256 ∧ b1 < 256 ∧ b2 < 256 ∧ b3 < 256
          · simp only [readWordBytes, hc, ite_true, Option.some.injEq,
              Prod.mk.injEq] at h
            rcases h with ⟨rfl, rfl⟩
            rcases hc with ⟨hb0, hb1, hb2, hb3⟩
            omega
          · simp [readWordBytes, hc] at h

/-! ## Field extraction -/

def opcodeField (w : Nat) : Nat := w % 128
def rdField (w : Nat) : Nat := (w / 128) % 32
def funct3Field (w : Nat) : Nat := (w / 4096) % 8
def rs1Field (w : Nat) : Nat := (w / 32768) % 32
def funct7Field (w : Nat) : Nat := (w / 33554432) % 128
def rs2Field (w : Nat) : Nat := (w / 1048576) % 32
def immIField (w : Nat) : Nat := (w / 1048576) % 4096
def immUField (w : Nat) : Nat := (w / 4096) % 1048576
def immSField (w : Nat) : Nat :=
  ((w / 33554432) % 128) * 32 + ((w / 128) % 32)
def immBField (w : Nat) : Nat :=
  ((w / 2147483648) % 2) * 4096 +
    ((w / 33554432) % 64) * 32 +
    ((w / 256) % 16) * 2 +
    ((w / 128) % 2) * 2048
def immJField (w : Nat) : Nat :=
  ((w / 2147483648) % 2) * 1048576 +
    ((w / 2097152) % 1024) * 2 +
    ((w / 1048576) % 2) * 2048 +
    ((w / 4096) % 256) * 4096

def rdReg (w : Nat) : Reg := ⟨rdField w, Nat.mod_lt _ (by decide)⟩
def rs1Reg (w : Nat) : Reg := ⟨rs1Field w, Nat.mod_lt _ (by decide)⟩
def rs2Reg (w : Nat) : Reg := ⟨rs2Field w, Nat.mod_lt _ (by decide)⟩

theorem rdField_lt (w : Nat) : rdField w < 32 := Nat.mod_lt _ (by decide)
theorem funct3Field_lt (w : Nat) : funct3Field w < 8 := Nat.mod_lt _ (by decide)
theorem rs1Field_lt (w : Nat) : rs1Field w < 32 := Nat.mod_lt _ (by decide)
theorem funct7Field_lt (w : Nat) : funct7Field w < 128 := Nat.mod_lt _ (by decide)
theorem rs2Field_lt (w : Nat) : rs2Field w < 32 := Nat.mod_lt _ (by decide)
theorem opcodeField_lt (w : Nat) : opcodeField w < 128 := Nat.mod_lt _ (by decide)
theorem immIField_lt (w : Nat) : immIField w < 4096 := Nat.mod_lt _ (by decide)
theorem immUField_lt (w : Nat) : immUField w < 1048576 := Nat.mod_lt _ (by decide)

theorem immSField_lt (w : Nat) : immSField w < 4096 := by
  unfold immSField
  have ha := Nat.mod_lt (w / 33554432) (by decide : 0 < 128)
  have hb := Nat.mod_lt (w / 128) (by decide : 0 < 32)
  omega

theorem immBField_lt (w : Nat) : immBField w < 8192 := by
  unfold immBField
  have ha := Nat.mod_lt (w / 2147483648) (by decide : 0 < 2)
  have hb := Nat.mod_lt (w / 33554432) (by decide : 0 < 64)
  have hc := Nat.mod_lt (w / 256) (by decide : 0 < 16)
  have hd := Nat.mod_lt (w / 128) (by decide : 0 < 2)
  omega

theorem immJField_lt (w : Nat) : immJField w < 2097152 := by
  unfold immJField
  have ha := Nat.mod_lt (w / 2147483648) (by decide : 0 < 2)
  have hb := Nat.mod_lt (w / 2097152) (by decide : 0 < 1024)
  have hc := Nat.mod_lt (w / 1048576) (by decide : 0 < 2)
  have hd := Nat.mod_lt (w / 4096) (by decide : 0 < 256)
  omega

/-! ## Bit-field extraction helpers -/

theorem extract_4096_8 (w q r low : Nat)
    (hw : w = 4096 * (8 * q + r) + low) (hr : r < 8) (hl : low < 4096) :
    (w / 4096) % 8 = r := by
  rw [hw]; omega

theorem extract_32768_32 (w q r low : Nat)
    (hw : w = 32768 * (32 * q + r) + low) (hr : r < 32) (hl : low < 32768) :
    (w / 32768) % 32 = r := by
  rw [hw]; omega

theorem extract_1048576_32 (w q r low : Nat)
    (hw : w = 1048576 * (32 * q + r) + low) (hr : r < 32) (hl : low < 1048576) :
    (w / 1048576) % 32 = r := by
  rw [hw]; omega

theorem extract_33554432_128 (w q r low : Nat)
    (hw : w = 33554432 * (128 * q + r) + low) (hr : r < 128) (hl : low < 33554432) :
    (w / 33554432) % 128 = r := by
  rw [hw]; omega

theorem extract_128_32 (w q r low : Nat)
    (hw : w = 128 * (32 * q + r) + low) (hr : r < 32) (hl : low < 128) :
    (w / 128) % 32 = r := by
  rw [hw]; omega

theorem extract_2147483648_2 (w q r low : Nat)
    (hw : w = 2147483648 * (2 * q + r) + low) (hr : r < 2) (hl : low < 2147483648) :
    (w / 2147483648) % 2 = r := by
  rw [hw]; omega

theorem extract_33554432_64 (w q r low : Nat)
    (hw : w = 33554432 * (64 * q + r) + low) (hr : r < 64) (hl : low < 33554432) :
    (w / 33554432) % 64 = r := by
  rw [hw]; omega

theorem extract_256_16 (w q r low : Nat)
    (hw : w = 256 * (16 * q + r) + low) (hr : r < 16) (hl : low < 256) :
    (w / 256) % 16 = r := by
  rw [hw]; omega

theorem extract_128_2 (w q r low : Nat)
    (hw : w = 128 * (2 * q + r) + low) (hr : r < 2) (hl : low < 128) :
    (w / 128) % 2 = r := by
  rw [hw]; omega

theorem extract_2097152_1024 (w q r low : Nat)
    (hw : w = 2097152 * (1024 * q + r) + low) (hr : r < 1024) (hl : low < 2097152) :
    (w / 2097152) % 1024 = r := by
  rw [hw]; omega

theorem extract_1048576_2 (w q r low : Nat)
    (hw : w = 1048576 * (2 * q + r) + low) (hr : r < 2) (hl : low < 1048576) :
    (w / 1048576) % 2 = r := by
  rw [hw]; omega

theorem extract_4096_256 (w q r low : Nat)
    (hw : w = 4096 * (256 * q + r) + low) (hr : r < 256) (hl : low < 4096) :
    (w / 4096) % 256 = r := by
  rw [hw]; omega

theorem imm12_recombine (imm : Nat) :
    ((imm / 32) % 128) * 32 + imm % 32 = imm % 4096 := by
  omega

theorem immB_recombine (n R q : Nat) (hR : R < 4096) (hn : n = 4096 * q + R) :
    ((n / 2048) % 2) * 4096 + ((n / 16) % 64) * 32 +
      (n % 16) * 2 + ((n / 1024) % 2) * 2048 = (n % 4096) * 2 := by
  omega

theorem immJ_recombine (n R q : Nat) (hR : R < 1048576) (hn : n = 1048576 * q + R) :
    ((n / 524288) % 2) * 1048576 + (n % 1024) * 2 +
      ((n / 1024) % 2) * 2048 + ((n / 2048) % 256) * 4096 =
      (n % 1048576) * 2 := by
  omega

/-! ## Format field-extraction lemmas -/

theorem opcodeField_encodeR (f rs2 rs1 f3 : Nat) (rd : Reg) (op : Nat) :
    opcodeField (encodeR f rs2 rs1 f3 rd op) = op % 128 := by
  unfold opcodeField encodeR
  have h7 : f % 128 < 128 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem rdField_encodeR (f rs2 rs1 f3 : Nat) (rd : Reg) (op : Nat) :
    rdField (encodeR f rs2 rs1 f3 rd op) = rd.num := by
  unfold rdField encodeR
  have h7 : f % 128 < 128 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem funct3Field_encodeR (f rs2 rs1 f3 : Nat) (rd : Reg) (op : Nat) :
    funct3Field (encodeR f rs2 rs1 f3 rd op) = f3 % 8 := by
  unfold funct3Field encodeR
  have h7 : f % 128 < 128 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem rs1Field_encodeR (f rs2 rs1 f3 : Nat) (rd : Reg) (op : Nat) :
    rs1Field (encodeR f rs2 rs1 f3 rd op) = rs1 % 32 := by
  unfold rs1Field encodeR
  have h7 : f % 128 < 128 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem funct7Field_encodeR (f rs2 rs1 f3 : Nat) (rd : Reg) (op : Nat) :
    funct7Field (encodeR f rs2 rs1 f3 rd op) = f % 128 := by
  unfold funct7Field encodeR
  have h7 : f % 128 < 128 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem rs2Field_encodeR (f rs2 rs1 f3 : Nat) (rd : Reg) (op : Nat) :
    rs2Field (encodeR f rs2 rs1 f3 rd op) = rs2 % 32 := by
  unfold rs2Field encodeR
  have h7 : f % 128 < 128 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem opcodeField_encodeI (imm12 rs1 f3 : Nat) (rd : Reg) (op : Nat) :
    opcodeField (encodeI imm12 rs1 f3 rd op) = op % 128 := by
  unfold opcodeField encodeI
  have hi : imm12 % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem rdField_encodeI (imm12 rs1 f3 : Nat) (rd : Reg) (op : Nat) :
    rdField (encodeI imm12 rs1 f3 rd op) = rd.num := by
  unfold rdField encodeI
  have hi : imm12 % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem funct3Field_encodeI (imm12 rs1 f3 : Nat) (rd : Reg) (op : Nat) :
    funct3Field (encodeI imm12 rs1 f3 rd op) = f3 % 8 := by
  unfold funct3Field encodeI
  have hi : imm12 % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem rs1Field_encodeI (imm12 rs1 f3 : Nat) (rd : Reg) (op : Nat) :
    rs1Field (encodeI imm12 rs1 f3 rd op) = rs1 % 32 := by
  unfold rs1Field encodeI
  have hi : imm12 % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem immIField_encodeI (imm12 rs1 f3 : Nat) (rd : Reg) (op : Nat) :
    immIField (encodeI imm12 rs1 f3 rd op) = imm12 % 4096 := by
  unfold immIField encodeI
  have hi : imm12 % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem funct7Field_encodeI (imm12 rs1 f3 : Nat) (rd : Reg) (op : Nat) :
    funct7Field (encodeI imm12 rs1 f3 rd op) = (imm12 % 4096) / 32 := by
  unfold funct7Field encodeI
  have hi : imm12 % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem opcodeField_encodeS (imm12 rs2 rs1 f3 : Nat) (op : Nat) :
    opcodeField (encodeS imm12 rs2 rs1 f3 op) = op % 128 := by
  unfold opcodeField encodeS
  have hi5 : (imm12 / 32) % 128 < 128 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  omega

theorem funct3Field_encodeS (imm12 rs2 rs1 f3 : Nat) (op : Nat) :
    funct3Field (encodeS imm12 rs2 rs1 f3 op) = f3 % 8 := by
  unfold funct3Field encodeS
  have hi5 : (imm12 / 32) % 128 < 128 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  omega

theorem rs1Field_encodeS (imm12 rs2 rs1 f3 : Nat) (op : Nat) :
    rs1Field (encodeS imm12 rs2 rs1 f3 op) = rs1 % 32 := by
  unfold rs1Field encodeS
  have hi5 : (imm12 / 32) % 128 < 128 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  omega

theorem rs2Field_encodeS (imm12 rs2 rs1 f3 : Nat) (op : Nat) :
    rs2Field (encodeS imm12 rs2 rs1 f3 op) = rs2 % 32 := by
  unfold rs2Field encodeS
  have hi5 : (imm12 / 32) % 128 < 128 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  omega

theorem immSField_encodeS (imm12 rs2 rs1 f3 : Nat) (op : Nat) :
    immSField (encodeS imm12 rs2 rs1 f3 op) = imm12 % 4096 := by
  unfold immSField encodeS
  let w := (imm12 / 32) % 128 * 33554432 + rs2 % 32 * 1048576 +
    rs1 % 32 * 32768 + f3 % 8 * 4096 + imm12 % 32 * 128 + op % 128
  let A := (imm12 / 32) % 128
  let low := rs2 % 32 * 1048576 + rs1 % 32 * 32768 + f3 % 8 * 4096 +
    imm12 % 32 * 128 + op % 128
  have hA : A < 128 := Nat.mod_lt _ (by decide)
  have hlow : low < 33554432 := by
    have h2 := Nat.mod_lt rs2 (by decide : 0 < 32)
    have h1 := Nat.mod_lt rs1 (by decide : 0 < 32)
    have h3 := Nat.mod_lt f3 (by decide : 0 < 8)
    have h4 := Nat.mod_lt imm12 (by decide : 0 < 32)
    have h5 := Nat.mod_lt op (by decide : 0 < 128)
    dsimp [low]; omega
  have hhigh : (w / 33554432) % 128 = A :=
    extract_33554432_128 w 0 A low (by dsimp [w, A, low]; omega) hA hlow
  have hb : imm12 % 32 < 32 := Nat.mod_lt _ (by decide)
  have hop : op % 128 < 128 := Nat.mod_lt _ (by decide)
  let q := A * 8192 + rs2 % 32 * 256 + rs1 % 32 * 8 + f3 % 8
  have hlowpart : (w / 128) % 32 = imm12 % 32 := by
    have hw : w = 128 * (32 * q + imm12 % 32) + op % 128 := by
      dsimp [w, q, A]; omega
    exact extract_128_32 w q (imm12 % 32) (op % 128) hw hb hop
  change ((w / 33554432) % 128) * 32 + ((w / 128) % 32) = imm12 % 4096
  rw [hhigh, hlowpart]
  exact imm12_recombine imm12

theorem opcodeField_encodeB (imm13 rs2 rs1 f3 : Nat) (op : Nat) :
    opcodeField (encodeB imm13 rs2 rs1 f3 op) = op % 128 := by
  unfold opcodeField encodeB
  have ha : (imm13 / 4096) % 2 < 2 := Nat.mod_lt _ (by decide)
  have hb : (imm13 / 32) % 64 < 64 := Nat.mod_lt _ (by decide)
  have h2 : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h1 : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have h3 : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hc : (imm13 / 2) % 16 < 16 := Nat.mod_lt _ (by decide)
  have hd : (imm13 / 2048) % 2 < 2 := Nat.mod_lt _ (by decide)
  omega

theorem funct3Field_encodeB (imm13 rs2 rs1 f3 : Nat) (op : Nat) :
    funct3Field (encodeB imm13 rs2 rs1 f3 op) = f3 % 8 := by
  unfold funct3Field encodeB
  let q := ((imm13 / 4096) % 2) * 65536 + ((imm13 / 32) % 64) * 1024 +
    (rs2 % 32) * 32 + (rs1 % 32)
  let low := ((imm13 / 2) % 16) * 256 + ((imm13 / 2048) % 2) * 128 + op % 128
  have hr : f3 % 8 < 8 := Nat.mod_lt _ (by decide)
  have hlow : low < 4096 := by
    have h1 := Nat.mod_lt (imm13 / 2) (by decide : 0 < 16)
    have h2 := Nat.mod_lt (imm13 / 2048) (by decide : 0 < 2)
    have h3 := Nat.mod_lt op (by decide : 0 < 128)
    dsimp [low]; omega
  exact extract_4096_8 _ q (f3 % 8) low (by dsimp [q, low]; omega) hr hlow

theorem rs1Field_encodeB (imm13 rs2 rs1 f3 : Nat) (op : Nat) :
    rs1Field (encodeB imm13 rs2 rs1 f3 op) = rs1 % 32 := by
  unfold rs1Field encodeB
  let q := ((imm13 / 4096) % 2) * 2048 + ((imm13 / 32) % 64) * 32 + (rs2 % 32)
  let low := f3 % 8 * 4096 + ((imm13 / 2) % 16) * 256 +
    ((imm13 / 2048) % 2) * 128 + op % 128
  have hr : rs1 % 32 < 32 := Nat.mod_lt _ (by decide)
  have hlow : low < 32768 := by
    have h1 := Nat.mod_lt f3 (by decide : 0 < 8)
    have h2 := Nat.mod_lt (imm13 / 2) (by decide : 0 < 16)
    have h3 := Nat.mod_lt (imm13 / 2048) (by decide : 0 < 2)
    have h4 := Nat.mod_lt op (by decide : 0 < 128)
    dsimp [low]; omega
  exact extract_32768_32 _ q (rs1 % 32) low (by dsimp [q, low]; omega) hr hlow

theorem rs2Field_encodeB (imm13 rs2 rs1 f3 : Nat) (op : Nat) :
    rs2Field (encodeB imm13 rs2 rs1 f3 op) = rs2 % 32 := by
  unfold rs2Field encodeB
  let q := ((imm13 / 4096) % 2) * 64 + ((imm13 / 32) % 64)
  let low := rs1 % 32 * 32768 + f3 % 8 * 4096 +
    ((imm13 / 2) % 16) * 256 + ((imm13 / 2048) % 2) * 128 + op % 128
  have hr : rs2 % 32 < 32 := Nat.mod_lt _ (by decide)
  have hlow : low < 1048576 := by
    have h1 := Nat.mod_lt rs1 (by decide : 0 < 32)
    have h2 := Nat.mod_lt f3 (by decide : 0 < 8)
    have h3 := Nat.mod_lt (imm13 / 2) (by decide : 0 < 16)
    have h4 := Nat.mod_lt (imm13 / 2048) (by decide : 0 < 2)
    have h5 := Nat.mod_lt op (by decide : 0 < 128)
    dsimp [low]; omega
  exact extract_1048576_32 _ q (rs2 % 32) low
    (by dsimp [q, low]; omega) hr hlow

theorem immBField_encodeB (imm13 rs2 rs1 f3 : Nat) (op : Nat) :
    immBField (encodeB imm13 rs2 rs1 f3 op) =
      ((imm13 / 2) % 4096) * 2 := by
  unfold immBField encodeB
  let n := imm13 / 2
  let rem := imm13 % 2
  have hrem : rem < 2 := Nat.mod_lt _ (by decide)
  have hdecomp : imm13 = 2 * n + rem := by
    dsimp [n, rem]; omega
  let w := (imm13 / 4096) % 2 * 2147483648 +
    (imm13 / 32) % 64 * 33554432 + rs2 % 32 * 1048576 +
    rs1 % 32 * 32768 + f3 % 8 * 4096 +
    (imm13 / 2) % 16 * 256 + (imm13 / 2048) % 2 * 128 + op % 128
  have hb31 : (w / 2147483648) % 2 = (n / 2048) % 2 := by
    have h1 : (imm13 / 4096) % 2 = (n / 2048) % 2 := by
      rw [hdecomp]; have hh : (2 * n + rem) / 4096 = n / 2048 := by omega
      rw [hh]
    have h := extract_2147483648_2 w 0 ((imm13 / 4096) % 2)
      ((imm13 / 32) % 64 * 33554432 + rs2 % 32 * 1048576 +
        rs1 % 32 * 32768 + f3 % 8 * 4096 +
        (imm13 / 2) % 16 * 256 + (imm13 / 2048) % 2 * 128 + op % 128)
      (by dsimp [w]; omega) (Nat.mod_lt _ (by decide))
      (by
        have ha := Nat.mod_lt (imm13 / 32) (by decide : 0 < 64)
        have hb := Nat.mod_lt rs2 (by decide : 0 < 32)
        have hc := Nat.mod_lt rs1 (by decide : 0 < 32)
        have hd := Nat.mod_lt f3 (by decide : 0 < 8)
        have he := Nat.mod_lt (imm13 / 2) (by decide : 0 < 16)
        have hg := Nat.mod_lt (imm13 / 2048) (by decide : 0 < 2)
        have ho := Nat.mod_lt op (by decide : 0 < 128)
        omega)
    rw [h, h1]
  have hb251 : (w / 33554432) % 64 = (n / 16) % 64 := by
    have h1 : (imm13 / 32) % 64 = (n / 16) % 64 := by
      rw [hdecomp]; have hh : (2 * n + rem) / 32 = n / 16 := by omega
      rw [hh]
    have h := extract_33554432_64 w ((imm13 / 4096) % 2) ((imm13 / 32) % 64)
      (rs2 % 32 * 1048576 + rs1 % 32 * 32768 + f3 % 8 * 4096 +
        (imm13 / 2) % 16 * 256 + (imm13 / 2048) % 2 * 128 + op % 128)
      (by dsimp [w]; omega) (Nat.mod_lt _ (by decide))
      (by
        have hb := Nat.mod_lt rs2 (by decide : 0 < 32)
        have hc := Nat.mod_lt rs1 (by decide : 0 < 32)
        have hd := Nat.mod_lt f3 (by decide : 0 < 8)
        have he := Nat.mod_lt (imm13 / 2) (by decide : 0 < 16)
        have hg := Nat.mod_lt (imm13 / 2048) (by decide : 0 < 2)
        have ho := Nat.mod_lt op (by decide : 0 < 128)
        omega)
    rw [h, h1]
  have hb11 : (w / 256) % 16 = n % 16 := by
    have h1 : (imm13 / 2) % 16 = n % 16 := by
      rw [hdecomp]; have hh : (2 * n + rem) / 2 = n := by omega
      rw [hh]
    have hq : ((imm13 / 4096) % 2 * 2147483648 +
        (imm13 / 32) % 64 * 33554432 + rs2 % 32 * 1048576 +
        rs1 % 32 * 32768 + f3 % 8 * 4096) / 256 =
        (imm13 / 4096) % 2 * 8388608 + (imm13 / 32) % 64 * 131072 +
        rs2 % 32 * 4096 + rs1 % 32 * 128 + f3 % 8 * 16 := by
      have ha := Nat.mod_lt (imm13 / 4096) (by decide : 0 < 2)
      have hb := Nat.mod_lt (imm13 / 32) (by decide : 0 < 64)
      have hc := Nat.mod_lt rs2 (by decide : 0 < 32)
      have hd := Nat.mod_lt rs1 (by decide : 0 < 32)
      have he := Nat.mod_lt f3 (by decide : 0 < 8)
      omega
    have hsplit : w = 256 * (16 * ((imm13 / 4096) % 2 * 524288 +
        (imm13 / 32) % 64 * 8192 + rs2 % 32 * 256 + rs1 % 32 * 8 + f3 % 8) +
        (imm13 / 2) % 16) + ((imm13 / 2048) % 2 * 128 + op % 128) := by
      dsimp [w]; omega
    have hlow : ((imm13 / 2048) % 2 * 128 + op % 128) < 256 := by
      have hg := Nat.mod_lt (imm13 / 2048) (by decide : 0 < 2)
      have ho := Nat.mod_lt op (by decide : 0 < 128)
      omega
    have h := extract_256_16 w ((imm13 / 4096) % 2 * 524288 +
      (imm13 / 32) % 64 * 8192 + rs2 % 32 * 256 + rs1 % 32 * 8 + f3 % 8)
      ((imm13 / 2) % 16) ((imm13 / 2048) % 2 * 128 + op % 128)
      hsplit (Nat.mod_lt _ (by decide)) hlow
    rw [h, h1]
  have hb7 : (w / 128) % 2 = (n / 1024) % 2 := by
    have h1 : (imm13 / 2048) % 2 = (n / 1024) % 2 := by
      rw [hdecomp]; have hh : (2 * n + rem) / 2048 = n / 1024 := by omega
      rw [hh]
    have hsplit : w = 128 * (2 * ((imm13 / 4096) % 2 * 8388608 +
        (imm13 / 32) % 64 * 131072 + rs2 % 32 * 4096 +
        rs1 % 32 * 128 + f3 % 8 * 16 + (imm13 / 2) % 16) +
        (imm13 / 2048) % 2) + op % 128 := by
      dsimp [w]; omega
    have h := extract_128_2 w ((imm13 / 4096) % 2 * 8388608 +
      (imm13 / 32) % 64 * 131072 + rs2 % 32 * 4096 +
      rs1 % 32 * 128 + f3 % 8 * 16 + (imm13 / 2) % 16)
      ((imm13 / 2048) % 2) (op % 128)
      hsplit (Nat.mod_lt _ (by decide)) (Nat.mod_lt _ (by decide))
    rw [h, h1]
  change ((w / 2147483648) % 2) * 4096 + ((w / 33554432) % 64) * 32 +
    ((w / 256) % 16) * 2 + ((w / 128) % 2) * 2048 = (n % 4096) * 2
  rw [hb31, hb251, hb11, hb7]
  have hR : n % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have hn : n = 4096 * (n / 4096) + n % 4096 := by omega
  exact immB_recombine n (n % 4096) (n / 4096) hR hn

theorem opcodeField_encodeU (imm20 : Nat) (rd : Reg) (op : Nat) :
    opcodeField (encodeU imm20 rd op) = op % 128 := by
  unfold opcodeField encodeU
  have hi : imm20 % 1048576 < 1048576 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem rdField_encodeU (imm20 : Nat) (rd : Reg) (op : Nat) :
    rdField (encodeU imm20 rd op) = rd.num := by
  unfold rdField encodeU
  have hi : imm20 % 1048576 < 1048576 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem immUField_encodeU (imm20 : Nat) (rd : Reg) (op : Nat) :
    immUField (encodeU imm20 rd op) = imm20 % 1048576 := by
  unfold immUField encodeU
  have hi : imm20 % 1048576 < 1048576 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem opcodeField_encodeJ (imm21 : Nat) (rd : Reg) (op : Nat) :
    opcodeField (encodeJ imm21 rd op) = op % 128 := by
  unfold opcodeField encodeJ
  have ha : (imm21 / 1048576) % 2 < 2 := Nat.mod_lt _ (by decide)
  have hb : (imm21 / 2) % 1024 < 1024 := Nat.mod_lt _ (by decide)
  have hc : (imm21 / 2048) % 2 < 2 := Nat.mod_lt _ (by decide)
  have hd : (imm21 / 4096) % 256 < 256 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem rdField_encodeJ (imm21 : Nat) (rd : Reg) (op : Nat) :
    rdField (encodeJ imm21 rd op) = rd.num := by
  unfold rdField encodeJ
  have ha : (imm21 / 1048576) % 2 < 2 := Nat.mod_lt _ (by decide)
  have hb : (imm21 / 2) % 1024 < 1024 := Nat.mod_lt _ (by decide)
  have hc : (imm21 / 2048) % 2 < 2 := Nat.mod_lt _ (by decide)
  have hd : (imm21 / 4096) % 256 < 256 := Nat.mod_lt _ (by decide)
  have hr := rd.h
  omega

theorem immJField_encodeJ (imm21 : Nat) (rd : Reg) (op : Nat) :
    immJField (encodeJ imm21 rd op) =
      ((imm21 / 2) % 1048576) * 2 := by
  unfold immJField encodeJ
  let n := imm21 / 2
  let rem := imm21 % 2
  have hrem : rem < 2 := Nat.mod_lt _ (by decide)
  have hdecomp : imm21 = 2 * n + rem := by
    dsimp [n, rem]; omega
  let w := (imm21 / 1048576) % 2 * 2147483648 +
    (imm21 / 2) % 1024 * 2097152 + (imm21 / 2048) % 2 * 1048576 +
    (imm21 / 4096) % 256 * 4096 + rd.num * 128 + op % 128
  have hb31 : (w / 2147483648) % 2 = (n / 524288) % 2 := by
    have h1 : (imm21 / 1048576) % 2 = (n / 524288) % 2 := by
      rw [hdecomp]; have hh : (2 * n + rem) / 1048576 = n / 524288 := by omega
      rw [hh]
    have h := extract_2147483648_2 w 0 ((imm21 / 1048576) % 2)
      ((imm21 / 2) % 1024 * 2097152 + (imm21 / 2048) % 2 * 1048576 +
        (imm21 / 4096) % 256 * 4096 + rd.num * 128 + op % 128)
      (by dsimp [w]; omega) (Nat.mod_lt _ (by decide))
      (by
        have ha := Nat.mod_lt (imm21 / 2) (by decide : 0 < 1024)
        have hb := Nat.mod_lt (imm21 / 2048) (by decide : 0 < 2)
        have hc := Nat.mod_lt (imm21 / 4096) (by decide : 0 < 256)
        have hr := rd.h
        have ho := Nat.mod_lt op (by decide : 0 < 128)
        omega)
    rw [h, h1]
  have hb1021 : (w / 2097152) % 1024 = n % 1024 := by
    have h1 : (imm21 / 2) % 1024 = n % 1024 := by dsimp [n]
    have h2 : (imm21 / 2048) % 2 * 1048576 + (imm21 / 4096) % 256 * 4096 +
        rd.num * 128 + op % 128 < 2097152 := by
      have hb := Nat.mod_lt (imm21 / 2048) (by decide : 0 < 2)
      have hc := Nat.mod_lt (imm21 / 4096) (by decide : 0 < 256)
      have hr := rd.h
      have ho := Nat.mod_lt op (by decide : 0 < 128)
      omega
    have hsplit : w = 2097152 * (1024 * ((imm21 / 1048576) % 2) +
        (imm21 / 2) % 1024) +
        ((imm21 / 2048) % 2 * 1048576 + (imm21 / 4096) % 256 * 4096 +
          rd.num * 128 + op % 128) := by
      dsimp [w]; omega
    have h := extract_2097152_1024 w ((imm21 / 1048576) % 2)
      ((imm21 / 2) % 1024)
      ((imm21 / 2048) % 2 * 1048576 + (imm21 / 4096) % 256 * 4096 +
        rd.num * 128 + op % 128)
      hsplit (Nat.mod_lt _ (by decide)) h2
    rw [h, h1]
  have hb20 : (w / 1048576) % 2 = (n / 1024) % 2 := by
    have h1 : (imm21 / 2048) % 2 = (n / 1024) % 2 := by
      rw [hdecomp]; have hh : (2 * n + rem) / 2048 = n / 1024 := by omega
      rw [hh]
    have h2 : (imm21 / 4096) % 256 * 4096 + rd.num * 128 + op % 128 < 1048576 := by
      have hc := Nat.mod_lt (imm21 / 4096) (by decide : 0 < 256)
      have hr := rd.h
      have ho := Nat.mod_lt op (by decide : 0 < 128)
      omega
    have hsplit : w = 1048576 * (2 * ((imm21 / 1048576) % 2 * 1024 +
        (imm21 / 2) % 1024) + (imm21 / 2048) % 2) +
        ((imm21 / 4096) % 256 * 4096 + rd.num * 128 + op % 128) := by
      dsimp [w]; omega
    have h := extract_1048576_2 w ((imm21 / 1048576) % 2 * 1024 +
      (imm21 / 2) % 1024) ((imm21 / 2048) % 2)
      ((imm21 / 4096) % 256 * 4096 + rd.num * 128 + op % 128)
      hsplit (Nat.mod_lt _ (by decide)) h2
    rw [h, h1]
  have hb12 : (w / 4096) % 256 = (n / 2048) % 256 := by
    have h1 : (imm21 / 4096) % 256 = (n / 2048) % 256 := by
      rw [hdecomp]; have hh : (2 * n + rem) / 4096 = n / 2048 := by omega
      rw [hh]
    have h2 : rd.num * 128 + op % 128 < 4096 := by
      have hr := rd.h
      have ho := Nat.mod_lt op (by decide : 0 < 128)
      omega
    have hsplit : w = 4096 * (256 * ((imm21 / 1048576) % 2 * 2048 +
        (imm21 / 2) % 1024 * 2 + (imm21 / 2048) % 2) +
        (imm21 / 4096) % 256) + (rd.num * 128 + op % 128) := by
      dsimp [w]; omega
    have h := extract_4096_256 w ((imm21 / 1048576) % 2 * 2048 +
      (imm21 / 2) % 1024 * 2 + (imm21 / 2048) % 2)
      ((imm21 / 4096) % 256) (rd.num * 128 + op % 128)
      hsplit (Nat.mod_lt _ (by decide)) h2
    rw [h, h1]
  change ((w / 2147483648) % 2) * 1048576 + (w / 2097152) % 1024 * 2 +
    (w / 1048576) % 2 * 2048 + (w / 4096) % 256 * 4096 =
    (n % 1048576) * 2
  rw [hb31, hb1021, hb20, hb12]
  have hR : n % 1048576 < 1048576 := Nat.mod_lt _ (by decide)
  have hn : n = 1048576 * (n / 1048576) + n % 1048576 := by omega
  exact immJ_recombine n (n % 1048576) (n / 1048576) hR hn

theorem reg_mk_eq {n : Nat} {h : n < 32} {r : Reg} (hn : n = r.num) :
    (⟨n, h⟩ : Reg) = r := by
  cases r with
  | mk m hm =>
    dsimp at hn
    subst hn
    simp

theorem rdReg_encodeR (f : Nat) (rs2 rs1 f3 : Nat) (rd : Reg) (op : Nat) :
    rdReg (encodeR f rs2 rs1 f3 rd op) = rd :=
  reg_mk_eq (r := rd) (rdField_encodeR f rs2 rs1 f3 rd op)

theorem rs1Reg_encodeR (f : Nat) (rs2 : Nat) (rs1 : Reg) (f3 : Nat)
    (rd : Reg) (op : Nat) :
    rs1Reg (encodeR f rs2 rs1.num f3 rd op) = rs1 :=
  reg_mk_eq (r := rs1) ((rs1Field_encodeR f rs2 rs1.num f3 rd op).trans (Nat.mod_eq_of_lt rs1.h))

theorem rs2Reg_encodeR (f : Nat) (rs2 : Reg) (rs1 : Nat) (f3 : Nat)
    (rd : Reg) (op : Nat) :
    rs2Reg (encodeR f rs2.num rs1 f3 rd op) = rs2 :=
  reg_mk_eq (r := rs2) ((rs2Field_encodeR f rs2.num rs1 f3 rd op).trans (Nat.mod_eq_of_lt rs2.h))

theorem rdReg_encodeI (imm12 : Nat) (rs1 : Nat) (f3 : Nat) (rd : Reg) (op : Nat) :
    rdReg (encodeI imm12 rs1 f3 rd op) = rd :=
  reg_mk_eq (r := rd) (rdField_encodeI imm12 rs1 f3 rd op)

theorem rs1Reg_encodeI (imm12 : Nat) (rs1 : Reg) (f3 : Nat) (rd : Reg) (op : Nat) :
    rs1Reg (encodeI imm12 rs1.num f3 rd op) = rs1 :=
  reg_mk_eq (r := rs1) ((rs1Field_encodeI imm12 rs1.num f3 rd op).trans (Nat.mod_eq_of_lt rs1.h))

theorem rs1Reg_encodeS (imm12 : Nat) (rs2 : Nat) (rs1 : Reg) (f3 : Nat) (op : Nat) :
    rs1Reg (encodeS imm12 rs2 rs1.num f3 op) = rs1 :=
  reg_mk_eq (r := rs1) ((rs1Field_encodeS imm12 rs2 rs1.num f3 op).trans (Nat.mod_eq_of_lt rs1.h))

theorem rs2Reg_encodeS (imm12 : Nat) (rs2 : Reg) (rs1 : Nat) (f3 : Nat) (op : Nat) :
    rs2Reg (encodeS imm12 rs2.num rs1 f3 op) = rs2 :=
  reg_mk_eq (r := rs2) ((rs2Field_encodeS imm12 rs2.num rs1 f3 op).trans (Nat.mod_eq_of_lt rs2.h))

theorem rs1Reg_encodeB (imm13 : Nat) (rs2 : Nat) (rs1 : Reg) (f3 : Nat) (op : Nat) :
    rs1Reg (encodeB imm13 rs2 rs1.num f3 op) = rs1 :=
  reg_mk_eq (r := rs1) ((rs1Field_encodeB imm13 rs2 rs1.num f3 op).trans (Nat.mod_eq_of_lt rs1.h))

theorem rs2Reg_encodeB (imm13 : Nat) (rs2 : Reg) (rs1 : Nat) (f3 : Nat) (op : Nat) :
    rs2Reg (encodeB imm13 rs2.num rs1 f3 op) = rs2 :=
  reg_mk_eq (r := rs2) ((rs2Field_encodeB imm13 rs2.num rs1 f3 op).trans (Nat.mod_eq_of_lt rs2.h))

theorem rdReg_encodeU (imm20 : Nat) (rd : Reg) (op : Nat) :
    rdReg (encodeU imm20 rd op) = rd :=
  reg_mk_eq (r := rd) (rdField_encodeU imm20 rd op)

theorem rdReg_encodeJ (imm21 : Nat) (rd : Reg) (op : Nat) :
    rdReg (encodeJ imm21 rd op) = rd :=
  reg_mk_eq (r := rd) (rdField_encodeJ imm21 rd op)

/-! ## Instruction AST and decoder -/

inductive Instr where
  | add (rd rs1 rs2 : Reg)
  | sub (rd rs1 rs2 : Reg)
  | and_ (rd rs1 rs2 : Reg)
  | or_ (rd rs1 rs2 : Reg)
  | xor_ (rd rs1 rs2 : Reg)
  | sll (rd rs1 rs2 : Reg)
  | srl (rd rs1 rs2 : Reg)
  | sra (rd rs1 rs2 : Reg)
  | slt (rd rs1 rs2 : Reg)
  | sltu (rd rs1 rs2 : Reg)
  | mul (rd rs1 rs2 : Reg)
  | mulh (rd rs1 rs2 : Reg)
  | mulhsu (rd rs1 rs2 : Reg)
  | mulhu (rd rs1 rs2 : Reg)
  | div (rd rs1 rs2 : Reg)
  | divu (rd rs1 rs2 : Reg)
  | rem (rd rs1 rs2 : Reg)
  | remu (rd rs1 rs2 : Reg)
  | addi (rd rs1 : Reg) (imm : Nat)
  | xori (rd rs1 : Reg) (imm : Nat)
  | ori (rd rs1 : Reg) (imm : Nat)
  | andi (rd rs1 : Reg) (imm : Nat)
  | slli (rd rs1 : Reg) (shamt : Nat)
  | srli (rd rs1 : Reg) (shamt : Nat)
  | srai (rd rs1 : Reg) (shamt : Nat)
  | lb (rd rs1 : Reg) (off : Nat)
  | lh (rd rs1 : Reg) (off : Nat)
  | lw (rd rs1 : Reg) (off : Nat)
  | ld (rd rs1 : Reg) (off : Nat)
  | lbu (rd rs1 : Reg) (off : Nat)
  | lhu (rd rs1 : Reg) (off : Nat)
  | lwu (rd rs1 : Reg) (off : Nat)
  | jalr (rd rs1 : Reg) (imm : Nat)
  | sb (rs2 rs1 : Reg) (off : Nat)
  | sh (rs2 rs1 : Reg) (off : Nat)
  | sw (rs2 rs1 : Reg) (off : Nat)
  | sd (rs2 rs1 : Reg) (off : Nat)
  | beq (rs1 rs2 : Reg) (imm : Nat)
  | bne (rs1 rs2 : Reg) (imm : Nat)
  | blt (rs1 rs2 : Reg) (imm : Nat)
  | bge (rs1 rs2 : Reg) (imm : Nat)
  | bltu (rs1 rs2 : Reg) (imm : Nat)
  | bgeu (rs1 rs2 : Reg) (imm : Nat)
  | lui (rd : Reg) (imm20 : Nat)
  | auipc (rd : Reg) (imm20 : Nat)
  | jal (rd : Reg) (imm : Nat)
  | ecall
  | ebreak
  deriving Repr

def decodeR (w : Nat) : Option Instr :=
  let rd := rdReg w
  let rs1 := rs1Reg w
  let rs2 := rs2Reg w
  match funct3Field w, funct7Field w with
  | 0, 0 => some (.add rd rs1 rs2)
  | 0, 32 => some (.sub rd rs1 rs2)
  | 7, 0 => some (.and_ rd rs1 rs2)
  | 6, 0 => some (.or_ rd rs1 rs2)
  | 4, 0 => some (.xor_ rd rs1 rs2)
  | 1, 0 => some (.sll rd rs1 rs2)
  | 5, 0 => some (.srl rd rs1 rs2)
  | 5, 32 => some (.sra rd rs1 rs2)
  | 2, 0 => some (.slt rd rs1 rs2)
  | 3, 0 => some (.sltu rd rs1 rs2)
  | 0, 1 => some (.mul rd rs1 rs2)
  | 1, 1 => some (.mulh rd rs1 rs2)
  | 2, 1 => some (.mulhsu rd rs1 rs2)
  | 3, 1 => some (.mulhu rd rs1 rs2)
  | 4, 1 => some (.div rd rs1 rs2)
  | 5, 1 => some (.divu rd rs1 rs2)
  | 6, 1 => some (.rem rd rs1 rs2)
  | 7, 1 => some (.remu rd rs1 rs2)
  | _, _ => none

def decodeIAlu (w : Nat) : Option Instr :=
  match funct3Field w with
  | 0 => some (.addi (rdReg w) (rs1Reg w) (immIField w))
  | 4 => some (.xori (rdReg w) (rs1Reg w) (immIField w))
  | 6 => some (.ori (rdReg w) (rs1Reg w) (immIField w))
  | 7 => some (.andi (rdReg w) (rs1Reg w) (immIField w))
  | 1 =>
    if funct7Field w / 2 = 0 then
      some (.slli (rdReg w) (rs1Reg w) (immIField w % 64))
    else none
  | 5 =>
    let f6 := funct7Field w / 2
    if f6 = 0 then some (.srli (rdReg w) (rs1Reg w) (immIField w % 64))
    else if f6 = 16 then some (.srai (rdReg w) (rs1Reg w) (immIField w % 64))
    else none
  | _ => none

def decodeLoad (w : Nat) : Option Instr :=
  match funct3Field w with
  | 0 => some (.lb (rdReg w) (rs1Reg w) (immIField w))
  | 1 => some (.lh (rdReg w) (rs1Reg w) (immIField w))
  | 2 => some (.lw (rdReg w) (rs1Reg w) (immIField w))
  | 3 => some (.ld (rdReg w) (rs1Reg w) (immIField w))
  | 4 => some (.lbu (rdReg w) (rs1Reg w) (immIField w))
  | 5 => some (.lhu (rdReg w) (rs1Reg w) (immIField w))
  | 6 => some (.lwu (rdReg w) (rs1Reg w) (immIField w))
  | _ => none

def decodeJalr (w : Nat) : Option Instr :=
  match funct3Field w with
  | 0 => some (.jalr (rdReg w) (rs1Reg w) (immIField w))
  | _ => none

def decodeStore (w : Nat) : Option Instr :=
  match funct3Field w with
  | 0 => some (.sb (rs2Reg w) (rs1Reg w) (immSField w))
  | 1 => some (.sh (rs2Reg w) (rs1Reg w) (immSField w))
  | 2 => some (.sw (rs2Reg w) (rs1Reg w) (immSField w))
  | 3 => some (.sd (rs2Reg w) (rs1Reg w) (immSField w))
  | _ => none

def decodeBranch (w : Nat) : Option Instr :=
  match funct3Field w with
  | 0 => some (.beq (rs1Reg w) (rs2Reg w) (immBField w))
  | 1 => some (.bne (rs1Reg w) (rs2Reg w) (immBField w))
  | 4 => some (.blt (rs1Reg w) (rs2Reg w) (immBField w))
  | 5 => some (.bge (rs1Reg w) (rs2Reg w) (immBField w))
  | 6 => some (.bltu (rs1Reg w) (rs2Reg w) (immBField w))
  | 7 => some (.bgeu (rs1Reg w) (rs2Reg w) (immBField w))
  | _ => none

/-- Decode one 32-bit word into the supported RV64I instruction subset. -/
def decodeInstr (w : Nat) : Option Instr :=
  match opcodeField w with
  | 51 => decodeR w
  | 19 => decodeIAlu w
  | 3 => decodeLoad w
  | 103 => decodeJalr w
  | 35 => decodeStore w
  | 99 => decodeBranch w
  | 55 => some (.lui (rdReg w) (immUField w))
  | 23 => some (.auipc (rdReg w) (immUField w))
  | 111 => some (.jal (rdReg w) (immJField w))
  | 115 =>
    if w = ecall then some .ecall
    else if w = ebreak then some .ebreak
    else none
  | _ => none

/-- Decode one instruction from a byte stream, consuming exactly four bytes. -/
def decode (bs : Bytes) : Option (Instr × Bytes) :=
  match readWordBytes bs with
  | some (w, rest) =>
    match decodeInstr w with
    | some i => some (i, rest)
    | none => none
  | none => none

theorem decode_consumes_four {bs : Bytes} {i : Instr} {rest : Bytes}
    (h : decode bs = some (i, rest)) :
    bs.length = rest.length + 4 := by
  unfold decode at h
  cases hr : readWordBytes bs with
  | none => simp [hr] at h
  | some p =>
    rcases p with ⟨w, r⟩
    simp only [hr] at h
    cases hd : decodeInstr w with
    | none => simp [hd] at h
    | some i' =>
      simp only [hd, Option.some.injEq, Prod.mk.injEq] at h
      rcases h with ⟨_, rfl⟩
      exact readWordBytes_consumes_four hr

theorem decode_eq_of_decodeInstr {w : Nat} {i : Instr} {rest : Bytes}
    (hword : w < 4294967296) (hdec : decodeInstr w = some i) :
    decode (wordBytes w ++ rest) = some (i, rest) := by
  unfold decode
  rw [readWordBytes_wordBytes]
  have hmod : w % 4294967296 = w := Nat.mod_eq_of_lt hword
  simp [hmod, hdec]

/-! ## Round-trip theorems for every encoded instruction -/

/-! ### R-type -/

theorem decodeInstr_add (rd rs1 rs2 : Reg) :
    decodeInstr (add rd rs1 rs2) = some (.add rd rs1 rs2) := by
  unfold decodeInstr decodeR add
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_add (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (add rd rs1 rs2) ++ rest) =
      some (.add rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr (add_isWord rd rs1 rs2) (decodeInstr_add rd rs1 rs2)

theorem decodeInstr_sub (rd rs1 rs2 : Reg) :
    decodeInstr (sub rd rs1 rs2) = some (.sub rd rs1 rs2) := by
  unfold decodeInstr decodeR sub
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_sub (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (sub rd rs1 rs2) ++ rest) =
      some (.sub rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold sub; exact encodeR_isWord 32 rs2.num rs1.num 0 rd opRType (by decide))
    (decodeInstr_sub rd rs1 rs2)

theorem decodeInstr_and_ (rd rs1 rs2 : Reg) :
    decodeInstr (and_ rd rs1 rs2) = some (.and_ rd rs1 rs2) := by
  unfold decodeInstr decodeR and_
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_and_ (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (and_ rd rs1 rs2) ++ rest) =
      some (.and_ rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold and_; exact encodeR_isWord 0 rs2.num rs1.num 7 rd opRType (by decide))
    (decodeInstr_and_ rd rs1 rs2)

theorem decodeInstr_or_ (rd rs1 rs2 : Reg) :
    decodeInstr (or_ rd rs1 rs2) = some (.or_ rd rs1 rs2) := by
  unfold decodeInstr decodeR or_
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_or_ (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (or_ rd rs1 rs2) ++ rest) =
      some (.or_ rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold or_; exact encodeR_isWord 0 rs2.num rs1.num 6 rd opRType (by decide))
    (decodeInstr_or_ rd rs1 rs2)

theorem decodeInstr_xor_ (rd rs1 rs2 : Reg) :
    decodeInstr (xor_ rd rs1 rs2) = some (.xor_ rd rs1 rs2) := by
  unfold decodeInstr decodeR xor_
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_xor_ (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (xor_ rd rs1 rs2) ++ rest) =
      some (.xor_ rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold xor_; exact encodeR_isWord 0 rs2.num rs1.num 4 rd opRType (by decide))
    (decodeInstr_xor_ rd rs1 rs2)

theorem decodeInstr_sll (rd rs1 rs2 : Reg) :
    decodeInstr (sll rd rs1 rs2) = some (.sll rd rs1 rs2) := by
  unfold decodeInstr decodeR sll
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_sll (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (sll rd rs1 rs2) ++ rest) =
      some (.sll rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold sll; exact encodeR_isWord 0 rs2.num rs1.num 1 rd opRType (by decide))
    (decodeInstr_sll rd rs1 rs2)

theorem decodeInstr_srl (rd rs1 rs2 : Reg) :
    decodeInstr (srl rd rs1 rs2) = some (.srl rd rs1 rs2) := by
  unfold decodeInstr decodeR srl
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_srl (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (srl rd rs1 rs2) ++ rest) =
      some (.srl rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold srl; exact encodeR_isWord 0 rs2.num rs1.num 5 rd opRType (by decide))
    (decodeInstr_srl rd rs1 rs2)

theorem decodeInstr_sra (rd rs1 rs2 : Reg) :
    decodeInstr (sra rd rs1 rs2) = some (.sra rd rs1 rs2) := by
  unfold decodeInstr decodeR sra
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_sra (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (sra rd rs1 rs2) ++ rest) =
      some (.sra rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold sra; exact encodeR_isWord 32 rs2.num rs1.num 5 rd opRType (by decide))
    (decodeInstr_sra rd rs1 rs2)

theorem decodeInstr_slt (rd rs1 rs2 : Reg) :
    decodeInstr (slt rd rs1 rs2) = some (.slt rd rs1 rs2) := by
  unfold decodeInstr decodeR slt
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_slt (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (slt rd rs1 rs2) ++ rest) =
      some (.slt rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold slt; exact encodeR_isWord 0 rs2.num rs1.num 2 rd opRType (by decide))
    (decodeInstr_slt rd rs1 rs2)

theorem decodeInstr_sltu (rd rs1 rs2 : Reg) :
    decodeInstr (sltu rd rs1 rs2) = some (.sltu rd rs1 rs2) := by
  unfold decodeInstr decodeR sltu
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_sltu (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (sltu rd rs1 rs2) ++ rest) =
      some (.sltu rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold sltu; exact encodeR_isWord 0 rs2.num rs1.num 3 rd opRType (by decide))
    (decodeInstr_sltu rd rs1 rs2)

theorem decodeInstr_mul (rd rs1 rs2 : Reg) :
    decodeInstr (mul rd rs1 rs2) = some (.mul rd rs1 rs2) := by
  unfold decodeInstr decodeR mul
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_mul (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (mul rd rs1 rs2) ++ rest) =
      some (.mul rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold mul; exact encodeR_isWord 1 rs2.num rs1.num 0 rd opRType (by decide))
    (decodeInstr_mul rd rs1 rs2)

theorem decodeInstr_mulh (rd rs1 rs2 : Reg) :
    decodeInstr (mulh rd rs1 rs2) = some (.mulh rd rs1 rs2) := by
  unfold decodeInstr decodeR mulh
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_mulh (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (mulh rd rs1 rs2) ++ rest) =
      some (.mulh rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold mulh; exact encodeR_isWord 1 rs2.num rs1.num 1 rd opRType (by decide))
    (decodeInstr_mulh rd rs1 rs2)

theorem decodeInstr_mulhsu (rd rs1 rs2 : Reg) :
    decodeInstr (mulhsu rd rs1 rs2) = some (.mulhsu rd rs1 rs2) := by
  unfold decodeInstr decodeR mulhsu
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_mulhsu (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (mulhsu rd rs1 rs2) ++ rest) =
      some (.mulhsu rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold mulhsu; exact encodeR_isWord 1 rs2.num rs1.num 2 rd opRType (by decide))
    (decodeInstr_mulhsu rd rs1 rs2)

theorem decodeInstr_mulhu (rd rs1 rs2 : Reg) :
    decodeInstr (mulhu rd rs1 rs2) = some (.mulhu rd rs1 rs2) := by
  unfold decodeInstr decodeR mulhu
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_mulhu (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (mulhu rd rs1 rs2) ++ rest) =
      some (.mulhu rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold mulhu; exact encodeR_isWord 1 rs2.num rs1.num 3 rd opRType (by decide))
    (decodeInstr_mulhu rd rs1 rs2)

theorem decodeInstr_div (rd rs1 rs2 : Reg) :
    decodeInstr (div rd rs1 rs2) = some (.div rd rs1 rs2) := by
  unfold decodeInstr decodeR div
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_div (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (div rd rs1 rs2) ++ rest) =
      some (.div rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold div; exact encodeR_isWord 1 rs2.num rs1.num 4 rd opRType (by decide))
    (decodeInstr_div rd rs1 rs2)

theorem decodeInstr_divu (rd rs1 rs2 : Reg) :
    decodeInstr (divu rd rs1 rs2) = some (.divu rd rs1 rs2) := by
  unfold decodeInstr decodeR divu
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_divu (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (divu rd rs1 rs2) ++ rest) =
      some (.divu rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold divu; exact encodeR_isWord 1 rs2.num rs1.num 5 rd opRType (by decide))
    (decodeInstr_divu rd rs1 rs2)

theorem decodeInstr_rem (rd rs1 rs2 : Reg) :
    decodeInstr (rem rd rs1 rs2) = some (.rem rd rs1 rs2) := by
  unfold decodeInstr decodeR rem
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_rem (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (rem rd rs1 rs2) ++ rest) =
      some (.rem rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold rem; exact encodeR_isWord 1 rs2.num rs1.num 6 rd opRType (by decide))
    (decodeInstr_rem rd rs1 rs2)

theorem decodeInstr_remu (rd rs1 rs2 : Reg) :
    decodeInstr (remu rd rs1 rs2) = some (.remu rd rs1 rs2) := by
  unfold decodeInstr decodeR remu
  simp [opcodeField_encodeR, funct3Field_encodeR, funct7Field_encodeR,
    rdField_encodeR, rs1Field_encodeR, rs2Field_encodeR,
    rdReg_encodeR, rs1Reg_encodeR, rs2Reg_encodeR, opRType]

theorem decode_remu (rd rs1 rs2 : Reg) (rest : Bytes) :
    decode (wordBytes (remu rd rs1 rs2) ++ rest) =
      some (.remu rd rs1 rs2, rest) :=
  decode_eq_of_decodeInstr
    (by unfold remu; exact encodeR_isWord 1 rs2.num rs1.num 7 rd opRType (by decide))
    (decodeInstr_remu rd rs1 rs2)

/-! ### I-type ALU, loads, and JALR -/

theorem decodeInstr_addi (rd rs1 : Reg) (imm : Nat) :
    decodeInstr (addi rd rs1 imm) = some (.addi rd rs1 (imm % 4096)) := by
  unfold decodeInstr decodeIAlu addi
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opIAlu]

theorem decode_addi (rd rs1 : Reg) (imm : Nat) (rest : Bytes) :
    decode (wordBytes (addi rd rs1 imm) ++ rest) =
      some (.addi rd rs1 (imm % 4096), rest) :=
  decode_eq_of_decodeInstr (addi_isWord rd rs1 imm) (decodeInstr_addi rd rs1 imm)

theorem decodeInstr_xori (rd rs1 : Reg) (imm : Nat) :
    decodeInstr (xori rd rs1 imm) = some (.xori rd rs1 (imm % 4096)) := by
  unfold decodeInstr decodeIAlu xori
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opIAlu]

theorem decode_xori (rd rs1 : Reg) (imm : Nat) (rest : Bytes) :
    decode (wordBytes (xori rd rs1 imm) ++ rest) =
      some (.xori rd rs1 (imm % 4096), rest) :=
  decode_eq_of_decodeInstr (xori_isWord rd rs1 imm) (decodeInstr_xori rd rs1 imm)

theorem decodeInstr_ori (rd rs1 : Reg) (imm : Nat) :
    decodeInstr (ori rd rs1 imm) = some (.ori rd rs1 (imm % 4096)) := by
  unfold decodeInstr decodeIAlu ori
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opIAlu]

theorem decode_ori (rd rs1 : Reg) (imm : Nat) (rest : Bytes) :
    decode (wordBytes (ori rd rs1 imm) ++ rest) =
      some (.ori rd rs1 (imm % 4096), rest) :=
  decode_eq_of_decodeInstr (ori_isWord rd rs1 imm) (decodeInstr_ori rd rs1 imm)

theorem decodeInstr_andi (rd rs1 : Reg) (imm : Nat) :
    decodeInstr (andi rd rs1 imm) = some (.andi rd rs1 (imm % 4096)) := by
  unfold decodeInstr decodeIAlu andi
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opIAlu]

theorem decode_andi (rd rs1 : Reg) (imm : Nat) (rest : Bytes) :
    decode (wordBytes (andi rd rs1 imm) ++ rest) =
      some (.andi rd rs1 (imm % 4096), rest) :=
  decode_eq_of_decodeInstr (andi_isWord rd rs1 imm) (decodeInstr_andi rd rs1 imm)

theorem decodeInstr_slli (rd rs1 : Reg) (shamt : Nat) :
    decodeInstr (slli rd rs1 shamt) =
      some (.slli rd rs1 (shamt % 64)) := by
  unfold decodeInstr decodeIAlu slli
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI, funct7Field_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opIAlu]
  have hs64 : shamt % 64 < 4096 := by
    have hs : shamt % 64 < 64 := Nat.mod_lt _ (by decide)
    omega
  have h : (shamt % 64) % 4096 = shamt % 64 :=
    Nat.mod_eq_of_lt hs64
  have hlt : (shamt % 64) / 32 / 2 = 0 := by
    have hs : shamt % 64 < 64 := Nat.mod_lt _ (by decide)
    omega
  rw [h]
  simp [hlt]

theorem decode_slli (rd rs1 : Reg) (shamt : Nat) (rest : Bytes) :
    decode (wordBytes (slli rd rs1 shamt) ++ rest) =
      some (.slli rd rs1 (shamt % 64), rest) :=
  decode_eq_of_decodeInstr (slli_isWord rd rs1 shamt) (decodeInstr_slli rd rs1 shamt)

theorem decodeInstr_srli (rd rs1 : Reg) (shamt : Nat) :
    decodeInstr (srli rd rs1 shamt) =
      some (.srli rd rs1 (shamt % 64)) := by
  unfold decodeInstr decodeIAlu srli
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI, funct7Field_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opIAlu]
  have hs64 : shamt % 64 < 4096 := by
    have hs : shamt % 64 < 64 := Nat.mod_lt _ (by decide)
    omega
  have h : (shamt % 64) % 4096 = shamt % 64 :=
    Nat.mod_eq_of_lt hs64
  have hlt : (shamt % 64) / 32 / 2 = 0 := by
    have hs : shamt % 64 < 64 := Nat.mod_lt _ (by decide)
    omega
  rw [h]
  simp [hlt]

theorem decode_srli (rd rs1 : Reg) (shamt : Nat) (rest : Bytes) :
    decode (wordBytes (srli rd rs1 shamt) ++ rest) =
      some (.srli rd rs1 (shamt % 64), rest) :=
  decode_eq_of_decodeInstr (srli_isWord rd rs1 shamt) (decodeInstr_srli rd rs1 shamt)

theorem decodeInstr_srai (rd rs1 : Reg) (shamt : Nat) :
    decodeInstr (srai rd rs1 shamt) =
      some (.srai rd rs1 (shamt % 64)) := by
  unfold decodeInstr decodeIAlu srai
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI, funct7Field_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opIAlu]
  have hs : shamt % 64 < 64 := Nat.mod_lt _ (by decide)
  have h1 : (1024 + shamt % 64) % 4096 = 1024 + shamt % 64 := by omega
  have h2 : (1024 + shamt % 64) / 32 = 32 + (shamt % 64) / 32 := by omega
  have h3 : (32 + (shamt % 64) / 32) / 2 = 16 := by omega
  have h4 : (1024 + shamt % 64) % 64 = shamt % 64 := by
    rw [Nat.add_mod, Nat.mod_mod]
    have h1024 : 1024 % 64 = 0 := by decide
    rw [h1024]
    simp
  simp [h1, h2, h3, h4]

theorem decode_srai (rd rs1 : Reg) (shamt : Nat) (rest : Bytes) :
    decode (wordBytes (srai rd rs1 shamt) ++ rest) =
      some (.srai rd rs1 (shamt % 64), rest) :=
  decode_eq_of_decodeInstr (srai_isWord rd rs1 shamt) (decodeInstr_srai rd rs1 shamt)

theorem decodeInstr_lb (rd rs1 : Reg) (off : Nat) :
    decodeInstr (lb rd rs1 off) = some (.lb rd rs1 (off % 4096)) := by
  unfold decodeInstr decodeLoad lb
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opILoad]

theorem decode_lb (rd rs1 : Reg) (off : Nat) (rest : Bytes) :
    decode (wordBytes (lb rd rs1 off) ++ rest) =
      some (.lb rd rs1 (off % 4096), rest) :=
  decode_eq_of_decodeInstr (lb_isWord rd rs1 off) (decodeInstr_lb rd rs1 off)

theorem decodeInstr_lh (rd rs1 : Reg) (off : Nat) :
    decodeInstr (lh rd rs1 off) = some (.lh rd rs1 (off % 4096)) := by
  unfold decodeInstr decodeLoad lh
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opILoad]

theorem decode_lh (rd rs1 : Reg) (off : Nat) (rest : Bytes) :
    decode (wordBytes (lh rd rs1 off) ++ rest) =
      some (.lh rd rs1 (off % 4096), rest) :=
  decode_eq_of_decodeInstr (lh_isWord rd rs1 off) (decodeInstr_lh rd rs1 off)

theorem decodeInstr_lw (rd rs1 : Reg) (off : Nat) :
    decodeInstr (lw rd rs1 off) = some (.lw rd rs1 (off % 4096)) := by
  unfold decodeInstr decodeLoad lw
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opILoad]

theorem decode_lw (rd rs1 : Reg) (off : Nat) (rest : Bytes) :
    decode (wordBytes (lw rd rs1 off) ++ rest) =
      some (.lw rd rs1 (off % 4096), rest) :=
  decode_eq_of_decodeInstr (lw_isWord rd rs1 off) (decodeInstr_lw rd rs1 off)

theorem decodeInstr_ld (rd rs1 : Reg) (off : Nat) :
    decodeInstr (ld rd rs1 off) = some (.ld rd rs1 (off % 4096)) := by
  unfold decodeInstr decodeLoad ld
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opILoad]

theorem decode_ld (rd rs1 : Reg) (off : Nat) (rest : Bytes) :
    decode (wordBytes (ld rd rs1 off) ++ rest) =
      some (.ld rd rs1 (off % 4096), rest) :=
  decode_eq_of_decodeInstr (ld_isWord rd rs1 off) (decodeInstr_ld rd rs1 off)

theorem decodeInstr_lbu (rd rs1 : Reg) (off : Nat) :
    decodeInstr (lbu rd rs1 off) = some (.lbu rd rs1 (off % 4096)) := by
  unfold decodeInstr decodeLoad lbu
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opILoad]

theorem decode_lbu (rd rs1 : Reg) (off : Nat) (rest : Bytes) :
    decode (wordBytes (lbu rd rs1 off) ++ rest) =
      some (.lbu rd rs1 (off % 4096), rest) :=
  decode_eq_of_decodeInstr (lbu_isWord rd rs1 off) (decodeInstr_lbu rd rs1 off)

theorem decodeInstr_lhu (rd rs1 : Reg) (off : Nat) :
    decodeInstr (lhu rd rs1 off) = some (.lhu rd rs1 (off % 4096)) := by
  unfold decodeInstr decodeLoad lhu
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opILoad]

theorem decode_lhu (rd rs1 : Reg) (off : Nat) (rest : Bytes) :
    decode (wordBytes (lhu rd rs1 off) ++ rest) =
      some (.lhu rd rs1 (off % 4096), rest) :=
  decode_eq_of_decodeInstr (lhu_isWord rd rs1 off) (decodeInstr_lhu rd rs1 off)

theorem decodeInstr_lwu (rd rs1 : Reg) (off : Nat) :
    decodeInstr (lwu rd rs1 off) = some (.lwu rd rs1 (off % 4096)) := by
  unfold decodeInstr decodeLoad lwu
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opILoad]

theorem decode_lwu (rd rs1 : Reg) (off : Nat) (rest : Bytes) :
    decode (wordBytes (lwu rd rs1 off) ++ rest) =
      some (.lwu rd rs1 (off % 4096), rest) :=
  decode_eq_of_decodeInstr (lwu_isWord rd rs1 off) (decodeInstr_lwu rd rs1 off)

theorem decodeInstr_jalr (rd rs1 : Reg) (imm : Nat) :
    decodeInstr (jalr rd rs1 imm) = some (.jalr rd rs1 (imm % 4096)) := by
  unfold decodeInstr decodeJalr jalr
  simp [opcodeField_encodeI, funct3Field_encodeI, rdField_encodeI,
    rs1Field_encodeI, immIField_encodeI,
    rdReg_encodeI, rs1Reg_encodeI, opJalr]

theorem decode_jalr (rd rs1 : Reg) (imm : Nat) (rest : Bytes) :
    decode (wordBytes (jalr rd rs1 imm) ++ rest) =
      some (.jalr rd rs1 (imm % 4096), rest) :=
  decode_eq_of_decodeInstr (jalr_isWord rd rs1 imm) (decodeInstr_jalr rd rs1 imm)

/-! ### S-type stores -/

theorem decodeInstr_sb (rs2 rs1 : Reg) (off : Nat) :
    decodeInstr (sb rs2 rs1 off) = some (.sb rs2 rs1 (off % 4096)) := by
  unfold decodeInstr decodeStore sb
  simp [opcodeField_encodeS, funct3Field_encodeS, rs1Field_encodeS,
    rs2Field_encodeS, immSField_encodeS,
    rs1Reg_encodeS, rs2Reg_encodeS, opSStore]

theorem decode_sb (rs2 rs1 : Reg) (off : Nat) (rest : Bytes) :
    decode (wordBytes (sb rs2 rs1 off) ++ rest) =
      some (.sb rs2 rs1 (off % 4096), rest) :=
  decode_eq_of_decodeInstr (sb_isWord rs2 rs1 off) (decodeInstr_sb rs2 rs1 off)

theorem decodeInstr_sh (rs2 rs1 : Reg) (off : Nat) :
    decodeInstr (sh rs2 rs1 off) = some (.sh rs2 rs1 (off % 4096)) := by
  unfold decodeInstr decodeStore sh
  simp [opcodeField_encodeS, funct3Field_encodeS, rs1Field_encodeS,
    rs2Field_encodeS, immSField_encodeS,
    rs1Reg_encodeS, rs2Reg_encodeS, opSStore]

theorem decode_sh (rs2 rs1 : Reg) (off : Nat) (rest : Bytes) :
    decode (wordBytes (sh rs2 rs1 off) ++ rest) =
      some (.sh rs2 rs1 (off % 4096), rest) :=
  decode_eq_of_decodeInstr (sh_isWord rs2 rs1 off) (decodeInstr_sh rs2 rs1 off)

theorem decodeInstr_sw (rs2 rs1 : Reg) (off : Nat) :
    decodeInstr (sw rs2 rs1 off) = some (.sw rs2 rs1 (off % 4096)) := by
  unfold decodeInstr decodeStore sw
  simp [opcodeField_encodeS, funct3Field_encodeS, rs1Field_encodeS,
    rs2Field_encodeS, immSField_encodeS,
    rs1Reg_encodeS, rs2Reg_encodeS, opSStore]

theorem decode_sw (rs2 rs1 : Reg) (off : Nat) (rest : Bytes) :
    decode (wordBytes (sw rs2 rs1 off) ++ rest) =
      some (.sw rs2 rs1 (off % 4096), rest) :=
  decode_eq_of_decodeInstr (sw_isWord rs2 rs1 off) (decodeInstr_sw rs2 rs1 off)

theorem decodeInstr_sd (rs2 rs1 : Reg) (off : Nat) :
    decodeInstr (sd rs2 rs1 off) = some (.sd rs2 rs1 (off % 4096)) := by
  unfold decodeInstr decodeStore sd
  simp [opcodeField_encodeS, funct3Field_encodeS, rs1Field_encodeS,
    rs2Field_encodeS, immSField_encodeS,
    rs1Reg_encodeS, rs2Reg_encodeS, opSStore]

theorem decode_sd (rs2 rs1 : Reg) (off : Nat) (rest : Bytes) :
    decode (wordBytes (sd rs2 rs1 off) ++ rest) =
      some (.sd rs2 rs1 (off % 4096), rest) :=
  decode_eq_of_decodeInstr (sd_isWord rs2 rs1 off) (decodeInstr_sd rs2 rs1 off)

/-! ### B-type branches -/

theorem decodeInstr_beq (rs1 rs2 : Reg) (imm : Nat) :
    decodeInstr (beq rs1 rs2 imm) =
      some (.beq rs1 rs2 (((imm / 2) % 4096) * 2)) := by
  unfold decodeInstr decodeBranch beq
  simp [opcodeField_encodeB, funct3Field_encodeB, rs1Field_encodeB,
    rs2Field_encodeB, immBField_encodeB,
    rs1Reg_encodeB, rs2Reg_encodeB, opBranch]

theorem decode_beq (rs1 rs2 : Reg) (imm : Nat) (rest : Bytes) :
    decode (wordBytes (beq rs1 rs2 imm) ++ rest) =
      some (.beq rs1 rs2 (((imm / 2) % 4096) * 2), rest) :=
  decode_eq_of_decodeInstr
    (by unfold beq; exact encodeB_isWord imm rs2.num rs1.num 0 opBranch (by decide))
    (decodeInstr_beq rs1 rs2 imm)

theorem decodeInstr_bne (rs1 rs2 : Reg) (imm : Nat) :
    decodeInstr (bne rs1 rs2 imm) =
      some (.bne rs1 rs2 (((imm / 2) % 4096) * 2)) := by
  unfold decodeInstr decodeBranch Lore.RiscvEncode.bne
  simp [opcodeField_encodeB, funct3Field_encodeB, rs1Field_encodeB,
    rs2Field_encodeB, immBField_encodeB,
    rs1Reg_encodeB, rs2Reg_encodeB, opBranch]

theorem decode_bne (rs1 rs2 : Reg) (imm : Nat) (rest : Bytes) :
    decode (wordBytes (bne rs1 rs2 imm) ++ rest) =
      some (.bne rs1 rs2 (((imm / 2) % 4096) * 2), rest) :=
  decode_eq_of_decodeInstr
    (by unfold Lore.RiscvEncode.bne; exact encodeB_isWord imm rs2.num rs1.num 1 opBranch (by decide))
    (decodeInstr_bne rs1 rs2 imm)

theorem decodeInstr_blt (rs1 rs2 : Reg) (imm : Nat) :
    decodeInstr (blt rs1 rs2 imm) =
      some (.blt rs1 rs2 (((imm / 2) % 4096) * 2)) := by
  unfold decodeInstr decodeBranch blt
  simp [opcodeField_encodeB, funct3Field_encodeB, rs1Field_encodeB,
    rs2Field_encodeB, immBField_encodeB,
    rs1Reg_encodeB, rs2Reg_encodeB, opBranch]

theorem decode_blt (rs1 rs2 : Reg) (imm : Nat) (rest : Bytes) :
    decode (wordBytes (blt rs1 rs2 imm) ++ rest) =
      some (.blt rs1 rs2 (((imm / 2) % 4096) * 2), rest) :=
  decode_eq_of_decodeInstr
    (by unfold blt; exact encodeB_isWord imm rs2.num rs1.num 4 opBranch (by decide))
    (decodeInstr_blt rs1 rs2 imm)

theorem decodeInstr_bge (rs1 rs2 : Reg) (imm : Nat) :
    decodeInstr (bge rs1 rs2 imm) =
      some (.bge rs1 rs2 (((imm / 2) % 4096) * 2)) := by
  unfold decodeInstr decodeBranch bge
  simp [opcodeField_encodeB, funct3Field_encodeB, rs1Field_encodeB,
    rs2Field_encodeB, immBField_encodeB,
    rs1Reg_encodeB, rs2Reg_encodeB, opBranch]

theorem decode_bge (rs1 rs2 : Reg) (imm : Nat) (rest : Bytes) :
    decode (wordBytes (bge rs1 rs2 imm) ++ rest) =
      some (.bge rs1 rs2 (((imm / 2) % 4096) * 2), rest) :=
  decode_eq_of_decodeInstr
    (by unfold bge; exact encodeB_isWord imm rs2.num rs1.num 5 opBranch (by decide))
    (decodeInstr_bge rs1 rs2 imm)

theorem decodeInstr_bltu (rs1 rs2 : Reg) (imm : Nat) :
    decodeInstr (bltu rs1 rs2 imm) =
      some (.bltu rs1 rs2 (((imm / 2) % 4096) * 2)) := by
  unfold decodeInstr decodeBranch bltu
  simp [opcodeField_encodeB, funct3Field_encodeB, rs1Field_encodeB,
    rs2Field_encodeB, immBField_encodeB,
    rs1Reg_encodeB, rs2Reg_encodeB, opBranch]

theorem decode_bltu (rs1 rs2 : Reg) (imm : Nat) (rest : Bytes) :
    decode (wordBytes (bltu rs1 rs2 imm) ++ rest) =
      some (.bltu rs1 rs2 (((imm / 2) % 4096) * 2), rest) :=
  decode_eq_of_decodeInstr (bltu_isWord rs1 rs2 imm) (decodeInstr_bltu rs1 rs2 imm)

theorem decodeInstr_bgeu (rs1 rs2 : Reg) (imm : Nat) :
    decodeInstr (bgeu rs1 rs2 imm) =
      some (.bgeu rs1 rs2 (((imm / 2) % 4096) * 2)) := by
  unfold decodeInstr decodeBranch bgeu
  simp [opcodeField_encodeB, funct3Field_encodeB, rs1Field_encodeB,
    rs2Field_encodeB, immBField_encodeB,
    rs1Reg_encodeB, rs2Reg_encodeB, opBranch]

theorem decode_bgeu (rs1 rs2 : Reg) (imm : Nat) (rest : Bytes) :
    decode (wordBytes (bgeu rs1 rs2 imm) ++ rest) =
      some (.bgeu rs1 rs2 (((imm / 2) % 4096) * 2), rest) :=
  decode_eq_of_decodeInstr (bgeu_isWord rs1 rs2 imm) (decodeInstr_bgeu rs1 rs2 imm)

/-! ### U-type upper immediates -/

theorem decodeInstr_lui (rd : Reg) (imm20 : Nat) :
    decodeInstr (lui rd imm20) = some (.lui rd (imm20 % 1048576)) := by
  unfold decodeInstr lui
  simp [opcodeField_encodeU, rdField_encodeU, immUField_encodeU, rdReg_encodeU, opLui]

theorem decode_lui (rd : Reg) (imm20 : Nat) (rest : Bytes) :
    decode (wordBytes (lui rd imm20) ++ rest) =
      some (.lui rd (imm20 % 1048576), rest) :=
  decode_eq_of_decodeInstr
    (by unfold lui; exact encodeU_isWord imm20 rd opLui (by decide))
    (decodeInstr_lui rd imm20)

theorem decodeInstr_auipc (rd : Reg) (imm20 : Nat) :
    decodeInstr (auipc rd imm20) = some (.auipc rd (imm20 % 1048576)) := by
  unfold decodeInstr auipc
  simp [opcodeField_encodeU, rdField_encodeU, immUField_encodeU, rdReg_encodeU, opAuipc]

theorem decode_auipc (rd : Reg) (imm20 : Nat) (rest : Bytes) :
    decode (wordBytes (auipc rd imm20) ++ rest) =
      some (.auipc rd (imm20 % 1048576), rest) :=
  decode_eq_of_decodeInstr
    (by unfold auipc; exact encodeU_isWord imm20 rd opAuipc (by decide))
    (decodeInstr_auipc rd imm20)

/-! ### J-type jump -/

theorem decodeInstr_jal (rd : Reg) (imm : Nat) :
    decodeInstr (jal rd imm) =
      some (.jal rd (((imm / 2) % 1048576) * 2)) := by
  unfold decodeInstr jal
  simp [opcodeField_encodeJ, rdField_encodeJ, immJField_encodeJ, rdReg_encodeU, rdReg_encodeJ, opJal]

theorem decode_jal (rd : Reg) (imm : Nat) (rest : Bytes) :
    decode (wordBytes (jal rd imm) ++ rest) =
      some (.jal rd (((imm / 2) % 1048576) * 2), rest) :=
  decode_eq_of_decodeInstr (jal_isWord rd imm) (decodeInstr_jal rd imm)

/-! ### System words -/

theorem decodeInstr_ecall : decodeInstr ecall = some .ecall := by
  unfold decodeInstr ecall opSystem
  rfl

theorem decodeInstr_ebreak : decodeInstr ebreak = some .ebreak := by
  unfold decodeInstr ebreak
  rfl

theorem decode_ecall (rest : Bytes) :
    decode (wordBytes ecall ++ rest) = some (.ecall, rest) :=
  decode_eq_of_decodeInstr ecall_isWord decodeInstr_ecall

theorem decode_ebreak (rest : Bytes) :
    decode (wordBytes ebreak ++ rest) = some (.ebreak, rest) :=
  decode_eq_of_decodeInstr ebreak_isWord decodeInstr_ebreak

theorem ecall_ne_ebreak : ecall ≠ ebreak := by
  intro h
  cases h

end Lore.RiscvDecode
