import Std

namespace Lore.BackendProofs

def u64Max : Nat := 18446744073709551615
def i64Max : Nat := 9223372036854775807

def checkedAdd (a b : Nat) : Option Nat :=
  if a + b <= u64Max then some (a + b) else none

def checkedMul (a b : Nat) : Option Nat :=
  if a * b <= u64Max then some (a * b) else none

def checkedAlign (value alignment : Nat) : Option Nat :=
  if alignment <= 1 then
    some value
  else
    let rem := value % alignment
    if rem == 0 then some value else checkedAdd value (alignment - rem)

def checkedWordBytes (words : Nat) : Option Nat :=
  match checkedMul words 8 with
  | some bytes => if bytes <= i64Max then some bytes else none
  | none => none

theorem checkedAdd_sound {a b result : Nat}
    (h : checkedAdd a b = some result) :
    result = a + b ∧ result <= u64Max := by
  simp only [checkedAdd] at h
  split at h <;> simp_all

theorem checkedMul_sound {a b result : Nat}
    (h : checkedMul a b = some result) :
    result = a * b ∧ result <= u64Max := by
  simp only [checkedMul] at h
  split at h <;> simp_all

theorem checkedAlign_sound {value alignment result : Nat}
    (hValue : value <= u64Max)
    (h : checkedAlign value alignment = some result) :
    result <= u64Max ∧ (alignment <= 1 → result = value) := by
  unfold checkedAlign at h
  by_cases hSmall : alignment <= 1
  · simp [hSmall] at h
    cases h
    exact ⟨hValue, fun _ => rfl⟩
  · simp [hSmall] at h
    by_cases hAligned : value % alignment = 0
    · simp [hAligned] at h
      cases h
      exact ⟨hValue, fun h => by omega⟩
    · simp [hAligned] at h
      have hAdd := checkedAdd_sound h
      exact ⟨hAdd.2, fun h => by omega⟩

def x64Mode (size : Nat) : Bool :=
  if size <= 16 then true else false

theorem x64_register_exact (size : Nat) :
    x64Mode size = true ↔ size <= 16 := by
  simp [x64Mode]

theorem x64_memory_exact (size : Nat) :
    x64Mode size = false ↔ 16 < size := by
  simp [x64Mode]

inductive ArmMode where
  | hfa
  | registers
  | indirect
  deriving DecidableEq, Repr

def armMode (size leaves : Nat) (allF64 : Bool) : ArmMode :=
  if 1 <= leaves ∧ leaves <= 4 ∧ size = 8 * leaves ∧ allF64 then
    .hfa
  else if size <= 16 then
    .registers
  else
    .indirect

theorem arm_hfa_priority (size leaves : Nat) (allF64 : Bool)
    (hCountLo : 1 <= leaves) (hCountHi : leaves <= 4)
    (hSize : size = 8 * leaves) (hFloats : allF64 = true) :
    armMode size leaves allF64 = .hfa := by
  simp [armMode, hCountLo, hCountHi, hSize, hFloats]

theorem arm_large_non_hfa_indirect (size leaves : Nat) (allF64 : Bool)
    (hSize : 16 < size)
    (hNotHfa : ¬ (1 <= leaves ∧ leaves <= 4 ∧
      size = 8 * leaves ∧ allF64 = true)) :
    armMode size leaves allF64 = .indirect := by
  simp [armMode, hNotHfa, hSize]

theorem arm_hfa_24_is_three_registers :
    armMode 24 3 true = .hfa := by decide

theorem arm_hfa_32_is_four_registers :
    armMode 32 4 true = .hfa := by decide

theorem arm_five_f64_is_indirect :
    armMode 40 5 true = .indirect := by decide

theorem arm_mixed_24_is_indirect :
    armMode 24 3 false = .indirect := by decide

structure EnumGuard where
  node : Nat
  variant : Nat
  deriving DecidableEq, Repr

def guardsActive (tagAt : Nat → Nat) (path : List EnumGuard) : Bool :=
  path.all (fun guard => tagAt guard.node == guard.variant)

def copyLeaf (tagAt : Nat → Nat) (path : List EnumGuard) : Bool :=
  guardsActive tagAt path

theorem copy_leaf_iff_all_enclosing_variants_active
    (tagAt : Nat → Nat) (path : List EnumGuard) :
    copyLeaf tagAt path = true ↔
      ∀ guard, guard ∈ path → tagAt guard.node = guard.variant := by
  simp [copyLeaf, guardsActive, List.all_eq_true]

theorem nested_inactive_variant_suppresses_copy :
    copyLeaf (fun node => if node = 2 then 0 else 1)
      [{ node := 1, variant := 1 }, { node := 2, variant := 2 }] = false := by
  decide

def pcRel (symbol addend place : Int) : Int :=
  symbol + addend - place

theorem pc_relative_relocation_is_load_bias_invariant
    (symbol addend place bias : Int) :
    pcRel (symbol + bias) addend (place + bias) =
      pcRel symbol addend place := by
  simp [pcRel]
  omega

theorem checked_word_bytes_sound {words result : Nat}
    (h : checkedWordBytes words = some result) :
    result = words * 8 ∧ result <= i64Max := by
  unfold checkedWordBytes at h
  cases hMul : checkedMul words 8 with
  | none => simp [hMul] at h
  | some bytes =>
      simp [hMul] at h
      rcases h with ⟨hBound, hResult⟩
      have hMulSound := checkedMul_sound hMul
      constructor
      · calc
          result = bytes := hResult.symm
          _ = words * 8 := hMulSound.1
      · simpa [hResult] using hBound

theorem checked_add_at_limit :
    checkedAdd (u64Max - 1) 1 = some u64Max := by decide

theorem checked_add_past_limit :
    checkedAdd u64Max 1 = none := by decide

theorem checked_mul_at_limit :
    checkedMul (u64Max / 8) 8 = some ((u64Max / 8) * 8) := by decide

theorem checked_align_rejects_overflow :
    checkedAlign u64Max 8 = none := by decide

theorem checked_word_bytes_at_limit :
    checkedWordBytes (i64Max / 8) = some ((i64Max / 8) * 8) := by decide

theorem checked_word_bytes_past_limit :
    checkedWordBytes (i64Max / 8 + 1) = none := by decide

theorem arm_hfa_one_f64 :
    armMode 8 1 true = .hfa := by decide

theorem arm_hfa_two_f64 :
    armMode 16 2 true = .hfa := by decide

theorem arm_hfa_three_f64 :
    armMode 24 3 true = .hfa := by decide

theorem arm_hfa_four_f64 :
    armMode 32 4 true = .hfa := by decide

theorem arm_16_byte_non_hfa_uses_registers :
    armMode 16 2 false = .registers := by decide

theorem arm_17_byte_non_hfa_is_indirect :
    armMode 17 2 false = .indirect := by decide

end Lore.BackendProofs
