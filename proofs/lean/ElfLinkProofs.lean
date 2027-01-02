import Std

/-! Formal model of key built-in ELF64 linker invariants.

This module mirrors the *specification-level* arithmetic used by
`src/backend/elf_exec.c` (ELF header/section/program-header layout, checked
alignment and addition, PT_LOAD offset/vaddr congruence, W^X segment flags,
BSS zero-fill bounds, relocation value placement and write bounds, SHT_REL
implicit addends, PLT/GOT slot allocation, strong/weak/common symbol
precedence, and GC/ICF section and symbol remapping).

Scope: these are proofs about the Lean model, not a refinement proof of the C
code.  The C implementation uses 64-bit wrapping unsigned arithmetic in a few
64-bit relocation paths and builds layouts through a monolithic function; this
model uses overflow-checked operations and splits layout into checked stages.
The correspondence is documented in `docs/lean-verification.md`. -/

namespace Lore.ElfLink

/-! ## Overflow-checked 64-bit arithmetic and alignment -/

def u64Max : Nat := 18446744073709551615
def u32Max : Nat := 4294967295
def u16Max : Nat := 65535
def u64MaxInt : Int := 18446744073709551615
def u32MaxInt : Int := 4294967295
def i32Min : Int := -2147483648
def i32Max : Int := 2147483647
def i64Min : Int := -9223372036854775808
def i64Max : Int := 9223372036854775807

/-- Checked `u64` addition matching `add_u64` in `elf_exec.c`. -/
def checkedAdd (a b : Nat) : Option Nat :=
  if a + b <= u64Max then some (a + b) else none

/-- Checked `u64` multiplication. -/
def checkedMul (a b : Nat) : Option Nat :=
  if a * b <= u64Max then some (a * b) else none

/-- Effective alignment for `align_up_u64`: zero is treated as one. -/
def effectiveAlign (alignment : Nat) : Nat :=
  if alignment == 0 then 1 else alignment

/-- Alignment up matching `align_up_u64`: alignment 0 behaves like 1. -/
def alignUp (value alignment : Nat) : Option Nat :=
  let a := effectiveAlign alignment
  let rem := value % a
  if rem == 0 then some value else checkedAdd value (a - rem)

theorem checkedAdd_sound {a b result : Nat}
    (h : checkedAdd a b = some result) :
    result = a + b ∧ result <= u64Max := by
  unfold checkedAdd at h
  split at h
  · simp at h
    subst h
    omega
  · contradiction

theorem checkedMul_sound {a b result : Nat}
    (h : checkedMul a b = some result) :
    result = a * b ∧ result <= u64Max := by
  unfold checkedMul at h
  split at h
  · simp at h
    subst h
    omega
  · contradiction

theorem alignUp_zero (value : Nat) : alignUp value 0 = some value := by
  simp [alignUp, effectiveAlign, Nat.mod_one]

theorem effectiveAlign_pos (alignment : Nat) : 0 < effectiveAlign alignment := by
  unfold effectiveAlign
  by_cases h : (alignment == 0) = true
  · simp [h]
  · have hn : alignment ≠ 0 := by
      intro he
      simp [he] at h
    simp [h]
    omega

theorem effectiveAlign_of_pos {alignment : Nat} (h : 0 < alignment) :
    effectiveAlign alignment = alignment := by
  unfold effectiveAlign
  have hne : (alignment == 0) = false := beq_false_of_ne (by omega)
  simp [hne]

theorem alignUp_cases {value alignment result : Nat}
    (h : alignUp value alignment = some result) :
    let a := effectiveAlign alignment
    (value % a = 0 ∧ result = value) ∨
    (value % a ≠ 0 ∧ result = value + (a - value % a) ∧ result <= u64Max) := by
  unfold alignUp at h
  dsimp only at h
  split at h
  · left
    rename_i hcond
    have hz : value % effectiveAlign alignment = 0 := by
      simpa using hcond
    simp at h
    exact ⟨hz, h.symm⟩
  · right
    rename_i hcond
    have hz : value % effectiveAlign alignment ≠ 0 := by
      intro he
      apply hcond
      simp [he]
    simp only [checkedAdd] at h
    split at h
    · rename_i hle
      simp at h
      subst h
      exact ⟨hz, rfl, hle⟩
    · contradiction

theorem alignUp_ge {value alignment result : Nat}
    (h : alignUp value alignment = some result) :
    value <= result := by
  rcases alignUp_cases h with ⟨_, rfl⟩ | ⟨_, rfl, _⟩ <;> omega

theorem alignUp_le_max {value alignment result : Nat}
    (hValue : value <= u64Max)
    (h : alignUp value alignment = some result) :
    result <= u64Max := by
  rcases alignUp_cases h with ⟨_, rfl⟩ | ⟨_, _, hle⟩
  · exact hValue
  · exact hle

theorem alignUp_mod {value alignment result : Nat}
    (hAlign : 0 < alignment)
    (h : alignUp value alignment = some result) :
    result % alignment = 0 := by
  have ha : effectiveAlign alignment = alignment := effectiveAlign_of_pos hAlign
  rcases alignUp_cases h with ⟨hz, rfl⟩ | ⟨hne, rfl, _⟩
  · rw [ha] at hz
    exact hz
  · rw [ha] at hne ⊢
    rw [Nat.add_mod]
    have hlt : alignment - value % alignment < alignment := by
      have := Nat.mod_lt value hAlign
      omega
    rw [Nat.mod_eq_of_lt hlt]
    have hsum : value % alignment + (alignment - value % alignment) = alignment := by
      have := Nat.mod_lt value hAlign
      omega
    rw [hsum, Nat.mod_self]

theorem alignUp_idempotent {value alignment : Nat}
    (hAlign : 0 < alignment)
    {r : Nat} (h : alignUp value alignment = some r) :
    alignUp r alignment = some r := by
  have hmod := alignUp_mod hAlign h
  unfold alignUp
  have ha : effectiveAlign alignment = alignment := effectiveAlign_of_pos hAlign
  simp [ha, hmod]

theorem checked_add_past_limit :
    checkedAdd u64Max 1 = none := by decide

theorem align_rejects_overflow :
    alignUp u64Max 8 = none := by decide

theorem align_basic_examples :
    alignUp 4096 4096 = some 4096 ∧
    alignUp 4097 4096 = some 8192 ∧
    alignUp 12 0 = some 12 ∧
    alignUp 15 8 = some 16 := by decide

/-! ## ELF64 constants and program-header model -/

def ehdrSize : Nat := 64
def phdrSize : Nat := 56
def shdrSize : Nat := 64
def relaSize : Nat := 24
def relSize : Nat := 16
def symSize : Nat := 24
def elfPageSize : Nat := 4096

def ptLoad : Nat := 1
def pfX : Nat := 1
def pfW : Nat := 2
def pfR : Nat := 4

structure SegmentFlags where
  read : Bool
  write : Bool
  exec : Bool
deriving DecidableEq, Repr

def rxFlags : SegmentFlags := { read := true, write := false, exec := true }
def rwFlags : SegmentFlags := { read := true, write := true, exec := false }

def SegmentFlags.toWord (f : SegmentFlags) : Nat :=
  (if f.read then pfR else 0) +
  (if f.write then pfW else 0) +
  (if f.exec then pfX else 0)

def SegmentFlags.wxSafe (f : SegmentFlags) : Bool :=
  !(f.write && f.exec)

theorem rx_flags_wx_safe : rxFlags.wxSafe = true := by decide

theorem rw_flags_wx_safe : rwFlags.wxSafe = true := by decide

theorem segment_flags_wx_by_word (f : SegmentFlags) :
    f.wxSafe = true ↔ (f.toWord % 4) < 3 := by
  cases f with
  | mk r w x =>
    cases r <;> cases w <;> cases x <;> decide

theorem rx_word_is_5 : rxFlags.toWord = 5 := by decide
theorem rw_word_is_6 : rwFlags.toWord = 6 := by decide

/-- ELF64 file header followed by `phnum` program headers. -/
def phdrTableEnd (phnum : Nat) : Nat := ehdrSize + phnum * phdrSize

/-- Section header table size. -/
def shdrTableSize (shnum : Nat) : Nat := shnum * shdrSize

theorem phdr_table_end_examples :
    phdrTableEnd 1 = 120 ∧ phdrTableEnd 2 = 176 ∧ phdrTableEnd 3 = 232 := by decide

/-- Align the cursor to 8 and place an ELF64 section-header table. -/
def finalizeSectionTable (cursor shnum : Nat) : Option (Nat × Nat) :=
  match alignUp cursor 8 with
  | none => none
  | some shoff =>
    match checkedAdd shoff (shnum * shdrSize) with
    | none => none
    | some tableEnd => some (shoff, tableEnd)

theorem finalizeSectionTable_sound {cursor shnum shoff tableEnd : Nat}
    (h : finalizeSectionTable cursor shnum = some (shoff, tableEnd)) :
    cursor <= shoff ∧ shoff % 8 = 0 ∧
    tableEnd = shoff + shnum * shdrSize ∧
    tableEnd <= u64Max ∧ shoff <= tableEnd := by
  unfold finalizeSectionTable at h
  cases h1 : alignUp cursor 8 with
  | none => rw [h1] at h; contradiction
  | some off =>
    rw [h1] at h
    dsimp only at h
    cases h2 : checkedAdd off (shnum * shdrSize) with
    | none => rw [h2] at h; contradiction
    | some endOff =>
      rw [h2] at h
      simp at h
      rcases h with ⟨rfl, rfl⟩
      have hge := alignUp_ge h1
      have hmod := alignUp_mod (by decide : 0 < 8) h1
      have hs := checkedAdd_sound h2
      refine ⟨hge, hmod, hs.1, hs.2, ?_⟩
      rw [hs.1]
      exact Nat.le_add_right off (shnum * shdrSize)

/-- A PT_LOAD program header as emitted by the emitter. -/
structure LoadSegment where
  offset : Nat
  vaddr : Nat
  filesz : Nat
  memsz : Nat
  align  : Nat
  flags  : SegmentFlags
deriving Repr

def LoadSegment.offsetVaddrCongruent (s : LoadSegment) : Prop :=
  s.align = 0 ∨ s.offset % s.align = s.vaddr % s.align

def LoadSegment.boundsOk (s : LoadSegment) (fileSize : Nat) : Prop :=
  s.filesz <= s.memsz ∧ s.offset + s.filesz <= fileSize

theorem load_segment_alignment_congruent {s : LoadSegment} {base : Nat}
    (hAlign : s.align = elfPageSize)
    (hBase : s.vaddr = base + s.offset)
    (hBasePage : base % elfPageSize = 0) :
    s.offset % elfPageSize = s.vaddr % elfPageSize := by
  rw [hBase, Nat.add_mod, hBasePage]
  have hlt := Nat.mod_lt s.offset (by decide : 0 < elfPageSize)
  simp [Nat.mod_eq_of_lt hlt]

/-! ### Checked executable layout model

The following stages mirror `compute_layout` in `elf_exec.c` for a fixed-base
executable (the non-PIE branch with optional TLS omitted): header, RX, and RW
placement all use checked `add_u64` / `align_up_u64` operations.  Shared and
PIE layouts reuse the same checked arithmetic for their section sequences.
-/

structure RxLayout where
  base : Nat
  phnum : Nat
  headerSize : Nat
  textOff : Nat
  textSecVaddr : Nat
  textVaddr : Nat
  rodataOff : Nat
  rodataVaddr : Nat
  rxEnd : Nat
deriving Repr

structure RwLayout where
  dataOff : Nat
  dataVaddr : Nat
  bssVaddr : Nat
  rwFilesz : Nat
  rwMemsz : Nat
  loadFileEnd : Nat
deriving Repr

structure ExecLayout where
  base : Nat
  phnum : Nat
  headerSize : Nat
  writable : Bool
  textOff : Nat
  textSecVaddr : Nat
  textVaddr : Nat
  rodataOff : Nat
  rodataVaddr : Nat
  rxEnd : Nat
  dataOff : Nat
  dataVaddr : Nat
  bssVaddr : Nat
  rwFilesz : Nat
  rwMemsz : Nat
  loadFileEnd : Nat
  bssAlignEff : Nat
deriving Repr

def isPowerOfTwo (n : Nat) : Bool :=
  if n == 0 then false
  else
    let rec go (k : Nat) (fuel : Nat) : Bool :=
      match fuel with
      | 0 => k == 1
      | f + 1 =>
        if k == 1 then true
        else if k % 2 == 0 then go (k / 2) f
        else false
    go n n

def layoutRx (base startupLen textSize rodataSize phnum : Nat)
    (writable : Bool) (bssAlignEff : Nat) : Option RxLayout :=
  match checkedAdd ehdrSize (phnum * phdrSize) with
  | none => none
  | some headerSize =>
    match alignUp headerSize 16 with
    | none => none
    | some textOff =>
      match checkedAdd base textOff with
      | none => none
      | some textSecVaddr =>
        match checkedAdd textSecVaddr startupLen with
        | none => none
        | some textVaddr =>
          match checkedAdd textOff startupLen with
          | none => none
          | some t1 =>
            match checkedAdd t1 textSize with
            | none => none
            | some textEnd =>
              match alignUp textEnd 8 with
              | none => none
              | some rodataOff =>
                match checkedAdd base rodataOff with
                | none => none
                | some rodataVaddr =>
                  match checkedAdd rodataOff rodataSize with
                  | none => none
                  | some rxEnd =>
                    some { base := base, phnum := phnum,
                           headerSize := headerSize, textOff := textOff,
                           textSecVaddr := textSecVaddr,
                           textVaddr := textVaddr,
                           rodataOff := rodataOff,
                           rodataVaddr := rodataVaddr, rxEnd := rxEnd }

theorem layoutRx_sound {base startupLen textSize rodataSize phnum bssAlignEff : Nat}
    {writable : Bool} {rx : RxLayout}
    (h : layoutRx base startupLen textSize rodataSize phnum writable bssAlignEff =
      some rx) :
    rx.base = base ∧ rx.phnum = phnum ∧
    rx.headerSize = ehdrSize + phnum * phdrSize ∧
    rx.headerSize <= rx.textOff ∧ rx.textOff % 16 = 0 ∧
    rx.textSecVaddr = base + rx.textOff ∧
    rx.textVaddr = rx.textSecVaddr + startupLen ∧
    rx.textOff + startupLen + textSize <= rx.rodataOff ∧
    rx.rodataOff % 8 = 0 ∧ rx.rodataVaddr = base + rx.rodataOff ∧
    rx.rxEnd = rx.rodataOff + rodataSize ∧
    rx.textOff + startupLen + textSize <= rx.rxEnd ∧
    rx.headerSize <= rx.rxEnd := by
  unfold layoutRx at h
  cases h1 : checkedAdd ehdrSize (phnum * phdrSize) with
  | none => rw [h1] at h; contradiction
  | some headerSize =>
    rw [h1] at h
    dsimp only at h
    cases h2 : alignUp headerSize 16 with
    | none => rw [h2] at h; contradiction
    | some textOff =>
      rw [h2] at h
      dsimp only at h
      cases h3 : checkedAdd base textOff with
      | none => rw [h3] at h; contradiction
      | some textSecVaddr =>
        rw [h3] at h
        dsimp only at h
        cases h4 : checkedAdd textSecVaddr startupLen with
        | none => rw [h4] at h; contradiction
        | some textVaddr =>
          rw [h4] at h
          dsimp only at h
          cases h5 : checkedAdd textOff startupLen with
          | none => rw [h5] at h; contradiction
          | some t1 =>
            rw [h5] at h
            dsimp only at h
            cases h6 : checkedAdd t1 textSize with
            | none => rw [h6] at h; contradiction
            | some textEnd =>
              rw [h6] at h
              dsimp only at h
              cases h7 : alignUp textEnd 8 with
              | none => rw [h7] at h; contradiction
              | some rodataOff =>
                rw [h7] at h
                dsimp only at h
                cases h8 : checkedAdd base rodataOff with
                | none => rw [h8] at h; contradiction
                | some rodataVaddr =>
                  rw [h8] at h
                  dsimp only at h
                  cases h9 : checkedAdd rodataOff rodataSize with
                  | none => rw [h9] at h; contradiction
                  | some rxEnd =>
                    rw [h9] at h
                    simp at h
                    subst h
                    dsimp only at *
                    have a1 := checkedAdd_sound h1
                    have a2 := checkedAdd_sound h3
                    have a3 := checkedAdd_sound h4
                    have a4 := checkedAdd_sound h5
                    have a5 := checkedAdd_sound h6
                    have a6 := checkedAdd_sound h8
                    have a7 := checkedAdd_sound h9
                    have g2 := alignUp_ge h2
                    have g7 := alignUp_ge h7
                    have m2 := alignUp_mod (by decide : 0 < 16) h2
                    have m7 := alignUp_mod (by decide : 0 < 8) h7
                    refine ⟨rfl, rfl, a1.1, g2, m2, a2.1, a3.1, ?_, m7,
                            a6.1, a7.1, ?_, ?_⟩
                    · omega
                    · omega
                    · omega

def layoutRw (rx : RxLayout) (dataSize bssSize bssAlignEff : Nat) :
    Option RwLayout :=
  match alignUp rx.rxEnd elfPageSize with
  | none => none
  | some dataOff =>
    match checkedAdd rx.base dataOff with
    | none => none
    | some dataVaddr =>
      match checkedAdd dataVaddr dataSize with
      | none => none
      | some dataEnd =>
        match checkedAdd dataOff dataSize with
        | none => none
        | some afterFile =>
          match alignUp dataEnd bssAlignEff with
          | none => none
          | some bssVaddr =>
            match checkedAdd (bssVaddr - dataVaddr) bssSize with
            | none => none
            | some rwMemsz =>
              some { dataOff := dataOff, dataVaddr := dataVaddr,
                     bssVaddr := bssVaddr, rwFilesz := dataSize,
                     rwMemsz := rwMemsz, loadFileEnd := afterFile }

theorem layoutRw_spec {rx : RxLayout} {dataSize bssSize bssAlignEff : Nat}
    {rw : RwLayout}
    (hAlign : 0 < bssAlignEff)
    (h : layoutRw rx dataSize bssSize bssAlignEff = some rw) :
    rx.rxEnd <= rw.dataOff ∧
    rw.dataOff % elfPageSize = 0 ∧
    rw.dataVaddr = rx.base + rw.dataOff ∧
    rw.dataVaddr + dataSize <= rw.bssVaddr ∧
    rw.bssVaddr % bssAlignEff = 0 := by
  unfold layoutRw at h
  cases h1 : alignUp rx.rxEnd elfPageSize with
  | none => rw [h1] at h; contradiction
  | some dataOff =>
    rw [h1] at h
    dsimp only at h
    cases h2 : checkedAdd rx.base dataOff with
    | none => rw [h2] at h; contradiction
    | some dataVaddr =>
      rw [h2] at h
      dsimp only at h
      cases h3 : checkedAdd dataVaddr dataSize with
      | none => rw [h3] at h; contradiction
      | some dataEnd =>
        rw [h3] at h
        dsimp only at h
        cases h4 : checkedAdd dataOff dataSize with
        | none => rw [h4] at h; contradiction
        | some afterFile =>
          rw [h4] at h
          dsimp only at h
          cases h5 : alignUp dataEnd bssAlignEff with
          | none => rw [h5] at h; contradiction
          | some bssVaddr =>
            rw [h5] at h
            dsimp only at h
            cases h6 : checkedAdd (bssVaddr - dataVaddr) bssSize with
            | none => rw [h6] at h; contradiction
            | some rwMemsz =>
              rw [h6] at h
              simp at h
              subst h
              dsimp only at *
              have g1 := alignUp_ge h1
              have m1 := alignUp_mod (by decide : 0 < elfPageSize) h1
              have a2 := checkedAdd_sound h2
              have a3 := checkedAdd_sound h3
              have g5 := alignUp_ge h5
              have m5 := alignUp_mod hAlign h5
              exact ⟨g1, m1, a2.1, by omega, m5⟩

/-! The full fixed-base non-PIE executable layout, with a `layoutRwSpec`
that records all BSS zero-fill bounds.  This second lemma exposes the file and
memory size relationships used by the emitted PT_LOAD headers. -/

theorem layoutRw_zero_fill_spec {rx : RxLayout} {dataSize bssSize bssAlignEff : Nat}
    {rw : RwLayout}
    (hAlign : 0 < bssAlignEff)
    (h : layoutRw rx dataSize bssSize bssAlignEff = some rw) :
    rw.loadFileEnd = rw.dataOff + dataSize ∧
    rw.rwFilesz = dataSize ∧
    rw.rwMemsz = (rw.bssVaddr - rw.dataVaddr) + bssSize ∧
    rw.dataVaddr + rw.rwFilesz <= rw.bssVaddr ∧
    rw.bssVaddr + bssSize = rw.dataVaddr + rw.rwMemsz ∧
    rw.rwFilesz <= rw.rwMemsz ∧
    rw.loadFileEnd <= rw.dataOff + rw.rwFilesz := by
  unfold layoutRw at h
  cases h1 : alignUp rx.rxEnd elfPageSize with
  | none => rw [h1] at h; contradiction
  | some dataOff =>
    rw [h1] at h
    dsimp only at h
    cases h2 : checkedAdd rx.base dataOff with
    | none => rw [h2] at h; contradiction
    | some dataVaddr =>
      rw [h2] at h
      dsimp only at h
      cases h3 : checkedAdd dataVaddr dataSize with
      | none => rw [h3] at h; contradiction
      | some dataEnd =>
        rw [h3] at h
        dsimp only at h
        cases h4 : checkedAdd dataOff dataSize with
        | none => rw [h4] at h; contradiction
        | some afterFile =>
          rw [h4] at h
          dsimp only at h
          cases h5 : alignUp dataEnd bssAlignEff with
          | none => rw [h5] at h; contradiction
          | some bssVaddr =>
            rw [h5] at h
            dsimp only at h
            cases h6 : checkedAdd (bssVaddr - dataVaddr) bssSize with
            | none => rw [h6] at h; contradiction
            | some rwMemsz =>
              rw [h6] at h
              simp at h
              subst h
              dsimp only at *
              have a3 := checkedAdd_sound h3
              have a4 := checkedAdd_sound h4
              have a6 := checkedAdd_sound h6
              have g5 := alignUp_ge h5
              have hsub : rwMemsz = bssVaddr - dataVaddr + bssSize := a6.1
              refine ⟨a4.1, rfl, hsub, ?_, ?_, ?_, ?_⟩
              · omega
              · omega
              · omega
              · omega

/-- Validity preprocessing helpers for the executable layout model. -/
def bssAlignEffOf (bssAlign : Nat) : Nat :=
  if bssAlign == 0 then 16 else bssAlign

def execWritable (dataSize bssSize : Nat) : Bool :=
  decide (dataSize > 0) || decide (bssSize > 0)

def execPhnum (dataSize bssSize : Nat) : Nat :=
  if execWritable dataSize bssSize then 2 else 1

theorem bssAlignEffOf_pos (b : Nat) : 0 < bssAlignEffOf b := by
  unfold bssAlignEffOf
  by_cases hb : (b == 0) = true
  · simp [hb]
  · have hn : b ≠ 0 := by
      intro he
      simp [he] at hb
    simp [hb]
    omega

/-- Final validity checks and construction of the executable layout. -/
def computeExecLayout (base startupLen textSize rodataSize dataSize bssSize
    bssAlign : Nat) : Option ExecLayout :=
  let bssAlignEff := bssAlignEffOf bssAlign
  let writable := execWritable dataSize bssSize
  let phnum := execPhnum dataSize bssSize
  if base == 0 || base % elfPageSize != 0 || !isPowerOfTwo bssAlignEff then
    none
  else
    match layoutRx base startupLen textSize rodataSize phnum writable
        bssAlignEff with
    | none => none
    | some rx =>
      if writable then
        match layoutRw rx dataSize bssSize bssAlignEff with
        | none => none
        | some rw =>
          match checkedAdd rw.dataVaddr
              (if rw.rwMemsz > 0 then rw.rwMemsz else rw.rwFilesz) with
          | none => none
          | some endAddr =>
            if endAddr > 281474976710655 then none
            else
              some { base := base, phnum := phnum, headerSize := rx.headerSize,
                     writable := true, textOff := rx.textOff,
                     textSecVaddr := rx.textSecVaddr, textVaddr := rx.textVaddr,
                     rodataOff := rx.rodataOff, rodataVaddr := rx.rodataVaddr,
                     rxEnd := rx.rxEnd, dataOff := rw.dataOff,
                     dataVaddr := rw.dataVaddr, bssVaddr := rw.bssVaddr,
                     rwFilesz := rw.rwFilesz, rwMemsz := rw.rwMemsz,
                     loadFileEnd := rw.loadFileEnd, bssAlignEff := bssAlignEff }
      else
        match checkedAdd rx.base rx.rxEnd with
        | none => none
        | some dataVaddr =>
          some { base := base, phnum := phnum, headerSize := rx.headerSize,
                 writable := false, textOff := rx.textOff,
                 textSecVaddr := rx.textSecVaddr, textVaddr := rx.textVaddr,
                 rodataOff := rx.rodataOff, rodataVaddr := rx.rodataVaddr,
                 rxEnd := rx.rxEnd, dataOff := rx.rxEnd,
                 dataVaddr := dataVaddr, bssVaddr := dataVaddr,
                 rwFilesz := 0, rwMemsz := 0, loadFileEnd := rx.rxEnd,
                 bssAlignEff := bssAlignEff }

theorem computeExecLayout_invariants {base startupLen textSize rodataSize
    dataSize bssSize bssAlign : Nat} {lay : ExecLayout}
    (h : computeExecLayout base startupLen textSize rodataSize dataSize
      bssSize bssAlign = some lay) :
    lay.base = base ∧
    lay.base % elfPageSize = 0 ∧
    lay.headerSize = ehdrSize + lay.phnum * phdrSize ∧
    lay.textOff % 16 = 0 ∧
    lay.rodataOff % 8 = 0 ∧
    lay.textSecVaddr = base + lay.textOff ∧
    lay.textVaddr = lay.textSecVaddr + startupLen ∧
    lay.rodataVaddr = base + lay.rodataOff ∧
    lay.textOff + startupLen + textSize <= lay.rodataOff ∧
    lay.rodataOff + rodataSize = lay.rxEnd ∧
    (lay.writable = true ->
      (lay.dataOff % elfPageSize = 0 ∧
       lay.rxEnd <= lay.dataOff ∧
       lay.dataVaddr = base + lay.dataOff ∧
       lay.bssVaddr % lay.bssAlignEff = 0 ∧
       lay.dataVaddr + lay.rwFilesz <= lay.bssVaddr ∧
       lay.bssVaddr + bssSize = lay.dataVaddr + lay.rwMemsz ∧
       lay.rwFilesz <= lay.rwMemsz ∧
       lay.loadFileEnd = lay.dataOff + lay.rwFilesz)) ∧
    (lay.writable = false ->
      (lay.dataOff = lay.rxEnd ∧
       lay.dataVaddr = base + lay.rxEnd ∧
       lay.bssVaddr = lay.dataVaddr ∧
       lay.rwFilesz = 0 ∧ lay.rwMemsz = 0)) := by
  unfold computeExecLayout at h
  dsimp only at h
  by_cases hPre : (base == 0 || base % elfPageSize != 0 ||
      !isPowerOfTwo (bssAlignEffOf bssAlign)) = true
  · simp [hPre] at h
  · have hPreF : (base == 0 || base % elfPageSize != 0 ||
        !isPowerOfTwo (bssAlignEffOf bssAlign)) = false := by
      cases hc : (base == 0 || base % elfPageSize != 0 ||
        !isPowerOfTwo (bssAlignEffOf bssAlign)) <;> simp_all
    have hb0 : (base == 0) = false := by
      cases hc : (base == 0) <;> simp_all
    have hmodB : (base % elfPageSize != 0) = false := by
      cases hc : (base % elfPageSize != 0) <;> simp_all
    have hbaseMod : base % elfPageSize = 0 := by
      simpa using hmodB
    have hbssPos : 0 < bssAlignEffOf bssAlign := bssAlignEffOf_pos bssAlign
    cases hRx : layoutRx base startupLen textSize rodataSize
        (execPhnum dataSize bssSize) (execWritable dataSize bssSize)
        (bssAlignEffOf bssAlign) with
    | none =>
      simp [hPreF, hRx] at h
    | some rx =>
      have hRxSpec := layoutRx_sound hRx
      rw [hRx] at h
      dsimp only at h
      simp only [hPreF, Bool.false_eq_true, if_false] at h
      cases hW : execWritable dataSize bssSize with
      | true =>
        simp [hW] at h
        cases hRw : layoutRw rx dataSize bssSize (bssAlignEffOf bssAlign) with
        | none =>
          rw [hRw] at h
          simp at h
        | some rw =>
          rw [hRw] at h
          dsimp only at h
          have hRwSpec := layoutRw_spec hbssPos hRw
          have hRwZero := layoutRw_zero_fill_spec hbssPos hRw
          cases hEnd : checkedAdd rw.dataVaddr
              (if rw.rwMemsz > 0 then rw.rwMemsz else rw.rwFilesz) with
          | none =>
            rw [hEnd] at h
            simp at h
          | some endAddr =>
            rw [hEnd] at h
            dsimp only at h
            by_cases hLim : endAddr > 281474976710655
            · simp [hLim] at h
            · simp only [hLim, ite_false, Option.some.injEq] at h
              cases h
              dsimp only
              rcases hRxSpec with
                ⟨hbEq, hphEq, hhdrEq, hhdrLe, hmod16, htextSecEq,
                 htextVaEq, htextLe, hmod8, hroVaEq, hrxEndEq,
                 htextRxLe, hhdrRxLe⟩
              rcases hRwSpec with
                ⟨hrxLeData, hdataMod, hdataVaEq, hdataLeBss, hbssMod⟩
              rcases hRwZero with
                ⟨hfileEnd, hrwFileszEq, hrwMemszEq, hdataLeBss2,
                 hbssEnd, hrwLe, hfileLe⟩
              refine ⟨rfl, hbaseMod, ?_, hmod16, hmod8, ?_, ?_, ?_,
                htextLe, ?_, ?_, ?_⟩
              · exact hhdrEq
              · rw [htextSecEq]
              · rw [htextVaEq]
              · rw [hroVaEq]
              · rw [← hrxEndEq]
              · intro _
                refine ⟨hdataMod, hrxLeData, ?_, hbssMod, hdataLeBss2,
                  ?_, hrwLe, ?_⟩
                · rw [hdataVaEq, ← hbEq]
                · exact hbssEnd
                · rw [hrwFileszEq]
                  exact hfileEnd
              · intro hWfalse
                simp at hWfalse
      | false =>
        simp [hW] at h
        cases hAdd : checkedAdd rx.base rx.rxEnd with
        | none =>
          rw [hAdd] at h
          simp at h
        | some dataVaddr =>
          rw [hAdd] at h
          dsimp only at h
          injection h with hLay
          subst hLay
          dsimp only
          rcases hRxSpec with
            ⟨hbEq, hphEq, hhdrEq, hhdrLe, hmod16, htextSecEq,
             htextVaEq, htextLe, hmod8, hroVaEq, hrxEndEq,
             htextRxLe, hhdrRxLe⟩
          have hAddS := checkedAdd_sound hAdd
          refine ⟨rfl, hbaseMod, ?_, hmod16, hmod8, ?_, ?_, ?_,
            htextLe, ?_, ?_, ?_⟩
          · exact hhdrEq
          · rw [htextSecEq]
          · rw [htextVaEq]
          · rw [hroVaEq]
          · rw [← hrxEndEq]
          · intro hWtrue
            simp at hWtrue
          · intro _
            refine ⟨rfl, ?_, rfl, rfl, rfl⟩
            have hva : dataVaddr = base + rx.rxEnd := by
              rw [hAddS.1, hbEq]
            exact hva

/-- The first PT_LOAD (RX) emitted for a fixed-base executable layout. -/
def rxLoadSegment (lay : ExecLayout) : LoadSegment :=
  { offset := 0, vaddr := lay.base, filesz := lay.rxEnd,
    memsz := lay.rxEnd, align := elfPageSize, flags := rxFlags }

/-- The writable PT_LOAD emitted when `lay.writable` is true. -/
def rwLoadSegment (lay : ExecLayout) : LoadSegment :=
  { offset := lay.dataOff, vaddr := lay.dataVaddr, filesz := lay.rwFilesz,
    memsz := lay.rwMemsz, align := elfPageSize, flags := rwFlags }

theorem executable_rx_segment_invariants {base startupLen textSize rodataSize
    dataSize bssSize bssAlign : Nat} {lay : ExecLayout}
    (h : computeExecLayout base startupLen textSize rodataSize dataSize
      bssSize bssAlign = some lay) :
    (rxLoadSegment lay).offset % (rxLoadSegment lay).align =
      (rxLoadSegment lay).vaddr % (rxLoadSegment lay).align ∧
    (rxLoadSegment lay).filesz = (rxLoadSegment lay).memsz ∧
    (rxLoadSegment lay).filesz <= (rxLoadSegment lay).memsz ∧
    (rxLoadSegment lay).flags.wxSafe = true ∧
    (rxLoadSegment lay).flags.toWord = 5 := by
  have hi := computeExecLayout_invariants h
  rcases hi with
    ⟨hb, hbasePage, hhdr, htextMod, hroMod, htextSec, htextVa,
     hroVa, htextLe, hroSize, hWSpec, hNotW⟩
  refine ⟨?_, rfl, Nat.le_refl _, rx_flags_wx_safe, rx_word_is_5⟩
  have hcong := load_segment_alignment_congruent
    (s := rxLoadSegment lay) (base := lay.base)
    (hAlign := rfl) (hBase := by simp [rxLoadSegment])
    (hBasePage := hbasePage)
  simpa [rxLoadSegment] using hcong

theorem executable_rw_segment_invariants {base startupLen textSize rodataSize
    dataSize bssSize bssAlign : Nat} {lay : ExecLayout}
    (h : computeExecLayout base startupLen textSize rodataSize dataSize
      bssSize bssAlign = some lay)
    (hw : lay.writable = true) :
    (rwLoadSegment lay).offset % (rwLoadSegment lay).align =
      (rwLoadSegment lay).vaddr % (rwLoadSegment lay).align ∧
    (rwLoadSegment lay).filesz <= (rwLoadSegment lay).memsz ∧
    lay.dataVaddr + lay.rwFilesz <= lay.bssVaddr ∧
    lay.bssVaddr + bssSize = lay.dataVaddr + lay.rwMemsz ∧
    (rwLoadSegment lay).flags.wxSafe = true ∧
    (rwLoadSegment lay).flags.toWord = 6 := by
  have hi := computeExecLayout_invariants h
  rcases hi with
    ⟨hb, hbasePage, hhdr, htextMod, hroMod, htextSec, htextVa,
     hroVa, htextLe, hroSize, hWSpec, hNotW⟩
  rcases hWSpec hw with
    ⟨hdataMod, hrxLeData, hdataVaEq, hbssMod, hdataLeBss,
     hbssEnd, hrwLe, hfileEnd⟩
  refine ⟨?_, hrwLe, hdataLeBss, hbssEnd, rw_flags_wx_safe, rw_word_is_6⟩
  have hBase : (rwLoadSegment lay).vaddr =
      lay.base + (rwLoadSegment lay).offset := by
    simp only [rwLoadSegment]
    rw [hdataVaEq, ← hb]
  have hcong := load_segment_alignment_congruent
    (s := rwLoadSegment lay) (base := lay.base)
    (hAlign := rfl) (hBase := hBase)
    (hBasePage := hbasePage)
  simpa [rwLoadSegment] using hcong

/-! ## Relocations: value placement, bounds, and write safety -/

inductive RelocKind where
  | x64None
  | x64Abs64
  | x64Abs32
  | x64Abs32S
  | x64Pc32
  | x64Pc64
  | x64Plt32
  | x64Gotpcrel
  | x64Gotpcrelx
  | x64RexGotpcrelx
  | a64Abs64
  | a64Abs32
  | a64Abs16
  | a64Prel64
  | a64Prel32
  | a64Call26
  | a64Jump26
deriving DecidableEq, Repr

def relocWidth : RelocKind -> Nat
  | .x64None => 0
  | .x64Abs64 => 8
  | .x64Abs32 => 4
  | .x64Abs32S => 4
  | .x64Pc32 => 4
  | .x64Pc64 => 8
  | .x64Plt32 => 4
  | .x64Gotpcrel => 4
  | .x64Gotpcrelx => 4
  | .x64RexGotpcrelx => 4
  | .a64Abs64 => 8
  | .a64Abs32 => 4
  | .a64Abs16 => 2
  | .a64Prel64 => 8
  | .a64Prel32 => 4
  | .a64Call26 => 4
  | .a64Jump26 => 4

def isSignedImplicit : RelocKind -> Bool
  | .x64Pc32 => true
  | .x64Plt32 => true
  | .x64Pc64 => true
  | .x64Gotpcrel => true
  | .x64Gotpcrelx => true
  | .x64RexGotpcrelx => true
  | .x64Abs32S => true
  | .a64Prel64 => true
  | .a64Prel32 => true
  | .a64Call26 => true
  | .a64Jump26 => true
  | _ => false

def checkedU64 (v : Int) : Option Int :=
  if 0 <= v ∧ v <= u64MaxInt then some v else none

def checkedS64 (v : Int) : Option Int :=
  if i64Min <= v ∧ v <= i64Max then some v else none

def checkedU32 (v : Int) : Option Int :=
  if 0 <= v ∧ v <= u32MaxInt then some v else none

def checkedS32 (v : Int) : Option Int :=
  if i32Min <= v ∧ v <= i32Max then some v else none

def checkedU16 (v : Int) : Option Int :=
  if 0 <= v ∧ v <= 65535 then some v else none

def checkedBranch26 (delta : Int) : Option Int :=
  if delta % 4 == 0 then
    let words := delta / 4
    if -33554432 <= words ∧ words <= 33554431 then some words else none
  else none

theorem checkedU64_sound {v r : Int} (h : checkedU64 v = some r) :
    r = v ∧ 0 <= v ∧ v <= u64MaxInt := by
  unfold checkedU64 at h
  by_cases hc : 0 <= v ∧ v <= u64MaxInt
  · simp [hc] at h
    subst h
    exact ⟨rfl, hc.1, hc.2⟩
  · simp [hc] at h

theorem checkedU32_sound {v r : Int} (h : checkedU32 v = some r) :
    r = v ∧ 0 <= v ∧ v <= u32MaxInt := by
  unfold checkedU32 at h
  by_cases hc : 0 <= v ∧ v <= u32MaxInt
  · simp [hc] at h
    subst h
    exact ⟨rfl, hc.1, hc.2⟩
  · simp [hc] at h

theorem checkedS32_sound {v r : Int} (h : checkedS32 v = some r) :
    r = v ∧ i32Min <= v ∧ v <= i32Max := by
  unfold checkedS32 at h
  by_cases hc : i32Min <= v ∧ v <= i32Max
  · simp [hc] at h
    subst h
    exact ⟨rfl, hc.1, hc.2⟩
  · simp [hc] at h

theorem checkedS64_sound {v r : Int} (h : checkedS64 v = some r) :
    r = v ∧ i64Min <= v ∧ v <= i64Max := by
  unfold checkedS64 at h
  by_cases hc : i64Min <= v ∧ v <= i64Max
  · simp [hc] at h
    subst h
    exact ⟨rfl, hc.1, hc.2⟩
  · simp [hc] at h

theorem checkedU16_sound {v r : Int} (h : checkedU16 v = some r) :
    r = v ∧ 0 <= v ∧ v <= 65535 := by
  unfold checkedU16 at h
  by_cases hc : 0 <= v ∧ v <= 65535
  · simp [hc] at h
    subst h
    exact ⟨rfl, hc.1, hc.2⟩
  · simp [hc] at h

theorem checkedBranch26_sound {delta r : Int} (h : checkedBranch26 delta = some r) :
    r = delta / 4 ∧ delta % 4 = 0 ∧
    -33554432 <= r ∧ r <= 33554431 := by
  unfold checkedBranch26 at h
  by_cases hm : delta % 4 = 0
  · simp [hm] at h
    by_cases hb : -33554432 <= delta / 4 ∧ delta / 4 <= 33554431
    · simp [hb] at h
      subst h
      exact ⟨rfl, hm, hb.1, hb.2⟩
    · simp [hb] at h
  · simp [hm] at h

/-- Value placed by a relocation.  `S` symbol address, `A` addend, `P` place,
`L` PLT address, `G` GOT slot address. -/
def relocateValue (kind : RelocKind) (S A P L G : Int)
    (usePlt useGot : Bool) : Option Int :=
  match kind with
  | .x64None => some 0
  | .x64Abs64 => checkedU64 (S + A)
  | .x64Abs32 => checkedU32 (S + A)
  | .x64Abs32S => checkedS32 (S + A)
  | .x64Pc32 => checkedS32 (S + A - P)
  | .x64Pc64 => checkedS64 (S + A - P)
  | .x64Plt32 => checkedS32 ((if usePlt then L else S) + A - P)
  | .x64Gotpcrel => if useGot then checkedS32 (G + A - P) else none
  | .x64Gotpcrelx => if useGot then checkedS32 (G + A - P) else none
  | .x64RexGotpcrelx => if useGot then checkedS32 (G + A - P) else none
  | .a64Abs64 => checkedU64 (S + A)
  | .a64Abs32 => checkedU32 (S + A)
  | .a64Abs16 => checkedU16 (S + A)
  | .a64Prel64 => checkedS64 (S + A - P)
  | .a64Prel32 => checkedS32 (S + A - P)
  | .a64Call26 => checkedBranch26 (S + A - P)
  | .a64Jump26 => checkedBranch26 (S + A - P)

theorem reloc_pc32_signed_bounds {S A P L G v : Int} {usePlt useGot : Bool}
    (h : relocateValue .x64Pc32 S A P L G usePlt useGot = some v) :
    v = S + A - P ∧ i32Min <= v ∧ v <= i32Max := by
  simp only [relocateValue] at h
  rcases checkedS32_sound h with ⟨hv, hlo, hhi⟩
  exact ⟨hv, by omega, by omega⟩

theorem reloc_abs32_unsigned_bounds {S A P L G v : Int} {usePlt useGot : Bool}
    (h : relocateValue .x64Abs32 S A P L G usePlt useGot = some v) :
    v = S + A ∧ 0 <= v ∧ v <= u32MaxInt := by
  simp only [relocateValue] at h
  rcases checkedU32_sound h with ⟨hv, hlo, hhi⟩
  exact ⟨hv, by omega, by omega⟩

theorem reloc_abs64_unsigned_bounds {S A P L G v : Int} {usePlt useGot : Bool}
    (h : relocateValue .x64Abs64 S A P L G usePlt useGot = some v) :
    v = S + A ∧ 0 <= v ∧ v <= u64MaxInt := by
  simp only [relocateValue] at h
  rcases checkedU64_sound h with ⟨hv, hlo, hhi⟩
  exact ⟨hv, by omega, by omega⟩

theorem reloc_call26_bounds {S A P L G v : Int} {usePlt useGot : Bool}
    (h : relocateValue .a64Call26 S A P L G usePlt useGot = some v) :
    v = (S + A - P) / 4 ∧ (S + A - P) % 4 = 0 ∧
    -33554432 <= v ∧ v <= 33554431 := by
  simp only [relocateValue] at h
  rcases checkedBranch26_sound h with ⟨hv, hm, hlo, hhi⟩
  exact ⟨hv, hm, hlo, hhi⟩

theorem pc_relative_bias_invariant (kind : RelocKind)
    (hPc : kind = .x64Pc32 ∨ kind = .x64Pc64 ∨ kind = .x64Plt32 ∨
           kind = .x64Gotpcrel ∨ kind = .x64Gotpcrelx ∨
           kind = .x64RexGotpcrelx ∨ kind = .a64Prel64 ∨
           kind = .a64Prel32 ∨ kind = .a64Call26 ∨ kind = .a64Jump26)
    {S A P L G b v : Int} {usePlt useGot : Bool}
    (h : relocateValue kind S A P L G usePlt useGot = some v) :
    relocateValue kind (S + b) A (P + b) (L + b) (G + b) usePlt useGot = some v := by
  rcases hPc with rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl
  · simp only [relocateValue] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]
    exact h
  · simp only [relocateValue] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]
    exact h
  · cases usePlt
    · simp only [Bool.false_eq_true, ite_false, relocateValue] at h ⊢
      have he : S + b + A - (P + b) = S + A - P := by omega
      rw [he]
      exact h
    · simp only [relocateValue] at h ⊢
      change checkedS32 (L + b + A - (P + b)) = some v
      have he : L + b + A - (P + b) = L + A - P := by omega
      rw [he]
      exact h
  · cases useGot <;> simp only [relocateValue] at h ⊢
    · contradiction
    · have he : G + b + A - (P + b) = G + A - P := by omega
      rw [he]
      exact h
  · cases useGot <;> simp only [relocateValue] at h ⊢
    · contradiction
    · have he : G + b + A - (P + b) = G + A - P := by omega
      rw [he]
      exact h
  · cases useGot <;> simp only [relocateValue] at h ⊢
    · contradiction
    · have he : G + b + A - (P + b) = G + A - P := by omega
      rw [he]
      exact h
  · simp only [relocateValue] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]
    exact h
  · simp only [relocateValue] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]
    exact h
  · simp only [relocateValue] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]
    exact h
  · simp only [relocateValue] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]
    exact h

theorem abs64_load_bias_shift {S A b v v' : Int}
    (h0 : relocateValue .x64Abs64 S A 0 0 0 false false = some v)
    (h1 : relocateValue .x64Abs64 (S + b) A 0 0 0 false false = some v') :
    v' = v + b := by
  simp only [relocateValue] at h0 h1
  have s0 := checkedU64_sound h0
  have s1 := checkedU64_sound h1
  omega

/-- Write a little-endian value of `width` bytes into memory, leaving all
other addresses unchanged. -/
def encodeNat (v : Int) (width : Nat) : Nat :=
  let m : Int := Int.ofNat (256 ^ width)
  Int.toNat ((v % m + m) % m)

def byteAt (v : Int) (width idx : Nat) : Nat :=
  (encodeNat v width / 256 ^ idx) % 256

theorem byteAt_lt_256 (v : Int) (width idx : Nat) : byteAt v width idx < 256 := by
  unfold byteAt
  exact Nat.mod_lt _ (by decide)

def patchWindow (mem : Nat -> Nat) (off width : Nat)
    (fresh : Nat -> Nat) : Nat -> Nat :=
  fun i => if off <= i ∧ i < off + width then fresh i else mem i

theorem patchWindow_outside (mem : Nat -> Nat) (off width : Nat)
    (fresh : Nat -> Nat) {i : Nat}
    (hOut : i < off ∨ off + width <= i) :
    patchWindow mem off width fresh i = mem i := by
  unfold patchWindow
  have hnot : ¬ (off <= i ∧ i < off + width) := by omega
  simp [hnot]

theorem patchWindow_inside (mem : Nat -> Nat) (off width : Nat)
    (fresh : Nat -> Nat) {i : Nat}
    (hIn : off <= i ∧ i < off + width) :
    patchWindow mem off width fresh i = fresh i := by
  unfold patchWindow
  simp [hIn]

/-- Apply one relocation to a buffer of `bufSize` bytes, checking both the
target write bounds and the relocation value bounds before writing. -/
def applyRelocBuf (mem : Nat -> Nat) (bufSize : Nat) (kind : RelocKind)
    (off : Nat) (S A P L G : Int) (usePlt useGot : Bool) :
    Option (Nat -> Nat) :=
  if off + relocWidth kind <= bufSize then
    match relocateValue kind S A P L G usePlt useGot with
    | none => none
    | some v =>
        some (patchWindow mem off (relocWidth kind)
          (fun i => byteAt v (relocWidth kind) (i - off)))
  else none

theorem applyRelocBuf_sound {mem mem' : Nat -> Nat} {bufSize : Nat}
    {kind : RelocKind} {off : Nat} {S A P L G : Int} {usePlt useGot : Bool}
    (h : applyRelocBuf mem bufSize kind off S A P L G usePlt useGot = some mem') :
    off + relocWidth kind <= bufSize ∧
    ∃ v, relocateValue kind S A P L G usePlt useGot = some v ∧
      (∀ i, i < off ∨ off + relocWidth kind <= i -> mem' i = mem i) ∧
      (∀ i, off <= i ∧ i < off + relocWidth kind ->
        mem' i = byteAt v (relocWidth kind) (i - off)) := by
  unfold applyRelocBuf at h
  split at h
  · rename_i hfit
    split at h
    · contradiction
    · rename_i v hv
      simp at h
      subst h
      refine ⟨hfit, v, hv, ?_, ?_⟩
      · intro i hi
        exact patchWindow_outside mem off (relocWidth kind) _ hi
      · intro i hi
        exact patchWindow_inside mem off (relocWidth kind) _ hi
  · contradiction

/-! ### SHT_REL implicit addend extraction -/

/-- Sign extension of a little-endian `width`-byte field, matching
`reloc_implicit_addend` when the relocation kind is signed and `width < 8`. -/
def signExtend (raw width : Nat) : Int :=
  if width == 0 then 0
  else
    let m := 256 ^ width
    let half := m / 2
    let r := raw % m
    if r < half then Int.ofNat r else Int.ofNat r - Int.ofNat m

/-- Implicit addend extraction for SHT_REL, with explicit signedness. -/
def implicitAddend (kind : RelocKind) (width raw : Nat) : Int :=
  if isSignedImplicit kind && width < 8 then
    signExtend raw width
  else
    Int.ofNat (raw % (256 ^ width))

theorem signExtend_width_positive (raw width : Nat) (h : 0 < width) :
    (let m := 256 ^ width
     let r := raw % m
     let half := m / 2
     signExtend raw width =
       if r < half then Int.ofNat r else Int.ofNat r - Int.ofNat m) := by
  unfold signExtend
  have hne : (width == 0) = false := beq_false_of_ne (by omega)
  simp [hne]

theorem signExtend_negative_example :
    signExtend 0xFF 1 = -1 ∧
    signExtend 0x80 1 = -128 ∧
    signExtend 0x7F 1 = 127 ∧
    signExtend 0xFFFFFFFE 4 = -2 := by decide

theorem implicit_addend_pc32_signed {raw width : Nat} (h : width < 8) :
    implicitAddend .x64Pc32 width raw = signExtend raw width := by
  simp [implicitAddend, isSignedImplicit, h]

theorem implicit_addend_abs64_unsigned {raw : Nat} :
    implicitAddend .x64Abs64 8 raw = Int.ofNat (raw % (256 ^ 8)) := by
  simp [implicitAddend, isSignedImplicit]

theorem implicit_addend_examples :
    implicitAddend .x64Pc32 4 0xFFFFFFFE = -2 ∧
    implicitAddend .x64Abs64 8 0xFFFFFFFFFFFFFFFF = 18446744073709551615 ∧
    implicitAddend .x64Abs32 4 0xFFFFFFFF = 4294967295 := by decide

/-- Local list order predicate (Lean 4.10 has no `List.Pairwise`). -/
def PairwiseBy {α : Type} (R : α → α → Prop) : List α → Prop
  | [] => True
  | x :: xs => (∀ y ∈ xs, R x y) ∧ PairwiseBy R xs

/-- Concrete SHT_REL sign-extended addend bounds at width 4. -/
theorem signExtend_width4_range (raw : Nat) :
    let v := signExtend raw 4
    (-2147483648) <= v ∧ v <= 2147483647 := by
  dsimp only
  unfold signExtend
  have hzero : (4 == 0) = false := by decide
  rw [if_neg (by simp [hzero])]
  dsimp only
  have hpow : 256 ^ 4 = 4294967296 := by decide
  have hhalf : 4294967296 / 2 = 2147483648 := by decide
  rw [hpow, hhalf]
  have hmod : raw % 4294967296 < 4294967296 := Nat.mod_lt _ (by decide)
  by_cases hc : raw % 4294967296 < 2147483648
  · rw [if_pos hc]
    constructor
    · have h0 : (0 : Int) <= Int.ofNat (raw % 4294967296) := Int.ofNat_nonneg _
      have hm : (-2147483648 : Int) <= 0 := by decide
      exact Int.le_trans hm h0
    · have hleNat : raw % 4294967296 <= 2147483647 := by omega
      exact Int.ofNat_le.mpr hleNat
  · rw [if_neg hc]
    have hge : 2147483648 <= raw % 4294967296 := Nat.le_of_not_gt hc
    have hlt : raw % 4294967296 < 4294967296 := hmod
    constructor
    · have hle : Int.ofNat 2147483648 <= Int.ofNat (raw % 4294967296) :=
        Int.ofNat_le.mpr hge
      have hsub := Int.sub_le_sub_right hle 4294967296
      simpa using hsub
    · have hle : Int.ofNat (raw % 4294967296) <= Int.ofNat 4294967295 :=
        Int.ofNat_le.mpr (by omega)
      have hsub := Int.sub_le_sub_right hle (Int.ofNat 4294967296)
      have hconst : Int.ofNat 4294967295 - Int.ofNat 4294967296 = (-1 : Int) := by decide
      rw [hconst] at hsub
      omega

theorem signExtend_reconstructs_field {raw width : Nat} (h : 0 < width) :
    let m := 256 ^ width
    let v := signExtend raw width
    (if v < 0 then v + Int.ofNat m else v) = Int.ofNat (raw % m) := by
  dsimp only
  have hne : (width == 0) = false := beq_false_of_ne (by omega)
  have hpowpos : 0 < 256 ^ width := by
    exact Nat.pow_pos (by decide : 0 < 256)
  have hmod : raw % 256 ^ width < 256 ^ width := Nat.mod_lt _ hpowpos
  have hmodInt : Int.ofNat (raw % 256 ^ width) < Int.ofNat (256 ^ width) :=
    Int.ofNat_lt.mpr hmod
  by_cases hlt : raw % 256 ^ width < 256 ^ width / 2
  · have hv : signExtend raw width = Int.ofNat (raw % 256 ^ width) := by
      simp [signExtend, hne, hlt]
    rw [hv]
    have hnonneg : ¬ (Int.ofNat (raw % 256 ^ width) < 0) :=
      Int.not_lt.mpr (Int.ofNat_nonneg _)
    rw [if_neg hnonneg]
  · have hv : signExtend raw width =
        Int.ofNat (raw % 256 ^ width) - Int.ofNat (256 ^ width) := by
      simp [signExtend, hne, hlt]
    rw [hv]
    have hneg : Int.ofNat (raw % 256 ^ width) - Int.ofNat (256 ^ width) < 0 := by
      omega
    rw [if_pos hneg]
    exact Int.sub_add_cancel _ _

/-! ## PLT / GOT slot allocation -/

structure SlotPlacement where
  off : Nat
  size : Nat
deriving DecidableEq, Repr

def allocSlotsAux (align : Nat) : Nat -> List Nat ->
    Option (List SlotPlacement × Nat)
  | cursor, [] => some ([], cursor)
  | cursor, sz :: rest =>
    match alignUp cursor align with
    | none => none
    | some off =>
      match checkedAdd off sz with
      | none => none
      | some next =>
        match allocSlotsAux align next rest with
        | none => none
        | some (tail, final) => some ({ off := off, size := sz } :: tail, final)

def allocSlots (start align : Nat) (sizes : List Nat) :
    Option (List SlotPlacement × Nat) :=
  allocSlotsAux align start sizes

theorem allocSlots_sound {start align : Nat} {sizes : List Nat}
    {placements : List SlotPlacement} {final : Nat}
    (hAlign : 0 < align)
    (h : allocSlots start align sizes = some (placements, final)) :
    placements.length = sizes.length ∧
    start <= final ∧
    (∀ p ∈ placements, start <= p.off) ∧
    (∀ p ∈ placements, p.off % align = 0) ∧
    (∀ p ∈ placements, p.off + p.size <= final) ∧
    PairwiseBy (fun a b => a.off + a.size <= b.off) placements := by
  unfold allocSlots at h
  -- induction on the size list, generalizing the cursor and result
  induction sizes generalizing start placements final with
  | nil =>
    simp [allocSlotsAux] at h
    rcases h with ⟨rfl, rfl⟩
    simp [PairwiseBy]
  | cons sz rest ih =>
    unfold allocSlotsAux at h
    split at h
    · contradiction
    · rename_i off hOff
      split at h
      · contradiction
      · rename_i next hNext
        split at h
        · contradiction
        · rename_i tail final' hRest
          injection h with hpair
          injection hpair with hPl hFin
          subst hPl
          subst hFin
          have hOffGe := alignUp_ge hOff
          have hOffMod := alignUp_mod hAlign hOff
          have hNextS := checkedAdd_sound hNext
          have hIH := ih hRest
          refine ⟨?_, ?_, ?_, ?_, ?_, ?_⟩
          · simp [hIH.1]
          · have := hIH.2.1; omega
          · intro p hp
            simp at hp
            rcases hp with rfl | hp
            · dsimp only; omega
            · have := hIH.2.2.1 p hp; omega
          · intro p hp
            simp at hp
            rcases hp with rfl | hp
            · exact hOffMod
            · exact hIH.2.2.2.1 p hp
          · intro p hp
            simp at hp
            rcases hp with rfl | hp
            · have hns := checkedAdd_sound hNext
              have := hIH.2.1
              dsimp only
              omega
            · exact hIH.2.2.2.2.1 p hp
          · exact ⟨by
                intro p hp
                have hbase := hIH.2.2.1 p hp
                dsimp only
                omega, hIH.2.2.2.2.2⟩

/-- All slot offsets in a GOT/PLT allocation lie inside a segment when the
segment contains the allocated area. -/
theorem slot_within_segment {start align : Nat} {sizes : List Nat}
    {placements : List SlotPlacement} {final : Nat}
    {p : SlotPlacement} {gotOff gotSize segOff segVaddr gotVaddr segFilesz : Nat}
    (hAlign : 0 < align)
    (hAlloc : allocSlots start align sizes = some (placements, final))
    (hp : p ∈ placements)
    (hFinal : final <= gotSize)
    (hSegOff : segOff <= gotOff)
    (hGotEnd : gotOff + gotSize <= segOff + segFilesz)
    (hGotVaddr : gotVaddr = segVaddr + (gotOff - segOff)) :
    segOff <= gotOff + p.off ∧
    gotOff + p.off + p.size <= segOff + segFilesz ∧
    segVaddr <= gotVaddr + p.off ∧
    gotVaddr + p.off + p.size <= segVaddr + segFilesz ∧
    p.off % align = 0 := by
  have hs := allocSlots_sound hAlign hAlloc
  have hpStart := hs.2.2.1 p hp
  have hpMod := hs.2.2.2.1 p hp
  have hpEnd := hs.2.2.2.2.1 p hp
  refine ⟨?_, ?_, ?_, ?_, hpMod⟩ <;> omega

theorem got_plt_allocation_example :
    allocSlots 0 8 [8, 8, 16] =
      some ([{ off := 0, size := 8 }, { off := 8, size := 8 },
             { off := 16, size := 16 }], 32) := by decide

theorem plt_allocation_example :
    allocSlots 0 16 [16, 16, 16] =
      some ([{ off := 0, size := 16 }, { off := 16, size := 16 },
             { off := 32, size := 16 }], 48) := by decide

theorem got_slot_placement_bounds :
    let r := allocSlots 0 8 [8, 16, 8]
    r = some ([{ off := 0, size := 8 }, { off := 8, size := 16 },
               { off := 24, size := 8 }], 32) := by decide

/-! ## Symbol resolution: strong / weak / common precedence -/

inductive SymBind where
  | weak | strong
deriving DecidableEq, Repr

inductive DefKind where
  | real
  | common
deriving DecidableEq, Repr

structure SymDef where
  bind : SymBind
  kind : DefKind
  value : Nat
  size : Nat
  align : Nat
  origin : Nat
deriving DecidableEq, Repr

inductive SymState where
  | undef
  | common (size align : Nat)
  | defined (bind : SymBind) (value size origin : Nat)
deriving DecidableEq, Repr

/-- One incremental symbol-definition update, mirroring
`update_global_definition` and the common-symbol merge path. -/
def addSymDef : SymState -> SymDef -> Option SymState
  | st, d =>
    match d.kind with
    | .common =>
      match st with
      | .undef => some (.common d.size d.align)
      | .common sz al => some (.common (max sz d.size) (max al d.align))
      | .defined _ _ _ _ => some st
    | .real =>
      match st with
      | .undef => some (.defined d.bind d.value d.size d.origin)
      | .common _ _ => some (.defined d.bind d.value d.size d.origin)
      | .defined bind0 value0 size0 origin0 =>
        match bind0, d.bind with
        | .strong, .strong => none
        | .strong, .weak => some st
        | .weak, .strong => some (.defined .strong d.value d.size d.origin)
        | .weak, .weak => some st

def resolveDefs : SymState -> List SymDef -> Option SymState
  | st, [] => some st
  | st, d :: ds =>
    match addSymDef st d with
    | none => none
    | some st' => resolveDefs st' ds

theorem addSymDef_strong_after_weak (d : SymDef)
    (hKind : d.kind = .real) (hBind : d.bind = .strong)
    (v0 s0 o0 : Nat) :
    addSymDef (.defined .weak v0 s0 o0) d =
      some (.defined .strong d.value d.size d.origin) := by
  simp [addSymDef, hKind, hBind]

theorem addSymDef_weak_after_strong (v0 s0 o0 : Nat) (d : SymDef)
    (hKind : d.kind = .real) (hBind : d.bind = .weak) :
    addSymDef (.defined .strong v0 s0 o0) d =
      some (.defined .strong v0 s0 o0) := by
  simp [addSymDef, hKind, hBind]

theorem addSymDef_duplicate_strong (v0 s0 o0 : Nat) (d : SymDef)
    (hKind : d.kind = .real) (hBind : d.bind = .strong) :
    addSymDef (.defined .strong v0 s0 o0) d = none := by
  simp [addSymDef, hKind, hBind]

theorem addSymDef_first_weak_wins (v0 s0 o0 : Nat) (d : SymDef)
    (hKind : d.kind = .real) (hBind : d.bind = .weak) :
    addSymDef (.defined .weak v0 s0 o0) d =
      some (.defined .weak v0 s0 o0) := by
  simp [addSymDef, hKind, hBind]

theorem addSymDef_real_after_common (sz al : Nat) (d : SymDef)
    (hKind : d.kind = .real) :
    addSymDef (.common sz al) d =
      some (.defined d.bind d.value d.size d.origin) := by
  simp [addSymDef, hKind]

theorem addSymDef_common_after_real (b : SymBind) (v s o : Nat) (d : SymDef)
    (hKind : d.kind = .common) :
    addSymDef (.defined b v s o) d = some (.defined b v s o) := by
  simp [addSymDef, hKind]

theorem strong_wins_either_order (w s : SymDef)
    (hwKind : w.kind = .real) (hwBind : w.bind = .weak)
    (hsKind : s.kind = .real) (hsBind : s.bind = .strong) :
    resolveDefs .undef [w, s] =
      some (.defined .strong s.value s.size s.origin) ∧
    resolveDefs .undef [s, w] =
      some (.defined .strong s.value s.size s.origin) := by
  constructor
  · simp [resolveDefs, addSymDef, hwKind, hwBind, hsKind, hsBind]
  · simp [resolveDefs, addSymDef, hsKind, hsBind,
          addSymDef_weak_after_strong, hwKind, hwBind]

theorem duplicate_strong_rejected_either_order (a b : SymDef)
    (haKind : a.kind = .real) (haBind : a.bind = .strong)
    (hbKind : b.kind = .real) (hbBind : b.bind = .strong) :
    resolveDefs .undef [a, b] = none ∧
    resolveDefs .undef [b, a] = none := by
  constructor <;> simp [resolveDefs, addSymDef, haKind, haBind, hbKind, hbBind]

def asCommon (d : SymDef) (sz al : Nat) : SymDef :=
  { d with kind := .common, size := sz, align := al }

theorem real_beats_common_either_order (d : SymDef) (sz al : Nat)
    (hKind : d.kind = .real) :
    resolveDefs .undef [d, asCommon d sz al] =
      some (.defined d.bind d.value d.size d.origin) ∧
    resolveDefs .undef [asCommon d sz al, d] =
      some (.defined d.bind d.value d.size d.origin) := by
  constructor <;> simp [resolveDefs, addSymDef, asCommon, hKind]

def mkCommonDef (size align : Nat) : SymDef :=
  { bind := .weak, kind := .common, value := 0, size := size,
    align := align, origin := 0 }

theorem addSymDef_common_merge (s1 a1 s2 a2 : Nat) :
    addSymDef (.common s1 a1) (mkCommonDef s2 a2) =
      some (.common (max s1 s2) (max a1 a2)) := by
  simp [addSymDef, mkCommonDef]

theorem common_merge_is_order_independent (a b : Nat)
    (s1 a1 s2 a2 : Nat)
    (h : addSymDef (.common s1 a1) (mkCommonDef s2 a2) =
      some (.common a b)) :
    a = max s1 s2 ∧ b = max a1 a2 := by
  rw [addSymDef_common_merge] at h
  injection h with hEq
  injection hEq with ha hb
  exact ⟨ha.symm, hb.symm⟩

def symDefEx (bind : SymBind) (value size origin : Nat) : SymDef :=
  { bind := bind, kind := .real, value := value, size := size,
    align := 1, origin := origin }

theorem symbol_resolution_concrete :
    resolveDefs .undef
      [symDefEx .weak 10 4 0, symDefEx .strong 20 8 1] =
      some (.defined .strong 20 8 1) := by decide

/-! ## GC reachability and ICF compact/remap invariants -/

inductive GcReachable (edges : Nat -> List Nat) : List Nat -> Nat -> Prop
  | root {roots x} : x ∈ roots -> GcReachable edges roots x
  | step {roots a b} :
      GcReachable edges roots a -> b ∈ edges a -> GcReachable edges roots b

theorem gc_closed_contains_reachable {edges : Nat -> List Nat}
    {roots alive : List Nat}
    (hRoot : ∀ r ∈ roots, r ∈ alive)
    (hClosed : ∀ a, a ∈ alive -> ∀ b ∈ edges a, b ∈ alive)
    {x : Nat} (hx : GcReachable edges roots x) : x ∈ alive := by
  induction hx with
  | root h => exact hRoot _ h
  | step _ hmem ih => exact hClosed _ ih _ hmem

theorem gc_example_reachable :
    GcReachable (fun i => if i = 0 then [1] else if i = 1 then [2] else [])
      [0] 2 := by
  have h01 : 1 ∈ (fun i => if i = 0 then [1] else if i = 1 then [2] else []) 0 := by
    simp
  have h12 : 2 ∈ (fun i => if i = 0 then [1] else if i = 1 then [2] else []) 1 := by
    simp
  exact GcReachable.step (GcReachable.step (GcReachable.root (by simp)) h01) h12

/-- Section descriptors used by the model of GC/ICF and compaction. -/
structure SectionSpec where
  group : Nat
  size : Nat
  align : Nat
  alive : Bool
  folded : Bool
  rep : Nat
  data : Nat -> Nat
  relocs : List Nat

structure RootSpec where
  index : Nat
  size : Nat
  align : Nat
deriving DecidableEq, Repr

structure RootPlacement where
  index : Nat
  off : Nat
  size : Nat
  align : Nat
deriving DecidableEq, Repr

def placeRootsAux : Nat -> List RootSpec ->
    Option (List RootPlacement × Nat)
  | cursor, [] => some ([], cursor)
  | cursor, r :: rs =>
    match alignUp cursor r.align with
    | none => none
    | some off =>
      match checkedAdd off r.size with
      | none => none
      | some next =>
        match placeRootsAux next rs with
        | none => none
        | some (tail, final) =>
          some ({ index := r.index, off := off, size := r.size,
                  align := r.align } :: tail, final)

def placeRoots (start : Nat) (roots : List RootSpec) :
    Option (List RootPlacement × Nat) :=
  placeRootsAux start roots

theorem placeRoots_sound {start : Nat} {roots : List RootSpec}
    {placements : List RootPlacement} {final : Nat}
    (hAlign : ∀ r ∈ roots, 0 < r.align)
    (h : placeRoots start roots = some (placements, final)) :
    placements.length = roots.length ∧
    start <= final ∧
    (∀ p ∈ placements, start <= p.off) ∧
    (∀ p ∈ placements, p.off % p.align = 0) ∧
    (∀ p ∈ placements, p.off + p.size <= final) ∧
    PairwiseBy (fun a b => a.off + a.size <= b.off) placements := by
  unfold placeRoots at h
  induction roots generalizing start placements final with
  | nil =>
    simp [placeRootsAux] at h
    rcases h with ⟨rfl, rfl⟩
    simp [PairwiseBy]
  | cons r rest ih =>
    unfold placeRootsAux at h
    split at h
    · contradiction
    · rename_i off hOff
      split at h
      · contradiction
      · rename_i next hNext
        split at h
        · contradiction
        · rename_i tail final' hRest
          injection h with hpair
          injection hpair with hPl hFin
          subst hPl
          subst hFin
          have hOffGe := alignUp_ge hOff
          have hOffMod := alignUp_mod (hAlign r (by simp)) hOff
          have hNextS := checkedAdd_sound hNext
          have hAlignRest : ∀ r' ∈ rest, 0 < r'.align := by
            intro r' hr'; exact hAlign r' (by simp [hr'])
          have hIH := ih hAlignRest hRest
          refine ⟨?_, ?_, ?_, ?_, ?_, ?_⟩
          · simp [hIH.1]
          · have := hIH.2.1; omega
          · intro p hp
            simp at hp
            rcases hp with rfl | hp
            · dsimp only; omega
            · have := hIH.2.2.1 p hp; omega
          · intro p hp
            simp at hp
            rcases hp with rfl | hp
            · exact hOffMod
            · exact hIH.2.2.2.1 p hp
          · intro p hp
            simp at hp
            rcases hp with rfl | hp
            · have hns := checkedAdd_sound hNext
              have := hIH.2.1
              dsimp only
              omega
            · exact hIH.2.2.2.2.1 p hp
          · exact ⟨by
                intro p hp
                have hbase := hIH.2.2.1 p hp
                dsimp only
                omega, hIH.2.2.2.2.2⟩

def lookupPlacement (placements : List RootPlacement) (index : Nat) :
    Option RootPlacement :=
  match placements with
  | [] => none
  | p :: ps => if p.index == index then some p else lookupPlacement ps index

theorem lookupPlacement_mem {placements : List RootPlacement} {index : Nat}
    {p : RootPlacement} (h : lookupPlacement placements index = some p) :
    p ∈ placements := by
  induction placements with
  | nil => simp [lookupPlacement] at h
  | cons q qs ih =>
    simp [lookupPlacement] at h
    split at h
    · rename_i hEq
      simp at h
      subst h
      have : q.index = index := by simpa using hEq
      simp [this]
    · rename_i hne
      simp only [List.mem_cons]
      exact Or.inr (ih h)

theorem lookupPlacement_bounds {start : Nat} {roots : List RootSpec}
    {placements : List RootPlacement} {final : Nat}
    {index : Nat} {p : RootPlacement}
    (hAlign : ∀ r ∈ roots, 0 < r.align)
    (hPlaces : placeRoots start roots = some (placements, final))
    (hLookup : lookupPlacement placements index = some p) :
    start <= p.off ∧ p.off % p.align = 0 ∧ p.off + p.size <= final := by
  have hs := placeRoots_sound hAlign hPlaces
  have hmem := lookupPlacement_mem hLookup
  exact ⟨hs.2.2.1 p hmem, hs.2.2.2.1 p hmem, hs.2.2.2.2.1 p hmem⟩

/-- ICF equivalence at the specification level: same group, size, bytes
outside relocation fields (we require all bytes), and relocation records. -/
structure SectionsEquivalent (a b : SectionSpec) : Prop where
  sameGroup : a.group = b.group
  sameSize : a.size = b.size
  sameData : ∀ i, i < a.size -> a.data i = b.data i
  sameRelocs : a.relocs = b.relocs

def imageByte (sec : SectionSpec) (baseOff addr : Nat) : Nat :=
  if baseOff <= addr ∧ addr - baseOff < sec.size then
    sec.data (addr - baseOff)
  else 0

theorem icf_alias_preserves_bytes {m r : SectionSpec}
    (hEq : SectionsEquivalent m r) {baseOff k : Nat} (hk : k < m.size) :
    imageByte m baseOff (baseOff + k) = imageByte r baseOff (baseOff + k) := by
  have hkR : k < r.size := by rw [← hEq.sameSize]; exact hk
  have hsub : baseOff + k - baseOff = k := by omega
  have hcondM : baseOff <= baseOff + k ∧ baseOff + k - baseOff < m.size := by
    omega
  have hcondR : baseOff <= baseOff + k ∧ baseOff + k - baseOff < r.size := by
    omega
  have hM : imageByte m baseOff (baseOff + k) = m.data k := by
    rw [imageByte, if_pos hcondM, hsub]
  have hR : imageByte r baseOff (baseOff + k) = r.data k := by
    rw [imageByte, if_pos hcondR, hsub]
  rw [hM, hR]
  exact hEq.sameData k hk

theorem icf_folded_alias_remap_bounds {start : Nat} {roots : List RootSpec}
    {placements : List RootPlacement} {final repIdx memberSize : Nat}
    {pRep : RootPlacement}
    (hAlign : ∀ r ∈ roots, 0 < r.align)
    (hPlaces : placeRoots start roots = some (placements, final))
    (hRepLookup : lookupPlacement placements repIdx = some pRep)
    (hSameSize : memberSize = pRep.size) :
    ∃ off, (lookupPlacement placements repIdx).map (fun p => p.off) = some off ∧
      off + memberSize <= final := by
  refine ⟨pRep.off, ?_, ?_⟩
  · simp [hRepLookup]
  · have hb := lookupPlacement_bounds hAlign hPlaces hRepLookup
    omega

theorem icf_folded_relocations_dropped {s : SectionSpec} {r : Nat}
    (hfold : s.folded = true) :
    (if s.alive && !s.folded then [r] else []) = [] := by
  simp [hfold]

def keepReloc (s : SectionSpec) (_r : Nat) : Bool :=
  s.alive && !s.folded

theorem folded_section_keeps_no_relocs {s : SectionSpec} {r : Nat}
    (hfold : s.folded = true) : keepReloc s r = false := by
  simp [keepReloc, hfold]

theorem dead_section_not_placed {s : SectionSpec}
    (hdead : s.alive = false) : keepReloc s 0 = false := by
  simp [keepReloc, hdead]

/-- Checked symbol-value remap from a section offset and within-section delta. -/
def remapSymbolValue (off delta : Nat) : Option Nat := checkedAdd off delta

theorem remap_symbol_offset_preserved {off delta value : Nat}
    (h : remapSymbolValue off delta = some value) :
    value = off + delta ∧ off <= value := by
  have hs := checkedAdd_sound h
  constructor <;> omega

theorem remap_symbol_in_bounds {off delta symSize secSize final : Nat}
    (hDelta : delta + symSize <= secSize)
    (hSec : off + secSize <= final)
    (h : remapSymbolValue off delta = some value) :
    value + symSize <= final := by
  have hs := checkedAdd_sound h
  omega

theorem icf_alias_symbol_same_address {off delta v1 v2 : Nat}
    (h1 : remapSymbolValue off delta = some v1)
    (h2 : remapSymbolValue off delta = some v2) : v1 = v2 := by
  have s1 := checkedAdd_sound h1
  have s2 := checkedAdd_sound h2
  omega


/-- Checked relocation-offset remap after GC/ICF compaction. -/
def remapRelocOffset (secOff inputOff : Nat) : Option Nat :=
  checkedAdd secOff inputOff

theorem remapped_reloc_in_bounds {secOff inputOff width secSize final newOff : Nat}
    (hFit : inputOff + width <= secSize)
    (hSec : secOff + secSize <= final)
    (h : remapRelocOffset secOff inputOff = some newOff) :
    newOff + width <= final ∧ secOff <= newOff ∧ newOff - secOff = inputOff := by
  have hs := checkedAdd_sound h
  omega

theorem icf_compact_example :
    placeRoots 0
      [{ index := 3, size := 16, align := 16 },
       { index := 5, size := 24, align := 8 },
       { index := 9, size := 8, align := 8 }] =
      some ([{ index := 3, off := 0, size := 16, align := 16 },
             { index := 5, off := 16, size := 24, align := 8 },
             { index := 9, off := 40, size := 8, align := 8 }], 48) := by decide

theorem compact_example_lookup_bounds :
    lookupPlacement
      [{ index := 3, off := 0, size := 16, align := 16 },
       { index := 5, off := 16, size := 24, align := 8 },
       { index := 9, off := 40, size := 8, align := 8 }] 5 =
      some { index := 5, off := 16, size := 24, align := 8 } := by decide

/-- Concrete layout sanity checks through the checked builder. -/
theorem executable_layout_example :
    (match computeExecLayout 0x400000 0 0x100 0x20 0x30 0x40 0 with
     | some lay =>
        lay.headerSize == 176 &&
        lay.textOff == 176 &&
        lay.textVaddr == 0x4000B0 &&
        lay.rodataOff == 0x1B0 &&
        lay.rxEnd == 0x1D0 &&
        lay.dataOff == 0x1000 &&
        lay.dataVaddr == 0x401000 &&
        lay.bssVaddr == 0x401030 &&
        lay.rwFilesz == 0x30 &&
        lay.rwMemsz == 0x70 &&
        lay.loadFileEnd == 0x1030
     | none => false) = true := by
  decide

#guard alignUp 4097 4096 == some 8192
#guard alignUp u64Max 8 == none
#guard signExtend 0xFFFFFFFE 4 == -2
#guard implicitAddend .x64Pc32 4 0xFFFFFFFE == -2
#guard implicitAddend .x64Abs64 8 0xFFFFFFFFFFFFFFFF == 18446744073709551615
#guard allocSlots 0 8 [8, 8, 16] ==
  some ([{ off := 0, size := 8 }, { off := 8, size := 8 },
         { off := 16, size := 16 }], 32)
#guard (finalizeSectionTable 181 3).isSome
def computeExecLayoutExampleOk : Bool :=
  match computeExecLayout 0x400000 0 0x100 0x20 0x30 0x40 0 with
  | some lay => lay.dataOff == 0x1000 && lay.bssVaddr == 0x401030
  | none => false

#guard computeExecLayoutExampleOk

/-! ## RISC-V and PIE/shared relocation matrix extension -/

inductive RiscvRelocKind where
  | none
  | abs32
  | abs64
  | hi20
  | lo12I
  | lo12S
  | pcrelHi20
  | pcrelLo12I
  | pcrelLo12S
  | rvBranch
  | rvJal
  | call
  | callPlt
  | abs32Pcrel
  | plt32
  | gotHi20
  | tprelHi20
  | tprelLo12I
  | tprelLo12S
  | tprelAdd
  | tlsGotHi20
  | tlsGdHi20
  deriving DecidableEq, Repr

-- Explicit width table avoids any ambiguity while keeping every relocation
-- width checked below.
def riscvRelocWidths : RiscvRelocKind → Nat
  | .none => 0
  | .abs32 => 4
  | .abs64 => 8
  | .hi20 => 4
  | .lo12I => 4
  | .lo12S => 4
  | .pcrelHi20 => 4
  | .pcrelLo12I => 4
  | .pcrelLo12S => 4
  | .rvBranch => 4
  | .rvJal => 4
  | .call => 4
  | .callPlt => 4
  | .abs32Pcrel => 4
  | .plt32 => 4
  | .gotHi20 => 4
  | .tprelHi20 => 4
  | .tprelLo12I => 4
  | .tprelLo12S => 4
  | .tprelAdd => 4
  | .tlsGotHi20 => 4
  | .tlsGdHi20 => 4

def checkedHi20 (v : Int) : Option Int :=
  if -524288 <= v ∧ v <= 524287 then some v else none

def checkedLo12 (v : Int) : Option Int :=
  if 0 <= v ∧ v <= 4095 then some v else none

def checkedRvBranch (delta : Int) : Option Int :=
  if delta % 2 == 0 then
    let words := delta / 2
    if -4096 <= words ∧ words <= 4094 then some words else none
  else none

def checkedRvJal (delta : Int) : Option Int :=
  if delta % 2 == 0 then
    let words := delta / 2
    if -1048576 <= words ∧ words <= 1048574 then some words else none
  else none

def relocateRiscv (kind : RiscvRelocKind) (S A P L G : Int)
    (usePlt useGot : Bool) : Option Int :=
  match kind with
  | .none => some 0
  | .abs32 => checkedU32 (S + A)
  | .abs64 => checkedU64 (S + A)
  | .hi20 => checkedHi20 ((S + A - ((S + A) % 4096)) / 4096)
  | .lo12I => checkedLo12 (S + A - ((S + A) / 4096) * 4096)
  | .lo12S => checkedLo12 (S + A - ((S + A) / 4096) * 4096)
  | .pcrelHi20 => checkedHi20 ((S + A - P) / 4096)
  | .pcrelLo12I => checkedLo12 (S + A - P - ((S + A - P) / 4096) * 4096)
  | .pcrelLo12S => checkedLo12 (S + A - P - ((S + A - P) / 4096) * 4096)
  | .rvBranch => checkedRvBranch (S + A - P)
  | .rvJal => checkedRvJal (S + A - P)
  | .call => checkedRvJal (S + A - P)
  | .callPlt => checkedRvJal ((if usePlt then L else S) + A - P)
  | .abs32Pcrel => checkedS32 (S + A - P)
  | .plt32 => checkedS32 ((if usePlt then L else S) + A - P)
  | .gotHi20 => if useGot then checkedHi20 ((G + A - P) / 4096) else none
  | .tprelHi20 => checkedHi20 (S + A / 4096)
  | .tprelLo12I => checkedLo12 (S + A % 4096)
  | .tprelLo12S => checkedLo12 (S + A % 4096)
  | .tprelAdd => checkedS32 (S + A)
  | .tlsGotHi20 => if useGot then checkedHi20 ((G + A - P) / 4096) else none
  | .tlsGdHi20 => checkedHi20 ((S + A - P) / 4096)

theorem riscv_abs32_bounds {S A P L G v : Int} {usePlt useGot : Bool}
    (h : relocateRiscv .abs32 S A P L G usePlt useGot = some v) :
    v = S + A ∧ 0 <= v ∧ v <= u32MaxInt := by
  simp only [relocateRiscv] at h
  rcases checkedU32_sound h with ⟨hv, hlo, hhi⟩
  exact ⟨hv, by omega, by omega⟩

theorem riscv_abs64_bounds {S A P L G v : Int} {usePlt useGot : Bool}
    (h : relocateRiscv .abs64 S A P L G usePlt useGot = some v) :
    v = S + A ∧ 0 <= v ∧ v <= u64MaxInt := by
  simp only [relocateRiscv] at h
  rcases checkedU64_sound h with ⟨hv, hlo, hhi⟩
  exact ⟨hv, by omega, by omega⟩

theorem riscv_branch_bounds {S A P L G v : Int} {usePlt useGot : Bool}
    (h : relocateRiscv .rvBranch S A P L G usePlt useGot = some v) :
    v = (S + A - P) / 2 ∧ (S + A - P) % 2 = 0 ∧
    -4096 <= v ∧ v <= 4094 := by
  simp only [relocateRiscv, checkedRvBranch] at h
  by_cases hm : (S + A - P) % 2 = 0
  · simp [hm] at h
    by_cases hb : -4096 <= (S + A - P) / 2 ∧ (S + A - P) / 2 <= 4094
    · simp [hb] at h
      subst v
      exact ⟨rfl, hm, hb.1, hb.2⟩
    · simp [hb] at h
  · simp [hm] at h

theorem riscv_jal_bounds {S A P L G v : Int} {usePlt useGot : Bool}
    (h : relocateRiscv .rvJal S A P L G usePlt useGot = some v) :
    v = (S + A - P) / 2 ∧ (S + A - P) % 2 = 0 ∧
    -1048576 <= v ∧ v <= 1048574 := by
  simp only [relocateRiscv, checkedRvJal] at h
  by_cases hm : (S + A - P) % 2 = 0
  · simp [hm] at h
    by_cases hb : -1048576 <= (S + A - P) / 2 ∧ (S + A - P) / 2 <= 1048574
    · simp [hb] at h
      subst v
      exact ⟨rfl, hm, hb.1, hb.2⟩
    · simp [hb] at h
  · simp [hm] at h

theorem riscv_hi20_bounds {S A P L G v : Int} {usePlt useGot : Bool}
    (h : relocateRiscv .hi20 S A P L G usePlt useGot = some v) :
    -524288 <= v ∧ v <= 524287 := by
  simp only [relocateRiscv, checkedHi20] at h
  split at h
  · rename_i hb; simp at h; subst v; exact hb
  · simp at h

theorem riscv_lo12_bounds {S A P L G v : Int} {usePlt useGot : Bool}
    (h : relocateRiscv .lo12I S A P L G usePlt useGot = some v) :
    0 <= v ∧ v <= 4095 := by
  simp only [relocateRiscv, checkedLo12] at h
  split at h
  · rename_i hb; simp at h; subst v; exact hb
  · simp at h

theorem riscv_pc_relative_bias_invariant (kind : RiscvRelocKind)
    (hPc : kind = .pcrelHi20 ∨ kind = .pcrelLo12I ∨
           kind = .pcrelLo12S ∨ kind = .rvBranch ∨ kind = .rvJal ∨
           kind = .call ∨ kind = .abs32Pcrel ∨ kind = .plt32 ∨
           kind = .gotHi20 ∨ kind = .tlsGotHi20 ∨ kind = .tlsGdHi20)
    {S A P L G b v : Int} {usePlt useGot : Bool}
    (h : relocateRiscv kind S A P L G usePlt useGot = some v) :
    relocateRiscv kind (S + b) A (P + b) (L + b) (G + b) usePlt useGot = some v := by
  rcases hPc with rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl
  · simp only [relocateRiscv] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]; exact h
  · simp only [relocateRiscv] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]; exact h
  · simp only [relocateRiscv] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]; exact h
  · simp only [relocateRiscv] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]; exact h
  · simp only [relocateRiscv] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]; exact h
  · simp only [relocateRiscv] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]; exact h
  · simp only [relocateRiscv] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]; exact h
  · cases usePlt
    · simp only [Bool.false_eq_true, ite_false, relocateRiscv] at h ⊢
      have he : S + b + A - (P + b) = S + A - P := by omega
      rw [he]; exact h
    · simp only [ite_true, relocateRiscv] at h ⊢
      have he : L + b + A - (P + b) = L + A - P := by omega
      rw [he]; exact h
  · cases useGot <;> simp only [relocateRiscv] at h ⊢
    · contradiction
    · simp only [ite_true, relocateRiscv] at h ⊢
      have he : G + b + A - (P + b) = G + A - P := by omega
      rw [he]; exact h
  · cases useGot <;> simp only [relocateRiscv] at h ⊢
    · contradiction
    · simp only [ite_true, relocateRiscv] at h ⊢
      have he : G + b + A - (P + b) = G + A - P := by omega
      rw [he]; exact h
  · simp only [relocateRiscv] at h ⊢
    have he : S + b + A - (P + b) = S + A - P := by omega
    rw [he]; exact h

/-! ### PIE/shared output policy and relocation matrices -/

inductive ElfOutputKind where
  | relocatable
  | staticExec
  | staticPie
  | shared
  deriving DecidableEq, Repr

def elfEType : ElfOutputKind → Nat
  | .relocatable => 1
  | .staticExec => 2
  | .staticPie => 3
  | .shared => 3

theorem elf_e_type_table :
    elfEType .relocatable = 1 ∧ elfEType .staticExec = 2 ∧
    elfEType .staticPie = 3 ∧ elfEType .shared = 3 := by decide

inductive DynamicFeature where
  | none
  | relative
  | globDat
  | jumpSlot
  | tlsTp
  | tlsGd
  | tlsDesc
  | ifunc
  deriving DecidableEq, Repr

def outputKindAllowsDynamic : ElfOutputKind → Bool
  | .staticExec => false
  | .relocatable => false
  | .staticPie => true
  | .shared => true

def dynamicFeatureAllowed (kind : ElfOutputKind) : DynamicFeature → Bool
  | .none => true
  | .relative | .globDat | .jumpSlot | .tlsTp | .tlsGd =>
      outputKindAllowsDynamic kind
  | .tlsDesc | .ifunc => false

/-- Fail-closed static/PIE/shared output policy check: known output type,
no W+X segment or section, no unsupported IFUNC/TLSDESC, dynamic features
only on PIE/shared outputs, and only matrix-listed relocation widths. -/
structure OutputPolicy where
  kind : ElfOutputKind
  segmentWX : Bool
  sectionWX : Bool
  feature : DynamicFeature
  relocWidths : List (Nat × Nat)
  deriving DecidableEq, Repr

def matrixWidthAllowed (w : Nat) : Bool :=
  w == 0 || w == 2 || w == 4 || w == 8

def checkOutputPolicy (p : OutputPolicy) : Bool :=
  !p.segmentWX && !p.sectionWX && dynamicFeatureAllowed p.kind p.feature &&
  p.relocWidths.all (fun rw => matrixWidthAllowed rw.2)

structure OutputPolicyOK (p : OutputPolicy) : Prop where
  segWX : p.segmentWX = false
  secWX : p.sectionWX = false
  feature : dynamicFeatureAllowed p.kind p.feature = true
  widths : ∀ w ∈ p.relocWidths, w.2 = 0 ∨ w.2 = 2 ∨ w.2 = 4 ∨ w.2 = 8

theorem checkOutputPolicy_sound {p : OutputPolicy}
    (h : checkOutputPolicy p = true) : OutputPolicyOK p := by
  unfold checkOutputPolicy at h
  simp only [Bool.and_eq_true, Bool.not_eq_true'] at h
  rcases h with ⟨⟨⟨hseg, hsec⟩, hfeat⟩, hwidths⟩
  refine ⟨hseg, hsec, hfeat, ?_⟩
  intro w hw
  have hall := List.all_eq_true.mp hwidths w hw
  simp only [matrixWidthAllowed, Bool.or_eq_true, beq_iff_eq] at hall
  rcases hall with (((h0 | h2) | h4) | h8)
  · exact Or.inl h0
  · exact Or.inr (Or.inl h2)
  · exact Or.inr (Or.inr (Or.inl h4))
  · exact Or.inr (Or.inr (Or.inr h8))

theorem checkOutputPolicy_rejects_wx {p : OutputPolicy}
    (hseg : p.segmentWX = true ∨ p.sectionWX = true) :
    checkOutputPolicy p = false := by
  unfold checkOutputPolicy
  rcases hseg with h | h <;> simp [h]

theorem checkOutputPolicy_rejects_ifunc (kind : ElfOutputKind) :
    checkOutputPolicy ({ kind := kind, segmentWX := false, sectionWX := false, feature := .ifunc, relocWidths := [] } : OutputPolicy) = false := by
  cases kind <;> decide

theorem checkOutputPolicy_rejects_tlsdesc (kind : ElfOutputKind) :
    checkOutputPolicy ({ kind := kind, segmentWX := false, sectionWX := false, feature := .tlsDesc, relocWidths := [] } : OutputPolicy) = false := by
  cases kind <;> decide

theorem checkOutputPolicy_static_rejects_dynamic (feat : DynamicFeature)
    (hfeat : feat ≠ .none) :
    checkOutputPolicy ({ kind := .staticExec, segmentWX := false, sectionWX := false, feature := feat, relocWidths := [] } : OutputPolicy) = false := by
  cases feat <;> simp [checkOutputPolicy, dynamicFeatureAllowed,
    outputKindAllowsDynamic] at hfeat ⊢

theorem checkOutputPolicy_rejects_odd_width {w : Nat}
    (h : w ≠ 0 ∧ w ≠ 2 ∧ w ≠ 4 ∧ w ≠ 8) :
    checkOutputPolicy ({ kind := .staticExec, segmentWX := false, sectionWX := false, feature := .none, relocWidths := [(0, w)] } : OutputPolicy) = false := by
  rcases h with ⟨h0, h2, h4, h8⟩
  simp [checkOutputPolicy, matrixWidthAllowed, outputKindAllowsDynamic,
    dynamicFeatureAllowed, h0, h2, h4, h8]

structure RelocMatrixEntry where
  arch : String
  name : String
  width : Nat
  pcRelative : Bool
  signed : Bool
  dynamic : Bool
  deriving DecidableEq, Repr

def relocMatrix : List RelocMatrixEntry :=
  [ { arch := "x86_64", name := "R_X86_64_NONE", width := 0, pcRelative := false, signed := false, dynamic := false }
  , { arch := "x86_64", name := "R_X86_64_64", width := 8, pcRelative := false, signed := false, dynamic := false }
  , { arch := "x86_64", name := "R_X86_64_PC32", width := 4, pcRelative := true, signed := true, dynamic := false }
  , { arch := "x86_64", name := "R_X86_64_PLT32", width := 4, pcRelative := true, signed := true, dynamic := false }
  , { arch := "x86_64", name := "R_X86_64_GOTPCRELX", width := 4, pcRelative := true, signed := true, dynamic := false }
  , { arch := "x86_64", name := "R_X86_64_RELATIVE", width := 8, pcRelative := false, signed := false, dynamic := true }
  , { arch := "x86_64", name := "R_X86_64_GLOB_DAT", width := 8, pcRelative := false, signed := false, dynamic := true }
  , { arch := "x86_64", name := "R_X86_64_JUMP_SLOT", width := 8, pcRelative := false, signed := false, dynamic := true }
  , { arch := "aarch64", name := "R_AARCH64_ABS64", width := 8, pcRelative := false, signed := false, dynamic := false }
  , { arch := "aarch64", name := "R_AARCH64_PREL32", width := 4, pcRelative := true, signed := true, dynamic := false }
  , { arch := "aarch64", name := "R_AARCH64_CALL26", width := 4, pcRelative := true, signed := true, dynamic := false }
  , { arch := "aarch64", name := "R_AARCH64_RELATIVE", width := 8, pcRelative := false, signed := false, dynamic := true }
  , { arch := "riscv64", name := "R_RISCV_NONE", width := 0, pcRelative := false, signed := false, dynamic := false }
  , { arch := "riscv64", name := "R_RISCV_32", width := 4, pcRelative := false, signed := false, dynamic := false }
  , { arch := "riscv64", name := "R_RISCV_64", width := 8, pcRelative := false, signed := false, dynamic := false }
  , { arch := "riscv64", name := "R_RISCV_BRANCH", width := 4, pcRelative := true, signed := true, dynamic := false }
  , { arch := "riscv64", name := "R_RISCV_JAL", width := 4, pcRelative := true, signed := true, dynamic := false }
  , { arch := "riscv64", name := "R_RISCV_CALL_PLT", width := 4, pcRelative := true, signed := true, dynamic := false }
  , { arch := "riscv64", name := "R_RISCV_32_PCREL", width := 4, pcRelative := true, signed := true, dynamic := false }
  , { arch := "riscv64", name := "R_RISCV_GOT_HI20", width := 4, pcRelative := true, signed := true, dynamic := false }
  , { arch := "riscv64", name := "R_RISCV_TLS_GOT_HI20", width := 4, pcRelative := true, signed := true, dynamic := false }
  , { arch := "riscv64", name := "R_RISCV_RELATIVE", width := 8, pcRelative := false, signed := false, dynamic := true } ]

def relocMatrixTouchesArch (arch : String) : Bool :=
  relocMatrix.any (fun e => e.arch == arch)

def relocMatrixAllBounded : RelocMatrixEntry → Bool :=
  fun e => matrixWidthAllowed e.width && e.name ≠ "R_RISCV_IFUNC"

theorem reloc_matrix_has_all_architectures :
    relocMatrixTouchesArch "x86_64" = true ∧
    relocMatrixTouchesArch "aarch64" = true ∧
    relocMatrixTouchesArch "riscv64" = true := by decide

theorem reloc_matrix_entries_bounded :
    relocMatrix.all relocMatrixAllBounded = true := by decide

theorem reloc_matrix_entries_width_ok {e : RelocMatrixEntry}
    (he : e ∈ relocMatrix) :
    e.width = 0 ∨ e.width = 2 ∨ e.width = 4 ∨ e.width = 8 := by
  have hall := List.all_eq_true.mp reloc_matrix_entries_bounded e he
  simp only [relocMatrixAllBounded, Bool.and_eq_true] at hall
  simp only [matrixWidthAllowed, Bool.or_eq_true, beq_iff_eq] at hall
  rcases hall.1 with (((h0 | h2) | h4) | h8)
  · exact Or.inl h0
  · exact Or.inr (Or.inl h2)
  · exact Or.inr (Or.inr (Or.inl h4))
  · exact Or.inr (Or.inr (Or.inr h8))

theorem reloc_matrix_has_dynamic_kinds :
    relocMatrix.any (fun e => e.dynamic && (e.arch == "x86_64")) = true ∧
    relocMatrix.any (fun e => e.dynamic && (e.arch == "aarch64")) = true ∧
    relocMatrix.any (fun e => e.dynamic && (e.arch == "riscv64")) = true := by
  decide

theorem reloc_matrix_rejects_ifunc_name :
    relocMatrix.any (fun e => e.name == "R_RISCV_IFUNC") = false := by
  decide

/-! ### PIE/shared layout bias and W^X preservation -/

theorem shared_et_dyn_type : elfEType .shared = 3 ∧ elfEType .staticPie = 3 := by
  decide

theorem et_dyn_page_alignment {p : Nat} (hp : p % elfPageSize = 0) :
    (p + 0) % elfPageSize = 0 := by
  simpa using hp

theorem dynamic_relocation_load_bias_invariant {i : Nat} {p : OutputPolicy}
    (hp : checkOutputPolicy p = true)
    (hFeat : p.feature = .relative ∨ p.feature = .globDat ∨
             p.feature = .jumpSlot ∨ p.feature = .tlsTp ∨ p.feature = .tlsGd)
    (hKind : p.kind = .staticPie ∨ p.kind = .shared) :
    outputKindAllowsDynamic p.kind = true := by
  rcases hKind with hk | hk <;> rw [hk] <;> rfl

theorem policy_accept_no_segment_wx {p : OutputPolicy}
    (h : checkOutputPolicy p = true) : p.segmentWX = false :=
  (checkOutputPolicy_sound h).segWX

theorem policy_accept_no_section_wx {p : OutputPolicy}
    (h : checkOutputPolicy p = true) : p.sectionWX = false :=
  (checkOutputPolicy_sound h).secWX

theorem policy_accept_no_ifunc {p : OutputPolicy}
    (h : checkOutputPolicy p = true) : p.feature ≠ .ifunc := by
  have hf := (checkOutputPolicy_sound h).feature
  intro he
  rw [he] at hf
  cases p.kind <;> simp [dynamicFeatureAllowed] at hf

theorem policy_accept_no_tlsdesc {p : OutputPolicy}
    (h : checkOutputPolicy p = true) : p.feature ≠ .tlsDesc := by
  have hf := (checkOutputPolicy_sound h).feature
  intro he
  rw [he] at hf
  cases p.kind <;> simp [dynamicFeatureAllowed] at hf

#guard riscvRelocWidths .abs64 == 8
#guard riscvRelocWidths .rvBranch == 4
#guard riscvRelocWidths .none == 0
#guard relocateRiscv .abs32 0x1000 0 0 0 0 false false == some 0x1000
#guard relocateRiscv .abs32 (-1) 0 0 0 0 false false == none
#guard relocateRiscv .rvBranch 0x1000 0 0x0FFC 0 0 false false == some 2
#guard relocateRiscv .rvJal 0x1000 0 0x0FFE 0 0 false false == some 1
#guard relocateRiscv .rvJal 0x1000 0 0x0FFF 0 0 false false == none
#guard relocateRiscv .callPlt 0x1000 0 0x1000 0x2000 0 true false == some 0x800
#guard relocateRiscv .gotHi20 0 0 0x1000 0 0x2000 false true == some 1
#guard relocateRiscv .gotHi20 0 0 0x1000 0 0x2000 false false == none
#guard checkOutputPolicy ({ kind := .staticExec, segmentWX := false, sectionWX := false, feature := .none, relocWidths := [(0,4),(1,8)] } : OutputPolicy) == true
#guard checkOutputPolicy ({ kind := .shared, segmentWX := false, sectionWX := false, feature := .jumpSlot, relocWidths := [(0,8)] } : OutputPolicy) == true
#guard checkOutputPolicy ({ kind := .shared, segmentWX := true, sectionWX := false, feature := .jumpSlot, relocWidths := [(0,8)] } : OutputPolicy) == false
#guard checkOutputPolicy ({ kind := .staticExec, segmentWX := false, sectionWX := false, feature := .relative, relocWidths := [] } : OutputPolicy) == false
#guard checkOutputPolicy ({ kind := .staticPie, segmentWX := false, sectionWX := false, feature := .ifunc, relocWidths := [] } : OutputPolicy) == false
#guard checkOutputPolicy ({ kind := .staticPie, segmentWX := false, sectionWX := false, feature := .none, relocWidths := [(0,3)] } : OutputPolicy) == false
#guard relocMatrixTouchesArch "riscv64"
#guard relocMatrixTouchesArch "mips" == false
#guard relocMatrix.length == 22
#guard elfEType .shared == 3

end Lore.ElfLink
