import Semantics
import X64Semantics
import Interp

/-!
# Bounded x86-64 instruction-selection and lowering refinement slice

This module connects the formal stack-machine IR (`Lore.Semantics`) to
actual x86-64 machine words emitted by the canonical encoders in
`X64Encode.lean` and interpreted by `X64Semantics.lean`.

The proved slice is deliberately bounded and fail-closed:

* machine words are little-endian `Bytes` produced by `X64Encode` encoders
  (register/immediate/load/store/multiply/divide/compare/setcc/branch/call/
  return/syscall encodings), decoded by `X64Decode` and executed by the
  small-step machine in `X64Semantics`;
* IR scalar types covered by the lowering are `i64`, `u64`, and `bool`
  (`i32`/`u32`, floats, strings, aggregates, pointers and casts are rejected);
* covered instructions are literals (`pushI64`, `pushU64`, `pushBool`),
  `loadLocal`/`storeLocal`/`loadGlobal`/`storeGlobal`, `dup`/`pop`,
  `nop`/`label`, `add`/`sub`/`mul`/`div`/`mod` on `i64`/`u64`,
  equality/inequality comparisons on `i64`/`u64`/`bool`, unsigned relational
  comparisons on `u64`, `jmp`/`jz`/`jnz`, `call` (with an explicit callee
  return contract), `callBuiltin` `print_nl` (id 6, argc 0), and `ret`;
* signed `add`/`sub`/`mul` overflow and divide-by-zero / `INT64_MIN / -1`
  reach explicit trap outcomes in the formal IR and in the machine model
  (`ud2` or a faulting `div`/`idiv`), while unsigned arithmetic wraps;
* interprocedural callee bodies, the runtime print formatter, the ELF writer,
  relocation application, the kernel syscall ABI, and production `ElfX64Core`
  emission remain outside this module's refinement claim.

All proofs are constructive and use only Lean's standard kernel axioms.
-/

namespace Lore.X64Lowering

open Lore.Semantics
open Lore.X64Encode
open Lore.X64Decode
open Lore.X64Semantics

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

/-- Bounded frame limits keep the locals/globals/slots regions disjoint and
    every displacement below `2^31`. -/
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

/-- Canonical 64-bit slot representation of an IR value.  Supported types are
    `bool` (0/1), `i64` and `u64`; unsupported constructors map to 0 but are
    excluded by the support gate and frame relation. -/
def valBits : Val → U64
  | .bool b => if b then 1#64 else 0#64
  | .i64 v => v
  | .u64 v => v
  | .i32 v => BitVec.zeroExtend 64 v
  | .u32 v => BitVec.zeroExtend 64 v

/-- Inverse decoding for the supported scalar types. -/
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

/-- Base of the scalar arena held in `rbx`. -/
def arenaBase : Nat := 0x100000
def globalRegion : Nat := 0x10000
def slotRegion : Nat := 0x20000

def localDisp (i : Nat) : Nat := 8 * i
def globalDisp (i : Nat) : Nat := globalRegion + 8 * i
def slotDisp (d : Nat) : Nat := slotRegion + 8 * d

def slotAddr (d : Nat) : Nat := arenaBase + slotDisp d
def localAddr (i : Nat) : Nat := arenaBase + localDisp i
def globalAddr (i : Nat) : Nat := arenaBase + globalDisp i

def arenaRegBits : U64 := BitVec.ofNat 64 arenaBase

/-- Values in locals slots. -/
def LocalsOn (mem : Nat → U8) (locals : List Val) : Prop :=
  ∀ i v, locals[i]? = some v → read64 mem (localAddr i) = valBits v

/-- Values in global slots. -/
def GlobalsOn (mem : Nat → U8) (globals : List Val) : Prop :=
  ∀ i v, globals[i]? = some v → read64 mem (globalAddr i) = valBits v

/-- IR operand stack slots: `stack` is top-first, and the value at index `i`
    lives at slot depth `stack.length - 1 - i`. -/
def StackOn (mem : Nat → U8) (stack : List Val) : Prop :=
  ∀ i v, stack[i]? = some v →
    read64 mem (slotAddr (stack.length - 1 - i)) = valBits v

/-- Machine/IR frame relation at an IR instruction boundary inside a lowered
    function: `rip` is `codeBase + codeOff`, `rbx` points at the arena, `rsp`
    is the hardware call stack pointer, and locals/globals/stack slots mirror
    the IR state. -/
def FrameRelated (P : Program) (codeBase codeOff sp : Nat)
    (m : Machine) (stack locals globals : List Val) : Prop :=
  getReg m.regs rbx = arenaRegBits ∧
  getReg m.regs rsp = BitVec.ofNat 64 sp ∧
  m.rip = codeBase + codeOff ∧
  LocalsOn m.mem locals ∧
  GlobalsOn m.mem globals ∧
  StackOn m.mem stack ∧
  locals.length ≤ 4096 ∧ globals.length ≤ 4096 ∧ stack.length ≤ 4096

/-- `read64` is unaffected by a disjoint 8-byte write. -/
theorem read64_write64_disjoint (mem : Nat → U8) (wa wa2 : Nat) (v : U64)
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

theorem read64_write64_same (mem : Nat → U8) (addr : Nat) (v : U64) :
    read64 (write64 mem addr v) addr = v :=
  read64_write64 mem addr v

/-- Generic non-overlap of the arena regions for bounded indices. -/
theorem local_slot_disjoint (i d : Nat) (hi : i < 4096) :
    localAddr i + 8 ≤ slotAddr d ∨ slotAddr d + 8 ≤ localAddr i := by
  unfold localAddr slotAddr localDisp slotDisp slotRegion arenaBase
  omega

theorem global_slot_disjoint {j d : Nat} (hj : j < 4096) (hd : d < 4096) :
    globalAddr j + 8 ≤ slotAddr d ∨ slotAddr d + 8 ≤ globalAddr j := by
  unfold globalAddr slotAddr globalDisp slotDisp globalRegion slotRegion arenaBase
  omega

theorem local_global_disjoint {i j : Nat} (hi : i < 4096) (hj : j < 4096) :
    localAddr i + 8 ≤ globalAddr j ∨ globalAddr j + 8 ≤ localAddr i := by
  unfold localAddr globalAddr localDisp globalDisp globalRegion arenaBase
  omega

theorem local_local_disjoint {i j : Nat} (hij : i ≠ j) :
    localAddr i + 8 ≤ localAddr j ∨ localAddr j + 8 ≤ localAddr i := by
  unfold localAddr localDisp arenaBase
  omega

theorem global_global_disjoint {i j : Nat} (hij : i ≠ j) :
    globalAddr i + 8 ≤ globalAddr j ∨ globalAddr j + 8 ≤ globalAddr i := by
  unfold globalAddr globalDisp globalRegion arenaBase
  omega

theorem slot_slot_disjoint {d1 d2 : Nat} (hne : d1 ≠ d2) :
    slotAddr d1 + 8 ≤ slotAddr d2 ∨ slotAddr d2 + 8 ≤ slotAddr d1 := by
  unfold slotAddr slotDisp slotRegion arenaBase
  omega

/-! ## Trap-aware formal IR step for the supported scalar subset -/

/-- Signed overflow predicates matching x86 `OF` for add/sub (and the
    mathematical signed-overflow predicate for multiply). -/
def signedAddOverflow (a b : U64) : Bool :=
  (addFlags a b (a + b)).of

def signedSubOverflow (a b : U64) : Bool :=
  (subFlags a b (a - b)).of

def signedMulOverflow (a b : U64) : Bool := mulOverflow a b

/-- Integer trap semantics for the supported scalar arithmetic subset.
    Traps are represented by the existing `State.trapped` constructor. -/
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
                let q := intTruncDiv a.toInt b.toInt
                if fitsSigned64 q then
                  some (.running (pc + 1)
                    (.i64 (BitVec.ofInt 64 q) :: rest) locals globals)
                else some .trapped
          | .mod =>
              if b.toNat = 0 then some .trapped
              else if a = BitVec.ofNat 64 9223372036854775808 ∧
                  b = BitVec.ofNat 64 18446744073709551615 then some .trapped
              else
                let q := intTruncDiv a.toInt b.toInt
                if fitsSigned64 q then
                  let r := intTruncRem a.toInt b.toInt
                  some (.running (pc + 1)
                    (.i64 (BitVec.ofInt 64 r) :: rest) locals globals)
                else some .trapped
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

end Lore.X64Lowering

namespace Lore.X64Lowering

open Lore.Semantics
open Lore.X64Encode
open Lore.X64Decode
open Lore.X64Semantics

/-! ## Instruction selection / machine-word emission -/

/-- Base register holding the scalar arena pointer. -/
def arenaReg : Reg := rbx

theorem arenaReg_not_sib : arenaReg.num % 8 ≠ 4 := by decide

/-- Base address used as the `rsi` operand of the directly lowered
    `print_nl` write syscall (content is data-segment TCB, not modelled). -/
def newlineAddress : Nat := 0x900000

def loadSlot (dst : Reg) (slot : Nat) : Bytes :=
  movLoadMem dst arenaReg (slotDisp slot)

def storeSlot (slot : Nat) (src : Reg) : Bytes :=
  movStoreMem arenaReg src (slotDisp slot)

def loadLocal (dst : Reg) (idx : Nat) : Bytes :=
  movLoadMem dst arenaReg (localDisp idx)

def storeLocal (idx : Nat) (src : Reg) : Bytes :=
  movStoreMem arenaReg src (localDisp idx)

def loadGlobal (dst : Reg) (idx : Nat) : Bytes :=
  movLoadMem dst arenaReg (globalDisp idx)

def storeGlobal (idx : Nat) (src : Reg) : Bytes :=
  movStoreMem arenaReg src (globalDisp idx)

def addArgRegs : List Reg := [rdi, rsi, rdx, rcx, r8, r9]

def argRegAt (k : Nat) : Reg := addArgRegs.getD k rdi

def condForCmp (op : CmpOp) (signed : Bool) : Cond :=
  match op with
  | .eq => .je
  | .ne => .jne
  | .lt => if signed then .jl else .jb
  | .le => if signed then .jle else .jbe
  | .gt => if signed then .jg else .ja
  | .ge => if signed then .jge else .jae

def arithOpBytes (op : BinOp) : Bytes :=
  match op with
  | .add => aluRR .add rax rcx
  | .sub => aluRR .sub rax rcx
  | .mul => imulRR rax rcx
  | _ => []

/-- `jcc .jno +2; ud2` inserted after a signed arithmetic op: no-overflow
    skips the explicit `ud2` trap instruction, overflow falls into it. -/
def signedTrapGuard : Bytes :=
  jccRel32 .jno 2 ++ ud2

/-- Load arguments from the IR operand stack (top-first) into SysV argument
    registers.  This bounded slice proves 0- and 1-argument calls; larger
    signatures fail closed in the support gate. -/
def loadCallArgs (h n : Nat) : Bytes :=
  match n with
  | 0 => []
  | 1 => loadSlot rdi (h - 1)
  | _ => []

/-- Emit the bytes for one IR instruction at stack height `h`.  `disp` is the
    relative displacement used by `jmp`/`jz`/`jnz`/`call`; other instructions
    ignore it.  Unsupported shapes fail closed by returning `[]` (the support
    gate rejects them before emission). -/
def lowerInstr (disp : Nat) (h : Nat) (ins : Lore.Semantics.Instr) : Bytes :=
  match ins with
  | .nop | .label _ => movRR rax rax
  | .pushBool b =>
      movImm64 rax ((if b then 1#64 else 0#64).toNat) ++ storeSlot h rax
  | .pushI64 v =>
      movImm64 rax v.toNat ++ storeSlot h rax
  | .pushU64 v =>
      movImm64 rax v.toNat ++ storeSlot h rax
  | .loadLocal idx _ =>
      loadLocal rax idx ++ storeSlot h rax
  | .storeLocal idx _ =>
      loadSlot rax (h - 1) ++ storeLocal idx rax
  | .loadGlobal idx _ =>
      loadGlobal rax idx ++ storeSlot h rax
  | .storeGlobal idx _ =>
      loadSlot rax (h - 1) ++ storeGlobal idx rax
  | .binary op ty =>
      if ty == .i64 || ty == .u64 then
        match op with
        | .add | .sub | .mul =>
            loadSlot rax (h - 2) ++ loadSlot rcx (h - 1) ++
              arithOpBytes op ++
              (if ty == .i64 then signedTrapGuard else []) ++
              storeSlot (h - 2) rax
        | .div | .mod =>
            loadSlot rax (h - 2) ++ loadSlot rcx (h - 1) ++
              (if ty == .i64 then cqo ++ idivR rcx
               else movImm64 rdx 0 ++ divR rcx) ++
              (if op == .mod then movRR rax rdx else []) ++
              storeSlot (h - 2) rax
        | _ => []
      else []
  | .cmp op ty =>
      match ty with
      | .bool =>
          loadSlot rax (h - 2) ++ loadSlot rcx (h - 1) ++
            aluRR .cmp rax rcx ++ setccAL (condForCmp op false) ++
            movzxRaxAl ++ storeSlot (h - 2) rax
      | .i64 =>
          loadSlot rax (h - 2) ++ loadSlot rcx (h - 1) ++
            aluRR .cmp rax rcx ++ setccAL (condForCmp op true) ++
            movzxRaxAl ++ storeSlot (h - 2) rax
      | .u64 =>
          loadSlot rax (h - 2) ++ loadSlot rcx (h - 1) ++
            aluRR .cmp rax rcx ++ setccAL (condForCmp op false) ++
            movzxRaxAl ++ storeSlot (h - 2) rax
      | _ => []
  | .dup =>
      loadSlot rax (h - 1) ++ storeSlot h rax
  | .pop => movRR rax rax
  | .jmp _ => jmpRel32 disp
  | .jz _ =>
      loadSlot rax (h - 1) ++ movImm64 rcx 0 ++ aluRR .cmp rax rcx ++
        jccRel32 .je disp
  | .jnz _ =>
      loadSlot rax (h - 1) ++ movImm64 rcx 0 ++ aluRR .cmp rax rcx ++
        jccRel32 .jne disp
  | .call _ argTys _ =>
      loadCallArgs h argTys.length ++ callRel32 disp ++
        storeSlot (h - argTys.length) rax
  | .callBuiltin id argTys _ =>
      if id == 6 && argTys.isEmpty then
        movImm64 rdi 1 ++ movImm64 rsi newlineAddress ++
          movImm64 rdx 1 ++ movImm64 rax 1 ++ syscall ++
          movImm64 rax 0 ++ storeSlot h rax
      else []
  | .ret =>
      loadSlot rax (h - 1) ++ retq
  | _ => []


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
    exact read64_write64_same mem (localAddr j) (valBits x)
  · have hgold : locals[j]? = some x := by
      rw [← setAt_get?_ne locals idx j v locals' hset hji]
      exact hj
    have hold := h j x hgold
    rw [read64_write64_disjoint _ _ _ _ (local_local_disjoint hji)]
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
    exact read64_write64_same mem (globalAddr j) (valBits x)
  · have hgold : globals[j]? = some x := by
      rw [← setAt_get?_ne globals idx j v globals' hset hji]
      exact hj
    have hold := h j x hgold
    rw [read64_write64_disjoint _ _ _ _ (global_global_disjoint hji)]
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
      exact read64_write64_same mem (slotAddr stack.length) (valBits v)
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
      rw [read64_write64_disjoint _ _ _ _ hdis]
      exact hold

/-- Replace the top two values of a stack with one result written at slot
    `oldLength - 2`. -/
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
      exact read64_write64_same mem (slotAddr rest.length) (valBits res)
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
      rw [read64_write64_disjoint _ _ _ _ hdis]
      rw [← holdidx]
      exact hold

/-- Duplicate the top of a stack by writing it at the new top slot. -/
theorem StackOn.dup {mem : Nat → U8} {v : Val} {rest : List Val}
    (h : StackOn mem (v :: rest)) :
    StackOn (write64 mem (slotAddr (v :: rest).length) (valBits v))
      (v :: v :: rest) := by
  have hpush := StackOn.push (mem := mem) (stack := v :: rest) (v := v) h
  exact hpush


/-! ## Executing emitted instruction chunks -/

/-- Execute a sequence of emitted single-instruction byte chunks.  Each chunk
    is decoded/stepped by `stepBytes`; for straight-line chunks this is the
    machine's actual RIP-sequential execution of the concatenated bytes. -/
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

theorem execSeq_cons_none {bs : Bytes} {rest : List Bytes} {m : Machine}
    (h : stepBytes bs m = none) :
    execSeq (bs :: rest) m = none := by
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

theorem memAddr_eq_of_lt {m : Machine} {base : Reg} {b disp : Nat}
    (hb : getReg m.regs base = BitVec.ofNat 64 b)
    (hno : b + disp < 18446744073709551616) :
    memAddr m base disp = b + disp := by
  unfold memAddr
  rw [hb]
  rw [BitVec.toNat_add]
  have h1 : b < 18446744073709551616 := by omega
  have h2 : disp < 18446744073709551616 := by omega
  rw [BitVec.toNat_ofNat, BitVec.toNat_ofNat]
  have hbmod : b % 2 ^ 64 = b := by
    have : 2 ^ 64 = 18446744073709551616 := by decide
    rw [this]; exact Nat.mod_eq_of_lt h1
  have hdmod : disp % 2 ^ 64 = disp := by
    have : 2 ^ 64 = 18446744073709551616 := by decide
    rw [this]; exact Nat.mod_eq_of_lt h2
  rw [hbmod, hdmod]
  have : 2 ^ 64 = 18446744073709551616 := by decide
  rw [this]
  exact Nat.mod_eq_of_lt hno

theorem arenaReg_eq_of_frame {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    getReg m.regs arenaReg = BitVec.ofNat 64 arenaBase := by
  have := h.1
  simpa [arenaReg, arenaRegBits] using this

theorem memAddr_local {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hidx : idx ≤ 4096) :
    memAddr m arenaReg (localDisp idx) = localAddr idx := by
  have hb := arenaReg_eq_of_frame h
  have hno : arenaBase + localDisp idx < 18446744073709551616 := by
    unfold arenaBase localDisp; omega
  rw [memAddr_eq_of_lt hb hno]
  unfold localAddr localDisp; omega

theorem memAddr_global {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hidx : idx ≤ 4096) :
    memAddr m arenaReg (globalDisp idx) = globalAddr idx := by
  have hb := arenaReg_eq_of_frame h
  have hno : arenaBase + globalDisp idx < 18446744073709551616 := by
    unfold arenaBase globalDisp globalRegion; omega
  rw [memAddr_eq_of_lt hb hno]
  unfold globalAddr globalDisp globalRegion; omega

theorem memAddr_slot {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hd : d ≤ 4096) :
    memAddr m arenaReg (slotDisp d) = slotAddr d := by
  have hb := arenaReg_eq_of_frame h
  have hno : arenaBase + slotDisp d < 18446744073709551616 := by
    unfold arenaBase slotDisp slotRegion; omega
  rw [memAddr_eq_of_lt hb hno]
  unfold slotAddr slotDisp slotRegion; omega


/-! ## Signed division and relation preservation helpers -/

theorem toInt_eq_low (a : U64) (h : a.toNat < 9223372036854775808) :
    a.toInt = Int.ofNat a.toNat := by
  rw [BitVec.toInt_eq_toNat_bmod]
  rw [Int.bmod_def]
  have hc : ((2 ^ 64 : Nat) : Int) = 18446744073709551616 := by decide
  have hh : ((18446744073709551616 : Int) + 1) / 2 = 9223372036854775808 := by decide
  rw [hc, hh]
  have hm : ((a.toNat : Int) % 18446744073709551616) = (a.toNat : Int) := by
    apply Int.emod_eq_of_lt
    · exact Int.ofNat_nonneg _
    · have ha := a.isLt
      exact_mod_cast ha
  rw [hm]
  have hlt' : (a.toNat : Int) < 9223372036854775808 := by exact_mod_cast h
  simp [hlt']

theorem toInt_eq_high (a : U64) (h : 9223372036854775808 ≤ a.toNat) :
    a.toInt = Int.ofNat a.toNat - 18446744073709551616 := by
  rw [BitVec.toInt_eq_toNat_bmod]
  rw [Int.bmod_def]
  have ha := a.isLt
  have hc : ((2 ^ 64 : Nat) : Int) = 18446744073709551616 := by decide
  have hh : ((18446744073709551616 : Int) + 1) / 2 = 9223372036854775808 := by decide
  rw [hc, hh]
  have hm : ((a.toNat : Int) % 18446744073709551616) = (a.toNat : Int) := by
    apply Int.emod_eq_of_lt
    · exact Int.ofNat_nonneg _
    · exact_mod_cast ha
  rw [hm]
  have hge' : ¬ (a.toNat : Int) < 9223372036854775808 := by
    have : (9223372036854775808 : Int) ≤ (a.toNat : Int) := by exact_mod_cast h
    omega
  simp [hge']

theorem signBit_false_lt (a : U64) (h : signBit a = false) :
    a.toNat < 9223372036854775808 := by
  unfold signBit at h
  have ha := a.isLt
  have hne : (a.toNat / 9223372036854775808 == 1) = false := h
  by_cases hlt : a.toNat < 9223372036854775808
  · exact hlt
  · exfalso
    have hge : 9223372036854775808 ≤ a.toNat := by omega
    have hq : a.toNat / 9223372036854775808 = 1 := by
      have hlt2 : a.toNat < 2 * 9223372036854775808 := by omega
      omega
    simp [hq] at hne

theorem signBit_true_ge (a : U64) (h : signBit a = true) :
    9223372036854775808 ≤ a.toNat := by
  unfold signBit at h
  have ha := a.isLt
  have heq : (a.toNat / 9223372036854775808 == 1) = true := h
  have hq : a.toNat / 9223372036854775808 = 1 := by
    exact of_decide_eq_true (by simpa [beq_iff_eq] using heq)
  have hlt : a.toNat < 2 * 9223372036854775808 := by omega
  omega

theorem signed128_cqo (a : U64) :
    signed128 (if signBit a then BitVec.ofNat 64 18446744073709551615 else 0#64) a =
      a.toInt := by
  cases hsig : signBit a with
  | true =>
      simp [hsig]
      have hge := signBit_true_ge a hsig
      rw [toInt_eq_high a hge]
      unfold signed128
      have htoNat : (BitVec.ofNat 64 18446744073709551615 : U64).toNat = 18446744073709551615 := by decide
      rw [htoNat]
      have ha := a.isLt
      have hhalf : 170141183460469231731687303715884105728 ≤
          18446744073709551615 * 18446744073709551616 + a.toNat := by omega
      simp [hhalf]
      omega
  | false =>
      simp [hsig]
      have hlt := signBit_false_lt a hsig
      rw [toInt_eq_low a hlt]
      unfold signed128
      have htoNat : (0#64 : U64).toNat = 0 := by decide
      rw [htoNat]
      have hlow : a.toNat < 170141183460469231731687303715884105728 := by omega
      simp [hlow]

theorem toInt_eq_zero_iff (a : U64) :
    a.toInt = 0 ↔ a.toNat = 0 := by
  by_cases h : a.toNat < 9223372036854775808
  · rw [toInt_eq_low a h]
    constructor
    · intro hz
      have : (a.toNat : Int) = 0 := by simpa using hz
      omega
    · intro hz
      simp [hz]
  · have hge : 9223372036854775808 ≤ a.toNat := by omega
    rw [toInt_eq_high a hge]
    have ha := a.isLt
    have ha' : (a.toNat : Int) < 18446744073709551616 := by exact_mod_cast ha
    constructor
    · intro hz
      have hz' : (a.toNat : Int) = 18446744073709551616 := by
        have h := congrArg (fun z : Int => z + 18446744073709551616) hz
        simpa using h
      have hnat : a.toNat = 18446744073709551616 := by exact_mod_cast hz'
      omega
    · intro hz; omega

theorem LocalsOn.write_slot {mem : Nat → U8} {locals : List Val}
    {d : Nat} {v : U64} (h : LocalsOn mem locals)
    (hlen : locals.length ≤ 4096) :
    LocalsOn (write64 mem (slotAddr d) v) locals := by
  intro i x hi
  rcases (List.getElem?_eq_some (a := x) (l := locals) (n := i)).mp hi with ⟨hilt, _⟩
  have hi4096 : i < 4096 := by omega
  rw [read64_write64_disjoint (mem := mem) (wa := slotAddr d)
    (wa2 := localAddr i) (v := v) (h := local_slot_disjoint i d hi4096)]
  exact h i x hi

theorem GlobalsOn.write_slot {mem : Nat → U8} {globals : List Val}
    {d : Nat} {v : U64} (h : GlobalsOn mem globals)
    (hlen : globals.length ≤ 4096) (hd : d < 4096) :
    GlobalsOn (write64 mem (slotAddr d) v) globals := by
  intro i x hi
  rcases (List.getElem?_eq_some (a := x) (l := globals) (n := i)).mp hi with ⟨hilt, _⟩
  have hi4096 : i < 4096 := by omega
  rw [read64_write64_disjoint (mem := mem) (wa := slotAddr d)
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
  rw [read64_write64_disjoint (mem := mem) (wa := globalAddr idx)
    (wa2 := localAddr i) (v := v) (h := local_global_disjoint hi4096 hidx)]
  exact h i x hi

theorem GlobalsOn.write_local {mem : Nat → U8} {globals : List Val}
    {idx : Nat} {v : U64} (h : GlobalsOn mem globals)
    (hlen : globals.length ≤ 4096) (hidx : idx < 4096) :
    GlobalsOn (write64 mem (localAddr idx) v) globals := by
  intro i x hi
  rcases (List.getElem?_eq_some (a := x) (l := globals) (n := i)).mp hi with ⟨hilt, _⟩
  have hi4096 : i < 4096 := by omega
  rw [read64_write64_disjoint (mem := mem) (wa := localAddr idx)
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
  rw [read64_write64_disjoint (mem := mem) (wa := localAddr idx)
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
  rw [read64_write64_disjoint (mem := mem) (wa := globalAddr idx)
    (wa2 := slotAddr (stack.length - 1 - i)) (v := v)
    (h := Or.symm (global_slot_disjoint (j := idx)
      (d := stack.length - 1 - i) hidx dlt))]
  exact h i x hi



/-! ## Address and step lemmas for emitted chunks -/

theorem memAddr_local_of {m : Machine}
    (hrbx : getReg m.regs arenaReg = BitVec.ofNat 64 arenaBase)
    (hidx : idx ≤ 4096) :
    memAddr m arenaReg (localDisp idx) = localAddr idx := by
  have hno : arenaBase + localDisp idx < 18446744073709551616 := by
    unfold arenaBase localDisp; omega
  rw [memAddr_eq_of_lt hrbx hno]
  unfold localAddr localDisp; omega

theorem memAddr_global_of {m : Machine}
    (hrbx : getReg m.regs arenaReg = BitVec.ofNat 64 arenaBase)
    (hidx : idx ≤ 4096) :
    memAddr m arenaReg (globalDisp idx) = globalAddr idx := by
  have hno : arenaBase + globalDisp idx < 18446744073709551616 := by
    unfold arenaBase globalDisp globalRegion; omega
  rw [memAddr_eq_of_lt hrbx hno]
  unfold globalAddr globalDisp globalRegion; omega

theorem memAddr_slot_of {m : Machine}
    (hrbx : getReg m.regs arenaReg = BitVec.ofNat 64 arenaBase)
    (hd : d ≤ 4096) :
    memAddr m arenaReg (slotDisp d) = slotAddr d := by
  have hno : arenaBase + slotDisp d < 18446744073709551616 := by
    unfold arenaBase slotDisp slotRegion; omega
  rw [memAddr_eq_of_lt hrbx hno]
  unfold slotAddr slotDisp slotRegion; omega

theorem step_loadSlot (dst : Reg) (slot : Nat) (m : Machine)
    (hrbx : getReg m.regs arenaReg = BitVec.ofNat 64 arenaBase)
    (hd : slot ≤ 4096) :
    stepBytes (loadSlot dst slot) m =
      some { m with
        regs := setReg m.regs dst (read64 m.mem (slotAddr slot))
        rip := m.rip + 7 } := by
  have hm := memAddr_slot_of (m := m) hrbx hd
  have hmod : slotDisp slot % 4294967296 = slotDisp slot := by
    unfold slotDisp slotRegion; omega
  have h := stepBytes_movLoadMem dst arenaReg (slotDisp slot) m arenaReg_not_sib
  simpa [loadSlot, hmod, hm] using h

theorem step_storeSlot (slot : Nat) (src : Reg) (m : Machine)
    (hrbx : getReg m.regs arenaReg = BitVec.ofNat 64 arenaBase)
    (hd : slot ≤ 4096) :
    stepBytes (storeSlot slot src) m =
      some { m with
        mem := write64 m.mem (slotAddr slot) (getReg m.regs src)
        rip := m.rip + 7 } := by
  have hm := memAddr_slot_of (m := m) hrbx hd
  have hmod : slotDisp slot % 4294967296 = slotDisp slot := by
    unfold slotDisp slotRegion; omega
  have h := stepBytes_movStoreMem arenaReg src (slotDisp slot) m arenaReg_not_sib
  simpa [storeSlot, hmod, hm] using h

theorem step_loadLocal (dst : Reg) (idx : Nat) (m : Machine)
    (hrbx : getReg m.regs arenaReg = BitVec.ofNat 64 arenaBase)
    (hidx : idx ≤ 4096) :
    stepBytes (loadLocal dst idx) m =
      some { m with
        regs := setReg m.regs dst (read64 m.mem (localAddr idx))
        rip := m.rip + 7 } := by
  have hm := memAddr_local_of (m := m) hrbx hidx
  have hmod : localDisp idx % 4294967296 = localDisp idx := by
    unfold localDisp; omega
  have h := stepBytes_movLoadMem dst arenaReg (localDisp idx) m arenaReg_not_sib
  simpa [loadLocal, hmod, hm] using h

theorem step_storeLocal (idx : Nat) (src : Reg) (m : Machine)
    (hrbx : getReg m.regs arenaReg = BitVec.ofNat 64 arenaBase)
    (hidx : idx ≤ 4096) :
    stepBytes (storeLocal idx src) m =
      some { m with
        mem := write64 m.mem (localAddr idx) (getReg m.regs src)
        rip := m.rip + 7 } := by
  have hm := memAddr_local_of (m := m) hrbx hidx
  have hmod : localDisp idx % 4294967296 = localDisp idx := by
    unfold localDisp; omega
  have h := stepBytes_movStoreMem arenaReg src (localDisp idx) m arenaReg_not_sib
  simpa [storeLocal, hmod, hm] using h

theorem step_loadGlobal (dst : Reg) (idx : Nat) (m : Machine)
    (hrbx : getReg m.regs arenaReg = BitVec.ofNat 64 arenaBase)
    (hidx : idx ≤ 4096) :
    stepBytes (loadGlobal dst idx) m =
      some { m with
        regs := setReg m.regs dst (read64 m.mem (globalAddr idx))
        rip := m.rip + 7 } := by
  have hm := memAddr_global_of (m := m) hrbx hidx
  have hmod : globalDisp idx % 4294967296 = globalDisp idx := by
    unfold globalDisp globalRegion; omega
  have h := stepBytes_movLoadMem dst arenaReg (globalDisp idx) m arenaReg_not_sib
  simpa [loadGlobal, hmod, hm] using h

theorem step_storeGlobal (idx : Nat) (src : Reg) (m : Machine)
    (hrbx : getReg m.regs arenaReg = BitVec.ofNat 64 arenaBase)
    (hidx : idx ≤ 4096) :
    stepBytes (storeGlobal idx src) m =
      some { m with
        mem := write64 m.mem (globalAddr idx) (getReg m.regs src)
        rip := m.rip + 7 } := by
  have hm := memAddr_global_of (m := m) hrbx hidx
  have hmod : globalDisp idx % 4294967296 = globalDisp idx := by
    unfold globalDisp globalRegion; omega
  have h := stepBytes_movStoreMem arenaReg src (globalDisp idx) m arenaReg_not_sib
  simpa [storeGlobal, hmod, hm] using h

theorem aluRR_length (op : AluOp) (dst src : Reg) :
    (aluRR op dst src).length = 3 := aluRR_size op dst src

theorem imulRR_length (dst src : Reg) : (imulRR dst src).length = 4 :=
  imulRR_size dst src

theorem jccRel32_length (c : Cond) (disp : Nat) :
    (jccRel32 c disp).length = 6 := jccRel32_size c disp

theorem ud2_length : ud2.length = 2 := ud2_size

theorem movImm64_length (dst : Reg) (v : Nat) : (movImm64 dst v).length = 10 :=
  movImm64_size dst v

theorem movRR_length (dst src : Reg) : (movRR dst src).length = 3 :=
  movRR_size dst src

theorem divR_length (r : Reg) : (divR r).length = 3 := divR_size r

theorem idivR_length (r : Reg) : (idivR r).length = 3 := idivR_size r

theorem cqo_length : cqo.length = 2 := cqo_size

theorem syscall_length : syscall.length = 2 := syscall_size

theorem setccAL_length (c : Cond) : (setccAL c).length = 3 := setccAL_size c

theorem movzxRaxAl_length : movzxRaxAl.length = 4 := movzxRaxAl_size

theorem movLoadMem_length (dst base : Reg) (disp : Nat) :
    (movLoadMem dst base disp).length = 7 := movLoadMem_size dst base disp

theorem movStoreMem_length (base src : Reg) (disp : Nat) :
    (movStoreMem base src disp).length = 7 := movStoreMem_size base src disp

theorem frame_hrbx {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    getReg m.regs arenaReg = BitVec.ofNat 64 arenaBase := by
  have := h.1
  simpa [arenaReg, arenaRegBits] using this

theorem frame_hrbx_bits {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    getReg m.regs rbx = BitVec.ofNat 64 arenaBase := by
  have := h.1
  simpa [arenaRegBits] using this

theorem frame_hrsp {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    getReg m.regs rsp = BitVec.ofNat 64 sp := h.2.1

theorem frame_hrip {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    m.rip = codeBase + codeOff := h.2.2.1

theorem frame_hlocals {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    LocalsOn m.mem locals := h.2.2.2.1

theorem frame_hglobals {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    GlobalsOn m.mem globals := h.2.2.2.2.1

theorem frame_hstack {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    StackOn m.mem stack := h.2.2.2.2.2.1

theorem frame_hlocalLen {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    locals.length ≤ 4096 := h.2.2.2.2.2.2.1

theorem frame_hglobalLen {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    globals.length ≤ 4096 := h.2.2.2.2.2.2.2.1

theorem frame_hstackLen {P codeBase codeOff sp m stack locals globals}
    (h : FrameRelated P codeBase codeOff sp m stack locals globals) :
    stack.length ≤ 4096 := h.2.2.2.2.2.2.2.2

/-- Generic literal push: write the canonical bits of a supported value to the
    new top slot. -/
theorem lower_push_bits
    {P codeBase codeOff sp m stack locals globals val bits}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096)
    (hbits : valBits val = bits) :
    ∃ m', execSeq [movImm64 rax bits.toNat, storeSlot stack.length rax] m = some m' ∧
      FrameRelated P codeBase (codeOff + 17) sp m' (val :: stack) locals globals := by
  let m1 : Machine := { m with
    regs := setReg m.regs rax (BitVec.ofNat 64 (bits.toNat % 18446744073709551616))
    rip := m.rip + 10 }
  have hrbx := frame_hrbx hframe
  have hstep1 : stepBytes (movImm64 rax bits.toNat) m = some m1 := by
    have h := stepBytes_movImm64 rax bits.toNat m
    simpa [m1] using h
  have h1 : execSeq [movImm64 rax bits.toNat, storeSlot stack.length rax] m =
      execSeq [storeSlot stack.length rax] m1 := by
    simp [execSeq, hstep1]
  have hrbx1 : getReg m1.regs arenaReg = BitVec.ofNat 64 arenaBase := by
    have hne : arenaReg ≠ rax := by decide
    have hg := getReg_setReg_ne m.regs rax arenaReg
      (BitVec.ofNat 64 (bits.toNat % 18446744073709551616)) hne
    simpa [m1, hg] using hrbx
  have hm1_slot := step_storeSlot stack.length rax m1 hrbx1 (by omega)
  have hbit : BitVec.ofNat 64 (bits.toNat % 18446744073709551616) = bits := by
    apply BitVec.eq_of_toNat_eq
    rw [BitVec.toNat_ofNat, Nat.mod_mod]
    exact Nat.mod_eq_of_lt bits.isLt
  have hvreg : getReg m1.regs rax = bits := by
    simp [m1, getReg_setReg_same, hbit]
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (slotAddr stack.length) (getReg m1.regs rax)
    rip := m1.rip + 7 }
  have hstep2 : stepBytes (storeSlot stack.length rax) m1 = some m2 := by
    simpa [m2] using hm1_slot
  have h2 : execSeq [storeSlot stack.length rax] m1 = some m2 := by
    simp [execSeq, hstep2]
  refine ⟨m2, ?_, ?_⟩
  · rw [h1]; exact h2
  · rcases hframe with ⟨hrbx0, hrsp, hrip, hlocals, hglobals, hstack, hllen, hgllen, hslen⟩
    have hrbx2 : getReg m2.regs arenaReg = arenaRegBits := by
      have hne : arenaReg ≠ rax := by decide
      have hg := getReg_setReg_ne m.regs rax arenaReg
        (BitVec.ofNat 64 (bits.toNat % 18446744073709551616)) hne
      simpa [m2, m1, arenaReg, hg] using hrbx0
    have hrsp2 : getReg m2.regs rsp = BitVec.ofNat 64 sp := by
      have hne : rsp ≠ rax := by decide
      have hg := getReg_setReg_ne m.regs rax rsp
        (BitVec.ofNat 64 (bits.toNat % 18446744073709551616)) hne
      simpa [m2, m1, hg] using hrsp
    have hrip2 : m2.rip = codeBase + (codeOff + 17) := by
      simp [m2, m1, hrip]; omega
    have hlocals2 : LocalsOn m2.mem locals := by
      apply LocalsOn.write_slot (d := stack.length) (v := getReg m1.regs rax)
      · exact hlocals
      · exact hllen
    have hglobals2 : GlobalsOn m2.mem globals := by
      apply GlobalsOn.write_slot (d := stack.length) (v := getReg m1.regs rax)
      · exact hglobals
      · exact hgllen
      · omega
    have hstack2 : StackOn m2.mem (val :: stack) := by
      have hv : getReg m1.regs rax = valBits val := by
        rw [hvreg, hbits]
      have hp := StackOn.push (mem := m1.mem) (stack := stack)
        (v := val) (by simpa [m2, m1] using hstack)
      rw [show m2.mem = write64 m1.mem (slotAddr stack.length) (getReg m1.regs rax) from rfl]
      rw [hv]
      exact hp
    exact ⟨hrbx2, hrsp2, hrip2, hlocals2, hglobals2, hstack2,
      hllen, hgllen, by simp only [List.length_cons]; omega⟩

theorem lower_pushI64
    {P codeBase codeOff sp m stack locals globals v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096) :
    ∃ m', execSeq [movImm64 rax v.toNat, storeSlot stack.length rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.pushI64 v)).length)
        sp m' (.i64 v :: stack) locals globals := by
  have hbytes : lowerInstr 0 stack.length (.pushI64 v) =
      movImm64 rax v.toNat ++ storeSlot stack.length rax := rfl
  have hlen : (lowerInstr 0 stack.length (.pushI64 v)).length = 17 := by
    rw [hbytes]
    rw [List.length_append]
    change size (movImm64 rax v.toNat) + size (storeSlot stack.length rax) = 17
    rw [movImm64_size]
    change 10 + size (movStoreMem arenaReg rax (slotDisp stack.length)) = 17
    rw [movStoreMem_size]
  obtain ⟨m', hm', hfr⟩ := lower_push_bits (P := P) (val := .i64 v)
    (bits := v) hframe hbound (by rfl)
  refine ⟨m', by simpa [hbytes] using hm', ?_⟩
  simpa [hlen] using hfr

theorem lower_pushU64
    {P codeBase codeOff sp m stack locals globals v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096) :
    ∃ m', execSeq [movImm64 rax v.toNat, storeSlot stack.length rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.pushU64 v)).length)
        sp m' (.u64 v :: stack) locals globals := by
  have hbytes : lowerInstr 0 stack.length (.pushU64 v) =
      movImm64 rax v.toNat ++ storeSlot stack.length rax := rfl
  have hlen : (lowerInstr 0 stack.length (.pushU64 v)).length = 17 := by
    rw [hbytes, List.length_append]
    change size (movImm64 rax v.toNat) + size (storeSlot stack.length rax) = 17
    rw [movImm64_size]
    change 10 + size (movStoreMem arenaReg rax (slotDisp stack.length)) = 17
    rw [movStoreMem_size]
  obtain ⟨m', hm', hfr⟩ := lower_push_bits (P := P) (val := .u64 v)
    (bits := v) hframe hbound (by rfl)
  refine ⟨m', by simpa [hbytes] using hm', ?_⟩
  simpa [hlen] using hfr

theorem lower_pushBool
    {P codeBase codeOff sp m stack locals globals b}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096) :
    ∃ m', execSeq [movImm64 rax ((if b then 1#64 else 0#64).toNat),
        storeSlot stack.length rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.pushBool b)).length)
        sp m' (.bool b :: stack) locals globals := by
  have hbytes : lowerInstr 0 stack.length (.pushBool b) =
      movImm64 rax ((if b then 1#64 else 0#64).toNat) ++
        storeSlot stack.length rax := rfl
  have hlen : (lowerInstr 0 stack.length (.pushBool b)).length = 17 := by
    rw [hbytes, List.length_append]
    change size (movImm64 rax ((if b then 1#64 else 0#64).toNat)) +
      size (storeSlot stack.length rax) = 17
    rw [movImm64_size]
    change 10 + size (movStoreMem arenaReg rax (slotDisp stack.length)) = 17
    rw [movStoreMem_size]
  have hbits : valBits (.bool b) = (if b then 1#64 else 0#64) := by
    cases b <;> rfl
  obtain ⟨m', hm', hfr⟩ := lower_push_bits (P := P) (val := .bool b)
    (bits := if b then 1#64 else 0#64) hframe hbound hbits
  refine ⟨m', by simpa [hbytes] using hm', ?_⟩
  simpa [hlen] using hfr


/-- Emit a 7-byte load into `rax` followed by storing `rax` at the new top
    slot, pushing `val` onto the IR stack. -/
theorem lower_load_bits
    {P codeBase codeOff sp m stack locals globals val bits loadBytes}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096)
    (hbits : valBits val = bits)
    (hloadLen : loadBytes.length = 7)
    (hload : stepBytes loadBytes m = some { m with
      regs := setReg m.regs rax bits, rip := m.rip + 7 }) :
    ∃ m', execSeq [loadBytes, storeSlot stack.length rax] m = some m' ∧
      FrameRelated P codeBase (codeOff + 14) sp m' (val :: stack) locals globals := by
  let m1 : Machine := { m with
    regs := setReg m.regs rax bits, rip := m.rip + 7 }
  have hrbx := frame_hrbx hframe
  have hstep1 : stepBytes loadBytes m = some m1 := by simpa [m1] using hload
  have h1 : execSeq [loadBytes, storeSlot stack.length rax] m =
      execSeq [storeSlot stack.length rax] m1 := by
    simp [execSeq, hstep1]
  have hrbx1 : getReg m1.regs arenaReg = BitVec.ofNat 64 arenaBase := by
    have hne : arenaReg ≠ rax := by decide
    have hg := getReg_setReg_ne m.regs rax arenaReg bits hne
    simpa [m1, hg] using hrbx
  have hm1_slot := step_storeSlot stack.length rax m1 hrbx1 (by omega)
  have hvreg : getReg m1.regs rax = bits := by
    simp [m1, getReg_setReg_same]
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (slotAddr stack.length) (getReg m1.regs rax)
    rip := m1.rip + 7 }
  have hstep2 : stepBytes (storeSlot stack.length rax) m1 = some m2 := by
    simpa [m2] using hm1_slot
  have h2 : execSeq [storeSlot stack.length rax] m1 = some m2 := by
    simp [execSeq, hstep2]
  refine ⟨m2, ?_, ?_⟩
  · rw [h1]; exact h2
  · rcases hframe with ⟨hrbx0, hrsp, hrip, hlocals, hglobals, hstack, hllen, hgllen, hslen⟩
    have hrbx2 : getReg m2.regs arenaReg = arenaRegBits := by
      have hne : arenaReg ≠ rax := by decide
      have hg := getReg_setReg_ne m.regs rax arenaReg bits hne
      simpa [m2, m1, arenaReg, hg] using hrbx0
    have hrsp2 : getReg m2.regs rsp = BitVec.ofNat 64 sp := by
      have hne : rsp ≠ rax := by decide
      have hg := getReg_setReg_ne m.regs rax rsp bits hne
      simpa [m2, m1, hg] using hrsp
    have hrip2 : m2.rip = codeBase + (codeOff + 14) := by
      simp [m2, m1, hrip]; omega
    have hlocals2 : LocalsOn m2.mem locals := by
      apply LocalsOn.write_slot (d := stack.length) (v := getReg m1.regs rax)
      · exact hlocals
      · exact hllen
    have hglobals2 : GlobalsOn m2.mem globals := by
      apply GlobalsOn.write_slot (d := stack.length) (v := getReg m1.regs rax)
      · exact hglobals
      · exact hgllen
      · omega
    have hstack2 : StackOn m2.mem (val :: stack) := by
      have hv : getReg m1.regs rax = valBits val := by
        rw [hvreg, hbits]
      have hp := StackOn.push (mem := m1.mem) (stack := stack)
        (v := val) (by simpa [m2, m1] using hstack)
      rw [show m2.mem = write64 m1.mem (slotAddr stack.length)
        (getReg m1.regs rax) from rfl, hv]
      exact hp
    exact ⟨hrbx2, hrsp2, hrip2, hlocals2, hglobals2, hstack2,
      hllen, hgllen, by simp only [List.length_cons]; omega⟩

/-- Helper: length and equality for a load-chunk lowering pattern. -/
private theorem load_lower_len17 (disp h : Nat) (ins : Lore.Semantics.Instr)
    (loadBytes : Bytes)
    (hbytes : lowerInstr disp h ins = loadBytes ++ storeSlot h rax)
    (hloadLen : loadBytes.length = 7) :
    (lowerInstr disp h ins).length = 14 := by
  rw [hbytes, List.length_append, hloadLen]
  change 7 + (movStoreMem arenaReg rax (slotDisp h)).length = 14
  rw [movStoreMem_length]

theorem lower_loadLocal
    {P codeBase codeOff sp m stack locals globals idx ty v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096)
    (hidx : idx < 4096)
    (hval : locals[idx]? = some v)
    (hbytes : lowerInstr 0 stack.length (.loadLocal idx ty) =
      loadLocal rax idx ++ storeSlot stack.length rax) :
    ∃ m', execSeq [loadLocal rax idx, storeSlot stack.length rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.loadLocal idx ty)).length)
        sp m' (v :: stack) locals globals := by
  have hload := step_loadLocal rax idx m (frame_hrbx hframe) (by omega)
  have hread := frame_hlocals hframe idx v hval
  have hload' : stepBytes (loadLocal rax idx) m = some { m with
      regs := setReg m.regs rax (valBits v), rip := m.rip + 7 } := by
    rw [hload, hread]
  obtain ⟨m', hm', hfr⟩ := lower_load_bits (P := P) (val := v)
    (bits := valBits v) (loadBytes := loadLocal rax idx)
    hframe hbound rfl (by rw [loadLocal]; exact movLoadMem_length rax arenaReg (localDisp idx)) hload'
  refine ⟨m', hm', ?_⟩
  have hlen := load_lower_len17 0 stack.length (.loadLocal idx ty)
    (loadLocal rax idx) hbytes (by rw [loadLocal]; exact movLoadMem_length rax arenaReg (localDisp idx))
  simpa [hlen] using hfr

theorem lower_loadGlobal
    {P codeBase codeOff sp m stack locals globals idx ty v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096)
    (hidx : idx < 4096)
    (hval : globals[idx]? = some v)
    (hbytes : lowerInstr 0 stack.length (.loadGlobal idx ty) =
      loadGlobal rax idx ++ storeSlot stack.length rax) :
    ∃ m', execSeq [loadGlobal rax idx, storeSlot stack.length rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.loadGlobal idx ty)).length)
        sp m' (v :: stack) locals globals := by
  have hload := step_loadGlobal rax idx m (frame_hrbx hframe) (by omega)
  have hread := frame_hglobals hframe idx v hval
  have hload' : stepBytes (loadGlobal rax idx) m = some { m with
      regs := setReg m.regs rax (valBits v), rip := m.rip + 7 } := by
    rw [hload, hread]
  obtain ⟨m', hm', hfr⟩ := lower_load_bits (P := P) (val := v)
    (bits := valBits v) (loadBytes := loadGlobal rax idx)
    hframe hbound rfl (by rw [loadGlobal]; exact movLoadMem_length rax arenaReg (globalDisp idx)) hload'
  refine ⟨m', hm', ?_⟩
  have hlen := load_lower_len17 0 stack.length (.loadGlobal idx ty)
    (loadGlobal rax idx) hbytes (by rw [loadGlobal]; exact movLoadMem_length rax arenaReg (globalDisp idx))
  simpa [hlen] using hfr

theorem lower_dup
    {P codeBase codeOff sp m stack locals globals v rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096)
    (hstackEq : stack = v :: rest)
    (hbytes : lowerInstr 0 stack.length .dup =
      loadSlot rax (stack.length - 1) ++ storeSlot stack.length rax) :
    ∃ m', execSeq [loadSlot rax (stack.length - 1), storeSlot stack.length rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length .dup).length)
        sp m' (v :: stack) locals globals := by
  have hlenSlot : stack.length - 1 ≤ 4096 := by omega
  have hload := step_loadSlot rax (stack.length - 1) m (frame_hrbx hframe) hlenSlot
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits v := by
    have hx : stack[0]? = some v := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 v hx
    simpa using this
  have hload' : stepBytes (loadSlot rax (stack.length - 1)) m = some { m with
      regs := setReg m.regs rax (valBits v), rip := m.rip + 7 } := by
    rw [hload, hread]
  obtain ⟨m', hm', hfr⟩ := lower_load_bits (P := P) (val := v)
    (bits := valBits v) (loadBytes := loadSlot rax (stack.length - 1))
    hframe hbound rfl (by rw [loadSlot]; exact movLoadMem_length rax arenaReg (slotDisp (stack.length - 1))) hload'
  refine ⟨m', hm', ?_⟩
  have hlen : (lowerInstr 0 stack.length .dup).length = 14 := by
    rw [hbytes, List.length_append]
    change (loadSlot rax (stack.length - 1)).length +
      (storeSlot stack.length rax).length = 14
    rw [show (loadSlot rax (stack.length - 1)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeSlot stack.length rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp stack.length)]
  simpa [hlen] using hfr


theorem setAt_length {α : Type} {xs : List α} {i : Nat} {v : α} {xs' : List α}
    (h : setAt xs i v = some xs') : xs'.length = xs.length := by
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
              simp
              exact ih (i := i) (xs' := rest') hs

theorem step_load_top
    {P codeBase codeOff sp m stack locals globals val rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = val :: rest) :
    stepBytes (loadSlot rax (stack.length - 1)) m =
      some { m with regs := setReg m.regs rax (valBits val), rip := m.rip + 7 } := by
  have hslen := frame_hstackLen hframe
  have hlenPos : 0 < stack.length := by rw [hstackEq]; simp
  have hd : stack.length - 1 ≤ 4096 := by omega
  have hload := step_loadSlot rax (stack.length - 1) m (frame_hrbx hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits val := by
    have hx : stack[0]? = some val := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 val hx
    simpa using this
  rw [hload, hread]

/-- Execute a store-to-local lowering step and update the frame relation. -/
theorem lower_storeLocal
    {P codeBase codeOff sp m stack locals globals val rest idx ty locals'}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = val :: rest)
    (hidx : idx < 4096)
    (hset : setAt locals idx val = some locals')
    (hbytes : lowerInstr 0 stack.length (.storeLocal idx ty) =
      loadSlot rax (stack.length - 1) ++ storeLocal idx rax) :
    ∃ m', execSeq [loadSlot rax (stack.length - 1), storeLocal idx rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.storeLocal idx ty)).length)
        sp m' rest locals' globals := by
  have hstep1 := step_load_top hframe hstackEq
  let m1 : Machine := { m with
    regs := setReg m.regs rax (valBits val), rip := m.rip + 7 }
  have hstep1' : stepBytes (loadSlot rax (stack.length - 1)) m = some m1 := by
    simpa [m1] using hstep1
  have hrbx1 : getReg m1.regs arenaReg = BitVec.ofNat 64 arenaBase := by
    have hne : arenaReg ≠ rax := by decide
    have hg := getReg_setReg_ne m.regs rax arenaReg (valBits val) hne
    simpa [m1, hg] using frame_hrbx hframe
  have hrax1 : getReg m1.regs rax = valBits val := by
    simp [m1, getReg_setReg_same]
  have hstep2base := step_storeLocal idx rax m1 hrbx1 (by omega)
  have hstep2 : stepBytes (storeLocal idx rax) m1 = some { m1 with
      mem := write64 m1.mem (localAddr idx) (getReg m1.regs rax), rip := m1.rip + 7 } :=
    hstep2base
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (localAddr idx) (getReg m1.regs rax), rip := m1.rip + 7 }
  have hstep2' : stepBytes (storeLocal idx rax) m1 = some m2 := by
    simpa [m2] using hstep2
  have hexec : execSeq [loadSlot rax (stack.length - 1), storeLocal idx rax] m = some m2 := by
    simp [execSeq, hstep1', hstep2']
  refine ⟨m2, hexec, ?_⟩
  rcases hframe with ⟨hrbx0, hrsp, hrip, hlocals, hglobals, hstack, hllen, hgllen, hslen⟩
  have hmem2 : m2.mem = write64 m.mem (localAddr idx) (valBits val) := by
    simp [m2, m1, hrax1]
  have hrbx2 : getReg m2.regs arenaReg = arenaRegBits := by
    simpa [m2, m1] using hrbx1
  have hrsp2 : getReg m2.regs rsp = BitVec.ofNat 64 sp := by
    have hne : rsp ≠ rax := by decide
    have hg := getReg_setReg_ne m.regs rax rsp (valBits val) hne
    simpa [m2, m1, hg] using hrsp
  have hrip2 : m2.rip = codeBase + (codeOff + 14) := by
    simp [m2, m1, hrip]; omega
  have hlocals2 : LocalsOn m2.mem locals' := by
    rw [hmem2]
    exact LocalsOn.setAt hlocals hset
  have hglobals2 : GlobalsOn m2.mem globals := by
    rw [hmem2]
    exact GlobalsOn.write_local hglobals hgllen hidx
  have hstackRest : StackOn m.mem rest := by
    have := StackOn.tail (mem := m.mem) (v := val) (rest := rest)
      (by simpa [hstackEq] using hstack)
    exact this
  have hrestLen : rest.length ≤ 4096 := by
    have : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
    omega
  have hstack2 : StackOn m2.mem rest := by
    rw [hmem2]
    exact StackOn.write_local hstackRest hrestLen hidx
  have hlocalsLen : locals'.length ≤ 4096 := by
    rw [setAt_length hset]; exact hllen
  have hlen14 : (lowerInstr 0 stack.length (.storeLocal idx ty)).length = 14 := by
    rw [hbytes, List.length_append]
    rw [show (loadSlot rax (stack.length - 1)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeLocal idx rax).length = 7 from
      movStoreMem_length arenaReg rax (localDisp idx)]
  refine ⟨hrbx2, hrsp2, by rw [hrip2, hlen14], hlocals2, hglobals2, hstack2,
    hlocalsLen, hgllen, hrestLen⟩

/-- Execute a store-to-global lowering step and update the frame relation. -/
theorem lower_storeGlobal
    {P codeBase codeOff sp m stack locals globals val rest idx ty globals'}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = val :: rest)
    (hidx : idx < 4096)
    (hset : setAt globals idx val = some globals')
    (hbytes : lowerInstr 0 stack.length (.storeGlobal idx ty) =
      loadSlot rax (stack.length - 1) ++ storeGlobal idx rax) :
    ∃ m', execSeq [loadSlot rax (stack.length - 1), storeGlobal idx rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.storeGlobal idx ty)).length)
        sp m' rest locals globals' := by
  have hstep1 := step_load_top hframe hstackEq
  let m1 : Machine := { m with
    regs := setReg m.regs rax (valBits val), rip := m.rip + 7 }
  have hstep1' : stepBytes (loadSlot rax (stack.length - 1)) m = some m1 := by
    simpa [m1] using hstep1
  have hrbx1 : getReg m1.regs arenaReg = BitVec.ofNat 64 arenaBase := by
    have hne : arenaReg ≠ rax := by decide
    have hg := getReg_setReg_ne m.regs rax arenaReg (valBits val) hne
    simpa [m1, hg] using frame_hrbx hframe
  have hrax1 : getReg m1.regs rax = valBits val := by
    simp [m1, getReg_setReg_same]
  have hstep2base := step_storeGlobal idx rax m1 hrbx1 (by omega)
  let m2 : Machine := { m1 with
    mem := write64 m1.mem (globalAddr idx) (getReg m1.regs rax), rip := m1.rip + 7 }
  have hstep2' : stepBytes (storeGlobal idx rax) m1 = some m2 := by
    simpa [m2] using hstep2base
  have hexec : execSeq [loadSlot rax (stack.length - 1), storeGlobal idx rax] m = some m2 := by
    simp [execSeq, hstep1', hstep2']
  refine ⟨m2, hexec, ?_⟩
  rcases hframe with ⟨hrbx0, hrsp, hrip, hlocals, hglobals, hstack, hllen, hgllen, hslen⟩
  have hmem2 : m2.mem = write64 m.mem (globalAddr idx) (valBits val) := by
    simp [m2, m1, hrax1]
  have hrbx2 : getReg m2.regs arenaReg = arenaRegBits := by
    simpa [m2, m1] using hrbx1
  have hrsp2 : getReg m2.regs rsp = BitVec.ofNat 64 sp := by
    have hne : rsp ≠ rax := by decide
    have hg := getReg_setReg_ne m.regs rax rsp (valBits val) hne
    simpa [m2, m1, hg] using hrsp
  have hrip2 : m2.rip = codeBase + (codeOff + 14) := by
    simp [m2, m1, hrip]; omega
  have hlocals2 : LocalsOn m2.mem locals := by
    rw [hmem2]
    exact LocalsOn.write_global hlocals hllen hidx
  have hglobals2 : GlobalsOn m2.mem globals' := by
    rw [hmem2]
    exact GlobalsOn.setAt hglobals hset
  have hstackRest : StackOn m.mem rest := by
    have := StackOn.tail (mem := m.mem) (v := val) (rest := rest)
      (by simpa [hstackEq] using hstack)
    exact this
  have hrestLen : rest.length ≤ 4096 := by
    have : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
    omega
  have hstack2 : StackOn m2.mem rest := by
    rw [hmem2]
    exact StackOn.write_global hstackRest hrestLen hidx
  have hglobalsLen : globals'.length ≤ 4096 := by
    rw [setAt_length hset]; exact hgllen
  have hlen14 : (lowerInstr 0 stack.length (.storeGlobal idx ty)).length = 14 := by
    rw [hbytes, List.length_append]
    rw [show (loadSlot rax (stack.length - 1)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeGlobal idx rax).length = 7 from
      movStoreMem_length arenaReg rax (globalDisp idx)]
  refine ⟨hrbx2, hrsp2, by rw [hrip2, hlen14], hlocals2, hglobals2, hstack2,
    hllen, hglobalsLen, hrestLen⟩


@[simp] theorem rax_num : rax.num = 0 := rfl
@[simp] theorem rcx_num : rcx.num = 1 := rfl
@[simp] theorem rdx_num : rdx.num = 2 := rfl
@[simp] theorem rbx_num : rbx.num = 3 := rfl
@[simp] theorem rsp_num : rsp.num = 4 := rfl
@[simp] theorem rbp_num : rbp.num = 5 := rfl
@[simp] theorem rsi_num : rsi.num = 6 := rfl
@[simp] theorem rdi_num : rdi.num = 7 := rfl
@[simp] theorem r8_num : r8.num = 8 := rfl
@[simp] theorem r9_num : r9.num = 9 := rfl
@[simp] theorem r10_num : r10.num = 10 := rfl
@[simp] theorem r11_num : r11.num = 11 := rfl
@[simp] theorem r12_num : r12.num = 12 := rfl
@[simp] theorem r13_num : r13.num = 13 := rfl
@[simp] theorem r14_num : r14.num = 14 := rfl
@[simp] theorem r15_num : r15.num = 15 := rfl

@[simp] theorem reg_eq_iff_num (a b : Reg) : a = b ↔ a.num = b.num := by
  constructor
  · intro h; rw [h]
  · intro h
    cases a with
    | mk an ah =>
      cases b with
      | mk bn bh =>
        simp only at h
        subst h
        rfl

@[simp] theorem reg_rbx_ne_rax : rbx ≠ rax := by decide
@[simp] theorem reg_rbx_ne_rcx : rbx ≠ rcx := by decide
@[simp] theorem reg_rbx_ne_rdx : rbx ≠ rdx := by decide
@[simp] theorem reg_rbx_ne_rsp : rbx ≠ rsp := by decide
@[simp] theorem reg_rsp_ne_rax : rsp ≠ rax := by decide
@[simp] theorem reg_rsp_ne_rcx : rsp ≠ rcx := by decide
@[simp] theorem reg_rsp_ne_rdx : rsp ≠ rdx := by decide
@[simp] theorem reg_rax_ne_rcx : rax ≠ rcx := by decide
@[simp] theorem reg_rax_ne_rdx : rax ≠ rdx := by decide
@[simp] theorem reg_rcx_ne_rdx : rcx ≠ rdx := by decide
@[simp] theorem reg_rdi_ne_rbx : rdi ≠ rbx := by decide
@[simp] theorem reg_rdi_ne_rsp : rdi ≠ rsp := by decide
@[simp] theorem reg_rsi_ne_rbx : rsi ≠ rbx := by decide
@[simp] theorem reg_rsi_ne_rsp : rsi ≠ rsp := by decide
@[simp] theorem reg_rdx_ne_rbx : rdx ≠ rbx := by decide
@[simp] theorem reg_rdx_ne_rsp : rdx ≠ rsp := by decide

@[simp] theorem getReg_setReg_apply (rs : Fin 16 → U64) (r r' : Reg) (v : U64) :
    getReg (setReg rs r v) r' = if r' = r then v else getReg rs r' := by
  by_cases h : r' = r
  · subst h
    simp [getReg_setReg_same]
  · simp [h, getReg_setReg_ne rs r r' v h]

/-- Finish a binary stack operation that overwrote the slot of the second
    operand (`oldLength - 2`) with the result value. -/
theorem frame_binary_finish
    {P codeBase codeOff newOff sp m0 m2 b a res rest locals globals}
    (hframe : FrameRelated P codeBase codeOff sp m0 (b :: a :: rest) locals globals)
    (hmem : m2.mem = write64 m0.mem
      (slotAddr ((b :: a :: rest).length - 2)) (valBits res))
    (hrbx2 : getReg m2.regs arenaReg = arenaRegBits)
    (hrsp2 : getReg m2.regs rsp = BitVec.ofNat 64 sp)
    (hrip2 : m2.rip = codeBase + newOff) :
    FrameRelated P codeBase newOff sp m2 (res :: rest) locals globals := by
  rcases hframe with ⟨hrbx0, hrsp0, hrip0, hlocals, hglobals, hstack,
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
  refine ⟨by simpa [arenaReg] using hrbx2, hrsp2, hrip2, hlocals2, hglobals2,
    hstack2, hllen, hgllen, by simp only [List.length_cons]; omega⟩


/-- Load the two operands of a binary instruction (second-from-top into `rax`,
    top into `rcx`) and return the resulting machine facts. -/
theorem exec_load_two
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = b :: a :: rest) :
    ∃ m2,
      execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1)] m = some m2 ∧
      m2.mem = m.mem ∧ m2.rip = m.rip + 14 ∧
      getReg m2.regs rax = valBits a ∧ getReg m2.regs rcx = valBits b ∧
      getReg m2.regs arenaReg = arenaRegBits ∧
      getReg m2.regs rsp = BitVec.ofNat 64 sp ∧
      m2.flags = m.flags ∧ m2.syscalls = m.syscalls := by
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd1 : stack.length - 2 ≤ 4096 := by omega
  have hd2 : stack.length - 1 ≤ 4096 := by omega
  have hstep1 := step_loadSlot rax (stack.length - 2) m (frame_hrbx hframe) hd1
  have hreadA : read64 m.mem (slotAddr (stack.length - 2)) = valBits a := by
    have hx : stack[1]? = some a := by rw [hstackEq]; simp
    have := frame_hstack hframe 1 a hx
    have hidx : stack.length - 1 - 1 = stack.length - 2 := by omega
    rw [hidx] at this
    exact this
  have hstep1' : stepBytes (loadSlot rax (stack.length - 2)) m = some { m with
      regs := setReg m.regs rax (valBits a), rip := m.rip + 7 } := by
    rw [hstep1, hreadA]
  let m1 : Machine := { m with
    regs := setReg m.regs rax (valBits a), rip := m.rip + 7 }
  have hrbx1 : getReg m1.regs arenaReg = BitVec.ofNat 64 arenaBase := by
    have hb := frame_hrbx_bits hframe
    simp [m1, arenaReg, getReg_setReg_apply, hb]
  have hrip1 : m1.rip = m.rip + 7 := rfl
  have hstep2 := step_loadSlot rcx (stack.length - 1) m1 hrbx1 hd2
  have hreadB : read64 m1.mem (slotAddr (stack.length - 1)) = valBits b := by
    have hx : stack[0]? = some b := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 b hx
    simpa [m1] using this
  let m2 : Machine := { m1 with
    regs := setReg m1.regs rcx (valBits b), rip := m1.rip + 7 }
  have hstep2' : stepBytes (loadSlot rcx (stack.length - 1)) m1 = some m2 := by
    rw [hstep2, hreadB]
  have hexec : execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1)] m =
      some m2 := by
    simp [execSeq, hstep1', hstep2']
  refine ⟨m2, hexec, by rfl, ?_, ?_, ?_, ?_, ?_, by rfl, by rfl⟩
  · simp [m2, m1, Nat.add_assoc]
  · simp [m2, m1, getReg_setReg_apply]
  · simp [m2, m1, getReg_setReg_apply]
  · simp [m2, m1, arenaReg, getReg_setReg_apply, hframe.1]
  · simp [m2, m1, getReg_setReg_apply, hframe.2.1]


/-- Generic straight-line unsigned binary lowering: load both operands, execute
    an operation chunk that writes `rax = resBits`, then store `rax` at the
    result slot as value `resVal`. -/
theorem lower_unsigned_binary
    {P codeBase codeOff sp m stack locals globals b a rest resVal opBytes resBits opLen}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = b :: a :: rest)
    (hbits : valBits resVal = resBits)
    (hstepOp : ∃ m2,
      execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1)] m = some m2 ∧
      m2.mem = m.mem ∧ getReg m2.regs rax = valBits a ∧ getReg m2.regs rcx = valBits b ∧
      getReg m2.regs arenaReg = arenaRegBits ∧
      getReg m2.regs rsp = BitVec.ofNat 64 sp ∧
      m2.rip = m.rip + 14 ∧
      ∃ m3, stepBytes opBytes m2 = some m3 ∧ m3.mem = m2.mem ∧
        m3.rip = m2.rip + opLen ∧ getReg m3.regs rax = resBits ∧
        getReg m3.regs arenaReg = arenaRegBits ∧
        getReg m3.regs rsp = BitVec.ofNat 64 sp) :
    ∃ m',
      execSeq ([loadSlot rax (stack.length - 2),
                loadSlot rcx (stack.length - 1), opBytes,
                storeSlot (stack.length - 2) rax]) m = some m' ∧
      FrameRelated P codeBase (codeOff + (14 + opLen + 7)) sp m' (resVal :: rest) locals globals := by
  rcases hstepOp with ⟨m2, hload, hmem2, hrax2, hrcx2, hrbx2, hrsp2, hrip2, m3, hop, hmem3, hrip3, hrax3, hrbx3, hrsp3⟩
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 ≤ 4096 := by omega
  have hstepStore := step_storeSlot (stack.length - 2) rax m3 hrbx3 hd
  have hrax3' : getReg m3.regs rax = valBits resVal := by
    rw [hbits]; exact hrax3
  let m4 : Machine := { m3 with
    mem := write64 m3.mem (slotAddr (stack.length - 2)) (getReg m3.regs rax),
    rip := m3.rip + 7 }
  have hstepStore' : stepBytes (storeSlot (stack.length - 2) rax) m3 = some m4 := by
    simpa [m4] using hstepStore
  have hsnoc1 : execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1), opBytes] m = some m3 := by
    have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1)]) (bs := opBytes) (m := m) (m' := m2)
      (m'' := m3) hload hop
    simpa using h
  have hexec : execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1), opBytes,
      storeSlot (stack.length - 2) rax] m = some m4 := by
    have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), opBytes]) (bs := storeSlot (stack.length - 2) rax)
      (m := m) (m' := m3) (m'' := m4) hsnoc1 hstepStore'
    simpa using h
  have hmem4 : m4.mem = write64 m.mem (slotAddr ((b :: a :: rest).length - 2)) (valBits resVal) := by
    have hlenEq : (b :: a :: rest).length = stack.length := by rw [hstackEq]
    rw [hlenEq]
    simp [m4, hmem3, hmem2, hrax3']
  have hrbx4 : getReg m4.regs arenaReg = arenaRegBits := by
    simpa [m4] using hrbx3
  have hrsp4 : getReg m4.regs rsp = BitVec.ofNat 64 sp := by
    simpa [m4] using hrsp3
  have hrip4 : m4.rip = codeBase + (codeOff + (14 + opLen + 7)) := by
    have hrip0 := frame_hrip hframe
    simp only [m4, hrip3, hrip2]
    rw [hrip0]
    omega
  refine ⟨m4, hexec, ?_⟩
  exact frame_binary_finish (P := P) (codeBase := codeBase)
    (codeOff := codeOff) (newOff := codeOff + (14 + opLen + 7))
    (m0 := m) (m2 := m4) (b := b) (a := a) (res := resVal) (rest := rest)
    (by simpa [hstackEq] using hframe) hmem4 hrbx4 hrsp4 hrip4


theorem lower_add_u64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    ∃ m', execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), aluRR .add rax rcx,
        storeSlot (stack.length - 2) rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .add .u64)).length)
        sp m' (.u64 (a + b) :: rest) locals globals := by
  let h := stack.length
  have hbytes : lowerInstr 0 stack.length (.binary .add .u64) =
      loadSlot rax (stack.length - 2) ++ loadSlot rcx (stack.length - 1) ++
        aluRR .add rax rcx ++ storeSlot (stack.length - 2) rax := by
    simp [lowerInstr, arithOpBytes]
  have hlen : (lowerInstr 0 stack.length (.binary .add .u64)).length = 24 := by
    rw [hbytes]
    simp only [List.length_append]
    rw [show (loadSlot rax (stack.length - 2)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 2))]
    rw [show (loadSlot rcx (stack.length - 1)).length = 7 from
      movLoadMem_length rcx arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeSlot (stack.length - 2) rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp (stack.length - 2))]
    rw [aluRR_length]
  rcases exec_load_two hframe hstackEq with
    ⟨m2, hload, hmem2, hrip2, hrax2, hrcx2, hrbx2, hrsp2, hfl2, hsys2⟩
  have hrax2' : getReg m2.regs rax = a := by simpa [valBits] using hrax2
  have hrcx2' : getReg m2.regs rcx = b := by simpa [valBits] using hrcx2
  have hrbx2' : getReg m2.regs rbx = arenaRegBits := by simpa [arenaReg] using hrbx2
  let m3 : Machine := { m2 with
    regs := setReg m2.regs rax (getReg m2.regs rax + getReg m2.regs rcx)
    flags := addFlags (getReg m2.regs rax) (getReg m2.regs rcx)
      (getReg m2.regs rax + getReg m2.regs rcx)
    rip := m2.rip + 3 }
  have hop : stepBytes (aluRR .add rax rcx) m2 = some m3 := by
    simpa [m3] using stepBytes_aluRR_add rax rcx m2
  have hstepOp : ∃ m2', execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1)] m = some m2' ∧
      m2'.mem = m.mem ∧ getReg m2'.regs rax = valBits (.u64 a) ∧
      getReg m2'.regs rcx = valBits (.u64 b) ∧
      getReg m2'.regs arenaReg = arenaRegBits ∧
      getReg m2'.regs rsp = BitVec.ofNat 64 sp ∧
      m2'.rip = m.rip + 14 ∧
      ∃ m3', stepBytes (aluRR .add rax rcx) m2' = some m3' ∧
        m3'.mem = m2'.mem ∧ m3'.rip = m2'.rip + 3 ∧
        getReg m3'.regs rax = a + b ∧
        getReg m3'.regs arenaReg = arenaRegBits ∧
        getReg m3'.regs rsp = BitVec.ofNat 64 sp := by
    refine ⟨m2, hload, hmem2, hrax2, hrcx2, hrbx2, hrsp2, hrip2, m3, hop, by rfl, ?_, ?_, ?_, ?_⟩
    · simp [m3]
    · simp [m3, hrax2', hrcx2', getReg_setReg_apply]
    · simp [m3, arenaReg, hrbx2', getReg_setReg_apply]
    · simp [m3, hrsp2, getReg_setReg_apply]
  obtain ⟨m', hexec, hfr⟩ := lower_unsigned_binary (P := P)
    (codeBase := codeBase) (codeOff := codeOff) (sp := sp) (m := m)
    (stack := stack) (locals := locals) (globals := globals)
    (b := .u64 b) (a := .u64 a) (rest := rest) (resVal := .u64 (a + b))
    (resBits := a + b) (opBytes := aluRR .add rax rcx) (opLen := 3)
    hframe hstackEq rfl hstepOp
  refine ⟨m', by simpa using hexec, ?_⟩
  simpa [hlen] using hfr

theorem lower_sub_u64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    ∃ m', execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), aluRR .sub rax rcx,
        storeSlot (stack.length - 2) rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .sub .u64)).length)
        sp m' (.u64 (a - b) :: rest) locals globals := by
  have hbytes : lowerInstr 0 stack.length (.binary .sub .u64) =
      loadSlot rax (stack.length - 2) ++ loadSlot rcx (stack.length - 1) ++
        aluRR .sub rax rcx ++ storeSlot (stack.length - 2) rax := by
    simp [lowerInstr, arithOpBytes]
  have hlen : (lowerInstr 0 stack.length (.binary .sub .u64)).length = 24 := by
    rw [hbytes]
    simp only [List.length_append]
    rw [show (loadSlot rax (stack.length - 2)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 2))]
    rw [show (loadSlot rcx (stack.length - 1)).length = 7 from
      movLoadMem_length rcx arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeSlot (stack.length - 2) rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp (stack.length - 2))]
    rw [aluRR_length]
  rcases exec_load_two hframe hstackEq with
    ⟨m2, hload, hmem2, hrip2, hrax2, hrcx2, hrbx2, hrsp2, hfl2, hsys2⟩
  have hrax2' : getReg m2.regs rax = a := by simpa [valBits] using hrax2
  have hrcx2' : getReg m2.regs rcx = b := by simpa [valBits] using hrcx2
  have hrbx2' : getReg m2.regs rbx = arenaRegBits := by simpa [arenaReg] using hrbx2
  let m3 : Machine := { m2 with
    regs := setReg m2.regs rax (getReg m2.regs rax - getReg m2.regs rcx)
    flags := subFlags (getReg m2.regs rax) (getReg m2.regs rcx)
      (getReg m2.regs rax - getReg m2.regs rcx)
    rip := m2.rip + 3 }
  have hop : stepBytes (aluRR .sub rax rcx) m2 = some m3 := by
    simpa [m3] using aluRR_sub_semantics rax rcx m2
  have hstepOp : ∃ m2', execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1)] m = some m2' ∧
      m2'.mem = m.mem ∧ getReg m2'.regs rax = valBits (.u64 a) ∧
      getReg m2'.regs rcx = valBits (.u64 b) ∧
      getReg m2'.regs arenaReg = arenaRegBits ∧
      getReg m2'.regs rsp = BitVec.ofNat 64 sp ∧
      m2'.rip = m.rip + 14 ∧
      ∃ m3', stepBytes (aluRR .sub rax rcx) m2' = some m3' ∧
        m3'.mem = m2'.mem ∧ m3'.rip = m2'.rip + 3 ∧
        getReg m3'.regs rax = a - b ∧
        getReg m3'.regs arenaReg = arenaRegBits ∧
        getReg m3'.regs rsp = BitVec.ofNat 64 sp := by
    refine ⟨m2, hload, hmem2, hrax2, hrcx2, hrbx2, hrsp2, hrip2, m3, hop, by rfl, ?_, ?_, ?_, ?_⟩
    · simp [m3]
    · simp [m3, hrax2', hrcx2', getReg_setReg_apply]
    · simp [m3, arenaReg, hrbx2', getReg_setReg_apply]
    · simp [m3, hrsp2, getReg_setReg_apply]
  obtain ⟨m', hexec, hfr⟩ := lower_unsigned_binary (P := P)
    (codeBase := codeBase) (codeOff := codeOff) (sp := sp) (m := m)
    (stack := stack) (locals := locals) (globals := globals)
    (b := .u64 b) (a := .u64 a) (rest := rest) (resVal := .u64 (a - b))
    (resBits := a - b) (opBytes := aluRR .sub rax rcx) (opLen := 3)
    hframe hstackEq rfl hstepOp
  refine ⟨m', by simpa using hexec, ?_⟩
  simpa [hlen] using hfr

theorem lower_mul_u64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    ∃ m', execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), imulRR rax rcx,
        storeSlot (stack.length - 2) rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .mul .u64)).length)
        sp m' (.u64 (a * b) :: rest) locals globals := by
  have hbytes : lowerInstr 0 stack.length (.binary .mul .u64) =
      loadSlot rax (stack.length - 2) ++ loadSlot rcx (stack.length - 1) ++
        imulRR rax rcx ++ storeSlot (stack.length - 2) rax := by
    simp [lowerInstr, arithOpBytes]
  have hlen : (lowerInstr 0 stack.length (.binary .mul .u64)).length = 25 := by
    rw [hbytes]
    simp only [List.length_append]
    rw [show (loadSlot rax (stack.length - 2)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 2))]
    rw [show (loadSlot rcx (stack.length - 1)).length = 7 from
      movLoadMem_length rcx arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeSlot (stack.length - 2) rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp (stack.length - 2))]
    rw [imulRR_length]
  rcases exec_load_two hframe hstackEq with
    ⟨m2, hload, hmem2, hrip2, hrax2, hrcx2, hrbx2, hrsp2, hfl2, hsys2⟩
  have hrax2' : getReg m2.regs rax = a := by simpa [valBits] using hrax2
  have hrcx2' : getReg m2.regs rcx = b := by simpa [valBits] using hrcx2
  have hrbx2' : getReg m2.regs rbx = arenaRegBits := by simpa [arenaReg] using hrbx2
  let m3 : Machine := { m2 with
    regs := setReg m2.regs rax (getReg m2.regs rax * getReg m2.regs rcx)
    flags := mulFlags (getReg m2.regs rax) (getReg m2.regs rcx)
      (getReg m2.regs rax * getReg m2.regs rcx)
    rip := m2.rip + 4 }
  have hop : stepBytes (imulRR rax rcx) m2 = some m3 := by
    simpa [m3] using stepBytes_imulRR rax rcx m2
  have hstepOp : ∃ m2', execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1)] m = some m2' ∧
      m2'.mem = m.mem ∧ getReg m2'.regs rax = valBits (.u64 a) ∧
      getReg m2'.regs rcx = valBits (.u64 b) ∧
      getReg m2'.regs arenaReg = arenaRegBits ∧
      getReg m2'.regs rsp = BitVec.ofNat 64 sp ∧
      m2'.rip = m.rip + 14 ∧
      ∃ m3', stepBytes (imulRR rax rcx) m2' = some m3' ∧
        m3'.mem = m2'.mem ∧ m3'.rip = m2'.rip + 4 ∧
        getReg m3'.regs rax = a * b ∧
        getReg m3'.regs arenaReg = arenaRegBits ∧
        getReg m3'.regs rsp = BitVec.ofNat 64 sp := by
    refine ⟨m2, hload, hmem2, hrax2, hrcx2, hrbx2, hrsp2, hrip2, m3, hop, by rfl, ?_, ?_, ?_, ?_⟩
    · simp [m3]
    · simp [m3, hrax2', hrcx2', getReg_setReg_apply]
    · simp [m3, arenaReg, hrbx2', getReg_setReg_apply]
    · simp [m3, hrsp2, getReg_setReg_apply]
  obtain ⟨m', hexec, hfr⟩ := lower_unsigned_binary (P := P)
    (codeBase := codeBase) (codeOff := codeOff) (sp := sp) (m := m)
    (stack := stack) (locals := locals) (globals := globals)
    (b := .u64 b) (a := .u64 a) (rest := rest) (resVal := .u64 (a * b))
    (resBits := a * b) (opBytes := imulRR rax rcx) (opLen := 4)
    hframe hstackEq rfl hstepOp
  refine ⟨m', by simpa using hexec, ?_⟩
  simpa [hlen] using hfr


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

/-- Generic guarded signed binary lowering.  The emitted sequence is
    `loads (14) ++ op (opLen) ++ jcc .jno +2 (6) ++ ud2 (2) ++ store (7)`.
    On overflow the `jcc` is not taken, falls into `ud2`, and the linear
    execution returns `none` (trap).  Otherwise `jcc` skips `ud2` and lands at
    the store chunk, which writes the result slot. -/
theorem lower_signed_binary_guard
    {P codeBase codeOff sp m stack locals globals b a rest resVal resBits
      opBytes opLen ovf}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = b :: a :: rest)
    (hbits : valBits resVal = resBits)
    (haddr : m.rip + 64 < 18446744073709551616)
    (hopLenLt : opLen < 16)
    (hstepOp : ∃ m2,
      execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1)] m = some m2 ∧
      m2.mem = m.mem ∧ getReg m2.regs rax = valBits a ∧ getReg m2.regs rcx = valBits b ∧
      getReg m2.regs arenaReg = arenaRegBits ∧
      getReg m2.regs rsp = BitVec.ofNat 64 sp ∧ m2.rip = m.rip + 14 ∧
      ∃ m3, stepBytes opBytes m2 = some m3 ∧ m3.mem = m2.mem ∧
        m3.rip = m2.rip + opLen ∧ getReg m3.regs rax = resBits ∧
        getReg m3.regs arenaReg = arenaRegBits ∧
        getReg m3.regs rsp = BitVec.ofNat 64 sp ∧
        m3.flags.of = ovf) :
    (ovf = true ∧
      execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1),
        opBytes, jccRel32 .jno 2, ud2] m = none) ∨
    (ovf = false ∧
      ∃ m_j, execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1),
          opBytes, jccRel32 .jno 2] m = some m_j ∧
        m_j.rip = m.rip + (14 + opLen + 8) ∧
        ∃ m', stepBytes (storeSlot (stack.length - 2) rax) m_j = some m' ∧
          FrameRelated P codeBase (codeOff + (14 + opLen + 8 + 7)) sp m'
            (resVal :: rest) locals globals) := by
  rcases hstepOp with ⟨m2, hload, hmem2, hrax2, hrcx2, hrbx2, hrsp2, hrip2,
    m3, hop, hmem3, hrip3, hrax3, hrbx3, hrsp3, hof3⟩
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 ≤ 4096 := by omega
  have hloadop : execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1), opBytes] m = some m3 := by
    have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1)]) (bs := opBytes) (m := m) (m' := m2)
      (m'' := m3) hload hop
    simpa using h
  have hj : stepBytes (jccRel32 .jno 2) m3 = some { m3 with
      rip := if evalCond .jno m3.flags then branchTarget m3.rip 6 2 else m3.rip + 6 } :=
    stepBytes_jccRel32 .jno 2 m3
  cases hov : ovf with
  | true =>
      left
      refine ⟨rfl, ?_⟩
      have hof : m3.flags.of = true := by simpa [hov] using hof3
      let m4 : Machine := { m3 with rip := m3.rip + 6 }
      have hj4 : stepBytes (jccRel32 .jno 2) m3 = some m4 := by
        have hcond : evalCond .jno m3.flags = false := by
          simp [evalCond, hof]
        simpa [m4, hcond] using hj
      have hloadj : execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), opBytes, jccRel32 .jno 2] m = some m4 := by
        have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
            loadSlot rcx (stack.length - 1), opBytes]) (bs := jccRel32 .jno 2)
          (m := m) (m' := m3) (m'' := m4) hloadop hj4
        simpa using h
      have hud : stepBytes ud2 m4 = none := stepBytes_ud2 m4
      have hnone := execSeq_snoc_none (chunks := [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), opBytes, jccRel32 .jno 2])
        (bs := ud2) (m := m) (m' := m4) hloadj hud
      simpa using hnone
  | false =>
      right
      refine ⟨rfl, ?_⟩
      have hof : m3.flags.of = false := by simpa [hov] using hof3
      have hcond : evalCond .jno m3.flags = true := by
        simp [evalCond, hof]
      have htarget : branchTarget m3.rip 6 2 = m3.rip + 8 := by
        apply branchTarget_of_small
        · decide
        · simp only [hrip3, hrip2]; omega
      let m_j : Machine := { m3 with rip := m3.rip + 8 }
      have hj_j : stepBytes (jccRel32 .jno 2) m3 = some m_j := by
        simpa [m_j, hcond, htarget] using hj
      have hloadj : execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), opBytes, jccRel32 .jno 2] m = some m_j := by
        have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
            loadSlot rcx (stack.length - 1), opBytes]) (bs := jccRel32 .jno 2)
          (m := m) (m' := m3) (m'' := m_j) hloadop hj_j
        simpa using h
      have hripj : m_j.rip = m.rip + (14 + opLen + 8) := by
        simp only [m_j, hrip3, hrip2]; omega
      have hstepStore := step_storeSlot (stack.length - 2) rax m_j hrbx3 hd
      have hrax3' : getReg m_j.regs rax = valBits resVal := by
        simp [m_j, hrax3, hbits]
      let m' : Machine := { m_j with
        mem := write64 m_j.mem (slotAddr (stack.length - 2)) (getReg m_j.regs rax),
        rip := m_j.rip + 7 }
      have hstepStore' : stepBytes (storeSlot (stack.length - 2) rax) m_j = some m' := by
        simpa [m'] using hstepStore
      refine ⟨m_j, hloadj, hripj, m', hstepStore', ?_⟩
      have hmem' : m'.mem = write64 m.mem
          (slotAddr ((b :: a :: rest).length - 2)) (valBits resVal) := by
        have hlenEq : (b :: a :: rest).length = stack.length := by rw [hstackEq]
        rw [hlenEq]
        simp [m', m_j, hmem3, hmem2, hrax3']
      have hrbx' : getReg m'.regs arenaReg = arenaRegBits := by
        simpa [m', m_j] using hrbx3
      have hrsp' : getReg m'.regs rsp = BitVec.ofNat 64 sp := by
        simpa [m', m_j] using hrsp3
      have hrip' : m'.rip = codeBase + (codeOff + (14 + opLen + 8 + 7)) := by
        have hrip0 := frame_hrip hframe
        simp only [m', m_j, hrip3, hrip2]
        rw [hrip0]; omega
      exact frame_binary_finish (P := P) (codeBase := codeBase)
        (codeOff := codeOff) (newOff := codeOff + (14 + opLen + 8 + 7))
        (m0 := m) (m2 := m') (b := b) (a := a) (res := resVal) (rest := rest)
        (by simpa [hstackEq] using hframe) hmem' hrbx' hrsp' hrip'


theorem lower_add_i64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (haddr : m.rip + 64 < 18446744073709551616) :
    (signedAddOverflow a b = true ∧
      execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1),
        aluRR .add rax rcx, jccRel32 .jno 2, ud2] m = none) ∨
    (signedAddOverflow a b = false ∧
      ∃ m_j, execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), aluRR .add rax rcx, jccRel32 .jno 2] m = some m_j ∧
        m_j.rip = m.rip + (32 - 7) ∧
        ∃ m', stepBytes (storeSlot (stack.length - 2) rax) m_j = some m' ∧
          FrameRelated P codeBase
            (codeOff + (lowerInstr 0 stack.length (.binary .add .i64)).length)
            sp m' (.i64 (a + b) :: rest) locals globals) := by
  have hbytes : lowerInstr 0 stack.length (.binary .add .i64) =
      loadSlot rax (stack.length - 2) ++ loadSlot rcx (stack.length - 1) ++
        aluRR .add rax rcx ++ jccRel32 .jno 2 ++ ud2 ++ storeSlot (stack.length - 2) rax := by
    simp [lowerInstr, arithOpBytes, signedTrapGuard, List.append_assoc]
  have hlen : (lowerInstr 0 stack.length (.binary .add .i64)).length = 32 := by
    rw [hbytes]
    simp only [List.length_append]
    rw [show (loadSlot rax (stack.length - 2)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 2))]
    rw [show (loadSlot rcx (stack.length - 1)).length = 7 from
      movLoadMem_length rcx arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeSlot (stack.length - 2) rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp (stack.length - 2))]
    rw [show (aluRR .add rax rcx).length = 3 from by
      simp [aluRR_length]]
    rw [jccRel32_length, ud2_length]
  rcases exec_load_two hframe hstackEq with
    ⟨m2, hload, hmem2, hrip2, hrax2, hrcx2, hrbx2, hrsp2, hfl2, hsys2⟩
  have hrax2' : getReg m2.regs rax = a := by simpa [valBits] using hrax2
  have hrcx2' : getReg m2.regs rcx = b := by simpa [valBits] using hrcx2
  have hrbx2' : getReg m2.regs rbx = arenaRegBits := by simpa [arenaReg] using hrbx2
  let m3 : Machine := { m2 with
    regs := setReg m2.regs rax (getReg m2.regs rax + getReg m2.regs rcx)
    flags := addFlags (getReg m2.regs rax) (getReg m2.regs rcx) (getReg m2.regs rax + getReg m2.regs rcx)
    rip := m2.rip + 3 }
  have hop : stepBytes (aluRR .add rax rcx) m2 = some m3 := by
    simpa [m3] using stepBytes_aluRR_add rax rcx m2
  have hstepOp : ∃ m2', execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1)] m = some m2' ∧
      m2'.mem = m.mem ∧ getReg m2'.regs rax = valBits (.i64 a) ∧
      getReg m2'.regs rcx = valBits (.i64 b) ∧
      getReg m2'.regs arenaReg = arenaRegBits ∧
      getReg m2'.regs rsp = BitVec.ofNat 64 sp ∧
      m2'.rip = m.rip + 14 ∧
      ∃ m3', stepBytes (aluRR .add rax rcx) m2' = some m3' ∧
        m3'.mem = m2'.mem ∧ m3'.rip = m2'.rip + 3 ∧
        getReg m3'.regs rax = a + b ∧
        getReg m3'.regs arenaReg = arenaRegBits ∧
        getReg m3'.regs rsp = BitVec.ofNat 64 sp ∧
        m3'.flags.of = signedAddOverflow a b := by
    refine ⟨m2, hload, hmem2, hrax2, hrcx2, hrbx2, hrsp2, hrip2, m3, hop, by rfl, ?_, ?_, ?_, ?_, ?_⟩
    · simp [m3]
    · simp [m3, hrax2', hrcx2', getReg_setReg_apply]
    · simp [m3, arenaReg, hrbx2', getReg_setReg_apply]
    · simp [m3, hrsp2, getReg_setReg_apply]
    · simp [m3, hrax2', hrcx2', signedAddOverflow, addFlags]
  have hres := lower_signed_binary_guard (P := P) (codeBase := codeBase)
    (codeOff := codeOff) (sp := sp) (m := m) (stack := stack)
    (locals := locals) (globals := globals) (b := .i64 b) (a := .i64 a)
    (rest := rest) (resVal := .i64 (a + b)) (resBits := a + b)
    (opBytes := aluRR .add rax rcx) (opLen := 3) (ovf := signedAddOverflow a b)
    hframe hstackEq rfl haddr (by decide) hstepOp
  rcases hres with ⟨ht, hnone⟩ | ⟨hf, mj, hloadj, hripj, m', hstore, hfr⟩
  · exact Or.inl ⟨ht, by simpa [List.append_assoc] using hnone⟩
  · refine Or.inr ⟨hf, mj, by simpa [List.append_assoc] using hloadj, ?_, m', hstore, ?_⟩
    · have := hripj; omega
    · simpa [hlen] using hfr

theorem lower_sub_i64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (haddr : m.rip + 64 < 18446744073709551616) :
    (signedSubOverflow a b = true ∧
      execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1),
        aluRR .sub rax rcx, jccRel32 .jno 2, ud2] m = none) ∨
    (signedSubOverflow a b = false ∧
      ∃ m_j, execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), aluRR .sub rax rcx, jccRel32 .jno 2] m = some m_j ∧
        m_j.rip = m.rip + (32 - 7) ∧
        ∃ m', stepBytes (storeSlot (stack.length - 2) rax) m_j = some m' ∧
          FrameRelated P codeBase
            (codeOff + (lowerInstr 0 stack.length (.binary .sub .i64)).length)
            sp m' (.i64 (a - b) :: rest) locals globals) := by
  have hbytes : lowerInstr 0 stack.length (.binary .sub .i64) =
      loadSlot rax (stack.length - 2) ++ loadSlot rcx (stack.length - 1) ++
        aluRR .sub rax rcx ++ jccRel32 .jno 2 ++ ud2 ++ storeSlot (stack.length - 2) rax := by
    simp [lowerInstr, arithOpBytes, signedTrapGuard, List.append_assoc]
  have hlen : (lowerInstr 0 stack.length (.binary .sub .i64)).length = 32 := by
    rw [hbytes]
    simp only [List.length_append]
    rw [show (loadSlot rax (stack.length - 2)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 2))]
    rw [show (loadSlot rcx (stack.length - 1)).length = 7 from
      movLoadMem_length rcx arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeSlot (stack.length - 2) rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp (stack.length - 2))]
    rw [show (aluRR .sub rax rcx).length = 3 from by
      simp [aluRR_length]]
    rw [jccRel32_length, ud2_length]
  rcases exec_load_two hframe hstackEq with
    ⟨m2, hload, hmem2, hrip2, hrax2, hrcx2, hrbx2, hrsp2, hfl2, hsys2⟩
  have hrax2' : getReg m2.regs rax = a := by simpa [valBits] using hrax2
  have hrcx2' : getReg m2.regs rcx = b := by simpa [valBits] using hrcx2
  have hrbx2' : getReg m2.regs rbx = arenaRegBits := by simpa [arenaReg] using hrbx2
  let m3 : Machine := { m2 with
    regs := setReg m2.regs rax (getReg m2.regs rax - getReg m2.regs rcx)
    flags := subFlags (getReg m2.regs rax) (getReg m2.regs rcx) (getReg m2.regs rax - getReg m2.regs rcx)
    rip := m2.rip + 3 }
  have hop : stepBytes (aluRR .sub rax rcx) m2 = some m3 := by
    simpa [m3] using aluRR_sub_semantics rax rcx m2
  have hstepOp : ∃ m2', execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1)] m = some m2' ∧
      m2'.mem = m.mem ∧ getReg m2'.regs rax = valBits (.i64 a) ∧
      getReg m2'.regs rcx = valBits (.i64 b) ∧
      getReg m2'.regs arenaReg = arenaRegBits ∧
      getReg m2'.regs rsp = BitVec.ofNat 64 sp ∧
      m2'.rip = m.rip + 14 ∧
      ∃ m3', stepBytes (aluRR .sub rax rcx) m2' = some m3' ∧
        m3'.mem = m2'.mem ∧ m3'.rip = m2'.rip + 3 ∧
        getReg m3'.regs rax = a - b ∧
        getReg m3'.regs arenaReg = arenaRegBits ∧
        getReg m3'.regs rsp = BitVec.ofNat 64 sp ∧
        m3'.flags.of = signedSubOverflow a b := by
    refine ⟨m2, hload, hmem2, hrax2, hrcx2, hrbx2, hrsp2, hrip2, m3, hop, by rfl, ?_, ?_, ?_, ?_, ?_⟩
    · simp [m3]
    · simp [m3, hrax2', hrcx2', getReg_setReg_apply]
    · simp [m3, arenaReg, hrbx2', getReg_setReg_apply]
    · simp [m3, hrsp2, getReg_setReg_apply]
    · simp [m3, hrax2', hrcx2', signedSubOverflow, subFlags]
  have hres := lower_signed_binary_guard (P := P) (codeBase := codeBase)
    (codeOff := codeOff) (sp := sp) (m := m) (stack := stack)
    (locals := locals) (globals := globals) (b := .i64 b) (a := .i64 a)
    (rest := rest) (resVal := .i64 (a - b)) (resBits := a - b)
    (opBytes := aluRR .sub rax rcx) (opLen := 3) (ovf := signedSubOverflow a b)
    hframe hstackEq rfl haddr (by decide) hstepOp
  rcases hres with ⟨ht, hnone⟩ | ⟨hf, mj, hloadj, hripj, m', hstore, hfr⟩
  · exact Or.inl ⟨ht, by simpa [List.append_assoc] using hnone⟩
  · refine Or.inr ⟨hf, mj, by simpa [List.append_assoc] using hloadj, ?_, m', hstore, ?_⟩
    · have := hripj; omega
    · simpa [hlen] using hfr

theorem lower_mul_i64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (haddr : m.rip + 64 < 18446744073709551616) :
    (signedMulOverflow a b = true ∧
      execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1),
        imulRR rax rcx, jccRel32 .jno 2, ud2] m = none) ∨
    (signedMulOverflow a b = false ∧
      ∃ m_j, execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), imulRR rax rcx, jccRel32 .jno 2] m = some m_j ∧
        m_j.rip = m.rip + (33 - 7) ∧
        ∃ m', stepBytes (storeSlot (stack.length - 2) rax) m_j = some m' ∧
          FrameRelated P codeBase
            (codeOff + (lowerInstr 0 stack.length (.binary .mul .i64)).length)
            sp m' (.i64 (a * b) :: rest) locals globals) := by
  have hbytes : lowerInstr 0 stack.length (.binary .mul .i64) =
      loadSlot rax (stack.length - 2) ++ loadSlot rcx (stack.length - 1) ++
        imulRR rax rcx ++ jccRel32 .jno 2 ++ ud2 ++ storeSlot (stack.length - 2) rax := by
    simp [lowerInstr, arithOpBytes, signedTrapGuard, List.append_assoc]
  have hlen : (lowerInstr 0 stack.length (.binary .mul .i64)).length = 33 := by
    rw [hbytes]
    simp only [List.length_append]
    rw [show (loadSlot rax (stack.length - 2)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 2))]
    rw [show (loadSlot rcx (stack.length - 1)).length = 7 from
      movLoadMem_length rcx arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeSlot (stack.length - 2) rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp (stack.length - 2))]
    rw [show (imulRR rax rcx).length = 4 from by
      exact imulRR_length rax rcx]
    rw [jccRel32_length, ud2_length]
  rcases exec_load_two hframe hstackEq with
    ⟨m2, hload, hmem2, hrip2, hrax2, hrcx2, hrbx2, hrsp2, hfl2, hsys2⟩
  have hrax2' : getReg m2.regs rax = a := by simpa [valBits] using hrax2
  have hrcx2' : getReg m2.regs rcx = b := by simpa [valBits] using hrcx2
  have hrbx2' : getReg m2.regs rbx = arenaRegBits := by simpa [arenaReg] using hrbx2
  let m3 : Machine := { m2 with
    regs := setReg m2.regs rax (getReg m2.regs rax * getReg m2.regs rcx)
    flags := mulFlags (getReg m2.regs rax) (getReg m2.regs rcx) (getReg m2.regs rax * getReg m2.regs rcx)
    rip := m2.rip + 4 }
  have hop : stepBytes (imulRR rax rcx) m2 = some m3 := by
    simpa [m3] using stepBytes_imulRR rax rcx m2
  have hstepOp : ∃ m2', execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1)] m = some m2' ∧
      m2'.mem = m.mem ∧ getReg m2'.regs rax = valBits (.i64 a) ∧
      getReg m2'.regs rcx = valBits (.i64 b) ∧
      getReg m2'.regs arenaReg = arenaRegBits ∧
      getReg m2'.regs rsp = BitVec.ofNat 64 sp ∧
      m2'.rip = m.rip + 14 ∧
      ∃ m3', stepBytes (imulRR rax rcx) m2' = some m3' ∧
        m3'.mem = m2'.mem ∧ m3'.rip = m2'.rip + 4 ∧
        getReg m3'.regs rax = a * b ∧
        getReg m3'.regs arenaReg = arenaRegBits ∧
        getReg m3'.regs rsp = BitVec.ofNat 64 sp ∧
        m3'.flags.of = signedMulOverflow a b := by
    refine ⟨m2, hload, hmem2, hrax2, hrcx2, hrbx2, hrsp2, hrip2, m3, hop, by rfl, ?_, ?_, ?_, ?_, ?_⟩
    · simp [m3]
    · simp [m3, hrax2', hrcx2', getReg_setReg_apply]
    · simp [m3, arenaReg, hrbx2', getReg_setReg_apply]
    · simp [m3, hrsp2, getReg_setReg_apply]
    · simp [m3, hrax2', hrcx2', signedMulOverflow, mulFlags]
  have hres := lower_signed_binary_guard (P := P) (codeBase := codeBase)
    (codeOff := codeOff) (sp := sp) (m := m) (stack := stack)
    (locals := locals) (globals := globals) (b := .i64 b) (a := .i64 a)
    (rest := rest) (resVal := .i64 (a * b)) (resBits := a * b)
    (opBytes := imulRR rax rcx) (opLen := 4) (ovf := signedMulOverflow a b)
    hframe hstackEq rfl haddr (by decide) hstepOp
  rcases hres with ⟨ht, hnone⟩ | ⟨hf, mj, hloadj, hripj, m', hstore, hfr⟩
  · exact Or.inl ⟨ht, by simpa [List.append_assoc] using hnone⟩
  · refine Or.inr ⟨hf, mj, by simpa [List.append_assoc] using hloadj, ?_, m', hstore, ?_⟩
    · have := hripj; omega
    · simpa [hlen] using hfr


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
          have := ih (m := m1) h
          simp [this]

/-- Prepare `rdx = 0`, load divisor/top and dividend/second operand. -/
theorem exec_div_prepare_u64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    ∃ m3, execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), movImm64 rdx 0] m = some m3 ∧
      m3.mem = m.mem ∧ m3.rip = m.rip + 24 ∧
      getReg m3.regs rax = a ∧ getReg m3.regs rcx = b ∧
      getReg m3.regs rdx = 0#64 ∧
      getReg m3.regs rbx = arenaRegBits ∧
      getReg m3.regs rsp = BitVec.ofNat 64 sp := by
  rcases exec_load_two hframe hstackEq with
    ⟨m2, hload, hmem2, hrip2, hrax2, hrcx2, hrbx2, hrsp2, hfl2, hsys2⟩
  have hrax2' : getReg m2.regs rax = a := by simpa [valBits] using hrax2
  have hrcx2' : getReg m2.regs rcx = b := by simpa [valBits] using hrcx2
  have hrbx2' : getReg m2.regs rbx = arenaRegBits := by simpa [arenaReg] using hrbx2
  have hbits0 : BitVec.ofNat 64 (0 % 18446744073709551616) = 0#64 := by decide
  let m3 : Machine := { m2 with
    regs := setReg m2.regs rdx (BitVec.ofNat 64 (0 % 18446744073709551616)),
    rip := m2.rip + 10 }
  have hstep := stepBytes_movImm64 rdx 0 m2
  have hstep' : stepBytes (movImm64 rdx 0) m2 = some m3 := by
    simpa [m3] using hstep
  have hload3 : execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1), movImm64 rdx 0] m = some m3 := by
    have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1)]) (bs := movImm64 rdx 0)
      (m := m) (m' := m2) (m'' := m3) hload hstep'
    simpa using h
  refine ⟨m3, hload3, ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · simpa [m3] using hmem2
  · simp [m3, hrip2]
  · simp [m3, hrax2', getReg_setReg_apply]
  · simp [m3, hrcx2', getReg_setReg_apply]
  · simp [m3, hbits0, getReg_setReg_apply]
  · simp [m3, hrbx2', getReg_setReg_apply]
  · simp [m3, hrsp2, getReg_setReg_apply]


theorem lower_div_u64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    (b.toNat = 0 ∧
      execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1),
        movImm64 rdx 0, divR rcx, storeSlot (stack.length - 2) rax] m = none) ∨
    (b.toNat ≠ 0 ∧
      ∃ m', execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx,
          storeSlot (stack.length - 2) rax] m = some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .div .u64)).length)
          sp m' (.u64 (BitVec.ofNat 64 (a.toNat / b.toNat)) :: rest) locals globals) := by
  have hbytes : lowerInstr 0 stack.length (.binary .div .u64) =
      loadSlot rax (stack.length - 2) ++ loadSlot rcx (stack.length - 1) ++
        movImm64 rdx 0 ++ divR rcx ++ storeSlot (stack.length - 2) rax := by
    simp [lowerInstr]
  have hlen : (lowerInstr 0 stack.length (.binary .div .u64)).length = 34 := by
    rw [hbytes]
    simp only [List.length_append]
    rw [show (loadSlot rax (stack.length - 2)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 2))]
    rw [show (loadSlot rcx (stack.length - 1)).length = 7 from
      movLoadMem_length rcx arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeSlot (stack.length - 2) rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp (stack.length - 2))]
    rw [movImm64_length, divR_length]
  obtain ⟨m3, hload3, hmem3, hrip3, hrax3, hrcx3, hrdx3, hrbx3, hrsp3⟩ :=
    exec_div_prepare_u64 hframe hstackEq
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 ≤ 4096 := by omega
  by_cases hb : b.toNat = 0
  · left
    refine ⟨hb, ?_⟩
    have hbzero : b = 0#64 := by
      apply BitVec.eq_of_toNat_eq
      simp [hb]
    have hdivNone : stepBytes (divR rcx) m3 = none := by
      rw [stepBytes_divR]
      simp [hrcx3, hb]
    have hload4 : execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx] m = none := by
      have h := execSeq_snoc_none (chunks := [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), movImm64 rdx 0]) (bs := divR rcx)
        (m := m) (m' := m3) hload3 hdivNone
      simpa using h
    have hfull := execSeq_append_none (xs := [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx])
      (ys := [storeSlot (stack.length - 2) rax]) (m := m) hload4
    simpa using hfull
  · right
    refine ⟨hb, ?_⟩
    have hdivisor : (getReg m3.regs rcx).toNat ≠ 0 := by
      simp [hrcx3, hb]
    have hqle : a.toNat / b.toNat ≤ a.toNat := Nat.div_le_self _ _
    have hqlt : a.toNat / b.toNat < 18446744073709551616 := by
      have := a.isLt; omega
    let m4 : Machine := { m3 with
      regs := setReg (setReg m3.regs rax
        (BitVec.ofNat 64 (a.toNat / b.toNat))) rdx
        (BitVec.ofNat 64 (a.toNat % b.toNat)),
      rip := m3.rip + 3 }
    have hdivstep : stepBytes (divR rcx) m3 = some m4 := by
      rw [stepBytes_divR]
      have hnum : (getReg m3.regs rdx).toNat * 18446744073709551616 +
          (getReg m3.regs rax).toNat = a.toNat := by
        simp [hrdx3, hrax3]
      have hqeq : a.toNat / b.toNat = a.toNat / (getReg m3.regs rcx).toNat := by
        simp [hrcx3]
      have hreq : a.toNat % b.toNat = a.toNat % (getReg m3.regs rcx).toNat := by
        simp [hrcx3]
      have hqlt2 : a.toNat / (getReg m3.regs rcx).toNat <
          18446744073709551616 := by
        rw [← hqeq]; exact hqlt
      have hqnot : ¬ (a.toNat / (getReg m3.regs rcx).toNat ≥
          18446744073709551616) := by omega
      simp [m4, hdivisor, hnum, hqeq, hreq, hqlt2, hqnot]
    have hload4 : execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx] m = some m4 := by
      have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), movImm64 rdx 0]) (bs := divR rcx)
        (m := m) (m' := m3) (m'' := m4) hload3 hdivstep
      simpa using h
    have hrbx4 : getReg m4.regs arenaReg = arenaRegBits := by
      simp [m4, arenaReg, hrbx3, getReg_setReg_apply]
    have hrsp4 : getReg m4.regs rsp = BitVec.ofNat 64 sp := by
      simp [m4, hrsp3, getReg_setReg_apply]
    have hrax4 : getReg m4.regs rax = BitVec.ofNat 64 (a.toNat / b.toNat) := by
      simp [m4, getReg_setReg_apply]
    have hstepStore := step_storeSlot (stack.length - 2) rax m4 hrbx4 hd
    let m5 : Machine := { m4 with
      mem := write64 m4.mem (slotAddr (stack.length - 2)) (getReg m4.regs rax),
      rip := m4.rip + 7 }
    have hstepStore' : stepBytes (storeSlot (stack.length - 2) rax) m4 = some m5 := by
      simpa [m5] using hstepStore
    have hexec : execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx,
        storeSlot (stack.length - 2) rax] m = some m5 := by
      have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx])
        (bs := storeSlot (stack.length - 2) rax) (m := m) (m' := m4) (m'' := m5)
        hload4 hstepStore'
      simpa using h
    have hmem5 : m5.mem = write64 m.mem
        (slotAddr ((Val.u64 b :: Val.u64 a :: rest).length - 2))
        (valBits (.u64 (BitVec.ofNat 64 (a.toNat / b.toNat)))) := by
      have hlenEq : (Val.u64 b :: Val.u64 a :: rest).length = stack.length := by
        rw [hstackEq]
      rw [hlenEq]
      simp [m5, m4, hmem3, hrax4, valBits]
    have hrbx5 : getReg m5.regs arenaReg = arenaRegBits := by simpa [m5] using hrbx4
    have hrsp5 : getReg m5.regs rsp = BitVec.ofNat 64 sp := by simpa [m5] using hrsp4
    have hrip5 : m5.rip = codeBase + (codeOff + 34) := by
      have hrip0 := frame_hrip hframe
      simp only [m5, m4, hrip3]
      rw [hrip0]; omega
    refine ⟨m5, hexec, ?_⟩
    have hfr := frame_binary_finish (P := P) (codeBase := codeBase)
      (codeOff := codeOff) (newOff := codeOff + 34)
      (m0 := m) (m2 := m5) (b := .u64 b) (a := .u64 a)
      (res := .u64 (BitVec.ofNat 64 (a.toNat / b.toNat))) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem5 hrbx5 hrsp5 hrip5
    simpa [hlen] using hfr

theorem lower_mod_u64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    (b.toNat = 0 ∧
      execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1),
        movImm64 rdx 0, divR rcx, movRR rax rdx, storeSlot (stack.length - 2) rax] m = none) ∨
    (b.toNat ≠ 0 ∧
      ∃ m', execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx,
          movRR rax rdx, storeSlot (stack.length - 2) rax] m = some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .mod .u64)).length)
          sp m' (.u64 (BitVec.ofNat 64 (a.toNat % b.toNat)) :: rest) locals globals) := by
  have hbytes : lowerInstr 0 stack.length (.binary .mod .u64) =
      loadSlot rax (stack.length - 2) ++ loadSlot rcx (stack.length - 1) ++
        movImm64 rdx 0 ++ divR rcx ++ movRR rax rdx ++ storeSlot (stack.length - 2) rax := by
    simp [lowerInstr]
  have hlen : (lowerInstr 0 stack.length (.binary .mod .u64)).length = 37 := by
    rw [hbytes]
    simp only [List.length_append]
    rw [show (loadSlot rax (stack.length - 2)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 2))]
    rw [show (loadSlot rcx (stack.length - 1)).length = 7 from
      movLoadMem_length rcx arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeSlot (stack.length - 2) rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp (stack.length - 2))]
    rw [movImm64_length, divR_length, movRR_length]
  obtain ⟨m3, hload3, hmem3, hrip3, hrax3, hrcx3, hrdx3, hrbx3, hrsp3⟩ :=
    exec_div_prepare_u64 hframe hstackEq
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 ≤ 4096 := by omega
  by_cases hb : b.toNat = 0
  · left
    refine ⟨hb, ?_⟩
    have hbzero : b = 0#64 := by
      apply BitVec.eq_of_toNat_eq
      simp [hb]
    have hdivNone : stepBytes (divR rcx) m3 = none := by
      rw [stepBytes_divR]
      simp [hrcx3, hb]
    have hload4 : execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx] m = none := by
      have h := execSeq_snoc_none (chunks := [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), movImm64 rdx 0]) (bs := divR rcx)
        (m := m) (m' := m3) hload3 hdivNone
      simpa using h
    have hfull := execSeq_append_none (xs := [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx])
      (ys := [movRR rax rdx, storeSlot (stack.length - 2) rax]) (m := m) hload4
    simpa using hfull
  · right
    refine ⟨hb, ?_⟩
    have hdivisor : (getReg m3.regs rcx).toNat ≠ 0 := by
      simp [hrcx3, hb]
    have hqle : a.toNat / b.toNat ≤ a.toNat := Nat.div_le_self _ _
    have hqlt : a.toNat / b.toNat < 18446744073709551616 := by
      have := a.isLt; omega
    let m4 : Machine := { m3 with
      regs := setReg (setReg m3.regs rax
        (BitVec.ofNat 64 (a.toNat / b.toNat))) rdx
        (BitVec.ofNat 64 (a.toNat % b.toNat)),
      rip := m3.rip + 3 }
    have hdivstep : stepBytes (divR rcx) m3 = some m4 := by
      rw [stepBytes_divR]
      have hnum : (getReg m3.regs rdx).toNat * 18446744073709551616 +
          (getReg m3.regs rax).toNat = a.toNat := by
        simp [hrdx3, hrax3]
      have hqeq : a.toNat / b.toNat = a.toNat / (getReg m3.regs rcx).toNat := by
        simp [hrcx3]
      have hreq : a.toNat % b.toNat = a.toNat % (getReg m3.regs rcx).toNat := by
        simp [hrcx3]
      have hqlt2 : a.toNat / (getReg m3.regs rcx).toNat <
          18446744073709551616 := by
        rw [← hqeq]; exact hqlt
      have hqnot : ¬ (a.toNat / (getReg m3.regs rcx).toNat ≥
          18446744073709551616) := by omega
      simp [m4, hdivisor, hnum, hqeq, hreq, hqlt2, hqnot]
    have hload4 : execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx] m = some m4 := by
      have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), movImm64 rdx 0]) (bs := divR rcx)
        (m := m) (m' := m3) (m'' := m4) hload3 hdivstep
      simpa using h
    have hrbx4 : getReg m4.regs arenaReg = arenaRegBits := by
      simp [m4, arenaReg, hrbx3, getReg_setReg_apply]
    have hrsp4 : getReg m4.regs rsp = BitVec.ofNat 64 sp := by
      simp [m4, hrsp3, getReg_setReg_apply]
    have hrax4 : getReg m4.regs rax = BitVec.ofNat 64 (a.toNat / b.toNat) := by
      simp [m4, getReg_setReg_apply]
    have hstepMov := stepBytes_movRR rax rdx m4
    let m5 : Machine := { m4 with
      regs := setReg m4.regs rax (getReg m4.regs rdx), rip := m4.rip + 3 }
    have hstepMov' : stepBytes (movRR rax rdx) m4 = some m5 := by
      simpa [m5] using hstepMov
    have hrdx4 : getReg m4.regs rdx = BitVec.ofNat 64 (a.toNat % b.toNat) := by
      simp [m4, getReg_setReg_apply]
    have hrax5 : getReg m5.regs rax = BitVec.ofNat 64 (a.toNat % b.toNat) := by
      simp [m5, hrdx4, getReg_setReg_apply]
    have hrbx4' : getReg m4.regs rbx = arenaRegBits := by
      simpa [arenaReg] using hrbx4
    have hrbx5 : getReg m5.regs arenaReg = arenaRegBits := by
      simp [m5, arenaReg, getReg_setReg_apply, hrbx4']
    have hrsp5 : getReg m5.regs rsp = BitVec.ofNat 64 sp := by
      simp [m5, getReg_setReg_apply, hrsp4]
    have hload5 : execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx,
        movRR rax rdx] m = some m5 := by
      have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx])
        (bs := movRR rax rdx) (m := m) (m' := m4) (m'' := m5) hload4 hstepMov'
      simpa using h
    have hstepStore := step_storeSlot (stack.length - 2) rax m5 hrbx5 hd
    let m6 : Machine := { m5 with
      mem := write64 m5.mem (slotAddr (stack.length - 2)) (getReg m5.regs rax),
      rip := m5.rip + 7 }
    have hstepStore' : stepBytes (storeSlot (stack.length - 2) rax) m5 = some m6 := by
      simpa [m6] using hstepStore
    have hexec : execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx,
        movRR rax rdx, storeSlot (stack.length - 2) rax] m = some m6 := by
      have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), movImm64 rdx 0, divR rcx,
          movRR rax rdx]) (bs := storeSlot (stack.length - 2) rax)
        (m := m) (m' := m5) (m'' := m6) hload5 hstepStore'
      simpa using h
    have hmem6 : m6.mem = write64 m.mem
        (slotAddr ((Val.u64 b :: Val.u64 a :: rest).length - 2))
        (valBits (.u64 (BitVec.ofNat 64 (a.toNat % b.toNat)))) := by
      have hlenEq : (Val.u64 b :: Val.u64 a :: rest).length = stack.length := by
        rw [hstackEq]
      rw [hlenEq]
      simp [m6, m5, hmem3, hrax5, valBits]
    have hrbx6 : getReg m6.regs arenaReg = arenaRegBits := by simpa [m6] using hrbx5
    have hrsp6 : getReg m6.regs rsp = BitVec.ofNat 64 sp := by simpa [m6] using hrsp5
    have hrip6 : m6.rip = codeBase + (codeOff + 37) := by
      have hrip0 := frame_hrip hframe
      simp only [m6, m5, m4, hrip3]
      rw [hrip0]; omega
    refine ⟨m6, hexec, ?_⟩
    have hfr := frame_binary_finish (P := P) (codeBase := codeBase)
      (codeOff := codeOff) (newOff := codeOff + 37)
      (m0 := m) (m2 := m6) (b := .u64 b) (a := .u64 a)
      (res := .u64 (BitVec.ofNat 64 (a.toNat % b.toNat))) (rest := rest)
      (by simpa [hstackEq] using hframe) hmem6 hrbx6 hrsp6 hrip6
    simpa [hlen] using hfr

theorem fitsSigned64_min_neg1 :
    fitsSigned64 (intTruncDiv (-9223372036854775808) (-1)) = false := by
  decide

/-- Prepare `cqo` then load divisor/top and dividend/second operand. -/
theorem exec_div_prepare_i64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest) :
    ∃ m3, execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), cqo] m = some m3 ∧
      m3.mem = m.mem ∧ m3.rip = m.rip + 16 ∧
      getReg m3.regs rax = a ∧ getReg m3.regs rcx = b ∧
      getReg m3.regs rdx =
        (if signBit a then BitVec.ofNat 64 18446744073709551615 else 0#64) ∧
      getReg m3.regs rbx = arenaRegBits ∧
      getReg m3.regs rsp = BitVec.ofNat 64 sp := by
  rcases exec_load_two hframe hstackEq with
    ⟨m2, hload, hmem2, hrip2, hrax2, hrcx2, hrbx2, hrsp2, hfl2, hsys2⟩
  have hrax2' : getReg m2.regs rax = a := by simpa [valBits] using hrax2
  have hrcx2' : getReg m2.regs rcx = b := by simpa [valBits] using hrcx2
  have hrbx2' : getReg m2.regs rbx = arenaRegBits := by simpa [arenaReg] using hrbx2
  let cqoVal : U64 :=
    if signBit (getReg m2.regs rax) then
      BitVec.ofNat 64 18446744073709551615 else 0#64
  let m3 : Machine := { m2 with
    regs := setReg m2.regs rdx cqoVal,
    rip := m2.rip + 2 }
  have hstep := stepBytes_cqo m2
  have hstep' : stepBytes cqo m2 = some m3 := by
    simpa [m3, cqoVal] using hstep
  have hload3 : execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1), cqo] m = some m3 := by
    have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1)]) (bs := cqo)
      (m := m) (m' := m2) (m'' := m3) hload hstep'
    simpa using h
  have hrdx3 : getReg m3.regs rdx =
      (if signBit a then BitVec.ofNat 64 18446744073709551615 else 0#64) := by
    have hset : getReg m3.regs rdx = cqoVal := by
      simp [m3, getReg_setReg_same]
    rw [hset]
    simp [cqoVal, hrax2']
  refine ⟨m3, hload3, ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · simpa [m3] using hmem2
  · simp [m3, hrip2]
  · simp [m3, hrax2', getReg_setReg_apply]
  · simp [m3, hrcx2', getReg_setReg_apply]
  · exact hrdx3
  · simp [m3, hrbx2', getReg_setReg_apply]
  · simp [m3, hrsp2, getReg_setReg_apply]


theorem min_neg1_fits_false :
    fitsSigned64
      (intTruncDiv
        (BitVec.ofNat 64 9223372036854775808 : U64).toInt
        (BitVec.ofNat 64 18446744073709551615 : U64).toInt) = false := by
  have h1 : (BitVec.ofNat 64 9223372036854775808 : U64).toInt =
      -9223372036854775808 := by decide
  have h2 : (BitVec.ofNat 64 18446744073709551615 : U64).toInt = -1 := by decide
  rw [h1, h2]
  exact fitsSigned64_min_neg1

theorem lower_div_i64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest) :
    ((b.toNat = 0 ∨
      (a = BitVec.ofNat 64 9223372036854775808 ∧
        b = BitVec.ofNat 64 18446744073709551615) ∨
      fitsSigned64 (intTruncDiv a.toInt b.toInt) = false) ∧
      execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1),
        cqo, idivR rcx, storeSlot (stack.length - 2) rax] m = none) ∨
    ((b.toNat ≠ 0 ∧
      ¬ (a = BitVec.ofNat 64 9223372036854775808 ∧
        b = BitVec.ofNat 64 18446744073709551615) ∧
      fitsSigned64 (intTruncDiv a.toInt b.toInt) = true) ∧
      ∃ m', execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), cqo, idivR rcx,
          storeSlot (stack.length - 2) rax] m = some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .div .i64)).length)
          sp m' (.i64 (BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt)) :: rest)
          locals globals) := by
  have hbytes : lowerInstr 0 stack.length (.binary .div .i64) =
      loadSlot rax (stack.length - 2) ++ loadSlot rcx (stack.length - 1) ++
        cqo ++ idivR rcx ++ storeSlot (stack.length - 2) rax := by
    simp [lowerInstr]
  have hlen : (lowerInstr 0 stack.length (.binary .div .i64)).length = 26 := by
    rw [hbytes]
    simp only [List.length_append]
    rw [show (loadSlot rax (stack.length - 2)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 2))]
    rw [show (loadSlot rcx (stack.length - 1)).length = 7 from
      movLoadMem_length rcx arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeSlot (stack.length - 2) rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp (stack.length - 2))]
    rw [cqo_length, idivR_length]
  obtain ⟨m3, hload3, hmem3, hrip3, hrax3, hrcx3, hrdx3, hrbx3, hrsp3⟩ :=
    exec_div_prepare_i64 hframe hstackEq
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 ≤ 4096 := by omega
  have hdividend : signed128 (getReg m3.regs rdx) (getReg m3.regs rax) =
      a.toInt := by
    rw [hrdx3, hrax3]
    exact signed128_cqo a
  have hrcxint : (getReg m3.regs rcx).toInt = b.toInt := by rw [hrcx3]
  by_cases hb : b.toNat = 0
  · left
    refine ⟨Or.inl hb, ?_⟩
    have hdiv0 : (getReg m3.regs rcx).toInt = 0 := by
      rw [hrcxint]
      exact (toInt_eq_zero_iff b).mpr hb
    have hidivnone : stepBytes (idivR rcx) m3 = none := by
      rw [stepBytes_idivR]
      simp [hdiv0]
    have hload4 : execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), cqo, idivR rcx] m = none := by
      have h := execSeq_snoc_none (chunks := [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), cqo]) (bs := idivR rcx)
        (m := m) (m' := m3) hload3 hidivnone
      simpa using h
    have hfull := execSeq_append_none (xs := [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), cqo, idivR rcx])
      (ys := [storeSlot (stack.length - 2) rax]) (m := m) hload4
    simpa using hfull
  · by_cases hfit : fitsSigned64 (intTruncDiv a.toInt b.toInt) = true
    · right
      have hnotmin : ¬ (a = BitVec.ofNat 64 9223372036854775808 ∧
          b = BitVec.ofNat 64 18446744073709551615) := by
        intro hcon
        rcases hcon with ⟨ha, hbm⟩
        have hf : fitsSigned64 (intTruncDiv a.toInt b.toInt) = false := by
          rw [ha, hbm]
          exact min_neg1_fits_false
        rw [hf] at hfit
        cases hfit
      refine ⟨⟨hb, hnotmin, hfit⟩, ?_⟩
      let q := intTruncDiv a.toInt b.toInt
      let rem := intTruncRem a.toInt b.toInt
      have hdivne : (getReg m3.regs rcx).toInt ≠ 0 := by
        rw [hrcxint]
        intro hz
        exact hb ((toInt_eq_zero_iff b).mp hz)
      have hdivneb : b.toInt ≠ 0 := by
        intro hz; exact hb ((toInt_eq_zero_iff b).mp hz)
      let m4 : Machine := { m3 with
        regs := setReg (setReg m3.regs rax (BitVec.ofInt 64 q))
          rdx (BitVec.ofInt 64 rem),
        rip := m3.rip + 3 }
      have hidivstep : stepBytes (idivR rcx) m3 = some m4 := by
        have hdq : intTruncDiv (signed128 (getReg m3.regs rdx)
            (getReg m3.regs rax)) (getReg m3.regs rcx).toInt =
            intTruncDiv a.toInt b.toInt := by
          rw [hdividend, hrcxint]
        have hrm : intTruncRem (signed128 (getReg m3.regs rdx)
            (getReg m3.regs rax)) (getReg m3.regs rcx).toInt =
            intTruncRem a.toInt b.toInt := by
          rw [hdividend, hrcxint]
        simp [stepBytes_idivR, hdivne, hdivneb, hdividend, hrcxint, hfit, hdq, hrm, m4, q, rem]
      have hload4 : execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), cqo, idivR rcx] m = some m4 := by
        have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
            loadSlot rcx (stack.length - 1), cqo]) (bs := idivR rcx)
          (m := m) (m' := m3) (m'' := m4) hload3 hidivstep
        simpa using h
      have hrbx4 : getReg m4.regs arenaReg = arenaRegBits := by
        simp [m4, arenaReg, hrbx3, getReg_setReg_apply]
      have hrsp4 : getReg m4.regs rsp = BitVec.ofNat 64 sp := by
        simp [m4, hrsp3, getReg_setReg_apply]
      have hrax4 : getReg m4.regs rax = BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt) := by
        simp [m4, getReg_setReg_apply, q]
      have hmem4 : m4.mem = m.mem := by simp only [m4, hmem3]
      have hstepStore := step_storeSlot (stack.length - 2) rax m4 hrbx4 hd
      let m5 : Machine := { m4 with
        mem := write64 m4.mem (slotAddr (stack.length - 2)) (getReg m4.regs rax),
        rip := m4.rip + 7 }
      have hstepStore' : stepBytes (storeSlot (stack.length - 2) rax) m4 = some m5 := by
        simpa [m5] using hstepStore
      have hexec : execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), cqo, idivR rcx,
          storeSlot (stack.length - 2) rax] m = some m5 := by
        have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
            loadSlot rcx (stack.length - 1), cqo, idivR rcx])
          (bs := storeSlot (stack.length - 2) rax) (m := m) (m' := m4) (m'' := m5)
          hload4 hstepStore'
        simpa using h
      have hmem5 : m5.mem = write64 m.mem
          (slotAddr ((Val.i64 b :: Val.i64 a :: rest).length - 2))
          (valBits (.i64 (BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt)))) := by
        have hlenEq : (Val.i64 b :: Val.i64 a :: rest).length = stack.length := by
          rw [hstackEq]
        rw [hlenEq]
        have hm5 : m5.mem = write64 m.mem (slotAddr (stack.length - 2))
            (getReg m4.regs rax) := by
          change write64 m4.mem (slotAddr (stack.length - 2)) (getReg m4.regs rax) = _
          rw [hmem4]
        rw [hm5, hrax4]
        rfl
      have hrbx5 : getReg m5.regs arenaReg = arenaRegBits := by simpa [m5] using hrbx4
      have hrsp5 : getReg m5.regs rsp = BitVec.ofNat 64 sp := by simpa [m5] using hrsp4
      have hrip5 : m5.rip = codeBase + (codeOff + 26) := by
        have hrip0 := frame_hrip hframe
        simp only [m5, m4, hrip3]
        rw [hrip0]; omega
      refine ⟨m5, hexec, ?_⟩
      have hfr := frame_binary_finish (P := P) (codeBase := codeBase)
        (codeOff := codeOff) (newOff := codeOff + 26)
        (m0 := m) (m2 := m5) (b := .i64 b) (a := .i64 a)
        (res := .i64 (BitVec.ofInt 64 (intTruncDiv a.toInt b.toInt)))
        (rest := rest)
        (by simpa [hstackEq] using hframe) hmem5 hrbx5 hrsp5 hrip5
      simpa [hlen] using hfr
    · left
      have hfitf : fitsSigned64 (intTruncDiv a.toInt b.toInt) = false := by
        cases h : fitsSigned64 (intTruncDiv a.toInt b.toInt) <;> simp_all
      refine ⟨Or.inr (Or.inr hfitf), ?_⟩
      have hdivne : (getReg m3.regs rcx).toInt ≠ 0 := by
        rw [hrcxint]
        intro hz
        exact hb ((toInt_eq_zero_iff b).mp hz)
      have hdivneb : b.toInt ≠ 0 := by
        intro hz; exact hb ((toInt_eq_zero_iff b).mp hz)
      have hidivnone : stepBytes (idivR rcx) m3 = none := by
        simp [stepBytes_idivR, hdivne, hdivneb, hdividend, hrcxint, hfitf]
      have hload4 : execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), cqo, idivR rcx] m = none := by
        have h := execSeq_snoc_none (chunks := [loadSlot rax (stack.length - 2),
            loadSlot rcx (stack.length - 1), cqo]) (bs := idivR rcx)
          (m := m) (m' := m3) hload3 hidivnone
        simpa using h
      have hfull := execSeq_append_none (xs := [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), cqo, idivR rcx])
        (ys := [storeSlot (stack.length - 2) rax]) (m := m) hload4
      simpa using hfull


/-! ## Control-flow and stack bookkeeping -/


theorem lower_mod_i64
    {P codeBase codeOff sp m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest) :
    ((b.toNat = 0 ∨
      (a = BitVec.ofNat 64 9223372036854775808 ∧
        b = BitVec.ofNat 64 18446744073709551615) ∨
      fitsSigned64 (intTruncDiv a.toInt b.toInt) = false) ∧
      execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1),
        cqo, idivR rcx, movRR rax rdx, storeSlot (stack.length - 2) rax] m = none) ∨
    ((b.toNat ≠ 0 ∧
      ¬ (a = BitVec.ofNat 64 9223372036854775808 ∧
        b = BitVec.ofNat 64 18446744073709551615) ∧
      fitsSigned64 (intTruncDiv a.toInt b.toInt) = true) ∧
      ∃ m', execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), cqo, idivR rcx, movRR rax rdx,
          storeSlot (stack.length - 2) rax] m = some m' ∧
        FrameRelated P codeBase
          (codeOff + (lowerInstr 0 stack.length (.binary .mod .i64)).length)
          sp m' (.i64 (BitVec.ofInt 64 (intTruncRem a.toInt b.toInt)) :: rest)
          locals globals) := by
  have hbytes : lowerInstr 0 stack.length (.binary .mod .i64) =
      loadSlot rax (stack.length - 2) ++ loadSlot rcx (stack.length - 1) ++
        cqo ++ idivR rcx ++ movRR rax rdx ++ storeSlot (stack.length - 2) rax := by
    simp [lowerInstr]
  have hlen : (lowerInstr 0 stack.length (.binary .mod .i64)).length = 29 := by
    rw [hbytes]
    simp only [List.length_append]
    rw [show (loadSlot rax (stack.length - 2)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 2))]
    rw [show (loadSlot rcx (stack.length - 1)).length = 7 from
      movLoadMem_length rcx arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeSlot (stack.length - 2) rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp (stack.length - 2))]
    rw [cqo_length, idivR_length, movRR_length]
  obtain ⟨m3, hload3, hmem3, hrip3, hrax3, hrcx3, hrdx3, hrbx3, hrsp3⟩ :=
    exec_div_prepare_i64 hframe hstackEq
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 ≤ 4096 := by omega
  have hdividend : signed128 (getReg m3.regs rdx) (getReg m3.regs rax) =
      a.toInt := by
    rw [hrdx3, hrax3]
    exact signed128_cqo a
  have hrcxint : (getReg m3.regs rcx).toInt = b.toInt := by rw [hrcx3]
  by_cases hb : b.toNat = 0
  · left
    refine ⟨Or.inl hb, ?_⟩
    have hdiv0 : (getReg m3.regs rcx).toInt = 0 := by
      rw [hrcxint]
      exact (toInt_eq_zero_iff b).mpr hb
    have hidivnone : stepBytes (idivR rcx) m3 = none := by
      rw [stepBytes_idivR]
      simp [hdiv0]
    have hload4 : execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), cqo, idivR rcx] m = none := by
      have h := execSeq_snoc_none (chunks := [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), cqo]) (bs := idivR rcx)
        (m := m) (m' := m3) hload3 hidivnone
      simpa using h
    have hfull := execSeq_append_none (xs := [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), cqo, idivR rcx])
      (ys := [movRR rax rdx, storeSlot (stack.length - 2) rax]) (m := m) hload4
    simpa using hfull
  · by_cases hfit : fitsSigned64 (intTruncDiv a.toInt b.toInt) = true
    · right
      have hnotmin : ¬ (a = BitVec.ofNat 64 9223372036854775808 ∧
          b = BitVec.ofNat 64 18446744073709551615) := by
        intro hcon
        rcases hcon with ⟨ha, hbm⟩
        have hf : fitsSigned64 (intTruncDiv a.toInt b.toInt) = false := by
          rw [ha, hbm]
          exact min_neg1_fits_false
        rw [hf] at hfit
        cases hfit
      refine ⟨⟨hb, hnotmin, hfit⟩, ?_⟩
      let q := intTruncDiv a.toInt b.toInt
      let rem := intTruncRem a.toInt b.toInt
      have hdivne : (getReg m3.regs rcx).toInt ≠ 0 := by
        rw [hrcxint]
        intro hz
        exact hb ((toInt_eq_zero_iff b).mp hz)
      have hdivneb : b.toInt ≠ 0 := by
        intro hz; exact hb ((toInt_eq_zero_iff b).mp hz)
      let m4 : Machine := { m3 with
        regs := setReg (setReg m3.regs rax (BitVec.ofInt 64 q))
          rdx (BitVec.ofInt 64 rem),
        rip := m3.rip + 3 }
      have hidivstep : stepBytes (idivR rcx) m3 = some m4 := by
        have hdq : intTruncDiv (signed128 (getReg m3.regs rdx)
            (getReg m3.regs rax)) (getReg m3.regs rcx).toInt =
            intTruncDiv a.toInt b.toInt := by
          rw [hdividend, hrcxint]
        have hrm : intTruncRem (signed128 (getReg m3.regs rdx)
            (getReg m3.regs rax)) (getReg m3.regs rcx).toInt =
            intTruncRem a.toInt b.toInt := by
          rw [hdividend, hrcxint]
        simp [stepBytes_idivR, hdivne, hdivneb, hdividend, hrcxint, hfit, hdq, hrm, m4, q, rem]
      have hload4 : execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), cqo, idivR rcx] m = some m4 := by
        have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
            loadSlot rcx (stack.length - 1), cqo]) (bs := idivR rcx)
          (m := m) (m' := m3) (m'' := m4) hload3 hidivstep
        simpa using h
      have hrbx4 : getReg m4.regs arenaReg = arenaRegBits := by
        simp [m4, arenaReg, hrbx3, getReg_setReg_apply]
      have hrsp4 : getReg m4.regs rsp = BitVec.ofNat 64 sp := by
        simp [m4, hrsp3, getReg_setReg_apply]
      have hrdx4 : getReg m4.regs rdx =
          BitVec.ofInt 64 (intTruncRem a.toInt b.toInt) := by
        simp [m4, getReg_setReg_apply, rem]
      have hstepMov := stepBytes_movRR rax rdx m4
      let m5 : Machine := { m4 with
        regs := setReg m4.regs rax (getReg m4.regs rdx), rip := m4.rip + 3 }
      have hstepMov' : stepBytes (movRR rax rdx) m4 = some m5 := by
        simpa [m5] using hstepMov
      have hrax5 : getReg m5.regs rax =
          BitVec.ofInt 64 (intTruncRem a.toInt b.toInt) := by
        simp [m5, hrdx4, getReg_setReg_apply]
      have hrbx5 : getReg m5.regs arenaReg = arenaRegBits := by
        have hrbx4' : getReg m4.regs rbx = arenaRegBits := by
          simpa [arenaReg] using hrbx4
        simp [m5, arenaReg, getReg_setReg_apply, hrbx4']
      have hrsp5 : getReg m5.regs rsp = BitVec.ofNat 64 sp := by
        simp [m5, getReg_setReg_apply, hrsp4]
      have hload5 : execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), cqo, idivR rcx,
          movRR rax rdx] m = some m5 := by
        have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
            loadSlot rcx (stack.length - 1), cqo, idivR rcx])
          (bs := movRR rax rdx) (m := m) (m' := m4) (m'' := m5) hload4 hstepMov'
        simpa using h
      have hstepStore := step_storeSlot (stack.length - 2) rax m5 hrbx5 hd
      let m6 : Machine := { m5 with
        mem := write64 m5.mem (slotAddr (stack.length - 2)) (getReg m5.regs rax),
        rip := m5.rip + 7 }
      have hstepStore' : stepBytes (storeSlot (stack.length - 2) rax) m5 = some m6 := by
        simpa [m6] using hstepStore
      have hexec : execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), cqo, idivR rcx,
          movRR rax rdx, storeSlot (stack.length - 2) rax] m = some m6 := by
        have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
            loadSlot rcx (stack.length - 1), cqo, idivR rcx,
            movRR rax rdx]) (bs := storeSlot (stack.length - 2) rax)
          (m := m) (m' := m5) (m'' := m6) hload5 hstepStore'
        simpa using h
      have hmem6 : m6.mem = write64 m.mem
          (slotAddr ((Val.i64 b :: Val.i64 a :: rest).length - 2))
          (valBits (.i64 (BitVec.ofInt 64 (intTruncRem a.toInt b.toInt)))) := by
        have hlenEq : (Val.i64 b :: Val.i64 a :: rest).length = stack.length := by
          rw [hstackEq]
        rw [hlenEq]
        simp [m6, m5, hmem3, hrax5, valBits]
      have hrbx6 : getReg m6.regs arenaReg = arenaRegBits := by simpa [m6] using hrbx5
      have hrsp6 : getReg m6.regs rsp = BitVec.ofNat 64 sp := by simpa [m6] using hrsp5
      have hrip6 : m6.rip = codeBase + (codeOff + 29) := by
        have hrip0 := frame_hrip hframe
        simp only [m6, m5, m4, hrip3]
        rw [hrip0]; omega
      refine ⟨m6, hexec, ?_⟩
      have hfr := frame_binary_finish (P := P) (codeBase := codeBase)
        (codeOff := codeOff) (newOff := codeOff + 29)
        (m0 := m) (m2 := m6) (b := .i64 b) (a := .i64 a)
        (res := .i64 (BitVec.ofInt 64 (intTruncRem a.toInt b.toInt)))
        (rest := rest)
        (by simpa [hstackEq] using hframe) hmem6 hrbx6 hrsp6 hrip6
      simpa [hlen] using hfr
    · left
      have hfitf : fitsSigned64 (intTruncDiv a.toInt b.toInt) = false := by
        cases h : fitsSigned64 (intTruncDiv a.toInt b.toInt) <;> simp_all
      refine ⟨Or.inr (Or.inr hfitf), ?_⟩
      have hdivne : (getReg m3.regs rcx).toInt ≠ 0 := by
        rw [hrcxint]
        intro hz
        exact hb ((toInt_eq_zero_iff b).mp hz)
      have hdivneb : b.toInt ≠ 0 := by
        intro hz; exact hb ((toInt_eq_zero_iff b).mp hz)
      have hidivnone : stepBytes (idivR rcx) m3 = none := by
        simp [stepBytes_idivR, hdivne, hdivneb, hdividend, hrcxint, hfitf]
      have hload4 : execSeq [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), cqo, idivR rcx] m = none := by
        have h := execSeq_snoc_none (chunks := [loadSlot rax (stack.length - 2),
            loadSlot rcx (stack.length - 1), cqo]) (bs := idivR rcx)
          (m := m) (m' := m3) hload3 hidivnone
        simpa using h
      have hfull := execSeq_append_none (xs := [loadSlot rax (stack.length - 2),
          loadSlot rcx (stack.length - 1), cqo, idivR rcx])
        (ys := [movRR rax rdx, storeSlot (stack.length - 2) rax]) (m := m) hload4
      simpa using hfull


/-! ## Control-flow and stack bookkeeping -/

theorem lower_nop
    {P codeBase codeOff sp m stack locals globals}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals) :
    ∃ m', execSeq [movRR rax rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length .nop).length)
        sp m' stack locals globals := by
  have hbytes : lowerInstr 0 stack.length .nop = movRR rax rax := rfl
  have hlen : (lowerInstr 0 stack.length .nop).length = 3 := by
    rw [hbytes]; exact movRR_length rax rax
  have hstep := stepBytes_movRR rax rax m
  let m' : Machine := { m with
    regs := setReg m.regs rax (getReg m.regs rax), rip := m.rip + 3 }
  have hstep' : stepBytes (movRR rax rax) m = some m' := by simpa [m'] using hstep
  have hexec : execSeq [movRR rax rax] m = some m' := by
    simp [execSeq, hstep']
  refine ⟨m', by simpa [hbytes] using hexec, ?_⟩
  rcases hframe with ⟨hrbx, hrsp, hrip, hloc, hglob, hstack, hllen, hgllen, hslen⟩
  have hrbx' : getReg m'.regs rbx = arenaRegBits := by
    simp [m', getReg_setReg_apply, arenaReg, hrbx]
  have hrsp' : getReg m'.regs rsp = BitVec.ofNat 64 sp := by
    simp [m', getReg_setReg_apply, hrsp]
  have hrip' : m'.rip = codeBase + (codeOff + (lowerInstr 0 stack.length .nop).length) := by
    rw [hlen]; simp [m', hrip]; omega
  exact ⟨hrbx', hrsp', hrip', hloc, hglob, hstack, hllen, hgllen, hslen⟩

theorem lower_label
    {P codeBase codeOff sp m stack locals globals id}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals) :
    ∃ m', execSeq [movRR rax rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.label id)).length)
        sp m' stack locals globals := by
  have hbytes : lowerInstr 0 stack.length (.label id) = movRR rax rax := rfl
  have hlen : (lowerInstr 0 stack.length (.label id)).length = 3 := by
    rw [hbytes]; exact movRR_length rax rax
  have hstep := stepBytes_movRR rax rax m
  let m' : Machine := { m with
    regs := setReg m.regs rax (getReg m.regs rax), rip := m.rip + 3 }
  have hstep' : stepBytes (movRR rax rax) m = some m' := by simpa [m'] using hstep
  have hexec : execSeq [movRR rax rax] m = some m' := by
    simp [execSeq, hstep']
  refine ⟨m', by simpa [hbytes] using hexec, ?_⟩
  rcases hframe with ⟨hrbx, hrsp, hrip, hloc, hglob, hstack, hllen, hgllen, hslen⟩
  have hrbx' : getReg m'.regs rbx = arenaRegBits := by
    simp [m', getReg_setReg_apply, arenaReg, hrbx]
  have hrsp' : getReg m'.regs rsp = BitVec.ofNat 64 sp := by
    simp [m', getReg_setReg_apply, hrsp]
  have hrip' : m'.rip = codeBase +
      (codeOff + (lowerInstr 0 stack.length (.label id)).length) := by
    rw [hlen]; simp [m', hrip]; omega
  exact ⟨hrbx', hrsp', hrip', hloc, hglob, hstack, hllen, hgllen, hslen⟩

theorem lower_pop
    {P codeBase codeOff sp m stack locals globals v rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = v :: rest) :
    ∃ m', execSeq [movRR rax rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length .pop).length)
        sp m' rest locals globals := by
  have hbytes : lowerInstr 0 stack.length .pop = movRR rax rax := rfl
  have hlen : (lowerInstr 0 stack.length .pop).length = 3 := by
    rw [hbytes]; exact movRR_length rax rax
  have hstep := stepBytes_movRR rax rax m
  let m' : Machine := { m with
    regs := setReg m.regs rax (getReg m.regs rax), rip := m.rip + 3 }
  have hstep' : stepBytes (movRR rax rax) m = some m' := by simpa [m'] using hstep
  have hexec : execSeq [movRR rax rax] m = some m' := by
    simp [execSeq, hstep']
  rcases hframe with ⟨hrbx, hrsp, hrip, hloc, hglob, hstack, hllen, hgllen, hslen⟩
  have hstackRest : StackOn m.mem rest := by
    have := StackOn.tail (mem := m.mem) (v := v) (rest := rest)
      (by simpa [hstackEq] using hstack)
    exact this
  have hrestLen : rest.length ≤ 4096 := by
    have : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
    omega
  have hrbx' : getReg m'.regs rbx = arenaRegBits := by
    simp [m', getReg_setReg_apply, arenaReg, hrbx]
  have hrsp' : getReg m'.regs rsp = BitVec.ofNat 64 sp := by
    simp [m', getReg_setReg_apply, hrsp]
  have hrip' : m'.rip = codeBase + (codeOff + (lowerInstr 0 stack.length .pop).length) := by
    rw [hlen]; simp [m', hrip]; omega
  refine ⟨m', by simpa [hbytes] using hexec, ?_⟩
  exact ⟨hrbx', hrsp', hrip', hloc, hglob, hstackRest, hllen, hgllen, hrestLen⟩

theorem lower_jmp
    {P codeBase codeOff sp m stack locals globals}
    {disp targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (htarget : branchTarget m.rip 5 disp = codeBase + targetOff) :
    ∃ m', execSeq [jmpRel32 disp] m = some m' ∧
      FrameRelated P codeBase targetOff sp m' stack locals globals := by
  have hstep := stepBytes_jmpRel32 disp m
  let m' : Machine := { m with rip := branchTarget m.rip 5 (disp % 4294967296) }
  have hstep' : stepBytes (jmpRel32 disp) m = some m' := by simpa [m'] using hstep
  have hexec : execSeq [jmpRel32 disp] m = some m' := by simp [execSeq, hstep']
  rcases hframe with ⟨hrbx, hrsp, hrip, hloc, hglob, hstack, hllen, hgllen, hslen⟩
  refine ⟨m', by simpa [lowerInstr] using hexec, ?_⟩
  have hbt : branchTarget m.rip 5 (disp % 4294967296) = branchTarget m.rip 5 disp := by
    simp [branchTarget, rel32OffsetNat]
  refine ⟨hrbx, hrsp, ?_, hloc, hglob, hstack, hllen, hgllen, hslen⟩
  simp only [m', hbt, htarget]



theorem branchTarget_mod32 (rip len disp : Nat) :
    branchTarget rip len (disp % 4294967296) = branchTarget rip len disp := by
  unfold branchTarget rel32OffsetNat
  rw [Nat.mod_mod]

theorem evalCond_je_bool_bits (b : Bool) :
    evalCond .je (subFlags (if b then 1#64 else 0#64) 0
      ((if b then 1#64 else 0#64) - 0)) = !b := by
  cases b <;> decide

theorem evalCond_jne_bool_bits (b : Bool) :
    evalCond .jne (subFlags (if b then 1#64 else 0#64) 0
      ((if b then 1#64 else 0#64) - 0)) = b := by
  cases b <;> decide

/-- Prepare a boolean branch condition: load the condition, compare it with 0. -/
theorem exec_branch_bool_prepare
    {P codeBase codeOff sp m stack locals globals b rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .bool b :: rest) :
    ∃ m3, execSeq [loadSlot rax (stack.length - 1), movImm64 rcx 0,
        aluRR .cmp rax rcx] m = some m3 ∧
      m3.mem = m.mem ∧ m3.rip = m.rip + 20 ∧
      getReg m3.regs rbx = arenaRegBits ∧
      getReg m3.regs rsp = BitVec.ofNat 64 sp ∧
      evalCond .je m3.flags = !b ∧ evalCond .jne m3.flags = b := by
  have hslen := frame_hstackLen hframe
  have hlenPos : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
  have hd : stack.length - 1 ≤ 4096 := by omega
  have hstep1 := step_loadSlot rax (stack.length - 1) m (frame_hrbx hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) =
      (if b then 1#64 else 0#64) := by
    have hx : stack[0]? = some (.bool b) := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 (.bool b) hx
    simpa [valBits] using this
  let m1 : Machine := { m with
    regs := setReg m.regs rax (if b then 1#64 else 0#64), rip := m.rip + 7 }
  have hstep1' : stepBytes (loadSlot rax (stack.length - 1)) m = some m1 := by
    simpa [m1, hread] using hstep1
  have hrbx1 : getReg m1.regs arenaReg = BitVec.ofNat 64 arenaBase := by
    have hb := frame_hrbx_bits hframe
    simp [m1, arenaReg, getReg_setReg_apply, hb]
  have hbits0 : BitVec.ofNat 64 (0 % 18446744073709551616) = 0#64 := by decide
  let m2 : Machine := { m1 with
    regs := setReg m1.regs rcx (BitVec.ofNat 64 (0 % 18446744073709551616)),
    rip := m1.rip + 10 }
  have hstep2 : stepBytes (movImm64 rcx 0) m1 = some m2 := by
    have h := stepBytes_movImm64 rcx 0 m1
    simpa [m2] using h
  have hrax2 : getReg m2.regs rax = (if b then 1#64 else 0#64) := by
    simp [m2, m1, getReg_setReg_apply]
  have hrcx2 : getReg m2.regs rcx = 0#64 := by
    simp [m2, m1, hbits0, getReg_setReg_apply]
  let m3 : Machine := { m2 with
    regs := m2.regs
    flags := subFlags (getReg m2.regs rax) (getReg m2.regs rcx)
      (getReg m2.regs rax - getReg m2.regs rcx)
    rip := m2.rip + 3 }
  have hstep3 : stepBytes (aluRR .cmp rax rcx) m2 = some m3 := by
    have h := stepBytes_aluRR_addr .cmp rax rcx m2
    simpa [m3, aluEval] using h
  have hload : execSeq [loadSlot rax (stack.length - 1), movImm64 rcx 0,
      aluRR .cmp rax rcx] m = some m3 := by
    have h12 : execSeq [loadSlot rax (stack.length - 1), movImm64 rcx 0] m =
        some m2 := by
      have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 1)])
        (bs := movImm64 rcx 0) (m := m) (m' := m1) (m'' := m2)
        (by simp [execSeq, hstep1']) hstep2
      simpa using h
    have h123 := execSeq_snoc (chunks := [loadSlot rax (stack.length - 1),
        movImm64 rcx 0]) (bs := aluRR .cmp rax rcx) (m := m) (m' := m2) (m'' := m3)
      h12 hstep3
    simpa using h123
  have hflags : m3.flags = subFlags (if b then 1#64 else 0#64) 0
      ((if b then 1#64 else 0#64) - 0) := by
    simp [m3, hrax2, hrcx2]
  refine ⟨m3, hload, ?_, ?_, ?_, ?_, ?_, ?_⟩
  · simp [m3, m2, m1]
  · simp [m3, m2, m1, Nat.add_assoc]
  · have hb := frame_hrbx_bits hframe
    have hb2 : getReg m3.regs rbx = BitVec.ofNat 64 arenaBase := by
      simp [m3, m2, m1, getReg_setReg_apply, hb]
    simpa [arenaRegBits] using hb2
  · have hp := frame_hrsp hframe
    simp [m3, m2, m1, getReg_setReg_apply, hp]
  · rw [show m3.flags = subFlags (if b then 1#64 else 0#64) 0
        ((if b then 1#64 else 0#64) - 0) from hflags]
    exact evalCond_je_bool_bits b
  · rw [show m3.flags = subFlags (if b then 1#64 else 0#64) 0
        ((if b then 1#64 else 0#64) - 0) from hflags]
    exact evalCond_jne_bool_bits b

theorem lower_jz
    {P codeBase codeOff sp m stack locals globals b rest}
    {disp targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .bool b :: rest)
    (htarget : branchTarget (m.rip + 20) 6 disp = codeBase + targetOff) :
    ∃ m', execSeq [loadSlot rax (stack.length - 1), movImm64 rcx 0,
        aluRR .cmp rax rcx, jccRel32 .je disp] m = some m' ∧
      FrameRelated P codeBase (if b then codeOff + 26 else targetOff) sp m'
        rest locals globals := by
  obtain ⟨m3, hload, hmem3, hrip3, hrbx3, hrsp3, hje, _⟩ :=
    exec_branch_bool_prepare hframe hstackEq
  have hstepJcc := stepBytes_jccRel32 .je disp m3
  let m4 : Machine := { m3 with
    rip := if evalCond .je m3.flags then branchTarget m3.rip 6 (disp % 4294967296)
      else m3.rip + 6 }
  have hstepJcc' : stepBytes (jccRel32 .je disp) m3 = some m4 := by
    simpa [m4] using hstepJcc
  have hexec : execSeq [loadSlot rax (stack.length - 1), movImm64 rcx 0,
      aluRR .cmp rax rcx, jccRel32 .je disp] m = some m4 := by
    have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 1),
        movImm64 rcx 0, aluRR .cmp rax rcx]) (bs := jccRel32 .je disp)
      (m := m) (m' := m3) (m'' := m4) hload hstepJcc'
    simpa using h
  rcases hframe with ⟨hrbx, hrsp, hrip, hloc, hglob, hstack, hllen, hgllen, hslen⟩
  have hstackRest : StackOn m.mem rest := by
    have := StackOn.tail (mem := m.mem) (v := .bool b) (rest := rest)
      (by simpa [hstackEq] using hstack)
    exact this
  have hrestLen : rest.length ≤ 4096 := by
    have : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
    omega
  have hmem4 : m4.mem = m.mem := by simpa [m4] using hmem3
  have hrbx4 : getReg m4.regs arenaReg = arenaRegBits := by simpa [m4] using hrbx3
  have hrsp4 : getReg m4.regs rsp = BitVec.ofNat 64 sp := by simpa [m4] using hrsp3
  have hrip4 : m4.rip = codeBase + (if b then codeOff + 26 else targetOff) := by
    cases b with
    | true =>
        have hcond : evalCond .je m3.flags = false := by simpa using hje
        have hm4rip : m4.rip = m3.rip + 6 := by simp [m4, hcond]
        change m4.rip = codeBase + (codeOff + 26)
        rw [hm4rip, hrip3, hrip]
        omega
    | false =>
        have hcond : evalCond .je m3.flags = true := by simpa using hje
        have hm4rip : m4.rip = branchTarget m3.rip 6 (disp % 4294967296) := by
          simp [m4, hcond]
        change m4.rip = codeBase + targetOff
        rw [hm4rip, show m3.rip = m.rip + 20 from hrip3, branchTarget_mod32,
          htarget]
  refine ⟨m4, hexec, ?_⟩
  refine ⟨by simpa [arenaReg] using hrbx4, hrsp4, hrip4, ?_, ?_, ?_, hllen, hgllen, hrestLen⟩
  · rw [hmem4]; exact hloc
  · rw [hmem4]; exact hglob
  · rw [hmem4]; exact hstackRest

theorem lower_jnz
    {P codeBase codeOff sp m stack locals globals b rest}
    {disp targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .bool b :: rest)
    (htarget : branchTarget (m.rip + 20) 6 disp = codeBase + targetOff) :
    ∃ m', execSeq [loadSlot rax (stack.length - 1), movImm64 rcx 0,
        aluRR .cmp rax rcx, jccRel32 .jne disp] m = some m' ∧
      FrameRelated P codeBase (if b then targetOff else codeOff + 26) sp m'
        rest locals globals := by
  obtain ⟨m3, hload, hmem3, hrip3, hrbx3, hrsp3, _, hjnz⟩ :=
    exec_branch_bool_prepare hframe hstackEq
  have hstepJcc := stepBytes_jccRel32 .jne disp m3
  let m4 : Machine := { m3 with
    rip := if evalCond .jne m3.flags then branchTarget m3.rip 6 (disp % 4294967296)
      else m3.rip + 6 }
  have hstepJcc' : stepBytes (jccRel32 .jne disp) m3 = some m4 := by
    simpa [m4] using hstepJcc
  have hexec : execSeq [loadSlot rax (stack.length - 1), movImm64 rcx 0,
      aluRR .cmp rax rcx, jccRel32 .jne disp] m = some m4 := by
    have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 1),
        movImm64 rcx 0, aluRR .cmp rax rcx]) (bs := jccRel32 .jne disp)
      (m := m) (m' := m3) (m'' := m4) hload hstepJcc'
    simpa using h
  rcases hframe with ⟨hrbx, hrsp, hrip, hloc, hglob, hstack, hllen, hgllen, hslen⟩
  have hstackRest : StackOn m.mem rest := by
    have := StackOn.tail (mem := m.mem) (v := .bool b) (rest := rest)
      (by simpa [hstackEq] using hstack)
    exact this
  have hrestLen : rest.length ≤ 4096 := by
    have : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
    omega
  have hmem4 : m4.mem = m.mem := by simpa [m4] using hmem3
  have hrbx4 : getReg m4.regs arenaReg = arenaRegBits := by simpa [m4] using hrbx3
  have hrsp4 : getReg m4.regs rsp = BitVec.ofNat 64 sp := by simpa [m4] using hrsp3
  have hrip4 : m4.rip = codeBase + (if b then targetOff else codeOff + 26) := by
    cases b with
    | true =>
        have hcond : evalCond .jne m3.flags = true := by simpa using hjnz
        have hm4rip : m4.rip = branchTarget m3.rip 6 (disp % 4294967296) := by
          simp [m4, hcond]
        change m4.rip = codeBase + targetOff
        rw [hm4rip, show m3.rip = m.rip + 20 from hrip3, branchTarget_mod32,
          htarget]
    | false =>
        have hcond : evalCond .jne m3.flags = false := by simpa using hjnz
        have hm4rip : m4.rip = m3.rip + 6 := by simp [m4, hcond]
        change m4.rip = codeBase + (codeOff + 26)
        rw [hm4rip, hrip3, hrip]
        omega
  refine ⟨m4, hexec, ?_⟩
  refine ⟨by simpa [arenaReg] using hrbx4, hrsp4, hrip4, ?_, ?_, ?_, hllen, hgllen, hrestLen⟩
  · rw [hmem4]; exact hloc
  · rw [hmem4]; exact hglob
  · rw [hmem4]; exact hstackRest


/-- Generic comparison lowering for a supported scalar type.  The result
    boolean is the `setcc` condition evaluated on the `subFlags` of the two
    operand bit patterns. -/
theorem lower_cmp_bits
    {P codeBase codeOff sp m stack locals globals a b rest op ty cond}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = b :: a :: rest)
    (hbytes : lowerInstr 0 stack.length (.cmp op ty) =
      loadSlot rax (stack.length - 2) ++ loadSlot rcx (stack.length - 1) ++
        aluRR .cmp rax rcx ++ setccAL cond ++ movzxRaxAl ++
        storeSlot (stack.length - 2) rax) :
    ∃ m', execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), aluRR .cmp rax rcx,
        setccAL cond, movzxRaxAl, storeSlot (stack.length - 2) rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.cmp op ty)).length) sp m'
        (.bool (evalCond cond
          (subFlags (valBits a) (valBits b) (valBits a - valBits b))) :: rest)
        locals globals := by
  have hlen : (lowerInstr 0 stack.length (.cmp op ty)).length = 31 := by
    rw [hbytes]
    simp only [List.length_append]
    rw [show (loadSlot rax (stack.length - 2)).length = 7 from
      movLoadMem_length rax arenaReg (slotDisp (stack.length - 2))]
    rw [show (loadSlot rcx (stack.length - 1)).length = 7 from
      movLoadMem_length rcx arenaReg (slotDisp (stack.length - 1))]
    rw [show (storeSlot (stack.length - 2) rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp (stack.length - 2))]
    rw [aluRR_length, setccAL_length, movzxRaxAl_length]
  rcases exec_load_two hframe hstackEq with
    ⟨m2, hload, hmem2, hrip2, hrax2, hrcx2, hrbx2, hrsp2, hfl2, hsys2⟩
  let m3 : Machine := { m2 with
    flags := subFlags (getReg m2.regs rax) (getReg m2.regs rcx)
      (getReg m2.regs rax - getReg m2.regs rcx)
    rip := m2.rip + 3 }
  have hcmp : stepBytes (aluRR .cmp rax rcx) m2 = some m3 := by
    have h := stepBytes_aluRR_addr .cmp rax rcx m2
    simpa [m3, aluEval] using h
  have hload3 : execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1), aluRR .cmp rax rcx] m = some m3 := by
    have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1)])
      (bs := aluRR .cmp rax rcx) (m := m) (m' := m2) (m'' := m3) hload hcmp
    simpa using h
  let m4 : Machine := { m3 with
    regs := setReg m3.regs rax
      (setLow8 (getReg m3.regs rax)
        (if evalCond cond m3.flags then 1#8 else 0#8)),
    rip := m3.rip + 3 }
  have hsetcc : stepBytes (setccAL cond) m3 = some m4 := by
    have h := stepBytes_setccAL cond m3
    simpa [m4] using h
  let m5 : Machine := { m4 with
    regs := setReg m4.regs rax
      (BitVec.ofNat 64 (low8 (getReg m4.regs rax)).toNat),
    rip := m4.rip + 4 }
  have hmovzx : stepBytes movzxRaxAl m4 = some m5 := by
    have h := stepBytes_movzxRaxAl m4
    simpa [m5] using h
  have hrax5 : getReg m5.regs rax =
      (if evalCond cond m3.flags then 1#64 else 0#64) := by
    have hlow : low8 (getReg m4.regs rax) =
        (if evalCond cond m3.flags then 1#8 else 0#8) := by
      have hreg4 : getReg m4.regs rax = setLow8 (getReg m3.regs rax)
          (if evalCond cond m3.flags then 1#8 else 0#8) := by
        simp [m4, getReg_setReg_apply]
      rw [hreg4]
      exact low8_setLow8 _ _
    have hreg5 : getReg m5.regs rax =
        BitVec.ofNat 64 (low8 (getReg m4.regs rax)).toNat := by
      simp [m5, getReg_setReg_apply]
    rw [hreg5, hlow]
    cases evalCond cond m3.flags <;> decide
  have hrbx2' : getReg m2.regs rbx = arenaRegBits := by
    simpa [arenaReg] using hrbx2
  have hrbx5 : getReg m5.regs arenaReg = arenaRegBits := by
    simp [m5, m4, m3, arenaReg, getReg_setReg_apply, hrbx2']
  have hrsp5 : getReg m5.regs rsp = BitVec.ofNat 64 sp := by
    simp [m5, m4, m3, getReg_setReg_apply, hrsp2]
  have hload5 : execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1), aluRR .cmp rax rcx,
      setccAL cond, movzxRaxAl] m = some m5 := by
    have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), aluRR .cmp rax rcx])
      (bs := setccAL cond) (m := m) (m' := m3) (m'' := m4) hload3 hsetcc
    have h2 := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), aluRR .cmp rax rcx, setccAL cond])
      (bs := movzxRaxAl) (m := m) (m' := m4) (m'' := m5) h hmovzx
    simpa using h2
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 2 := by rw [hstackEq]; rfl
  have hd : stack.length - 2 ≤ 4096 := by omega
  have hstepStore := step_storeSlot (stack.length - 2) rax m5 hrbx5 hd
  let m6 : Machine := { m5 with
    mem := write64 m5.mem (slotAddr (stack.length - 2)) (getReg m5.regs rax),
    rip := m5.rip + 7 }
  have hstepStore' : stepBytes (storeSlot (stack.length - 2) rax) m5 = some m6 := by
    simpa [m6] using hstepStore
  have hexec : execSeq [loadSlot rax (stack.length - 2),
      loadSlot rcx (stack.length - 1), aluRR .cmp rax rcx,
      setccAL cond, movzxRaxAl, storeSlot (stack.length - 2) rax] m = some m6 := by
    have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), aluRR .cmp rax rcx,
        setccAL cond, movzxRaxAl]) (bs := storeSlot (stack.length - 2) rax)
      (m := m) (m' := m5) (m'' := m6) hload5 hstepStore'
    simpa using h
  have hflags3 : m3.flags = subFlags (valBits a) (valBits b)
      (valBits a - valBits b) := by
    simp [m3, aluEval, hrax2, hrcx2]
  have hvalRes : (if evalCond cond m3.flags then 1#64 else 0#64) =
      valBits (.bool (evalCond cond
        (subFlags (valBits a) (valBits b) (valBits a - valBits b)))) := by
    rw [hflags3]; cases evalCond cond
      (subFlags (valBits a) (valBits b) (valBits a - valBits b)) <;> rfl
  have hmem6 : m6.mem = write64 m.mem
      (slotAddr ((b :: a :: rest).length - 2))
      (valBits (.bool (evalCond cond
        (subFlags (valBits a) (valBits b) (valBits a - valBits b))))) := by
    have hlenEq : (b :: a :: rest).length = stack.length := by rw [hstackEq]
    rw [hlenEq]
    have hmem5 : m5.mem = m.mem := by simp [m5, m4, m3, hmem2]
    have hm6 : m6.mem = write64 m.mem (slotAddr (stack.length - 2))
        (getReg m5.regs rax) := by
      change write64 m5.mem (slotAddr (stack.length - 2)) (getReg m5.regs rax) = _
      rw [hmem5]
    rw [hm6, hrax5, hvalRes]
  have hrbx6 : getReg m6.regs arenaReg = arenaRegBits := by simpa [m6] using hrbx5
  have hrsp6 : getReg m6.regs rsp = BitVec.ofNat 64 sp := by simpa [m6] using hrsp5
  have hrip6 : m6.rip = codeBase + (codeOff + 31) := by
    have hrip0 := frame_hrip hframe
    simp only [m6, m5, m4, m3, hrip2]
    rw [hrip0]; omega
  refine ⟨m6, hexec, ?_⟩
  have hfr := frame_binary_finish (P := P) (codeBase := codeBase)
    (codeOff := codeOff) (newOff := codeOff + 31)
    (m0 := m) (m2 := m6) (b := b) (a := a)
    (res := .bool (evalCond cond
      (subFlags (valBits a) (valBits b) (valBits a - valBits b))))
    (rest := rest) (by simpa [hstackEq] using hframe)
    hmem6 hrbx6 hrsp6 hrip6
  simpa [hlen] using hfr


theorem lower_ret
    {P codeBase codeOff sp m stack locals globals v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = [v]) :
    ∃ m', execSeq [loadSlot rax (stack.length - 1), retq] m = some m' ∧
      getReg m'.regs rax = valBits v ∧
      getReg m'.regs rsp = getReg m.regs rsp + 8#64 ∧
      m'.rip = (read64 m.mem (getReg m.regs rsp).toNat).toNat ∧
      m'.mem = m.mem := by
  have hstack' : stack = v :: [] := by simpa using hstackEq
  have hstep1 := step_load_top hframe hstack'
  let m1 : Machine := { m with
    regs := setReg m.regs rax (valBits v), rip := m.rip + 7 }
  have hstep1' : stepBytes (loadSlot rax (stack.length - 1)) m = some m1 := by
    simpa [m1] using hstep1
  have hret := stepBytes_retq m1
  let m2 : Machine := { m1 with
    regs := setReg m1.regs rsp (getReg m1.regs rsp + 8#64)
    rip := (read64 m1.mem (getReg m1.regs rsp).toNat).toNat }
  have hstep2 : stepBytes retq m1 = some m2 := by
    simpa [m2] using hret
  have hexec : execSeq [loadSlot rax (stack.length - 1), retq] m = some m2 := by
    have h := execSeq_snoc (chunks := [loadSlot rax (stack.length - 1)])
      (bs := retq) (m := m) (m' := m1) (m'' := m2)
      (by simp [execSeq, hstep1']) hstep2
    simpa using h
  have hrsp1 : getReg m1.regs rsp = getReg m.regs rsp := by
    simp [m1, getReg_setReg_apply]
  have hrax1 : getReg m1.regs rax = valBits v := by
    simp [m1, getReg_setReg_apply]
  have hmem1 : m1.mem = m.mem := rfl
  refine ⟨m2, hexec, ?_, ?_, ?_, ?_⟩
  · have hne : rax ≠ rsp := by decide
    simp [m2, getReg_setReg_apply, hne, hrax1]
  · have hne : rsp ≠ rax := by decide
    simp [m2, getReg_setReg_apply, hne, hrsp1]
  · simp [m2, hmem1, hrsp1]
  · simp [m2, hmem1]

theorem lower_print_nl
    {P codeBase codeOff sp m stack locals globals retTy v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096)
    (hbits : valBits v = 0#64) :
    ∃ m', execSeq [movImm64 rdi 1, movImm64 rsi newlineAddress,
        movImm64 rdx 1, movImm64 rax 1, syscall,
        movImm64 rax 0, storeSlot stack.length rax] m = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.callBuiltin 6 [] retTy)).length)
        sp m' (v :: stack) locals globals ∧
      m'.syscalls = 1#64 :: m.syscalls ∧
      getReg m'.regs rdi = 1#64 ∧
      getReg m'.regs rsi = BitVec.ofNat 64 newlineAddress ∧
      getReg m'.regs rdx = 1#64 := by
  have hbytes : lowerInstr 0 stack.length (.callBuiltin 6 [] retTy) =
      movImm64 rdi 1 ++ movImm64 rsi newlineAddress ++
        movImm64 rdx 1 ++ movImm64 rax 1 ++ syscall ++
        movImm64 rax 0 ++ storeSlot stack.length rax := by
    simp [lowerInstr]
  have hlen : (lowerInstr 0 stack.length (.callBuiltin 6 [] retTy)).length = 59 := by
    rw [hbytes]
    simp only [List.length_append]
    rw [movImm64_length, movImm64_length, movImm64_length, movImm64_length,
      syscall_length, movImm64_length]
    rw [show (storeSlot stack.length rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp stack.length)]
  -- Execute the straight-line prefix with a small helper chain.
  let m1 : Machine := { m with
    regs := setReg m.regs rdi (BitVec.ofNat 64 (1 % 18446744073709551616)),
    rip := m.rip + 10 }
  have h1 : stepBytes (movImm64 rdi 1) m = some m1 := by
    simpa [m1] using stepBytes_movImm64 rdi 1 m
  have h1' : execSeq [movImm64 rdi 1] m = some m1 := by simp [execSeq, h1]
  let m2 : Machine := { m1 with
    regs := setReg m1.regs rsi
      (BitVec.ofNat 64 (newlineAddress % 18446744073709551616)),
    rip := m1.rip + 10 }
  have h2 : stepBytes (movImm64 rsi newlineAddress) m1 = some m2 := by
    simpa [m2] using stepBytes_movImm64 rsi newlineAddress m1
  let m3 : Machine := { m2 with
    regs := setReg m2.regs rdx (BitVec.ofNat 64 (1 % 18446744073709551616)),
    rip := m2.rip + 10 }
  have h3 : stepBytes (movImm64 rdx 1) m2 = some m3 := by
    simpa [m3] using stepBytes_movImm64 rdx 1 m2
  let m4 : Machine := { m3 with
    regs := setReg m3.regs rax (BitVec.ofNat 64 (1 % 18446744073709551616)),
    rip := m3.rip + 10 }
  have h4 : stepBytes (movImm64 rax 1) m3 = some m4 := by
    simpa [m4] using stepBytes_movImm64 rax 1 m3
  let m5 : Machine := { m4 with
    rip := m4.rip + 2,
    syscalls := (getReg m4.regs rax) :: m4.syscalls }
  have h5 : stepBytes syscall m4 = some m5 := by
    simpa [m5] using stepBytes_syscall m4
  let m6 : Machine := { m5 with
    regs := setReg m5.regs rax (BitVec.ofNat 64 (0 % 18446744073709551616)),
    rip := m5.rip + 10 }
  have h6 : stepBytes (movImm64 rax 0) m5 = some m6 := by
    simpa [m6] using stepBytes_movImm64 rax 0 m5
  -- compact chain using execSeq_snoc
  have e1 : execSeq [movImm64 rdi 1] m = some m1 := h1'
  have e2 : execSeq [movImm64 rdi 1, movImm64 rsi newlineAddress] m = some m2 := by
    have := execSeq_snoc (chunks := [movImm64 rdi 1])
      (bs := movImm64 rsi newlineAddress) (m := m) (m' := m1) (m'' := m2) e1 h2
    simpa using this
  have e3 : execSeq [movImm64 rdi 1, movImm64 rsi newlineAddress,
      movImm64 rdx 1] m = some m3 := by
    have := execSeq_snoc (chunks := [movImm64 rdi 1, movImm64 rsi newlineAddress])
      (bs := movImm64 rdx 1) (m := m) (m' := m2) (m'' := m3) e2 h3
    simpa using this
  have e4 : execSeq [movImm64 rdi 1, movImm64 rsi newlineAddress,
      movImm64 rdx 1, movImm64 rax 1] m = some m4 := by
    have := execSeq_snoc (chunks := [movImm64 rdi 1, movImm64 rsi newlineAddress,
        movImm64 rdx 1]) (bs := movImm64 rax 1) (m := m)
      (m' := m3) (m'' := m4) e3 h4
    simpa using this
  have e5 : execSeq [movImm64 rdi 1, movImm64 rsi newlineAddress,
      movImm64 rdx 1, movImm64 rax 1, syscall] m = some m5 := by
    have := execSeq_snoc (chunks := [movImm64 rdi 1, movImm64 rsi newlineAddress,
        movImm64 rdx 1, movImm64 rax 1]) (bs := syscall) (m := m)
      (m' := m4) (m'' := m5) e4 h5
    simpa using this
  have e6 : execSeq [movImm64 rdi 1, movImm64 rsi newlineAddress,
      movImm64 rdx 1, movImm64 rax 1, syscall,
      movImm64 rax 0] m = some m6 := by
    have := execSeq_snoc (chunks := [movImm64 rdi 1, movImm64 rsi newlineAddress,
        movImm64 rdx 1, movImm64 rax 1, syscall]) (bs := movImm64 rax 0)
      (m := m) (m' := m5) (m'' := m6) e5 h6
    simpa using this
  have hrax6 : getReg m6.regs rax = 0#64 := by
    have hz : BitVec.ofNat 64 (0 % 18446744073709551616) = 0#64 := by decide
    simp [m6, hz, getReg_setReg_apply]
  have hrbx6 : getReg m6.regs arenaReg = BitVec.ofNat 64 arenaBase := by
    have hb := frame_hrbx_bits hframe
    have hb2 : getReg m6.regs rbx = BitVec.ofNat 64 arenaBase := by
      simp [m6, m5, m4, m3, m2, m1, getReg_setReg_apply, hb]
    simpa [arenaReg] using hb2
  have hstepStore := step_storeSlot stack.length rax m6 hrbx6 (by omega)
  let m7 : Machine := { m6 with
    mem := write64 m6.mem (slotAddr stack.length) (getReg m6.regs rax),
    rip := m6.rip + 7 }
  have hstepStore' : stepBytes (storeSlot stack.length rax) m6 = some m7 := by
    simpa [m7] using hstepStore
  have e7 : execSeq [movImm64 rdi 1, movImm64 rsi newlineAddress,
      movImm64 rdx 1, movImm64 rax 1, syscall,
      movImm64 rax 0, storeSlot stack.length rax] m = some m7 := by
    have := execSeq_snoc (chunks := [movImm64 rdi 1, movImm64 rsi newlineAddress,
        movImm64 rdx 1, movImm64 rax 1, syscall, movImm64 rax 0])
      (bs := storeSlot stack.length rax) (m := m) (m' := m6) (m'' := m7)
      e6 hstepStore'
    simpa using this
  rcases hframe with ⟨hrbx0, hrsp, hrip, hloc, hglob, hstack, hllen, hgllen, hslen⟩
  have hregm6_arena : getReg m6.regs rbx = arenaRegBits := by
    simpa [arenaReg] using hrbx6
  have hmem_m6 : m6.mem = m.mem := rfl
  have hmem_m7 : m7.mem = write64 m.mem (slotAddr stack.length) (valBits v) := by
    simp [m7, hmem_m6, hrax6, hbits]
  have hrbx7 : getReg m7.regs arenaReg = arenaRegBits := by
    have hb6 : getReg m6.regs rbx = arenaRegBits := hregm6_arena
    have hb : getReg m6.regs arenaReg = arenaRegBits := by
      simpa [arenaReg] using hb6
    simpa [m7] using hb
  have hrsp7 : getReg m7.regs rsp = BitVec.ofNat 64 sp := by
    -- all mov/syscall/load steps preserved rsp
    have h := hrsp
    have h15 : rsp ≠ rsi := by decide
    have h13 : rsp ≠ rdx := by decide
    have h1r : rsp ≠ rax := by decide
    have hmem : getReg m1.regs rsp = getReg m.regs rsp := by
      simp [m1, getReg_setReg_apply, h1r]
    have h2' : getReg m2.regs rsp = getReg m1.regs rsp := by
      simp [m2, getReg_setReg_apply, h15]
    have h3' : getReg m3.regs rsp = getReg m2.regs rsp := by
      simp [m3, getReg_setReg_apply, h13]
    have h4' : getReg m4.regs rsp = getReg m3.regs rsp := by
      simp [m4, getReg_setReg_apply, h1r]
    have h5' : getReg m5.regs rsp = getReg m4.regs rsp := rfl
    have h6' : getReg m6.regs rsp = getReg m5.regs rsp := by
      simp [m6, getReg_setReg_apply, h1r]
    rw [show getReg m7.regs rsp = getReg m6.regs rsp from rfl]
    rw [h6', h5', h4', h3', h2', hmem, h]
  have hrip7 : m7.rip = codeBase +
      (codeOff + (lowerInstr 0 stack.length (.callBuiltin 6 [] retTy)).length) := by
    rw [hlen]
    simp only [m7, m6, m5, m4, m3, m2, m1, hrip]
    omega
  have hlocals7 : LocalsOn m7.mem locals := by
    rw [hmem_m7]
    exact LocalsOn.write_slot (d := stack.length) (v := valBits v) hloc hllen
  have hglobals7 : GlobalsOn m7.mem globals := by
    rw [hmem_m7]
    exact GlobalsOn.write_slot (d := stack.length) (v := valBits v) hglob hgllen
      (by omega)
  have hstack7 : StackOn m7.mem (v :: stack) := by
    have hp := StackOn.push (mem := m.mem) (stack := stack) (v := v) hstack
    rw [hmem_m7]
    exact hp
  have hsys7 : m7.syscalls = 1#64 :: m.syscalls := by
    have hrax4 : getReg m4.regs rax = 1#64 := by
      have hb1 : BitVec.ofNat 64 (1 % 18446744073709551616) = 1#64 := by decide
      simp [m4, m3, m2, m1, hb1, getReg_setReg_apply]
    simp [m7, m6, m5, hrax4]
  refine ⟨m7, by simpa [hbytes] using e7, ?_, hsys7, ?_, ?_, ?_⟩
  · exact ⟨by simpa [arenaReg] using hrbx7, hrsp7, hrip7, hlocals7, hglobals7,
      hstack7, hllen, hgllen, by simp only [List.length_cons]; omega⟩
  · have hb1 : BitVec.ofNat 64 (1 % 18446744073709551616) = 1#64 := by decide
    simp [m7, m6, m5, m4, m3, m2, m1, getReg_setReg_apply, hb1]
  · have hbnew : newlineAddress < 18446744073709551616 := by
      unfold newlineAddress; decide
    simp [m7, m6, m5, m4, m3, m2, m1, getReg_setReg_apply, Nat.mod_eq_of_lt hbnew]
  · have hb1 : BitVec.ofNat 64 (1 % 18446744073709551616) = 1#64 := by decide
    simp [m7, m6, m5, m4, m3, m2, m1, getReg_setReg_apply, hb1]


/-- Contract for a lowered callee called with the SysV argument registers and
    return address on the hardware stack: it returns to the continuation with
    `rax = resultBits` and leaves the caller's frame untouched. -/
def CalleeContract
    (P : Program) (codeBase contOff sp : Nat) (mEntry mRet : Machine)
    (stack locals globals : List Val) (resultBits : U64) : Prop :=
  mRet.rip = codeBase + contOff ∧
  getReg mRet.regs rsp = BitVec.ofNat 64 sp ∧
  getReg mRet.regs rbx = arenaRegBits ∧
  getReg mRet.regs rax = resultBits ∧
  LocalsOn mRet.mem locals ∧
  GlobalsOn mRet.mem globals ∧
  StackOn mRet.mem stack ∧
  locals.length ≤ 4096 ∧ globals.length ≤ 4096 ∧ stack.length ≤ 4096

/-- Store a call result at slot `rest.length`, pushing `resultVal` onto `rest`. -/
theorem lower_finish_result_store
    {P : Program} {codeBase contRip sp : Nat} {mRet : Machine}
    {rest locals globals : List Val} {resultVal : Val} {resultBits : U64}
    (hrbx : getReg mRet.regs arenaReg = arenaRegBits)
    (hrsp : getReg mRet.regs rsp = BitVec.ofNat 64 sp)
    (hrip : mRet.rip = codeBase + contRip)
    (hrax : getReg mRet.regs rax = resultBits)
    (hbits : valBits resultVal = resultBits)
    (hloc : LocalsOn mRet.mem locals)
    (hglob : GlobalsOn mRet.mem globals)
    (hstack : StackOn mRet.mem rest)
    (hllen : locals.length ≤ 4096) (hgllen : globals.length ≤ 4096)
    (hrlen : rest.length < 4096) :
    ∃ m', stepBytes (storeSlot rest.length rax) mRet = some m' ∧
      FrameRelated P codeBase (contRip + 7) sp m'
        (resultVal :: rest) locals globals := by
  have hstep := step_storeSlot rest.length rax mRet hrbx (by omega)
  let m' : Machine := { mRet with
    mem := write64 mRet.mem (slotAddr rest.length) (getReg mRet.regs rax),
    rip := mRet.rip + 7 }
  have hstep' : stepBytes (storeSlot rest.length rax) mRet = some m' := by
    simpa [m'] using hstep
  have hmem : m'.mem = write64 mRet.mem (slotAddr rest.length) (valBits resultVal) := by
    simp [m', hrax, hbits]
  have hrip' : m'.rip = codeBase + (contRip + 7) := by
    simp only [m', hrip]; omega
  refine ⟨m', hstep', ?_⟩
  refine ⟨hrbx, hrsp, hrip', ?_, ?_, ?_, hllen, hgllen,
    by simp only [List.length_cons]; omega⟩
  · rw [hmem]; exact LocalsOn.write_slot hloc hllen
  · rw [hmem]
    exact GlobalsOn.write_slot hglob hgllen (by omega)
  · rw [hmem]; exact StackOn.push hstack

/-- 0-argument indirect-via-direct `call`: emits `call rel32`, whose return
    address is the continuation offset `codeOff + 5`. -/
theorem lower_call0_entry
    {P : Program} {codeBase codeOff sp : Nat} {m : Machine}
    {stack locals globals : List Val} {disp targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (htarget : branchTarget m.rip 5 disp = codeBase + targetOff) :
    ∃ mEntry, stepBytes (callRel32 disp) m = some mEntry ∧
      mEntry.rip = codeBase + targetOff ∧
      getReg mEntry.regs rsp = getReg m.regs rsp - 8#64 ∧
      getReg mEntry.regs rbx = getReg m.regs rbx ∧
      getReg mEntry.regs rax = getReg m.regs rax ∧
      read64 mEntry.mem (getReg mEntry.regs rsp).toNat =
        BitVec.ofNat 64 (m.rip + 5) := by
  have hs := stepBytes_callRel32 disp m
  let mEntry : Machine := { m with
    regs := setReg m.regs rsp (getReg m.regs rsp - 8#64),
    mem := write64 m.mem (getReg m.regs rsp - 8#64).toNat
      (BitVec.ofNat 64 (m.rip + 5)),
    rip := branchTarget m.rip 5 (disp % 4294967296) }
  have hs' : stepBytes (callRel32 disp) m = some mEntry := by
    simpa [mEntry] using hs
  have hbt := branchTarget_mod32 m.rip 5 disp
  refine ⟨mEntry, hs', ?_, ?_, ?_, ?_, ?_⟩
  · simp only [mEntry]; rw [hbt, htarget]
  · simp [mEntry, getReg_setReg_apply]
  · simp [mEntry, getReg_setReg_apply]
  · simp [mEntry, getReg_setReg_apply]
  · simp [mEntry, getReg_setReg_apply]
    exact read64_write64_same m.mem _ _

/-- 1-argument `call`: load arg from the stack into `rdi`, then `call rel32`.
    The return/continuation address is `m.rip + 12` (`7` load + `5` call). -/
theorem lower_call1_entry
    {P : Program} {codeBase codeOff sp : Nat} {m : Machine}
    {stack locals globals rest : List Val} {arg : Val} {disp targetOff : Nat}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = arg :: rest)
    (htarget : branchTarget (m.rip + 7) 5 disp = codeBase + targetOff) :
    ∃ mEntry, execSeq [loadSlot rdi (stack.length - 1), callRel32 disp] m = some mEntry ∧
      mEntry.rip = codeBase + targetOff ∧
      getReg mEntry.regs rsp = getReg m.regs rsp - 8#64 ∧
      getReg mEntry.regs rbx = getReg m.regs rbx ∧
      getReg mEntry.regs rdi = valBits arg ∧
      read64 mEntry.mem (getReg mEntry.regs rsp).toNat =
        BitVec.ofNat 64 (m.rip + 12) := by
  have hslen := frame_hstackLen hframe
  have hlen2 : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
  have hd : stack.length - 1 ≤ 4096 := by omega
  have hstepLoad := step_loadSlot rdi (stack.length - 1) m (frame_hrbx hframe) hd
  have hread : read64 m.mem (slotAddr (stack.length - 1)) = valBits arg := by
    have hx : stack[0]? = some arg := by rw [hstackEq]; simp
    have := frame_hstack hframe 0 arg hx
    simpa using this
  let m1 : Machine := { m with
    regs := setReg m.regs rdi (valBits arg), rip := m.rip + 7 }
  have hstepLoad' : stepBytes (loadSlot rdi (stack.length - 1)) m = some m1 := by
    simpa [m1, hread] using hstepLoad
  have hcall := stepBytes_callRel32 disp m1
  let mEntry : Machine := { m1 with
    regs := setReg m1.regs rsp (getReg m1.regs rsp - 8#64),
    mem := write64 m1.mem (getReg m1.regs rsp - 8#64).toNat
      (BitVec.ofNat 64 (m1.rip + 5)),
    rip := branchTarget m1.rip 5 (disp % 4294967296) }
  have hcall' : stepBytes (callRel32 disp) m1 = some mEntry := by
    simpa [mEntry] using hcall
  have hexec : execSeq [loadSlot rdi (stack.length - 1), callRel32 disp] m =
      some mEntry := by
    have h := execSeq_snoc (chunks := [loadSlot rdi (stack.length - 1)])
      (bs := callRel32 disp) (m := m) (m' := m1) (m'' := mEntry)
      (by simp [execSeq, hstepLoad']) hcall'
    simpa using h
  have hrdi1 : getReg m1.regs rdi = valBits arg := by
    simp [m1, getReg_setReg_apply]
  have hrsp1 : getReg m1.regs rsp = getReg m.regs rsp := by
    simp [m1, getReg_setReg_apply]
  have hrbx1 : getReg m1.regs rbx = getReg m.regs rbx := by
    simp [m1, getReg_setReg_apply]
  have hbt := branchTarget_mod32 (m1.rip) 5 disp
  refine ⟨mEntry, hexec, ?_, ?_, ?_, ?_, ?_⟩
  · simp only [mEntry, m1]
    rw [hbt]; exact htarget
  · simp [mEntry, m1, getReg_setReg_apply]
  · simp [mEntry, m1, getReg_setReg_apply, hrbx1]
  · simp [mEntry, m1, getReg_setReg_apply, hrdi1]
  · simp [mEntry, m1, getReg_setReg_apply, hrsp1, read64_write64_same]


theorem lower_call0_bytes (disp h : Nat) (f : Nat) (retTy : Ty) :
    lowerInstr disp h (.call f [] retTy) = callRel32 disp ++ storeSlot h rax ∧
    (lowerInstr disp h (.call f [] retTy)).length = 12 := by
  constructor
  · simp [lowerInstr, loadCallArgs]
  · rw [show lowerInstr disp h (.call f [] retTy) =
        callRel32 disp ++ storeSlot h rax by simp [lowerInstr, loadCallArgs]]
    rw [List.length_append]
    rw [show (callRel32 disp).length = 5 from callRel32_size disp]
    rw [show (storeSlot h rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp h)]

theorem lower_call1_bytes (disp h : Nat) (f : Nat) (argTy retTy : Ty) :
    lowerInstr disp h (.call f [argTy] retTy) =
      loadSlot rdi (h - 1) ++ callRel32 disp ++ storeSlot (h - 1) rax ∧
    (lowerInstr disp h (.call f [argTy] retTy)).length = 19 := by
  constructor
  · simp [lowerInstr, loadCallArgs]
  · rw [show lowerInstr disp h (.call f [argTy] retTy) =
        loadSlot rdi (h - 1) ++ callRel32 disp ++ storeSlot (h - 1) rax by
      simp [lowerInstr, loadCallArgs]]
    simp only [List.length_append]
    rw [show (loadSlot rdi (h - 1)).length = 7 from
      movLoadMem_length rdi arenaReg (slotDisp (h - 1))]
    rw [show (callRel32 disp).length = 5 from callRel32_size disp]
    rw [show (storeSlot (h - 1) rax).length = 7 from
      movStoreMem_length arenaReg rax (slotDisp (h - 1))]

theorem lower_call0_continue
    {P : Program} {codeBase codeOff sp : Nat} {m mEntry mRet : Machine}
    {stack locals globals : List Val} {resultVal : Val} {resultBits : U64}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hbound : stack.length < 4096)
    (hcontract : CalleeContract P codeBase (codeOff + 5) sp mEntry mRet
      stack locals globals resultBits)
    (hbits : valBits resultVal = resultBits) :
    ∃ m', stepBytes (storeSlot stack.length rax) mRet = some m' ∧
      FrameRelated P codeBase (codeOff + 12) sp m'
        (resultVal :: stack) locals globals := by
  rcases hcontract with ⟨hrip, hrsp, hrbx, hrax, hloc, hglob, hstack,
    hllen, hgllen, hrslen⟩
  have hres := lower_finish_result_store (P := P) (codeBase := codeBase)
    (contRip := codeOff + 5) (sp := sp) (mRet := mRet) (rest := stack)
    (locals := locals) (globals := globals) (resultVal := resultVal)
    (resultBits := resultBits) hrbx hrsp hrip hrax hbits hloc hglob hstack
    hllen hgllen hbound
  simpa [Nat.add_assoc] using hres

theorem lower_call1_continue
    {P : Program} {codeBase codeOff sp : Nat} {m mEntry mRet : Machine}
    {stack locals globals rest : List Val} {arg resultVal : Val} {resultBits : U64}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = arg :: rest)
    (hcontract : CalleeContract P codeBase (codeOff + 12) sp mEntry mRet
      stack locals globals resultBits)
    (hbits : valBits resultVal = resultBits) :
    ∃ m', stepBytes (storeSlot (rest.length) rax) mRet = some m' ∧
      FrameRelated P codeBase (codeOff + 19) sp m'
        (resultVal :: rest) locals globals := by
  rcases hcontract with ⟨hrip, hrsp, hrbx, hrax, hloc, hglob, hstack,
    hllen, hgllen, hslen⟩
  have hstackRest : StackOn mRet.mem rest := by
    have := StackOn.tail (mem := mRet.mem) (v := arg) (rest := rest)
      (by simpa [hstackEq] using hstack)
    exact this
  have hrlen : rest.length < 4096 := by
    have : stack.length = rest.length + 1 := by rw [hstackEq]; rfl
    omega
  have hres := lower_finish_result_store (P := P) (codeBase := codeBase)
    (contRip := codeOff + 12) (sp := sp) (mRet := mRet) (rest := rest)
    (locals := locals) (globals := globals) (resultVal := resultVal)
    (resultBits := resultBits) hrbx hrsp hrip hrax hbits hloc hglob hstackRest
    hllen hgllen hrlen
  simpa [Nat.add_assoc] using hres


/-! ## IR-step corollaries (formal `stepInstrTrap` -> emitted machine words) -/

theorem lower_add_u64_step
    {P : Program} {codeBase codeOff sp pc m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest) :
    ∃ m',
      stepInstrTrap P pc (.binary .add .u64) stack locals globals =
        some (.running (pc + 1) (.u64 (a + b) :: rest) locals globals) ∧
      execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), aluRR .add rax rcx,
        storeSlot (stack.length - 2) rax] m = some m' ∧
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
    (haddr : m.rip + 64 < 18446744073709551616)
    (hovf : signedAddOverflow a b = true) :
    stepInstrTrap P pc (.binary .add .i64) stack locals globals = some .trapped ∧
    execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1),
      aluRR .add rax rcx, jccRel32 .jno 2, ud2] m = none := by
  obtain ⟨ht, hnone⟩ | ⟨hf, _⟩ := lower_add_i64 hframe hstackEq haddr
  · exact ⟨by simp [stepInstrTrap, hstackEq, hovf], hnone⟩
  · rw [hovf] at hf; cases hf

theorem lower_add_i64_nonoverflow_refines
    {P : Program} {codeBase codeOff sp pc m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .i64 b :: .i64 a :: rest)
    (haddr : m.rip + 64 < 18446744073709551616)
    (hnovf : signedAddOverflow a b = false) :
    stepInstrTrap P pc (.binary .add .i64) stack locals globals =
        some (.running (pc + 1) (.i64 (a + b) :: rest) locals globals) ∧
    ∃ m_j m', execSeq [loadSlot rax (stack.length - 2),
        loadSlot rcx (stack.length - 1), aluRR .add rax rcx,
        jccRel32 .jno 2] m = some m_j ∧
      stepBytes (storeSlot (stack.length - 2) rax) m_j = some m' ∧
      FrameRelated P codeBase
        (codeOff + (lowerInstr 0 stack.length (.binary .add .i64)).length)
        sp m' (.i64 (a + b) :: rest) locals globals := by
  have hstep : stepInstrTrap P pc (.binary .add .i64) stack locals globals =
      some (.running (pc + 1) (.i64 (a + b) :: rest) locals globals) := by
    unfold stepInstrTrap
    rw [hstackEq]
    simp [hnovf]
  obtain ⟨ht, hnone⟩ | ⟨hf, mj, hloadj, hripj, m', hstore, hfr⟩ :=
    lower_add_i64 hframe hstackEq haddr
  · rw [hnovf] at ht; cases ht
  · have hlen : (lowerInstr 0 stack.length (.binary .add .i64)).length = 32 := by
      have hbytes : lowerInstr 0 stack.length (.binary .add .i64) =
          loadSlot rax (stack.length - 2) ++ loadSlot rcx (stack.length - 1) ++
            aluRR .add rax rcx ++ jccRel32 .jno 2 ++ ud2 ++
            storeSlot (stack.length - 2) rax := by
        simp [lowerInstr, arithOpBytes, signedTrapGuard, List.append_assoc]
      rw [hbytes]
      simp only [List.length_append]
      rw [show (loadSlot rax (stack.length - 2)).length = 7 from
        movLoadMem_length rax arenaReg (slotDisp (stack.length - 2))]
      rw [show (loadSlot rcx (stack.length - 1)).length = 7 from
        movLoadMem_length rcx arenaReg (slotDisp (stack.length - 1))]
      rw [show (storeSlot (stack.length - 2) rax).length = 7 from
        movStoreMem_length arenaReg rax (slotDisp (stack.length - 2))]
      rw [aluRR_length, jccRel32_length, ud2_length]
    exact ⟨hstep, mj, m', hloadj, hstore, by simpa [hlen] using hfr⟩

theorem lower_div_u64_traps_zero
    {P : Program} {codeBase codeOff sp pc m stack locals globals b a rest}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = .u64 b :: .u64 a :: rest)
    (hz : b.toNat = 0) :
    stepInstrTrap P pc (.binary .div .u64) stack locals globals = some .trapped ∧
    execSeq [loadSlot rax (stack.length - 2), loadSlot rcx (stack.length - 1),
      movImm64 rdx 0, divR rcx, storeSlot (stack.length - 2) rax] m = none := by
  obtain ⟨hzero, hnone⟩ | ⟨hnz, _⟩ := lower_div_u64 hframe hstackEq
  · exact ⟨by simp [stepInstrTrap, hstackEq, hz], hnone⟩
  · exact False.elim (hnz hz)

theorem lower_ret_step
    {P : Program} {codeBase codeOff sp pc m stack locals globals v}
    (hframe : FrameRelated P codeBase codeOff sp m stack locals globals)
    (hstackEq : stack = [v]) :
    stepInstrTrap P pc .ret stack locals globals = some (.returned v) ∧
    ∃ m', execSeq [loadSlot rax (stack.length - 1), retq] m = some m' ∧
      getReg m'.regs rax = valBits v := by
  obtain ⟨m', hexec, hrax, _, _, _⟩ := lower_ret hframe hstackEq
  exact ⟨by simp [stepInstrTrap, Lore.Semantics.stepInstr, hstackEq],
    m', hexec, hrax⟩


/-! ## Executable byte and interpreter run examples (`#guard`) -/

#guard lowerInstr 0 0 (.pushI64 (BitVec.ofInt 64 5)) =
  [72, 184, 5, 0, 0, 0, 0, 0, 0, 0, 72, 137, 131, 0, 0, 2, 0]

#guard lowerInstr 0 2 (.binary .add .u64) =
  [72, 139, 131, 0, 0, 2, 0, 72, 139, 139, 8, 0, 2, 0,
   72, 1, 200, 72, 137, 131, 0, 0, 2, 0]

#guard lowerInstr 0 1 (.loadLocal 0 .i64) =
  [72, 139, 131, 0, 0, 0, 0, 72, 137, 131, 8, 0, 2, 0]

#guard lowerInstr 0 1 (.storeLocal 0 .i64) =
  [72, 139, 131, 0, 0, 2, 0, 72, 137, 131, 0, 0, 0, 0]

#guard lowerInstr 0 1 (.jz 0) =
  [72, 139, 131, 0, 0, 2, 0, 72, 185, 0, 0, 0, 0, 0, 0, 0, 0,
   72, 57, 200, 15, 132, 0, 0, 0, 0]

#guard lowerInstr 0 1 .ret = [72, 139, 131, 0, 0, 2, 0, 195]

#guard lowerInstr 0 2 (.binary .add .i64) =
  [72, 139, 131, 0, 0, 2, 0, 72, 139, 139, 8, 0, 2, 0,
   72, 1, 200, 15, 129, 2, 0, 0, 0, 15, 11,
   72, 137, 131, 0, 0, 2, 0]

#guard (lowerInstr 0 1 (.binary .add .i64)).length = 32
#guard (lowerInstr 0 1 (.binary .div .i64)).length = 26
#guard (lowerInstr 0 1 (.cmp .lt .u64)).length = 31
#guard (lowerInstr 0 1 (.callBuiltin 6 [] .i64)).length = 59
#guard (lowerInstr 0 1 (.call 0 [.i64] .i64)).length = 19

private def manualDemoMachine : Bool :=
  let m0 : Machine := { initial with
    regs := setReg initial.regs rbx (BitVec.ofNat 64 arenaBase),
    rip := 0 }
  let chunks : List Bytes :=
    [movImm64 rax 5, storeSlot 0 rax,
     movImm64 rax 7, storeSlot 1 rax,
     loadSlot rax 0, loadSlot rcx 1, aluRR .add rax rcx, storeSlot 0 rax]
  match execSeq chunks m0 with
  | none => false
  | some mf =>
      read64 mf.mem (slotAddr 0) == (12#64) &&
      getReg mf.regs rax == (12#64) &&
      mf.rip == 2 * 17 + 24 &&
      getReg mf.regs rbx == BitVec.ofNat 64 arenaBase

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

end Lore.X64Lowering
