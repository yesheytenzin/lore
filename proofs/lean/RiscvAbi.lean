import Abi

/-!
# RISC-V LP64/LP64D psABI argument and return model

This module formalises a deliberately small, executable subset of the RISC-V
LP64D and LP64 psABI:

* Argument registers `a0`–`a7` (`x10`–`x17`) and, for LP64D, floating-point
  argument registers `fa0`–`fa7` (`f10`–`f17`).  In LP64 (soft-float) an
  `f64` scalar is passed in an integer argument register.
* Return registers `a0`/`a1` for integer and small aggregate returns,
  `fa0`/`fa1` for LP64D floating-point returns, and the hidden return pointer
  in `a0` for aggregates larger than 16 bytes.
* Scalar integers of size 1, 2, 4, or 8 bytes; `f64` (8 bytes); and simple
  aggregates.  Aggregates of size `<= 8` occupy one integer argument register,
  aggregates of size `9..16` occupy two consecutive integer registers, and
  aggregates larger than 16 bytes are passed by reference (one integer pointer
  register).  Aggregates are not analysed for homogeneous floating-point
  fields (HFAs) in this subset, and aggregate alignment is restricted to
  `1..8`; an aggregate with alignment greater than 8 is rejected rather than
  guessed.  These restrictions and the absence of variadic/vector/
  floating-point-aggregate classification are documented limitations.
* The stack is 16-byte aligned.  Arguments that do not fit in their register
  bank are placed on the stack in order, aligned to `max 8 alignment`, padded
  to an 8-byte multiple, with the final argument frame size rounded up to 16.
* All size/offset arithmetic uses the overflow-checked helpers from
  `Abi.lean` (`checkedAdd`, `alignUp`), returning `none` on overflow rather
  than wrapping.
-/

namespace Lore.RiscvAbi

open Lore.Backend.Abi (u64Max checkedAdd alignUp)

theorem checkedAdd_bounded {a b result : Nat}
    (h : checkedAdd a b = some result) :
    result = a + b ∧ result ≤ u64Max :=
  Lore.Backend.Abi.checkedAdd_result_bounded h

theorem alignUp_bounded {value alignment result : Nat} (hv : value ≤ u64Max)
    (h : alignUp value alignment = some result) : result ≤ u64Max := by
  unfold alignUp at h
  by_cases ha : alignment ≤ 1
  · simp [ha] at h
    subst h
    exact hv
  · simp [ha] at h
    by_cases hrem : value % alignment = 0
    · simp [hrem] at h
      subst h
      exact hv
    · simp [hrem] at h
      exact (checkedAdd_bounded h).2

theorem alignUp_ge {value alignment result : Nat}
    (h : alignUp value alignment = some result) : value ≤ result := by
  unfold alignUp at h
  by_cases ha : alignment ≤ 1
  · simp [ha] at h
    subst h
    exact Nat.le_refl _
  · simp [ha] at h
    by_cases hrem : value % alignment = 0
    · simp [hrem] at h
      subst h
      exact Nat.le_refl _
    · simp [hrem] at h
      have hr := (checkedAdd_bounded h).1
      omega

theorem alignUp_aligned {value alignment result : Nat}
    (ha : 0 < alignment) (h : alignUp value alignment = some result) :
    result % alignment = 0 := by
  unfold alignUp at h
  by_cases hle : alignment ≤ 1
  · have ha1 : alignment = 1 := by omega
    simp [hle] at h
    subst h
    rw [ha1]
    exact Nat.mod_one value
  · simp [hle] at h
    by_cases hrem : value % alignment = 0
    · simp [hrem] at h
      subst h
      exact hrem
    · simp [hrem] at h
      have hr := (checkedAdd_bounded h).1
      have hlt := Nat.mod_lt value ha
      have hdiv : value = alignment * (value / alignment) + value % alignment :=
        (Nat.div_add_mod value alignment).symm
      have hmul : alignment * (value / alignment + 1) =
          alignment * (value / alignment) + alignment := by
        rw [Nat.mul_add, Nat.mul_one]
      have hresult : result = alignment * (value / alignment + 1) := by
        rw [hmul]
        omega
      rw [hresult]
      exact Nat.mul_mod_right alignment (value / alignment + 1)

/-! ## Register names -/

inductive Abi where
  | lp64
  | lp64d
  deriving DecidableEq, Repr

/-- RISC-V integer argument registers `a0`–`a7` = `x10`–`x17`. -/
inductive IntArgReg where
  | a0 | a1 | a2 | a3 | a4 | a5 | a6 | a7
  deriving DecidableEq, Repr

def IntArgReg.index : IntArgReg → Nat
  | .a0 => 0
  | .a1 => 1
  | .a2 => 2
  | .a3 => 3
  | .a4 => 4
  | .a5 => 5
  | .a6 => 6
  | .a7 => 7

def IntArgReg.xreg (r : IntArgReg) : Nat := 10 + r.index

theorem IntArgReg.xreg_bounds (r : IntArgReg) :
    10 ≤ r.xreg ∧ r.xreg < 18 := by
  cases r <;> decide

theorem IntArgReg.xreg_injective {r s : IntArgReg} (h : r.xreg = s.xreg) : r = s := by
  cases r <;> cases s <;> simp [IntArgReg.xreg, IntArgReg.index] at h ⊢

def intArgRegAt (i : Nat) : Option IntArgReg :=
  match i with
  | 0 => some .a0
  | 1 => some .a1
  | 2 => some .a2
  | 3 => some .a3
  | 4 => some .a4
  | 5 => some .a5
  | 6 => some .a6
  | 7 => some .a7
  | _ => none

theorem intArgRegAt_index (r : IntArgReg) : intArgRegAt r.index = some r := by
  cases r <;> decide

theorem intArgRegAt_none_of_ge {i : Nat} (h : 8 ≤ i) : intArgRegAt i = none := by
  unfold intArgRegAt
  split <;> simp_all <;> omega

/-- RISC-V floating-point argument registers `fa0`–`fa7` = `f10`–`f17`. -/
inductive FpArgReg where
  | fa0 | fa1 | fa2 | fa3 | fa4 | fa5 | fa6 | fa7
  deriving DecidableEq, Repr

def FpArgReg.index : FpArgReg → Nat
  | .fa0 => 0
  | .fa1 => 1
  | .fa2 => 2
  | .fa3 => 3
  | .fa4 => 4
  | .fa5 => 5
  | .fa6 => 6
  | .fa7 => 7

def FpArgReg.freg (r : FpArgReg) : Nat := 10 + r.index

theorem FpArgReg.freg_bounds (r : FpArgReg) :
    10 ≤ r.freg ∧ r.freg < 18 := by
  cases r <;> decide

theorem FpArgReg.freg_injective {r s : FpArgReg} (h : r.freg = s.freg) : r = s := by
  cases r <;> cases s <;> simp [FpArgReg.freg, FpArgReg.index] at h ⊢

def fpArgRegAt (i : Nat) : Option FpArgReg :=
  match i with
  | 0 => some .fa0
  | 1 => some .fa1
  | 2 => some .fa2
  | 3 => some .fa3
  | 4 => some .fa4
  | 5 => some .fa5
  | 6 => some .fa6
  | 7 => some .fa7
  | _ => none

theorem fpArgRegAt_index (r : FpArgReg) : fpArgRegAt r.index = some r := by
  cases r <;> decide

theorem fpArgRegAt_none_of_ge {i : Nat} (h : 8 ≤ i) : fpArgRegAt i = none := by
  unfold fpArgRegAt
  split <;> simp_all <;> omega

/-! ## Type classification -/

inductive ArgType where
  | integer (size : Nat)
  | f64
  | aggregate (size : Nat) (alignment : Nat)
  deriving DecidableEq, Repr

inductive RegBank where
  | integer
  | fp
  deriving DecidableEq, Repr

structure Classified where
  bank : RegBank
  regs : Nat
  size : Nat
  alignment : Nat
  byRef : Bool
  deriving DecidableEq, Repr

def validIntegerScalarSize (size : Nat) : Bool :=
  size == 1 || size == 2 || size == 4 || size == 8

theorem validIntegerScalarSize_pos {size : Nat}
    (h : validIntegerScalarSize size = true) : 0 < size := by
  unfold validIntegerScalarSize at h
  simp at h
  omega

theorem validIntegerScalarSize_le_eight {size : Nat}
    (h : validIntegerScalarSize size = true) : size ≤ 8 := by
  unfold validIntegerScalarSize at h
  simp at h
  omega

def validAggregateAlignment (alignment : Nat) : Bool :=
  1 ≤ alignment && alignment ≤ 8

/-- Classify one argument under LP64 or LP64D.  Returns `none` for invalid
scalar sizes, empty aggregates, or aggregate alignment outside `1..8`. -/
def classifyArg (abi : Abi) (ty : ArgType) : Option Classified :=
  match ty with
  | .integer size =>
    if validIntegerScalarSize size then
      some { bank := .integer, regs := 1, size := size,
             alignment := size, byRef := false }
    else none
  | .f64 =>
    match abi with
    | .lp64d =>
      some { bank := .fp, regs := 1, size := 8, alignment := 8, byRef := false }
    | .lp64 =>
      some { bank := .integer, regs := 1, size := 8, alignment := 8, byRef := false }
  | .aggregate size alignment =>
    if size == 0 || !validAggregateAlignment alignment then none
    else if size ≤ 8 then
      some { bank := .integer, regs := 1, size := size,
             alignment := alignment, byRef := false }
    else if size ≤ 16 then
      some { bank := .integer, regs := 2, size := size,
             alignment := alignment, byRef := false }
    else
      some { bank := .integer, regs := 1, size := 8, alignment := 8, byRef := true }

theorem classifyArg_size_pos {abi ty c}
    (h : classifyArg abi ty = some c) : 0 < c.size := by
  cases ty with
  | integer size =>
    unfold classifyArg at h
    cases hv : validIntegerScalarSize size with
    | false => simp [hv] at h
    | true =>
      simp only [hv, if_true, Option.some.injEq] at h
      subst h
      exact validIntegerScalarSize_pos hv
  | f64 =>
    cases abi <;> simp [classifyArg] at h <;> (subst h; simp)
  | aggregate size alignment =>
    unfold classifyArg at h
    cases hb : (size == 0 || !validAggregateAlignment alignment) with
    | true => simp [hb] at h
    | false =>
      simp only [hb, Bool.false_eq_true, if_false] at h
      have hsize : size ≠ 0 := by
        intro hz; subst hz; simp at hb
      by_cases h8 : size ≤ 8
      · simp only [h8, if_true, Option.some.injEq] at h
        subst h
        exact Nat.pos_of_ne_zero hsize
      · simp only [h8, if_false] at h
        by_cases h16 : size ≤ 16
        · simp only [h16, if_true, Option.some.injEq] at h
          subst h
          exact Nat.pos_of_ne_zero hsize
        · simp only [h16, if_false, Option.some.injEq] at h
          subst h
          decide

theorem classifyArg_regs_le_two {abi ty c}
    (h : classifyArg abi ty = some c) : c.regs ≤ 2 := by
  cases ty with
  | integer size =>
    unfold classifyArg at h
    cases hv : validIntegerScalarSize size with
    | false => simp [hv] at h
    | true =>
      simp only [hv, if_true, Option.some.injEq] at h
      subst h; simp
  | f64 =>
    cases abi <;> simp [classifyArg] at h <;> (subst h; simp)
  | aggregate size alignment =>
    unfold classifyArg at h
    cases hb : (size == 0 || !validAggregateAlignment alignment) with
    | true => simp [hb] at h
    | false =>
      simp only [hb, Bool.false_eq_true, if_false] at h
      by_cases h8 : size ≤ 8
      · simp only [h8, if_true, Option.some.injEq] at h
        subst h; simp
      · simp only [h8, if_false] at h
        by_cases h16 : size ≤ 16
        · simp only [h16, if_true, Option.some.injEq] at h
          subst h; simp
        · simp only [h16, if_false, Option.some.injEq] at h
          subst h; simp

theorem classifyArg_alignment_le_eight {abi ty c}
    (h : classifyArg abi ty = some c) : c.alignment ≤ 8 := by
  cases ty with
  | integer size =>
    unfold classifyArg at h
    cases hv : validIntegerScalarSize size with
    | false => simp [hv] at h
    | true =>
      simp only [hv, if_true, Option.some.injEq] at h
      subst h
      exact validIntegerScalarSize_le_eight hv
  | f64 =>
    cases abi <;> simp [classifyArg] at h <;> (subst h; simp)
  | aggregate size alignment =>
    unfold classifyArg at h
    cases hb : (size == 0 || !validAggregateAlignment alignment) with
    | true => simp [hb] at h
    | false =>
      simp only [hb, Bool.false_eq_true, if_false] at h
      have halign : alignment ≤ 8 := by
        simp [validAggregateAlignment] at hb
        omega
      by_cases h8 : size ≤ 8
      · simp only [h8, if_true, Option.some.injEq] at h
        subst h; exact halign
      · simp only [h8, if_false] at h
        by_cases h16 : size ≤ 16
        · simp only [h16, if_true, Option.some.injEq] at h
          subst h; exact halign
        · simp only [h16, if_false, Option.some.injEq] at h
          subst h; simp

/-! ### Classification boundary theorems -/

theorem classify_f64_lp64d :
    classifyArg .lp64d .f64 =
      some { bank := .fp, regs := 1, size := 8, alignment := 8, byRef := false } := by
  decide

theorem classify_f64_lp64 :
    classifyArg .lp64 .f64 =
      some { bank := .integer, regs := 1, size := 8, alignment := 8, byRef := false } := by
  decide

theorem classify_aggregate_8_one_reg :
    classifyArg .lp64d (.aggregate 8 8) =
      some { bank := .integer, regs := 1, size := 8, alignment := 8, byRef := false } := by
  decide

theorem classify_aggregate_9_two_regs :
    classifyArg .lp64d (.aggregate 9 8) =
      some { bank := .integer, regs := 2, size := 9, alignment := 8, byRef := false } := by
  decide

theorem classify_aggregate_16_two_regs :
    classifyArg .lp64d (.aggregate 16 8) =
      some { bank := .integer, regs := 2, size := 16, alignment := 8, byRef := false } := by
  decide

theorem classify_aggregate_17_by_ref :
    classifyArg .lp64d (.aggregate 17 8) =
      some { bank := .integer, regs := 1, size := 8, alignment := 8, byRef := true } := by
  decide

theorem classify_aggregate_zero_rejected :
    classifyArg .lp64d (.aggregate 0 8) = none := by
  decide

theorem classify_aggregate_align16_rejected :
    classifyArg .lp64d (.aggregate 16 16) = none := by
  decide

theorem classify_integer_size3_rejected :
    classifyArg .lp64d (.integer 3) = none := by
  decide

/-! ## Return value classification -/

structure ReturnClass where
  intRegs : Nat
  fpRegs : Nat
  indirect : Bool
  size : Nat
  alignment : Nat
  deriving DecidableEq, Repr

def classifyReturn (abi : Abi) (ty : ArgType) : Option ReturnClass :=
  match ty with
  | .integer size =>
    if validIntegerScalarSize size then
      some { intRegs := 1, fpRegs := 0, indirect := false,
             size := size, alignment := size }
    else none
  | .f64 =>
    match abi with
    | .lp64d =>
      some { intRegs := 0, fpRegs := 1, indirect := false,
             size := 8, alignment := 8 }
    | .lp64 =>
      some { intRegs := 1, fpRegs := 0, indirect := false,
             size := 8, alignment := 8 }
  | .aggregate size alignment =>
    if size == 0 || !validAggregateAlignment alignment then none
    else if size ≤ 8 then
      some { intRegs := 1, fpRegs := 0, indirect := false,
             size := size, alignment := alignment }
    else if size ≤ 16 then
      some { intRegs := 2, fpRegs := 0, indirect := false,
             size := size, alignment := alignment }
    else
      some { intRegs := 1, fpRegs := 0, indirect := true,
             size := size, alignment := alignment }

def returnIntRegAt (i : Nat) : Option IntArgReg := intArgRegAt i

def returnFpRegAt (i : Nat) : Option FpArgReg := fpArgRegAt i

theorem classifyReturn_intRegs_le_two {abi ty c}
    (h : classifyReturn abi ty = some c) : c.intRegs ≤ 2 := by
  cases ty with
  | integer size =>
    unfold classifyReturn at h
    cases hv : validIntegerScalarSize size with
    | false => simp [hv] at h
    | true =>
      simp only [hv, if_true, Option.some.injEq] at h
      subst h; simp
  | f64 =>
    cases abi <;> simp [classifyReturn] at h <;> (subst h; simp)
  | aggregate size alignment =>
    unfold classifyReturn at h
    cases hb : (size == 0 || !validAggregateAlignment alignment) with
    | true => simp [hb] at h
    | false =>
      simp only [hb, Bool.false_eq_true, if_false] at h
      by_cases h8 : size ≤ 8
      · simp only [h8, if_true, Option.some.injEq] at h
        subst h; simp
      · simp only [h8, if_false] at h
        by_cases h16 : size ≤ 16
        · simp only [h16, if_true, Option.some.injEq] at h
          subst h; simp
        · simp only [h16, if_false, Option.some.injEq] at h
          subst h; simp

theorem classifyReturn_fpRegs_le_one {abi ty c}
    (h : classifyReturn abi ty = some c) : c.fpRegs ≤ 1 := by
  cases ty with
  | integer size =>
    unfold classifyReturn at h
    cases hv : validIntegerScalarSize size with
    | false => simp [hv] at h
    | true =>
      simp only [hv, if_true, Option.some.injEq] at h
      subst h; simp
  | f64 =>
    cases abi <;> simp [classifyReturn] at h <;> (subst h; simp)
  | aggregate size alignment =>
    unfold classifyReturn at h
    cases hb : (size == 0 || !validAggregateAlignment alignment) with
    | true => simp [hb] at h
    | false =>
      simp only [hb, Bool.false_eq_true, if_false] at h
      by_cases h8 : size ≤ 8
      · simp only [h8, if_true, Option.some.injEq] at h
        subst h; simp
      · simp only [h8, if_false] at h
        by_cases h16 : size ≤ 16
        · simp only [h16, if_true, Option.some.injEq] at h
          subst h; simp
        · simp only [h16, if_false, Option.some.injEq] at h
          subst h; simp

theorem classifyReturn_aggregate_16_two_regs :
    classifyReturn .lp64d (.aggregate 16 8) =
      some { intRegs := 2, fpRegs := 0, indirect := false, size := 16, alignment := 8 } := by
  decide

theorem classifyReturn_aggregate_17_indirect :
    classifyReturn .lp64d (.aggregate 17 8) =
      some { intRegs := 1, fpRegs := 0, indirect := true, size := 17, alignment := 8 } := by
  decide

theorem classifyReturn_f64_lp64d :
    classifyReturn .lp64d .f64 =
      some { intRegs := 0, fpRegs := 1, indirect := false, size := 8, alignment := 8 } := by
  decide

theorem classifyReturn_f64_lp64 :
    classifyReturn .lp64 .f64 =
      some { intRegs := 1, fpRegs := 0, indirect := false, size := 8, alignment := 8 } := by
  decide

/-! ## Argument placement and stack layout -/

def stackAlignment : Nat := 16

inductive Placement where
  | intArgs (first : IntArgReg) (second : Option IntArgReg)
  | fpArg (reg : FpArgReg)
  | stack (offset : Nat) (size : Nat)
  deriving DecidableEq, Repr

structure AllocState where
  intNext : Nat
  fpNext : Nat
  stackOffset : Nat
  deriving DecidableEq, Repr

def emptyAllocState : AllocState :=
  { intNext := 0, fpNext := 0, stackOffset := 0 }

structure AllocResult where
  placement : Placement
  state : AllocState
  deriving DecidableEq, Repr

def intRegSpan (start count : Nat) : Option (IntArgReg × Option IntArgReg) :=
  match count with
  | 1 =>
    match intArgRegAt start with
    | some r => some (r, none)
    | none => none
  | 2 =>
    match intArgRegAt start, intArgRegAt (start + 1) with
    | some r0, some r1 => some (r0, some r1)
    | _, _ => none
  | _ => none

def placeOnStack (st : AllocState) (cls : Classified) : Option AllocResult :=
  match alignUp st.stackOffset (max 8 cls.alignment) with
  | none => none
  | some offset =>
    match alignUp cls.size 8 with
    | none => none
    | some size =>
      match checkedAdd offset size with
      | none => none
      | some next =>
        some { placement := .stack offset size,
               state := { st with stackOffset := next } }

def placeIntRegs (st : AllocState) (cls : Classified) : Option AllocResult :=
  if st.intNext + cls.regs ≤ 8 then
    match intRegSpan st.intNext cls.regs with
    | some (first, second) =>
      some { placement := .intArgs first second,
             state := { st with intNext := st.intNext + cls.regs } }
    | none => none
  else
    placeOnStack st cls

def placeFpReg (st : AllocState) (cls : Classified) : Option AllocResult :=
  if st.fpNext + 1 ≤ 8 then
    match fpArgRegAt st.fpNext with
    | some reg =>
      some { placement := .fpArg reg,
             state := { st with fpNext := st.fpNext + 1 } }
    | none => none
  else
    placeOnStack st cls

def allocOne (abi : Abi) (st : AllocState) (ty : ArgType) : Option AllocResult :=
  match classifyArg abi ty with
  | none => none
  | some cls =>
    match cls.bank with
    | .integer => placeIntRegs st cls
    | .fp => placeFpReg st cls

def allocArgsFrom (abi : Abi) (st : AllocState) (tys : List ArgType) :
    Option (List Placement × AllocState) :=
  match tys with
  | [] => some ([], st)
  | ty :: rest =>
    match allocOne abi st ty with
    | none => none
    | some r =>
      match allocArgsFrom abi r.state rest with
      | none => none
      | some (ps, st') => some (r.placement :: ps, st')

def allocArgs (abi : Abi) (tys : List ArgType) :=
  allocArgsFrom abi emptyAllocState tys

def stackFrameSize (st : AllocState) : Option Nat :=
  alignUp st.stackOffset stackAlignment

theorem stackAlignment_eq_16 : stackAlignment = 16 := rfl

/-- The final stack frame size is 16-byte aligned when allocation succeeds. -/
theorem stackFrameSize_aligned {st : AllocState} {size : Nat}
    (h : stackFrameSize st = some size) : size % 16 = 0 := by
  unfold stackFrameSize stackAlignment at h
  have hpos : 0 < 16 := by decide
  simpa using alignUp_aligned hpos h

theorem stackFrameSize_ge_offset {st : AllocState} {size : Nat}
    (h : stackFrameSize st = some size) : st.stackOffset ≤ size := by
  unfold stackFrameSize at h
  exact alignUp_ge h

theorem placeOnStack_offset_ge {st : AllocState} {cls : Classified}
    {res : AllocResult} (h : placeOnStack st cls = some res) :
    st.stackOffset ≤ res.state.stackOffset := by
  unfold placeOnStack at h
  cases ha : alignUp st.stackOffset (max 8 cls.alignment) with
  | none => simp [ha] at h
  | some offset =>
    simp only [ha] at h
    cases hs : alignUp cls.size 8 with
    | none => simp [hs] at h
    | some size =>
      simp only [hs] at h
      cases hn : checkedAdd offset size with
      | none => simp [hn] at h
      | some next =>
        simp only [hn, Option.some.injEq] at h
        cases res with
        | mk placement state =>
          simp only [AllocResult.mk.injEq] at h
          rcases h with ⟨rfl, rfl⟩
          have hge := alignUp_ge ha
          have hnext := (checkedAdd_bounded hn).1
          change st.stackOffset ≤ next
          omega

theorem placeOnStack_offset_bounded {st : AllocState} {cls : Classified}
    {res : AllocResult} (hst : st.stackOffset ≤ u64Max)
    (h : placeOnStack st cls = some res) :
    res.state.stackOffset ≤ u64Max := by
  unfold placeOnStack at h
  cases ha : alignUp st.stackOffset (max 8 cls.alignment) with
  | none => simp [ha] at h
  | some offset =>
    simp only [ha] at h
    cases hs : alignUp cls.size 8 with
    | none => simp [hs] at h
    | some size =>
      simp only [hs] at h
      cases hn : checkedAdd offset size with
      | none => simp [hn] at h
      | some next =>
        simp only [hn, Option.some.injEq] at h
        cases res with
        | mk placement state =>
          simp only [AllocResult.mk.injEq] at h
          rcases h with ⟨rfl, rfl⟩
          exact (checkedAdd_bounded hn).2

theorem placeOnStack_placement_offset_ge {st : AllocState} {cls : Classified}
    {res : AllocResult} (h : placeOnStack st cls = some res) :
    ∃ offset size, res.placement = .stack offset size ∧
      st.stackOffset ≤ offset ∧ offset ≤ res.state.stackOffset := by
  unfold placeOnStack at h
  cases ha : alignUp st.stackOffset (max 8 cls.alignment) with
  | none => simp [ha] at h
  | some offset =>
    simp only [ha] at h
    cases hs : alignUp cls.size 8 with
    | none => simp [hs] at h
    | some size =>
      simp only [hs] at h
      cases hn : checkedAdd offset size with
      | none => simp [hn] at h
      | some next =>
        simp only [hn, Option.some.injEq] at h
        cases res with
        | mk placement state =>
          simp only [AllocResult.mk.injEq] at h
          rcases h with ⟨rfl, rfl⟩
          refine ⟨offset, size, rfl, alignUp_ge ha, ?_⟩
          have hnext := (checkedAdd_bounded hn).1
          change offset ≤ next
          omega

theorem placeIntRegs_offset_ge {st : AllocState} {cls : Classified}
    {res : AllocResult} (h : placeIntRegs st cls = some res) :
    st.stackOffset ≤ res.state.stackOffset := by
  unfold placeIntRegs at h
  by_cases hfits : st.intNext + cls.regs ≤ 8
  · simp only [hfits, ite_true] at h
    cases hspan : intRegSpan st.intNext cls.regs with
    | none => simp [hspan] at h
    | some span =>
      simp only [hspan, Option.some.injEq] at h
      cases res with
      | mk placement state =>
        simp only [AllocResult.mk.injEq] at h
        rcases h with ⟨rfl, rfl⟩
        exact Nat.le_refl _
  · simp only [hfits, ite_false] at h
    exact placeOnStack_offset_ge h

theorem placeFpReg_offset_ge {st : AllocState} {cls : Classified}
    {res : AllocResult} (h : placeFpReg st cls = some res) :
    st.stackOffset ≤ res.state.stackOffset := by
  unfold placeFpReg at h
  by_cases hfits : st.fpNext + 1 ≤ 8
  · simp only [hfits, ite_true] at h
    cases hr : fpArgRegAt st.fpNext with
    | none => simp [hr] at h
    | some reg =>
      simp only [hr, Option.some.injEq] at h
      cases res with
      | mk placement state =>
        simp only [AllocResult.mk.injEq] at h
        rcases h with ⟨rfl, rfl⟩
        exact Nat.le_refl _
  · simp only [hfits, ite_false] at h
    exact placeOnStack_offset_ge h

theorem allocOne_offset_ge {abi : Abi} {st : AllocState} {ty : ArgType}
    {res : AllocResult} (h : allocOne abi st ty = some res) :
    st.stackOffset ≤ res.state.stackOffset := by
  unfold allocOne at h
  cases hc : classifyArg abi ty with
  | none => simp [hc] at h
  | some cls =>
    simp only [hc] at h
    cases hbank : cls.bank with
    | integer =>
      simp only [hbank] at h
      exact placeIntRegs_offset_ge h
    | fp =>
      simp only [hbank] at h
      exact placeFpReg_offset_ge h

theorem placeIntRegs_bounded {st : AllocState} {cls : Classified}
    {res : AllocResult} (hst : st.stackOffset ≤ u64Max)
    (h : placeIntRegs st cls = some res) :
    res.state.stackOffset ≤ u64Max := by
  unfold placeIntRegs at h
  by_cases hfits : st.intNext + cls.regs ≤ 8
  · simp only [hfits, ite_true] at h
    cases hspan : intRegSpan st.intNext cls.regs with
    | none => simp [hspan] at h
    | some span =>
      simp only [hspan, Option.some.injEq] at h
      cases res with
      | mk placement state =>
        simp only [AllocResult.mk.injEq] at h
        rcases h with ⟨rfl, rfl⟩
        exact hst
  · simp only [hfits, ite_false] at h
    exact placeOnStack_offset_bounded hst h

theorem placeFpReg_bounded {st : AllocState} {cls : Classified}
    {res : AllocResult} (hst : st.stackOffset ≤ u64Max)
    (h : placeFpReg st cls = some res) :
    res.state.stackOffset ≤ u64Max := by
  unfold placeFpReg at h
  by_cases hfits : st.fpNext + 1 ≤ 8
  · simp only [hfits, ite_true] at h
    cases hr : fpArgRegAt st.fpNext with
    | none => simp [hr] at h
    | some reg =>
      simp only [hr, Option.some.injEq] at h
      cases res with
      | mk placement state =>
        simp only [AllocResult.mk.injEq] at h
        rcases h with ⟨rfl, rfl⟩
        exact hst
  · simp only [hfits, ite_false] at h
    exact placeOnStack_offset_bounded hst h

theorem allocOne_offset_bounded {abi : Abi} {st : AllocState} {ty : ArgType}
    {res : AllocResult} (hst : st.stackOffset ≤ u64Max)
    (h : allocOne abi st ty = some res) :
    res.state.stackOffset ≤ u64Max := by
  unfold allocOne at h
  cases hc : classifyArg abi ty with
  | none => simp [hc] at h
  | some cls =>
    simp only [hc] at h
    cases hbank : cls.bank with
    | integer =>
      simp only [hbank] at h
      exact placeIntRegs_bounded hst h
    | fp =>
      simp only [hbank] at h
      exact placeFpReg_bounded hst h

/-- Stack offsets never decrease across argument allocation. -/
theorem allocArgsFrom_offset_ge {abi : Abi} {st st' : AllocState}
    {tys : List ArgType} {ps : List Placement}
    (h : allocArgsFrom abi st tys = some (ps, st')) :
    st.stackOffset ≤ st'.stackOffset := by
  induction tys generalizing st ps st' with
  | nil =>
    simp [allocArgsFrom] at h
    rcases h with ⟨rfl, rfl⟩
    exact Nat.le_refl _
  | cons ty rest ih =>
    unfold allocArgsFrom at h
    cases h1 : allocOne abi st ty with
    | none => simp [h1] at h
    | some res =>
      simp only [h1] at h
      cases h2 : allocArgsFrom abi res.state rest with
      | none => simp [h2] at h
      | some p =>
        rcases p with ⟨psTail, stTail⟩
        simp only [h2, Option.some.injEq, Prod.mk.injEq] at h
        rcases h with ⟨rfl, rfl⟩
        have hstep := allocOne_offset_ge h1
        have hrest := ih (st := res.state) (ps := psTail) (st' := stTail) h2
        omega

theorem allocArgsFrom_offset_bounded {abi : Abi} {st st' : AllocState}
    {tys : List ArgType} {ps : List Placement}
    (hst : st.stackOffset ≤ u64Max)
    (h : allocArgsFrom abi st tys = some (ps, st')) :
    st'.stackOffset ≤ u64Max := by
  induction tys generalizing st ps st' with
  | nil =>
    simp [allocArgsFrom] at h
    rcases h with ⟨rfl, rfl⟩
    exact hst
  | cons ty rest ih =>
    unfold allocArgsFrom at h
    cases h1 : allocOne abi st ty with
    | none => simp [h1] at h
    | some res =>
      simp only [h1] at h
      cases h2 : allocArgsFrom abi res.state rest with
      | none => simp [h2] at h
      | some p =>
        rcases p with ⟨psTail, stTail⟩
        simp only [h2, Option.some.injEq, Prod.mk.injEq] at h
        rcases h with ⟨rfl, rfl⟩
        have hstep := allocOne_offset_bounded hst h1
        exact ih (st := res.state) (ps := psTail) (st' := stTail) hstep h2

theorem allocArgs_offset_ge {abi : Abi} {tys : List ArgType}
    {ps : List Placement} {st' : AllocState}
    (h : allocArgs abi tys = some (ps, st')) :
    0 ≤ st'.stackOffset := by
  unfold allocArgs at h
  have := allocArgsFrom_offset_ge h
  dsimp [emptyAllocState] at this
  omega

theorem allocArgs_offset_bounded {abi : Abi} {tys : List ArgType}
    {ps : List Placement} {st' : AllocState}
    (h : allocArgs abi tys = some (ps, st')) :
    st'.stackOffset ≤ u64Max := by
  unfold allocArgs at h
  exact allocArgsFrom_offset_bounded (by decide) h

/-- Concrete boundary: after eight integer arguments, the ninth goes to
stack offset 0, and the tenth to stack offset 8. -/
theorem alloc_nine_tenth_stack_offsets :
    (allocArgs .lp64d (List.replicate 9 (.integer 8))).bind
      (fun r => some (r.2.stackOffset)) = some 8 := by
  decide

end Lore.RiscvAbi
