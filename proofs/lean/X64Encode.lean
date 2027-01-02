import Std

namespace Lore.X64Encode

/-- General-purpose x86-64 register numbers (0..15). -/
structure Reg where
  num : Nat
  h : num < 16
  deriving Repr, DecidableEq

def rax : Reg := ⟨0, by decide⟩
def rcx : Reg := ⟨1, by decide⟩
def rdx : Reg := ⟨2, by decide⟩
def rbx : Reg := ⟨3, by decide⟩
def rsp : Reg := ⟨4, by decide⟩
def rbp : Reg := ⟨5, by decide⟩
def rsi : Reg := ⟨6, by decide⟩
def rdi : Reg := ⟨7, by decide⟩
def r8  : Reg := ⟨8, by decide⟩
def r9  : Reg := ⟨9, by decide⟩
def r10 : Reg := ⟨10, by decide⟩
def r11 : Reg := ⟨11, by decide⟩
def r12 : Reg := ⟨12, by decide⟩
def r13 : Reg := ⟨13, by decide⟩
def r14 : Reg := ⟨14, by decide⟩
def r15 : Reg := ⟨15, by decide⟩

/-- Set bit `bit` of a byte. -/
def setBit (b bit : Nat) : Nat := b + (1 <<< bit)

/-- REX prefix for a 64-bit operation.  `w` is W bit (1 for 64-bit),
`r/x/b` are extension bits for ModRM.reg, SIB.index and ModRM.rm/base. -/
def rex (w r x b : Bool) : Nat :=
  0x40 + (if w then 8 else 0) + (if r then 4 else 0)
       + (if x then 2 else 0) + (if b then 1 else 0)

/-- ModRM byte with mod=3 (register-register), reg and rm in 0..7. -/
def modrmRR (reg rm : Nat) : Nat :=
  0xC0 + ((reg % 8) <<< 3) + (rm % 8)

/-- A byte well-formedness predicate. -/
def IsByte (n : Nat) : Prop := n < 256

theorem rex_is_byte (w r x b : Bool) : IsByte (rex w r x b) := by
  unfold IsByte rex
  have hw : (if w then 8 else 0) ≤ 8 := by split <;> omega
  have hr : (if r then 4 else 0) ≤ 4 := by split <;> omega
  have hx : (if x then 2 else 0) ≤ 2 := by split <;> omega
  have hb : (if b then 1 else 0) ≤ 1 := by split <;> omega
  omega

theorem modrmRR_is_byte (reg rm : Nat) : IsByte (modrmRR reg rm) := by
  unfold IsByte modrmRR
  omega

/-- Binary opcode low byte for the `r/m, r` ALU form. -/
inductive AluOp where
  | add | or | adc | sbb | and | sub | xor | cmp
  deriving DecidableEq, Repr

def aluOpcode : AluOp → Nat
  | .add => 0x01
  | .or  => 0x09
  | .adc => 0x11
  | .sbb => 0x19
  | .and => 0x21
  | .sub => 0x29
  | .xor => 0x31
  | .cmp => 0x39

theorem aluOpcode_is_byte (op : AluOp) : IsByte (aluOpcode op) := by
  cases op <;> simp [IsByte, aluOpcode]

/-- A single machine byte, stored as Nat for specification purposes. -/
abbrev Bytes := List Nat

def allBytes (xs : Bytes) : Prop := ∀ b ∈ xs, IsByte b
def size (xs : Bytes) : Nat := xs.length

theorem allBytes_cons_of (b : Nat) (xs : Bytes) :
    allBytes (b :: xs) ↔ IsByte b ∧ allBytes xs := by
  constructor
  · intro h
    constructor
    · apply h
      simp
    · intro x hx
      apply h
      simp [hx]
  · rintro ⟨hb, hxs⟩ x hx
    simp at hx
    rcases hx with rfl | hx
    · exact hb
    · exact hxs x hx

/-- Encode `mov r64, r64` as REX + 0x89 + ModRM. -/
def movRR (dst src : Reg) : Bytes :=
  [rex true (src.num ≥ 8) false (dst.num ≥ 8),
   0x89,
   modrmRR (src.num % 8) (dst.num % 8)]

theorem movRR_allBytes (dst src : Reg) : allBytes (movRR dst src) := by
  unfold movRR
  rw [allBytes_cons_of, allBytes_cons_of, allBytes_cons_of]
  exact ⟨rex_is_byte .., by simp [IsByte], modrmRR_is_byte _ _, by simp [allBytes]⟩

theorem movRR_size (dst src : Reg) : size (movRR dst src) = 3 := by
  simp [size, movRR]

/-- Encode register-register ALU op: REX + opcode + ModRM. -/
def aluRR (op : AluOp) (dst src : Reg) : Bytes :=
  [rex true (src.num ≥ 8) false (dst.num ≥ 8),
   aluOpcode op,
   modrmRR (src.num % 8) (dst.num % 8)]

theorem aluRR_allBytes (op : AluOp) (dst src : Reg) :
    allBytes (aluRR op dst src) := by
  unfold aluRR
  rw [allBytes_cons_of, allBytes_cons_of, allBytes_cons_of]
  exact ⟨rex_is_byte .., aluOpcode_is_byte op, modrmRR_is_byte _ _, by simp [allBytes]⟩

theorem aluRR_size (op : AluOp) (dst src : Reg) : size (aluRR op dst src) = 3 := by
  simp [size, aluRR]

/-- Little-endian encoding of a 32-bit immediate. -/
def imm32 (v : Nat) : Bytes :=
  [v % 256, (v / 256) % 256, (v / 65536) % 256, (v / 16777216) % 256]

theorem imm32_allBytes (v : Nat) : allBytes (imm32 v) := by
  unfold imm32
  rw [allBytes_cons_of, allBytes_cons_of, allBytes_cons_of, allBytes_cons_of]
  refine ⟨?_, ?_, ?_, ?_, by simp [allBytes]⟩ <;>
    (simp only [IsByte]; exact Nat.mod_lt _ (by decide))

theorem imm32_size (v : Nat) : size (imm32 v) = 4 := by
  simp [size, imm32]

theorem allBytes_append {xs ys : Bytes} (hx : allBytes xs) (hy : allBytes ys) :
    allBytes (xs ++ ys) := by
  intro b hb
  simp at hb
  rcases hb with h | h
  · exact hx b h
  · exact hy b h

/-- Encode `retq` (0xC3). -/
def retq : Bytes := [0xC3]
theorem retq_allBytes : allBytes retq := by
  unfold retq
  rw [allBytes_cons_of]
  exact ⟨by simp [IsByte], by simp [allBytes]⟩
theorem retq_size : size retq = 1 := by decide

/-- Encode `syscall` (0x0F 0x05). -/
def syscall : Bytes := [0x0F, 0x05]
theorem syscall_allBytes : allBytes syscall := by
  unfold syscall
  rw [allBytes_cons_of, allBytes_cons_of]
  exact ⟨by simp [IsByte], by simp [IsByte], by simp [allBytes]⟩
theorem syscall_size : size syscall = 2 := by decide

/-- Encode a 5-byte relative branch (`jmp` 0xE9 or `call` 0xE8). -/
def rel32 (opcode : Nat) (disp : Nat) : Bytes :=
  opcode :: imm32 disp

theorem rel32_allBytes (opcode : Nat) (h : IsByte opcode) (disp : Nat) :
    allBytes (rel32 opcode disp) := by
  unfold rel32
  rw [allBytes_cons_of]
  exact ⟨h, imm32_allBytes disp⟩

theorem rel32_size (opcode disp : Nat) : size (rel32 opcode disp) = 5 := by
  simp [size, rel32, imm32]

/-- Concrete blocked/zero-cost safety corollary: an encoded instruction list
    is byte-valid and has the expected length. -/
theorem movRR_well_formed (dst src : Reg) :
    allBytes (movRR dst src) ∧ size (movRR dst src) = 3 :=
  ⟨movRR_allBytes dst src, movRR_size dst src⟩

end Lore.X64Encode

namespace Lore.X64Encode

/-- Little-endian encoding of a 64-bit immediate. -/
def imm64 (v : Nat) : Bytes :=
  [ v % 256
  , (v / 256) % 256
  , (v / 65536) % 256
  , (v / 16777216) % 256
  , (v / 4294967296) % 256
  , (v / 1099511627776) % 256
  , (v / 281474976710656) % 256
  , (v / 72057594037927936) % 256 ]

theorem imm64_allBytes (v : Nat) : allBytes (imm64 v) := by
  unfold imm64
  rw [allBytes_cons_of, allBytes_cons_of, allBytes_cons_of, allBytes_cons_of,
      allBytes_cons_of, allBytes_cons_of, allBytes_cons_of, allBytes_cons_of]
  refine ⟨?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_, by simp [allBytes]⟩ <;>
    (simp only [IsByte]; exact Nat.mod_lt _ (by decide))

theorem imm64_size (v : Nat) : size (imm64 v) = 8 := by
  simp [size, imm64]

/-- Encode `mov r64, imm64` (10 bytes at most; 10 bytes with REX.W). -/
def movImm64 (dst : Reg) (v : Nat) : Bytes :=
  [ rex true false false (dst.num ≥ 8)
  , 0xB8 + (dst.num % 8)
  ] ++ imm64 v

theorem movImm64_allBytes (dst : Reg) (v : Nat) :
    allBytes (movImm64 dst v) := by
  unfold movImm64
  apply allBytes_append
  · rw [allBytes_cons_of, allBytes_cons_of]
    refine ⟨rex_is_byte .., ?_, by simp [allBytes]⟩
    simp only [IsByte]
    have hmod := Nat.mod_lt dst.num (by decide : 0 < 8)
    omega
  · exact imm64_allBytes v

theorem movImm64_size (dst : Reg) (v : Nat) :
    size (movImm64 dst v) = 10 := by
  simp [size, movImm64, imm64]

/-- Encode `push r64` (`50+rd`, with REX.B if r8..r15). -/
def pushR (r : Reg) : Bytes :=
  [ rex false false false (r.num ≥ 8)
  , 0x50 + (r.num % 8) ]

theorem pushR_allBytes (r : Reg) : allBytes (pushR r) := by
  unfold pushR
  rw [allBytes_cons_of, allBytes_cons_of]
  refine ⟨rex_is_byte .., ?_, by simp [allBytes]⟩
  simp only [IsByte]
  have hmod := Nat.mod_lt r.num (by decide : 0 < 8)
  omega

theorem pushR_size (r : Reg) : size (pushR r) = 2 := by
  simp [size, pushR]

/-- Encode `pop r64` (`58+rd`, with REX.B if r8..r15). -/
def popR (r : Reg) : Bytes :=
  [ rex false false false (r.num ≥ 8)
  , 0x58 + (r.num % 8) ]

theorem popR_allBytes (r : Reg) : allBytes (popR r) := by
  unfold popR
  rw [allBytes_cons_of, allBytes_cons_of]
  refine ⟨rex_is_byte .., ?_, by simp [allBytes]⟩
  simp only [IsByte]
  have hmod := Nat.mod_lt r.num (by decide : 0 < 8)
  omega

theorem popR_size (r : Reg) : size (popR r) = 2 := by
  simp [size, popR]

/-- Encode a relative `call` or `jmp` (5 bytes). -/
def callRel32 (disp : Nat) : Bytes := rel32 0xE8 disp
def jmpRel32 (disp : Nat) : Bytes := rel32 0xE9 disp

theorem callRel32_allBytes (disp : Nat) : allBytes (callRel32 disp) :=
  rel32_allBytes 0xE8 (by simp [IsByte]) disp

theorem jmpRel32_allBytes (disp : Nat) : allBytes (jmpRel32 disp) :=
  rel32_allBytes 0xE9 (by simp [IsByte]) disp

theorem callRel32_size (disp : Nat) : size (callRel32 disp) = 5 :=
  rel32_size 0xE8 disp

theorem jmpRel32_size (disp : Nat) : size (jmpRel32 disp) = 5 :=
  rel32_size 0xE9 disp

/-- `jcc rel32` two-byte opcodes (`0F 8x`). -/
inductive Cond where
  | jo | jno | jb | jae | je | jne | jbe | ja
  | js | jns | jp | jnp | jl | jge | jle | jg
  deriving DecidableEq, Repr

def condOpcode : Cond → Nat
  | .jo => 0x80 | .jno => 0x81 | .jb => 0x82 | .jae => 0x83
  | .je => 0x84 | .jne => 0x85 | .jbe => 0x86 | .ja => 0x87
  | .js => 0x88 | .jns => 0x89 | .jp => 0x8A | .jnp => 0x8B
  | .jl => 0x8C | .jge => 0x8D | .jle => 0x8E | .jg => 0x8F

def jccRel32 (c : Cond) (disp : Nat) : Bytes :=
  [0x0F, condOpcode c] ++ imm32 disp

theorem condOpcode_is_byte (c : Cond) : IsByte (condOpcode c) := by
  cases c <;> simp [IsByte, condOpcode]

theorem jccRel32_allBytes (c : Cond) (disp : Nat) :
    allBytes (jccRel32 c disp) := by
  unfold jccRel32
  apply allBytes_append
  · rw [allBytes_cons_of, allBytes_cons_of]
    exact ⟨by simp [IsByte], condOpcode_is_byte c, by simp [allBytes]⟩
  · exact imm32_allBytes disp

theorem jccRel32_size (c : Cond) (disp : Nat) :
    size (jccRel32 c disp) = 6 := by
  simp [size, jccRel32, imm32]

/-! ## Additional scalar encodings for the lowering refinement slice -/

/-- ModRM byte with `mod = 2` (32-bit displacement), `reg`, and `rm`.
    Bases with low three bits equal to 4 would select a SIB byte and are not
    emitted by this bounded encoder (the lowering uses `rbx`). -/
def modrmMemDisp32 (reg base : Nat) : Nat :=
  0x80 + ((reg % 8) <<< 3) + (base % 8)

theorem modrmMemDisp32_is_byte (reg base : Nat) :
    IsByte (modrmMemDisp32 reg base) := by
  unfold IsByte modrmMemDisp32
  omega

/-- Encode `imul r64, r64` (`REX.W 0F AF /r`, result in `dst`). -/
def imulRR (dst src : Reg) : Bytes :=
  [ rex true (dst.num ≥ 8) false (src.num ≥ 8)
  , 0x0F, 0xAF
  , modrmRR (dst.num % 8) (src.num % 8) ]

theorem imulRR_allBytes (dst src : Reg) : allBytes (imulRR dst src) := by
  unfold imulRR
  rw [allBytes_cons_of, allBytes_cons_of, allBytes_cons_of, allBytes_cons_of]
  exact ⟨rex_is_byte .., by simp [IsByte], by simp [IsByte],
    modrmRR_is_byte _ _, by simp [allBytes]⟩

theorem imulRR_size (dst src : Reg) : size (imulRR dst src) = 4 := by
  simp [size, imulRR]

/-- Encode `mov dst, [base + disp32]` (`REX.W 8B /r`, mod=2). -/
def movLoadMem (dst base : Reg) (disp : Nat) : Bytes :=
  [ rex true (dst.num ≥ 8) false (base.num ≥ 8)
  , 0x8B
  , modrmMemDisp32 (dst.num % 8) (base.num % 8)
  ] ++ imm32 disp

theorem movLoadMem_allBytes (dst base : Reg) (disp : Nat) :
    allBytes (movLoadMem dst base disp) := by
  unfold movLoadMem
  apply allBytes_append
  · rw [allBytes_cons_of, allBytes_cons_of, allBytes_cons_of]
    exact ⟨rex_is_byte .., by simp [IsByte],
      modrmMemDisp32_is_byte _ _, by simp [allBytes]⟩
  · exact imm32_allBytes disp

theorem movLoadMem_size (dst base : Reg) (disp : Nat) :
    size (movLoadMem dst base disp) = 7 := by
  simp [size, movLoadMem, imm32]

/-- Encode `mov [base + disp32], src` (`REX.W 89 /r`, mod=2). -/
def movStoreMem (base src : Reg) (disp : Nat) : Bytes :=
  [ rex true (src.num ≥ 8) false (base.num ≥ 8)
  , 0x89
  , modrmMemDisp32 (src.num % 8) (base.num % 8)
  ] ++ imm32 disp

theorem movStoreMem_allBytes (base src : Reg) (disp : Nat) :
    allBytes (movStoreMem base src disp) := by
  unfold movStoreMem
  apply allBytes_append
  · rw [allBytes_cons_of, allBytes_cons_of, allBytes_cons_of]
    exact ⟨rex_is_byte .., by simp [IsByte],
      modrmMemDisp32_is_byte _ _, by simp [allBytes]⟩
  · exact imm32_allBytes disp

theorem movStoreMem_size (base src : Reg) (disp : Nat) :
    size (movStoreMem base src disp) = 7 := by
  simp [size, movStoreMem, imm32]

/-- Opcode byte of `setcc al` for a condition code (same order as `jcc`). -/
def setccOpcode (c : Cond) : Nat :=
  0x90 + (condOpcode c - 0x80)

theorem setccOpcode_is_byte (c : Cond) : IsByte (setccOpcode c) := by
  cases c <;> simp [IsByte, setccOpcode, condOpcode]

/-- Encode `setcc al` (`0F 9x C0`); only the low byte of `rax` is written. -/
def setccAL (c : Cond) : Bytes :=
  [0x0F, setccOpcode c, 0xC0]

theorem setccAL_allBytes (c : Cond) : allBytes (setccAL c) := by
  unfold setccAL
  rw [allBytes_cons_of, allBytes_cons_of, allBytes_cons_of]
  exact ⟨by simp [IsByte], setccOpcode_is_byte c, by simp [IsByte],
    by simp [allBytes]⟩

theorem setccAL_size (c : Cond) : size (setccAL c) = 3 := by
  simp [size, setccAL]

/-- Encode `movzx eax, al` (`48 0F B6 C0`), zero-extending the low byte to 64 bits. -/
def movzxRaxAl : Bytes := [0x48, 0x0F, 0xB6, 0xC0]

theorem movzxRaxAl_allBytes : allBytes movzxRaxAl := by
  unfold movzxRaxAl
  rw [allBytes_cons_of, allBytes_cons_of, allBytes_cons_of, allBytes_cons_of]
  exact ⟨by simp [IsByte], by simp [IsByte], by simp [IsByte],
    by simp [IsByte], by simp [allBytes]⟩

theorem movzxRaxAl_size : size movzxRaxAl = 4 := by
  simp [size, movzxRaxAl]

/-- Encode `cqo` (`48 99`): sign-extend `rax` into `rdx:rax`. -/
def cqo : Bytes := [0x48, 0x99]

theorem cqo_allBytes : allBytes cqo := by
  unfold cqo
  rw [allBytes_cons_of, allBytes_cons_of]
  exact ⟨by simp [IsByte], by simp [IsByte], by simp [allBytes]⟩

theorem cqo_size : size cqo = 2 := by
  simp [size, cqo]

def group3Modrm (subop r : Nat) : Nat :=
  0xC0 + ((subop % 8) <<< 3) + (r % 8)

/-- Encode `div r64` (`REX.W F7 /6`). -/
def divR (r : Reg) : Bytes :=
  [rex true false false (r.num ≥ 8), 0xF7, group3Modrm 6 r.num]

theorem divR_allBytes (r : Reg) : allBytes (divR r) := by
  unfold divR
  rw [allBytes_cons_of, allBytes_cons_of, allBytes_cons_of]
  refine ⟨rex_is_byte .., by simp [IsByte], ?_, by simp [allBytes]⟩
  unfold group3Modrm
  simp only [IsByte]
  omega

theorem divR_size (r : Reg) : size (divR r) = 3 := by
  simp [size, divR]

/-- Encode `idiv r64` (`REX.W F7 /7`). -/
def idivR (r : Reg) : Bytes :=
  [rex true false false (r.num ≥ 8), 0xF7, group3Modrm 7 r.num]

theorem idivR_allBytes (r : Reg) : allBytes (idivR r) := by
  unfold idivR
  rw [allBytes_cons_of, allBytes_cons_of, allBytes_cons_of]
  refine ⟨rex_is_byte .., by simp [IsByte], ?_, by simp [allBytes]⟩
  unfold group3Modrm
  simp only [IsByte]
  omega

theorem idivR_size (r : Reg) : size (idivR r) = 3 := by
  simp [size, idivR]

/-- Encode `ud2` (`0F 0B`), used as the explicit machine trap instruction. -/
def ud2 : Bytes := [0x0F, 0x0B]

theorem ud2_allBytes : allBytes ud2 := by
  unfold ud2
  rw [allBytes_cons_of, allBytes_cons_of]
  exact ⟨by simp [IsByte], by simp [IsByte], by simp [allBytes]⟩

theorem ud2_size : size ud2 = 2 := by
  simp [size, ud2]

end Lore.X64Encode
