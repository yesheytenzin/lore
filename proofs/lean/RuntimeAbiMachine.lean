import RuntimeAbi

/-!
# Bounded instruction-level model for actual `librt` helper sequences

This module defines small, executable x86-64 and AArch64 machine models for a
strictly bounded slice of the hand-written runtime assembly in
`src/runtime/librt_x64.S` and `src/runtime/librt_arm64.S`.

The byte/word decoders accept only the instruction forms used by the listed
helper sequences.  Any unsupported opcode, malformed prefix/ModRM field, short
input, or out-of-range register fails closed (`none` / `.fault`).

The exact modelled byte sequences are the assembled encodings of the helper
bodies (verified with GNU `as`/`objdump` for x86-64 and `llvm-mc` for AArch64):

* x86-64 `lang_rt_bounds` (`cmp rdi,rsi; jb; jmp; ret`),
  `lang_rt_assert` (`test dil,dil; jz; ret`), `lang_rt_add_i32`
  (`mov eax,edi; add eax,esi; jo; movsxd rax,eax; ret`),
  `lang_rt_str_len` (`mov rax,rsi; ret`), and the `lang_rt_exit` syscall tail
  (`mov eax,231; syscall; ud2`);
* AArch64 `lang_rt_bounds` (`cmp x0,x1; b.lo; b; ret`),
  `lang_rt_add_i32` (`adds w2,w0,w1; b.vs; sxtw x0,w2; ret`),
  `lang_rt_str_len` (`mov x0,x1; ret`), the `.Lhandle_acquire` slot decode
  (`ubfx`/`orr lsl` sequence), the `.Lalloc_core` small-class index
  (`lsr x21,x19,#4; sub x21,x21,#1; ret`), and the `lang_rt_exit` syscall
  tail (`mov x8,94; svc #0; b .`).

Trap/fatal stubs (`lang_rt_trap_bounds`, `lang_rt_trap_overflow`,
`lang_rt_assert`'s jump to `lang_rt_fatal`) are represented by an explicit
`site` map at the branch target address; the stub/print/exit code itself is not
executed.  Kernel syscalls are logged as abstract events (the syscall number
in `rax`/`x8`) without modeling kernel behavior or return values.  Memory,
stack, calls, concurrency, atomics, allocator free lists/coalescing, and all
other runtime entry points are outside this slice.
-/

namespace Lore.RuntimeAbiMachine

open Lore.RuntimeAbi

abbrev Bytes := List Nat

inductive Outcome where
  | done (value : Nat) (syscalls : List Nat)
  | trap (code : TrapCode) (syscalls : List Nat)
  | fatal (msg : String) (syscalls : List Nat)
  | fault (syscalls : List Nat)
  | outOfFuel (syscalls : List Nat)
  deriving DecidableEq, BEq, Repr

def Outcome.classify : Outcome → AbiResult Unit
  | .done _ _ => .ok ()
  | .trap c _ => .trap c
  | .fatal msg _ => .fatal msg
  | .fault _ => .fatal "machine fault"
  | .outOfFuel _ => .fatal "machine fuel exhausted"

/-! ## x86-64 bounded machine -/

structure X64Flags where
  cf : Bool
  zf : Bool
  sf : Bool
  of_ : Bool
  deriving DecidableEq, BEq, Repr

def x64NoFlags : X64Flags :=
  { cf := false, zf := false, sf := false, of_ := false }

inductive X64Mode where
  | running
  | returned
  | faulted
  deriving DecidableEq, BEq, Repr

structure X64State where
  pc : Nat
  regs : Nat → Nat
  flags : X64Flags
  syscalls : List Nat
  mode : X64Mode

inductive X64Instr where
  | movRR64 (dst src : Nat)
  | movRR32 (dst src : Nat)
  | movImm32 (dst imm : Nat)
  | addRR32 (dst src : Nat)
  | subRR32 (dst src : Nat)
  | neg32 (dst : Nat)
  | addRR64 (dst src : Nat)
  | subRR64 (dst src : Nat)
  | xorRR32 (dst src : Nat)
  | cmpRR64 (dst src : Nat)
  | test8 (dst src : Nat)
  | movsxd64 (dst src : Nat)
  | jcc8 (cond : Nat) (rel8 : Nat)
  | jmp8 (rel8 : Nat)
  | ret
  | syscall
  | ud2
  deriving DecidableEq, BEq, Repr

def isByte (b : Nat) : Bool := b < 256

def parseRexByte (b : Nat) : Option (Bool × Bool × Bool × Bool) :=
  if 0x40 ≤ b ∧ b < 0x50 then
    some (b ≥ 0x48, (b / 4) % 2 == 1, (b / 2) % 2 == 1, b % 2 == 1)
  else none

def parseModRM3 (b : Nat) : Option (Nat × Nat) :=
  if 0xC0 ≤ b ∧ b < 0x100 then some ((b / 8) % 8, b % 8) else none

def little32 (bs : List Nat) : Option Nat :=
  match bs with
  | b0 :: b1 :: b2 :: b3 :: _ =>
    if isByte b0 ∧ isByte b1 ∧ isByte b2 ∧ isByte b3 then
      some (b0 + 256 * b1 + 65536 * b2 + 16777216 * b3)
    else none
  | _ => none

def regFromFields (lo : Nat) (hi : Bool) : Nat := lo + (if hi then 8 else 0)

/-- Fail-closed x86-64 decoder for the modelled helper instructions. -/
def decodeX64 (bs : Bytes) : Option (X64Instr × Nat) :=
  match bs with
  | [] => none
  | b0 :: rest =>
    if b0 = 0xC3 then some (.ret, 1)
    else if b0 = 0x0F then
      match rest with
      | b1 :: _ =>
        if b1 = 0x05 then some (.syscall, 2)
        else if b1 = 0x0B then some (.ud2, 2)
        else none
      | _ => none
    else if b0 = 0xEB then
      match rest with
      | r8 :: _ => if isByte r8 then some (.jmp8 r8, 2) else none
      | _ => none
    else if 0x70 ≤ b0 ∧ b0 < 0x80 then
      match rest with
      | r8 :: _ => if isByte r8 then some (.jcc8 (b0 % 16) r8, 2) else none
      | _ => none
    else if 0xB8 ≤ b0 ∧ b0 < 0xC0 then
      match rest with
      | _ =>
        match little32 rest with
        | some imm => some (.movImm32 (b0 - 0xB8) imm, 5)
        | none => none
    else if b0 = 0x89 then
      match rest with
      | m :: _ =>
        match parseModRM3 m with
        | some (regLo, rmLo) => some (.movRR32 rmLo regLo, 2)
        | none => none
      | _ => none
    else if b0 = 0x01 then
      match rest with
      | m :: _ =>
        match parseModRM3 m with
        | some (regLo, rmLo) => some (.addRR32 rmLo regLo, 2)
        | none => none
      | _ => none
    else if b0 = 0x29 then
      match rest with
      | m :: _ =>
        match parseModRM3 m with
        | some (regLo, rmLo) => some (.subRR32 rmLo regLo, 2)
        | none => none
      | _ => none
    else if b0 = 0xF7 then
      match rest with
      | m :: _ =>
        match parseModRM3 m with
        | some (3, rmLo) => some (.neg32 rmLo, 2)
        | _ => none
      | _ => none
    else
      match parseRexByte b0 with
      | none => none
      | some (w, r, _x, b) =>
        match rest with
        | op :: m :: _ =>
          match op, m with
          | 0x39, _ =>
            if w then
              match parseModRM3 m with
              | some (regLo, rmLo) =>
                some (.cmpRR64 (regFromFields rmLo b) (regFromFields regLo r), 3)
              | none => none
            else none
          | 0x89, _ =>
            match parseModRM3 m with
            | some (regLo, rmLo) =>
              if w then some (.movRR64 (regFromFields rmLo b) (regFromFields regLo r), 3)
              else some (.movRR32 (regFromFields rmLo b) (regFromFields regLo r), 3)
            | none => none
          | 0x01, _ =>
            match parseModRM3 m with
            | some (regLo, rmLo) =>
              if w then some (.addRR64 (regFromFields rmLo b) (regFromFields regLo r), 3)
              else some (.addRR32 (regFromFields rmLo b) (regFromFields regLo r), 3)
            | none => none
          | 0x29, _ =>
            match parseModRM3 m with
            | some (regLo, rmLo) =>
              if w then some (.subRR64 (regFromFields rmLo b) (regFromFields regLo r), 3)
              else some (.subRR32 (regFromFields rmLo b) (regFromFields regLo r), 3)
            | none => none
          | 0x31, _ =>
            if !w then
              match parseModRM3 m with
              | some (regLo, rmLo) =>
                some (.xorRR32 (regFromFields rmLo b) (regFromFields regLo r), 3)
              | none => none
            else none
          | 0x63, _ =>
            if w then
              match parseModRM3 m with
              | some (regLo, rmLo) =>
                some (.movsxd64 (regFromFields regLo r) (regFromFields rmLo b), 3)
              | none => none
            else none
          | 0x84, _ =>
            if !w ∧ !r ∧ !b then
              match parseModRM3 m with
              | some (regLo, rmLo) => some (.test8 rmLo regLo, 3)
              | none => none
            else none
          | _, _ => none
        | _ => none

def x64Low32 (x : Nat) : Nat := x % 4294967296
def x64Low8 (x : Nat) : Nat := x % 256
def x64Low64 (x : Nat) : Nat := x % 18446744073709551616

def x64Sign32 (x : Nat) : Bool := x64Low32 x ≥ 2147483648
def x64Sign64 (x : Nat) : Bool := x64Low64 x ≥ 9223372036854775808

def x64AddFlags32 (a b r : Nat) : X64Flags :=
  let a32 := x64Low32 a
  let b32 := x64Low32 b
  let r32 := x64Low32 r
  { cf := 4294967296 ≤ a32 + b32
    zf := r32 = 0
    sf := x64Sign32 r32
    of_ := (x64Sign32 a32 == x64Sign32 b32) && (x64Sign32 r32 != x64Sign32 a32) }

def x64SubFlags64 (a b r : Nat) : X64Flags :=
  let a64 := x64Low64 a
  let b64 := x64Low64 b
  let r64 := x64Low64 r
  { cf := a64 < b64
    zf := r64 = 0
    sf := x64Sign64 r64
    of_ := (x64Sign64 a64 != x64Sign64 b64) && (x64Sign64 r64 != x64Sign64 a64) }

def x64SubFlags32 (a b r : Nat) : X64Flags :=
  let a32 := x64Low32 a
  let b32 := x64Low32 b
  let r32 := x64Low32 r
  { cf := a32 < b32
    zf := r32 = 0
    sf := x64Sign32 r32
    of_ := (x64Sign32 a32 != x64Sign32 b32) && (x64Sign32 r32 != x64Sign32 a32) }

def x64AddFlags64 (a b r : Nat) : X64Flags :=
  let a64 := x64Low64 a
  let b64 := x64Low64 b
  let r64 := x64Low64 r
  { cf := 18446744073709551616 ≤ a64 + b64
    zf := r64 = 0
    sf := x64Sign64 r64
    of_ := (x64Sign64 a64 == x64Sign64 b64) && (x64Sign64 r64 != x64Sign64 a64) }

def x64NegFlags32 (a r : Nat) : X64Flags :=
  let a32 := x64Low32 a
  let r32 := x64Low32 r
  { cf := a32 ≠ 0
    zf := r32 = 0
    sf := x64Sign32 r32
    of_ := a32 = 2147483648 }

def x64LogicFlags32 (r : Nat) : X64Flags :=
  let r32 := x64Low32 r
  { cf := false, zf := r32 = 0, sf := x64Sign32 r32, of_ := false }

def x64TestFlags8 (r8 : Nat) : X64Flags :=
  { cf := false, zf := r8 = 0, sf := r8 ≥ 128, of_ := false }

def x64EvalCond (code : Nat) (f : X64Flags) : Bool :=
  match code with
  | 0 => f.of_
  | 1 => !f.of_
  | 2 => f.cf
  | 3 => !f.cf
  | 4 => f.zf
  | 5 => !f.zf
  | 6 => f.cf || f.zf
  | 7 => !f.cf && !f.zf
  | 8 => f.sf
  | 9 => !f.sf
  | 12 => f.sf != f.of_
  | 13 => f.sf == f.of_
  | 14 => f.zf || (f.sf != f.of_)
  | 15 => !f.zf && (f.sf == f.of_)
  | _ => false

def x64GetReg (rs : Nat → Nat) (r : Nat) : Nat := rs r

def x64SetReg (rs : Nat → Nat) (r : Nat) (v : Nat) : Nat → Nat :=
  fun i => if i = r then x64Low64 v else rs i

def x64Branch8 (pc len rel8 : Nat) : Nat :=
  let signed := if rel8 < 128 then rel8 else rel8 + 18446744073709551616 - 256
  (pc + len + signed) % 18446744073709551616

def x64StepInstr (i : X64Instr) (len : Nat) (m : X64State) : Option X64State :=
  match i with
  | .movRR64 dst src =>
      some { m with regs := x64SetReg m.regs dst (x64GetReg m.regs src),
                     pc := m.pc + len }
  | .movRR32 dst src =>
      some { m with regs := x64SetReg m.regs dst (x64Low32 (x64GetReg m.regs src)),
                     pc := m.pc + len }
  | .movImm32 dst imm =>
      some { m with regs := x64SetReg m.regs dst (x64Low32 imm), pc := m.pc + len }
  | .addRR32 dst src =>
      let a := x64GetReg m.regs dst
      let b := x64GetReg m.regs src
      let r := (x64Low32 a + x64Low32 b) % 4294967296
      some { m with regs := x64SetReg m.regs dst r,
                     flags := x64AddFlags32 a b r,
                     pc := m.pc + len }
  | .subRR32 dst src =>
      let a := x64GetReg m.regs dst
      let b := x64GetReg m.regs src
      let r := (x64Low32 a + 4294967296 - x64Low32 b) % 4294967296
      some { m with regs := x64SetReg m.regs dst r,
                     flags := x64SubFlags32 a b r,
                     pc := m.pc + len }
  | .neg32 dst =>
      let a := x64GetReg m.regs dst
      let r := (4294967296 - x64Low32 a) % 4294967296
      some { m with regs := x64SetReg m.regs dst r,
                     flags := x64NegFlags32 a r,
                     pc := m.pc + len }
  | .addRR64 dst src =>
      let a := x64GetReg m.regs dst
      let b := x64GetReg m.regs src
      let r := (x64Low64 a + x64Low64 b) % 18446744073709551616
      some { m with regs := x64SetReg m.regs dst r,
                     flags := x64AddFlags64 a b r,
                     pc := m.pc + len }
  | .subRR64 dst src =>
      let a := x64GetReg m.regs dst
      let b := x64GetReg m.regs src
      let r := (x64Low64 a + 18446744073709551616 - x64Low64 b) % 18446744073709551616
      some { m with regs := x64SetReg m.regs dst r,
                     flags := x64SubFlags64 a b r,
                     pc := m.pc + len }
  | .xorRR32 dst src =>
      let r := (x64Low32 (x64GetReg m.regs dst) ^^^ x64Low32 (x64GetReg m.regs src)) % 4294967296
      some { m with regs := x64SetReg m.regs dst r,
                     flags := x64LogicFlags32 r,
                     pc := m.pc + len }
  | .cmpRR64 dst src =>
      let a := x64GetReg m.regs dst
      let b := x64GetReg m.regs src
      let r := (x64Low64 a + 18446744073709551616 - x64Low64 b) % 18446744073709551616
      some { m with flags := x64SubFlags64 a b r, pc := m.pc + len }
  | .test8 dst src =>
      let r := x64Low8 (x64GetReg m.regs dst) &&& x64Low8 (x64GetReg m.regs src)
      some { m with flags := x64TestFlags8 r, pc := m.pc + len }
  | .movsxd64 dst src =>
      let u := x64Low32 (x64GetReg m.regs src)
      let v := if u ≥ 2147483648 then u + 18446744073709551616 - 4294967296 else u
      some { m with regs := x64SetReg m.regs dst v, pc := m.pc + len }
  | .jcc8 cond rel8 =>
      let next := m.pc + len
      let target := x64Branch8 m.pc len rel8
      some { m with pc := if x64EvalCond cond m.flags then target else next }
  | .jmp8 rel8 =>
      some { m with pc := x64Branch8 m.pc len rel8 }
  | .ret =>
      some { m with mode := .returned, pc := m.pc + len }
  | .syscall =>
      some { m with syscalls := m.syscalls ++ [x64GetReg m.regs 0],
                     pc := m.pc + len }
  | .ud2 =>
      some { m with mode := .faulted }

def x64Step (code : Bytes) (m : X64State) : Option X64State :=
  match decodeX64 (code.drop m.pc) with
  | some (i, len) => x64StepInstr i len m
  | none => none

def runX64 (fuel : Nat) (code : Bytes) (site : Nat → Option (AbiResult Unit))
    (m : X64State) : Outcome :=
  match fuel with
  | 0 => .outOfFuel m.syscalls
  | f + 1 =>
    match m.mode with
    | .returned => .done (x64GetReg m.regs 0) m.syscalls
    | .faulted => .fault m.syscalls
    | .running =>
      match site m.pc with
      | some r =>
        match r with
        | .trap c => .trap c m.syscalls
        | .fatal msg => .fatal msg m.syscalls
        | .ok _ => .fault m.syscalls
      | none =>
        match x64Step code m with
        | some m' => runX64 f code site m'
        | none => .fault m.syscalls

/-! ## AArch64 bounded machine -/

structure A64Flags where
  n : Bool
  z : Bool
  c : Bool
  v : Bool
  deriving DecidableEq, BEq, Repr

def a64NoFlags : A64Flags :=
  { n := false, z := false, c := false, v := false }

inductive A64Mode where
  | running
  | returned
  deriving DecidableEq, BEq, Repr

structure A64State where
  pc : Nat
  regs : Nat → Nat
  flags : A64Flags
  syscalls : List Nat
  mode : A64Mode

inductive A64Instr where
  | cmp64 (rn rm : Nat)
  | adds32 (rd rn rm : Nat)
  | subs32 (rd rn rm : Nat)
  | adds64 (rd rn rm : Nat)
  | subs64 (rd rn rm : Nat)
  | andByteMask (rd rn : Nat)
  | cbz32 (rt : Nat) (imm19 : Nat)
  | sxtw (rd rn : Nat)
  | movx (rd rm : Nat)
  | movw (rd rm : Nat)
  | movz32 (rd imm16 hw : Nat)
  | ubfm (rd rn lsb width : Nat)
  | orrShift (rd rn rm sh : Nat)
  | subImm64 (rd rn imm12 : Nat)
  | movz64 (rd imm16 hw : Nat)
  | b (imm26 : Nat)
  | bCond (cond : Nat) (imm19 : Nat)
  | svc (imm16 : Nat)
  | ret
  | nop
  deriving DecidableEq, BEq, Repr

def a64Bits (w lo width : Nat) : Nat := (w / 2 ^ lo) % 2 ^ width

def a64Sign32 (x : Nat) : Bool := x % 4294967296 ≥ 2147483648
def a64Sign64 (x : Nat) : Bool := x % 18446744073709551616 ≥ 9223372036854775808

/-- Fail-closed AArch64 word decoder for the modelled helper instructions. -/
def decodeA64Word (w0 : Nat) : Option A64Instr :=
  let w := w0 % 4294967296
  if (w &&& 0xFFC00000) = 0xD3400000 then
    let rd := a64Bits w 0 5
    let rn := a64Bits w 5 5
    let immr := a64Bits w 16 6
    let imms := a64Bits w 10 6
    if immr ≤ imms then some (.ubfm rd rn immr (imms - immr + 1)) else none
  else if (w &&& 0xFFE0FFE0) = 0xAA0003E0 then
    some (.movx (a64Bits w 0 5) (a64Bits w 16 5))
  else if (w &&& 0xFFE0FC00) = 0x2B000000 then
    some (.adds32 (a64Bits w 0 5) (a64Bits w 5 5) (a64Bits w 16 5))
  else if (w &&& 0xFFE0FC00) = 0x6B000000 then
    some (.subs32 (a64Bits w 0 5) (a64Bits w 5 5) (a64Bits w 16 5))
  else if (w &&& 0xFFE0FC00) = 0xAB000000 then
    some (.adds64 (a64Bits w 0 5) (a64Bits w 5 5) (a64Bits w 16 5))
  else if (w &&& 0xFFE0FC00) = 0x12001C00 then
    some (.andByteMask (a64Bits w 0 5) (a64Bits w 5 5))
  else if (w &&& 0x7F000000) = 0x34000000 then
    some (.cbz32 (a64Bits w 0 5) (a64Bits w 5 19))
  else if (w &&& 0xFFFFFC00) = 0x93407C00 then
    some (.sxtw (a64Bits w 0 5) (a64Bits w 5 5))
  else if (w &&& 0xFFE0001F) = 0xEB00001F then
    some (.cmp64 (a64Bits w 5 5) (a64Bits w 16 5))
  else if (w &&& 0xFFE0FC00) = 0xEB000000 then
    some (.subs64 (a64Bits w 0 5) (a64Bits w 5 5) (a64Bits w 16 5))
  else if (w &&& 0xFFE00000) = 0xAA000000 then
    some (.orrShift (a64Bits w 0 5) (a64Bits w 5 5) (a64Bits w 16 5)
      (a64Bits w 10 6))
  else if (w &&& 0xFFE0FFE0) = 0x2A0003E0 then
    some (.movw (a64Bits w 0 5) (a64Bits w 16 5))
  else if (w &&& 0xFF800000) = 0xD1000000 then
    some (.subImm64 (a64Bits w 0 5) (a64Bits w 5 5) (a64Bits w 10 12))
  else if (w &&& 0xFF800000) = 0xD2800000 then
    some (.movz64 (a64Bits w 0 5) (a64Bits w 5 16) (a64Bits w 21 2))
  else if (w &&& 0xFF800000) = 0x52800000 then
    some (.movz32 (a64Bits w 0 5) (a64Bits w 5 16) (a64Bits w 21 2))
  else if (w &&& 0xFFE0001F) = 0xD4000001 then
    some (.svc (a64Bits w 5 16))
  else if (w &&& 0xFF000010) = 0x54000000 then
    some (.bCond (a64Bits w 0 4) (a64Bits w 5 19))
  else if (w &&& 0xFC000000) = 0x14000000 then
    some (.b (a64Bits w 0 26))
  else if w = 0xD65F03C0 then some .ret
  else if w = 0xD503201F then some .nop
  else none

def decodeA64 (bs : Bytes) : Option (A64Instr × Nat) :=
  match bs with
  | b0 :: b1 :: b2 :: b3 :: _ =>
    if isByte b0 ∧ isByte b1 ∧ isByte b2 ∧ isByte b3 then
      let w := b0 + 256 * b1 + 65536 * b2 + 16777216 * b3
      match decodeA64Word w with
      | some i => some (i, 4)
      | none => none
    else none
  | _ => none

def a64Get (rs : Nat → Nat) (r : Nat) : Nat :=
  if r = 31 then 0 else rs r

def a64Set (rs : Nat → Nat) (r : Nat) (v : Nat) : Nat → Nat :=
  if r = 31 then rs else fun i => if i = r then v % 18446744073709551616 else rs i

def a64AddFlags32 (a b r : Nat) : A64Flags :=
  let a32 := a % 4294967296
  let b32 := b % 4294967296
  let r32 := r % 4294967296
  { n := r32 ≥ 2147483648
    z := r32 = 0
    c := 4294967296 ≤ a32 + b32
    v := (a64Sign32 a32 == a64Sign32 b32) && (a64Sign32 r32 != a64Sign32 a32) }

def a64SubFlags64 (a b r : Nat) : A64Flags :=
  let a64 := a % 18446744073709551616
  let b64 := b % 18446744073709551616
  let r64 := r % 18446744073709551616
  { n := r64 ≥ 9223372036854775808
    z := r64 = 0
    c := a64 ≥ b64
    v := (a64Sign64 a64 != a64Sign64 b64) && (a64Sign64 r64 != a64Sign64 a64) }

def a64SubFlags32 (a b r : Nat) : A64Flags :=
  let a32 := a % 4294967296
  let b32 := b % 4294967296
  let r32 := r % 4294967296
  { n := r32 ≥ 2147483648
    z := r32 = 0
    c := a32 ≥ b32
    v := (a64Sign32 a32 != a64Sign32 b32) && (a64Sign32 r32 != a64Sign32 a32) }

def a64AddFlags64 (a b r : Nat) : A64Flags :=
  let a64 := a % 18446744073709551616
  let b64 := b % 18446744073709551616
  let r64 := r % 18446744073709551616
  { n := r64 ≥ 9223372036854775808
    z := r64 = 0
    c := 18446744073709551616 ≤ a64 + b64
    v := (a64Sign64 a64 == a64Sign64 b64) && (a64Sign64 r64 != a64Sign64 a64) }

def a64EvalCond (cond : Nat) (f : A64Flags) : Bool :=
  match cond with
  | 0 => f.z
  | 1 => !f.z
  | 2 => f.c
  | 3 => !f.c
  | 4 => f.n
  | 5 => !f.n
  | 6 => f.v
  | 7 => !f.v
  | 8 => f.c && !f.z
  | 9 => !f.c || f.z
  | 10 => f.n == f.v
  | 11 => f.n != f.v
  | 12 => !f.z && (f.n == f.v)
  | 13 => f.z || (f.n != f.v)
  | _ => true

def a64SignedOffset (imm bitsN : Nat) : Int :=
  let half := 2 ^ (bitsN - 1)
  let v := imm % 2 ^ bitsN
  if v < half then (v : Int) else (v : Int) - (2 ^ bitsN : Nat)

def a64BranchTarget (pc imm bitsN : Nat) : Nat :=
  let off := a64SignedOffset imm bitsN * 4
  let v := (pc : Int) + off
  if v < 0 then 0 else Int.toNat v % 18446744073709551616

def a64StepInstr (i : A64Instr) (len : Nat) (m : A64State) : Option A64State :=
  match i with
  | .cmp64 rn rm =>
      let a := a64Get m.regs rn
      let b := a64Get m.regs rm
      let r := (a + 18446744073709551616 - b) % 18446744073709551616
      some { m with flags := a64SubFlags64 a b r, pc := m.pc + len }
  | .adds32 rd rn rm =>
      let a := a64Get m.regs rn
      let b := a64Get m.regs rm
      let r := (a % 4294967296 + b % 4294967296) % 4294967296
      some { m with regs := a64Set m.regs rd r,
                     flags := a64AddFlags32 a b r,
                     pc := m.pc + len }
  | .subs32 rd rn rm =>
      let a := a64Get m.regs rn
      let b := a64Get m.regs rm
      let r := (a % 4294967296 + 4294967296 - b % 4294967296) % 4294967296
      some { m with regs := a64Set m.regs rd r,
                     flags := a64SubFlags32 a b r,
                     pc := m.pc + len }
  | .adds64 rd rn rm =>
      let a := a64Get m.regs rn
      let b := a64Get m.regs rm
      let r := (a % 18446744073709551616 + b % 18446744073709551616) % 18446744073709551616
      some { m with regs := a64Set m.regs rd r,
                     flags := a64AddFlags64 a b r,
                     pc := m.pc + len }
  | .subs64 rd rn rm =>
      let a := a64Get m.regs rn
      let b := a64Get m.regs rm
      let r := (a % 18446744073709551616 + 18446744073709551616 -
        b % 18446744073709551616) % 18446744073709551616
      some { m with regs := a64Set m.regs rd r,
                     flags := a64SubFlags64 a b r,
                     pc := m.pc + len }
  | .andByteMask rd rn =>
      let v := a64Get m.regs rn % 256
      some { m with regs := a64Set m.regs rd v, pc := m.pc + len }
  | .cbz32 rt imm19 =>
      let next := m.pc + len
      let target := a64BranchTarget m.pc imm19 19
      let v := a64Get m.regs rt % 4294967296
      some { m with pc := if v = 0 then target else next }
  | .sxtw rd rn =>
      let u := a64Get m.regs rn % 4294967296
      let v := if u ≥ 2147483648 then u + 18446744073709551616 - 4294967296 else u
      some { m with regs := a64Set m.regs rd v, pc := m.pc + len }
  | .movx rd rm =>
      some { m with regs := a64Set m.regs rd (a64Get m.regs rm), pc := m.pc + len }
  | .movw rd rm =>
      some { m with regs := a64Set m.regs rd (a64Get m.regs rm % 4294967296),
                     pc := m.pc + len }
  | .movz32 rd imm16 hw =>
      let v := ((imm16 % 65536) * 2 ^ (hw * 16)) % 4294967296
      some { m with regs := a64Set m.regs rd v, pc := m.pc + len }
  | .ubfm rd rn lsb width =>
      let v := (a64Get m.regs rn / 2 ^ lsb) % 2 ^ width
      some { m with regs := a64Set m.regs rd v, pc := m.pc + len }
  | .orrShift rd rn rm sh =>
      let v := a64Get m.regs rn ||| ((a64Get m.regs rm * 2 ^ sh) % 18446744073709551616)
      some { m with regs := a64Set m.regs rd v, pc := m.pc + len }
  | .subImm64 rd rn imm12 =>
      let v := (a64Get m.regs rn + 18446744073709551616 - imm12) % 18446744073709551616
      some { m with regs := a64Set m.regs rd v, pc := m.pc + len }
  | .movz64 rd imm16 hw =>
      let v := ((imm16 % 65536) * 2 ^ (hw * 16)) % 18446744073709551616
      some { m with regs := a64Set m.regs rd v, pc := m.pc + len }
  | .b imm26 =>
      some { m with pc := a64BranchTarget m.pc imm26 26 }
  | .bCond cond imm19 =>
      let next := m.pc + len
      let target := a64BranchTarget m.pc imm19 19
      some { m with pc := if a64EvalCond cond m.flags then target else next }
  | .svc _ =>
      some { m with syscalls := m.syscalls ++ [a64Get m.regs 8],
                     pc := m.pc + len }
  | .ret =>
      some { m with mode := .returned, pc := m.pc + len }
  | .nop =>
      some { m with pc := m.pc + len }

def a64Step (code : Bytes) (m : A64State) : Option A64State :=
  match decodeA64 (code.drop m.pc) with
  | some (i, len) => a64StepInstr i len m
  | none => none

def runA64Reg (fuel : Nat) (code : Bytes) (site : Nat → Option (AbiResult Unit))
    (resultReg : Nat) (m : A64State) : Outcome :=
  match fuel with
  | 0 => .outOfFuel m.syscalls
  | f + 1 =>
    match m.mode with
    | .returned => .done (a64Get m.regs resultReg) m.syscalls
    | .running =>
      match site m.pc with
      | some r =>
        match r with
        | .trap c => .trap c m.syscalls
        | .fatal msg => .fatal msg m.syscalls
        | .ok _ => .fault m.syscalls
      | none =>
        match a64Step code m with
        | some m' => runA64Reg f code site resultReg m'
        | none => .fault m.syscalls

def runA64 (fuel : Nat) (code : Bytes) (site : Nat → Option (AbiResult Unit))
    (m : A64State) : Outcome :=
  runA64Reg fuel code site 0 m

def x64StepN : Nat → Bytes → X64State → Option X64State
  | 0, _, m => some m
  | n + 1, code, m =>
      match x64Step code m with
      | none => none
      | some m' => x64StepN n code m'

def a64StepN : Nat → Bytes → A64State → Option A64State
  | 0, _, m => some m
  | n + 1, code, m =>
      match a64Step code m with
      | none => none
      | some m' => a64StepN n code m'

/-! ## Exact assembled byte sequences (from the real helpers) -/

/-- x86-64 `lang_rt_bounds`: `cmp rdi,rsi; jb ok; jmp trap; ok: ret; trap: ud2`. -/
def x64BoundsBytes : Bytes :=
  [0x48, 0x39, 0xF7, 0x72, 0x02, 0xEB, 0x01, 0xC3, 0x0F, 0x0B]
/-- x86-64 `lang_rt_add_i32` body with `jo` to the overflow trap stub. -/
def x64AddI32Bytes : Bytes :=
  [0x89, 0xF8, 0x01, 0xF0, 0x70, 0x04, 0x48, 0x63, 0xC0, 0xC3, 0x0F, 0x0B]
/-- x86-64 `lang_rt_assert` body with `jz` to the fatal stub. -/
def x64AssertBytes : Bytes :=
  [0x40, 0x84, 0xFF, 0x74, 0x01, 0xC3, 0x0F, 0x0B]
/-- x86-64 `lang_rt_str_len` (`LangStr` len in `rsi`). -/
def x64StrLenBytes : Bytes :=
  [0x48, 0x89, 0xF0, 0xC3]
/-- x86-64 `lang_rt_exit` syscall tail (`mov eax,231; syscall; ud2`). -/
def x64ExitTailBytes : Bytes :=
  [0xB8, 0xE7, 0x00, 0x00, 0x00, 0x0F, 0x05, 0x0F, 0x0B]
/-- x86-64 `lang_rt_sub_i32` body with `jo` to the overflow trap stub. -/
def x64SubI32Bytes : Bytes :=
  [0x89, 0xF8, 0x29, 0xF0, 0x70, 0x04, 0x48, 0x63, 0xC0, 0xC3, 0x0F, 0x0B]
/-- x86-64 `lang_rt_neg_i32` body with `jo` to the overflow trap stub. -/
def x64NegI32Bytes : Bytes :=
  [0x89, 0xF8, 0xF7, 0xD8, 0x70, 0x04, 0x48, 0x63, 0xC0, 0xC3, 0x0F, 0x0B]
/-- x86-64 `lang_rt_add_i64` body with `jo` to the overflow trap stub. -/
def x64AddI64Bytes : Bytes :=
  [0x48, 0x89, 0xF8, 0x48, 0x01, 0xF0, 0x70, 0x01, 0xC3, 0x0F, 0x0B]
/-- x86-64 `lang_rt_sub_i64` body with `jo` to the overflow trap stub. -/
def x64SubI64Bytes : Bytes :=
  [0x48, 0x89, 0xF8, 0x48, 0x29, 0xF0, 0x70, 0x01, 0xC3, 0x0F, 0x0B]
/-- x86-64 `lang_rt_abi_version` (`mov eax,6; ret`). -/
def x64AbiVersionBytes : Bytes := [0xB8, 0x06, 0x00, 0x00, 0x00, 0xC3]
/-- x86-64 `lang_rt_futex_wake` (`mov edx,esi; mov esi,1; zero r10/r8/r9;
mov eax,202; syscall; ret`). -/
def x64FutexWakeBytes : Bytes :=
  [0x89, 0xF2, 0xBE, 0x01, 0x00, 0x00, 0x00, 0x45, 0x31, 0xD2,
   0x45, 0x31, 0xC0, 0x45, 0x31, 0xC9, 0xB8, 0xCA, 0x00, 0x00, 0x00,
   0x0F, 0x05, 0xC3]

/-- AArch64 `lang_rt_bounds` words (`cmp x0,x1; b.lo ok; b trap; ret; nop`). -/
def a64BoundsBytes : Bytes :=
  [0x1F, 0x00, 0x01, 0xEB,
   0x43, 0x00, 0x00, 0x54,
   0x02, 0x00, 0x00, 0x14,
   0xC0, 0x03, 0x5F, 0xD6,
   0x1F, 0x20, 0x03, 0xD5]
/-- AArch64 `lang_rt_add_i32` words (`adds w2,w0,w1; b.vs trap; sxtw x0,w2; ret; nop`). -/
def a64AddI32Bytes : Bytes :=
  [0x02, 0x00, 0x01, 0x2B,
   0x66, 0x00, 0x00, 0x54,
   0x40, 0x7C, 0x40, 0x93,
   0xC0, 0x03, 0x5F, 0xD6,
   0x1F, 0x20, 0x03, 0xD5]
/-- AArch64 `lang_rt_str_len` (`mov x0,x1; ret`). -/
def a64StrLenBytes : Bytes :=
  [0xE0, 0x03, 0x01, 0xAA, 0xC0, 0x03, 0x5F, 0xD6]
/-- AArch64 `.Lhandle_acquire` slot reconstruction sequence. -/
def a64HandleDecodeBytes : Bytes :=
  [0x77, 0x2E, 0x40, 0xD3,
   0x78, 0xBA, 0x6B, 0xD3,
   0xF7, 0x32, 0x18, 0xAA,
   0x78, 0xCA, 0x6F, 0xD3,
   0xF7, 0x42, 0x18, 0xAA,
   0xC0, 0x03, 0x5F, 0xD6]
/-- AArch64 `.Lalloc_core` small-class index (`lsr x21,x19,#4; sub x21,x21,#1; ret`). -/
def a64SizeClassBytes : Bytes :=
  [0x75, 0xFE, 0x44, 0xD3,
   0xB5, 0x06, 0x00, 0xD1,
   0xC0, 0x03, 0x5F, 0xD6]
/-- AArch64 `lang_rt_exit` syscall tail (`mov x8,94; svc #0; b .`). -/
def a64ExitTailBytes : Bytes :=
  [0xC8, 0x0B, 0x80, 0xD2,
   0x01, 0x00, 0x00, 0xD4,
   0x00, 0x00, 0x00, 0x14]
/-- AArch64 `lang_rt_sub_i32` (`subs w2,w0,w1; b.vs; sxtw x0,w2; ret; nop`). -/
def a64SubI32Bytes : Bytes :=
  [0x02, 0x00, 0x01, 0x6B,
   0x66, 0x00, 0x00, 0x54,
   0x40, 0x7C, 0x40, 0x93,
   0xC0, 0x03, 0x5F, 0xD6,
   0x1F, 0x20, 0x03, 0xD5]
/-- AArch64 `lang_rt_neg_i32` (`subs w2,wzr,w0; b.vs; sxtw x0,w2; ret; nop`). -/
def a64NegI32Bytes : Bytes :=
  [0xE2, 0x03, 0x00, 0x6B,
   0x66, 0x00, 0x00, 0x54,
   0x40, 0x7C, 0x40, 0x93,
   0xC0, 0x03, 0x5F, 0xD6,
   0x1F, 0x20, 0x03, 0xD5]
/-- AArch64 `lang_rt_add_i64` (`adds x2,x0,x1; b.vs; mov x0,x2; ret; nop`). -/
def a64AddI64Bytes : Bytes :=
  [0x02, 0x00, 0x01, 0xAB,
   0x66, 0x00, 0x00, 0x54,
   0xE0, 0x03, 0x02, 0xAA,
   0xC0, 0x03, 0x5F, 0xD6,
   0x1F, 0x20, 0x03, 0xD5]
/-- AArch64 `lang_rt_sub_i64` (`subs x2,x0,x1; b.vs; mov x0,x2; ret; nop`). -/
def a64SubI64Bytes : Bytes :=
  [0x02, 0x00, 0x01, 0xEB,
   0x66, 0x00, 0x00, 0x54,
   0xE0, 0x03, 0x02, 0xAA,
   0xC0, 0x03, 0x5F, 0xD6,
   0x1F, 0x20, 0x03, 0xD5]
/-- AArch64 `lang_rt_assert` (`and w1,w0,#0xff; cbz w1,fail; ret; nop`). -/
def a64AssertBytes : Bytes :=
  [0x01, 0x1C, 0x00, 0x12,
   0x41, 0x00, 0x00, 0x34,
   0xC0, 0x03, 0x5F, 0xD6,
   0x1F, 0x20, 0x03, 0xD5]
/-- AArch64 `lang_rt_abi_version` (`mov x0,6; ret`). -/
def a64AbiVersionBytes : Bytes :=
  [0xC0, 0x00, 0x80, 0xD2, 0xC0, 0x03, 0x5F, 0xD6]
/-- AArch64 `lang_rt_futex_wake` (`mov w2,w1; mov w1,1; mov x4,0;
mov x5,0; mov x8,98; svc #0; ret`). -/
def a64FutexWakeBytes : Bytes :=
  [0xE2, 0x03, 0x01, 0x2A,
   0x21, 0x00, 0x80, 0x52,
   0x04, 0x00, 0x80, 0xD2,
   0x05, 0x00, 0x80, 0xD2,
   0x48, 0x0C, 0x80, 0xD2,
   0x01, 0x00, 0x00, 0xD4,
   0xC0, 0x03, 0x5F, 0xD6]

def x64State0 (regs : Nat → Nat) : X64State :=
  { pc := 0, regs := regs, flags := x64NoFlags, syscalls := [], mode := .running }

def a64State0 (regs : Nat → Nat) : A64State :=
  { pc := 0, regs := regs, flags := a64NoFlags, syscalls := [], mode := .running }

def oneReg (idx val : Nat) : Nat → Nat := fun i => if i = idx then val else 0

/-- x86-64 register numbers used by the modelled helpers. -/
def x64Rax : Nat := 0
def x64Rsi : Nat := 6
def x64Rdi : Nat := 7

/-- AArch64 register numbers used by the modelled helpers. -/
def a64X0 : Nat := 0
def a64X1 : Nat := 1
def a64W2 : Nat := 2
def a64X8 : Nat := 8
def a64X19 : Nat := 19
def a64X21 : Nat := 21
def a64X23 : Nat := 23

/-! ## Decode #guard examples from the real instruction encodings -/

#guard decodeX64 x64BoundsBytes = some (.cmpRR64 7 6, 3)
#guard decodeX64 (x64BoundsBytes.drop 3) = some (.jcc8 2 2, 2)
#guard decodeX64 (x64BoundsBytes.drop 5) = some (.jmp8 1, 2)
#guard decodeX64 (x64BoundsBytes.drop 7) = some (.ret, 1)
#guard decodeX64 x64AddI32Bytes = some (.movRR32 0 7, 2)
#guard decodeX64 (x64AddI32Bytes.drop 2) = some (.addRR32 0 6, 2)
#guard decodeX64 (x64AddI32Bytes.drop 4) = some (.jcc8 0 4, 2)
#guard decodeX64 (x64AddI32Bytes.drop 6) = some (.movsxd64 0 0, 3)
#guard decodeX64 x64AssertBytes = some (.test8 7 7, 3)
#guard decodeX64 x64StrLenBytes = some (.movRR64 0 6, 3)
#guard decodeX64 x64ExitTailBytes = some (.movImm32 0 231, 5)
#guard decodeX64 (x64ExitTailBytes.drop 5) = some (.syscall, 2)

#guard decodeA64 a64BoundsBytes = some (.cmp64 0 1, 4)
#guard decodeA64 (a64BoundsBytes.drop 4) = some (.bCond 3 2, 4)
#guard decodeA64 (a64BoundsBytes.drop 8) = some (.b 2, 4)
#guard decodeA64 (a64BoundsBytes.drop 12) = some (.ret, 4)
#guard decodeA64 a64AddI32Bytes = some (.adds32 2 0 1, 4)
#guard decodeA64 (a64AddI32Bytes.drop 4) = some (.bCond 6 3, 4)
#guard decodeA64 (a64AddI32Bytes.drop 8) = some (.sxtw 0 2, 4)
#guard decodeA64 a64StrLenBytes = some (.movx 0 1, 4)
#guard decodeA64 a64HandleDecodeBytes = some (.ubfm 23 19 0 12, 4)
#guard decodeA64 (a64HandleDecodeBytes.drop 4) = some (.ubfm 24 19 43 4, 4)
#guard decodeA64 (a64HandleDecodeBytes.drop 8) = some (.orrShift 23 23 24 12, 4)
#guard decodeA64 (a64HandleDecodeBytes.drop 12) = some (.ubfm 24 19 47 4, 4)
#guard decodeA64 (a64HandleDecodeBytes.drop 16) = some (.orrShift 23 23 24 16, 4)
#guard decodeA64 a64SizeClassBytes = some (.ubfm 21 19 4 60, 4)
#guard decodeA64 (a64SizeClassBytes.drop 4) = some (.subImm64 21 21 1, 4)
#guard decodeA64 a64ExitTailBytes = some (.movz64 8 94 0, 4)
#guard decodeA64 (a64ExitTailBytes.drop 4) = some (.svc 0, 4)
#guard decodeA64 (a64ExitTailBytes.drop 8) = some (.b 0, 4)

/-! ## Execution #guard examples -/

#guard runX64 8 x64BoundsBytes (fun pc => if pc = 8 then some (.trap .r0001) else none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 7 then 5 else if i = 6 then 10 else 0 }
    = .done 0 []
#guard runX64 8 x64BoundsBytes (fun pc => if pc = 8 then some (.trap .r0001) else none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 7 then 10 else if i = 6 then 5 else 0 }
    = .trap .r0001 []

#guard runX64 8 x64AddI32Bytes (fun pc => if pc = 10 then some (.trap .r0002) else none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 7 then 2 else if i = 6 then 3 else 0 }
    = .done 5 []
#guard runX64 8 x64AddI32Bytes (fun pc => if pc = 10 then some (.trap .r0002) else none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 7 then 2147483647 else if i = 6 then 1 else 0 }
    = .trap .r0002 []

#guard runX64 6 x64AssertBytes (fun pc => if pc = 6 then some (.fatal "assertion failed") else none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 7 then 1 else 0 }
    = .done 0 []
#guard runX64 6 x64AssertBytes (fun pc => if pc = 6 then some (.fatal "assertion failed") else none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 7 then 256 else 0 }
    = .fatal "assertion failed" []

#guard runX64 6 x64StrLenBytes (fun _ => none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 6 then 42 else 0 }
    = .done 42 []

#guard runX64 6 x64ExitTailBytes (fun _ => none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 7 then 101 else 0 }
    = .fault [231]

#guard runA64 8 a64BoundsBytes (fun pc => if pc = 16 then some (.trap .r0001) else none)
    { a64State0 (fun _ => 0) with regs := fun i => if i = 0 then 5 else if i = 1 then 10 else 0 }
    = .done 5 []
#guard runA64 8 a64BoundsBytes (fun pc => if pc = 16 then some (.trap .r0001) else none)
    { a64State0 (fun _ => 0) with regs := fun i => if i = 0 then 10 else if i = 1 then 5 else 0 }
    = .trap .r0001 []

#guard runA64 8 a64AddI32Bytes (fun pc => if pc = 16 then some (.trap .r0002) else none)
    { a64State0 (fun _ => 0) with regs := fun i => if i = 0 then 2 else if i = 1 then 3 else 0 }
    = .done 5 []
#guard runA64 8 a64AddI32Bytes (fun pc => if pc = 16 then some (.trap .r0002) else none)
    { a64State0 (fun _ => 0) with regs := fun i => if i = 0 then 2147483647 else if i = 1 then 1 else 0 }
    = .trap .r0002 []

#guard runA64 6 a64StrLenBytes (fun _ => none)
    { a64State0 (fun _ => 0) with regs := fun i => if i = 1 then 42 else 0 }
    = .done 42 []

#guard runA64Reg 8 a64HandleDecodeBytes (fun _ => none) 23
    { a64State0 (fun _ => 0) with regs := fun i => if i = 19 then 1234567890123 else 0 }
    = .done (decodeSlotRaw 1234567890123) []

#guard runA64Reg 6 a64SizeClassBytes (fun _ => none) 21
    { a64State0 (fun _ => 0) with regs := fun i => if i = 19 then 48 else 0 }
    = .done 2 []

#guard runA64 6 a64ExitTailBytes (fun _ => none) (a64State0 (fun _ => 0))
    = .outOfFuel [94]

#guard decodeX64 x64SubI32Bytes = some (.movRR32 0 7, 2)
#guard decodeX64 (x64SubI32Bytes.drop 2) = some (.subRR32 0 6, 2)
#guard decodeX64 (x64SubI32Bytes.drop 4) = some (.jcc8 0 4, 2)
#guard decodeX64 x64NegI32Bytes = some (.movRR32 0 7, 2)
#guard decodeX64 (x64NegI32Bytes.drop 2) = some (.neg32 0, 2)
#guard decodeX64 (x64NegI32Bytes.drop 4) = some (.jcc8 0 4, 2)
#guard decodeX64 x64AddI64Bytes = some (.movRR64 0 7, 3)
#guard decodeX64 (x64AddI64Bytes.drop 3) = some (.addRR64 0 6, 3)
#guard decodeX64 (x64AddI64Bytes.drop 6) = some (.jcc8 0 1, 2)
#guard decodeX64 x64SubI64Bytes = some (.movRR64 0 7, 3)
#guard decodeX64 (x64SubI64Bytes.drop 3) = some (.subRR64 0 6, 3)
#guard decodeX64 x64AbiVersionBytes = some (.movImm32 0 6, 5)
#guard decodeX64 (x64AbiVersionBytes.drop 5) = some (.ret, 1)
#guard decodeX64 x64FutexWakeBytes = some (.movRR32 2 6, 2)
#guard decodeX64 (x64FutexWakeBytes.drop 2) = some (.movImm32 6 1, 5)
#guard decodeX64 (x64FutexWakeBytes.drop 7) = some (.xorRR32 10 10, 3)
#guard decodeX64 (x64FutexWakeBytes.drop 10) = some (.xorRR32 8 8, 3)
#guard decodeX64 (x64FutexWakeBytes.drop 13) = some (.xorRR32 9 9, 3)
#guard decodeX64 (x64FutexWakeBytes.drop 16) = some (.movImm32 0 202, 5)
#guard decodeX64 (x64FutexWakeBytes.drop 21) = some (.syscall, 2)
#guard decodeX64 (x64FutexWakeBytes.drop 23) = some (.ret, 1)

#guard decodeA64 a64SubI32Bytes = some (.subs32 2 0 1, 4)
#guard decodeA64 a64NegI32Bytes = some (.subs32 2 31 0, 4)
#guard decodeA64 a64AddI64Bytes = some (.adds64 2 0 1, 4)
#guard decodeA64 a64SubI64Bytes = some (.subs64 2 0 1, 4)
#guard decodeA64 a64AssertBytes = some (.andByteMask 1 0, 4)
#guard decodeA64 (a64AssertBytes.drop 4) = some (.cbz32 1 2, 4)
#guard decodeA64 a64AbiVersionBytes = some (.movz64 0 6 0, 4)
#guard decodeA64 a64FutexWakeBytes = some (.movw 2 1, 4)
#guard decodeA64 (a64FutexWakeBytes.drop 4) = some (.movz32 1 1 0, 4)
#guard decodeA64 (a64FutexWakeBytes.drop 8) = some (.movz64 4 0 0, 4)
#guard decodeA64 (a64FutexWakeBytes.drop 12) = some (.movz64 5 0 0, 4)
#guard decodeA64 (a64FutexWakeBytes.drop 16) = some (.movz64 8 98 0, 4)
#guard decodeA64 (a64FutexWakeBytes.drop 20) = some (.svc 0, 4)
#guard decodeA64 (a64FutexWakeBytes.drop 24) = some (.ret, 4)

#guard runX64 8 x64SubI32Bytes (fun pc => if pc = 10 then some (.trap .r0002) else none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 7 then 3 else if i = 6 then 5 else 0 }
    = .done 18446744073709551614 []
#guard runX64 8 x64SubI32Bytes (fun pc => if pc = 10 then some (.trap .r0002) else none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 7 then 4294967295 else if i = 6 then 0 else 0 }
    = .done 18446744073709551615 []
#guard runX64 8 x64NegI32Bytes (fun pc => if pc = 10 then some (.trap .r0002) else none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 7 then 5 else 0 }
    = .done 18446744073709551611 []
#guard runX64 8 x64NegI32Bytes (fun pc => if pc = 10 then some (.trap .r0002) else none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 7 then 2147483648 else 0 }
    = .trap .r0002 []
#guard runX64 8 x64AddI64Bytes (fun pc => if pc = 9 then some (.trap .r0002) else none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 7 then 2 else if i = 6 then 3 else 0 }
    = .done 5 []
#guard runX64 8 x64SubI64Bytes (fun pc => if pc = 9 then some (.trap .r0002) else none)
    { x64State0 (fun _ => 0) with regs := fun i => if i = 7 then 3 else if i = 6 then 5 else 0 }
    = .done 18446744073709551614 []
#guard runX64 6 x64AbiVersionBytes (fun _ => none) (x64State0 (fun _ => 0))
    = .done 6 []
#guard runX64 12 x64FutexWakeBytes (fun _ => none)
    { x64State0 (fun _ => 0) with regs := fun i =>
      if i = 7 then 4096 else if i = 6 then 3 else 0 }
    = .done 202 [202]
#guard runA64 8 a64SubI32Bytes (fun pc => if pc = 16 then some (.trap .r0002) else none)
    { a64State0 (fun _ => 0) with regs := fun i => if i = 0 then 3 else if i = 1 then 5 else 0 }
    = .done 18446744073709551614 []
#guard runA64 8 a64NegI32Bytes (fun pc => if pc = 16 then some (.trap .r0002) else none)
    { a64State0 (fun _ => 0) with regs := fun i => if i = 0 then 2147483648 else 0 }
    = .trap .r0002 []
#guard runA64 8 a64AddI64Bytes (fun pc => if pc = 16 then some (.trap .r0002) else none)
    { a64State0 (fun _ => 0) with regs := fun i => if i = 0 then 2 else if i = 1 then 3 else 0 }
    = .done 5 []
#guard runA64 6 a64AssertBytes (fun pc => if pc = 12 then some (.fatal "assertion failed") else none)
    { a64State0 (fun _ => 0) with regs := fun i => if i = 0 then 1 else 0 }
    = .done 1 []
#guard runA64 6 a64AssertBytes (fun pc => if pc = 12 then some (.fatal "assertion failed") else none)
    { a64State0 (fun _ => 0) with regs := fun i => if i = 0 then 256 else 0 }
    = .fatal "assertion failed" []
#guard runA64 6 a64AbiVersionBytes (fun _ => none) (a64State0 (fun _ => 0))
    = .done 6 []
#guard runA64 12 a64FutexWakeBytes (fun _ => none)
    { a64State0 (fun _ => 0) with regs := fun i =>
      if i = 0 then 4096 else if i = 1 then 3 else 0 }
    = .done 4096 [98]

end Lore.RuntimeAbiMachine
