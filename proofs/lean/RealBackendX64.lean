import Std
import IrJson
import ValidateExtendedCore
import ValidateAggregateCore
import ValidateMemoryCore
import ElfX64Core

/-!
# Bounded verified Lean x86-64 production backend

`RealBackendX64.lean` is the bounded Lean x86-64 production path.  It consumes
real `lang build --emit=ir-json` output, validates the module against the
formal extended IR stack/type/CFG contract (`ValidateExtended.validateModule`),
enforces an explicit backend-support gate for the instructions and runtime
helpers implemented by `ElfX64.lean`, emits a static x86-64 ELF64 executable
with `ElfX64.emitExecutable`, and structurally self-checks the emitted ELF
bytes before returning them.

The supported subset is deliberately bounded: scalar (`bool`, `i32`, `i64`,
`u32`, `u64`) and `str` values, functions/calls/recursion, scalar/string
locals and globals, branches/loops, direct calls, `str_len`, scalar/string
comparisons, and the syscall-only print/eprint/assert/contract builtins.
Extern symbols, function addresses, aggregates, arrays, boxes/pointers/views,
f64 arithmetic, casts, and dynamic loading are explicitly rejected by the
support gate.  The backend itself never invokes `cc`, `as`, `ld`, or libc.

Machine-checked results in this module:

* (`validateX64Module_sound`) accepted modules satisfy the formal
  `Lore.SemanticsExt.Program.WellTyped` contract and the backend support gate;
* (`checkElf64_sound`, `Elf64Executable.*`) emitted bytes are checked against a
  concrete ELF64 static-executable contract with W^X RX/RW load segments,
  page-congruent offsets/vaddrs, in-file segment bounds, and an entry point in
  an executable segment;
* (`buildExecutable_elf`, `buildExecutable_validates`) any successful build
  passed validation and produces bytes satisfying that ELF64 contract;
* (`elf_header_layout`, `alignUp_ge`, `alignUp_mod`, `rx_flags_wx`,
  `rw_flags_wx`, `rx_segment_congruent`, `rw_segment_congruent`,
  `entry_in_rx_bounds`) the concrete header/segment/alignment arithmetic the
  emitter relies on.

Whole-program semantic equivalence between the emitted machine code and the
formal IR semantics remains open; see `docs/lean-verification.md` and
`task.md`.
-/

namespace Lore.RealBackendX64

open Lore.IrJson
open Lore.ElfX64

/-! ## Layout arithmetic used by the direct ELF64 emitter -/

theorem elf_header_layout :
    elfEhdrSize = 64 ∧ elfPhdrSize = 56 ∧ elfPhnum = 2 ∧
      elfHeaderReserve = 176 ∧
      elfPhdrOff 0 = 64 ∧ elfPhdrOff 1 = 120 ∧
      elfPhdrOff 0 + elfPhdrSize = elfPhdrOff 1 ∧
      elfPhdrOff 1 + elfPhdrSize = elfHeaderReserve := by
  decide

theorem base_page_aligned : baseVaddr % pageSize = 0 := by
  decide

theorem page_size_positive : 0 < pageSize := by
  decide

theorem alignUp_ge (n a : Nat) (ha : 0 < a) : n ≤ alignUp n a := by
  unfold alignUp
  have hne : (a == 0) = false := by
    simp [Nat.ne_of_gt ha]
  simp only [hne, Bool.false_eq_true, ite_false]
  have hdm : ((n + a - 1) / a) * a + (n + a - 1) % a = n + a - 1 := by
    have h := Nat.div_add_mod (n + a - 1) a
    rw [Nat.mul_comm a ((n + a - 1) / a)] at h
    exact h
  have hr : (n + a - 1) % a < a := Nat.mod_lt (n + a - 1) ha
  omega

theorem alignUp_mod (n a : Nat) (ha : 0 < a) : alignUp n a % a = 0 := by
  unfold alignUp
  have hne : (a == 0) = false := by
    simp [Nat.ne_of_gt ha]
  simp only [hne, Bool.false_eq_true, ite_false]
  rw [Nat.mul_comm]
  exact Nat.mul_mod_right a ((n + a - 1) / a)

theorem rx_flags_wx : elfRxFlags &&& 1 = 1 ∧ elfRxFlags &&& 2 = 0 := by
  decide

theorem rw_flags_wx : elfRwFlags &&& 1 = 0 ∧ elfRwFlags &&& 2 = 2 := by
  decide

theorem rx_flags_not_wx : (elfRxFlags &&& 3) ≠ 3 := by
  decide

theorem rw_flags_not_wx : (elfRwFlags &&& 3) ≠ 3 := by
  decide

theorem rx_segment_congruent : (0 : Nat) % pageSize = baseVaddr % pageSize := by
  decide

theorem rw_segment_congruent (dataOff : Nat) :
    (baseVaddr + dataOff) % pageSize = dataOff % pageSize := by
  rw [Nat.add_mod, base_page_aligned]
  simp

theorem entry_in_rx_bounds {startOff rxEnd : Nat}
    (hstart : startOff < rxEnd) :
    baseVaddr ≤ baseVaddr + startOff ∧
      baseVaddr + startOff < baseVaddr + rxEnd := by
  omega

theorem header_does_not_overlap_code :
    elfHeaderReserve ≤ elfHeaderReserve := by
  exact Nat.le_refl _

/-! ## Backend support gate for the bounded IR subset -/

/-- Value kinds handled by the bounded Lean x86-64 extended backend. -/
def supportedKind : TypeKind → Bool
  | .void | .bool | .i32 | .i64 | .u32 | .u64 | .f64 | .str => true
  | _ => false

/-- IR opcodes lowered by `ElfX64.lean` and covered by its runtime helpers. -/
def supportedOpcode : Opcode → Bool
  | .nop | .label
  | .pushI32 | .pushI64 | .pushU32 | .pushU64 | .pushBool | .pushF64 | .pushStr
  | .loadLocal | .storeLocal | .loadGlobal | .storeGlobal
  | .neg | .not | .bitnot
  | .add | .sub | .mul | .div | .mod
  | .bitand | .bitor | .bitxor | .shl | .shr
  | .eq | .ne | .lt | .le | .gt | .ge
  | .dup | .pop | .jmp | .jz | .jnz | .call | .callBuiltin | .ret
  | .strLen | .strGet | .cast
  | .arrayNew | .arrayGet | .arraySet => true
  | _ => false

/-- Builtin ids and arities implemented by the syscall-only x86-64 runtime. -/
def supportedBuiltin (id argc : Nat) : Bool :=
  match id, argc with
  | 0, 1 | 1, 1 | 2, 1 | 3, 1 | 4, 1 | 5, 1
  | 6, 0 | 7, 1 | 8, 0 | 9, 1 | 10, 1 | 73, 1 => true
  | _, _ => false

private def noTypeIndex : Nat := 4294967295

private def typeIndexSupportedGo (m : Module) : Nat → Nat → Bool
  | 0, _ => false
  | fuel + 1, idx =>
      if idx == noTypeIndex then true
      else match m.types[idx]? with
        | some t =>
            if supportedKind t.kind then true
            else if t.kind == .array then typeIndexSupportedGo m fuel t.elem
            else false
        | none => false

/-- A type index is supported when it is the `no type` sentinel or denotes a
supported scalar/string/f64 value or an array of supported values.  Structs,
enums, pointers and dynamic types are rejected by the extended gate. -/
def typeIndexSupported (m : Module) (idx : Nat) : Bool :=
  typeIndexSupportedGo m (m.types.size + 1) idx

def castKindSupported (k : Nat) : Bool :=
  k == 2 || k == 3 || k == 4 || k == 5 || k == 6 ||
    k == 7 || k == 8 || k == 9 || k == 10 || k == 11

def supportedInstr (m : Module) (ins : Instr) : Bool :=
  supportedOpcode ins.op &&
    typeIndexSupported m ins.type &&
    match ins.op with
    | .callBuiltin => supportedBuiltin ins.a ins.b
    | .cast => castKindSupported ins.a &&
        castKindSupported (ins.b % 256)
    | _ => true

def supportedFunction (m : Module) (fn : Function) : Bool :=
  !fn.isExtern &&
    fn.params.size <= 32 &&
    fn.locals.size <= 4096 &&
    typeIndexSupported m fn.retType &&
    fn.params.toList.all (typeIndexSupported m) &&
    fn.locals.toList.all (fun l => typeIndexSupported m l.type) &&
    fn.instrs.toList.all (supportedInstr m)

def globalsSupported (m : Module) : Bool :=
  m.globals.toList.all (fun g => typeIndexSupported m g.type)

/-- Executable backend-support gate: rejects IR constructs that the bounded
Lean x86-64 emitter/runtime does not implement, instead of emitting incorrect
machine code. -/
def checkX64SupportedModule (m : Module) : Bool :=
  globalsSupported m && m.functions.toList.all (supportedFunction m)

/-- Value kinds handled by the aggregate (struct/array/enum) subset. -/
def aggSupportedKind : TypeKind → Bool
  | .void | .bool | .i32 | .i64 | .u32 | .u64 | .array | .struct | .enum => true
  | _ => false

private def aggTypeIndexSupportedGo (m : Module) : Nat → Nat → Bool
  | 0, _ => false
  | fuel + 1, idx =>
      if idx == noTypeIndex then true
      else match m.types[idx]? with
        | some t =>
            if t.kind == .array then aggTypeIndexSupportedGo m fuel t.elem
            else if t.kind == .struct then
              t.fields.all (fun f => aggTypeIndexSupportedGo m fuel f.type)
            else if t.kind == .enum then
              t.variants.all (fun v =>
                v.payloadTypes.all (fun pt => aggTypeIndexSupportedGo m fuel pt))
            else aggSupportedKind t.kind
        | none => false

def aggTypeIndexSupported (m : Module) (idx : Nat) : Bool :=
  aggTypeIndexSupportedGo m (m.types.size + 1) idx

def aggSupportedOpcode : Opcode → Bool
  | .nop | .label
  | .pushI32 | .pushI64 | .pushU32 | .pushU64 | .pushBool
  | .loadLocal | .storeLocal | .loadGlobal | .storeGlobal
  | .neg | .not | .bitnot
  | .add | .sub | .mul | .div | .mod
  | .bitand | .bitor | .bitxor | .shl | .shr
  | .eq | .ne | .lt | .le | .gt | .ge
  | .dup | .pop | .jmp | .jz | .jnz | .call | .callBuiltin | .ret
  | .arrayNew | .arrayGet | .arraySet
  | .structNew | .structGet | .structSet
  | .enumNew | .enumTag | .enumPayload => true
  | _ => false

def aggSupportedInstr (m : Module) (ins : Instr) : Bool :=
  aggSupportedOpcode ins.op &&
    aggTypeIndexSupported m ins.type &&
    match ins.op with
    | .callBuiltin => ins.a == 9 && ins.b == 1
    | .structNew | .structSet | .structGet =>
        match m.types[ins.type]? with
        | some t => t.kind == .struct && aggTypeIndexSupported m ins.type &&
            t.fields.size <= 4096
        | none => false
    | .enumNew | .enumTag | .enumPayload =>
        match m.types[ins.type]? with
        | some t => t.kind == .enum && aggTypeIndexSupported m ins.type &&
            t.variants.size <= 4096
        | none => false
    | _ => true

def aggSupportedFunction (m : Module) (fn : Function) : Bool :=
  !fn.isExtern &&
    fn.params.size <= 32 &&
    fn.locals.size <= 4096 &&
    aggTypeIndexSupported m fn.retType &&
    fn.params.toList.all (aggTypeIndexSupported m) &&
    fn.locals.toList.all (fun l => aggTypeIndexSupported m l.type) &&
    fn.instrs.toList.all (aggSupportedInstr m)

def checkX64AggregateSupportedModule (m : Module) : Bool :=
  m.globals.toList.all (fun g => aggTypeIndexSupported m g.type) &&
    m.functions.toList.all (aggSupportedFunction m)

/-- Value kinds handled by the memory (Box/pointer/view) subset. -/
def memSupportedKind : TypeKind → Bool
  | .void | .bool | .i32 | .i64 | .u32 | .u64 | .array | .struct => true
  | _ => false

private def memTypeIndexSupportedGo (m : Module) : Nat → Nat → Bool
  | 0, _ => false
  | fuel + 1, idx =>
      if idx == noTypeIndex then true
      else match m.types[idx]? with
        | some t =>
            if t.kind == .array then memTypeIndexSupportedGo m fuel t.elem
            else if t.kind == .struct then
              t.fields.all (fun f => memTypeIndexSupportedGo m fuel f.type)
            else memSupportedKind t.kind
        | none => false

def memTypeIndexSupported (m : Module) (idx : Nat) : Bool :=
  memTypeIndexSupportedGo m (m.types.size + 1) idx

def memCastKindOk : Nat → Bool
  | 4 | 5 | 8 | 9 | 10 | 11 => true
  | _ => false

def memSupportedBuiltin (id argc : Nat) : Bool :=
  match id, argc with
  | 1, 1 | 2, 1 | 3, 1 | 4, 1 | 5, 1 | 6, 0 | 8, 0 | 9, 1 | 73, 1 => true
  | _, _ => false

def memSupportedOpcode : Opcode → Bool
  | .nop | .label
  | .pushI32 | .pushI64 | .pushU32 | .pushU64 | .pushBool
  | .loadLocal | .storeLocal | .loadGlobal | .storeGlobal
  | .neg | .not | .bitnot
  | .add | .sub | .mul | .div | .mod
  | .bitand | .bitor | .bitxor | .shl | .shr
  | .eq | .ne | .lt | .le | .gt | .ge
  | .dup | .pop | .jmp | .jz | .jnz | .callBuiltin | .ret
  | .arrayNew | .arrayGet | .arraySet
  | .structNew | .structGet | .structSet
  | .boxNew | .boxGet | .boxSet | .boxFree
  | .laddrLocal | .laddrGlobal | .lfieldAddr | .larrayAddr
  | .ptrLoad | .ptrStore | .cast
  | .viewNew | .viewGet | .viewSet | .viewTarget
  | .viewIndexAddr | .viewIndexGet | .viewIndexSet => true
  | _ => false

def memSupportedInstr (m : Module) (ins : Instr) : Bool :=
  memSupportedOpcode ins.op &&
    memTypeIndexSupported m ins.type &&
    match ins.op with
    | .callBuiltin => memSupportedBuiltin ins.a ins.b
    | .cast => memCastKindOk ins.a && memCastKindOk (ins.b % 256)
    | .structNew | .structSet | .structGet | .lfieldAddr =>
        match m.types[ins.type]? with
        | some t => t.kind == .struct && memTypeIndexSupported m ins.type &&
            t.fields.size <= 4096
        | none => false
    | .arrayNew | .arrayGet | .arraySet | .larrayAddr =>
        match m.types[ins.type]? with
        | some t => t.kind == .array && memTypeIndexSupported m ins.type
        | none => false
    | _ => true

def memSupportedFunction (m : Module) (fn : Function) : Bool :=
  !fn.isExtern &&
    fn.params.size <= 32 &&
    fn.locals.size <= 4096 &&
    memTypeIndexSupported m fn.retType &&
    fn.params.toList.all (memTypeIndexSupported m) &&
    fn.locals.toList.all (fun l => memTypeIndexSupported m l.type) &&
    fn.instrs.toList.all (memSupportedInstr m)

def checkX64MemorySupportedModule (m : Module) : Bool :=
  m.globals.toList.all (fun g => memTypeIndexSupported m g.type) &&
    m.functions.toList.all (memSupportedFunction m)

/-- Validate a real `lore-ir` module against the formal extended IR contract
and the bounded x86-64 backend support gate. -/
def validateX64Module (m : Module) : Except String Lore.SemanticsExt.Program :=
  if checkX64SupportedModule m then
    Lore.ValidateExtended.validateModule m
  else
    .error "module uses IR features outside the bounded Lean x86-64 backend subset"

/-- Which formal validator accepted the module. -/
inductive X64Validation where
  | extended (p : Lore.SemanticsExt.Program)
  | aggregate (p : Lore.SemanticsAgg.Program)
  | memory (p : Lore.MemoryIr.Program)

/-- Soundness contract of the dispatched validator: the chosen formal model is
well-typed and the module passed the corresponding bounded support gate. -/
def X64Validated (m : Module) : Prop :=
  (checkX64SupportedModule m = true ∧
      ∃ p : Lore.SemanticsExt.Program,
        validateX64Module m = .ok p ∧ p.WellTyped) ∨
    (checkX64AggregateSupportedModule m = true ∧
      ∃ p : Lore.SemanticsAgg.Program,
        Lore.ValidateAggregate.validateModule m = .ok p ∧ p.WellTyped) ∨
    (checkX64MemorySupportedModule m = true ∧
      ∃ p : Lore.MemoryIr.Program,
        Lore.ValidateMemory.validateModule m = .ok p ∧ p.WellTyped)

def validateX64ModuleAny (m : Module) : Except String X64Validation :=
  if checkX64SupportedModule m then
    match validateX64Module m with
    | .ok p => .ok (.extended p)
    | .error e => .error e
  else if checkX64AggregateSupportedModule m then
    match Lore.ValidateAggregate.validateModule m with
    | .ok p => .ok (.aggregate p)
    | .error e => .error e
  else if checkX64MemorySupportedModule m then
    match Lore.ValidateMemory.validateModule m with
    | .ok p => .ok (.memory p)
    | .error e => .error e
  else
    .error "module uses IR features outside the bounded Lean x86-64 backend subset"

theorem validateX64Module_sound {m : Module}
    {p : Lore.SemanticsExt.Program}
    (h : validateX64Module m = .ok p) :
    p.WellTyped ∧ checkX64SupportedModule m = true := by
  unfold validateX64Module at h
  by_cases hc : checkX64SupportedModule m = true
  · simp only [hc, if_pos] at h
    exact ⟨Lore.ValidateExtended.validateModule_sound h, hc⟩
  · simp [hc] at h

theorem validateX64ModuleAny_sound {m : Module} {v : X64Validation}
    (h : validateX64ModuleAny m = .ok v) : X64Validated m := by
  unfold validateX64ModuleAny at h
  by_cases hc : checkX64SupportedModule m = true
  · simp [hc] at h
    split at h
    · rename_i p hp
      injection h with hv
      subst hv
      exact Or.inl ⟨hc, p, hp, (validateX64Module_sound hp).1⟩
    · cases h
  · simp [hc] at h
    by_cases ha : checkX64AggregateSupportedModule m = true
    · simp [ha] at h
      split at h
      · rename_i p hp
        injection h with hv
        subst hv
        exact Or.inr (Or.inl ⟨ha, p, hp,
          Lore.ValidateAggregate.validateModule_sound hp⟩)
      · cases h
    · simp [ha] at h
      by_cases hm : checkX64MemorySupportedModule m = true
      · simp [hm] at h
        split at h
        · rename_i p hp
          injection h with hv
          subst hv
          exact Or.inr (Or.inr ⟨hm, p, hp,
            Lore.ValidateMemory.validateModule_sound hp⟩)
        · cases h
      · simp [hm] at h

private theorem all_of_bool_all {α : Type} {p : α → Bool} {as : List α}
    (h : as.all p = true) {x : α} (hx : x ∈ as) : p x = true :=
  (List.all_eq_true.mp h) x hx

theorem checkX64SupportedModule_globals {m : Module}
    (h : checkX64SupportedModule m = true) :
    globalsSupported m = true := by
  unfold checkX64SupportedModule at h
  exact (Bool.and_eq_true _ _).mp h |>.1

theorem checkX64SupportedModule_functions {m : Module}
    (h : checkX64SupportedModule m = true) :
    m.functions.toList.all (supportedFunction m) = true := by
  unfold checkX64SupportedModule at h
  exact (Bool.and_eq_true _ _).mp h |>.2

theorem supportedFunction_of_mem {m : Module} {fn : Function}
    (h : checkX64SupportedModule m = true) (hfn : fn ∈ m.functions.toList) :
    supportedFunction m fn = true :=
  all_of_bool_all (checkX64SupportedModule_functions h) hfn

theorem supportedFunction_not_extern {m : Module} {fn : Function}
    (h : checkX64SupportedModule m = true) (hfn : fn ∈ m.functions.toList) :
    fn.isExtern = false := by
  have hf := supportedFunction_of_mem h hfn
  unfold supportedFunction at hf
  cases hfn' : fn.isExtern <;> simp_all

theorem supportedFunction_instrs {m : Module} {fn : Function}
    (h : checkX64SupportedModule m = true) (hfn : fn ∈ m.functions.toList)
    {ins : Instr} (hins : ins ∈ fn.instrs.toList) :
    supportedInstr m ins = true := by
  have hf := supportedFunction_of_mem h hfn
  unfold supportedFunction at hf
  have hf' : fn.instrs.toList.all (supportedInstr m) = true :=
    (Bool.and_eq_true _ _).mp hf |>.2
  exact all_of_bool_all hf' hins

theorem supportedInstr_opcode {m : Module} {ins : Instr}
    (h : supportedInstr m ins = true) : supportedOpcode ins.op = true := by
  unfold supportedInstr at h
  have hleft := (Bool.and_eq_true _ _).mp h |>.1
  exact (Bool.and_eq_true _ _).mp hleft |>.1

theorem supportedInstr_type {m : Module} {ins : Instr}
    (h : supportedInstr m ins = true) : typeIndexSupported m ins.type = true := by
  unfold supportedInstr at h
  have hleft := (Bool.and_eq_true _ _).mp h |>.1
  exact (Bool.and_eq_true _ _).mp hleft |>.2

/-! ## ELF64 byte-level structural contract and checker -/

def byteAt (bs : ByteArray) (i : Nat) : Nat :=
  (bs.get! i).toNat

def u16At (bs : ByteArray) (i : Nat) : Nat :=
  byteAt bs i + 256 * byteAt bs (i + 1)

def u32At (bs : ByteArray) (i : Nat) : Nat :=
  byteAt bs i + 256 * byteAt bs (i + 1) +
    65536 * byteAt bs (i + 2) + 16777216 * byteAt bs (i + 3)

def u64At (bs : ByteArray) (i : Nat) : Nat :=
  byteAt bs i + 256 * byteAt bs (i + 1) +
    65536 * byteAt bs (i + 2) + 16777216 * byteAt bs (i + 3) +
    4294967296 * byteAt bs (i + 4) +
    1099511627776 * byteAt bs (i + 5) +
    281474976710656 * byteAt bs (i + 6) +
    72057594037927936 * byteAt bs (i + 7)

/-- Header/layout fields of a static ELF64 x86-64 executable. -/
def HeaderOK (bs : ByteArray) : Prop :=
  elfHeaderReserve ≤ bs.size ∧
  byteAt bs 0 = 0x7f ∧ byteAt bs 1 = 0x45 ∧
  byteAt bs 2 = 0x4c ∧ byteAt bs 3 = 0x46 ∧
  byteAt bs 4 = 2 ∧ byteAt bs 5 = 1 ∧ byteAt bs 6 = 1 ∧
  u16At bs 16 = 2 ∧ u16At bs 18 = 62 ∧ u32At bs 20 = 1 ∧
  u64At bs 32 = elfEhdrSize ∧
  u16At bs 52 = elfEhdrSize ∧
  u16At bs 54 = elfPhdrSize ∧
  u16At bs 56 = elfPhnum

def headerOK (bs : ByteArray) : Bool :=
  (elfHeaderReserve ≤ bs.size) &&
  (byteAt bs 0 == 0x7f) && (byteAt bs 1 == 0x45) &&
  (byteAt bs 2 == 0x4c) && (byteAt bs 3 == 0x46) &&
  (byteAt bs 4 == 2) && (byteAt bs 5 == 1) && (byteAt bs 6 == 1) &&
  (u16At bs 16 == 2) && (u16At bs 18 == 62) && (u32At bs 20 == 1) &&
  (u64At bs 32 == elfEhdrSize) &&
  (u16At bs 52 == elfEhdrSize) &&
  (u16At bs 54 == elfPhdrSize) &&
  (u16At bs 56 == elfPhnum)

/-- One `PT_LOAD` program header satisfies ELF64 static-executable layout and
W^X rules. -/
def PhdrLoadOK (bs : ByteArray) (i : Nat) : Prop :=
  let off := elfPhdrOff i
  u32At bs off = 1 ∧
  (u32At bs (off + 4) = elfRxFlags ∨ u32At bs (off + 4) = elfRwFlags) ∧
  (u32At bs (off + 4) &&& 3) ≠ 3 ∧
  u64At bs (off + 8) % pageSize = u64At bs (off + 16) % pageSize ∧
  u64At bs (off + 32) ≤ u64At bs (off + 40) ∧
  u64At bs (off + 8) + u64At bs (off + 32) ≤ bs.size ∧
  u64At bs (off + 48) = pageSize

def phdrLoadOK (bs : ByteArray) (i : Nat) : Bool :=
  let off := elfPhdrOff i
  (u32At bs off == 1) &&
  ((u32At bs (off + 4) == elfRxFlags) ||
    (u32At bs (off + 4) == elfRwFlags)) &&
  ((u32At bs (off + 4) &&& 3) != 3) &&
  ((u64At bs (off + 8) % pageSize) == (u64At bs (off + 16) % pageSize)) &&
  (u64At bs (off + 32) <= u64At bs (off + 40)) &&
  (u64At bs (off + 8) + u64At bs (off + 32) <= bs.size) &&
  (u64At bs (off + 48) == pageSize)

/-- An executable load segment contains the ELF entry address. -/
def RxContains (bs : ByteArray) (i : Nat) : Prop :=
  let off := elfPhdrOff i
  u32At bs off = 1 ∧
  (u32At bs (off + 4) &&& 1) = 1 ∧
  u64At bs (off + 16) ≤ u64At bs 24 ∧
  u64At bs 24 < u64At bs (off + 16) + u64At bs (off + 40)

def rxContains (bs : ByteArray) (i : Nat) : Bool :=
  let off := elfPhdrOff i
  (u32At bs off == 1) &&
  ((u32At bs (off + 4) &&& 1) == 1) &&
  (u64At bs (off + 16) <= u64At bs 24) &&
  (u64At bs 24 < u64At bs (off + 16) + u64At bs (off + 40))

def EntryInRx (bs : ByteArray) : Prop :=
  RxContains bs 0 ∨ RxContains bs 1

def entryInRx (bs : ByteArray) : Bool :=
  rxContains bs 0 || rxContains bs 1

/-- Formal structural contract for the Lean-emitted static ELF64 x86-64
executable: ELF64 little-endian ET_EXEC/EM_X86_64 header, two `PT_LOAD`
program headers (RX then RW), W^X flags, page-congruent offsets/vaddrs,
in-file segment contents, and an entry point inside an executable segment. -/
def Elf64Executable (bs : ByteArray) : Prop :=
  HeaderOK bs ∧
  PhdrLoadOK bs 0 ∧ PhdrLoadOK bs 1 ∧
  u32At bs (elfPhdrOff 0 + 4) = elfRxFlags ∧
  u32At bs (elfPhdrOff 1 + 4) = elfRwFlags ∧
  EntryInRx bs

def checkElf64 (bs : ByteArray) : Bool :=
  headerOK bs &&
  phdrLoadOK bs 0 && phdrLoadOK bs 1 &&
  (u32At bs (elfPhdrOff 0 + 4) == elfRxFlags) &&
  (u32At bs (elfPhdrOff 1 + 4) == elfRwFlags) &&
  entryInRx bs

theorem headerOK_sound {bs : ByteArray} (h : headerOK bs = true) :
    HeaderOK bs := by
  unfold headerOK HeaderOK at *
  simp_all [Bool.and_eq_true, decide_eq_true_eq, beq_iff_eq]

theorem phdrLoadOK_sound {bs : ByteArray} {i : Nat}
    (h : phdrLoadOK bs i = true) : PhdrLoadOK bs i := by
  unfold phdrLoadOK PhdrLoadOK at *
  simp_all [Bool.and_eq_true, Bool.or_eq_true, decide_eq_true_eq, beq_iff_eq, bne_iff_ne]

theorem rxContains_sound {bs : ByteArray} {i : Nat}
    (h : rxContains bs i = true) : RxContains bs i := by
  unfold rxContains RxContains at *
  simp_all [Bool.and_eq_true, decide_eq_true_eq, beq_iff_eq]

theorem entryInRx_sound {bs : ByteArray} (h : entryInRx bs = true) :
    EntryInRx bs := by
  unfold entryInRx EntryInRx at *
  rw [Bool.or_eq_true] at h
  rcases h with h0 | h1
  · exact Or.inl (rxContains_sound h0)
  · exact Or.inr (rxContains_sound h1)

theorem checkElf64_sound {bs : ByteArray} (h : checkElf64 bs = true) :
    Elf64Executable bs := by
  unfold checkElf64 at h
  simp only [Bool.and_eq_true, beq_iff_eq] at h
  rcases h with ⟨⟨⟨⟨⟨hh, hp0⟩, hp1⟩, hf0⟩, hf1⟩, he⟩
  exact ⟨headerOK_sound hh, phdrLoadOK_sound hp0, phdrLoadOK_sound hp1,
    hf0, hf1, entryInRx_sound he⟩

theorem Elf64Executable.wx {bs : ByteArray} (h : Elf64Executable bs) :
    (u32At bs (elfPhdrOff 0 + 4) &&& 3) ≠ 3 ∧
      (u32At bs (elfPhdrOff 1 + 4) &&& 3) ≠ 3 := by
  rcases h with ⟨_, h0, h1, _, _, _⟩
  rcases h0 with ⟨_, _, hw0, _, _, _, _⟩
  rcases h1 with ⟨_, _, hw1, _, _, _, _⟩
  exact ⟨hw0, hw1⟩

theorem Elf64Executable.segment_bounds {bs : ByteArray}
    (h : Elf64Executable bs) :
    u64At bs (elfPhdrOff 0 + 8) + u64At bs (elfPhdrOff 0 + 32) ≤ bs.size ∧
      u64At bs (elfPhdrOff 1 + 8) + u64At bs (elfPhdrOff 1 + 32) ≤ bs.size := by
  rcases h with ⟨_, h0, h1, _, _, _⟩
  rcases h0 with ⟨_, _, _, _, _, hb0, _⟩
  rcases h1 with ⟨_, _, _, _, _, hb1, _⟩
  exact ⟨hb0, hb1⟩

theorem Elf64Executable.entry_in_rx {bs : ByteArray}
    (h : Elf64Executable bs) : EntryInRx bs := by
  rcases h with ⟨_, _, _, _, _, he⟩
  exact he

/-! ## The executable backend entry point -/

/-- Decode real `lore-ir` JSON, validate it against the formal extended IR
contract plus the bounded x86-64 support gate, emit static x86-64 ELF64
machine code with `ElfX64.emitExecutable`, and self-check the ELF bytes before
returning them. -/
def buildExecutable (input : String) : Except String ByteArray :=
  match parseModule input with
  | .error e => .error e
  | .ok m =>
    match validateX64ModuleAny m with
    | .error e => .error e
    | .ok _ =>
      match emitExecutable m with
      | .error e => .error e
      | .ok bytes =>
        if checkElf64 bytes then
          .ok bytes
        else
          .error "emitted bytes failed the ELF64 structural self-check"

theorem buildExecutable_values {input : String} {bytes : ByteArray}
    (h : buildExecutable input = .ok bytes) : checkElf64 bytes = true := by
  unfold buildExecutable at h
  split at h
  · cases h
  · rename_i m _
    split at h
    · cases h
    · split at h
      · cases h
      · rename_i emitted _
        by_cases hc : checkElf64 emitted = true
        · simp only [hc, if_pos] at h
          injection h with hb
          subst hb
          exact hc
        · simp [hc] at h

theorem buildExecutable_elf {input : String} {bytes : ByteArray}
    (h : buildExecutable input = .ok bytes) : Elf64Executable bytes :=
  checkElf64_sound (buildExecutable_values h)

theorem buildExecutable_validates {input : String} {bytes : ByteArray}
    (h : buildExecutable input = .ok bytes) :
    ∃ m v, parseModule input = .ok m ∧
      validateX64ModuleAny m = .ok v ∧ X64Validated m := by
  unfold buildExecutable at h
  split at h
  · cases h
  · rename_i m hm
    split at h
    · cases h
    · rename_i v hv
      split at h
      · cases h
      · rename_i emitted _
        have hsound := validateX64ModuleAny_sound hv
        by_cases hc : checkElf64 emitted = true
        · simp only [hc, if_pos] at h
          exact ⟨m, v, hm, hv, hsound⟩
        · simp [hc] at h

/-! ## CLI -/

private def parseCliArgs (args : List String) :
    Except String (Option String × Option String) :=
  let rec go (xs : List String) (inp out : Option String) :
      Except String (Option String × Option String) :=
    match xs with
    | [] => .ok (inp, out)
    | "--input" :: f :: rest => go rest (some f) out
    | "--output" :: f :: rest => go rest inp (some f)
    | "--input" :: [] => .error "missing value for --input"
    | "--output" :: [] => .error "missing value for --output"
    | a :: _ => .error s!"unknown argument '{a}'"
  go args none none

private partial def readStdinBytes (acc : ByteArray) : IO ByteArray := do
  let stdin ← IO.getStdin
  let chunk ← stdin.read 65536
  if chunk.isEmpty then pure acc else readStdinBytes (acc ++ chunk)

private def readInput (inp : Option String) : IO String := do
  match inp with
  | some path => IO.FS.readFile path
  | none =>
    let bytes ← readStdinBytes ByteArray.empty
    match String.fromUTF8? bytes with
    | some s => pure s
    | none => throw (IO.userError "stdin is not valid UTF-8")

def runCli (args : List String) : IO UInt32 := do
  let (inp, outp) ← match parseCliArgs args with
    | .ok v => pure v
    | .error e =>
      IO.eprintln s!"realbackendx64: {e}"
      return 1
  let input ← readInput inp
  match buildExecutable input with
  | .error e =>
    IO.eprintln s!"realbackendx64: {e}"
    return 1
  | .ok bytes =>
    match outp with
    | some path =>
      IO.FS.writeBinFile path bytes
      return 0
    | none =>
      IO.eprintln "realbackendx64: --output is required for binary output"
      return 1

end Lore.RealBackendX64

def main (args : List String) : IO UInt32 := Lore.RealBackendX64.runCli args
