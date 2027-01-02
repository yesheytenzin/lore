import A64Encode

/-!
# Decoder for the canonical AArch64 encodings in `A64Encode.lean`

This module defines a byte-level decoder for the exact 32-bit instruction
words produced by `A64Encode.lean`:

* `movz` / `movk` (`imm16`, `hw`)
* `mov` (the `orr xd, xzr, xm` alias) and shifted-register `orr`
* `add` / `sub` immediate and shifted-register forms
* `and` / `orr` / `eor` shifted-register forms
* `ldr` / `str` unsigned-offset forms
* `b`, `bl`, `b.cond`, `ret`, `svc`

The decoder consumes exactly four little-endian bytes, validates the fixed
opcode bits, and returns the normalized encoding fields together with the
remaining bytes.  `mov` is architecturally identical to `orr xd, xzr, xm`, so
the decoder canonically returns `.mov` for the `rn = 31` encoding.

All proofs are constructive and complete.
-/

namespace Lore.A64Decode

open Lore.A64Encode

abbrev Bytes := List Nat

/-- Construct a register from a 5-bit field. -/
def mkReg5 (n : Nat) : Option Reg :=
  if h : n < 32 then some ⟨n, h⟩ else none

theorem mkReg5_of (r : Reg) : mkReg5 r.num = some r := by
  cases r with
  | mk n hn => simp [mkReg5, hn]

/-- Fixed opcode fields (`word >> shift`) for the canonical encodings. -/
def opMovz : Nat := 0x1A5   -- 0xD2800000 >> 23
def opMovk : Nat := 0x1E5   -- 0xF2800000 >> 23
def opAddImm : Nat := 0x244 -- 0x91000000 >> 22
def opSubImm : Nat := 0x344 -- 0xD1000000 >> 22
def opAddReg : Nat := 0x458 -- 0x8B000000 >> 21
def opSubReg : Nat := 0x658 -- 0xCB000000 >> 21
def opAndReg : Nat := 0x450 -- 0x8A000000 >> 21
def opOrrReg : Nat := 0x550 -- 0xAA000000 >> 21
def opEorReg : Nat := 0x650 -- 0xCA000000 >> 21
def opLdr : Nat := 0x3E5   -- 0xF9400000 >> 22
def opStr : Nat := 0x3E4   -- 0xF9000000 >> 22
def opB : Nat := 0x5       -- 0x14000000 >> 26
def opBl : Nat := 0x25     -- 0x94000000 >> 26
def opBCond : Nat := 0x54  -- 0x54000000 >> 24
def opSvc : Nat := 0x6A0   -- 0xD4000001 >> 21
def opAddsReg : Nat := 0x558 -- 0xAB000000 >> 21
def opSubsReg : Nat := 0x758 -- 0xEB000000 >> 21
def opMadd : Nat := 0x4D8    -- 0x9B000000 >> 21
def opSmulh : Nat := 0x4DA   -- 0x9B400000 >> 21
def opDiv : Nat := 0x4D6     -- 0x9AC00000 >> 21
def opSel : Nat := 0x4D4     -- 0x9A800000 >> 21
def opAsr63 : Nat := 0x24DFFF -- 0x937FFC00 >> 10

/-- Decoded instruction form for the encoder's instruction subset. -/
inductive Instr where
  | movz (rd : Reg) (imm16 hw : Nat)
  | movk (rd : Reg) (imm16 hw : Nat)
  | mov (rd rm : Reg)
  | addImm (rd rn : Reg) (imm12 : Nat)
  | subImm (rd rn : Reg) (imm12 : Nat)
  | addReg (rd rn rm : Reg)
  | subReg (rd rn rm : Reg)
  | andReg (rd rn rm : Reg)
  | orrReg (rd rn rm : Reg)
  | eorReg (rd rn rm : Reg)
  | ldr (rt rn : Reg) (off : Nat)
  | str (rt rn : Reg) (off : Nat)
  | b (imm26 : Nat)
  | bl (imm26 : Nat)
  | bCond (cond : Cond) (imm19 : Nat)
  | ret
  | svc (imm16 : Nat)
  | addsReg (rd rn rm : Reg)
  | subsReg (rd rn rm : Reg)
  | mul (rd rn rm : Reg)
  | msub (rd rn rm ra : Reg)
  | smulh (rd rn rm : Reg)
  | udiv (rd rn rm : Reg)
  | sdiv (rd rn rm : Reg)
  | csel (rd rn rm : Reg) (cond : Cond)
  | csinc (rd rn rm : Reg) (cond : Cond)
  | asr63 (rd rn : Reg)
  | udf
  deriving DecidableEq, Repr

/-- Field-range invariant for decoded instructions. -/
def Instr.WellFormed : Instr → Prop
  | .movz _ imm hw => imm < 65536 ∧ hw < 4
  | .movk _ imm hw => imm < 65536 ∧ hw < 4
  | .mov _ _ => True
  | .addImm _ _ imm => imm < 4096
  | .subImm _ _ imm => imm < 4096
  | .addReg _ _ _ => True
  | .subReg _ _ _ => True
  | .andReg _ _ _ => True
  | .orrReg _ _ _ => True
  | .eorReg _ _ _ => True
  | .ldr _ _ off => off % 8 = 0 ∧ off < 32768
  | .str _ _ off => off % 8 = 0 ∧ off < 32768
  | .b imm => imm < 67108864
  | .bl imm => imm < 67108864
  | .bCond _ imm => imm < 524288
  | .ret => True
  | .svc imm => imm < 65536
  | .addsReg _ _ _ => True
  | .subsReg _ _ _ => True
  | .mul _ _ _ => True
  | .msub _ _ _ _ => True
  | .smulh _ _ _ => True
  | .udiv _ _ _ => True
  | .sdiv _ _ _ => True
  | .csel _ _ _ _ => True
  | .csinc _ _ _ _ => True
  | .asr63 _ _ => True
  | .udf => True

/-- Delete the first register field `(w % 32)` to a `Reg`. -/
private def decodeRd (w : Nat) : Option Reg := mkReg5 (w % 32)

/-- Decode `word >> shift % 32` to a `Reg`. -/
private def decodeRegField (w shift : Nat) : Option Reg :=
  mkReg5 ((w / 2 ^ shift) % 32)

/-- Decode a 32-bit AArch64 instruction word. -/
def decodeWord (w0 : Nat) : Option Instr :=
  let w := w0 % 4294967296
  if w / 8388608 = opMovz then
    match decodeRd w with
    | some rd => some (.movz rd ((w / 32) % 65536) ((w / 2097152) % 4))
    | none => none
  else if w / 8388608 = opMovk then
    match decodeRd w with
    | some rd => some (.movk rd ((w / 32) % 65536) ((w / 2097152) % 4))
    | none => none
  else if w / 4194304 = opAddImm then
    match decodeRd w, decodeRegField w 5 with
    | some rd, some rn =>
      some (.addImm rd rn ((w / 1024) % 4096))
    | _, _ => none
  else if w / 4194304 = opSubImm then
    match decodeRd w, decodeRegField w 5 with
    | some rd, some rn =>
      some (.subImm rd rn ((w / 1024) % 4096))
    | _, _ => none
  else if w / 2097152 = opAddReg then
    match decodeRd w, decodeRegField w 5, decodeRegField w 16 with
    | some rd, some rn, some rm => some (.addReg rd rn rm)
    | _, _, _ => none
  else if w / 2097152 = opSubReg then
    match decodeRd w, decodeRegField w 5, decodeRegField w 16 with
    | some rd, some rn, some rm => some (.subReg rd rn rm)
    | _, _, _ => none
  else if w / 2097152 = opAndReg then
    match decodeRd w, decodeRegField w 5, decodeRegField w 16 with
    | some rd, some rn, some rm => some (.andReg rd rn rm)
    | _, _, _ => none
  else if w / 2097152 = opOrrReg then
    match decodeRd w, decodeRegField w 5, decodeRegField w 16 with
    | some rd, some rn, some rm =>
      if rn.num = 31 then some (.mov rd rm) else some (.orrReg rd rn rm)
    | _, _, _ => none
  else if w / 2097152 = opEorReg then
    match decodeRd w, decodeRegField w 5, decodeRegField w 16 with
    | some rd, some rn, some rm => some (.eorReg rd rn rm)
    | _, _, _ => none
  else if w / 4194304 = opLdr then
    match decodeRd w, decodeRegField w 5 with
    | some rt, some rn =>
      some (.ldr rt rn (((w / 1024) % 4096) * 8))
    | _, _ => none
  else if w / 4194304 = opStr then
    match decodeRd w, decodeRegField w 5 with
    | some rt, some rn =>
      some (.str rt rn (((w / 1024) % 4096) * 8))
    | _, _ => none
  else if w / 67108864 = opB then
    some (.b (w % 67108864))
  else if w / 67108864 = opBl then
    some (.bl (w % 67108864))
  else if w / 16777216 = opBCond then
    match condOfCode (w % 16) with
    | some c => some (.bCond c ((w / 32) % 524288))
    | none => none
  else if w = ret then
    some .ret
  else if w / 2097152 = opSvc ∧ w % 32 = 1 then
    some (.svc ((w / 32) % 65536))
  else if w / 2097152 = opAddsReg then
    match decodeRd w, decodeRegField w 5, decodeRegField w 16 with
    | some rd, some rn, some rm => some (.addsReg rd rn rm)
    | _, _, _ => none
  else if w / 2097152 = opSubsReg then
    match decodeRd w, decodeRegField w 5, decodeRegField w 16 with
    | some rd, some rn, some rm => some (.subsReg rd rn rm)
    | _, _, _ => none
  else if w / 2097152 = opMadd then
    match decodeRd w, decodeRegField w 5, decodeRegField w 16 with
    | some rd, some rn, some rm =>
      match mkReg5 ((w / 1024) % 32) with
      | some ra =>
        if (w / 32768) % 2 = 1 then some (.msub rd rn rm ra)
        else if ra.num = 31 then some (.mul rd rn rm)
        else none
      | none => none
    | _, _, _ => none
  else if w / 2097152 = opSmulh then
    match decodeRd w, decodeRegField w 5, decodeRegField w 16 with
    | some rd, some rn, some rm =>
      if (w / 1024) % 64 = 31 then some (.smulh rd rn rm) else none
    | _, _, _ => none
  else if w / 2097152 = opDiv then
    match decodeRd w, decodeRegField w 5, decodeRegField w 16 with
    | some rd, some rn, some rm =>
      match (w / 1024) % 64 with
      | 2 => some (.udiv rd rn rm)
      | 3 => some (.sdiv rd rn rm)
      | _ => none
    | _, _, _ => none
  else if w / 2097152 = opSel then
    match decodeRd w, decodeRegField w 5, decodeRegField w 16 with
    | some rd, some rn, some rm =>
      match condOfCode ((w / 4096) % 16) with
      | some c =>
        if (w / 1024) % 2 = 0 then some (.csel rd rn rm c)
        else some (.csinc rd rn rm c)
      | none => none
    | _, _, _ => none
  else if w / 1024 = opAsr63 then
    match decodeRd w, decodeRegField w 5 with
    | some rd, some rn => some (.asr63 rd rn)
    | _, _ => none
  else if w = 0 then
    some .udf
  else none
where
  condOfCode (n : Nat) : Option Cond :=
    match n with
    | 0 => some .eq
    | 1 => some .ne
    | 2 => some .cs
    | 3 => some .cc
    | 4 => some .mi
    | 5 => some .pl
    | 6 => some .vs
    | 7 => some .vc
    | 8 => some .hi
    | 9 => some .ls
    | 10 => some .ge
    | 11 => some .lt
    | 12 => some .gt
    | 13 => some .le
    | _ => none

theorem condOfCode_condCode (c : Cond) :
    decodeWord.condOfCode (condCode c) = some c := by
  cases c <;> rfl

/-- Decode four little-endian bytes, validating each byte range and consuming
    exactly four bytes. -/
def decodeBytes (bs : Bytes) : Option (Instr × Bytes) :=
  match bs with
  | b0 :: b1 :: b2 :: b3 :: rest =>
    if b0 < 256 ∧ b1 < 256 ∧ b2 < 256 ∧ b3 < 256 then
      match decodeWord (b0 + 256 * b1 + 65536 * b2 + 16777216 * b3) with
      | some i => some (i, rest)
      | none => none
    else none
  | _ => none

theorem decodeBytes_wordBytes (w : Nat) (rest : Bytes) :
    decodeBytes (wordBytes w ++ rest) =
      match decodeWord (w % 4294967296) with
      | some i => some (i, rest)
      | none => none := by
  have h0 : w % 256 < 256 := Nat.mod_lt _ (by decide)
  have h1 : (w / 256) % 256 < 256 := Nat.mod_lt _ (by decide)
  have h2 : (w / 65536) % 256 < 256 := Nat.mod_lt _ (by decide)
  have h3 : (w / 16777216) % 256 < 256 := Nat.mod_lt _ (by decide)
  have hsum :
      w % 256 + 256 * ((w / 256) % 256) + 65536 * ((w / 65536) % 256)
        + 16777216 * ((w / 16777216) % 256) = w % 4294967296 := by
    omega
  unfold decodeBytes wordBytes
  simp (config := { decide := true }) only [List.cons_append, List.nil_append]
  simp (config := { decide := true }) only [h0, h1, h2, h3, and_self, ite_true, hsum]

theorem decodeBytes_advance {bs rest : Bytes} {i : Instr}
    (h : decodeBytes bs = some (i, rest)) : bs.length = rest.length + 4 := by
  cases bs with
  | nil => simp [decodeBytes] at h
  | cons b0 r1 =>
    cases r1 with
    | nil => simp [decodeBytes] at h
    | cons b1 r2 =>
      cases r2 with
      | nil => simp [decodeBytes] at h
      | cons b2 r3 =>
        cases r3 with
        | nil => simp [decodeBytes] at h
        | cons b3 rest' =>
          simp (config := { decide := true }) only [decodeBytes] at h
          split at h
          · split at h
            · simp (config := { decide := true }) only [Option.some.injEq, Prod.mk.injEq] at h
              rcases h with ⟨_, rfl⟩
              rfl
            · simp at h
          · simp at h

/-! ### Word-field extraction lemmas -/

private theorem movzWord_eq (rd : Reg) (imm16 hw : Nat) :
    movzX rd imm16 hw =
      3531603968 + (hw % 4) * 2097152 + (imm16 % 65536) * 32 + rd.num := rfl

private theorem movkWord_eq (rd : Reg) (imm16 hw : Nat) :
    movkX rd imm16 hw =
      4068474880 + (hw % 4) * 2097152 + (imm16 % 65536) * 32 + rd.num := rfl

private theorem addImmWord_eq (rd rn : Reg) (imm12 : Nat) :
    addImmX rd rn imm12 =
      2432696320 + (imm12 % 4096) * 1024 + rn.num * 32 + rd.num := rfl

private theorem subImmWord_eq (rd rn : Reg) (imm12 : Nat) :
    subImmX rd rn imm12 =
      3506438144 + (imm12 % 4096) * 1024 + rn.num * 32 + rd.num := rfl

private theorem addRegWord_eq (rd rn rm : Reg) :
    addRegX rd rn rm =
      2332033024 + rm.num * 65536 + rn.num * 32 + rd.num := rfl

private theorem subRegWord_eq (rd rn rm : Reg) :
    subRegX rd rn rm =
      3405774848 + rm.num * 65536 + rn.num * 32 + rd.num := rfl

private theorem andRegWord_eq (rd rn rm : Reg) :
    andRegX rd rn rm =
      2315255808 + rm.num * 65536 + rn.num * 32 + rd.num := rfl

private theorem orrRegWord_eq (rd rn rm : Reg) :
    orrRegX rd rn rm =
      2852126720 + rm.num * 65536 + rn.num * 32 + rd.num := rfl

private theorem eorRegWord_eq (rd rn rm : Reg) :
    eorRegX rd rn rm =
      3388997632 + rm.num * 65536 + rn.num * 32 + rd.num := rfl

private theorem ldrWord_eq (rt rn : Reg) (off : Nat) :
    ldrXImm rt rn off =
      4181721088 + ((off / 8) % 4096) * 1024 + rn.num * 32 + rt.num := rfl

private theorem strWord_eq (rt rn : Reg) (off : Nat) :
    strXImm rt rn off =
      4177526784 + ((off / 8) % 4096) * 1024 + rn.num * 32 + rt.num := rfl

/-- Normalized word has all fields in range; these lemmas show each encoded
    instruction word is fixed at `< 2^32` and decodes to its expected form. -/
theorem decodeWord_movz (rd : Reg) (imm16 hw : Nat) :
    decodeWord (movzX rd imm16 hw) =
      some (.movz rd (imm16 % 65536) (hw % 4)) := by
  have h4 : hw % 4 < 4 := Nat.mod_lt _ (by decide)
  have h16 : imm16 % 65536 < 65536 := Nat.mod_lt _ (by decide)
  have hd := rd.h
  have hlt : movzX rd imm16 hw < 4294967296 := movzX_isWord rd imm16 hw
  have hwmod : movzX rd imm16 hw % 4294967296 = movzX rd imm16 hw :=
    Nat.mod_eq_of_lt hlt
  have htop : movzX rd imm16 hw / 8388608 = opMovz := by
    rw [movzWord_eq]; unfold opMovz; omega
  have hrd : movzX rd imm16 hw % 32 = rd.num := by
    rw [movzWord_eq]; omega
  have himm : (movzX rd imm16 hw / 32) % 65536 = imm16 % 65536 := by
    rw [movzWord_eq]; omega
  have hhw : (movzX rd imm16 hw / 2097152) % 4 = hw % 4 := by
    rw [movzWord_eq]; omega
  have hrdmk : mkReg5 (movzX rd imm16 hw % 32) = some rd := by
    rw [hrd]; exact mkReg5_of rd
  unfold decodeWord decodeRd
  simp (config := { decide := true }) only [hwmod, htop, ite_true, hrdmk, himm, hhw]

theorem decodeWord_movk (rd : Reg) (imm16 hw : Nat) :
    decodeWord (movkX rd imm16 hw) =
      some (.movk rd (imm16 % 65536) (hw % 4)) := by
  have h4 : hw % 4 < 4 := Nat.mod_lt _ (by decide)
  have h16 : imm16 % 65536 < 65536 := Nat.mod_lt _ (by decide)
  have hd := rd.h
  have hlt : movkX rd imm16 hw < 4294967296 := movkX_isWord rd imm16 hw
  have hwmod : movkX rd imm16 hw % 4294967296 = movkX rd imm16 hw :=
    Nat.mod_eq_of_lt hlt
  have htop : movkX rd imm16 hw / 8388608 = opMovk := by
    rw [movkWord_eq]; unfold opMovk; omega
  have hnotmz : movkX rd imm16 hw / 8388608 ≠ opMovz := by
    rw [htop]; unfold opMovz opMovk; decide
  have hrd : movkX rd imm16 hw % 32 = rd.num := by
    rw [movkWord_eq]; omega
  have himm : (movkX rd imm16 hw / 32) % 65536 = imm16 % 65536 := by
    rw [movkWord_eq]; omega
  have hhw : (movkX rd imm16 hw / 2097152) % 4 = hw % 4 := by
    rw [movkWord_eq]; omega
  unfold decodeWord decodeRd
  simp (config := { decide := true }) only [hwmod, htop, hnotmz, ite_true, ite_false, hrd]
  simp (config := { decide := true }) only [mkReg5_of rd, himm, hhw]

/-- `mov` is encoded as `orr xd, xzr, xm`; it decodes to the canonical `.mov`. -/
theorem decodeWord_mov (rd rm : Reg) :
    decodeWord (movX rd rm) = some (.mov rd rm) := by
  have hd := rd.h
  have hm := rm.h
  have hlt : movX rd rm < 4294967296 := movX_isWord rd rm
  have hwmod : movX rd rm % 4294967296 = movX rd rm := Nat.mod_eq_of_lt hlt
  have htop : movX rd rm / 2097152 = opOrrReg := by
    unfold movX opOrrReg; omega
  have hrd : movX rd rm % 32 = rd.num := by unfold movX; omega
  have hrn : (movX rd rm / 32) % 32 = 31 := by unfold movX; omega
  have hrm : (movX rd rm / 65536) % 32 = rm.num := by unfold movX; omega
  unfold decodeWord
  -- Discharge the preceding fixed-opcode tests by arithmetic.
  have h1 : movX rd rm / 8388608 ≠ opMovz := by unfold movX opMovz; omega
  have h2 : movX rd rm / 8388608 ≠ opMovk := by unfold movX opMovk; omega
  have h3 : movX rd rm / 4194304 ≠ opAddImm := by unfold movX opAddImm; omega
  have h4 : movX rd rm / 4194304 ≠ opSubImm := by unfold movX opSubImm; omega
  have h5 : movX rd rm / 2097152 ≠ opAddReg := by unfold movX opAddReg; omega
  have h6 : movX rd rm / 2097152 ≠ opSubReg := by unfold movX opSubReg; omega
  have h7 : movX rd rm / 2097152 ≠ opAndReg := by unfold movX opAndReg; omega
  simp (config := { decide := true }) only [hwmod]
  simp (config := { decide := true }) only [h1, h2, h3, h4, h5, h6, h7, htop, ite_false, ite_true]
  have hrdmk : mkReg5 (movX rd rm % 32) = some rd := by
    rw [hrd]; exact mkReg5_of rd
  have hrnr : mkReg5 ((movX rd rm / 2 ^ 5) % 32) = some xzr := by
    have hsh : 2 ^ 5 = 32 := by decide
    rw [hsh, hrn]
    exact mkReg5_of xzr
  have hrmr : mkReg5 ((movX rd rm / 2 ^ 16) % 32) = some rm := by
    have hsh : 2 ^ 16 = 65536 := by decide
    rw [hsh, hrm]
    exact mkReg5_of rm
  unfold decodeRd decodeRegField
  simp (config := { decide := true }) only [hrdmk, hrnr, hrmr, xzr, ite_true]

theorem decodeWord_addImm (rd rn : Reg) (imm12 : Nat) :
    decodeWord (addImmX rd rn imm12) =
      some (.addImm rd rn (imm12 % 4096)) := by
  have hi : imm12 % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have hd := rd.h
  have hn := rn.h
  have hlt : addImmX rd rn imm12 < 4294967296 := addImmX_isWord rd rn imm12
  have hwmod : addImmX rd rn imm12 % 4294967296 = addImmX rd rn imm12 :=
    Nat.mod_eq_of_lt hlt
  have h1 : addImmX rd rn imm12 / 8388608 ≠ opMovz := by rw [addImmWord_eq]; unfold opMovz; omega
  have h2 : addImmX rd rn imm12 / 8388608 ≠ opMovk := by rw [addImmWord_eq]; unfold opMovk; omega
  have htop : addImmX rd rn imm12 / 4194304 = opAddImm := by rw [addImmWord_eq]; unfold opAddImm; omega
  have hrd : addImmX rd rn imm12 % 32 = rd.num := by rw [addImmWord_eq]; omega
  have hrn : (addImmX rd rn imm12 / 32) % 32 = rn.num := by rw [addImmWord_eq]; omega
  have himm : (addImmX rd rn imm12 / 1024) % 4096 = imm12 % 4096 := by
    rw [addImmWord_eq]; omega
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, htop, ite_false, ite_true]
  have hrdmk : mkReg5 (addImmX rd rn imm12 % 32) = some rd := by
    rw [hrd]; exact mkReg5_of rd
  have hrnr : mkReg5 ((addImmX rd rn imm12 / 2 ^ 5) % 32) = some rn := by
    have hsh : 2 ^ 5 = 32 := by decide
    rw [hsh, hrn]
    exact mkReg5_of rn
  unfold decodeRd decodeRegField
  simp (config := { decide := true }) only [hrdmk, hrnr, himm]

theorem decodeWord_subImm (rd rn : Reg) (imm12 : Nat) :
    decodeWord (subImmX rd rn imm12) =
      some (.subImm rd rn (imm12 % 4096)) := by
  have hi : imm12 % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have hd := rd.h
  have hn := rn.h
  have hlt : subImmX rd rn imm12 < 4294967296 := subImmX_isWord rd rn imm12
  have hwmod : subImmX rd rn imm12 % 4294967296 = subImmX rd rn imm12 :=
    Nat.mod_eq_of_lt hlt
  have h1 : subImmX rd rn imm12 / 8388608 ≠ opMovz := by rw [subImmWord_eq]; unfold opMovz; omega
  have h2 : subImmX rd rn imm12 / 8388608 ≠ opMovk := by rw [subImmWord_eq]; unfold opMovk; omega
  have h3 : subImmX rd rn imm12 / 4194304 ≠ opAddImm := by rw [subImmWord_eq]; unfold opAddImm; omega
  have htop : subImmX rd rn imm12 / 4194304 = opSubImm := by rw [subImmWord_eq]; unfold opSubImm; omega
  have hrd : subImmX rd rn imm12 % 32 = rd.num := by rw [subImmWord_eq]; omega
  have hrn : (subImmX rd rn imm12 / 32) % 32 = rn.num := by rw [subImmWord_eq]; omega
  have himm : (subImmX rd rn imm12 / 1024) % 4096 = imm12 % 4096 := by
    rw [subImmWord_eq]; omega
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, h3, htop, ite_false, ite_true]
  have hrdmk : mkReg5 (subImmX rd rn imm12 % 32) = some rd := by
    rw [hrd]; exact mkReg5_of rd
  have hrnr : mkReg5 ((subImmX rd rn imm12 / 2 ^ 5) % 32) = some rn := by
    have hsh : 2 ^ 5 = 32 := by decide
    rw [hsh, hrn]
    exact mkReg5_of rn
  unfold decodeRd decodeRegField
  simp (config := { decide := true }) only [hrdmk, hrnr, himm]

/-! ### Encoded round-trip theorems for the remaining forms -/

theorem decodeWord_addReg (rd rn rm : Reg) :
    decodeWord (addRegX rd rn rm) = some (.addReg rd rn rm) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  have hlt : addRegX rd rn rm < 4294967296 := addRegX_isWord rd rn rm
  have hwmod : addRegX rd rn rm % 4294967296 = addRegX rd rn rm := Nat.mod_eq_of_lt hlt
  have htop : addRegX rd rn rm / 2097152 = opAddReg := by rw [addRegWord_eq]; unfold opAddReg; omega
  have h1 : addRegX rd rn rm / 8388608 ≠ opMovz := by
    rw [addRegWord_eq]; unfold opMovz; omega
  have h2 : addRegX rd rn rm / 8388608 ≠ opMovk := by
    rw [addRegWord_eq]; unfold opMovk; omega
  have h3 : addRegX rd rn rm / 4194304 ≠ opAddImm := by
    rw [addRegWord_eq]; unfold opAddImm; omega
  have h4 : addRegX rd rn rm / 4194304 ≠ opSubImm := by
    rw [addRegWord_eq]; unfold opSubImm; omega
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, h3, h4, htop, ite_false, ite_true]
  have hrd : addRegX rd rn rm % 32 = rd.num := by rw [addRegWord_eq]; omega
  have hrn : (addRegX rd rn rm / 32) % 32 = rn.num := by rw [addRegWord_eq]; omega
  have hrm : (addRegX rd rn rm / 65536) % 32 = rm.num := by rw [addRegWord_eq]; omega
  have hrdmk : mkReg5 (addRegX rd rn rm % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrnr : mkReg5 ((addRegX rd rn rm / 2 ^ 5) % 32) = some rn := by
    have hsh : 2 ^ 5 = 32 := by decide
    rw [hsh, hrn]; exact mkReg5_of rn
  have hrmr : mkReg5 ((addRegX rd rn rm / 2 ^ 16) % 32) = some rm := by
    have hsh : 2 ^ 16 = 65536 := by decide
    rw [hsh, hrm]; exact mkReg5_of rm
  unfold decodeRd decodeRegField
  simp (config := { decide := true }) only [hrdmk, hrnr, hrmr]

-- The identical arithmetic pattern for sub/and/orr/eor is split out so the
-- main decoder proof stays readable and each case checks quickly.

theorem decodeWord_subReg (rd rn rm : Reg) :
    decodeWord (subRegX rd rn rm) = some (.subReg rd rn rm) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  have hlt : subRegX rd rn rm < 4294967296 := subRegX_isWord rd rn rm
  have hwmod : subRegX rd rn rm % 4294967296 = subRegX rd rn rm := Nat.mod_eq_of_lt hlt
  have htop : subRegX rd rn rm / 2097152 = opSubReg := by rw [subRegWord_eq]; unfold opSubReg; omega
  have h1 : subRegX rd rn rm / 8388608 ≠ opMovz := by rw [subRegWord_eq]; unfold opMovz; omega
  have h2 : subRegX rd rn rm / 8388608 ≠ opMovk := by rw [subRegWord_eq]; unfold opMovk; omega
  have h3 : subRegX rd rn rm / 4194304 ≠ opAddImm := by rw [subRegWord_eq]; unfold opAddImm; omega
  have h4 : subRegX rd rn rm / 4194304 ≠ opSubImm := by rw [subRegWord_eq]; unfold opSubImm; omega
  have h5 : subRegX rd rn rm / 2097152 ≠ opAddReg := by rw [subRegWord_eq]; unfold opAddReg; omega
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, h3, h4, h5, htop, ite_false, ite_true]
  have hrd : subRegX rd rn rm % 32 = rd.num := by rw [subRegWord_eq]; omega
  have hrn : (subRegX rd rn rm / 32) % 32 = rn.num := by rw [subRegWord_eq]; omega
  have hrm : (subRegX rd rn rm / 65536) % 32 = rm.num := by rw [subRegWord_eq]; omega
  have hrdmk : mkReg5 (subRegX rd rn rm % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrnr : mkReg5 ((subRegX rd rn rm / 2 ^ 5) % 32) = some rn := by
    have hsh : 2 ^ 5 = 32 := by decide
    rw [hsh, hrn]; exact mkReg5_of rn
  have hrmr : mkReg5 ((subRegX rd rn rm / 2 ^ 16) % 32) = some rm := by
    have hsh : 2 ^ 16 = 65536 := by decide
    rw [hsh, hrm]; exact mkReg5_of rm
  unfold decodeRd decodeRegField
  simp (config := { decide := true }) only [hrdmk, hrnr, hrmr]

theorem decodeWord_andReg (rd rn rm : Reg) :
    decodeWord (andRegX rd rn rm) = some (.andReg rd rn rm) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  have hlt : andRegX rd rn rm < 4294967296 := andRegX_isWord rd rn rm
  have hwmod : andRegX rd rn rm % 4294967296 = andRegX rd rn rm := Nat.mod_eq_of_lt hlt
  have htop : andRegX rd rn rm / 2097152 = opAndReg := by rw [andRegWord_eq]; unfold opAndReg; omega
  have h1 : andRegX rd rn rm / 8388608 ≠ opMovz := by rw [andRegWord_eq]; unfold opMovz; omega
  have h2 : andRegX rd rn rm / 8388608 ≠ opMovk := by rw [andRegWord_eq]; unfold opMovk; omega
  have h3 : andRegX rd rn rm / 4194304 ≠ opAddImm := by rw [andRegWord_eq]; unfold opAddImm; omega
  have h4 : andRegX rd rn rm / 4194304 ≠ opSubImm := by rw [andRegWord_eq]; unfold opSubImm; omega
  have h5 : andRegX rd rn rm / 2097152 ≠ opAddReg := by rw [andRegWord_eq]; unfold opAddReg; omega
  have h6 : andRegX rd rn rm / 2097152 ≠ opSubReg := by rw [andRegWord_eq]; unfold opSubReg; omega
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, h3, h4, h5, h6, htop, ite_false, ite_true]
  have hrd : andRegX rd rn rm % 32 = rd.num := by rw [andRegWord_eq]; omega
  have hrn : (andRegX rd rn rm / 32) % 32 = rn.num := by rw [andRegWord_eq]; omega
  have hrm : (andRegX rd rn rm / 65536) % 32 = rm.num := by rw [andRegWord_eq]; omega
  have hrdmk : mkReg5 (andRegX rd rn rm % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrnr : mkReg5 ((andRegX rd rn rm / 2 ^ 5) % 32) = some rn := by
    have hsh : 2 ^ 5 = 32 := by decide
    rw [hsh, hrn]; exact mkReg5_of rn
  have hrmr : mkReg5 ((andRegX rd rn rm / 2 ^ 16) % 32) = some rm := by
    have hsh : 2 ^ 16 = 65536 := by decide
    rw [hsh, hrm]; exact mkReg5_of rm
  unfold decodeRd decodeRegField
  simp (config := { decide := true }) only [hrdmk, hrnr, hrmr]

theorem decodeWord_orrReg (rd rn rm : Reg) (hrn : rn.num ≠ 31) :
    decodeWord (orrRegX rd rn rm) = some (.orrReg rd rn rm) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  have hlt : orrRegX rd rn rm < 4294967296 := orrRegX_isWord rd rn rm
  have hwmod : orrRegX rd rn rm % 4294967296 = orrRegX rd rn rm := Nat.mod_eq_of_lt hlt
  have htop : orrRegX rd rn rm / 2097152 = opOrrReg := by rw [orrRegWord_eq]; unfold opOrrReg; omega
  have h1 : orrRegX rd rn rm / 8388608 ≠ opMovz := by rw [orrRegWord_eq]; unfold opMovz; omega
  have h2 : orrRegX rd rn rm / 8388608 ≠ opMovk := by rw [orrRegWord_eq]; unfold opMovk; omega
  have h3 : orrRegX rd rn rm / 4194304 ≠ opAddImm := by rw [orrRegWord_eq]; unfold opAddImm; omega
  have h4 : orrRegX rd rn rm / 4194304 ≠ opSubImm := by rw [orrRegWord_eq]; unfold opSubImm; omega
  have h5 : orrRegX rd rn rm / 2097152 ≠ opAddReg := by rw [orrRegWord_eq]; unfold opAddReg; omega
  have h6 : orrRegX rd rn rm / 2097152 ≠ opSubReg := by rw [orrRegWord_eq]; unfold opSubReg; omega
  have h7 : orrRegX rd rn rm / 2097152 ≠ opAndReg := by rw [orrRegWord_eq]; unfold opAndReg; omega
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, h3, h4, h5, h6, h7, htop, ite_false, ite_true]
  have hrd : orrRegX rd rn rm % 32 = rd.num := by rw [orrRegWord_eq]; omega
  have hrnVal : (orrRegX rd rn rm / 32) % 32 = rn.num := by rw [orrRegWord_eq]; omega
  have hrm : (orrRegX rd rn rm / 65536) % 32 = rm.num := by rw [orrRegWord_eq]; omega
  have hrdmk : mkReg5 (orrRegX rd rn rm % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrnr : mkReg5 ((orrRegX rd rn rm / 2 ^ 5) % 32) = some rn := by
    have hsh : 2 ^ 5 = 32 := by decide
    rw [hsh, hrnVal]; exact mkReg5_of rn
  have hrmr : mkReg5 ((orrRegX rd rn rm / 2 ^ 16) % 32) = some rm := by
    have hsh : 2 ^ 16 = 65536 := by decide
    rw [hsh, hrm]; exact mkReg5_of rm
  unfold decodeRd decodeRegField
  simp (config := { decide := true }) only [hrdmk, hrnr, hrmr, hrn, ite_false]

theorem decodeWord_orrReg_xzr (rd rm : Reg) :
    decodeWord (orrRegX rd xzr rm) = some (.mov rd rm) := by
  have hsame : orrRegX rd xzr rm = movX rd rm := by
    simp [orrRegX, movX, xzr]
    omega
  rw [hsame]
  exact decodeWord_mov rd rm

theorem decodeWord_eorReg (rd rn rm : Reg) :
    decodeWord (eorRegX rd rn rm) = some (.eorReg rd rn rm) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  have hlt : eorRegX rd rn rm < 4294967296 := eorRegX_isWord rd rn rm
  have hwmod : eorRegX rd rn rm % 4294967296 = eorRegX rd rn rm := Nat.mod_eq_of_lt hlt
  have htop : eorRegX rd rn rm / 2097152 = opEorReg := by rw [eorRegWord_eq]; unfold opEorReg; omega
  have h1 : eorRegX rd rn rm / 8388608 ≠ opMovz := by rw [eorRegWord_eq]; unfold opMovz; omega
  have h2 : eorRegX rd rn rm / 8388608 ≠ opMovk := by rw [eorRegWord_eq]; unfold opMovk; omega
  have h3 : eorRegX rd rn rm / 4194304 ≠ opAddImm := by rw [eorRegWord_eq]; unfold opAddImm; omega
  have h4 : eorRegX rd rn rm / 4194304 ≠ opSubImm := by rw [eorRegWord_eq]; unfold opSubImm; omega
  have h5 : eorRegX rd rn rm / 2097152 ≠ opAddReg := by rw [eorRegWord_eq]; unfold opAddReg; omega
  have h6 : eorRegX rd rn rm / 2097152 ≠ opSubReg := by rw [eorRegWord_eq]; unfold opSubReg; omega
  have h7 : eorRegX rd rn rm / 2097152 ≠ opAndReg := by rw [eorRegWord_eq]; unfold opAndReg; omega
  have h8 : eorRegX rd rn rm / 2097152 ≠ opOrrReg := by rw [eorRegWord_eq]; unfold opOrrReg; omega
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, h3, h4, h5, h6, h7, h8, htop, ite_false, ite_true]
  have hrd : eorRegX rd rn rm % 32 = rd.num := by rw [eorRegWord_eq]; omega
  have hrn : (eorRegX rd rn rm / 32) % 32 = rn.num := by rw [eorRegWord_eq]; omega
  have hrm : (eorRegX rd rn rm / 65536) % 32 = rm.num := by rw [eorRegWord_eq]; omega
  have hrdmk : mkReg5 (eorRegX rd rn rm % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrnr : mkReg5 ((eorRegX rd rn rm / 2 ^ 5) % 32) = some rn := by
    have hsh : 2 ^ 5 = 32 := by decide
    rw [hsh, hrn]; exact mkReg5_of rn
  have hrmr : mkReg5 ((eorRegX rd rn rm / 2 ^ 16) % 32) = some rm := by
    have hsh : 2 ^ 16 = 65536 := by decide
    rw [hsh, hrm]; exact mkReg5_of rm
  unfold decodeRd decodeRegField
  simp (config := { decide := true }) only [hrdmk, hrnr, hrmr]

theorem decodeWord_ldr (rt rn : Reg) (off : Nat) :
    decodeWord (ldrXImm rt rn off) =
      some (.ldr rt rn (((off / 8) % 4096) * 8)) := by
  have hi : (off / 8) % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have ht := rt.h; have hn := rn.h
  have hlt : ldrXImm rt rn off < 4294967296 := ldrXImm_isWord rt rn off
  have hwmod : ldrXImm rt rn off % 4294967296 = ldrXImm rt rn off := Nat.mod_eq_of_lt hlt
  have htop : ldrXImm rt rn off / 4194304 = opLdr := by rw [ldrWord_eq]; unfold opLdr; omega
  have h1 : ldrXImm rt rn off / 8388608 ≠ opMovz := by rw [ldrWord_eq]; unfold opMovz; omega
  have h2 : ldrXImm rt rn off / 8388608 ≠ opMovk := by rw [ldrWord_eq]; unfold opMovk; omega
  have h3 : ldrXImm rt rn off / 4194304 ≠ opAddImm := by rw [ldrWord_eq]; unfold opAddImm; omega
  have h4 : ldrXImm rt rn off / 4194304 ≠ opSubImm := by rw [ldrWord_eq]; unfold opSubImm; omega
  have h5 : ldrXImm rt rn off / 2097152 ≠ opAddReg := by rw [ldrWord_eq]; unfold opAddReg; omega
  have h6 : ldrXImm rt rn off / 2097152 ≠ opSubReg := by rw [ldrWord_eq]; unfold opSubReg; omega
  have h7 : ldrXImm rt rn off / 2097152 ≠ opAndReg := by rw [ldrWord_eq]; unfold opAndReg; omega
  have h8 : ldrXImm rt rn off / 2097152 ≠ opOrrReg := by rw [ldrWord_eq]; unfold opOrrReg; omega
  have h9 : ldrXImm rt rn off / 2097152 ≠ opEorReg := by rw [ldrWord_eq]; unfold opEorReg; omega
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, h3, h4, h5, h6, h7, h8, h9, htop, ite_false, ite_true]
  have hrt : ldrXImm rt rn off % 32 = rt.num := by rw [ldrWord_eq]; omega
  have hrn : (ldrXImm rt rn off / 32) % 32 = rn.num := by rw [ldrWord_eq]; omega
  have himm : (ldrXImm rt rn off / 1024) % 4096 = (off / 8) % 4096 := by
    rw [ldrWord_eq]; omega
  have hrtmk : mkReg5 (ldrXImm rt rn off % 32) = some rt := by
    rw [hrt]; exact mkReg5_of rt
  have hrnr : mkReg5 ((ldrXImm rt rn off / 2 ^ 5) % 32) = some rn := by
    have hsh : 2 ^ 5 = 32 := by decide
    rw [hsh, hrn]; exact mkReg5_of rn
  unfold decodeRd decodeRegField
  simp (config := { decide := true }) only [hrtmk, hrnr, himm]

theorem decodeWord_str (rt rn : Reg) (off : Nat) :
    decodeWord (strXImm rt rn off) =
      some (.str rt rn (((off / 8) % 4096) * 8)) := by
  have hi : (off / 8) % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have ht := rt.h; have hn := rn.h
  have hlt : strXImm rt rn off < 4294967296 := strXImm_isWord rt rn off
  have hwmod : strXImm rt rn off % 4294967296 = strXImm rt rn off := Nat.mod_eq_of_lt hlt
  have htop : strXImm rt rn off / 4194304 = opStr := by rw [strWord_eq]; unfold opStr; omega
  have h1 : strXImm rt rn off / 8388608 ≠ opMovz := by rw [strWord_eq]; unfold opMovz; omega
  have h2 : strXImm rt rn off / 8388608 ≠ opMovk := by rw [strWord_eq]; unfold opMovk; omega
  have h3 : strXImm rt rn off / 4194304 ≠ opAddImm := by rw [strWord_eq]; unfold opAddImm; omega
  have h4 : strXImm rt rn off / 4194304 ≠ opSubImm := by rw [strWord_eq]; unfold opSubImm; omega
  have h5 : strXImm rt rn off / 2097152 ≠ opAddReg := by rw [strWord_eq]; unfold opAddReg; omega
  have h6 : strXImm rt rn off / 2097152 ≠ opSubReg := by rw [strWord_eq]; unfold opSubReg; omega
  have h7 : strXImm rt rn off / 2097152 ≠ opAndReg := by rw [strWord_eq]; unfold opAndReg; omega
  have h8 : strXImm rt rn off / 2097152 ≠ opOrrReg := by rw [strWord_eq]; unfold opOrrReg; omega
  have h9 : strXImm rt rn off / 2097152 ≠ opEorReg := by rw [strWord_eq]; unfold opEorReg; omega
  have h10 : strXImm rt rn off / 4194304 ≠ opLdr := by rw [strWord_eq]; unfold opLdr; omega
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, htop, ite_false, ite_true]
  have hrt : strXImm rt rn off % 32 = rt.num := by rw [strWord_eq]; omega
  have hrn : (strXImm rt rn off / 32) % 32 = rn.num := by rw [strWord_eq]; omega
  have himm : (strXImm rt rn off / 1024) % 4096 = (off / 8) % 4096 := by
    rw [strWord_eq]; omega
  have hrtmk : mkReg5 (strXImm rt rn off % 32) = some rt := by
    rw [hrt]; exact mkReg5_of rt
  have hrnr : mkReg5 ((strXImm rt rn off / 2 ^ 5) % 32) = some rn := by
    have hsh : 2 ^ 5 = 32 := by decide
    rw [hsh, hrn]; exact mkReg5_of rn
  unfold decodeRd decodeRegField
  simp (config := { decide := true }) only [hrtmk, hrnr, himm]

theorem decodeWord_b (disp : Int) :
    decodeWord (bRel disp) = some (.b (bRel disp % 67108864)) := by
  have hlt := bRel_isWord disp
  have hwmod : bRel disp % 4294967296 = bRel disp := Nat.mod_eq_of_lt hlt
  have htopN := bRel_top disp
  have htop : bRel disp / 67108864 = opB := by rw [htopN]; rfl
  have hbound : 5 * 67108864 ≤ bRel disp ∧ bRel disp < 6 * 67108864 := by
    omega
  have h1 : bRel disp / 8388608 ≠ opMovz := by unfold opMovz; omega
  have h2 : bRel disp / 8388608 ≠ opMovk := by unfold opMovk; omega
  have h3 : bRel disp / 4194304 ≠ opAddImm := by unfold opAddImm; omega
  have h4 : bRel disp / 4194304 ≠ opSubImm := by unfold opSubImm; omega
  have h5 : bRel disp / 2097152 ≠ opAddReg := by unfold opAddReg; omega
  have h6 : bRel disp / 2097152 ≠ opSubReg := by unfold opSubReg; omega
  have h7 : bRel disp / 2097152 ≠ opAndReg := by unfold opAndReg; omega
  have h8 : bRel disp / 2097152 ≠ opOrrReg := by unfold opOrrReg; omega
  have h9 : bRel disp / 2097152 ≠ opEorReg := by unfold opEorReg; omega
  have h10 : bRel disp / 4194304 ≠ opLdr := by unfold opLdr; omega
  have h11 : bRel disp / 4194304 ≠ opStr := by unfold opStr; omega
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11,
    htop, ite_false, ite_true]

theorem decodeWord_bl (disp : Int) :
    decodeWord (blRel disp) = some (.bl (blRel disp % 67108864)) := by
  have hlt := blRel_isWord disp
  have hwmod : blRel disp % 4294967296 = blRel disp := Nat.mod_eq_of_lt hlt
  have htopN := blRel_top disp
  have htop : blRel disp / 67108864 = opBl := by rw [htopN]; rfl
  have hbound : 37 * 67108864 ≤ blRel disp ∧ blRel disp < 38 * 67108864 := by
    omega
  have h1 : blRel disp / 8388608 ≠ opMovz := by unfold opMovz; omega
  have h2 : blRel disp / 8388608 ≠ opMovk := by unfold opMovk; omega
  have h3 : blRel disp / 4194304 ≠ opAddImm := by unfold opAddImm; omega
  have h4 : blRel disp / 4194304 ≠ opSubImm := by unfold opSubImm; omega
  have h5 : blRel disp / 2097152 ≠ opAddReg := by unfold opAddReg; omega
  have h6 : blRel disp / 2097152 ≠ opSubReg := by unfold opSubReg; omega
  have h7 : blRel disp / 2097152 ≠ opAndReg := by unfold opAndReg; omega
  have h8 : blRel disp / 2097152 ≠ opOrrReg := by unfold opOrrReg; omega
  have h9 : blRel disp / 2097152 ≠ opEorReg := by unfold opEorReg; omega
  have h10 : blRel disp / 4194304 ≠ opLdr := by unfold opLdr; omega
  have h11 : blRel disp / 4194304 ≠ opStr := by unfold opStr; omega
  have h12 : blRel disp / 67108864 ≠ opB := by unfold opB; omega
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12,
    htop, ite_false, ite_true]

theorem decodeWord_bCond (c : Cond) (disp : Int) :
    decodeWord (bCondRel c disp) =
      some (.bCond c ((bCondRel c disp / 32) % 524288)) := by
  have hlt := bCondRel_isWord c disp
  have hwmod : bCondRel c disp % 4294967296 = bCondRel c disp := Nat.mod_eq_of_lt hlt
  have htopN := bCondRel_top c disp
  have htop : bCondRel c disp / 16777216 = opBCond := by rw [htopN]; rfl
  have hbound : 84 * 16777216 ≤ bCondRel c disp ∧ bCondRel c disp < 85 * 16777216 := by
    omega
  have h1 : bCondRel c disp / 8388608 ≠ opMovz := by unfold opMovz; omega
  have h2 : bCondRel c disp / 8388608 ≠ opMovk := by unfold opMovk; omega
  have h3 : bCondRel c disp / 4194304 ≠ opAddImm := by unfold opAddImm; omega
  have h4 : bCondRel c disp / 4194304 ≠ opSubImm := by unfold opSubImm; omega
  have h5 : bCondRel c disp / 2097152 ≠ opAddReg := by unfold opAddReg; omega
  have h6 : bCondRel c disp / 2097152 ≠ opSubReg := by unfold opSubReg; omega
  have h7 : bCondRel c disp / 2097152 ≠ opAndReg := by unfold opAndReg; omega
  have h8 : bCondRel c disp / 2097152 ≠ opOrrReg := by unfold opOrrReg; omega
  have h9 : bCondRel c disp / 2097152 ≠ opEorReg := by unfold opEorReg; omega
  have h10 : bCondRel c disp / 4194304 ≠ opLdr := by unfold opLdr; omega
  have h11 : bCondRel c disp / 4194304 ≠ opStr := by unfold opStr; omega
  have h12 : bCondRel c disp / 67108864 ≠ opB := by unfold opB; omega
  have h13 : bCondRel c disp / 67108864 ≠ opBl := by unfold opBl; omega
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13,
    htop, ite_false, ite_true]
  rw [bCondRel_mod16 c disp, condOfCode_condCode]

theorem decodeWord_ret : decodeWord ret = some .ret := by
  have hlt : ret < 4294967296 := ret_isWord
  have hwmod : ret % 4294967296 = ret := Nat.mod_eq_of_lt hlt
  have h1 : ret / 8388608 ≠ opMovz := by unfold ret opMovz; decide
  have h2 : ret / 8388608 ≠ opMovk := by unfold ret opMovk; decide
  have h3 : ret / 4194304 ≠ opAddImm := by unfold ret opAddImm; decide
  have h4 : ret / 4194304 ≠ opSubImm := by unfold ret opSubImm; decide
  have h5 : ret / 2097152 ≠ opAddReg := by unfold ret opAddReg; decide
  have h6 : ret / 2097152 ≠ opSubReg := by unfold ret opSubReg; decide
  have h7 : ret / 2097152 ≠ opAndReg := by unfold ret opAndReg; decide
  have h8 : ret / 2097152 ≠ opOrrReg := by unfold ret opOrrReg; decide
  have h9 : ret / 2097152 ≠ opEorReg := by unfold ret opEorReg; decide
  have h10 : ret / 4194304 ≠ opLdr := by unfold ret opLdr; decide
  have h11 : ret / 4194304 ≠ opStr := by unfold ret opStr; decide
  have h12 : ret / 67108864 ≠ opB := by unfold ret opB; decide
  have h13 : ret / 67108864 ≠ opBl := by unfold ret opBl; decide
  have h14 : ret / 16777216 ≠ opBCond := by unfold ret opBCond; decide
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14,
    ite_false, ite_true, ret]

theorem decodeWord_svc (imm16 : Nat) :
    decodeWord (svc imm16) = some (.svc (imm16 % 65536)) := by
  have hi : imm16 % 65536 < 65536 := Nat.mod_lt _ (by decide)
  have hlt : svc imm16 < 4294967296 := svc_isWord imm16
  have hwmod : svc imm16 % 4294967296 = svc imm16 := Nat.mod_eq_of_lt hlt
  have htop : svc imm16 / 2097152 = opSvc := by
    unfold svc opSvc; omega
  have hlow : svc imm16 % 32 = 1 := by
    unfold svc; omega
  have h1 : svc imm16 / 8388608 ≠ opMovz := by unfold svc opMovz; omega
  have h2 : svc imm16 / 8388608 ≠ opMovk := by unfold svc opMovk; omega
  have h3 : svc imm16 / 4194304 ≠ opAddImm := by unfold svc opAddImm; omega
  have h4 : svc imm16 / 4194304 ≠ opSubImm := by unfold svc opSubImm; omega
  have h5 : svc imm16 / 2097152 ≠ opAddReg := by unfold svc opAddReg; omega
  have h6 : svc imm16 / 2097152 ≠ opSubReg := by unfold svc opSubReg; omega
  have h7 : svc imm16 / 2097152 ≠ opAndReg := by unfold svc opAndReg; omega
  have h8 : svc imm16 / 2097152 ≠ opOrrReg := by unfold svc opOrrReg; omega
  have h9 : svc imm16 / 2097152 ≠ opEorReg := by unfold svc opEorReg; omega
  have h10 : svc imm16 / 4194304 ≠ opLdr := by unfold svc opLdr; omega
  have h11 : svc imm16 / 4194304 ≠ opStr := by unfold svc opStr; omega
  have h12 : svc imm16 / 67108864 ≠ opB := by unfold svc opB; omega
  have h13 : svc imm16 / 67108864 ≠ opBl := by unfold svc opBl; omega
  have h14 : svc imm16 / 16777216 ≠ opBCond := by unfold svc opBCond; omega
  have h15 : svc imm16 ≠ ret := by unfold svc ret; omega
  have himm : (svc imm16 / 32) % 65536 = imm16 % 65536 := by
    unfold svc; omega
  unfold decodeWord
  simp (config := { decide := true }) only [hwmod, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13,
    h14, h15, htop, hlow, ite_false, ite_true]
  rw [himm]

/-! ### Byte-level round trips and range theorems -/

theorem decodeBytes_movz (rd : Reg) (imm16 hw : Nat) (rest : Bytes) :
    decodeBytes (wordBytes (movzX rd imm16 hw) ++ rest) =
      some (.movz rd (imm16 % 65536) (hw % 4), rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (movzX_isWord rd imm16 hw),
    decodeWord_movz]

theorem decodeBytes_movk (rd : Reg) (imm16 hw : Nat) (rest : Bytes) :
    decodeBytes (wordBytes (movkX rd imm16 hw) ++ rest) =
      some (.movk rd (imm16 % 65536) (hw % 4), rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (movkX_isWord rd imm16 hw),
    decodeWord_movk]

theorem decodeBytes_mov (rd rm : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (movX rd rm) ++ rest) = some (.mov rd rm, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (movX_isWord rd rm), decodeWord_mov]

theorem decodeBytes_addImm (rd rn : Reg) (imm12 : Nat) (rest : Bytes) :
    decodeBytes (wordBytes (addImmX rd rn imm12) ++ rest) =
      some (.addImm rd rn (imm12 % 4096), rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (addImmX_isWord rd rn imm12),
    decodeWord_addImm]

theorem decodeBytes_subImm (rd rn : Reg) (imm12 : Nat) (rest : Bytes) :
    decodeBytes (wordBytes (subImmX rd rn imm12) ++ rest) =
      some (.subImm rd rn (imm12 % 4096), rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (subImmX_isWord rd rn imm12),
    decodeWord_subImm]

theorem decodeBytes_addReg (rd rn rm : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (addRegX rd rn rm) ++ rest) =
      some (.addReg rd rn rm, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (addRegX_isWord rd rn rm),
    decodeWord_addReg]

theorem decodeBytes_subReg (rd rn rm : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (subRegX rd rn rm) ++ rest) =
      some (.subReg rd rn rm, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (subRegX_isWord rd rn rm),
    decodeWord_subReg]

theorem decodeBytes_andReg (rd rn rm : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (andRegX rd rn rm) ++ rest) =
      some (.andReg rd rn rm, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (andRegX_isWord rd rn rm),
    decodeWord_andReg]

theorem decodeBytes_orrReg (rd rn rm : Reg) (hrn : rn.num ≠ 31) (rest : Bytes) :
    decodeBytes (wordBytes (orrRegX rd rn rm) ++ rest) =
      some (.orrReg rd rn rm, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (orrRegX_isWord rd rn rm),
    decodeWord_orrReg rd rn rm hrn]

theorem decodeBytes_orrReg_xzr (rd rm : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (orrRegX rd xzr rm) ++ rest) =
      some (.mov rd rm, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (orrRegX_isWord rd xzr rm),
    decodeWord_orrReg_xzr]

theorem decodeBytes_eorReg (rd rn rm : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (eorRegX rd rn rm) ++ rest) =
      some (.eorReg rd rn rm, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (eorRegX_isWord rd rn rm),
    decodeWord_eorReg]

theorem decodeBytes_ldr (rt rn : Reg) (off : Nat) (rest : Bytes) :
    decodeBytes (wordBytes (ldrXImm rt rn off) ++ rest) =
      some (.ldr rt rn (((off / 8) % 4096) * 8), rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (ldrXImm_isWord rt rn off),
    decodeWord_ldr]

theorem decodeBytes_str (rt rn : Reg) (off : Nat) (rest : Bytes) :
    decodeBytes (wordBytes (strXImm rt rn off) ++ rest) =
      some (.str rt rn (((off / 8) % 4096) * 8), rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (strXImm_isWord rt rn off),
    decodeWord_str]

theorem decodeBytes_b (disp : Int) (rest : Bytes) :
    decodeBytes (wordBytes (bRel disp) ++ rest) =
      some (.b (bRel disp % 67108864), rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (bRel_isWord disp), decodeWord_b]

theorem decodeBytes_bl (disp : Int) (rest : Bytes) :
    decodeBytes (wordBytes (blRel disp) ++ rest) =
      some (.bl (blRel disp % 67108864), rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (blRel_isWord disp), decodeWord_bl]

theorem decodeBytes_bCond (c : Cond) (disp : Int) (rest : Bytes) :
    decodeBytes (wordBytes (bCondRel c disp) ++ rest) =
      some (.bCond c ((bCondRel c disp / 32) % 524288), rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (bCondRel_isWord c disp), decodeWord_bCond]

theorem decodeBytes_ret (rest : Bytes) :
    decodeBytes (wordBytes ret ++ rest) = some (.ret, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt ret_isWord, decodeWord_ret]

theorem decodeBytes_svc (imm16 : Nat) (rest : Bytes) :
    decodeBytes (wordBytes (svc imm16) ++ rest) =
      some (.svc (imm16 % 65536), rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (svc_isWord imm16), decodeWord_svc]

/-! ### Round trips for the lowering instruction extensions -/

theorem decodeWord_addsReg (rd rn rm : Reg) :
    decodeWord (addsRegX rd rn rm) = some (.addsReg rd rn rm) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  have hlt : addsRegX rd rn rm < 4294967296 := addsRegX_isWord rd rn rm
  have hwmod : addsRegX rd rn rm % 4294967296 = addsRegX rd rn rm := Nat.mod_eq_of_lt hlt
  have h0 : addsRegX rd rn rm / 8388608 ≠ opMovz := by unfold addsRegX opMovz; omega
  have h1 : addsRegX rd rn rm / 8388608 ≠ opMovk := by unfold addsRegX opMovk; omega
  have h2 : addsRegX rd rn rm / 4194304 ≠ opAddImm := by unfold addsRegX opAddImm; omega
  have h3 : addsRegX rd rn rm / 4194304 ≠ opSubImm := by unfold addsRegX opSubImm; omega
  have h4 : addsRegX rd rn rm / 2097152 ≠ opAddReg := by unfold addsRegX opAddReg; omega
  have h5 : addsRegX rd rn rm / 2097152 ≠ opSubReg := by unfold addsRegX opSubReg; omega
  have h6 : addsRegX rd rn rm / 2097152 ≠ opAndReg := by unfold addsRegX opAndReg; omega
  have h7 : addsRegX rd rn rm / 2097152 ≠ opOrrReg := by unfold addsRegX opOrrReg; omega
  have h8 : addsRegX rd rn rm / 2097152 ≠ opEorReg := by unfold addsRegX opEorReg; omega
  have h9 : addsRegX rd rn rm / 4194304 ≠ opLdr := by unfold addsRegX opLdr; omega
  have h10 : addsRegX rd rn rm / 4194304 ≠ opStr := by unfold addsRegX opStr; omega
  have h11 : addsRegX rd rn rm / 67108864 ≠ opB := by unfold addsRegX opB; omega
  have h12 : addsRegX rd rn rm / 67108864 ≠ opBl := by unfold addsRegX opBl; omega
  have h13 : addsRegX rd rn rm / 16777216 ≠ opBCond := by unfold addsRegX opBCond; omega
  have h14 : addsRegX rd rn rm ≠ ret := by unfold addsRegX ret; omega
  have h15 : addsRegX rd rn rm / 2097152 ≠ opSvc := by unfold addsRegX opSvc; omega
  have h16 : addsRegX rd rn rm / 2097152 = opAddsReg := by unfold addsRegX opAddsReg; omega
  have hrd : addsRegX rd rn rm % 32 = rd.num := by unfold addsRegX; omega
  have hrdmk : mkReg5 (addsRegX rd rn rm % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrn : (addsRegX rd rn rm / 2 ^ 5) % 32 = rn.num := by unfold addsRegX; omega
  have hrnmk : mkReg5 ((addsRegX rd rn rm / 2 ^ 5) % 32) = some rn := by rw [hrn]; exact mkReg5_of rn
  have hrm : (addsRegX rd rn rm / 2 ^ 16) % 32 = rm.num := by unfold addsRegX; omega
  have hrmmk : mkReg5 ((addsRegX rd rn rm / 2 ^ 16) % 32) = some rm := by rw [hrm]; exact mkReg5_of rm
  unfold decodeWord decodeRd decodeRegField
  simp only [hwmod, h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15, ite_false, ite_true, and_false]
  simp only [false_and, ite_false, h16, ite_true, hrdmk, hrnmk, hrmmk]

theorem decodeWord_subsReg (rd rn rm : Reg) :
    decodeWord (subsRegX rd rn rm) = some (.subsReg rd rn rm) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  have hlt : subsRegX rd rn rm < 4294967296 := subsRegX_isWord rd rn rm
  have hwmod : subsRegX rd rn rm % 4294967296 = subsRegX rd rn rm := Nat.mod_eq_of_lt hlt
  have h0 : subsRegX rd rn rm / 8388608 ≠ opMovz := by unfold subsRegX opMovz; omega
  have h1 : subsRegX rd rn rm / 8388608 ≠ opMovk := by unfold subsRegX opMovk; omega
  have h2 : subsRegX rd rn rm / 4194304 ≠ opAddImm := by unfold subsRegX opAddImm; omega
  have h3 : subsRegX rd rn rm / 4194304 ≠ opSubImm := by unfold subsRegX opSubImm; omega
  have h4 : subsRegX rd rn rm / 2097152 ≠ opAddReg := by unfold subsRegX opAddReg; omega
  have h5 : subsRegX rd rn rm / 2097152 ≠ opSubReg := by unfold subsRegX opSubReg; omega
  have h6 : subsRegX rd rn rm / 2097152 ≠ opAndReg := by unfold subsRegX opAndReg; omega
  have h7 : subsRegX rd rn rm / 2097152 ≠ opOrrReg := by unfold subsRegX opOrrReg; omega
  have h8 : subsRegX rd rn rm / 2097152 ≠ opEorReg := by unfold subsRegX opEorReg; omega
  have h9 : subsRegX rd rn rm / 4194304 ≠ opLdr := by unfold subsRegX opLdr; omega
  have h10 : subsRegX rd rn rm / 4194304 ≠ opStr := by unfold subsRegX opStr; omega
  have h11 : subsRegX rd rn rm / 67108864 ≠ opB := by unfold subsRegX opB; omega
  have h12 : subsRegX rd rn rm / 67108864 ≠ opBl := by unfold subsRegX opBl; omega
  have h13 : subsRegX rd rn rm / 16777216 ≠ opBCond := by unfold subsRegX opBCond; omega
  have h14 : subsRegX rd rn rm ≠ ret := by unfold subsRegX ret; omega
  have h15 : subsRegX rd rn rm / 2097152 ≠ opSvc := by unfold subsRegX opSvc; omega
  have h16 : subsRegX rd rn rm / 2097152 ≠ opAddsReg := by unfold subsRegX opAddsReg; omega
  have h17 : subsRegX rd rn rm / 2097152 = opSubsReg := by unfold subsRegX opSubsReg; omega
  have hrd : subsRegX rd rn rm % 32 = rd.num := by unfold subsRegX; omega
  have hrdmk : mkReg5 (subsRegX rd rn rm % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrn : (subsRegX rd rn rm / 2 ^ 5) % 32 = rn.num := by unfold subsRegX; omega
  have hrnmk : mkReg5 ((subsRegX rd rn rm / 2 ^ 5) % 32) = some rn := by rw [hrn]; exact mkReg5_of rn
  have hrm : (subsRegX rd rn rm / 2 ^ 16) % 32 = rm.num := by unfold subsRegX; omega
  have hrmmk : mkReg5 ((subsRegX rd rn rm / 2 ^ 16) % 32) = some rm := by rw [hrm]; exact mkReg5_of rm
  unfold decodeWord decodeRd decodeRegField
  simp only [hwmod, h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15, h16, ite_false, ite_true, and_false]
  simp only [false_and, ite_false, h17, ite_true, hrdmk, hrnmk, hrmmk]

theorem decodeWord_mul (rd rn rm : Reg) :
    decodeWord (mulX rd rn rm) = some (.mul rd rn rm) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  have hlt : mulX rd rn rm < 4294967296 := mulX_isWord rd rn rm
  have hwmod : mulX rd rn rm % 4294967296 = mulX rd rn rm := Nat.mod_eq_of_lt hlt
  have h0 : mulX rd rn rm / 8388608 ≠ opMovz := by unfold mulX opMovz; omega
  have h1 : mulX rd rn rm / 8388608 ≠ opMovk := by unfold mulX opMovk; omega
  have h2 : mulX rd rn rm / 4194304 ≠ opAddImm := by unfold mulX opAddImm; omega
  have h3 : mulX rd rn rm / 4194304 ≠ opSubImm := by unfold mulX opSubImm; omega
  have h4 : mulX rd rn rm / 2097152 ≠ opAddReg := by unfold mulX opAddReg; omega
  have h5 : mulX rd rn rm / 2097152 ≠ opSubReg := by unfold mulX opSubReg; omega
  have h6 : mulX rd rn rm / 2097152 ≠ opAndReg := by unfold mulX opAndReg; omega
  have h7 : mulX rd rn rm / 2097152 ≠ opOrrReg := by unfold mulX opOrrReg; omega
  have h8 : mulX rd rn rm / 2097152 ≠ opEorReg := by unfold mulX opEorReg; omega
  have h9 : mulX rd rn rm / 4194304 ≠ opLdr := by unfold mulX opLdr; omega
  have h10 : mulX rd rn rm / 4194304 ≠ opStr := by unfold mulX opStr; omega
  have h11 : mulX rd rn rm / 67108864 ≠ opB := by unfold mulX opB; omega
  have h12 : mulX rd rn rm / 67108864 ≠ opBl := by unfold mulX opBl; omega
  have h13 : mulX rd rn rm / 16777216 ≠ opBCond := by unfold mulX opBCond; omega
  have h14 : mulX rd rn rm ≠ ret := by unfold mulX ret; omega
  have h15 : mulX rd rn rm / 2097152 ≠ opSvc := by unfold mulX opSvc; omega
  have h16 : mulX rd rn rm / 2097152 ≠ opAddsReg := by unfold mulX opAddsReg; omega
  have h17 : mulX rd rn rm / 2097152 ≠ opSubsReg := by unfold mulX opSubsReg; omega
  have h18 : mulX rd rn rm / 2097152 = opMadd := by unfold mulX opMadd; omega
  have hrd : mulX rd rn rm % 32 = rd.num := by unfold mulX; omega
  have hrdmk : mkReg5 (mulX rd rn rm % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrn : (mulX rd rn rm / 2 ^ 5) % 32 = rn.num := by unfold mulX; omega
  have hrnmk : mkReg5 ((mulX rd rn rm / 2 ^ 5) % 32) = some rn := by rw [hrn]; exact mkReg5_of rn
  have hrm : (mulX rd rn rm / 2 ^ 16) % 32 = rm.num := by unfold mulX; omega
  have hrmmk : mkReg5 ((mulX rd rn rm / 2 ^ 16) % 32) = some rm := by rw [hrm]; exact mkReg5_of rm
  have hramk : mkReg5 ((mulX rd rn rm / 1024) % 32) = some xzr := by rw [show (mulX rd rn rm / 1024) % 32 = 31 by unfold mulX; omega]; exact mkReg5_of xzr
  have hbit : (mulX rd rn rm / 32768) % 2 ≠ 1 := by unfold mulX; omega
  unfold decodeWord decodeRd decodeRegField
  simp only [hwmod, h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15, h16, h17, ite_false, ite_true, and_false]
  simp only [false_and, ite_false, h18, ite_true, hrdmk, hrnmk, hrmmk, hramk, hbit, xzr]

theorem decodeWord_msub (rd rn rm ra : Reg) :
    decodeWord (msubX rd rn rm ra) = some (.msub rd rn rm ra) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h; have ha := ra.h
  have hlt : msubX rd rn rm ra < 4294967296 := msubX_isWord rd rn rm ra
  have hwmod : msubX rd rn rm ra % 4294967296 = msubX rd rn rm ra := Nat.mod_eq_of_lt hlt
  have h0 : msubX rd rn rm ra / 8388608 ≠ opMovz := by unfold msubX opMovz; omega
  have h1 : msubX rd rn rm ra / 8388608 ≠ opMovk := by unfold msubX opMovk; omega
  have h2 : msubX rd rn rm ra / 4194304 ≠ opAddImm := by unfold msubX opAddImm; omega
  have h3 : msubX rd rn rm ra / 4194304 ≠ opSubImm := by unfold msubX opSubImm; omega
  have h4 : msubX rd rn rm ra / 2097152 ≠ opAddReg := by unfold msubX opAddReg; omega
  have h5 : msubX rd rn rm ra / 2097152 ≠ opSubReg := by unfold msubX opSubReg; omega
  have h6 : msubX rd rn rm ra / 2097152 ≠ opAndReg := by unfold msubX opAndReg; omega
  have h7 : msubX rd rn rm ra / 2097152 ≠ opOrrReg := by unfold msubX opOrrReg; omega
  have h8 : msubX rd rn rm ra / 2097152 ≠ opEorReg := by unfold msubX opEorReg; omega
  have h9 : msubX rd rn rm ra / 4194304 ≠ opLdr := by unfold msubX opLdr; omega
  have h10 : msubX rd rn rm ra / 4194304 ≠ opStr := by unfold msubX opStr; omega
  have h11 : msubX rd rn rm ra / 67108864 ≠ opB := by unfold msubX opB; omega
  have h12 : msubX rd rn rm ra / 67108864 ≠ opBl := by unfold msubX opBl; omega
  have h13 : msubX rd rn rm ra / 16777216 ≠ opBCond := by unfold msubX opBCond; omega
  have h14 : msubX rd rn rm ra ≠ ret := by unfold msubX ret; omega
  have h15 : msubX rd rn rm ra / 2097152 ≠ opSvc := by unfold msubX opSvc; omega
  have h16 : msubX rd rn rm ra / 2097152 ≠ opAddsReg := by unfold msubX opAddsReg; omega
  have h17 : msubX rd rn rm ra / 2097152 ≠ opSubsReg := by unfold msubX opSubsReg; omega
  have h18 : msubX rd rn rm ra / 2097152 = opMadd := by unfold msubX opMadd; omega
  have hrd : msubX rd rn rm ra % 32 = rd.num := by unfold msubX; omega
  have hrdmk : mkReg5 (msubX rd rn rm ra % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrn : (msubX rd rn rm ra / 2 ^ 5) % 32 = rn.num := by unfold msubX; omega
  have hrnmk : mkReg5 ((msubX rd rn rm ra / 2 ^ 5) % 32) = some rn := by rw [hrn]; exact mkReg5_of rn
  have hrm : (msubX rd rn rm ra / 2 ^ 16) % 32 = rm.num := by unfold msubX; omega
  have hrmmk : mkReg5 ((msubX rd rn rm ra / 2 ^ 16) % 32) = some rm := by rw [hrm]; exact mkReg5_of rm
  have hra : msubX rd rn rm ra / 1024 % 32 = ra.num := by unfold msubX; omega
  have hramk : mkReg5 (msubX rd rn rm ra / 1024 % 32) = some ra := by rw [hra]; exact mkReg5_of ra
  have hbit : (msubX rd rn rm ra / 32768) % 2 = 1 := by unfold msubX; omega
  unfold decodeWord decodeRd decodeRegField
  simp only [hwmod, h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15, h16, h17, ite_false, ite_true, and_false]
  simp only [false_and, ite_false, h18, ite_true, hrdmk, hrnmk, hrmmk, hramk, hbit]

theorem decodeWord_smulh (rd rn rm : Reg) :
    decodeWord (smulhX rd rn rm) = some (.smulh rd rn rm) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  have hlt : smulhX rd rn rm < 4294967296 := smulhX_isWord rd rn rm
  have hwmod : smulhX rd rn rm % 4294967296 = smulhX rd rn rm := Nat.mod_eq_of_lt hlt
  have h0 : smulhX rd rn rm / 8388608 ≠ opMovz := by unfold smulhX opMovz; omega
  have h1 : smulhX rd rn rm / 8388608 ≠ opMovk := by unfold smulhX opMovk; omega
  have h2 : smulhX rd rn rm / 4194304 ≠ opAddImm := by unfold smulhX opAddImm; omega
  have h3 : smulhX rd rn rm / 4194304 ≠ opSubImm := by unfold smulhX opSubImm; omega
  have h4 : smulhX rd rn rm / 2097152 ≠ opAddReg := by unfold smulhX opAddReg; omega
  have h5 : smulhX rd rn rm / 2097152 ≠ opSubReg := by unfold smulhX opSubReg; omega
  have h6 : smulhX rd rn rm / 2097152 ≠ opAndReg := by unfold smulhX opAndReg; omega
  have h7 : smulhX rd rn rm / 2097152 ≠ opOrrReg := by unfold smulhX opOrrReg; omega
  have h8 : smulhX rd rn rm / 2097152 ≠ opEorReg := by unfold smulhX opEorReg; omega
  have h9 : smulhX rd rn rm / 4194304 ≠ opLdr := by unfold smulhX opLdr; omega
  have h10 : smulhX rd rn rm / 4194304 ≠ opStr := by unfold smulhX opStr; omega
  have h11 : smulhX rd rn rm / 67108864 ≠ opB := by unfold smulhX opB; omega
  have h12 : smulhX rd rn rm / 67108864 ≠ opBl := by unfold smulhX opBl; omega
  have h13 : smulhX rd rn rm / 16777216 ≠ opBCond := by unfold smulhX opBCond; omega
  have h14 : smulhX rd rn rm ≠ ret := by unfold smulhX ret; omega
  have h15 : smulhX rd rn rm / 2097152 ≠ opSvc := by unfold smulhX opSvc; omega
  have h16 : smulhX rd rn rm / 2097152 ≠ opAddsReg := by unfold smulhX opAddsReg; omega
  have h17 : smulhX rd rn rm / 2097152 ≠ opSubsReg := by unfold smulhX opSubsReg; omega
  have h18 : smulhX rd rn rm / 2097152 ≠ opMadd := by unfold smulhX opMadd; omega
  have h19 : smulhX rd rn rm / 2097152 = opSmulh := by unfold smulhX opSmulh; omega
  have hrd : smulhX rd rn rm % 32 = rd.num := by unfold smulhX; omega
  have hrdmk : mkReg5 (smulhX rd rn rm % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrn : (smulhX rd rn rm / 2 ^ 5) % 32 = rn.num := by unfold smulhX; omega
  have hrnmk : mkReg5 ((smulhX rd rn rm / 2 ^ 5) % 32) = some rn := by rw [hrn]; exact mkReg5_of rn
  have hrm : (smulhX rd rn rm / 2 ^ 16) % 32 = rm.num := by unfold smulhX; omega
  have hrmmk : mkReg5 ((smulhX rd rn rm / 2 ^ 16) % 32) = some rm := by rw [hrm]; exact mkReg5_of rm
  have hop : (smulhX rd rn rm / 1024) % 64 = 31 := by unfold smulhX; omega
  unfold decodeWord decodeRd decodeRegField
  simp only [hwmod, h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15, h16, h17, h18, ite_false, ite_true, and_false]
  simp only [false_and, ite_false, h19, ite_true, hrdmk, hrnmk, hrmmk, hop]

theorem decodeWord_udiv (rd rn rm : Reg) :
    decodeWord (udivX rd rn rm) = some (.udiv rd rn rm) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  have hlt : udivX rd rn rm < 4294967296 := udivX_isWord rd rn rm
  have hwmod : udivX rd rn rm % 4294967296 = udivX rd rn rm := Nat.mod_eq_of_lt hlt
  have h0 : udivX rd rn rm / 8388608 ≠ opMovz := by unfold udivX opMovz; omega
  have h1 : udivX rd rn rm / 8388608 ≠ opMovk := by unfold udivX opMovk; omega
  have h2 : udivX rd rn rm / 4194304 ≠ opAddImm := by unfold udivX opAddImm; omega
  have h3 : udivX rd rn rm / 4194304 ≠ opSubImm := by unfold udivX opSubImm; omega
  have h4 : udivX rd rn rm / 2097152 ≠ opAddReg := by unfold udivX opAddReg; omega
  have h5 : udivX rd rn rm / 2097152 ≠ opSubReg := by unfold udivX opSubReg; omega
  have h6 : udivX rd rn rm / 2097152 ≠ opAndReg := by unfold udivX opAndReg; omega
  have h7 : udivX rd rn rm / 2097152 ≠ opOrrReg := by unfold udivX opOrrReg; omega
  have h8 : udivX rd rn rm / 2097152 ≠ opEorReg := by unfold udivX opEorReg; omega
  have h9 : udivX rd rn rm / 4194304 ≠ opLdr := by unfold udivX opLdr; omega
  have h10 : udivX rd rn rm / 4194304 ≠ opStr := by unfold udivX opStr; omega
  have h11 : udivX rd rn rm / 67108864 ≠ opB := by unfold udivX opB; omega
  have h12 : udivX rd rn rm / 67108864 ≠ opBl := by unfold udivX opBl; omega
  have h13 : udivX rd rn rm / 16777216 ≠ opBCond := by unfold udivX opBCond; omega
  have h14 : udivX rd rn rm ≠ ret := by unfold udivX ret; omega
  have h15 : udivX rd rn rm / 2097152 ≠ opSvc := by unfold udivX opSvc; omega
  have h16 : udivX rd rn rm / 2097152 ≠ opAddsReg := by unfold udivX opAddsReg; omega
  have h17 : udivX rd rn rm / 2097152 ≠ opSubsReg := by unfold udivX opSubsReg; omega
  have h18 : udivX rd rn rm / 2097152 ≠ opMadd := by unfold udivX opMadd; omega
  have h19 : udivX rd rn rm / 2097152 ≠ opSmulh := by unfold udivX opSmulh; omega
  have h20 : udivX rd rn rm / 2097152 = opDiv := by unfold udivX opDiv; omega
  have hrd : udivX rd rn rm % 32 = rd.num := by unfold udivX; omega
  have hrdmk : mkReg5 (udivX rd rn rm % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrn : (udivX rd rn rm / 2 ^ 5) % 32 = rn.num := by unfold udivX; omega
  have hrnmk : mkReg5 ((udivX rd rn rm / 2 ^ 5) % 32) = some rn := by rw [hrn]; exact mkReg5_of rn
  have hrm : (udivX rd rn rm / 2 ^ 16) % 32 = rm.num := by unfold udivX; omega
  have hrmmk : mkReg5 ((udivX rd rn rm / 2 ^ 16) % 32) = some rm := by rw [hrm]; exact mkReg5_of rm
  have hop : (udivX rd rn rm / 1024) % 64 = 2 := by unfold udivX; omega
  unfold decodeWord decodeRd decodeRegField
  simp only [hwmod, h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15, h16, h17, h18, h19, ite_false, ite_true, and_false]
  simp only [false_and, ite_false, h20, ite_true, hrdmk, hrnmk, hrmmk, hop]

theorem decodeWord_sdiv (rd rn rm : Reg) :
    decodeWord (sdivX rd rn rm) = some (.sdiv rd rn rm) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h
  have hlt : sdivX rd rn rm < 4294967296 := sdivX_isWord rd rn rm
  have hwmod : sdivX rd rn rm % 4294967296 = sdivX rd rn rm := Nat.mod_eq_of_lt hlt
  have h0 : sdivX rd rn rm / 8388608 ≠ opMovz := by unfold sdivX opMovz; omega
  have h1 : sdivX rd rn rm / 8388608 ≠ opMovk := by unfold sdivX opMovk; omega
  have h2 : sdivX rd rn rm / 4194304 ≠ opAddImm := by unfold sdivX opAddImm; omega
  have h3 : sdivX rd rn rm / 4194304 ≠ opSubImm := by unfold sdivX opSubImm; omega
  have h4 : sdivX rd rn rm / 2097152 ≠ opAddReg := by unfold sdivX opAddReg; omega
  have h5 : sdivX rd rn rm / 2097152 ≠ opSubReg := by unfold sdivX opSubReg; omega
  have h6 : sdivX rd rn rm / 2097152 ≠ opAndReg := by unfold sdivX opAndReg; omega
  have h7 : sdivX rd rn rm / 2097152 ≠ opOrrReg := by unfold sdivX opOrrReg; omega
  have h8 : sdivX rd rn rm / 2097152 ≠ opEorReg := by unfold sdivX opEorReg; omega
  have h9 : sdivX rd rn rm / 4194304 ≠ opLdr := by unfold sdivX opLdr; omega
  have h10 : sdivX rd rn rm / 4194304 ≠ opStr := by unfold sdivX opStr; omega
  have h11 : sdivX rd rn rm / 67108864 ≠ opB := by unfold sdivX opB; omega
  have h12 : sdivX rd rn rm / 67108864 ≠ opBl := by unfold sdivX opBl; omega
  have h13 : sdivX rd rn rm / 16777216 ≠ opBCond := by unfold sdivX opBCond; omega
  have h14 : sdivX rd rn rm ≠ ret := by unfold sdivX ret; omega
  have h15 : sdivX rd rn rm / 2097152 ≠ opSvc := by unfold sdivX opSvc; omega
  have h16 : sdivX rd rn rm / 2097152 ≠ opAddsReg := by unfold sdivX opAddsReg; omega
  have h17 : sdivX rd rn rm / 2097152 ≠ opSubsReg := by unfold sdivX opSubsReg; omega
  have h18 : sdivX rd rn rm / 2097152 ≠ opMadd := by unfold sdivX opMadd; omega
  have h19 : sdivX rd rn rm / 2097152 ≠ opSmulh := by unfold sdivX opSmulh; omega
  have h20 : sdivX rd rn rm / 2097152 = opDiv := by unfold sdivX opDiv; omega
  have hrd : sdivX rd rn rm % 32 = rd.num := by unfold sdivX; omega
  have hrdmk : mkReg5 (sdivX rd rn rm % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrn : (sdivX rd rn rm / 2 ^ 5) % 32 = rn.num := by unfold sdivX; omega
  have hrnmk : mkReg5 ((sdivX rd rn rm / 2 ^ 5) % 32) = some rn := by rw [hrn]; exact mkReg5_of rn
  have hrm : (sdivX rd rn rm / 2 ^ 16) % 32 = rm.num := by unfold sdivX; omega
  have hrmmk : mkReg5 ((sdivX rd rn rm / 2 ^ 16) % 32) = some rm := by rw [hrm]; exact mkReg5_of rm
  have hop : (sdivX rd rn rm / 1024) % 64 = 3 := by unfold sdivX; omega
  unfold decodeWord decodeRd decodeRegField
  simp only [hwmod, h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15, h16, h17, h18, h19, ite_false, ite_true, and_false]
  simp only [false_and, ite_false, h20, ite_true, hrdmk, hrnmk, hrmmk, hop]

theorem decodeWord_csel (rd rn rm : Reg) (cond : Cond) :
    decodeWord (cselX rd rn rm cond) = some (.csel rd rn rm cond) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h; have hc := condCode_lt cond
  have hlt : cselX rd rn rm cond < 4294967296 := cselX_isWord rd rn rm cond
  have hwmod : cselX rd rn rm cond % 4294967296 = cselX rd rn rm cond := Nat.mod_eq_of_lt hlt
  have h0 : cselX rd rn rm cond / 8388608 ≠ opMovz := by unfold cselX opMovz; omega
  have h1 : cselX rd rn rm cond / 8388608 ≠ opMovk := by unfold cselX opMovk; omega
  have h2 : cselX rd rn rm cond / 4194304 ≠ opAddImm := by unfold cselX opAddImm; omega
  have h3 : cselX rd rn rm cond / 4194304 ≠ opSubImm := by unfold cselX opSubImm; omega
  have h4 : cselX rd rn rm cond / 2097152 ≠ opAddReg := by unfold cselX opAddReg; omega
  have h5 : cselX rd rn rm cond / 2097152 ≠ opSubReg := by unfold cselX opSubReg; omega
  have h6 : cselX rd rn rm cond / 2097152 ≠ opAndReg := by unfold cselX opAndReg; omega
  have h7 : cselX rd rn rm cond / 2097152 ≠ opOrrReg := by unfold cselX opOrrReg; omega
  have h8 : cselX rd rn rm cond / 2097152 ≠ opEorReg := by unfold cselX opEorReg; omega
  have h9 : cselX rd rn rm cond / 4194304 ≠ opLdr := by unfold cselX opLdr; omega
  have h10 : cselX rd rn rm cond / 4194304 ≠ opStr := by unfold cselX opStr; omega
  have h11 : cselX rd rn rm cond / 67108864 ≠ opB := by unfold cselX opB; omega
  have h12 : cselX rd rn rm cond / 67108864 ≠ opBl := by unfold cselX opBl; omega
  have h13 : cselX rd rn rm cond / 16777216 ≠ opBCond := by unfold cselX opBCond; omega
  have h14 : cselX rd rn rm cond ≠ ret := by unfold cselX ret; omega
  have h15 : cselX rd rn rm cond / 2097152 ≠ opSvc := by unfold cselX opSvc; omega
  have h16 : cselX rd rn rm cond / 2097152 ≠ opAddsReg := by unfold cselX opAddsReg; omega
  have h17 : cselX rd rn rm cond / 2097152 ≠ opSubsReg := by unfold cselX opSubsReg; omega
  have h18 : cselX rd rn rm cond / 2097152 ≠ opMadd := by unfold cselX opMadd; omega
  have h19 : cselX rd rn rm cond / 2097152 ≠ opSmulh := by unfold cselX opSmulh; omega
  have h20 : cselX rd rn rm cond / 2097152 ≠ opDiv := by unfold cselX opDiv; omega
  have h21 : cselX rd rn rm cond / 2097152 = opSel := by unfold cselX opSel; omega
  have hrd : cselX rd rn rm cond % 32 = rd.num := by unfold cselX; omega
  have hrdmk : mkReg5 (cselX rd rn rm cond % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrn : (cselX rd rn rm cond / 2 ^ 5) % 32 = rn.num := by unfold cselX; omega
  have hrnmk : mkReg5 ((cselX rd rn rm cond / 2 ^ 5) % 32) = some rn := by rw [hrn]; exact mkReg5_of rn
  have hrm : (cselX rd rn rm cond / 2 ^ 16) % 32 = rm.num := by unfold cselX; omega
  have hrmmk : mkReg5 ((cselX rd rn rm cond / 2 ^ 16) % 32) = some rm := by rw [hrm]; exact mkReg5_of rm
  have hmod16 : (cselX rd rn rm cond / 4096) % 16 = condCode cond := by unfold cselX; omega
  have hcond : decodeWord.condOfCode ((cselX rd rn rm cond / 4096) % 16) = some cond := by rw [hmod16]; exact condOfCode_condCode cond
  have hlow : rn.num * 32 + rd.num < 1024 := by omega
  have hdecomp : cselX rd rn rm cond = 2048 * (1265664 + rm.num * 32 + condCode cond * 2) + 1024 * 0 + (rn.num * 32 + rd.num) := by unfold cselX; omega
  have hbit : (cselX rd rn rm cond / 1024) % 2 = 0 := by rw [hdecomp]; omega
  unfold decodeWord decodeRd decodeRegField
  simp only [hwmod, h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15, h16, h17, h18, h19, h20, ite_false, ite_true, and_false]
  simp only [false_and, ite_false, h21, ite_true, hrdmk, hrnmk, hrmmk, hcond, hbit]

theorem decodeWord_csinc (rd rn rm : Reg) (cond : Cond) :
    decodeWord (csincX rd rn rm cond) = some (.csinc rd rn rm cond) := by
  have hd := rd.h; have hn := rn.h; have hm := rm.h; have hc := condCode_lt cond
  have hlt : csincX rd rn rm cond < 4294967296 := csincX_isWord rd rn rm cond
  have hwmod : csincX rd rn rm cond % 4294967296 = csincX rd rn rm cond := Nat.mod_eq_of_lt hlt
  have h0 : csincX rd rn rm cond / 8388608 ≠ opMovz := by unfold csincX opMovz; omega
  have h1 : csincX rd rn rm cond / 8388608 ≠ opMovk := by unfold csincX opMovk; omega
  have h2 : csincX rd rn rm cond / 4194304 ≠ opAddImm := by unfold csincX opAddImm; omega
  have h3 : csincX rd rn rm cond / 4194304 ≠ opSubImm := by unfold csincX opSubImm; omega
  have h4 : csincX rd rn rm cond / 2097152 ≠ opAddReg := by unfold csincX opAddReg; omega
  have h5 : csincX rd rn rm cond / 2097152 ≠ opSubReg := by unfold csincX opSubReg; omega
  have h6 : csincX rd rn rm cond / 2097152 ≠ opAndReg := by unfold csincX opAndReg; omega
  have h7 : csincX rd rn rm cond / 2097152 ≠ opOrrReg := by unfold csincX opOrrReg; omega
  have h8 : csincX rd rn rm cond / 2097152 ≠ opEorReg := by unfold csincX opEorReg; omega
  have h9 : csincX rd rn rm cond / 4194304 ≠ opLdr := by unfold csincX opLdr; omega
  have h10 : csincX rd rn rm cond / 4194304 ≠ opStr := by unfold csincX opStr; omega
  have h11 : csincX rd rn rm cond / 67108864 ≠ opB := by unfold csincX opB; omega
  have h12 : csincX rd rn rm cond / 67108864 ≠ opBl := by unfold csincX opBl; omega
  have h13 : csincX rd rn rm cond / 16777216 ≠ opBCond := by unfold csincX opBCond; omega
  have h14 : csincX rd rn rm cond ≠ ret := by unfold csincX ret; omega
  have h15 : csincX rd rn rm cond / 2097152 ≠ opSvc := by unfold csincX opSvc; omega
  have h16 : csincX rd rn rm cond / 2097152 ≠ opAddsReg := by unfold csincX opAddsReg; omega
  have h17 : csincX rd rn rm cond / 2097152 ≠ opSubsReg := by unfold csincX opSubsReg; omega
  have h18 : csincX rd rn rm cond / 2097152 ≠ opMadd := by unfold csincX opMadd; omega
  have h19 : csincX rd rn rm cond / 2097152 ≠ opSmulh := by unfold csincX opSmulh; omega
  have h20 : csincX rd rn rm cond / 2097152 ≠ opDiv := by unfold csincX opDiv; omega
  have h21 : csincX rd rn rm cond / 2097152 = opSel := by unfold csincX opSel; omega
  have hrd : csincX rd rn rm cond % 32 = rd.num := by unfold csincX; omega
  have hrdmk : mkReg5 (csincX rd rn rm cond % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrn : (csincX rd rn rm cond / 2 ^ 5) % 32 = rn.num := by unfold csincX; omega
  have hrnmk : mkReg5 ((csincX rd rn rm cond / 2 ^ 5) % 32) = some rn := by rw [hrn]; exact mkReg5_of rn
  have hrm : (csincX rd rn rm cond / 2 ^ 16) % 32 = rm.num := by unfold csincX; omega
  have hrmmk : mkReg5 ((csincX rd rn rm cond / 2 ^ 16) % 32) = some rm := by rw [hrm]; exact mkReg5_of rm
  have hmod16 : (csincX rd rn rm cond / 4096) % 16 = condCode cond := by unfold csincX; omega
  have hcond : decodeWord.condOfCode ((csincX rd rn rm cond / 4096) % 16) = some cond := by rw [hmod16]; exact condOfCode_condCode cond
  have hlow : rn.num * 32 + rd.num < 1024 := by omega
  have hdecomp : csincX rd rn rm cond = 2048 * (1265664 + rm.num * 32 + condCode cond * 2) + 1024 * 1 + (rn.num * 32 + rd.num) := by unfold csincX; omega
  have hbit : (csincX rd rn rm cond / 1024) % 2 = 1 := by rw [hdecomp]; omega
  unfold decodeWord decodeRd decodeRegField
  simp only [hwmod, h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15, h16, h17, h18, h19, h20, ite_false, ite_true, and_false]
  simp only [false_and, ite_false, h21, ite_true, hrdmk, hrnmk, hrmmk, hcond, hbit]

theorem decodeWord_asr63 (rd rn : Reg) :
    decodeWord (asr63X rd rn) = some (.asr63 rd rn) := by
  have hd := rd.h; have hn := rn.h
  have hlt : asr63X rd rn < 4294967296 := asr63X_isWord rd rn
  have hwmod : asr63X rd rn % 4294967296 = asr63X rd rn := Nat.mod_eq_of_lt hlt
  have h0 : asr63X rd rn / 8388608 ≠ opMovz := by unfold asr63X opMovz; omega
  have h1 : asr63X rd rn / 8388608 ≠ opMovk := by unfold asr63X opMovk; omega
  have h2 : asr63X rd rn / 4194304 ≠ opAddImm := by unfold asr63X opAddImm; omega
  have h3 : asr63X rd rn / 4194304 ≠ opSubImm := by unfold asr63X opSubImm; omega
  have h4 : asr63X rd rn / 2097152 ≠ opAddReg := by unfold asr63X opAddReg; omega
  have h5 : asr63X rd rn / 2097152 ≠ opSubReg := by unfold asr63X opSubReg; omega
  have h6 : asr63X rd rn / 2097152 ≠ opAndReg := by unfold asr63X opAndReg; omega
  have h7 : asr63X rd rn / 2097152 ≠ opOrrReg := by unfold asr63X opOrrReg; omega
  have h8 : asr63X rd rn / 2097152 ≠ opEorReg := by unfold asr63X opEorReg; omega
  have h9 : asr63X rd rn / 4194304 ≠ opLdr := by unfold asr63X opLdr; omega
  have h10 : asr63X rd rn / 4194304 ≠ opStr := by unfold asr63X opStr; omega
  have h11 : asr63X rd rn / 67108864 ≠ opB := by unfold asr63X opB; omega
  have h12 : asr63X rd rn / 67108864 ≠ opBl := by unfold asr63X opBl; omega
  have h13 : asr63X rd rn / 16777216 ≠ opBCond := by unfold asr63X opBCond; omega
  have h14 : asr63X rd rn ≠ ret := by unfold asr63X ret; omega
  have h15 : asr63X rd rn / 2097152 ≠ opSvc := by unfold asr63X opSvc; omega
  have h16 : asr63X rd rn / 2097152 ≠ opAddsReg := by unfold asr63X opAddsReg; omega
  have h17 : asr63X rd rn / 2097152 ≠ opSubsReg := by unfold asr63X opSubsReg; omega
  have h18 : asr63X rd rn / 2097152 ≠ opMadd := by unfold asr63X opMadd; omega
  have h19 : asr63X rd rn / 2097152 ≠ opSmulh := by unfold asr63X opSmulh; omega
  have h20 : asr63X rd rn / 2097152 ≠ opDiv := by unfold asr63X opDiv; omega
  have h21 : asr63X rd rn / 2097152 ≠ opSel := by unfold asr63X opSel; omega
  have h22 : asr63X rd rn / 1024 = opAsr63 := by unfold asr63X opAsr63; omega
  have hrd : asr63X rd rn % 32 = rd.num := by unfold asr63X; omega
  have hrdmk : mkReg5 (asr63X rd rn % 32) = some rd := by rw [hrd]; exact mkReg5_of rd
  have hrn : (asr63X rd rn / 2 ^ 5) % 32 = rn.num := by unfold asr63X; omega
  have hrnmk : mkReg5 ((asr63X rd rn / 2 ^ 5) % 32) = some rn := by rw [hrn]; exact mkReg5_of rn
  unfold decodeWord decodeRd decodeRegField
  simp only [hwmod, h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15, h16, h17, h18, h19, h20, h21, ite_false, ite_true, and_false]
  simp only [false_and, ite_false, h22, ite_true, hrdmk, hrnmk]

theorem decodeWord_udf : decodeWord udf = some .udf := by
  have hlt : udf < 4294967296 := udf_isWord
  have hwmod : udf % 4294967296 = udf := Nat.mod_eq_of_lt hlt
  have h0 : udf / 8388608 ≠ opMovz := by unfold udf opMovz; omega
  have h1 : udf / 8388608 ≠ opMovk := by unfold udf opMovk; omega
  have h2 : udf / 4194304 ≠ opAddImm := by unfold udf opAddImm; omega
  have h3 : udf / 4194304 ≠ opSubImm := by unfold udf opSubImm; omega
  have h4 : udf / 2097152 ≠ opAddReg := by unfold udf opAddReg; omega
  have h5 : udf / 2097152 ≠ opSubReg := by unfold udf opSubReg; omega
  have h6 : udf / 2097152 ≠ opAndReg := by unfold udf opAndReg; omega
  have h7 : udf / 2097152 ≠ opOrrReg := by unfold udf opOrrReg; omega
  have h8 : udf / 2097152 ≠ opEorReg := by unfold udf opEorReg; omega
  have h9 : udf / 4194304 ≠ opLdr := by unfold udf opLdr; omega
  have h10 : udf / 4194304 ≠ opStr := by unfold udf opStr; omega
  have h11 : udf / 67108864 ≠ opB := by unfold udf opB; omega
  have h12 : udf / 67108864 ≠ opBl := by unfold udf opBl; omega
  have h13 : udf / 16777216 ≠ opBCond := by unfold udf opBCond; omega
  have h14 : udf ≠ ret := by unfold udf ret; omega
  have h15 : udf / 2097152 ≠ opSvc := by unfold udf opSvc; omega
  have h16 : udf / 2097152 ≠ opAddsReg := by unfold udf opAddsReg; omega
  have h17 : udf / 2097152 ≠ opSubsReg := by unfold udf opSubsReg; omega
  have h18 : udf / 2097152 ≠ opMadd := by unfold udf opMadd; omega
  have h19 : udf / 2097152 ≠ opSmulh := by unfold udf opSmulh; omega
  have h20 : udf / 2097152 ≠ opDiv := by unfold udf opDiv; omega
  have h21 : udf / 2097152 ≠ opSel := by unfold udf opSel; omega
  have h22 : udf / 1024 ≠ opAsr63 := by unfold udf opAsr63; omega
  have h23 : udf = 0 := by unfold udf; decide
  unfold decodeWord
  simp only [hwmod, h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15, h16, h17, h18, h19, h20, h21, h22, ite_false, ite_true, and_false]
  simp only [false_and, ite_false, h23, ite_true]

theorem decodeBytes_addsReg (rd rn rm : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (addsRegX rd rn rm) ++ rest) = some (.addsReg rd rn rm, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (addsRegX_isWord rd rn rm), decodeWord_addsReg]

theorem decodeBytes_subsReg (rd rn rm : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (subsRegX rd rn rm) ++ rest) = some (.subsReg rd rn rm, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (subsRegX_isWord rd rn rm), decodeWord_subsReg]

theorem decodeBytes_mul (rd rn rm : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (mulX rd rn rm) ++ rest) = some (.mul rd rn rm, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (mulX_isWord rd rn rm), decodeWord_mul]

theorem decodeBytes_msub (rd rn rm ra : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (msubX rd rn rm ra) ++ rest) =
      some (.msub rd rn rm ra, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (msubX_isWord rd rn rm ra), decodeWord_msub]

theorem decodeBytes_smulh (rd rn rm : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (smulhX rd rn rm) ++ rest) = some (.smulh rd rn rm, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (smulhX_isWord rd rn rm), decodeWord_smulh]

theorem decodeBytes_udiv (rd rn rm : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (udivX rd rn rm) ++ rest) = some (.udiv rd rn rm, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (udivX_isWord rd rn rm), decodeWord_udiv]

theorem decodeBytes_sdiv (rd rn rm : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (sdivX rd rn rm) ++ rest) = some (.sdiv rd rn rm, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (sdivX_isWord rd rn rm), decodeWord_sdiv]

theorem decodeBytes_csel (rd rn rm : Reg) (cond : Cond) (rest : Bytes) :
    decodeBytes (wordBytes (cselX rd rn rm cond) ++ rest) = some (.csel rd rn rm cond, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (cselX_isWord rd rn rm cond), decodeWord_csel]

theorem decodeBytes_csinc (rd rn rm : Reg) (cond : Cond) (rest : Bytes) :
    decodeBytes (wordBytes (csincX rd rn rm cond) ++ rest) = some (.csinc rd rn rm cond, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (csincX_isWord rd rn rm cond), decodeWord_csinc]

theorem decodeBytes_asr63 (rd rn : Reg) (rest : Bytes) :
    decodeBytes (wordBytes (asr63X rd rn) ++ rest) = some (.asr63 rd rn, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt (asr63X_isWord rd rn), decodeWord_asr63]

theorem decodeBytes_udf (rest : Bytes) :
    decodeBytes (wordBytes udf ++ rest) = some (.udf, rest) := by
  rw [decodeBytes_wordBytes, Nat.mod_eq_of_lt udf_isWord, decodeWord_udf]

/-! ### Field-range theorem for every decoded instruction -/

theorem decodeWord_wellFormed {w : Nat} {i : Instr}
    (h : decodeWord w = some i) : i.WellFormed := by
  unfold decodeWord at h
  dsimp only at h
  generalize hW : w % 4294967296 = W at h
  clear hW
  by_cases c0 : W / 8388608 = opMovz
  · rw [if_pos c0] at h
    cases hd : decodeRd W with
    | none =>
      rw [hd] at h; simp at h
    | some rd =>
      rw [hd] at h; dsimp only at h
      simp only [Option.some.injEq] at h
      subst h
      simp only [Instr.WellFormed]
      exact ⟨Nat.mod_lt _ (by decide), Nat.mod_lt _ (by decide)⟩
  · rw [if_neg c0] at h
    by_cases c1 : W / 8388608 = opMovk
    · rw [if_pos c1] at h
      cases hd : decodeRd W with
      | none =>
        rw [hd] at h; simp at h
      | some rd =>
        rw [hd] at h; dsimp only at h
        simp only [Option.some.injEq] at h
        subst h
        simp only [Instr.WellFormed]
        exact ⟨Nat.mod_lt _ (by decide), Nat.mod_lt _ (by decide)⟩
    · rw [if_neg c1] at h
      by_cases c2 : W / 4194304 = opAddImm
      · rw [if_pos c2] at h
        cases hd : decodeRd W with
        | none =>
          rw [hd] at h; simp at h
        | some rd =>
          cases hr : decodeRegField W 5 with
          | none =>
            rw [hd, hr] at h; simp at h
          | some rn =>
            rw [hd, hr] at h; dsimp only at h
            simp only [Option.some.injEq] at h
            subst h
            simp only [Instr.WellFormed]
            exact Nat.mod_lt _ (by decide)
      · rw [if_neg c2] at h
        by_cases c3 : W / 4194304 = opSubImm
        · rw [if_pos c3] at h
          cases hd : decodeRd W with
          | none =>
            rw [hd] at h; simp at h
          | some rd =>
            cases hr : decodeRegField W 5 with
            | none =>
              rw [hd, hr] at h; simp at h
            | some rn =>
              rw [hd, hr] at h; dsimp only at h
              simp only [Option.some.injEq] at h
              subst h
              simp only [Instr.WellFormed]
              exact Nat.mod_lt _ (by decide)
        · rw [if_neg c3] at h
          by_cases c4 : W / 2097152 = opAddReg
          · rw [if_pos c4] at h
            cases hd : decodeRd W with
            | none =>
              rw [hd] at h; simp at h
            | some rd =>
              cases hr : decodeRegField W 5 with
              | none =>
                rw [hd, hr] at h; simp at h
              | some rn =>
                cases hm : decodeRegField W 16 with
                | none =>
                  rw [hd, hr, hm] at h; simp at h
                | some rm =>
                  rw [hd, hr, hm] at h; dsimp only at h
                  simp only [Option.some.injEq] at h
                  subst h
                  simp only [Instr.WellFormed]
          · rw [if_neg c4] at h
            by_cases c5 : W / 2097152 = opSubReg
            · rw [if_pos c5] at h
              cases hd : decodeRd W with
              | none =>
                rw [hd] at h; simp at h
              | some rd =>
                cases hr : decodeRegField W 5 with
                | none =>
                  rw [hd, hr] at h; simp at h
                | some rn =>
                  cases hm : decodeRegField W 16 with
                  | none =>
                    rw [hd, hr, hm] at h; simp at h
                  | some rm =>
                    rw [hd, hr, hm] at h; dsimp only at h
                    simp only [Option.some.injEq] at h
                    subst h
                    simp only [Instr.WellFormed]
            · rw [if_neg c5] at h
              by_cases c6 : W / 2097152 = opAndReg
              · rw [if_pos c6] at h
                cases hd : decodeRd W with
                | none =>
                  rw [hd] at h; simp at h
                | some rd =>
                  cases hr : decodeRegField W 5 with
                  | none =>
                    rw [hd, hr] at h; simp at h
                  | some rn =>
                    cases hm : decodeRegField W 16 with
                    | none =>
                      rw [hd, hr, hm] at h; simp at h
                    | some rm =>
                      rw [hd, hr, hm] at h; dsimp only at h
                      simp only [Option.some.injEq] at h
                      subst h
                      simp only [Instr.WellFormed]
              · rw [if_neg c6] at h
                by_cases c7 : W / 2097152 = opOrrReg
                · rw [if_pos c7] at h
                  cases hd : decodeRd W with
                  | none =>
                    rw [hd] at h; simp at h
                  | some rd =>
                    cases hr : decodeRegField W 5 with
                    | none =>
                      rw [hd, hr] at h; simp at h
                    | some rn =>
                      cases hm : decodeRegField W 16 with
                      | none =>
                        rw [hd, hr, hm] at h; simp at h
                      | some rm =>
                        rw [hd, hr, hm] at h; dsimp only at h
                        by_cases h31 : rn.num = 31
                        · rw [if_pos h31] at h
                          simp only [Option.some.injEq] at h
                          subst h
                          simp only [Instr.WellFormed]
                        · rw [if_neg h31] at h
                          simp only [Option.some.injEq] at h
                          subst h
                          simp only [Instr.WellFormed]
                · rw [if_neg c7] at h
                  by_cases c8 : W / 2097152 = opEorReg
                  · rw [if_pos c8] at h
                    cases hd : decodeRd W with
                    | none =>
                      rw [hd] at h; simp at h
                    | some rd =>
                      cases hr : decodeRegField W 5 with
                      | none =>
                        rw [hd, hr] at h; simp at h
                      | some rn =>
                        cases hm : decodeRegField W 16 with
                        | none =>
                          rw [hd, hr, hm] at h; simp at h
                        | some rm =>
                          rw [hd, hr, hm] at h; dsimp only at h
                          simp only [Option.some.injEq] at h
                          subst h
                          simp only [Instr.WellFormed]
                  · rw [if_neg c8] at h
                    by_cases c9 : W / 4194304 = opLdr
                    · rw [if_pos c9] at h
                      cases hd : decodeRd W with
                      | none =>
                        rw [hd] at h; simp at h
                      | some rd =>
                        cases hr : decodeRegField W 5 with
                        | none =>
                          rw [hd, hr] at h; simp at h
                        | some rn =>
                          rw [hd, hr] at h; dsimp only at h
                          simp only [Option.some.injEq] at h
                          subst h
                          simp only [Instr.WellFormed]
                          have hlt : (W / 1024) % 4096 < 4096 := Nat.mod_lt _ (by decide)
                          constructor <;> omega
                    · rw [if_neg c9] at h
                      by_cases c10 : W / 4194304 = opStr
                      · rw [if_pos c10] at h
                        cases hd : decodeRd W with
                        | none =>
                          rw [hd] at h; simp at h
                        | some rd =>
                          cases hr : decodeRegField W 5 with
                          | none =>
                            rw [hd, hr] at h; simp at h
                          | some rn =>
                            rw [hd, hr] at h; dsimp only at h
                            simp only [Option.some.injEq] at h
                            subst h
                            simp only [Instr.WellFormed]
                            have hlt : (W / 1024) % 4096 < 4096 := Nat.mod_lt _ (by decide)
                            constructor <;> omega
                      · rw [if_neg c10] at h
                        by_cases c11 : W / 67108864 = opB
                        · rw [if_pos c11] at h
                          simp only [Option.some.injEq] at h
                          subst h
                          simp only [Instr.WellFormed]
                          exact Nat.mod_lt _ (by decide)
                        · rw [if_neg c11] at h
                          by_cases c12 : W / 67108864 = opBl
                          · rw [if_pos c12] at h
                            simp only [Option.some.injEq] at h
                            subst h
                            simp only [Instr.WellFormed]
                            exact Nat.mod_lt _ (by decide)
                          · rw [if_neg c12] at h
                            by_cases c13 : W / 16777216 = opBCond
                            · rw [if_pos c13] at h
                              cases hc : decodeWord.condOfCode (W % 16) with
                              | none =>
                                rw [hc] at h; simp at h
                              | some c =>
                                rw [hc] at h; dsimp only at h
                                simp only [Option.some.injEq] at h
                                subst h
                                simp only [Instr.WellFormed]
                                exact Nat.mod_lt _ (by decide)
                            · rw [if_neg c13] at h
                              by_cases c14 : W = ret
                              · rw [if_pos c14] at h
                                simp only [Option.some.injEq] at h
                                subst h
                                simp only [Instr.WellFormed]
                              · rw [if_neg c14] at h
                                by_cases c15 : W / 2097152 = opSvc ∧ W % 32 = 1
                                · rw [if_pos c15] at h
                                  simp only [Option.some.injEq] at h
                                  subst h
                                  simp only [Instr.WellFormed]
                                  exact Nat.mod_lt _ (by decide)
                                · rw [if_neg c15] at h
                                  by_cases c16 : W / 2097152 = opAddsReg
                                  · rw [if_pos c16] at h
                                    cases hd : decodeRd W with
                                    | none => rw [hd] at h; simp at h
                                    | some rd =>
                                      cases hr : decodeRegField W 5 with
                                      | none => rw [hd, hr] at h; simp at h
                                      | some rn =>
                                        cases hm : decodeRegField W 16 with
                                        | none => rw [hd, hr, hm] at h; simp at h
                                        | some rm =>
                                          rw [hd, hr, hm] at h
                                          simp only [Option.some.injEq] at h
                                          subst h
                                          simp [Instr.WellFormed]
                                  · rw [if_neg c16] at h
                                    by_cases c17 : W / 2097152 = opSubsReg
                                    · rw [if_pos c17] at h
                                      cases hd : decodeRd W with
                                      | none => rw [hd] at h; simp at h
                                      | some rd =>
                                        cases hr : decodeRegField W 5 with
                                        | none => rw [hd, hr] at h; simp at h
                                        | some rn =>
                                          cases hm : decodeRegField W 16 with
                                          | none => rw [hd, hr, hm] at h; simp at h
                                          | some rm =>
                                            rw [hd, hr, hm] at h
                                            simp only [Option.some.injEq] at h
                                            subst h
                                            simp [Instr.WellFormed]
                                    · rw [if_neg c17] at h
                                      by_cases c18 : W / 2097152 = opMadd
                                      · rw [if_pos c18] at h
                                        cases hd : decodeRd W with
                                        | none => rw [hd] at h; simp at h
                                        | some rd =>
                                          cases hr : decodeRegField W 5 with
                                          | none => rw [hd, hr] at h; simp at h
                                          | some rn =>
                                            cases hm : decodeRegField W 16 with
                                            | none => rw [hd, hr, hm] at h; simp at h
                                            | some rm =>
                                              cases ha : mkReg5 ((W / 1024) % 32) with
                                              | none => rw [hd, hr, hm, ha] at h; simp at h
                                              | some ra =>
                                                rw [hd, hr, hm, ha] at h
                                                dsimp only at h
                                                split at h
                                                · simp only [Option.some.injEq] at h
                                                  subst h
                                                  simp [Instr.WellFormed]
                                                · split at h
                                                  · simp only [Option.some.injEq] at h
                                                    subst h
                                                    simp [Instr.WellFormed]
                                                  · simp at h
                                      · rw [if_neg c18] at h
                                        by_cases c19 : W / 2097152 = opSmulh
                                        · rw [if_pos c19] at h
                                          cases hd : decodeRd W with
                                          | none => rw [hd] at h; simp at h
                                          | some rd =>
                                            cases hr : decodeRegField W 5 with
                                            | none => rw [hd, hr] at h; simp at h
                                            | some rn =>
                                              cases hm : decodeRegField W 16 with
                                              | none => rw [hd, hr, hm] at h; simp at h
                                              | some rm =>
                                                rw [hd, hr, hm] at h
                                                dsimp only at h
                                                split at h
                                                · simp only [Option.some.injEq] at h
                                                  subst h
                                                  simp [Instr.WellFormed]
                                                · simp at h
                                        · rw [if_neg c19] at h
                                          by_cases c20 : W / 2097152 = opDiv
                                          · rw [if_pos c20] at h
                                            cases hd : decodeRd W with
                                            | none => rw [hd] at h; simp at h
                                            | some rd =>
                                              cases hr : decodeRegField W 5 with
                                              | none => rw [hd, hr] at h; simp at h
                                              | some rn =>
                                                cases hm : decodeRegField W 16 with
                                                | none => rw [hd, hr, hm] at h; simp at h
                                                | some rm =>
                                                  rw [hd, hr, hm] at h
                                                  dsimp only at h
                                                  by_cases hop2 : (W / 1024) % 64 = 2
                                                  · rw [hop2] at h
                                                    simp only [Option.some.injEq] at h
                                                    subst h
                                                    simp [Instr.WellFormed]
                                                  · by_cases hop3 : (W / 1024) % 64 = 3
                                                    · rw [hop3] at h
                                                      simp only [Option.some.injEq] at h
                                                      subst h
                                                      simp [Instr.WellFormed]
                                                    · simp [hop2, hop3] at h
                                          · rw [if_neg c20] at h
                                            by_cases c21 : W / 2097152 = opSel
                                            · rw [if_pos c21] at h
                                              cases hd : decodeRd W with
                                              | none => rw [hd] at h; simp at h
                                              | some rd =>
                                                cases hr : decodeRegField W 5 with
                                                | none => rw [hd, hr] at h; simp at h
                                                | some rn =>
                                                  cases hm : decodeRegField W 16 with
                                                  | none => rw [hd, hr, hm] at h; simp at h
                                                  | some rm =>
                                                    rw [hd, hr, hm] at h
                                                    dsimp only at h
                                                    cases hc : decodeWord.condOfCode ((W / 4096) % 16) with
                                                    | none => rw [hc] at h; simp at h
                                                    | some c =>
                                                      rw [hc] at h
                                                      dsimp only at h
                                                      split at h
                                                      · simp only [Option.some.injEq] at h
                                                        subst h
                                                        simp [Instr.WellFormed]
                                                      · simp only [Option.some.injEq] at h
                                                        subst h
                                                        simp [Instr.WellFormed]
                                            · rw [if_neg c21] at h
                                              by_cases c22 : W / 1024 = opAsr63
                                              · rw [if_pos c22] at h
                                                cases hd : decodeRd W with
                                                | none => rw [hd] at h; simp at h
                                                | some rd =>
                                                  cases hr : decodeRegField W 5 with
                                                  | none => rw [hd, hr] at h; simp at h
                                                  | some rn =>
                                                    rw [hd, hr] at h
                                                    simp only [Option.some.injEq] at h
                                                    subst h
                                                    simp [Instr.WellFormed]
                                              · rw [if_neg c22] at h
                                                by_cases c23 : W = 0
                                                · rw [if_pos c23] at h
                                                  simp only [Option.some.injEq] at h
                                                  subst h
                                                  simp [Instr.WellFormed]
                                                · rw [if_neg c23] at h
                                                  simp at h

/-- Every successful byte decode consumes exactly four bytes and produces a
    well-formed instruction. -/
theorem decodeBytes_wellFormed {bs rest : Bytes} {i : Instr}
    (h : decodeBytes bs = some (i, rest)) :
    i.WellFormed ∧ bs.length = rest.length + 4 :=
  ⟨by
    unfold decodeBytes at h
    cases bs with
    | nil => simp at h
    | cons b0 r1 => cases r1 with
      | nil => simp at h
      | cons b1 r2 => cases r2 with
        | nil => simp at h
        | cons b2 r3 => cases r3 with
          | nil => simp at h
          | cons b3 rest' =>
            simp only at h
            split at h
            · split at h
              · simp (config := { decide := true }) only [Option.some.injEq, Prod.mk.injEq] at h
                rcases h with ⟨rfl, rfl⟩
                exact decodeWord_wellFormed ‹_›
              · simp at h
            · simp at h,
    decodeBytes_advance h⟩

end Lore.A64Decode
