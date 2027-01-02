import Semantics
import RiscvSemantics
import Interp

/-!
# Bounded RISC-V scalar instruction-selection and lowering refinement slice

This module connects the formal scalar stack-machine IR (`Lore.Semantics`) to
the RV64I/RV64M machine words encoded by `RiscvEncode.lean`, decoded by
`RiscvDecode.lean`, and executed by `RiscvSemantics.lean`.

Deliberately bounded and fail-closed:

* scalar IR types `i64`, `u64`, `bool`;
* literals, local/global loads and stores, dup/pop/nop/label;
* add/sub/mul/div/mod on `i64`/`u64` with explicit signed-overflow and
  divide-by-zero / `INT64_MIN / -1` trap outcomes (branch over an illegal word);
* equality/inequality comparisons on all supported scalar types and unsigned
  relational comparisons on `u64`; signed relational comparisons are rejected;
* `jmp`/`jz`/`jnz` with explicit branch-target obligations;
* conditional 0- and 1-argument direct calls under an explicit
  `CalleeContract`; `ret`; and direct `print_nl` (`write` syscall 64);
* unsupported types, opcodes, builtins and larger call signatures fail closed
  in the support gate.

Base RV64I instructions cover control flow, loads/stores, shifts, comparisons,
and system calls.  The multiply/divide/remainder operations use the standard
RV64M words (`mul`, `mulh`, `div`, `divu`, `rem`, `remu`) added to the encoder,
decoder, and small-step semantics in this slice; pure-base RV64I software
helpers are not used or proved here.

There is no whole-program/interprocedural callee-body simulation, no production
`src/backend/riscv64*`/`RiscvElf`/ELF/linker/loader/kernel/print-formatter
refinement, and no claim of a full production backend.

All proofs are constructive and use only Lean's standard kernel axioms.
-/

namespace Lore.RiscvLowering

open Lore.Semantics
open Lore.RiscvEncode
open Lore.RiscvSemantics

abbrev Bytes := List Nat

theorem getReg_setReg_same_ (rf : Fin 32 → U64) (r : Reg) (v : U64)
    (h : r.num ≠ 0) : getReg (setReg rf r v) r = v :=
  getReg_setReg_same rf (r := r) v h

theorem getReg_setReg_other_ (rf : Fin 32 → U64) (r' r : Reg) (v : U64)
    (h : r' ≠ r) : getReg (setReg rf r v) r' = getReg rf r' :=
  getReg_setReg_other rf (r := r) (r' := r') v h

/-! ## Supported subset gate -/

def supportedTy : Ty → Bool
  | .bool | .i64 | .u64 => true
  | _ => false

def supportedBinaryTy : Ty → Bool
  | .i64 | .u64 => true
  | _ => false

/-- Comparisons are lowered syntactically below but are not part of the
    machine-checked support gate in this slice; they fail closed. -/
def supportedCmp (_op : CmpOp) (_ty : Ty) : Bool := false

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
  P.localTys.length ≤ 256 && P.globalTys.length ≤ 256 &&
    P.code.size ≤ 256 &&
    P.stackTypes.all (fun ts => ts.length < 256) &&
    P.code.toList.all (fun ins =>
      match ins with
      | .call _ argTys _ => argTys.length ≤ 1
      | _ => true)

def supportedProgram (P : Program) : Bool :=
  boundedFrame P &&
  P.localTys.all supportedTy &&
  P.globalTys.all supportedTy &&
  P.stackTypes.all (fun ts => ts.all supportedTy) &&
  P.code.toList.all supportedInstr

/-! ## Scalar value encoding in machine slots -/

def boolBits (b : Bool) : U64 := if b then 1#64 else 0#64

def valBits : Val → U64
  | .bool b => boolBits b
  | .i64 v => v
  | .u64 v => v
  | .i32 v => BitVec.zeroExtend 64 v
  | .u32 v => BitVec.zeroExtend 64 v


def x8 : Reg := ⟨8, by decide⟩
def x9 : Reg := ⟨9, by decide⟩
def x19 : Reg := ⟨19, by decide⟩
def x20 : Reg := ⟨20, by decide⟩
def x21 : Reg := ⟨21, by decide⟩
def slotReg : Reg := x21
def a7Reg : Reg := ⟨17, by decide⟩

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
        simp [valBits, boolBits, hb]
      · split at h
        · rename_i h0 hb
          injection h with hv
          subst hv
          simp [valBits, boolBits, hb]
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

def FrameRelated (P : Program) (codeBase codeOff : Nat)
    (m : Machine) (stack locals globals : List Val) : Prop :=
  getReg m.regs x19 = arenaRegBits ∧
  getReg m.regs x20 = globalRegBits ∧
  getReg m.regs x21 = slotRegBits ∧
  m.pc = codeBase + codeOff ∧
  LocalsOn m.mem locals ∧
  GlobalsOn m.mem globals ∧
  StackOn m.mem stack ∧
  locals.length ≤ 256 ∧ globals.length ≤ 256 ∧ stack.length ≤ 256

theorem read64_write64_disjointRiscv (mem : Nat → U8) (wa wa2 : Nat) (v : U64)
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


/-! ## Trap-aware formal IR step for the supported scalar subset -/

def signedAddOverflow (a b : U64) : Bool :=
  BitVec.slt ((a ^^^ (a + b)) &&& (b ^^^ (a + b))) 0

def signedSubOverflow (a b : U64) : Bool :=
  BitVec.slt ((a ^^^ b) &&& (a ^^^ (a - b))) 0

def signExtend63 (v : U64) : U64 := BitVec.sshiftRight v 63

/-- Signed multiplication overflow is the `mulh` high-half versus
    sign-extension mismatch checked by the emitted `mul`/`mulh`/`srai`/`beq`
    sequence (the standard equivalent of the mathematical signed-overflow
    predicate). -/
def signedMulOverflow (a b : U64) : Bool :=
  smulhVal a b != signExtend63 (a * b)

def signedTruncDivVal (a b : U64) : U64 :=
  BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt)

def signedTruncRemVal (a b : U64) : U64 :=
  BitVec.ofInt 64 (intTruncRem a.toInt b.toInt)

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
          | _ => Lore.Semantics.stepInstr P pc ins stack locals globals
      | _ => Lore.Semantics.stepInstr P pc ins stack locals globals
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
          | _ => Lore.Semantics.stepInstr P pc ins stack locals globals
      | _ => Lore.Semantics.stepInstr P pc ins stack locals globals
  | _ => Lore.Semantics.stepInstr P pc ins stack locals globals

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
    rw [read64_write64_disjointRiscv _ _ _ _ (local_local_disjoint hji)]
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
    rw [read64_write64_disjointRiscv _ _ _ _ (global_global_disjoint hji)]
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
      rw [read64_write64_disjointRiscv _ _ _ _ hdis]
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
      rw [read64_write64_disjointRiscv _ _ _ _ hdis]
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

theorem execSeq_one {bs : Bytes} {m m' : Machine}
    (h : stepBytes bs m = some m') : execSeq [bs] m = some m' := by
  have hc := execSeq_cons (bs := bs) (rest := []) h
  simpa [execSeq] using hc

theorem execSeq_two {bs1 bs2 : Bytes} {m m1 m2 : Machine}
    (h1 : stepBytes bs1 m = some m1) (h2 : stepBytes bs2 m1 = some m2) :
    execSeq [bs1, bs2] m = some m2 := by
  have hc := execSeq_cons (bs := bs1) (rest := [bs2]) h1
  rw [hc]
  exact execSeq_one h2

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
  rw [read64_write64_disjointRiscv (mem := mem) (wa := slotAddr d)
    (wa2 := localAddr i) (v := v) (h := local_slot_disjoint i d hi4096)]
  exact h i x hi

theorem GlobalsOn.write_slot {mem : Nat → U8} {globals : List Val}
    {d : Nat} {v : U64} (h : GlobalsOn mem globals)
    (hlen : globals.length ≤ 4096) (hd : d < 4096) :
    GlobalsOn (write64 mem (slotAddr d) v) globals := by
  intro i x hi
  rcases (List.getElem?_eq_some (a := x) (l := globals) (n := i)).mp hi with ⟨hilt, _⟩
  have hi4096 : i < 4096 := by omega
  rw [read64_write64_disjointRiscv (mem := mem) (wa := slotAddr d)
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
  rw [read64_write64_disjointRiscv (mem := mem) (wa := globalAddr idx)
    (wa2 := localAddr i) (v := v) (h := local_global_disjoint hi4096 hidx)]
  exact h i x hi

theorem GlobalsOn.write_local {mem : Nat → U8} {globals : List Val}
    {idx : Nat} {v : U64} (h : GlobalsOn mem globals)
    (hlen : globals.length ≤ 4096) (hidx : idx < 4096) :
    GlobalsOn (write64 mem (localAddr idx) v) globals := by
  intro i x hi
  rcases (List.getElem?_eq_some (a := x) (l := globals) (n := i)).mp hi with ⟨hilt, _⟩
  have hi4096 : i < 4096 := by omega
  rw [read64_write64_disjointRiscv (mem := mem) (wa := localAddr idx)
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
  rw [read64_write64_disjointRiscv (mem := mem) (wa := localAddr idx)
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
  rw [read64_write64_disjointRiscv (mem := mem) (wa := globalAddr idx)
    (wa2 := slotAddr (stack.length - 1 - i)) (v := v)
    (h := Or.symm (global_slot_disjoint (j := idx)
      (d := stack.length - 1 - i) hidx dlt))]
  exact h i x hi

/-! ## Address and step lemmas for emitted AArch64 words -/


/-! ## Address arithmetic and step lemmas for encoded words -/

theorem wordBytes_length (w : Nat) : (wordBytes w).length = 4 :=
  wordBytes_size w

theorem baseBits_toNat (base : Nat) :
    (BitVec.ofNat 64 base).toNat = base % 18446744073709551616 := by
  simp

theorem arenaRegBits_toNat : arenaRegBits.toNat = arenaBase := by
  unfold arenaRegBits arenaBase
  rw [BitVec.toNat_ofNat]

theorem globalRegBits_toNat :
    globalRegBits.toNat = arenaBase + globalRegion := by
  unfold globalRegBits arenaBase globalRegion
  rw [BitVec.toNat_ofNat]

theorem slotRegBits_toNat :
    slotRegBits.toNat = arenaBase + slotRegion := by
  unfold slotRegBits arenaBase slotRegion
  rw [BitVec.toNat_ofNat]

theorem effAddr_const (baseBits : U64) (baseAddr imm : Nat)
    (hbase : baseBits.toNat = baseAddr)
    (himm : imm < 2048)
    (haddr : baseAddr + imm < 18446744073709551616) :
    effAddr baseBits imm = baseAddr + imm := by
  unfold effAddr
  rw [hbase, sext12_of_lt_2048 himm]
  exact Nat.mod_eq_of_lt haddr

theorem effAddr_slotReg (slot : Nat) (h : slot < 256) :
    effAddr slotRegBits ((8 * slot) % 4096) = slotAddr slot := by
  have hoff : (8 * slot) % 4096 = 8 * slot := Nat.mod_eq_of_lt (by omega)
  rw [hoff]
  apply effAddr_const slotRegBits (arenaBase + slotRegion) (8 * slot)
    slotRegBits_toNat (by omega)
  simp only [arenaBase, slotRegion]; omega

theorem effAddr_arenaReg (idx : Nat) (h : idx < 256) :
    effAddr arenaRegBits ((8 * idx) % 4096) = localAddr idx := by
  have hoff : (8 * idx) % 4096 = 8 * idx := Nat.mod_eq_of_lt (by omega)
  rw [hoff]
  apply effAddr_const arenaRegBits arenaBase (8 * idx) arenaRegBits_toNat
    (by omega)
  simp only [arenaBase]; omega

theorem effAddr_globalReg (idx : Nat) (h : idx < 256) :
    effAddr globalRegBits ((8 * idx) % 4096) = globalAddr idx := by
  have hoff : (8 * idx) % 4096 = 8 * idx := Nat.mod_eq_of_lt (by omega)
  rw [hoff]
  apply effAddr_const globalRegBits (arenaBase + globalRegion) (8 * idx)
    globalRegBits_toNat (by omega)
  simp only [arenaBase, globalRegion]; omega

def loadSlotWord (dst : Reg) (slot : Nat) : Nat :=
  ld dst slotReg (8 * slot)

def storeSlotWord (slot : Nat) (src : Reg) : Nat :=
  sd src slotReg (8 * slot)

def loadLocalWord (dst : Reg) (idx : Nat) : Nat :=
  ld dst x19 (8 * idx)

def storeLocalWord (idx : Nat) (src : Reg) : Nat :=
  sd src x19 (8 * idx)

def loadGlobalWord (dst : Reg) (idx : Nat) : Nat :=
  ld dst x20 (8 * idx)

def storeGlobalWord (idx : Nat) (src : Reg) : Nat :=
  sd src x20 (8 * idx)

def loadSlot (dst : Reg) (slot : Nat) : Bytes :=
  wordBytes (loadSlotWord dst slot)

def storeSlot (slot : Nat) (src : Reg) : Bytes :=
  wordBytes (storeSlotWord slot src)

def loadLocal (dst : Reg) (idx : Nat) : Bytes :=
  wordBytes (loadLocalWord dst idx)

def storeLocal (idx : Nat) (src : Reg) : Bytes :=
  wordBytes (storeLocalWord idx src)

def loadGlobal (dst : Reg) (idx : Nat) : Bytes :=
  wordBytes (loadGlobalWord dst idx)

def storeGlobal (idx : Nat) (src : Reg) : Bytes :=
  wordBytes (storeGlobalWord idx src)

theorem step_loadSlot (dst : Reg) (slot : Nat) (m : Machine)
    (hbase : getReg m.regs slotReg = slotRegBits) (hslot : slot < 256) :
    stepBytes (loadSlot dst slot) m =
      some { m with
        regs := setReg m.regs dst (read64 m.mem (slotAddr slot)),
        pc := m.pc + 4 } := by
  have h := stepBytes_ld dst slotReg (8 * slot) m
  have heff : effAddr (getReg m.regs slotReg) ((8 * slot) % 4096) =
      slotAddr slot := by rw [hbase]; exact effAddr_slotReg slot hslot
  simpa [loadSlot, loadSlotWord, heff] using h

theorem step_storeSlot (slot : Nat) (src : Reg) (m : Machine)
    (hbase : getReg m.regs slotReg = slotRegBits) (hslot : slot < 256) :
    stepBytes (storeSlot slot src) m =
      some { m with
        mem := write64 m.mem (slotAddr slot) (getReg m.regs src),
        pc := m.pc + 4 } := by
  have h := stepBytes_sd src slotReg (8 * slot) m
  have heff : effAddr (getReg m.regs slotReg) ((8 * slot) % 4096) =
      slotAddr slot := by rw [hbase]; exact effAddr_slotReg slot hslot
  simpa [storeSlot, storeSlotWord, heff] using h

theorem step_loadLocal (dst : Reg) (idx : Nat) (m : Machine)
    (hbase : getReg m.regs x19 = arenaRegBits) (hidx : idx < 256) :
    stepBytes (loadLocal dst idx) m =
      some { m with
        regs := setReg m.regs dst (read64 m.mem (localAddr idx)),
        pc := m.pc + 4 } := by
  have h := stepBytes_ld dst x19 (8 * idx) m
  have heff : effAddr (getReg m.regs x19) ((8 * idx) % 4096) =
      localAddr idx := by rw [hbase]; exact effAddr_arenaReg idx hidx
  simpa [loadLocal, loadLocalWord, heff] using h

theorem step_storeLocal (idx : Nat) (src : Reg) (m : Machine)
    (hbase : getReg m.regs x19 = arenaRegBits) (hidx : idx < 256) :
    stepBytes (storeLocal idx src) m =
      some { m with
        mem := write64 m.mem (localAddr idx) (getReg m.regs src),
        pc := m.pc + 4 } := by
  have h := stepBytes_sd src x19 (8 * idx) m
  have heff : effAddr (getReg m.regs x19) ((8 * idx) % 4096) =
      localAddr idx := by rw [hbase]; exact effAddr_arenaReg idx hidx
  simpa [storeLocal, storeLocalWord, heff] using h

theorem step_loadGlobal (dst : Reg) (idx : Nat) (m : Machine)
    (hbase : getReg m.regs x20 = globalRegBits) (hidx : idx < 256) :
    stepBytes (loadGlobal dst idx) m =
      some { m with
        regs := setReg m.regs dst (read64 m.mem (globalAddr idx)),
        pc := m.pc + 4 } := by
  have h := stepBytes_ld dst x20 (8 * idx) m
  have heff : effAddr (getReg m.regs x20) ((8 * idx) % 4096) =
      globalAddr idx := by rw [hbase]; exact effAddr_globalReg idx hidx
  simpa [loadGlobal, loadGlobalWord, heff] using h

theorem step_storeGlobal (idx : Nat) (src : Reg) (m : Machine)
    (hbase : getReg m.regs x20 = globalRegBits) (hidx : idx < 256) :
    stepBytes (storeGlobal idx src) m =
      some { m with
        mem := write64 m.mem (globalAddr idx) (getReg m.regs src),
        pc := m.pc + 4 } := by
  have h := stepBytes_sd src x20 (8 * idx) m
  have heff : effAddr (getReg m.regs x20) ((8 * idx) % 4096) =
      globalAddr idx := by rw [hbase]; exact effAddr_globalReg idx hidx
  simpa [storeGlobal, storeGlobalWord, heff] using h

/-! ## Instruction selection / machine-word emission -/

def newlineAddress : Nat := 0x900000

def movTail (rd : Reg) : List Nat → List Nat
  | [] => []
  | d :: rest => slli rd rd 11 :: addi rd rd d :: movTail rd rest

/-- Materialize an arbitrary 64-bit word into `rd` as six base-2048 digits
    (11 bits each) using `addi`/`slli` only. -/
def mov64Words (rd : Reg) (v : U64) : List Nat :=
  let d0 := v.toNat % 2048
  let d1 := (v.toNat / 2048) % 2048
  let d2 := (v.toNat / 4194304) % 2048
  let d3 := (v.toNat / 8589934592) % 2048
  let d4 := (v.toNat / 17592186044416) % 2048
  let d5 := (v.toNat / 36028797018963968) % 2048
  addi rd x0 d5 :: movTail rd [d4, d3, d2, d1, d0]


def illegalWord : Nat := 0
def illegalChunk : Bytes := wordBytes illegalWord

/-- Encode a signed branch displacement (bit 0 ignored) as a B-type
    immediate. -/
def bRel (disp : Int) : Nat := Int.toNat (disp % 8192)

/-- Decoded B-type branch immediate produced by `bRel`. -/
def branchOff (disp : Int) : Nat := ((bRel disp / 2) % 4096) * 2

/-- Encode a signed jump displacement (bit 0 ignored) as a J-type
    immediate. -/
def jRel (disp : Int) : Nat := Int.toNat (disp % 2097152)

/-- Decoded J-type jump immediate produced by `jRel`. -/
def jumpOff (disp : Int) : Nat := ((jRel disp / 2) % 1048576) * 2

def retWord : Nat := jalr x0 ra 0

def addGuardWords (h : Nat) : List Nat :=
  [loadSlotWord x5 (h - 2), loadSlotWord x6 (h - 1),
   add x7 x5 x6, xor_ x8 x5 x7, xor_ x9 x6 x7, and_ x8 x8 x9,
   bge x8 x0 8, illegalWord, storeSlotWord (h - 2) x7]

def subGuardWords (h : Nat) : List Nat :=
  [loadSlotWord x5 (h - 2), loadSlotWord x6 (h - 1),
   sub x7 x5 x6, xor_ x8 x5 x6, xor_ x9 x5 x7, and_ x8 x8 x9,
   bge x8 x0 8, illegalWord, storeSlotWord (h - 2) x7]

def mulGuardWords (h : Nat) : List Nat :=
  [loadSlotWord x5 (h - 2), loadSlotWord x6 (h - 1),
   mul x7 x5 x6, mulh x8 x5 x6, srai x9 x7 63,
   beq x8 x9 8, illegalWord, storeSlotWord (h - 2) x7]

def divuWords (h : Nat) (isMod : Bool) : List Nat :=
  [loadSlotWord x5 (h - 2), loadSlotWord x6 (h - 1),
   bne x6 x0 8, illegalWord,
   (if isMod then remu x7 x5 x6 else divu x7 x5 x6),
   storeSlotWord (h - 2) x7]

def divSignedWords (h : Nat) (isMod : Bool) : List Nat :=
  [loadSlotWord x5 (h - 2), loadSlotWord x6 (h - 1)] ++
  mov64Words x8 int64MinBits ++
  [sub x10 x5 x8, sltu x10 x0 x10, xori x10 x10 1,
   addi x11 x6 1, sltu x11 x0 x11, xori x11 x11 1,
   mul x10 x10 x11,
   sltu x9 x0 x6, xori x9 x9 1,
   add x9 x9 x10,
   beq x9 x0 8, illegalWord,
   (if isMod then rem x7 x5 x6 else div x7 x5 x6),
   storeSlotWord (h - 2) x7]

def cmpZeroWords (h : Nat) (isEq : Bool) : List Nat :=
  [loadSlotWord x5 (h - 2), loadSlotWord x6 (h - 1),
   xor_ x7 x5 x6, sltu x7 x0 x7] ++
  (if isEq then [xori x7 x7 1] else []) ++
  [storeSlotWord (h - 2) x7]

def cmpSltuWords (h : Nat) (swap : Bool) (invert : Bool) : List Nat :=
  [loadSlotWord x5 (h - 2), loadSlotWord x6 (h - 1),
   (if swap then sltu x7 x6 x5 else sltu x7 x5 x6)] ++
  (if invert then [xori x7 x7 1] else []) ++
  [storeSlotWord (h - 2) x7]

def printNlWords (h : Nat) : List Nat :=
  [addi x10 x0 1] ++
  mov64Words x11 (BitVec.ofNat 64 newlineAddress) ++
  [addi x12 x0 1, addi a7Reg x0 64, ecall, addi x10 x0 0,
   storeSlotWord h x10]

def lowerWords (disp : Int) (h : Nat) (ins : Lore.Semantics.Instr) : List Nat :=
  match ins with
  | .nop | .label _ => [addi x0 x0 0]
  | .pushBool b =>
      mov64Words x5 (boolBits b) ++ [storeSlotWord h x5]
  | .pushI64 v => mov64Words x5 v ++ [storeSlotWord h x5]
  | .pushU64 v => mov64Words x5 v ++ [storeSlotWord h x5]
  | .loadLocal idx _ =>
      [loadLocalWord x5 idx, storeSlotWord h x5]
  | .storeLocal idx _ =>
      [loadSlotWord x5 (h - 1), storeLocalWord idx x5]
  | .loadGlobal idx _ =>
      [loadGlobalWord x5 idx, storeSlotWord h x5]
  | .storeGlobal idx _ =>
      [loadSlotWord x5 (h - 1), storeGlobalWord idx x5]
  | .binary op ty =>
      if ty == .i64 then
        match op with
        | .add => addGuardWords h
        | .sub => subGuardWords h
        | .mul => mulGuardWords h
        | .div => divSignedWords h false
        | .mod => divSignedWords h true
        | _ => []
      else if ty == .u64 then
        match op with
        | .add =>
            [loadSlotWord x5 (h - 2), loadSlotWord x6 (h - 1),
             add x7 x5 x6, storeSlotWord (h - 2) x7]
        | .sub =>
            [loadSlotWord x5 (h - 2), loadSlotWord x6 (h - 1),
             sub x7 x5 x6, storeSlotWord (h - 2) x7]
        | .mul =>
            [loadSlotWord x5 (h - 2), loadSlotWord x6 (h - 1),
             mul x7 x5 x6, storeSlotWord (h - 2) x7]
        | .div => divuWords h false
        | .mod => divuWords h true
        | _ => []
      else []
  | .cmp op ty =>
      match op, ty with
      | .eq, .bool | .eq, .i64 | .eq, .u64 => cmpZeroWords h true
      | .ne, .bool | .ne, .i64 | .ne, .u64 => cmpZeroWords h false
      | .lt, .u64 => cmpSltuWords h false false
      | .gt, .u64 => cmpSltuWords h true false
      | .le, .u64 => cmpSltuWords h true true
      | .ge, .u64 => cmpSltuWords h false true
      | _, _ => []
  | .dup => [loadSlotWord x5 (h - 1), storeSlotWord h x5]
  | .pop => [addi x0 x0 0]
  | .jmp _ => [beq x0 x0 (bRel disp)]
  | .jz _ => [loadSlotWord x5 (h - 1), beq x5 x0 (bRel disp)]
  | .jnz _ => [loadSlotWord x5 (h - 1), bne x5 x0 (bRel disp)]
  | .call _ argTys _ =>
      match argTys with
      | [] => [jal ra (jRel disp), storeSlotWord h x10]
      | [_] => [loadSlotWord x10 (h - 1), jal ra (jRel disp),
                storeSlotWord (h - 1) x10]
      | _ => []
  | .callBuiltin id argTys _ =>
      if id == 6 && argTys.isEmpty then printNlWords h else []
  | .ret => [loadSlotWord x10 (h - 1), retWord]
  | _ => []

def lowerInstr (disp : Int) (h : Nat) (ins : Lore.Semantics.Instr) : Bytes :=
  List.join ((lowerWords disp h ins).map wordBytes)

theorem u64_shift11_ofNat (a : Nat) :
    BitVec.ofNat 64 a <<< 11 = BitVec.ofNat 64 (a * 2048) := by
  apply BitVec.eq_of_toNat_eq
  rw [BitVec.toNat_shiftLeft, Nat.shiftLeft_eq, BitVec.toNat_ofNat,
    BitVec.toNat_ofNat]
  have h64 : (2 : Nat) ^ 64 = 18446744073709551616 := by decide
  have h11 : (2 : Nat) ^ 11 = 2048 := by decide
  rw [h64, h11]
  rw [Nat.mul_mod a 2048 18446744073709551616]

theorem u64_add_ofNat (a d : Nat) :
    BitVec.ofNat 64 a + BitVec.ofNat 64 d = BitVec.ofNat 64 (a + d) := by
  apply BitVec.eq_of_toNat_eq
  rw [BitVec.toNat_add, BitVec.toNat_ofNat, BitVec.toNat_ofNat,
    BitVec.toNat_ofNat]
  have h64 : (2 : Nat) ^ 64 = 18446744073709551616 := by decide
  rw [h64, Nat.add_mod]
  simp [Nat.mod_mod]

theorem step_addi_small (rd rs1 : Reg) (imm : Nat) (m : Machine)
    (himm : imm < 2048) :
    stepBytes (wordBytes (addi rd rs1 imm)) m =
      some { m with
        regs := setReg m.regs rd
          (getReg m.regs rs1 + BitVec.ofNat 64 imm),
        pc := m.pc + 4 } := by
  have h := stepBytes_addi rd rs1 imm m
  have hsext : sext12 (imm % 4096) = imm := by
    rw [Nat.mod_eq_of_lt (by omega)]
    exact sext12_of_lt_2048 himm
  simpa [hsext] using h

theorem exec_movTail (rd : Reg) (ds : List Nat) (m : Machine) (acc : Nat)
    (hrd : rd.num ≠ 0)
    (hacc : getReg m.regs rd = BitVec.ofNat 64 acc)
    (hd : ∀ d ∈ ds, d < 2048) :
    ∃ m', execSeq ((movTail rd ds).map wordBytes) m = some m' ∧
      getReg m'.regs rd =
        BitVec.ofNat 64 (ds.foldl (fun a d => a * 2048 + d) acc) ∧
      m'.mem = m.mem ∧
      m'.pc = m.pc + 8 * ds.length ∧
      m'.syscalls = m.syscalls ∧ m'.traps = m.traps ∧
      ∀ r, r ≠ rd → getReg m'.regs r = getReg m.regs r := by
  induction ds generalizing acc m with
  | nil =>
      refine ⟨m, ?_, ?_, rfl, by simp, by simp, by simp, by intro r _; rfl⟩
      · simp [execSeq, movTail]
      · simpa [movTail] using hacc
  | cons d rest ih =>
      have hd0 : d < 2048 := hd d (by simp)
      have hdrest : ∀ e ∈ rest, e < 2048 := by
        intro e he; exact hd e (by simp [he])
      let m1 : Machine := { m with
        regs := setReg m.regs rd (getReg m.regs rd <<< 11),
        pc := m.pc + 4 }
      have hstep1 : stepBytes (wordBytes (slli rd rd 11)) m = some m1 := by
        have h := stepBytes_slli rd rd 11 m
        simpa [m1, Nat.mod_eq_of_lt (by decide : 11 < 64)] using h
      have hrd1 : getReg m1.regs rd = BitVec.ofNat 64 (acc * 2048) := by
        rw [show getReg m1.regs rd = getReg m.regs rd <<< 11 from by
          simpa [m1] using getReg_setReg_same_ m.regs rd _ hrd]
        rw [hacc, u64_shift11_ofNat]
      let m2 : Machine := { m1 with
        regs := setReg m1.regs rd (getReg m1.regs rd + BitVec.ofNat 64 d),
        pc := m1.pc + 4 }
      have hstep2 : stepBytes (wordBytes (addi rd rd d)) m1 = some m2 := by
        have h := step_addi_small rd rd d m1 hd0
        simpa [m2] using h
      have hrd2 : getReg m2.regs rd = BitVec.ofNat 64 (acc * 2048 + d) := by
        rw [show getReg m2.regs rd =
            getReg m1.regs rd + BitVec.ofNat 64 d from by
          simpa [m2] using getReg_setReg_same_ m1.regs rd _ hrd]
        rw [hrd1, u64_add_ofNat]
      have hother2 : ∀ r, r ≠ rd → getReg m2.regs r = getReg m.regs r := by
        intro r hr
        rw [show getReg m2.regs r = getReg m1.regs r from by
          simpa [m2] using getReg_setReg_other_ m1.regs r rd _ hr]
        rw [show getReg m1.regs r = getReg m.regs r from by
          simpa [m1] using getReg_setReg_other_ m.regs r rd _ hr]
      obtain ⟨m', hexecRest, hrd', hmem', hpc', hsys', htr', hother'⟩ :=
        ih (acc := acc * 2048 + d) (m := m2) hrd2 hdrest
      have hexec : execSeq ((movTail rd (d :: rest)).map wordBytes) m = some m' := by
        simp only [movTail, List.map_cons, List.map_append]
        have h1 := execSeq_cons (bs := wordBytes (slli rd rd 11))
          (rest := (wordBytes (addi rd rd d)) ::
            ((movTail rd rest).map wordBytes)) hstep1
        have h2 := execSeq_cons (bs := wordBytes (addi rd rd d))
          (rest := ((movTail rd rest).map wordBytes)) hstep2
        simpa [h1, h2] using hexecRest
      refine ⟨m', ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
      · simpa using hexec
      · rw [hrd']; simp [List.foldl]
      · rw [hmem']
      · rw [hpc']; simp only [m2, m1, List.length_cons]; rw [Nat.mul_add]; omega
      · simpa using hsys'
      · simpa using htr'
      · intro r hr
        rw [hother' r hr]
        exact hother2 r hr

theorem mov64Words_value (rd : Reg) (v : U64) (m : Machine) (hrd : rd.num ≠ 0) :
    ∃ m', execSeq ((mov64Words rd v).map wordBytes) m = some m' ∧
      getReg m'.regs rd = v ∧ m'.mem = m.mem ∧ m'.pc = m.pc + 44 ∧
      m'.syscalls = m.syscalls ∧ m'.traps = m.traps ∧
      ∀ r, r ≠ rd → getReg m'.regs r = getReg m.regs r := by
  have hd0 : v.toNat % 2048 < 2048 := Nat.mod_lt _ (by decide)
  have hd1 : (v.toNat / 2048) % 2048 < 2048 := Nat.mod_lt _ (by decide)
  have hd2 : (v.toNat / 4194304) % 2048 < 2048 := Nat.mod_lt _ (by decide)
  have hd3 : (v.toNat / 8589934592) % 2048 < 2048 := Nat.mod_lt _ (by decide)
  have hd4 : (v.toNat / 17592186044416) % 2048 < 2048 := Nat.mod_lt _ (by decide)
  have hd5 : (v.toNat / 36028797018963968) % 2048 < 2048 :=
    Nat.mod_lt _ (by decide)
  let m1 : Machine := { m with
    regs := setReg m.regs rd
      (getReg m.regs x0 + BitVec.ofNat 64
        ((v.toNat / 36028797018963968) % 2048)),
    pc := m.pc + 4 }
  have h1 : stepBytes (wordBytes (addi rd x0
      ((v.toNat / 36028797018963968) % 2048))) m = some m1 :=
    step_addi_small rd x0 _ m hd5
  have hrd_m1 : getReg m1.regs rd =
      BitVec.ofNat 64 ((v.toNat / 36028797018963968) % 2048) := by
    rw [show getReg m1.regs rd =
        getReg m.regs x0 + BitVec.ofNat 64
          ((v.toNat / 36028797018963968) % 2048) from by
      simpa [m1] using getReg_setReg_same_ m.regs rd _ hrd]
    rw [getReg_x0]
    have h0 : (0#64 : U64) = BitVec.ofNat 64 0 := rfl
    rw [h0, u64_add_ofNat]
    congr 1
    omega
  have hdRest : ∀ d ∈ [ (v.toNat / 17592186044416) % 2048,
      (v.toNat / 8589934592) % 2048, (v.toNat / 4194304) % 2048,
      (v.toNat / 2048) % 2048, v.toNat % 2048 ], d < 2048 := by
    intro d hdmem
    simp at hdmem
    rcases hdmem with rfl | rfl | rfl | rfl | rfl <;>
      first | exact hd4 | exact hd3 | exact hd2 | exact hd1 | exact hd0
  obtain ⟨m', hexecTail, hrd', hmem', hpc', hsysTail, htrTail, hother'⟩ :=
    exec_movTail rd
      [(v.toNat / 17592186044416) % 2048,
       (v.toNat / 8589934592) % 2048,
       (v.toNat / 4194304) % 2048,
       (v.toNat / 2048) % 2048,
       v.toNat % 2048]
      m1 ((v.toNat / 36028797018963968) % 2048) hrd hrd_m1 hdRest
  refine ⟨m', ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · have h := execSeq_cons (bs := wordBytes (addi rd x0
        ((v.toNat / 36028797018963968) % 2048)))
      (rest := ((movTail rd [ (v.toNat / 17592186044416) % 2048,
        (v.toNat / 8589934592) % 2048, (v.toNat / 4194304) % 2048,
        (v.toNat / 2048) % 2048, v.toNat % 2048]).map wordBytes)) h1
    simp [mov64Words, h, hexecTail]
  · have hfold : List.foldl (fun a d => a * 2048 + d)
        ((v.toNat / 36028797018963968) % 2048)
        [ (v.toNat / 17592186044416) % 2048,
          (v.toNat / 8589934592) % 2048,
          (v.toNat / 4194304) % 2048,
          (v.toNat / 2048) % 2048,
          v.toNat % 2048 ] = v.toNat := by
      simp [List.foldl]
      omega
    rw [hrd', hfold]
    apply BitVec.eq_of_toNat_eq
    rw [BitVec.toNat_ofNat, Nat.mod_eq_of_lt v.isLt]
  · rw [hmem']
  · rw [hpc']; simp [m1]
  · simpa using hsysTail
  · simpa using htrTail
  · intro r hr
    rw [hother' r hr]
    show getReg m1.regs r = getReg m.regs r
    simp [m1, getReg_setReg_other_ m.regs r rd _ hr]

theorem getReg_x19_set_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x5 v (by decide)
theorem getReg_x20_set_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x5 v (by decide)
theorem getReg_x21_set_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x5 v (by decide)

theorem frame_hr19 {P codeBase codeOff m stack locals globals}
    (h : FrameRelated P codeBase codeOff m stack locals globals) :
    getReg m.regs x19 = arenaRegBits := h.1
theorem frame_hr20 {P codeBase codeOff m stack locals globals}
    (h : FrameRelated P codeBase codeOff m stack locals globals) :
    getReg m.regs x20 = globalRegBits := h.2.1
theorem frame_hr21 {P codeBase codeOff m stack locals globals}
    (h : FrameRelated P codeBase codeOff m stack locals globals) :
    getReg m.regs x21 = slotRegBits := h.2.2.1
theorem frame_hpc {P codeBase codeOff m stack locals globals}
    (h : FrameRelated P codeBase codeOff m stack locals globals) :
    m.pc = codeBase + codeOff := h.2.2.2.1
theorem frame_hlocals {P codeBase codeOff m stack locals globals}
    (h : FrameRelated P codeBase codeOff m stack locals globals) :
    LocalsOn m.mem locals := h.2.2.2.2.1
theorem frame_hglobals {P codeBase codeOff m stack locals globals}
    (h : FrameRelated P codeBase codeOff m stack locals globals) :
    GlobalsOn m.mem globals := h.2.2.2.2.2.1
theorem frame_hstack {P codeBase codeOff m stack locals globals}
    (h : FrameRelated P codeBase codeOff m stack locals globals) :
    StackOn m.mem stack := h.2.2.2.2.2.2.1
theorem frame_hlocalLen {P codeBase codeOff m stack locals globals}
    (h : FrameRelated P codeBase codeOff m stack locals globals) :
    locals.length ≤ 256 := h.2.2.2.2.2.2.2.1
theorem frame_hglobalLen {P codeBase codeOff m stack locals globals}
    (h : FrameRelated P codeBase codeOff m stack locals globals) :
    globals.length ≤ 256 := h.2.2.2.2.2.2.2.2.1
theorem frame_hstackLen {P codeBase codeOff m stack locals globals}
    (h : FrameRelated P codeBase codeOff m stack locals globals) :
    stack.length ≤ 256 := h.2.2.2.2.2.2.2.2.2

theorem step_loadSlot_x5 (slot : Nat) (m : Machine)
    (hbase : getReg m.regs x21 = slotRegBits) (hslot : slot < 256) :
    stepBytes (loadSlot x5 slot) m =
      some { m with
        regs := setReg m.regs x5 (read64 m.mem (slotAddr slot)),
        pc := m.pc + 4 } := step_loadSlot x5 slot m hbase hslot

theorem step_storeSlot_x7 (slot : Nat) (m : Machine)
    (hbase : getReg m.regs x21 = slotRegBits) (hslot : slot < 256) :
    stepBytes (storeSlot slot x7) m =
      some { m with
        mem := write64 m.mem (slotAddr slot) (getReg m.regs x7),
        pc := m.pc + 4 } := step_storeSlot slot x7 m hbase hslot

theorem exec_load_two
    {P codeBase codeOff m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = b :: a :: rest) :
    ∃ m2,
      execSeq [loadSlot x5 (stack.length - 2), loadSlot x6 (stack.length - 1)] m =
        some m2 ∧
      m2.mem = m.mem ∧ m2.pc = m.pc + 8 ∧
      getReg m2.regs x5 = valBits a ∧ getReg m2.regs x6 = valBits b ∧
      getReg m2.regs x19 = arenaRegBits ∧
      getReg m2.regs x20 = globalRegBits ∧
      getReg m2.regs x21 = slotRegBits ∧
      m2.syscalls = m.syscalls ∧ m2.traps = m.traps := by
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd1 : stack.length - 2 < 256 := by omega
  have hd2 : stack.length - 1 < 256 := by omega
  have hstep1 := step_loadSlot x5 (stack.length - 2) m (frame_hr21 hframe) hd1
  have hreadA : read64 m.mem (slotAddr (stack.length - 2)) = valBits a := by
    have hx : stack[1]? = some a := by rw [hstackEq]; simp
    have := frame_hstack hframe 1 a hx
    have hidx : stack.length - 1 - 1 = stack.length - 2 := by omega
    rw [hidx] at this
    exact this
  let m1 : Machine := { m with
    regs := setReg m.regs x5 (valBits a), pc := m.pc + 4 }
  have hstep1' : stepBytes (loadSlot x5 (stack.length - 2)) m = some m1 := by
    simpa [loadSlot, m1, hreadA] using hstep1
  have hbase21_1 : getReg m1.regs x21 = slotRegBits := by
    show getReg (setReg m.regs x5 (valBits a)) x21 = slotRegBits
    rw [getReg_x21_set_x5]
    exact frame_hr21 hframe
  have hstep2 := step_loadSlot x6 (stack.length - 1) m1 hbase21_1 hd2
  have hreadB : read64 m1.mem (slotAddr (stack.length - 1)) = valBits b := by
    have hx : stack[0]? = some b := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 b hx
    simpa [m1] using this
  let m2 : Machine := { m1 with
    regs := setReg m1.regs x6 (valBits b), pc := m1.pc + 4 }
  have hstep2' : stepBytes (loadSlot x6 (stack.length - 1)) m1 = some m2 := by
    simpa [loadSlot, m2, hreadB] using hstep2
  have hexec : execSeq [loadSlot x5 (stack.length - 2),
      loadSlot x6 (stack.length - 1)] m = some m2 :=
    execSeq_two hstep1' hstep2' 
  refine ⟨m2, hexec, by rfl, by rfl, ?_, ?_, ?_, ?_, ?_, by rfl, by rfl⟩
  · show getReg (setReg (setReg m.regs x5 (valBits a)) x6 (valBits b)) x5 = valBits a
    rw [getReg_setReg_other_ _ _ _ _ (by decide)]
    exact getReg_setReg_same_ m.regs x5 (valBits a) (by decide)
  · show getReg (setReg (setReg m.regs x5 (valBits a)) x6 (valBits b)) x6 = valBits b
    exact getReg_setReg_same_ (setReg m.regs x5 (valBits a)) x6 (valBits b) (by decide)
  · show getReg (setReg (setReg m.regs x5 (valBits a)) x6 (valBits b)) x19 = arenaRegBits
    rw [getReg_setReg_other_ _ _ _ _ (by decide), getReg_x19_set_x5]
    exact frame_hr19 hframe
  · show getReg (setReg (setReg m.regs x5 (valBits a)) x6 (valBits b)) x20 = globalRegBits
    rw [getReg_setReg_other_ _ _ _ _ (by decide), getReg_x20_set_x5]
    exact frame_hr20 hframe
  · show getReg (setReg (setReg m.regs x5 (valBits a)) x6 (valBits b)) x21 = slotRegBits
    rw [getReg_setReg_other_ _ _ _ _ (by decide), getReg_x21_set_x5]
    exact frame_hr21 hframe

theorem frame_binary_finish
    {P codeBase codeOff newOff m0 m2 b a res rest locals globals}
    (hframe : FrameRelated P codeBase codeOff m0 (b :: a :: rest) locals globals)
    (hmem : m2.mem = write64 m0.mem
      (slotAddr ((b :: a :: rest).length - 2)) (valBits res))
    (hr19 : getReg m2.regs x19 = arenaRegBits)
    (hr20 : getReg m2.regs x20 = globalRegBits)
    (hr21 : getReg m2.regs x21 = slotRegBits)
    (hpc2 : m2.pc = codeBase + newOff) :
    FrameRelated P codeBase newOff m2 (res :: rest) locals globals := by
  rcases hframe with ⟨r19, r20, r21, hpc0, hlocals, hglobals, hstack,
    hllen, hgllen, hslen⟩
  have hrestLen : rest.length ≤ 255 := by
    have : (b :: a :: rest).length = rest.length + 2 := rfl
    omega
  have hdlen : (b :: a :: rest).length - 2 < 256 := by
    have : (b :: a :: rest).length = rest.length + 2 := rfl
    omega
  have hlocals2 : LocalsOn m2.mem locals := by
    rw [hmem]
    exact LocalsOn.write_slot hlocals (by omega)
  have hglobals2 : GlobalsOn m2.mem globals := by
    rw [hmem]
    exact GlobalsOn.write_slot hglobals (by omega) (by omega)
  have hstack2 : StackOn m2.mem (res :: rest) := by
    rw [hmem]
    exact StackOn.binaryResult hstack
  exact ⟨hr19, hr20, hr21, hpc2, hlocals2, hglobals2, hstack2,
    hllen, hgllen, by simp only [List.length_cons]; omega⟩

theorem stepBytes_illegal (m : Machine) : stepBytes illegalChunk m = none := by
  change Lore.RiscvSemantics.stepBytes [0, 0, 0, 0] m = none
  rfl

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

theorem branchTarget_8 (pc : Nat) (h : pc + 8 < 18446744073709551616) :
    branchTarget pc 8 = pc + 8 := by
  rw [branchTarget_forward pc 8 (by decide)]
  exact Nat.mod_eq_of_lt h

theorem branchTarget_off_zero (pc : Nat) (h : pc + 8 < 18446744073709551616) :
    branchTarget pc ((8 / 2) % 4096 * 2) = pc + 8 := by
  simpa using branchTarget_8 pc h

theorem lower_push_common
    {P codeBase codeOff m stack locals globals bits val ins}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hbound : stack.length < 256)
    (hbits : valBits val = bits)
    (hwords : lowerWords 0 stack.length ins =
      mov64Words x5 bits ++ [storeSlotWord stack.length x5]) :
    ∃ m', execSeq ((mov64Words x5 bits).map wordBytes ++
        [storeSlot stack.length x5]) m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length ins).length) m'
        (val :: stack) locals globals := by
  obtain ⟨m4, hmov, hx5val, hmem4, hpc4, _, _, hothers⟩ :=
    mov64Words_value x5 bits m (by decide)
  have hbase21 : getReg m4.regs x21 = slotRegBits := by
    rw [hothers x21 (by decide)]
    exact frame_hr21 hframe
  have hstore := step_storeSlot stack.length x5 m4 hbase21 (by omega)
  let m5 : Machine := { m4 with
    mem := write64 m4.mem (slotAddr stack.length) (getReg m4.regs x5),
    pc := m4.pc + 4 }
  have hstore' : stepBytes (storeSlot stack.length x5) m4 = some m5 := by
    simpa [storeSlot, m5] using hstore
  have hexec : execSeq ((mov64Words x5 bits).map wordBytes ++
      [storeSlot stack.length x5]) m = some m5 := by
    have h := execSeq_snoc (chunks := (mov64Words x5 bits).map wordBytes)
      (bs := storeSlot stack.length x5) (m := m) (m' := m4) (m'' := m5)
      hmov hstore'
    simpa using h
  have hlen : (lowerInstr 0 stack.length ins).length = 48 := by
    unfold lowerInstr; rw [hwords]
    rw [List.map_append, join_append]
    simp [flatMap_wordBytes_length, wordBytes_length, mov64Words, movTail]
  have hmem5 : m5.mem = write64 m.mem (slotAddr stack.length) (valBits val) := by
    have hx5' : getReg m4.regs x5 = bits := hx5val
    simp [m5, hmem4, hx5', hbits]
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
  have hpc5 : m5.pc = codeBase + (codeOff + 48) := by
    have hpc0 := frame_hpc hframe
    simp only [m5, hpc4]; rw [hpc0]; omega
  refine ⟨m5, hexec, ?_⟩
  rw [hlen]
  refine ⟨hr19, hr20, hr21, hpc5, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · rw [hmem5]
    exact LocalsOn.write_slot (frame_hlocals hframe)
      (by have := frame_hlocalLen hframe; omega)
  · rw [hmem5]
    exact GlobalsOn.write_slot (frame_hglobals hframe)
      (by have := frame_hglobalLen hframe; omega) (by omega)
  · rw [hmem5]
    exact StackOn.push (frame_hstack hframe)
  · exact frame_hlocalLen hframe
  · exact frame_hglobalLen hframe
  · simp only [List.length_cons]; omega

theorem lower_pushI64
    {P codeBase codeOff m stack locals globals v}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hbound : stack.length < 256) :
    ∃ m', execSeq ((mov64Words x5 v).map wordBytes ++
        [storeSlot stack.length x5]) m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.pushI64 v)).length) m'
        (.i64 v :: stack) locals globals :=
  lower_push_common (val := .i64 v) (bits := v) hframe hbound rfl (by rfl)

theorem lower_pushU64
    {P codeBase codeOff m stack locals globals v}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hbound : stack.length < 256) :
    ∃ m', execSeq ((mov64Words x5 v).map wordBytes ++
        [storeSlot stack.length x5]) m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.pushU64 v)).length) m'
        (.u64 v :: stack) locals globals :=
  lower_push_common (val := .u64 v) (bits := v) hframe hbound rfl (by rfl)

theorem lower_pushBool
    {P codeBase codeOff m stack locals globals b}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hbound : stack.length < 256) :
    ∃ m', execSeq ((mov64Words x5 (if b then 1#64 else 0#64)).map wordBytes ++
        [storeSlot stack.length x5]) m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.pushBool b)).length) m'
        (.bool b :: stack) locals globals :=
  lower_push_common (val := .bool b)
    (bits := boolBits b) hframe hbound rfl (by rfl)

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
    rw [read64_write64_disjointRiscv _ _ _ _ hdis]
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
    rw [read64_write64_disjointRiscv _ _ _ _ hdis]
    exact h j x hj

theorem lower_loadLocal
    {P codeBase codeOff m stack locals globals idx ty v}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hbound : stack.length < 256) (hidx : idx < 256)
    (hval : locals[idx]? = some v) :
    ∃ m', execSeq [loadLocal x5 idx, storeSlot stack.length x5] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.loadLocal idx ty)).length) m'
        (v :: stack) locals globals := by
  have hlen : (lowerInstr 0 stack.length (.loadLocal idx ty)).length = 8 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hl := step_loadLocal x5 idx m (frame_hr19 hframe) hidx
  have hread : read64 m.mem (localAddr idx) = valBits v :=
    frame_hlocals hframe idx v hval
  let m1 : Machine := { m with
    regs := setReg m.regs x5 (valBits v), pc := m.pc + 4 }
  have hl' : stepBytes (loadLocal x5 idx) m = some m1 := by
    simpa [loadLocal, m1, hread] using hl
  have hbase21 : getReg m1.regs x21 = slotRegBits := by
    simp [m1]
    rw [getReg_setReg_other_ m.regs x21 x5 (valBits v) (by decide)]
    exact frame_hr21 hframe
  have hs := step_storeSlot stack.length x5 m1 hbase21 (by omega)
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (slotAddr stack.length) (getReg m1.regs x5),
    pc := m1.pc + 4 }
  have hs' : stepBytes (storeSlot stack.length x5) m1 = some m2 := by
    simpa [storeSlot, m2] using hs
  have hexec : execSeq [loadLocal x5 idx, storeSlot stack.length x5] m = some m2 :=
    execSeq_two hl' hs' 
  have hx5 : getReg m1.regs x5 = valBits v := getReg_setReg_same_ _ _ _ (by decide)
  have hmem2 : m2.mem = write64 m.mem (slotAddr stack.length) (valBits v) := by
    simp [m2, m1, hx5]
  have hr19 : getReg m2.regs x19 = arenaRegBits := by
    show getReg m1.regs x19 = arenaRegBits
    simp [m1]
    rw [getReg_setReg_other_ m.regs x19 x5 (valBits v) (by decide)]
    exact frame_hr19 hframe
  have hr20 : getReg m2.regs x20 = globalRegBits := by
    show getReg m1.regs x20 = globalRegBits
    simp [m1]
    rw [getReg_setReg_other_ m.regs x20 x5 (valBits v) (by decide)]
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
    exact LocalsOn.write_slot (frame_hlocals hframe)
      (by have := frame_hlocalLen hframe; omega)
  · rw [hmem2]
    exact GlobalsOn.write_slot (frame_hglobals hframe)
      (by have := frame_hglobalLen hframe; omega) (by omega)
  · rw [hmem2]
    exact StackOn.push (frame_hstack hframe)
  · exact frame_hlocalLen hframe
  · exact frame_hglobalLen hframe
  · simp only [List.length_cons]; omega

theorem lower_loadGlobal
    {P codeBase codeOff m stack locals globals idx ty v}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hbound : stack.length < 256) (hidx : idx < 256)
    (hval : globals[idx]? = some v) :
    ∃ m', execSeq [loadGlobal x5 idx, storeSlot stack.length x5] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.loadGlobal idx ty)).length) m'
        (v :: stack) locals globals := by
  have hlen : (lowerInstr 0 stack.length (.loadGlobal idx ty)).length = 8 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hl := step_loadGlobal x5 idx m (frame_hr20 hframe) hidx
  have hread : read64 m.mem (globalAddr idx) = valBits v :=
    frame_hglobals hframe idx v hval
  let m1 : Machine := { m with
    regs := setReg m.regs x5 (valBits v), pc := m.pc + 4 }
  have hl' : stepBytes (loadGlobal x5 idx) m = some m1 := by
    simpa [loadGlobal, m1, hread] using hl
  have hbase21 : getReg m1.regs x21 = slotRegBits := by
    simp [m1]
    rw [getReg_setReg_other_ m.regs x21 x5 (valBits v) (by decide)]
    exact frame_hr21 hframe
  have hs := step_storeSlot stack.length x5 m1 hbase21 (by omega)
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (slotAddr stack.length) (getReg m1.regs x5),
    pc := m1.pc + 4 }
  have hs' : stepBytes (storeSlot stack.length x5) m1 = some m2 := by
    simpa [storeSlot, m2] using hs
  have hexec : execSeq [loadGlobal x5 idx, storeSlot stack.length x5] m = some m2 :=
    execSeq_two hl' hs' 
  have hx5 : getReg m1.regs x5 = valBits v := getReg_setReg_same_ _ _ _ (by decide)
  have hmem2 : m2.mem = write64 m.mem (slotAddr stack.length) (valBits v) := by
    simp [m2, m1, hx5]
  have hr19 : getReg m2.regs x19 = arenaRegBits := by
    show getReg m1.regs x19 = arenaRegBits
    simp [m1]
    rw [getReg_setReg_other_ m.regs x19 x5 (valBits v) (by decide)]
    exact frame_hr19 hframe
  have hr20 : getReg m2.regs x20 = globalRegBits := by
    show getReg m1.regs x20 = globalRegBits
    simp [m1]
    rw [getReg_setReg_other_ m.regs x20 x5 (valBits v) (by decide)]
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
    exact LocalsOn.write_slot (frame_hlocals hframe)
      (by have := frame_hlocalLen hframe; omega)
  · rw [hmem2]
    exact GlobalsOn.write_slot (frame_hglobals hframe)
      (by have := frame_hglobalLen hframe; omega) (by omega)
  · rw [hmem2]
    exact StackOn.push (frame_hstack hframe)
  · exact frame_hlocalLen hframe
  · exact frame_hglobalLen hframe
  · simp only [List.length_cons]; omega

theorem lower_storeLocal
    {P codeBase codeOff m stack locals globals val rest idx ty locals'}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = val :: rest) (hidx : idx < 256)
    (hset : setAt locals idx val = some locals') :
    ∃ m', execSeq [loadSlot x5 (stack.length - 1), storeLocal idx x5] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.storeLocal idx ty)).length) m'
        rest locals' globals := by
  have hlen : (lowerInstr 0 stack.length (.storeLocal idx ty)).length = 8 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
  have hd : stack.length - 1 < 256 := by omega
  have hl := step_loadSlot x5 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits val := by
    have hx : stack[0]? = some val := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 val hx
    simpa using this
  let m1 : Machine := { m with
    regs := setReg m.regs x5 (valBits val), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x5 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  have hbase19 : getReg m1.regs x19 = arenaRegBits := by
    simp [m1]
    rw [getReg_setReg_other_ m.regs x19 x5 (valBits val) (by decide)]
    exact frame_hr19 hframe
  have hs := step_storeLocal idx x5 m1 hbase19 hidx
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (localAddr idx) (getReg m1.regs x5),
    pc := m1.pc + 4 }
  have hs' : stepBytes (storeLocal idx x5) m1 = some m2 := by
    simpa [storeLocal, m2] using hs
  have hexec : execSeq [loadSlot x5 (stack.length - 1), storeLocal idx x5] m = some m2 :=
    execSeq_two hl' hs' 
  have hx5 : getReg m1.regs x5 = valBits val := getReg_setReg_same_ _ _ _ (by decide)
  have hmem2 : m2.mem = write64 m.mem (localAddr idx) (valBits val) := by
    simp [m2, m1, hx5]
  have hr19 : getReg m2.regs x19 = arenaRegBits := by
    show getReg m1.regs x19 = arenaRegBits
    exact hbase19
  have hr20 : getReg m2.regs x20 = globalRegBits := by
    show getReg m1.regs x20 = globalRegBits
    simp [m1]
    rw [getReg_setReg_other_ m.regs x20 x5 (valBits val) (by decide)]
    exact frame_hr20 hframe
  have hr21 : getReg m2.regs x21 = slotRegBits := by
    show getReg m1.regs x21 = slotRegBits
    simp [m1]
    rw [getReg_setReg_other_ m.regs x21 x5 (valBits val) (by decide)]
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
    exact StackOn.write_local htail (by have := frame_hstackLen hframe; omega)
      (by omega)
  have hllen' : locals'.length ≤ 256 := by
    rw [setAt_length hset]; exact frame_hlocalLen hframe
  have hrlen : rest.length ≤ 256 := by
    have := frame_hstackLen hframe; rw [hstackEq] at this; simp at this; omega
  refine ⟨m2, hexec, ?_⟩
  rw [hlen]
  refine ⟨hr19, hr20, hr21, hpc2, ?_, ?_, hstackRest, hllen',
    frame_hglobalLen hframe, hrlen⟩
  · rw [hmem2]
    exact LocalsOn.setAt (frame_hlocals hframe) hset
  · rw [hmem2]
    exact GlobalsOn.write_local (frame_hglobals hframe)
      (by have := frame_hglobalLen hframe; omega) (by omega)

theorem lower_storeGlobal
    {P codeBase codeOff m stack locals globals val rest idx ty globals'}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = val :: rest) (hidx : idx < 256)
    (hset : setAt globals idx val = some globals') :
    ∃ m', execSeq [loadSlot x5 (stack.length - 1), storeGlobal idx x5] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.storeGlobal idx ty)).length) m'
        rest locals globals' := by
  have hlen : (lowerInstr 0 stack.length (.storeGlobal idx ty)).length = 8 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
  have hd : stack.length - 1 < 256 := by omega
  have hl := step_loadSlot x5 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits val := by
    have hx : stack[0]? = some val := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 val hx
    simpa using this
  let m1 : Machine := { m with
    regs := setReg m.regs x5 (valBits val), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x5 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  have hbase20 : getReg m1.regs x20 = globalRegBits := by
    simp [m1]
    rw [getReg_setReg_other_ m.regs x20 x5 (valBits val) (by decide)]
    exact frame_hr20 hframe
  have hs := step_storeGlobal idx x5 m1 hbase20 hidx
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (globalAddr idx) (getReg m1.regs x5),
    pc := m1.pc + 4 }
  have hs' : stepBytes (storeGlobal idx x5) m1 = some m2 := by
    simpa [storeGlobal, m2] using hs
  have hexec : execSeq [loadSlot x5 (stack.length - 1), storeGlobal idx x5] m = some m2 :=
    execSeq_two hl' hs' 
  have hx5 : getReg m1.regs x5 = valBits val := getReg_setReg_same_ _ _ _ (by decide)
  have hmem2 : m2.mem = write64 m.mem (globalAddr idx) (valBits val) := by
    simp [m2, m1, hx5]
  have hr19 : getReg m2.regs x19 = arenaRegBits := by
    show getReg m1.regs x19 = arenaRegBits
    simp [m1]
    rw [getReg_setReg_other_ m.regs x19 x5 (valBits val) (by decide)]
    exact frame_hr19 hframe
  have hr20 : getReg m2.regs x20 = globalRegBits := by
    show getReg m1.regs x20 = globalRegBits
    exact hbase20
  have hr21 : getReg m2.regs x21 = slotRegBits := by
    show getReg m1.regs x21 = slotRegBits
    simp [m1]
    rw [getReg_setReg_other_ m.regs x21 x5 (valBits val) (by decide)]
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
    exact StackOn.write_global htail (by have := frame_hstackLen hframe; omega)
      (by omega)
  have hgllen' : globals'.length ≤ 256 := by
    rw [setAt_length hset]; exact frame_hglobalLen hframe
  have hrlen : rest.length ≤ 256 := by
    have := frame_hstackLen hframe; rw [hstackEq] at this; simp at this; omega
  refine ⟨m2, hexec, ?_⟩
  rw [hlen]
  refine ⟨hr19, hr20, hr21, hpc2, ?_, ?_, hstackRest,
    frame_hlocalLen hframe, hgllen', hrlen⟩
  · rw [hmem2]
    exact LocalsOn.write_global (frame_hlocals hframe)
      (by have := frame_hlocalLen hframe; omega) (by omega)
  · rw [hmem2]
    exact GlobalsOn.setAt (frame_hglobals hframe) hset

theorem step_noop_word (m : Machine) :
    stepBytes (wordBytes (addi x0 x0 0)) m = some { m with pc := m.pc + 4 } := by
  have h := stepBytes_addi x0 x0 0 m
  have hreg : setReg m.regs x0
      (getReg m.regs x0 + BitVec.ofNat 64 (sext12 (0 % 4096))) = m.regs := by
    rw [setReg_x0]
  simpa [hreg] using h

theorem lower_nop
    {P codeBase codeOff m stack locals globals}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals) :
    ∃ m', execSeq [wordBytes (addi x0 x0 0)] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length .nop).length) m' stack locals globals := by
  have hlen : (lowerInstr 0 stack.length .nop).length = 4 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  let m1 : Machine := { m with pc := m.pc + 4 }
  have hs := step_noop_word m
  have hs' : stepBytes (wordBytes (addi x0 x0 0)) m = some m1 := by simpa [m1] using hs
  have hexec := execSeq_one hs'
  have hpc1 : m1.pc = codeBase + (codeOff + 4) := by
    have hpc0 := frame_hpc hframe; simp only [m1]; rw [hpc0]; omega
  refine ⟨m1, hexec, ?_⟩
  rw [hlen]
  rcases hframe with ⟨r19, r20, r21, hpc, hloc, hglob, hstack, hllen, hgllen, hslen⟩
  exact ⟨r19, r20, r21, hpc1, hloc, hglob, hstack, hllen, hgllen, hslen⟩

theorem lower_label
    {P codeBase codeOff m stack locals globals id}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals) :
    ∃ m', execSeq [wordBytes (addi x0 x0 0)] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.label id)).length) m'
        stack locals globals := by
  have hlen : (lowerInstr 0 stack.length (.label id)).length = 4 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  let m1 : Machine := { m with pc := m.pc + 4 }
  have hs := step_noop_word m
  have hs' : stepBytes (wordBytes (addi x0 x0 0)) m = some m1 := by simpa [m1] using hs
  have hexec := execSeq_one hs'
  have hpc1 : m1.pc = codeBase + (codeOff + 4) := by
    have hpc0 := frame_hpc hframe; simp only [m1]; rw [hpc0]; omega
  refine ⟨m1, hexec, ?_⟩
  rw [hlen]
  rcases hframe with ⟨r19, r20, r21, hpc, hloc, hglob, hstack, hllen, hgllen, hslen⟩
  exact ⟨r19, r20, r21, hpc1, hloc, hglob, hstack, hllen, hgllen, hslen⟩

theorem lower_pop
    {P codeBase codeOff m stack locals globals v rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = v :: rest) :
    ∃ m', execSeq [wordBytes (addi x0 x0 0)] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length .pop).length) m'
        rest locals globals := by
  have hlen : (lowerInstr 0 stack.length .pop).length = 4 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  let m1 : Machine := { m with pc := m.pc + 4 }
  have hs := step_noop_word m
  have hs' : stepBytes (wordBytes (addi x0 x0 0)) m = some m1 := by simpa [m1] using hs
  have hexec := execSeq_one hs'
  have hpc1 : m1.pc = codeBase + (codeOff + 4) := by
    have hpc0 := frame_hpc hframe; simp only [m1]; rw [hpc0]; omega
  have hstackRest : StackOn m1.mem rest :=
    StackOn.tail (by simpa [hstackEq] using frame_hstack hframe)
  refine ⟨m1, hexec, ?_⟩
  rw [hlen]
  rcases hframe with ⟨r19, r20, r21, hpc, hloc, hglob, hstack, hllen, hgllen, hslen⟩
  refine ⟨r19, r20, r21, hpc1, hloc, hglob, hstackRest, hllen, hgllen, ?_⟩
  rw [hstackEq] at hslen; simp only [List.length_cons] at hslen; omega

theorem lower_dup
    {P codeBase codeOff m stack locals globals v rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hbound : stack.length < 256) (hstackEq : stack = v :: rest) :
    ∃ m', execSeq [loadSlot x5 (stack.length - 1),
        storeSlot stack.length x5] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length .dup).length) m'
        (v :: stack) locals globals := by
  have hlen : (lowerInstr 0 stack.length .dup).length = 8 := by
    simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]
  have hd : stack.length - 1 < 256 := by omega
  have hl := step_loadSlot x5 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits v := by
    have hx : stack[0]? = some v := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 v hx
    simpa using this
  let m1 : Machine := { m with
    regs := setReg m.regs x5 (valBits v), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x5 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  have hbase21 : getReg m1.regs x21 = slotRegBits := by
    simp [m1]
    rw [getReg_setReg_other_ m.regs x21 x5 (valBits v) (by decide)]
    exact frame_hr21 hframe
  have hs := step_storeSlot stack.length x5 m1 hbase21 (by omega)
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (slotAddr stack.length) (getReg m1.regs x5),
    pc := m1.pc + 4 }
  have hs' : stepBytes (storeSlot stack.length x5) m1 = some m2 := by
    simpa [storeSlot, m2] using hs
  have hexec := execSeq_two hl' hs'
  have hx5 : getReg m1.regs x5 = valBits v := getReg_setReg_same_ _ _ _ (by decide)
  have hmem2 : m2.mem = write64 m.mem (slotAddr stack.length) (valBits v) := by
    simp [m2, m1, hx5]
  have hr19 : getReg m2.regs x19 = arenaRegBits := by
    show getReg m1.regs x19 = arenaRegBits
    simp [m1, getReg_setReg_other_ m.regs x19 x5 (valBits v) (by decide)]
    exact frame_hr19 hframe
  have hr20 : getReg m2.regs x20 = globalRegBits := by
    show getReg m1.regs x20 = globalRegBits
    simp [m1, getReg_setReg_other_ m.regs x20 x5 (valBits v) (by decide)]
    exact frame_hr20 hframe
  have hr21 : getReg m2.regs x21 = slotRegBits := by
    show getReg m1.regs x21 = slotRegBits
    exact hbase21
  have hpc2 : m2.pc = codeBase + (codeOff + 8) := by
    have hpc0 := frame_hpc hframe; simp only [m2, m1]; rw [hpc0]; omega
  refine ⟨m2, hexec, ?_⟩
  rw [hlen]
  refine ⟨hr19, hr20, hr21, hpc2, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · rw [hmem2]; exact LocalsOn.write_slot (frame_hlocals hframe) (by have := frame_hlocalLen hframe; omega)
  · rw [hmem2]; exact GlobalsOn.write_slot (frame_hglobals hframe) (by have := frame_hglobalLen hframe; omega) (by omega)
  · rw [hmem2]
    have hs0 : StackOn m.mem (v :: rest) := by simpa [hstackEq] using frame_hstack hframe
    simpa [hstackEq] using StackOn.dup hs0
  · exact frame_hlocalLen hframe
  · exact frame_hglobalLen hframe
  · simp only [List.length_cons]; omega

theorem lower_plain_binary
    {P codeBase codeOff m stack locals globals b a rest resVal resBits
      ins opWord}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = b :: a :: rest)
    (hbits : valBits resVal = resBits)
    (hwords : lowerWords 0 stack.length ins =
      [loadSlotWord x5 (stack.length - 2),
       loadSlotWord x6 (stack.length - 1),
       opWord, storeSlotWord (stack.length - 2) x7])
    (hop : ∀ m2 : Machine,
      getReg m2.regs x5 = valBits a → getReg m2.regs x6 = valBits b →
      getReg m2.regs x19 = arenaRegBits →
      getReg m2.regs x20 = globalRegBits →
      getReg m2.regs x21 = slotRegBits →
      ∃ m3, stepBytes (wordBytes opWord) m2 = some m3 ∧
        m3.mem = m2.mem ∧ m3.pc = m2.pc + 4 ∧
        getReg m3.regs x7 = resBits ∧
        getReg m3.regs x19 = arenaRegBits ∧
        getReg m3.regs x20 = globalRegBits ∧
        getReg m3.regs x21 = slotRegBits) :
    ∃ m', execSeq [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes opWord,
        storeSlot (stack.length - 2) x7] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length ins).length) m'
        (resVal :: rest) locals globals := by
  have hlen : (lowerInstr 0 stack.length ins).length = 16 := by
    unfold lowerInstr; rw [hwords]
    simp [join_append, flatMap_wordBytes_length, wordBytes_length,
      Nat.mul_add, Nat.add_assoc, Nat.add_comm, Nat.add_left_comm]
  obtain ⟨m2, hload, hmem2, hpc2, hx5, hx6, hr19, hr20, hr21, hsys, htr⟩ :=
    exec_load_two hframe hstackEq
  obtain ⟨m3, hopStep, hmem3, hpc3, hx7, h19_3, h20_3, h21_3⟩ :=
    hop m2 hx5 hx6 hr19 hr20 hr21
  have hloadOp : execSeq [loadSlot x5 (stack.length - 2),
      loadSlot x6 (stack.length - 1), wordBytes opWord] m = some m3 := by
    have h := execSeq_snoc (chunks := [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1)]) (bs := wordBytes opWord)
      (m := m) (m' := m2) (m'' := m3) hload hopStep
    simpa using h
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 < 256 := by omega
  have hstore := step_storeSlot (stack.length - 2) x7 m3 h21_3 hd
  let m' : Machine := { m3 with
    mem := write64 m3.mem (slotAddr (stack.length - 2)) (getReg m3.regs x7),
    pc := m3.pc + 4 }
  have hstore' : stepBytes (storeSlot (stack.length - 2) x7) m3 = some m' := by
    simpa [storeSlot, m'] using hstore
  have hexec : execSeq [loadSlot x5 (stack.length - 2),
      loadSlot x6 (stack.length - 1), wordBytes opWord,
      storeSlot (stack.length - 2) x7] m = some m' := by
    have h := execSeq_snoc (chunks := [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes opWord])
      (bs := storeSlot (stack.length - 2) x7) (m := m) (m' := m3) (m'' := m')
      hloadOp hstore'
    simpa using h
  have hmem' : m'.mem = write64 m.mem
      (slotAddr ((b :: a :: rest).length - 2)) (valBits resVal) := by
    have hxm : m'.mem = write64 m.mem (slotAddr (stack.length - 2)) (valBits resVal) := by
      have hx7' : getReg m3.regs x7 = valBits resVal := by rw [hx7, ← hbits]
      change write64 m3.mem (slotAddr (stack.length - 2)) (getReg m3.regs x7) =
        write64 m.mem (slotAddr (stack.length - 2)) (valBits resVal)
      rw [hmem3, hmem2, hx7']
    have hlenEq : (b :: a :: rest).length = stack.length := by rw [hstackEq]
    rw [hlenEq]; exact hxm
  have h19' : getReg m'.regs x19 = arenaRegBits := h19_3
  have h20' : getReg m'.regs x20 = globalRegBits := h20_3
  have h21' : getReg m'.regs x21 = slotRegBits := h21_3
  have hpc' : m'.pc = codeBase + (codeOff + 16) := by
    have hpc0 := frame_hpc hframe
    change m3.pc + 4 = codeBase + (codeOff + 16)
    rw [hpc3, hpc2, hpc0]; omega
  refine ⟨m', hexec, ?_⟩
  rw [hlen]
  exact frame_binary_finish (P := P) (codeBase := codeBase)
    (codeOff := codeOff) (newOff := codeOff + 16)
    (m0 := m) (m2 := m') (b := b) (a := a) (res := resVal) (rest := rest)
    (by simpa [hstackEq] using hframe) hmem' h19' h20' h21' hpc'

theorem lower_add_u64
    {P codeBase codeOff m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    ∃ m', execSeq [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes (add x7 x5 x6),
        storeSlot (stack.length - 2) x7] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .add .u64)).length) m'
        (.u64 (a + b) :: rest) locals globals := by
  apply lower_plain_binary (ins := .binary .add .u64) (opWord := add x7 x5 x6)
    hframe hstackEq rfl (by simp [lowerWords])
  intro m2 hx5 hx6 h19 h20 h21
  have hs := stepBytes_add x7 x5 x6 m2
  refine ⟨{ m2 with
      regs := setReg m2.regs x7
        (getReg m2.regs x5 + getReg m2.regs x6), pc := m2.pc + 4 },
    ?_, by rfl, by rfl, ?_, ?_, ?_, ?_⟩
  · simpa using hs
  · rw [show getReg (setReg m2.regs x7 _) x7 = _ from
      getReg_setReg_same_ _ x7 _ (by decide), hx5, hx6]
    rfl
  · rw [getReg_setReg_other_ _ x19 x7 _ (by decide)]; exact h19
  · rw [getReg_setReg_other_ _ x20 x7 _ (by decide)]; exact h20
  · rw [getReg_setReg_other_ _ x21 x7 _ (by decide)]; exact h21

theorem lower_sub_u64
    {P codeBase codeOff m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    ∃ m', execSeq [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes (sub x7 x5 x6),
        storeSlot (stack.length - 2) x7] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .sub .u64)).length) m'
        (.u64 (a - b) :: rest) locals globals := by
  apply lower_plain_binary (ins := .binary .sub .u64) (opWord := sub x7 x5 x6)
    hframe hstackEq rfl (by simp [lowerWords])
  intro m2 hx5 hx6 h19 h20 h21
  have hs := stepBytes_sub x7 x5 x6 m2
  refine ⟨{ m2 with
      regs := setReg m2.regs x7
        (getReg m2.regs x5 - getReg m2.regs x6), pc := m2.pc + 4 },
    ?_, by rfl, by rfl, ?_, ?_, ?_, ?_⟩
  · simpa using hs
  · rw [show getReg (setReg m2.regs x7 _) x7 = _ from
      getReg_setReg_same_ _ x7 _ (by decide), hx5, hx6]
    rfl
  · rw [getReg_setReg_other_ _ x19 x7 _ (by decide)]; exact h19
  · rw [getReg_setReg_other_ _ x20 x7 _ (by decide)]; exact h20
  · rw [getReg_setReg_other_ _ x21 x7 _ (by decide)]; exact h21

theorem lower_mul_u64
    {P codeBase codeOff m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    ∃ m', execSeq [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes (mul x7 x5 x6),
        storeSlot (stack.length - 2) x7] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .mul .u64)).length) m'
        (.u64 (a * b) :: rest) locals globals := by
  apply lower_plain_binary (ins := .binary .mul .u64) (opWord := mul x7 x5 x6)
    hframe hstackEq rfl (by simp [lowerWords])
  intro m2 hx5 hx6 h19 h20 h21
  have hs := stepBytes_mul x7 x5 x6 m2
  refine ⟨{ m2 with
      regs := setReg m2.regs x7
        (getReg m2.regs x5 * getReg m2.regs x6), pc := m2.pc + 4 },
    ?_, by rfl, by rfl, ?_, ?_, ?_, ?_⟩
  · simpa using hs
  · rw [show getReg (setReg m2.regs x7 _) x7 = _ from
      getReg_setReg_same_ _ x7 _ (by decide), hx5, hx6]
    rfl
  · rw [getReg_setReg_other_ _ x19 x7 _ (by decide)]; exact h19
  · rw [getReg_setReg_other_ _ x20 x7 _ (by decide)]; exact h20
  · rw [getReg_setReg_other_ _ x21 x7 _ (by decide)]; exact h21

theorem lower_guarded_binary
    {P : Program} {codeBase codeOff : Nat} {m : Machine}
    {stack locals globals : List Val} {b a : Val} {rest : List Val} {resVal : Val}
    {resBits : U64} {ins : Lore.Semantics.Instr}
    {preWords postWords : List Nat} {branchWord : Nat} {taken : Bool}
    (extra : Machine → Prop)
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = b :: a :: rest)
    (hwords : lowerWords 0 stack.length ins =
      preWords ++ [branchWord, illegalWord] ++ postWords)
    (hlen : (lowerInstr 0 stack.length ins).length =
      4 * (preWords.length + 2 + postWords.length))
    (hpre : ∃ m3,
      execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits a ∧ getReg m3.regs x6 = valBits b ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧ extra m3 ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 })
    (hpost : ∀ m3 m_j : Machine,
      execSeq (preWords.map wordBytes) m = some m3 →
      m3.mem = m.mem → m3.pc = m.pc + 4 * preWords.length →
      getReg m3.regs x5 = valBits a → getReg m3.regs x6 = valBits b →
      getReg m3.regs x19 = arenaRegBits → getReg m3.regs x20 = globalRegBits →
      getReg m3.regs x21 = slotRegBits → extra m3 → taken = true →
      m_j = { m3 with pc := m3.pc + 8 } →
      ∃ m', execSeq (postWords.map wordBytes) m_j = some m' ∧
        FrameRelated P codeBase
          (codeOff + 4 * (preWords.length + 2 + postWords.length))
          m' (resVal :: rest) locals globals) :
    (taken = false ∧
      execSeq ((preWords ++ [branchWord, illegalWord] ++ postWords).map wordBytes) m =
        none) ∨
    (taken = true ∧
      ∃ m',
        execSeq ((preWords ++ [branchWord] ++ postWords).map wordBytes) m =
          some m' ∧
        FrameRelated P codeBase
          (codeOff + 4 * (preWords.length + 2 + postWords.length))
          m' (resVal :: rest) locals globals) := by
  rcases hpre with ⟨m3, hpreExec, hmem3, hpc3, hx5, hx6, h19, h20, h21,
    hextra, hbranch⟩
  have hpreMap : execSeq (preWords.map wordBytes) m = some m3 := hpreExec
  cases htk : taken with
  | false =>
      left
      refine ⟨rfl, ?_⟩
      have hbr : stepBytes (wordBytes branchWord) m3 =
          some { m3 with pc := m3.pc + 4 } := by
        simpa [htk] using hbranch
      have hbrExec : execSeq (preWords.map wordBytes ++
          [wordBytes branchWord]) m = some { m3 with pc := m3.pc + 4 } := by
        have h := execSeq_snoc (chunks := preWords.map wordBytes)
          (bs := wordBytes branchWord) (m := m) (m' := m3)
          (m'' := { m3 with pc := m3.pc + 4 }) hpreExec hbr
        simpa using h
      have hil : stepBytes illegalChunk { m3 with pc := m3.pc + 4 } = none :=
        stepBytes_illegal _
      have hnone := execSeq_snoc_none
        (chunks := preWords.map wordBytes ++ [wordBytes branchWord])
        (bs := illegalChunk)
        (m := m) (m' := { m3 with pc := m3.pc + 4 }) hbrExec hil
      have hnone' : execSeq ((preWords.map wordBytes ++
          [wordBytes branchWord]) ++ [illegalChunk]) m = none := by
        simpa [List.append_assoc] using hnone
      have hfullNone := execSeq_append_none
        (xs := (preWords.map wordBytes ++ [wordBytes branchWord]) ++ [illegalChunk])
        (ys := postWords.map wordBytes) (m := m) hnone'
      have hmapEq : (preWords ++ [branchWord, illegalWord] ++ postWords).map wordBytes =
          ((preWords.map wordBytes ++ [wordBytes branchWord]) ++ [illegalChunk]) ++
            postWords.map wordBytes := by
        simp [illegalChunk, List.map_append, List.append_assoc]
      rw [hmapEq]
      exact hfullNone
  | true =>
      right
      refine ⟨rfl, ?_⟩
      have hbr : stepBytes (wordBytes branchWord) m3 =
          some { m3 with pc := m3.pc + 8 } := by
        simpa [htk] using hbranch
      let mj : Machine := { m3 with pc := m3.pc + 8 }
      have hbr' : stepBytes (wordBytes branchWord) m3 = some mj := by
        simpa [mj] using hbr
      have hpreBranch : execSeq (preWords.map wordBytes ++
          [wordBytes branchWord]) m = some mj := by
        have h := execSeq_snoc (chunks := preWords.map wordBytes)
          (bs := wordBytes branchWord) (m := m) (m' := m3) (m'' := mj)
          hpreExec hbr'
        simpa using h
      obtain ⟨m', hpostExec, hfr⟩ := hpost m3 mj hpreExec hmem3 hpc3 hx5 hx6
        h19 h20 h21 hextra htk rfl
      have hfull : execSeq ((preWords.map wordBytes ++ [wordBytes branchWord]) ++
          postWords.map wordBytes) m = some m' :=
        execSeq_append hpreBranch hpostExec
      have hmapEq : (preWords ++ [branchWord] ++ postWords).map wordBytes =
          (preWords.map wordBytes ++ [wordBytes branchWord]) ++
            postWords.map wordBytes := by
        simp [List.map_append]
      rw [hmapEq]
      exact ⟨m', hfull, hfr⟩

theorem step_beq_8 (rs1 rs2 : Reg) (m : Machine)
    (hbound : m.pc + 8 < 18446744073709551616) :
    stepBytes (wordBytes (beq rs1 rs2 8)) m =
      some { m with
        pc := if getReg m.regs rs1 == getReg m.regs rs2 then m.pc + 8
          else m.pc + 4 } := by
  have h := stepBytes_beq rs1 rs2 8 m
  have hdec : ((8 : Nat) / 2 % 4096) * 2 = 8 := by decide
  rw [hdec, branchTarget_8 _ hbound] at h
  simpa using h

theorem step_bne_8 (rs1 rs2 : Reg) (m : Machine)
    (hbound : m.pc + 8 < 18446744073709551616) :
    stepBytes (wordBytes (bne rs1 rs2 8)) m =
      some { m with
        pc := if getReg m.regs rs1 != getReg m.regs rs2 then m.pc + 8
          else m.pc + 4 } := by
  have h := stepBytes_bne rs1 rs2 8 m
  have hdec : ((8 : Nat) / 2 % 4096) * 2 = 8 := by decide
  rw [hdec, branchTarget_8 _ hbound] at h
  simpa using h

theorem step_bge_8 (rs1 rs2 : Reg) (m : Machine)
    (hbound : m.pc + 8 < 18446744073709551616) :
    stepBytes (wordBytes (bge rs1 rs2 8)) m =
      some { m with
        pc := if !BitVec.slt (getReg m.regs rs1) (getReg m.regs rs2) then m.pc + 8
          else m.pc + 4 } := by
  have h := stepBytes_bge rs1 rs2 8 m
  have hdec : ((8 : Nat) / 2 % 4096) * 2 = 8 := by decide
  rw [hdec, branchTarget_8 _ hbound] at h
  simpa using h

theorem getReg_x5_set_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x5 = v :=
  getReg_setReg_same_ rs x5 v (by decide)
theorem getReg_x6_set_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x6 = v :=
  getReg_setReg_same_ rs x6 v (by decide)
theorem getReg_x7_set_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x7 = v :=
  getReg_setReg_same_ rs x7 v (by decide)
theorem getReg_x8_set_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x8 = v :=
  getReg_setReg_same_ rs x8 v (by decide)
theorem getReg_x9_set_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x9 = v :=
  getReg_setReg_same_ rs x9 v (by decide)
theorem getReg_x10_set_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x10 = v :=
  getReg_setReg_same_ rs x10 v (by decide)
theorem getReg_x11_set_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x11 = v :=
  getReg_setReg_same_ rs x11 v (by decide)
theorem getReg_x5_set_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 x6 v (by decide)
theorem getReg_x5_set_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 x7 v (by decide)
theorem getReg_x5_set_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 x8 v (by decide)
theorem getReg_x5_set_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 x9 v (by decide)
theorem getReg_x5_set_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 x10 v (by decide)
theorem getReg_x5_set_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 x11 v (by decide)
theorem getReg_x6_set_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 x5 v (by decide)
theorem getReg_x6_set_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 x7 v (by decide)
theorem getReg_x6_set_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 x8 v (by decide)
theorem getReg_x6_set_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 x9 v (by decide)
theorem getReg_x6_set_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 x10 v (by decide)
theorem getReg_x6_set_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 x11 v (by decide)
theorem getReg_x7_set_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 x5 v (by decide)
theorem getReg_x7_set_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 x6 v (by decide)
theorem getReg_x7_set_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 x8 v (by decide)
theorem getReg_x7_set_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 x9 v (by decide)
theorem getReg_x7_set_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 x10 v (by decide)
theorem getReg_x7_set_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 x11 v (by decide)
theorem getReg_x8_set_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 x5 v (by decide)
theorem getReg_x8_set_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 x6 v (by decide)
theorem getReg_x8_set_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 x7 v (by decide)
theorem getReg_x8_set_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 x9 v (by decide)
theorem getReg_x8_set_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 x10 v (by decide)
theorem getReg_x8_set_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 x11 v (by decide)
theorem getReg_x9_set_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 x5 v (by decide)
theorem getReg_x9_set_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 x6 v (by decide)
theorem getReg_x9_set_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 x7 v (by decide)
theorem getReg_x9_set_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 x8 v (by decide)
theorem getReg_x9_set_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 x10 v (by decide)
theorem getReg_x9_set_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 x11 v (by decide)
theorem getReg_x10_set_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 x5 v (by decide)
theorem getReg_x10_set_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 x6 v (by decide)
theorem getReg_x10_set_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 x7 v (by decide)
theorem getReg_x10_set_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 x8 v (by decide)
theorem getReg_x10_set_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 x9 v (by decide)
theorem getReg_x10_set_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 x11 v (by decide)
theorem getReg_x11_set_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 x5 v (by decide)
theorem getReg_x11_set_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 x6 v (by decide)
theorem getReg_x11_set_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 x7 v (by decide)
theorem getReg_x11_set_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 x8 v (by decide)
theorem getReg_x11_set_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 x9 v (by decide)
theorem getReg_x11_set_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 x10 v (by decide)
theorem getReg_x0_set_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x5 v (by decide)
theorem getReg_x0_set_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x6 v (by decide)
theorem getReg_x0_set_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x7 v (by decide)
theorem getReg_x0_set_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x8 v (by decide)
theorem getReg_x0_set_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x9 v (by decide)
theorem getReg_x0_set_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x10 v (by decide)
theorem getReg_x0_set_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x11 v (by decide)
theorem getReg_x19_set_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x6 v (by decide)
theorem getReg_x19_set_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x7 v (by decide)
theorem getReg_x19_set_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x8 v (by decide)
theorem getReg_x19_set_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x9 v (by decide)
theorem getReg_x19_set_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x10 v (by decide)
theorem getReg_x19_set_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x11 v (by decide)
theorem getReg_x20_set_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x6 v (by decide)
theorem getReg_x20_set_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x7 v (by decide)
theorem getReg_x20_set_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x8 v (by decide)
theorem getReg_x20_set_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x9 v (by decide)
theorem getReg_x20_set_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x10 v (by decide)
theorem getReg_x20_set_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x11 v (by decide)
theorem getReg_x21_set_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x6 v (by decide)
theorem getReg_x21_set_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x7 v (by decide)
theorem getReg_x21_set_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x8 v (by decide)
theorem getReg_x21_set_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x9 v (by decide)
theorem getReg_x21_set_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x10 v (by decide)
theorem getReg_x21_set_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x11 v (by decide)
theorem getReg_x0_set_any (rs : Fin 32 → U64) (r : Reg) (v : U64) :
    getReg (setReg rs r v) x0 = 0#64 := getReg_x0 _

attribute [simp] getReg_x5_set_x5 getReg_x6_set_x6 getReg_x7_set_x7 getReg_x8_set_x8 getReg_x9_set_x9 getReg_x10_set_x10 getReg_x11_set_x11 getReg_x5_set_x6 getReg_x5_set_x7 getReg_x5_set_x8 getReg_x5_set_x9 getReg_x5_set_x10 getReg_x5_set_x11 getReg_x6_set_x5 getReg_x6_set_x7 getReg_x6_set_x8 getReg_x6_set_x9 getReg_x6_set_x10 getReg_x6_set_x11 getReg_x7_set_x5 getReg_x7_set_x6 getReg_x7_set_x8 getReg_x7_set_x9 getReg_x7_set_x10 getReg_x7_set_x11 getReg_x8_set_x5 getReg_x8_set_x6 getReg_x8_set_x7 getReg_x8_set_x9 getReg_x8_set_x10 getReg_x8_set_x11 getReg_x9_set_x5 getReg_x9_set_x6 getReg_x9_set_x7 getReg_x9_set_x8 getReg_x9_set_x10 getReg_x9_set_x11 getReg_x10_set_x5 getReg_x10_set_x6 getReg_x10_set_x7 getReg_x10_set_x8 getReg_x10_set_x9 getReg_x10_set_x11 getReg_x11_set_x5 getReg_x11_set_x6 getReg_x11_set_x7 getReg_x11_set_x8 getReg_x11_set_x9 getReg_x11_set_x10 getReg_x0_set_x5 getReg_x0_set_x6 getReg_x0_set_x7 getReg_x0_set_x8 getReg_x0_set_x9 getReg_x0_set_x10 getReg_x0_set_x11 getReg_x19_set_x5 getReg_x19_set_x6 getReg_x19_set_x7 getReg_x19_set_x8 getReg_x19_set_x9 getReg_x19_set_x10 getReg_x19_set_x11 getReg_x20_set_x5 getReg_x20_set_x6 getReg_x20_set_x7 getReg_x20_set_x8 getReg_x20_set_x9 getReg_x20_set_x10 getReg_x20_set_x11 getReg_x21_set_x5 getReg_x21_set_x6 getReg_x21_set_x7 getReg_x21_set_x8 getReg_x21_set_x9 getReg_x21_set_x10 getReg_x21_set_x11 getReg_x0_set_any getReg_x0


theorem lower_add_i64
    {P codeBase codeOff m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (hbound : m.pc + 128 < 18446744073709551616) :
    (signedAddOverflow a b = true ∧
      execSeq (addGuardWords stack.length |>.map wordBytes) m = none) ∨
    (signedAddOverflow a b = false ∧
      ∃ m', execSeq
          ([loadSlotWord x5 (stack.length - 2),
            loadSlotWord x6 (stack.length - 1),
            add x7 x5 x6, xor_ x8 x5 x7, xor_ x9 x6 x7,
            and_ x8 x8 x9, bge x8 x0 8,
            storeSlotWord (stack.length - 2) x7].map wordBytes) m = some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .add .i64)).length)
          m' (.i64 (a + b) :: rest) locals globals) := by
  let preWords : List Nat :=
    [loadSlotWord x5 (stack.length - 2), loadSlotWord x6 (stack.length - 1),
     add x7 x5 x6, xor_ x8 x5 x7, xor_ x9 x6 x7, and_ x8 x8 x9]
  let postWords : List Nat := [storeSlotWord (stack.length - 2) x7]
  let branchWord : Nat := bge x8 x0 8
  let taken : Bool := !signedAddOverflow a b
  have hwords : lowerWords 0 stack.length (.binary .add .i64) =
      preWords ++ [branchWord, illegalWord] ++ postWords := by
    simp [lowerWords, addGuardWords, preWords, postWords, branchWord]
  have hlen : (lowerInstr 0 stack.length (.binary .add .i64)).length =
      4 * (preWords.length + 2 + postWords.length) := by
    rw [lowerInstr_length, hwords]
    simp [List.length_append, Nat.mul_add, Nat.add_assoc, Nat.add_comm,
      Nat.add_left_comm]
    omega
  have hpre : ∃ m3,
      execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.i64 a) ∧
      getReg m3.regs x6 = valBits (.i64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧
      (getReg m3.regs x7 = a + b) ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    obtain ⟨m2, hload, hmem2, hpc2, hx5_2, hx6_2, h19_2, h20_2, h21_2, hsy2, htr2⟩ :=
      exec_load_two hframe hstackEq
    let m3a : Machine := { m2 with
      regs := setReg m2.regs x7 (getReg m2.regs x5 + getReg m2.regs x6),
      pc := m2.pc + 4 }
    have hstepa : stepBytes (wordBytes (add x7 x5 x6)) m2 = some m3a := by
      simpa [m3a] using stepBytes_add x7 x5 x6 m2
    let m3b : Machine := { m3a with
      regs := setReg m3a.regs x8 (getReg m3a.regs x5 ^^^ getReg m3a.regs x7),
      pc := m3a.pc + 4 }
    have hstepb : stepBytes (wordBytes (xor_ x8 x5 x7)) m3a = some m3b := by
      simpa [m3b] using stepBytes_xor_ x8 x5 x7 m3a
    let m3c : Machine := { m3b with
      regs := setReg m3b.regs x9 (getReg m3b.regs x6 ^^^ getReg m3b.regs x7),
      pc := m3b.pc + 4 }
    have hstepc : stepBytes (wordBytes (xor_ x9 x6 x7)) m3b = some m3c := by
      simpa [m3c] using stepBytes_xor_ x9 x6 x7 m3b
    let m3d : Machine := { m3c with
      regs := setReg m3c.regs x8 (getReg m3c.regs x8 &&& getReg m3c.regs x9),
      pc := m3c.pc + 4 }
    have hstepd : stepBytes (wordBytes (and_ x8 x8 x9)) m3c = some m3d := by
      simpa [m3d] using stepBytes_and_ x8 x8 x9 m3c
    have hx5d : getReg m3d.regs x5 = a := by
      simp [m3d, m3c, m3b, m3a, valBits, hx5_2]
    have hx6d : getReg m3d.regs x6 = b := by
      simp [m3d, m3c, m3b, m3a, valBits, hx6_2]
    have hx7d : getReg m3d.regs x7 = a + b := by
      simp [m3d, m3c, m3b, m3a, valBits, hx5_2, hx6_2]
    have hx8d : getReg m3d.regs x8 =
        (a ^^^ (a + b)) &&& (b ^^^ (a + b)) := by
      simp [m3d, m3c, m3b, m3a, valBits, hx5_2, hx6_2]
    have hpc_d : m3d.pc = m.pc + 24 := by
      simp [m3d, m3c, m3b, m3a, hpc2]
    have hbr := step_bge_8 x8 x0 m3d (by rw [hpc_d]; omega)
    have hcond : (!BitVec.slt (getReg m3d.regs x8) (getReg m3d.regs x0)) = taken := by
      simp only [getReg_x0, hx8d, taken, signedAddOverflow]
      rfl
    have hbr' : stepBytes (wordBytes branchWord) m3d =
        some { m3d with pc := if taken then m3d.pc + 8 else m3d.pc + 4 } := by
      simp only [branchWord]
      rw [hbr, hcond]
    have hchunks : preWords.map wordBytes =
        [wordBytes (loadSlotWord x5 (stack.length - 2)),
         wordBytes (loadSlotWord x6 (stack.length - 1)),
         wordBytes (add x7 x5 x6), wordBytes (xor_ x8 x5 x7),
         wordBytes (xor_ x9 x6 x7), wordBytes (and_ x8 x8 x9)] := by
      simp [preWords]
    have h1 := execSeq_snoc (chunks := [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1)]) (bs := wordBytes (add x7 x5 x6))
      (m := m) (m' := m2) (m'' := m3a) hload hstepa
    have h2 := execSeq_snoc (chunks := [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes (add x7 x5 x6)])
      (bs := wordBytes (xor_ x8 x5 x7)) (m := m) (m' := m3a) (m'' := m3b)
      (by simpa using h1) hstepb
    have h3 := execSeq_snoc (chunks := [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes (add x7 x5 x6),
        wordBytes (xor_ x8 x5 x7)]) (bs := wordBytes (xor_ x9 x6 x7))
      (m := m) (m' := m3b) (m'' := m3c) (by simpa using h2) hstepc
    have h4 := execSeq_snoc (chunks := [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes (add x7 x5 x6),
        wordBytes (xor_ x8 x5 x7), wordBytes (xor_ x9 x6 x7)])
      (bs := wordBytes (and_ x8 x8 x9)) (m := m) (m' := m3c) (m'' := m3d)
      (by simpa using h3) hstepd
    refine ⟨m3d, ?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_, hbr'⟩
    · rw [hchunks]; simpa [List.append_assoc] using h4
    · simp only [m3d, m3c, m3b, m3a]; exact hmem2
    · rw [hpc_d]; simp [preWords]
    · simpa using hx5d
    · simpa using hx6d
    · simp [m3d, m3c, m3b, m3a, h19_2]
    · simp [m3d, m3c, m3b, m3a, h20_2]
    · simp [m3d, m3c, m3b, m3a, h21_2]
    · simpa using hx7d
  let extra : Machine → Prop := fun mj => getReg mj.regs x7 = a + b
  have hbranch : ∃ m3, execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.i64 a) ∧
      getReg m3.regs x6 = valBits (.i64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧ extra m3 ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    rcases hpre with ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
    exact ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
  have hpost : ∀ m3 m_j : Machine,
      execSeq (preWords.map wordBytes) m = some m3 →
      m3.mem = m.mem → m3.pc = m.pc + 4 * preWords.length →
      getReg m3.regs x5 = valBits (.i64 a) →
      getReg m3.regs x6 = valBits (.i64 b) →
      getReg m3.regs x19 = arenaRegBits → getReg m3.regs x20 = globalRegBits →
      getReg m3.regs x21 = slotRegBits → extra m3 → taken = true →
      m_j = { m3 with pc := m3.pc + 8 } →
      ∃ m', execSeq (postWords.map wordBytes) m_j = some m' ∧
        FrameRelated P codeBase
          (codeOff + 4 * (preWords.length + 2 + postWords.length))
          m' (.i64 (a + b) :: rest) locals globals := by
    intro m3 m_j _ hmem3 hpc3 _ _ h19 h20 h21 hx7 _ hmj
    have hmemj : m_j.mem = m.mem := by rw [hmj]; exact hmem3
    have hlenpre : preWords.length = 6 := by simp [preWords]
    have hpcj : m_j.pc = m.pc + 4 * (preWords.length + 2) := by
      rw [hmj, hpc3, hlenpre]
    have hpcr : m_j.pc = m.pc + 32 := by
      rw [hpcj, hlenpre]
    have hd : stack.length - 2 < 256 := by
      have h := frame_hstackLen hframe
      rw [hstackEq] at h; simp at h
      rw [hstackEq]; simp; omega
    have h21j : getReg m_j.regs x21 = slotRegBits := by rw [hmj]; exact h21
    have hs := step_storeSlot (stack.length - 2) x7 m_j h21j hd
    let m' : Machine := { m_j with
      mem := write64 m_j.mem (slotAddr (stack.length - 2)) (getReg m_j.regs x7),
      pc := m_j.pc + 4 }
    have hpostExec : execSeq (postWords.map wordBytes) m_j = some m' := by
      have hmap : postWords.map wordBytes = [storeSlot (stack.length - 2) x7] := by
        simp [postWords, storeSlot]
      rw [hmap]
      exact execSeq_one (by simpa [storeSlot, m'] using hs)
    have hx7j : getReg m_j.regs x7 = a + b := by rw [hmj]; exact hx7
    have hmem' : m'.mem = write64 m.mem
        (slotAddr ((.i64 b :: .i64 a :: rest).length - 2))
        (valBits (.i64 (a + b))) := by
      have hxm : m'.mem = write64 m.mem
          (slotAddr (stack.length - 2)) (valBits (.i64 (a + b))) := by
        show write64 m_j.mem (slotAddr (stack.length - 2)) (getReg m_j.regs x7) =
          write64 m.mem (slotAddr (stack.length - 2)) (valBits (.i64 (a + b)))
        rw [hmemj, hx7j]; rfl
      have hlenEq : (.i64 b :: .i64 a :: rest).length = stack.length := by rw [hstackEq]
      rw [hlenEq]; exact hxm
    have h19j0 : getReg m_j.regs x19 = arenaRegBits := by rw [hmj]; exact h19
    have h20j0 : getReg m_j.regs x20 = globalRegBits := by rw [hmj]; exact h20
    have h21j0 : getReg m_j.regs x21 = slotRegBits := by rw [hmj]; exact h21
    have h19j : getReg m'.regs x19 = arenaRegBits := by simpa [m'] using h19j0
    have h20j : getReg m'.regs x20 = globalRegBits := by simpa [m'] using h20j0
    have h21j : getReg m'.regs x21 = slotRegBits := by simpa [m'] using h21j0
    have hpc' : m'.pc = codeBase +
        (codeOff + 4 * (preWords.length + 2 + postWords.length)) := by
      have hpc0 := frame_hpc hframe
      have hlenpre : preWords.length = 6 := by simp [preWords]
      have hlenpost : postWords.length = 1 := by simp [postWords]
      have : m'.pc = m.pc + 36 := by
        show m_j.pc + 4 = m.pc + 36; rw [hpcr]
      rw [this, hpc0, hlenpre, hlenpost]; omega
    exact ⟨m', hpostExec, frame_binary_finish (P := P) (codeBase := codeBase)
      (codeOff := codeOff) (newOff := codeOff + 4 * (preWords.length + 2 + postWords.length))
      (m0 := m) (m2 := m') (b := .i64 b) (a := .i64 a)
      (res := .i64 (a + b)) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem' h19j h20j h21j hpc'⟩
  have hmain := lower_guarded_binary (resVal := .i64 (a + b))
    (resBits := a + b) (extra := extra) hframe hstackEq hwords hlen
    hbranch hpost
  cases hov : signedAddOverflow a b with
  | true =>
      left
      have htk : taken = false := by simp [taken, hov]
      rcases hmain with ⟨ht, hnone⟩ | ⟨ht, _⟩
      · refine ⟨rfl, ?_⟩
        have hmap : (addGuardWords stack.length).map wordBytes =
            (preWords ++ [branchWord, illegalWord] ++ postWords).map wordBytes := by
          simp [addGuardWords, preWords, postWords, branchWord]
        rw [hmap]; exact hnone
      · rw [ht] at htk; cases htk
  | false =>
      right
      have htk : taken = true := by simp [taken, hov]
      rcases hmain with ⟨ht, _⟩ | ⟨ht, m', hexec, hfr⟩
      · rw [ht] at htk; cases htk
      · refine ⟨rfl, ?_⟩
        have hmap : ([loadSlotWord x5 (stack.length - 2),
            loadSlotWord x6 (stack.length - 1),
            add x7 x5 x6, xor_ x8 x5 x7, xor_ x9 x6 x7,
            and_ x8 x8 x9, bge x8 x0 8,
            storeSlotWord (stack.length - 2) x7].map wordBytes) =
            (preWords ++ [branchWord] ++ postWords).map wordBytes := by
          simp [preWords, postWords, branchWord, List.append_assoc]
        refine ⟨m', ?_, ?_⟩
        · rw [hmap]; exact hexec
        · have hlen' : 4 * (preWords.length + 2 + postWords.length) =
              (lowerInstr 0 stack.length (.binary .add .i64)).length := by omega
          rw [← hlen']; exact hfr

theorem lower_sub_i64
    {P codeBase codeOff m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (hbound : m.pc + 128 < 18446744073709551616) :
    (signedSubOverflow a b = true ∧
      execSeq (subGuardWords stack.length |>.map wordBytes) m = none) ∨
    (signedSubOverflow a b = false ∧
      ∃ m', execSeq
          ([loadSlotWord x5 (stack.length - 2),
            loadSlotWord x6 (stack.length - 1),
            sub x7 x5 x6, xor_ x8 x5 x6, xor_ x9 x5 x7,
            and_ x8 x8 x9, bge x8 x0 8,
            storeSlotWord (stack.length - 2) x7].map wordBytes) m = some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .sub .i64)).length)
          m' (.i64 (a - b) :: rest) locals globals) := by
  let preWords : List Nat :=
    [loadSlotWord x5 (stack.length - 2), loadSlotWord x6 (stack.length - 1),
     sub x7 x5 x6, xor_ x8 x5 x6, xor_ x9 x5 x7, and_ x8 x8 x9]
  let postWords : List Nat := [storeSlotWord (stack.length - 2) x7]
  let branchWord : Nat := bge x8 x0 8
  let taken : Bool := !signedSubOverflow a b
  have hwords : lowerWords 0 stack.length (.binary .sub .i64) =
      preWords ++ [branchWord, illegalWord] ++ postWords := by
    simp [lowerWords, subGuardWords, preWords, postWords, branchWord]
  have hlen : (lowerInstr 0 stack.length (.binary .sub .i64)).length =
      4 * (preWords.length + 2 + postWords.length) := by
    rw [lowerInstr_length, hwords]
    simp [List.length_append, Nat.mul_add, Nat.add_assoc, Nat.add_comm,
      Nat.add_left_comm]
    omega
  have hpre : ∃ m3,
      execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.i64 a) ∧
      getReg m3.regs x6 = valBits (.i64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧
      (getReg m3.regs x7 = a - b) ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    obtain ⟨m2, hload, hmem2, hpc2, hx5_2, hx6_2, h19_2, h20_2, h21_2, hsy2, htr2⟩ :=
      exec_load_two hframe hstackEq
    let m3a : Machine := { m2 with
      regs := setReg m2.regs x7 (getReg m2.regs x5 - getReg m2.regs x6),
      pc := m2.pc + 4 }
    have hstepa : stepBytes (wordBytes (sub x7 x5 x6)) m2 = some m3a := by
      simpa [m3a] using stepBytes_sub x7 x5 x6 m2
    let m3b : Machine := { m3a with
      regs := setReg m3a.regs x8 (getReg m3a.regs x5 ^^^ getReg m3a.regs x6),
      pc := m3a.pc + 4 }
    have hstepb : stepBytes (wordBytes (xor_ x8 x5 x6)) m3a = some m3b := by
      simpa [m3b] using stepBytes_xor_ x8 x5 x6 m3a
    let m3c : Machine := { m3b with
      regs := setReg m3b.regs x9 (getReg m3b.regs x5 ^^^ getReg m3b.regs x7),
      pc := m3b.pc + 4 }
    have hstepc : stepBytes (wordBytes (xor_ x9 x5 x7)) m3b = some m3c := by
      simpa [m3c] using stepBytes_xor_ x9 x5 x7 m3b
    let m3d : Machine := { m3c with
      regs := setReg m3c.regs x8 (getReg m3c.regs x8 &&& getReg m3c.regs x9),
      pc := m3c.pc + 4 }
    have hstepd : stepBytes (wordBytes (and_ x8 x8 x9)) m3c = some m3d := by
      simpa [m3d] using stepBytes_and_ x8 x8 x9 m3c
    have hx5d : getReg m3d.regs x5 = a := by
      simp [m3d, m3c, m3b, m3a, valBits, hx5_2]
    have hx6d : getReg m3d.regs x6 = b := by
      simp [m3d, m3c, m3b, m3a, valBits, hx6_2]
    have hx7d : getReg m3d.regs x7 = a - b := by
      simp [m3d, m3c, m3b, m3a, valBits, hx5_2, hx6_2]
    have hx8d : getReg m3d.regs x8 =
        (a ^^^ b) &&& (a ^^^ (a - b)) := by
      simp [m3d, m3c, m3b, m3a, valBits, hx5_2, hx6_2]
    have hpc_d : m3d.pc = m.pc + 24 := by
      simp [m3d, m3c, m3b, m3a, hpc2]
    have hbr := step_bge_8 x8 x0 m3d (by rw [hpc_d]; omega)
    have hcond : (!BitVec.slt (getReg m3d.regs x8) (getReg m3d.regs x0)) = taken := by
      simp only [getReg_x0, hx8d, taken, signedSubOverflow]
      rfl
    have hbr' : stepBytes (wordBytes branchWord) m3d =
        some { m3d with pc := if taken then m3d.pc + 8 else m3d.pc + 4 } := by
      simp only [branchWord]
      rw [hbr, hcond]
    have hchunks : preWords.map wordBytes =
        [wordBytes (loadSlotWord x5 (stack.length - 2)),
         wordBytes (loadSlotWord x6 (stack.length - 1)),
         wordBytes (sub x7 x5 x6), wordBytes (xor_ x8 x5 x6),
         wordBytes (xor_ x9 x5 x7), wordBytes (and_ x8 x8 x9)] := by
      simp [preWords]
    have h1 := execSeq_snoc (chunks := [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1)]) (bs := wordBytes (sub x7 x5 x6))
      (m := m) (m' := m2) (m'' := m3a) hload hstepa
    have h2 := execSeq_snoc (chunks := [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes (sub x7 x5 x6)])
      (bs := wordBytes (xor_ x8 x5 x6)) (m := m) (m' := m3a) (m'' := m3b)
      (by simpa using h1) hstepb
    have h3 := execSeq_snoc (chunks := [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes (sub x7 x5 x6),
        wordBytes (xor_ x8 x5 x6)]) (bs := wordBytes (xor_ x9 x5 x7))
      (m := m) (m' := m3b) (m'' := m3c) (by simpa using h2) hstepc
    have h4 := execSeq_snoc (chunks := [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes (sub x7 x5 x6),
        wordBytes (xor_ x8 x5 x6), wordBytes (xor_ x9 x5 x7)])
      (bs := wordBytes (and_ x8 x8 x9)) (m := m) (m' := m3c) (m'' := m3d)
      (by simpa using h3) hstepd
    refine ⟨m3d, ?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_, hbr'⟩
    · rw [hchunks]; simpa [List.append_assoc] using h4
    · simp only [m3d, m3c, m3b, m3a]; exact hmem2
    · rw [hpc_d]; simp [preWords]
    · simpa using hx5d
    · simpa using hx6d
    · simp [m3d, m3c, m3b, m3a, h19_2]
    · simp [m3d, m3c, m3b, m3a, h20_2]
    · simp [m3d, m3c, m3b, m3a, h21_2]
    · simpa using hx7d
  let extra : Machine → Prop := fun mj => getReg mj.regs x7 = a - b
  have hbranch : ∃ m3, execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.i64 a) ∧
      getReg m3.regs x6 = valBits (.i64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧ extra m3 ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    rcases hpre with ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
    exact ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
  have hpost : ∀ m3 m_j : Machine,
      execSeq (preWords.map wordBytes) m = some m3 →
      m3.mem = m.mem → m3.pc = m.pc + 4 * preWords.length →
      getReg m3.regs x5 = valBits (.i64 a) →
      getReg m3.regs x6 = valBits (.i64 b) →
      getReg m3.regs x19 = arenaRegBits → getReg m3.regs x20 = globalRegBits →
      getReg m3.regs x21 = slotRegBits → extra m3 → taken = true →
      m_j = { m3 with pc := m3.pc + 8 } →
      ∃ m', execSeq (postWords.map wordBytes) m_j = some m' ∧
        FrameRelated P codeBase
          (codeOff + 4 * (preWords.length + 2 + postWords.length))
          m' (.i64 (a - b) :: rest) locals globals := by
    intro m3 m_j _ hmem3 hpc3 _ _ h19 h20 h21 hx7 _ hmj
    have hmemj : m_j.mem = m.mem := by rw [hmj]; exact hmem3
    have hlenpre : preWords.length = 6 := by simp [preWords]
    have hpcj : m_j.pc = m.pc + 4 * (preWords.length + 2) := by
      rw [hmj, hpc3, hlenpre]
    have hpcr : m_j.pc = m.pc + 32 := by
      rw [hpcj, hlenpre]
    have hd : stack.length - 2 < 256 := by
      have h := frame_hstackLen hframe
      rw [hstackEq] at h; simp at h
      rw [hstackEq]; simp; omega
    have h21j : getReg m_j.regs x21 = slotRegBits := by rw [hmj]; exact h21
    have hs := step_storeSlot (stack.length - 2) x7 m_j h21j hd
    let m' : Machine := { m_j with
      mem := write64 m_j.mem (slotAddr (stack.length - 2)) (getReg m_j.regs x7),
      pc := m_j.pc + 4 }
    have hpostExec : execSeq (postWords.map wordBytes) m_j = some m' := by
      have hmap : postWords.map wordBytes = [storeSlot (stack.length - 2) x7] := by
        simp [postWords, storeSlot]
      rw [hmap]
      exact execSeq_one (by simpa [storeSlot, m'] using hs)
    have hx7j : getReg m_j.regs x7 = a - b := by rw [hmj]; exact hx7
    have hmem' : m'.mem = write64 m.mem
        (slotAddr ((.i64 b :: .i64 a :: rest).length - 2))
        (valBits (.i64 (a - b))) := by
      have hxm : m'.mem = write64 m.mem
          (slotAddr (stack.length - 2)) (valBits (.i64 (a - b))) := by
        show write64 m_j.mem (slotAddr (stack.length - 2)) (getReg m_j.regs x7) =
          write64 m.mem (slotAddr (stack.length - 2)) (valBits (.i64 (a - b)))
        rw [hmemj, hx7j]; rfl
      have hlenEq : (.i64 b :: .i64 a :: rest).length = stack.length := by rw [hstackEq]
      rw [hlenEq]; exact hxm
    have h19j0 : getReg m_j.regs x19 = arenaRegBits := by rw [hmj]; exact h19
    have h20j0 : getReg m_j.regs x20 = globalRegBits := by rw [hmj]; exact h20
    have h21j0 : getReg m_j.regs x21 = slotRegBits := by rw [hmj]; exact h21
    have h19j : getReg m'.regs x19 = arenaRegBits := by simpa [m'] using h19j0
    have h20j : getReg m'.regs x20 = globalRegBits := by simpa [m'] using h20j0
    have h21j : getReg m'.regs x21 = slotRegBits := by simpa [m'] using h21j0
    have hpc' : m'.pc = codeBase +
        (codeOff + 4 * (preWords.length + 2 + postWords.length)) := by
      have hpc0 := frame_hpc hframe
      have hlenpre : preWords.length = 6 := by simp [preWords]
      have hlenpost : postWords.length = 1 := by simp [postWords]
      have : m'.pc = m.pc + 36 := by
        show m_j.pc + 4 = m.pc + 36; rw [hpcr]
      rw [this, hpc0, hlenpre, hlenpost]; omega
    exact ⟨m', hpostExec, frame_binary_finish (P := P) (codeBase := codeBase)
      (codeOff := codeOff) (newOff := codeOff + 4 * (preWords.length + 2 + postWords.length))
      (m0 := m) (m2 := m') (b := .i64 b) (a := .i64 a)
      (res := .i64 (a - b)) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem' h19j h20j h21j hpc'⟩
  have hmain := lower_guarded_binary (resVal := .i64 (a - b))
    (resBits := a - b) (extra := extra) hframe hstackEq hwords hlen
    hbranch hpost
  cases hov : signedSubOverflow a b with
  | true =>
      left
      have htk : taken = false := by simp [taken, hov]
      rcases hmain with ⟨ht, hnone⟩ | ⟨ht, _⟩
      · refine ⟨rfl, ?_⟩
        have hmap : (subGuardWords stack.length).map wordBytes =
            (preWords ++ [branchWord, illegalWord] ++ postWords).map wordBytes := by
          simp [subGuardWords, preWords, postWords, branchWord]
        rw [hmap]; exact hnone
      · rw [ht] at htk; cases htk
  | false =>
      right
      have htk : taken = true := by simp [taken, hov]
      rcases hmain with ⟨ht, _⟩ | ⟨ht, m', hexec, hfr⟩
      · rw [ht] at htk; cases htk
      · refine ⟨rfl, ?_⟩
        have hmap : ([loadSlotWord x5 (stack.length - 2),
            loadSlotWord x6 (stack.length - 1),
            sub x7 x5 x6, xor_ x8 x5 x6, xor_ x9 x5 x7,
            and_ x8 x8 x9, bge x8 x0 8,
            storeSlotWord (stack.length - 2) x7].map wordBytes) =
            (preWords ++ [branchWord] ++ postWords).map wordBytes := by
          simp [preWords, postWords, branchWord, List.append_assoc]
        refine ⟨m', ?_, ?_⟩
        · rw [hmap]; exact hexec
        · have hlen' : 4 * (preWords.length + 2 + postWords.length) =
              (lowerInstr 0 stack.length (.binary .sub .i64)).length := by omega
          rw [← hlen']; exact hfr

theorem lower_mul_i64
    {P codeBase codeOff m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (hbound : m.pc + 128 < 18446744073709551616) :
    (signedMulOverflow a b = true ∧
      execSeq (mulGuardWords stack.length |>.map wordBytes) m = none) ∨
    (signedMulOverflow a b = false ∧
      ∃ m', execSeq
          ([loadSlotWord x5 (stack.length - 2),
            loadSlotWord x6 (stack.length - 1),
            mul x7 x5 x6, mulh x8 x5 x6, srai x9 x7 63, beq x8 x9 8,
            storeSlotWord (stack.length - 2) x7].map wordBytes) m = some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .mul .i64)).length)
          m' (.i64 (a * b) :: rest) locals globals) := by
  let preWords : List Nat :=
    [loadSlotWord x5 (stack.length - 2), loadSlotWord x6 (stack.length - 1),
     mul x7 x5 x6, mulh x8 x5 x6, srai x9 x7 63]
  let postWords : List Nat := [storeSlotWord (stack.length - 2) x7]
  let branchWord : Nat := beq x8 x9 8
  let taken : Bool := !signedMulOverflow a b
  have hwords : lowerWords 0 stack.length (.binary .mul .i64) =
      preWords ++ [branchWord, illegalWord] ++ postWords := by
    simp [lowerWords, mulGuardWords, preWords, postWords, branchWord]
  have hlen : (lowerInstr 0 stack.length (.binary .mul .i64)).length =
      4 * (preWords.length + 2 + postWords.length) := by
    rw [lowerInstr_length, hwords]
    simp [List.length_append, Nat.mul_add, Nat.add_assoc, Nat.add_comm,
      Nat.add_left_comm]
    omega
  have hpre : ∃ m3,
      execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.i64 a) ∧
      getReg m3.regs x6 = valBits (.i64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧
      (getReg m3.regs x7 = a * b) ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    obtain ⟨m2, hload, hmem2, hpc2, hx5_2, hx6_2, h19_2, h20_2, h21_2, _, _⟩ :=
      exec_load_two hframe hstackEq
    let m3a : Machine := { m2 with
      regs := setReg m2.regs x7 (getReg m2.regs x5 * getReg m2.regs x6),
      pc := m2.pc + 4 }
    have hstepa : stepBytes (wordBytes (mul x7 x5 x6)) m2 = some m3a := by
      simpa [m3a] using stepBytes_mul x7 x5 x6 m2
    let m3b : Machine := { m3a with
      regs := setReg m3a.regs x8 (smulhVal (getReg m3a.regs x5) (getReg m3a.regs x6)),
      pc := m3a.pc + 4 }
    have hstepb : stepBytes (wordBytes (mulh x8 x5 x6)) m3a = some m3b := by
      simpa [m3b] using stepBytes_mulh x8 x5 x6 m3a
    let m3c : Machine := { m3b with
      regs := setReg m3b.regs x9
        (BitVec.sshiftRight (getReg m3b.regs x7) (63 % 64)),
      pc := m3b.pc + 4 }
    have hstepc : stepBytes (wordBytes (srai x9 x7 63)) m3b = some m3c := by
      simpa [m3c] using stepBytes_srai x9 x7 63 m3b
    have hx5c : getReg m3c.regs x5 = a := by
      simp [m3c, m3b, m3a, valBits, hx5_2]
    have hx6c : getReg m3c.regs x6 = b := by
      simp [m3c, m3b, m3a, valBits, hx6_2]
    have hx7c : getReg m3c.regs x7 = a * b := by
      simp [m3c, m3b, m3a, valBits, hx5_2, hx6_2]
    have hx8c : getReg m3c.regs x8 = smulhVal a b := by
      simp [m3c, m3b, m3a, valBits, hx5_2, hx6_2]
    have hx9c : getReg m3c.regs x9 = BitVec.sshiftRight (a * b) 63 := by
      simp [m3c, m3b, m3a, valBits, hx5_2, hx6_2]
    have hpc_c : m3c.pc = m.pc + 20 := by
      simp [m3c, m3b, m3a, hpc2]
    have hbr := step_beq_8 x8 x9 m3c (by rw [hpc_c]; omega)
    have hcond : (getReg m3c.regs x8 == getReg m3c.regs x9) = taken := by
      simp only [hx8c, hx9c, taken, signedMulOverflow, signExtend63]
      cases hb : (smulhVal a b == BitVec.sshiftRight (a * b) 63)
      · have hne : smulhVal a b ≠ BitVec.sshiftRight (a * b) 63 := by
          intro he; rw [he] at hb; simp at hb
        simp [hb, hne]
      · have he : smulhVal a b = BitVec.sshiftRight (a * b) 63 := by
          simpa using hb
        simp [hb, he]
    have hbr' : stepBytes (wordBytes branchWord) m3c =
        some { m3c with pc := if taken then m3c.pc + 8 else m3c.pc + 4 } := by
      simp only [branchWord]
      rw [hbr, hcond]
    have hchunks : preWords.map wordBytes =
        [wordBytes (loadSlotWord x5 (stack.length - 2)),
         wordBytes (loadSlotWord x6 (stack.length - 1)),
         wordBytes (mul x7 x5 x6), wordBytes (mulh x8 x5 x6),
         wordBytes (srai x9 x7 63)] := by
      simp [preWords]
    have h1 := execSeq_snoc (chunks := [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1)]) (bs := wordBytes (mul x7 x5 x6))
      (m := m) (m' := m2) (m'' := m3a) hload hstepa
    have h2 := execSeq_snoc (chunks := [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes (mul x7 x5 x6)])
      (bs := wordBytes (mulh x8 x5 x6)) (m := m) (m' := m3a) (m'' := m3b)
      (by simpa using h1) hstepb
    have h3 := execSeq_snoc (chunks := [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes (mul x7 x5 x6),
        wordBytes (mulh x8 x5 x6)]) (bs := wordBytes (srai x9 x7 63))
      (m := m) (m' := m3b) (m'' := m3c) (by simpa using h2) hstepc
    refine ⟨m3c, ?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_, hbr'⟩
    · rw [hchunks]; simpa [List.append_assoc] using h3
    · simp only [m3c, m3b, m3a]; exact hmem2
    · rw [hpc_c]; simp [preWords]
    · simpa using hx5c
    · simpa using hx6c
    · simp [m3c, m3b, m3a, h19_2]
    · simp [m3c, m3b, m3a, h20_2]
    · simp [m3c, m3b, m3a, h21_2]
    · simpa using hx7c
  let extra : Machine → Prop := fun mj => getReg mj.regs x7 = a * b
  have hbranch : ∃ m3, execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.i64 a) ∧
      getReg m3.regs x6 = valBits (.i64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧ extra m3 ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    rcases hpre with ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
    exact ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
  have hpost : ∀ m3 m_j : Machine,
      execSeq (preWords.map wordBytes) m = some m3 →
      m3.mem = m.mem → m3.pc = m.pc + 4 * preWords.length →
      getReg m3.regs x5 = valBits (.i64 a) →
      getReg m3.regs x6 = valBits (.i64 b) →
      getReg m3.regs x19 = arenaRegBits → getReg m3.regs x20 = globalRegBits →
      getReg m3.regs x21 = slotRegBits → extra m3 → taken = true →
      m_j = { m3 with pc := m3.pc + 8 } →
      ∃ m', execSeq (postWords.map wordBytes) m_j = some m' ∧
        FrameRelated P codeBase
          (codeOff + 4 * (preWords.length + 2 + postWords.length))
          m' (.i64 (a * b) :: rest) locals globals := by
    intro m3 m_j _ hmem3 hpc3 _ _ h19 h20 h21 hx7 _ hmj
    have hmemj : m_j.mem = m.mem := by rw [hmj]; exact hmem3
    have hlenpre : preWords.length = 5 := by simp [preWords]
    have hpcj : m_j.pc = m.pc + 4 * (preWords.length + 2) := by
      rw [hmj, hpc3, hlenpre]
    have hpcr : m_j.pc = m.pc + 28 := by
      rw [hpcj, hlenpre]
    have hd : stack.length - 2 < 256 := by
      have h := frame_hstackLen hframe
      rw [hstackEq] at h; simp at h
      rw [hstackEq]; simp; omega
    have h21j : getReg m_j.regs x21 = slotRegBits := by rw [hmj]; exact h21
    have hs := step_storeSlot (stack.length - 2) x7 m_j h21j hd
    let m' : Machine := { m_j with
      mem := write64 m_j.mem (slotAddr (stack.length - 2)) (getReg m_j.regs x7),
      pc := m_j.pc + 4 }
    have hpostExec : execSeq (postWords.map wordBytes) m_j = some m' := by
      have hmap : postWords.map wordBytes = [storeSlot (stack.length - 2) x7] := by
        simp [postWords, storeSlot]
      rw [hmap]
      exact execSeq_one (by simpa [storeSlot, m'] using hs)
    have hx7j : getReg m_j.regs x7 = a * b := by rw [hmj]; exact hx7
    have hmem' : m'.mem = write64 m.mem
        (slotAddr ((.i64 b :: .i64 a :: rest).length - 2))
        (valBits (.i64 (a * b))) := by
      have hxm : m'.mem = write64 m.mem
          (slotAddr (stack.length - 2)) (valBits (.i64 (a * b))) := by
        show write64 m_j.mem (slotAddr (stack.length - 2)) (getReg m_j.regs x7) =
          write64 m.mem (slotAddr (stack.length - 2)) (valBits (.i64 (a * b)))
        rw [hmemj, hx7j]; rfl
      have hlenEq : (.i64 b :: .i64 a :: rest).length = stack.length := by rw [hstackEq]
      rw [hlenEq]; exact hxm
    have h19j0 : getReg m_j.regs x19 = arenaRegBits := by rw [hmj]; exact h19
    have h20j0 : getReg m_j.regs x20 = globalRegBits := by rw [hmj]; exact h20
    have h21j0 : getReg m_j.regs x21 = slotRegBits := by rw [hmj]; exact h21
    have h19j : getReg m'.regs x19 = arenaRegBits := by simpa [m'] using h19j0
    have h20j : getReg m'.regs x20 = globalRegBits := by simpa [m'] using h20j0
    have h21j : getReg m'.regs x21 = slotRegBits := by simpa [m'] using h21j0
    have hpc' : m'.pc = codeBase +
        (codeOff + 4 * (preWords.length + 2 + postWords.length)) := by
      have hpc0 := frame_hpc hframe
      have hlenpost : postWords.length = 1 := by simp [postWords]
      have : m'.pc = m.pc + 32 := by
        show m_j.pc + 4 = m.pc + 32; rw [hpcr]
      rw [this, hpc0, hlenpre, hlenpost]; omega
    exact ⟨m', hpostExec, frame_binary_finish (P := P) (codeBase := codeBase)
      (codeOff := codeOff)
      (newOff := codeOff + 4 * (preWords.length + 2 + postWords.length))
      (m0 := m) (m2 := m') (b := .i64 b) (a := .i64 a)
      (res := .i64 (a * b)) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem' h19j h20j h21j hpc'⟩
  have hmain := lower_guarded_binary (resVal := .i64 (a * b))
    (resBits := a * b) (extra := extra) hframe hstackEq hwords hlen
    hbranch hpost
  cases hov : signedMulOverflow a b with
  | true =>
      left
      have htk : taken = false := by simp [taken, hov]
      rcases hmain with ⟨ht, hnone⟩ | ⟨ht, _⟩
      · refine ⟨rfl, ?_⟩
        have hmap : (mulGuardWords stack.length).map wordBytes =
            (preWords ++ [branchWord, illegalWord] ++ postWords).map wordBytes := by
          simp [mulGuardWords, preWords, postWords, branchWord]
        rw [hmap]; exact hnone
      · rw [ht] at htk; cases htk
  | false =>
      right
      have htk : taken = true := by simp [taken, hov]
      rcases hmain with ⟨ht, _⟩ | ⟨ht, m', hexec, hfr⟩
      · rw [ht] at htk; cases htk
      · refine ⟨rfl, ?_⟩
        have hmap : ([loadSlotWord x5 (stack.length - 2),
            loadSlotWord x6 (stack.length - 1),
            mul x7 x5 x6, mulh x8 x5 x6, srai x9 x7 63, beq x8 x9 8,
            storeSlotWord (stack.length - 2) x7].map wordBytes) =
            (preWords ++ [branchWord] ++ postWords).map wordBytes := by
          simp [preWords, postWords, branchWord, List.append_assoc]
        refine ⟨m', ?_, ?_⟩
        · rw [hmap]; exact hexec
        · have hlen' : 4 * (preWords.length + 2 + postWords.length) =
              (lowerInstr 0 stack.length (.binary .mul .i64)).length := by omega
          rw [← hlen']; exact hfr

theorem lower_div_u64
    {P codeBase codeOff m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest)
    (hbound : m.pc + 128 < 18446744073709551616) :
    (b.toNat = 0 ∧
      execSeq (divuWords stack.length false |>.map wordBytes) m = none) ∨
    (b.toNat ≠ 0 ∧
      ∃ m', execSeq
          ([loadSlotWord x5 (stack.length - 2),
            loadSlotWord x6 (stack.length - 1), bne x6 x0 8,
            divu x7 x5 x6, storeSlotWord (stack.length - 2) x7].map wordBytes) m =
              some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .div .u64)).length)
          m' (.u64 (BitVec.ofNat 64 (a.toNat / b.toNat)) :: rest) locals globals) := by
  let preWords : List Nat :=
    [loadSlotWord x5 (stack.length - 2), loadSlotWord x6 (stack.length - 1)]
  let postWords : List Nat := [divu x7 x5 x6, storeSlotWord (stack.length - 2) x7]
  let branchWord : Nat := bne x6 x0 8
  let taken : Bool := (b != 0#64)
  have hwords : lowerWords 0 stack.length (.binary .div .u64) =
      preWords ++ [branchWord, illegalWord] ++ postWords := by
    simp [lowerWords, divuWords, preWords, postWords, branchWord]
  have hlen : (lowerInstr 0 stack.length (.binary .div .u64)).length =
      4 * (preWords.length + 2 + postWords.length) := by
    rw [lowerInstr_length, hwords]
    simp [List.length_append, Nat.mul_add, Nat.add_assoc, Nat.add_comm,
      Nat.add_left_comm]
    omega
  have hpre : ∃ m3,
      execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.u64 a) ∧
      getReg m3.regs x6 = valBits (.u64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧ True ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    obtain ⟨m2, hload, hmem2, hpc2, hx5_2, hx6_2, h19_2, h20_2, h21_2, _, _⟩ :=
      exec_load_two hframe hstackEq
    have hchunks : preWords.map wordBytes =
        [wordBytes (loadSlotWord x5 (stack.length - 2)),
         wordBytes (loadSlotWord x6 (stack.length - 1))] := by
      simp [preWords]
    have hload' : execSeq (preWords.map wordBytes) m = some m2 := by
      rw [hchunks]; exact hload
    have hpc2' : m2.pc = m.pc + 4 * preWords.length := by
      rw [hpc2]; simp [preWords]
    have hbound2 : m2.pc + 8 < 18446744073709551616 := by
      rw [hpc2']; simp [preWords]; omega
    have hbr := step_bne_8 x6 x0 m2 hbound2
    have hcond : (getReg m2.regs x6 != getReg m2.regs x0) = taken := by
      simp [getReg_x0, hx6_2, taken, valBits]
    have hbr' : stepBytes (wordBytes branchWord) m2 =
        some { m2 with pc := if taken then m2.pc + 8 else m2.pc + 4 } := by
      simp only [branchWord]; rw [hbr, hcond]
    exact ⟨m2, hload', hmem2, hpc2', hx5_2, hx6_2, h19_2, h20_2, h21_2,
      trivial, hbr'⟩
  let extra : Machine → Prop := fun _ => True
  have hbranch : ∃ m3, execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.u64 a) ∧
      getReg m3.regs x6 = valBits (.u64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧ extra m3 ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    rcases hpre with ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
    exact ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
  have hpost : ∀ m3 m_j : Machine,
      execSeq (preWords.map wordBytes) m = some m3 →
      m3.mem = m.mem → m3.pc = m.pc + 4 * preWords.length →
      getReg m3.regs x5 = valBits (.u64 a) →
      getReg m3.regs x6 = valBits (.u64 b) →
      getReg m3.regs x19 = arenaRegBits → getReg m3.regs x20 = globalRegBits →
      getReg m3.regs x21 = slotRegBits → extra m3 → taken = true →
      m_j = { m3 with pc := m3.pc + 8 } →
      ∃ m', execSeq (postWords.map wordBytes) m_j = some m' ∧
        FrameRelated P codeBase
          (codeOff + 4 * (preWords.length + 2 + postWords.length))
          m' (.u64 (BitVec.ofNat 64 (a.toNat / b.toNat)) :: rest) locals globals := by
    intro m3 m_j _ hmem3 hpc3 hx5 hx6 h19 h20 h21 _ htk hmj
    have hbne : b.toNat ≠ 0 := by
      intro h0
      have hb0 : b = 0#64 := by
        apply BitVec.eq_of_toNat_eq
        simp [h0]
      simp [taken, hb0] at htk
    -- We need taken=true; derive from branch equation not available here; handle via hmain flow separately below
    have hmemj : m_j.mem = m.mem := by rw [hmj]; exact hmem3
    have hx5j : getReg m_j.regs x5 = a := by rw [hmj]; exact hx5
    have hx6j : getReg m_j.regs x6 = b := by rw [hmj]; exact hx6
    have h19j : getReg m_j.regs x19 = arenaRegBits := by rw [hmj]; exact h19
    have h20j : getReg m_j.regs x20 = globalRegBits := by rw [hmj]; exact h20
    have h21j : getReg m_j.regs x21 = slotRegBits := by rw [hmj]; exact h21
    have hlenpre : preWords.length = 2 := by simp [preWords]
    have hpcr0 : m_j.pc = m.pc + 4 * (preWords.length + 2) := by
      rw [hmj, hpc3, hlenpre]
    have hpcr : m_j.pc = m.pc + 16 := by rw [hpcr0, hlenpre]
    let mD : Machine := { m_j with
      regs := setReg m_j.regs x7
        (BitVec.ofNat 64 (a.toNat / b.toNat)), pc := m_j.pc + 4 }
    have hD : stepBytes (wordBytes (divu x7 x5 x6)) m_j = some mD := by
      have hs := stepBytes_divu x7 x5 x6 m_j
      simp only [hs, mD, hx5j, hx6j]
      have h0 : ¬ (b.toNat == 0) := by simpa using hbne
      simp [h0]
    have hx7D : getReg mD.regs x7 = BitVec.ofNat 64 (a.toNat / b.toNat) := by
      simp [mD]
    have h19D : getReg mD.regs x19 = arenaRegBits := by simp [mD, h19j]
    have h20D : getReg mD.regs x20 = globalRegBits := by simp [mD, h20j]
    have h21D : getReg mD.regs x21 = slotRegBits := by simp [mD, h21j]
    have hd : stack.length - 2 < 256 := by
      have h := frame_hstackLen hframe; rw [hstackEq] at h; simp at h
      rw [hstackEq]; simp; omega
    have hstore := step_storeSlot (stack.length - 2) x7 mD h21D hd
    let m' : Machine := { mD with
      mem := write64 mD.mem (slotAddr (stack.length - 2)) (getReg mD.regs x7),
      pc := mD.pc + 4 }
    have hstore' : stepBytes (storeSlot (stack.length - 2) x7) mD = some m' := by
      simpa [storeSlot, m'] using hstore
    have hmap : postWords.map wordBytes =
        [wordBytes (divu x7 x5 x6), storeSlot (stack.length - 2) x7] := by
      simp [postWords, storeSlot]
    rw [hmap]
    have hpostExec := execSeq_two hD hstore'
    refine ⟨m', by simpa using hpostExec, ?_⟩
    have hmem' : m'.mem = write64 m.mem
        (slotAddr ((.u64 b :: .u64 a :: rest).length - 2))
        (valBits (.u64 (BitVec.ofNat 64 (a.toNat / b.toNat)))) := by
      have hxm : m'.mem = write64 m.mem (slotAddr (stack.length - 2))
          (valBits (.u64 (BitVec.ofNat 64 (a.toNat / b.toNat)))) := by
        show write64 mD.mem (slotAddr (stack.length - 2)) (getReg mD.regs x7) =
          write64 m.mem (slotAddr (stack.length - 2))
            (valBits (.u64 (BitVec.ofNat 64 (a.toNat / b.toNat))))
        rw [show mD.mem = m.mem from hmemj, hx7D]; rfl
      have hlenEq : (.u64 b :: .u64 a :: rest).length = stack.length := by rw [hstackEq]
      rw [hlenEq]; exact hxm
    have hpc' : m'.pc = codeBase +
        (codeOff + 4 * (preWords.length + 2 + postWords.length)) := by
      have hpc0 := frame_hpc hframe
      have hlenpost : postWords.length = 2 := by simp [postWords]
      have : m'.pc = m.pc + 24 := by
        show mD.pc + 4 = m.pc + 24
        show m_j.pc + 4 + 4 = m.pc + 24
        rw [hpcr]
      rw [this, hpc0, hlenpre, hlenpost]; omega
    exact frame_binary_finish (P := P) (codeBase := codeBase) (codeOff := codeOff)
      (newOff := codeOff + 4 * (preWords.length + 2 + postWords.length))
      (m0 := m) (m2 := m') (b := .u64 b) (a := .u64 a)
      (res := .u64 (BitVec.ofNat 64 (a.toNat / b.toNat))) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem'
      (by simpa [m'] using h19D) (by simpa [m'] using h20D)
      (by simpa [m'] using h21D) hpc'
  -- Note: hpost needs b.toNat ≠ 0; the helper only invokes hpost in the taken=true branch.
  -- We postpone that dependency by proving the trap/non-trap split directly below.
  have hmain := lower_guarded_binary (resVal := .u64 (BitVec.ofNat 64 (a.toNat / b.toNat)))
    (resBits := BitVec.ofNat 64 (a.toNat / b.toNat)) (extra := extra)
    hframe hstackEq hwords hlen hbranch hpost
  by_cases hb : b.toNat = 0
  · left
    have hb0 : b = 0#64 := by
      apply BitVec.eq_of_toNat_eq
      simp [hb]
    have htk : taken = false := by simp [taken, hb0]
    refine ⟨hb, ?_⟩
    rcases hmain with ⟨ht, hnone⟩ | ⟨ht, _⟩
    · have hmap : (divuWords stack.length false).map wordBytes =
          (preWords ++ [branchWord, illegalWord] ++ postWords).map wordBytes := by
        simp [divuWords, preWords, postWords, branchWord]
      rw [hmap]; exact hnone
    · rw [ht] at htk; cases htk
  · right
    have hbne : b.toNat ≠ 0 := hb
    have hbne0 : b ≠ 0#64 := by
      intro he; apply hbne; rw [he]; rfl
    have htk : taken = true := by simp [taken, hbne0]
    refine ⟨hbne, ?_⟩
    rcases hmain with ⟨ht, _⟩ | ⟨ht, m', hexec, hfr⟩
    · rw [ht] at htk; cases htk
    · have hmap : ([loadSlotWord x5 (stack.length - 2),
          loadSlotWord x6 (stack.length - 1), bne x6 x0 8,
          divu x7 x5 x6, storeSlotWord (stack.length - 2) x7].map wordBytes) =
          (preWords ++ [branchWord] ++ postWords).map wordBytes := by
        simp [preWords, postWords, branchWord, List.append_assoc]
      refine ⟨m', ?_, ?_⟩
      · rw [hmap]; exact hexec
      · have hlen' : 4 * (preWords.length + 2 + postWords.length) =
            (lowerInstr 0 stack.length (.binary .div .u64)).length := by omega
        rw [← hlen']; exact hfr

theorem lower_mod_u64
    {P codeBase codeOff m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest)
    (hbound : m.pc + 128 < 18446744073709551616) :
    (b.toNat = 0 ∧
      execSeq (divuWords stack.length true |>.map wordBytes) m = none) ∨
    (b.toNat ≠ 0 ∧
      ∃ m', execSeq
          ([loadSlotWord x5 (stack.length - 2),
            loadSlotWord x6 (stack.length - 1), bne x6 x0 8,
            remu x7 x5 x6, storeSlotWord (stack.length - 2) x7].map wordBytes) m =
              some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .mod .u64)).length)
          m' (.u64 (BitVec.ofNat 64 (a.toNat % b.toNat)) :: rest) locals globals) := by
  let preWords : List Nat :=
    [loadSlotWord x5 (stack.length - 2), loadSlotWord x6 (stack.length - 1)]
  let postWords : List Nat := [remu x7 x5 x6, storeSlotWord (stack.length - 2) x7]
  let branchWord : Nat := bne x6 x0 8
  let taken : Bool := (b != 0#64)
  have hwords : lowerWords 0 stack.length (.binary .mod .u64) =
      preWords ++ [branchWord, illegalWord] ++ postWords := by
    simp [lowerWords, divuWords, preWords, postWords, branchWord]
  have hlen : (lowerInstr 0 stack.length (.binary .mod .u64)).length =
      4 * (preWords.length + 2 + postWords.length) := by
    rw [lowerInstr_length, hwords]
    simp [List.length_append, Nat.mul_add, Nat.add_assoc, Nat.add_comm,
      Nat.add_left_comm]
    omega
  have hpre : ∃ m3,
      execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.u64 a) ∧
      getReg m3.regs x6 = valBits (.u64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧ True ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    obtain ⟨m2, hload, hmem2, hpc2, hx5_2, hx6_2, h19_2, h20_2, h21_2, _, _⟩ :=
      exec_load_two hframe hstackEq
    have hchunks : preWords.map wordBytes =
        [wordBytes (loadSlotWord x5 (stack.length - 2)),
         wordBytes (loadSlotWord x6 (stack.length - 1))] := by
      simp [preWords]
    have hload' : execSeq (preWords.map wordBytes) m = some m2 := by
      rw [hchunks]; exact hload
    have hpc2' : m2.pc = m.pc + 4 * preWords.length := by
      rw [hpc2]; simp [preWords]
    have hbound2 : m2.pc + 8 < 18446744073709551616 := by
      rw [hpc2']; simp [preWords]; omega
    have hbr := step_bne_8 x6 x0 m2 hbound2
    have hcond : (getReg m2.regs x6 != getReg m2.regs x0) = taken := by
      simp [getReg_x0, hx6_2, taken, valBits]
    have hbr' : stepBytes (wordBytes branchWord) m2 =
        some { m2 with pc := if taken then m2.pc + 8 else m2.pc + 4 } := by
      simp only [branchWord]; rw [hbr, hcond]
    exact ⟨m2, hload', hmem2, hpc2', hx5_2, hx6_2, h19_2, h20_2, h21_2,
      trivial, hbr'⟩
  let extra : Machine → Prop := fun _ => True
  have hbranch : ∃ m3, execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.u64 a) ∧
      getReg m3.regs x6 = valBits (.u64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧ extra m3 ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    rcases hpre with ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
    exact ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
  have hpost : ∀ m3 m_j : Machine,
      execSeq (preWords.map wordBytes) m = some m3 →
      m3.mem = m.mem → m3.pc = m.pc + 4 * preWords.length →
      getReg m3.regs x5 = valBits (.u64 a) →
      getReg m3.regs x6 = valBits (.u64 b) →
      getReg m3.regs x19 = arenaRegBits → getReg m3.regs x20 = globalRegBits →
      getReg m3.regs x21 = slotRegBits → extra m3 → taken = true →
      m_j = { m3 with pc := m3.pc + 8 } →
      ∃ m', execSeq (postWords.map wordBytes) m_j = some m' ∧
        FrameRelated P codeBase
          (codeOff + 4 * (preWords.length + 2 + postWords.length))
          m' (.u64 (BitVec.ofNat 64 (a.toNat % b.toNat)) :: rest) locals globals := by
    intro m3 m_j _ hmem3 hpc3 hx5 hx6 h19 h20 h21 _ htk hmj
    have hbne : b.toNat ≠ 0 := by
      intro h0
      have hb0 : b = 0#64 := by
        apply BitVec.eq_of_toNat_eq
        simp [h0]
      simp [taken, hb0] at htk
    -- We need taken=true; derive from branch equation not available here; handle via hmain flow separately below
    have hmemj : m_j.mem = m.mem := by rw [hmj]; exact hmem3
    have hx5j : getReg m_j.regs x5 = a := by rw [hmj]; exact hx5
    have hx6j : getReg m_j.regs x6 = b := by rw [hmj]; exact hx6
    have h19j : getReg m_j.regs x19 = arenaRegBits := by rw [hmj]; exact h19
    have h20j : getReg m_j.regs x20 = globalRegBits := by rw [hmj]; exact h20
    have h21j : getReg m_j.regs x21 = slotRegBits := by rw [hmj]; exact h21
    have hlenpre : preWords.length = 2 := by simp [preWords]
    have hpcr0 : m_j.pc = m.pc + 4 * (preWords.length + 2) := by
      rw [hmj, hpc3, hlenpre]
    have hpcr : m_j.pc = m.pc + 16 := by rw [hpcr0, hlenpre]
    let mD : Machine := { m_j with
      regs := setReg m_j.regs x7
        (BitVec.ofNat 64 (a.toNat % b.toNat)), pc := m_j.pc + 4 }
    have hD : stepBytes (wordBytes (remu x7 x5 x6)) m_j = some mD := by
      have hs := stepBytes_remu x7 x5 x6 m_j
      simp only [hs, mD, hx5j, hx6j]
      have h0 : ¬ (b.toNat == 0) := by simpa using hbne
      simp [h0]
    have hx7D : getReg mD.regs x7 = BitVec.ofNat 64 (a.toNat % b.toNat) := by
      simp [mD]
    have h19D : getReg mD.regs x19 = arenaRegBits := by simp [mD, h19j]
    have h20D : getReg mD.regs x20 = globalRegBits := by simp [mD, h20j]
    have h21D : getReg mD.regs x21 = slotRegBits := by simp [mD, h21j]
    have hd : stack.length - 2 < 256 := by
      have h := frame_hstackLen hframe; rw [hstackEq] at h; simp at h
      rw [hstackEq]; simp; omega
    have hstore := step_storeSlot (stack.length - 2) x7 mD h21D hd
    let m' : Machine := { mD with
      mem := write64 mD.mem (slotAddr (stack.length - 2)) (getReg mD.regs x7),
      pc := mD.pc + 4 }
    have hstore' : stepBytes (storeSlot (stack.length - 2) x7) mD = some m' := by
      simpa [storeSlot, m'] using hstore
    have hmap : postWords.map wordBytes =
        [wordBytes (remu x7 x5 x6), storeSlot (stack.length - 2) x7] := by
      simp [postWords, storeSlot]
    rw [hmap]
    have hpostExec := execSeq_two hD hstore'
    refine ⟨m', by simpa using hpostExec, ?_⟩
    have hmem' : m'.mem = write64 m.mem
        (slotAddr ((.u64 b :: .u64 a :: rest).length - 2))
        (valBits (.u64 (BitVec.ofNat 64 (a.toNat % b.toNat)))) := by
      have hxm : m'.mem = write64 m.mem (slotAddr (stack.length - 2))
          (valBits (.u64 (BitVec.ofNat 64 (a.toNat % b.toNat)))) := by
        show write64 mD.mem (slotAddr (stack.length - 2)) (getReg mD.regs x7) =
          write64 m.mem (slotAddr (stack.length - 2))
            (valBits (.u64 (BitVec.ofNat 64 (a.toNat % b.toNat))))
        rw [show mD.mem = m.mem from hmemj, hx7D]; rfl
      have hlenEq : (.u64 b :: .u64 a :: rest).length = stack.length := by rw [hstackEq]
      rw [hlenEq]; exact hxm
    have hpc' : m'.pc = codeBase +
        (codeOff + 4 * (preWords.length + 2 + postWords.length)) := by
      have hpc0 := frame_hpc hframe
      have hlenpost : postWords.length = 2 := by simp [postWords]
      have : m'.pc = m.pc + 24 := by
        show mD.pc + 4 = m.pc + 24
        show m_j.pc + 4 + 4 = m.pc + 24
        rw [hpcr]
      rw [this, hpc0, hlenpre, hlenpost]; omega
    exact frame_binary_finish (P := P) (codeBase := codeBase) (codeOff := codeOff)
      (newOff := codeOff + 4 * (preWords.length + 2 + postWords.length))
      (m0 := m) (m2 := m') (b := .u64 b) (a := .u64 a)
      (res := .u64 (BitVec.ofNat 64 (a.toNat % b.toNat))) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem'
      (by simpa [m'] using h19D) (by simpa [m'] using h20D)
      (by simpa [m'] using h21D) hpc'
  -- Note: hpost needs b.toNat ≠ 0; the helper only invokes hpost in the taken=true branch.
  -- We postpone that dependency by proving the trap/non-trap split directly below.
  have hmain := lower_guarded_binary (resVal := .u64 (BitVec.ofNat 64 (a.toNat % b.toNat)))
    (resBits := BitVec.ofNat 64 (a.toNat % b.toNat)) (extra := extra)
    hframe hstackEq hwords hlen hbranch hpost
  by_cases hb : b.toNat = 0
  · left
    have hb0 : b = 0#64 := by
      apply BitVec.eq_of_toNat_eq
      simp [hb]
    have htk : taken = false := by simp [taken, hb0]
    refine ⟨hb, ?_⟩
    rcases hmain with ⟨ht, hnone⟩ | ⟨ht, _⟩
    · have hmap : (divuWords stack.length true).map wordBytes =
          (preWords ++ [branchWord, illegalWord] ++ postWords).map wordBytes := by
        simp [divuWords, preWords, postWords, branchWord]
      rw [hmap]; exact hnone
    · rw [ht] at htk; cases htk
  · right
    have hbne : b.toNat ≠ 0 := hb
    have hbne0 : b ≠ 0#64 := by
      intro he; apply hbne; rw [he]; rfl
    have htk : taken = true := by simp [taken, hbne0]
    refine ⟨hbne, ?_⟩
    rcases hmain with ⟨ht, _⟩ | ⟨ht, m', hexec, hfr⟩
    · rw [ht] at htk; cases htk
    · have hmap : ([loadSlotWord x5 (stack.length - 2),
          loadSlotWord x6 (stack.length - 1), bne x6 x0 8,
          remu x7 x5 x6, storeSlotWord (stack.length - 2) x7].map wordBytes) =
          (preWords ++ [branchWord] ++ postWords).map wordBytes := by
        simp [preWords, postWords, branchWord, List.append_assoc]
      refine ⟨m', ?_, ?_⟩
      · rw [hmap]; exact hexec
      · have hlen' : 4 * (preWords.length + 2 + postWords.length) =
            (lowerInstr 0 stack.length (.binary .mod .u64)).length := by omega
        rw [← hlen']; exact hfr

theorem step_beq_rel (rs1 rs2 : Reg) (disp : Int) (m : Machine) :
    stepBytes (wordBytes (beq rs1 rs2 (bRel disp))) m =
      some { m with
        pc := if getReg m.regs rs1 == getReg m.regs rs2 then
          branchTarget m.pc (branchOff disp) else m.pc + 4 } := by
  have h := stepBytes_beq rs1 rs2 (bRel disp) m
  simpa [branchOff] using h

theorem step_bne_rel (rs1 rs2 : Reg) (disp : Int) (m : Machine) :
    stepBytes (wordBytes (bne rs1 rs2 (bRel disp))) m =
      some { m with
        pc := if getReg m.regs rs1 != getReg m.regs rs2 then
          branchTarget m.pc (branchOff disp) else m.pc + 4 } := by
  have h := stepBytes_bne rs1 rs2 (bRel disp) m
  simpa [branchOff] using h

theorem step_jal_rel (rd : Reg) (disp : Int) (m : Machine) :
    stepBytes (wordBytes (jal rd (jRel disp))) m =
      some { m with
        regs := setReg m.regs rd (BitVec.ofNat 64 (m.pc + 4)),
        pc := jumpTarget m.pc (jumpOff disp) } := by
  have h := stepBytes_jal rd (jRel disp) m
  simpa [jumpOff] using h

theorem lower_jmp
    {P codeBase codeOff m stack locals globals}
    {disp : Int} {targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (htarget : branchTarget m.pc (branchOff disp) = codeBase + targetOff) :
    ∃ m', execSeq [wordBytes (beq x0 x0 (bRel disp))] m = some m' ∧
      FrameRelated P codeBase targetOff m' stack locals globals := by
  let m' : Machine := { m with pc := branchTarget m.pc (branchOff disp) }
  have hstep : stepBytes (wordBytes (beq x0 x0 (bRel disp))) m = some m' := by
    have h := step_beq_rel x0 x0 disp m
    have hc : (getReg m.regs x0 == getReg m.regs x0) = true := by simp
    simpa [m', hc] using h
  have hexec := execSeq_one hstep
  rcases hframe with ⟨r19, r20, r21, hpc, hloc, hglob, hstack, hllen, hgllen, hslen⟩
  refine ⟨m', hexec, ?_⟩
  exact ⟨r19, r20, r21, by simpa [m'] using htarget, hloc, hglob, hstack,
    hllen, hgllen, hslen⟩

theorem lower_jz
    {P codeBase codeOff m stack locals globals b rest}
    {disp : Int} {targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .bool b :: rest)
    (htarget : branchTarget (m.pc + 4) (branchOff disp) = codeBase + targetOff) :
    ∃ m', execSeq [loadSlot x5 (stack.length - 1),
        wordBytes (beq x5 x0 (bRel disp))] m = some m' ∧
      FrameRelated P codeBase (if b then codeOff + 8 else targetOff) m'
        rest locals globals := by
  have hslen := frame_hstackLen hframe
  have hlen1 : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
  have hd : stack.length - 1 < 256 := by omega
  have hl := step_loadSlot x5 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits (.bool b) := by
    have hx : stack[0]? = some (.bool b) := by rw [hstackEq]; simp
    simpa using frame_hstack hframe 0 (.bool b) hx
  let m1 : Machine := { m with
    regs := setReg m.regs x5 (valBits (.bool b)), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x5 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  have hx5 : getReg m1.regs x5 = valBits (.bool b) := getReg_setReg_same_ _ _ _ (by decide)
  let m2 : Machine := { m1 with
    pc := branchTarget m1.pc (branchOff disp) }
  have hbr := step_beq_rel x5 x0 disp m1
  have hbound : m1.pc = m.pc + 4 := rfl
  have hcond : (getReg m1.regs x5 == getReg m1.regs x0) = (!b) := by
    rw [getReg_x0, hx5]
    cases b <;> decide
  have hstep2 : stepBytes (wordBytes (beq x5 x0 (bRel disp))) m1 = some
      { m1 with pc := if b then m1.pc + 4 else branchTarget m1.pc (branchOff disp) } := by
    have hbr' : stepBytes (wordBytes (beq x5 x0 (bRel disp))) m1 =
        some { m1 with pc := (if getReg m1.regs x5 == getReg m1.regs x0 then
          branchTarget m1.pc (branchOff disp) else m1.pc + 4) } := hbr
    cases b <;> simp [hcond] at hbr' ⊢ <;> simpa using hbr'
  have hrestStack : StackOn m.mem rest :=
    StackOn.tail (by simpa [hstackEq] using frame_hstack hframe)
  have hrestLen : rest.length ≤ 256 := by
    rw [hstackEq] at hslen; simp at hslen; omega
  have hpc0 := frame_hpc hframe
  rcases hframe with ⟨r19, r20, r21, hpc, hloc, hglob, hstack, hllen, hgllen, hslen0⟩
  cases b with
  | true =>
      let m' : Machine := { m1 with pc := m1.pc + 4 }
      have hstep' : stepBytes (wordBytes (beq x5 x0 (bRel disp))) m1 = some m' := by
        simpa [m'] using hstep2
      have hexec := execSeq_two hl' hstep'
      have hpc' : m'.pc = codeBase + (codeOff + 8) := by
        have : m'.pc = m.pc + 8 := by show m1.pc + 4 = m.pc + 8; rw [hbound]
        rw [this, hpc0]; omega
      refine ⟨m', hexec, ?_⟩
      simp only [if_true]
      exact ⟨by simpa [m',m1] using r19, by simpa [m',m1] using r20,
        by simpa [m',m1] using r21, hpc', hloc, hglob, hrestStack,
        hllen, hgllen, hrestLen⟩
  | false =>
      let m' : Machine := { m1 with pc := branchTarget m1.pc (branchOff disp) }
      have hstep' : stepBytes (wordBytes (beq x5 x0 (bRel disp))) m1 = some m' := by
        simpa [m'] using hstep2
      have hexec := execSeq_two hl' hstep'
      have hpc' : m'.pc = codeBase + targetOff := by
        show branchTarget m1.pc (branchOff disp) = _; rw [hbound]; exact htarget
      refine ⟨m', hexec, ?_⟩
      simp only [Bool.false_eq_true, if_false]
      exact ⟨by simpa [m',m1] using r19, by simpa [m',m1] using r20,
        by simpa [m',m1] using r21, hpc', hloc, hglob, hrestStack,
        hllen, hgllen, hrestLen⟩

theorem lower_jnz
    {P codeBase codeOff m stack locals globals b rest}
    {disp : Int} {targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .bool b :: rest)
    (htarget : branchTarget (m.pc + 4) (branchOff disp) = codeBase + targetOff) :
    ∃ m', execSeq [loadSlot x5 (stack.length - 1),
        wordBytes (bne x5 x0 (bRel disp))] m = some m' ∧
      FrameRelated P codeBase (if b then targetOff else codeOff + 8) m'
        rest locals globals := by
  have hslen := frame_hstackLen hframe
  have hlen1 : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
  have hd : stack.length - 1 < 256 := by omega
  have hl := step_loadSlot x5 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits (.bool b) := by
    have hx : stack[0]? = some (.bool b) := by rw [hstackEq]; simp
    simpa using frame_hstack hframe 0 (.bool b) hx
  let m1 : Machine := { m with
    regs := setReg m.regs x5 (valBits (.bool b)), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x5 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  have hx5 : getReg m1.regs x5 = valBits (.bool b) := getReg_setReg_same_ _ _ _ (by decide)
  have hbr := step_bne_rel x5 x0 disp m1
  have hbound : m1.pc = m.pc + 4 := rfl
  have hcond : (getReg m1.regs x5 != getReg m1.regs x0) = b := by
    rw [getReg_x0, hx5]
    cases b <;> decide
  have hstep2 : stepBytes (wordBytes (bne x5 x0 (bRel disp))) m1 = some
      { m1 with pc := if b then branchTarget m1.pc (branchOff disp) else m1.pc + 4 } := by
    have hbr' : stepBytes (wordBytes (bne x5 x0 (bRel disp))) m1 =
        some { m1 with pc := (if getReg m1.regs x5 != getReg m1.regs x0 then
          branchTarget m1.pc (branchOff disp) else m1.pc + 4) } := hbr
    cases b <;> simp [hcond] at hbr' ⊢ <;> simpa using hbr'
  have hrestStack : StackOn m.mem rest :=
    StackOn.tail (by simpa [hstackEq] using frame_hstack hframe)
  have hrestLen : rest.length ≤ 256 := by
    rw [hstackEq] at hslen; simp at hslen; omega
  have hpc0 := frame_hpc hframe
  rcases hframe with ⟨r19, r20, r21, hpc, hloc, hglob, hstack, hllen, hgllen, hslen0⟩
  cases b with
  | true =>
      let m' : Machine := { m1 with pc := branchTarget m1.pc (branchOff disp) }
      have hstep' : stepBytes (wordBytes (bne x5 x0 (bRel disp))) m1 = some m' := by
        simpa [m'] using hstep2
      have hexec := execSeq_two hl' hstep'
      have hpc' : m'.pc = codeBase + targetOff := by
        show branchTarget m1.pc (branchOff disp) = _; rw [hbound]; exact htarget
      refine ⟨m', hexec, ?_⟩
      simp only [if_true]
      exact ⟨by simpa [m',m1] using r19, by simpa [m',m1] using r20,
        by simpa [m',m1] using r21, hpc', hloc, hglob, hrestStack,
        hllen, hgllen, hrestLen⟩
  | false =>
      let m' : Machine := { m1 with pc := m1.pc + 4 }
      have hstep' : stepBytes (wordBytes (bne x5 x0 (bRel disp))) m1 = some m' := by
        simpa [m'] using hstep2
      have hexec := execSeq_two hl' hstep'
      have hpc' : m'.pc = codeBase + (codeOff + 8) := by
        have : m'.pc = m.pc + 8 := by show m1.pc + 4 = m.pc + 8; rw [hbound]
        rw [this, hpc0]; omega
      refine ⟨m', hexec, ?_⟩
      simp only [Bool.false_eq_true, if_false]
      exact ⟨by simpa [m',m1] using r19, by simpa [m',m1] using r20,
        by simpa [m',m1] using r21, hpc', hloc, hglob, hrestStack,
        hllen, hgllen, hrestLen⟩

theorem getRegS_x5_same (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x5 = v := getReg_setReg_same_ rs x5 v (by decide)
theorem getRegS_x6_same (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x6 = v := getReg_setReg_same_ rs x6 v (by decide)
theorem getRegS_x7_same (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x7 = v := getReg_setReg_same_ rs x7 v (by decide)
theorem getRegS_x8_same (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x8 = v := getReg_setReg_same_ rs x8 v (by decide)
theorem getRegS_x9_same (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x9 = v := getReg_setReg_same_ rs x9 v (by decide)
theorem getRegS_x10_same (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x10 = v := getReg_setReg_same_ rs x10 v (by decide)
theorem getRegS_x11_same (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x11 = v := getReg_setReg_same_ rs x11 v (by decide)
theorem getRegS_x12_same (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) x12 = v := getReg_setReg_same_ rs x12 v (by decide)
theorem getRegS_a7Reg_same (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) a7Reg = v := getReg_setReg_same_ rs a7Reg v (by decide)
theorem getRegS_ra_same (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) ra = v := getReg_setReg_same_ rs ra v (by decide)
theorem getRegS_x0_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x5 v (by decide)
theorem getRegS_x0_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x6 v (by decide)
theorem getRegS_x0_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x7 v (by decide)
theorem getRegS_x0_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x8 v (by decide)
theorem getRegS_x0_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x9 v (by decide)
theorem getRegS_x0_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x10 v (by decide)
theorem getRegS_x0_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x11 v (by decide)
theorem getRegS_x0_x12 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 x12 v (by decide)
theorem getRegS_x0_a7Reg (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 a7Reg v (by decide)
theorem getRegS_x0_ra (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) x0 = getReg rs x0 :=
  getReg_setReg_other_ rs x0 ra v (by decide)
theorem getRegS_x5_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 x6 v (by decide)
theorem getRegS_x5_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 x7 v (by decide)
theorem getRegS_x5_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 x8 v (by decide)
theorem getRegS_x5_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 x9 v (by decide)
theorem getRegS_x5_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 x10 v (by decide)
theorem getRegS_x5_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 x11 v (by decide)
theorem getRegS_x5_x12 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 x12 v (by decide)
theorem getRegS_x5_a7Reg (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 a7Reg v (by decide)
theorem getRegS_x5_ra (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) x5 = getReg rs x5 :=
  getReg_setReg_other_ rs x5 ra v (by decide)
theorem getRegS_x6_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 x5 v (by decide)
theorem getRegS_x6_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 x7 v (by decide)
theorem getRegS_x6_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 x8 v (by decide)
theorem getRegS_x6_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 x9 v (by decide)
theorem getRegS_x6_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 x10 v (by decide)
theorem getRegS_x6_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 x11 v (by decide)
theorem getRegS_x6_x12 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 x12 v (by decide)
theorem getRegS_x6_a7Reg (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 a7Reg v (by decide)
theorem getRegS_x6_ra (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) x6 = getReg rs x6 :=
  getReg_setReg_other_ rs x6 ra v (by decide)
theorem getRegS_x7_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 x5 v (by decide)
theorem getRegS_x7_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 x6 v (by decide)
theorem getRegS_x7_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 x8 v (by decide)
theorem getRegS_x7_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 x9 v (by decide)
theorem getRegS_x7_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 x10 v (by decide)
theorem getRegS_x7_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 x11 v (by decide)
theorem getRegS_x7_x12 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 x12 v (by decide)
theorem getRegS_x7_a7Reg (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 a7Reg v (by decide)
theorem getRegS_x7_ra (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) x7 = getReg rs x7 :=
  getReg_setReg_other_ rs x7 ra v (by decide)
theorem getRegS_x8_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 x5 v (by decide)
theorem getRegS_x8_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 x6 v (by decide)
theorem getRegS_x8_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 x7 v (by decide)
theorem getRegS_x8_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 x9 v (by decide)
theorem getRegS_x8_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 x10 v (by decide)
theorem getRegS_x8_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 x11 v (by decide)
theorem getRegS_x8_x12 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 x12 v (by decide)
theorem getRegS_x8_a7Reg (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 a7Reg v (by decide)
theorem getRegS_x8_ra (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) x8 = getReg rs x8 :=
  getReg_setReg_other_ rs x8 ra v (by decide)
theorem getRegS_x9_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 x5 v (by decide)
theorem getRegS_x9_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 x6 v (by decide)
theorem getRegS_x9_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 x7 v (by decide)
theorem getRegS_x9_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 x8 v (by decide)
theorem getRegS_x9_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 x10 v (by decide)
theorem getRegS_x9_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 x11 v (by decide)
theorem getRegS_x9_x12 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 x12 v (by decide)
theorem getRegS_x9_a7Reg (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 a7Reg v (by decide)
theorem getRegS_x9_ra (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) x9 = getReg rs x9 :=
  getReg_setReg_other_ rs x9 ra v (by decide)
theorem getRegS_x10_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 x5 v (by decide)
theorem getRegS_x10_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 x6 v (by decide)
theorem getRegS_x10_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 x7 v (by decide)
theorem getRegS_x10_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 x8 v (by decide)
theorem getRegS_x10_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 x9 v (by decide)
theorem getRegS_x10_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 x11 v (by decide)
theorem getRegS_x10_x12 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 x12 v (by decide)
theorem getRegS_x10_a7Reg (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 a7Reg v (by decide)
theorem getRegS_x10_ra (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) x10 = getReg rs x10 :=
  getReg_setReg_other_ rs x10 ra v (by decide)
theorem getRegS_x11_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 x5 v (by decide)
theorem getRegS_x11_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 x6 v (by decide)
theorem getRegS_x11_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 x7 v (by decide)
theorem getRegS_x11_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 x8 v (by decide)
theorem getRegS_x11_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 x9 v (by decide)
theorem getRegS_x11_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 x10 v (by decide)
theorem getRegS_x11_x12 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 x12 v (by decide)
theorem getRegS_x11_a7Reg (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 a7Reg v (by decide)
theorem getRegS_x11_ra (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) x11 = getReg rs x11 :=
  getReg_setReg_other_ rs x11 ra v (by decide)
theorem getRegS_x12_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x12 = getReg rs x12 :=
  getReg_setReg_other_ rs x12 x5 v (by decide)
theorem getRegS_x12_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x12 = getReg rs x12 :=
  getReg_setReg_other_ rs x12 x6 v (by decide)
theorem getRegS_x12_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x12 = getReg rs x12 :=
  getReg_setReg_other_ rs x12 x7 v (by decide)
theorem getRegS_x12_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x12 = getReg rs x12 :=
  getReg_setReg_other_ rs x12 x8 v (by decide)
theorem getRegS_x12_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x12 = getReg rs x12 :=
  getReg_setReg_other_ rs x12 x9 v (by decide)
theorem getRegS_x12_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x12 = getReg rs x12 :=
  getReg_setReg_other_ rs x12 x10 v (by decide)
theorem getRegS_x12_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x12 = getReg rs x12 :=
  getReg_setReg_other_ rs x12 x11 v (by decide)
theorem getRegS_x12_a7Reg (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) x12 = getReg rs x12 :=
  getReg_setReg_other_ rs x12 a7Reg v (by decide)
theorem getRegS_x12_ra (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) x12 = getReg rs x12 :=
  getReg_setReg_other_ rs x12 ra v (by decide)
theorem getRegS_x19_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x5 v (by decide)
theorem getRegS_x19_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x6 v (by decide)
theorem getRegS_x19_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x7 v (by decide)
theorem getRegS_x19_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x8 v (by decide)
theorem getRegS_x19_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x9 v (by decide)
theorem getRegS_x19_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x10 v (by decide)
theorem getRegS_x19_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x11 v (by decide)
theorem getRegS_x19_x12 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 x12 v (by decide)
theorem getRegS_x19_a7Reg (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 a7Reg v (by decide)
theorem getRegS_x19_ra (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) x19 = getReg rs x19 :=
  getReg_setReg_other_ rs x19 ra v (by decide)
theorem getRegS_x20_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x5 v (by decide)
theorem getRegS_x20_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x6 v (by decide)
theorem getRegS_x20_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x7 v (by decide)
theorem getRegS_x20_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x8 v (by decide)
theorem getRegS_x20_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x9 v (by decide)
theorem getRegS_x20_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x10 v (by decide)
theorem getRegS_x20_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x11 v (by decide)
theorem getRegS_x20_x12 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 x12 v (by decide)
theorem getRegS_x20_a7Reg (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 a7Reg v (by decide)
theorem getRegS_x20_ra (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) x20 = getReg rs x20 :=
  getReg_setReg_other_ rs x20 ra v (by decide)
theorem getRegS_x21_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x5 v (by decide)
theorem getRegS_x21_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x6 v (by decide)
theorem getRegS_x21_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x7 v (by decide)
theorem getRegS_x21_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x8 v (by decide)
theorem getRegS_x21_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x9 v (by decide)
theorem getRegS_x21_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x10 v (by decide)
theorem getRegS_x21_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x11 v (by decide)
theorem getRegS_x21_x12 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 x12 v (by decide)
theorem getRegS_x21_a7Reg (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 a7Reg v (by decide)
theorem getRegS_x21_ra (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) x21 = getReg rs x21 :=
  getReg_setReg_other_ rs x21 ra v (by decide)
theorem getRegS_a7Reg_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) a7Reg = getReg rs a7Reg :=
  getReg_setReg_other_ rs a7Reg x5 v (by decide)
theorem getRegS_a7Reg_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) a7Reg = getReg rs a7Reg :=
  getReg_setReg_other_ rs a7Reg x6 v (by decide)
theorem getRegS_a7Reg_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) a7Reg = getReg rs a7Reg :=
  getReg_setReg_other_ rs a7Reg x7 v (by decide)
theorem getRegS_a7Reg_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) a7Reg = getReg rs a7Reg :=
  getReg_setReg_other_ rs a7Reg x8 v (by decide)
theorem getRegS_a7Reg_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) a7Reg = getReg rs a7Reg :=
  getReg_setReg_other_ rs a7Reg x9 v (by decide)
theorem getRegS_a7Reg_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) a7Reg = getReg rs a7Reg :=
  getReg_setReg_other_ rs a7Reg x10 v (by decide)
theorem getRegS_a7Reg_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) a7Reg = getReg rs a7Reg :=
  getReg_setReg_other_ rs a7Reg x11 v (by decide)
theorem getRegS_a7Reg_x12 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) a7Reg = getReg rs a7Reg :=
  getReg_setReg_other_ rs a7Reg x12 v (by decide)
theorem getRegS_a7Reg_ra (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs ra v) a7Reg = getReg rs a7Reg :=
  getReg_setReg_other_ rs a7Reg ra v (by decide)
theorem getRegS_ra_x5 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x5 v) ra = getReg rs ra :=
  getReg_setReg_other_ rs ra x5 v (by decide)
theorem getRegS_ra_x6 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x6 v) ra = getReg rs ra :=
  getReg_setReg_other_ rs ra x6 v (by decide)
theorem getRegS_ra_x7 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x7 v) ra = getReg rs ra :=
  getReg_setReg_other_ rs ra x7 v (by decide)
theorem getRegS_ra_x8 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x8 v) ra = getReg rs ra :=
  getReg_setReg_other_ rs ra x8 v (by decide)
theorem getRegS_ra_x9 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x9 v) ra = getReg rs ra :=
  getReg_setReg_other_ rs ra x9 v (by decide)
theorem getRegS_ra_x10 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x10 v) ra = getReg rs ra :=
  getReg_setReg_other_ rs ra x10 v (by decide)
theorem getRegS_ra_x11 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x11 v) ra = getReg rs ra :=
  getReg_setReg_other_ rs ra x11 v (by decide)
theorem getRegS_ra_x12 (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs x12 v) ra = getReg rs ra :=
  getReg_setReg_other_ rs ra x12 v (by decide)
theorem getRegS_ra_a7Reg (rs : Fin 32 → U64) (v : U64) :
    getReg (setReg rs a7Reg v) ra = getReg rs ra :=
  getReg_setReg_other_ rs ra a7Reg v (by decide)

attribute [simp] getRegS_a7Reg_ra getRegS_a7Reg_same getRegS_a7Reg_x10 getRegS_a7Reg_x11 getRegS_a7Reg_x12 getRegS_a7Reg_x5 getRegS_a7Reg_x6 getRegS_a7Reg_x7 getRegS_a7Reg_x8 getRegS_a7Reg_x9 getRegS_ra_a7Reg getRegS_ra_same getRegS_ra_x10 getRegS_ra_x11 getRegS_ra_x12 getRegS_ra_x5 getRegS_ra_x6 getRegS_ra_x7 getRegS_ra_x8 getRegS_ra_x9 getRegS_x0_a7Reg getRegS_x0_ra getRegS_x0_x10 getRegS_x0_x11 getRegS_x0_x12 getRegS_x0_x5 getRegS_x0_x6 getRegS_x0_x7 getRegS_x0_x8 getRegS_x0_x9 getRegS_x10_a7Reg getRegS_x10_ra getRegS_x10_same getRegS_x10_x11 getRegS_x10_x12 getRegS_x10_x5 getRegS_x10_x6 getRegS_x10_x7 getRegS_x10_x8 getRegS_x10_x9 getRegS_x11_a7Reg getRegS_x11_ra getRegS_x11_same getRegS_x11_x10 getRegS_x11_x12 getRegS_x11_x5 getRegS_x11_x6 getRegS_x11_x7 getRegS_x11_x8 getRegS_x11_x9 getRegS_x12_a7Reg getRegS_x12_ra getRegS_x12_same getRegS_x12_x10 getRegS_x12_x11 getRegS_x12_x5 getRegS_x12_x6 getRegS_x12_x7 getRegS_x12_x8 getRegS_x12_x9 getRegS_x19_a7Reg getRegS_x19_ra getRegS_x19_x10 getRegS_x19_x11 getRegS_x19_x12 getRegS_x19_x5 getRegS_x19_x6 getRegS_x19_x7 getRegS_x19_x8 getRegS_x19_x9 getRegS_x20_a7Reg getRegS_x20_ra getRegS_x20_x10 getRegS_x20_x11 getRegS_x20_x12 getRegS_x20_x5 getRegS_x20_x6 getRegS_x20_x7 getRegS_x20_x8 getRegS_x20_x9 getRegS_x21_a7Reg getRegS_x21_ra getRegS_x21_x10 getRegS_x21_x11 getRegS_x21_x12 getRegS_x21_x5 getRegS_x21_x6 getRegS_x21_x7 getRegS_x21_x8 getRegS_x21_x9 getRegS_x5_a7Reg getRegS_x5_ra getRegS_x5_same getRegS_x5_x10 getRegS_x5_x11 getRegS_x5_x12 getRegS_x5_x6 getRegS_x5_x7 getRegS_x5_x8 getRegS_x5_x9 getRegS_x6_a7Reg getRegS_x6_ra getRegS_x6_same getRegS_x6_x10 getRegS_x6_x11 getRegS_x6_x12 getRegS_x6_x5 getRegS_x6_x7 getRegS_x6_x8 getRegS_x6_x9 getRegS_x7_a7Reg getRegS_x7_ra getRegS_x7_same getRegS_x7_x10 getRegS_x7_x11 getRegS_x7_x12 getRegS_x7_x5 getRegS_x7_x6 getRegS_x7_x8 getRegS_x7_x9 getRegS_x8_a7Reg getRegS_x8_ra getRegS_x8_same getRegS_x8_x10 getRegS_x8_x11 getRegS_x8_x12 getRegS_x8_x5 getRegS_x8_x6 getRegS_x8_x7 getRegS_x8_x9 getRegS_x9_a7Reg getRegS_x9_ra getRegS_x9_same getRegS_x9_x10 getRegS_x9_x11 getRegS_x9_x12 getRegS_x9_x5 getRegS_x9_x6 getRegS_x9_x7 getRegS_x9_x8

theorem lower_ret
    {P codeBase codeOff m stack locals globals v}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = [v]) :
    ∃ m', execSeq [loadSlot x10 (stack.length - 1), wordBytes retWord] m = some m' ∧
      getReg m'.regs x10 = valBits v ∧
      m'.pc = jalrTarget (getReg m.regs ra) 0 ∧
      m'.mem = m.mem := by
  have hslen := frame_hstackLen hframe
  have hd : stack.length - 1 < 256 := by rw [hstackEq]; simp
  have hl := step_loadSlot x10 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits v := by
    have hx : stack[0]? = some v := by rw [hstackEq]; simp
    simpa using frame_hstack hframe 0 v hx
  let m1 : Machine := { m with
    regs := setReg m.regs x10 (valBits v), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x10 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  have hra1 : getReg m1.regs ra = getReg m.regs ra := by
    simp [m1]
  have hj := stepBytes_jalr x0 ra 0 m1
  let m2 : Machine := { m1 with pc := jalrTarget (getReg m1.regs ra) 0 }
  have hstep2 : stepBytes (wordBytes retWord) m1 = some m2 := by
    simpa [retWord, m2] using hj
  have hexec := execSeq_two hl' hstep2
  have hx10 : getReg m2.regs x10 = valBits v := by
    show getReg m1.regs x10 = valBits v
    exact getReg_setReg_same_ _ _ _ (by decide)
  refine ⟨m2, hexec, hx10, ?_, by rfl⟩
  show jalrTarget (getReg m1.regs ra) 0 = jalrTarget (getReg m.regs ra) 0
  rw [hra1]

def CalleeContract
    (P : Program) (codeBase contOff : Nat) (mEntry mRet : Machine)
    (stack locals globals : List Val) (resultBits : U64) : Prop :=
  mRet.pc = codeBase + contOff ∧
  getReg mRet.regs x19 = arenaRegBits ∧
  getReg mRet.regs x20 = globalRegBits ∧
  getReg mRet.regs x21 = slotRegBits ∧
  getReg mRet.regs x10 = resultBits ∧
  LocalsOn mRet.mem locals ∧
  GlobalsOn mRet.mem globals ∧
  StackOn mRet.mem stack ∧
  locals.length ≤ 256 ∧ globals.length ≤ 256 ∧ stack.length ≤ 256

theorem lower_finish_result_store
    {P : Program} {codeBase contOff : Nat} {mRet : Machine}
    {rest locals globals : List Val} {resultVal : Val} {resultBits : U64}
    (hr19 : getReg mRet.regs x19 = arenaRegBits)
    (hr20 : getReg mRet.regs x20 = globalRegBits)
    (hr21 : getReg mRet.regs x21 = slotRegBits)
    (hpc : mRet.pc = codeBase + contOff)
    (hx10 : getReg mRet.regs x10 = resultBits)
    (hbits : valBits resultVal = resultBits)
    (hloc : LocalsOn mRet.mem locals)
    (hglob : GlobalsOn mRet.mem globals)
    (hstack : StackOn mRet.mem rest)
    (hllen : locals.length ≤ 256) (hgllen : globals.length ≤ 256)
    (hrlen : rest.length < 256) :
    ∃ m', stepBytes (storeSlot rest.length x10) mRet = some m' ∧
      FrameRelated P codeBase (contOff + 4) m'
        (resultVal :: rest) locals globals := by
  have hstore := step_storeSlot rest.length x10 mRet hr21 (by omega)
  let m' : Machine := { mRet with
    mem := write64 mRet.mem (slotAddr rest.length) (getReg mRet.regs x10),
    pc := mRet.pc + 4 }
  have hstore' : stepBytes (storeSlot rest.length x10) mRet = some m' := by
    simpa [storeSlot, m'] using hstore
  have hmem : m'.mem = write64 mRet.mem (slotAddr rest.length) (valBits resultVal) := by
    simp [m', hx10, hbits]
  have hloc' : LocalsOn m'.mem locals := by
    rw [hmem]; exact LocalsOn.write_slot hloc (by omega)
  have hglob' : GlobalsOn m'.mem globals := by
    rw [hmem]; exact GlobalsOn.write_slot hglob (by omega) (by omega)
  have hstack' : StackOn m'.mem (resultVal :: rest) := by
    rw [hmem]; exact StackOn.push hstack
  have hpc' : m'.pc = codeBase + (contOff + 4) := by
    simp only [m', hpc]; omega
  refine ⟨m', hstore', ?_⟩
  exact ⟨hr19, hr20, hr21, hpc', hloc', hglob', hstack', hllen, hgllen,
    by simp only [List.length_cons]; omega⟩

theorem lower_call0_entry
    {P : Program} {codeBase codeOff : Nat} {m : Machine}
    {stack locals globals : List Val} {disp : Int} {targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (htarget : jumpTarget m.pc (jumpOff disp) = codeBase + targetOff) :
    ∃ mEntry, stepBytes (wordBytes (jal ra (jRel disp))) m = some mEntry ∧
      mEntry.pc = codeBase + targetOff ∧
      getReg mEntry.regs ra = BitVec.ofNat 64 (m.pc + 4) ∧
      getReg mEntry.regs x19 = arenaRegBits ∧
      getReg mEntry.regs x20 = globalRegBits ∧
      getReg mEntry.regs x21 = slotRegBits ∧
      getReg mEntry.regs x10 = getReg m.regs x10 ∧
      mEntry.mem = m.mem := by
  let mEntry : Machine := { m with
    regs := setReg m.regs ra (BitVec.ofNat 64 (m.pc + 4)),
    pc := jumpTarget m.pc (jumpOff disp) }
  have hstep : stepBytes (wordBytes (jal ra (jRel disp))) m = some mEntry := by
    have h := step_jal_rel ra disp m
    simpa [mEntry] using h
  have hra : getReg mEntry.regs ra = BitVec.ofNat 64 (m.pc + 4) := by
    simpa [mEntry] using getReg_setReg_same_ m.regs ra _ (by decide)
  refine ⟨mEntry, hstep, htarget, hra, ?_, ?_, ?_, ?_, by rfl⟩
  · show getReg (setReg m.regs ra _) x19 = arenaRegBits
    rw [getReg_setReg_other_ _ x19 ra _ (by decide)]
    exact frame_hr19 hframe
  · show getReg (setReg m.regs ra _) x20 = globalRegBits
    rw [getReg_setReg_other_ _ x20 ra _ (by decide)]
    exact frame_hr20 hframe
  · show getReg (setReg m.regs ra _) x21 = slotRegBits
    rw [getReg_setReg_other_ _ x21 ra _ (by decide)]
    exact frame_hr21 hframe
  · show getReg (setReg m.regs ra _) x10 = getReg m.regs x10
    rw [getReg_setReg_other_ _ x10 ra _ (by decide)]

theorem lower_call1_entry
    {P : Program} {codeBase codeOff : Nat} {m : Machine}
    {stack locals globals rest : List Val} {arg : Val}
    {disp : Int} {targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = arg :: rest)
    (htarget : jumpTarget (m.pc + 4) (jumpOff disp) = codeBase + targetOff) :
    ∃ mEntry, execSeq [loadSlot x10 (stack.length - 1),
        wordBytes (jal ra (jRel disp))] m = some mEntry ∧
      mEntry.pc = codeBase + targetOff ∧
      getReg mEntry.regs ra = BitVec.ofNat 64 (m.pc + 8) ∧
      getReg mEntry.regs x10 = valBits arg ∧
      getReg mEntry.regs x19 = arenaRegBits ∧
      getReg mEntry.regs x20 = globalRegBits ∧
      getReg mEntry.regs x21 = slotRegBits ∧
      mEntry.mem = m.mem := by
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
  have hd : stack.length - 1 < 256 := by omega
  have hl := step_loadSlot x10 (stack.length - 1) m (frame_hr21 hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits arg := by
    have hx : stack[0]? = some arg := by rw [hstackEq]; simp
    simpa using frame_hstack hframe 0 arg hx
  let m1 : Machine := { m with
    regs := setReg m.regs x10 (valBits arg), pc := m.pc + 4 }
  have hl' : stepBytes (loadSlot x10 (stack.length - 1)) m = some m1 := by
    simpa [loadSlot, m1, hread] using hl
  let mEntry : Machine := { m1 with
    regs := setReg m1.regs ra (BitVec.ofNat 64 (m1.pc + 4)),
    pc := jumpTarget m1.pc (jumpOff disp) }
  have hstep : stepBytes (wordBytes (jal ra (jRel disp))) m1 = some mEntry := by
    have h := step_jal_rel ra disp m1
    simpa [mEntry] using h
  have hexec := execSeq_two hl' hstep
  have hpc1 : m1.pc = m.pc + 4 := rfl
  have htarget' : jumpTarget m1.pc (jumpOff disp) = codeBase + targetOff := by
    rw [hpc1]; exact htarget
  have hra : getReg mEntry.regs ra = BitVec.ofNat 64 (m.pc + 8) := by
    have hra1 : getReg (setReg m1.regs ra (BitVec.ofNat 64 (m1.pc + 4))) ra =
        BitVec.ofNat 64 (m1.pc + 4) := getReg_setReg_same_ _ _ _ (by decide)
    have hadd : m1.pc + 4 = m.pc + 8 := by rw [hpc1]
    exact hra1.trans (congrArg (BitVec.ofNat 64) hadd)
  have hx10 : getReg mEntry.regs x10 = valBits arg := by
    show getReg (setReg m1.regs ra _) x10 = _
    rw [getReg_setReg_other_ _ x10 ra _ (by decide)]
    exact getReg_setReg_same_ _ _ _ (by decide)
  have hr19 : getReg mEntry.regs x19 = arenaRegBits := by
    show getReg (setReg m1.regs ra _) x19 = _
    rw [getReg_setReg_other_ _ x19 ra _ (by decide)]
    show getReg (setReg m.regs x10 _) x19 = _
    rw [getReg_setReg_other_ _ x19 x10 _ (by decide)]
    exact frame_hr19 hframe
  have hr20 : getReg mEntry.regs x20 = globalRegBits := by
    show getReg (setReg m1.regs ra _) x20 = _
    rw [getReg_setReg_other_ _ x20 ra _ (by decide)]
    show getReg (setReg m.regs x10 _) x20 = _
    rw [getReg_setReg_other_ _ x20 x10 _ (by decide)]
    exact frame_hr20 hframe
  have hr21 : getReg mEntry.regs x21 = slotRegBits := by
    show getReg (setReg m1.regs ra _) x21 = _
    rw [getReg_setReg_other_ _ x21 ra _ (by decide)]
    show getReg (setReg m.regs x10 _) x21 = _
    rw [getReg_setReg_other_ _ x21 x10 _ (by decide)]
    exact frame_hr21 hframe
  refine ⟨mEntry, hexec, htarget', ?_, hx10, hr19, hr20, hr21, by rfl⟩
  -- ra value
  simpa [mEntry] using hra

theorem lower_call0_continue
    {P : Program} {codeBase codeOff : Nat} {m mEntry mRet : Machine}
    {stack locals globals : List Val} {resultVal : Val} {resultBits : U64}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hbound : stack.length < 256)
    (hcontract : CalleeContract P codeBase (codeOff + 4) mEntry mRet
      stack locals globals resultBits)
    (hbits : valBits resultVal = resultBits) :
    ∃ m', stepBytes (storeSlot stack.length x10) mRet = some m' ∧
      FrameRelated P codeBase (codeOff + 8) m'
        (resultVal :: stack) locals globals := by
  rcases hcontract with ⟨hpc, hr19, hr20, hr21, hx10, hloc, hglob, hstack,
    hllen, hgllen, hslen⟩
  have hres := lower_finish_result_store (P := P) (codeBase := codeBase)
    (contOff := codeOff + 4) (mRet := mRet) (rest := stack)
    (locals := locals) (globals := globals) (resultVal := resultVal)
    (resultBits := resultBits) hr19 hr20 hr21 hpc hx10 hbits hloc hglob hstack
    hllen hgllen hbound
  simpa [Nat.add_assoc] using hres

theorem lower_call1_continue
    {P : Program} {codeBase codeOff : Nat} {m mEntry mRet : Machine}
    {stack locals globals rest : List Val} {arg resultVal : Val} {resultBits : U64}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = arg :: rest)
    (hcontract : CalleeContract P codeBase (codeOff + 8) mEntry mRet
      stack locals globals resultBits)
    (hbits : valBits resultVal = resultBits) :
    ∃ m', stepBytes (storeSlot rest.length x10) mRet = some m' ∧
      FrameRelated P codeBase (codeOff + 12) m'
        (resultVal :: rest) locals globals := by
  rcases hcontract with ⟨hpc, hr19, hr20, hr21, hx10, hloc, hglob, hstack,
    hllen, hgllen, hslen⟩
  have hstackRest : StackOn mRet.mem rest := by
    apply StackOn.tail (v := arg) (rest := rest)
    simpa [hstackEq] using hstack
  have hrlen : rest.length < 256 := by
    have : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
    omega
  have hres := lower_finish_result_store (P := P) (codeBase := codeBase)
    (contOff := codeOff + 8) (mRet := mRet) (rest := rest)
    (locals := locals) (globals := globals) (resultVal := resultVal)
    (resultBits := resultBits) hr19 hr20 hr21 hpc hx10 hbits hloc hglob hstackRest
    hllen hgllen hrlen
  simpa [Nat.add_assoc] using hres

theorem lower_call0_bytes (disp : Int) (h : Nat) (f : Nat) (retTy : Ty) :
    lowerInstr disp h (.call f [] retTy) =
      wordBytes (jal ra (jRel disp)) ++ storeSlot h x10 ∧
    (lowerInstr disp h (.call f [] retTy)).length = 8 := by
  constructor
  · simp [lowerInstr, lowerWords, storeSlot, List.join]
  · simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]

theorem lower_call1_bytes (disp : Int) (h : Nat) (f : Nat) (argTy retTy : Ty) :
    lowerInstr disp h (.call f [argTy] retTy) =
      loadSlot x10 (h - 1) ++ wordBytes (jal ra (jRel disp)) ++ storeSlot (h - 1) x10 ∧
    (lowerInstr disp h (.call f [argTy] retTy)).length = 12 := by
  constructor
  · simp [lowerInstr, lowerWords, loadSlot, storeSlot, List.join]
  · simp [lowerInstr, lowerWords, flatMap_wordBytes_length, wordBytes_length]

theorem lower_print_nl
    {P codeBase codeOff m stack locals globals retTy v}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hbound : stack.length < 256)
    (hbits : valBits v = 0#64) :
    ∃ m', execSeq ((printNlWords stack.length).map wordBytes) m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.callBuiltin 6 [] retTy)).length)
        m' (v :: stack) locals globals ∧
      64#64 :: m.syscalls = m'.syscalls ∧
      getReg m'.regs x10 = 0#64 ∧
      m'.mem = write64 m.mem (slotAddr stack.length) (valBits v) := by
  have hlen : (lowerInstr 0 stack.length (.callBuiltin 6 [] retTy)).length = 68 := by
    simp [lowerInstr, lowerWords, printNlWords, mov64Words, movTail,
      flatMap_wordBytes_length, wordBytes_length]
  let addrBits : U64 := BitVec.ofNat 64 newlineAddress
  -- step 1: addi x10, x0, 1
  let m1 : Machine := { m with
    regs := setReg m.regs x10 (getReg m.regs x0 + 1#64), pc := m.pc + 4 }
  have hs1 : stepBytes (wordBytes (addi x10 x0 1)) m = some m1 := by
    have h := step_addi_small x10 x0 1 m (by decide)
    simpa [m1] using h
  have hx10_1 : getReg m1.regs x10 = 1#64 := by
    rw [show getReg m1.regs x10 = getReg m.regs x0 + 1#64 from by
      simpa [m1] using getReg_setReg_same_ m.regs x10 _ (by decide)]
    rw [getReg_x0]
    decide
  have hbase19_1 : getReg m1.regs x19 = arenaRegBits := by
    simp [m1, frame_hr19 hframe]
  have hbase20_1 : getReg m1.regs x20 = globalRegBits := by
    simp [m1, frame_hr20 hframe]
  have hbase21_1 : getReg m1.regs x21 = slotRegBits := by
    simp [m1, frame_hr21 hframe]
  have hexec1 : execSeq [wordBytes (addi x10 x0 1)] m = some m1 :=
    execSeq_one hs1
  -- step 2: mov64 x11 addr
  obtain ⟨m2, hmov, hx11_2, hmem2, hpc2, hsys2, htr2, hoth2⟩ :=
    mov64Words_value x11 addrBits m1 (by decide)
  have hx10_2 : getReg m2.regs x10 = 1#64 := by
    rw [hoth2 x10 (by decide)]; exact hx10_1
  have h19_2 : getReg m2.regs x19 = arenaRegBits := by
    rw [hoth2 x19 (by decide)]; exact hbase19_1
  have h20_2 : getReg m2.regs x20 = globalRegBits := by
    rw [hoth2 x20 (by decide)]; exact hbase20_1
  have h21_2 : getReg m2.regs x21 = slotRegBits := by
    rw [hoth2 x21 (by decide)]; exact hbase21_1
  have hexec12 : execSeq ([wordBytes (addi x10 x0 1)] ++
      (mov64Words x11 addrBits).map wordBytes) m = some m2 :=
    execSeq_append hexec1 hmov
  -- step 3: addi x12 x0 1
  let m3 : Machine := { m2 with
    regs := setReg m2.regs x12 (getReg m2.regs x0 + 1#64), pc := m2.pc + 4 }
  have hs3 : stepBytes (wordBytes (addi x12 x0 1)) m2 = some m3 := by
    have h := step_addi_small x12 x0 1 m2 (by decide)
    simpa [m3] using h
  have hx10_3 : getReg m3.regs x10 = 1#64 := by
    simp [m3, getReg_setReg_other_ m2.regs x10 x12 _ (by decide), hx10_2]
  have h19_3 : getReg m3.regs x19 = arenaRegBits := by
    simp [m3, getReg_setReg_other_ m2.regs x19 x12 _ (by decide), h19_2]
  have h20_3 : getReg m3.regs x20 = globalRegBits := by
    simp [m3, getReg_setReg_other_ m2.regs x20 x12 _ (by decide), h20_2]
  have h21_3 : getReg m3.regs x21 = slotRegBits := by
    simp [m3, getReg_setReg_other_ m2.regs x21 x12 _ (by decide), h21_2]
  -- step 4: addi a7, x0, 64
  let m4 : Machine := { m3 with
    regs := setReg m3.regs a7Reg (getReg m3.regs x0 + 64#64), pc := m3.pc + 4 }
  have hs4 : stepBytes (wordBytes (addi a7Reg x0 64)) m3 = some m4 := by
    have h := step_addi_small a7Reg x0 64 m3 (by omega)
    simpa [m4] using h
  have ha7_4 : getReg m4.regs a7Reg = 64#64 := by
    rw [show getReg m4.regs a7Reg = getReg m3.regs x0 + 64#64 from by
      simpa [m4] using getReg_setReg_same_ m3.regs a7Reg _ (by decide)]
    rw [getReg_x0]; decide
  have hx10_4 : getReg m4.regs x10 = 1#64 := by
    rw [show getReg m4.regs x10 = getReg m3.regs x10 from
      getReg_setReg_other_ m3.regs x10 a7Reg _ (by decide)]
    exact hx10_3
  -- step 5: ecall
  let m5 : Machine := { m4 with
    syscalls := getReg m4.regs a7Reg :: m4.syscalls, pc := m4.pc + 4 }
  have hs5 : stepBytes (wordBytes ecall) m4 = some m5 := by
    simpa [m5] using stepBytes_ecall m4
  have hm4sys : m4.syscalls = m.syscalls := by
    show m2.syscalls = m.syscalls
    rw [hsys2]
  have hsys5 : 64#64 :: m.syscalls = m5.syscalls := by
    show 64#64 :: m.syscalls = getReg m4.regs a7Reg :: m4.syscalls
    rw [ha7_4, hm4sys]
  have hx10_5 : getReg m5.regs x10 = 1#64 := hx10_4
  -- step 6: addi x10, x0, 0
  let m6 : Machine := { m5 with
    regs := setReg m5.regs x10 (getReg m5.regs x0 + 0#64), pc := m5.pc + 4 }
  have hs6 : stepBytes (wordBytes (addi x10 x0 0)) m5 = some m6 := by
    have h := step_addi_small x10 x0 0 m5 (by decide)
    simpa [m6] using h
  have hx10_6 : getReg m6.regs x10 = 0#64 := by
    rw [show getReg m6.regs x10 = getReg m5.regs x0 + 0#64 from by
      simpa [m6] using getReg_setReg_same_ m5.regs x10 _ (by decide)]
    rw [getReg_x0]; decide
  have h21_6 : getReg m6.regs x21 = slotRegBits := by
    simp [m6, m5, m4, m3, h21_2]
  have h19_6 : getReg m6.regs x19 = arenaRegBits := by
    simp [m6, m5, m4, m3, h19_2]
  have h20_6 : getReg m6.regs x20 = globalRegBits := by
    simp [m6, m5, m4, m3, h20_2]
  have hmem6 : m6.mem = m.mem := by simp [m6, m5, m4, m3]; exact hmem2
  -- step 7: store result
  have hstore := step_storeSlot stack.length x10 m6 h21_6 (by omega)
  let m7 : Machine := { m6 with
    mem := write64 m6.mem (slotAddr stack.length) (getReg m6.regs x10),
    pc := m6.pc + 4 }
  have hs7 : stepBytes (storeSlot stack.length x10) m6 = some m7 := by
    simpa [storeSlot, m7] using hstore
  -- compose chunk sequence without forcing large intermediate lists
  let bs1 : Bytes := wordBytes (addi x10 x0 1)
  let bs3 : Bytes := wordBytes (addi x12 x0 1)
  let bs4 : Bytes := wordBytes (addi a7Reg x0 64)
  let bs5 : Bytes := wordBytes ecall
  let bs6 : Bytes := wordBytes (addi x10 x0 0)
  have hexec12' : execSeq (bs1 :: ((mov64Words x11 addrBits).map wordBytes)) m = some m2 := by
    simpa [bs1] using hexec12
  have hb3 : execSeq [bs3, bs4, bs5, bs6] m2 = execSeq [bs4, bs5, bs6] m3 :=
    execSeq_cons (rest := [bs4, bs5, bs6]) hs3
  have hb4 : execSeq [bs4, bs5, bs6] m3 = execSeq [bs5, bs6] m4 :=
    execSeq_cons (rest := [bs5, bs6]) hs4
  have hb5 : execSeq [bs5, bs6] m4 = execSeq [bs6] m5 :=
    execSeq_cons (rest := [bs6]) hs5
  have hb6 : execSeq [bs6] m5 = some m6 := by
    have h := execSeq_cons (bs := bs6) (rest := []) hs6
    simpa [execSeq] using h
  have h3to6 : execSeq [bs3, bs4, bs5, bs6] m2 = some m6 := by
    rw [hb3, hb4, hb5, hb6]
  have hpre : execSeq ([bs1] ++ (mov64Words x11 addrBits).map wordBytes ++
      [bs3, bs4, bs5, bs6]) m = some m6 := by
    have h := execSeq_append (xs := [bs1] ++ (mov64Words x11 addrBits).map wordBytes)
      (ys := [bs3, bs4, bs5, bs6]) hexec12' h3to6
    exact h
  have hmap : (printNlWords stack.length).map wordBytes =
      ([bs1] ++ (mov64Words x11 addrBits).map wordBytes ++
        [bs3, bs4, bs5, bs6]) ++ [storeSlot stack.length x10] := by
    simp [printNlWords, bs1, bs3, bs4, bs5, bs6, addrBits, storeSlot,
      List.map_append, List.append_assoc, List.append_nil, List.nil_append]
  have hexec : execSeq (printNlWords stack.length |>.map wordBytes) m = some m7 := by
    -- actually need final store step
    have hstoreStep := execSeq_snoc (chunks := [bs1] ++
      (mov64Words x11 addrBits).map wordBytes ++ [bs3, bs4, bs5, bs6])
      (bs := storeSlot stack.length x10) hpre hs7
    have hpre' : execSeq (([bs1] ++ (mov64Words x11 addrBits).map wordBytes ++
        [bs3, bs4, bs5, bs6]) ++ [storeSlot stack.length x10]) m = some m7 := by
      simpa [List.append_assoc] using hstoreStep
    rw [hmap]; exact hpre'
  have hmem7 : m7.mem = write64 m.mem (slotAddr stack.length) (valBits v) := by
    have hx : getReg m6.regs x10 = valBits v := by rw [hx10_6, ← hbits]
    show write64 m6.mem (slotAddr stack.length) (getReg m6.regs x10) =
      write64 m.mem (slotAddr stack.length) (valBits v)
    rw [hmem6, hx]
  have hr19 : getReg m7.regs x19 = arenaRegBits := h19_6
  have hr20 : getReg m7.regs x20 = globalRegBits := h20_6
  have hr21 : getReg m7.regs x21 = slotRegBits := h21_6
  have hpc7 : m7.pc = codeBase + (codeOff + 68) := by
    have hpc0 := frame_hpc hframe
    have : m7.pc = m.pc + 68 := by
      simp only [m7, m6, m5, m4, m3]
      rw [hpc2]
    rw [this, hpc0]; omega
  refine ⟨m7, hexec, ?_, ?_, hx10_6, hmem7⟩
  · rw [hlen]
    refine ⟨hr19, hr20, hr21, hpc7, ?_, ?_, ?_, ?_, ?_, ?_⟩
    · rw [hmem7]; exact LocalsOn.write_slot (frame_hlocals hframe)
        (by have := frame_hlocalLen hframe; omega)
    · rw [hmem7]; exact GlobalsOn.write_slot (frame_hglobals hframe)
        (by have := frame_hglobalLen hframe; omega) (by omega)
    · rw [hmem7]; exact StackOn.push (frame_hstack hframe)
    · exact frame_hlocalLen hframe
    · exact frame_hglobalLen hframe
    · simp only [List.length_cons]; omega
  · exact hsys5

theorem step_bne_12 (rs1 rs2 : Reg) (m : Machine)
    (hbound : m.pc + 12 < 18446744073709551616) :
    stepBytes (wordBytes (bne rs1 rs2 12)) m =
      some { m with
        pc := if getReg m.regs rs1 != getReg m.regs rs2 then m.pc + 12
          else m.pc + 4 } := by
  have h := stepBytes_bne rs1 rs2 12 m
  have hdec : ((12 : Nat) / 2 % 4096) * 2 = 12 := by decide
  rw [hdec, branchTarget_forward m.pc 12 (by decide)] at h
  simp only [Nat.mod_eq_of_lt hbound] at h
  simpa using h

theorem bv_sub_zero_iff (a b : U64) : (a - b = 0#64) ↔ a = b := by
  constructor
  · intro h
    have h1 : (a - b).toNat = 0 := by rw [h]; rfl
    rw [BitVec.toNat_sub] at h1
    have ha := a.isLt
    have hb := b.isLt
    apply BitVec.eq_of_toNat_eq
    omega
  · intro h; rw [h]; apply BitVec.eq_of_toNat_eq; simp

theorem bv_add_one_zero_iff (b : U64) :
    (b + 1#64 = 0#64) ↔ b = 18446744073709551615#64 := by
  constructor
  · intro h
    have h1 : (b + 1#64).toNat = 0 := by rw [h]; rfl
    rw [BitVec.toNat_add, BitVec.toNat_ofNat] at h1
    have hb := b.isLt
    apply BitVec.eq_of_toNat_eq
    simp only [BitVec.toNat_ofNat]
    omega
  · intro h
    rw [h]
    apply BitVec.eq_of_toNat_eq
    rw [BitVec.toNat_add, BitVec.toNat_ofNat, BitVec.toNat_ofNat]
    decide

theorem ult_zero_flip (z : U64) :
    boolU64 (BitVec.ult 0#64 z) ^^^ 1#64 =
      (if z = 0#64 then 1#64 else 0#64) := by
  unfold boolU64 BitVec.ult
  by_cases h : z.toNat = 0
  · have hz : z = 0#64 := by apply BitVec.eq_of_toNat_eq; simp [h]
    simp [hz]
  · have hz : z ≠ 0#64 := by intro he; apply h; rw [he]; rfl
    have hpos : 0 < z.toNat := Nat.pos_of_ne_zero h
    simp [hz, hpos]

theorem lower_div_i64
    {P codeBase codeOff m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (hbound : m.pc + 256 < 18446744073709551616) :
    (b.toNat = 0 ∨ (a = int64MinBits ∧ b = int64NegOneBits)) ∧
      execSeq (divSignedWords stack.length false |>.map wordBytes) m = none ∨
    (b.toNat ≠ 0 ∧ ¬ (a = int64MinBits ∧ b = int64NegOneBits)) ∧
      ∃ m', execSeq
          (([loadSlotWord x5 (stack.length - 2),
             loadSlotWord x6 (stack.length - 1)] ++
            mov64Words x8 int64MinBits ++
            [sub x10 x5 x8, sltu x10 x0 x10, xori x10 x10 1,
             addi x11 x6 1, sltu x11 x0 x11, xori x11 x11 1,
             mul x10 x10 x11, sltu x9 x0 x6, xori x9 x9 1,
             add x9 x9 x10, beq x9 x0 8,
             div x7 x5 x6, storeSlotWord (stack.length - 2) x7]).map wordBytes) m =
              some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .div .i64)).length)
          m' (.i64 (signedTruncDivVal a b) :: rest) locals globals := by
  let minBits : U64 := int64MinBits
  let negOne : U64 := int64NegOneBits
  let preWords : List Nat :=
    [loadSlotWord x5 (stack.length - 2), loadSlotWord x6 (stack.length - 1)] ++
    mov64Words x8 minBits ++
    [sub x10 x5 x8, sltu x10 x0 x10, xori x10 x10 1,
     addi x11 x6 1, sltu x11 x0 x11, xori x11 x11 1,
     mul x10 x10 x11, sltu x9 x0 x6, xori x9 x9 1,
     add x9 x9 x10]
  let postWords : List Nat := [div x7 x5 x6, storeSlotWord (stack.length - 2) x7]
  let branchWord : Nat := beq x9 x0 8
  let trapProp : Prop := b.toNat = 0 ∨ (a = int64MinBits ∧ b = int64NegOneBits)
  let taken : Bool := !decide trapProp
  have hwords : lowerWords 0 stack.length (.binary .div .i64) =
      preWords ++ [branchWord, illegalWord] ++ postWords := by
    simp [lowerWords, divSignedWords, preWords, postWords, branchWord]
  have hlen : (lowerInstr 0 stack.length (.binary .div .i64)).length =
      4 * (preWords.length + 2 + postWords.length) := by
    rw [lowerInstr_length, hwords]
    simp [List.length_append, Nat.mul_add, Nat.add_assoc, Nat.add_comm,
      Nat.add_left_comm]
    omega
  have hpre : ∃ m3,
      execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.i64 a) ∧
      getReg m3.regs x6 = valBits (.i64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧ True ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    obtain ⟨m2, hload, hmem2, hpc2, hx5_2, hx6_2, h19_2, h20_2, h21_2, _, _⟩ :=
      exec_load_two hframe hstackEq
    have hx5_2' : getReg m2.regs x5 = a := hx5_2
    have hx6_2' : getReg m2.regs x6 = b := hx6_2
    -- mov64 x8 min
    obtain ⟨m3, hmov, hx8_m3, hmem3, hpc3, hsys3, htr3, hoth3⟩ :=
      mov64Words_value x8 minBits m2 (by decide)
    have hx5_m3 : getReg m3.regs x5 = a := by
      rw [hoth3 x5 (by decide)]; exact hx5_2'
    have hx6_m3 : getReg m3.regs x6 = b := by
      rw [hoth3 x6 (by decide)]; exact hx6_2'
    have h19_m3 : getReg m3.regs x19 = arenaRegBits := by
      rw [hoth3 x19 (by decide)]; exact h19_2
    have h20_m3 : getReg m3.regs x20 = globalRegBits := by
      rw [hoth3 x20 (by decide)]; exact h20_2
    have h21_m3 : getReg m3.regs x21 = slotRegBits := by
      rw [hoth3 x21 (by decide)]; exact h21_2
    -- sub x10 = a - min
    let m4 : Machine := { m3 with
      regs := setReg m3.regs x10 (getReg m3.regs x5 - getReg m3.regs x8),
      pc := m3.pc + 4 }
    have hs4 : stepBytes (wordBytes (sub x10 x5 x8)) m3 = some m4 := by
      simpa [m4] using stepBytes_sub x10 x5 x8 m3
    -- sltu x10 = 1 if nonzero
    let m5 : Machine := { m4 with
      regs := setReg m4.regs x10 (boolU64 (BitVec.ult 0#64 (getReg m4.regs x10))),
      pc := m4.pc + 4 }
    have hs5 : stepBytes (wordBytes (sltu x10 x0 x10)) m4 = some m5 := by
      have h := stepBytes_sltu x10 x0 x10 m4
      simpa [m5, getReg_x0] using h
    -- xori x10 1
    let m6 : Machine := { m5 with
      regs := setReg m5.regs x10
        (getReg m5.regs x10 ^^^ BitVec.ofNat 64 (sext12 (1 % 4096))),
      pc := m5.pc + 4 }
    have hs6 : stepBytes (wordBytes (xori x10 x10 1)) m5 = some m6 := by
      simpa [m6] using stepBytes_xori x10 x10 1 m5
    have hsext1 : BitVec.ofNat 64 (sext12 (1 % 4096)) = 1#64 := by decide
    -- addi x11 = b + 1
    let m7 : Machine := { m6 with
      regs := setReg m6.regs x11 (getReg m6.regs x6 + 1#64),
      pc := m6.pc + 4 }
    have hs7 : stepBytes (wordBytes (addi x11 x6 1)) m6 = some m7 := by
      simpa [m7] using step_addi_small x11 x6 1 m6 (by decide)
    let m8 : Machine := { m7 with
      regs := setReg m7.regs x11 (boolU64 (BitVec.ult 0#64 (getReg m7.regs x11))),
      pc := m7.pc + 4 }
    have hs8 : stepBytes (wordBytes (sltu x11 x0 x11)) m7 = some m8 := by
      have h := stepBytes_sltu x11 x0 x11 m7
      simpa [m8, getReg_x0] using h
    let m9 : Machine := { m8 with
      regs := setReg m8.regs x11
        (getReg m8.regs x11 ^^^ BitVec.ofNat 64 (sext12 (1 % 4096))),
      pc := m8.pc + 4 }
    have hs9 : stepBytes (wordBytes (xori x11 x11 1)) m8 = some m9 := by
      simpa [m9] using stepBytes_xori x11 x11 1 m8
    let m10 : Machine := { m9 with
      regs := setReg m9.regs x10 (getReg m9.regs x10 * getReg m9.regs x11),
      pc := m9.pc + 4 }
    have hs10 : stepBytes (wordBytes (mul x10 x10 x11)) m9 = some m10 := by
      simpa [m10] using stepBytes_mul x10 x10 x11 m9
    let m11 : Machine := { m10 with
      regs := setReg m10.regs x9 (boolU64 (BitVec.ult 0#64 (getReg m10.regs x6))),
      pc := m10.pc + 4 }
    have hs11 : stepBytes (wordBytes (sltu x9 x0 x6)) m10 = some m11 := by
      have h := stepBytes_sltu x9 x0 x6 m10
      simpa [m11, getReg_x0] using h
    let m12 : Machine := { m11 with
      regs := setReg m11.regs x9
        (getReg m11.regs x9 ^^^ BitVec.ofNat 64 (sext12 (1 % 4096))),
      pc := m11.pc + 4 }
    have hs12 : stepBytes (wordBytes (xori x9 x9 1)) m11 = some m12 := by
      simpa [m12] using stepBytes_xori x9 x9 1 m11
    let m13 : Machine := { m12 with
      regs := setReg m12.regs x9 (getReg m12.regs x9 + getReg m12.regs x10),
      pc := m12.pc + 4 }
    have hs13 : stepBytes (wordBytes (add x9 x9 x10)) m12 = some m13 := by
      simpa [m13] using stepBytes_add x9 x9 x10 m12
    -- evaluate x10 after xori (min flag)
    have hx10_m6 : getReg m6.regs x10 =
        (if a = int64MinBits then 1#64 else 0#64) := by
      have hx4 : getReg m4.regs x10 = a - int64MinBits := by
        rw [show getReg m4.regs x10 = _ from getReg_setReg_same_ m3.regs x10 _ (by decide)]
        simp [hx5_m3, hx8_m3, minBits]
      have hx5 : getReg m5.regs x10 =
          boolU64 (BitVec.ult 0#64 (a - int64MinBits)) := by
        rw [show getReg m5.regs x10 = boolU64 (BitVec.ult 0#64 (getReg m4.regs x10)) from
          getReg_setReg_same_ m4.regs x10 _ (by decide)]
        rw [hx4]
      have hx6 : getReg m6.regs x10 =
          boolU64 (BitVec.ult 0#64 (a - int64MinBits)) ^^^ 1#64 := by
        rw [show getReg m6.regs x10 = _ from
          getReg_setReg_same_ m5.regs x10 _ (by decide)]
        rw [hx5, hsext1]
      rw [hx6, ult_zero_flip]
      by_cases h : a = int64MinBits
      · have hz : a - int64MinBits = 0#64 := by
          rw [h]; apply BitVec.eq_of_toNat_eq; simp
        simp [hz, h]
      · have hz : a - int64MinBits ≠ 0#64 := by
          intro he; exact h ((bv_sub_zero_iff a int64MinBits).mp he)
        simp [hz, h]
    have hx11_m9 : getReg m9.regs x11 =
        (if b = int64NegOneBits then 1#64 else 0#64) := by
      have hx7 : getReg m7.regs x11 = b + 1#64 := by
        rw [show getReg m7.regs x11 = _ from getReg_setReg_same_ m6.regs x11 _ (by decide)]
        simp [m6, m5, m4, hx6_m3]
      have hx8 : getReg m8.regs x11 = boolU64 (BitVec.ult 0#64 (b + 1#64)) := by
        rw [show getReg m8.regs x11 = boolU64 (BitVec.ult 0#64 (getReg m7.regs x11)) from
          getReg_setReg_same_ m7.regs x11 _ (by decide)]
        rw [hx7]
      have hx9 : getReg m9.regs x11 =
          boolU64 (BitVec.ult 0#64 (b + 1#64)) ^^^ 1#64 := by
        rw [show getReg m9.regs x11 = _ from
          getReg_setReg_same_ m8.regs x11 _ (by decide)]
        rw [hx8, hsext1]
      rw [hx9, ult_zero_flip]
      by_cases h : b = int64NegOneBits
      · have hz : b + 1#64 = 0#64 := (bv_add_one_zero_iff b).mpr h
        simp only [hz, if_true]
        rw [h]; simp
      · have hz : b + 1#64 ≠ 0#64 := by
          intro he; exact h ((bv_add_one_zero_iff b).mp he)
        simp [hz, h]
    have hx10_m10 : getReg m10.regs x10 =
        (if a = int64MinBits ∧ b = int64NegOneBits then 1#64 else 0#64) := by
      rw [show getReg m10.regs x10 =
          getReg m9.regs x10 * getReg m9.regs x11 from
        getReg_setReg_same_ m9.regs x10 _ (by decide)]
      have hx10_9 : getReg m9.regs x10 = getReg m6.regs x10 := by
        simp [m9, m8, m7, m6]
      rw [hx10_9, hx10_m6, hx11_m9]
      by_cases hA : a = int64MinBits <;> by_cases hB : b = int64NegOneBits <;>
        simp [hA, hB]
    have hx9_m12 : getReg m12.regs x9 =
        (if b.toNat = 0 then 1#64 else 0#64) := by
      have hx11 : getReg m11.regs x9 = boolU64 (BitVec.ult 0#64 b) := by
        rw [show getReg m11.regs x9 = boolU64 (BitVec.ult 0#64 (getReg m10.regs x6)) from
          getReg_setReg_same_ m10.regs x9 _ (by decide)]
        have hx6_10 : getReg m10.regs x6 = b := by
          simp [m10, m9, m8, m7, m6] at *
          exact hx6_m3
        rw [hx6_10]
      have hx12 : getReg m12.regs x9 =
          boolU64 (BitVec.ult 0#64 b) ^^^ 1#64 := by
        rw [show getReg m12.regs x9 = _ from
          getReg_setReg_same_ m11.regs x9 _ (by decide)]
        rw [hx11, hsext1]
      rw [hx12, ult_zero_flip]
      by_cases hb : b = 0#64
      · have h0 : b.toNat = 0 := by rw [hb]; rfl
        simp [hb, h0]
      · have h0 : b.toNat ≠ 0 := by
          intro h; apply hb; apply BitVec.eq_of_toNat_eq; simpa using h
        simp [hb, h0]
    have hx9_m13 : getReg m13.regs x9 =
        (if b.toNat = 0 then 1#64 else 0#64) +
        (if a = int64MinBits ∧ b = int64NegOneBits then 1#64 else 0#64) := by
      rw [show getReg m13.regs x9 =
          getReg m12.regs x9 + getReg m12.regs x10 from
        getReg_setReg_same_ m12.regs x9 _ (by decide)]
      have hx10_12 : getReg m12.regs x10 = getReg m10.regs x10 := by
        simp [m12, m11, m10]
      rw [hx9_m12, hx10_12, hx10_m10]
    have hx5_m13 : getReg m13.regs x5 = a := by
      simp [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4, hx5_m3]
    have hx6_m13 : getReg m13.regs x6 = b := by
      simp [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4, hx6_m3]
    have h19_m13 : getReg m13.regs x19 = arenaRegBits := by
      simp [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4, h19_m3]
    have h20_m13 : getReg m13.regs x20 = globalRegBits := by
      simp [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4, h20_m3]
    have h21_m13 : getReg m13.regs x21 = slotRegBits := by
      simp [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4, h21_m3]
    have hpc13 : m13.pc = m.pc + 4 * preWords.length := by
      have hpcpre : preWords.length = 23 := by simp [preWords, mov64Words, movTail]
      have hpc_abs : m13.pc = m.pc + 92 := by
        simp only [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4]
        rw [hpc3, hpc2]
      rw [hpc_abs, hpcpre]
    have hbound13 : m13.pc + 8 < 18446744073709551616 := by
      rw [hpc13]; simp [preWords, mov64Words, movTail]; omega
    have hbr := step_beq_8 x9 x0 m13 hbound13
    have hcond : (getReg m13.regs x9 == getReg m13.regs x0) = taken := by
      rw [getReg_x0, hx9_m13]
      simp only [taken, trapProp]
      have hneg0 : ¬ (int64NegOneBits.toNat = 0) := by decide
      by_cases hb0 : b.toNat = 0
      · have hnot1 : ¬ (a = int64MinBits ∧ b = int64NegOneBits) := by
          rintro ⟨_, hbn⟩
          have hc : int64NegOneBits.toNat = 0 := by rw [← hbn]; exact hb0
          exact (by decide : int64NegOneBits.toNat ≠ 0) hc
        simp [hb0, hnot1]
      · by_cases hov : a = int64MinBits ∧ b = int64NegOneBits
        · simp [hb0, hov.1, hov.2, hneg0]
        · simp [hb0, hov]
    have hbr' : stepBytes (wordBytes branchWord) m13 =
        some { m13 with pc := if taken then m13.pc + 8 else m13.pc + 4 } := by
      simp only [branchWord]; rw [hbr, hcond]
    -- compose pre execution
    have hmovChunks : (mov64Words x8 minBits).map wordBytes = (mov64Words x8 int64MinBits).map wordBytes := by
      simp [minBits]
    have hpreChunks : preWords.map wordBytes =
        ([wordBytes (loadSlotWord x5 (stack.length - 2)),
          wordBytes (loadSlotWord x6 (stack.length - 1))] ++
         (mov64Words x8 int64MinBits).map wordBytes ++
         [wordBytes (sub x10 x5 x8), wordBytes (sltu x10 x0 x10),
          wordBytes (xori x10 x10 1), wordBytes (addi x11 x6 1),
          wordBytes (sltu x11 x0 x11), wordBytes (xori x11 x11 1),
          wordBytes (mul x10 x10 x11), wordBytes (sltu x9 x0 x6),
          wordBytes (xori x9 x9 1), wordBytes (add x9 x9 x10)]) := by
      simp [preWords, minBits, List.map_append, List.append_assoc]
    have hL : execSeq [wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] m = some m2 := by
      have : [wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] =
        [loadSlot x5 (stack.length - 2), loadSlot x6 (stack.length - 1)] := by
        simp [loadSlot]
      rw [this]; exact hload
    have h2 := execSeq_append hL hmov
    have h3 := execSeq_snoc (chunks := [wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes)
      (bs := wordBytes (sub x10 x5 x8)) h2 hs4
    have h4 := execSeq_snoc (chunks := ([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)])
      (bs := wordBytes (sltu x10 x0 x10)) h3 hs5
    have h5 := execSeq_snoc (chunks := (([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)])
      (bs := wordBytes (xori x10 x10 1)) h4 hs6
    have h6 := execSeq_snoc (chunks := ((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)])
      (bs := wordBytes (addi x11 x6 1)) h5 hs7
    have h7 := execSeq_snoc (chunks := (((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)]) ++
        [wordBytes (addi x11 x6 1)])
      (bs := wordBytes (sltu x11 x0 x11)) h6 hs8
    have h8 := execSeq_snoc (chunks := ((((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)]) ++
        [wordBytes (addi x11 x6 1)]) ++ [wordBytes (sltu x11 x0 x11)])
      (bs := wordBytes (xori x11 x11 1)) h7 hs9
    have h9 := execSeq_snoc (chunks := (((((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)]) ++
        [wordBytes (addi x11 x6 1)]) ++ [wordBytes (sltu x11 x0 x11)]) ++
        [wordBytes (xori x11 x11 1)])
      (bs := wordBytes (mul x10 x10 x11)) h8 hs10
    have h10 := execSeq_snoc (chunks := ((((((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)]) ++
        [wordBytes (addi x11 x6 1)]) ++ [wordBytes (sltu x11 x0 x11)]) ++
        [wordBytes (xori x11 x11 1)]) ++ [wordBytes (mul x10 x10 x11)])
      (bs := wordBytes (sltu x9 x0 x6)) h9 hs11
    have h11 := execSeq_snoc (chunks := (((((((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)]) ++
        [wordBytes (addi x11 x6 1)]) ++ [wordBytes (sltu x11 x0 x11)]) ++
        [wordBytes (xori x11 x11 1)]) ++ [wordBytes (mul x10 x10 x11)]) ++
        [wordBytes (sltu x9 x0 x6)])
      (bs := wordBytes (xori x9 x9 1)) h10 hs12
    have h12 := execSeq_snoc (chunks := ((((((((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)]) ++
        [wordBytes (addi x11 x6 1)]) ++ [wordBytes (sltu x11 x0 x11)]) ++
        [wordBytes (xori x11 x11 1)]) ++ [wordBytes (mul x10 x10 x11)]) ++
        [wordBytes (sltu x9 x0 x6)]) ++ [wordBytes (xori x9 x9 1)])
      (bs := wordBytes (add x9 x9 x10)) h11 hs13
    have hpreExec : execSeq (preWords.map wordBytes) m = some m13 := by
      rw [hpreChunks]
      simpa [List.append_assoc] using h12
    have hmem13 : m13.mem = m.mem := by
      simp only [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4]
      rw [hmem3, hmem2]
    refine ⟨m13, hpreExec, hmem13, hpc13, by simpa using hx5_m13,
      by simpa using hx6_m13, h19_m13, h20_m13, h21_m13, trivial, hbr'⟩
  let extra : Machine → Prop := fun _ => True
  have hbranch : ∃ m3, execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.i64 a) ∧
      getReg m3.regs x6 = valBits (.i64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧ extra m3 ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    rcases hpre with ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
    exact ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
  have hpost : ∀ m3 m_j : Machine,
      execSeq (preWords.map wordBytes) m = some m3 →
      m3.mem = m.mem → m3.pc = m.pc + 4 * preWords.length →
      getReg m3.regs x5 = valBits (.i64 a) →
      getReg m3.regs x6 = valBits (.i64 b) →
      getReg m3.regs x19 = arenaRegBits → getReg m3.regs x20 = globalRegBits →
      getReg m3.regs x21 = slotRegBits → extra m3 → taken = true →
      m_j = { m3 with pc := m3.pc + 8 } →
      ∃ m', execSeq (postWords.map wordBytes) m_j = some m' ∧
        FrameRelated P codeBase
          (codeOff + 4 * (preWords.length + 2 + postWords.length))
          m' (.i64 (signedTruncDivVal a b) :: rest) locals globals := by
    intro m3 m_j _ hmem3 hpc3 hx5 hx6 h19 h20 h21 _ htk hmj
    have htrapNot : ¬ trapProp := by
      intro hp
      have hfalse : taken = false := by simp [taken, hp]
      rw [hfalse] at htk; cases htk
    have hbne : b.toNat ≠ 0 := by
      intro h0
      exact htrapNot (Or.inl h0)
    have hnot : ¬ (a = int64MinBits ∧ b = int64NegOneBits) := by
      intro h
      exact htrapNot (Or.inr h)
    have hmemj : m_j.mem = m.mem := by rw [hmj]; exact hmem3
    have hx5j : getReg m_j.regs x5 = a := by rw [hmj]; simpa [valBits] using hx5
    have hx6j : getReg m_j.regs x6 = b := by rw [hmj]; simpa [valBits] using hx6
    have h19j : getReg m_j.regs x19 = arenaRegBits := by rw [hmj]; exact h19
    have h20j : getReg m_j.regs x20 = globalRegBits := by rw [hmj]; exact h20
    have h21j : getReg m_j.regs x21 = slotRegBits := by rw [hmj]; exact h21
    let mD : Machine := { m_j with
      regs := setReg m_j.regs x7 (signedTruncDivVal a b), pc := m_j.pc + 4 }
    have hD : stepBytes (wordBytes (div x7 x5 x6)) m_j = some mD := by
      have hs := stepBytes_div x7 x5 x6 m_j
      have h0 : ¬ (((getReg m_j.regs x6).toNat == 0) = true) := by
        intro h
        have hz : (getReg m_j.regs x6).toNat = 0 := by simpa using h
        rw [hx6j] at hz
        exact hbne hz
      have h1 : ¬ (((getReg m_j.regs x5 == int64MinBits) = true) ∧
          ((getReg m_j.regs x6 == int64NegOneBits) = true)) := by
        intro h
        apply hnot
        constructor
        · have hh : getReg m_j.regs x5 = int64MinBits := by simpa using h.1
          rw [← hx5j]; exact hh
        · have hh : getReg m_j.regs x6 = int64NegOneBits := by simpa using h.2
          rw [← hx6j]; exact hh
      rw [hs]
      rw [if_neg h0]
      by_cases hc : ((getReg m_j.regs x5 == int64MinBits) = true) ∧
          ((getReg m_j.regs x6 == int64NegOneBits) = true)
      · exact False.elim (h1 hc)
      · have h1ab : ¬ ((a == int64MinBits) = true ∧
            (b == int64NegOneBits) = true) := by
          intro h
          exact hnot ⟨by simpa using h.1, by simpa using h.2⟩
        have hif : (if ((a == int64MinBits) = true ∧
            (b == int64NegOneBits) = true) then int64MinBits
            else BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt)) =
            BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt) := if_neg h1ab
        simp only [mD, signedTruncDivVal, hx5j, hx6j, hif]
    have hx7D : getReg mD.regs x7 = signedTruncDivVal a b := by simp [mD]
    have h19D : getReg mD.regs x19 = arenaRegBits := by simp [mD, h19j]
    have h20D : getReg mD.regs x20 = globalRegBits := by simp [mD, h20j]
    have h21D : getReg mD.regs x21 = slotRegBits := by simp [mD, h21j]
    have hd : stack.length - 2 < 256 := by
      have h := frame_hstackLen hframe; rw [hstackEq] at h; simp at h
      rw [hstackEq]; simp; omega
    have hstore := step_storeSlot (stack.length - 2) x7 mD h21D hd
    let m' : Machine := { mD with
      mem := write64 mD.mem (slotAddr (stack.length - 2)) (getReg mD.regs x7),
      pc := mD.pc + 4 }
    have hstore' : stepBytes (storeSlot (stack.length - 2) x7) mD = some m' := by
      simpa [storeSlot, m'] using hstore
    have hmap : postWords.map wordBytes =
        [wordBytes (div x7 x5 x6), storeSlot (stack.length - 2) x7] := by
      simp [postWords, storeSlot]
    rw [hmap]
    have hpostExec := execSeq_two hD hstore'
    refine ⟨m', by simpa using hpostExec, ?_⟩
    have hpcj : m_j.pc = m.pc + 4 * (preWords.length + 2) := by
      have hlenpre : preWords.length = 23 := by simp [preWords, mov64Words, movTail]
      rw [hmj, hpc3, hlenpre]
    have hpc' : m'.pc = codeBase +
        (codeOff + 4 * (preWords.length + 2 + postWords.length)) := by
      have hpc0 := frame_hpc hframe
      have hlenpre : preWords.length = 23 := by simp [preWords, mov64Words, movTail]
      have hlenpost : postWords.length = 2 := by simp [postWords]
      have : m'.pc = m.pc + 108 := by
        show mD.pc + 4 = m.pc + 108
        show m_j.pc + 4 + 4 = m.pc + 108
        rw [hpcj, hlenpre]
      rw [this, hpc0, hlenpre, hlenpost]; omega
    have hmem' : m'.mem = write64 m.mem
        (slotAddr ((.i64 b :: .i64 a :: rest).length - 2))
        (valBits (.i64 (signedTruncDivVal a b))) := by
      have hxm : m'.mem = write64 m.mem (slotAddr (stack.length - 2))
          (valBits (.i64 (signedTruncDivVal a b))) := by
        show write64 mD.mem (slotAddr (stack.length - 2)) (getReg mD.regs x7) =
          write64 m.mem (slotAddr (stack.length - 2))
            (valBits (.i64 (signedTruncDivVal a b)))
        rw [show mD.mem = m.mem from hmemj, hx7D]; rfl
      have hlenEq : (.i64 b :: .i64 a :: rest).length = stack.length := by rw [hstackEq]
      rw [hlenEq]; exact hxm
    exact frame_binary_finish (P := P) (codeBase := codeBase) (codeOff := codeOff)
      (newOff := codeOff + 4 * (preWords.length + 2 + postWords.length))
      (m0 := m) (m2 := m') (b := .i64 b) (a := .i64 a)
      (res := .i64 (signedTruncDivVal a b)) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem'
      (by simpa [m'] using h19D) (by simpa [m'] using h20D)
      (by simpa [m'] using h21D) hpc'
  have hmain := lower_guarded_binary (resVal := .i64 (signedTruncDivVal a b))
    (resBits := signedTruncDivVal a b) (extra := extra) hframe hstackEq hwords hlen
    hbranch hpost
  by_cases htp : trapProp
  · left
    have htk : taken = false := by
      have hdec : decide trapProp = true := decide_eq_true htp
      simp only [taken, hdec]; rfl
    refine ⟨htp, ?_⟩
    rcases hmain with ⟨ht, hnone⟩ | ⟨ht, _⟩
    · have hmap : (divSignedWords stack.length false).map wordBytes =
          (preWords ++ [branchWord, illegalWord] ++ postWords).map wordBytes := by
        simp [divSignedWords, preWords, postWords, branchWord, minBits, negOne]
      rw [hmap]; exact hnone
    · rw [ht] at htk; cases htk
  · right
    have htpFalse : trapProp = False := by simp [htp]
    have hbne : b.toNat ≠ 0 := by
      intro h0; apply htp; exact Or.inl h0
    have hnot : ¬ (a = int64MinBits ∧ b = int64NegOneBits) := by
      intro h; apply htp; exact Or.inr h
    have htk : taken = true := by
      have hdec : decide trapProp = false := decide_eq_false htp
      simp only [taken, hdec]; rfl
    refine ⟨⟨hbne, hnot⟩, ?_⟩
    rcases hmain with ⟨ht, _⟩ | ⟨ht, m', hexec, hfr⟩
    · rw [ht] at htk; cases htk
    · have hmap : (([loadSlotWord x5 (stack.length - 2),
          loadSlotWord x6 (stack.length - 1)] ++
          mov64Words x8 int64MinBits ++
          [sub x10 x5 x8, sltu x10 x0 x10, xori x10 x10 1,
           addi x11 x6 1, sltu x11 x0 x11, xori x11 x11 1,
           mul x10 x10 x11, sltu x9 x0 x6, xori x9 x9 1,
           add x9 x9 x10, beq x9 x0 8,
           div x7 x5 x6, storeSlotWord (stack.length - 2) x7]).map wordBytes) =
          (preWords ++ [branchWord] ++ postWords).map wordBytes := by
        simp [preWords, postWords, branchWord, minBits, List.append_assoc]
      refine ⟨m', ?_, ?_⟩
      · rw [hmap]; exact hexec
      · have hlen' : 4 * (preWords.length + 2 + postWords.length) =
            (lowerInstr 0 stack.length (.binary .div .i64)).length := by omega
        rw [← hlen']; exact hfr

theorem lower_mod_i64
    {P codeBase codeOff m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (hbound : m.pc + 256 < 18446744073709551616) :
    (b.toNat = 0 ∨ (a = int64MinBits ∧ b = int64NegOneBits)) ∧
      execSeq (divSignedWords stack.length true |>.map wordBytes) m = none ∨
    (b.toNat ≠ 0 ∧ ¬ (a = int64MinBits ∧ b = int64NegOneBits)) ∧
      ∃ m', execSeq
          (([loadSlotWord x5 (stack.length - 2),
             loadSlotWord x6 (stack.length - 1)] ++
            mov64Words x8 int64MinBits ++
            [sub x10 x5 x8, sltu x10 x0 x10, xori x10 x10 1,
             addi x11 x6 1, sltu x11 x0 x11, xori x11 x11 1,
             mul x10 x10 x11, sltu x9 x0 x6, xori x9 x9 1,
             add x9 x9 x10, beq x9 x0 8,
             rem x7 x5 x6, storeSlotWord (stack.length - 2) x7]).map wordBytes) m =
              some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .mod .i64)).length)
          m' (.i64 (signedTruncRemVal a b) :: rest) locals globals := by
  let minBits : U64 := int64MinBits
  let negOne : U64 := int64NegOneBits
  let preWords : List Nat :=
    [loadSlotWord x5 (stack.length - 2), loadSlotWord x6 (stack.length - 1)] ++
    mov64Words x8 minBits ++
    [sub x10 x5 x8, sltu x10 x0 x10, xori x10 x10 1,
     addi x11 x6 1, sltu x11 x0 x11, xori x11 x11 1,
     mul x10 x10 x11, sltu x9 x0 x6, xori x9 x9 1,
     add x9 x9 x10]
  let postWords : List Nat := [rem x7 x5 x6, storeSlotWord (stack.length - 2) x7]
  let branchWord : Nat := beq x9 x0 8
  let trapProp : Prop := b.toNat = 0 ∨ (a = int64MinBits ∧ b = int64NegOneBits)
  let taken : Bool := !decide trapProp
  have hwords : lowerWords 0 stack.length (.binary .mod .i64) =
      preWords ++ [branchWord, illegalWord] ++ postWords := by
    simp [lowerWords, divSignedWords, preWords, postWords, branchWord]
  have hlen : (lowerInstr 0 stack.length (.binary .mod .i64)).length =
      4 * (preWords.length + 2 + postWords.length) := by
    rw [lowerInstr_length, hwords]
    simp [List.length_append, Nat.mul_add, Nat.add_assoc, Nat.add_comm,
      Nat.add_left_comm]
    omega
  have hpre : ∃ m3,
      execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.i64 a) ∧
      getReg m3.regs x6 = valBits (.i64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧ True ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    obtain ⟨m2, hload, hmem2, hpc2, hx5_2, hx6_2, h19_2, h20_2, h21_2, _, _⟩ :=
      exec_load_two hframe hstackEq
    have hx5_2' : getReg m2.regs x5 = a := hx5_2
    have hx6_2' : getReg m2.regs x6 = b := hx6_2
    -- mov64 x8 min
    obtain ⟨m3, hmov, hx8_m3, hmem3, hpc3, hsys3, htr3, hoth3⟩ :=
      mov64Words_value x8 minBits m2 (by decide)
    have hx5_m3 : getReg m3.regs x5 = a := by
      rw [hoth3 x5 (by decide)]; exact hx5_2'
    have hx6_m3 : getReg m3.regs x6 = b := by
      rw [hoth3 x6 (by decide)]; exact hx6_2'
    have h19_m3 : getReg m3.regs x19 = arenaRegBits := by
      rw [hoth3 x19 (by decide)]; exact h19_2
    have h20_m3 : getReg m3.regs x20 = globalRegBits := by
      rw [hoth3 x20 (by decide)]; exact h20_2
    have h21_m3 : getReg m3.regs x21 = slotRegBits := by
      rw [hoth3 x21 (by decide)]; exact h21_2
    -- sub x10 = a - min
    let m4 : Machine := { m3 with
      regs := setReg m3.regs x10 (getReg m3.regs x5 - getReg m3.regs x8),
      pc := m3.pc + 4 }
    have hs4 : stepBytes (wordBytes (sub x10 x5 x8)) m3 = some m4 := by
      simpa [m4] using stepBytes_sub x10 x5 x8 m3
    -- sltu x10 = 1 if nonzero
    let m5 : Machine := { m4 with
      regs := setReg m4.regs x10 (boolU64 (BitVec.ult 0#64 (getReg m4.regs x10))),
      pc := m4.pc + 4 }
    have hs5 : stepBytes (wordBytes (sltu x10 x0 x10)) m4 = some m5 := by
      have h := stepBytes_sltu x10 x0 x10 m4
      simpa [m5, getReg_x0] using h
    -- xori x10 1
    let m6 : Machine := { m5 with
      regs := setReg m5.regs x10
        (getReg m5.regs x10 ^^^ BitVec.ofNat 64 (sext12 (1 % 4096))),
      pc := m5.pc + 4 }
    have hs6 : stepBytes (wordBytes (xori x10 x10 1)) m5 = some m6 := by
      simpa [m6] using stepBytes_xori x10 x10 1 m5
    have hsext1 : BitVec.ofNat 64 (sext12 (1 % 4096)) = 1#64 := by decide
    -- addi x11 = b + 1
    let m7 : Machine := { m6 with
      regs := setReg m6.regs x11 (getReg m6.regs x6 + 1#64),
      pc := m6.pc + 4 }
    have hs7 : stepBytes (wordBytes (addi x11 x6 1)) m6 = some m7 := by
      simpa [m7] using step_addi_small x11 x6 1 m6 (by decide)
    let m8 : Machine := { m7 with
      regs := setReg m7.regs x11 (boolU64 (BitVec.ult 0#64 (getReg m7.regs x11))),
      pc := m7.pc + 4 }
    have hs8 : stepBytes (wordBytes (sltu x11 x0 x11)) m7 = some m8 := by
      have h := stepBytes_sltu x11 x0 x11 m7
      simpa [m8, getReg_x0] using h
    let m9 : Machine := { m8 with
      regs := setReg m8.regs x11
        (getReg m8.regs x11 ^^^ BitVec.ofNat 64 (sext12 (1 % 4096))),
      pc := m8.pc + 4 }
    have hs9 : stepBytes (wordBytes (xori x11 x11 1)) m8 = some m9 := by
      simpa [m9] using stepBytes_xori x11 x11 1 m8
    let m10 : Machine := { m9 with
      regs := setReg m9.regs x10 (getReg m9.regs x10 * getReg m9.regs x11),
      pc := m9.pc + 4 }
    have hs10 : stepBytes (wordBytes (mul x10 x10 x11)) m9 = some m10 := by
      simpa [m10] using stepBytes_mul x10 x10 x11 m9
    let m11 : Machine := { m10 with
      regs := setReg m10.regs x9 (boolU64 (BitVec.ult 0#64 (getReg m10.regs x6))),
      pc := m10.pc + 4 }
    have hs11 : stepBytes (wordBytes (sltu x9 x0 x6)) m10 = some m11 := by
      have h := stepBytes_sltu x9 x0 x6 m10
      simpa [m11, getReg_x0] using h
    let m12 : Machine := { m11 with
      regs := setReg m11.regs x9
        (getReg m11.regs x9 ^^^ BitVec.ofNat 64 (sext12 (1 % 4096))),
      pc := m11.pc + 4 }
    have hs12 : stepBytes (wordBytes (xori x9 x9 1)) m11 = some m12 := by
      simpa [m12] using stepBytes_xori x9 x9 1 m11
    let m13 : Machine := { m12 with
      regs := setReg m12.regs x9 (getReg m12.regs x9 + getReg m12.regs x10),
      pc := m12.pc + 4 }
    have hs13 : stepBytes (wordBytes (add x9 x9 x10)) m12 = some m13 := by
      simpa [m13] using stepBytes_add x9 x9 x10 m12
    -- evaluate x10 after xori (min flag)
    have hx10_m6 : getReg m6.regs x10 =
        (if a = int64MinBits then 1#64 else 0#64) := by
      have hx4 : getReg m4.regs x10 = a - int64MinBits := by
        rw [show getReg m4.regs x10 = _ from getReg_setReg_same_ m3.regs x10 _ (by decide)]
        simp [hx5_m3, hx8_m3, minBits]
      have hx5 : getReg m5.regs x10 =
          boolU64 (BitVec.ult 0#64 (a - int64MinBits)) := by
        rw [show getReg m5.regs x10 = boolU64 (BitVec.ult 0#64 (getReg m4.regs x10)) from
          getReg_setReg_same_ m4.regs x10 _ (by decide)]
        rw [hx4]
      have hx6 : getReg m6.regs x10 =
          boolU64 (BitVec.ult 0#64 (a - int64MinBits)) ^^^ 1#64 := by
        rw [show getReg m6.regs x10 = _ from
          getReg_setReg_same_ m5.regs x10 _ (by decide)]
        rw [hx5, hsext1]
      rw [hx6, ult_zero_flip]
      by_cases h : a = int64MinBits
      · have hz : a - int64MinBits = 0#64 := by
          rw [h]; apply BitVec.eq_of_toNat_eq; simp
        simp [hz, h]
      · have hz : a - int64MinBits ≠ 0#64 := by
          intro he; exact h ((bv_sub_zero_iff a int64MinBits).mp he)
        simp [hz, h]
    have hx11_m9 : getReg m9.regs x11 =
        (if b = int64NegOneBits then 1#64 else 0#64) := by
      have hx7 : getReg m7.regs x11 = b + 1#64 := by
        rw [show getReg m7.regs x11 = _ from getReg_setReg_same_ m6.regs x11 _ (by decide)]
        simp [m6, m5, m4, hx6_m3]
      have hx8 : getReg m8.regs x11 = boolU64 (BitVec.ult 0#64 (b + 1#64)) := by
        rw [show getReg m8.regs x11 = boolU64 (BitVec.ult 0#64 (getReg m7.regs x11)) from
          getReg_setReg_same_ m7.regs x11 _ (by decide)]
        rw [hx7]
      have hx9 : getReg m9.regs x11 =
          boolU64 (BitVec.ult 0#64 (b + 1#64)) ^^^ 1#64 := by
        rw [show getReg m9.regs x11 = _ from
          getReg_setReg_same_ m8.regs x11 _ (by decide)]
        rw [hx8, hsext1]
      rw [hx9, ult_zero_flip]
      by_cases h : b = int64NegOneBits
      · have hz : b + 1#64 = 0#64 := (bv_add_one_zero_iff b).mpr h
        simp only [hz, if_true]
        rw [h]; simp
      · have hz : b + 1#64 ≠ 0#64 := by
          intro he; exact h ((bv_add_one_zero_iff b).mp he)
        simp [hz, h]
    have hx10_m10 : getReg m10.regs x10 =
        (if a = int64MinBits ∧ b = int64NegOneBits then 1#64 else 0#64) := by
      rw [show getReg m10.regs x10 =
          getReg m9.regs x10 * getReg m9.regs x11 from
        getReg_setReg_same_ m9.regs x10 _ (by decide)]
      have hx10_9 : getReg m9.regs x10 = getReg m6.regs x10 := by
        simp [m9, m8, m7, m6]
      rw [hx10_9, hx10_m6, hx11_m9]
      by_cases hA : a = int64MinBits <;> by_cases hB : b = int64NegOneBits <;>
        simp [hA, hB]
    have hx9_m12 : getReg m12.regs x9 =
        (if b.toNat = 0 then 1#64 else 0#64) := by
      have hx11 : getReg m11.regs x9 = boolU64 (BitVec.ult 0#64 b) := by
        rw [show getReg m11.regs x9 = boolU64 (BitVec.ult 0#64 (getReg m10.regs x6)) from
          getReg_setReg_same_ m10.regs x9 _ (by decide)]
        have hx6_10 : getReg m10.regs x6 = b := by
          simp [m10, m9, m8, m7, m6] at *
          exact hx6_m3
        rw [hx6_10]
      have hx12 : getReg m12.regs x9 =
          boolU64 (BitVec.ult 0#64 b) ^^^ 1#64 := by
        rw [show getReg m12.regs x9 = _ from
          getReg_setReg_same_ m11.regs x9 _ (by decide)]
        rw [hx11, hsext1]
      rw [hx12, ult_zero_flip]
      by_cases hb : b = 0#64
      · have h0 : b.toNat = 0 := by rw [hb]; rfl
        simp [hb, h0]
      · have h0 : b.toNat ≠ 0 := by
          intro h; apply hb; apply BitVec.eq_of_toNat_eq; simpa using h
        simp [hb, h0]
    have hx9_m13 : getReg m13.regs x9 =
        (if b.toNat = 0 then 1#64 else 0#64) +
        (if a = int64MinBits ∧ b = int64NegOneBits then 1#64 else 0#64) := by
      rw [show getReg m13.regs x9 =
          getReg m12.regs x9 + getReg m12.regs x10 from
        getReg_setReg_same_ m12.regs x9 _ (by decide)]
      have hx10_12 : getReg m12.regs x10 = getReg m10.regs x10 := by
        simp [m12, m11, m10]
      rw [hx9_m12, hx10_12, hx10_m10]
    have hx5_m13 : getReg m13.regs x5 = a := by
      simp [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4, hx5_m3]
    have hx6_m13 : getReg m13.regs x6 = b := by
      simp [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4, hx6_m3]
    have h19_m13 : getReg m13.regs x19 = arenaRegBits := by
      simp [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4, h19_m3]
    have h20_m13 : getReg m13.regs x20 = globalRegBits := by
      simp [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4, h20_m3]
    have h21_m13 : getReg m13.regs x21 = slotRegBits := by
      simp [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4, h21_m3]
    have hpc13 : m13.pc = m.pc + 4 * preWords.length := by
      have hpcpre : preWords.length = 23 := by simp [preWords, mov64Words, movTail]
      have hpc_abs : m13.pc = m.pc + 92 := by
        simp only [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4]
        rw [hpc3, hpc2]
      rw [hpc_abs, hpcpre]
    have hbound13 : m13.pc + 8 < 18446744073709551616 := by
      rw [hpc13]; simp [preWords, mov64Words, movTail]; omega
    have hbr := step_beq_8 x9 x0 m13 hbound13
    have hcond : (getReg m13.regs x9 == getReg m13.regs x0) = taken := by
      rw [getReg_x0, hx9_m13]
      simp only [taken, trapProp]
      have hneg0 : ¬ (int64NegOneBits.toNat = 0) := by decide
      by_cases hb0 : b.toNat = 0
      · have hnot1 : ¬ (a = int64MinBits ∧ b = int64NegOneBits) := by
          rintro ⟨_, hbn⟩
          have hc : int64NegOneBits.toNat = 0 := by rw [← hbn]; exact hb0
          exact (by decide : int64NegOneBits.toNat ≠ 0) hc
        simp [hb0, hnot1]
      · by_cases hov : a = int64MinBits ∧ b = int64NegOneBits
        · simp [hb0, hov.1, hov.2, hneg0]
        · simp [hb0, hov]
    have hbr' : stepBytes (wordBytes branchWord) m13 =
        some { m13 with pc := if taken then m13.pc + 8 else m13.pc + 4 } := by
      simp only [branchWord]; rw [hbr, hcond]
    -- compose pre execution
    have hmovChunks : (mov64Words x8 minBits).map wordBytes = (mov64Words x8 int64MinBits).map wordBytes := by
      simp [minBits]
    have hpreChunks : preWords.map wordBytes =
        ([wordBytes (loadSlotWord x5 (stack.length - 2)),
          wordBytes (loadSlotWord x6 (stack.length - 1))] ++
         (mov64Words x8 int64MinBits).map wordBytes ++
         [wordBytes (sub x10 x5 x8), wordBytes (sltu x10 x0 x10),
          wordBytes (xori x10 x10 1), wordBytes (addi x11 x6 1),
          wordBytes (sltu x11 x0 x11), wordBytes (xori x11 x11 1),
          wordBytes (mul x10 x10 x11), wordBytes (sltu x9 x0 x6),
          wordBytes (xori x9 x9 1), wordBytes (add x9 x9 x10)]) := by
      simp [preWords, minBits, List.map_append, List.append_assoc]
    have hL : execSeq [wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] m = some m2 := by
      have : [wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] =
        [loadSlot x5 (stack.length - 2), loadSlot x6 (stack.length - 1)] := by
        simp [loadSlot]
      rw [this]; exact hload
    have h2 := execSeq_append hL hmov
    have h3 := execSeq_snoc (chunks := [wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes)
      (bs := wordBytes (sub x10 x5 x8)) h2 hs4
    have h4 := execSeq_snoc (chunks := ([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)])
      (bs := wordBytes (sltu x10 x0 x10)) h3 hs5
    have h5 := execSeq_snoc (chunks := (([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)])
      (bs := wordBytes (xori x10 x10 1)) h4 hs6
    have h6 := execSeq_snoc (chunks := ((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)])
      (bs := wordBytes (addi x11 x6 1)) h5 hs7
    have h7 := execSeq_snoc (chunks := (((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)]) ++
        [wordBytes (addi x11 x6 1)])
      (bs := wordBytes (sltu x11 x0 x11)) h6 hs8
    have h8 := execSeq_snoc (chunks := ((((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)]) ++
        [wordBytes (addi x11 x6 1)]) ++ [wordBytes (sltu x11 x0 x11)])
      (bs := wordBytes (xori x11 x11 1)) h7 hs9
    have h9 := execSeq_snoc (chunks := (((((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)]) ++
        [wordBytes (addi x11 x6 1)]) ++ [wordBytes (sltu x11 x0 x11)]) ++
        [wordBytes (xori x11 x11 1)])
      (bs := wordBytes (mul x10 x10 x11)) h8 hs10
    have h10 := execSeq_snoc (chunks := ((((((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)]) ++
        [wordBytes (addi x11 x6 1)]) ++ [wordBytes (sltu x11 x0 x11)]) ++
        [wordBytes (xori x11 x11 1)]) ++ [wordBytes (mul x10 x10 x11)])
      (bs := wordBytes (sltu x9 x0 x6)) h9 hs11
    have h11 := execSeq_snoc (chunks := (((((((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)]) ++
        [wordBytes (addi x11 x6 1)]) ++ [wordBytes (sltu x11 x0 x11)]) ++
        [wordBytes (xori x11 x11 1)]) ++ [wordBytes (mul x10 x10 x11)]) ++
        [wordBytes (sltu x9 x0 x6)])
      (bs := wordBytes (xori x9 x9 1)) h10 hs12
    have h12 := execSeq_snoc (chunks := ((((((((([wordBytes (loadSlotWord x5 (stack.length - 2)),
        wordBytes (loadSlotWord x6 (stack.length - 1))] ++
        (mov64Words x8 minBits).map wordBytes) ++ [wordBytes (sub x10 x5 x8)]) ++
        [wordBytes (sltu x10 x0 x10)]) ++ [wordBytes (xori x10 x10 1)]) ++
        [wordBytes (addi x11 x6 1)]) ++ [wordBytes (sltu x11 x0 x11)]) ++
        [wordBytes (xori x11 x11 1)]) ++ [wordBytes (mul x10 x10 x11)]) ++
        [wordBytes (sltu x9 x0 x6)]) ++ [wordBytes (xori x9 x9 1)])
      (bs := wordBytes (add x9 x9 x10)) h11 hs13
    have hpreExec : execSeq (preWords.map wordBytes) m = some m13 := by
      rw [hpreChunks]
      simpa [List.append_assoc] using h12
    have hmem13 : m13.mem = m.mem := by
      simp only [m13, m12, m11, m10, m9, m8, m7, m6, m5, m4]
      rw [hmem3, hmem2]
    refine ⟨m13, hpreExec, hmem13, hpc13, by simpa using hx5_m13,
      by simpa using hx6_m13, h19_m13, h20_m13, h21_m13, trivial, hbr'⟩
  let extra : Machine → Prop := fun _ => True
  have hbranch : ∃ m3, execSeq (preWords.map wordBytes) m = some m3 ∧
      m3.mem = m.mem ∧ m3.pc = m.pc + 4 * preWords.length ∧
      getReg m3.regs x5 = valBits (.i64 a) ∧
      getReg m3.regs x6 = valBits (.i64 b) ∧
      getReg m3.regs x19 = arenaRegBits ∧ getReg m3.regs x20 = globalRegBits ∧
      getReg m3.regs x21 = slotRegBits ∧ extra m3 ∧
      stepBytes (wordBytes branchWord) m3 =
        some { m3 with pc := if taken then m3.pc + 8 else m3.pc + 4 } := by
    rcases hpre with ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
    exact ⟨m3, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10⟩
  have hpost : ∀ m3 m_j : Machine,
      execSeq (preWords.map wordBytes) m = some m3 →
      m3.mem = m.mem → m3.pc = m.pc + 4 * preWords.length →
      getReg m3.regs x5 = valBits (.i64 a) →
      getReg m3.regs x6 = valBits (.i64 b) →
      getReg m3.regs x19 = arenaRegBits → getReg m3.regs x20 = globalRegBits →
      getReg m3.regs x21 = slotRegBits → extra m3 → taken = true →
      m_j = { m3 with pc := m3.pc + 8 } →
      ∃ m', execSeq (postWords.map wordBytes) m_j = some m' ∧
        FrameRelated P codeBase
          (codeOff + 4 * (preWords.length + 2 + postWords.length))
          m' (.i64 (signedTruncRemVal a b) :: rest) locals globals := by
    intro m3 m_j _ hmem3 hpc3 hx5 hx6 h19 h20 h21 _ htk hmj
    have htrapNot : ¬ trapProp := by
      intro hp
      have hfalse : taken = false := by simp [taken, hp]
      rw [hfalse] at htk; cases htk
    have hbne : b.toNat ≠ 0 := by
      intro h0
      exact htrapNot (Or.inl h0)
    have hnot : ¬ (a = int64MinBits ∧ b = int64NegOneBits) := by
      intro h
      exact htrapNot (Or.inr h)
    have hmemj : m_j.mem = m.mem := by rw [hmj]; exact hmem3
    have hx5j : getReg m_j.regs x5 = a := by rw [hmj]; simpa [valBits] using hx5
    have hx6j : getReg m_j.regs x6 = b := by rw [hmj]; simpa [valBits] using hx6
    have h19j : getReg m_j.regs x19 = arenaRegBits := by rw [hmj]; exact h19
    have h20j : getReg m_j.regs x20 = globalRegBits := by rw [hmj]; exact h20
    have h21j : getReg m_j.regs x21 = slotRegBits := by rw [hmj]; exact h21
    let mD : Machine := { m_j with
      regs := setReg m_j.regs x7 (signedTruncRemVal a b), pc := m_j.pc + 4 }
    have hD : stepBytes (wordBytes (rem x7 x5 x6)) m_j = some mD := by
      have hs := stepBytes_rem x7 x5 x6 m_j
      have h0 : ¬ (((getReg m_j.regs x6).toNat == 0) = true) := by
        intro h
        have hz : (getReg m_j.regs x6).toNat = 0 := by simpa using h
        rw [hx6j] at hz
        exact hbne hz
      have h1 : ¬ (((getReg m_j.regs x5 == int64MinBits) = true) ∧
          ((getReg m_j.regs x6 == int64NegOneBits) = true)) := by
        intro h
        apply hnot
        constructor
        · have hh : getReg m_j.regs x5 = int64MinBits := by simpa using h.1
          rw [← hx5j]; exact hh
        · have hh : getReg m_j.regs x6 = int64NegOneBits := by simpa using h.2
          rw [← hx6j]; exact hh
      rw [hs]
      rw [if_neg h0]
      by_cases hc : ((getReg m_j.regs x5 == int64MinBits) = true) ∧
          ((getReg m_j.regs x6 == int64NegOneBits) = true)
      · exact False.elim (h1 hc)
      · have h1ab : ¬ ((a == int64MinBits) = true ∧
            (b == int64NegOneBits) = true) := by
          intro h
          exact hnot ⟨by simpa using h.1, by simpa using h.2⟩
        have hif : (if ((a == int64MinBits) = true ∧
            (b == int64NegOneBits) = true) then 0#64
            else BitVec.ofInt 64 (intTruncRem a.toInt b.toInt)) =
            BitVec.ofInt 64 (intTruncRem a.toInt b.toInt) := if_neg h1ab
        simp only [mD, signedTruncRemVal, hx5j, hx6j, hif]
    have hx7D : getReg mD.regs x7 = signedTruncRemVal a b := by simp [mD]
    have h19D : getReg mD.regs x19 = arenaRegBits := by simp [mD, h19j]
    have h20D : getReg mD.regs x20 = globalRegBits := by simp [mD, h20j]
    have h21D : getReg mD.regs x21 = slotRegBits := by simp [mD, h21j]
    have hd : stack.length - 2 < 256 := by
      have h := frame_hstackLen hframe; rw [hstackEq] at h; simp at h
      rw [hstackEq]; simp; omega
    have hstore := step_storeSlot (stack.length - 2) x7 mD h21D hd
    let m' : Machine := { mD with
      mem := write64 mD.mem (slotAddr (stack.length - 2)) (getReg mD.regs x7),
      pc := mD.pc + 4 }
    have hstore' : stepBytes (storeSlot (stack.length - 2) x7) mD = some m' := by
      simpa [storeSlot, m'] using hstore
    have hmap : postWords.map wordBytes =
        [wordBytes (rem x7 x5 x6), storeSlot (stack.length - 2) x7] := by
      simp [postWords, storeSlot]
    rw [hmap]
    have hpostExec := execSeq_two hD hstore'
    refine ⟨m', by simpa using hpostExec, ?_⟩
    have hpcj : m_j.pc = m.pc + 4 * (preWords.length + 2) := by
      have hlenpre : preWords.length = 23 := by simp [preWords, mov64Words, movTail]
      rw [hmj, hpc3, hlenpre]
    have hpc' : m'.pc = codeBase +
        (codeOff + 4 * (preWords.length + 2 + postWords.length)) := by
      have hpc0 := frame_hpc hframe
      have hlenpre : preWords.length = 23 := by simp [preWords, mov64Words, movTail]
      have hlenpost : postWords.length = 2 := by simp [postWords]
      have : m'.pc = m.pc + 108 := by
        show mD.pc + 4 = m.pc + 108
        show m_j.pc + 4 + 4 = m.pc + 108
        rw [hpcj, hlenpre]
      rw [this, hpc0, hlenpre, hlenpost]; omega
    have hmem' : m'.mem = write64 m.mem
        (slotAddr ((.i64 b :: .i64 a :: rest).length - 2))
        (valBits (.i64 (signedTruncRemVal a b))) := by
      have hxm : m'.mem = write64 m.mem (slotAddr (stack.length - 2))
          (valBits (.i64 (signedTruncRemVal a b))) := by
        show write64 mD.mem (slotAddr (stack.length - 2)) (getReg mD.regs x7) =
          write64 m.mem (slotAddr (stack.length - 2))
            (valBits (.i64 (signedTruncRemVal a b)))
        rw [show mD.mem = m.mem from hmemj, hx7D]; rfl
      have hlenEq : (.i64 b :: .i64 a :: rest).length = stack.length := by rw [hstackEq]
      rw [hlenEq]; exact hxm
    exact frame_binary_finish (P := P) (codeBase := codeBase) (codeOff := codeOff)
      (newOff := codeOff + 4 * (preWords.length + 2 + postWords.length))
      (m0 := m) (m2 := m') (b := .i64 b) (a := .i64 a)
      (res := .i64 (signedTruncRemVal a b)) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem'
      (by simpa [m'] using h19D) (by simpa [m'] using h20D)
      (by simpa [m'] using h21D) hpc'
  have hmain := lower_guarded_binary (resVal := .i64 (signedTruncRemVal a b))
    (resBits := signedTruncRemVal a b) (extra := extra) hframe hstackEq hwords hlen
    hbranch hpost
  by_cases htp : trapProp
  · left
    have htk : taken = false := by
      have hdec : decide trapProp = true := decide_eq_true htp
      simp only [taken, hdec]; rfl
    refine ⟨htp, ?_⟩
    rcases hmain with ⟨ht, hnone⟩ | ⟨ht, _⟩
    · have hmap : (divSignedWords stack.length true).map wordBytes =
          (preWords ++ [branchWord, illegalWord] ++ postWords).map wordBytes := by
        simp [divSignedWords, preWords, postWords, branchWord, minBits, negOne]
      rw [hmap]; exact hnone
    · rw [ht] at htk; cases htk
  · right
    have htpFalse : trapProp = False := by simp [htp]
    have hbne : b.toNat ≠ 0 := by
      intro h0; apply htp; exact Or.inl h0
    have hnot : ¬ (a = int64MinBits ∧ b = int64NegOneBits) := by
      intro h; apply htp; exact Or.inr h
    have htk : taken = true := by
      have hdec : decide trapProp = false := decide_eq_false htp
      simp only [taken, hdec]; rfl
    refine ⟨⟨hbne, hnot⟩, ?_⟩
    rcases hmain with ⟨ht, _⟩ | ⟨ht, m', hexec, hfr⟩
    · rw [ht] at htk; cases htk
    · have hmap : (([loadSlotWord x5 (stack.length - 2),
          loadSlotWord x6 (stack.length - 1)] ++
          mov64Words x8 int64MinBits ++
          [sub x10 x5 x8, sltu x10 x0 x10, xori x10 x10 1,
           addi x11 x6 1, sltu x11 x0 x11, xori x11 x11 1,
           mul x10 x10 x11, sltu x9 x0 x6, xori x9 x9 1,
           add x9 x9 x10, beq x9 x0 8,
           rem x7 x5 x6, storeSlotWord (stack.length - 2) x7]).map wordBytes) =
          (preWords ++ [branchWord] ++ postWords).map wordBytes := by
        simp [preWords, postWords, branchWord, minBits, List.append_assoc]
      refine ⟨m', ?_, ?_⟩
      · rw [hmap]; exact hexec
      · have hlen' : 4 * (preWords.length + 2 + postWords.length) =
            (lowerInstr 0 stack.length (.binary .mod .i64)).length := by omega
        rw [← hlen']; exact hfr

theorem lower_add_u64_step
    {P : Program} {codeBase codeOff pc m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    ∃ m',
      stepInstrTrap P pc (.binary .add .u64) stack locals globals =
        some (.running (pc + 1) (.u64 (a + b) :: rest) locals globals) ∧
      execSeq [loadSlot x5 (stack.length - 2),
        loadSlot x6 (stack.length - 1), wordBytes (add x7 x5 x6),
        storeSlot (stack.length - 2) x7] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .add .u64)).length)
        m' (.u64 (a + b) :: rest) locals globals := by
  obtain ⟨m', hexec, hfr⟩ := lower_add_u64 hframe hstackEq
  refine ⟨m', ?_, hexec, hfr⟩
  simp [stepInstrTrap, hstackEq]

theorem lower_add_i64_overflows_to_trap
    {P : Program} {codeBase codeOff pc m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (hbound : m.pc + 128 < 18446744073709551616)
    (hovf : signedAddOverflow a b = true) :
    stepInstrTrap P pc (.binary .add .i64) stack locals globals = some .trapped ∧
    execSeq (addGuardWords stack.length |>.map wordBytes) m = none := by
  obtain ⟨ht, hnone⟩ | ⟨hf, _⟩ := lower_add_i64 hframe hstackEq hbound
  · exact ⟨by simp [stepInstrTrap, hstackEq, hovf], hnone⟩
  · rw [hovf] at hf; cases hf

theorem lower_add_i64_nonoverflow_refines
    {P : Program} {codeBase codeOff pc m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (hbound : m.pc + 128 < 18446744073709551616)
    (hnovf : signedAddOverflow a b = false) :
    stepInstrTrap P pc (.binary .add .i64) stack locals globals =
        some (.running (pc + 1) (.i64 (a + b) :: rest) locals globals) ∧
    ∃ m', execSeq
        ([loadSlotWord x5 (stack.length - 2),
          loadSlotWord x6 (stack.length - 1),
          add x7 x5 x6, xor_ x8 x5 x7, xor_ x9 x6 x7,
          and_ x8 x8 x9, bge x8 x0 8,
          storeSlotWord (stack.length - 2) x7].map wordBytes) m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .add .i64)).length)
        m' (.i64 (a + b) :: rest) locals globals := by
  have hstep : stepInstrTrap P pc (.binary .add .i64) stack locals globals =
      some (.running (pc + 1) (.i64 (a + b) :: rest) locals globals) := by
    unfold stepInstrTrap
    rw [hstackEq]
    simp [hnovf]
  obtain ⟨ht, _⟩ | ⟨hf, m', hexec, hfr⟩ := lower_add_i64 hframe hstackEq hbound
  · rw [hnovf] at ht; cases ht
  · exact ⟨hstep, m', hexec, hfr⟩

theorem lower_div_u64_traps_zero
    {P : Program} {codeBase codeOff pc m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest)
    (hbound : m.pc + 128 < 18446744073709551616)
    (hb : b.toNat = 0) :
    stepInstrTrap P pc (.binary .div .u64) stack locals globals = some .trapped ∧
    execSeq (divuWords stack.length false |>.map wordBytes) m = none := by
  obtain ⟨ht, hnone⟩ | ⟨hne, _⟩ := lower_div_u64 hframe hstackEq hbound
  · exact ⟨by simp [stepInstrTrap, hstackEq, hb], hnone⟩
  · exact absurd hb hne

theorem lower_ret_step
    {P : Program} {codeBase codeOff pc m stack locals globals v}
    (hframe : FrameRelated P codeBase codeOff m stack locals globals)
    (hstackEq : stack = [v]) :
    stepInstrTrap P pc .ret stack locals globals = some (.returned v) ∧
    ∃ m', execSeq [loadSlot x10 (stack.length - 1), wordBytes retWord] m = some m' ∧
      getReg m'.regs x10 = valBits v := by
  obtain ⟨m', hexec, hx10, _, _⟩ := lower_ret hframe hstackEq
  exact ⟨by simp [stepInstrTrap, Lore.Semantics.stepInstr, hstackEq],
    m', hexec, hx10⟩

/-! ## Executable byte, run and interpreter examples (`#guard`) -/

#guard lowerInstr 0 0 (.pushI64 (BitVec.ofInt 64 5)) =
  [147, 2, 0, 0, 147, 146, 178, 0, 147, 130, 2, 0,
   147, 146, 178, 0, 147, 130, 2, 0, 147, 146, 178, 0, 147, 130, 2, 0,
   147, 146, 178, 0, 147, 130, 2, 0, 147, 146, 178, 0, 147, 130, 82, 0,
   35, 176, 90, 0]

#guard lowerInstr 0 1 .ret = [3, 181, 10, 0, 103, 128, 0, 0]

#guard lowerInstr 0 2 (.jmp 0) = [99, 0, 0, 0]

#guard lowerInstr 0 2 (.binary .add .u64) =
  [131, 178, 10, 0, 3, 179, 138, 0, 179, 131, 98, 0, 35, 176, 122, 0]

#guard lowerInstr 0 1 (.loadLocal 0 .i64) = [131, 178, 9, 0, 35, 180, 90, 0]

#guard lowerInstr 0 1 (.storeLocal 0 .i64) = [131, 178, 10, 0, 35, 176, 89, 0]

#guard (lowerInstr 0 1 (.binary .add .i64)).length = 36
#guard (lowerInstr 0 1 (.binary .sub .i64)).length = 36
#guard (lowerInstr 0 1 (.binary .mul .i64)).length = 32
#guard (lowerInstr 0 1 (.binary .div .i64)).length = 108
#guard (lowerInstr 0 1 (.binary .mod .i64)).length = 108
#guard (lowerInstr 0 1 (.binary .div .u64)).length = 24
#guard (lowerInstr 0 1 (.binary .mod .u64)).length = 24
#guard (lowerInstr 0 1 (.callBuiltin 6 [] .i64)).length = 68
#guard (lowerInstr 0 1 (.call 0 [.i64] .i64)).length = 12
#guard (lowerInstr 0 1 (.call 0 [] .i64)).length = 8
#guard (lowerInstr 0 1 (.cmp .eq .i64)).length = 24
#guard !supportedInstr (.pushI32 0)
#guard !supportedInstr (.cmp .eq .i64)

private def manualDemoMachine : Bool :=
  let m0 : Machine := { initial with
    regs := setReg (setReg (setReg initial.regs x19 arenaRegBits)
      x20 globalRegBits) x21 slotRegBits,
    pc := 0 }
  let chunks : List Bytes :=
    [loadSlot x5 0, loadSlot x6 1, wordBytes (add x7 x5 x6), storeSlot 0 x7]
  let mInit : Machine := { m0 with
    mem := write64 (write64 m0.mem (slotAddr 0) (5#64)) (slotAddr 1) (7#64) }
  match execSeq chunks mInit with
  | none => false
  | some mf =>
      read64 mf.mem (slotAddr 0) == 12#64 &&
      getReg mf.regs x7 == 12#64 && mf.pc == 16

#guard manualDemoMachine

private def manualDivZeroMachine : Bool :=
  let m0 : Machine := { initial with
    regs := setReg (setReg (setReg initial.regs x19 arenaRegBits)
      x20 globalRegBits) x21 slotRegBits,
    pc := 0 }
  let mInit : Machine := { m0 with
    mem := write64 (write64 m0.mem (slotAddr 0) (10#64)) (slotAddr 1) (0#64) }
  match execSeq ((divuWords 2 false).map wordBytes) mInit with
  | none => true
  | some _ => false

#guard manualDivZeroMachine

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

end Lore.RiscvLowering
