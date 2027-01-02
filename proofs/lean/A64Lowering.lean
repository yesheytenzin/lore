import Semantics
import A64Semantics
import Interp

/-!
# Bounded AArch64 scalar instruction-selection and lowering refinement slice

This module mirrors `X64Lowering.lean` for the bounded AArch64 scalar subset:
it connects the formal scalar stack-machine IR (`Lore.Semantics`) to actual
AArch64 machine words emitted by `A64Encode.lean`, decoded by `A64Decode.lean`
and executed by the small-step machine in `A64Semantics.lean`.

Deliberately bounded and fail-closed:

* scalar IR types `i64`, `u64`, `bool`;
* literals, local/global loads and stores, dup/pop/nop/label,
  add/sub/mul/div/mod on `i64`/`u64` with explicit signed-overflow and
  divide-by-zero / `INT64_MIN / -1` trap outcomes (`udf`),
  equality/inequality comparisons on all supported scalar types and unsigned
  relational comparisons on `u64`, `jmp`/`jz`/`jnz`, 0- and 1-argument direct calls
  under an explicit `CalleeContract`, `ret`, and direct `print_nl`
  (`write` syscall 64);
* unsupported types, opcodes, builtins and larger call signatures fail closed
  in the support gate;
* no whole-program/interprocedural callee-body simulation, no production
  `ElfA64`/`A64Emit`/ELF/linker/loader/kernel/print-formatter refinement, and
  no other architecture.

All proofs are constructive and use only Lean's standard kernel axioms.
-/

namespace Lore.A64Lowering

open Lore.Semantics
open Lore.A64Encode
open Lore.A64Decode
open Lore.A64Semantics

/-! ## Supported subset gate -/

def supportedTy : Ty → Bool
  | .bool | .i64 | .u64 => true
  | _ => false

def supportedBinaryTy : Ty → Bool
  | .i64 | .u64 => true
  | _ => false

def supportedCmp (op : CmpOp) (ty : Ty) : Bool :=
  match op, ty with
  | .eq, .bool | .ne, .bool => true
  | .eq, .i64 | .ne, .i64 => true
  | .eq, .u64 | .ne, .u64 => true
  | .lt, .u64 | .le, .u64 | .gt, .u64 | .ge, .u64 => true
  | _, _ => false

def supportedInstr (ins : Lore.Semantics.Instr) : Bool :=
  match ins with
  | .nop | .label _ => true
  | .pushBool _ | .pushI64 _ | .pushU64 _ => true
  | .pushI32 _ | .pushU32 _ => false
  | .loadLocal _ ty | .storeLocal _ ty => supportedTy ty
  | .loadGlobal _ ty | .storeGlobal _ ty => supportedTy ty
  | .unary _ _ => false
  | .binary _ ty => supportedBinaryTy ty
  | .cmp op ty => supportedCmp op ty
  | .dup | .pop => true
  | .jmp _ | .jz _ | .jnz _ => true
  | .call _ argTys retTy =>
      argTys.length ≤ 1 && argTys.all supportedTy && supportedTy retTy
  | .callBuiltin id argTys retTy =>
      id = 6 && argTys.isEmpty && supportedTy retTy
  | .ret => true

def boundedFrame (P : Program) : Bool :=
  P.localTys.length ≤ 4096 && P.globalTys.length ≤ 4096 &&
    P.code.size ≤ 4096 &&
    P.stackTypes.all (fun ts => ts.length ≤ 4096) &&
    P.code.toList.all (fun ins =>
      match ins with
      | .call _ argTys _ => argTys.length ≤ 6
      | _ => true)

def supportedProgram (P : Program) : Bool :=
  boundedFrame P &&
  P.localTys.all supportedTy &&
  P.globalTys.all supportedTy &&
  P.stackTypes.all (fun ts => ts.all supportedTy) &&
  P.code.toList.all supportedInstr

/-! ## Scalar value encoding in machine slots -/

def valBits : Val → U64
  | .bool b => if b then 1#64 else 0#64
  | .i64 v => v
  | .u64 v => v
  | .i32 v => BitVec.zeroExtend 64 v
  | .u32 v => BitVec.zeroExtend 64 v

def bitsToVal : Ty → U64 → Option Val
  | .bool => fun b =>
      if b = 0#64 then some (.bool false)
      else if b = 1#64 then some (.bool true)
      else none
  | .i64 => fun b => some (.i64 b)
  | .u64 => fun b => some (.u64 b)
  | _ => fun _ => none

theorem bitsToVal_bool (b : Bool) :
    bitsToVal .bool (if b then 1#64 else 0#64) = some (.bool b) := by
  cases b <;> rfl

theorem bitsToVal_valBits (ty : Ty) (v : Val)
    (hty : supportedTy ty = true) (hv : valTy v = ty) :
    bitsToVal ty (valBits v) = some v := by
  cases v with
  | bool b =>
      simp only [valTy] at hv
      subst hv
      simpa [valBits] using bitsToVal_bool b
  | i64 x =>
      simp only [valTy] at hv
      subst hv
      rfl
  | u64 x =>
      simp only [valTy] at hv
      subst hv
      rfl
  | i32 x =>
      simp [valTy] at hv; subst hv; simp [supportedTy] at hty
  | u32 x =>
      simp [valTy] at hv; subst hv; simp [supportedTy] at hty

theorem valBits_bitsToVal {ty : Ty} {b : U64} {v : Val}
    (h : bitsToVal ty b = some v) : valBits v = b := by
  cases ty with
  | bool =>
      simp only [bitsToVal] at h
      split at h
      · rename_i hb
        injection h with hv
        subst hv
        simp [valBits, hb]
      · split at h
        · rename_i h0 hb
          injection h with hv
          subst hv
          simp [valBits, hb]
        · cases h
  | i64 =>
      simp only [bitsToVal] at h
      injection h with hv
      subst hv
      rfl
  | u64 =>
      simp only [bitsToVal] at h
      injection h with hv
      subst hv
      rfl
  | i32 => simp [bitsToVal] at h
  | u32 => simp [bitsToVal] at h

theorem supportedTy_of_bitsToVal {ty : Ty} {b : U64} {v : Val}
    (h : bitsToVal ty b = some v) : supportedTy ty = true := by
  cases ty with
  | bool => rfl
  | i64 => rfl
  | u64 => rfl
  | i32 => simp [bitsToVal] at h
  | u32 => simp [bitsToVal] at h

/-! ## Memory layout and frame relation -/

def arenaBase : Nat := 0x100000
def globalRegion : Nat := 0x10000
def slotRegion : Nat := 0x20000

def localAddr (i : Nat) : Nat := arenaBase + 8 * i
def globalAddr (i : Nat) : Nat := arenaBase + globalRegion + 8 * i
def slotAddr (d : Nat) : Nat := arenaBase + slotRegion + 8 * d

def arenaRegBits : U64 := BitVec.ofNat 64 arenaBase
def globalRegBits : U64 := BitVec.ofNat 64 (arenaBase + globalRegion)
def slotRegBits : U64 := BitVec.ofNat 64 (arenaBase + slotRegion)

def LocalsOn (mem : Nat → U8) (locals : List Val) : Prop :=
  ∀ i v, locals[i]? = some v → read64 mem (localAddr i) = valBits v

def GlobalsOn (mem : Nat → U8) (globals : List Val) : Prop :=
  ∀ i v, globals[i]? = some v → read64 mem (globalAddr i) = valBits v

def StackOn (mem : Nat → U8) (stack : List Val) : Prop :=
  ∀ i v, stack[i]? = some v →
    read64 mem (slotAddr (stack.length - 1 - i)) = valBits v

def FrameRelated (P : Program) (codeBase codeOff sp : Nat)
    (m : Machine) (stack locals globals : List Val) : Prop :=
  getReg m.regs x19 = arenaRegBits ∧
  getReg m.regs x20 = globalRegBits ∧
  getReg m.regs x21 = slotRegBits ∧
  m.pc = codeBase + codeOff ∧
  LocalsOn m.mem locals ∧
  GlobalsOn m.mem globals ∧
  StackOn m.mem stack ∧
  locals.length ≤ 4096 ∧ globals.length ≤ 4096 ∧ stack.length ≤ 4096

theorem read64_write64_disjointA64 (mem : Nat → U8) (wa wa2 : Nat) (v : U64)
    (h : wa2 + 8 ≤ wa ∨ wa + 8 ≤ wa2) :
    read64 (write64 mem wa v) wa2 = read64 mem wa2 := by
  apply BitVec.eq_of_toNat_eq
  unfold read64
  have hbyte : ∀ i : Nat, i < 8 →
      write64 mem wa v (wa2 + i) = mem (wa2 + i) := by
    intro i hi
    unfold write64
    have hnot : ¬ (wa ≤ wa2 + i ∧ wa2 + i < wa + 8) := by omega
    simp [hnot]
  have h0 : write64 mem wa v wa2 = mem wa2 := by
    simpa using hbyte 0 (by decide)
  have h1 := hbyte 1 (by decide)
  have h2 := hbyte 2 (by decide)
  have h3 := hbyte 3 (by decide)
  have h4 := hbyte 4 (by decide)
  have h5 := hbyte 5 (by decide)
  have h6 := hbyte 6 (by decide)
  have h7 := hbyte 7 (by decide)
  simp only [h0, h1, h2, h3, h4, h5, h6, h7, BitVec.toNat_ofNat]

theorem local_slot_disjoint (i d : Nat) (hi : i < 4096) :
    localAddr i + 8 ≤ slotAddr d ∨ slotAddr d + 8 ≤ localAddr i := by
  unfold localAddr slotAddr arenaBase slotRegion; omega

theorem global_slot_disjoint {j d : Nat} (hj : j < 4096) (hd : d < 4096) :
    globalAddr j + 8 ≤ slotAddr d ∨ slotAddr d + 8 ≤ globalAddr j := by
  unfold globalAddr slotAddr arenaBase globalRegion slotRegion; omega

theorem local_global_disjoint {i j : Nat} (hi : i < 4096) (hj : j < 4096) :
    localAddr i + 8 ≤ globalAddr j ∨ globalAddr j + 8 ≤ localAddr i := by
  unfold localAddr globalAddr arenaBase globalRegion; omega

theorem local_local_disjoint {i j : Nat} (hij : i ≠ j) :
    localAddr i + 8 ≤ localAddr j ∨ localAddr j + 8 ≤ localAddr i := by
  unfold localAddr arenaBase; omega

theorem global_global_disjoint {i j : Nat} (hij : i ≠ j) :
    globalAddr i + 8 ≤ globalAddr j ∨ globalAddr j + 8 ≤ globalAddr i := by
  unfold globalAddr arenaBase globalRegion; omega

theorem slot_slot_disjoint {d1 d2 : Nat} (hne : d1 ≠ d2) :
    slotAddr d1 + 8 ≤ slotAddr d2 ∨ slotAddr d2 + 8 ≤ slotAddr d1 := by
  unfold slotAddr arenaBase slotRegion; omega

/-! ## Trap-aware formal IR step for the supported scalar subset -/

def signedAddOverflow (a b : U64) : Bool :=
  (addNZCV a b).v

def signedSubOverflow (a b : U64) : Bool :=
  (subNZCV a b).v

/-- Signed multiplication overflow is the `smulh` high-half versus sign
    extension mismatch checked by the emitted `mul`/`smulh`/`asr63`/`subs`
    sequence (the standard equivalent of the mathematical signed-overflow
    predicate). -/
def signedMulOverflow (a b : U64) : Bool :=
  smulhVal a b != signExtend63 (a * b)

def signedTruncDivVal (a b : U64) : U64 :=
  BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt)

def signedTruncRemVal (a b : U64) : U64 :=
  a - signedTruncDivVal a b * b

def stepInstrTrap (P : Program) (pc : Nat) (ins : Lore.Semantics.Instr)
    (stack locals globals : List Val) : Option State :=
  match ins with
  | .binary op .i64 =>
      match stack with
      | .i64 b :: .i64 a :: rest =>
          match op with
          | .add =>
              if signedAddOverflow a b then some .trapped
              else some (.running (pc + 1) (.i64 (a + b) :: rest) locals globals)
          | .sub =>
              if signedSubOverflow a b then some .trapped
              else some (.running (pc + 1) (.i64 (a - b) :: rest) locals globals)
          | .mul =>
              if signedMulOverflow a b then some .trapped
              else some (.running (pc + 1) (.i64 (a * b) :: rest) locals globals)
          | .div =>
              if b.toNat = 0 then some .trapped
              else if a = BitVec.ofNat 64 9223372036854775808 ∧
                  b = BitVec.ofNat 64 18446744073709551615 then some .trapped
              else
                some (.running (pc + 1)
                  (.i64 (signedTruncDivVal a b) :: rest) locals globals)
          | .mod =>
              if b.toNat = 0 then some .trapped
              else if a = BitVec.ofNat 64 9223372036854775808 ∧
                  b = BitVec.ofNat 64 18446744073709551615 then some .trapped
              else
                some (.running (pc + 1)
                  (.i64 (signedTruncRemVal a b) :: rest) locals globals)
          | _ => stepInstr P pc ins stack locals globals
      | _ => stepInstr P pc ins stack locals globals
  | .binary op .u64 =>
      match stack with
      | .u64 b :: .u64 a :: rest =>
          match op with
          | .add =>
              some (.running (pc + 1) (.u64 (a + b) :: rest) locals globals)
          | .sub =>
              some (.running (pc + 1) (.u64 (a - b) :: rest) locals globals)
          | .mul =>
              some (.running (pc + 1) (.u64 (a * b) :: rest) locals globals)
          | .div =>
              if b.toNat = 0 then some .trapped
              else some (.running (pc + 1)
                (.u64 (BitVec.ofNat 64 (a.toNat / b.toNat)) :: rest)
                locals globals)
          | .mod =>
              if b.toNat = 0 then some .trapped
              else some (.running (pc + 1)
                (.u64 (BitVec.ofNat 64 (a.toNat % b.toNat)) :: rest)
                locals globals)
          | _ => stepInstr P pc ins stack locals globals
      | _ => stepInstr P pc ins stack locals globals
  | _ => stepInstr P pc ins stack locals globals


/-! ## Relation update lemmas -/

theorem setAt_get?_self {α : Type} (xs : List α) (i : Nat) (v : α)
    (xs' : List α) (h : setAt xs i v = some xs') :
    xs'[i]? = some v := by
  induction xs generalizing i xs' with
  | nil => simp [setAt] at h
  | cons x rest ih =>
      cases i with
      | zero =>
          simp [setAt] at h
          rw [← h]
          simp
      | succ i =>
          simp only [setAt] at h
          cases hs : setAt rest i v with
          | none => simp [hs] at h
          | some rest' =>
              simp [hs] at h
              rw [← h]
              simpa using ih i rest' hs

theorem setAt_get?_ne {α : Type} (xs : List α) (i j : Nat) (v : α)
    (xs' : List α) (h : setAt xs i v = some xs') (hne : j ≠ i) :
    xs'[j]? = xs[j]? := by
  induction xs generalizing i j xs' with
  | nil => simp [setAt] at h
  | cons x rest ih =>
      cases i with
      | zero =>
          cases j with
          | zero => omega
          | succ j =>
              simp [setAt] at h
              rw [← h]
              rfl
      | succ i =>
          cases j with
          | zero =>
              simp [setAt] at h
              cases hs : setAt rest i v with
              | none => simp [hs] at h
              | some rest' =>
                  simp [hs] at h
                  rw [← h]
                  simp
          | succ j =>
              simp [setAt] at h
              cases hs : setAt rest i v with
              | none => simp [hs] at h
              | some rest' =>
                  simp [hs] at h
                  rw [← h]
                  simpa using ih i j rest' hs (by omega)

theorem setAt_length {α : Type} {xs : List α} {i : Nat} {v : α}
    {xs' : List α} (h : setAt xs i v = some xs') :
    xs'.length = xs.length := by
  induction xs generalizing i xs' with
  | nil => simp [setAt] at h
  | cons x rest ih =>
      cases i with
      | zero =>
          simp [setAt] at h
          rw [← h]
          simp
      | succ i =>
          simp only [setAt] at h
          cases hs : setAt rest i v with
          | none => simp [hs] at h
          | some rest' =>
              simp [hs] at h
              rw [← h]
              simp [ih hs]

theorem LocalsOn.setAt {mem : Nat → U8} {locals : List Val} {idx : Nat}
    {v : Val} {locals' : List Val}
    (h : LocalsOn mem locals) (hset : setAt locals idx v = some locals') :
    LocalsOn (write64 mem (localAddr idx) (valBits v)) locals' := by
  intro j x hj
  by_cases hji : j = idx
  · subst idx
    have hvx : x = v := by
      have h1 := setAt_get?_self locals j v locals' hset
      rw [hj] at h1
      injection h1
    rw [← hvx]
    exact read64_write64 mem (localAddr j) (valBits x)
  · have hgold : locals[j]? = some x := by
      rw [← setAt_get?_ne locals idx j v locals' hset hji]
      exact hj
    have hold := h j x hgold
    rw [read64_write64_disjointA64 _ _ _ _ (local_local_disjoint hji)]
    exact hold

theorem GlobalsOn.setAt {mem : Nat → U8} {globals : List Val} {idx : Nat}
    {v : Val} {globals' : List Val}
    (h : GlobalsOn mem globals) (hset : setAt globals idx v = some globals') :
    GlobalsOn (write64 mem (globalAddr idx) (valBits v)) globals' := by
  intro j x hj
  by_cases hji : j = idx
  · subst idx
    have hvx : x = v := by
      have h1 := setAt_get?_self globals j v globals' hset
      rw [hj] at h1
      injection h1
    rw [← hvx]
    exact read64_write64 mem (globalAddr j) (valBits x)
  · have hgold : globals[j]? = some x := by
      rw [← setAt_get?_ne globals idx j v globals' hset hji]
      exact hj
    have hold := h j x hgold
    rw [read64_write64_disjointA64 _ _ _ _ (global_global_disjoint hji)]
    exact hold

theorem StackOn.tail {mem : Nat → U8} {v : Val} {rest : List Val}
    (h : StackOn mem (v :: rest)) : StackOn mem rest := by
  intro i x hx
  have hx' : (v :: rest)[i + 1]? = some x := by
    simpa using hx
  have hh := h (i + 1) x hx'
  cases rest with
  | nil => simp at hx
  | cons w ws =>
      have hidx : (w :: ws).length - 1 - i =
          (v :: w :: ws).length - 1 - (i + 1) := by
        simp only [List.length_cons]; omega
      rw [hidx]
      exact hh

theorem StackOn.push {mem : Nat → U8} {stack : List Val} {v : Val}
    (h : StackOn mem stack) :
    StackOn (write64 mem (slotAddr stack.length) (valBits v)) (v :: stack) := by
  intro i x hx
  cases i with
  | zero =>
      simp at hx
      subst hx
      have hidx : (v :: stack).length - 1 - 0 = stack.length := by simp
      rw [hidx]
      exact read64_write64 mem (slotAddr stack.length) (valBits v)
  | succ i =>
      have hxstack : stack[i]? = some x := by simpa using hx
      have hold := h i x hxstack
      have hidx : (v :: stack).length - 1 - (i + 1) =
          stack.length - 1 - i := by
        simp only [List.length_cons]; omega
      rw [hidx]
      have hi : i < stack.length := by
        have hnot : ¬ stack.length ≤ i := by
          intro hle
          have hn : stack[i]? = none := List.getElem?_eq_none_iff.mpr hle
          rw [hxstack] at hn
          cases hn
        omega
      have hidxne : stack.length - 1 - i ≠ stack.length := by omega
      have hdis := slot_slot_disjoint (d1 := stack.length - 1 - i)
        (d2 := stack.length) hidxne
      rw [read64_write64_disjointA64 _ _ _ _ hdis]
      exact hold

theorem StackOn.binaryResult {mem : Nat → U8} {b a : Val} {rest : List Val}
    {res : Val}
    (h : StackOn mem (b :: a :: rest)) :
    StackOn
      (write64 mem (slotAddr ((b :: a :: rest).length - 2)) (valBits res))
      (res :: rest) := by
  intro i x hx
  cases i with
  | zero =>
      simp at hx
      subst hx
      have hlen : (b :: a :: rest).length - 2 = rest.length := by
        simp only [List.length_cons]; omega
      have hnew : (res :: rest).length - 1 - 0 = rest.length := by
        simp only [List.length_cons]; omega
      rw [hnew, hlen]
      exact read64_write64 mem (slotAddr rest.length) (valBits res)
  | succ i =>
      have hxrest : rest[i]? = some x := by simpa using hx
      have hxold : (b :: a :: rest)[i + 2]? = some x := by
        simpa using hxrest
      have hold := h (i + 2) x hxold
      have hnew : (res :: rest).length - 1 - (i + 1) =
          rest.length - 1 - i := by
        simp only [List.length_cons]; omega
      have holdidx : (b :: a :: rest).length - 1 - (i + 2) =
          rest.length - 1 - i := by
        simp only [List.length_cons]; omega
      have hwrite : (b :: a :: rest).length - 2 = rest.length := by
        simp only [List.length_cons]; omega
      rw [hnew, hwrite]
      have hi : i < rest.length := by
        have hnot : ¬ rest.length ≤ i := by
          intro hle
          have hn : rest[i]? = none := List.getElem?_eq_none_iff.mpr hle
          rw [hxrest] at hn
          cases hn
        omega
      have hidxne : rest.length - 1 - i ≠ rest.length := by omega
      have hdis := slot_slot_disjoint (d1 := rest.length - 1 - i)
        (d2 := rest.length) hidxne
      rw [read64_write64_disjointA64 _ _ _ _ hdis]
      rw [← holdidx]
      exact hold

theorem StackOn.dup {mem : Nat → U8} {v : Val} {rest : List Val}
    (h : StackOn mem (v :: rest)) :
    StackOn (write64 mem (slotAddr (v :: rest).length) (valBits v))
      (v :: v :: rest) :=
  StackOn.push (mem := mem) (stack := v :: rest) (v := v) h

/-! ## Executing emitted instruction chunks -/

def execSeq : List Bytes → Machine → Option Machine
  | [], m => some m
  | bs :: rest, m =>
      match stepBytes bs m with
      | some m' => execSeq rest m'
      | none => none

theorem execSeq_cons {bs : Bytes} {rest : List Bytes} {m m' : Machine}
    (h : stepBytes bs m = some m') :
    execSeq (bs :: rest) m = execSeq rest m' := by
  simp [execSeq, h]

theorem execSeq_snoc {chunks : List Bytes} {bs : Bytes} {m m' : Machine}
    (h : execSeq chunks m = some m') (hs : stepBytes bs m' = some m'') :
    execSeq (chunks ++ [bs]) m = some m'' := by
  induction chunks generalizing m with
  | nil =>
      simp [execSeq] at h
      subst h
      simp [execSeq, hs]
  | cons c rest ih =>
      simp only [execSeq] at h ⊢
      cases hc : stepBytes c m with
      | none => simp [hc] at h
      | some m1 =>
          simp [hc] at h
          have hrec := ih (m := m1) h
          simp [hrec, hs]

theorem execSeq_append {xs ys : List Bytes} {m m' m'' : Machine}
    (h : execSeq xs m = some m') (h2 : execSeq ys m' = some m'') :
    execSeq (xs ++ ys) m = some m'' := by
  induction xs generalizing m with
  | nil =>
      simp [execSeq] at h
      subst h
      simpa using h2
  | cons c rest ih =>
      simp only [List.cons_append, execSeq] at h ⊢
      cases hc : stepBytes c m with
      | none => simp [hc] at h
      | some m1 =>
          simp [hc] at h
          have hrec := ih (m := m1) h
          simp [hrec, h2]

theorem execSeq_snoc_none {chunks : List Bytes} {bs : Bytes} {m m' : Machine}
    (h : execSeq chunks m = some m') (hn : stepBytes bs m' = none) :
    execSeq (chunks ++ [bs]) m = none := by
  induction chunks generalizing m with
  | nil =>
      simp [execSeq] at h
      subst h
      simp [execSeq, hn]
  | cons c rest ih =>
      simp only [execSeq] at h ⊢
      cases hc : stepBytes c m with
      | none => simp [hc] at h
      | some m1 =>
          simp [hc] at h
          have hrec := ih (m := m1) h
          simp [hrec]

theorem execSeq_append_none {xs ys : List Bytes} {m : Machine}
    (h : execSeq xs m = none) : execSeq (xs ++ ys) m = none := by
  induction xs generalizing m with
  | nil => simp [execSeq] at h
  | cons c rest ih =>
      simp only [execSeq] at h ⊢
      cases hc : stepBytes c m with
      | none => simp [hc]
      | some m1 =>
          simp [hc] at h
          simp [hc, ih h]

/-! ## Write preservation for the three arena regions -/

theorem LocalsOn.write_slot {mem : Nat → U8} {locals : List Val}
    {d : Nat} {v : U64} (h : LocalsOn mem locals)
    (hlen : locals.length ≤ 4096) :
    LocalsOn (write64 mem (slotAddr d) v) locals := by
  intro i x hi
  rcases (List.getElem?_eq_some (a := x) (l := locals) (n := i)).mp hi with ⟨hilt, _⟩
  have hi4096 : i < 4096 := by omega
  rw [read64_write64_disjointA64 (mem := mem) (wa := slotAddr d)
    (wa2 := localAddr i) (v := v) (h := local_slot_disjoint i d hi4096)]
  exact h i x hi

theorem GlobalsOn.write_slot {mem : Nat → U8} {globals : List Val}
    {d : Nat} {v : U64} (h : GlobalsOn mem globals)
    (hlen : globals.length ≤ 4096) (hd : d < 4096) :
    GlobalsOn (write64 mem (slotAddr d) v) globals := by
  intro i x hi
  rcases (List.getElem?_eq_some (a := x) (l := globals) (n := i)).mp hi with ⟨hilt, _⟩
  have hi4096 : i < 4096 := by omega
  rw [read64_write64_disjointA64 (mem := mem) (wa := slotAddr d)
    (wa2 := globalAddr i) (v := v)
    (h := global_slot_disjoint (j := i) (d := d) hi4096 hd)]
  exact h i x hi

theorem LocalsOn.write_global {mem : Nat → U8} {locals : List Val}
    {idx : Nat} {v : U64} (h : LocalsOn mem locals)
    (hlen : locals.length ≤ 4096) (hidx : idx < 4096) :
    LocalsOn (write64 mem (globalAddr idx) v) locals := by
  intro i x hi
  rcases (List.getElem?_eq_some (a := x) (l := locals) (n := i)).mp hi with ⟨hilt, _⟩
  have hi4096 : i < 4096 := by omega
  rw [read64_write64_disjointA64 (mem := mem) (wa := globalAddr idx)
    (wa2 := localAddr i) (v := v) (h := local_global_disjoint hi4096 hidx)]
  exact h i x hi

theorem GlobalsOn.write_local {mem : Nat → U8} {globals : List Val}
    {idx : Nat} {v : U64} (h : GlobalsOn mem globals)
    (hlen : globals.length ≤ 4096) (hidx : idx < 4096) :
    GlobalsOn (write64 mem (localAddr idx) v) globals := by
  intro i x hi
  rcases (List.getElem?_eq_some (a := x) (l := globals) (n := i)).mp hi with ⟨hilt, _⟩
  have hi4096 : i < 4096 := by omega
  rw [read64_write64_disjointA64 (mem := mem) (wa := localAddr idx)
    (wa2 := globalAddr i) (v := v)
    (h := Or.symm (local_global_disjoint hidx hi4096))]
  exact h i x hi

theorem StackOn.write_local {mem : Nat → U8} {stack : List Val}
    {idx : Nat} {v : U64} (h : StackOn mem stack)
    (hstack : stack.length ≤ 4096) (hidx : idx < 4096) :
    StackOn (write64 mem (localAddr idx) v) stack := by
  intro i x hi
  rcases (List.getElem?_eq_some (a := x) (l := stack) (n := i)).mp hi with ⟨hilt, _⟩
  have dlt : stack.length - 1 - i < 4096 := by omega
  rw [read64_write64_disjointA64 (mem := mem) (wa := localAddr idx)
    (wa2 := slotAddr (stack.length - 1 - i)) (v := v)
    (h := Or.symm (local_slot_disjoint idx (stack.length - 1 - i) hidx))]
  exact h i x hi

theorem StackOn.write_global {mem : Nat → U8} {stack : List Val}
    {idx : Nat} {v : U64} (h : StackOn mem stack)
    (hstack : stack.length ≤ 4096) (hidx : idx < 4096) :
    StackOn (write64 mem (globalAddr idx) v) stack := by
  intro i x hi
  rcases (List.getElem?_eq_some (a := x) (l := stack) (n := i)).mp hi with ⟨hilt, _⟩
  have dlt : stack.length - 1 - i < 4096 := by omega
  rw [read64_write64_disjointA64 (mem := mem) (wa := globalAddr idx)
    (wa2 := slotAddr (stack.length - 1 - i)) (v := v)
    (h := Or.symm (global_slot_disjoint (j := idx)
      (d := stack.length - 1 - i) hidx dlt))]
  exact h i x hi

/-! ## Address and step lemmas for emitted AArch64 words -/

theorem wordBytes_length (w : Nat) : (wordBytes w).length = 4 :=
  wordBytes_size w

theorem addBits_toNat (b off : Nat)
    (h : b + off < 18446744073709551616) :
    (BitVec.ofNat 64 b + BitVec.ofNat 64 off).toNat = b + off := by
  have h2 : 2 ^ 64 = 18446744073709551616 := by decide
  rw [BitVec.toNat_add, BitVec.toNat_ofNat, BitVec.toNat_ofNat, h2]
  have hb : b < 18446744073709551616 := by omega
  have ho : off < 18446744073709551616 := by omega
  rw [Nat.mod_eq_of_lt hb, Nat.mod_eq_of_lt ho, Nat.mod_eq_of_lt h]

theorem readSP_of_lt (rs : Fin 31 → U64) (sp : U64) (r : Reg)
    (h : r.num < 31) :
    readSP rs sp r = getReg rs r := by
  simp [readSP, getReg, h]

theorem elem_word_off (d : Nat) (hd : d < 4096) :
    (((8 * d) / 8) % 4096) * 8 = 8 * d := by omega

theorem step_loadSlot (dst : Reg) (slot : Nat) (m : Machine)
    (hbase : getReg m.regs x21 = slotRegBits)
    (hd : slot < 4096) :
    stepBytes (wordBytes (ldrXImm dst x21 (8 * slot))) m =
      some { m with
        regs := setReg m.regs dst (read64 m.mem (slotAddr slot))
        pc := m.pc + 4 } := by
  have h := stepWord_ldr dst x21 (8 * slot) m
  have hsp : readSP m.regs m.sp x21 = BitVec.ofNat 64 (arenaBase + slotRegion) := by
    rw [readSP_of_lt _ _ _ (by decide)]
    rw [hbase]
    rfl
  have hoff := elem_word_off slot hd
  have hno : (arenaBase + slotRegion) + 8 * slot < 18446744073709551616 := by
    unfold arenaBase slotRegion; omega
  have haddr : (readSP m.regs m.sp x21 +
        BitVec.ofNat 64 ((((8 * slot) / 8) % 4096) * 8)).toNat =
      slotAddr slot := by
    rw [hsp, hoff]
    rw [addBits_toNat _ _ hno]
    unfold slotAddr; omega
  have hstep : stepBytes (wordBytes (ldrXImm dst x21 (8 * slot))) m =
      some { m with
        regs := setReg m.regs dst
          (read64 m.mem ((readSP m.regs m.sp x21 +
            BitVec.ofNat 64 ((((8 * slot) / 8) % 4096) * 8)).toNat))
        pc := m.pc + 4 } := by
    simpa [stepWord] using h
  rw [haddr] at hstep
  exact hstep

theorem step_storeSlot (slot : Nat) (src : Reg) (m : Machine)
    (hbase : getReg m.regs x21 = slotRegBits)
    (hd : slot < 4096) :
    stepBytes (wordBytes (strXImm src x21 (8 * slot))) m =
      some { m with
        mem := write64 m.mem (slotAddr slot) (getReg m.regs src)
        pc := m.pc + 4 } := by
  have h := stepWord_str src x21 (8 * slot) m
  have hsp : readSP m.regs m.sp x21 = BitVec.ofNat 64 (arenaBase + slotRegion) := by
    rw [readSP_of_lt _ _ _ (by decide)]
    rw [hbase]
    rfl
  have hoff := elem_word_off slot hd
  have hno : (arenaBase + slotRegion) + 8 * slot < 18446744073709551616 := by
    unfold arenaBase slotRegion; omega
  have haddr : (readSP m.regs m.sp x21 +
        BitVec.ofNat 64 ((((8 * slot) / 8) % 4096) * 8)).toNat =
      slotAddr slot := by
    rw [hsp, hoff]
    rw [addBits_toNat _ _ hno]
    unfold slotAddr; omega
  have hstep : stepBytes (wordBytes (strXImm src x21 (8 * slot))) m =
      some { m with
        mem := write64 m.mem ((readSP m.regs m.sp x21 +
            BitVec.ofNat 64 ((((8 * slot) / 8) % 4096) * 8)).toNat)
          (getReg m.regs src)
        pc := m.pc + 4 } := by
    simpa [stepWord] using h
  rw [haddr] at hstep
  exact hstep

theorem step_loadLocal (dst : Reg) (idx : Nat) (m : Machine)
    (hbase : getReg m.regs x19 = arenaRegBits)
    (hidx : idx < 4096) :
    stepBytes (wordBytes (ldrXImm dst x19 (8 * idx))) m =
      some { m with
        regs := setReg m.regs dst (read64 m.mem (localAddr idx))
        pc := m.pc + 4 } := by
  have h := stepWord_ldr dst x19 (8 * idx) m
  have hsp : readSP m.regs m.sp x19 = BitVec.ofNat 64 arenaBase := by
    rw [readSP_of_lt _ _ _ (by decide)]
    rw [hbase]
    rfl
  have hoff := elem_word_off idx hidx
  have hno : arenaBase + 8 * idx < 18446744073709551616 := by
    unfold arenaBase; omega
  have haddr : (readSP m.regs m.sp x19 +
        BitVec.ofNat 64 ((((8 * idx) / 8) % 4096) * 8)).toNat =
      localAddr idx := by
    rw [hsp, hoff]
    rw [addBits_toNat _ _ hno]
    unfold localAddr; omega
  have hstep : stepBytes (wordBytes (ldrXImm dst x19 (8 * idx))) m =
      some { m with
        regs := setReg m.regs dst
          (read64 m.mem ((readSP m.regs m.sp x19 +
            BitVec.ofNat 64 ((((8 * idx) / 8) % 4096) * 8)).toNat))
        pc := m.pc + 4 } := by
    simpa [stepWord] using h
  rw [haddr] at hstep
  exact hstep

theorem step_storeLocal (idx : Nat) (src : Reg) (m : Machine)
    (hbase : getReg m.regs x19 = arenaRegBits)
    (hidx : idx < 4096) :
    stepBytes (wordBytes (strXImm src x19 (8 * idx))) m =
      some { m with
        mem := write64 m.mem (localAddr idx) (getReg m.regs src)
        pc := m.pc + 4 } := by
  have h := stepWord_str src x19 (8 * idx) m
  have hsp : readSP m.regs m.sp x19 = BitVec.ofNat 64 arenaBase := by
    rw [readSP_of_lt _ _ _ (by decide)]
    rw [hbase]
    rfl
  have hoff := elem_word_off idx hidx
  have hno : arenaBase + 8 * idx < 18446744073709551616 := by
    unfold arenaBase; omega
  have haddr : (readSP m.regs m.sp x19 +
        BitVec.ofNat 64 ((((8 * idx) / 8) % 4096) * 8)).toNat =
      localAddr idx := by
    rw [hsp, hoff]
    rw [addBits_toNat _ _ hno]
    unfold localAddr; omega
  have hstep : stepBytes (wordBytes (strXImm src x19 (8 * idx))) m =
      some { m with
        mem := write64 m.mem ((readSP m.regs m.sp x19 +
            BitVec.ofNat 64 ((((8 * idx) / 8) % 4096) * 8)).toNat)
          (getReg m.regs src)
        pc := m.pc + 4 } := by
    simpa [stepWord] using h
  rw [haddr] at hstep
  exact hstep

theorem step_loadGlobal (dst : Reg) (idx : Nat) (m : Machine)
    (hbase : getReg m.regs x20 = globalRegBits)
    (hidx : idx < 4096) :
    stepBytes (wordBytes (ldrXImm dst x20 (8 * idx))) m =
      some { m with
        regs := setReg m.regs dst (read64 m.mem (globalAddr idx))
        pc := m.pc + 4 } := by
  have h := stepWord_ldr dst x20 (8 * idx) m
  have hsp : readSP m.regs m.sp x20 =
      BitVec.ofNat 64 (arenaBase + globalRegion) := by
    rw [readSP_of_lt _ _ _ (by decide)]
    rw [hbase]
    rfl
  have hoff := elem_word_off idx hidx
  have hno : (arenaBase + globalRegion) + 8 * idx < 18446744073709551616 := by
    unfold arenaBase globalRegion; omega
  have haddr : (readSP m.regs m.sp x20 +
        BitVec.ofNat 64 ((((8 * idx) / 8) % 4096) * 8)).toNat =
      globalAddr idx := by
    rw [hsp, hoff]
    rw [addBits_toNat _ _ hno]
    unfold globalAddr; omega
  have hstep : stepBytes (wordBytes (ldrXImm dst x20 (8 * idx))) m =
      some { m with
        regs := setReg m.regs dst
          (read64 m.mem ((readSP m.regs m.sp x20 +
            BitVec.ofNat 64 ((((8 * idx) / 8) % 4096) * 8)).toNat))
        pc := m.pc + 4 } := by
    simpa [stepWord] using h
  rw [haddr] at hstep
  exact hstep

theorem step_storeGlobal (idx : Nat) (src : Reg) (m : Machine)
    (hbase : getReg m.regs x20 = globalRegBits)
    (hidx : idx < 4096) :
    stepBytes (wordBytes (strXImm src x20 (8 * idx))) m =
      some { m with
        mem := write64 m.mem (globalAddr idx) (getReg m.regs src)
        pc := m.pc + 4 } := by
  have h := stepWord_str src x20 (8 * idx) m
  have hsp : readSP m.regs m.sp x20 =
      BitVec.ofNat 64 (arenaBase + globalRegion) := by
    rw [readSP_of_lt _ _ _ (by decide)]
    rw [hbase]
    rfl
  have hoff := elem_word_off idx hidx
  have hno : (arenaBase + globalRegion) + 8 * idx < 18446744073709551616 := by
    unfold arenaBase globalRegion; omega
  have haddr : (readSP m.regs m.sp x20 +
        BitVec.ofNat 64 ((((8 * idx) / 8) % 4096) * 8)).toNat =
      globalAddr idx := by
    rw [hsp, hoff]
    rw [addBits_toNat _ _ hno]
    unfold globalAddr; omega
  have hstep : stepBytes (wordBytes (strXImm src x20 (8 * idx))) m =
      some { m with
        mem := write64 m.mem ((readSP m.regs m.sp x20 +
            BitVec.ofNat 64 ((((8 * idx) / 8) % 4096) * 8)).toNat)
          (getReg m.regs src)
        pc := m.pc + 4 } := by
    simpa [stepWord] using h
  rw [haddr] at hstep
  exact hstep


/-! ## Instruction selection / machine-word emission -/

def arenaReg : Reg := x19
def globalReg : Reg := x20
def slotReg : Reg := x21

def newlineAddress : Nat := 0x900000

/-- Materialize an arbitrary 64-bit word into `rd` with `movz`/`movk`. -/
def mov64Words (rd : Reg) (v : U64) : List Nat :=
  [movzX rd (v.toNat % 65536) 0,
   movkX rd ((v.toNat / 65536) % 65536) 1,
   movkX rd ((v.toNat / 4294967296) % 65536) 2,
   movkX rd ((v.toNat / 281474976710656) % 65536) 3]

def condForCmp (op : CmpOp) (signed : Bool) : Cond :=
  match op with
  | .eq => .eq
  | .ne => .ne
  | .lt => if signed then .lt else .cc
  | .le => if signed then .le else .ls
  | .gt => if signed then .gt else .hi
  | .ge => if signed then .ge else .cs

def loadSlotWord (dst : Reg) (slot : Nat) : Nat := ldrXImm dst slotReg (8 * slot)
def storeSlotWord (slot : Nat) (src : Reg) : Nat := strXImm src slotReg (8 * slot)
def loadLocalWord (dst : Reg) (idx : Nat) : Nat := ldrXImm dst arenaReg (8 * idx)
def storeLocalWord (idx : Nat) (src : Reg) : Nat := strXImm src arenaReg (8 * idx)
def loadGlobalWord (dst : Reg) (idx : Nat) : Nat := ldrXImm dst globalReg (8 * idx)
def storeGlobalWord (idx : Nat) (src : Reg) : Nat := strXImm src globalReg (8 * idx)

def loadSlot (dst : Reg) (slot : Nat) : Bytes := wordBytes (loadSlotWord dst slot)
def storeSlot (slot : Nat) (src : Reg) : Bytes := wordBytes (storeSlotWord slot src)
def loadLocal (dst : Reg) (idx : Nat) : Bytes := wordBytes (loadLocalWord dst idx)
def storeLocal (idx : Nat) (src : Reg) : Bytes := wordBytes (storeLocalWord idx src)
def loadGlobal (dst : Reg) (idx : Nat) : Bytes := wordBytes (loadGlobalWord dst idx)
def storeGlobal (idx : Nat) (src : Reg) : Bytes := wordBytes (storeGlobalWord idx src)

def int64MinBits : U64 := BitVec.ofNat 64 9223372036854775808
def int64NegOneBits : U64 := BitVec.ofNat 64 18446744073709551615

def sdivGuardPrefixWords (h : Nat) : List Nat :=
  [loadSlotWord x0 (h - 2), loadSlotWord x1 (h - 1),
   subsRegX xzr x1 xzr, csetX x5 .eq]
  ++ mov64Words x3 int64MinBits
  ++ [subsRegX xzr x0 x3, csetX x6 .eq]
  ++ mov64Words x4 int64NegOneBits
  ++ [subsRegX xzr x1 x4, csetX x7 .eq,
      andRegX x6 x6 x7, orrRegX x5 x5 x6,
      subsRegX xzr x5 xzr, bCondRel .eq 4]

def sdivGuardWords (h : Nat) : List Nat := sdivGuardPrefixWords h ++ [udf]

def sdivGuardPrefixChunks (h : Nat) : List Bytes :=
  (sdivGuardPrefixWords h).map wordBytes

def sdivGuardChunks (h : Nat) : List Bytes :=
  (sdivGuardWords h).map wordBytes

def lowerWords (disp : Int) (h : Nat) (ins : Lore.Semantics.Instr) : List Nat :=
  match ins with
  | .nop | .label _ => [movX xzr xzr]
  | .pushBool b =>
      mov64Words x0 (if b then 1#64 else 0#64) ++ [storeSlotWord h x0]
  | .pushI64 v =>
      mov64Words x0 v ++ [storeSlotWord h x0]
  | .pushU64 v =>
      mov64Words x0 v ++ [storeSlotWord h x0]
  | .loadLocal idx _ =>
      [loadLocalWord x0 idx, storeSlotWord h x0]
  | .storeLocal idx _ =>
      [loadSlotWord x0 (h - 1), storeLocalWord idx x0]
  | .loadGlobal idx _ =>
      [loadGlobalWord x0 idx, storeSlotWord h x0]
  | .storeGlobal idx _ =>
      [loadSlotWord x0 (h - 1), storeGlobalWord idx x0]
  | .binary op ty =>
      if ty == .i64 || ty == .u64 then
        match op with
        | .add | .sub | .mul =>
            if ty == .i64 then
              match op with
              | .add => [loadSlotWord x0 (h - 2), loadSlotWord x1 (h - 1),
                  addsRegX x2 x0 x1, bCondRel .vc 4, udf,
                  storeSlotWord (h - 2) x2]
              | .sub => [loadSlotWord x0 (h - 2), loadSlotWord x1 (h - 1),
                  subsRegX x2 x0 x1, bCondRel .vc 4, udf,
                  storeSlotWord (h - 2) x2]
              | .mul => [loadSlotWord x0 (h - 2), loadSlotWord x1 (h - 1),
                  mulX x2 x0 x1, smulhX x3 x0 x1, asr63X x4 x2,
                  subsRegX xzr x3 x4, bCondRel .eq 4, udf,
                  storeSlotWord (h - 2) x2]
              | _ => []
            else
              match op with
              | .add => [loadSlotWord x0 (h - 2), loadSlotWord x1 (h - 1),
                  addRegX x2 x0 x1, storeSlotWord (h - 2) x2]
              | .sub => [loadSlotWord x0 (h - 2), loadSlotWord x1 (h - 1),
                  subRegX x2 x0 x1, storeSlotWord (h - 2) x2]
              | .mul => [loadSlotWord x0 (h - 2), loadSlotWord x1 (h - 1),
                  mulX x2 x0 x1, storeSlotWord (h - 2) x2]
              | _ => []
        | .div | .mod =>
            if ty == .i64 then
              sdivGuardWords h ++ [sdivX x2 x0 x1] ++
              (if op == .mod then [msubX x2 x2 x1 x0] else []) ++
              [storeSlotWord (h - 2) x2]
            else
              [loadSlotWord x0 (h - 2), loadSlotWord x1 (h - 1),
               subsRegX xzr x1 xzr, bCondRel .ne 4, udf,
               udivX x2 x0 x1] ++
              (if op == .mod then [msubX x2 x2 x1 x0] else []) ++
              [storeSlotWord (h - 2) x2]
        | _ => []
      else []
  | .cmp op ty =>
      match ty with
      | .bool | .i64 | .u64 =>
          let signed := ty == .i64
          [loadSlotWord x0 (h - 2), loadSlotWord x1 (h - 1),
           subsRegX xzr x0 x1, csetX x2 (condForCmp op signed),
           storeSlotWord (h - 2) x2]
      | _ => []
  | .dup => [loadSlotWord x0 (h - 1), storeSlotWord h x0]
  | .pop => [movX xzr xzr]
  | .jmp _ => [bRel disp]
  | .jz _ => [loadSlotWord x0 (h - 1), subsRegX xzr x0 xzr, bCondRel .eq disp]
  | .jnz _ => [loadSlotWord x0 (h - 1), subsRegX xzr x0 xzr, bCondRel .ne disp]
  | .call _ argTys _ =>
      match argTys with
      | [] => [blRel disp, storeSlotWord h x0]
      | [_] => [loadSlotWord x0 (h - 1), blRel disp, storeSlotWord (h - 1) x0]
      | _ => []
  | .callBuiltin id argTys _ =>
      if id == 6 && argTys.isEmpty then
        [movzX x0 1 0] ++ mov64Words x1 (BitVec.ofNat 64 newlineAddress) ++
          [movzX x2 1 0, movzX x8 64 0, svc 0, movzX x0 0 0,
           storeSlotWord h x0]
      else []
  | .ret => [loadSlotWord x0 (h - 1), ret]
  | _ => []

def lowerInstr (disp : Int) (h : Nat) (ins : Lore.Semantics.Instr) : Bytes :=
  List.join ((lowerWords disp h ins).map wordBytes)


/-! ## Machine helpers for lowered straight-line sequences -/

theorem getReg_x19_base_x0 (rs : Fin 31 → U64) (v : U64) :
    getReg (setReg rs x0 v) x19 = getReg rs x19 :=
  getReg_setReg_ne rs x0 x19 v (by decide)
theorem getReg_x20_base_x0 (rs : Fin 31 → U64) (v : U64) :
    getReg (setReg rs x0 v) x20 = getReg rs x20 :=
  getReg_setReg_ne rs x0 x20 v (by decide)
theorem getReg_x21_base_x0 (rs : Fin 31 → U64) (v : U64) :
    getReg (setReg rs x0 v) x21 = getReg rs x21 :=
  getReg_setReg_ne rs x0 x21 v (by decide)
theorem getReg_x19_base_x1 (rs : Fin 31 → U64) (v : U64) :
    getReg (setReg rs x1 v) x19 = getReg rs x19 :=
  getReg_setReg_ne rs x1 x19 v (by decide)
theorem getReg_x20_base_x1 (rs : Fin 31 → U64) (v : U64) :
    getReg (setReg rs x1 v) x20 = getReg rs x20 :=
  getReg_setReg_ne rs x1 x20 v (by decide)
theorem getReg_x21_base_x1 (rs : Fin 31 → U64) (v : U64) :
    getReg (setReg rs x1 v) x21 = getReg rs x21 :=
  getReg_setReg_ne rs x1 x21 v (by decide)

theorem frame_hr19 {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    getReg m.regs x19 = arenaRegBits := h.1
theorem frame_hr20 {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    getReg m.regs x20 = globalRegBits := h.2.1
theorem frame_hr21 {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    getReg m.regs x21 = slotRegBits := h.2.2.1
theorem frame_hpc {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    m.pc = codeBase + codeOff := h.2.2.2.1
theorem frame_hlocals {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    LocalsOn m.mem locals := h.2.2.2.2.1
theorem frame_hglobals {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    GlobalsOn m.mem globals := h.2.2.2.2.2.1
theorem frame_hstack {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    StackOn m.mem stack := h.2.2.2.2.2.2.1
theorem frame_hlocalLen {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    locals.length ≤ 4096 := h.2.2.2.2.2.2.2.1
theorem frame_hglobalLen {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    globals.length ≤ 4096 := h.2.2.2.2.2.2.2.2.1
theorem frame_hstackLen {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    stack.length ≤ 4096 := h.2.2.2.2.2.2.2.2.2

theorem exec_load_two
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = b :: a :: rest) :
    ∃ m2,
      execSeq [loadSlot x0 (stack.length - 2), loadSlot x1 (stack.length - 1)] m = some m2 ∧
      m2.mem = m.mem ∧ m2.pc = m.pc + 8 ∧
      getReg m2.regs x0 = valBits a ∧ getReg m2.regs x1 = valBits b ∧
      getReg m2.regs x19 = arenaRegBits ∧
      getReg m2.regs x20 = globalRegBits ∧
      getReg m2.regs x21 = slotRegBits ∧
      m2.flags = m.flags ∧ m2.syscalls = m.syscalls := by
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd1 : stack.length - 2 < 4096 := by omega
  have hd2 : stack.length - 1 < 4096 := by omega
  have hstep1 := step_loadSlot x0 (stack.length - 2) m (frame_hr21 hframe) hd1
  have hreadA : read64 m.mem (slotAddr (stack.length - 2)) = valBits a := by
    have hx : stack[1]? = some a := by rw [hstackEq]; simp
    have := frame_hstack hframe 1 a hx
    have hidx : stack.length - 1 - 1 = stack.length - 2 := by omega
    rw [hidx] at this
    exact this
  let m1 : Machine := { m with
    regs := setReg m.regs x0 (valBits a), pc := m.pc + 4 }
  have hstep1' : stepBytes (loadSlot x0 (stack.length - 2)) m = some m1 := by
    simpa [loadSlot, m1, hreadA] using hstep1
  have hbase21_1 : getReg m1.regs x21 = slotRegBits := by
    show getReg (setReg m.regs x0 (valBits a)) x21 = slotRegBits
    rw [getReg_x21_base_x0]
    exact frame_hr21 hframe
  have hstep2 := step_loadSlot x1 (stack.length - 1) m1 hbase21_1 hd2
  have hreadB : read64 m1.mem (slotAddr (stack.length - 1)) = valBits b := by
    have hx : stack[0]? = some b := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 b hx
    simpa [m1] using this
  let m2 : Machine := { m1 with
    regs := setReg m1.regs x1 (valBits b), pc := m1.pc + 4 }
  have hstep2' : stepBytes (loadSlot x1 (stack.length - 1)) m1 = some m2 := by
    simpa [loadSlot, m2, hreadB] using hstep2
  have hexec : execSeq [loadSlot x0 (stack.length - 2),
      loadSlot x1 (stack.length - 1)] m = some m2 := by
    simp [execSeq, hstep1', hstep2']
  refine ⟨m2, hexec, by rfl, ?_, ?_, ?_, ?_, ?_, ?_, by rfl, by rfl⟩
  · simp [m2, m1]
  · show getReg (setReg (setReg m.regs x0 (valBits a)) x1 (valBits b)) x0 = valBits a
    rw [getReg_setReg_ne _ x1 x0 _ (by decide)]
    exact getReg_setReg_same m.regs x0 (valBits a) (by decide)
  · show getReg (setReg (setReg m.regs x0 (valBits a)) x1 (valBits b)) x1 = valBits b
    exact getReg_setReg_same (setReg m.regs x0 (valBits a)) x1 (valBits b) (by decide)
  · show getReg (setReg (setReg m.regs x0 (valBits a)) x1 (valBits b)) x19 = arenaRegBits
    rw [getReg_setReg_ne _ x1 x19 _ (by decide)]
    rw [show getReg (setReg m.regs x0 (valBits a)) x19 = arenaRegBits by
      rw [getReg_x19_base_x0]; exact frame_hr19 hframe]
  · show getReg (setReg (setReg m.regs x0 (valBits a)) x1 (valBits b)) x20 = globalRegBits
    rw [getReg_setReg_ne _ x1 x20 _ (by decide)]
    rw [show getReg (setReg m.regs x0 (valBits a)) x20 = globalRegBits by
      rw [getReg_x20_base_x0]; exact frame_hr20 hframe]
  · show getReg (setReg (setReg m.regs x0 (valBits a)) x1 (valBits b)) x21 = slotRegBits
    rw [getReg_setReg_ne _ x1 x21 _ (by decide)]
    rw [show getReg (setReg m.regs x0 (valBits a)) x21 = slotRegBits by
      rw [getReg_x21_base_x0]; exact frame_hr21 hframe]

theorem frame_binary_finish
    {P codeBase codeOff newOff sp m0 m2 b a res rest locals globals}
    (hframe : FrameRelated P codeBase codeOff sp m0 (b :: a :: rest) locals globals)
    (hmem : m2.mem = write64 m0.mem
      (slotAddr ((b :: a :: rest).length - 2)) (valBits res))
    (hr19 : getReg m2.regs x19 = arenaRegBits)
    (hr20 : getReg m2.regs x20 = globalRegBits)
    (hr21 : getReg m2.regs x21 = slotRegBits)
    (hpc2 : m2.pc = codeBase + newOff) :
    FrameRelated P codeBase newOff sp m2 (res :: rest) locals globals := by
  rcases hframe with ⟨r19, r20, r21, hpc0, hlocals, hglobals, hstack,
    hllen, hgllen, hslen⟩
  have hrestLen : rest.length ≤ 4095 := by
    have : (b :: a :: rest).length = rest.length + 2 := rfl
    omega
  have hdlen : (b :: a :: rest).length - 2 < 4096 := by
    have : (b :: a :: rest).length = rest.length + 2 := rfl
    omega
  have hlocals2 : LocalsOn m2.mem locals := by
    rw [hmem]
    exact LocalsOn.write_slot hlocals hllen
  have hglobals2 : GlobalsOn m2.mem globals := by
    rw [hmem]
    exact GlobalsOn.write_slot hglobals hgllen hdlen
  have hstack2 : StackOn m2.mem (res :: rest) := by
    rw [hmem]
    exact StackOn.binaryResult hstack
  exact ⟨hr19, hr20, hr21, hpc2, hlocals2, hglobals2, hstack2,
    hllen, hgllen, by simp only [List.length_cons]; omega⟩


/-! ## Executing encoded words and materialising immediates -/

theorem stepBytes_wordBytes_eq_stepWord (w : Nat) (m : Machine) :
    stepBytes (wordBytes w) m = stepWord w m := rfl

theorem join_append (a b : List (List Nat)) :
    (a ++ b).join = a.join ++ b.join := by
  induction a with
  | nil => rfl
  | cons x xs ih => simp [ih]

theorem flatMap_wordBytes_length (ws : List Nat) :
    (List.join (ws.map wordBytes)).length = 4 * ws.length := by
  induction ws with
  | nil => rfl
  | cons w rest ih =>
      simp [List.join, wordBytes_length, ih, Nat.mul_add, Nat.add_comm,
        Nat.add_left_comm, Nat.add_assoc]

theorem lowerInstr_length (disp : Int) (h : Nat) (ins : Lore.Semantics.Instr) :
    (lowerInstr disp h ins).length = 4 * (lowerWords disp h ins).length :=
  flatMap_wordBytes_length _

theorem laneSpan_zero : laneSpan 0 = 1 := by unfold laneSpan laneShift; decide
theorem laneSpan_one : laneSpan 1 = 65536 := by unfold laneSpan laneShift; decide
theorem laneSpan_two : laneSpan 2 = 4294967296 := by unfold laneSpan laneShift; decide
theorem laneSpan_three : laneSpan 3 = 281474976710656 := by
  unfold laneSpan laneShift; decide

theorem mov64Words_value (v : U64) :
    movkVal
      (movkVal
        (movkVal
          (movzVal (v.toNat % 65536) 0)
          ((v.toNat / 65536) % 65536) 1)
        ((v.toNat / 4294967296) % 65536) 2)
      ((v.toNat / 281474976710656) % 65536) 3 = v := by
  apply BitVec.eq_of_toNat_eq
  have hv := v.isLt
  simp only [movzVal, movkVal, laneSpan_zero, laneSpan_one, laneSpan_two,
    laneSpan_three, BitVec.toNat_ofNat]
  omega

theorem step_mov64 (rd : Reg) (v : U64) (m : Machine) (hrd : rd.num < 31) :
    ∃ m4, execSeq ((mov64Words rd v).map wordBytes) m = some m4 ∧
      m4.mem = m.mem ∧ m4.pc = m.pc + 16 ∧
      getReg m4.regs rd = v ∧
      m4.flags = m.flags ∧ m4.syscalls = m.syscalls ∧
      m4.sp = m.sp ∧
      (∀ r : Reg, r ≠ rd → getReg m4.regs r = getReg m.regs r) := by
  let w0 := movzX rd (v.toNat % 65536) 0
  let w1 := movkX rd ((v.toNat / 65536) % 65536) 1
  let w2 := movkX rd ((v.toNat / 4294967296) % 65536) 2
  let w3 := movkX rd ((v.toNat / 281474976710656) % 65536) 3
  let v0 := movzVal (v.toNat % 65536) 0
  let v1 := movkVal v0 ((v.toNat / 65536) % 65536) 1
  let v2 := movkVal v1 ((v.toNat / 4294967296) % 65536) 2
  let v3 := movkVal v2 ((v.toNat / 281474976710656) % 65536) 3
  let m1 : Machine := { m with regs := setReg m.regs rd v0, pc := m.pc + 4 }
  let m2 : Machine := { m1 with regs := setReg m1.regs rd v1, pc := m1.pc + 4 }
  let m3 : Machine := { m2 with regs := setReg m2.regs rd v2, pc := m2.pc + 4 }
  let m4 : Machine := { m3 with regs := setReg m3.regs rd v3, pc := m3.pc + 4 }
  have h1 : stepBytes (wordBytes w0) m = some m1 := by
    have h := stepWord_movz rd (v.toNat % 65536) 0 m
    simpa [stepWord, w0, m1, v0] using h
  have hv0 : getReg m1.regs rd = v0 := getReg_setReg_same m.regs rd v0 hrd
  have h2 : stepBytes (wordBytes w1) m1 = some m2 := by
    have h := stepWord_movk rd ((v.toNat / 65536) % 65536) 1 m1
    have hget : getReg m1.regs rd = v0 := hv0
    simpa [stepWord, w1, m2, v1, hget] using h
  have hv1 : getReg m2.regs rd = v1 := by
    show getReg (setReg m1.regs rd v1) rd = v1
    exact getReg_setReg_same m1.regs rd v1 hrd
  have h3 : stepBytes (wordBytes w2) m2 = some m3 := by
    have h := stepWord_movk rd ((v.toNat / 4294967296) % 65536) 2 m2
    simpa [stepWord, w2, m3, v2, hv1] using h
  have hv2 : getReg m3.regs rd = v2 := by
    show getReg (setReg m2.regs rd v2) rd = v2
    exact getReg_setReg_same m2.regs rd v2 hrd
  have h4 : stepBytes (wordBytes w3) m3 = some m4 := by
    have h := stepWord_movk rd ((v.toNat / 281474976710656) % 65536) 3 m3
    simpa [stepWord, w3, m4, v3, hv2] using h
  have hv3 : getReg m4.regs rd = v3 := by
    show getReg (setReg m3.regs rd v3) rd = v3
    exact getReg_setReg_same m3.regs rd v3 hrd
  have hexec : execSeq ((mov64Words rd v).map wordBytes) m = some m4 := by
    simp only [mov64Words, List.map_cons, List.map_nil]
    rw [execSeq_cons h1, execSeq_cons h2, execSeq_cons h3, execSeq_cons h4]
    rfl
  refine ⟨m4, hexec, by rfl, ?_, ?_, by rfl, by rfl, by rfl, ?_⟩
  · simp [m4, m3, m2, m1]
  · rw [hv3]
    exact mov64Words_value v
  · intro r hr
    show getReg (setReg m3.regs rd v3) r = getReg m.regs r
    rw [getReg_setReg_ne _ rd r v3 hr]
    show getReg (setReg m2.regs rd v2) r = getReg m.regs r
    rw [getReg_setReg_ne _ rd r v2 hr]
    show getReg (setReg m1.regs rd v1) r = getReg m.regs r
    rw [getReg_setReg_ne _ rd r v1 hr]
    show getReg (setReg m.regs rd v0) r = getReg m.regs r
    rw [getReg_setReg_ne _ rd r v0 hr]

theorem lower_push_common
    {P codeBase codeOff sp m stack locals globals bits val ins}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096)
    (hbits : valBits val = bits)
    (hwords : lowerWords 0 stack.length ins =
      mov64Words x0 bits ++ [storeSlotWord stack.length x0]) :
    ∃ m', execSeq ((mov64Words x0 bits).map wordBytes ++
        [storeSlot stack.length x0]) m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length ins).length) sp m'
        (val :: stack) locals globals := by
  have hx0 : x0.num < 31 := by decide
  obtain ⟨m4, hmov, hmem4, hpc4, hx0val, hflags4, hsys4, hsp4, hothers⟩ :=
    step_mov64 x0 bits m hx0
  have hbase21 : getReg m4.regs x21 = slotRegBits := by
    rw [hothers x21 (by decide)]
    exact frame_hr21 hframe
  have hstore := step_storeSlot stack.length x0 m4 hbase21 (by omega)
  let m5 : Machine := { m4 with
    mem := write64 m4.mem (slotAddr stack.length) (getReg m4.regs x0),
    pc := m4.pc + 4 }
  have hstore' : stepBytes (storeSlot stack.length x0) m4 = some m5 := by
    simpa [storeSlot, m5] using hstore
  have hexec : execSeq ((mov64Words x0 bits).map wordBytes ++
      [storeSlot stack.length x0]) m = some m5 := by
    have h := execSeq_snoc (chunks := (mov64Words x0 bits).map wordBytes)
      (bs := storeSlot stack.length x0) (m := m) (m' := m4) (m'' := m5)
      hmov hstore'
    simpa using h
  have hlen : (lowerInstr 0 stack.length ins).length = 20 := by
    unfold lowerInstr; rw [hwords]
    rw [List.map_append, join_append]
    simp [flatMap_wordBytes_length, wordBytes_length, mov64Words]
  have hmem5 : m5.mem = write64 m.mem (slotAddr stack.length) (valBits val) := by
    have hx0' : getReg m4.regs x0 = bits := hx0val
    simp [m5, hmem4, hx0', hbits]
  have hr19 : getReg m5.regs x19 = arenaRegBits := by
    show getReg m4.regs x19 = arenaRegBits
    rw [hothers x19 (by decide)]
    exact frame_hr19 hframe
  have hr20 : getReg m5.regs x20 = globalRegBits := by
    show getReg m4.regs x20 = globalRegBits
    rw [hothers x20 (by decide)]
    exact frame_hr20 hframe
  have hr21 : getReg m5.regs x21 = slotRegBits := by
    show getReg m4.regs x21 = slotRegBits
    exact hbase21
  have hpc5 : m5.pc = codeBase + (codeOff + 20) := by
    have hpc0 := frame_hpc hframe
    simp only [m5, hpc4]; rw [hpc0]; omega
  refine ⟨m5, hexec, ?_⟩
  rw [hlen]
  refine ⟨hr19, hr20, hr21, hpc5, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · rw [hmem5]
    exact LocalsOn.write_slot (frame_hlocals hframe) (frame_hlocalLen hframe)
  · rw [hmem5]
    exact GlobalsOn.write_slot (frame_hglobals hframe) (frame_hglobalLen hframe)
      (by omega)
  · rw [hmem5]
    exact StackOn.push (frame_hstack hframe)
  · exact frame_hlocalLen hframe
  · exact frame_hglobalLen hframe
  · simp only [List.length_cons]; omega

theorem lower_pushI64
    {P codeBase codeOff sp m stack locals globals v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096) :
    ∃ m', execSeq ((mov64Words x0 v).map wordBytes ++
        [storeSlot stack.length x0]) m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.pushI64 v)).length) sp m'
        (.i64 v :: stack) locals globals :=
  lower_push_common (val := .i64 v) (bits := v) hframe hbound rfl (by rfl)

theorem lower_pushU64
    {P codeBase codeOff sp m stack locals globals v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096) :
    ∃ m', execSeq ((mov64Words x0 v).map wordBytes ++
        [storeSlot stack.length x0]) m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.pushU64 v)).length) sp m'
        (.u64 v :: stack) locals globals :=
  lower_push_common (val := .u64 v) (bits := v) hframe hbound rfl (by rfl)

theorem lower_pushBool
    {P codeBase codeOff sp m stack locals globals b}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096) :
    ∃ m', execSeq ((mov64Words x0 (if b then 1#64 else 0#64)).map wordBytes ++
        [storeSlot stack.length x0]) m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.pushBool b)).length) sp m'
        (.bool b :: stack) locals globals :=
  lower_push_common (val := .bool b) (bits := if b then 1#64 else 0#64)
    hframe hbound rfl (by rfl)


theorem LocalsOn.write_local_at {mem : Nat → U8} {locals : List Val}
    {idx : Nat} {v : Val} (h : LocalsOn mem locals)
    (hval : locals[idx]? = some v) (hlen : locals.length ≤ 4096) :
    LocalsOn (write64 mem (localAddr idx) (valBits v)) locals := by
  intro j x hj
  by_cases hji : j = idx
  · subst j
    rw [hj] at hval
    injection hval with hvx
    subst x
    exact read64_write64 mem (localAddr idx) (valBits v)
  · have hdis : localAddr j + 8 ≤ localAddr idx ∨ localAddr idx + 8 ≤ localAddr j :=
      local_local_disjoint hji
    rw [read64_write64_disjointA64 _ _ _ _ hdis]
    exact h j x hj

theorem GlobalsOn.write_global_at {mem : Nat → U8} {globals : List Val}
    {idx : Nat} {v : Val} (h : GlobalsOn mem globals)
    (hval : globals[idx]? = some v) (hidx : idx < 4096) :
    GlobalsOn (write64 mem (globalAddr idx) (valBits v)) globals := by
  intro j x hj
  by_cases hji : j = idx
  · subst j
    rw [hj] at hval
    injection hval with hvx
    subst x
    exact read64_write64 mem (globalAddr idx) (valBits v)
  · have hdis : globalAddr j + 8 ≤ globalAddr idx ∨
        globalAddr idx + 8 ≤ globalAddr j := global_global_disjoint hji
    rw [read64_write64_disjointA64 _ _ _ _ hdis]
    exact h j x hj

theorem lower_loadLocal
    {P codeBase codeOff sp m stack locals globals idx ty v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096) (hidx : idx < 4096)
    (hval : locals[idx]? = some v) :
    ∃ m', execSeq [loadLocal x0 idx, storeSlot stack.length x0] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.loadLocal idx ty)).length) sp m'
        (v :: stack) locals globals := by
  have hlen : (lowerInstr 0 stack.length (.loadLocal idx ty)).length = 8 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hl := step_loadLocal x0 idx m (frame_hr19 hframe) hidx
  have hread : read64 m.mem (localAddr idx) = valBits v :=
    frame_hlocals hframe idx v hval
  let m1 : Machine := { m with
    regs := setReg m.regs x0 (valBits v), pc := m.pc + 4 }
  have hl' : stepBytes (loadLocal x0 idx) m = some m1 := by
    simpa [loadLocal, m1, hread] using hl
  have hbase21 : getReg m1.regs x21 = slotRegBits := by
    simp [m1]
    rw [getReg_x21_base_x0]
    exact frame_hr21 hframe
  have hs := step_storeSlot stack.length x0 m1 hbase21 (by omega)
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (slotAddr stack.length) (getReg m1.regs x0),
    pc := m1.pc + 4 }
  have hs' : stepBytes (storeSlot stack.length x0) m1 = some m2 := by
    simpa [storeSlot, m2] using hs
  have hexec : execSeq [loadLocal x0 idx, storeSlot stack.length x0] m = some m2 := by
    simp [execSeq, hl', hs']
  have hx0 : getReg m1.regs x0 = valBits v := getReg_setReg_same _ _ _ (by decide)
  have hmem2 : m2.mem = write64 m.mem (slotAddr stack.length) (valBits v) := by
    simp [m2, m1, hx0]
  have hr19 : getReg m2.regs x19 = arenaRegBits := by
    show getReg m1.regs x19 = arenaRegBits
    simp [m1]
    rw [getReg_x19_base_x0]
    exact frame_hr19 hframe
  have hr20 : getReg m2.regs x20 = globalRegBits := by
    show getReg m1.regs x20 = globalRegBits
    simp [m1]
    rw [getReg_x20_base_x0]
    exact frame_hr20 hframe
  have hr21 : getReg m2.regs x21 = slotRegBits := by
    show getReg m1.regs x21 = slotRegBits
    exact hbase21
  have hpc2 : m2.pc = codeBase + (codeOff + 8) := by
    have hpc0 := frame_hpc hframe
    simp only [m2, m1]; rw [hpc0]; omega
  refine ⟨m2, hexec, ?_⟩
  rw [hlen]
  refine ⟨hr19, hr20, hr21, hpc2, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · rw [hmem2]
    exact LocalsOn.write_slot (frame_hlocals hframe) (frame_hlocalLen hframe)
  · rw [hmem2]
    exact GlobalsOn.write_slot (frame_hglobals hframe) (frame_hglobalLen hframe)
      (by omega)
  · rw [hmem2]
    exact StackOn.push (frame_hstack hframe)
  · exact frame_hlocalLen hframe
  · exact frame_hglobalLen hframe
  · simp only [List.length_cons]; omega

theorem lower_loadGlobal
    {P codeBase codeOff sp m stack locals globals idx ty v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096) (hidx : idx < 4096)
    (hval : globals[idx]? = some v) :
    ∃ m', execSeq [loadGlobal x0 idx, storeSlot stack.length x0] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.loadGlobal idx ty)).length) sp m'
        (v :: stack) locals globals := by
  have hlen : (lowerInstr 0 stack.length (.loadGlobal idx ty)).length = 8 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hl := step_loadGlobal x0 idx m (frame_hr20 hframe) hidx
  have hread : read64 m.mem (globalAddr idx) = valBits v :=
    frame_hglobals hframe idx v hval
  let m1 : Machine := { m with
    regs := setReg m.regs x0 (valBits v), pc := m.pc + 4 }
  have hl' : stepBytes (loadGlobal x0 idx) m = some m1 := by
    simpa [loadGlobal, m1, hread] using hl
  have hbase21 : getReg m1.regs x21 = slotRegBits := by
    simp [m1]
    rw [getReg_x21_base_x0]
    exact frame_hr21 hframe
  have hs := step_storeSlot stack.length x0 m1 hbase21 (by omega)
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (slotAddr stack.length) (getReg m1.regs x0),
    pc := m1.pc + 4 }
  have hs' : stepBytes (storeSlot stack.length x0) m1 = some m2 := by
    simpa [storeSlot, m2] using hs
  have hexec : execSeq [loadGlobal x0 idx, storeSlot stack.length x0] m = some m2 := by
    simp [execSeq, hl', hs']
  have hx0 : getReg m1.regs x0 = valBits v := getReg_setReg_same _ _ _ (by decide)
  have hmem2 : m2.mem = write64 m.mem (slotAddr stack.length) (valBits v) := by
    simp [m2, m1, hx0]
  have hr19 : getReg m2.regs x19 = arenaRegBits := by
    show getReg m1.regs x19 = arenaRegBits
    simp [m1]
    rw [getReg_x19_base_x0]
    exact frame_hr19 hframe
  have hr20 : getReg m2.regs x20 = globalRegBits := by
    show getReg m1.regs x20 = globalRegBits
    simp [m1]
    rw [getReg_x20_base_x0]
    exact frame_hr20 hframe
  have hr21 : getReg m2.regs x21 = slotRegBits := by
    show getReg m1.regs x21 = slotRegBits
    exact hbase21
  have hpc2 : m2.pc = codeBase + (codeOff + 8) := by
    have hpc0 := frame_hpc hframe
    simp only [m2, m1]; rw [hpc0]; omega
  refine ⟨m2, hexec, ?_⟩
  rw [hlen]
  refine ⟨hr19, hr20, hr21, hpc2, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · rw [hmem2]
    exact LocalsOn.write_slot (frame_hlocals hframe) (frame_hlocalLen hframe)
  · rw [hmem2]
    exact GlobalsOn.write_slot (frame_hglobals hframe) (frame_hglobalLen hframe)
      (by omega)
  · rw [hmem2]
    exact StackOn.push (frame_hstack hframe)
  · exact frame_hlocalLen hframe
  · exact frame_hglobalLen hframe
  · simp only [List.length_cons]; omega

theorem lower_storeLocal
    {P codeBase codeOff sp m stack locals globals val rest idx ty locals'}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = val :: rest) (hidx : idx < 4096)
    (hset : setAt locals idx val = some locals') :
    ∃ m', execSeq [loadSlot x0 (stack.length - 1), storeLocal idx x0] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.storeLocal idx ty)).length) sp m'
        rest locals' globals := by
  have hlen : (lowerInstr 0 stack.length (.storeLocal idx ty)).length = 8 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
  have hd : stack.length - 1 < 4096 := by omega
  have hl := step_loadSlot x0 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits val := by
    have hx : stack[0]? = some val := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 val hx
    simpa using this
  let m1 : Machine := { m with
    regs := setReg m.regs x0 (valBits val), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x0 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  have hbase19 : getReg m1.regs x19 = arenaRegBits := by
    simp [m1]
    rw [getReg_x19_base_x0]
    exact frame_hr19 hframe
  have hs := step_storeLocal idx x0 m1 hbase19 hidx
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (localAddr idx) (getReg m1.regs x0),
    pc := m1.pc + 4 }
  have hs' : stepBytes (storeLocal idx x0) m1 = some m2 := by
    simpa [storeLocal, m2] using hs
  have hexec : execSeq [loadSlot x0 (stack.length - 1), storeLocal idx x0] m = some m2 := by
    simp [execSeq, hl', hs']
  have hx0 : getReg m1.regs x0 = valBits val := getReg_setReg_same _ _ _ (by decide)
  have hmem2 : m2.mem = write64 m.mem (localAddr idx) (valBits val) := by
    simp [m2, m1, hx0]
  have hr19 : getReg m2.regs x19 = arenaRegBits := by
    show getReg m1.regs x19 = arenaRegBits
    exact hbase19
  have hr20 : getReg m2.regs x20 = globalRegBits := by
    show getReg m1.regs x20 = globalRegBits
    simp [m1]
    rw [getReg_x20_base_x0]
    exact frame_hr20 hframe
  have hr21 : getReg m2.regs x21 = slotRegBits := by
    show getReg m1.regs x21 = slotRegBits
    simp [m1]
    rw [getReg_x21_base_x0]
    exact frame_hr21 hframe
  have hpc2 : m2.pc = codeBase + (codeOff + 8) := by
    have hpc0 := frame_hpc hframe
    simp only [m2, m1]; rw [hpc0]; omega
  have hstackRest : StackOn m2.mem rest := by
    have htail : StackOn m.mem rest := by
      have := StackOn.tail (mem := m.mem) (v := val) (rest := rest)
        (by simpa [hstackEq] using frame_hstack hframe)
      exact this
    rw [hmem2]
    exact StackOn.write_local htail (by omega) hidx
  have hllen' : locals'.length ≤ 4096 := by
    rw [setAt_length hset]; exact frame_hlocalLen hframe
  have hrlen : rest.length ≤ 4096 := by
    have := frame_hstackLen hframe; rw [hstackEq] at this; simp at this; omega
  refine ⟨m2, hexec, ?_⟩
  rw [hlen]
  refine ⟨hr19, hr20, hr21, hpc2, ?_, ?_, hstackRest, hllen',
    frame_hglobalLen hframe, hrlen⟩
  · rw [hmem2]
    exact LocalsOn.setAt (frame_hlocals hframe) hset
  · rw [hmem2]
    exact GlobalsOn.write_local (frame_hglobals hframe) (frame_hglobalLen hframe) hidx

theorem lower_storeGlobal
    {P codeBase codeOff sp m stack locals globals val rest idx ty globals'}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = val :: rest) (hidx : idx < 4096)
    (hset : setAt globals idx val = some globals') :
    ∃ m', execSeq [loadSlot x0 (stack.length - 1), storeGlobal idx x0] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.storeGlobal idx ty)).length) sp m'
        rest locals globals' := by
  have hlen : (lowerInstr 0 stack.length (.storeGlobal idx ty)).length = 8 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
  have hd : stack.length - 1 < 4096 := by omega
  have hl := step_loadSlot x0 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits val := by
    have hx : stack[0]? = some val := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 val hx
    simpa using this
  let m1 : Machine := { m with
    regs := setReg m.regs x0 (valBits val), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x0 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  have hbase20 : getReg m1.regs x20 = globalRegBits := by
    simp [m1]
    rw [getReg_x20_base_x0]
    exact frame_hr20 hframe
  have hs := step_storeGlobal idx x0 m1 hbase20 hidx
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (globalAddr idx) (getReg m1.regs x0),
    pc := m1.pc + 4 }
  have hs' : stepBytes (storeGlobal idx x0) m1 = some m2 := by
    simpa [storeGlobal, m2] using hs
  have hexec : execSeq [loadSlot x0 (stack.length - 1), storeGlobal idx x0] m = some m2 := by
    simp [execSeq, hl', hs']
  have hx0 : getReg m1.regs x0 = valBits val := getReg_setReg_same _ _ _ (by decide)
  have hmem2 : m2.mem = write64 m.mem (globalAddr idx) (valBits val) := by
    simp [m2, m1, hx0]
  have hr19 : getReg m2.regs x19 = arenaRegBits := by
    show getReg m1.regs x19 = arenaRegBits
    simp [m1]
    rw [getReg_x19_base_x0]
    exact frame_hr19 hframe
  have hr20 : getReg m2.regs x20 = globalRegBits := by
    show getReg m1.regs x20 = globalRegBits
    exact hbase20
  have hr21 : getReg m2.regs x21 = slotRegBits := by
    show getReg m1.regs x21 = slotRegBits
    simp [m1]
    rw [getReg_x21_base_x0]
    exact frame_hr21 hframe
  have hpc2 : m2.pc = codeBase + (codeOff + 8) := by
    have hpc0 := frame_hpc hframe
    simp only [m2, m1]; rw [hpc0]; omega
  have hstackRest : StackOn m2.mem rest := by
    have htail : StackOn m.mem rest := by
      have := StackOn.tail (mem := m.mem) (v := val) (rest := rest)
        (by simpa [hstackEq] using frame_hstack hframe)
      exact this
    rw [hmem2]
    exact StackOn.write_global htail (by omega) hidx
  have hgllen' : globals'.length ≤ 4096 := by
    rw [setAt_length hset]; exact frame_hglobalLen hframe
  have hrlen : rest.length ≤ 4096 := by
    have := frame_hstackLen hframe; rw [hstackEq] at this; simp at this; omega
  refine ⟨m2, hexec, ?_⟩
  rw [hlen]
  refine ⟨hr19, hr20, hr21, hpc2, ?_, ?_, hstackRest,
    frame_hlocalLen hframe, hgllen', hrlen⟩
  · rw [hmem2]
    exact LocalsOn.write_global (frame_hlocals hframe) (frame_hlocalLen hframe) hidx
  · rw [hmem2]
    exact GlobalsOn.setAt (frame_hglobals hframe) hset

theorem lower_dup
    {P codeBase codeOff sp m stack locals globals v rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096) (hstackEq : stack = v :: rest) :
    ∃ m', execSeq [loadSlot x0 (stack.length - 1),
        storeSlot stack.length x0] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length .dup).length) sp m'
        (v :: stack) locals globals := by
  have hlen : (lowerInstr 0 stack.length .dup).length = 8 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hd : stack.length - 1 < 4096 := by omega
  have hl := step_loadSlot x0 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits v := by
    have hx : stack[0]? = some v := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 v hx
    simpa using this
  let m1 : Machine := { m with
    regs := setReg m.regs x0 (valBits v), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x0 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  have hbase21 : getReg m1.regs x21 = slotRegBits := by
    simp [m1]
    rw [getReg_x21_base_x0]
    exact frame_hr21 hframe
  have hs := step_storeSlot stack.length x0 m1 hbase21 (by omega)
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (slotAddr stack.length) (getReg m1.regs x0),
    pc := m1.pc + 4 }
  have hs' : stepBytes (storeSlot stack.length x0) m1 = some m2 := by
    simpa [storeSlot, m2] using hs
  have hexec : execSeq [loadSlot x0 (stack.length - 1),
      storeSlot stack.length x0] m = some m2 := by
    simp [execSeq, hl', hs']
  have hx0 : getReg m1.regs x0 = valBits v := getReg_setReg_same _ _ _ (by decide)
  have hmem2 : m2.mem = write64 m.mem (slotAddr stack.length) (valBits v) := by
    simp [m2, m1, hx0]
  have hr19 : getReg m2.regs x19 = arenaRegBits := by
    show getReg m1.regs x19 = arenaRegBits
    simp [m1]; rw [getReg_x19_base_x0]; exact frame_hr19 hframe
  have hr20 : getReg m2.regs x20 = globalRegBits := by
    show getReg m1.regs x20 = globalRegBits
    simp [m1]; rw [getReg_x20_base_x0]; exact frame_hr20 hframe
  have hr21 : getReg m2.regs x21 = slotRegBits := by
    show getReg m1.regs x21 = slotRegBits
    exact hbase21
  have hpc2 : m2.pc = codeBase + (codeOff + 8) := by
    have hpc0 := frame_hpc hframe
    simp only [m2, m1]; rw [hpc0]; omega
  refine ⟨m2, hexec, ?_⟩
  rw [hlen]
  refine ⟨hr19, hr20, hr21, hpc2, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · rw [hmem2]
    exact LocalsOn.write_slot (frame_hlocals hframe) (frame_hlocalLen hframe)
  · rw [hmem2]
    exact GlobalsOn.write_slot (frame_hglobals hframe) (frame_hglobalLen hframe)
      (by omega)
  · rw [hmem2]
    have hs0 : StackOn m.mem (v :: rest) := by
      simpa [hstackEq] using frame_hstack hframe
    simpa [hstackEq] using StackOn.dup hs0
  · exact frame_hlocalLen hframe
  · exact frame_hglobalLen hframe
  · simp only [List.length_cons]; omega

theorem noop_word_step (m : Machine) :
    stepBytes (wordBytes (movX xzr xzr)) m = some { m with pc := m.pc + 4 } := by
  have h := stepWord_mov xzr xzr m
  have hreg : setReg m.regs xzr (getReg m.regs xzr) = m.regs := by
    rw [getReg_xzr, setReg_xzr]
  simpa [stepWord, hreg] using h

theorem lower_nop
    {P codeBase codeOff sp m stack locals globals}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals) :
    ∃ m', execSeq [wordBytes (movX xzr xzr)] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length .nop).length) sp m'
        stack locals globals := by
  have hlen : (lowerInstr 0 stack.length .nop).length = 4 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hs := noop_word_step m
  let m1 : Machine := { m with pc := m.pc + 4 }
  have hs' : stepBytes (wordBytes (movX xzr xzr)) m = some m1 := by
    simpa [m1] using hs
  have hexec : execSeq [wordBytes (movX xzr xzr)] m = some m1 := by
    simp [execSeq, hs']
  have hpc1 : m1.pc = codeBase + (codeOff + 4) := by
    have hpc0 := frame_hpc hframe
    simp only [m1]; rw [hpc0]; omega
  refine ⟨m1, hexec, ?_⟩
  rw [hlen]
  rcases hframe with ⟨hr19, hr20, hr21, hpc, hloc, hglob, hstack, hllen, hglen, hslen⟩
  exact ⟨hr19, hr20, hr21, hpc1, hloc, hglob, hstack, hllen, hglen, hslen⟩

theorem lower_label
    {P codeBase codeOff sp m stack locals globals id}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals) :
    ∃ m', execSeq [wordBytes (movX xzr xzr)] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.label id)).length) sp m'
        stack locals globals := by
  have hlen : (lowerInstr 0 stack.length (.label id)).length = 4 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hs := noop_word_step m
  let m1 : Machine := { m with pc := m.pc + 4 }
  have hs' : stepBytes (wordBytes (movX xzr xzr)) m = some m1 := by
    simpa [m1] using hs
  have hexec : execSeq [wordBytes (movX xzr xzr)] m = some m1 := by
    simp [execSeq, hs']
  have hpc1 : m1.pc = codeBase + (codeOff + 4) := by
    have hpc0 := frame_hpc hframe
    simp only [m1]; rw [hpc0]; omega
  refine ⟨m1, hexec, ?_⟩
  rw [hlen]
  rcases hframe with ⟨hr19, hr20, hr21, hpc, hloc, hglob, hstack, hllen, hglen, hslen⟩
  exact ⟨hr19, hr20, hr21, hpc1, hloc, hglob, hstack, hllen, hglen, hslen⟩

theorem lower_pop
    {P codeBase codeOff sp m stack locals globals v rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = v :: rest) :
    ∃ m', execSeq [wordBytes (movX xzr xzr)] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length .pop).length) sp m'
        rest locals globals := by
  have hlen : (lowerInstr 0 stack.length .pop).length = 4 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hs := noop_word_step m
  let m1 : Machine := { m with pc := m.pc + 4 }
  have hs' : stepBytes (wordBytes (movX xzr xzr)) m = some m1 := by
    simpa [m1] using hs
  have hexec : execSeq [wordBytes (movX xzr xzr)] m = some m1 := by
    simp [execSeq, hs']
  have hpc1 : m1.pc = codeBase + (codeOff + 4) := by
    have hpc0 := frame_hpc hframe
    simp only [m1]; rw [hpc0]; omega
  have hstackRest : StackOn m1.mem rest :=
    StackOn.tail (by simpa [hstackEq] using frame_hstack hframe)
  refine ⟨m1, hexec, ?_⟩
  rw [hlen]
  rcases hframe with ⟨hr19, hr20, hr21, hpc, hloc, hglob, hstack, hllen, hglen, hslen⟩
  refine ⟨hr19, hr20, hr21, hpc1, hloc, hglob, hstackRest, hllen, hglen, ?_⟩
  rw [hstackEq] at hslen
  simp only [List.length_cons] at hslen
  omega


theorem branchTarget_bCond4 (c : Cond) (pc : Nat)
    (h : pc + 8 < 18446744073709551616) :
    branchTarget pc 19 ((bCondRel c 4 / 32) % 524288) = pc + 8 := by
  rw [bCondRel_imm_one]
  have hs : (1 : Nat) % 2 ^ 19 < 2 ^ (19 - 1) := by decide
  have hno : pc + 4 + (1 : Nat) % 2 ^ 19 * 4 < 18446744073709551616 := by
    have h1 : (1 : Nat) % 2 ^ 19 = 1 := by decide
    rw [h1]; omega
  simpa using branchTarget_small pc 19 1 hs hno

theorem lower_unsigned_binary
    {P codeBase codeOff sp m stack locals globals b a rest resVal resBits opWord}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = b :: a :: rest)
    (hbits : valBits resVal = resBits)
    (hstepOp : ∃ m2,
      execSeq [loadSlot x0 (stack.length - 2), loadSlot x1 (stack.length - 1)] m = some m2 ∧
      m2.mem = m.mem ∧ m2.pc = m.pc + 8 ∧
      getReg m2.regs x0 = valBits a ∧ getReg m2.regs x1 = valBits b ∧
      getReg m2.regs x19 = arenaRegBits ∧
      getReg m2.regs x20 = globalRegBits ∧
      getReg m2.regs x21 = slotRegBits ∧
      ∃ m3, stepBytes (wordBytes opWord) m2 = some m3 ∧
        m3.mem = m2.mem ∧ m3.pc = m2.pc + 4 ∧
        getReg m3.regs x2 = resBits ∧
        getReg m3.regs x19 = arenaRegBits ∧
        getReg m3.regs x20 = globalRegBits ∧
        getReg m3.regs x21 = slotRegBits) :
    ∃ m',
      execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes opWord,
        storeSlot (stack.length - 2) x2] m = some m' ∧
      FrameRelated P codeBase (codeOff + 16) sp m' (resVal :: rest) locals globals := by
  rcases hstepOp with ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19m2, hr20m2, hr21m2,
    m3, hop, hmem3, hpc3, hx2, hr19m3, hr20m3, hr21m3⟩
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 < 4096 := by omega
  have hstore := step_storeSlot (stack.length - 2) x2 m3 hr21m3 hd
  let m4 : Machine := { m3 with
    mem := write64 m3.mem (slotAddr (stack.length - 2)) (getReg m3.regs x2),
    pc := m3.pc + 4 }
  have hstore' : stepBytes (storeSlot (stack.length - 2) x2) m3 = some m4 := by
    simpa [storeSlot, m4] using hstore
  have hexec : execSeq [loadSlot x0 (stack.length - 2),
      loadSlot x1 (stack.length - 1), wordBytes opWord,
      storeSlot (stack.length - 2) x2] m = some m4 := by
    have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes opWord]) (bs := storeSlot (stack.length - 2) x2)
      (m := m) (m' := m3) (m'' := m4)
      (by
        have h1 := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
            loadSlot x1 (stack.length - 1)]) (bs := wordBytes opWord)
          (m := m) (m' := m2) (m'' := m3) hload hop
        simpa using h1)
      hstore'
    simpa using h
  have hmem4 : m4.mem = write64 m.mem
      (slotAddr ((b :: a :: rest).length - 2)) (valBits resVal) := by
    have hlenEq : (b :: a :: rest).length = stack.length := by rw [hstackEq]
    rw [hlenEq]
    have hx2' : getReg m3.regs x2 = valBits resVal := by rw [hx2, hbits]
    simp [m4, hmem3, hmem2, hx2']
  have hr19 : getReg m4.regs x19 = arenaRegBits := by simpa [m4] using hr19m3
  have hr20 : getReg m4.regs x20 = globalRegBits := by simpa [m4] using hr20m3
  have hr21 : getReg m4.regs x21 = slotRegBits := by simpa [m4] using hr21m3
  have hpc4 : m4.pc = codeBase + (codeOff + 16) := by
    have hpc0 := frame_hpc hframe
    simp only [m4, hpc3, hpc2]; rw [hpc0]; omega
  refine ⟨m4, hexec, ?_⟩
  exact frame_binary_finish (P := P) (codeBase := codeBase)
    (codeOff := codeOff) (newOff := codeOff + 16)
    (m0 := m) (m2 := m4) (b := b) (a := a) (res := resVal) (rest := rest)
    (by simpa [hstackEq] using hframe) hmem4 hr19 hr20 hr21 hpc4

theorem lower_add_u64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    ∃ m', execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (addRegX x2 x0 x1),
        storeSlot (stack.length - 2) x2] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .add .u64)).length)
        sp m' (.u64 (a + b) :: rest) locals globals := by
  have hlen : (lowerInstr 0 stack.length (.binary .add .u64)).length = 16 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hres := lower_unsigned_binary (P := P) (codeBase := codeBase)
    (codeOff := codeOff) (sp := sp) (m := m) (stack := stack)
    (locals := locals) (globals := globals) (b := .u64 b) (a := .u64 a)
    (rest := rest) (resVal := .u64 (a + b)) (resBits := a + b)
    (opWord := addRegX x2 x0 x1) hframe hstackEq rfl ?_
  · simpa [hlen] using hres
  · obtain ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21, hfl, hsy⟩ :=
      exec_load_two hframe hstackEq
    let m3 : Machine := { m2 with
      regs := setReg m2.regs x2 (getReg m2.regs x0 + getReg m2.regs x1),
      pc := m2.pc + 4 }
    have hop : stepBytes (wordBytes (addRegX x2 x0 x1)) m2 = some m3 := by
      have h := stepWord_addReg x2 x0 x1 m2
      simpa [stepWord, m3] using h
    refine ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21,
      m3, hop, by rfl, rfl, ?_, ?_, ?_, ?_⟩
    · have hx0' : getReg m2.regs x0 = a := hx0
      have hx1' : getReg m2.regs x1 = b := hx1
      have hm3x2 : getReg m3.regs x2 = getReg m2.regs x0 + getReg m2.regs x1 := by
        simpa [m3] using getReg_setReg_same m3.regs x2 _ (by decide)
      rw [hm3x2, hx0', hx1']
    · simp [m3, getReg_setReg_ne _ x2 x19 _ (by decide), hr19]
    · simp [m3, getReg_setReg_ne _ x2 x20 _ (by decide), hr20]
    · simp [m3, getReg_setReg_ne _ x2 x21 _ (by decide), hr21]

theorem lower_sub_u64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    ∃ m', execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subRegX x2 x0 x1),
        storeSlot (stack.length - 2) x2] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .sub .u64)).length)
        sp m' (.u64 (a - b) :: rest) locals globals := by
  have hlen : (lowerInstr 0 stack.length (.binary .sub .u64)).length = 16 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hres := lower_unsigned_binary (P := P) (codeBase := codeBase)
    (codeOff := codeOff) (sp := sp) (m := m) (stack := stack)
    (locals := locals) (globals := globals) (b := .u64 b) (a := .u64 a)
    (rest := rest) (resVal := .u64 (a - b)) (resBits := a - b)
    (opWord := subRegX x2 x0 x1) hframe hstackEq rfl ?_
  · simpa [hlen] using hres
  · obtain ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21, hfl, hsy⟩ :=
      exec_load_two hframe hstackEq
    let m3 : Machine := { m2 with
      regs := setReg m2.regs x2 (getReg m2.regs x0 - getReg m2.regs x1),
      pc := m2.pc + 4 }
    have hop : stepBytes (wordBytes (subRegX x2 x0 x1)) m2 = some m3 := by
      have h := stepWord_subReg x2 x0 x1 m2
      simpa [stepWord, m3] using h
    refine ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21,
      m3, hop, by rfl, rfl, ?_, ?_, ?_, ?_⟩
    · have hx0' : getReg m2.regs x0 = a := hx0
      have hx1' : getReg m2.regs x1 = b := hx1
      have hm3x2 : getReg m3.regs x2 = getReg m2.regs x0 - getReg m2.regs x1 := by
        simpa [m3] using getReg_setReg_same m2.regs x2 _ (by decide)
      rw [hm3x2, hx0', hx1']
    · simp [m3, getReg_setReg_ne _ x2 x19 _ (by decide), hr19]
    · simp [m3, getReg_setReg_ne _ x2 x20 _ (by decide), hr20]
    · simp [m3, getReg_setReg_ne _ x2 x21 _ (by decide), hr21]

theorem lower_mul_u64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    ∃ m', execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (mulX x2 x0 x1),
        storeSlot (stack.length - 2) x2] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .mul .u64)).length)
        sp m' (.u64 (a * b) :: rest) locals globals := by
  have hlen : (lowerInstr 0 stack.length (.binary .mul .u64)).length = 16 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hres := lower_unsigned_binary (P := P) (codeBase := codeBase)
    (codeOff := codeOff) (sp := sp) (m := m) (stack := stack)
    (locals := locals) (globals := globals) (b := .u64 b) (a := .u64 a)
    (rest := rest) (resVal := .u64 (a * b)) (resBits := a * b)
    (opWord := mulX x2 x0 x1) hframe hstackEq rfl ?_
  · simpa [hlen] using hres
  · obtain ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21, hfl, hsy⟩ :=
      exec_load_two hframe hstackEq
    let m3 : Machine := { m2 with
      regs := setReg m2.regs x2 (getReg m2.regs x0 * getReg m2.regs x1),
      pc := m2.pc + 4 }
    have hop : stepBytes (wordBytes (mulX x2 x0 x1)) m2 = some m3 := by
      have h := stepWord_mul x2 x0 x1 m2
      simpa [stepWord, m3] using h
    refine ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21,
      m3, hop, by rfl, rfl, ?_, ?_, ?_, ?_⟩
    · have hx0' : getReg m2.regs x0 = a := hx0
      have hx1' : getReg m2.regs x1 = b := hx1
      have hm3x2 : getReg m3.regs x2 = getReg m2.regs x0 * getReg m2.regs x1 := by
        simpa [m3] using getReg_setReg_same m2.regs x2 _ (by decide)
      rw [hm3x2, hx0', hx1']
    · simp [m3, getReg_setReg_ne _ x2 x19 _ (by decide), hr19]
    · simp [m3, getReg_setReg_ne _ x2 x20 _ (by decide), hr20]
    · simp [m3, getReg_setReg_ne _ x2 x21 _ (by decide), hr21]


theorem lower_signed_binary_guard
    {P codeBase codeOff sp m stack locals globals b a rest resVal resBits opWord cond ovf}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = b :: a :: rest)
    (hbits : valBits resVal = resBits)
    (haddr : m.pc + 64 < 18446744073709551616)
    (hstepOp : ∃ m2,
      execSeq [loadSlot x0 (stack.length - 2), loadSlot x1 (stack.length - 1)] m = some m2 ∧
      m2.mem = m.mem ∧ m2.pc = m.pc + 8 ∧
      getReg m2.regs x0 = valBits a ∧ getReg m2.regs x1 = valBits b ∧
      getReg m2.regs x19 = arenaRegBits ∧
      getReg m2.regs x20 = globalRegBits ∧
      getReg m2.regs x21 = slotRegBits ∧
      ∃ m3, stepBytes (wordBytes opWord) m2 = some m3 ∧
        m3.mem = m2.mem ∧ m3.pc = m2.pc + 4 ∧
        getReg m3.regs x2 = resBits ∧
        getReg m3.regs x19 = arenaRegBits ∧
        getReg m3.regs x20 = globalRegBits ∧
        getReg m3.regs x21 = slotRegBits ∧
        (evalCond cond m3.flags = !ovf)) :
    (ovf = true ∧
      execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes opWord,
        wordBytes (bCondRel cond 4), wordBytes udf] m = none) ∨
    (ovf = false ∧
      ∃ m_j, execSeq [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes opWord,
          wordBytes (bCondRel cond 4)] m = some m_j ∧
        m_j.pc = m.pc + 20 ∧
        ∃ m', stepBytes (storeSlot (stack.length - 2) x2) m_j = some m' ∧
          FrameRelated P codeBase (codeOff + 24) sp m' (resVal :: rest)
            locals globals) := by
  rcases hstepOp with ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19m2, hr20m2, hr21m2,
    m3, hop, hmem3, hpc3, hx2, hr19m3, hr20m3, hr21m3, hcond⟩
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 < 4096 := by omega
  have hstepJ : stepBytes (wordBytes (bCondRel cond 4)) m3 =
      some { m3 with
        pc := if evalCond cond m3.flags then
          branchTarget m3.pc 19 ((bCondRel cond 4 / 32) % 524288)
        else m3.pc + 4 } := by
    have h := stepWord_bCond cond 4 m3
    simpa [stepWord] using h
  have hloadsOp : execSeq [loadSlot x0 (stack.length - 2),
      loadSlot x1 (stack.length - 1), wordBytes opWord] m = some m3 := by
    have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1)]) (bs := wordBytes opWord)
      (m := m) (m' := m2) (m'' := m3) hload hop
    simpa using h
  cases hovf : ovf with
  | true =>
      left
      have hc : evalCond cond m3.flags = false := by
        rw [hcond, hovf]; rfl
      let m4 : Machine := { m3 with pc := m3.pc + 4 }
      have hj4 : stepBytes (wordBytes (bCondRel cond 4)) m3 = some m4 := by
        simpa [m4, hc] using hstepJ
      have hpre : execSeq [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes opWord,
          wordBytes (bCondRel cond 4)] m = some m4 := by
        have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
            loadSlot x1 (stack.length - 1), wordBytes opWord])
          (bs := wordBytes (bCondRel cond 4)) (m := m) (m' := m3) (m'' := m4)
          hloadsOp hj4
        simpa using h
      have hud : stepBytes (wordBytes udf) m4 = none := by
        simpa [stepWord] using stepWord_udf m4
      have hnone := execSeq_snoc_none (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes opWord,
          wordBytes (bCondRel cond 4)]) (bs := wordBytes udf)
        (m := m) (m' := m4) hpre hud
      exact ⟨rfl, by simpa using hnone⟩
  | false =>
      right
      refine ⟨rfl, ?_⟩
      have hc : evalCond cond m3.flags = true := by
        rw [hcond, hovf]; rfl
      have htarget : branchTarget m3.pc 19 ((bCondRel cond 4 / 32) % 524288) =
          m3.pc + 8 :=
        branchTarget_bCond4 cond m3.pc (by omega)
      let m_j : Machine := { m3 with pc := m3.pc + 8 }
      have hj : stepBytes (wordBytes (bCondRel cond 4)) m3 = some m_j := by
        simpa [m_j, hc, htarget] using hstepJ
      have hpre : execSeq [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes opWord,
          wordBytes (bCondRel cond 4)] m = some m_j := by
        have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
            loadSlot x1 (stack.length - 1), wordBytes opWord])
          (bs := wordBytes (bCondRel cond 4)) (m := m) (m' := m3) (m'' := m_j)
          hloadsOp hj
        simpa using h
      have hpcj : m_j.pc = m.pc + 20 := by
        simp [m_j, hpc3, hpc2]
      refine ⟨m_j, hpre, hpcj, ?_⟩
      have hstore := step_storeSlot (stack.length - 2) x2 m_j hr21m3 hd
      let m' : Machine := { m_j with
        mem := write64 m_j.mem (slotAddr (stack.length - 2)) (getReg m_j.regs x2),
        pc := m_j.pc + 4 }
      have hstore' : stepBytes (storeSlot (stack.length - 2) x2) m_j = some m' := by
        simpa [storeSlot, m'] using hstore
      refine ⟨m', hstore', ?_⟩
      have hmem' : m'.mem = write64 m.mem
          (slotAddr ((b :: a :: rest).length - 2)) (valBits resVal) := by
        have hlenEq : (b :: a :: rest).length = stack.length := by rw [hstackEq]
        rw [hlenEq]
        have hx2' : getReg m_j.regs x2 = valBits resVal := by
          simp [m_j, hx2, hbits]
        simp [m', m_j, hmem3, hmem2, hx2']
      have hpc' : m'.pc = codeBase + (codeOff + 24) := by
        have hpc0 := frame_hpc hframe
        simp only [m', m_j, hpc3, hpc2]; rw [hpc0]; omega
      exact frame_binary_finish (P := P) (codeBase := codeBase)
        (codeOff := codeOff) (newOff := codeOff + 24)
        (m0 := m) (m2 := m') (b := b) (a := a) (res := resVal) (rest := rest)
        (by simpa [hstackEq] using hframe) hmem' hr19m3 hr20m3 hr21m3 hpc'

theorem lower_add_i64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (haddr : m.pc + 64 < 18446744073709551616) :
    (signedAddOverflow a b = true ∧
      execSeq [loadSlot x0 (stack.length - 2), loadSlot x1 (stack.length - 1),
        wordBytes (addsRegX x2 x0 x1), wordBytes (bCondRel .vc 4),
        wordBytes udf] m = none) ∨
    (signedAddOverflow a b = false ∧
      ∃ m_j, execSeq [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (addsRegX x2 x0 x1),
          wordBytes (bCondRel .vc 4)] m = some m_j ∧
        m_j.pc = m.pc + 20 ∧
        ∃ m', stepBytes (storeSlot (stack.length - 2) x2) m_j = some m' ∧
          FrameRelated P codeBase
            (codeOff + (lowerInstr 0 stack.length (.binary .add .i64)).length)
            sp m' (.i64 (a + b) :: rest) locals globals) := by
  have hlen : (lowerInstr 0 stack.length (.binary .add .i64)).length = 24 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hres := lower_signed_binary_guard (P := P) (codeBase := codeBase)
    (codeOff := codeOff) (sp := sp) (m := m) (stack := stack)
    (locals := locals) (globals := globals) (b := .i64 b) (a := .i64 a)
    (rest := rest) (resVal := .i64 (a + b)) (resBits := a + b)
    (opWord := addsRegX x2 x0 x1) (cond := .vc)
    (ovf := signedAddOverflow a b) hframe hstackEq rfl haddr ?_
  · rcases hres with ⟨ht, hn⟩ | ⟨hf, mj, hexec, hpc, m', hstore, hfr⟩
    · exact Or.inl ⟨ht, hn⟩
    · refine Or.inr ⟨hf, mj, hexec, hpc, m', hstore, ?_⟩
      simpa [hlen] using hfr
  · obtain ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21, hfl, hsy⟩ :=
      exec_load_two hframe hstackEq
    have hx0' : getReg m2.regs x0 = a := hx0
    have hx1' : getReg m2.regs x1 = b := hx1
    let m3 : Machine := { m2 with
      regs := setReg m2.regs x2 (getReg m2.regs x0 + getReg m2.regs x1),
      flags := addNZCV (getReg m2.regs x0) (getReg m2.regs x1),
      pc := m2.pc + 4 }
    have hop : stepBytes (wordBytes (addsRegX x2 x0 x1)) m2 = some m3 := by
      have h := stepWord_addsReg x2 x0 x1 m2
      simpa [stepWord, m3] using h
    refine ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21,
      m3, hop, by rfl, rfl, ?_, ?_, ?_, ?_, ?_⟩
    · have hm3x2 : getReg m3.regs x2 = getReg m2.regs x0 + getReg m2.regs x1 := by
        simpa [m3] using getReg_setReg_same m2.regs x2 _ (by decide)
      rw [hm3x2, hx0', hx1']
    · simp [m3, getReg_setReg_ne _ x2 x19 _ (by decide), hr19]
    · simp [m3, getReg_setReg_ne _ x2 x20 _ (by decide), hr20]
    · simp [m3, getReg_setReg_ne _ x2 x21 _ (by decide), hr21]
    · have hflag : m3.flags = addNZCV a b := by simp [m3, hx0', hx1']
      rw [hflag]
      simp [evalCond, signedAddOverflow]

theorem lower_sub_i64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (haddr : m.pc + 64 < 18446744073709551616) :
    (signedSubOverflow a b = true ∧
      execSeq [loadSlot x0 (stack.length - 2), loadSlot x1 (stack.length - 1),
        wordBytes (subsRegX x2 x0 x1), wordBytes (bCondRel .vc 4),
        wordBytes udf] m = none) ∨
    (signedSubOverflow a b = false ∧
      ∃ m_j, execSeq [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX x2 x0 x1),
          wordBytes (bCondRel .vc 4)] m = some m_j ∧
        m_j.pc = m.pc + 20 ∧
        ∃ m', stepBytes (storeSlot (stack.length - 2) x2) m_j = some m' ∧
          FrameRelated P codeBase
            (codeOff + (lowerInstr 0 stack.length (.binary .sub .i64)).length)
            sp m' (.i64 (a - b) :: rest) locals globals) := by
  have hlen : (lowerInstr 0 stack.length (.binary .sub .i64)).length = 24 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hres := lower_signed_binary_guard (P := P) (codeBase := codeBase)
    (codeOff := codeOff) (sp := sp) (m := m) (stack := stack)
    (locals := locals) (globals := globals) (b := .i64 b) (a := .i64 a)
    (rest := rest) (resVal := .i64 (a - b)) (resBits := a - b)
    (opWord := subsRegX x2 x0 x1) (cond := .vc)
    (ovf := signedSubOverflow a b) hframe hstackEq rfl haddr ?_
  · rcases hres with ⟨ht, hn⟩ | ⟨hf, mj, hexec, hpc, m', hstore, hfr⟩
    · exact Or.inl ⟨ht, hn⟩
    · refine Or.inr ⟨hf, mj, hexec, hpc, m', hstore, ?_⟩
      simpa [hlen] using hfr
  · obtain ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21, hfl, hsy⟩ :=
      exec_load_two hframe hstackEq
    have hx0' : getReg m2.regs x0 = a := hx0
    have hx1' : getReg m2.regs x1 = b := hx1
    let m3 : Machine := { m2 with
      regs := setReg m2.regs x2 (getReg m2.regs x0 - getReg m2.regs x1),
      flags := subNZCV (getReg m2.regs x0) (getReg m2.regs x1),
      pc := m2.pc + 4 }
    have hop : stepBytes (wordBytes (subsRegX x2 x0 x1)) m2 = some m3 := by
      have h := stepWord_subsReg x2 x0 x1 m2
      simpa [stepWord, m3] using h
    refine ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21,
      m3, hop, by rfl, rfl, ?_, ?_, ?_, ?_, ?_⟩
    · have hm3x2 : getReg m3.regs x2 = getReg m2.regs x0 - getReg m2.regs x1 := by
        simpa [m3] using getReg_setReg_same m2.regs x2 _ (by decide)
      rw [hm3x2, hx0', hx1']
    · simp [m3, getReg_setReg_ne _ x2 x19 _ (by decide), hr19]
    · simp [m3, getReg_setReg_ne _ x2 x20 _ (by decide), hr20]
    · simp [m3, getReg_setReg_ne _ x2 x21 _ (by decide), hr21]
    · have hflag : m3.flags = subNZCV a b := by simp [m3, hx0', hx1']
      rw [hflag]
      simp [evalCond, signedSubOverflow]


theorem stepBytes_udf_word (m : Machine) : stepBytes (wordBytes udf) m = none := by
  simpa [stepWord] using stepWord_udf m

theorem lower_div_u64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest)
    (haddr : m.pc + 64 < 18446744073709551616) :
    (b.toNat = 0 ∧
      execSeq [loadSlot x0 (stack.length - 2), loadSlot x1 (stack.length - 1),
        wordBytes (subsRegX xzr x1 xzr), wordBytes (bCondRel .ne 4),
        wordBytes udf, wordBytes (udivX x2 x0 x1),
        storeSlot (stack.length - 2) x2] m = none) ∨
    (b.toNat ≠ 0 ∧
      ∃ m', execSeq [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
          wordBytes (bCondRel .ne 4), wordBytes (udivX x2 x0 x1),
          storeSlot (stack.length - 2) x2] m = some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .div .u64)).length)
          sp m' (.u64 (BitVec.ofNat 64 (a.toNat / b.toNat)) :: rest)
          locals globals) := by
  have hlen : (lowerInstr 0 stack.length (.binary .div .u64)).length = 28 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  obtain ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21, hfl, hsy⟩ :=
    exec_load_two hframe hstackEq
  have hx0' : getReg m2.regs x0 = a := hx0
  have hx1' : getReg m2.regs x1 = b := hx1
  let m3 : Machine := { m2 with
    flags := subNZCV b 0#64, pc := m2.pc + 4 }
  have hsubs : stepBytes (wordBytes (subsRegX xzr x1 xzr)) m2 = some m3 := by
    have h := stepWord_subsReg xzr x1 xzr m2
    rw [hx1', getReg_xzr, setReg_xzr] at h
    simpa [stepWord, m3] using h
  have hload3 : execSeq [loadSlot x0 (stack.length - 2),
      loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr)] m =
      some m3 := by
    have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1)]) (bs := wordBytes (subsRegX xzr x1 xzr))
      (m := m) (m' := m2) (m'' := m3) hload hsubs
    simpa using h
  have hz3 : m3.flags.z = (b.toNat == 0) := by
    simp [m3, subNZCV]
  have hstepJ : stepBytes (wordBytes (bCondRel .ne 4)) m3 =
      some { m3 with
        pc := if evalCond .ne m3.flags then
          branchTarget m3.pc 19 ((bCondRel .ne 4 / 32) % 524288)
        else m3.pc + 4 } := by
    have h := stepWord_bCond .ne 4 m3
    simpa [stepWord] using h
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 < 4096 := by omega
  have hm3pc : m3.pc = m.pc + 12 := by simp [m3, hpc2]
  by_cases hb : b.toNat = 0
  · left
    refine ⟨hb, ?_⟩
    have hcondF : evalCond .ne m3.flags = false := by
      have hz : m3.flags.z = true := hz3.trans (by simp [hb])
      unfold evalCond
      rw [hz]; rfl
    let m4 : Machine := { m3 with pc := m3.pc + 4 }
    have hj4 : stepBytes (wordBytes (bCondRel .ne 4)) m3 = some m4 := by
      simpa [m4, hcondF] using hstepJ
    have hprefix : execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
        wordBytes (bCondRel .ne 4)] m = some m4 := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr)])
        (bs := wordBytes (bCondRel .ne 4)) (m := m) (m' := m3) (m'' := m4)
        hload3 hj4
      simpa using h
    have hudf : stepBytes (wordBytes udf) m4 = none := stepBytes_udf_word m4
    have hpreNone : execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
        wordBytes (bCondRel .ne 4), wordBytes udf] m = none := by
      have h := execSeq_snoc_none (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
          wordBytes (bCondRel .ne 4)]) (bs := wordBytes udf)
        (m := m) (m' := m4) hprefix hudf
      simpa using h
    have hfull := execSeq_append_none (xs := [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
        wordBytes (bCondRel .ne 4), wordBytes udf])
      (ys := [wordBytes (udivX x2 x0 x1), storeSlot (stack.length - 2) x2])
      (m := m) hpreNone
    simpa using hfull
  · right
    refine ⟨hb, ?_⟩
    have hcondT : evalCond .ne m3.flags = true := by
      have hz : m3.flags.z = false := hz3.trans (by simp [hb])
      unfold evalCond
      rw [hz]; rfl
    have htarget : branchTarget m3.pc 19 ((bCondRel .ne 4 / 32) % 524288) =
        m3.pc + 8 := branchTarget_bCond4 .ne m3.pc (by omega)
    let mj : Machine := { m3 with pc := m3.pc + 8 }
    have hj : stepBytes (wordBytes (bCondRel .ne 4)) m3 = some mj := by
      simpa [mj, hcondT, htarget] using hstepJ
    have hprefix : execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
        wordBytes (bCondRel .ne 4)] m = some mj := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr)])
        (bs := wordBytes (bCondRel .ne 4)) (m := m) (m' := m3) (m'' := mj)
        hload3 hj
      simpa using h
    have hx0j : getReg mj.regs x0 = a := by simpa [mj, m3] using hx0'
    have hx1j : getReg mj.regs x1 = b := by simpa [mj, m3] using hx1'
    have hr19j : getReg mj.regs x19 = arenaRegBits := by simpa [mj, m3] using hr19
    have hr20j : getReg mj.regs x20 = globalRegBits := by simpa [mj, m3] using hr20
    have hr21j : getReg mj.regs x21 = slotRegBits := by simpa [mj, m3] using hr21
    let m4 : Machine := { mj with
      regs := setReg mj.regs x2
        (BitVec.ofNat 64 ((getReg mj.regs x0).toNat / (getReg mj.regs x1).toNat)),
      pc := mj.pc + 4 }
    have hudiv : stepBytes (wordBytes (udivX x2 x0 x1)) mj = some m4 := by
      have h := stepWord_udiv x2 x0 x1 mj
      simpa [stepWord, m4] using h
    have hpre4 : execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
        wordBytes (bCondRel .ne 4), wordBytes (udivX x2 x0 x1)] m = some m4 := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
          wordBytes (bCondRel .ne 4)]) (bs := wordBytes (udivX x2 x0 x1))
        (m := m) (m' := mj) (m'' := m4) hprefix hudiv
      simpa using h
    have hr21_4 : getReg m4.regs x21 = slotRegBits := by
      simp [m4, getReg_setReg_ne _ x2 x21 _ (by decide), hr21j]
    have hstore := step_storeSlot (stack.length - 2) x2 m4 hr21_4 hd
    let m5 : Machine := { m4 with
      mem := write64 m4.mem (slotAddr (stack.length - 2)) (getReg m4.regs x2),
      pc := m4.pc + 4 }
    have hstore' : stepBytes (storeSlot (stack.length - 2) x2) m4 = some m5 := by
      simpa [storeSlot, m5] using hstore
    have hexec : execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
        wordBytes (bCondRel .ne 4), wordBytes (udivX x2 x0 x1),
        storeSlot (stack.length - 2) x2] m = some m5 := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
          wordBytes (bCondRel .ne 4), wordBytes (udivX x2 x0 x1)])
        (bs := storeSlot (stack.length - 2) x2) (m := m) (m' := m4) (m'' := m5)
        hpre4 hstore'
      simpa using h
    have hx2 : getReg m4.regs x2 = BitVec.ofNat 64 (a.toNat / b.toNat) := by
      have hm4x2 : getReg m4.regs x2 =
          BitVec.ofNat 64 ((getReg mj.regs x0).toNat / (getReg mj.regs x1).toNat) := by
        simpa [m4] using getReg_setReg_same mj.regs x2 _ (by decide)
      rw [hm4x2, hx0j, hx1j]
    have hmem5 : m5.mem = write64 m.mem
        (slotAddr ((.u64 b :: .u64 a :: rest).length - 2))
        (valBits (.u64 (BitVec.ofNat 64 (a.toNat / b.toNat)))) := by
      have hlenEq : (.u64 b :: .u64 a :: rest).length = stack.length := by rw [hstackEq]
      rw [hlenEq]
      have hx2v : getReg m4.regs x2 =
          valBits (.u64 (BitVec.ofNat 64 (a.toNat / b.toNat))) := hx2
      simp [m5, m4, mj, m3, hmem2, hx2v]
    have hr19_5 : getReg m5.regs x19 = arenaRegBits := by
      simp [m5, m4, getReg_setReg_ne _ x2 x19 _ (by decide), hr19j]
    have hr20_5 : getReg m5.regs x20 = globalRegBits := by
      simp [m5, m4, getReg_setReg_ne _ x2 x20 _ (by decide), hr20j]
    have hr21_5 : getReg m5.regs x21 = slotRegBits := by
      simp [m5, m4, getReg_setReg_ne _ x2 x21 _ (by decide), hr21j]
    have hpc5 : m5.pc = codeBase + (codeOff + 28) := by
      have hpc0 := frame_hpc hframe
      have hpcj : mj.pc = m.pc + 20 := by
        show m3.pc + 8 = m.pc + 20
        rw [hm3pc]
      have hpc4 : m4.pc = m.pc + 24 := by
        show mj.pc + 4 = m.pc + 24
        rw [hpcj]
      show m4.pc + 4 = codeBase + (codeOff + 28)
      rw [hpc4, hpc0]; omega
    refine ⟨m5, hexec, ?_⟩
    rw [hlen]
    exact frame_binary_finish (P := P) (codeBase := codeBase)
      (codeOff := codeOff) (newOff := codeOff + 28)
      (m0 := m) (m2 := m5) (b := .u64 b) (a := .u64 a)
      (res := .u64 (BitVec.ofNat 64 (a.toNat / b.toNat))) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem5 hr19_5 hr20_5 hr21_5 hpc5


theorem subNZCV_z_iff (a b : U64) : ((subNZCV a b).z = true) ↔ a = b := by
  unfold subNZCV
  simp only [beq_iff_eq]
  constructor
  · intro h
    apply BitVec.eq_of_toNat_eq
    have hsub := BitVec.toNat_sub a b
    rw [hsub] at h
    have ha := a.isLt
    have hb := b.isLt
    have h2 : 2 ^ 64 = 18446744073709551616 := by decide
    rw [h2] at h
    omega
  · intro h; subst h; simp

theorem evalCond_eq_subNZCV (a b : U64) :
    evalCond .eq (subNZCV a b) = decide (a = b) := by
  unfold evalCond
  by_cases he : a = b
  · have hd : decide (a = b) = true := by simp [he]
    have hz : (subNZCV a b).z = true := (subNZCV_z_iff a b).mpr he
    rw [hz, hd]
  · have hd : decide (a = b) = false := by simp [he]
    have hz : (subNZCV a b).z = false := by
      cases hh : (subNZCV a b).z
      · rfl
      · exact False.elim (he ((subNZCV_z_iff a b).mp hh))
    rw [hz, hd]

theorem msub_mod_u64 (a b : U64) (hb : b.toNat ≠ 0) :
    a - (BitVec.ofNat 64 (a.toNat / b.toNat)) * b =
      BitVec.ofNat 64 (a.toNat % b.toNat) := by
  apply BitVec.eq_of_toNat_eq
  have ha := a.isLt
  have hb' := b.isLt
  have h2 : 2 ^ 64 = 18446744073709551616 := by decide
  have hdiv : (a.toNat / b.toNat) * b.toNat + a.toNat % b.toNat = a.toNat := by
    rw [Nat.mul_comm]
    exact Nat.div_add_mod a.toNat b.toNat
  have hq_le : a.toNat / b.toNat ≤ a.toNat := Nat.div_le_self _ _
  have hq_lt : a.toNat / b.toNat < 18446744073709551616 := by omega
  have hqmod : (a.toNat / b.toNat) % 18446744073709551616 = a.toNat / b.toNat :=
    Nat.mod_eq_of_lt hq_lt
  have hprod_mod : ((a.toNat / b.toNat) * b.toNat) % 18446744073709551616 =
      (a.toNat / b.toNat) * b.toNat := Nat.mod_eq_of_lt (by omega)
  have hprod_toNat : ((BitVec.ofNat 64 (a.toNat / b.toNat)) * b).toNat =
      (a.toNat / b.toNat) * b.toNat := by
    rw [BitVec.toNat_mul, BitVec.toNat_ofNat, h2, hqmod, hprod_mod]
  have hlhs : (a - (BitVec.ofNat 64 (a.toNat / b.toNat)) * b).toNat =
      (18446744073709551616 - (a.toNat / b.toNat) * b.toNat + a.toNat) %
        18446744073709551616 := by
    rw [BitVec.toNat_sub, hprod_toNat, h2]
  have hsum : 18446744073709551616 - (a.toNat / b.toNat) * b.toNat + a.toNat =
      18446744073709551616 + a.toNat % b.toNat := by omega
  have hrhs : (BitVec.ofNat 64 (a.toNat % b.toNat)).toNat = a.toNat % b.toNat := by
    rw [BitVec.toNat_ofNat, h2]
    exact Nat.mod_eq_of_lt (by have := Nat.mod_lt a.toNat (Nat.pos_of_ne_zero hb); omega)
  rw [hlhs, hsum, hrhs]
  have hmod : (18446744073709551616 + a.toNat % b.toNat) % 18446744073709551616 =
      a.toNat % b.toNat := by
    have := Nat.mod_lt a.toNat (Nat.pos_of_ne_zero hb)
    omega
  exact hmod

theorem lower_mod_u64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest)
    (haddr : m.pc + 64 < 18446744073709551616) :
    (b.toNat = 0 ∧
      execSeq [loadSlot x0 (stack.length - 2), loadSlot x1 (stack.length - 1),
        wordBytes (subsRegX xzr x1 xzr), wordBytes (bCondRel .ne 4),
        wordBytes udf, wordBytes (udivX x2 x0 x1), wordBytes (msubX x2 x2 x1 x0),
        storeSlot (stack.length - 2) x2] m = none) ∨
    (b.toNat ≠ 0 ∧
      ∃ m', execSeq [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
          wordBytes (bCondRel .ne 4), wordBytes (udivX x2 x0 x1),
          wordBytes (msubX x2 x2 x1 x0),
          storeSlot (stack.length - 2) x2] m = some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .mod .u64)).length)
          sp m' (.u64 (BitVec.ofNat 64 (a.toNat % b.toNat)) :: rest)
          locals globals) := by
  have hlen : (lowerInstr 0 stack.length (.binary .mod .u64)).length = 32 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  obtain ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21, hfl, hsy⟩ :=
    exec_load_two hframe hstackEq
  have hx0' : getReg m2.regs x0 = a := hx0
  have hx1' : getReg m2.regs x1 = b := hx1
  let m3 : Machine := { m2 with
    flags := subNZCV b 0#64, pc := m2.pc + 4 }
  have hsubs : stepBytes (wordBytes (subsRegX xzr x1 xzr)) m2 = some m3 := by
    have h := stepWord_subsReg xzr x1 xzr m2
    rw [hx1', getReg_xzr, setReg_xzr] at h
    simpa [stepWord, m3] using h
  have hload3 : execSeq [loadSlot x0 (stack.length - 2),
      loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr)] m =
      some m3 := by
    have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1)]) (bs := wordBytes (subsRegX xzr x1 xzr))
      (m := m) (m' := m2) (m'' := m3) hload hsubs
    simpa using h
  have hz3 : m3.flags.z = (b.toNat == 0) := by
    simp [m3, subNZCV]
  have hstepJ : stepBytes (wordBytes (bCondRel .ne 4)) m3 =
      some { m3 with
        pc := if evalCond .ne m3.flags then
          branchTarget m3.pc 19 ((bCondRel .ne 4 / 32) % 524288)
        else m3.pc + 4 } := by
    have h := stepWord_bCond .ne 4 m3
    simpa [stepWord] using h
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 < 4096 := by omega
  have hm3pc : m3.pc = m.pc + 12 := by simp [m3, hpc2]
  by_cases hb : b.toNat = 0
  · left
    refine ⟨hb, ?_⟩
    have hcondF : evalCond .ne m3.flags = false := by
      have hz : m3.flags.z = true := hz3.trans (by simp [hb])
      unfold evalCond
      rw [hz]; rfl
    let m4 : Machine := { m3 with pc := m3.pc + 4 }
    have hj4 : stepBytes (wordBytes (bCondRel .ne 4)) m3 = some m4 := by
      simpa [m4, hcondF] using hstepJ
    have hprefix : execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
        wordBytes (bCondRel .ne 4)] m = some m4 := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr)])
        (bs := wordBytes (bCondRel .ne 4)) (m := m) (m' := m3) (m'' := m4)
        hload3 hj4
      simpa using h
    have hudf : stepBytes (wordBytes udf) m4 = none := stepBytes_udf_word m4
    have hpreNone : execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
        wordBytes (bCondRel .ne 4), wordBytes udf] m = none := by
      have h := execSeq_snoc_none (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
          wordBytes (bCondRel .ne 4)]) (bs := wordBytes udf)
        (m := m) (m' := m4) hprefix hudf
      simpa using h
    have hfull := execSeq_append_none (xs := [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
        wordBytes (bCondRel .ne 4), wordBytes udf])
      (ys := [wordBytes (udivX x2 x0 x1), wordBytes (msubX x2 x2 x1 x0),
        storeSlot (stack.length - 2) x2])
      (m := m) hpreNone
    simpa using hfull
  · right
    refine ⟨hb, ?_⟩
    have hcondT : evalCond .ne m3.flags = true := by
      have hz : m3.flags.z = false := hz3.trans (by simp [hb])
      unfold evalCond
      rw [hz]; rfl
    have htarget : branchTarget m3.pc 19 ((bCondRel .ne 4 / 32) % 524288) =
        m3.pc + 8 := branchTarget_bCond4 .ne m3.pc (by omega)
    let mj : Machine := { m3 with pc := m3.pc + 8 }
    have hj : stepBytes (wordBytes (bCondRel .ne 4)) m3 = some mj := by
      simpa [mj, hcondT, htarget] using hstepJ
    have hprefix : execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
        wordBytes (bCondRel .ne 4)] m = some mj := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr)])
        (bs := wordBytes (bCondRel .ne 4)) (m := m) (m' := m3) (m'' := mj)
        hload3 hj
      simpa using h
    have hx0j : getReg mj.regs x0 = a := by simpa [mj, m3] using hx0'
    have hx1j : getReg mj.regs x1 = b := by simpa [mj, m3] using hx1'
    have hr19j : getReg mj.regs x19 = arenaRegBits := by simpa [mj, m3] using hr19
    have hr20j : getReg mj.regs x20 = globalRegBits := by simpa [mj, m3] using hr20
    have hr21j : getReg mj.regs x21 = slotRegBits := by simpa [mj, m3] using hr21
    let m4 : Machine := { mj with
      regs := setReg mj.regs x2
        (BitVec.ofNat 64 ((getReg mj.regs x0).toNat / (getReg mj.regs x1).toNat)),
      pc := mj.pc + 4 }
    have hudiv : stepBytes (wordBytes (udivX x2 x0 x1)) mj = some m4 := by
      have h := stepWord_udiv x2 x0 x1 mj
      simpa [stepWord, m4] using h
    have hpre4 : execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
        wordBytes (bCondRel .ne 4), wordBytes (udivX x2 x0 x1)] m = some m4 := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
          wordBytes (bCondRel .ne 4)]) (bs := wordBytes (udivX x2 x0 x1))
        (m := m) (m' := mj) (m'' := m4) hprefix hudiv
      simpa using h
    have hx2_4 : getReg m4.regs x2 =
        BitVec.ofNat 64 ((getReg mj.regs x0).toNat / (getReg mj.regs x1).toNat) := by
      simpa [m4] using getReg_setReg_same mj.regs x2 _ (by decide)
    have hx2_4' : getReg m4.regs x2 = BitVec.ofNat 64 (a.toNat / b.toNat) := by
      rw [hx2_4, hx0j, hx1j]
    let m5 : Machine := { m4 with
      regs := setReg m4.regs x2
        (getReg m4.regs x0 - getReg m4.regs x2 * getReg m4.regs x1),
      pc := m4.pc + 4 }
    have hmsub : stepBytes (wordBytes (msubX x2 x2 x1 x0)) m4 = some m5 := by
      have h := stepWord_msub x2 x2 x1 x0 m4
      simpa [stepWord, m5] using h
    have hpre5 : execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
        wordBytes (bCondRel .ne 4), wordBytes (udivX x2 x0 x1),
        wordBytes (msubX x2 x2 x1 x0)] m = some m5 := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
          wordBytes (bCondRel .ne 4), wordBytes (udivX x2 x0 x1)])
        (bs := wordBytes (msubX x2 x2 x1 x0)) (m := m) (m' := m4) (m'' := m5)
        hpre4 hmsub
      simpa using h
    have hx0_4 : getReg m4.regs x0 = a := by
      rw [show getReg m4.regs x0 = getReg mj.regs x0 from by
        simpa [m4] using getReg_setReg_ne mj.regs x2 x0 _ (by decide)]
      exact hx0j
    have hx1_4 : getReg m4.regs x1 = b := by
      rw [show getReg m4.regs x1 = getReg mj.regs x1 from by
        simpa [m4] using getReg_setReg_ne mj.regs x2 x1 _ (by decide)]
      exact hx1j
    have hx2_5 : getReg m5.regs x2 = BitVec.ofNat 64 (a.toNat % b.toNat) := by
      have h5 : getReg m5.regs x2 =
          getReg m4.regs x0 - getReg m4.regs x2 * getReg m4.regs x1 := by
        simpa [m5] using getReg_setReg_same m4.regs x2 _ (by decide)
      rw [h5, hx0_4, hx2_4', hx1_4]
      exact msub_mod_u64 a b hb
    have hpc_4 : m4.pc = m.pc + 24 := by
      have hpcj : mj.pc = m.pc + 20 := by
        show m3.pc + 8 = m.pc + 20
        rw [hm3pc]
      show mj.pc + 4 = m.pc + 24
      rw [hpcj]
    have hpc_5 : m5.pc = m.pc + 28 := by
      show m4.pc + 4 = m.pc + 28
      rw [hpc_4]
    have hr21_5 : getReg m5.regs x21 = slotRegBits := by
      rw [show getReg m5.regs x21 = getReg m4.regs x21 from by
        simpa [m5] using getReg_setReg_ne m4.regs x2 x21 _ (by decide)]
      rw [show getReg m4.regs x21 = getReg mj.regs x21 from by
        simpa [m4] using getReg_setReg_ne mj.regs x2 x21 _ (by decide)]
      exact hr21j
    have hstore := step_storeSlot (stack.length - 2) x2 m5 hr21_5 hd
    let m6 : Machine := { m5 with
      mem := write64 m5.mem (slotAddr (stack.length - 2)) (getReg m5.regs x2),
      pc := m5.pc + 4 }
    have hstore' : stepBytes (storeSlot (stack.length - 2) x2) m5 = some m6 := by
      simpa [storeSlot, m6] using hstore
    have hexec : execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
        wordBytes (bCondRel .ne 4), wordBytes (udivX x2 x0 x1),
        wordBytes (msubX x2 x2 x1 x0),
        storeSlot (stack.length - 2) x2] m = some m6 := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x1 xzr),
          wordBytes (bCondRel .ne 4), wordBytes (udivX x2 x0 x1),
          wordBytes (msubX x2 x2 x1 x0)])
        (bs := storeSlot (stack.length - 2) x2) (m := m) (m' := m5) (m'' := m6)
        hpre5 hstore'
      simpa using h
    have hmem6 : m6.mem = write64 m.mem
        (slotAddr ((.u64 b :: .u64 a :: rest).length - 2))
        (valBits (.u64 (BitVec.ofNat 64 (a.toNat % b.toNat)))) := by
      have hlenEq : (.u64 b :: .u64 a :: rest).length = stack.length := by rw [hstackEq]
      rw [hlenEq]
      have hmem5 : m5.mem = m.mem := by
        simp [m5, m4, mj, m3, hmem2]
      have hx2v : getReg m5.regs x2 =
          valBits (.u64 (BitVec.ofNat 64 (a.toNat % b.toNat))) := hx2_5
      change write64 m5.mem (slotAddr (stack.length - 2)) (getReg m5.regs x2) =
        write64 m.mem (slotAddr (stack.length - 2))
          (valBits (.u64 (BitVec.ofNat 64 (a.toNat % b.toNat))))
      rw [hmem5, hx2v]
    have hr19_6 : getReg m6.regs x19 = arenaRegBits := by
      rw [show getReg m6.regs x19 = getReg m5.regs x19 from by rfl]
      rw [show getReg m5.regs x19 = getReg m4.regs x19 from by
        simpa [m5] using getReg_setReg_ne m4.regs x2 x19 _ (by decide)]
      rw [show getReg m4.regs x19 = getReg mj.regs x19 from by
        simpa [m4] using getReg_setReg_ne mj.regs x2 x19 _ (by decide)]
      exact hr19j
    have hr20_6 : getReg m6.regs x20 = globalRegBits := by
      rw [show getReg m6.regs x20 = getReg m5.regs x20 from by rfl]
      rw [show getReg m5.regs x20 = getReg m4.regs x20 from by
        simpa [m5] using getReg_setReg_ne m4.regs x2 x20 _ (by decide)]
      rw [show getReg m4.regs x20 = getReg mj.regs x20 from by
        simpa [m4] using getReg_setReg_ne mj.regs x2 x20 _ (by decide)]
      exact hr20j
    have hr21_6 : getReg m6.regs x21 = slotRegBits := by
      rw [show getReg m6.regs x21 = getReg m5.regs x21 from by rfl]
      exact hr21_5
    have hpc6 : m6.pc = codeBase + (codeOff + 32) := by
      have hpc0 := frame_hpc hframe
      have hpc1 : m6.pc = m.pc + 32 := by
        show m5.pc + 4 = m.pc + 32
        rw [hpc_5]
      rw [hpc1, hpc0]; omega
    refine ⟨m6, hexec, ?_⟩
    rw [hlen]
    exact frame_binary_finish (P := P) (codeBase := codeBase)
      (codeOff := codeOff) (newOff := codeOff + 32)
      (m0 := m) (m2 := m6) (b := .u64 b) (a := .u64 a)
      (res := .u64 (BitVec.ofNat 64 (a.toNat % b.toNat))) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem6 hr19_6 hr20_6 hr21_6 hpc6


theorem lower_mul_i64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (haddr : m.pc + 64 < 18446744073709551616) :
    (signedMulOverflow a b = true ∧
      execSeq [loadSlot x0 (stack.length - 2), loadSlot x1 (stack.length - 1),
        wordBytes (mulX x2 x0 x1), wordBytes (smulhX x3 x0 x1),
        wordBytes (asr63X x4 x2), wordBytes (subsRegX xzr x3 x4),
        wordBytes (bCondRel .eq 4), wordBytes udf] m = none) ∨
    (signedMulOverflow a b = false ∧
      ∃ m_j, execSeq [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (mulX x2 x0 x1),
          wordBytes (smulhX x3 x0 x1), wordBytes (asr63X x4 x2),
          wordBytes (subsRegX xzr x3 x4), wordBytes (bCondRel .eq 4)] m =
            some m_j ∧
        m_j.pc = m.pc + 32 ∧
        ∃ m', stepBytes (storeSlot (stack.length - 2) x2) m_j = some m' ∧
          FrameRelated P codeBase
            (codeOff + (lowerInstr 0 stack.length (.binary .mul .i64)).length)
            sp m' (.i64 (a * b) :: rest) locals globals) := by
  have hlen : (lowerInstr 0 stack.length (.binary .mul .i64)).length = 36 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  obtain ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21, hfl, hsy⟩ :=
    exec_load_two hframe hstackEq
  have hx0' : getReg m2.regs x0 = a := hx0
  have hx1' : getReg m2.regs x1 = b := hx1
  let m3 : Machine := { m2 with
    regs := setReg m2.regs x2 (getReg m2.regs x0 * getReg m2.regs x1),
    pc := m2.pc + 4 }
  have hop1 : stepBytes (wordBytes (mulX x2 x0 x1)) m2 = some m3 := by
    have h := stepWord_mul x2 x0 x1 m2
    simpa [stepWord, m3] using h
  have hx0_3 : getReg m3.regs x0 = a := by
    rw [show getReg m3.regs x0 = getReg m2.regs x0 from by
      simpa [m3] using getReg_setReg_ne m2.regs x2 x0 _ (by decide)]
    exact hx0'
  have hx1_3 : getReg m3.regs x1 = b := by
    rw [show getReg m3.regs x1 = getReg m2.regs x1 from by
      simpa [m3] using getReg_setReg_ne m2.regs x2 x1 _ (by decide)]
    exact hx1'
  let m4 : Machine := { m3 with
    regs := setReg m3.regs x3
      (smulhVal (getReg m3.regs x0) (getReg m3.regs x1)),
    pc := m3.pc + 4 }
  have hop2 : stepBytes (wordBytes (smulhX x3 x0 x1)) m3 = some m4 := by
    have h := stepWord_smulh x3 x0 x1 m3
    simpa [stepWord, m4] using h
  have hx0_4 : getReg m4.regs x0 = a := by
    rw [show getReg m4.regs x0 = getReg m3.regs x0 from by
      simpa [m4] using getReg_setReg_ne m3.regs x3 x0 _ (by decide)]
    exact hx0_3
  have hx1_4 : getReg m4.regs x1 = b := by
    rw [show getReg m4.regs x1 = getReg m3.regs x1 from by
      simpa [m4] using getReg_setReg_ne m3.regs x3 x1 _ (by decide)]
    exact hx1_3
  have hx2_4 : getReg m4.regs x2 = a * b := by
    rw [show getReg m4.regs x2 = getReg m3.regs x2 from by
      simpa [m4] using getReg_setReg_ne m3.regs x3 x2 _ (by decide)]
    rw [show getReg m3.regs x2 = a * b from by
      simpa [m3, hx0', hx1'] using getReg_setReg_same m2.regs x2 _ (by decide)]
  have hx3_4 : getReg m4.regs x3 = smulhVal a b := by
    rw [show getReg m4.regs x3 =
        smulhVal (getReg m3.regs x0) (getReg m3.regs x1) from by
      simpa [m4] using getReg_setReg_same m3.regs x3 _ (by decide)]
    rw [hx0_3, hx1_3]
  let m5 : Machine := { m4 with
    regs := setReg m4.regs x4 (signExtend63 (getReg m4.regs x2)),
    pc := m4.pc + 4 }
  have hop3 : stepBytes (wordBytes (asr63X x4 x2)) m4 = some m5 := by
    have h := stepWord_asr63 x4 x2 m4
    simpa [stepWord, m5] using h
  have hx2_5 : getReg m5.regs x2 = a * b := by
    rw [show getReg m5.regs x2 = getReg m4.regs x2 from by
      simpa [m5] using getReg_setReg_ne m4.regs x4 x2 _ (by decide)]
    exact hx2_4
  have hx3_5 : getReg m5.regs x3 = smulhVal a b := by
    rw [show getReg m5.regs x3 = getReg m4.regs x3 from by
      simpa [m5] using getReg_setReg_ne m4.regs x4 x3 _ (by decide)]
    exact hx3_4
  have hx4_5 : getReg m5.regs x4 = signExtend63 (a * b) := by
    rw [show getReg m5.regs x4 = signExtend63 (getReg m4.regs x2) from by
      simpa [m5] using getReg_setReg_same m4.regs x4 _ (by decide)]
    rw [hx2_4]
  let m6 : Machine := { m5 with
    flags := subNZCV (getReg m5.regs x3) (getReg m5.regs x4),
    regs := setReg m5.regs xzr (getReg m5.regs x3 - getReg m5.regs x4),
    pc := m5.pc + 4 }
  have hop4 : stepBytes (wordBytes (subsRegX xzr x3 x4)) m5 = some m6 := by
    have h := stepWord_subsReg xzr x3 x4 m5
    simp only [getReg_xzr, setReg_xzr] at h
    simpa [stepWord, m6] using h
  have hflags6 : m6.flags = subNZCV (smulhVal a b) (signExtend63 (a * b)) := by
    simp [m6, hx3_5, hx4_5]
  have hcond6 : evalCond .eq m6.flags = !signedMulOverflow a b := by
    rw [hflags6, evalCond_eq_subNZCV]
    unfold signedMulOverflow
    by_cases heq : smulhVal a b = signExtend63 (a * b)
    · simp [heq]
    · simp [heq]
  have hbase6 : getReg m6.regs x19 = arenaRegBits ∧
      getReg m6.regs x20 = globalRegBits ∧ getReg m6.regs x21 = slotRegBits := by
    refine ⟨?_, ?_, ?_⟩
    · rw [show getReg m6.regs x19 = getReg m5.regs x19 from by
        simpa [m6] using getReg_setReg_ne m5.regs xzr x19 _ (by decide)]
      rw [show getReg m5.regs x19 = getReg m4.regs x19 from by
        simpa [m5] using getReg_setReg_ne m4.regs x4 x19 _ (by decide)]
      rw [show getReg m4.regs x19 = getReg m3.regs x19 from by
        simpa [m4] using getReg_setReg_ne m3.regs x3 x19 _ (by decide)]
      rw [show getReg m3.regs x19 = getReg m2.regs x19 from by
        simpa [m3] using getReg_setReg_ne m2.regs x2 x19 _ (by decide)]
      exact hr19
    · rw [show getReg m6.regs x20 = getReg m5.regs x20 from by
        simpa [m6] using getReg_setReg_ne m5.regs xzr x20 _ (by decide)]
      rw [show getReg m5.regs x20 = getReg m4.regs x20 from by
        simpa [m5] using getReg_setReg_ne m4.regs x4 x20 _ (by decide)]
      rw [show getReg m4.regs x20 = getReg m3.regs x20 from by
        simpa [m4] using getReg_setReg_ne m3.regs x3 x20 _ (by decide)]
      rw [show getReg m3.regs x20 = getReg m2.regs x20 from by
        simpa [m3] using getReg_setReg_ne m2.regs x2 x20 _ (by decide)]
      exact hr20
    · rw [show getReg m6.regs x21 = getReg m5.regs x21 from by
        simpa [m6] using getReg_setReg_ne m5.regs xzr x21 _ (by decide)]
      rw [show getReg m5.regs x21 = getReg m4.regs x21 from by
        simpa [m5] using getReg_setReg_ne m4.regs x4 x21 _ (by decide)]
      rw [show getReg m4.regs x21 = getReg m3.regs x21 from by
        simpa [m4] using getReg_setReg_ne m3.regs x3 x21 _ (by decide)]
      rw [show getReg m3.regs x21 = getReg m2.regs x21 from by
        simpa [m3] using getReg_setReg_ne m2.regs x2 x21 _ (by decide)]
      exact hr21
  have hpc6 : m6.pc = m.pc + 24 := by
    have h3 : m3.pc = m.pc + 12 := by
      show m2.pc + 4 = m.pc + 12
      rw [hpc2]
    have h4 : m4.pc = m.pc + 16 := by
      show m3.pc + 4 = m.pc + 16
      rw [h3]
    have h5 : m5.pc = m.pc + 20 := by
      show m4.pc + 4 = m.pc + 20
      rw [h4]
    show m5.pc + 4 = m.pc + 24
    rw [h5]
  have hpre : execSeq [loadSlot x0 (stack.length - 2),
      loadSlot x1 (stack.length - 1), wordBytes (mulX x2 x0 x1),
      wordBytes (smulhX x3 x0 x1), wordBytes (asr63X x4 x2),
      wordBytes (subsRegX xzr x3 x4)] m = some m6 := by
    have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (mulX x2 x0 x1),
        wordBytes (smulhX x3 x0 x1), wordBytes (asr63X x4 x2)])
      (bs := wordBytes (subsRegX xzr x3 x4)) (m := m) (m' := m5) (m'' := m6)
      (by
        have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
            loadSlot x1 (stack.length - 1), wordBytes (mulX x2 x0 x1),
            wordBytes (smulhX x3 x0 x1)])
          (bs := wordBytes (asr63X x4 x2)) (m := m) (m' := m4) (m'' := m5)
          (by
            have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
                loadSlot x1 (stack.length - 1), wordBytes (mulX x2 x0 x1)])
              (bs := wordBytes (smulhX x3 x0 x1)) (m := m) (m' := m3) (m'' := m4)
              (by
                have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
                    loadSlot x1 (stack.length - 1)])
                  (bs := wordBytes (mulX x2 x0 x1)) (m := m) (m' := m2) (m'' := m3)
                  hload hop1
                simpa using h)
              hop2
            simpa using h)
          hop3
        simpa using h)
      hop4
    simpa using h
  have hstepJ : stepBytes (wordBytes (bCondRel .eq 4)) m6 =
      some { m6 with
        pc := if evalCond .eq m6.flags then
          branchTarget m6.pc 19 ((bCondRel .eq 4 / 32) % 524288)
        else m6.pc + 4 } := by
    have h := stepWord_bCond .eq 4 m6
    simpa [stepWord] using h
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 < 4096 := by omega
  by_cases hovf : signedMulOverflow a b = true
  · left
    refine ⟨hovf, ?_⟩
    have hc : evalCond .eq m6.flags = false := by rw [hcond6, hovf]; rfl
    let m7 : Machine := { m6 with pc := m6.pc + 4 }
    have hj7 : stepBytes (wordBytes (bCondRel .eq 4)) m6 = some m7 := by
      simpa [m7, hc] using hstepJ
    have hprefix : execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (mulX x2 x0 x1),
        wordBytes (smulhX x3 x0 x1), wordBytes (asr63X x4 x2),
        wordBytes (subsRegX xzr x3 x4), wordBytes (bCondRel .eq 4)] m = some m7 := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (mulX x2 x0 x1),
          wordBytes (smulhX x3 x0 x1), wordBytes (asr63X x4 x2),
          wordBytes (subsRegX xzr x3 x4)]) (bs := wordBytes (bCondRel .eq 4))
        (m := m) (m' := m6) (m'' := m7) hpre hj7
      simpa using h
    have hudf : stepBytes (wordBytes udf) m7 = none := stepBytes_udf_word m7
    have hfull := execSeq_snoc_none (chunks := [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (mulX x2 x0 x1),
        wordBytes (smulhX x3 x0 x1), wordBytes (asr63X x4 x2),
        wordBytes (subsRegX xzr x3 x4), wordBytes (bCondRel .eq 4)])
      (bs := wordBytes udf) (m := m) (m' := m7) hprefix hudf
    simpa using hfull
  · right
    have hovfF : signedMulOverflow a b = false := by
      cases h : signedMulOverflow a b with
      | false => rfl
      | true => exact False.elim (hovf h)
    refine ⟨hovfF, ?_⟩
    have hc : evalCond .eq m6.flags = true := by rw [hcond6, hovfF]; rfl
    have htarget : branchTarget m6.pc 19 ((bCondRel .eq 4 / 32) % 524288) =
        m6.pc + 8 := branchTarget_bCond4 .eq m6.pc (by omega)
    let mj : Machine := { m6 with pc := m6.pc + 8 }
    have hj : stepBytes (wordBytes (bCondRel .eq 4)) m6 = some mj := by
      simpa [mj, hc, htarget] using hstepJ
    have hprefix : execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (mulX x2 x0 x1),
        wordBytes (smulhX x3 x0 x1), wordBytes (asr63X x4 x2),
        wordBytes (subsRegX xzr x3 x4), wordBytes (bCondRel .eq 4)] m = some mj := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1), wordBytes (mulX x2 x0 x1),
          wordBytes (smulhX x3 x0 x1), wordBytes (asr63X x4 x2),
          wordBytes (subsRegX xzr x3 x4)]) (bs := wordBytes (bCondRel .eq 4))
        (m := m) (m' := m6) (m'' := mj) hpre hj
      simpa using h
    have hpcj : mj.pc = m.pc + 32 := by
      show m6.pc + 8 = m.pc + 32
      rw [hpc6]
    have hx2j : getReg mj.regs x2 = a * b := by
      rw [show getReg mj.regs x2 = getReg m6.regs x2 from by
        simpa [mj] using getReg_setReg_ne m6.regs xzr x2 _ (by decide)]
      rw [show getReg m6.regs x2 = getReg m5.regs x2 from by
        simpa [m6] using getReg_setReg_ne m5.regs xzr x2 _ (by decide)]
      exact hx2_5
    have hr19j : getReg mj.regs x19 = arenaRegBits := hbase6.1
    have hr20j : getReg mj.regs x20 = globalRegBits := hbase6.2.1
    have hr21j : getReg mj.regs x21 = slotRegBits := hbase6.2.2
    refine ⟨mj, hprefix, hpcj, ?_⟩
    have hstore := step_storeSlot (stack.length - 2) x2 mj hr21j hd
    let m' : Machine := { mj with
      mem := write64 mj.mem (slotAddr (stack.length - 2)) (getReg mj.regs x2),
      pc := mj.pc + 4 }
    have hstore' : stepBytes (storeSlot (stack.length - 2) x2) mj = some m' := by
      simpa [storeSlot, m'] using hstore
    refine ⟨m', hstore', ?_⟩
    have hmem' : m'.mem = write64 m.mem
        (slotAddr ((.i64 b :: .i64 a :: rest).length - 2)) (valBits (.i64 (a * b))) := by
      have hlenEq : (.i64 b :: .i64 a :: rest).length = stack.length := by rw [hstackEq]
      rw [hlenEq]
      have hmem6 : m6.mem = m.mem := by
        simp only [m6, m5, m4, m3]
        exact hmem2
      have hx2v : getReg mj.regs x2 = valBits (.i64 (a * b)) := hx2j
      change write64 mj.mem (slotAddr (stack.length - 2)) (getReg mj.regs x2) =
        write64 m.mem (slotAddr (stack.length - 2)) (valBits (.i64 (a * b)))
      rw [show mj.mem = m.mem from hmem6, hx2v]
    have hr19' : getReg m'.regs x19 = arenaRegBits := hr19j
    have hr20' : getReg m'.regs x20 = globalRegBits := hr20j
    have hr21' : getReg m'.regs x21 = slotRegBits := hr21j
    have hpc' : m'.pc = codeBase + (codeOff + 36) := by
      have hpc0 := frame_hpc hframe
      have hpc1 : m'.pc = m.pc + 36 := by
        show mj.pc + 4 = m.pc + 36
        rw [hpcj]
      rw [hpc1, hpc0]; omega
    rw [hlen]
    exact frame_binary_finish (P := P) (codeBase := codeBase)
      (codeOff := codeOff) (newOff := codeOff + 36)
      (m0 := m) (m2 := m') (b := .i64 b) (a := .i64 a)
      (res := .i64 (a * b)) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem' hr19' hr20' hr21' hpc'


theorem stepWord_cset (rd : Reg) (cond : Cond) (m : Machine) :
    stepWord (csetX rd cond) m =
      some { m with
        regs := setReg m.regs rd
          (if evalCond cond m.flags then 1#64 else 0#64)
        pc := m.pc + 4 } := by
  have h := stepWord_csinc rd xzr xzr (invertCond cond) m
  have hval :
      (if evalCond (invertCond cond) m.flags then getReg m.regs xzr
       else getReg m.regs xzr + 1#64) =
      (if evalCond cond m.flags then 1#64 else 0#64) := by
    rw [evalCond_invert, getReg_xzr]
    cases evalCond cond m.flags <;> decide
  simp only [csetX]
  rw [h]
  simp [hval]

theorem bit_and_bool (p q : Bool) :
    (if p then 1#64 else 0#64) &&& (if q then 1#64 else 0#64) =
      (if p && q then 1#64 else 0#64) := by
  cases p <;> cases q <;> decide

theorem bit_or_bool (p q : Bool) :
    (if p then 1#64 else 0#64) ||| (if q then 1#64 else 0#64) =
      (if p || q then 1#64 else 0#64) := by
  cases p <;> cases q <;> decide

theorem evalCond_eq_bool_zero (b : Bool) :
    evalCond .eq (subNZCV (valBits (.bool b)) 0#64) = !b := by
  cases b <;> decide

theorem evalCond_ne_bool_zero (b : Bool) :
    evalCond .ne (subNZCV (valBits (.bool b)) 0#64) = b := by
  cases b <;> decide

theorem lower_cmp_bits
    {P codeBase codeOff sp m stack locals globals a b rest op ty cond}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = b :: a :: rest)
    (hwords : lowerWords 0 stack.length (.cmp op ty) =
      [loadSlotWord x0 (stack.length - 2), loadSlotWord x1 (stack.length - 1),
       subsRegX xzr x0 x1, csetX x2 cond, storeSlotWord (stack.length - 2) x2]) :
    ∃ m', execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x0 x1),
        wordBytes (csetX x2 cond), storeSlot (stack.length - 2) x2] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.cmp op ty)).length) sp m'
        (.bool (evalCond cond (subNZCV (valBits a) (valBits b))) :: rest)
        locals globals := by
  have hlen : (lowerInstr 0 stack.length (.cmp op ty)).length = 20 := by
    unfold lowerInstr; rw [hwords]
    simp [flatMap_wordBytes_length, wordBytes_length]
  obtain ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21, hfl, hsy⟩ :=
    exec_load_two hframe hstackEq
  let m3 : Machine := { m2 with
    flags := subNZCV (getReg m2.regs x0) (getReg m2.regs x1),
    pc := m2.pc + 4 }
  have hsubs : stepBytes (wordBytes (subsRegX xzr x0 x1)) m2 = some m3 := by
    have h := stepWord_subsReg xzr x0 x1 m2
    rw [setReg_xzr] at h
    simpa [stepWord, m3] using h
  let m4 : Machine := { m3 with
    regs := setReg m3.regs x2
      (if evalCond cond m3.flags then 1#64 else 0#64),
    pc := m3.pc + 4 }
  have hcset : stepBytes (wordBytes (csetX x2 cond)) m3 = some m4 := by
    have h := stepWord_cset x2 cond m3
    simpa [stepWord, m4] using h
  have hx2_4 : getReg m4.regs x2 =
      (if evalCond cond (subNZCV (valBits a) (valBits b)) then 1#64 else 0#64) := by
    rw [show getReg m4.regs x2 =
        (if evalCond cond m3.flags then 1#64 else 0#64) from by
      simpa [m4] using getReg_setReg_same m3.regs x2 _ (by decide)]
    have hf3 : m3.flags = subNZCV (valBits a) (valBits b) := by
      simp [m3, hx0, hx1]
    rw [hf3]
  have hr19_4 : getReg m4.regs x19 = arenaRegBits := by
    rw [show getReg m4.regs x19 = getReg m3.regs x19 from by
      simpa [m4] using getReg_setReg_ne m3.regs x2 x19 _ (by decide)]
    simpa [m3] using hr19
  have hr20_4 : getReg m4.regs x20 = globalRegBits := by
    rw [show getReg m4.regs x20 = getReg m3.regs x20 from by
      simpa [m4] using getReg_setReg_ne m3.regs x2 x20 _ (by decide)]
    simpa [m3] using hr20
  have hr21_4 : getReg m4.regs x21 = slotRegBits := by
    rw [show getReg m4.regs x21 = getReg m3.regs x21 from by
      simpa [m4] using getReg_setReg_ne m3.regs x2 x21 _ (by decide)]
    simpa [m3] using hr21
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 < 4096 := by omega
  have hstore := step_storeSlot (stack.length - 2) x2 m4 hr21_4 hd
  let m5 : Machine := { m4 with
    mem := write64 m4.mem (slotAddr (stack.length - 2)) (getReg m4.regs x2),
    pc := m4.pc + 4 }
  have hstore' : stepBytes (storeSlot (stack.length - 2) x2) m4 = some m5 := by
    simpa [storeSlot, m5] using hstore
  have hpre : execSeq [loadSlot x0 (stack.length - 2),
      loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x0 x1),
      wordBytes (csetX x2 cond)] m = some m4 := by
    have h1 := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1)]) (bs := wordBytes (subsRegX xzr x0 x1))
      (m := m) (m' := m2) (m'' := m3) hload hsubs
    have h2 := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x0 x1)])
      (bs := wordBytes (csetX x2 cond)) (m := m) (m' := m3) (m'' := m4)
      (by simpa using h1) hcset
    simpa using h2
  have hexec : execSeq [loadSlot x0 (stack.length - 2),
      loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x0 x1),
      wordBytes (csetX x2 cond), storeSlot (stack.length - 2) x2] m = some m5 := by
    have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (subsRegX xzr x0 x1),
        wordBytes (csetX x2 cond)]) (bs := storeSlot (stack.length - 2) x2)
      (m := m) (m' := m4) (m'' := m5) hpre hstore'
    simpa using h
  have hbits : valBits (.bool (evalCond cond (subNZCV (valBits a) (valBits b)))) =
      (if evalCond cond (subNZCV (valBits a) (valBits b)) then 1#64 else 0#64) := by
    cases evalCond cond (subNZCV (valBits a) (valBits b)) <;> rfl
  have hmem5 : m5.mem = write64 m.mem
      (slotAddr ((b :: a :: rest).length - 2))
      (valBits (.bool (evalCond cond (subNZCV (valBits a) (valBits b))))) := by
    have hlenEq : (b :: a :: rest).length = stack.length := by rw [hstackEq]
    rw [hlenEq]
    have hmem4 : m4.mem = m.mem := by simp [m4, m3, hmem2]
    have hx2v : getReg m4.regs x2 =
        valBits (.bool (evalCond cond (subNZCV (valBits a) (valBits b)))) := by
      rw [hx2_4, hbits]
    change write64 m4.mem (slotAddr (stack.length - 2)) (getReg m4.regs x2) =
      write64 m.mem (slotAddr (stack.length - 2))
        (valBits (.bool (evalCond cond (subNZCV (valBits a) (valBits b)))))
    rw [hmem4, hx2v]
  have hr19_5 : getReg m5.regs x19 = arenaRegBits := hr19_4
  have hr20_5 : getReg m5.regs x20 = globalRegBits := hr20_4
  have hr21_5 : getReg m5.regs x21 = slotRegBits := hr21_4
  have hpc5 : m5.pc = codeBase + (codeOff + 20) := by
    have hpc0 := frame_hpc hframe
    have h3 : m3.pc = m.pc + 12 := by
      show m2.pc + 4 = m.pc + 12; rw [hpc2]
    have h4 : m4.pc = m.pc + 16 := by
      show m3.pc + 4 = m.pc + 16; rw [h3]
    show m4.pc + 4 = codeBase + (codeOff + 20)
    rw [h4, hpc0]; omega
  refine ⟨m5, hexec, ?_⟩
  rw [hlen]
  exact frame_binary_finish (P := P) (codeBase := codeBase)
    (codeOff := codeOff) (newOff := codeOff + 20)
    (m0 := m) (m2 := m5) (b := b) (a := a)
    (res := .bool (evalCond cond (subNZCV (valBits a) (valBits b)))) (rest := rest)
    (by simpa [hstackEq] using hframe) hmem5 hr19_5 hr20_5 hr21_5 hpc5

theorem lower_jmp
    {P codeBase codeOff sp m stack locals globals}
    {disp : Int} {targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (htarget : branchTarget m.pc 26 (bRel disp % 67108864) = codeBase + targetOff) :
    ∃ m', execSeq [wordBytes (bRel disp)] m = some m' ∧
      FrameRelated P codeBase targetOff sp m' stack locals globals := by
  have hstep : stepBytes (wordBytes (bRel disp)) m =
      some { m with pc := branchTarget m.pc 26 (bRel disp % 67108864) } := by
    simpa [stepWord] using stepWord_b disp m
  let m' : Machine := { m with pc := branchTarget m.pc 26 (bRel disp % 67108864) }
  have hstep' : stepBytes (wordBytes (bRel disp)) m = some m' := by
    simpa [m'] using hstep
  have hexec : execSeq [wordBytes (bRel disp)] m = some m' := by
    simp [execSeq, hstep']
  rcases hframe with ⟨hr19, hr20, hr21, hpc, hloc, hglob, hstack, hllen, hglen, hslen⟩
  refine ⟨m', hexec, ?_⟩
  exact ⟨hr19, hr20, hr21, htarget, hloc, hglob, hstack, hllen, hglen, hslen⟩

theorem lower_jz
    {P codeBase codeOff sp m stack locals globals b rest}
    {disp : Int} {targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .bool b :: rest)
    (htarget : branchTarget (m.pc + 8) 19 ((bCondRel .eq disp / 32) % 524288) =
      codeBase + targetOff) :
    ∃ m', execSeq [loadSlot x0 (stack.length - 1),
        wordBytes (subsRegX xzr x0 xzr), wordBytes (bCondRel .eq disp)] m = some m' ∧
      FrameRelated P codeBase (if b then codeOff + 12 else targetOff) sp m'
        rest locals globals := by
  have hslen := frame_hstackLen hframe
  have hlen1 : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
  have hd : stack.length - 1 < 4096 := by omega
  have hl := step_loadSlot x0 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) =
      valBits (.bool b) := by
    have hx : stack[0]? = some (.bool b) := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 (.bool b) hx
    simpa using this
  let m1 : Machine := { m with
    regs := setReg m.regs x0 (valBits (.bool b)), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x0 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  let m2 : Machine := { m1 with
    regs := setReg m1.regs xzr (getReg m1.regs x0 - getReg m1.regs xzr),
    flags := subNZCV (getReg m1.regs x0) (getReg m1.regs xzr),
    pc := m1.pc + 4 }
  have hsubs : stepBytes (wordBytes (subsRegX xzr x0 xzr)) m1 = some m2 := by
    have h := stepWord_subsReg xzr x0 xzr m1
    simpa [stepWord, m2] using h
  have hpre : execSeq [loadSlot x0 (stack.length - 1),
      wordBytes (subsRegX xzr x0 xzr)] m = some m2 := by
    have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 1)])
      (bs := wordBytes (subsRegX xzr x0 xzr)) (m := m) (m' := m1) (m'' := m2)
      (by simp [execSeq, hl']) hsubs
    simpa using h
  have hx0_2 : getReg m2.regs x0 = valBits (.bool b) := by
    rw [show getReg m2.regs x0 = getReg m1.regs x0 from by
      simpa [m2] using getReg_setReg_ne m1.regs xzr x0 _ (by decide)]
    simpa [m1] using getReg_setReg_same m.regs x0 (valBits (.bool b)) (by decide)
  have hx0m1 : getReg m1.regs x0 = valBits (.bool b) := by
    simpa [m1] using getReg_setReg_same m.regs x0 (valBits (.bool b)) (by decide)
  have hflags2 : m2.flags = subNZCV (valBits (.bool b)) 0#64 := by
    simp [m2, m1, getReg_xzr, hx0m1]
  have hpc8 : m2.pc = m.pc + 8 := by
    show m1.pc + 4 = m.pc + 8
    show m.pc + 4 + 4 = m.pc + 8
    omega
  have hstepJ : stepBytes (wordBytes (bCondRel .eq disp)) m2 =
      some { m2 with
        pc := if evalCond .eq m2.flags then
          branchTarget m2.pc 19 ((bCondRel .eq disp / 32) % 524288)
        else m2.pc + 4 } := by
    have h := stepWord_bCond .eq disp m2
    simpa [stepWord] using h
  have hcond : evalCond .eq m2.flags = !b := by
    rw [hflags2]
    exact evalCond_eq_bool_zero b
  have hrestStack : StackOn m.mem rest :=
    StackOn.tail (by simpa [hstackEq] using frame_hstack hframe)
  have hrestLen : rest.length ≤ 4096 := by
    rw [hstackEq] at hslen; simp at hslen; omega
  have hpc0 := frame_hpc hframe
  rcases hframe with ⟨hr19, hr20, hr21, hpc, hloc, hglob, hstack, hllen, hglen, hslen0⟩
  cases b with
  | true =>
    have hc : evalCond .eq m2.flags = false := by simp [hcond]
    let m3 : Machine := { m2 with pc := m2.pc + 4 }
    have hj : stepBytes (wordBytes (bCondRel .eq disp)) m2 = some m3 := by
      simpa [m3, hc] using hstepJ
    have hexec : execSeq [loadSlot x0 (stack.length - 1),
        wordBytes (subsRegX xzr x0 xzr), wordBytes (bCondRel .eq disp)] m = some m3 := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 1),
          wordBytes (subsRegX xzr x0 xzr)]) (bs := wordBytes (bCondRel .eq disp))
        (m := m) (m' := m2) (m'' := m3) hpre hj
      simpa using h
    have hpc3 : m3.pc = codeBase + (codeOff + 12) := by
      have h2 : m2.pc = m.pc + 8 := hpc8
      have h3 : m3.pc = m.pc + 12 := by
        show m2.pc + 4 = m.pc + 12; rw [h2]
      rw [h3, hpc0]; omega
    refine ⟨m3, hexec, ?_⟩
    simp only [Bool.false_eq_true, if_false] at *
    exact ⟨hr19, hr20, hr21, hpc3, hloc, hglob, hrestStack, hllen, hglen, hrestLen⟩
  | false =>
    have hc : evalCond .eq m2.flags = true := by simp [hcond]
    have ht : branchTarget m2.pc 19 ((bCondRel .eq disp / 32) % 524288) =
        codeBase + targetOff := by rw [hpc8]; exact htarget
    let m3 : Machine := { m2 with pc := (branchTarget m2.pc 19
      ((bCondRel .eq disp / 32) % 524288)) }
    have hj : stepBytes (wordBytes (bCondRel .eq disp)) m2 = some m3 := by
      simpa [m3, hc] using hstepJ
    have hexec : execSeq [loadSlot x0 (stack.length - 1),
        wordBytes (subsRegX xzr x0 xzr), wordBytes (bCondRel .eq disp)] m = some m3 := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 1),
          wordBytes (subsRegX xzr x0 xzr)]) (bs := wordBytes (bCondRel .eq disp))
        (m := m) (m' := m2) (m'' := m3) hpre hj
      simpa using h
    have hpc3 : m3.pc = codeBase + targetOff := ht
    refine ⟨m3, hexec, ?_⟩
    simpa using (show FrameRelated P codeBase targetOff sp m3 rest locals globals from
      ⟨hr19, hr20, hr21, hpc3, hloc, hglob, hrestStack, hllen, hglen, hrestLen⟩)

theorem lower_jnz
    {P codeBase codeOff sp m stack locals globals b rest}
    {disp : Int} {targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .bool b :: rest)
    (htarget : branchTarget (m.pc + 8) 19 ((bCondRel .ne disp / 32) % 524288) =
      codeBase + targetOff) :
    ∃ m', execSeq [loadSlot x0 (stack.length - 1),
        wordBytes (subsRegX xzr x0 xzr), wordBytes (bCondRel .ne disp)] m = some m' ∧
      FrameRelated P codeBase (if b then targetOff else codeOff + 12) sp m'
        rest locals globals := by
  have hslen := frame_hstackLen hframe
  have hlen1 : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
  have hd : stack.length - 1 < 4096 := by omega
  have hl := step_loadSlot x0 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) =
      valBits (.bool b) := by
    have hx : stack[0]? = some (.bool b) := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 (.bool b) hx
    simpa using this
  let m1 : Machine := { m with
    regs := setReg m.regs x0 (valBits (.bool b)), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x0 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  let m2 : Machine := { m1 with
    regs := setReg m1.regs xzr (getReg m1.regs x0 - getReg m1.regs xzr),
    flags := subNZCV (getReg m1.regs x0) (getReg m1.regs xzr),
    pc := m1.pc + 4 }
  have hsubs : stepBytes (wordBytes (subsRegX xzr x0 xzr)) m1 = some m2 := by
    have h := stepWord_subsReg xzr x0 xzr m1
    simpa [stepWord, m2] using h
  have hpre : execSeq [loadSlot x0 (stack.length - 1),
      wordBytes (subsRegX xzr x0 xzr)] m = some m2 := by
    have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 1)])
      (bs := wordBytes (subsRegX xzr x0 xzr)) (m := m) (m' := m1) (m'' := m2)
      (by simp [execSeq, hl']) hsubs
    simpa using h
  have hx0m1 : getReg m1.regs x0 = valBits (.bool b) := by
    simpa [m1] using getReg_setReg_same m.regs x0 (valBits (.bool b)) (by decide)
  have hflags2 : m2.flags = subNZCV (valBits (.bool b)) 0#64 := by
    simp [m2, m1, getReg_xzr, hx0m1]
  have hpc8 : m2.pc = m.pc + 8 := by
    show m1.pc + 4 = m.pc + 8
    show m.pc + 4 + 4 = m.pc + 8
    omega
  have hstepJ : stepBytes (wordBytes (bCondRel .ne disp)) m2 =
      some { m2 with
        pc := if evalCond .ne m2.flags then
          branchTarget m2.pc 19 ((bCondRel .ne disp / 32) % 524288)
        else m2.pc + 4 } := by
    have h := stepWord_bCond .ne disp m2
    simpa [stepWord] using h
  have hcond : evalCond .ne m2.flags = b := by
    rw [hflags2]
    exact evalCond_ne_bool_zero b
  have hrestStack : StackOn m.mem rest :=
    StackOn.tail (by simpa [hstackEq] using frame_hstack hframe)
  have hrestLen : rest.length ≤ 4096 := by
    rw [hstackEq] at hslen; simp at hslen; omega
  have hpc0 := frame_hpc hframe
  rcases hframe with ⟨hr19, hr20, hr21, hpc, hloc, hglob, hstack, hllen, hglen, hslen0⟩
  cases b with
  | true =>
    have hc : evalCond .ne m2.flags = true := by simp [hcond]
    have ht : branchTarget m2.pc 19 ((bCondRel .ne disp / 32) % 524288) =
        codeBase + targetOff := by rw [hpc8]; exact htarget
    let m3 : Machine := { m2 with pc := (branchTarget m2.pc 19
      ((bCondRel .ne disp / 32) % 524288)) }
    have hj : stepBytes (wordBytes (bCondRel .ne disp)) m2 = some m3 := by
      simpa [m3, hc] using hstepJ
    have hexec : execSeq [loadSlot x0 (stack.length - 1),
        wordBytes (subsRegX xzr x0 xzr), wordBytes (bCondRel .ne disp)] m = some m3 := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 1),
          wordBytes (subsRegX xzr x0 xzr)]) (bs := wordBytes (bCondRel .ne disp))
        (m := m) (m' := m2) (m'' := m3) hpre hj
      simpa using h
    have hpc3 : m3.pc = codeBase + targetOff := ht
    refine ⟨m3, hexec, ?_⟩
    simpa using (show FrameRelated P codeBase targetOff sp m3 rest locals globals from
      ⟨hr19, hr20, hr21, hpc3, hloc, hglob, hrestStack, hllen, hglen, hrestLen⟩)
  | false =>
    have hc : evalCond .ne m2.flags = false := by simp [hcond]
    let m3 : Machine := { m2 with pc := m2.pc + 4 }
    have hj : stepBytes (wordBytes (bCondRel .ne disp)) m2 = some m3 := by
      simpa [m3, hc] using hstepJ
    have hexec : execSeq [loadSlot x0 (stack.length - 1),
        wordBytes (subsRegX xzr x0 xzr), wordBytes (bCondRel .ne disp)] m = some m3 := by
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 1),
          wordBytes (subsRegX xzr x0 xzr)]) (bs := wordBytes (bCondRel .ne disp))
        (m := m) (m' := m2) (m'' := m3) hpre hj
      simpa using h
    have hpc3 : m3.pc = codeBase + (codeOff + 12) := by
      have h3 : m3.pc = m.pc + 12 := by
        show m2.pc + 4 = m.pc + 12; rw [hpc8]
      rw [h3, hpc0]; omega
    refine ⟨m3, hexec, ?_⟩
    simp only [Bool.false_eq_true, if_false] at *
    exact ⟨hr19, hr20, hr21, hpc3, hloc, hglob, hrestStack, hllen, hglen, hrestLen⟩

theorem lower_ret
    {P codeBase codeOff sp m stack locals globals v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = [v]) :
    ∃ m', execSeq [loadSlot x0 (stack.length - 1), wordBytes ret] m = some m' ∧
      getReg m'.regs x0 = valBits v ∧
      m'.pc = (getReg m.regs x30).toNat ∧
      m'.mem = m.mem := by
  have hstack' : stack = v :: [] := by simpa using hstackEq
  have hslen := frame_hstackLen hframe
  have hd : stack.length - 1 < 4096 := by
    rw [hstackEq]; simp
  have hl := step_loadSlot x0 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits v := by
    have hx : stack[0]? = some v := by rw [hstack']; simp
    have := frame_hstack hframe 0 v hx
    simpa using this
  let m1 : Machine := { m with
    regs := setReg m.regs x0 (valBits v), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x0 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  have hx30_1 : getReg m1.regs x30 = getReg m.regs x30 := by
    simpa [m1] using getReg_setReg_ne m.regs x0 x30 _ (by decide)
  have hret := stepWord_ret m1
  let m2 : Machine := { m1 with pc := (getReg m1.regs x30).toNat }
  have hstep2 : stepBytes (wordBytes ret) m1 = some m2 := by
    simpa [stepWord, m2] using hret
  have hexec : execSeq [loadSlot x0 (stack.length - 1), wordBytes ret] m = some m2 := by
    have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 1)])
      (bs := wordBytes ret) (m := m) (m' := m1) (m'' := m2)
      (by simp [execSeq, hl']) hstep2
    simpa using h
  have hx0_2 : getReg m2.regs x0 = valBits v := by
    show getReg m1.regs x0 = valBits v
    simpa [m1] using getReg_setReg_same m.regs x0 (valBits v) (by decide)
  refine ⟨m2, hexec, hx0_2, ?_, by rfl⟩
  show (getReg m1.regs x30).toNat = (getReg m.regs x30).toNat
  rw [hx30_1]


def CalleeContract
    (P : Program) (codeBase contOff sp : Nat) (mEntry mRet : Machine)
    (stack locals globals : List Val) (resultBits : U64) : Prop :=
  mRet.pc = codeBase + contOff ∧
  getReg mRet.regs x19 = arenaRegBits ∧
  getReg mRet.regs x20 = globalRegBits ∧
  getReg mRet.regs x21 = slotRegBits ∧
  getReg mRet.regs x0 = resultBits ∧
  LocalsOn mRet.mem locals ∧
  GlobalsOn mRet.mem globals ∧
  StackOn mRet.mem stack ∧
  locals.length ≤ 4096 ∧ globals.length ≤ 4096 ∧ stack.length ≤ 4096

theorem lower_finish_result_store
    {P : Program} {codeBase contOff sp : Nat} {mRet : Machine}
    {rest locals globals : List Val} {resultVal : Val} {resultBits : U64}
    (hr19 : getReg mRet.regs x19 = arenaRegBits)
    (hr20 : getReg mRet.regs x20 = globalRegBits)
    (hr21 : getReg mRet.regs x21 = slotRegBits)
    (hpc : mRet.pc = codeBase + contOff)
    (hx0 : getReg mRet.regs x0 = resultBits)
    (hbits : valBits resultVal = resultBits)
    (hloc : LocalsOn mRet.mem locals)
    (hglob : GlobalsOn mRet.mem globals)
    (hstack : StackOn mRet.mem rest)
    (hllen : locals.length ≤ 4096) (hgllen : globals.length ≤ 4096)
    (hrlen : rest.length < 4096) :
    ∃ m', stepBytes (storeSlot rest.length x0) mRet = some m' ∧
      FrameRelated P codeBase (contOff + 4) sp m'
        (resultVal :: rest) locals globals := by
  have hstore := step_storeSlot rest.length x0 mRet hr21 (by omega)
  let m' : Machine := { mRet with
    mem := write64 mRet.mem (slotAddr rest.length) (getReg mRet.regs x0),
    pc := mRet.pc + 4 }
  have hstore' : stepBytes (storeSlot rest.length x0) mRet = some m' := by
    simpa [storeSlot, m'] using hstore
  have hmem : m'.mem = write64 mRet.mem (slotAddr rest.length) (valBits resultVal) := by
    simp [m', hx0, hbits]
  have hloc' : LocalsOn m'.mem locals := by
    rw [hmem]; exact LocalsOn.write_slot hloc hllen
  have hglob' : GlobalsOn m'.mem globals := by
    rw [hmem]
    exact GlobalsOn.write_slot hglob hgllen (by omega)
  have hstack' : StackOn m'.mem (resultVal :: rest) := by
    rw [hmem]; exact StackOn.push hstack
  have hpc' : m'.pc = codeBase + (contOff + 4) := by
    simp only [m', hpc]; omega
  refine ⟨m', hstore', ?_⟩
  exact ⟨hr19, hr20, hr21, hpc', hloc', hglob', hstack', hllen, hgllen,
    by simp only [List.length_cons]; omega⟩

theorem lower_call0_entry
    {P : Program} {codeBase codeOff sp : Nat} {m : Machine}
    {stack locals globals : List Val} {disp : Int} {targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (htarget : branchTarget m.pc 26 (blRel disp % 67108864) = codeBase + targetOff) :
    ∃ mEntry, stepBytes (wordBytes (blRel disp)) m = some mEntry ∧
      mEntry.pc = codeBase + targetOff ∧
      getReg mEntry.regs x30 = BitVec.ofNat 64 (m.pc + 4) ∧
      getReg mEntry.regs x19 = arenaRegBits ∧
      getReg mEntry.regs x20 = globalRegBits ∧
      getReg mEntry.regs x21 = slotRegBits ∧
      getReg mEntry.regs x0 = getReg m.regs x0 ∧
      mEntry.mem = m.mem := by
  have hstep : stepBytes (wordBytes (blRel disp)) m =
      some { m with
        regs := setReg m.regs x30 (BitVec.ofNat 64 (m.pc + 4)),
        pc := branchTarget m.pc 26 (blRel disp % 67108864) } := by
    simpa [stepWord] using stepWord_bl disp m
  let mEntry : Machine := { m with
    regs := setReg m.regs x30 (BitVec.ofNat 64 (m.pc + 4)),
    pc := branchTarget m.pc 26 (blRel disp % 67108864) }
  have hstep' : stepBytes (wordBytes (blRel disp)) m = some mEntry := by
    simpa [mEntry] using hstep
  have hx30 : getReg mEntry.regs x30 = BitVec.ofNat 64 (m.pc + 4) := by
    simpa [mEntry] using getReg_setReg_same m.regs x30 _ (by decide)
  refine ⟨mEntry, hstep', htarget, hx30, ?_, ?_, ?_, ?_, by rfl⟩
  · show getReg (setReg m.regs x30 _) x19 = arenaRegBits
    rw [getReg_setReg_ne _ x30 x19 _ (by decide)]
    exact frame_hr19 hframe
  · show getReg (setReg m.regs x30 _) x20 = globalRegBits
    rw [getReg_setReg_ne _ x30 x20 _ (by decide)]
    exact frame_hr20 hframe
  · show getReg (setReg m.regs x30 _) x21 = slotRegBits
    rw [getReg_setReg_ne _ x30 x21 _ (by decide)]
    exact frame_hr21 hframe
  · show getReg (setReg m.regs x30 _) x0 = getReg m.regs x0
    exact getReg_setReg_ne _ x30 x0 _ (by decide)

theorem lower_call1_entry
    {P : Program} {codeBase codeOff sp : Nat} {m : Machine}
    {stack locals globals rest : List Val} {arg : Val} {disp : Int} {targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = arg :: rest)
    (htarget : branchTarget (m.pc + 4) 26 (blRel disp % 67108864) = codeBase + targetOff) :
    ∃ mEntry, execSeq [loadSlot x0 (stack.length - 1),
        wordBytes (blRel disp)] m = some mEntry ∧
      mEntry.pc = codeBase + targetOff ∧
      getReg mEntry.regs x30 = BitVec.ofNat 64 (m.pc + 8) ∧
      getReg mEntry.regs x0 = valBits arg ∧
      getReg mEntry.regs x19 = arenaRegBits ∧
      getReg mEntry.regs x20 = globalRegBits ∧
      getReg mEntry.regs x21 = slotRegBits ∧
      mEntry.mem = m.mem := by
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
  have hd : stack.length - 1 < 4096 := by omega
  have hl := step_loadSlot x0 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits arg := by
    have hx : stack[0]? = some arg := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 arg hx
    simpa using this
  let m1 : Machine := { m with
    regs := setReg m.regs x0 (valBits arg), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x0 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  have hstep : stepBytes (wordBytes (blRel disp)) m1 =
      some { m1 with
        regs := setReg m1.regs x30 (BitVec.ofNat 64 (m1.pc + 4)),
        pc := branchTarget m1.pc 26 (blRel disp % 67108864) } := by
    simpa [stepWord] using stepWord_bl disp m1
  let mEntry : Machine := { m1 with
    regs := setReg m1.regs x30 (BitVec.ofNat 64 (m1.pc + 4)),
    pc := branchTarget m1.pc 26 (blRel disp % 67108864) }
  have hstep' : stepBytes (wordBytes (blRel disp)) m1 = some mEntry := by
    simpa [mEntry] using hstep
  have hexec : execSeq [loadSlot x0 (stack.length - 1),
      wordBytes (blRel disp)] m = some mEntry := by
    simp [execSeq, hl', hstep']
  have hpc1 : m1.pc = m.pc + 4 := rfl
  have htarget' : branchTarget m1.pc 26 (blRel disp % 67108864) =
      codeBase + targetOff := by rw [hpc1]; exact htarget
  have hx30 : getReg mEntry.regs x30 = BitVec.ofNat 64 (m.pc + 8) := by
    have hx30a : getReg (setReg m1.regs x30 (BitVec.ofNat 64 (m1.pc + 4))) x30 =
        BitVec.ofNat 64 (m1.pc + 4) := getReg_setReg_same _ _ _ (by decide)
    have hpcadd : m1.pc + 4 = m.pc + 8 := by rw [hpc1]
    exact hx30a.trans (congrArg (BitVec.ofNat 64) hpcadd)
  have hx0 : getReg mEntry.regs x0 = valBits arg := by
    show getReg (setReg m1.regs x30 _) x0 = _
    rw [getReg_setReg_ne _ x30 x0 _ (by decide)]
    exact getReg_setReg_same m.regs x0 (valBits arg) (by decide)
  have hr19 : getReg mEntry.regs x19 = arenaRegBits := by
    show getReg (setReg m1.regs x30 _) x19 = _
    rw [getReg_setReg_ne _ x30 x19 _ (by decide)]
    show getReg (setReg m.regs x0 _) x19 = _
    rw [getReg_setReg_ne _ x0 x19 _ (by decide)]
    exact frame_hr19 hframe
  have hr20 : getReg mEntry.regs x20 = globalRegBits := by
    show getReg (setReg m1.regs x30 _) x20 = _
    rw [getReg_setReg_ne _ x30 x20 _ (by decide)]
    show getReg (setReg m.regs x0 _) x20 = _
    rw [getReg_setReg_ne _ x0 x20 _ (by decide)]
    exact frame_hr20 hframe
  have hr21 : getReg mEntry.regs x21 = slotRegBits := by
    show getReg (setReg m1.regs x30 _) x21 = _
    rw [getReg_setReg_ne _ x30 x21 _ (by decide)]
    show getReg (setReg m.regs x0 _) x21 = _
    rw [getReg_setReg_ne _ x0 x21 _ (by decide)]
    exact frame_hr21 hframe
  refine ⟨mEntry, hexec, htarget', hx30, hx0, hr19, hr20, hr21, by rfl⟩

theorem lower_call0_continue
    {P : Program} {codeBase codeOff sp : Nat} {m mEntry mRet : Machine}
    {stack locals globals : List Val} {resultVal : Val} {resultBits : U64}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096)
    (hcontract : CalleeContract P codeBase (codeOff + 4) sp mEntry mRet
      stack locals globals resultBits)
    (hbits : valBits resultVal = resultBits) :
    ∃ m', stepBytes (storeSlot stack.length x0) mRet = some m' ∧
      FrameRelated P codeBase (codeOff + 8) sp m'
        (resultVal :: stack) locals globals := by
  rcases hcontract with ⟨hpc, hr19, hr20, hr21, hx0, hloc, hglob, hstack,
    hllen, hgllen, hslen⟩
  have hres := lower_finish_result_store (P := P) (codeBase := codeBase)
    (contOff := codeOff + 4) (sp := sp) (mRet := mRet) (rest := stack)
    (locals := locals) (globals := globals) (resultVal := resultVal)
    (resultBits := resultBits) hr19 hr20 hr21 hpc hx0 hbits hloc hglob hstack
    hllen hgllen hbound
  simpa [Nat.add_assoc] using hres

theorem lower_call1_continue
    {P : Program} {codeBase codeOff sp : Nat} {m mEntry mRet : Machine}
    {stack locals globals rest : List Val} {arg resultVal : Val} {resultBits : U64}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = arg :: rest)
    (hcontract : CalleeContract P codeBase (codeOff + 8) sp mEntry mRet
      stack locals globals resultBits)
    (hbits : valBits resultVal = resultBits) :
    ∃ m', stepBytes (storeSlot rest.length x0) mRet = some m' ∧
      FrameRelated P codeBase (codeOff + 12) sp m'
        (resultVal :: rest) locals globals := by
  rcases hcontract with ⟨hpc, hr19, hr20, hr21, hx0, hloc, hglob, hstack,
    hllen, hgllen, hslen⟩
  have hstackRest : StackOn mRet.mem rest := by
    apply StackOn.tail (v := arg) (rest := rest)
    simpa [hstackEq] using hstack
  have hrlen : rest.length < 4096 := by
    have : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
    omega
  have hres := lower_finish_result_store (P := P) (codeBase := codeBase)
    (contOff := codeOff + 8) (sp := sp) (mRet := mRet) (rest := rest)
    (locals := locals) (globals := globals) (resultVal := resultVal)
    (resultBits := resultBits) hr19 hr20 hr21 hpc hx0 hbits hloc hglob hstackRest
    hllen hgllen hrlen
  simpa [Nat.add_assoc] using hres

theorem lower_call0_bytes (disp : Int) (h : Nat) (f : Nat) (retTy : Ty) :
    lowerInstr disp h (.call f [] retTy) =
      wordBytes (blRel disp) ++ storeSlot h x0 ∧
    (lowerInstr disp h (.call f [] retTy)).length = 8 := by
  constructor
  · simp [lowerInstr, lowerWords, storeSlot, List.join]
  · simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]

theorem lower_call1_bytes (disp : Int) (h : Nat) (f : Nat) (argTy retTy : Ty) :
    lowerInstr disp h (.call f [argTy] retTy) =
      loadSlot x0 (h - 1) ++ wordBytes (blRel disp) ++ storeSlot (h - 1) x0 ∧
    (lowerInstr disp h (.call f [argTy] retTy)).length = 12 := by
  constructor
  · simp [lowerInstr, lowerWords, loadSlot, storeSlot, List.join]
  · simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]


theorem movzVal_one : movzVal 1 0 = 1#64 := by decide
theorem movzVal_64 : movzVal 64 0 = 64#64 := by decide
theorem movzVal_zero : movzVal 0 0 = 0#64 := by decide

theorem lower_print_nl
    {P codeBase codeOff sp m stack locals globals retTy v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096)
    (hbits : valBits v = 0#64) :
    ∃ m', execSeq ([wordBytes (movzX x0 1 0)] ++
        (mov64Words x1 (BitVec.ofNat 64 newlineAddress)).map wordBytes ++
        [wordBytes (movzX x2 1 0), wordBytes (movzX x8 64 0),
         wordBytes (svc 0), wordBytes (movzX x0 0 0),
         storeSlot stack.length x0]) m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.callBuiltin 6 [] retTy)).length)
        sp m' (v :: stack) locals globals ∧
      (0, 64#64) :: m.syscalls = m'.syscalls ∧
      getReg m'.regs x0 = 0#64 ∧
      m'.mem = write64 m.mem (slotAddr stack.length) (valBits v) := by
  have hlen : (lowerInstr 0 stack.length (.callBuiltin 6 [] retTy)).length = 40 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length,
      mov64Words]
  -- step 1: movz x0, #1
  let m1 : Machine := { m with
    regs := setReg m.regs x0 (movzVal 1 0), pc := m.pc + 4 }
  have h1 : stepBytes (wordBytes (movzX x0 1 0)) m = some m1 := by
    have h := stepWord_movz x0 1 0 m
    simpa [stepWord, m1] using h
  have hx0_1 : getReg m1.regs x0 = 1#64 := by
    rw [show getReg m1.regs x0 = movzVal 1 0 from by
      simpa [m1] using getReg_setReg_same m.regs x0 _ (by decide)]
    exact movzVal_one
  have hr19_1 : getReg m1.regs x19 = arenaRegBits := by
    show getReg (setReg m.regs x0 _) x19 = _
    rw [getReg_setReg_ne _ x0 x19 _ (by decide)]
    exact frame_hr19 hframe
  have hr20_1 : getReg m1.regs x20 = globalRegBits := by
    show getReg (setReg m.regs x0 _) x20 = _
    rw [getReg_setReg_ne _ x0 x20 _ (by decide)]
    exact frame_hr20 hframe
  have hr21_1 : getReg m1.regs x21 = slotRegBits := by
    show getReg (setReg m.regs x0 _) x21 = _
    rw [getReg_setReg_ne _ x0 x21 _ (by decide)]
    exact frame_hr21 hframe
  -- step 2: mov64 x1, newlineAddress
  obtain ⟨m5, hmov, hmem5, hpc5, hx1_5, hfl5, hsys5, hsp5, hoth5⟩ :=
    step_mov64 x1 (BitVec.ofNat 64 newlineAddress) m1 (by decide)
  have hx0_5 : getReg m5.regs x0 = 1#64 := by
    rw [hoth5 x0 (by decide)]; exact hx0_1
  have hr19_5 : getReg m5.regs x19 = arenaRegBits := by
    rw [hoth5 x19 (by decide)]; exact hr19_1
  have hr20_5 : getReg m5.regs x20 = globalRegBits := by
    rw [hoth5 x20 (by decide)]; exact hr20_1
  have hr21_5 : getReg m5.regs x21 = slotRegBits := by
    rw [hoth5 x21 (by decide)]; exact hr21_1
  have hm1mem : m1.mem = m.mem := rfl
  have hmem5m : m5.mem = m.mem := hmem5.trans hm1mem
  have hsys5m : m5.syscalls = m.syscalls := hsys5.trans (show m1.syscalls = m.syscalls from rfl)
  have hpc5m : m5.pc = m.pc + 20 := by
    have : m1.pc = m.pc + 4 := rfl
    rw [hpc5, this]
  -- step 3: movz x2, #1
  let m6 : Machine := { m5 with
    regs := setReg m5.regs x2 (movzVal 1 0), pc := m5.pc + 4 }
  have h2 : stepBytes (wordBytes (movzX x2 1 0)) m5 = some m6 := by
    have h := stepWord_movz x2 1 0 m5
    simpa [stepWord, m6] using h
  have hx2_6 : getReg m6.regs x2 = 1#64 := by
    rw [show getReg m6.regs x2 = movzVal 1 0 from by
      simpa [m6] using getReg_setReg_same m5.regs x2 _ (by decide)]
    exact movzVal_one
  have hx0_6 : getReg m6.regs x0 = 1#64 := by
    rw [show getReg m6.regs x0 = getReg m5.regs x0 from by
      simpa [m6] using getReg_setReg_ne m5.regs x2 x0 _ (by decide)]
    exact hx0_5
  have hx1_6 : getReg m6.regs x1 = BitVec.ofNat 64 newlineAddress := by
    rw [show getReg m6.regs x1 = getReg m5.regs x1 from by
      simpa [m6] using getReg_setReg_ne m5.regs x2 x1 _ (by decide)]
    exact hx1_5
  have hr19_6 : getReg m6.regs x19 = arenaRegBits := by
    rw [show getReg m6.regs x19 = getReg m5.regs x19 from by
      simpa [m6] using getReg_setReg_ne m5.regs x2 x19 _ (by decide)]
    exact hr19_5
  have hr20_6 : getReg m6.regs x20 = globalRegBits := by
    rw [show getReg m6.regs x20 = getReg m5.regs x20 from by
      simpa [m6] using getReg_setReg_ne m5.regs x2 x20 _ (by decide)]
    exact hr20_5
  have hr21_6 : getReg m6.regs x21 = slotRegBits := by
    rw [show getReg m6.regs x21 = getReg m5.regs x21 from by
      simpa [m6] using getReg_setReg_ne m5.regs x2 x21 _ (by decide)]
    exact hr21_5
  have hmem6m : m6.mem = m.mem := by show m5.mem = m.mem; exact hmem5m
  have hsys6m : m6.syscalls = m.syscalls := by show m5.syscalls = m.syscalls; exact hsys5m
  have hpc6m : m6.pc = m.pc + 24 := by
    show m5.pc + 4 = m.pc + 24
    rw [hpc5m]
  -- step 4: movz x8, #64
  let m7 : Machine := { m6 with
    regs := setReg m6.regs x8 (movzVal 64 0), pc := m6.pc + 4 }
  have h3 : stepBytes (wordBytes (movzX x8 64 0)) m6 = some m7 := by
    have h := stepWord_movz x8 64 0 m6
    simpa [stepWord, m7] using h
  have hx8_7 : getReg m7.regs x8 = 64#64 := by
    rw [show getReg m7.regs x8 = movzVal 64 0 from by
      simpa [m7] using getReg_setReg_same m6.regs x8 _ (by decide)]
    exact movzVal_64
  have hx0_7 : getReg m7.regs x0 = 1#64 := by
    rw [show getReg m7.regs x0 = getReg m6.regs x0 from by
      simpa [m7] using getReg_setReg_ne m6.regs x8 x0 _ (by decide)]
    exact hx0_6
  have hx1_7 : getReg m7.regs x1 = BitVec.ofNat 64 newlineAddress := by
    rw [show getReg m7.regs x1 = getReg m6.regs x1 from by
      simpa [m7] using getReg_setReg_ne m6.regs x8 x1 _ (by decide)]
    exact hx1_6
  have hx2_7 : getReg m7.regs x2 = 1#64 := by
    rw [show getReg m7.regs x2 = getReg m6.regs x2 from by
      simpa [m7] using getReg_setReg_ne m6.regs x8 x2 _ (by decide)]
    exact hx2_6
  have hr19_7 : getReg m7.regs x19 = arenaRegBits := by
    rw [show getReg m7.regs x19 = getReg m6.regs x19 from by
      simpa [m7] using getReg_setReg_ne m6.regs x8 x19 _ (by decide)]
    exact hr19_6
  have hr20_7 : getReg m7.regs x20 = globalRegBits := by
    rw [show getReg m7.regs x20 = getReg m6.regs x20 from by
      simpa [m7] using getReg_setReg_ne m6.regs x8 x20 _ (by decide)]
    exact hr20_6
  have hr21_7 : getReg m7.regs x21 = slotRegBits := by
    rw [show getReg m7.regs x21 = getReg m6.regs x21 from by
      simpa [m7] using getReg_setReg_ne m6.regs x8 x21 _ (by decide)]
    exact hr21_6
  have hmem7m : m7.mem = m.mem := by show m6.mem = m.mem; exact hmem6m
  have hsys7m : m7.syscalls = m.syscalls := by show m6.syscalls = m.syscalls; exact hsys6m
  have hpc7m : m7.pc = m.pc + 28 := by
    show m6.pc + 4 = m.pc + 28
    rw [hpc6m]
  -- step 5: svc #0
  let m8 : Machine := { m7 with
    syscalls := (0, getReg m7.regs x8) :: m7.syscalls, pc := m7.pc + 4 }
  have h4 : stepBytes (wordBytes (svc 0)) m7 = some m8 := by
    have h := stepWord_svc 0 m7
    simpa [stepWord, m8] using h
  have hsys8 : m8.syscalls = (0, 64#64) :: m.syscalls := by
    show (0, getReg m7.regs x8) :: m7.syscalls = _
    rw [hx8_7, hsys7m]
  have hx0_8 : getReg m8.regs x0 = 1#64 := hx0_7
  have hx1_8 : getReg m8.regs x1 = BitVec.ofNat 64 newlineAddress := hx1_7
  have hx2_8 : getReg m8.regs x2 = 1#64 := hx2_7
  have hr19_8 : getReg m8.regs x19 = arenaRegBits := hr19_7
  have hr20_8 : getReg m8.regs x20 = globalRegBits := hr20_7
  have hr21_8 : getReg m8.regs x21 = slotRegBits := hr21_7
  have hmem8m : m8.mem = m.mem := hmem7m
  have hpc8m : m8.pc = m.pc + 32 := by
    show m7.pc + 4 = m.pc + 32
    rw [hpc7m]
  -- step 6: movz x0, #0
  let m9 : Machine := { m8 with
    regs := setReg m8.regs x0 (movzVal 0 0), pc := m8.pc + 4 }
  have h5 : stepBytes (wordBytes (movzX x0 0 0)) m8 = some m9 := by
    have h := stepWord_movz x0 0 0 m8
    simpa [stepWord, m9] using h
  have hx0_9 : getReg m9.regs x0 = 0#64 := by
    rw [show getReg m9.regs x0 = movzVal 0 0 from by
      simpa [m9] using getReg_setReg_same m8.regs x0 _ (by decide)]
    exact movzVal_zero
  have hr19_9 : getReg m9.regs x19 = arenaRegBits := by
    show getReg (setReg m8.regs x0 _) x19 = _
    rw [getReg_setReg_ne _ x0 x19 _ (by decide)]
    exact hr19_8
  have hr20_9 : getReg m9.regs x20 = globalRegBits := by
    show getReg (setReg m8.regs x0 _) x20 = _
    rw [getReg_setReg_ne _ x0 x20 _ (by decide)]
    exact hr20_8
  have hr21_9 : getReg m9.regs x21 = slotRegBits := by
    show getReg (setReg m8.regs x0 _) x21 = _
    rw [getReg_setReg_ne _ x0 x21 _ (by decide)]
    exact hr21_8
  have hmem9m : m9.mem = m.mem := hmem8m
  have hsys9 : m9.syscalls = (0, 64#64) :: m.syscalls := hsys8
  have hpc9m : m9.pc = m.pc + 36 := by
    show m8.pc + 4 = m.pc + 36
    rw [hpc8m]
  -- step 7: store result 0
  have hstore := step_storeSlot stack.length x0 m9 hr21_9 (by omega)
  let m10 : Machine := { m9 with
    mem := write64 m9.mem (slotAddr stack.length) (getReg m9.regs x0),
    pc := m9.pc + 4 }
  have h6 : stepBytes (storeSlot stack.length x0) m9 = some m10 := by
    simpa [storeSlot, m10] using hstore
  have hexec : execSeq ([wordBytes (movzX x0 1 0)] ++
      (mov64Words x1 (BitVec.ofNat 64 newlineAddress)).map wordBytes ++
      [wordBytes (movzX x2 1 0), wordBytes (movzX x8 64 0),
       wordBytes (svc 0), wordBytes (movzX x0 0 0),
       storeSlot stack.length x0]) m = some m10 := by
    have h0 : execSeq [wordBytes (movzX x0 1 0)] m = some m1 := by
      simp [execSeq, h1]
    have hA : execSeq ([wordBytes (movzX x0 1 0)] ++
        (mov64Words x1 (BitVec.ofNat 64 newlineAddress)).map wordBytes) m =
        some m5 := execSeq_append h0 hmov
    have b1 : execSeq [wordBytes (movzX x2 1 0)] m5 = some m6 := by
      simp [execSeq, h2]
    have b2 : execSeq [wordBytes (movzX x2 1 0), wordBytes (movzX x8 64 0)] m5 =
        some m7 := by
      have h := execSeq_snoc (chunks := [wordBytes (movzX x2 1 0)])
        (bs := wordBytes (movzX x8 64 0)) (m := m5) (m' := m6) (m'' := m7) b1 h3
      simpa using h
    have b3 : execSeq [wordBytes (movzX x2 1 0), wordBytes (movzX x8 64 0),
        wordBytes (svc 0)] m5 = some m8 := by
      have h := execSeq_snoc (chunks := [wordBytes (movzX x2 1 0),
          wordBytes (movzX x8 64 0)]) (bs := wordBytes (svc 0))
        (m := m5) (m' := m7) (m'' := m8) b2 h4
      simpa using h
    have b4 : execSeq [wordBytes (movzX x2 1 0), wordBytes (movzX x8 64 0),
        wordBytes (svc 0), wordBytes (movzX x0 0 0)] m5 = some m9 := by
      have h := execSeq_snoc (chunks := [wordBytes (movzX x2 1 0),
          wordBytes (movzX x8 64 0), wordBytes (svc 0)])
        (bs := wordBytes (movzX x0 0 0)) (m := m5) (m' := m8) (m'' := m9) b3 h5
      simpa using h
    have hrest : execSeq [wordBytes (movzX x2 1 0), wordBytes (movzX x8 64 0),
        wordBytes (svc 0), wordBytes (movzX x0 0 0),
        storeSlot stack.length x0] m5 = some m10 := by
      have h := execSeq_snoc (chunks := [wordBytes (movzX x2 1 0),
          wordBytes (movzX x8 64 0), wordBytes (svc 0),
          wordBytes (movzX x0 0 0)]) (bs := storeSlot stack.length x0)
        (m := m5) (m' := m9) (m'' := m10) b4 h6
      simpa using h
    have h := execSeq_append hA hrest
    simpa [List.append_assoc] using h
  have hmem10 : m10.mem = write64 m.mem (slotAddr stack.length) (valBits v) := by
    have hx0v : getReg m9.regs x0 = valBits v := by rw [hx0_9, ← hbits]
    have hm9 : m9.mem = m.mem := hmem9m
    change write64 m9.mem (slotAddr stack.length) (getReg m9.regs x0) =
      write64 m.mem (slotAddr stack.length) (valBits v)
    rw [hm9, hx0v]
  have hr19_10 : getReg m10.regs x19 = arenaRegBits := hr19_9
  have hr20_10 : getReg m10.regs x20 = globalRegBits := hr20_9
  have hr21_10 : getReg m10.regs x21 = slotRegBits := hr21_9
  have hpc10 : m10.pc = codeBase + (codeOff + 40) := by
    have hpc0 := frame_hpc hframe
    have h10 : m10.pc = m.pc + 40 := by
      show m9.pc + 4 = m.pc + 40
      rw [hpc9m]
    rw [h10, hpc0]; omega
  have hfr : FrameRelated P codeBase (codeOff + 40) sp m10 (v :: stack) locals globals := by
    refine ⟨hr19_10, hr20_10, hr21_10, hpc10, ?_, ?_, ?_, ?_, ?_, ?_⟩
    · rw [hmem10]
      exact LocalsOn.write_slot (frame_hlocals hframe) (frame_hlocalLen hframe)
    · rw [hmem10]
      exact GlobalsOn.write_slot (frame_hglobals hframe) (frame_hglobalLen hframe) (by omega)
    · rw [hmem10]
      exact StackOn.push (frame_hstack hframe)
    · exact frame_hlocalLen hframe
    · exact frame_hglobalLen hframe
    · simp only [List.length_cons]; omega
  refine ⟨m10, hexec, ?_, hsys9.symm, hx0_9, hmem10⟩
  rw [hlen]
  exact hfr


theorem stepWord_orrReg_x5 (m : Machine) :
    stepWord (orrRegX x5 x5 x6) m =
      some { m with
        regs := setReg m.regs x5 (getReg m.regs x5 ||| getReg m.regs x6)
        pc := m.pc + 4 } := by
  have h := stepWord_orrReg x5 x5 x6 m (by decide)
  simpa using h

def signedDivTrap (a b : U64) : Bool :=
  decide (b.toNat = 0) ||
    (decide (a = int64MinBits) && decide (b = int64NegOneBits))

theorem signedDivTrap_eq (a b : U64) :
    signedDivTrap a b = true ↔
      b.toNat = 0 ∨ (a = int64MinBits ∧ b = int64NegOneBits) := by
  unfold signedDivTrap
  simp only [Bool.or_eq_true, Bool.and_eq_true, decide_eq_true_eq]

theorem decide_eq_zero_bit (b : U64) :
    decide (b = 0#64) = decide (b.toNat = 0) := by
  by_cases h : b.toNat = 0
  · have hb : b = 0#64 := by
      apply BitVec.eq_of_toNat_eq
      simpa using h
    simp [h, hb]
  · have hb : b ≠ 0#64 := by
      intro hb; apply h; rw [hb]; rfl
    simp [h, hb]

theorem exec_sdiv_guard
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (haddr : m.pc + 128 < 18446744073709551616) :
    (signedDivTrap a b = true ∧
      execSeq (sdivGuardChunks stack.length) m = none) ∨
    (signedDivTrap a b = false ∧
      ∃ m_j, execSeq (sdivGuardPrefixChunks stack.length) m = some m_j ∧
        m_j.pc = m.pc + 84 ∧
        m_j.mem = m.mem ∧
        getReg m_j.regs x0 = a ∧ getReg m_j.regs x1 = b ∧
        getReg m_j.regs x19 = arenaRegBits ∧
        getReg m_j.regs x20 = globalRegBits ∧
        getReg m_j.regs x21 = slotRegBits) := by
  obtain ⟨m2, hload, hmem2, hpc2, hx0, hx1, hr19, hr20, hr21, hfl, hsy⟩ :=
    exec_load_two hframe hstackEq
  have hx0_2 : getReg m2.regs x0 = a := hx0
  have hx1_2 : getReg m2.regs x1 = b := hx1
  -- Segment A: subs x1,0 ; cset x5 eq
  let m4 : Machine := { m2 with
    regs := setReg m2.regs x5
      (if evalCond .eq (subNZCV (getReg m2.regs x1) 0#64) then 1#64 else 0#64),
    flags := subNZCV (getReg m2.regs x1) 0#64, pc := m2.pc + 8 }
  have hA : execSeq [wordBytes (subsRegX xzr x1 xzr), wordBytes (csetX x5 .eq)] m2 =
      some m4 := by
    simp [execSeq, stepBytes_wordBytes_eq_stepWord, stepWord_subsReg,
      stepWord_cset, getReg_xzr, setReg_xzr, m4]
  have hx5_4 : getReg m4.regs x5 =
      (if decide (b = 0#64) then 1#64 else 0#64) := by
    have h := getReg_setReg_same m2.regs x5
      (if evalCond .eq (subNZCV (getReg m2.regs x1) 0#64) then 1#64 else 0#64)
      (by decide)
    change getReg m4.regs x5 = _
    rw [show getReg m4.regs x5 = _ from h]
    rw [evalCond_eq_subNZCV, hx1_2]
  have hx0_4 : getReg m4.regs x0 = a := by
    change getReg (setReg m2.regs x5 _) x0 = _
    rw [getReg_setReg_ne _ x5 x0 _ (by decide)]
    exact hx0_2
  have hx1_4 : getReg m4.regs x1 = b := by
    change getReg (setReg m2.regs x5 _) x1 = _
    rw [getReg_setReg_ne _ x5 x1 _ (by decide)]
    exact hx1_2
  have hr19_4 : getReg m4.regs x19 = arenaRegBits := by
    change getReg (setReg m2.regs x5 _) x19 = _
    rw [getReg_setReg_ne _ x5 x19 _ (by decide)]; exact hr19
  have hr20_4 : getReg m4.regs x20 = globalRegBits := by
    change getReg (setReg m2.regs x5 _) x20 = _
    rw [getReg_setReg_ne _ x5 x20 _ (by decide)]; exact hr20
  have hr21_4 : getReg m4.regs x21 = slotRegBits := by
    change getReg (setReg m2.regs x5 _) x21 = _
    rw [getReg_setReg_ne _ x5 x21 _ (by decide)]; exact hr21
  -- Segment B: mov64 x3 min
  obtain ⟨m8, hB, hmem8, hpc8raw, hx3_8, hfl8, hsys8, hsp8, hoth8⟩ :=
    step_mov64 x3 int64MinBits m4 (by decide)
  have hx0_8 : getReg m8.regs x0 = a := by rw [hoth8 x0 (by decide)]; exact hx0_4
  have hx1_8 : getReg m8.regs x1 = b := by rw [hoth8 x1 (by decide)]; exact hx1_4
  have hx5_8 : getReg m8.regs x5 =
      (if decide (b = 0#64) then 1#64 else 0#64) := by
    rw [hoth8 x5 (by decide)]; exact hx5_4
  have hr19_8 : getReg m8.regs x19 = arenaRegBits := by
    rw [hoth8 x19 (by decide)]; exact hr19_4
  have hr20_8 : getReg m8.regs x20 = globalRegBits := by
    rw [hoth8 x20 (by decide)]; exact hr20_4
  have hr21_8 : getReg m8.regs x21 = slotRegBits := by
    rw [hoth8 x21 (by decide)]; exact hr21_4
  -- Segment C: subs x0,x3 ; cset x6 eq
  let m10 : Machine := { m8 with
    regs := setReg m8.regs x6
      (if evalCond .eq (subNZCV (getReg m8.regs x0) (getReg m8.regs x3))
        then 1#64 else 0#64),
    flags := subNZCV (getReg m8.regs x0) (getReg m8.regs x3),
    pc := m8.pc + 8 }
  have hC : execSeq [wordBytes (subsRegX xzr x0 x3), wordBytes (csetX x6 .eq)] m8 =
      some m10 := by
    simp [execSeq, stepBytes_wordBytes_eq_stepWord, stepWord_subsReg,
      stepWord_cset, getReg_xzr, setReg_xzr, m10]
  have hx6_10 : getReg m10.regs x6 =
      (if decide (a = int64MinBits) then 1#64 else 0#64) := by
    have h := getReg_setReg_same m8.regs x6
      (if evalCond .eq (subNZCV (getReg m8.regs x0) (getReg m8.regs x3))
        then 1#64 else 0#64) (by decide)
    change getReg m10.regs x6 = _
    rw [show getReg m10.regs x6 = _ from h]
    rw [evalCond_eq_subNZCV, hx0_8, hx3_8]
  have hx0_10 : getReg m10.regs x0 = a := by
    change getReg (setReg m8.regs x6 _) x0 = _
    rw [getReg_setReg_ne _ x6 x0 _ (by decide)]; exact hx0_8
  have hx1_10 : getReg m10.regs x1 = b := by
    change getReg (setReg m8.regs x6 _) x1 = _
    rw [getReg_setReg_ne _ x6 x1 _ (by decide)]; exact hx1_8
  have hx5_10 : getReg m10.regs x5 =
      (if decide (b = 0#64) then 1#64 else 0#64) := by
    change getReg (setReg m8.regs x6 _) x5 = _
    rw [getReg_setReg_ne _ x6 x5 _ (by decide)]; exact hx5_8
  have hr19_10 : getReg m10.regs x19 = arenaRegBits := by
    change getReg (setReg m8.regs x6 _) x19 = _
    rw [getReg_setReg_ne _ x6 x19 _ (by decide)]; exact hr19_8
  have hr20_10 : getReg m10.regs x20 = globalRegBits := by
    change getReg (setReg m8.regs x6 _) x20 = _
    rw [getReg_setReg_ne _ x6 x20 _ (by decide)]; exact hr20_8
  have hr21_10 : getReg m10.regs x21 = slotRegBits := by
    change getReg (setReg m8.regs x6 _) x21 = _
    rw [getReg_setReg_ne _ x6 x21 _ (by decide)]; exact hr21_8
  -- Segment D: mov64 x4 -1
  obtain ⟨m14, hD, hmem14, hpc14raw, hx4_14, hfl14, hsys14, hsp14, hoth14⟩ :=
    step_mov64 x4 int64NegOneBits m10 (by decide)
  have hx0_14 : getReg m14.regs x0 = a := by rw [hoth14 x0 (by decide)]; exact hx0_10
  have hx1_14 : getReg m14.regs x1 = b := by rw [hoth14 x1 (by decide)]; exact hx1_10
  have hx5_14 : getReg m14.regs x5 =
      (if decide (b = 0#64) then 1#64 else 0#64) := by
    rw [hoth14 x5 (by decide)]; exact hx5_10
  have hx6_14 : getReg m14.regs x6 =
      (if decide (a = int64MinBits) then 1#64 else 0#64) := by
    rw [hoth14 x6 (by decide)]; exact hx6_10
  have hr19_14 : getReg m14.regs x19 = arenaRegBits := by
    rw [hoth14 x19 (by decide)]; exact hr19_10
  have hr20_14 : getReg m14.regs x20 = globalRegBits := by
    rw [hoth14 x20 (by decide)]; exact hr20_10
  have hr21_14 : getReg m14.regs x21 = slotRegBits := by
    rw [hoth14 x21 (by decide)]; exact hr21_10
  -- Segment E: subs x1,x4 ; cset x7 eq
  let m16 : Machine := { m14 with
    regs := setReg m14.regs x7
      (if evalCond .eq (subNZCV (getReg m14.regs x1) (getReg m14.regs x4))
        then 1#64 else 0#64),
    flags := subNZCV (getReg m14.regs x1) (getReg m14.regs x4),
    pc := m14.pc + 8 }
  have hE : execSeq [wordBytes (subsRegX xzr x1 x4), wordBytes (csetX x7 .eq)] m14 =
      some m16 := by
    simp [execSeq, stepBytes_wordBytes_eq_stepWord, stepWord_subsReg,
      stepWord_cset, getReg_xzr, setReg_xzr, m16]
  have hx7_16 : getReg m16.regs x7 =
      (if decide (b = int64NegOneBits) then 1#64 else 0#64) := by
    have h := getReg_setReg_same m14.regs x7
      (if evalCond .eq (subNZCV (getReg m14.regs x1) (getReg m14.regs x4))
        then 1#64 else 0#64) (by decide)
    change getReg m16.regs x7 = _
    rw [show getReg m16.regs x7 = _ from h]
    rw [evalCond_eq_subNZCV, hx1_14, hx4_14]
  have hx0_16 : getReg m16.regs x0 = a := by
    change getReg (setReg m14.regs x7 _) x0 = _
    rw [getReg_setReg_ne _ x7 x0 _ (by decide)]; exact hx0_14
  have hx1_16 : getReg m16.regs x1 = b := by
    change getReg (setReg m14.regs x7 _) x1 = _
    rw [getReg_setReg_ne _ x7 x1 _ (by decide)]; exact hx1_14
  have hx5_16 : getReg m16.regs x5 =
      (if decide (b = 0#64) then 1#64 else 0#64) := by
    change getReg (setReg m14.regs x7 _) x5 = _
    rw [getReg_setReg_ne _ x7 x5 _ (by decide)]; exact hx5_14
  have hx6_16 : getReg m16.regs x6 =
      (if decide (a = int64MinBits) then 1#64 else 0#64) := by
    change getReg (setReg m14.regs x7 _) x6 = _
    rw [getReg_setReg_ne _ x7 x6 _ (by decide)]; exact hx6_14
  have hr19_16 : getReg m16.regs x19 = arenaRegBits := by
    change getReg (setReg m14.regs x7 _) x19 = _
    rw [getReg_setReg_ne _ x7 x19 _ (by decide)]; exact hr19_14
  have hr20_16 : getReg m16.regs x20 = globalRegBits := by
    change getReg (setReg m14.regs x7 _) x20 = _
    rw [getReg_setReg_ne _ x7 x20 _ (by decide)]; exact hr20_14
  have hr21_16 : getReg m16.regs x21 = slotRegBits := by
    change getReg (setReg m14.regs x7 _) x21 = _
    rw [getReg_setReg_ne _ x7 x21 _ (by decide)]; exact hr21_14
  -- Segment F: and ; orr
  let m17 : Machine := { m16 with
    regs := setReg m16.regs x6 (getReg m16.regs x6 &&& getReg m16.regs x7),
    pc := m16.pc + 4 }
  have hF : execSeq [wordBytes (andRegX x6 x6 x7)] m16 = some m17 := by
    simp [execSeq, stepBytes_wordBytes_eq_stepWord, stepWord_andReg, m17]
  let m18 : Machine := { m17 with
    regs := setReg m17.regs x5 (getReg m17.regs x5 ||| getReg m17.regs x6),
    pc := m17.pc + 4 }
  have hG : execSeq [wordBytes (orrRegX x5 x5 x6)] m17 = some m18 := by
    simp [execSeq, stepBytes_wordBytes_eq_stepWord, stepWord_orrReg_x5, m18]
  have hx6_17 : getReg m17.regs x6 =
      (if (decide (a = int64MinBits) && decide (b = int64NegOneBits))
        then 1#64 else 0#64) := by
    have h := getReg_setReg_same m16.regs x6
      (getReg m16.regs x6 &&& getReg m16.regs x7) (by decide)
    change getReg m17.regs x6 = _
    rw [show getReg m17.regs x6 = _ from h]
    rw [hx6_16, hx7_16, bit_and_bool]
  have hx5_17 : getReg m17.regs x5 =
      (if decide (b = 0#64) then 1#64 else 0#64) := by
    change getReg (setReg m16.regs x6 _) x5 = _
    rw [getReg_setReg_ne _ x6 x5 _ (by decide)]; exact hx5_16
  have hx0_17 : getReg m17.regs x0 = a := by
    change getReg (setReg m16.regs x6 _) x0 = _
    rw [getReg_setReg_ne _ x6 x0 _ (by decide)]; exact hx0_16
  have hx1_17 : getReg m17.regs x1 = b := by
    change getReg (setReg m16.regs x6 _) x1 = _
    rw [getReg_setReg_ne _ x6 x1 _ (by decide)]; exact hx1_16
  have hr19_17 : getReg m17.regs x19 = arenaRegBits := by
    change getReg (setReg m16.regs x6 _) x19 = _
    rw [getReg_setReg_ne _ x6 x19 _ (by decide)]; exact hr19_16
  have hr20_17 : getReg m17.regs x20 = globalRegBits := by
    change getReg (setReg m16.regs x6 _) x20 = _
    rw [getReg_setReg_ne _ x6 x20 _ (by decide)]; exact hr20_16
  have hr21_17 : getReg m17.regs x21 = slotRegBits := by
    change getReg (setReg m16.regs x6 _) x21 = _
    rw [getReg_setReg_ne _ x6 x21 _ (by decide)]; exact hr21_16
  have hx5_18 : getReg m18.regs x5 =
      (if signedDivTrap a b then 1#64 else 0#64) := by
    have h := getReg_setReg_same m17.regs x5
      (getReg m17.regs x5 ||| getReg m17.regs x6) (by decide)
    change getReg m18.regs x5 = _
    rw [show getReg m18.regs x5 = _ from h]
    rw [hx5_17, hx6_17, bit_or_bool]
    unfold signedDivTrap
    rw [decide_eq_zero_bit]
  have hx0_18 : getReg m18.regs x0 = a := by
    change getReg (setReg m17.regs x5 _) x0 = _
    rw [getReg_setReg_ne _ x5 x0 _ (by decide)]; exact hx0_17
  have hx1_18 : getReg m18.regs x1 = b := by
    change getReg (setReg m17.regs x5 _) x1 = _
    rw [getReg_setReg_ne _ x5 x1 _ (by decide)]; exact hx1_17
  have hr19_18 : getReg m18.regs x19 = arenaRegBits := by
    change getReg (setReg m17.regs x5 _) x19 = _
    rw [getReg_setReg_ne _ x5 x19 _ (by decide)]; exact hr19_17
  have hr20_18 : getReg m18.regs x20 = globalRegBits := by
    change getReg (setReg m17.regs x5 _) x20 = _
    rw [getReg_setReg_ne _ x5 x20 _ (by decide)]; exact hr20_17
  have hr21_18 : getReg m18.regs x21 = slotRegBits := by
    change getReg (setReg m17.regs x5 _) x21 = _
    rw [getReg_setReg_ne _ x5 x21 _ (by decide)]; exact hr21_17
  -- Segment H: subs xzr, x5, xzr
  let m19 : Machine := { m18 with
    regs := setReg m18.regs xzr (getReg m18.regs x5 - getReg m18.regs xzr),
    flags := subNZCV (getReg m18.regs x5) 0#64, pc := m18.pc + 4 }
  have hH : execSeq [wordBytes (subsRegX xzr x5 xzr)] m18 = some m19 := by
    simp [execSeq, stepBytes_wordBytes_eq_stepWord, stepWord_subsReg,
      getReg_xzr, setReg_xzr, m19]
  -- pc bookkeeping
  have hpc4 : m4.pc = m.pc + 16 := by
    show m2.pc + 8 = m.pc + 16; rw [hpc2]
  have hpc8' : m8.pc = m.pc + 32 := by
    rw [hpc8raw, hpc4]
  have hpc10 : m10.pc = m.pc + 40 := by
    show m8.pc + 8 = m.pc + 40; rw [hpc8']
  have hpc14' : m14.pc = m.pc + 56 := by
    rw [hpc14raw, hpc10]
  have hpc16 : m16.pc = m.pc + 64 := by
    show m14.pc + 8 = m.pc + 64; rw [hpc14']
  have hpc17 : m17.pc = m.pc + 68 := by
    show m16.pc + 4 = m.pc + 68; rw [hpc16]
  have hpc18 : m18.pc = m.pc + 72 := by
    show m17.pc + 4 = m.pc + 72; rw [hpc17]
  have hpc19 : m19.pc = m.pc + 76 := by
    show m18.pc + 4 = m.pc + 76; rw [hpc18]
  -- combine pre-branch prefix
  have hAB : execSeq ([wordBytes (subsRegX xzr x1 xzr), wordBytes (csetX x5 .eq)]
      ++ (mov64Words x3 int64MinBits).map wordBytes) m2 = some m8 := by
    have h0 : execSeq [wordBytes (subsRegX xzr x1 xzr), wordBytes (csetX x5 .eq)] m2 =
        some m4 := hA
    exact execSeq_append h0 hB
  have hABC : execSeq ([wordBytes (subsRegX xzr x1 xzr), wordBytes (csetX x5 .eq)]
      ++ (mov64Words x3 int64MinBits).map wordBytes
      ++ [wordBytes (subsRegX xzr x0 x3), wordBytes (csetX x6 .eq)]) m2 = some m10 := by
    have h := execSeq_append hAB hC
    simpa [List.append_assoc] using h
  have hABCD : execSeq ([wordBytes (subsRegX xzr x1 xzr), wordBytes (csetX x5 .eq)]
      ++ (mov64Words x3 int64MinBits).map wordBytes
      ++ [wordBytes (subsRegX xzr x0 x3), wordBytes (csetX x6 .eq)]
      ++ (mov64Words x4 int64NegOneBits).map wordBytes) m2 = some m14 := by
    have h0 := execSeq_append hABC hD
    simpa [List.append_assoc] using h0
  have hABCDE : execSeq ([wordBytes (subsRegX xzr x1 xzr), wordBytes (csetX x5 .eq)]
      ++ (mov64Words x3 int64MinBits).map wordBytes
      ++ [wordBytes (subsRegX xzr x0 x3), wordBytes (csetX x6 .eq)]
      ++ (mov64Words x4 int64NegOneBits).map wordBytes
      ++ [wordBytes (subsRegX xzr x1 x4), wordBytes (csetX x7 .eq)]) m2 = some m16 := by
    have h0 := execSeq_append hABCD hE
    simpa [List.append_assoc] using h0
  have hABCDEF : execSeq ([wordBytes (subsRegX xzr x1 xzr), wordBytes (csetX x5 .eq)]
      ++ (mov64Words x3 int64MinBits).map wordBytes
      ++ [wordBytes (subsRegX xzr x0 x3), wordBytes (csetX x6 .eq)]
      ++ (mov64Words x4 int64NegOneBits).map wordBytes
      ++ [wordBytes (subsRegX xzr x1 x4), wordBytes (csetX x7 .eq),
          wordBytes (andRegX x6 x6 x7),
          wordBytes (orrRegX x5 x5 x6),
          wordBytes (subsRegX xzr x5 xzr)]) m2 = some m19 := by
    have h1 := execSeq_append hABCDE hF
    have h2 := execSeq_append h1 hG
    have h3 := execSeq_append h2 hH
    simpa [List.append_assoc] using h3
  -- pre-branch chunks
  let preChunks : List Bytes :=
      [wordBytes (subsRegX xzr x1 xzr), wordBytes (csetX x5 .eq)]
      ++ (mov64Words x3 int64MinBits).map wordBytes
      ++ [wordBytes (subsRegX xzr x0 x3), wordBytes (csetX x6 .eq)]
      ++ (mov64Words x4 int64NegOneBits).map wordBytes
      ++ [wordBytes (subsRegX xzr x1 x4), wordBytes (csetX x7 .eq),
          wordBytes (andRegX x6 x6 x7),
          wordBytes (orrRegX x5 x5 x6),
          wordBytes (subsRegX xzr x5 xzr)]
  have hpre19 : execSeq preChunks m2 = some m19 := hABCDEF
  have hprefix19 : execSeq ([loadSlot x0 (stack.length - 2),
      loadSlot x1 (stack.length - 1)] ++ preChunks) m = some m19 :=
    execSeq_append hload hpre19
  have hprefixDefine : sdivGuardPrefixChunks stack.length =
      [loadSlot x0 (stack.length - 2), loadSlot x1 (stack.length - 1)] ++ preChunks
        ++ [wordBytes (bCondRel .eq 4)] := by
    simp [sdivGuardPrefixChunks, sdivGuardPrefixWords, preChunks,
      loadSlot, List.map_append, List.append_assoc]
  -- branch step
  have hstepJ : stepBytes (wordBytes (bCondRel .eq 4)) m19 =
      some { m19 with
        pc := if evalCond .eq m19.flags then
          branchTarget m19.pc 19 ((bCondRel .eq 4 / 32) % 524288)
        else m19.pc + 4 } := by
    have h := stepWord_bCond .eq 4 m19
    simpa [stepWord] using h
  have hcond19 : evalCond .eq m19.flags = !signedDivTrap a b := by
    have hf : m19.flags = subNZCV (if signedDivTrap a b then 1#64 else 0#64) 0#64 := by
      simp [m19, hx5_18]
    rw [hf, evalCond_eq_subNZCV]
    cases signedDivTrap a b <;> decide
  have hbase19 : getReg m19.regs x0 = a ∧ getReg m19.regs x1 = b ∧
      getReg m19.regs x19 = arenaRegBits ∧ getReg m19.regs x20 = globalRegBits ∧
      getReg m19.regs x21 = slotRegBits := by
    refine ⟨?_, ?_, ?_, ?_, ?_⟩
    · simpa [m19] using hx0_18
    · simpa [m19] using hx1_18
    · simpa [m19] using hr19_18
    · simpa [m19] using hr20_18
    · simpa [m19] using hr21_18
  have hm4 : m4.mem = m.mem := by
    rw [show m4.mem = m2.mem from rfl, hmem2]
  have hm8 : m8.mem = m.mem := hmem8.trans hm4
  have hm10 : m10.mem = m.mem := hm8
  have hm14 : m14.mem = m.mem := hmem14.trans hm10
  have hm16 : m16.mem = m.mem := hm14
  have hm17 : m17.mem = m.mem := hm16
  have hm18 : m18.mem = m.mem := hm17
  have hmem19 : m19.mem = m.mem := hm18
  cases htrap : signedDivTrap a b with
  | true =>
    left
    refine ⟨rfl, ?_⟩
    have hc : evalCond .eq m19.flags = false := by rw [hcond19, htrap]; rfl
    let mt : Machine := { m19 with pc := m19.pc + 4 }
    have hj : stepBytes (wordBytes (bCondRel .eq 4)) m19 = some mt := by
      simpa [mt, hc] using hstepJ
    have hprefix : execSeq (sdivGuardPrefixChunks stack.length) m = some mt := by
      rw [hprefixDefine]
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1)] ++ preChunks)
        (bs := wordBytes (bCondRel .eq 4)) (m := m) (m' := m19) (m'' := mt)
        hprefix19 hj
      simpa [List.append_assoc] using h
    have hudf : stepBytes (wordBytes udf) mt = none := stepBytes_udf_word mt
    have hchunks : sdivGuardChunks stack.length =
        sdivGuardPrefixChunks stack.length ++ [wordBytes udf] := by
      simp [sdivGuardChunks, sdivGuardWords, sdivGuardPrefixChunks,
        List.map_append]
    rw [hchunks]
    exact execSeq_snoc_none hprefix hudf
  | false =>
    right
    refine ⟨rfl, ?_⟩
    have hc : evalCond .eq m19.flags = true := by rw [hcond19, htrap]; rfl
    have hbound : m19.pc + 8 < 18446744073709551616 := by rw [hpc19]; omega
    have htarget : branchTarget m19.pc 19 ((bCondRel .eq 4 / 32) % 524288) =
        m19.pc + 8 := branchTarget_bCond4 .eq m19.pc hbound
    let mj : Machine := { m19 with pc := m19.pc + 8 }
    have hj : stepBytes (wordBytes (bCondRel .eq 4)) m19 = some mj := by
      simpa [mj, hc, htarget] using hstepJ
    have hprefix : execSeq (sdivGuardPrefixChunks stack.length) m = some mj := by
      rw [hprefixDefine]
      have h := execSeq_snoc (chunks := [loadSlot x0 (stack.length - 2),
          loadSlot x1 (stack.length - 1)] ++ preChunks)
        (bs := wordBytes (bCondRel .eq 4)) (m := m) (m' := m19) (m'' := mj)
        hprefix19 hj
      simpa [List.append_assoc] using h
    have hpcj : mj.pc = m.pc + 84 := by
      show m19.pc + 8 = m.pc + 84; rw [hpc19]
    refine ⟨mj, hprefix, hpcj, ?_, ?_, ?_, ?_, ?_, ?_⟩
    · simpa [mj] using hmem19
    · simpa [mj] using hbase19.1
    · simpa [mj] using hbase19.2.1
    · simpa [mj] using hbase19.2.2.1
    · simpa [mj] using hbase19.2.2.2.1
    · simpa [mj] using hbase19.2.2.2.2


theorem lower_div_i64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (haddr : m.pc + 128 < 18446744073709551616) :
    ((b.toNat = 0 ∨
      (a = BitVec.ofNat 64 9223372036854775808 ∧
        b = BitVec.ofNat 64 18446744073709551615)) ∧
      execSeq (sdivGuardChunks stack.length ++
        [wordBytes (sdivX x2 x0 x1), storeSlot (stack.length - 2) x2]) m = none) ∨
    ((b.toNat ≠ 0 ∧
      ¬ (a = BitVec.ofNat 64 9223372036854775808 ∧
        b = BitVec.ofNat 64 18446744073709551615)) ∧
      ∃ m', execSeq (sdivGuardPrefixChunks stack.length ++
          [wordBytes (sdivX x2 x0 x1), storeSlot (stack.length - 2) x2]) m =
            some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .div .i64)).length)
          sp m' (.i64 (BitVec.ofInt 64
            (intTruncDiv a.toInt b.toInt)) :: rest) locals globals) := by
  have hlen : (lowerInstr 0 stack.length (.binary .div .i64)).length = 92 := by
    simp [lowerInstr, lowerWords, sdivGuardWords, sdivGuardPrefixWords,
      mov64Words, flatMap_wordBytes_length, wordBytes_length]
  rcases exec_sdiv_guard (P := P) (codeBase := codeBase) (codeOff := codeOff)
    (sp := sp) (m := m) (stack := stack) (locals := locals) (globals := globals)
    (b := b) (a := a) (rest := rest) hframe hstackEq haddr with ⟨htrap, hnone⟩ | ⟨hnt, mj, hguard, hpcj, hmemj, hx0j, hx1j, hr19j, hr20j, hr21j⟩
  · left
    have ht := (signedDivTrap_eq a b).mp htrap
    refine ⟨ht, ?_⟩
    have hfull := execSeq_append_none (xs := sdivGuardChunks stack.length)
      (ys := [wordBytes (sdivX x2 x0 x1), storeSlot (stack.length - 2) x2])
      (m := m) hnone
    simpa using hfull
  · right
    have hnt' : ¬ (b.toNat = 0 ∨
        (a = BitVec.ofNat 64 9223372036854775808 ∧
          b = BitVec.ofNat 64 18446744073709551615)) := by
      intro h
      have ht := (signedDivTrap_eq a b).mpr h
      rw [hnt] at ht
      exact Bool.false_ne_true ht
    refine ⟨⟨fun hb => hnt' (Or.inl hb), fun h => hnt' (Or.inr h)⟩, ?_⟩
    -- sdiv step
    let mS : Machine := { mj with
      regs := setReg mj.regs x2
        (BitVec.ofInt 64
          (intTruncDiv (getReg mj.regs x0).toInt (getReg mj.regs x1).toInt)),
      pc := mj.pc + 4 }
    have hS : stepBytes (wordBytes (sdivX x2 x0 x1)) mj = some mS := by
      have h := stepWord_sdiv x2 x0 x1 mj
      simpa [stepWord, mS] using h
    have hSexec : execSeq (sdivGuardPrefixChunks stack.length ++
        [wordBytes (sdivX x2 x0 x1)]) m = some mS := by
      have h := execSeq_snoc (chunks := sdivGuardPrefixChunks stack.length)
        (bs := wordBytes (sdivX x2 x0 x1)) (m := m) (m' := mj) (m'' := mS)
        hguard hS
      simpa using h
    have hx0S : getReg mS.regs x0 = a := by
      rw [show getReg mS.regs x0 = getReg mj.regs x0 from by
        simpa [mS] using getReg_setReg_ne mj.regs x2 x0 _ (by decide)]
      exact hx0j
    have hx1S : getReg mS.regs x1 = b := by
      rw [show getReg mS.regs x1 = getReg mj.regs x1 from by
        simpa [mS] using getReg_setReg_ne mj.regs x2 x1 _ (by decide)]
      exact hx1j
    have hx2S : getReg mS.regs x2 =
        BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt) := by
      rw [show getReg mS.regs x2 =
          BitVec.ofInt 64
            (intTruncDiv (getReg mj.regs x0).toInt (getReg mj.regs x1).toInt) from by
        simpa [mS] using getReg_setReg_same mj.regs x2 _ (by decide)]
      rw [hx0j, hx1j]
    have hr19S : getReg mS.regs x19 = arenaRegBits := by
      rw [show getReg mS.regs x19 = getReg mj.regs x19 from by
        simpa [mS] using getReg_setReg_ne mj.regs x2 x19 _ (by decide)]
      exact hr19j
    have hr20S : getReg mS.regs x20 = globalRegBits := by
      rw [show getReg mS.regs x20 = getReg mj.regs x20 from by
        simpa [mS] using getReg_setReg_ne mj.regs x2 x20 _ (by decide)]
      exact hr20j
    have hr21S : getReg mS.regs x21 = slotRegBits := by
      rw [show getReg mS.regs x21 = getReg mj.regs x21 from by
        simpa [mS] using getReg_setReg_ne mj.regs x2 x21 _ (by decide)]
      exact hr21j
    have hmemS : mS.mem = m.mem := by simpa [mS] using hmemj
    have hpcS : mS.pc = m.pc + 88 := by
      show mj.pc + 4 = m.pc + 88; rw [hpcj]
    have hslen := frame_hstackLen hframe
    have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
    have hd : stack.length - 2 < 4096 := by omega
    have hstore := step_storeSlot (stack.length - 2) x2 mS hr21S hd
    let m' : Machine := { mS with
      mem := write64 mS.mem (slotAddr (stack.length - 2)) (getReg mS.regs x2),
      pc := mS.pc + 4 }
    have hstore' : stepBytes (storeSlot (stack.length - 2) x2) mS = some m' := by
      simpa [storeSlot, m'] using hstore
    have hexec : execSeq (sdivGuardPrefixChunks stack.length ++
        [wordBytes (sdivX x2 x0 x1), storeSlot (stack.length - 2) x2]) m =
        some m' := by
      have h := execSeq_snoc (chunks := sdivGuardPrefixChunks stack.length ++
          [wordBytes (sdivX x2 x0 x1)]) (bs := storeSlot (stack.length - 2) x2)
        (m := m) (m' := mS) (m'' := m') hSexec hstore'
      simpa using h
    have hmem' : m'.mem = write64 m.mem
        (slotAddr ((.i64 b :: .i64 a :: rest).length - 2))
        (valBits (.i64 (BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt)))) := by
      have hlenEq : (.i64 b :: .i64 a :: rest).length = stack.length := by rw [hstackEq]
      rw [hlenEq]
      have hx2v : getReg mS.regs x2 =
          valBits (.i64 (BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt))) := hx2S
      change write64 mS.mem (slotAddr (stack.length - 2)) (getReg mS.regs x2) =
        write64 m.mem (slotAddr (stack.length - 2))
          (valBits (.i64 (BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt))))
      rw [hmemS, hx2v]
    have hr19' : getReg m'.regs x19 = arenaRegBits := hr19S
    have hr20' : getReg m'.regs x20 = globalRegBits := hr20S
    have hr21' : getReg m'.regs x21 = slotRegBits := hr21S
    have hpc' : m'.pc = codeBase + (codeOff + 92) := by
      have hpc0 := frame_hpc hframe
      have hp1 : m'.pc = m.pc + 92 := by
        show mS.pc + 4 = m.pc + 92; rw [hpcS]
      rw [hp1, hpc0]; omega
    refine ⟨m', hexec, ?_⟩
    rw [hlen]
    exact frame_binary_finish (P := P) (codeBase := codeBase)
      (codeOff := codeOff) (newOff := codeOff + 92)
      (m0 := m) (m2 := m') (b := .i64 b) (a := .i64 a)
      (res := .i64 (BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt))) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem' hr19' hr20' hr21' hpc'


theorem lower_mod_i64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (haddr : m.pc + 128 < 18446744073709551616) :
    ((b.toNat = 0 ∨
      (a = BitVec.ofNat 64 9223372036854775808 ∧
        b = BitVec.ofNat 64 18446744073709551615)) ∧
      execSeq (sdivGuardChunks stack.length ++
        [wordBytes (sdivX x2 x0 x1), wordBytes (msubX x2 x2 x1 x0),
         storeSlot (stack.length - 2) x2]) m = none) ∨
    ((b.toNat ≠ 0 ∧
      ¬ (a = BitVec.ofNat 64 9223372036854775808 ∧
        b = BitVec.ofNat 64 18446744073709551615)) ∧
      ∃ m', execSeq (sdivGuardPrefixChunks stack.length ++
          [wordBytes (sdivX x2 x0 x1), wordBytes (msubX x2 x2 x1 x0),
           storeSlot (stack.length - 2) x2]) m = some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .mod .i64)).length)
          sp m' (.i64 (signedTruncRemVal a b) :: rest) locals globals) := by
  have hlen : (lowerInstr 0 stack.length (.binary .mod .i64)).length = 96 := by
    simp [lowerInstr, lowerWords, sdivGuardWords, sdivGuardPrefixWords,
      mov64Words, flatMap_wordBytes_length, wordBytes_length]
  rcases exec_sdiv_guard (P := P) (codeBase := codeBase) (codeOff := codeOff)
    (sp := sp) (m := m) (stack := stack) (locals := locals) (globals := globals)
    (b := b) (a := a) (rest := rest) hframe hstackEq haddr with ⟨htrap, hnone⟩ | ⟨hnt, mj, hguard, hpcj, hmemj, hx0j, hx1j, hr19j, hr20j, hr21j⟩
  · left
    have ht := (signedDivTrap_eq a b).mp htrap
    refine ⟨ht, ?_⟩
    have hfull := execSeq_append_none (xs := sdivGuardChunks stack.length)
      (ys := [wordBytes (sdivX x2 x0 x1), wordBytes (msubX x2 x2 x1 x0),
        storeSlot (stack.length - 2) x2])
      (m := m) hnone
    simpa using hfull
  · right
    have hnt' : ¬ (b.toNat = 0 ∨
        (a = BitVec.ofNat 64 9223372036854775808 ∧
          b = BitVec.ofNat 64 18446744073709551615)) := by
      intro h
      have ht := (signedDivTrap_eq a b).mpr h
      rw [hnt] at ht
      exact Bool.false_ne_true ht
    refine ⟨⟨fun hb => hnt' (Or.inl hb), fun h => hnt' (Or.inr h)⟩, ?_⟩
    let mS : Machine := { mj with
      regs := setReg mj.regs x2
        (BitVec.ofInt 64
          (intTruncDiv (getReg mj.regs x0).toInt (getReg mj.regs x1).toInt)),
      pc := mj.pc + 4 }
    have hS : stepBytes (wordBytes (sdivX x2 x0 x1)) mj = some mS := by
      have h := stepWord_sdiv x2 x0 x1 mj
      simpa [stepWord, mS] using h
    have hSexec : execSeq (sdivGuardPrefixChunks stack.length ++
        [wordBytes (sdivX x2 x0 x1)]) m = some mS := by
      have h := execSeq_snoc (chunks := sdivGuardPrefixChunks stack.length)
        (bs := wordBytes (sdivX x2 x0 x1)) (m := m) (m' := mj) (m'' := mS)
        hguard hS
      simpa using h
    have hx0S : getReg mS.regs x0 = a := by
      rw [show getReg mS.regs x0 = getReg mj.regs x0 from by
        simpa [mS] using getReg_setReg_ne mj.regs x2 x0 _ (by decide)]
      exact hx0j
    have hx1S : getReg mS.regs x1 = b := by
      rw [show getReg mS.regs x1 = getReg mj.regs x1 from by
        simpa [mS] using getReg_setReg_ne mj.regs x2 x1 _ (by decide)]
      exact hx1j
    have hx2S : getReg mS.regs x2 = signedTruncDivVal a b := by
      rw [show getReg mS.regs x2 =
          BitVec.ofInt 64
            (intTruncDiv (getReg mj.regs x0).toInt (getReg mj.regs x1).toInt) from by
        simpa [mS] using getReg_setReg_same mj.regs x2 _ (by decide)]
      rw [hx0j, hx1j]
      rfl
    have hr21S : getReg mS.regs x21 = slotRegBits := by
      rw [show getReg mS.regs x21 = getReg mj.regs x21 from by
        simpa [mS] using getReg_setReg_ne mj.regs x2 x21 _ (by decide)]
      exact hr21j
    -- msub step
    let mR : Machine := { mS with
      regs := setReg mS.regs x2
        (getReg mS.regs x0 - getReg mS.regs x2 * getReg mS.regs x1),
      pc := mS.pc + 4 }
    have hR : stepBytes (wordBytes (msubX x2 x2 x1 x0)) mS = some mR := by
      have h := stepWord_msub x2 x2 x1 x0 mS
      simpa [stepWord, mR] using h
    have hRexec : execSeq (sdivGuardPrefixChunks stack.length ++
        [wordBytes (sdivX x2 x0 x1), wordBytes (msubX x2 x2 x1 x0)]) m = some mR := by
      have h := execSeq_snoc (chunks := sdivGuardPrefixChunks stack.length ++
          [wordBytes (sdivX x2 x0 x1)]) (bs := wordBytes (msubX x2 x2 x1 x0))
        (m := m) (m' := mS) (m'' := mR) hSexec hR
      simpa using h
    have hx0R : getReg mR.regs x0 = a := by
      rw [show getReg mR.regs x0 = getReg mS.regs x0 from by
        simpa [mR] using getReg_setReg_ne mS.regs x2 x0 _ (by decide)]
      exact hx0S
    have hx1R : getReg mR.regs x1 = b := by
      rw [show getReg mR.regs x1 = getReg mS.regs x1 from by
        simpa [mR] using getReg_setReg_ne mS.regs x2 x1 _ (by decide)]
      exact hx1S
    have hx2R : getReg mR.regs x2 = signedTruncRemVal a b := by
      have h := getReg_setReg_same mS.regs x2
        (getReg mS.regs x0 - getReg mS.regs x2 * getReg mS.regs x1) (by decide)
      change getReg mR.regs x2 = _
      rw [show getReg mR.regs x2 = _ from h]
      rw [hx0S, hx2S, hx1S]
      rfl
    have hr19R : getReg mR.regs x19 = arenaRegBits := by
      rw [show getReg mR.regs x19 = getReg mS.regs x19 from by
        simpa [mR] using getReg_setReg_ne mS.regs x2 x19 _ (by decide)]
      rw [show getReg mS.regs x19 = getReg mj.regs x19 from by
        simpa [mS] using getReg_setReg_ne mj.regs x2 x19 _ (by decide)]
      exact hr19j
    have hr20R : getReg mR.regs x20 = globalRegBits := by
      rw [show getReg mR.regs x20 = getReg mS.regs x20 from by
        simpa [mR] using getReg_setReg_ne mS.regs x2 x20 _ (by decide)]
      rw [show getReg mS.regs x20 = getReg mj.regs x20 from by
        simpa [mS] using getReg_setReg_ne mj.regs x2 x20 _ (by decide)]
      exact hr20j
    have hr21R : getReg mR.regs x21 = slotRegBits := by
      rw [show getReg mR.regs x21 = getReg mS.regs x21 from by
        simpa [mR] using getReg_setReg_ne mS.regs x2 x21 _ (by decide)]
      exact hr21S
    have hmemR : mR.mem = m.mem := by
      show mS.mem = m.mem
      exact hmemj
    have hpcR : mR.pc = m.pc + 92 := by
      show mS.pc + 4 = m.pc + 92
      show mj.pc + 4 + 4 = m.pc + 92
      rw [hpcj]
    have hslen := frame_hstackLen hframe
    have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
    have hd : stack.length - 2 < 4096 := by omega
    have hstore := step_storeSlot (stack.length - 2) x2 mR hr21R hd
    let m' : Machine := { mR with
      mem := write64 mR.mem (slotAddr (stack.length - 2)) (getReg mR.regs x2),
      pc := mR.pc + 4 }
    have hstore' : stepBytes (storeSlot (stack.length - 2) x2) mR = some m' := by
      simpa [storeSlot, m'] using hstore
    have hexec : execSeq (sdivGuardPrefixChunks stack.length ++
        [wordBytes (sdivX x2 x0 x1), wordBytes (msubX x2 x2 x1 x0),
         storeSlot (stack.length - 2) x2]) m = some m' := by
      have h := execSeq_snoc (chunks := sdivGuardPrefixChunks stack.length ++
          [wordBytes (sdivX x2 x0 x1), wordBytes (msubX x2 x2 x1 x0)])
        (bs := storeSlot (stack.length - 2) x2) (m := m) (m' := mR) (m'' := m')
        hRexec hstore'
      simpa using h
    have hmem' : m'.mem = write64 m.mem
        (slotAddr ((.i64 b :: .i64 a :: rest).length - 2))
        (valBits (.i64 (signedTruncRemVal a b))) := by
      have hlenEq : (.i64 b :: .i64 a :: rest).length = stack.length := by rw [hstackEq]
      rw [hlenEq]
      have hx2v : getReg mR.regs x2 = valBits (.i64 (signedTruncRemVal a b)) := hx2R
      change write64 mR.mem (slotAddr (stack.length - 2)) (getReg mR.regs x2) =
        write64 m.mem (slotAddr (stack.length - 2))
          (valBits (.i64 (signedTruncRemVal a b)))
      rw [hmemR, hx2v]
    have hr19' : getReg m'.regs x19 = arenaRegBits := hr19R
    have hr20' : getReg m'.regs x20 = globalRegBits := hr20R
    have hr21' : getReg m'.regs x21 = slotRegBits := hr21R
    have hpc' : m'.pc = codeBase + (codeOff + 96) := by
      have hpc0 := frame_hpc hframe
      have hp1 : m'.pc = m.pc + 96 := by
        show mR.pc + 4 = m.pc + 96; rw [hpcR]
      rw [hp1, hpc0]; omega
    refine ⟨m', hexec, ?_⟩
    rw [hlen]
    exact frame_binary_finish (P := P) (codeBase := codeBase)
      (codeOff := codeOff) (newOff := codeOff + 96)
      (m0 := m) (m2 := m') (b := .i64 b) (a := .i64 a)
      (res := .i64 (signedTruncRemVal a b)) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem' hr19' hr20' hr21' hpc'


theorem lower_add_u64_step
    {P : Program} {codeBase codeOff sp pc m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    ∃ m',
      stepInstrTrap P pc (.binary .add .u64) stack locals globals =
        some (.running (pc + 1) (.u64 (a + b) :: rest) locals globals) ∧
      execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (addRegX x2 x0 x1),
        storeSlot (stack.length - 2) x2] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .add .u64)).length)
        sp m' (.u64 (a + b) :: rest) locals globals := by
  obtain ⟨m', hexec, hfr⟩ := lower_add_u64 hframe hstackEq
  refine ⟨m', ?_, hexec, hfr⟩
  simp [stepInstrTrap, hstackEq]

theorem lower_add_i64_overflows_to_trap
    {P : Program} {codeBase codeOff sp pc m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (haddr : m.pc + 64 < 18446744073709551616)
    (hovf : signedAddOverflow a b = true) :
    stepInstrTrap P pc (.binary .add .i64) stack locals globals = some .trapped ∧
    execSeq [loadSlot x0 (stack.length - 2), loadSlot x1 (stack.length - 1),
      wordBytes (addsRegX x2 x0 x1), wordBytes (bCondRel .vc 4),
      wordBytes udf] m = none := by
  obtain ⟨ht, hnone⟩ | ⟨hf, _⟩ := lower_add_i64 hframe hstackEq haddr
  · exact ⟨by simp [stepInstrTrap, hstackEq, hovf], hnone⟩
  · rw [hovf] at hf; cases hf

theorem lower_add_i64_nonoverflow_refines
    {P : Program} {codeBase codeOff sp pc m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (haddr : m.pc + 64 < 18446744073709551616)
    (hnovf : signedAddOverflow a b = false) :
    stepInstrTrap P pc (.binary .add .i64) stack locals globals =
        some (.running (pc + 1) (.i64 (a + b) :: rest) locals globals) ∧
    ∃ m_j m', execSeq [loadSlot x0 (stack.length - 2),
        loadSlot x1 (stack.length - 1), wordBytes (addsRegX x2 x0 x1),
        wordBytes (bCondRel .vc 4)] m = some m_j ∧
      stepBytes (storeSlot (stack.length - 2) x2) m_j = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .add .i64)).length)
        sp m' (.i64 (a + b) :: rest) locals globals := by
  have hstep : stepInstrTrap P pc (.binary .add .i64) stack locals globals =
      some (.running (pc + 1) (.i64 (a + b) :: rest) locals globals) := by
    unfold stepInstrTrap
    rw [hstackEq]
    simp [hnovf]
  obtain ⟨ht, _⟩ | ⟨hf, mj, hexec, hpcj, m', hstore, hfr⟩ :=
    lower_add_i64 hframe hstackEq haddr
  · rw [hnovf] at ht; cases ht
  · exact ⟨hstep, mj, m', hexec, hstore, hfr⟩

theorem lower_ret_step
    {P : Program} {codeBase codeOff sp pc m stack locals globals v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = [v]) :
    stepInstrTrap P pc .ret stack locals globals = some (.returned v) ∧
    ∃ m', execSeq [loadSlot x0 (stack.length - 1), wordBytes ret] m = some m' ∧
      getReg m'.regs x0 = valBits v := by
  obtain ⟨m', hexec, hx0, _, _⟩ := lower_ret hframe hstackEq
  exact ⟨by simp [stepInstrTrap, Lore.Semantics.stepInstr, hstackEq],
    m', hexec, hx0⟩

/-! ## Executable byte and interpreter run examples (`#guard`) -/

#guard lowerInstr 0 0 (.pushI64 (BitVec.ofInt 64 5)) =
  [0xA0, 0x00, 0x80, 0xD2, 0x00, 0x00, 0xA0, 0xF2,
   0x00, 0x00, 0xC0, 0xF2, 0x00, 0x00, 0xE0, 0xF2,
   0xA0, 0x02, 0x00, 0xF9]

#guard lowerInstr 0 1 .ret =
  [0xA0, 0x02, 0x40, 0xF9, 0xC0, 0x03, 0x5F, 0xD6]

#guard lowerInstr 0 1 (.jmp 0) = [0, 0, 0, 20]

#guard lowerInstr 0 2 (.binary .add .u64) =
  [0xA0, 0x02, 0x40, 0xF9, 0xA1, 0x06, 0x40, 0xF9,
   0x02, 0x00, 0x01, 0x8B, 0xA2, 0x02, 0x00, 0xF9]

#guard lowerInstr 0 1 (.loadLocal 0 .i64) =
  [0x60, 0x02, 0x40, 0xF9, 0xA0, 0x06, 0x00, 0xF9]

#guard lowerInstr 0 1 (.storeLocal 0 .i64) =
  [0xA0, 0x02, 0x40, 0xF9, 0x60, 0x02, 0x00, 0xF9]

#guard (lowerInstr 0 1 (.binary .add .i64)).length = 24
#guard (lowerInstr 0 1 (.binary .mul .i64)).length = 36
#guard (lowerInstr 0 1 (.binary .div .i64)).length = 92
#guard (lowerInstr 0 1 (.binary .mod .i64)).length = 96
#guard (lowerInstr 0 1 (.cmp .lt .u64)).length = 20
#guard (lowerInstr 0 1 (.callBuiltin 6 [] .i64)).length = 40
#guard (lowerInstr 0 1 (.call 0 [.i64] .i64)).length = 12
#guard (lowerInstr 0 1 (.call 0 [] .i64)).length = 8

private def manualDemoMachine : Bool :=
  let m0 : Machine := { initial with
    regs := setReg (setReg (setReg initial.regs x19 arenaRegBits)
      x20 globalRegBits) x21 slotRegBits,
    pc := 0 }
  let chunks : List Bytes :=
    [loadSlot x0 0, loadSlot x1 1, wordBytes (addRegX x2 x0 x1),
     storeSlot 0 x2]
  match (m0.regs, m0.mem) with
  | (regs, mem) =>
    let mInit : Machine := { m0 with
      regs := regs,
      mem := write64 (write64 mem (slotAddr 0) (5#64)) (slotAddr 1) (7#64) }
    match execSeq chunks mInit with
    | none => false
    | some mf =>
        read64 mf.mem (slotAddr 0) == 12#64 &&
        getReg mf.regs x2 == 12#64 &&
        mf.pc == 16

#guard manualDemoMachine

private def demoTy (k : Lore.IrJson.TypeKind) : Lore.IrJson.IrType :=
  { kind := k, elem := 0, len := 0, name := none, fields := #[],
    variants := #[], enumPacking := 0, enumPayloadBits := 0,
    layoutValid := 0, layoutSize := 0, layoutAlign := 0,
    layoutStride := 0, fieldOffsets := #[], nativeValid := 0,
    nativeElemWidth := 0, nativeWords := 0, nativeFields := #[] }

private def demoTypes : Array Lore.IrJson.IrType :=
  #[demoTy .void, demoTy .bool, demoTy .i32, demoTy .i64,
    demoTy .u32, demoTy .u64, demoTy .f64, demoTy .str]

private def demoInstr (op : Lore.IrJson.Opcode) (ty a b : Nat) (i64v : Int) :
    Lore.IrJson.Instr :=
  { op := op, type := ty, a := a, b := b, i64 := i64v, u64 := 0,
    f64Bits := 0, line := 0, col := 0 }

private def demoModule (instrs : Array Lore.IrJson.Instr) : Lore.IrJson.Module :=
  { hasInit := false, initFunc := 0, sourcePath := none, types := demoTypes,
    strings := #[], globals := #[],
    functions := #[{
      name := some "main", isExtern := false, retType := 3,
      declLine := 0, nLabels := 0, params := #[], locals := #[],
      instrs := instrs }] }

private def demoArithModule : Lore.IrJson.Module :=
  demoModule #[
    demoInstr .pushI64 3 0 0 7,
    demoInstr .pushI64 3 0 0 5,
    demoInstr .add 3 0 0 0,
    demoInstr .pushI64 3 0 0 3,
    demoInstr .mul 3 0 0 0,
    demoInstr .pushI64 3 0 0 42,
    demoInstr .pushI64 3 0 0 6,
    demoInstr .div 3 0 0 0,
    demoInstr .sub 3 0 0 0,
    demoInstr .dup 3 0 0 0,
    demoInstr .callBuiltin 0 2 1 0,
    demoInstr .callBuiltin 0 6 0 0,
    demoInstr .ret 3 0 0 0]

private def demoDivZeroModule : Lore.IrJson.Module :=
  demoModule #[
    demoInstr .pushI64 3 0 0 1,
    demoInstr .pushI64 3 0 0 0,
    demoInstr .div 3 0 0 0,
    demoInstr .ret 3 0 0 0]

private def demoArithOk : Bool :=
  match Lore.Interp.runModule demoArithModule with
  | .error _ => false
  | .ok r =>
      r.stdout.toList == "29\n".toUTF8.toList && r.exitCode == 29 && !r.trapped

private def demoDivZeroOk : Bool :=
  match Lore.Interp.runModule demoDivZeroModule with
  | .error _ => false
  | .ok r => r.trapped && r.exitCode == 101 && !r.stderr.isEmpty

#guard demoArithOk
#guard demoDivZeroOk

end Lore.A64Lowering
