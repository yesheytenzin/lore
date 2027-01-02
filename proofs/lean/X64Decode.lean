import X64Encode

/-!
# Decoder for the canonical x86-64 encodings in `X64Encode.lean`

This module defines a concrete decoder for the exact canonical byte encodings
emitted by `X64Encode.lean`:

* `mov r64, r64` (`REX.W 89 /r`)
* `alu r64, r64` (`REX.W <alu-opcode> /r`)
* `mov r64, imm64` (`REX.W B8+rd imm64`)
* `push r64` (`REX.B 50+rd`) and `pop r64` (`REX.B 58+rd`)
* `retq` (`C3`), `syscall` (`0F 05`)
* `jmp rel32` (`E9 id`), `call rel32` (`E8 id`), `jcc rel32` (`0F 8x id`)

All decoders validate the prefix, opcode and ModRM/register/immediate ranges,
and return the remaining byte list so that exact consumption is part of every
round-trip theorem.  All proofs are constructive and complete.
-/

namespace Lore.X64Decode

open Lore.X64Encode

/-- Parsed fields of a REX prefix byte (`0x40..0x4F`). -/
structure RexFields where
  w : Bool
  r : Bool
  x : Bool
  b : Bool
  deriving DecidableEq, Repr

/-- Parse a REX prefix byte; reject anything outside `0x40..0x4F`. -/
def parseRex (byte : Nat) : Option RexFields :=
  if byte < 0x40 then none
  else if byte < 0x50 then
    some ⟨ (byte / 8) % 2 == 1
         , (byte / 4) % 2 == 1
         , (byte / 2) % 2 == 1
         , byte % 2 == 1 ⟩
  else none

theorem parseRex_rex (w r x b : Bool) :
    parseRex (rex w r x b) = some ⟨ w, r, x, b ⟩ := by
  cases w <;> cases r <;> cases x <;> cases b <;> decide

/-- Parse a register-register ModRM byte (`mod = 3`), returning
    `(regLow, rmLow)` each in `0..7`. -/
def decodeModRM (byte : Nat) : Option (Nat × Nat) :=
  if byte < 0xC0 then none
  else if byte < 0x100 then
    some ((byte / 8) % 8, byte % 8)
  else none

theorem decodeModRM_modrmRR (reg rm : Nat) :
    decodeModRM (modrmRR reg rm) = some (reg % 8, rm % 8) := by
  have hreg : reg % 8 < 8 := Nat.mod_lt _ (by decide)
  have hrm : rm % 8 < 8 := Nat.mod_lt _ (by decide)
  unfold decodeModRM modrmRR
  rw [Nat.shiftLeft_eq]
  have h1 : ¬ (0xC0 + reg % 8 * 2 ^ 3 + rm % 8 < 0xC0) := by omega
  have h2 : 0xC0 + reg % 8 * 2 ^ 3 + rm % 8 < 0x100 := by omega
  have hdiv : ((0xC0 + reg % 8 * 2 ^ 3 + rm % 8) / 8) % 8 = reg % 8 := by omega
  have hmod : (0xC0 + reg % 8 * 2 ^ 3 + rm % 8) % 8 = rm % 8 := by omega
  simp only [h1, h2, ite_false, ite_true, hdiv, hmod]

/-- Construct a register from a 3-bit low field plus the REX extension bit. -/
def mkReg (lo : Nat) (hi : Bool) : Option Reg :=
  let n := lo + (if hi then 8 else 0)
  if h : n < 16 then some ⟨ n, h ⟩ else none

theorem mkReg_mod (r : Reg) :
    mkReg (r.num % 8) (decide (8 ≤ r.num)) = some r := by
  have hnum := r.h
  unfold mkReg
  by_cases hhigh : 8 ≤ r.num
  · have hmod : r.num % 8 + 8 = r.num := by omega
    simp only [decide_eq_true hhigh, ite_true, hmod]
    have hlt : r.num < 16 := hnum
    simp [hlt]
  · have hlt8 : r.num < 8 := by omega
    have hmod : r.num % 8 = r.num := Nat.mod_eq_of_lt hlt8
    simp only [decide_eq_false hhigh, Bool.false_eq_true, ite_false, hmod]
    have hlt : r.num < 16 := hnum
    simp [hlt]

/-- Inverse of `aluOpcode`. -/
def aluOpOfCode (b : Nat) : Option AluOp :=
  if b = aluOpcode .add then some .add
  else if b = aluOpcode .or then some .or
  else if b = aluOpcode .adc then some .adc
  else if b = aluOpcode .sbb then some .sbb
  else if b = aluOpcode .and then some .and
  else if b = aluOpcode .sub then some .sub
  else if b = aluOpcode .xor then some .xor
  else if b = aluOpcode .cmp then some .cmp
  else none

theorem aluOpOfCode_opcode (op : AluOp) :
    aluOpOfCode (aluOpcode op) = some op := by
  cases op <;> decide

theorem aluOpcode_ne_mov (op : AluOp) : aluOpcode op ≠ 0x89 := by
  cases op <;> decide

/-- Inverse of `condOpcode`. -/
def condOfOpcode (b : Nat) : Option Cond :=
  if b = 0x80 then some .jo
  else if b = 0x81 then some .jno
  else if b = 0x82 then some .jb
  else if b = 0x83 then some .jae
  else if b = 0x84 then some .je
  else if b = 0x85 then some .jne
  else if b = 0x86 then some .jbe
  else if b = 0x87 then some .ja
  else if b = 0x88 then some .js
  else if b = 0x89 then some .jns
  else if b = 0x8A then some .jp
  else if b = 0x8B then some .jnp
  else if b = 0x8C then some .jl
  else if b = 0x8D then some .jge
  else if b = 0x8E then some .jle
  else if b = 0x8F then some .jg
  else none

theorem condOfOpcode_opcode (c : Cond) :
    condOfOpcode (condOpcode c) = some c := by
  cases c <;> decide

/-- Decode four little-endian bytes, validating each byte range. -/
def decodeImm32 (bs : Bytes) : Option (Nat × Bytes) :=
  match bs with
  | b0 :: b1 :: b2 :: b3 :: rest =>
    if b0 < 256 ∧ b1 < 256 ∧ b2 < 256 ∧ b3 < 256 then
      some (b0 + 256 * b1 + 65536 * b2 + 16777216 * b3, rest)
    else none
  | _ => none

theorem decodeImm32_imm32 (v : Nat) (rest : Bytes) :
    decodeImm32 (imm32 v ++ rest) =
      some (v % 4294967296, rest) := by
  have h0 : v % 256 < 256 := Nat.mod_lt _ (by decide)
  have h1 : (v / 256) % 256 < 256 := Nat.mod_lt _ (by decide)
  have h2 : (v / 65536) % 256 < 256 := Nat.mod_lt _ (by decide)
  have h3 : (v / 16777216) % 256 < 256 := Nat.mod_lt _ (by decide)
  unfold decodeImm32 imm32
  simp [h0, h1, h2, h3]
  omega

theorem decodeImm32_bound (bs : Bytes) (v : Nat) (rest : Bytes)
    (h : decodeImm32 bs = some (v, rest)) : v < 4294967296 := by
  cases bs with
  | nil => simp [decodeImm32] at h
  | cons b0 r1 =>
    cases r1 with
    | nil => simp [decodeImm32] at h
    | cons b1 r2 =>
      cases r2 with
      | nil => simp [decodeImm32] at h
      | cons b2 r3 =>
        cases r3 with
        | nil => simp [decodeImm32] at h
        | cons b3 rest' =>
          by_cases hc : b0 < 256 ∧ b1 < 256 ∧ b2 < 256 ∧ b3 < 256
          · simp only [decodeImm32, hc, ite_true, Option.some.injEq,
              Prod.mk.injEq] at h
            rcases h with ⟨rfl, rfl⟩
            rcases hc with ⟨hb0, hb1, hb2, hb3⟩
            omega
          · simp [decodeImm32, hc] at h

/-- Decode eight little-endian bytes, validating each byte range. -/
def decodeImm64 (bs : Bytes) : Option (Nat × Bytes) :=
  match bs with
  | b0 :: b1 :: b2 :: b3 :: b4 :: b5 :: b6 :: b7 :: rest =>
    if b0 < 256 ∧ b1 < 256 ∧ b2 < 256 ∧ b3 < 256 ∧
       b4 < 256 ∧ b5 < 256 ∧ b6 < 256 ∧ b7 < 256 then
      some ( b0 + 256 * b1 + 65536 * b2 + 16777216 * b3
           + 4294967296 * b4 + 1099511627776 * b5
           + 281474976710656 * b6 + 72057594037927936 * b7
           , rest)
    else none
  | _ => none

theorem decodeImm64_imm64 (v : Nat) (rest : Bytes) :
    decodeImm64 (imm64 v ++ rest) =
      some (v % 18446744073709551616, rest) := by
  have h0 : v % 256 < 256 := Nat.mod_lt _ (by decide)
  have h1 : (v / 256) % 256 < 256 := Nat.mod_lt _ (by decide)
  have h2 : (v / 65536) % 256 < 256 := Nat.mod_lt _ (by decide)
  have h3 : (v / 16777216) % 256 < 256 := Nat.mod_lt _ (by decide)
  have h4 : (v / 4294967296) % 256 < 256 := Nat.mod_lt _ (by decide)
  have h5 : (v / 1099511627776) % 256 < 256 := Nat.mod_lt _ (by decide)
  have h6 : (v / 281474976710656) % 256 < 256 := Nat.mod_lt _ (by decide)
  have h7 : (v / 72057594037927936) % 256 < 256 := Nat.mod_lt _ (by decide)
  unfold decodeImm64 imm64
  simp [h0, h1, h2, h3, h4, h5, h6, h7]
  omega

theorem decodeImm64_bound (bs : Bytes) (v : Nat) (rest : Bytes)
    (h : decodeImm64 bs = some (v, rest)) : v < 18446744073709551616 := by
  cases bs with
  | nil => simp [decodeImm64] at h
  | cons b0 r1 =>
    cases r1 with
    | nil => simp [decodeImm64] at h
    | cons b1 r2 =>
      cases r2 with
      | nil => simp [decodeImm64] at h
      | cons b2 r3 =>
        cases r3 with
        | nil => simp [decodeImm64] at h
        | cons b3 r4 =>
          cases r4 with
          | nil => simp [decodeImm64] at h
          | cons b4 r5 =>
            cases r5 with
            | nil => simp [decodeImm64] at h
            | cons b5 r6 =>
              cases r6 with
              | nil => simp [decodeImm64] at h
              | cons b6 r7 =>
                cases r7 with
                | nil => simp [decodeImm64] at h
                | cons b7 rest' =>
                  by_cases hc : b0 < 256 ∧ b1 < 256 ∧ b2 < 256 ∧ b3 < 256 ∧
                      b4 < 256 ∧ b5 < 256 ∧ b6 < 256 ∧ b7 < 256
                  · simp only [decodeImm64, hc, ite_true, Option.some.injEq,
                      Prod.mk.injEq] at h
                    rcases h with ⟨rfl, rfl⟩
                    rcases hc with ⟨hb0, hb1, hb2, hb3, hb4, hb5, hb6, hb7⟩
                    omega
                  · simp [decodeImm64, hc] at h

/-- Decode `mov r64, r64` (`REX.W 89 /r`). -/
def decodeMovRR (bs : Bytes) : Option (Reg × Reg × Bytes) :=
  match bs with
  | b0 :: b1 :: b2 :: rest =>
    match parseRex b0 with
    | some rex =>
      if rex.w = true ∧ rex.x = false ∧ b1 = 0x89 then
        match decodeModRM b2 with
        | some (regLo, rmLo) =>
          match mkReg regLo rex.r, mkReg rmLo rex.b with
          | some src, some dst => some (dst, src, rest)
          | _, _ => none
        | none => none
      else none
    | none => none
  | _ => none

theorem mod8_mod8 (n : Nat) : n % 8 % 8 = n % 8 := by
  have h : n % 8 < 8 := Nat.mod_lt _ (by decide)
  exact Nat.mod_eq_of_lt h

theorem decodeMovRR_movRR (dst src : Reg) (rest : Bytes) :
    decodeMovRR (movRR dst src ++ rest) = some (dst, src, rest) := by
  unfold decodeMovRR movRR
  simp [List.cons_append, List.nil_append, parseRex_rex,
    decodeModRM_modrmRR, mod8_mod8]
  rw [mkReg_mod src, mkReg_mod dst]

theorem decodeMovRR_bounds {bs rest : Bytes} {dst src : Reg}
    (_h : decodeMovRR bs = some (dst, src, rest)) :
    dst.num < 16 ∧ src.num < 16 := by
  exact ⟨dst.h, src.h⟩

/-- Decode `alu r64, r64` (`REX.W <alu-op> /r`). -/
def decodeAluRR (bs : Bytes) : Option (AluOp × Reg × Reg × Bytes) :=
  match bs with
  | b0 :: b1 :: b2 :: rest =>
    match parseRex b0, aluOpOfCode b1, decodeModRM b2 with
    | some rex, some op, some (regLo, rmLo) =>
      if rex.w = true ∧ rex.x = false then
        match mkReg regLo rex.r, mkReg rmLo rex.b with
        | some src, some dst => some (op, dst, src, rest)
        | _, _ => none
      else none
    | _, _, _ => none
  | _ => none

theorem decodeAluRR_aluRR (op : AluOp) (dst src : Reg) (rest : Bytes) :
    decodeAluRR (aluRR op dst src ++ rest) = some (op, dst, src, rest) := by
  unfold decodeAluRR aluRR
  simp [List.cons_append, List.nil_append, parseRex_rex,
    aluOpOfCode_opcode, decodeModRM_modrmRR, mod8_mod8]
  rw [mkReg_mod src, mkReg_mod dst]

theorem decodeAluRR_bounds {bs rest : Bytes} {op : AluOp} {dst src : Reg}
    (_h : decodeAluRR bs = some (op, dst, src, rest)) :
    dst.num < 16 ∧ src.num < 16 := by
  exact ⟨dst.h, src.h⟩

/-- Decode `mov r64, imm64` (`REX.W B8+rd imm64`). -/
def decodeMovImm64 (bs : Bytes) : Option (Reg × Nat × Bytes) :=
  match bs with
  | b0 :: b1 :: rest =>
    match parseRex b0 with
    | some rex =>
      if rex.w = true ∧ rex.r = false ∧ rex.x = false ∧
         0xB8 ≤ b1 ∧ b1 < 0xC0 then
        match mkReg (b1 - 0xB8) rex.b with
        | some dst =>
          match decodeImm64 rest with
          | some (imm, rest') => some (dst, imm, rest')
          | none => none
        | none => none
      else none
    | none => none
  | _ => none

theorem decodeMovImm64_movImm64 (dst : Reg) (v : Nat) (rest : Bytes) :
    decodeMovImm64 (movImm64 dst v ++ rest) =
      some (dst, v % 18446744073709551616, rest) := by
  unfold decodeMovImm64 movImm64
  simp only [List.cons_append, List.nil_append, parseRex_rex,
    decodeImm64_imm64, Option.some.injEq, Prod.mk.injEq]
  have hb : 0xB8 ≤ 0xB8 + dst.num % 8 ∧ 0xB8 + dst.num % 8 < 0xC0 := by
    have hlt := Nat.mod_lt dst.num (by decide : 0 < 8)
    omega
  have hcond : (true = true ∧ false = false ∧ false = false ∧
      0xB8 ≤ 0xB8 + dst.num % 8 ∧ 0xB8 + dst.num % 8 < 0xC0) := by
    simp [hb]
  simp only [hcond, ite_true]
  have hsub : 0xB8 + dst.num % 8 - 0xB8 = dst.num % 8 := by omega
  simp only [hsub]
  rw [mkReg_mod dst]
  simp

theorem decodeMovImm64_bound (bs : Bytes) (dst : Reg) (imm : Nat) (rest : Bytes)
    (h : decodeMovImm64 bs = some (dst, imm, rest)) :
    imm < 18446744073709551616 := by
  cases bs with
  | nil => simp [decodeMovImm64] at h
  | cons b0 rest0 =>
    cases rest0 with
    | nil => simp [decodeMovImm64] at h
    | cons b1 rest1 =>
      simp only [decodeMovImm64] at h
      cases hr : parseRex b0 with
      | none => simp [hr] at h
      | some rex =>
        simp only [hr] at h
        by_cases hc : rex.w = true ∧ rex.r = false ∧ rex.x = false ∧
            0xB8 ≤ b1 ∧ b1 < 0xC0
        · simp only [hc, ite_true] at h
          cases hm : mkReg (b1 - 0xB8) rex.b with
          | none => simp [hm] at h
          | some dst' =>
            simp only [hm] at h
            cases hd : decodeImm64 rest1 with
            | none => simp [hd] at h
            | some p =>
              rcases p with ⟨imm', r'⟩
              simp only [hd, Option.some.injEq, Prod.mk.injEq] at h
              rcases h with ⟨rfl, rfl, rfl⟩
              exact decodeImm64_bound rest1 imm rest hd
        · simp [decodeMovImm64, hr, hc] at h

/-- Decode `push r64` (`REX.B 50+rd`). -/
def decodePushR (bs : Bytes) : Option (Reg × Bytes) :=
  match bs with
  | b0 :: b1 :: rest =>
    match parseRex b0 with
    | some rex =>
      if rex.w = false ∧ rex.r = false ∧ rex.x = false ∧
         0x50 ≤ b1 ∧ b1 < 0x58 then
        match mkReg (b1 - 0x50) rex.b with
        | some r => some (r, rest)
        | none => none
      else none
    | none => none
  | _ => none

theorem decodePushR_pushR (r : Reg) (rest : Bytes) :
    decodePushR (pushR r ++ rest) = some (r, rest) := by
  unfold decodePushR pushR
  simp only [List.cons_append, List.nil_append, parseRex_rex,
    Option.some.injEq, Prod.mk.injEq]
  have hb : 0x50 ≤ 0x50 + r.num % 8 ∧ 0x50 + r.num % 8 < 0x58 := by
    have hlt := Nat.mod_lt r.num (by decide : 0 < 8)
    omega
  have hcond : (false = false ∧ false = false ∧ false = false ∧
      0x50 ≤ 0x50 + r.num % 8 ∧ 0x50 + r.num % 8 < 0x58) := by
    simp [hb]
  simp only [hcond, ite_true]
  have hsub : 0x50 + r.num % 8 - 0x50 = r.num % 8 := by omega
  simp only [hsub]
  rw [mkReg_mod r]
  simp

/-- Decode `pop r64` (`REX.B 58+rd`). -/
def decodePopR (bs : Bytes) : Option (Reg × Bytes) :=
  match bs with
  | b0 :: b1 :: rest =>
    match parseRex b0 with
    | some rex =>
      if rex.w = false ∧ rex.r = false ∧ rex.x = false ∧
         0x58 ≤ b1 ∧ b1 < 0x60 then
        match mkReg (b1 - 0x58) rex.b with
        | some r => some (r, rest)
        | none => none
      else none
    | none => none
  | _ => none

theorem decodePopR_popR (r : Reg) (rest : Bytes) :
    decodePopR (popR r ++ rest) = some (r, rest) := by
  unfold decodePopR popR
  simp only [List.cons_append, List.nil_append, parseRex_rex,
    Option.some.injEq, Prod.mk.injEq]
  have hb : 0x58 ≤ 0x58 + r.num % 8 ∧ 0x58 + r.num % 8 < 0x60 := by
    have hlt := Nat.mod_lt r.num (by decide : 0 < 8)
    omega
  have hcond : (false = false ∧ false = false ∧ false = false ∧
      0x58 ≤ 0x58 + r.num % 8 ∧ 0x58 + r.num % 8 < 0x60) := by
    simp [hb]
  simp only [hcond, ite_true]
  have hsub : 0x58 + r.num % 8 - 0x58 = r.num % 8 := by omega
  simp only [hsub]
  rw [mkReg_mod r]
  simp

/-- Decode `retq` (`C3`). -/
def decodeRetq (bs : Bytes) : Option Bytes :=
  match bs with
  | 0xC3 :: rest => some rest
  | _ => none

theorem decodeRetq_retq (rest : Bytes) :
    decodeRetq (retq ++ rest) = some rest := by
  rfl

/-- Decode `syscall` (`0F 05`). -/
def decodeSyscall (bs : Bytes) : Option Bytes :=
  match bs with
  | 0x0F :: 0x05 :: rest => some rest
  | _ => none

theorem decodeSyscall_syscall (rest : Bytes) :
    decodeSyscall (syscall ++ rest) = some rest := by
  rfl

/-- Decode `jmp rel32` (`E9 id`). -/
def decodeJmpRel32 (bs : Bytes) : Option (Nat × Bytes) :=
  match bs with
  | 0xE9 :: rest =>
    match decodeImm32 rest with
    | some (disp, rest') => some (disp, rest')
    | none => none
  | _ => none

theorem decodeJmpRel32_jmpRel32 (disp : Nat) (rest : Bytes) :
    decodeJmpRel32 (jmpRel32 disp ++ rest) =
      some (disp % 4294967296, rest) := by
  unfold decodeJmpRel32 jmpRel32 rel32
  simp [decodeImm32_imm32]

theorem decodeJmpRel32_bound (bs : Bytes) (disp : Nat) (rest : Bytes)
    (h : decodeJmpRel32 bs = some (disp, rest)) :
    disp < 4294967296 := by
  cases bs with
  | nil => simp [decodeJmpRel32] at h
  | cons b0 rest0 =>
    by_cases hb : b0 = 0xE9
    · subst hb
      simp only [decodeJmpRel32] at h
      cases hd : decodeImm32 rest0 with
      | none => simp [hd] at h
      | some p =>
        rcases p with ⟨d, r⟩
        simp only [hd, Option.some.injEq, Prod.mk.injEq] at h
        rcases h with ⟨rfl, rfl⟩
        exact decodeImm32_bound rest0 d r hd
    · simp [decodeJmpRel32, hb] at h

/-- Decode `call rel32` (`E8 id`). -/
def decodeCallRel32 (bs : Bytes) : Option (Nat × Bytes) :=
  match bs with
  | 0xE8 :: rest =>
    match decodeImm32 rest with
    | some (disp, rest') => some (disp, rest')
    | none => none
  | _ => none

theorem decodeCallRel32_callRel32 (disp : Nat) (rest : Bytes) :
    decodeCallRel32 (callRel32 disp ++ rest) =
      some (disp % 4294967296, rest) := by
  unfold decodeCallRel32 callRel32 rel32
  simp [decodeImm32_imm32]

theorem decodeCallRel32_bound (bs : Bytes) (disp : Nat) (rest : Bytes)
    (h : decodeCallRel32 bs = some (disp, rest)) :
    disp < 4294967296 := by
  cases bs with
  | nil => simp [decodeCallRel32] at h
  | cons b0 rest0 =>
    by_cases hb : b0 = 0xE8
    · subst hb
      simp only [decodeCallRel32] at h
      cases hd : decodeImm32 rest0 with
      | none => simp [hd] at h
      | some p =>
        rcases p with ⟨d, r⟩
        simp only [hd, Option.some.injEq, Prod.mk.injEq] at h
        rcases h with ⟨rfl, rfl⟩
        exact decodeImm32_bound rest0 d r hd
    · simp [decodeCallRel32, hb] at h

/-- Decode `jcc rel32` (`0F 8x id`). -/
def decodeJccRel32 (bs : Bytes) : Option (Cond × Nat × Bytes) :=
  match bs with
  | 0x0F :: b1 :: rest =>
    match condOfOpcode b1 with
    | some c =>
      match decodeImm32 rest with
      | some (disp, rest') => some (c, disp, rest')
      | none => none
    | none => none
  | _ => none

theorem decodeJccRel32_jccRel32 (c : Cond) (disp : Nat) (rest : Bytes) :
    decodeJccRel32 (jccRel32 c disp ++ rest) =
      some (c, disp % 4294967296, rest) := by
  unfold decodeJccRel32 jccRel32
  simp [condOfOpcode_opcode, decodeImm32_imm32]

theorem decodeJccRel32_bound (bs : Bytes) (c : Cond) (disp : Nat) (rest : Bytes)
    (h : decodeJccRel32 bs = some (c, disp, rest)) :
    disp < 4294967296 := by
  cases bs with
  | nil => simp [decodeJccRel32] at h
  | cons b0 rest0 =>
    cases rest0 with
    | nil => simp [decodeJccRel32] at h
    | cons b1 rest1 =>
      by_cases hb : b0 = 0x0F
      · subst hb
        simp only [decodeJccRel32] at h
        cases hc : condOfOpcode b1 with
        | none => simp [hc] at h
        | some cond =>
          simp only [hc] at h
          cases hd : decodeImm32 rest1 with
          | none => simp [hd] at h
          | some p =>
            rcases p with ⟨d, r⟩
            simp only [hd, Option.some.injEq, Prod.mk.injEq] at h
            rcases h with ⟨rfl, rfl, rfl⟩
            exact decodeImm32_bound rest1 d r hd
      · simp [decodeJccRel32, hb] at h


/-! ### Canonical decode-dispatch round trips -/

theorem condOpcode_ne_05 (c : Cond) : condOpcode c ≠ 0x05 := by
  cases c <;> decide

theorem rex_bounds (w r x b : Bool) :
    0x40 ≤ rex w r x b ∧ rex w r x b < 0x50 := by
  cases w <;> cases r <;> cases x <;> cases b <;> decide

theorem rex_ne_0x0F (w r x b : Bool) : rex w r x b ≠ 0x0F := by
  have h := rex_bounds w r x b; omega

theorem rex_ne_0xC3 (w r x b : Bool) : rex w r x b ≠ 0xC3 := by
  have h := rex_bounds w r x b; omega

theorem rex_ne_0xE8 (w r x b : Bool) : rex w r x b ≠ 0xE8 := by
  have h := rex_bounds w r x b; omega

theorem rex_ne_0xE9 (w r x b : Bool) : rex w r x b ≠ 0xE9 := by
  have h := rex_bounds w r x b; omega

theorem aluOpOfCode_ge_40 (b : Nat) (hb : 0x40 ≤ b) :
    aluOpOfCode b = none := by
  have hne : ∀ op : AluOp, b ≠ aluOpcode op := by
    intro op
    cases op <;> simp [aluOpcode] <;> omega
  unfold aluOpOfCode
  simp only [hne, ite_false]

/-- Decode a ModRM byte with `mod = 2` (32-bit displacement), rejecting
    SIB-selected `rm = 4` encodings. -/
def decodeModRMMem (byte : Nat) : Option (Nat × Nat) :=
  if byte < 0x80 then none
  else if byte < 0xC0 then
    let rm := byte % 8
    if rm = 4 then none
    else some ((byte / 8) % 8, rm)
  else none

theorem decodeModRMMem_modrmMemDisp32 (reg base : Nat)
    (hbase : base % 8 ≠ 4) :
    decodeModRMMem (0x80 + ((reg % 8) <<< 3) + (base % 8)) =
      some (reg % 8, base % 8) := by
  have hreg : reg % 8 < 8 := Nat.mod_lt _ (by decide)
  have hb : base % 8 < 8 := Nat.mod_lt _ (by decide)
  unfold decodeModRMMem
  rw [Nat.shiftLeft_eq]
  have hge : ¬ (0x80 + reg % 8 * 2 ^ 3 + base % 8 < 0x80) := by omega
  have hlt : 0x80 + reg % 8 * 2 ^ 3 + base % 8 < 0xC0 := by omega
  have hdiv : ((0x80 + reg % 8 * 2 ^ 3 + base % 8) / 8) % 8 = reg % 8 := by omega
  have hmod : (0x80 + reg % 8 * 2 ^ 3 + base % 8) % 8 = base % 8 := by omega
  have hne : ¬ ((0x80 + reg % 8 * 2 ^ 3 + base % 8) % 8 = 4) := by omega
  have hne' : ¬ (base % 8 = 4) := hbase
  simp only [hge, hlt, ite_false, ite_true, hdiv, hmod, hne', if_false]

/-- Inverse of `setccOpcode`. -/
def setccCondOfOpcode (b : Nat) : Option Cond :=
  if 0x90 ≤ b ∧ b < 0xA0 then condOfOpcode (b - 0x10) else none

theorem setccCondOfOpcode_setcc (c : Cond) :
    setccCondOfOpcode (setccOpcode c) = some c := by
  cases c <;> decide

def decodeSetccAL (bs : Bytes) : Option (Cond × Bytes) :=
  match bs with
  | 0x0F :: b1 :: 0xC0 :: rest =>
    match setccCondOfOpcode b1 with
    | some c => some (c, rest)
    | none => none
  | _ => none

theorem decodeSetccAL_setccAL (c : Cond) (rest : Bytes) :
    decodeSetccAL (setccAL c ++ rest) = some (c, rest) := by
  unfold decodeSetccAL setccAL
  simp [setccCondOfOpcode_setcc]

def decodeMovzxRaxAl (bs : Bytes) : Option Bytes :=
  match bs with
  | 0x48 :: 0x0F :: 0xB6 :: 0xC0 :: rest => some rest
  | _ => none

theorem decodeMovzxRaxAl_movzxRaxAl (rest : Bytes) :
    decodeMovzxRaxAl (movzxRaxAl ++ rest) = some rest := by
  rfl

def decodeCqo (bs : Bytes) : Option Bytes :=
  match bs with
  | 0x48 :: 0x99 :: rest => some rest
  | _ => none

theorem decodeCqo_cqo (rest : Bytes) : decodeCqo (cqo ++ rest) = some rest := by
  rfl

def decodeImulRR (bs : Bytes) :
    Option (Reg × Reg × Bytes) :=
  match bs with
  | b0 :: b1 :: b2 :: b3 :: rest =>
    match parseRex b0, decodeModRM b3 with
    | some rex, some (regLo, rmLo) =>
      if rex.w = true ∧ rex.x = false ∧ b1 = 0x0F ∧ b2 = 0xAF then
        match mkReg regLo rex.r, mkReg rmLo rex.b with
        | some dst, some src => some (dst, src, rest)
        | _, _ => none
      else none
    | _, _ => none
  | _ => none

theorem decodeImulRR_imulRR (dst src : Reg) (rest : Bytes) :
    decodeImulRR (imulRR dst src ++ rest) = some (dst, src, rest) := by
  unfold decodeImulRR imulRR
  simp [List.cons_append, List.nil_append, parseRex_rex,
    decodeModRM_modrmRR, mod8_mod8]
  rw [mkReg_mod dst, mkReg_mod src]

def decodeMovLoadMem (bs : Bytes) :
    Option (Reg × Reg × Nat × Bytes) :=
  match bs with
  | b0 :: b1 :: b2 :: rest =>
    match parseRex b0, decodeModRMMem b2 with
    | some rex, some (regLo, rmLo) =>
      if rex.w = true ∧ rex.x = false ∧ b1 = 0x8B then
        match mkReg regLo rex.r, mkReg rmLo rex.b, decodeImm32 rest with
        | some dst, some base, some (disp, rest') =>
          some (dst, base, disp, rest')
        | _, _, _ => none
      else none
    | _, _ => none
  | _ => none

theorem decodeMovLoadMem_movLoadMem (dst base : Reg) (disp : Nat)
    (rest : Bytes) (hbase : base.num % 8 ≠ 4) :
    decodeMovLoadMem (movLoadMem dst base disp ++ rest) =
      some (dst, base, disp % 4294967296, rest) := by
  unfold decodeMovLoadMem movLoadMem
  rw [show [rex true (decide (8 ≤ dst.num)) false (decide (8 ≤ base.num)),
            0x8B, modrmMemDisp32 (dst.num % 8) (base.num % 8)] ++
            imm32 disp ++ rest =
      rex true (decide (8 ≤ dst.num)) false (decide (8 ≤ base.num)) ::
        0x8B :: modrmMemDisp32 (dst.num % 8) (base.num % 8) ::
          (imm32 disp ++ rest) by simp]
  have hdm : decodeModRMMem (modrmMemDisp32 (dst.num % 8) (base.num % 8)) =
      some (dst.num % 8, base.num % 8) := by
    simpa [modrmMemDisp32] using
      decodeModRMMem_modrmMemDisp32 dst.num base.num hbase
  simp [parseRex_rex, hdm, decodeImm32_imm32, mkReg_mod]

def decodeMovStoreMem (bs : Bytes) :
    Option (Reg × Reg × Nat × Bytes) :=
  match bs with
  | b0 :: b1 :: b2 :: rest =>
    match parseRex b0, decodeModRMMem b2 with
    | some rex, some (regLo, rmLo) =>
      if rex.w = true ∧ rex.x = false ∧ b1 = 0x89 then
        match mkReg regLo rex.r, mkReg rmLo rex.b, decodeImm32 rest with
        | some src, some base, some (disp, rest') =>
          some (src, base, disp, rest')
        | _, _, _ => none
      else none
    | _, _ => none
  | _ => none

theorem decodeMovStoreMem_movStoreMem (base src : Reg) (disp : Nat)
    (rest : Bytes) (hbase : base.num % 8 ≠ 4) :
    decodeMovStoreMem (movStoreMem base src disp ++ rest) =
      some (src, base, disp % 4294967296, rest) := by
  unfold decodeMovStoreMem movStoreMem
  rw [show [rex true (decide (8 ≤ src.num)) false (decide (8 ≤ base.num)),
            0x89, modrmMemDisp32 (src.num % 8) (base.num % 8)] ++
            imm32 disp ++ rest =
      rex true (decide (8 ≤ src.num)) false (decide (8 ≤ base.num)) ::
        0x89 :: modrmMemDisp32 (src.num % 8) (base.num % 8) ::
          (imm32 disp ++ rest) by simp]
  have hdm : decodeModRMMem (modrmMemDisp32 (src.num % 8) (base.num % 8)) =
      some (src.num % 8, base.num % 8) := by
    simpa [modrmMemDisp32] using
      decodeModRMMem_modrmMemDisp32 src.num base.num hbase
  simp [parseRex_rex, hdm, decodeImm32_imm32, mkReg_mod]

def decodeGroup3Div (bs : Bytes) :
    Option (Bool × Reg × Bytes) :=
  match bs with
  | b0 :: b1 :: b2 :: rest =>
    match parseRex b0, decodeModRM b2 with
    | some rex, some (subop, rmLo) =>
      if rex.w = true ∧ rex.r = false ∧ rex.x = false ∧ b1 = 0xF7 ∧
          (subop = 6 ∨ subop = 7) then
        match mkReg rmLo rex.b with
        | some r => some (subop = 7, r, rest)
        | none => none
      else none
    | _, _ => none
  | _ => none

theorem decodeModRM_group3 (subop r : Nat) (hs : subop < 8) :
    decodeModRM (0xC0 + subop <<< 3 + r % 8) =
      some (subop, r % 8) := by
  have hr : r % 8 < 8 := Nat.mod_lt _ (by decide)
  have h8 : (2 : Nat) ^ 3 = 8 := by decide
  unfold decodeModRM
  rw [Nat.shiftLeft_eq, h8]
  have hge : ¬ (0xC0 + subop * 8 + r % 8 < 0xC0) := by omega
  have hlt : 0xC0 + subop * 8 + r % 8 < 0x100 := by omega
  have hdiv : (0xC0 + subop * 8 + r % 8) / 8 % 8 = subop := by omega
  have hmod : (0xC0 + subop * 8 + r % 8) % 8 = r % 8 := by omega
  simp [hge, hlt, hdiv, hmod]

theorem decodeGroup3Div_divR (r : Reg) (rest : Bytes) :
    decodeGroup3Div (divR r ++ rest) = some (false, r, rest) := by
  unfold decodeGroup3Div divR group3Modrm
  have hdm := decodeModRM_group3 6 r.num (by decide)
  simp [List.cons_append, List.nil_append, parseRex_rex, hdm, mkReg_mod]

theorem decodeGroup3Div_idivR (r : Reg) (rest : Bytes) :
    decodeGroup3Div (idivR r ++ rest) = some (true, r, rest) := by
  unfold decodeGroup3Div idivR group3Modrm
  have hdm := decodeModRM_group3 7 r.num (by decide)
  simp [List.cons_append, List.nil_append, parseRex_rex, hdm, mkReg_mod]

def decodeUd2 (bs : Bytes) : Option Bytes :=
  match bs with
  | 0x0F :: 0x0B :: rest => some rest
  | _ => none

theorem decodeUd2_ud2 (rest : Bytes) : decodeUd2 (ud2 ++ rest) = some rest := by
  rfl

/-- Decoded instruction form for the encoder's instruction subset. -/
inductive Instr where
  | movRR (dst src : Reg)
  | aluRR (op : AluOp) (dst src : Reg)
  | movImm64 (dst : Reg) (imm : Nat)
  | pushR (r : Reg)
  | popR (r : Reg)
  | retq
  | syscall
  | callRel32 (disp : Nat)
  | jmpRel32 (disp : Nat)
  | jccRel32 (cond : Cond) (disp : Nat)
  | imulRR (dst src : Reg)
  | movLoadMem (dst base : Reg) (disp : Nat)
  | movStoreMem (base src : Reg) (disp : Nat)
  | setccAL (cond : Cond)
  | movzxRaxAl
  | cqo
  | divR (r : Reg)
  | idivR (r : Reg)
  | ud2
  deriving DecidableEq, Repr

/-- General decoder: dispatches on the canonical first-byte/opcode shape and
    returns the decoded instruction together with the unconsumed bytes. -/
def decode (bs : Bytes) : Option (Instr × Bytes) :=
  match bs with
  | [] => none
  | b0 :: rest =>
    if b0 = 0xC3 then
      match decodeRetq bs with
      | some rest' => some (.retq, rest')
      | none => none
    else if b0 = 0xE8 then
      match decodeCallRel32 bs with
      | some (disp, rest') => some (.callRel32 disp, rest')
      | none => none
    else if b0 = 0xE9 then
      match decodeJmpRel32 bs with
      | some (disp, rest') => some (.jmpRel32 disp, rest')
      | none => none
    else if b0 = 0x0F then
      match decodeSyscall bs with
      | some rest' => some (.syscall, rest')
      | none =>
        match decodeUd2 bs with
        | some rest' => some (.ud2, rest')
        | none =>
          match decodeJccRel32 bs with
          | some (cond, disp, rest') => some (.jccRel32 cond disp, rest')
          | none =>
            match decodeSetccAL bs with
            | some (cond, rest') => some (.setccAL cond, rest')
            | none => none
    else
      match parseRex b0 with
      | none => none
      | some _ =>
        match rest with
        | [] => none
        | b1 :: _ =>
          if b1 = 0x89 then
            match decodeMovRR bs with
            | some (dst, src, rest') => some (.movRR dst src, rest')
            | none =>
              match decodeMovStoreMem bs with
              | some (src, base, disp, rest') =>
                some (.movStoreMem base src disp, rest')
              | none => none
          else if b1 = 0x8B then
            match decodeMovLoadMem bs with
            | some (dst, base, disp, rest') =>
              some (.movLoadMem dst base disp, rest')
            | none => none
          else if b1 = 0x0F then
            match decodeImulRR bs with
            | some (dst, src, rest') => some (.imulRR dst src, rest')
            | none =>
              match decodeMovzxRaxAl bs with
              | some rest' => some (.movzxRaxAl, rest')
              | none => none
          else if b1 = 0x99 then
            match decodeCqo bs with
            | some rest' => some (.cqo, rest')
            | none => none
          else
            match aluOpOfCode b1 with
            | some op =>
              match decodeAluRR bs with
              | some (op', dst, src, rest') =>
                if op' = op then some (.aluRR op' dst src, rest') else none
              | none => none
            | none =>
              if 0xB8 ≤ b1 ∧ b1 < 0xC0 then
                match decodeMovImm64 bs with
                | some (dst, imm, rest') => some (.movImm64 dst imm, rest')
                | none => none
              else if 0x50 ≤ b1 ∧ b1 < 0x58 then
                match decodePushR bs with
                | some (r, rest') => some (.pushR r, rest')
                | none => none
              else if 0x58 ≤ b1 ∧ b1 < 0x60 then
                match decodePopR bs with
                | some (r, rest') => some (.popR r, rest')
                | none => none
              else if b1 = 0xF7 then
                match decodeGroup3Div bs with
                | some (isSigned, r, rest') =>
                  if isSigned then some (.idivR r, rest')
                  else some (.divR r, rest')
                | none => none
              else none

theorem aluOpcode_ne_load (op : AluOp) : aluOpcode op ≠ 0x8B := by
  cases op <;> simp [aluOpcode]

theorem aluOpcode_ne_0F (op : AluOp) : aluOpcode op ≠ 0x0F := by
  cases op <;> simp [aluOpcode]

theorem aluOpcode_ne_99 (op : AluOp) : aluOpcode op ≠ 0x99 := by
  cases op <;> simp [aluOpcode]

theorem aluOpcode_ne_F7 (op : AluOp) : aluOpcode op ≠ 0xF7 := by
  cases op <;> simp [aluOpcode]

theorem decode_movRR (dst src : Reg) (rest : Bytes) :
    decode (movRR dst src ++ rest) = some (.movRR dst src, rest) := by
  have hdec : decodeMovRR
      (rex true (decide (8 ≤ src.num)) false (decide (8 ≤ dst.num)) ::
        0x89 :: modrmRR (src.num % 8) (dst.num % 8) :: rest) =
      some (dst, src, rest) := by
    simpa [movRR] using decodeMovRR_movRR dst src rest
  unfold decode
  simp [movRR, hdec, parseRex_rex, rex_ne_0xC3,
    rex_ne_0xE8, rex_ne_0xE9, rex_ne_0x0F]

theorem decode_aluRR (op : AluOp) (dst src : Reg) (rest : Bytes) :
    decode (aluRR op dst src ++ rest) = some (.aluRR op dst src, rest) := by
  have hdec : decodeAluRR
      (rex true (decide (8 ≤ src.num)) false (decide (8 ≤ dst.num)) ::
        aluOpcode op :: modrmRR (src.num % 8) (dst.num % 8) :: rest) =
      some (op, dst, src, rest) := by
    simpa [aluRR] using decodeAluRR_aluRR op dst src rest
  unfold decode
  simp [aluRR, hdec, parseRex_rex, aluOpcode_ne_mov, aluOpcode_ne_load,
    aluOpcode_ne_0F, aluOpcode_ne_99, aluOpOfCode_opcode,
    rex_ne_0xC3, rex_ne_0xE8, rex_ne_0xE9, rex_ne_0x0F]

theorem decode_movImm64 (dst : Reg) (v : Nat) (rest : Bytes) :
    decode (movImm64 dst v ++ rest) =
      some (.movImm64 dst (v % 18446744073709551616), rest) := by
  have hdec : decodeMovImm64
      (rex true false false (decide (8 ≤ dst.num)) ::
        (0xB8 + dst.num % 8) :: (imm64 v ++ rest)) =
      some (dst, v % 18446744073709551616, rest) := by
    simpa [movImm64] using decodeMovImm64_movImm64 dst v rest
  have hb : 0xB8 ≤ 0xB8 + dst.num % 8 ∧ 0xB8 + dst.num % 8 < 0xC0 := by
    have hlt := Nat.mod_lt dst.num (by decide : 0 < 8)
    omega
  have hne89 : 0xB8 + dst.num % 8 ≠ 0x89 := by omega
  have hne8b : 0xB8 + dst.num % 8 ≠ 0x8B := by omega
  have hne0f : 0xB8 + dst.num % 8 ≠ 0x0F := by omega
  have hne99 : 0xB8 + dst.num % 8 ≠ 0x99 := by omega
  have hnef7 : 0xB8 + dst.num % 8 ≠ 0xF7 := by omega
  unfold decode
  simp [movImm64, hdec, parseRex_rex, hne89, hne8b, hne0f, hne99, hnef7,
    aluOpOfCode_ge_40 (0xB8 + dst.num % 8) (by omega), hb,
    rex_ne_0xC3, rex_ne_0xE8, rex_ne_0xE9, rex_ne_0x0F]

theorem decode_pushR (r : Reg) (rest : Bytes) :
    decode (pushR r ++ rest) = some (.pushR r, rest) := by
  have hdec : decodePushR
      (rex false false false (decide (8 ≤ r.num)) ::
        (0x50 + r.num % 8) :: rest) = some (r, rest) := by
    simpa [pushR] using decodePushR_pushR r rest
  have hb : 0x50 ≤ 0x50 + r.num % 8 ∧ 0x50 + r.num % 8 < 0x58 := by
    have hlt := Nat.mod_lt r.num (by decide : 0 < 8)
    omega
  have hne89 : 0x50 + r.num % 8 ≠ 0x89 := by omega
  have hne8b : 0x50 + r.num % 8 ≠ 0x8B := by omega
  have hne0f : 0x50 + r.num % 8 ≠ 0x0F := by omega
  have hne99 : 0x50 + r.num % 8 ≠ 0x99 := by omega
  have hnef7 : 0x50 + r.num % 8 ≠ 0xF7 := by omega
  have hge : 0x40 ≤ 0x50 + r.num % 8 := by omega
  have hnothigh : ¬ (0xB8 ≤ 0x50 + r.num % 8 ∧ 0x50 + r.num % 8 < 0xC0) := by omega
  unfold decode
  simp [pushR, hdec, parseRex_rex, hne89, hne8b, hne0f, hne99, hnef7,
    aluOpOfCode_ge_40 _ hge, hnothigh, hb,
    rex_ne_0xC3, rex_ne_0xE8, rex_ne_0xE9, rex_ne_0x0F]

theorem decode_popR (r : Reg) (rest : Bytes) :
    decode (popR r ++ rest) = some (.popR r, rest) := by
  have hdec : decodePopR
      (rex false false false (decide (8 ≤ r.num)) ::
        (0x58 + r.num % 8) :: rest) = some (r, rest) := by
    simpa [popR] using decodePopR_popR r rest
  have hb : 0x58 ≤ 0x58 + r.num % 8 ∧ 0x58 + r.num % 8 < 0x60 := by
    have hlt := Nat.mod_lt r.num (by decide : 0 < 8)
    omega
  have hne89 : 0x58 + r.num % 8 ≠ 0x89 := by omega
  have hne8b : 0x58 + r.num % 8 ≠ 0x8B := by omega
  have hne0f : 0x58 + r.num % 8 ≠ 0x0F := by omega
  have hne99 : 0x58 + r.num % 8 ≠ 0x99 := by omega
  have hnef7 : 0x58 + r.num % 8 ≠ 0xF7 := by omega
  have hge : 0x40 ≤ 0x58 + r.num % 8 := by omega
  have hnothigh : ¬ (0xB8 ≤ 0x58 + r.num % 8 ∧ 0x58 + r.num % 8 < 0xC0) := by omega
  have hnotpush : ¬ (0x50 ≤ 0x58 + r.num % 8 ∧ 0x58 + r.num % 8 < 0x58) := by omega
  unfold decode
  simp [popR, hdec, parseRex_rex, hne89, hne8b, hne0f, hne99, hnef7,
    aluOpOfCode_ge_40 _ hge, hnothigh, hnotpush, hb,
    rex_ne_0xC3, rex_ne_0xE8, rex_ne_0xE9, rex_ne_0x0F]

theorem decode_retq (rest : Bytes) :
    decode (retq ++ rest) = some (.retq, rest) := by
  unfold decode
  simp [retq, decodeRetq]

theorem decode_syscall (rest : Bytes) :
    decode (syscall ++ rest) = some (.syscall, rest) := by
  unfold decode
  simp [syscall, decodeSyscall]

theorem decode_callRel32 (disp : Nat) (rest : Bytes) :
    decode (callRel32 disp ++ rest) =
      some (.callRel32 (disp % 4294967296), rest) := by
  have hdec : decodeCallRel32 (0xE8 :: (imm32 disp ++ rest)) =
      some (disp % 4294967296, rest) := by
    simpa [callRel32, rel32] using decodeCallRel32_callRel32 disp rest
  unfold decode
  simp [callRel32, rel32, hdec]

theorem decode_jmpRel32 (disp : Nat) (rest : Bytes) :
    decode (jmpRel32 disp ++ rest) =
      some (.jmpRel32 (disp % 4294967296), rest) := by
  have hdec : decodeJmpRel32 (0xE9 :: (imm32 disp ++ rest)) =
      some (disp % 4294967296, rest) := by
    simpa [jmpRel32, rel32] using decodeJmpRel32_jmpRel32 disp rest
  unfold decode
  simp [jmpRel32, rel32, hdec]

theorem decode_jccRel32 (c : Cond) (disp : Nat) (rest : Bytes) :
    decode (jccRel32 c disp ++ rest) =
      some (.jccRel32 c (disp % 4294967296), rest) := by
  have hdec : decodeJccRel32
      (0x0F :: condOpcode c :: (imm32 disp ++ rest)) =
      some (c, disp % 4294967296, rest) := by
    simpa [jccRel32] using decodeJccRel32_jccRel32 c disp rest
  have hsys : decodeSyscall
      (0x0F :: condOpcode c :: (imm32 disp ++ rest)) = none := by
    unfold decodeSyscall condOpcode
    cases c <;> simp
  have hud : decodeUd2
      (0x0F :: condOpcode c :: (imm32 disp ++ rest)) = none := by
    unfold decodeUd2 condOpcode
    cases c <;> simp
  unfold decode
  simp [jccRel32, hdec, hsys, hud]

theorem decode_imulRR (dst src : Reg) (rest : Bytes) :
    decode (imulRR dst src ++ rest) = some (.imulRR dst src, rest) := by
  have hdec : decodeImulRR
      (rex true (decide (8 ≤ dst.num)) false (decide (8 ≤ src.num)) ::
        0x0F :: 0xAF :: modrmRR (dst.num % 8) (src.num % 8) :: rest) =
      some (dst, src, rest) := by
    simpa [imulRR] using decodeImulRR_imulRR dst src rest
  unfold decode
  simp [imulRR, hdec, parseRex_rex, rex_ne_0xC3, rex_ne_0xE8,
    rex_ne_0xE9, rex_ne_0x0F]

theorem decode_movLoadMem (dst base : Reg) (disp : Nat) (rest : Bytes)
    (hbase : base.num % 8 ≠ 4) :
    decode (movLoadMem dst base disp ++ rest) =
      some (.movLoadMem dst base (disp % 4294967296), rest) := by
  have hdec : decodeMovLoadMem
      (rex true (decide (8 ≤ dst.num)) false (decide (8 ≤ base.num)) ::
        0x8B :: modrmMemDisp32 (dst.num % 8) (base.num % 8) ::
          (imm32 disp ++ rest)) =
      some (dst, base, disp % 4294967296, rest) := by
    simpa [movLoadMem] using decodeMovLoadMem_movLoadMem dst base disp rest hbase
  unfold decode
  simp [movLoadMem, hdec, parseRex_rex, rex_ne_0xC3, rex_ne_0xE8,
    rex_ne_0xE9, rex_ne_0x0F]

theorem decode_movStoreMem (base src : Reg) (disp : Nat) (rest : Bytes)
    (hbase : base.num % 8 ≠ 4) :
    decode (movStoreMem base src disp ++ rest) =
      some (.movStoreMem base src (disp % 4294967296), rest) := by
  have hdec : decodeMovStoreMem
      (rex true (decide (8 ≤ src.num)) false (decide (8 ≤ base.num)) ::
        0x89 :: modrmMemDisp32 (src.num % 8) (base.num % 8) ::
          (imm32 disp ++ rest)) =
      some (src, base, disp % 4294967296, rest) := by
    simpa [movStoreMem] using decodeMovStoreMem_movStoreMem base src disp rest hbase
  have hrr : decodeMovRR
      (rex true (decide (8 ≤ src.num)) false (decide (8 ≤ base.num)) ::
        0x89 :: modrmMemDisp32 (src.num % 8) (base.num % 8) ::
          (imm32 disp ++ rest)) = none := by
    unfold decodeMovRR
    have hlt : modrmMemDisp32 (src.num % 8) (base.num % 8) < 0xC0 := by
      unfold modrmMemDisp32
      rw [Nat.shiftLeft_eq]
      have hs := Nat.mod_lt src.num (by decide : 0 < 8)
      have hb := Nat.mod_lt base.num (by decide : 0 < 8)
      omega
    simp [parseRex_rex, decodeModRM, hlt]
  unfold decode
  simp [movStoreMem, hdec, hrr, parseRex_rex, rex_ne_0xC3, rex_ne_0xE8,
    rex_ne_0xE9, rex_ne_0x0F]

theorem decode_setccAL (c : Cond) (rest : Bytes) :
    decode (setccAL c ++ rest) = some (.setccAL c, rest) := by
  have hdec : decodeSetccAL
      (0x0F :: setccOpcode c :: 0xC0 :: rest) = some (c, rest) := by
    simpa [setccAL] using decodeSetccAL_setccAL c rest
  have h05 : setccOpcode c ≠ 0x05 := by cases c <;> decide
  have h0b : setccOpcode c ≠ 0x0B := by cases c <;> decide
  have hj : decodeJccRel32 (0x0F :: setccOpcode c :: 0xC0 :: rest) = none := by
    unfold decodeJccRel32 condOfOpcode
    cases c <;> simp [setccOpcode, condOpcode]
  unfold decode
  simp [setccAL, hdec, h05, h0b, hj, decodeSyscall, decodeUd2]

private theorem parseRex_48 :
    parseRex (0x48 : Nat) = some ⟨true, false, false, false⟩ := by decide

theorem decode_movzxRaxAl (rest : Bytes) :
    decode (movzxRaxAl ++ rest) = some (.movzxRaxAl, rest) := by
  have hdm : decodeModRM 192 = some (0, 0) := by decide
  unfold decode
  simp [movzxRaxAl, parseRex_48, hdm, decodeImulRR, decodeMovzxRaxAl,
    rex_ne_0xC3, rex_ne_0xE8, rex_ne_0xE9, rex_ne_0x0F]

theorem decode_cqo (rest : Bytes) :
    decode (cqo ++ rest) = some (.cqo, rest) := by
  unfold decode
  simp [cqo, parseRex_48, decodeCqo, rex_ne_0xC3, rex_ne_0xE8,
    rex_ne_0xE9, rex_ne_0x0F]

theorem decode_divR (r : Reg) (rest : Bytes) :
    decode (divR r ++ rest) = some (.divR r, rest) := by
  have hdec : decodeGroup3Div
      (rex true false false (decide (8 ≤ r.num)) :: 0xF7 ::
        group3Modrm 6 r.num :: rest) = some (false, r, rest) := by
    simpa [divR] using decodeGroup3Div_divR r rest
  have hop : (0xF7 : Nat) ≠ 0x89 := by decide
  have hload : (0xF7 : Nat) ≠ 0x8B := by decide
  have h0f : (0xF7 : Nat) ≠ 0x0F := by decide
  have h99 : (0xF7 : Nat) ≠ 0x99 := by decide
  unfold decode
  simp [divR, hdec, parseRex_rex, aluOpOfCode, aluOpcode,
    hop, hload, h0f, h99, rex_ne_0xC3, rex_ne_0xE8, rex_ne_0xE9,
    rex_ne_0x0F]

theorem decode_idivR (r : Reg) (rest : Bytes) :
    decode (idivR r ++ rest) = some (.idivR r, rest) := by
  have hdec : decodeGroup3Div
      (rex true false false (decide (8 ≤ r.num)) :: 0xF7 ::
        group3Modrm 7 r.num :: rest) = some (true, r, rest) := by
    simpa [idivR] using decodeGroup3Div_idivR r rest
  have hop : (0xF7 : Nat) ≠ 0x89 := by decide
  have hload : (0xF7 : Nat) ≠ 0x8B := by decide
  have h0f : (0xF7 : Nat) ≠ 0x0F := by decide
  have h99 : (0xF7 : Nat) ≠ 0x99 := by decide
  unfold decode
  simp [idivR, hdec, parseRex_rex, aluOpOfCode, aluOpcode,
    hop, hload, h0f, h99, rex_ne_0xC3, rex_ne_0xE8, rex_ne_0xE9,
    rex_ne_0x0F]

theorem decode_ud2 (rest : Bytes) :
    decode (ud2 ++ rest) = some (.ud2, rest) := by
  have hsys : decodeSyscall (0x0F :: 0x0B :: rest) = none := by
    unfold decodeSyscall; simp
  have hud : decodeUd2 (0x0F :: 0x0B :: rest) = some rest := rfl
  unfold decode
  simp [ud2, hsys, hud]

end Lore.X64Decode
