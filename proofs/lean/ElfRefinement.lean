import ElfLinkProofs
import RiscvElf
import RiscvDecode
import X64Encode
import A64Encode

/-!
# Word-to-ELF refinement bridge across x86-64, AArch64, and RISC-V

This module connects the encoder/decoder word obligations to the executable
ELF/linker contract model in `ElfLinkProofs.lean`:

* flattened instruction-word byte sections are total byte-valid and have
  length 4 * word-count for RISC-V and AArch64, and concrete x86-64 encoder
  output sections pass the same byte-validity check;
* the RISC-V static ELF emitted by `RiscvElf` satisfies its machine-checked
  structural contract, its RX/RW flags match the linker `SegmentFlags` W^X
  words, and its first instruction decodes through `RiscvDecode`;
* RISC-V relocation names/widths agree with the extended `ElfLinkProofs`
  relocation matrix, and a concrete static RISC-V output policy passes the
  fail-closed PIE/shared/W^X policy checker.

This is a structural/word-level bridge only: it does not prove production
emitters (an `ElfX64Core`/`ElfA64`/`RiscvElf` arbitrary-module frontend), the C
linker, dynamic loading, or execution equivalence of emitted programs. -/

namespace Lore.ElfRefinement

open Lore.ElfLink
open Lore.RiscvElf
open Lore.RiscvEncode
open Lore.RiscvDecode

/-! ## Total byte-validity of encoded sections -/

def BytesValid (bs : List Nat) : Prop := ∀ b ∈ bs, b < 256

def bytesValid (bs : List Nat) : Bool := bs.all (fun b => b < 256)

theorem of_all_decide {bs : List Nat} (h : bytesValid bs = true) {b : Nat}
    (hb : b ∈ bs) : b < 256 :=
  of_decide_eq_true (List.all_eq_true.mp h b hb)

theorem bytesValid_sound {bs : List Nat} (h : bytesValid bs = true) :
    BytesValid bs := by
  intro b hb
  exact of_all_decide h hb

def rvWordsBytes : List Nat → List Nat
  | [] => []
  | w :: ws => wordBytes w ++ rvWordsBytes ws

def a64WordsBytes : List Nat → List Nat
  | [] => []
  | w :: ws => A64Encode.wordBytes w ++ a64WordsBytes ws

theorem rv_wordBytes_length (w : Nat) : (wordBytes w).length = 4 := by
  simpa [RiscvEncode.size] using RiscvEncode.wordBytes_size w

theorem a64_wordBytes_length (w : Nat) :
    (A64Encode.wordBytes w).length = 4 := by
  simpa [A64Encode.size] using A64Encode.wordBytes_size w

theorem rvWordsBytes_length (ws : List Nat) :
    (rvWordsBytes ws).length = 4 * ws.length := by
  induction ws with
  | nil => rfl
  | cons w ws ih =>
      unfold rvWordsBytes
      rw [List.length_append, rv_wordBytes_length, ih]
      simp only [List.length_cons]
      omega

theorem rvWordsBytes_all (ws : List Nat) : bytesValid (rvWordsBytes ws) = true := by
  induction ws with
  | nil => rfl
  | cons w ws ih =>
      unfold rvWordsBytes
      change (wordBytes w ++ rvWordsBytes ws).all (fun b => b < 256) = true
      apply List.all_eq_true.mpr
      intro b hb
      rw [List.mem_append] at hb
      rcases hb with hb | hb
      · have h := wordBytes_allBytes w b hb
        exact decide_eq_true h
      · have ih' : (rvWordsBytes ws).all (fun b => b < 256) = true := by
          simpa [bytesValid] using ih
        exact List.all_eq_true.mp ih' b hb

theorem rvWordsBytes_valid_prop (ws : List Nat) : BytesValid (rvWordsBytes ws) :=
  bytesValid_sound (rvWordsBytes_all ws)

theorem a64WordsBytes_length (ws : List Nat) :
    (a64WordsBytes ws).length = 4 * ws.length := by
  induction ws with
  | nil => rfl
  | cons w ws ih =>
      unfold a64WordsBytes
      rw [List.length_append, a64_wordBytes_length, ih]
      simp only [List.length_cons]
      omega

theorem a64WordsBytes_all (ws : List Nat) : bytesValid (a64WordsBytes ws) = true := by
  induction ws with
  | nil => rfl
  | cons w ws ih =>
      unfold a64WordsBytes
      change (A64Encode.wordBytes w ++ a64WordsBytes ws).all (fun b => b < 256) = true
      apply List.all_eq_true.mpr
      intro b hb
      rw [List.mem_append] at hb
      rcases hb with hb | hb
      · have h := A64Encode.wordBytes_allBytes w b hb
        exact decide_eq_true h
      · have ih' : (a64WordsBytes ws).all (fun b => b < 256) = true := by
          simpa [bytesValid] using ih
        exact List.all_eq_true.mp ih' b hb

theorem a64WordsBytes_valid_prop (ws : List Nat) : BytesValid (a64WordsBytes ws) :=
  bytesValid_sound (a64WordsBytes_all ws)

/-! ## Concrete x86-64 encoder output section -/

def x64SampleSection : List Nat :=
  X64Encode.movRR X64Encode.rax X64Encode.rdi ++
  X64Encode.aluRR .add X64Encode.rax X64Encode.rsi ++
  X64Encode.imm32 16 ++
  X64Encode.movLoadMem X64Encode.rax X64Encode.rsp 8 ++
  X64Encode.imulRR X64Encode.rax X64Encode.r8 ++
  X64Encode.retq

theorem x64_sample_section_valid : bytesValid x64SampleSection = true := by decide
theorem x64_sample_section_length : x64SampleSection.length = 22 := by decide
theorem x64_sample_section_prop : BytesValid x64SampleSection :=
  bytesValid_sound x64_sample_section_valid

theorem x64_sample_section_within_byte_range :
    ∀ b ∈ x64SampleSection, b < 256 := x64_sample_section_prop

/-! ## RISC-V emitted ELF and first-word decode bridge -/

theorem rv_hello_words_length : RiscvElf.helloWords.length = 9 := by decide

theorem rv_hello_section_length :
    (rvWordsBytes RiscvElf.helloWords).length = 36 := by
  rw [rvWordsBytes_length, rv_hello_words_length]

theorem rv_hello_section_all :
    bytesValid (rvWordsBytes RiscvElf.helloWords) = true :=
  rvWordsBytes_all RiscvElf.helloWords

theorem rv_hello_first_word_decode :
    RiscvDecode.decode (rvWordsBytes RiscvElf.helloWords) =
      some (.addi a0 x0 1,
        rvWordsBytes (RiscvElf.helloWords.drop 1)) := by
  have h := RiscvDecode.decode_addi a0 x0 1
    (rvWordsBytes (RiscvElf.helloWords.drop 1))
  simpa [rvWordsBytes, RiscvElf.helloWords] using h

theorem rv_hello_elf_contract {bytes : ByteArray}
    (h : RiscvElf.emitHello = .ok bytes) :
    RiscvElf.Elf64RiscvExecutable bytes ∧
    ElfLink.rxFlags.toWord = RiscvElf.elfRxFlags ∧
    ElfLink.rwFlags.toWord = RiscvElf.elfRwFlags ∧
    RiscvElf.baseVaddr % ElfLink.elfPageSize = 0 := by
  have hc := RiscvElf.emitHello_elf h
  refine ⟨hc, ?_, ?_, ?_⟩
  · decide
  · decide
  · change RiscvElf.baseVaddr % RiscvElf.pageSize = 0
    exact RiscvElf.base_page_aligned

theorem rv_loop_elf_contract {bytes : ByteArray}
    (h : RiscvElf.emitLoop = .ok bytes) :
    RiscvElf.Elf64RiscvExecutable bytes :=
  RiscvElf.emitLoop_elf h

/-! ## RISC-V relocation matrix connection -/

def relocMatrixHas (arch name : String) (width : Nat) : Bool :=
  relocMatrix.any (fun e =>
    e.arch == arch && e.name == name && e.width == width)

theorem riscv_reloc_matrix_entries :
    relocMatrixHas "riscv64" "R_RISCV_NONE" 0 = true ∧
    relocMatrixHas "riscv64" "R_RISCV_32" 4 = true ∧
    relocMatrixHas "riscv64" "R_RISCV_64" 8 = true ∧
    relocMatrixHas "riscv64" "R_RISCV_BRANCH" 4 = true ∧
    relocMatrixHas "riscv64" "R_RISCV_JAL" 4 = true ∧
    relocMatrixHas "riscv64" "R_RISCV_CALL_PLT" 4 = true ∧
    relocMatrixHas "riscv64" "R_RISCV_32_PCREL" 4 = true ∧
    relocMatrixHas "riscv64" "R_RISCV_GOT_HI20" 4 = true ∧
    relocMatrixHas "riscv64" "R_RISCV_TLS_GOT_HI20" 4 = true ∧
    relocMatrixHas "riscv64" "R_RISCV_RELATIVE" 8 = true := by
  decide

theorem riscv_reloc_widths_table :
    riscvRelocWidths .none = 0 ∧
    riscvRelocWidths .abs32 = 4 ∧
    riscvRelocWidths .abs64 = 8 ∧
    riscvRelocWidths .rvBranch = 4 ∧
    riscvRelocWidths .rvJal = 4 ∧
    riscvRelocWidths .callPlt = 4 ∧
    riscvRelocWidths .abs32Pcrel = 4 ∧
    riscvRelocWidths .gotHi20 = 4 ∧
    riscvRelocWidths .tlsGotHi20 = 4 := by decide

theorem riscv_reloc_width_allowed (k : RiscvRelocKind) :
    riscvRelocWidths k = 0 ∨ riscvRelocWidths k = 4 ∨
      riscvRelocWidths k = 8 := by
  cases k <;> decide

/-! ## Static/PIE/shared policy connection -/

def staticRiscvPolicy : OutputPolicy :=
  { kind := .staticExec
    segmentWX := false
    sectionWX := false
    feature := .none
    relocWidths := [(0, 4), (1, 8)] }

theorem static_riscv_policy_ok : checkOutputPolicy staticRiscvPolicy = true := by
  decide

theorem static_riscv_policy_wx_safe :
    staticRiscvPolicy.segmentWX = false ∧ staticRiscvPolicy.sectionWX = false := by
  have h := checkOutputPolicy_sound static_riscv_policy_ok
  exact ⟨h.segWX, h.secWX⟩

theorem pic_riscv_policy_allows_relative :
    dynamicFeatureAllowed .staticPie .relative = true ∧
    dynamicFeatureAllowed .shared .jumpSlot = true ∧
    dynamicFeatureAllowed .staticPie .tlsDesc = false ∧
    dynamicFeatureAllowed .staticPie .ifunc = false := by
  decide

theorem riscv_static_et_exec_type : elfEType .staticExec = 2 := by decide
theorem riscv_pie_et_dyn_type : elfEType .staticPie = 3 := by decide
theorem riscv_shared_et_dyn_type : elfEType .shared = 3 := by decide

theorem riscv_page_alignment_matches_linker :
    RiscvElf.pageSize = ElfLink.elfPageSize ∧
    RiscvElf.baseVaddr % ElfLink.elfPageSize = 0 := by
  constructor <;> decide

theorem riscv_flags_match_linker_wx :
    RiscvElf.elfRxFlags = ElfLink.rxFlags.toWord ∧
    RiscvElf.elfRwFlags = ElfLink.rwFlags.toWord ∧
    ElfLink.rxFlags.wxSafe = true ∧ ElfLink.rwFlags.wxSafe = true := by
  decide

#guard bytesValid x64SampleSection
#guard x64SampleSection.length == 22
#guard bytesValid (rvWordsBytes RiscvElf.helloWords)
#guard (rvWordsBytes RiscvElf.helloWords).length == 36
#guard bytesValid (a64WordsBytes [A64Encode.addRegX A64Encode.x0 A64Encode.x1 A64Encode.x2, A64Encode.ret])
#guard (a64WordsBytes [A64Encode.addRegX A64Encode.x0 A64Encode.x1 A64Encode.x2, A64Encode.ret]).length == 8
#guard RiscvElf.elfRxFlags == ElfLink.rxFlags.toWord
#guard RiscvElf.elfRwFlags == ElfLink.rwFlags.toWord
#guard relocMatrixHas "riscv64" "R_RISCV_JAL" 4
#guard relocMatrixHas "riscv64" "R_RISCV_IFUNC" 4 == false
#guard checkOutputPolicy staticRiscvPolicy
#guard dynamicFeatureAllowed .staticPie .relative
#guard dynamicFeatureAllowed .shared .ifunc == false

end Lore.ElfRefinement
