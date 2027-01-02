import RuntimeAbi

/-!
# Machine-checked runtime/ABI contract safety theorems

This module proves the core safety properties of the executable runtime/ABI
model in `RuntimeAbi.lean`:

* trap codes `R0001`..`R0008` have deterministic registered code/message/exit
  mappings; traps exit `101`, fatal errors exit `1`, and failing assertions
  take the fatal path;
* checked arithmetic accepts exactly in-range results and traps `R0002`/
  `R0003` on overflow/divide-by-zero; `boundsCheck` accepts exactly
  `index < len` and traps `R0001` otherwise;
* string reads fail closed outside the descriptor length, concat rejects
  length overflow (`string too large`) and allocation failure (`out of
  memory`) without producing a truncated descriptor, checked slices trap on
  out-of-range spans and otherwise stay in bounds without u64 overflow, and
  compare/equality are deterministic, bounded, and reflexive;
* array/aggregate byte copies accept only in-bounds ranges with no byte-count
  overflow, and copy results preserve destination length;
* allocator capacity is non-zero, `16`-byte aligned, at least the requested
  size, and bounded against u64 header wrap; allocation at an aligned cursor
  returns an aligned payload within range; size classes stay in their
  documented ranges; misaligned/short heap-stats requests return `-EINVAL`;
* handle tokens encode/decode the v6 31-bit generation and 20-bit slot fields
  within the token range, retrieved slots/generations are bounded, stale
  generations are rejected, and table lookup fails closed on invalid slots or
  missing entries;
* x86-64 and AArch64 register/syscall layouts are deterministic, 16-byte stack
  aligned, have distinct argument registers disjoint from callee-saved state,
  preserve `LangStr` descriptor offsets/registers, and decode raw Linux
  syscall returns into value/error results.

The proofs are about the model in `RuntimeAbi.lean`; see its honest-scope note
for the gap to the assembly implementations.
-/

namespace Lore.RuntimeAbi

/-! ## Trap code/message/exit-status mapping -/

theorem trapCode_r0001_code : TrapCode.r0001.code = "R0001" := rfl
theorem trapCode_r0002_code : TrapCode.r0002.code = "R0002" := rfl
theorem trapCode_r0003_code : TrapCode.r0003.code = "R0003" := rfl
theorem trapCode_r0004_code : TrapCode.r0004.code = "R0004" := rfl
theorem trapCode_r0005_code : TrapCode.r0005.code = "R0005" := rfl
theorem trapCode_r0006_code : TrapCode.r0006.code = "R0006" := rfl
theorem trapCode_r0007_code : TrapCode.r0007.code = "R0007" := rfl
theorem trapCode_r0008_code : TrapCode.r0008.code = "R0008" := rfl

theorem trapCode_r0001_message : TrapCode.r0001.message = "index out of bounds" := rfl
theorem trapCode_r0002_message : TrapCode.r0002.message = "integer overflow" := rfl
theorem trapCode_r0003_message : TrapCode.r0003.message = "divide by zero" := rfl
theorem trapCode_r0004_message : TrapCode.r0004.message = "contract violation" := rfl
theorem trapCode_r0005_message : TrapCode.r0005.message = "null pointer dereference" := rfl
theorem trapCode_r0006_message : TrapCode.r0006.message = "concurrency_error" := rfl
theorem trapCode_r0007_message : TrapCode.r0007.message = "dangling view reference" := rfl
theorem trapCode_r0008_message : TrapCode.r0008.message = "mutation through read-only view" := rfl

theorem trapCode_all_codes :
    TrapCode.all.map TrapCode.code =
      ["R0001", "R0002", "R0003", "R0004", "R0005", "R0006", "R0007", "R0008"] := rfl

theorem trapCode_exitStatus (c : TrapCode) : c.exitStatus = 101 := rfl

theorem trapResult_exitStatus (c : TrapCode) :
    (AbiResult.trap c : AbiResult Unit).exitStatus? = some 101 := rfl

theorem fatalResult_exitStatus (msg : String) :
    (AbiResult.fatal msg : AbiResult Unit).exitStatus? = some 1 := rfl

theorem trapLine_r0001 :
    TrapCode.r0001.trapLine = "lang: runtime error [R0001]: index out of bounds\n" := rfl

theorem trapLine_r0003 :
    TrapCode.r0003.trapLine = "lang: runtime error [R0003]: divide by zero\n" := rfl

theorem fatalLine_assertion : fatalLine "assertion failed" =
    "lang: runtime error: assertion failed\n" := rfl

theorem assert_true_ok : runtimeAssert true = .ok () := rfl

theorem assert_false_fatal :
    runtimeAssert false = .fatal "assertion failed" := rfl

theorem assert_false_exit_one :
    (runtimeAssert false).exitStatus? = some 1 := rfl

theorem trapBounds_r0001 : (trapBounds : AbiResult Unit) = .trap .r0001 := rfl

theorem trapOverflow_r0002 : (trapOverflow : AbiResult Unit) = .trap .r0002 := rfl

theorem trapDivzero_r0003 : (trapDivzero : AbiResult Unit) = .trap .r0003 := rfl

#guard TrapCode.r0001.trapLine == "lang: runtime error [R0001]: index out of bounds\n"
#guard TrapCode.r0002.trapLine == "lang: runtime error [R0002]: integer overflow\n"
#guard TrapCode.r0003.trapLine == "lang: runtime error [R0003]: divide by zero\n"
#guard TrapCode.r0004.code == "R0004"
#guard TrapCode.r0005.message == "null pointer dereference"
#guard TrapCode.r0006.code == "R0006"
#guard TrapCode.r0007.message == "dangling view reference"
#guard TrapCode.r0008.message == "mutation through read-only view"
#guard TrapCode.all.length == 8
#guard runtimeAssert true == .ok ()
#guard runtimeAssert false == .fatal "assertion failed"
#guard (runtimeAssert true).exitStatus? == none
#guard (AbiResult.trap TrapCode.r0002 : AbiResult Unit).exitStatus? == some 101
#guard (AbiResult.fatal "out of memory" : AbiResult Unit).exitStatus? == some 1

/-! ## Checked arithmetic and bounds -/

theorem checkI32_accept {x r : Int} (h : checkI32 x = .ok r) :
    r = x ∧ I32InRange x := by
  unfold checkI32 at h
  by_cases hb : minI32 ≤ x ∧ x ≤ maxI32
  · simp [hb] at h
    subst h
    exact ⟨rfl, hb⟩
  · simp [hb] at h

theorem checkI32_reject {x : Int} (h : ¬ I32InRange x) :
    checkI32 x = .trap .r0002 := by
  unfold checkI32
  unfold I32InRange at h
  simp [h]

theorem checkI64_accept {x r : Int} (h : checkI64 x = .ok r) :
    r = x ∧ I64InRange x := by
  unfold checkI64 at h
  by_cases hb : minI64 ≤ x ∧ x ≤ maxI64
  · simp [hb] at h
    subst h
    exact ⟨rfl, hb⟩
  · simp [hb] at h

theorem checkI64_reject {x : Int} (h : ¬ I64InRange x) :
    checkI64 x = .trap .r0002 := by
  unfold checkI64
  unfold I64InRange at h
  simp [h]

theorem checkU32_accept {x r : Nat} (h : checkU32 x = .ok r) :
    r = x ∧ x ≤ maxU32 := by
  unfold checkU32 at h
  by_cases hb : x ≤ maxU32
  · simp [hb] at h
    subst h
    exact ⟨rfl, hb⟩
  · simp [hb] at h

theorem checkU32_reject {x : Nat} (h : maxU32 < x) :
    checkU32 x = .trap .r0002 := by
  unfold checkU32
  have hnot : ¬ x ≤ maxU32 := by omega
  simp [hnot]

theorem checkU64_accept {x r : Nat} (h : checkU64 x = .ok r) :
    r = x ∧ x ≤ maxU64 := by
  unfold checkU64 at h
  by_cases hb : x ≤ maxU64
  · simp [hb] at h
    subst h
    exact ⟨rfl, hb⟩
  · simp [hb] at h

theorem checkU64_reject {x : Nat} (h : maxU64 < x) :
    checkU64 x = .trap .r0002 := by
  unfold checkU64
  have hnot : ¬ x ≤ maxU64 := by omega
  simp [hnot]

theorem addI32_ok {a b r : Int} (h : addI32 a b = .ok r) :
    r = a + b ∧ I32InRange r := by
  have ha := checkI32_accept h
  refine ⟨ha.1, ?_⟩
  rw [ha.1]
  exact ha.2

theorem addI32_overflow_traps {a b : Int} (h : ¬ I32InRange (a + b)) :
    addI32 a b = .trap .r0002 := checkI32_reject h

theorem subI32_overflow_traps {a b : Int} (h : ¬ I32InRange (a - b)) :
    subI32 a b = .trap .r0002 := checkI32_reject h

theorem mulI32_overflow_traps {a b : Int} (h : ¬ I32InRange (a * b)) :
    mulI32 a b = .trap .r0002 := checkI32_reject h

theorem negI32_min_traps : negI32 minI32 = .trap .r0002 := by
  unfold negI32
  apply checkI32_reject
  unfold I32InRange minI32 maxI32
  omega

theorem addI64_ok {a b r : Int} (h : addI64 a b = .ok r) :
    r = a + b ∧ I64InRange r := by
  have ha := checkI64_accept h
  refine ⟨ha.1, ?_⟩
  rw [ha.1]
  exact ha.2

theorem addI64_overflow_traps {a b : Int} (h : ¬ I64InRange (a + b)) :
    addI64 a b = .trap .r0002 := checkI64_reject h

theorem mulI64_overflow_traps {a b : Int} (h : ¬ I64InRange (a * b)) :
    mulI64 a b = .trap .r0002 := checkI64_reject h

theorem negI64_min_traps : negI64 minI64 = .trap .r0002 := by
  unfold negI64
  apply checkI64_reject
  unfold I64InRange minI64 maxI64
  omega

theorem divI32_zero_traps (a : Int) : divI32 a 0 = .trap .r0003 := by
  simp [divI32]

theorem modI32_zero_traps (a : Int) : modI32 a 0 = .trap .r0003 := by
  simp [modI32]

theorem divI64_zero_traps (a : Int) : divI64 a 0 = .trap .r0003 := by
  simp [divI64]

theorem modI64_zero_traps (a : Int) : modI64 a 0 = .trap .r0003 := by
  simp [modI64]

theorem divI32_min_neg_one_traps : divI32 minI32 (-1) = .trap .r0002 := by
  unfold divI32
  simp [minI32]

theorem modI32_min_neg_one_traps : modI32 minI32 (-1) = .trap .r0002 := by
  unfold modI32
  simp [minI32]

theorem divI64_min_neg_one_traps : divI64 minI64 (-1) = .trap .r0002 := by
  unfold divI64
  simp [minI64]

theorem modI64_min_neg_one_traps : modI64 minI64 (-1) = .trap .r0002 := by
  unfold modI64
  simp [minI64]

theorem divU32_zero_traps (a : Nat) : divU32 a 0 = .trap .r0003 := by
  simp [divU32]

theorem modU32_zero_traps (a : Nat) : modU32 a 0 = .trap .r0003 := by
  simp [modU32]

theorem divU64_zero_traps (a : Nat) : divU64 a 0 = .trap .r0003 := by
  simp [divU64]

theorem modU64_zero_traps (a : Nat) : modU64 a 0 = .trap .r0003 := by
  simp [modU64]

theorem divU32_result_bounded {a b r : Nat} (h : divU32 a b = .ok r) :
    r ≤ maxU32 := by
  unfold divU32 at h
  by_cases hb : b = 0
  · simp [hb] at h
  · simp [hb] at h
    have hr := checkU32_accept h
    rw [hr.1]
    exact hr.2

theorem modU32_result_bounded {a b r : Nat} (h : modU32 a b = .ok r) :
    r ≤ maxU32 := by
  unfold modU32 at h
  by_cases hb : b = 0
  · simp [hb] at h
  · simp [hb] at h
    have hr := checkU32_accept h
    rw [hr.1]
    exact hr.2

theorem divU64_result_bounded {a b r : Nat} (h : divU64 a b = .ok r) :
    r ≤ maxU64 := by
  unfold divU64 at h
  by_cases hb : b = 0
  · simp [hb] at h
  · simp [hb] at h
    have hr := checkU64_accept h
    rw [hr.1]
    exact hr.2

theorem boundsCheck_ok_iff {index len : Nat} :
    boundsCheck index len = .ok () ↔ index < len := by
  unfold boundsCheck
  by_cases h : index < len
  · simp [h]
  · simp [h]

theorem boundsCheck_accept_lt {index len : Nat}
    (h : boundsCheck index len = .ok ()) : index < len :=
  boundsCheck_ok_iff.mp h

theorem boundsCheck_reject_ge {index len : Nat} (h : ¬ index < len) :
    boundsCheck index len = .trap .r0001 := by
  simp [boundsCheck, h]

theorem boundsCheck_safe_sum {index len : Nat}
    (h : boundsCheck index len = .ok ()) : index ≤ len := by
  have hlt := boundsCheck_accept_lt h
  omega

#guard boundsCheck 0 1 == .ok ()
#guard boundsCheck 4 5 == .ok ()
#guard boundsCheck 5 5 == .trap .r0001
#guard boundsCheck 6 5 == .trap .r0001
#guard addI32 1 2 == .ok 3
#guard addI32 2147483647 1 == .trap .r0002
#guard subI32 (-2147483648) 1 == .trap .r0002
#guard mulI32 2147483647 2 == .trap .r0002
#guard negI32 (-2147483648) == .trap .r0002
#guard addI64 1 2 == .ok 3
#guard divI32 7 2 == .ok 3
#guard divI32 1 0 == .trap .r0003
#guard modI64 1 0 == .trap .r0003
#guard divU32 7 2 == .ok 3
#guard modU32 7 2 == .ok 1
#guard divU32 7 0 == .trap .r0003
#guard divU64 10 3 == .ok 3
#guard modU64 10 3 == .ok 1

/-! ## String descriptors, reads, concat, slices, compare -/

theorem strLen_returns_len (s : StrDesc) : strLen s = s.len := rfl

theorem strReadByte_ok {s : StrDesc} {i b : Nat}
    (h : strReadByte s i = .ok b) :
    i < s.len ∧ s.data[i]? = some b := by
  unfold strReadByte at h
  split at h
  · rename_i hi
    cases hd : s.data[i]? with
    | none => rw [hd] at h; simp at h
    | some v =>
        rw [hd] at h
        simp only at h
        have hv : v = b := by injection h
        exact ⟨hi, by rw [hv]⟩
  · simp at h

theorem strReadByte_oob_traps {s : StrDesc} {i : Nat} (h : s.len ≤ i) :
    strReadByte s i = .trap .r0001 := by
  unfold strReadByte
  have hnot : ¬ i < s.len := by omega
  simp [hnot]

theorem strReadByte_wellFormed_ok {s : StrDesc} (hwf : s.WellFormed)
    {i : Nat} (hi : i < s.len) :
    ∃ b, strReadByte s i = .ok b := by
  unfold strReadByte
  simp only [hi, if_true]
  cases hd : s.data[i]? with
  | some b => exact ⟨b, rfl⟩
  | none =>
      exfalso
      have hlt : i < s.data.length := by
        rw [← hwf.1]
        exact hi
      have hsome := List.getElem?_eq_getElem hlt
      rw [hsome] at hd
      cases hd

theorem strReadByte_wellFormed_in_bounds {s : StrDesc}
    {i b : Nat} (h : strReadByte s i = .ok b) :
    i < s.len := (strReadByte_ok h).1

theorem strSliceChecked_ok {s : StrDesc} {start count : Nat} {r : StrDesc}
    (h : strSliceChecked s start count = .ok r) :
    start ≤ s.len ∧ count ≤ s.len - start ∧
    r.len = count ∧ r.data = listSlice s.data start count := by
  unfold strSliceChecked at h
  split at h
  · rename_i hb
    injection h with hr
    subst hr
    exact ⟨hb.1, hb.2, rfl, rfl⟩
  · simp at h

theorem strSliceChecked_start_oob_traps {s : StrDesc} {start count : Nat}
    (h : s.len < start) :
    strSliceChecked s start count = .trap .r0001 := by
  unfold strSliceChecked
  have hnot : ¬ start ≤ s.len := by omega
  simp [hnot]

theorem strSliceChecked_count_oob_traps {s : StrDesc} {start count : Nat}
    (hstart : start ≤ s.len) (hcount : s.len - start < count) :
    strSliceChecked s start count = .trap .r0001 := by
  unfold strSliceChecked
  have hnot : ¬ count ≤ s.len - start := by omega
  simp [hstart, hnot]

theorem strSliceChecked_bounds {s : StrDesc} {start count : Nat} {r : StrDesc}
    (h : strSliceChecked s start count = .ok r) :
    start + count ≤ s.len := by
  have hb := strSliceChecked_ok h
  omega

theorem strSliceChecked_no_overflow {s : StrDesc} {start count : Nat}
    {r : StrDesc} (hlen : s.len ≤ maxU64)
    (h : strSliceChecked s start count = .ok r) :
    start + count ≤ maxU64 := by
  have hb := strSliceChecked_bounds h
  omega

theorem listSlice_length {xs : List Nat} {start count : Nat}
    (hcount : count ≤ xs.length - start) :
    (listSlice xs start count).length = count := by
  unfold listSlice
  simp [List.length_take, List.length_drop, Nat.min_eq_left hcount]

theorem strSliceChecked_wellFormed {s : StrDesc} (hwf : s.WellFormed)
    {start count : Nat} {r : StrDesc}
    (h : strSliceChecked s start count = .ok r) :
    r.WellFormed := by
  have hb := strSliceChecked_ok h
  have hcountSrc : count ≤ s.data.length - start := by
    have hlen : s.len = s.data.length := hwf.1
    omega
  have hlenr : r.data.length = count := by
    rw [hb.2.2.2]
    exact listSlice_length hcountSrc
  refine ⟨?_, ?_⟩
  · rw [hb.2.2.1, hlenr]
  · have hle := strSliceChecked_bounds h
    have hs := hwf.2
    omega

theorem strSliceClamped_len_le (s : StrDesc) (start count : Nat) :
    (strSliceClamped s start count).len ≤ s.len := by
  unfold strSliceClamped
  by_cases hbase : s.len ≤ start ∨ count = 0
  · simp [hbase, strOfBytes]
  · simp only [hbase, if_false]
    by_cases hfit : count ≤ s.len - start
    · simp [hfit]
      omega
    · simp [hfit]

theorem strSliceClamped_empty_oob {s : StrDesc} {start count : Nat}
    (h : s.len ≤ start) : (strSliceClamped s start count).data = [] := by
  unfold strSliceClamped
  have hcond : s.len ≤ start ∨ count = 0 := Or.inl h
  simp [hcond, strOfBytes]

theorem strConcat_overflow_fatal {a b : StrDesc}
    (h : a.len + b.len > maxU64) (allocSucceeds : Bool) :
    strConcatModel a b allocSucceeds = .fatal "string too large" := by
  unfold strConcatModel
  simp [h]

theorem strConcat_oom_fatal {a b : StrDesc}
    (h : ¬ a.len + b.len > maxU64) :
    strConcatModel a b false = .fatal "out of memory" := by
  unfold strConcatModel
  simp [h]

theorem strConcat_ok {a b : StrDesc} {r : StrDesc}
    (h : strConcat a b = .ok r) :
    a.len + b.len ≤ maxU64 ∧ r.len = a.len + b.len ∧
    r.data = a.data ++ b.data := by
  unfold strConcat strConcatModel at h
  by_cases hover : a.len + b.len > maxU64
  · simp [hover] at h
  · simp [hover] at h
    subst r
    have hle : a.len + b.len ≤ maxU64 := by omega
    exact ⟨hle, rfl, rfl⟩

theorem strConcat_never_overflows {a b : StrDesc} {r : StrDesc}
    (h : strConcat a b = .ok r) : a.len + b.len ≤ maxU64 :=
  (strConcat_ok h).1

theorem strConcat_wellFormed {a b r : StrDesc}
    (ha : a.WellFormed) (hb : b.WellFormed)
    (h : strConcat a b = .ok r) :
    r.WellFormed := by
  rcases strConcat_ok h with ⟨hle, hlen, hdata⟩
  refine ⟨?_, ?_⟩
  · rw [hlen, hdata, List.length_append, ← ha.1, ← hb.1]
  · rw [hlen]
    exact hle

theorem strEqual_self (s : StrDesc) : strEqual s s = true := by
  simp [strEqual]

theorem strEqResult_self (s : StrDesc) : strEqResult s s = 1 := by
  simp [strEqResult, strEqual]

theorem compareBytes_bounded (xs ys : List Nat) :
    -1 ≤ compareBytes xs ys ∧ compareBytes xs ys ≤ 1 := by
  induction xs generalizing ys with
  | nil =>
      cases ys with
      | nil => simp [compareBytes]
      | cons _ _ => simp [compareBytes]
  | cons x xs ih =>
      cases ys with
      | nil => simp [compareBytes]
      | cons y ys =>
          unfold compareBytes
          split
          · omega
          · split
            · omega
            · exact ih ys

theorem compareBytes_self (xs : List Nat) : compareBytes xs xs = 0 := by
  induction xs with
  | nil => rfl
  | cons x xs ih =>
      simp [compareBytes, ih]

theorem strCompare_bounded (a b : StrDesc) :
    -1 ≤ strCompare a b ∧ strCompare a b ≤ 1 :=
  compareBytes_bounded a.data b.data

theorem strCompare_self_zero (s : StrDesc) : strCompare s s = 0 :=
  compareBytes_self s.data

theorem strCompare_deterministic (a b : StrDesc) :
    strCompare a b = strCompare a b := rfl

#guard strLen (strOfBytes [97, 98]) == 2
#guard (strReadByte (strOfBytes [97, 98]) 1) == .ok 98
#guard (strReadByte (strOfBytes [97, 98]) 2) == .trap .r0001
#guard (strReadByte { data := [], len := 1 } 0) == .trap .r0001
#guard (strSliceChecked (strOfBytes [1, 2, 3, 4]) 1 2) ==
    .ok (strOfBytes [2, 3])
#guard (strSliceChecked (strOfBytes [1, 2, 3, 4]) 4 0) == .ok (strOfBytes [])
#guard (strSliceChecked (strOfBytes [1, 2, 3, 4]) 5 0) == .trap .r0001
#guard (strSliceChecked (strOfBytes [1, 2, 3, 4]) 3 2) == .trap .r0001
#guard (strSliceChecked (strOfBytes [1, 2, 3, 4]) 0 5) == .trap .r0001
#guard strSliceClamped (strOfBytes [1, 2, 3, 4]) 3 10 == strOfBytes [4]
#guard strSliceClamped (strOfBytes [1, 2, 3, 4]) 9 2 == strOfBytes []
#guard strSliceClamped (strOfBytes [1, 2, 3, 4]) 1 0 == strOfBytes []
#guard strConcat (strOfBytes [97]) (strOfBytes [98, 99]) ==
    .ok (strOfBytes [97, 98, 99])
#guard strConcatModel { data := [], len := maxU64 } (strOfBytes [1]) true ==
    .fatal "string too large"
#guard strConcatModel (strOfBytes [1]) (strOfBytes [2]) false ==
    .fatal "out of memory"
#guard strCompare (strOfBytes [1, 2]) (strOfBytes [1, 3]) == -1
#guard strCompare (strOfBytes [1, 2]) (strOfBytes [1, 2]) == 0
#guard strCompare (strOfBytes [2]) (strOfBytes [1, 9]) == 1
#guard strCompare (strOfBytes [1]) (strOfBytes [1, 0]) == -1
#guard strEqResult (strOfBytes [1, 2]) (strOfBytes [1, 2]) == 1
#guard strEqResult (strOfBytes [1, 2]) (strOfBytes [1]) == 0

/-! ## Array/aggregate copy bounds -/

theorem checkedCopyRange_ok {dstLen srcLen dstOffset srcOffset size : Nat}
    (h : checkedCopyRange dstLen srcLen dstOffset srcOffset size = .ok ()) :
    copyRangeValid dstLen srcLen dstOffset srcOffset size := by
  unfold checkedCopyRange at h
  split at h
  · assumption
  · simp at h

theorem checkedCopyRange_invalid_traps {dstLen srcLen dstOffset srcOffset size : Nat}
    (h : ¬ copyRangeValid dstLen srcLen dstOffset srcOffset size) :
    checkedCopyRange dstLen srcLen dstOffset srcOffset size = .trap .r0001 := by
  unfold checkedCopyRange
  simp [h]

theorem checkedCopyRange_accept_bounds
    {dstLen srcLen dstOffset srcOffset size : Nat}
    (h : checkedCopyRange dstLen srcLen dstOffset srcOffset size = .ok ()) :
    dstOffset ≤ dstLen ∧ size ≤ dstLen - dstOffset ∧
    srcOffset ≤ srcLen ∧ size ≤ srcLen - srcOffset ∧
    dstOffset + size ≤ dstLen ∧ srcOffset + size ≤ srcLen ∧
    dstOffset + size ≤ maxU64 ∧ srcOffset + size ≤ maxU64 := by
  have hv := checkedCopyRange_ok h
  rcases hv with ⟨hdl, hsl, hdo, hds, hso, hss, _hsz⟩
  exact ⟨hdo, hds, hso, hss, by omega, by omega, by omega, by omega⟩

theorem checkedCopyRange_dst_oob_traps {dstLen srcLen dstOffset srcOffset size : Nat}
    (h : dstLen < dstOffset) :
    checkedCopyRange dstLen srcLen dstOffset srcOffset size = .trap .r0001 := by
  apply checkedCopyRange_invalid_traps
  simp [copyRangeValid]
  omega

theorem checkedCopyRange_src_oob_traps {dstLen srcLen dstOffset srcOffset size : Nat}
    (h : srcLen < srcOffset) :
    checkedCopyRange dstLen srcLen dstOffset srcOffset size = .trap .r0001 := by
  apply checkedCopyRange_invalid_traps
  simp [copyRangeValid]
  omega

theorem checkedCopyRange_dst_size_oob_traps
    {dstLen srcLen dstOffset srcOffset size : Nat}
    (h : dstLen - dstOffset < size) :
    checkedCopyRange dstLen srcLen dstOffset srcOffset size = .trap .r0001 := by
  apply checkedCopyRange_invalid_traps
  simp [copyRangeValid]
  omega

theorem aggregateCopy_bounds {dstLen srcLen dstOffset srcOffset size : Nat}
    (h : aggregateCopy dstLen srcLen dstOffset srcOffset size = .ok ()) :
    dstOffset + size ≤ dstLen ∧ srcOffset + size ≤ srcLen ∧
    dstOffset + size ≤ maxU64 ∧ srcOffset + size ≤ maxU64 := by
  have hb := checkedCopyRange_accept_bounds h
  rcases hb with ⟨_, _, _, _, h5, h6, h7, h8⟩
  exact ⟨h5, h6, h7, h8⟩

theorem arrayCopy_ok_conditions
    {dst src : ArrayDesc} {dstIndex srcIndex count : Nat}
    (h : arrayCopy dst src dstIndex srcIndex count = .ok ()) :
    dst.elemSize ≠ 0 ∧ dst.elemSize = src.elemSize ∧
    dstIndex ≤ dst.len ∧ count ≤ dst.len - dstIndex ∧
    srcIndex ≤ src.len ∧ count ≤ src.len - srcIndex ∧
    dst.len * dst.elemSize ≤ maxU64 ∧
    src.len * src.elemSize ≤ maxU64 ∧
    count * dst.elemSize ≤ maxU64 := by
  unfold arrayCopy at h
  by_cases h1 : dst.elemSize = 0 ∨ dst.elemSize ≠ src.elemSize ∨
      dstIndex > dst.len ∨ count > dst.len - dstIndex ∨
      srcIndex > src.len ∨ count > src.len - srcIndex
  · simp [h1] at h
  · by_cases h2 : dst.len * dst.elemSize > maxU64 ∨
        src.len * src.elemSize > maxU64 ∨ count * dst.elemSize > maxU64
    · simp [h1, h2] at h
    · simp [h1, h2] at h
      have hA : ¬ dst.elemSize = 0 := by intro hh; exact h1 (Or.inl hh)
      have hB : ¬ dst.elemSize ≠ src.elemSize := by
        intro hh; exact h1 (Or.inr (Or.inl hh))
      have _hC : ¬ dstIndex > dst.len := by
        intro hh; exact h1 (Or.inr (Or.inr (Or.inl hh)))
      have _hD : ¬ count > dst.len - dstIndex := by
        intro hh; exact h1 (Or.inr (Or.inr (Or.inr (Or.inl hh))))
      have _hE : ¬ srcIndex > src.len := by
        intro hh; exact h1 (Or.inr (Or.inr (Or.inr (Or.inr (Or.inl hh)))))
      have _hF : ¬ count > src.len - srcIndex := by
        intro hh; exact h1 (Or.inr (Or.inr (Or.inr (Or.inr (Or.inr hh)))))
      have _hG : ¬ dst.len * dst.elemSize > maxU64 := by
        intro hh; exact h2 (Or.inl hh)
      have _hH : ¬ src.len * src.elemSize > maxU64 := by
        intro hh; exact h2 (Or.inr (Or.inl hh))
      have _hI : ¬ count * dst.elemSize > maxU64 := by
        intro hh; exact h2 (Or.inr (Or.inr hh))
      have heq : dst.elemSize = src.elemSize := by
        by_cases he : dst.elemSize = src.elemSize
        · exact he
        · exact False.elim (hB he)
      exact ⟨hA, heq, by omega, by omega, by omega, by omega,
        by omega, by omega, by omega⟩

theorem arrayCopy_accept_bounds
    {dst src : ArrayDesc} {dstIndex srcIndex count : Nat}
    (h : arrayCopy dst src dstIndex srcIndex count = .ok ()) :
    dstIndex ≤ dst.len ∧ count ≤ dst.len - dstIndex ∧
    srcIndex ≤ src.len ∧ count ≤ src.len - srcIndex ∧
    dstIndex + count ≤ dst.len ∧ srcIndex + count ≤ src.len := by
  have hc := arrayCopy_ok_conditions h
  refine ⟨hc.2.2.1, hc.2.2.2.1, hc.2.2.2.2.1, hc.2.2.2.2.2.1, ?_, ?_⟩
  · omega
  · omega

theorem arrayCopy_dst_oob_traps
    {dst src : ArrayDesc} {dstIndex srcIndex count : Nat}
    (h : dst.len < dstIndex ∨ dst.len - dstIndex < count) :
    arrayCopy dst src dstIndex srcIndex count = .trap .r0001 := by
  unfold arrayCopy
  by_cases h1 : dst.elemSize = 0 ∨ dst.elemSize ≠ src.elemSize ∨
      dstIndex > dst.len ∨ count > dst.len - dstIndex ∨
      srcIndex > src.len ∨ count > src.len - srcIndex
  · simp [h1]
  · rcases h with h | h
    · have : dstIndex > dst.len := by omega
      simp [h1, this]
    · have : count > dst.len - dstIndex := by omega
      simp [h1, this]

theorem arrayCopy_byte_overflow_traps
    {dst src : ArrayDesc} {dstIndex srcIndex count : Nat}
    (hNoRange : ¬ (dst.elemSize = 0 ∨ dst.elemSize ≠ src.elemSize ∨
      dstIndex > dst.len ∨ count > dst.len - dstIndex ∨
      srcIndex > src.len ∨ count > src.len - srcIndex))
    (hOver : maxU64 < count * dst.elemSize) :
    arrayCopy dst src dstIndex srcIndex count = .trap .r0002 := by
  unfold arrayCopy
  have h2 : dst.len * dst.elemSize > maxU64 ∨
      src.len * src.elemSize > maxU64 ∨ count * dst.elemSize > maxU64 := by
    right; right; exact hOver
  simp [hNoRange, h2]

theorem copyBytes_ok_bounds
    {dst src : List Nat} {dstOffset srcOffset count : Nat} {out : List Nat}
    (h : copyBytes dst src dstOffset srcOffset count = .ok out) :
    dstOffset ≤ dst.length ∧ count ≤ dst.length - dstOffset ∧
    srcOffset ≤ src.length ∧ count ≤ src.length - srcOffset ∧
    count ≤ maxU64 := by
  unfold copyBytes at h
  split at h
  · rename_i hb
    exact hb
  · simp at h

theorem copyBytes_ok_length
    {dst src : List Nat} {dstOffset srcOffset count : Nat} {out : List Nat}
    (h : copyBytes dst src dstOffset srcOffset count = .ok out) :
    out.length = dst.length := by
  unfold copyBytes at h
  by_cases hb : dstOffset ≤ dst.length ∧ count ≤ dst.length - dstOffset ∧
      srcOffset ≤ src.length ∧ count ≤ src.length - srcOffset ∧ count ≤ maxU64
  · simp only [hb, if_true] at h
    injection h with hout
    subst hout
    have htake : (dst.take dstOffset).length = dstOffset := by
      simp [List.length_take, Nat.min_eq_left hb.1]
    have hpart : ((src.drop srcOffset).take count).length = count := by
      simp [List.length_take, List.length_drop, Nat.min_eq_left hb.2.2.2.1]
    have hdrop : (dst.drop (dstOffset + count)).length = dst.length - (dstOffset + count) := by
      simp [List.length_drop]
    have hsum : dstOffset + count ≤ dst.length := by
      have : count ≤ dst.length - dstOffset := hb.2.1
      omega
    simp [List.length_append, htake, hpart, hdrop]
    omega
  · simp [hb] at h

theorem copyBytes_oob_traps
    {dst src : List Nat} {dstOffset srcOffset count : Nat}
    (h : ¬ (dstOffset ≤ dst.length ∧ count ≤ dst.length - dstOffset ∧
      srcOffset ≤ src.length ∧ count ≤ src.length - srcOffset ∧
      count ≤ maxU64)) :
    copyBytes dst src dstOffset srcOffset count = .trap .r0001 := by
  unfold copyBytes
  simp [h]

#guard checkedCopyRange 8 8 2 3 4 == .ok ()
#guard checkedCopyRange 8 8 6 0 3 == .trap .r0001
#guard checkedCopyRange 8 8 0 6 3 == .trap .r0001
#guard checkedCopyRange 8 8 0 0 (maxU64 + 1) == .trap .r0001
#guard arrayCopy ⟨1, 8⟩ ⟨1, 8⟩ 2 3 4 == .ok ()
#guard arrayCopy ⟨1, 8⟩ ⟨1, 8⟩ 6 0 3 == .trap .r0001
#guard arrayCopy ⟨1, 8⟩ ⟨2, 8⟩ 0 0 1 == .trap .r0001
#guard arrayCopy ⟨0, 8⟩ ⟨0, 8⟩ 0 0 1 == .trap .r0001
#guard arrayCopy ⟨(maxU64 / 2 + 1), 8⟩ ⟨(maxU64 / 2 + 1), 8⟩ 0 0 0 == .trap .r0002
#guard copyBytes [1,2,3,4] [9,8] 1 0 2 == .ok [1,9,8,4]
#guard copyBytes [1,2,3,4] [9,8] 3 0 2 == .trap .r0001

/-! ## Allocator capacity, alignment, size classes, heap stats -/

theorem alignUp16_ok_props {size cap : Nat} (h : alignUp16 size = some cap) :
    16 ≤ cap ∧ cap % 16 = 0 ∧ size ≤ cap ∧ cap ≤ maxU64 - 16 := by
  unfold alignUp16 heapHeaderBytes at h
  by_cases h0 : size = 0
  · simp only [h0, if_true, Option.some.injEq] at h
    subst cap
    subst size
    refine ⟨by decide, by decide, by decide, by decide⟩
  · simp only [h0, if_false] at h
    by_cases hm : size % 16 = 0
    · simp only [hm, if_true] at h
      split at h
      · simp at h
      · rename_i hle
        simp only [Option.some.injEq] at h
        subst cap
        refine ⟨by omega, hm, by omega, by omega⟩
    · simp only [hm, if_false] at h
      split at h
      · simp at h
      · rename_i hle
        simp only [Option.some.injEq] at h
        subst cap
        have hmodlt : size % 16 < 16 := Nat.mod_lt size (by decide)
        refine ⟨by omega, by omega, by omega, by omega⟩

theorem alignUp16_zero : alignUp16 0 = some 16 := rfl

theorem allocCapacity_props {size cap : Nat}
    (h : allocCapacity size = .ok cap) :
    16 ≤ cap ∧ cap % 16 = 0 ∧ size ≤ cap ∧ cap ≤ maxU64 - 16 := by
  unfold allocCapacity at h
  cases hfun : alignUp16 size with
  | none => simp [hfun] at h
  | some c =>
      simp [hfun] at h
      subst cap
      exact alignUp16_ok_props hfun

theorem allocCapacity_zero : allocCapacity 0 = .ok 16 := rfl

theorem allocCapacity_overflow_null {size : Nat}
    (h : size > maxU64 - 16) : allocCapacity size = .null := by
  unfold allocCapacity
  cases hfun : alignUp16 size with
  | none => rfl
  | some c =>
      have hp := alignUp16_ok_props hfun
      have _hle : size ≤ c := hp.2.2.1
      have _hc : c ≤ maxU64 - 16 := hp.2.2.2
      exfalso
      omega

theorem allocBlockAt_ok_props {cursor size : Nat} {b : AllocBlock}
    (h : allocBlockAt cursor size = some b) :
    cursor % 16 = 0 ∧ b.payload = cursor + 16 ∧
    b.payload % 16 = 0 ∧ 16 ≤ b.capacity ∧ b.capacity % 16 = 0 ∧
    size ≤ b.capacity ∧ b.payload + b.capacity ≤ maxU64 := by
  unfold allocBlockAt at h
  cases hfun : alignUp16 size with
  | none => simp [hfun] at h
  | some cap =>
      simp only [hfun] at h
      split at h
      · rename_i hcond
        simp only [Option.some.injEq] at h
        subst b
        have hp := alignUp16_ok_props hfun
        rcases hcond with ⟨halign, hrange⟩
        unfold heapAlignment at halign
        unfold heapHeaderBytes at hrange ⊢
        refine ⟨halign, rfl, ?_, hp.1, hp.2.1, hp.2.2.1, hrange⟩
        change (cursor + 16) % 16 = 0
        omega
      · simp at h

theorem allocBlockAt_zero_size {cursor : Nat}
    (halign : cursor % 16 = 0) (hrange : cursor + 32 ≤ maxU64) :
    allocBlockAt cursor 0 = some { payload := cursor + 16, capacity := 16 } := by
  unfold allocBlockAt alignUp16 heapAlignment heapHeaderBytes
  have hr : cursor + 16 + 16 ≤ maxU64 := by omega
  simp [halign, hr]

theorem allocBlockAt_misaligned_null {cursor size : Nat}
    (h : cursor % 16 ≠ 0) : allocBlockAt cursor size = none := by
  unfold allocBlockAt heapAlignment
  cases alignUp16 size with
  | none => rfl
  | some cap =>
      simp [h]

theorem divBy16_le_256 {a : Nat} (h : a ≤ 4096) : a / 16 ≤ 256 := by
  by_cases hc : a / 16 ≤ 256
  · exact hc
  · exfalso
    have hge : 257 ≤ a / 16 := by omega
    have _hmul : 257 * 16 ≤ (a / 16) * 16 := Nat.mul_le_mul_right 16 hge
    have _hself := Nat.div_mul_le_self a 16
    omega

theorem divBy16_ge_one {a : Nat} (h : 16 ≤ a) : 1 ≤ a / 16 := by
  by_cases hc : 1 ≤ a / 16
  · exact hc
  · exfalso
    have hz : a / 16 = 0 := by omega
    have _hself := Nat.div_mul_le_self a 16
    omega

theorem divBy16_le_32 {a : Nat} (h : a ≤ 512) : a / 16 ≤ 32 := by
  by_cases hc : a / 16 ≤ 32
  · exact hc
  · exfalso
    have hge : 33 ≤ a / 16 := by omega
    have _hmul : 33 * 16 ≤ (a / 16) * 16 := Nat.mul_le_mul_right 16 hge
    have _hself := Nat.div_mul_le_self a 16
    omega

theorem sizeClass_bounds {capacity cls : Nat}
    (h : sizeClass capacity = some cls) :
    cls < 256 ∧ cls < heapSmallClasses ∧
    (cls + 1) * 16 = capacity ∧ 16 ≤ capacity ∧ capacity ≤ 4096 := by
  unfold sizeClass heapAlignment heapMaxSmall at h
  by_cases hb : 16 ≤ capacity ∧ capacity ≤ 4096 ∧ capacity % 16 = 0
  · simp [hb] at h
    subst cls
    rcases hb with ⟨hge, hle, hmod⟩
    have _hdiv := divBy16_le_256 hle
    have _hdivge := divBy16_ge_one hge
    have _hdecomp := Nat.div_add_mod capacity 16
    unfold heapSmallClasses
    refine ⟨by omega, by omega, by omega, hge, hle⟩
  · simp [hb] at h

theorem sizeClass_invalid {capacity : Nat}
    (h : ¬ (16 ≤ capacity ∧ capacity ≤ 4096 ∧ capacity % 16 = 0)) :
    sizeClass capacity = none := by
  unfold sizeClass heapAlignment heapMaxSmall
  simp [h]

theorem cacheClass_bounds {capacity cls : Nat}
    (h : cacheClass capacity = some cls) :
    cls < 32 ∧ cls < heapCacheClasses ∧
    (cls + 1) * 16 = capacity ∧ 16 ≤ capacity ∧ capacity ≤ 512 := by
  unfold cacheClass heapAlignment heapCacheMax at h
  by_cases hb : 16 ≤ capacity ∧ capacity ≤ 512 ∧ capacity % 16 = 0
  · simp [hb] at h
    subst cls
    rcases hb with ⟨hge, hle, hmod⟩
    have _hdiv := divBy16_le_32 hle
    have _hdivge := divBy16_ge_one hge
    have _hdecomp := Nat.div_add_mod capacity 16
    unfold heapCacheClasses
    refine ⟨by omega, by omega, by omega, hge, hle⟩
  · simp [hb] at h

theorem heapStatsRequestOk_ok {outIsNull : Bool} {size : Nat}
    (h : heapStatsRequestOk outIsNull size = true) :
    outIsNull = false ∧ 80 ≤ size := by
  unfold heapStatsRequestOk at h
  cases outIsNull <;> simp_all [heapStatsBytes]

theorem heapStatsRequestOk_fail_null {size : Nat} :
    heapStatsRequestOk true size = false := by
  simp [heapStatsRequestOk]

theorem heapStatsRequestOk_fail_short {size : Nat} (h : size < 80) :
    heapStatsRequestOk false size = false := by
  unfold heapStatsRequestOk heapStatsBytes
  simp [Nat.not_le.mpr h]

theorem heapStatsRequest_null_einval (size : Nat) :
    heapStatsRequestStatus true size = -22 := by
  unfold heapStatsRequestStatus heapStatsRequestOk errEINVAL
  simp

theorem heapStatsRequest_short_einval {size : Nat} (h : size < 80) :
    heapStatsRequestStatus false size = -22 := by
  unfold heapStatsRequestStatus heapStatsRequestOk heapStatsBytes errEINVAL
  simp [Nat.not_le.mpr h]

theorem heapStatsRequest_ok_status {size : Nat} (h : 80 ≤ size) :
    heapStatsRequestStatus false size = 0 := by
  unfold heapStatsRequestStatus heapStatsRequestOk heapStatsBytes
  simp [h]

#guard allocCapacity 0 == .ok 16
#guard allocCapacity 1 == .ok 16
#guard allocCapacity 16 == .ok 16
#guard allocCapacity 17 == .ok 32
#guard allocCapacity 4097 == .ok 4112
#guard allocCapacity (maxU64) == .null
#guard alignUp16 0 == some 16
#guard alignUp16 17 == some 32
#guard alignUp16 maxU64 == none
#guard allocBlockAt 16 17 == some { payload := 32, capacity := 32 }
#guard allocBlockAt 1 16 == none
#guard sizeClass 16 == some 0
#guard sizeClass 4096 == some 255
#guard sizeClass 4112 == none
#guard cacheClass 512 == some 31
#guard cacheClass 528 == none
#guard heapStatsRequestStatus true 80 == -22
#guard heapStatsRequestStatus false 79 == -22
#guard heapStatsRequestStatus false 80 == 0

/-! ## Handle encoding, bounds, and lookup -/

theorem decodeSlotRaw_lt_max (token : Nat) : decodeSlotRaw token < handleMaxSlots := by
  unfold decodeSlotRaw handleMaxSlots handleBaseSlots handleExtShift handleExt2Shift
  have h1 : token % 4096 < 4096 := Nat.mod_lt token (by decide)
  have h2 : (token / 2 ^ 43) % 16 < 16 := Nat.mod_lt _ (by decide)
  have h3 : (token / 2 ^ 47) % 16 < 16 := Nat.mod_lt _ (by decide)
  omega

theorem decodeSlotRaw_le_mask (token : Nat) :
    decodeSlotRaw token < 1048576 := decodeSlotRaw_lt_max token

theorem decodeGenRaw_lt (token : Nat) : decodeGenRaw token < handleGenMod := by
  unfold decodeGenRaw handleGenMod handleBaseSlots
  exact Nat.mod_lt _ (by decide)

theorem encodeHandleRaw_valid_lt {h : Handle}
    (hv : h.Valid) : encodeHandleRaw h < 2 ^ 51 := by
  unfold Handle.Valid handleGenMod handleMaxSlots at hv
  unfold encodeHandleRaw handleBaseSlots handleExtShift handleExt2Shift handleGenMod
  have _hg : h.gen < 2 ^ 31 := by omega
  have _hs : h.slot < 1048576 := hv.2
  have h1 : h.slot % 4096 < 4096 := Nat.mod_lt _ (by decide)
  have h2 : (h.slot / 4096) % 16 < 16 := Nat.mod_lt _ (by decide)
  have h3 : (h.slot / 65536) % 16 < 16 := Nat.mod_lt _ (by decide)
  have h4 : h.gen % 2 ^ 31 < 2 ^ 31 := Nat.mod_lt _ (by decide)
  have _hp51 : (2 ^ 51 : Nat) = 2251799813685248 := by decide
  have _hp47 : (2 ^ 47 : Nat) = 140737488355328 := by decide
  have _hp43 : (2 ^ 43 : Nat) = 8796093022208 := by decide
  omega

theorem encodeHandle_ok {h : Handle} (hv : h.Valid) :
    encodeHandle h = some (encodeHandleRaw h) := by
  unfold encodeHandle
  have hv' : h.gen < handleGenMod ∧ h.slot < handleMaxSlots := hv
  simp [hv']

theorem encodeHandle_reject_gen {h : Handle} (hg : handleGenMod ≤ h.gen) :
    encodeHandle h = none := by
  unfold handleGenMod at hg
  unfold encodeHandle handleGenMod
  have hnot : ¬ h.gen < 2 ^ 31 := by omega
  simp [hnot]

theorem encodeHandle_reject_slot {h : Handle} (hs : handleMaxSlots ≤ h.slot) :
    encodeHandle h = none := by
  unfold handleMaxSlots at hs
  unfold encodeHandle handleMaxSlots
  have hnot : ¬ h.slot < 1048576 := by omega
  simp [hnot]

theorem encodeHandle_fits {h : Handle} {token : Nat}
    (hget : encodeHandle h = some token) : handleFitsTokenRange token := by
  unfold encodeHandle at hget
  by_cases hv : h.gen < handleGenMod ∧ h.slot < handleMaxSlots
  · simp [hv] at hget
    subst token
    unfold handleFitsTokenRange
    exact encodeHandleRaw_valid_lt hv
  · simp [hv] at hget

theorem encodeHandle_base_slot {gen slot : Nat}
    (hg : gen < handleGenMod) (hs : slot < handleBaseSlots) :
    encodeHandleRaw ⟨gen, slot⟩ = gen * 4096 + slot := by
  unfold handleGenMod at hg
  unfold handleBaseSlots at hs
  unfold encodeHandleRaw handleBaseSlots handleGenMod handleExtShift handleExt2Shift
  have hmodslot : slot % 4096 = slot := Nat.mod_eq_of_lt hs
  have hdiv : slot / 4096 = 0 := Nat.div_eq_of_lt hs
  have hdiv1 : slot / 4096 % 16 = 0 := by simp [hdiv]
  have hdiv2 : slot / 65536 = 0 := by
    apply Nat.div_eq_of_lt
    omega
  have hgen : gen % 2 ^ 31 = gen := Nat.mod_eq_of_lt hg
  simp [hmodslot, hgen, hdiv1, hdiv2]
  omega

theorem nextGeneration_lt (g : Nat) : nextGeneration g < handleGenMod := by
  unfold nextGeneration handleGenMod
  exact Nat.mod_lt _ (by decide)

theorem nextGeneration_ne_self {g : Nat} (_hg : g < handleGenMod) :
    nextGeneration g ≠ g := by
  unfold nextGeneration handleGenMod at *
  intro heq
  have hle : g + 1 ≤ 2 ^ 31 := by omega
  by_cases hlt : g + 1 < 2 ^ 31
  · rw [Nat.mod_eq_of_lt hlt] at heq
    omega
  · have heq_m : g + 1 = 2 ^ 31 := by omega
    rw [heq_m, Nat.mod_self] at heq
    omega

theorem lookupHandle_invalid_slot {cap : Nat} {entries : List HandleEntry}
    {h : Handle} (hs : cap ≤ h.slot) : lookupHandle cap entries h = none := by
  unfold lookupHandle
  have hnot : ¬ h.slot < cap := by omega
  simp [hnot]

theorem lookupHandle_empty {cap : Nat} {entries : List HandleEntry}
    {h : Handle} (hlt : entries.length ≤ h.slot) :
    lookupHandle cap entries h = none := by
  unfold lookupHandle
  by_cases hbase : h.gen < handleGenMod ∧ h.slot < cap ∧ cap ≤ handleMaxSlots
  · simp only [hbase, if_true]
    have hnone : entries[h.slot]? = none := List.getElem?_eq_none hlt
    simp [hnone]
  · simp [hbase]

theorem lookupHandle_wrong_gen {cap : Nat} {entries : List HandleEntry}
    {h : Handle} {idx : Nat} {e : HandleEntry}
    (hget : entries[idx]? = some e) (hidx : h.slot = idx)
    (hne : e.gen ≠ h.gen) :
    lookupHandle cap entries h = none := by
  unfold lookupHandle
  by_cases hbase : h.gen < handleGenMod ∧ h.slot < cap ∧ cap ≤ handleMaxSlots
  · simp only [hbase, if_true, hidx, hget]
    have hfalse : ¬ (e.present ∧ e.gen = h.gen) := by
      intro hc; exact hne hc.2
    simp [hfalse]
  · simp [hbase]

theorem lookupHandle_accept_props {cap : Nat} {entries : List HandleEntry}
    {tok : Handle} {obj : Nat}
    (hlook : lookupHandle cap entries tok = some obj) :
    tok.gen < handleGenMod ∧ tok.slot < cap ∧ cap ≤ handleMaxSlots ∧
    tok.slot < handleMaxSlots ∧ ∃ e, entries[tok.slot]? = some e ∧
      e.present = true ∧ e.gen = tok.gen ∧ e.objectId = obj := by
  unfold lookupHandle at hlook
  by_cases hbase : tok.gen < handleGenMod ∧ tok.slot < cap ∧ cap ≤ handleMaxSlots
  · simp only [hbase, if_true] at hlook
    cases hget : entries[tok.slot]? with
    | none => simp [hget] at hlook
    | some e =>
        simp only [hget] at hlook
        by_cases hmatch : e.present ∧ e.gen = tok.gen
        · simp [hmatch] at hlook
          subst hlook
          exact ⟨hbase.1, hbase.2.1, hbase.2.2, by omega, e, rfl,
            hmatch.1, hmatch.2, rfl⟩
        · simp [hmatch] at hlook
  · simp [hbase] at hlook

theorem handleAccept_false_of_stale {cap : Nat} {entries : List HandleEntry}
    {h : Handle} (hnot : lookupHandle cap entries h = none) :
    handleAccept cap entries h = false := by
  unfold handleAccept
  simp [hnot]

#guard encodeHandle ⟨0, 0⟩ == some 0
#guard encodeHandle ⟨0, 4095⟩ == some 4095
#guard encodeHandle ⟨1, 0⟩ == some 4096
#guard encodeHandle ⟨2, 5⟩ == some 8197
#guard encodeHandle ⟨0, 4096⟩ == some (2 ^ 43)
#guard encodeHandle ⟨0, 65536⟩ == some (2 ^ 47)
#guard encodeHandle ⟨handleGenMod, 0⟩ == none
#guard encodeHandle ⟨0, handleMaxSlots⟩ == none
#guard decodeSlotRaw (encodeHandleRaw ⟨3, 70000⟩) == 70000
#guard decodeGenRaw (encodeHandleRaw ⟨3, 70000⟩) == 3
#guard decodeSlotRaw (encodeHandleRaw ⟨0, handleMaxSlots - 1⟩) == handleMaxSlots - 1
#guard nextGeneration 0 == 1
#guard nextGeneration (handleGenMod - 1) == 0
#guard lookupHandle 4 [(HandleEntry.mk true 99 0)] ⟨0, 0⟩ == some 99
#guard lookupHandle 4 [(HandleEntry.mk true 99 1)] ⟨0, 0⟩ == none
#guard lookupHandle 4 [(HandleEntry.mk false 99 0)] ⟨0, 0⟩ == none
#guard lookupHandle 4 [(HandleEntry.mk true 99 0)] ⟨0, 4⟩ == none
#guard handleAccept 4 [(HandleEntry.mk true 99 0)] ⟨1, 0⟩ == false

/-! ## Syscall and ABI register conventions -/

theorem abiLayout_argument_count (a : Arch) :
    (abiLayout a).argRegs.length = 6 ∨ (abiLayout a).argRegs.length = 8 := by
  cases a <;> simp [abiLayout]

theorem abiLayout_stack_align_16 (a : Arch) :
    (abiLayout a).stackAlign = 16 := by
  cases a <;> rfl

theorem abiLayout_argRegs_length (a : Arch) :
    (abiLayout a).argRegs.length = 6 ∨ (abiLayout a).argRegs.length = 8 :=
  abiLayout_argument_count a

def countOcc (x : String) : List String → Nat
  | [] => 0
  | y :: ys => (if y = x then 1 else 0) + countOcc x ys

theorem abiLayout_argRegs_distinct (a : Arch) :
    ((abiLayout a).argRegs.all fun r => countOcc r (abiLayout a).argRegs = 1) = true := by
  cases a <;> decide

theorem abiLayout_calleeSaved_distinct (a : Arch) :
    ((abiLayout a).calleeSaved.all fun r =>
      countOcc r (abiLayout a).calleeSaved = 1) = true := by
  cases a <;> decide

theorem abiLayout_arg_callee_disjoint (a : Arch) :
    ∀ r, r ∈ (abiLayout a).argRegs → r ∉ (abiLayout a).calleeSaved := by
  intro r hr hc
  cases a <;> simp [abiLayout] at hr hc <;>
    rcases hr with rfl | rfl | rfl | rfl | rfl | rfl | rfl | rfl <;>
    simp_all

theorem abiLayout_riscv64_layout :
    (abiLayout .riscv64).retReg = "a0" ∧
    (abiLayout .riscv64).syscallNrReg = "a7" ∧
    (abiLayout .riscv64).syscallInstr = "ecall" ∧
    (abiLayout .riscv64).strFirstRegs = ["a0", "a1"] ∧
    (abiLayout .riscv64).strSecondRegs = ["a2", "a3"] ∧
    (abiLayout .riscv64).strReturnRegs = ["a0", "a1"] := by
  decide

theorem riscv64_syscall_numbers :
    syscallNumber .riscv64 .read = some 63 ∧
    syscallNumber .riscv64 .write = some 64 ∧
    syscallNumber .riscv64 .futex = some 98 ∧
    syscallNumber .riscv64 .exitGroup = some 94 ∧
    syscallNumber .riscv64 .mmap = some 222 ∧
    syscallNumber .riscv64 .access = none ∧
    syscallNumber .riscv64 .archPrctl = none := by
  decide

theorem abiLayout_x64_layout :
    (abiLayout .x86_64).retReg = "rax" ∧
    (abiLayout .x86_64).syscallNrReg = "rax" ∧
    (abiLayout .x86_64).syscallInstr = "syscall" ∧
    (abiLayout .x86_64).strFirstRegs = ["rdi", "rsi"] ∧
    (abiLayout .x86_64).strSecondRegs = ["rdx", "rcx"] ∧
    (abiLayout .x86_64).strReturnRegs = ["rax", "rdx"] := by
  decide

theorem abiLayout_arm64_layout :
    (abiLayout .arm64).retReg = "x0" ∧
    (abiLayout .arm64).syscallNrReg = "x8" ∧
    (abiLayout .arm64).syscallInstr = "svc #0" ∧
    (abiLayout .arm64).strFirstRegs = ["x0", "x1"] ∧
    (abiLayout .arm64).strSecondRegs = ["x2", "x3"] ∧
    (abiLayout .arm64).strReturnRegs = ["x0", "x1"] := by
  decide

theorem strDescriptor_layout :
    strFieldOffsetData = 0 ∧ strFieldOffsetLen = 8 ∧
    strDescriptorBytes = 16 := by
  decide

theorem x64_syscall_write : syscallNumber .x86_64 .write = some 1 := rfl
theorem arm64_syscall_write : syscallNumber .arm64 .write = some 64 := rfl
theorem x64_syscall_mmap : syscallNumber .x86_64 .mmap = some 9 := rfl
theorem arm64_syscall_mmap : syscallNumber .arm64 .mmap = some 222 := rfl
theorem x64_syscall_exitGroup : syscallNumber .x86_64 .exitGroup = some 231 := rfl
theorem arm64_syscall_exitGroup : syscallNumber .arm64 .exitGroup = some 94 := rfl
theorem x64_syscall_futex : syscallNumber .x86_64 .futex = some 202 := rfl
theorem arm64_syscall_futex : syscallNumber .arm64 .futex = some 98 := rfl
theorem x64_syscall_clockGettime : syscallNumber .x86_64 .clockGettime = some 228 := rfl
theorem arm64_syscall_clockGettime : syscallNumber .arm64 .clockGettime = some 113 := rfl
theorem x64_uses_access_getcwd : syscallNumber .x86_64 .access = some 21 ∧
    syscallNumber .x86_64 .getcwd = some 79 := by decide
theorem arm64_uses_faccessat_getcwd : syscallNumber .arm64 .faccessat = some 48 ∧
    syscallNumber .arm64 .getcwd = some 17 := by decide

theorem syscallNumber_deterministic (a : Arch) (s : Syscall) :
    syscallNumber a s = syscallNumber a s := rfl

theorem decodeSyscallReturn_nonneg {raw : Int} (h : 0 ≤ raw) :
    decodeSyscallReturn raw = .value raw := by
  unfold decodeSyscallReturn
  have hnot : ¬ (-4095 ≤ raw ∧ raw < 0) := by omega
  simp [hnot]

theorem decodeSyscallReturn_zero : decodeSyscallReturn 0 = .value 0 := by
  apply decodeSyscallReturn_nonneg
  decide

theorem decodeSyscallReturn_error {e : Nat} (h1 : 1 ≤ e) (h2 : e ≤ 4095) :
    decodeSyscallReturn (-(Int.ofNat e)) = .error e := by
  unfold decodeSyscallReturn
  have hb1 : (1 : Int) ≤ Int.ofNat e := Int.ofNat_le.mpr h1
  have hb2 : Int.ofNat e ≤ 4095 := Int.ofNat_le.mpr h2
  have hrange : (-4095 : Int) ≤ -(Int.ofNat e) ∧ -(Int.ofNat e) < 0 := by omega
  have htoNat : Int.toNat (-( -(Int.ofNat e))) = e := by simp
  rw [if_pos hrange, htoNat]

theorem decodeSyscallReturn_eintr : decodeSyscallReturn (-4) = .error 4 := by
  decide

theorem decodeSyscallReturn_etimedout : decodeSyscallReturn (-110) = .error 110 := by
  decide

theorem decodeSyscallReturn_ecanceled : decodeSyscallReturn (-125) = .error 125 := by
  decide

theorem decodeSyscallReturn_positive_value : decodeSyscallReturn 4096 = .value 4096 := by
  decide

#guard (abiLayout .x86_64).argRegs == ["rdi", "rsi", "rdx", "rcx", "r8", "r9"]
#guard (abiLayout .arm64).argRegs ==
    ["x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7"]
#guard (abiLayout .riscv64).argRegs ==
    ["a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7"]
#guard (abiLayout .x86_64).stackAlign == 16
#guard (abiLayout .arm64).stackAlign == 16
#guard (abiLayout .riscv64).stackAlign == 16
#guard argRegAt .x86_64 0 == some "rdi"
#guard argRegAt .arm64 7 == some "x7"
#guard argRegAt .arm64 8 == none
#guard argRegAt .riscv64 0 == some "a0"
#guard argRegAt .riscv64 7 == some "a7"
#guard argRegAt .riscv64 8 == none
#guard strFieldOffsetData == 0
#guard strFieldOffsetLen == 8
#guard syscallNumber .x86_64 .write == some 1
#guard syscallNumber .arm64 .write == some 64
#guard syscallNumber .x86_64 .mmap == some 9
#guard syscallNumber .arm64 .mmap == some 222
#guard syscallNumber .arm64 .archPrctl == none
#guard syscallNumber .arm64 .nanosleep == none
#guard syscallNumber .riscv64 .write == some 64
#guard syscallNumber .riscv64 .futex == some 98
#guard syscallNumber .riscv64 .exitGroup == some 94
#guard syscallNumber .riscv64 .nanosleep == some 101
#guard syscallNumber .riscv64 .access == none
#guard decodeSyscallReturn 0 == .value 0
#guard decodeSyscallReturn 42 == .value 42
#guard decodeSyscallReturn (-22) == .error 22
#guard decodeSyscallReturn (-125) == .error 125
#guard errEINVAL == -22
#guard errETIMEDOUT == -110
#guard errECANCELED == -125

end Lore.RuntimeAbi
