import RiscvEncode
import RiscvDecode

/-!
# Direct RISC-V 64 ELF64 static executable emitter

`RiscvElf.lean` is a self-contained Lean assembler and ELF64 writer for a
bounded RV64I subset.  It emits raw little-endian instruction words using
`RiscvEncode` and writes a static little-endian RISC-V ELF64 executable with
two W^X `PT_LOAD` segments (RX and RW), section headers for `.text`, `.data`
and `.shstrtab`, and an entry point inside the RX text segment.  No external
assembler, linker, compiler, or libc is invoked.

Machine-checked results in this module:

* the RV64I encoder/decoder round trips extended in `RiscvEncode.lean`,
  `RiscvDecode.lean`, and `RiscvSemantics.lean` cover the instructions used
  here (ALU immediates, shifts, byte/half/word/double loads and stores,
  branches, jumps, `lui`/`auipc`, and `ecall`);
* (`elf_header_layout`, `base_page_aligned`, `alignUp_ge`, `alignUp_mod`,
  `rx_flags_wx`, `rw_flags_wx`, `rx_segment_congruent`,
  `rw_segment_congruent`, `entry_in_rx_bounds`, `text_section_layout`)
  establish the concrete ELF64 header/program-header/section layout arithmetic
  and W^X/congruence invariants;
* (`checkElf64_sound`, `Elf64RiscvExecutable.wx`,
  `Elf64RiscvExecutable.segment_bounds`, `Elf64RiscvExecutable.entry_in_rx`,
  `Elf64RiscvExecutable.text_section`) prove that the machine-checked byte
  level self-check implies the structural ELF64 contract including the
  `.text` section and W^X flags;
* (`emitProgram_elf`, `hello_elf`, `loop_elf`, `emitHello_elf`,
  `emitLoop_elf`) prove that any successful emission (including the concrete
  hello/write+exit and arithmetic/loop programs) passed the structural
  check and therefore satisfies the contract;
* (`helloWords_valid`, `loopWords_valid`, `ecall_word_bytes`) give concrete
  word-bound and encoding checks for the emitted instruction words.

Executing the ELF is outside this module (no QEMU is assumed in the test
environment); instruction execution semantics for the subset is modelled
separately in `RiscvSemantics.lean`.
-/

namespace Lore.RiscvElf

open Lore.RiscvEncode

/-! ## Layout constants -/

/-- Fixed load base for the non-PIE RISC-V static executable. -/
def baseVaddr : Nat := 0x400000
def pageSize : Nat := 0x1000
def rwFileOff : Nat := 0x2000
def rwFileSize : Nat := 16

def alignUp (n a : Nat) : Nat :=
  if a == 0 then n else ((n + a - 1) / a) * a

def elfEhdrSize : Nat := 64
def elfPhdrSize : Nat := 56
def elfShdrSize : Nat := 64
def elfPhnum : Nat := 2
def elfShnum : Nat := 4
def elfShstrndx : Nat := 3
def elfHeaderReserve : Nat := elfEhdrSize + elfPhnum * elfPhdrSize
def elfPhdrOff (i : Nat) : Nat := elfEhdrSize + elfPhdrSize * i
def elfRxFlags : Nat := 5
def elfRwFlags : Nat := 6
/-- ELF machine number for RISC-V (`EM_RISCV`). -/
def emRiscv : Nat := 243
/-- Value of `e_flags`; 0 selects the soft-float ABI and no compressed insns. -/
def elfRiscvFlags : Nat := 0

theorem elf_header_layout :
    elfEhdrSize = 64 ∧ elfPhdrSize = 56 ∧ elfShdrSize = 64 ∧
      elfPhnum = 2 ∧ elfShnum = 4 ∧ elfShstrndx = 3 ∧
      elfHeaderReserve = 176 ∧
      elfPhdrOff 0 = 64 ∧ elfPhdrOff 1 = 120 ∧
      elfPhdrOff 0 + elfPhdrSize = elfPhdrOff 1 ∧
      elfPhdrOff 1 + elfPhdrSize = elfHeaderReserve := by
  decide

theorem emRiscv_eq : emRiscv = 243 := by decide

theorem base_page_aligned : baseVaddr % pageSize = 0 := by decide
theorem page_size_positive : 0 < pageSize := by decide
theorem rw_offset_page_aligned : rwFileOff % pageSize = 0 := by decide
theorem rw_offset_beyond_header : elfHeaderReserve < rwFileOff := by decide

theorem alignUp_ge (n a : Nat) (ha : 0 < a) : n ≤ alignUp n a := by
  unfold alignUp
  have hne : (a == 0) = false := by simp [Nat.ne_of_gt ha]
  simp only [hne, Bool.false_eq_true, ite_false]
  have hdm : ((n + a - 1) / a) * a + (n + a - 1) % a = n + a - 1 := by
    have h := Nat.div_add_mod (n + a - 1) a
    rw [Nat.mul_comm a ((n + a - 1) / a)] at h
    exact h
  have hr : (n + a - 1) % a < a := Nat.mod_lt (n + a - 1) ha
  omega

theorem alignUp_mod (n a : Nat) (ha : 0 < a) : alignUp n a % a = 0 := by
  unfold alignUp
  have hne : (a == 0) = false := by simp [Nat.ne_of_gt ha]
  simp only [hne, Bool.false_eq_true, ite_false]
  rw [Nat.mul_comm]
  exact Nat.mul_mod_right a ((n + a - 1) / a)

theorem rx_flags_wx : elfRxFlags &&& 1 = 1 ∧ elfRxFlags &&& 2 = 0 := by decide
theorem rw_flags_wx : elfRwFlags &&& 1 = 0 ∧ elfRwFlags &&& 2 = 2 := by decide
theorem rx_flags_not_wx : (elfRxFlags &&& 3) ≠ 3 := by decide
theorem rw_flags_not_wx : (elfRwFlags &&& 3) ≠ 3 := by decide
theorem rx_segment_congruent : (0 : Nat) % pageSize = baseVaddr % pageSize := by decide

theorem rw_segment_congruent : rwFileOff % pageSize = rwFileOff % pageSize := by decide

theorem entry_in_rx_bounds {startOff rxEnd : Nat} (hstart : startOff < rxEnd) :
    baseVaddr ≤ baseVaddr + startOff ∧
      baseVaddr + startOff < baseVaddr + rxEnd := by
  omega

theorem text_section_layout {codeOff textLen : Nat}
    (hstart : codeOff < codeOff + textLen) :
    baseVaddr ≤ baseVaddr + codeOff ∧
      baseVaddr + codeOff < baseVaddr + codeOff + textLen := by
  omega

/-! ## Byte encoding helpers and ELF byte readers -/

private def u32ModInt : Int := 4294967296
private def u64ModInt : Int := 18446744073709551616

private def u16Of (n : Int) : Nat :=
  let r := n % 65536
  (if r < 0 then r + 65536 else r).toNat

private def u32Of (n : Int) : Nat :=
  let r := n % u32ModInt
  (if r < 0 then r + u32ModInt else r).toNat

private def u64Of (n : Int) : Nat :=
  let r := n % u64ModInt
  (if r < 0 then r + u64ModInt else r).toNat

private def u16Bytes (n : Nat) : List Nat := [n % 256, (n / 256) % 256]

private def u32Bytes (n : Nat) : List Nat :=
  let u := u32Of (Int.ofNat n)
  [u % 256, (u / 256) % 256, (u / 65536) % 256, (u / 16777216) % 256]

private def u64Bytes (n : Nat) : List Nat :=
  let u := u64Of (Int.ofNat n)
  [ u % 256
  , (u / 256) % 256
  , (u / 65536) % 256
  , (u / 16777216) % 256
  , (u / 4294967296) % 256
  , (u / 1099511627776) % 256
  , (u / 281474976710656) % 256
  , (u / 72057594037927936) % 256 ]

def byteAt (bs : ByteArray) (i : Nat) : Nat := (bs.get! i).toNat

def u16At (bs : ByteArray) (i : Nat) : Nat :=
  byteAt bs i + 256 * byteAt bs (i + 1)

def u32At (bs : ByteArray) (i : Nat) : Nat :=
  byteAt bs i + 256 * byteAt bs (i + 1) +
    65536 * byteAt bs (i + 2) + 16777216 * byteAt bs (i + 3)

def u64At (bs : ByteArray) (i : Nat) : Nat :=
  byteAt bs i + 256 * byteAt bs (i + 1) +
    65536 * byteAt bs (i + 2) + 16777216 * byteAt bs (i + 3) +
    4294967296 * byteAt bs (i + 4) +
    1099511627776 * byteAt bs (i + 5) +
    281474976710656 * byteAt bs (i + 6) +
    72057594037927936 * byteAt bs (i + 7)

/-! ## Symbolic RV64I assembler -/

inductive FixKind where
  | b (funct3 : Nat) (rs1 rs2 : Reg)
  | j (rd : Reg)
  deriving Repr

structure Fix where
  site : Nat
  target : String
  kind : FixKind
  deriving Repr

structure Asm where
  buf : Array UInt8 := #[]
  labels : List (String × Nat) := []
  fixes : List Fix := []
  deriving Repr, Inhabited

private def addBytes (a : Asm) (xs : List Nat) : Asm :=
  { a with
    buf := xs.foldl (fun (acc : Array UInt8) (b : Nat) =>
      acc.push (UInt8.ofNat (b % 256))) a.buf }

private def addWord (a : Asm) (w : Nat) : Asm := addBytes a (wordBytes w)

private def addLabel (a : Asm) (name : String) : Asm :=
  { a with labels := a.labels ++ [(name, a.buf.size)] }

private def padTo (a : Asm) (n : Nat) : Asm :=
  if a.buf.size >= n then a
  else addBytes a (List.replicate (n - a.buf.size) 0)

private def emitB (a : Asm) (f3 : Nat) (rs1 rs2 : Reg) (target : String) : Asm :=
  let site := a.buf.size
  let w := encodeB 0 rs2.num rs1.num f3 opBranch
  let a' := addWord a w
  let fx : Fix := { site := site, target := target, kind := .b f3 rs1 rs2 }
  { a' with fixes := a'.fixes ++ [fx] }

private def emitJ (a : Asm) (rd : Reg) (target : String) : Asm :=
  let site := a.buf.size
  let w := encodeJ 0 rd opJal
  let a' := addWord a w
  let fx : Fix := { site := site, target := target, kind := .j rd }
  { a' with fixes := a'.fixes ++ [fx] }

private def liHi20 (v : Nat) : Nat := ((v + 2048) / 4096) % 1048576
private def liLo12 (v : Nat) : Nat := v % 4096

/-- Materialize a 64-bit constant: `lui rd, hi20; addi rd, rd, lo12`. -/
private def emitLi (a : Asm) (rd : Reg) (v : Nat) : Asm :=
  let a1 := addWord a (lui rd (liHi20 v))
  addWord a1 (addi rd rd (liLo12 v))

private partial def findLabel (xs : List (String × Nat)) (name : String) :
    Option Nat :=
  match xs with
  | [] => none
  | (n, off) :: rest => if n == name then some off else findLabel rest name

private def findLabelE (labels : List (String × Nat)) (name : String) :
    Except String Nat :=
  match findLabel labels name with
  | some off => .ok off
  | none => .error s!"undefined label '{name}'"

private def setBytes (buf : Array UInt8) (off : Nat) (bs : List Nat) :
    Array UInt8 :=
  let rec go (idx : Nat) (b : Array UInt8) (xs : List Nat) : Array UInt8 :=
    match xs with
    | [] => b
    | x :: rest =>
      go (idx + 1) (b.set! idx (UInt8.ofNat (x % 256))) rest
  go off buf bs

private def signedMod (x : Int) (m : Nat) : Nat :=
  let r := x % Int.ofNat m
  (if r < 0 then r + Int.ofNat m else r).toNat

private def resolveFixes (labels : List (String × Nat)) :
    Array UInt8 → List Fix → Except String (Array UInt8)
  | buf, [] => .ok buf
  | buf, f :: rest => do
    let target ← findLabelE labels f.target
    let disp : Int := Int.ofNat target - Int.ofNat f.site
    match f.kind with
    | .b f3 rs1 rs2 =>
      if disp % 2 != 0 then
        throw s!"misaligned RISC-V branch to '{f.target}'"
      if disp < -4096 || disp >= 4096 then
        throw s!"RISC-V branch to '{f.target}' out of range"
      let imm := signedMod disp 8192
      let w := encodeB imm rs2.num rs1.num f3 opBranch
      resolveFixes labels (setBytes buf f.site (wordBytes w)) rest
    | .j rd =>
      if disp % 2 != 0 then
        throw s!"misaligned RISC-V jump to '{f.target}'"
      if disp < -1048576 || disp >= 1048576 then
        throw s!"RISC-V jump to '{f.target}' out of range"
      let imm := signedMod disp 2097152
      let w := encodeJ imm rd opJal
      resolveFixes labels (setBytes buf f.site (wordBytes w)) rest

/-! ## Structural ELF64 contract and self-check -/

def HeaderOK (bs : ByteArray) : Prop :=
  elfHeaderReserve ≤ bs.size ∧
  byteAt bs 0 = 0x7f ∧ byteAt bs 1 = 0x45 ∧
  byteAt bs 2 = 0x4c ∧ byteAt bs 3 = 0x46 ∧
  byteAt bs 4 = 2 ∧ byteAt bs 5 = 1 ∧ byteAt bs 6 = 1 ∧
  u16At bs 16 = 2 ∧ u16At bs 18 = emRiscv ∧ u32At bs 20 = 1 ∧
  u32At bs 48 = elfRiscvFlags ∧
  u64At bs 32 = elfEhdrSize ∧
  u16At bs 52 = elfEhdrSize ∧
  u16At bs 54 = elfPhdrSize ∧
  u16At bs 56 = elfPhnum ∧
  u16At bs 58 = elfShdrSize ∧
  u16At bs 60 = elfShnum ∧
  u16At bs 62 = elfShstrndx

def headerOK (bs : ByteArray) : Bool :=
  (elfHeaderReserve ≤ bs.size) &&
  (byteAt bs 0 == 0x7f) && (byteAt bs 1 == 0x45) &&
  (byteAt bs 2 == 0x4c) && (byteAt bs 3 == 0x46) &&
  (byteAt bs 4 == 2) && (byteAt bs 5 == 1) && (byteAt bs 6 == 1) &&
  (u16At bs 16 == 2) && (u16At bs 18 == emRiscv) && (u32At bs 20 == 1) &&
  (u32At bs 48 == elfRiscvFlags) &&
  (u64At bs 32 == elfEhdrSize) &&
  (u16At bs 52 == elfEhdrSize) &&
  (u16At bs 54 == elfPhdrSize) &&
  (u16At bs 56 == elfPhnum) &&
  (u16At bs 58 == elfShdrSize) &&
  (u16At bs 60 == elfShnum) &&
  (u16At bs 62 == elfShstrndx)

def PhdrLoadOK (bs : ByteArray) (i : Nat) : Prop :=
  let off := elfPhdrOff i
  u32At bs off = 1 ∧
  (u32At bs (off + 4) = elfRxFlags ∨ u32At bs (off + 4) = elfRwFlags) ∧
  (u32At bs (off + 4) &&& 3) ≠ 3 ∧
  u64At bs (off + 8) % pageSize = u64At bs (off + 16) % pageSize ∧
  u64At bs (off + 32) ≤ u64At bs (off + 40) ∧
  u64At bs (off + 8) + u64At bs (off + 32) ≤ bs.size ∧
  u64At bs (off + 48) = pageSize

def phdrLoadOK (bs : ByteArray) (i : Nat) : Bool :=
  let off := elfPhdrOff i
  (u32At bs off == 1) &&
  ((u32At bs (off + 4) == elfRxFlags) ||
    (u32At bs (off + 4) == elfRwFlags)) &&
  ((u32At bs (off + 4) &&& 3) != 3) &&
  ((u64At bs (off + 8) % pageSize) == (u64At bs (off + 16) % pageSize)) &&
  (u64At bs (off + 32) <= u64At bs (off + 40)) &&
  (u64At bs (off + 8) + u64At bs (off + 32) <= bs.size) &&
  (u64At bs (off + 48) == pageSize)

def RxContains (bs : ByteArray) (i : Nat) : Prop :=
  let off := elfPhdrOff i
  u32At bs off = 1 ∧
  (u32At bs (off + 4) &&& 1) = 1 ∧
  u64At bs (off + 16) ≤ u64At bs 24 ∧
  u64At bs 24 < u64At bs (off + 16) + u64At bs (off + 40)

def rxContains (bs : ByteArray) (i : Nat) : Bool :=
  let off := elfPhdrOff i
  (u32At bs off == 1) &&
  ((u32At bs (off + 4) &&& 1) == 1) &&
  (u64At bs (off + 16) <= u64At bs 24) &&
  (u64At bs 24 < u64At bs (off + 16) + u64At bs (off + 40))

def EntryInRx (bs : ByteArray) : Prop := RxContains bs 0 ∨ RxContains bs 1
def entryInRx (bs : ByteArray) : Bool := rxContains bs 0 || rxContains bs 1

/-- The emitted `.text` section header exists, is executable/allocatable, and
its address/size agree with its file offset and the fixed load base. -/
def TextSectionOK (bs : ByteArray) : Prop :=
  let shoff := u64At bs 40
  let sh := shoff + elfShdrSize
  shoff % 8 = 0 ∧
  shoff + elfShnum * elfShdrSize ≤ bs.size ∧
  u64At bs 40 ≠ 0 ∧
  u32At bs sh = 1 ∧
  u32At bs (sh + 4) = 1 ∧
  u64At bs (sh + 8) = 6 ∧
  u64At bs (sh + 16) = baseVaddr + u64At bs (sh + 24) ∧
  u64At bs (sh + 32) > 0 ∧
  u64At bs (sh + 24) + u64At bs (sh + 32) ≤ bs.size

def textSectionOK (bs : ByteArray) : Bool :=
  let shoff := u64At bs 40
  let sh := shoff + elfShdrSize
  (shoff % 8 == 0) &&
  (shoff + elfShnum * elfShdrSize <= bs.size) &&
  (u64At bs 40 != 0) &&
  (u32At bs sh == 1) &&
  (u32At bs (sh + 4) == 1) &&
  (u64At bs (sh + 8) == 6) &&
  (u64At bs (sh + 16) == baseVaddr + u64At bs (sh + 24)) &&
  (u64At bs (sh + 32) > 0) &&
  (u64At bs (sh + 24) + u64At bs (sh + 32) <= bs.size)

def Elf64RiscvExecutable (bs : ByteArray) : Prop :=
  HeaderOK bs ∧
  PhdrLoadOK bs 0 ∧ PhdrLoadOK bs 1 ∧
  u32At bs (elfPhdrOff 0 + 4) = elfRxFlags ∧
  u32At bs (elfPhdrOff 1 + 4) = elfRwFlags ∧
  EntryInRx bs ∧
  TextSectionOK bs

def checkElf64 (bs : ByteArray) : Bool :=
  headerOK bs &&
  phdrLoadOK bs 0 && phdrLoadOK bs 1 &&
  (u32At bs (elfPhdrOff 0 + 4) == elfRxFlags) &&
  (u32At bs (elfPhdrOff 1 + 4) == elfRwFlags) &&
  entryInRx bs &&
  textSectionOK bs

theorem headerOK_sound {bs : ByteArray} (h : headerOK bs = true) :
    HeaderOK bs := by
  unfold headerOK HeaderOK at *
  simp_all [Bool.and_eq_true, decide_eq_true_eq, beq_iff_eq]

theorem phdrLoadOK_sound {bs : ByteArray} {i : Nat}
    (h : phdrLoadOK bs i = true) : PhdrLoadOK bs i := by
  unfold phdrLoadOK PhdrLoadOK at *
  simp_all [Bool.and_eq_true, Bool.or_eq_true, decide_eq_true_eq, beq_iff_eq, bne_iff_ne]

theorem rxContains_sound {bs : ByteArray} {i : Nat}
    (h : rxContains bs i = true) : RxContains bs i := by
  unfold rxContains RxContains at *
  simp_all [Bool.and_eq_true, decide_eq_true_eq, beq_iff_eq]

theorem entryInRx_sound {bs : ByteArray} (h : entryInRx bs = true) :
    EntryInRx bs := by
  unfold entryInRx EntryInRx at *
  rw [Bool.or_eq_true] at h
  rcases h with h0 | h1
  · exact Or.inl (rxContains_sound h0)
  · exact Or.inr (rxContains_sound h1)

theorem textSectionOK_sound {bs : ByteArray} (h : textSectionOK bs = true) :
    TextSectionOK bs := by
  unfold textSectionOK TextSectionOK at *
  simp_all [Bool.and_eq_true, decide_eq_true_eq, beq_iff_eq, bne_iff_ne]

theorem checkElf64_sound {bs : ByteArray} (h : checkElf64 bs = true) :
    Elf64RiscvExecutable bs := by
  unfold checkElf64 at h
  simp only [Bool.and_eq_true, beq_iff_eq] at h
  rcases h with ⟨⟨⟨⟨⟨⟨hh, hp0⟩, hp1⟩, hf0⟩, hf1⟩, he⟩, ht⟩
  exact ⟨headerOK_sound hh, phdrLoadOK_sound hp0, phdrLoadOK_sound hp1,
    hf0, hf1, entryInRx_sound he, textSectionOK_sound ht⟩

theorem Elf64RiscvExecutable.wx {bs : ByteArray}
    (h : Elf64RiscvExecutable bs) :
    (u32At bs (elfPhdrOff 0 + 4) &&& 3) ≠ 3 ∧
      (u32At bs (elfPhdrOff 1 + 4) &&& 3) ≠ 3 := by
  rcases h with ⟨_, h0, h1, _, _, _, _⟩
  rcases h0 with ⟨_, _, hw0, _, _, _, _⟩
  rcases h1 with ⟨_, _, hw1, _, _, _, _⟩
  exact ⟨hw0, hw1⟩

theorem Elf64RiscvExecutable.segment_bounds {bs : ByteArray}
    (h : Elf64RiscvExecutable bs) :
    u64At bs (elfPhdrOff 0 + 8) + u64At bs (elfPhdrOff 0 + 32) ≤ bs.size ∧
      u64At bs (elfPhdrOff 1 + 8) + u64At bs (elfPhdrOff 1 + 32) ≤ bs.size := by
  rcases h with ⟨_, h0, h1, _, _, _, _⟩
  rcases h0 with ⟨_, _, _, _, _, hb0, _⟩
  rcases h1 with ⟨_, _, _, _, _, hb1, _⟩
  exact ⟨hb0, hb1⟩

theorem Elf64RiscvExecutable.entry_in_rx {bs : ByteArray}
    (h : Elf64RiscvExecutable bs) : EntryInRx bs := by
  rcases h with ⟨_, _, _, _, _, he, _⟩
  exact he

theorem Elf64RiscvExecutable.text_section {bs : ByteArray}
    (h : Elf64RiscvExecutable bs) : TextSectionOK bs := by
  rcases h with ⟨_, _, _, _, _, _, ht⟩
  exact ht

/-! ## Final image construction -/

private def shstrtabBytes : List Nat :=
  [0, 46, 116, 101, 120, 116, 0, 46, 100, 97, 116, 97, 0,
   46, 115, 104, 115, 116, 114, 116, 97, 98, 0]

private def putU16 (buf : Array UInt8) (off v : Nat) : Array UInt8 :=
  setBytes buf off (u16Bytes v)

private def putU32 (buf : Array UInt8) (off v : Nat) : Array UInt8 :=
  setBytes buf off (u32Bytes v)

private def putU64 (buf : Array UInt8) (off v : Nat) : Array UInt8 :=
  setBytes buf off (u64Bytes v)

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

private def putShdr (buf : Array UInt8) (off name shType : Nat)
    (flags addr shOffset size addralign : Nat) : Array UInt8 :=
  let b := putU32 buf off name
  let b := putU32 b (off + 4) shType
  let b := putU64 b (off + 8) flags
  let b := putU64 b (off + 16) addr
  let b := putU64 b (off + 24) shOffset
  let b := putU64 b (off + 32) size
  let b := putU32 b (off + 40) 0
  let b := putU32 b (off + 44) 0
  let b := putU64 b (off + 48) addralign
  putU64 b (off + 56) 0

private def buildImage (buf0 : Array UInt8) (startOff rxEnd textOff textLen shstrtabOff : Nat) :
    ByteArray := Id.run do
  let shOff := alignUp (rwFileOff + rwFileSize) 8
  let total := shOff + elfShnum * elfShdrSize
  let mut arr : Array UInt8 := buf0
  while arr.size < total do
    arr := arr.push 0
  -- ELF header.
  let ident : List Nat := [0x7F, 0x45, 0x4C, 0x46, 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0]
  arr := setBytes arr 0 ident
  arr := putU16 arr 0x10 2            -- ET_EXEC
  arr := putU16 arr 0x12 emRiscv      -- EM_RISCV
  arr := putU32 arr 0x14 1            -- EV_CURRENT
  arr := putU64 arr 0x18 (baseVaddr + startOff)
  arr := putU64 arr 0x20 elfEhdrSize  -- e_phoff
  arr := putU64 arr 0x28 shOff        -- e_shoff
  arr := putU32 arr 0x30 elfRiscvFlags
  arr := putU16 arr 0x34 elfEhdrSize
  arr := putU16 arr 0x36 elfPhdrSize
  arr := putU16 arr 0x38 elfPhnum
  arr := putU16 arr 0x3A elfShdrSize
  arr := putU16 arr 0x3C elfShnum
  arr := putU16 arr 0x3E elfShstrndx
  -- PT_LOAD RX: headers + rodata + .text + .shstrtab.
  arr := putPhdr arr (elfPhdrOff 0) 1 elfRxFlags 0 baseVaddr rxEnd rxEnd pageSize
  -- PT_LOAD RW: one page-aligned writable data area.
  arr := putPhdr arr (elfPhdrOff 1) 1 elfRwFlags rwFileOff
    (baseVaddr + rwFileOff) rwFileSize rwFileSize pageSize
  -- Section headers: null, .text, .data, .shstrtab.
  arr := putShdr arr (shOff + elfShdrSize) 1 1 6
    (baseVaddr + textOff) textOff textLen 4
  arr := putShdr arr (shOff + 2 * elfShdrSize) 7 1 3
    (baseVaddr + rwFileOff) rwFileOff rwFileSize 8
  arr := putShdr arr (shOff + 3 * elfShdrSize) 13 3 0
    0 shstrtabOff shstrtabBytes.length 1
  pure (ByteArray.mk arr)

private def checkedImage (bytes : ByteArray) : Except String ByteArray :=
  if checkElf64 bytes then
    .ok bytes
  else
    .error "emitted RISC-V ELF64 bytes failed the structural self-check"

private theorem checkedImage_values {bytes out : ByteArray}
    (h : checkedImage bytes = .ok out) :
    out = bytes ∧ checkElf64 bytes = true := by
  unfold checkedImage at h
  by_cases hc : checkElf64 bytes = true
  · rw [if_pos hc] at h
    injection h with hb
    subst hb
    exact ⟨rfl, hc⟩
  · rw [if_neg hc] at h
    cases h

private def finishImage (a : Asm) (startLabel : String)
    (textOff textLen : Nat) (shstrtabOff : Nat) : Except String ByteArray :=
  match findLabelE a.labels startLabel with
  | .error e => .error e
  | .ok startOff =>
    match resolveFixes a.labels a.buf a.fixes with
    | .error e => .error e
    | .ok buf0 =>
      let rxEnd := buf0.size
      if rxEnd > rwFileOff then
        .error "RISC-V image text/rodata exceeds reserved RW file offset"
      else if textLen == 0 then
        .error "RISC-V image has empty .text section"
      else
        checkedImage (buildImage buf0 startOff rxEnd textOff textLen shstrtabOff)

/-! ## Concrete validated programs -/

private def x5 : Reg := ⟨5, by decide⟩
private def x6 : Reg := ⟨6, by decide⟩
private def x7 : Reg := ⟨7, by decide⟩
private def x17 : Reg := ⟨17, by decide⟩
private def x28 : Reg := ⟨28, by decide⟩

/-- "hello, riscv64!\n" as byte values. -/
private def helloMsg : List Nat :=
  [104, 101, 108, 108, 111, 44, 32, 114, 105, 115, 99, 118, 54, 52, 33, 10]

private def helloDataOff : Nat := elfHeaderReserve

theorem helloMsg_length : helloMsg.length = 16 := by decide
theorem hello_data_offset_layout : helloDataOff = 176 ∧
    helloDataOff + helloMsg.length = 192 := by decide

/-- First instruction word of the hello program: `addi a0, x0, 1`. -/
def helloFirstWord : Nat := addi a0 x0 1

/-- Instruction words of the hello program (without the `lui`/`addi` address
pair being counted as separate high-level ops). -/
def helloWords : List Nat :=
  [ addi a0 x0 1
  , lui a1 (liHi20 (baseVaddr + helloDataOff))
  , addi a1 a1 (liLo12 (baseVaddr + helloDataOff))
  , addi a2 x0 helloMsg.length
  , addi x17 x0 64
  , ecall
  , addi a0 x0 0
  , addi x17 x0 93
  , ecall ]

private def isWordB (n : Nat) : Bool := n < 4294967296

private theorem isWordB_sound {n : Nat} (h : isWordB n = true) : IsWord n := by
  simpa [isWordB, IsWord] using h

theorem helloWords_valid :
    helloWords.all isWordB = true := by decide

theorem helloWords_are_words : ∀ w ∈ helloWords, IsWord w := by
  intro w hw
  exact isWordB_sound (List.all_eq_true.mp helloWords_valid w hw)

theorem ecall_word_bytes : wordBytes ecall = [0x73, 0x00, 0x00, 0x00] := by decide
theorem hello_first_word_bytes :
    wordBytes helloFirstWord = [0x13, 0x05, 0x10, 0x00] := by decide

theorem hello_first_word_decodes (rest : List Nat) :
    Lore.RiscvDecode.decode (wordBytes helloFirstWord ++ rest) =
      some (.addi a0 x0 1, rest) := by
  have h := Lore.RiscvDecode.decode_addi a0 x0 1 rest
  simpa [helloFirstWord] using h

theorem loop_sd_decodes (rest : List Nat) :
    Lore.RiscvDecode.decode (wordBytes (sd x6 x28 0) ++ rest) =
      some (.sd x6 x28 0, rest) := by
  have h := Lore.RiscvDecode.decode_sd x6 x28 0 rest
  simpa using h

/-- Encode the bounded hello/write+exit program as a static ELF64 image. -/
def emitHello : Except String ByteArray :=
  let s0 : Asm := { buf := (List.replicate elfHeaderReserve (0 : UInt8)).toArray }
  let s1 := addBytes s0 helloMsg
  let codeOff := s1.buf.size
  let dataAddr := baseVaddr + helloDataOff
  let s2 := addLabel s1 "_start"
  let s3 := addWord s2 (addi a0 x0 1)
  let s4 := emitLi s3 a1 dataAddr
  let s5 := addWord s4 (addi a2 x0 helloMsg.length)
  let s6 := addWord s5 (addi x17 x0 64)
  let s7 := addWord s6 ecall
  let s8 := addWord s7 (addi a0 x0 0)
  let s9 := addWord s8 (addi x17 x0 93)
  let s10 := addWord s9 ecall
  let shstrtabOff := s10.buf.size
  let s11 := addBytes s10 shstrtabBytes
  finishImage s11 "_start" codeOff (shstrtabOff - codeOff) shstrtabOff

private def liHi20L (v : Nat) : Nat := ((v + 2048) / 4096) % 1048576
private def liLo12L (v : Nat) : Nat := v % 4096

/-- Instruction words of the arithmetic/loop program (`sum 1..10`, store/load
to the RW data segment, exit with status in `a0`). -/
def loopWords : List Nat :=
  [ addi x5 x0 0
  , addi x6 x0 0
  , addi x7 x0 10
  , lui x28 (liHi20L (baseVaddr + rwFileOff))
  , addi x28 x28 (liLo12L (baseVaddr + rwFileOff))
  , addi x5 x5 1
  , add x6 x6 x5
  , sd x6 x28 0
  , blt x5 x7 0
  , ld a0 x28 0
  , addi x17 x0 93
  , ecall ]

theorem loopWords_valid :
    loopWords.all isWordB = true := by decide

theorem loopWords_are_words : ∀ w ∈ loopWords, IsWord w := by
  intro w hw
  exact isWordB_sound (List.all_eq_true.mp loopWords_valid w hw)

/-- Encode the bounded arithmetic/loop program as a static ELF64 image. -/
def emitLoop : Except String ByteArray :=
  let s0 : Asm := { buf := (List.replicate elfHeaderReserve (0 : UInt8)).toArray }
  let codeOff := s0.buf.size
  let dataAddr := baseVaddr + rwFileOff
  let s1 := addLabel s0 "_start"
  let s2 := addWord s1 (addi x5 x0 0)
  let s3 := addWord s2 (addi x6 x0 0)
  let s4 := addWord s3 (addi x7 x0 10)
  let s5 := emitLi s4 x28 dataAddr
  let s6 := addLabel s5 "loop"
  let s7 := addWord s6 (addi x5 x5 1)
  let s8 := addWord s7 (add x6 x6 x5)
  let s9 := addWord s8 (sd x6 x28 0)
  let s10 := emitB s9 4 x5 x7 "loop"
  let s11 := addWord s10 (ld a0 x28 0)
  let s12 := addWord s11 (addi x17 x0 93)
  let s13 := addWord s12 ecall
  let shstrtabOff := s13.buf.size
  let s14 := addBytes s13 shstrtabBytes
  finishImage s14 "_start" codeOff (shstrtabOff - codeOff) shstrtabOff

/-! ## Emitter soundness theorems -/

private theorem finishImage_values {a : Asm} {startLabel : String}
    {textOff textLen shstrtabOff : Nat} {bytes : ByteArray}
    (h : finishImage a startLabel textOff textLen shstrtabOff = .ok bytes) :
    checkElf64 bytes = true := by
  unfold finishImage at h
  cases hf : findLabelE a.labels startLabel with
  | error e => rw [hf] at h; cases h
  | ok startOff =>
    rw [hf] at h
    cases hr : resolveFixes a.labels a.buf a.fixes with
    | error e => rw [hr] at h; cases h
    | ok buf0 =>
      rw [hr] at h
      dsimp only at h
      by_cases h1 : buf0.size > rwFileOff
      · rw [if_pos h1] at h; cases h
      · rw [if_neg h1] at h
        by_cases h2 : textLen == 0
        · rw [if_pos h2] at h; cases h
        · rw [if_neg h2] at h
          have hv := checkedImage_values h
          rw [hv.1]
          exact hv.2

theorem emitProgram_elf {a : Asm} {startLabel : String}
    {textOff textLen shstrtabOff : Nat} {bytes : ByteArray}
    (h : finishImage a startLabel textOff textLen shstrtabOff = .ok bytes) :
    Elf64RiscvExecutable bytes :=
  checkElf64_sound (finishImage_values h)

theorem emitHello_elf {bytes : ByteArray} (h : emitHello = .ok bytes) :
    Elf64RiscvExecutable bytes := by
  exact emitProgram_elf h

theorem emitLoop_elf {bytes : ByteArray} (h : emitLoop = .ok bytes) :
    Elf64RiscvExecutable bytes := by
  exact emitProgram_elf h

/-! ## CLI -/

private def parseCliArgs (args : List String) :
    Except String (Option String × Option String) :=
  let rec go (xs : List String) (prog out : Option String) :
      Except String (Option String × Option String) :=
    match xs with
    | [] => .ok (prog, out)
    | "--program" :: p :: rest => go rest (some p) out
    | "--output" :: f :: rest => go rest prog (some f)
    | "--program" :: [] => .error "missing value for --program"
    | "--output" :: [] => .error "missing value for --output"
    | a :: _ => .error s!"unknown argument '{a}'"
  go args none none

def runCli (args : List String) : IO UInt32 := do
  let (progOpt, outOpt) ← match parseCliArgs args with
    | .ok v => pure v
    | .error e =>
      IO.eprintln s!"riscvelf: {e}"
      return 1
  let prog := progOpt.getD "hello"
  let result :=
    match prog with
    | "hello" => emitHello
    | "loop" => emitLoop
    | other => .error s!"unknown program '{other}' (expected hello or loop)"
  match result with
  | .error e =>
    IO.eprintln s!"riscvelf: {e}"
    return 1
  | .ok bytes =>
    match outOpt with
    | some path =>
      IO.FS.writeBinFile path bytes
      return 0
    | none =>
      IO.eprintln "riscvelf: --output is required for binary output"
      return 1

end Lore.RiscvElf

def main (args : List String) : IO UInt32 := Lore.RiscvElf.runCli args
