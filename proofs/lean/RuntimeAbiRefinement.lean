import RuntimeAbi
import RuntimeAbiMachine

/-!
# Refinement of the bounded runtime machine slice to `RuntimeAbi`

This module connects the executable instruction-level machine slice in
`RuntimeAbiMachine.lean` to the runtime/ABI contract model in
`RuntimeAbi.lean`:

* x86-64 and AArch64 `lang_rt_bounds` refine `boundsCheck`;
* x86-64 `lang_rt_assert` refines `runtimeAssert` on the low-byte boolean;
* x86-64 `lang_rt_add_i32` and AArch64 `lang_rt_add_i32` refine `addI32`
  for every in-range signed 32-bit input pair;
* x86-64 and AArch64 `lang_rt_str_len` return `strLen` of the passed
  descriptor length;
* the AArch64 `.Lhandle_acquire` slot decode sequence refines
  `decodeSlotRaw` for in-range handle tokens;
* the AArch64 `.Lalloc_core` small-class index sequence refines `sizeClass`;
* the x86-64 and AArch64 exit tails issue the `exit_group` syscall numbers
  pinned by `syscallNumber`.

The scope is still the bounded slice documented in `RuntimeAbiMachine.lean`:
trap/fatal stubs and syscall kernel behavior are abstract, and no claim is
made about the full assembly runtime, allocator bookkeeping, memory, locks,
or concurrency.
-/

namespace Lore.RuntimeAbiRefinement

open Lore.RuntimeAbi
open Lore.RuntimeAbiMachine

theorem natAndSelf (a : Nat) : a &&& a = a := by
  apply Nat.eq_of_testBit_eq
  intro i
  simp [Nat.testBit_and]

def outcomeSyscalls : Outcome → List Nat
  | .done _ ss => ss
  | .trap _ ss => ss
  | .fatal _ ss => ss
  | .fault ss => ss
  | .outOfFuel ss => ss

/-- Signed 32-bit interpretation of the low 32 bits of a word. -/
def s32 (u : Nat) : Int :=
  if u % 4294967296 < 2147483648 then ((u % 4294967296 : Nat) : Int)
  else ((u % 4294967296 : Nat) : Int) - 4294967296

/-- Low 32-bit bit-pattern of a signed 32-bit value. -/
def ofS32 (a : Int) : Nat :=
  if 0 ≤ a then Int.toNat a % 4294967296
  else Int.toNat (a + 4294967296) % 4294967296

/-- Convert a machine outcome whose return value is a signed-32 result. -/
def outcomeS32 : Outcome → AbiResult Int
  | .done v _ => .ok (s32 v)
  | .trap c _ => .trap c
  | .fatal msg _ => .fatal msg
  | .fault _ => .fatal "machine fault"
  | .outOfFuel _ => .fatal "machine fuel exhausted"

/-! ## Executable entry points for the bounded slice -/

def x64BoundsExec (index len : Nat) : Outcome :=
  runX64 8 x64BoundsBytes
    (fun pc => if pc = 8 then some (.trap .r0001) else none)
    { x64State0 (fun _ => 0) with
      regs := fun i => if i = 7 then index else if i = 6 then len else 0 }

def x64AssertExec (v : Nat) : Outcome :=
  runX64 6 x64AssertBytes
    (fun pc => if pc = 6 then some (.fatal "assertion failed") else none)
    { x64State0 (fun _ => 0) with
      regs := fun i => if i = 7 then v else 0 }

def x64StrLenExec (len : Nat) : Outcome :=
  runX64 6 x64StrLenBytes (fun _ => none)
    { x64State0 (fun _ => 0) with
      regs := fun i => if i = 6 then len else 0 }

def x64AddI32Exec (a b : Int) : Outcome :=
  runX64 8 x64AddI32Bytes
    (fun pc => if pc = 10 then some (.trap .r0002) else none)
    { x64State0 (fun _ => 0) with
      regs := fun i =>
        if i = 7 then ofS32 a else if i = 6 then ofS32 b else 0 }

def x64ExitTailExec : Outcome :=
  runX64 6 x64ExitTailBytes (fun _ => none)
    { x64State0 (fun _ => 0) with
      regs := fun i => if i = 7 then 101 else 0 }

def a64BoundsExec (index len : Nat) : Outcome :=
  runA64 8 a64BoundsBytes
    (fun pc => if pc = 16 then some (.trap .r0001) else none)
    { a64State0 (fun _ => 0) with
      regs := fun i => if i = 0 then index else if i = 1 then len else 0 }

def a64StrLenExec (len : Nat) : Outcome :=
  runA64 6 a64StrLenBytes (fun _ => none)
    { a64State0 (fun _ => 0) with
      regs := fun i => if i = 1 then len else 0 }

def a64AddI32Exec (a b : Int) : Outcome :=
  runA64 8 a64AddI32Bytes
    (fun pc => if pc = 16 then some (.trap .r0002) else none)
    { a64State0 (fun _ => 0) with
      regs := fun i =>
        if i = 0 then ofS32 a else if i = 1 then ofS32 b else 0 }

def a64HandleDecodeExec (token : Nat) : Outcome :=
  runA64Reg 8 a64HandleDecodeBytes (fun _ => none) 23
    { a64State0 (fun _ => 0) with
      regs := fun i => if i = 19 then token else 0 }

def a64SizeClassExec (capacity : Nat) : Outcome :=
  runA64Reg 6 a64SizeClassBytes (fun _ => none) 21
    { a64State0 (fun _ => 0) with
      regs := fun i => if i = 19 then capacity else 0 }

def a64ExitTailExec : Outcome :=
  runA64 6 a64ExitTailBytes (fun _ => none) (a64State0 (fun _ => 0))

def x64SubI32Exec (a b : Int) : Outcome :=
  runX64 8 x64SubI32Bytes
    (fun pc => if pc = 10 then some (.trap .r0002) else none)
    { x64State0 (fun _ => 0) with
      regs := fun i =>
        if i = 7 then ofS32 a else if i = 6 then ofS32 b else 0 }

def x64NegI32Exec (a : Int) : Outcome :=
  runX64 8 x64NegI32Bytes
    (fun pc => if pc = 10 then some (.trap .r0002) else none)
    { x64State0 (fun _ => 0) with
      regs := fun i => if i = 7 then ofS32 a else 0 }

def a64SubI32Exec (a b : Int) : Outcome :=
  runA64 8 a64SubI32Bytes
    (fun pc => if pc = 16 then some (.trap .r0002) else none)
    { a64State0 (fun _ => 0) with
      regs := fun i =>
        if i = 0 then ofS32 a else if i = 1 then ofS32 b else 0 }

def a64NegI32Exec (a : Int) : Outcome :=
  runA64 8 a64NegI32Bytes
    (fun pc => if pc = 16 then some (.trap .r0002) else none)
    { a64State0 (fun _ => 0) with
      regs := fun i => if i = 0 then ofS32 a else 0 }

def a64AssertExec (v : Nat) : Outcome :=
  runA64 6 a64AssertBytes
    (fun pc => if pc = 12 then some (.fatal "assertion failed") else none)
    { a64State0 (fun _ => 0) with
      regs := fun i => if i = 0 then v else 0 }

def x64AbiVersionExec : Outcome :=
  runX64 4 x64AbiVersionBytes (fun _ => none) (x64State0 (fun _ => 0))

def a64AbiVersionExec : Outcome :=
  runA64 4 a64AbiVersionBytes (fun _ => none) (a64State0 (fun _ => 0))

def x64FutexWakeExec (addr count : Nat) : Outcome :=
  runX64 12 x64FutexWakeBytes (fun _ => none)
    { x64State0 (fun _ => 0) with
      regs := fun i => if i = 7 then addr else if i = 6 then count else 0 }

def a64FutexWakeExec (addr count : Nat) : Outcome :=
  runA64 12 a64FutexWakeBytes (fun _ => none)
    { a64State0 (fun _ => 0) with
      regs := fun i => if i = 0 then addr else if i = 1 then count else 0 }

/-! ## Bounds refinements -/

theorem x64_bounds_refines (index len : Nat) (hi : index < 18446744073709551616)
    (hl : len < 18446744073709551616) :
    (x64BoundsExec index len).classify = boundsCheck index len := by
  unfold x64BoundsExec boundsCheck
  by_cases h : index < len
  · simp [h, x64BoundsBytes, Outcome.classify, runX64, x64Step, decodeX64, isByte, parseRexByte, parseModRM3, regFromFields, x64StepInstr,
      x64State0, x64GetReg, x64SetReg, x64SubFlags64, x64Branch8,
      x64EvalCond, x64Low64, x64Sign64, Nat.mod_eq_of_lt hi,
      Nat.mod_eq_of_lt hl]
  · have hge : ¬ index < len := h
    simp [h, hge, x64BoundsBytes, Outcome.classify, runX64, x64Step, decodeX64, isByte, parseRexByte, parseModRM3, regFromFields,
      x64StepInstr, x64State0, x64GetReg, x64SetReg, x64SubFlags64,
      x64Branch8, x64EvalCond, x64Low64, x64Sign64,
      Nat.mod_eq_of_lt hi, Nat.mod_eq_of_lt hl]

theorem a64_bounds_refines (index len : Nat) (hi : index < 18446744073709551616)
    (hl : len < 18446744073709551616) :
    (a64BoundsExec index len).classify = boundsCheck index len := by
  unfold a64BoundsExec boundsCheck
  by_cases h : index < len
  · simp [h, a64BoundsBytes, Outcome.classify, runA64, runA64Reg, a64Step, decodeA64, isByte, decodeA64Word,
      a64StepInstr, a64State0, a64Get, a64Set, a64SubFlags64,
      a64BranchTarget, a64SignedOffset, a64EvalCond, a64Bits,
      Nat.mod_eq_of_lt hi, Nat.mod_eq_of_lt hl]
  · simp [h, a64BoundsBytes, Outcome.classify, runA64, runA64Reg, a64Step, decodeA64, isByte, decodeA64Word,
      a64StepInstr, a64State0, a64Get, a64Set, a64SubFlags64,
      a64BranchTarget, a64SignedOffset, a64EvalCond, a64Bits,
      Nat.mod_eq_of_lt hi, Nat.mod_eq_of_lt hl]

/-! ## Assertion refinement -/

theorem x64_assert_refines (v : Nat) :
    (x64AssertExec v).classify = runtimeAssert (decide (v % 256 ≠ 0)) := by
  unfold x64AssertExec runtimeAssert
  by_cases h : v % 256 = 0
  · simp [h, x64AssertBytes, Outcome.classify, runX64, x64Step, decodeX64,
      isByte, parseRexByte, parseModRM3, regFromFields, x64StepInstr,
      x64State0, x64GetReg, x64SetReg, x64TestFlags8, x64EvalCond,
      x64Branch8, x64Low8, natAndSelf]
  · simp [h, x64AssertBytes, Outcome.classify, runX64, x64Step, decodeX64,
      isByte, parseRexByte, parseModRM3, regFromFields, x64StepInstr,
      x64State0, x64GetReg, x64SetReg, x64TestFlags8, x64EvalCond,
      x64Branch8, x64Low8, natAndSelf]

/-! ## String length refinements -/

theorem x64_str_len_refines (s : StrDesc) (h : s.len < 18446744073709551616) :
    x64StrLenExec s.len = .done (strLen s) [] := by
  unfold x64StrLenExec strLen
  simp [x64StrLenBytes, Outcome.classify, runX64, x64Step, decodeX64, isByte, parseRexByte, parseModRM3, regFromFields, x64StepInstr,
    x64State0, x64GetReg, x64SetReg, x64Low64, Nat.mod_eq_of_lt h]

theorem a64_str_len_refines (s : StrDesc) (h : s.len < 18446744073709551616) :
    a64StrLenExec s.len = .done (strLen s) [] := by
  unfold a64StrLenExec strLen
  simp [a64StrLenBytes, Outcome.classify, runA64, runA64Reg, a64Step, decodeA64, isByte, decodeA64Word,
    a64StepInstr, a64State0, a64Get, a64Set, a64Bits, Nat.mod_eq_of_lt h]

/-! ## Exit syscall-tail refinements -/

theorem x64_exit_tail_refines :
    outcomeSyscalls x64ExitTailExec = [231] ∧
    syscallNumber .x86_64 .exitGroup = some 231 := by
  constructor
  · simp [x64ExitTailExec, outcomeSyscalls, x64ExitTailBytes, Outcome.classify, runX64,
      x64Step, decodeX64, isByte, parseRexByte, parseModRM3, regFromFields, x64StepInstr, x64State0, x64GetReg, x64SetReg,
      little32, x64Low32, x64Low64]
  · rfl

theorem a64_exit_tail_refines :
    outcomeSyscalls a64ExitTailExec = [94] ∧
    syscallNumber .arm64 .exitGroup = some 94 := by
  constructor
  · simp [a64ExitTailExec, outcomeSyscalls, a64ExitTailBytes, Outcome.classify,
      runA64, runA64Reg, a64Step, decodeA64, isByte, decodeA64Word,
      a64StepInstr, a64State0, a64Get, a64Set, a64BranchTarget,
      a64SignedOffset, a64Bits]
  · rfl

/-! ## Checked add_i32 refinements (arithmetic lemmas below) -/

-- The 32-bit signed/overflow proofs are stated after shared conversion lemmas.

theorem mod32_val (x : Nat) (hx : x < 8589934592) :
    x % 4294967296 = if x < 4294967296 then x else x - 4294967296 := by
  by_cases h : x < 4294967296
  · rw [if_pos h, Nat.mod_eq_of_lt h]
  · have hx2 : x = (x - 4294967296) + 4294967296 := by omega
    have hlt : x - 4294967296 < 4294967296 := by omega
    rw [if_neg h, hx2, Nat.add_mod_right, Nat.mod_eq_of_lt hlt]
    omega

theorem decide_ge_eq_not_lt (x T : Nat) : decide (x ≥ T) = !decide (x < T) := by
  by_cases h : x < T <;> simp [h] <;> omega

theorem ofS32_lt (a : Int) : ofS32 a < 4294967296 := by
  unfold ofS32
  by_cases h : 0 ≤ a
  · rw [if_pos h]; exact Nat.mod_lt _ (by decide)
  · rw [if_neg h]; exact Nat.mod_lt _ (by decide)

theorem ofS32_low (a : Int) (ha : minI32 ≤ a ∧ a ≤ maxI32) :
    ofS32 a = if a < 0 then Int.toNat (a + 4294967296) else Int.toNat a := by
  unfold ofS32
  unfold minI32 maxI32 at ha
  by_cases h : 0 ≤ a
  · have hlt : Int.toNat a < 4294967296 := by
      have hcast : ((Int.toNat a : Nat) : Int) = a := Int.toNat_of_nonneg h
      omega
    have hneg : ¬ a < 0 := by omega
    rw [if_pos h, if_neg hneg, Nat.mod_eq_of_lt hlt]
  · have hneg : a < 0 := by omega
    have hge : 0 ≤ a + 4294967296 := by omega
    have hlt : Int.toNat (a + 4294967296) < 4294967296 := by
      have hcast : ((Int.toNat (a + 4294967296) : Nat) : Int) =
          a + 4294967296 := Int.toNat_of_nonneg hge
      omega
    rw [if_neg h, if_pos hneg, Nat.mod_eq_of_lt hlt]

theorem s32_ofS32 (a : Int) (ha : minI32 ≤ a ∧ a ≤ maxI32) :
    s32 (ofS32 a) = a := by
  unfold minI32 maxI32 at ha
  unfold s32
  rw [ofS32_low a ha]
  by_cases hneg : a < 0
  · rw [if_pos hneg]
    have hge : 0 ≤ a + 4294967296 := by omega
    have hcast : ((Int.toNat (a + 4294967296) : Nat) : Int) =
        a + 4294967296 := Int.toNat_of_nonneg hge
    have hlt : Int.toNat (a + 4294967296) < 4294967296 := by omega
    have hmod : Int.toNat (a + 4294967296) % 4294967296 =
        Int.toNat (a + 4294967296) := Nat.mod_eq_of_lt hlt
    have hge2 : ¬ Int.toNat (a + 4294967296) < 2147483648 := by omega
    rw [hmod, if_neg hge2]
    omega
  · rw [if_neg hneg]
    have hnon : 0 ≤ a := by omega
    have hcast : ((Int.toNat a : Nat) : Int) = a := Int.toNat_of_nonneg hnon
    have hlt : Int.toNat a < 4294967296 := by omega
    have hmod : Int.toNat a % 4294967296 = Int.toNat a := Nat.mod_eq_of_lt hlt
    rw [hmod]
    by_cases hlt2 : Int.toNat a < 2147483648
    · rw [if_pos hlt2]; omega
    · rw [if_neg hlt2]; omega

theorem overflow_u_v (u v : Nat) (hu : u < 4294967296) (hv : v < 4294967296) :
    let r := (u + v) % 4294967296
    ((decide (u ≥ 2147483648) == decide (v ≥ 2147483648)) &&
      (decide (r ≥ 2147483648) != decide (u ≥ 2147483648))) =
    decide (¬ ((-2147483648 : Int) ≤ s32 u + s32 v ∧
        s32 u + s32 v ≤ 2147483647)) := by
  intro r
  have hsum : u + v < 8589934592 := by omega
  have hrval : r = if u + v < 4294967296 then u + v else u + v - 4294967296 := by
    show (u+v) % 4294967296 = _; exact mod32_val (u+v) hsum
  have h1 : u % 4294967296 = u := Nat.mod_eq_of_lt hu
  have h2 : v % 4294967296 = v := Nat.mod_eq_of_lt hv
  have hdu := decide_ge_eq_not_lt u 2147483648
  have hdv := decide_ge_eq_not_lt v 2147483648
  have hdr := decide_ge_eq_not_lt r 2147483648
  rw [hdu, hdv, hdr]
  rw [hrval]
  unfold s32
  simp only [h1, h2]
  by_cases hu2 : u < 2147483648 <;>
    by_cases hv2 : v < 2147483648 <;>
    by_cases hs : u + v < 4294967296 <;>
    by_cases hr2 : (if u + v < 4294967296 then u + v else u + v - 4294967296) < 2147483648
  all_goals
    rw [Bool.eq_iff_iff]
    simp [hu2, hv2, hs, hr2, Bool.and_eq_true, Bool.not_eq_true,
      beq_iff_eq, bne_iff_ne, decide_eq_true_eq, decide_eq_false_iff_not]
    omega

theorem s32_add_mod (u v : Nat) (hu : u < 4294967296) (hv : v < 4294967296)
    (hno : -2147483648 ≤ s32 u + s32 v ∧ s32 u + s32 v ≤ 2147483647) :
    s32 ((u + v) % 4294967296) = s32 u + s32 v := by
  have hsum : u + v < 8589934592 := by omega
  have hrval : (u + v) % 4294967296 =
      if u + v < 4294967296 then u + v else u + v - 4294967296 :=
    mod32_val (u+v) hsum
  have hmm : ((u + v) % 4294967296) % 4294967296 = (u + v) % 4294967296 :=
    Nat.mod_mod _ _
  unfold s32 at hno ⊢
  rw [hmm]
  simp only [Nat.mod_eq_of_lt hu, Nat.mod_eq_of_lt hv]
  rw [hrval]
  by_cases hu2 : u < 2147483648 <;>
    by_cases hv2 : v < 2147483648 <;>
    by_cases hs : u + v < 4294967296
  all_goals
    simp [hu2, hv2, hs]
    omega

theorem s32_signextend32 (r : Nat) (hr : r < 4294967296) :
    s32 (if 2147483648 ≤ r then r + 18446744073709551616 - 4294967296 else r) =
      s32 r := by
  have hmodval : (if 2147483648 ≤ r then r + 18446744073709551616 - 4294967296 else r)
      % 4294967296 = r := by
    by_cases h : 2147483648 ≤ r
    · rw [if_pos h]
      have hv : r + 18446744073709551616 - 4294967296 =
          r + 4294967296 * 4294967295 := by omega
      rw [hv, Nat.add_mul_mod_self_left, Nat.mod_eq_of_lt hr]
    · rw [if_neg h]
      exact Nat.mod_eq_of_lt hr
  unfold s32
  rw [hmodval, Nat.mod_eq_of_lt hr]

def addResultBits (a b : Int) : Nat :=
  (ofS32 a + ofS32 b) % 4294967296

def signExtend32Out (r : Nat) : Nat :=
  if 2147483648 ≤ r then r + 18446744073709551616 - 4294967296 else r

theorem x64_add_i32_exec (a b : Int) :
    x64AddI32Exec a b =
      if (x64AddFlags32 (ofS32 a) (ofS32 b) (addResultBits a b)).of_ then
        .trap .r0002 []
      else
        .done (signExtend32Out (addResultBits a b)) [] := by
  unfold x64AddI32Exec addResultBits signExtend32Out
  have haM : ofS32 a % 4294967296 = ofS32 a := Nat.mod_eq_of_lt (ofS32_lt a)
  have hbM : ofS32 b % 4294967296 = ofS32 b := Nat.mod_eq_of_lt (ofS32_lt b)
  have ha64 : ofS32 a % 18446744073709551616 = ofS32 a :=
    Nat.mod_eq_of_lt (by have := ofS32_lt a; omega)
  have hb64 : ofS32 b % 18446744073709551616 = ofS32 b :=
    Nat.mod_eq_of_lt (by have := ofS32_lt b; omega)
  have hres64 : ((ofS32 a + ofS32 b) % 4294967296) % 18446744073709551616 =
      (ofS32 a + ofS32 b) % 4294967296 :=
    Nat.mod_eq_of_lt (by have := Nat.mod_lt (ofS32 a + ofS32 b) (by decide : 0 < 4294967296); omega)
  have hsignmod :
      (if 2147483648 ≤ (ofS32 a + ofS32 b) % 4294967296 then
          (ofS32 a + ofS32 b) % 4294967296 + 18446744069414584320
        else (ofS32 a + ofS32 b) % 4294967296) % 18446744073709551616 =
      (if 2147483648 ≤ (ofS32 a + ofS32 b) % 4294967296 then
          (ofS32 a + ofS32 b) % 4294967296 + 18446744069414584320
        else (ofS32 a + ofS32 b) % 4294967296) := by
    apply Nat.mod_eq_of_lt
    by_cases h : 2147483648 ≤ (ofS32 a + ofS32 b) % 4294967296
    · simp [h]; omega
    · simp [h]; omega
  by_cases hof : (x64AddFlags32 (ofS32 a) (ofS32 b)
      ((ofS32 a + ofS32 b) % 4294967296)).of_
  · simp [hof, Outcome.classify, runX64, x64Step, x64AddI32Bytes, decodeX64,
      isByte, parseRexByte, parseModRM3, regFromFields, x64StepInstr,
      x64State0, x64GetReg, x64SetReg, x64Low32,
      x64EvalCond, x64Branch8, x64Low64, haM, hbM, ha64, hb64, hres64, hsignmod]
  · simp [hof, Outcome.classify, runX64, x64Step, x64AddI32Bytes, decodeX64,
      isByte, parseRexByte, parseModRM3, regFromFields, x64StepInstr,
      x64State0, x64GetReg, x64SetReg, x64Low32,
      x64EvalCond, x64Branch8, x64Low64, haM, hbM, ha64, hb64, hres64, hsignmod]

theorem a64_add_i32_exec (a b : Int) :
    a64AddI32Exec a b =
      if (a64AddFlags32 (ofS32 a) (ofS32 b) (addResultBits a b)).v then
        .trap .r0002 []
      else
        .done (signExtend32Out (addResultBits a b)) [] := by
  unfold a64AddI32Exec addResultBits signExtend32Out
  have haM : ofS32 a % 4294967296 = ofS32 a := Nat.mod_eq_of_lt (ofS32_lt a)
  have hbM : ofS32 b % 4294967296 = ofS32 b := Nat.mod_eq_of_lt (ofS32_lt b)
  have ha64 : ofS32 a % 18446744073709551616 = ofS32 a :=
    Nat.mod_eq_of_lt (by have := ofS32_lt a; omega)
  have hb64 : ofS32 b % 18446744073709551616 = ofS32 b :=
    Nat.mod_eq_of_lt (by have := ofS32_lt b; omega)
  have hres64 : ((ofS32 a + ofS32 b) % 4294967296) % 18446744073709551616 =
      (ofS32 a + ofS32 b) % 4294967296 :=
    Nat.mod_eq_of_lt (by have := Nat.mod_lt (ofS32 a + ofS32 b) (by decide : 0 < 4294967296); omega)
  have hresM : ((ofS32 a + ofS32 b) % 4294967296) % 4294967296 =
      (ofS32 a + ofS32 b) % 4294967296 := Nat.mod_mod _ _
  have hsignmod :
      (if 2147483648 ≤ (ofS32 a + ofS32 b) % 4294967296 then
          (ofS32 a + ofS32 b) % 4294967296 + 18446744069414584320
        else (ofS32 a + ofS32 b) % 4294967296) % 18446744073709551616 =
      (if 2147483648 ≤ (ofS32 a + ofS32 b) % 4294967296 then
          (ofS32 a + ofS32 b) % 4294967296 + 18446744069414584320
        else (ofS32 a + ofS32 b) % 4294967296) := by
    apply Nat.mod_eq_of_lt
    by_cases h : 2147483648 ≤ (ofS32 a + ofS32 b) % 4294967296
    · simp [h]; omega
    · simp [h]; omega
  by_cases hv : (a64AddFlags32 (ofS32 a) (ofS32 b)
      ((ofS32 a + ofS32 b) % 4294967296)).v
  · simp [hv, Outcome.classify, runA64, runA64Reg, a64Step, a64AddI32Bytes,
      decodeA64, isByte, decodeA64Word, a64StepInstr, a64State0, a64Get,
      a64Set, a64Bits, a64EvalCond, a64BranchTarget,
      a64SignedOffset, haM, hbM, ha64, hb64, hres64, hresM, hsignmod]
  · simp [hv, Outcome.classify, runA64, runA64Reg, a64Step, a64AddI32Bytes,
      decodeA64, isByte, decodeA64Word, a64StepInstr, a64State0, a64Get,
      a64Set, a64Bits, a64EvalCond, a64BranchTarget,
      a64SignedOffset, haM, hbM, ha64, hb64, hres64, hresM, hsignmod]

theorem x64_add_flags_of_eq (a b : Int) :
    (x64AddFlags32 (ofS32 a) (ofS32 b) (addResultBits a b)).of_ =
      decide (¬ ((-2147483648 : Int) ≤
          s32 (ofS32 a) + s32 (ofS32 b) ∧
        s32 (ofS32 a) + s32 (ofS32 b) ≤ 2147483647)) := by
  have haM : ofS32 a % 4294967296 = ofS32 a := Nat.mod_eq_of_lt (ofS32_lt a)
  have hbM : ofS32 b % 4294967296 = ofS32 b := Nat.mod_eq_of_lt (ofS32_lt b)
  have h := overflow_u_v (ofS32 a) (ofS32 b) (ofS32_lt a) (ofS32_lt b)
  simpa [x64AddFlags32, addResultBits, x64Low32, x64Sign32, haM, hbM,
    Nat.mod_mod] using h

theorem a64_add_flags_of_eq (a b : Int) :
    (a64AddFlags32 (ofS32 a) (ofS32 b) (addResultBits a b)).v =
      decide (¬ ((-2147483648 : Int) ≤
          s32 (ofS32 a) + s32 (ofS32 b) ∧
        s32 (ofS32 a) + s32 (ofS32 b) ≤ 2147483647)) := by
  have haM : ofS32 a % 4294967296 = ofS32 a := Nat.mod_eq_of_lt (ofS32_lt a)
  have hbM : ofS32 b % 4294967296 = ofS32 b := Nat.mod_eq_of_lt (ofS32_lt b)
  have h := overflow_u_v (ofS32 a) (ofS32 b) (ofS32_lt a) (ofS32_lt b)
  simpa [a64AddFlags32, addResultBits, a64Sign32, haM, hbM,
    Nat.mod_mod] using h

theorem x64_add_i32_refines (a b : Int) (ha : I32InRange a) (hb : I32InRange b) :
    outcomeS32 (x64AddI32Exec a b) = addI32 a b := by
  have hsa := s32_ofS32 a ha
  have hsb := s32_ofS32 b hb
  have hsumEq : s32 (ofS32 a) + s32 (ofS32 b) = a + b := by rw [hsa, hsb]
  unfold addI32 checkI32 outcomeS32
  rw [x64_add_i32_exec]
  by_cases hsum : minI32 ≤ a + b ∧ a + b ≤ maxI32
  · have hno : -2147483648 ≤ s32 (ofS32 a) + s32 (ofS32 b) ∧
        s32 (ofS32 a) + s32 (ofS32 b) ≤ 2147483647 := by
      rw [hsumEq]
      exact hsum
    have hof : (x64AddFlags32 (ofS32 a) (ofS32 b) (addResultBits a b)).of_ = false := by
      rw [x64_add_flags_of_eq]
      simp [hno]
    have hrlt : (ofS32 a + ofS32 b) % 4294967296 < 4294967296 :=
      Nat.mod_lt _ (by decide : 0 < 4294967296)
    have hsr : s32 (signExtend32Out (addResultBits a b)) = a + b := by
      unfold addResultBits signExtend32Out
      rw [s32_signextend32 _ hrlt, s32_add_mod _ _ (ofS32_lt a) (ofS32_lt b) hno,
        hsumEq]
    simp [hsum, hof, hsr]
  · have hsum' : ¬ ((-2147483648 : Int) ≤ a + b ∧ a + b ≤ 2147483647) := by
      intro h
      exact hsum h
    have hno : ¬ (-2147483648 ≤ s32 (ofS32 a) + s32 (ofS32 b) ∧
        s32 (ofS32 a) + s32 (ofS32 b) ≤ 2147483647) := by
      rw [hsumEq]
      exact hsum' 
    have hof : (x64AddFlags32 (ofS32 a) (ofS32 b) (addResultBits a b)).of_ = true := by
      rw [x64_add_flags_of_eq]
      simp [hno]
    simp [hsum, hof]

theorem a64_add_i32_refines (a b : Int) (ha : I32InRange a) (hb : I32InRange b) :
    outcomeS32 (a64AddI32Exec a b) = addI32 a b := by
  have hsa := s32_ofS32 a ha
  have hsb := s32_ofS32 b hb
  have hsumEq : s32 (ofS32 a) + s32 (ofS32 b) = a + b := by rw [hsa, hsb]
  unfold addI32 checkI32 outcomeS32
  rw [a64_add_i32_exec]
  by_cases hsum : minI32 ≤ a + b ∧ a + b ≤ maxI32
  · have hno : -2147483648 ≤ s32 (ofS32 a) + s32 (ofS32 b) ∧
        s32 (ofS32 a) + s32 (ofS32 b) ≤ 2147483647 := by
      rw [hsumEq]
      exact hsum
    have hv : (a64AddFlags32 (ofS32 a) (ofS32 b) (addResultBits a b)).v = false := by
      rw [a64_add_flags_of_eq]
      simp [hno]
    have hrlt : (ofS32 a + ofS32 b) % 4294967296 < 4294967296 :=
      Nat.mod_lt _ (by decide : 0 < 4294967296)
    have hsr : s32 (signExtend32Out (addResultBits a b)) = a + b := by
      unfold addResultBits signExtend32Out
      rw [s32_signextend32 _ hrlt, s32_add_mod _ _ (ofS32_lt a) (ofS32_lt b) hno,
        hsumEq]
    simp [hsum, hv, hsr]
  · have hsum' : ¬ ((-2147483648 : Int) ≤ a + b ∧ a + b ≤ 2147483647) := by
      intro h
      exact hsum h
    have hno : ¬ (-2147483648 ≤ s32 (ofS32 a) + s32 (ofS32 b) ∧
        s32 (ofS32 a) + s32 (ofS32 b) ≤ 2147483647) := by
      rw [hsumEq]
      exact hsum' 
    have hv : (a64AddFlags32 (ofS32 a) (ofS32 b) (addResultBits a b)).v = true := by
      rw [a64_add_flags_of_eq]
      simp [hno]
    simp [hsum, hv]

theorem overflow_sub_u_v (u v : Nat) (hu : u < 4294967296) (hv : v < 4294967296) :
    let r := (u + 4294967296 - v) % 4294967296
    ((decide (u ≥ 2147483648) != decide (v ≥ 2147483648)) &&
      (decide (r ≥ 2147483648) != decide (u ≥ 2147483648))) =
    decide (¬ ((-2147483648 : Int) ≤ s32 u - s32 v ∧
        s32 u - s32 v ≤ 2147483647)) := by
  intro r
  have hx : u + 4294967296 - v < 8589934592 := by omega
  have hrval : r = if u + 4294967296 - v < 4294967296 then
      u + 4294967296 - v else u + 4294967296 - v - 4294967296 := by
    show (u + 4294967296 - v) % 4294967296 = _
    exact mod32_val (u + 4294967296 - v) hx
  have h1 : u % 4294967296 = u := Nat.mod_eq_of_lt hu
  have h2 : v % 4294967296 = v := Nat.mod_eq_of_lt hv
  have hdu := decide_ge_eq_not_lt u 2147483648
  have hdv := decide_ge_eq_not_lt v 2147483648
  have hdr := decide_ge_eq_not_lt r 2147483648
  rw [hdu, hdv, hdr, hrval]
  unfold s32
  simp only [h1, h2]
  by_cases hu2 : u < 2147483648 <;>
    by_cases hv2 : v < 2147483648 <;>
    by_cases hs : u + 4294967296 - v < 4294967296 <;>
    by_cases hr2 : (if u + 4294967296 - v < 4294967296 then
        u + 4294967296 - v else u + 4294967296 - v - 4294967296) < 2147483648
  all_goals
    rw [Bool.eq_iff_iff]
    simp [hu2, hv2, hs, hr2, Bool.and_eq_true, Bool.not_eq_true,
      beq_iff_eq, bne_iff_ne, decide_eq_true_eq, decide_eq_false_iff_not]
    omega

theorem s32_sub_mod (u v : Nat) (hu : u < 4294967296) (hv : v < 4294967296)
    (hno : -2147483648 ≤ s32 u - s32 v ∧ s32 u - s32 v ≤ 2147483647) :
    s32 ((u + 4294967296 - v) % 4294967296) = s32 u - s32 v := by
  have hx : u + 4294967296 - v < 8589934592 := by omega
  have hrval : (u + 4294967296 - v) % 4294967296 =
      if u + 4294967296 - v < 4294967296 then
        u + 4294967296 - v else u + 4294967296 - v - 4294967296 :=
    mod32_val (u + 4294967296 - v) hx
  have hmm : ((u + 4294967296 - v) % 4294967296) % 4294967296 =
      (u + 4294967296 - v) % 4294967296 := Nat.mod_mod _ _
  unfold s32 at hno ⊢
  rw [hmm]
  simp only [Nat.mod_eq_of_lt hu, Nat.mod_eq_of_lt hv]
  rw [hrval]
  by_cases hu2 : u < 2147483648 <;>
    by_cases hv2 : v < 2147483648 <;>
    by_cases hs : u + 4294967296 - v < 4294967296
  all_goals
    simp [hu2, hv2, hs]
    omega

theorem s32_neg_mod (u : Nat) (hu : u < 4294967296)
    (hno : -2147483648 ≤ -(s32 u) ∧ -(s32 u) ≤ 2147483647) :
    s32 ((4294967296 - u) % 4294967296) = -(s32 u) := by
  have hu_le : u ≤ 4294967296 := by omega
  have hcast : ((4294967296 - u : Nat) : Int) = 4294967296 - (u : Int) :=
    Int.ofNat_sub hu_le
  by_cases h0 : u = 0
  · subst u; simp [s32]
  · have hlt : 4294967296 - u < 4294967296 := by omega
    have hmod : (4294967296 - u) % 4294967296 = 4294967296 - u :=
      Nat.mod_eq_of_lt hlt
    have humod : u % 4294967296 = u := Nat.mod_eq_of_lt hu
    rw [hmod]
    unfold s32
    rw [humod, hmod]
    by_cases hu2 : u < 2147483648
    · have hrlt : ¬ (4294967296 - u < 2147483648) := by omega
      rw [if_neg hrlt, if_pos hu2, hcast]
      omega
    · have hrlt : 4294967296 - u < 2147483648 := by
        have hne : u ≠ 2147483648 := by
          intro h
          subst u
          unfold s32 at hno
          simp at hno
        omega
      rw [if_pos hrlt, if_neg hu2, hcast]
      omega

theorem x64_sub_i32_exec (a b : Int) :
    x64SubI32Exec a b =
      if (x64SubFlags32 (ofS32 a) (ofS32 b)
          ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)).of_ then
        .trap .r0002 []
      else
        .done (signExtend32Out ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)) [] := by
  unfold x64SubI32Exec signExtend32Out
  have haM : ofS32 a % 4294967296 = ofS32 a := Nat.mod_eq_of_lt (ofS32_lt a)
  have hbM : ofS32 b % 4294967296 = ofS32 b := Nat.mod_eq_of_lt (ofS32_lt b)
  have ha64 : ofS32 a % 18446744073709551616 = ofS32 a :=
    Nat.mod_eq_of_lt (by have := ofS32_lt a; omega)
  have hb64 : ofS32 b % 18446744073709551616 = ofS32 b :=
    Nat.mod_eq_of_lt (by have := ofS32_lt b; omega)
  have hreslt : (ofS32 a + 4294967296 - ofS32 b) % 4294967296 < 4294967296 :=
    Nat.mod_lt _ (by decide)
  have hres64 : ((ofS32 a + 4294967296 - ofS32 b) % 4294967296) % 18446744073709551616 =
      (ofS32 a + 4294967296 - ofS32 b) % 4294967296 :=
    Nat.mod_eq_of_lt (by omega)
  have hsignmod :
      (if 2147483648 ≤ (ofS32 a + 4294967296 - ofS32 b) % 4294967296 then
          (ofS32 a + 4294967296 - ofS32 b) % 4294967296 + 18446744069414584320
        else (ofS32 a + 4294967296 - ofS32 b) % 4294967296) % 18446744073709551616 =
      (if 2147483648 ≤ (ofS32 a + 4294967296 - ofS32 b) % 4294967296 then
          (ofS32 a + 4294967296 - ofS32 b) % 4294967296 + 18446744069414584320
        else (ofS32 a + 4294967296 - ofS32 b) % 4294967296) := by
    apply Nat.mod_eq_of_lt
    by_cases h : 2147483648 ≤ (ofS32 a + 4294967296 - ofS32 b) % 4294967296
    · simp [h]; omega
    · simp [h]; omega
  by_cases hof : (x64SubFlags32 (ofS32 a) (ofS32 b)
      ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)).of_
  · simp [hof, Outcome.classify, runX64, x64Step, x64SubI32Bytes, decodeX64,
      isByte, parseRexByte, parseModRM3, regFromFields, x64StepInstr,
      x64State0, x64GetReg, x64SetReg, x64Low32,
      x64EvalCond, x64Branch8, x64Low64, haM, hbM, ha64, hb64, hres64, hsignmod]
  · simp [hof, Outcome.classify, runX64, x64Step, x64SubI32Bytes, decodeX64,
      isByte, parseRexByte, parseModRM3, regFromFields, x64StepInstr,
      x64State0, x64GetReg, x64SetReg, x64Low32,
      x64EvalCond, x64Branch8, x64Low64, haM, hbM, ha64, hb64, hres64, hsignmod]

theorem a64_sub_i32_exec (a b : Int) :
    a64SubI32Exec a b =
      if (a64SubFlags32 (ofS32 a) (ofS32 b)
          ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)).v then
        .trap .r0002 []
      else
        .done (signExtend32Out ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)) [] := by
  unfold a64SubI32Exec signExtend32Out
  have haM : ofS32 a % 4294967296 = ofS32 a := Nat.mod_eq_of_lt (ofS32_lt a)
  have hbM : ofS32 b % 4294967296 = ofS32 b := Nat.mod_eq_of_lt (ofS32_lt b)
  have ha64 : ofS32 a % 18446744073709551616 = ofS32 a :=
    Nat.mod_eq_of_lt (by have := ofS32_lt a; omega)
  have hb64 : ofS32 b % 18446744073709551616 = ofS32 b :=
    Nat.mod_eq_of_lt (by have := ofS32_lt b; omega)
  have hreslt : (ofS32 a + 4294967296 - ofS32 b) % 4294967296 < 4294967296 :=
    Nat.mod_lt _ (by decide)
  have hres64 : ((ofS32 a + 4294967296 - ofS32 b) % 4294967296) % 18446744073709551616 =
      (ofS32 a + 4294967296 - ofS32 b) % 4294967296 :=
    Nat.mod_eq_of_lt (by omega)
  have hresM : ((ofS32 a + 4294967296 - ofS32 b) % 4294967296) % 4294967296 =
      (ofS32 a + 4294967296 - ofS32 b) % 4294967296 := Nat.mod_mod _ _
  have hsignmod :
      (if 2147483648 ≤ (ofS32 a + 4294967296 - ofS32 b) % 4294967296 then
          (ofS32 a + 4294967296 - ofS32 b) % 4294967296 + 18446744069414584320
        else (ofS32 a + 4294967296 - ofS32 b) % 4294967296) % 18446744073709551616 =
      (if 2147483648 ≤ (ofS32 a + 4294967296 - ofS32 b) % 4294967296 then
          (ofS32 a + 4294967296 - ofS32 b) % 4294967296 + 18446744069414584320
        else (ofS32 a + 4294967296 - ofS32 b) % 4294967296) := by
    apply Nat.mod_eq_of_lt
    by_cases h : 2147483648 ≤ (ofS32 a + 4294967296 - ofS32 b) % 4294967296
    · simp [h]; omega
    · simp [h]; omega
  by_cases hv : (a64SubFlags32 (ofS32 a) (ofS32 b)
      ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)).v
  · simp [hv, Outcome.classify, runA64, runA64Reg, a64Step, a64SubI32Bytes,
      decodeA64, isByte, decodeA64Word, a64StepInstr, a64State0, a64Get,
      a64Set, a64Bits, a64EvalCond, a64BranchTarget,
      a64SignedOffset, haM, hbM, ha64, hb64, hres64, hresM, hsignmod]
  · simp [hv, Outcome.classify, runA64, runA64Reg, a64Step, a64SubI32Bytes,
      decodeA64, isByte, decodeA64Word, a64StepInstr, a64State0, a64Get,
      a64Set, a64Bits, a64EvalCond, a64BranchTarget,
      a64SignedOffset, haM, hbM, ha64, hb64, hres64, hresM, hsignmod]

theorem x64_neg_i32_exec (a : Int) :
    x64NegI32Exec a =
      if (x64NegFlags32 (ofS32 a) ((4294967296 - ofS32 a) % 4294967296)).of_ then
        .trap .r0002 []
      else
        .done (signExtend32Out ((4294967296 - ofS32 a) % 4294967296)) [] := by
  unfold x64NegI32Exec signExtend32Out
  have haM : ofS32 a % 4294967296 = ofS32 a := Nat.mod_eq_of_lt (ofS32_lt a)
  have ha64 : ofS32 a % 18446744073709551616 = ofS32 a :=
    Nat.mod_eq_of_lt (by have := ofS32_lt a; omega)
  have hreslt : (4294967296 - ofS32 a) % 4294967296 < 4294967296 :=
    Nat.mod_lt _ (by decide)
  have hres64 : ((4294967296 - ofS32 a) % 4294967296) % 18446744073709551616 =
      (4294967296 - ofS32 a) % 4294967296 :=
    Nat.mod_eq_of_lt (by omega)
  have hsignmod :
      (if 2147483648 ≤ (4294967296 - ofS32 a) % 4294967296 then
          (4294967296 - ofS32 a) % 4294967296 + 18446744069414584320
        else (4294967296 - ofS32 a) % 4294967296) % 18446744073709551616 =
      (if 2147483648 ≤ (4294967296 - ofS32 a) % 4294967296 then
          (4294967296 - ofS32 a) % 4294967296 + 18446744069414584320
        else (4294967296 - ofS32 a) % 4294967296) := by
    apply Nat.mod_eq_of_lt
    by_cases h : 2147483648 ≤ (4294967296 - ofS32 a) % 4294967296
    · simp [h]; omega
    · simp [h]; omega
  by_cases hof : (x64NegFlags32 (ofS32 a)
      ((4294967296 - ofS32 a) % 4294967296)).of_
  · simp [hof, Outcome.classify, runX64, x64Step, x64NegI32Bytes, decodeX64,
      isByte, parseRexByte, parseModRM3, regFromFields, x64StepInstr,
      x64State0, x64GetReg, x64SetReg, x64Low32,
      x64EvalCond, x64Branch8, x64Low64, haM, ha64, hres64, hsignmod]
  · simp [hof, Outcome.classify, runX64, x64Step, x64NegI32Bytes, decodeX64,
      isByte, parseRexByte, parseModRM3, regFromFields, x64StepInstr,
      x64State0, x64GetReg, x64SetReg, x64Low32,
      x64EvalCond, x64Branch8, x64Low64, haM, ha64, hres64, hsignmod]

theorem a64_neg_i32_exec (a : Int) :
    a64NegI32Exec a =
      if (a64SubFlags32 0 (ofS32 a) ((4294967296 - ofS32 a) % 4294967296)).v then
        .trap .r0002 []
      else
        .done (signExtend32Out ((4294967296 - ofS32 a) % 4294967296)) [] := by
  unfold a64NegI32Exec signExtend32Out
  have haM : ofS32 a % 4294967296 = ofS32 a := Nat.mod_eq_of_lt (ofS32_lt a)
  have ha64 : ofS32 a % 18446744073709551616 = ofS32 a :=
    Nat.mod_eq_of_lt (by have := ofS32_lt a; omega)
  have hreslt : (4294967296 - ofS32 a) % 4294967296 < 4294967296 :=
    Nat.mod_lt _ (by decide)
  have hres64 : ((4294967296 - ofS32 a) % 4294967296) % 18446744073709551616 =
      (4294967296 - ofS32 a) % 4294967296 :=
    Nat.mod_eq_of_lt (by omega)
  have hresM : ((4294967296 - ofS32 a) % 4294967296) % 4294967296 =
      (4294967296 - ofS32 a) % 4294967296 := Nat.mod_mod _ _
  have hsignmod :
      (if 2147483648 ≤ (4294967296 - ofS32 a) % 4294967296 then
          (4294967296 - ofS32 a) % 4294967296 + 18446744069414584320
        else (4294967296 - ofS32 a) % 4294967296) % 18446744073709551616 =
      (if 2147483648 ≤ (4294967296 - ofS32 a) % 4294967296 then
          (4294967296 - ofS32 a) % 4294967296 + 18446744069414584320
        else (4294967296 - ofS32 a) % 4294967296) := by
    apply Nat.mod_eq_of_lt
    by_cases h : 2147483648 ≤ (4294967296 - ofS32 a) % 4294967296
    · simp [h]; omega
    · simp [h]; omega
  by_cases hv : (a64SubFlags32 0 (ofS32 a)
      ((4294967296 - ofS32 a) % 4294967296)).v
  · simp [hv, Outcome.classify, runA64, runA64Reg, a64Step, a64NegI32Bytes,
      decodeA64, isByte, decodeA64Word, a64StepInstr, a64State0, a64Get,
      a64Set, a64Bits, a64EvalCond, a64BranchTarget,
      a64SignedOffset, haM, ha64, hres64, hresM, hsignmod]
  · simp [hv, Outcome.classify, runA64, runA64Reg, a64Step, a64NegI32Bytes,
      decodeA64, isByte, decodeA64Word, a64StepInstr, a64State0, a64Get,
      a64Set, a64Bits, a64EvalCond, a64BranchTarget,
      a64SignedOffset, haM, ha64, hres64, hresM, hsignmod]

theorem x64_sub_flags_of_eq (a b : Int) :
    (x64SubFlags32 (ofS32 a) (ofS32 b)
      ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)).of_ =
      decide (¬ ((-2147483648 : Int) ≤
        s32 (ofS32 a) - s32 (ofS32 b) ∧
        s32 (ofS32 a) - s32 (ofS32 b) ≤ 2147483647)) := by
  have haM : ofS32 a % 4294967296 = ofS32 a := Nat.mod_eq_of_lt (ofS32_lt a)
  have hbM : ofS32 b % 4294967296 = ofS32 b := Nat.mod_eq_of_lt (ofS32_lt b)
  have h := overflow_sub_u_v (ofS32 a) (ofS32 b) (ofS32_lt a) (ofS32_lt b)
  simpa [x64SubFlags32, x64Low32, x64Sign32, haM, hbM, Nat.mod_mod] using h

theorem a64_sub_flags_of_eq (a b : Int) :
    (a64SubFlags32 (ofS32 a) (ofS32 b)
      ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)).v =
      decide (¬ ((-2147483648 : Int) ≤
        s32 (ofS32 a) - s32 (ofS32 b) ∧
        s32 (ofS32 a) - s32 (ofS32 b) ≤ 2147483647)) := by
  have haM : ofS32 a % 4294967296 = ofS32 a := Nat.mod_eq_of_lt (ofS32_lt a)
  have hbM : ofS32 b % 4294967296 = ofS32 b := Nat.mod_eq_of_lt (ofS32_lt b)
  have h := overflow_sub_u_v (ofS32 a) (ofS32 b) (ofS32_lt a) (ofS32_lt b)
  simpa [a64SubFlags32, a64Sign32, haM, hbM, Nat.mod_mod] using h

theorem x64_sub_i32_refines (a b : Int) (ha : I32InRange a) (hb : I32InRange b) :
    outcomeS32 (x64SubI32Exec a b) = subI32 a b := by
  have hsa := s32_ofS32 a ha
  have hsb := s32_ofS32 b hb
  have hsumEq : s32 (ofS32 a) - s32 (ofS32 b) = a - b := by rw [hsa, hsb]
  unfold subI32 checkI32 outcomeS32
  rw [x64_sub_i32_exec]
  by_cases hsum : minI32 ≤ a - b ∧ a - b ≤ maxI32
  · have hno : -2147483648 ≤ s32 (ofS32 a) - s32 (ofS32 b) ∧
        s32 (ofS32 a) - s32 (ofS32 b) ≤ 2147483647 := by
      rw [hsumEq]; exact hsum
    have hof : (x64SubFlags32 (ofS32 a) (ofS32 b)
        ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)).of_ = false := by
      rw [x64_sub_flags_of_eq]; simp [hno]
    have hrlt : (ofS32 a + 4294967296 - ofS32 b) % 4294967296 < 4294967296 :=
      Nat.mod_lt _ (by decide)
    have hsr : s32 (signExtend32Out ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)) =
        a - b := by
      unfold signExtend32Out
      rw [s32_signextend32 _ hrlt,
        s32_sub_mod _ _ (ofS32_lt a) (ofS32_lt b) hno, hsumEq]
    simp [hsum, hof, hsr]
  · have hsum' : ¬ ((-2147483648 : Int) ≤ a - b ∧ a - b ≤ 2147483647) := by
      intro h; exact hsum h
    have hno : ¬ (-2147483648 ≤ s32 (ofS32 a) - s32 (ofS32 b) ∧
        s32 (ofS32 a) - s32 (ofS32 b) ≤ 2147483647) := by
      rw [hsumEq]; exact hsum'
    have hof : (x64SubFlags32 (ofS32 a) (ofS32 b)
        ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)).of_ = true := by
      rw [x64_sub_flags_of_eq]; simp [hno]
    simp [hsum, hof]

theorem a64_sub_i32_refines (a b : Int) (ha : I32InRange a) (hb : I32InRange b) :
    outcomeS32 (a64SubI32Exec a b) = subI32 a b := by
  have hsa := s32_ofS32 a ha
  have hsb := s32_ofS32 b hb
  have hsumEq : s32 (ofS32 a) - s32 (ofS32 b) = a - b := by rw [hsa, hsb]
  unfold subI32 checkI32 outcomeS32
  rw [a64_sub_i32_exec]
  by_cases hsum : minI32 ≤ a - b ∧ a - b ≤ maxI32
  · have hno : -2147483648 ≤ s32 (ofS32 a) - s32 (ofS32 b) ∧
        s32 (ofS32 a) - s32 (ofS32 b) ≤ 2147483647 := by
      rw [hsumEq]; exact hsum
    have hv : (a64SubFlags32 (ofS32 a) (ofS32 b)
        ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)).v = false := by
      rw [a64_sub_flags_of_eq]; simp [hno]
    have hrlt : (ofS32 a + 4294967296 - ofS32 b) % 4294967296 < 4294967296 :=
      Nat.mod_lt _ (by decide)
    have hsr : s32 (signExtend32Out ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)) =
        a - b := by
      unfold signExtend32Out
      rw [s32_signextend32 _ hrlt,
        s32_sub_mod _ _ (ofS32_lt a) (ofS32_lt b) hno, hsumEq]
    simp [hsum, hv, hsr]
  · have hsum' : ¬ ((-2147483648 : Int) ≤ a - b ∧ a - b ≤ 2147483647) := by
      intro h; exact hsum h
    have hno : ¬ (-2147483648 ≤ s32 (ofS32 a) - s32 (ofS32 b) ∧
        s32 (ofS32 a) - s32 (ofS32 b) ≤ 2147483647) := by
      rw [hsumEq]; exact hsum'
    have hv : (a64SubFlags32 (ofS32 a) (ofS32 b)
        ((ofS32 a + 4294967296 - ofS32 b) % 4294967296)).v = true := by
      rw [a64_sub_flags_of_eq]; simp [hno]
    simp [hsum, hv]

theorem neg_flag_u (u : Nat) (hu : u < 4294967296) :
    (decide (u ≥ 2147483648) &&
      decide (((4294967296 - u) % 4294967296) ≥ 2147483648)) =
      decide (u = 2147483648) := by
  by_cases h0 : u = 0
  · subst u; decide
  · have hr : (4294967296 - u) % 4294967296 = 4294967296 - u := by
      apply Nat.mod_eq_of_lt; omega
    rw [hr]
    by_cases hlo : u < 2147483648
    · have h1 : ¬ (u ≥ 2147483648) := by omega
      have h2 : (4294967296 - u ≥ 2147483648) := by omega
      have h3 : u ≠ 2147483648 := by omega
      simp [h1, h2, h3]
    · by_cases heq : u = 2147483648
      · subst u; decide
      · have h1 : u ≥ 2147483648 := by omega
        have h2 : ¬ (4294967296 - u ≥ 2147483648) := by
          omega
        have h3 : u ≠ 2147483648 := heq
        simp [h1, h2, h3]

theorem neg_flag_ofS32_eq (a : Int) :
    (x64NegFlags32 (ofS32 a) ((4294967296 - ofS32 a) % 4294967296)).of_ =
        decide (ofS32 a = 2147483648) ∧
    (a64SubFlags32 0 (ofS32 a) ((4294967296 - ofS32 a) % 4294967296)).v =
        decide (ofS32 a = 2147483648) := by
  have hM : ofS32 a % 4294967296 = ofS32 a := Nat.mod_eq_of_lt (ofS32_lt a)
  have hrlt : (4294967296 - ofS32 a) % 4294967296 < 4294967296 :=
    Nat.mod_lt _ (by decide)
  have hflag := neg_flag_u (ofS32 a) (ofS32_lt a)
  constructor
  · unfold x64NegFlags32
    simp only [x64Low32, hM]
  · have h1 : decide (((0 : Nat) % 4294967296) ≥ 2147483648) = false := by decide
    have h2 : decide (((0 : Nat) % 18446744073709551616) ≥ 9223372036854775808) = false := by decide
    have hgoal : (a64SubFlags32 0 (ofS32 a)
        ((4294967296 - ofS32 a) % 4294967296)).v =
        (decide (ofS32 a ≥ 2147483648) &&
         decide ((4294967296 - ofS32 a) % 4294967296 ≥ 2147483648)) := by
      unfold a64SubFlags32 a64Sign32
      simp only [x64Low32, hM, hrlt, Nat.mod_eq_of_lt hrlt, h1, h2]
      cases decide (ofS32 a ≥ 2147483648) <;>
        cases decide ((4294967296 - ofS32 a) % 4294967296 ≥ 2147483648) <;> rfl
    rw [hgoal, hflag]

theorem neg_i32_overflow_iff (a : Int) (ha : I32InRange a) :
    ofS32 a = 2147483648 ↔ a = minI32 := by
  have hlow := ofS32_low a ha
  simp only [I32InRange, minI32, maxI32] at ha ⊢
  by_cases hneg : a < 0
  · rw [hlow, if_pos hneg]
    constructor
    · intro h
      have hcast : ((Int.toNat (a + 4294967296) : Nat) : Int) =
          a + 4294967296 := Int.toNat_of_nonneg (by omega)
      omega
    · intro h
      subst a
      decide
  · rw [hlow, if_neg hneg]
    have hnon : 0 ≤ a := by omega
    have hcast : ((Int.toNat a : Nat) : Int) = a := Int.toNat_of_nonneg hnon
    constructor <;> intro h <;> omega

theorem decide_ofS32_min (a : Int) (ha : I32InRange a) :
    decide (ofS32 a = 2147483648) = decide (a = minI32) := by
  by_cases h : a = minI32
  · have h1 : ofS32 a = 2147483648 := (neg_i32_overflow_iff a ha).2 h
    show decide (ofS32 a = 2147483648) = decide (a = minI32)
    rw [h1, h]
    simp
  · have h1 : ofS32 a ≠ 2147483648 := fun he => h ((neg_i32_overflow_iff a ha).1 he)
    simp [h, h1]

theorem minI32_value : minI32 = -2147483648 := by decide
theorem maxI32_value : maxI32 = 2147483647 := by decide

theorem x64_neg_i32_refines (a : Int) (ha : I32InRange a) :
    outcomeS32 (x64NegI32Exec a) = negI32 a := by
  unfold negI32 checkI32 outcomeS32
  rw [x64_neg_i32_exec]
  unfold I32InRange at ha
  rw [minI32_value, maxI32_value] at ha
  have hflag : (x64NegFlags32 (ofS32 a)
      ((4294967296 - ofS32 a) % 4294967296)).of_ =
      decide (a = -2147483648) := by
    rw [(neg_flag_ofS32_eq a).1, decide_ofS32_min a (by
      unfold I32InRange; rw [minI32_value, maxI32_value]; exact ha), minI32_value]
  have hsa := s32_ofS32 a ha
  by_cases hmin : a = -2147483648
  · have hf : (x64NegFlags32 (ofS32 a)
        ((4294967296 - ofS32 a) % 4294967296)).of_ = true := by
      rw [hflag]; simp [hmin]
    have hr : ¬ (minI32 ≤ -a ∧ -a ≤ maxI32) := by
      rw [minI32_value, maxI32_value]; omega
    simp [hf, hr]
  · have hf : (x64NegFlags32 (ofS32 a)
        ((4294967296 - ofS32 a) % 4294967296)).of_ = false := by
      rw [hflag]; simp [hmin]
    have hno : -2147483648 ≤ -(s32 (ofS32 a)) ∧
        -(s32 (ofS32 a)) ≤ 2147483647 := by
      rw [hsa]; omega
    have hrlt : (4294967296 - ofS32 a) % 4294967296 < 4294967296 :=
      Nat.mod_lt _ (by decide)
    have hsr : s32 (signExtend32Out
        ((4294967296 - ofS32 a) % 4294967296)) = -a := by
      unfold signExtend32Out
      rw [s32_signextend32 _ hrlt, s32_neg_mod _ (ofS32_lt a) hno, hsa]
    have hr : minI32 ≤ -a ∧ -a ≤ maxI32 := by
      rw [minI32_value, maxI32_value]; omega
    simp [hf, hsr, hr]

theorem a64_neg_i32_refines (a : Int) (ha : I32InRange a) :
    outcomeS32 (a64NegI32Exec a) = negI32 a := by
  unfold negI32 checkI32 outcomeS32
  rw [a64_neg_i32_exec]
  unfold I32InRange at ha
  rw [minI32_value, maxI32_value] at ha
  have hflag : (a64SubFlags32 0 (ofS32 a)
      ((4294967296 - ofS32 a) % 4294967296)).v =
      decide (a = -2147483648) := by
    rw [(neg_flag_ofS32_eq a).2, decide_ofS32_min a (by
      unfold I32InRange; rw [minI32_value, maxI32_value]; exact ha), minI32_value]
  have hsa := s32_ofS32 a ha
  by_cases hmin : a = -2147483648
  · have hf : (a64SubFlags32 0 (ofS32 a)
        ((4294967296 - ofS32 a) % 4294967296)).v = true := by
      rw [hflag]; simp [hmin]
    have hr : ¬ (minI32 ≤ -a ∧ -a ≤ maxI32) := by
      rw [minI32_value, maxI32_value]; omega
    simp [hf, hr]
  · have hf : (a64SubFlags32 0 (ofS32 a)
        ((4294967296 - ofS32 a) % 4294967296)).v = false := by
      rw [hflag]; simp [hmin]
    have hno : -2147483648 ≤ -(s32 (ofS32 a)) ∧
        -(s32 (ofS32 a)) ≤ 2147483647 := by
      rw [hsa]; omega
    have hrlt : (4294967296 - ofS32 a) % 4294967296 < 4294967296 :=
      Nat.mod_lt _ (by decide)
    have hsr : s32 (signExtend32Out
        ((4294967296 - ofS32 a) % 4294967296)) = -a := by
      unfold signExtend32Out
      rw [s32_signextend32 _ hrlt, s32_neg_mod _ (ofS32_lt a) hno, hsa]
    have hr : minI32 ≤ -a ∧ -a ≤ maxI32 := by
      rw [minI32_value, maxI32_value]; omega
    simp [hf, hsr, hr]

theorem runtimeAbi_version_refines :
    abiVersion = 6 ∧ x64AbiVersionExec = .done 6 [] ∧
    a64AbiVersionExec = .done 6 [] := by
  refine ⟨rfl, ?_, ?_⟩
  · simp [x64AbiVersionExec, x64AbiVersionBytes, Outcome.classify, runX64,
      x64Step, decodeX64, isByte, parseRexByte, parseModRM3, regFromFields,
      x64StepInstr, x64State0, x64GetReg, x64SetReg, little32, x64Low32,
      x64Low64]
  · simp [a64AbiVersionExec, a64AbiVersionBytes, Outcome.classify,
      runA64, runA64Reg, a64Step, decodeA64, isByte, decodeA64Word,
      a64StepInstr, a64State0, a64Get, a64Set, a64Bits]

theorem a64_assert_refines (v : Nat) :
    (a64AssertExec v).classify = runtimeAssert (decide (v % 256 ≠ 0)) := by
  unfold a64AssertExec runtimeAssert
  have hsmall : v % 256 % 18446744073709551616 % 4294967296 = v % 256 := by
    have h1 : v % 256 < 256 := Nat.mod_lt v (by decide)
    have hin : v % 256 % 18446744073709551616 = v % 256 :=
      Nat.mod_eq_of_lt (by omega)
    rw [hin]
    exact Nat.mod_eq_of_lt (by omega)
  by_cases h : v % 256 = 0
  · simp [h, hsmall, a64AssertBytes, Outcome.classify, runA64, runA64Reg, a64Step,
      decodeA64, isByte, decodeA64Word, a64StepInstr, a64State0, a64Get, a64Set,
      a64Bits, a64EvalCond, a64BranchTarget, a64SignedOffset]
  · simp [h, hsmall, a64AssertBytes, Outcome.classify, runA64, runA64Reg, a64Step,
      decodeA64, isByte, decodeA64Word, a64StepInstr, a64State0, a64Get, a64Set,
      a64Bits, a64EvalCond, a64BranchTarget, a64SignedOffset]

theorem x64_futex_wake_refines (addr count : Nat) :
    x64FutexWakeExec addr count = .done 202 [202] ∧
    syscallNumber .x86_64 .futex = some 202 := by
  constructor
  · simp [x64FutexWakeExec, x64FutexWakeBytes, Outcome.classify, runX64,
      x64Step, decodeX64, isByte, parseRexByte, parseModRM3, regFromFields,
      x64StepInstr, x64State0, x64GetReg, x64SetReg, little32, x64Low32,
      x64Low64, x64LogicFlags32]
  · rfl

theorem a64_futex_wake_refines (addr count : Nat) :
    a64FutexWakeExec addr count = .done addr [98] ∧
    syscallNumber .arm64 .futex = some 98 := by
  constructor
  · simp [a64FutexWakeExec, a64FutexWakeBytes, Outcome.classify, runA64,
      runA64Reg, a64Step, decodeA64, isByte, decodeA64Word, a64StepInstr,
      a64State0, a64Get, a64Set, a64Bits]
  · rfl

theorem nat_or_comm (a b : Nat) : a ||| b = b ||| a := by
  apply Nat.eq_of_testBit_eq
  intro i
  simp [Nat.testBit_or, Bool.or_comm]

theorem nat_or_shift_add (x a k : Nat) (hx : x < 2 ^ k) :
    x ||| (a * 2 ^ k) = x + a * 2 ^ k := by
  have h := Nat.mul_add_lt_is_or (i := k) hx a
  rw [Nat.mul_comm (2 ^ k) a] at h
  rw [nat_or_comm x (a * 2 ^ k), ← h]
  omega

theorem sub_one_mod64 (x : Nat) (h1 : 1 ≤ x) (hlt : x < 18446744073709551616) :
    (x + 18446744073709551616 - 1) % 18446744073709551616 = x - 1 := by
  have hv : x + 18446744073709551616 - 1 =
      (x - 1) + 18446744073709551616 := by omega
  rw [hv, Nat.add_mod_right, Nat.mod_eq_of_lt (by omega)]

theorem a64_handle_decode_refines (token : Nat) :
    a64HandleDecodeExec token = .done (decodeSlotRaw token) [] := by
  unfold a64HandleDecodeExec decodeSlotRaw handleBaseSlots handleExtShift
    handleExt2Shift
  simp [runA64Reg, a64Step, a64HandleDecodeBytes, a64StepInstr,
    decodeA64, isByte, decodeA64Word, a64State0, a64Get, a64Set, a64Bits]
  simp only [show (4096 : Nat) = 2 ^ 12 by decide,
    show (65536 : Nat) = 2 ^ 16 by decide,
    show (8796093022208 : Nat) = 2 ^ 43 by decide,
    show (140737488355328 : Nat) = 2 ^ 47 by decide,
    show (18446744073709551616 : Nat) = 2 ^ 64 by decide]
  have hA : token % 2 ^ 12 < 2 ^ 12 := Nat.mod_lt _ (by decide)
  have ha : (token / 2 ^ 43) % 16 < 16 := Nat.mod_lt _ (by decide)
  have ha2 : (token / 2 ^ 47) % 16 < 16 := Nat.mod_lt _ (by decide)
  have hA64 : token % 2 ^ 12 < 2 ^ 64 := by
    have : (2 ^ 12 : Nat) < 2 ^ 64 := by decide
    omega
  have ha64 : (token / 2 ^ 43) % 16 < 2 ^ 64 := by
    have : (16 : Nat) < 2 ^ 64 := by decide
    omega
  have _hB : (token / 2 ^ 43) % 16 * 2 ^ 12 < 2 ^ 16 := by
    have hle : (token / 2 ^ 43) % 16 ≤ 15 := by omega
    have _hm : (token / 2 ^ 43) % 16 * 2 ^ 12 ≤ 15 * 2 ^ 12 :=
      Nat.mul_le_mul_right _ hle
    have : (15 * 2 ^ 12 : Nat) < 2 ^ 16 := by decide
    omega
  have hB64 : (token / 2 ^ 43) % 16 * 2 ^ 12 < 2 ^ 64 := by
    have : (2 ^ 16 : Nat) < 2 ^ 64 := by decide
    omega
  have hAB : token % 2 ^ 12 + (token / 2 ^ 43) % 16 * 2 ^ 12 < 2 ^ 16 := by
    omega
  have ha2_64 : (token / 2 ^ 47) % 16 < 2 ^ 64 := by
    have : (16 : Nat) < 2 ^ 64 := by decide
    omega
  have _hC : (token / 2 ^ 47) % 16 * 2 ^ 16 < 2 ^ 20 := by
    have hle : (token / 2 ^ 47) % 16 ≤ 15 := by omega
    have _hm2 : (token / 2 ^ 47) % 16 * 2 ^ 16 ≤ 15 * 2 ^ 16 :=
      Nat.mul_le_mul_right _ hle
    have : (15 * 2 ^ 16 : Nat) < 2 ^ 20 := by decide
    omega
  have hC64 : (token / 2 ^ 47) % 16 * 2 ^ 16 < 2 ^ 64 := by
    have : (2 ^ 20 : Nat) < 2 ^ 64 := by decide
    omega
  have hmodA : token % 2 ^ 12 % 2 ^ 64 = token % 2 ^ 12 := Nat.mod_eq_of_lt hA64
  have hmoda : (token / 2 ^ 43) % 16 % 2 ^ 64 = (token / 2 ^ 43) % 16 :=
    Nat.mod_eq_of_lt ha64
  have hmodB : (token / 2 ^ 43) % 16 * 2 ^ 12 % 2 ^ 64 =
      (token / 2 ^ 43) % 16 * 2 ^ 12 := Nat.mod_eq_of_lt hB64
  have hmoda2 : (token / 2 ^ 47) % 16 % 2 ^ 64 = (token / 2 ^ 47) % 16 :=
    Nat.mod_eq_of_lt ha2_64
  have hmodC : (token / 2 ^ 47) % 16 * 2 ^ 16 % 2 ^ 64 =
      (token / 2 ^ 47) % 16 * 2 ^ 16 := Nat.mod_eq_of_lt hC64
  simp only [hmodA, hmoda, hmodB, hmoda2, hmodC]
  have hABmod : (token % 2 ^ 12 ||| (token / 2 ^ 43) % 16 * 2 ^ 12) % 2 ^ 64 =
      token % 2 ^ 12 ||| (token / 2 ^ 43) % 16 * 2 ^ 12 := by
    apply Nat.mod_eq_of_lt
    apply Nat.or_lt_two_pow
    · have _h : (2 ^ 12 : Nat) < 2 ^ 64 := by decide
      omega
    · have _h : (2 ^ 16 : Nat) < 2 ^ 64 := by decide
      omega
  have hABCmod : ((token % 2 ^ 12 ||| (token / 2 ^ 43) % 16 * 2 ^ 12) |||
      (token / 2 ^ 47) % 16 * 2 ^ 16) % 2 ^ 64 =
      (token % 2 ^ 12 ||| (token / 2 ^ 43) % 16 * 2 ^ 12) |||
        (token / 2 ^ 47) % 16 * 2 ^ 16 := by
    apply Nat.mod_eq_of_lt
    apply Nat.or_lt_two_pow
    · apply Nat.or_lt_two_pow
      · have _h : (2 ^ 12 : Nat) < 2 ^ 64 := by decide
        omega
      · have _h : (2 ^ 16 : Nat) < 2 ^ 64 := by decide
        omega
    · have _h : (2 ^ 20 : Nat) < 2 ^ 64 := by decide
      omega
  rw [hABmod, hABCmod]
  rw [nat_or_shift_add (token % 2 ^ 12) ((token / 2 ^ 43) % 16) 12 hA]
  rw [nat_or_shift_add _ ((token / 2 ^ 47) % 16) 16 hAB]

theorem a64_sizeclass_refines (capacity k : Nat) (h : sizeClass capacity = some k) :
    a64SizeClassExec capacity = .done k [] := by
  unfold sizeClass heapAlignment heapMaxSmall at h
  by_cases hc : 16 ≤ capacity ∧ capacity ≤ 4096 ∧ capacity % 16 = 0
  · rw [if_pos hc] at h
    have hk : k = capacity / 16 - 1 := by
      have := Option.some.inj h
      exact this.symm
    subst k
    have hdiv : capacity / 16 < 2 ^ 60 := by
      have hle : capacity / 16 ≤ 256 := by omega
      have hlt : (256 : Nat) < 2 ^ 60 := by decide
      exact Nat.lt_of_le_of_lt hle hlt
    unfold a64SizeClassExec
    simp [runA64Reg, a64Step, a64SizeClassBytes, a64StepInstr,
      decodeA64, isByte, decodeA64Word, a64State0, a64Get, a64Set, a64Bits]
    have hpow60 : (2 ^ 60 : Nat) = 1152921504606846976 := by decide
    have hpow64 : (2 ^ 64 : Nat) = 18446744073709551616 := by decide
    have hdiv2 : capacity / 16 % 1152921504606846976 = capacity / 16 := by
      rw [← hpow60]
      exact Nat.mod_eq_of_lt hdiv
    simp only [hdiv2, hpow64, show (18446744073709551616 - 1 : Nat) =
      18446744073709551615 by decide]
    rw [show capacity / 16 + 18446744073709551615 =
        capacity / 16 + 18446744073709551616 - 1 by omega]
    rw [sub_one_mod64 (capacity / 16) (by omega) (by omega)]
  · rw [if_neg hc] at h
    cases h

#guard outcomeS32 (x64AddI32Exec 2 3) == .ok 5
#guard outcomeS32 (x64AddI32Exec 2147483647 1) == .trap .r0002
#guard outcomeS32 (x64AddI32Exec (-2147483648) (-1)) == .trap .r0002
#guard outcomeS32 (a64AddI32Exec 2 3) == .ok 5
#guard outcomeS32 (a64AddI32Exec (-5) 2) == .ok (-3)
#guard (x64BoundsExec 3 5).classify == .ok ()
#guard (a64BoundsExec 5 5).classify == .trap .r0001
#guard (x64AssertExec 0).classify == .fatal "assertion failed"
#guard (x64AssertExec 1).classify == .ok ()
#guard x64StrLenExec 42 == .done 42 []
#guard a64StrLenExec 42 == .done 42 []
#guard a64HandleDecodeExec 1234567890123 ==
  .done (decodeSlotRaw 1234567890123) []
#guard a64SizeClassExec 48 == .done 2 []
#guard outcomeS32 (x64SubI32Exec 2 3) == .ok (-1)
#guard outcomeS32 (x64SubI32Exec (-2147483648) 1) == .trap .r0002
#guard outcomeS32 (a64SubI32Exec 2 3) == .ok (-1)
#guard outcomeS32 (a64SubI32Exec 2147483647 (-1)) == .trap .r0002
#guard outcomeS32 (x64NegI32Exec 5) == .ok (-5)
#guard outcomeS32 (x64NegI32Exec (-2147483648)) == .trap .r0002
#guard outcomeS32 (a64NegI32Exec 5) == .ok (-5)
#guard outcomeS32 (a64NegI32Exec (-2147483648)) == .trap .r0002
#guard (a64AssertExec 0).classify == .fatal "assertion failed"
#guard (a64AssertExec 1).classify == .ok ()
#guard (a64AssertExec 256).classify == .fatal "assertion failed"
#guard x64AbiVersionExec == .done 6 []
#guard a64AbiVersionExec == .done 6 []
#guard x64FutexWakeExec 4096 3 == .done 202 [202]
#guard a64FutexWakeExec 4096 3 == .done 4096 [98]

end Lore.RuntimeAbiRefinement
