import IrJson
import MemoryIrSafety

/-!
# Verified bridge from real `lore-ir` JSON to memory/box/pointer/view semantics

`ValidateMemory.lean` translates the memory subset of real
`lang build --emit=ir-json` modules into `Lore.MemoryIr.Program`:

* scalar `bool`/`i32`/`i64`/`u32`/`u64` stack operations, comparisons and
  32/64-bit checked/unchecked casts;
* fixed-length arrays and structs, including stack-copy array/struct
  construction/access and structural field/array paths;
* locals, globals, stack-discipline CFG, and scalar print/assert/contract
  builtins;
* `Box` allocation/load/store/free, `laddr.local`/`laddr.global`,
  `lfield.addr`, `larray.addr`, `ptr.load`/`ptr.store`, and
  `view.new`/`view.get`/`view.set`/`view.target`/`view.index.*` operations.

The validator rejects unsupported types/opcodes (f64, strings, enums, narrow
casts, user calls, externs, other builtins) with explicit errors, translates
each function, and proves `validateModule_sound : validateModule m = .ok p ->
p.WellTyped`, with derived progress and preservation corollaries from
`MemoryIrSafety.lean`.  It is a model-level typing/trap-contract bridge, not a
refinement proof of the C backend or VM.
-/

namespace Lore.ValidateMemory

open Lore.IrJson
open Lore.MemoryIr (Ty Val UnOp BinOp CmpOp Program State)

abbrev SInstr := Lore.MemoryIr.Instr

/-! ## Type mapping and type environment -/

def memTyOfIndexGo (m : Module) : Nat → Nat → Except String Ty
  | 0, idx => .error s!"type index {idx} has cyclic or too-deep structure"
  | fuel + 1, idx =>
      match m.types[idx]? with
      | none => .error s!"type index {idx} is outside the module type table"
      | some t =>
          match t.kind with
          | .bool => .ok .bool
          | .i32 => .ok .i32
          | .i64 => .ok .i64
          | .u32 => .ok .u32
          | .u64 => .ok .u64
          | .array =>
              if t.len < 0 then
                .error s!"array type {idx} has a negative length"
              else
                match memTyOfIndexGo m fuel t.elem with
                | .ok elem => .ok (.array elem t.len.toNat)
                | .error e => .error e
          | .struct => .ok (.struct idx)
          | _ =>
              .error s!"type index {idx} has kind {repr t.kind}, which is outside the memory subset (bool/i32/i64/u32/u64/array/struct)"

def memTyOfIndex (m : Module) (idx : Nat) : Except String Ty :=
  memTyOfIndexGo m (m.types.size + 1) idx

def buildTypeEnv (m : Module) : Except String Lore.MemoryIr.TypeEnv := do
  let mut structs : List (Nat × List Ty) := []
  for i in [:m.types.size] do
    let t := m.types[i]!
    if t.kind == .struct then
      let fields ← t.fields.toList.mapM (fun f => memTyOfIndex m f.type)
      structs := structs ++ [(i, fields.reverse)]
  pure { structs := structs }

def unOpOf : Opcode → Option UnOp
  | .neg => some .neg
  | .not => some .not
  | .bitnot => some .bitnot
  | _ => none

def binOpOf : Opcode → Option BinOp
  | .add => some .add
  | .sub => some .sub
  | .mul => some .mul
  | .div => some .div
  | .mod => some .mod
  | .bitand => some .bitand
  | .bitor => some .bitor
  | .bitxor => some .bitxor
  | .shl => some .shl
  | .shr => some .shr
  | _ => none

def cmpOpOf : Opcode → Option CmpOp
  | .eq => some .eq
  | .ne => some .ne
  | .lt => some .lt
  | .le => some .le
  | .gt => some .gt
  | .ge => some .ge
  | _ => none

/-- Non-narrow 32/64-bit integer cast kind storage types. -/
def castKindTy : Nat → Option Ty
  | 4 => some .i32
  | 5 => some .i64
  | 8 => some .u32
  | 9 => some .u64
  | 10 => some .i64
  | 11 => some .u64
  | _ => none

structure BuiltinSig where
  args : List Ty
  ret : Option Ty
  deriving Repr, Inhabited

/-- Scalar builtins supported by the memory subset. -/
def builtinSig : Nat → Option BuiltinSig
  | 1 => some { args := [.i32], ret := none }        -- print_i32
  | 2 => some { args := [.i64], ret := none }        -- print_i64
  | 3 => some { args := [.u32], ret := none }        -- print_u32
  | 4 => some { args := [.u64], ret := none }        -- print_u64
  | 5 => some { args := [.bool], ret := none }       -- print_bool
  | 6 => some { args := [], ret := none }            -- print_nl
  | 8 => some { args := [], ret := none }            -- eprint_nl
  | 9 => some { args := [.bool], ret := none }       -- assert
  | 12 => some { args := [], ret := some .i32 }      -- os_args_count
  | 16 => some { args := [.i32], ret := none }       -- os_exit
  | 32 => some { args := [], ret := some .i64 }      -- os_wall_time_secs
  | 33 => some { args := [], ret := some .i64 }      -- os_wall_time_ns
  | 65 => some { args := [.bool], ret := none }      -- contract check
  | _ => none

private def fnName (fn : Function) : String := fn.name.getD "<anonymous>"

def stripPrefix? : List Ty → List Ty → Option (List Ty)
  | [], s => some s
  | _ :: _, [] => none
  | a :: as, b :: bs => if a == b then stripPrefix? as bs else none

theorem stripPrefix?_some {p s rest : List Ty}
    (h : stripPrefix? p s = some rest) : s = p ++ rest := by
  induction p generalizing s with
  | nil =>
      simp [stripPrefix?] at h
      subst h
      simp
  | cons a as ih =>
      cases s with
      | nil => simp [stripPrefix?] at h
      | cons b bs =>
          simp only [stripPrefix?] at h
          split at h
          · rename_i heq
            have hab : a = b := by simpa using heq
            subst hab
            rw [ih h]
            rfl
          · simp at h

/-! ## Instruction translation -/

def instrStep (m : Module) (env : Lore.MemoryIr.TypeEnv)
    (fn : Function) (resolve : Nat → Nat) (fnSize : Nat)
    (pc : Nat) (ins : Instr) (s : List Ty) :
    Except String (Array SInstr × Array (List Ty) × List (Nat × List Ty)) := do
  let fallthrough (out : List Ty) (instr : SInstr) (before : List Ty) := do
    if pc + 1 >= fnSize then
      throw s!"function {fnName fn} instruction {pc}: control falls off the end of the function"
    pure (#[instr], #[before], [(pc + 1, out)])
  match ins.op with
  | .nop =>
      if pc + 1 >= fnSize then
        throw s!"function {fnName fn} instruction {pc}: nop falls off the end"
      pure (#[.nop], #[s], [(pc + 1, s)])
  | .label =>
      if pc + 1 >= fnSize then
        throw s!"function {fnName fn} instruction {pc}: label falls off the end"
      pure (#[.label ins.a], #[s], [(pc + 1, s)])
  | .pushI32 =>
      if ins.type != 2 then
        throw s!"function {fnName fn} instruction {pc}: push.i32 requires type index 2"
      fallthrough (.i32 :: s) (.pushI32 (BitVec.ofInt 32 ins.i64)) s
  | .pushI64 =>
      if ins.type != 3 then
        throw s!"function {fnName fn} instruction {pc}: push.i64 requires type index 3"
      fallthrough (.i64 :: s) (.pushI64 (BitVec.ofInt 64 ins.i64)) s
  | .pushU32 =>
      if ins.type != 4 then
        throw s!"function {fnName fn} instruction {pc}: push.u32 requires type index 4"
      fallthrough (.u32 :: s) (.pushU32 (BitVec.ofNat 32 ins.u64)) s
  | .pushU64 =>
      if ins.type != 5 then
        throw s!"function {fnName fn} instruction {pc}: push.u64 requires type index 5"
      fallthrough (.u64 :: s) (.pushU64 (BitVec.ofNat 64 ins.u64)) s
  | .pushBool =>
      if ins.type != 1 then
        throw s!"function {fnName fn} instruction {pc}: push.bool requires type index 1"
      fallthrough (.bool :: s) (.pushBool (ins.u64 != 0)) s
  | .loadLocal =>
      let loc ← match fn.locals[ins.a]? with
        | some l => pure l
        | none => throw s!"function {fnName fn} instruction {pc}: local index {ins.a} out of range"
      if ins.type != loc.type then
        throw s!"function {fnName fn} instruction {pc}: load.local type index {ins.type} != local {ins.a} type {loc.type}"
      let ty ← memTyOfIndex m loc.type
      fallthrough (ty :: s) (.loadLocal ins.a ty) s
  | .storeLocal =>
      let loc ← match fn.locals[ins.a]? with
        | some l => pure l
        | none => throw s!"function {fnName fn} instruction {pc}: local index {ins.a} out of range"
      if ins.type != loc.type then
        throw s!"function {fnName fn} instruction {pc}: store.local type index {ins.type} != local {ins.a} type {loc.type}"
      let ty ← memTyOfIndex m loc.type
      let tail ← match s with
        | t :: tail => if t == ty then pure tail else throw s!"function {fnName fn} instruction {pc}: store.local expects {repr ty} on top, got {repr t}"
        | [] => throw s!"function {fnName fn} instruction {pc}: store.local stack underflow"
      fallthrough tail (.storeLocal ins.a ty) s
  | .loadGlobal =>
      let glb ← match m.globals[ins.a]? with
        | some g => pure g
        | none => throw s!"function {fnName fn} instruction {pc}: global index {ins.a} out of range"
      if ins.type != glb.type then
        throw s!"function {fnName fn} instruction {pc}: load.global type index {ins.type} != global {ins.a} type {glb.type}"
      let ty ← memTyOfIndex m glb.type
      fallthrough (ty :: s) (.loadGlobal ins.a ty) s
  | .storeGlobal =>
      let glb ← match m.globals[ins.a]? with
        | some g => pure g
        | none => throw s!"function {fnName fn} instruction {pc}: global index {ins.a} out of range"
      if ins.type != glb.type then
        throw s!"function {fnName fn} instruction {pc}: store.global type index {ins.type} != global {ins.a} type {glb.type}"
      let ty ← memTyOfIndex m glb.type
      let tail ← match s with
        | t :: tail => if t == ty then pure tail else throw s!"function {fnName fn} instruction {pc}: store.global expects {repr ty} on top, got {repr t}"
        | [] => throw s!"function {fnName fn} instruction {pc}: store.global stack underflow"
      fallthrough tail (.storeGlobal ins.a ty) s
  | .neg | .not | .bitnot =>
      let uop ← match unOpOf ins.op with
        | some u => pure u
        | none => throw s!"function {fnName fn} instruction {pc}: internal unary mapping error"
      let ty ← memTyOfIndex m ins.type
      let rty ← match Lore.MemoryIr.unaryResult uop ty with
        | some r => pure r
        | none => throw s!"function {fnName fn} instruction {pc}: unary {repr uop} undefined on {repr ty}"
      let tail ← match s with
        | t :: tail => if t == ty then pure tail else throw s!"function {fnName fn} instruction {pc}: unary expects {repr ty} on top, got {repr t}"
        | [] => throw s!"function {fnName fn} instruction {pc}: unary stack underflow"
      fallthrough (rty :: tail) (.unary uop ty) s
  | .add | .sub | .mul | .div | .mod | .bitand | .bitor | .bitxor | .shl | .shr =>
      let bop ← match binOpOf ins.op with
        | some b => pure b
        | none => throw s!"function {fnName fn} instruction {pc}: internal binary mapping error"
      let ty ← memTyOfIndex m ins.type
      let rty ← match Lore.MemoryIr.binaryResult bop ty with
        | some r => pure r
        | none => throw s!"function {fnName fn} instruction {pc}: binary {repr bop} undefined on {repr ty}"
      let tail ← match s with
        | t2 :: t1 :: tail =>
            if t2 == ty && t1 == ty then pure tail
            else throw s!"function {fnName fn} instruction {pc}: binary expects {repr ty} twice on stack, got {repr t2}, {repr t1}"
        | _ => throw s!"function {fnName fn} instruction {pc}: binary stack underflow (need two {repr ty})"
      fallthrough (rty :: tail) (.binary bop ty) s
  | .eq | .ne | .lt | .le | .gt | .ge =>
      let cop ← match cmpOpOf ins.op with
        | some c => pure c
        | none => throw s!"function {fnName fn} instruction {pc}: internal comparison mapping error"
      let ty ← memTyOfIndex m ins.type
      let rty ← match Lore.MemoryIr.cmpResult cop ty with
        | some r => pure r
        | none => throw s!"function {fnName fn} instruction {pc}: comparison {repr cop} undefined on {repr ty}"
      let tail ← match s with
        | t2 :: t1 :: tail =>
            if t2 == ty && t1 == ty then pure tail
            else throw s!"function {fnName fn} instruction {pc}: comparison expects {repr ty} twice on stack, got {repr t2}, {repr t1}"
        | _ => throw s!"function {fnName fn} instruction {pc}: comparison stack underflow (need two {repr ty})"
      fallthrough (rty :: tail) (.cmp cop ty) s
  | .cast =>
      if ins.b >= 512 then
        throw s!"function {fnName fn} instruction {pc}: cast source flags {ins.b} contain unsupported bits"
      let toTy ← memTyOfIndex m ins.type
      let fromTy ← match s with
        | t :: _ => pure t
        | [] => throw s!"function {fnName fn} instruction {pc}: cast stack underflow"
      let targetKind ← match castKindTy ins.a with
        | some ty => pure ty
        | none => throw s!"function {fnName fn} instruction {pc}: cast target kind {ins.a} is not a supported 32/64-bit integer kind"
      if targetKind != toTy then
        throw s!"function {fnName fn} instruction {pc}: cast target kind {ins.a} disagrees with target type {repr toTy}"
      let sourceKind ← match castKindTy (ins.b % 256) with
        | some ty => pure ty
        | none => throw s!"function {fnName fn} instruction {pc}: cast source kind {ins.b % 256} is not a supported 32/64-bit integer kind"
      if sourceKind != fromTy then
        throw s!"function {fnName fn} instruction {pc}: cast source kind {ins.b % 256} disagrees with stack type {repr fromTy}"
      if !(fromTy.isInt && toTy.isInt) then
        throw s!"function {fnName fn} instruction {pc}: cast operands must be integer types"
      let tail ← match s with
        | t :: tail => if t == fromTy then pure tail else throw s!"function {fnName fn} instruction {pc}: cast expects {repr fromTy} on top, got {repr t}"
        | [] => throw s!"function {fnName fn} instruction {pc}: cast stack underflow"
      fallthrough (toTy :: tail) (.cast fromTy toTy ((ins.b &&& 0x100) == 0)) s
  | .dup =>
      match s with
      | t :: tail => fallthrough (t :: t :: tail) .dup s
      | [] => throw s!"function {fnName fn} instruction {pc}: dup on empty stack"
  | .pop =>
      match s with
      | _ :: tail => fallthrough tail .pop s
      | [] => throw s!"function {fnName fn} instruction {pc}: pop on empty stack"
  | .jmp =>
      let target := resolve ins.a
      pure (#[.jmp target], #[s], [(target, s)])
  | .jz | .jnz =>
      let tail ← match s with
        | .bool :: tail => pure tail
        | _ => throw s!"function {fnName fn} instruction {pc}: branch condition must be bool, got stack {repr s}"
      if pc + 1 >= fnSize then
        throw s!"function {fnName fn} instruction {pc}: branch falls off the end"
      let target := resolve ins.a
      let instr : SInstr := if ins.op == .jz then .jz target else .jnz target
      pure (#[instr], #[s], [(target, tail), (pc + 1, tail)])
  | .structNew =>
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: type index {ins.type} out of range"
      if t.kind != .struct then
        throw s!"function {fnName fn} instruction {pc}: struct.new requires a struct type"
      if ins.a != t.fields.size then
        throw s!"function {fnName fn} instruction {pc}: struct.new field count {ins.a} != struct type field count {t.fields.size}"
      let fts ← match env.structFields? ins.type with
        | some fts => pure fts
        | none => throw s!"function {fnName fn} instruction {pc}: struct type {ins.type} is missing from the type environment"
      if s.take fts.length != fts then
        throw s!"function {fnName fn} instruction {pc}: struct.new stack fields {repr (s.take fts.length)} do not match {repr fts}"
      let tail := s.drop fts.length
      fallthrough (.struct ins.type :: tail) (.structNew ins.type) s
  | .structGet | .structSet =>
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: type index {ins.type} out of range"
      if t.kind != .struct then
        throw s!"function {fnName fn} instruction {pc}: struct access requires a struct type"
      if ins.a >= t.fields.size then
        throw s!"function {fnName fn} instruction {pc}: struct field index {ins.a} out of range"
      let fieldTy ← memTyOfIndex m t.fields[ins.a]!.type
      let mapped := t.fields.size - 1 - ins.a
      let fts ← match env.structFields? ins.type with
        | some fts => pure fts
        | none => throw s!"function {fnName fn} instruction {pc}: struct type {ins.type} is missing from the type environment"
      match fts[mapped]? with
      | some ft =>
          if ft != fieldTy then
            throw s!"function {fnName fn} instruction {pc}: mapped struct field type mismatch"
      | none => throw s!"function {fnName fn} instruction {pc}: mapped struct field index {mapped} out of range"
      if ins.op == .structGet then
        let tail ← match s with
          | .struct id :: tail =>
              if id == ins.type then pure tail
              else throw s!"function {fnName fn} instruction {pc}: struct.get stack type mismatch"
          | _ => throw s!"function {fnName fn} instruction {pc}: struct.get expects a struct on top"
        fallthrough (fieldTy :: tail) (.structGet ins.type mapped) s
      else
        let tail ← match s with
          | tval :: .struct id :: tail =>
              if tval == fieldTy && id == ins.type then pure tail
              else throw s!"function {fnName fn} instruction {pc}: struct.set stack type mismatch"
          | _ => throw s!"function {fnName fn} instruction {pc}: struct.set stack shape mismatch"
        fallthrough (.struct ins.type :: tail) (.structSet ins.type mapped) s
  | .arrayNew =>
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: array.new type index out of range"
      if t.kind != .array then
        throw s!"function {fnName fn} instruction {pc}: array.new requires an array type"
      if t.len < 0 || ins.a != t.len.toNat then
        throw s!"function {fnName fn} instruction {pc}: array.new count does not match declared array length"
      let elemTy ← memTyOfIndex m t.elem
      if s.take ins.a != List.replicate ins.a elemTy then
        throw s!"function {fnName fn} instruction {pc}: array.new expects {ins.a} elements of {repr elemTy} on the stack"
      let tail := s.drop ins.a
      fallthrough (.array elemTy t.len.toNat :: tail) (.arrayNew elemTy t.len.toNat) s
  | .arrayGet | .arraySet =>
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: array access type index out of range"
      if t.kind != .array || t.len < 0 then
        throw s!"function {fnName fn} instruction {pc}: array access requires an array type"
      let elemTy ← memTyOfIndex m t.elem
      let arrTy := Ty.array elemTy t.len.toNat
      if ins.op == .arrayGet then
        let (idxTy, tail) ← match s with
          | idxTy :: arrTy' :: tail =>
              if arrTy' == arrTy && idxTy.isInt then pure (idxTy, tail)
              else throw s!"function {fnName fn} instruction {pc}: array.get type/index mismatch"
          | _ => throw s!"function {fnName fn} instruction {pc}: array.get stack mismatch"
        fallthrough (elemTy :: tail) (.arrayGet elemTy idxTy) s
      else
        let (idxTy, tail) ← match s with
          | valTy :: idxTy :: arrTy' :: tail =>
              if valTy == elemTy && idxTy.isInt && arrTy' == arrTy then pure (idxTy, tail)
              else throw s!"function {fnName fn} instruction {pc}: array.set type mismatch"
          | _ => throw s!"function {fnName fn} instruction {pc}: array.set stack mismatch"
        fallthrough (arrTy :: tail) (.arraySet elemTy idxTy) s
  | .laddrLocal =>
      if ins.a >= fn.locals.size then
        throw s!"function {fnName fn} instruction {pc}: local index {ins.a} out of range"
      fallthrough (.i64 :: s) (.laddrLocal ins.a) s
  | .laddrGlobal =>
      if ins.a >= m.globals.size then
        throw s!"function {fnName fn} instruction {pc}: global index {ins.a} out of range"
      fallthrough (.i64 :: s) (.laddrGlobal ins.a) s
  | .lfieldAddr =>
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: lfield.addr type index out of range"
      if t.kind != .struct then
        throw s!"function {fnName fn} instruction {pc}: lfield.addr requires a struct type"
      if ins.a >= t.fields.size then
        throw s!"function {fnName fn} instruction {pc}: lfield.addr field index out of range"
      let mapped := t.fields.size - 1 - ins.a
      let tail ← match s with
        | .i64 :: tail => pure tail
        | _ => throw s!"function {fnName fn} instruction {pc}: lfield.addr expects an i64 pointer on the stack"
      fallthrough (.i64 :: tail) (.lfieldAddr ins.type mapped) s
  | .larrayAddr =>
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: larray.addr type index out of range"
      if t.kind != .array || t.len < 0 then
        throw s!"function {fnName fn} instruction {pc}: larray.addr requires an array type"
      let elemTy ← memTyOfIndex m t.elem
      let tail ← match s with
        | idxTy :: .i64 :: tail =>
            if idxTy.isInt then pure tail
            else throw s!"function {fnName fn} instruction {pc}: larray.addr index must be integer"
        | _ => throw s!"function {fnName fn} instruction {pc}: larray.addr expects index and pointer"
      fallthrough (.i64 :: tail) (.larrayAddr elemTy t.len.toNat) s
  | .ptrLoad =>
      let ty ← memTyOfIndex m ins.type
      let tail ← match s with
        | .i64 :: tail => pure tail
        | _ => throw s!"function {fnName fn} instruction {pc}: ptr.load expects an i64 pointer"
      fallthrough (ty :: tail) (.ptrLoad ty) s
  | .ptrStore =>
      let ty ← memTyOfIndex m ins.type
      let tail ← match s with
        | valTy :: .i64 :: tail =>
            if valTy == ty then pure tail
            else throw s!"function {fnName fn} instruction {pc}: ptr.store value type mismatch"
        | _ => throw s!"function {fnName fn} instruction {pc}: ptr.store expects value and pointer"
      fallthrough (ty :: tail) (.ptrStore ty) s
  | .boxNew =>
      let ty ← memTyOfIndex m ins.type
      let tail ← match s with
        | t :: tail => if t == ty then pure tail else throw s!"function {fnName fn} instruction {pc}: box.new value type mismatch"
        | [] => throw s!"function {fnName fn} instruction {pc}: box.new stack underflow"
      fallthrough (.i64 :: tail) (.boxNew ty) s
  | .boxGet =>
      let ty ← memTyOfIndex m ins.type
      let tail ← match s with
        | .i64 :: tail => pure tail
        | _ => throw s!"function {fnName fn} instruction {pc}: box.get expects an i64 handle"
      fallthrough (ty :: tail) (.boxGet ty) s
  | .boxSet =>
      let ty ← memTyOfIndex m ins.type
      let tail ← match s with
        | valTy :: .i64 :: tail =>
            if valTy == ty then pure tail
            else throw s!"function {fnName fn} instruction {pc}: box.set value type mismatch"
        | _ => throw s!"function {fnName fn} instruction {pc}: box.set expects value and handle"
      fallthrough (.i64 :: tail) (.boxSet ty) s
  | .boxFree =>
      let tail ← match s with
        | .i64 :: tail => pure tail
        | _ => throw s!"function {fnName fn} instruction {pc}: box.free expects an i64 handle"
      fallthrough tail .boxFree s
  | .viewNew =>
      let ty ← memTyOfIndex m ins.type
      if ins.b > 1 then
        throw s!"function {fnName fn} instruction {pc}: view.new mutability flag must be 0 or 1"
      let tail ← match s with
        | .i64 :: .i64 :: tail => pure tail
        | _ => throw s!"function {fnName fn} instruction {pc}: view.new expects owner and target i64 handles"
      fallthrough (.i64 :: tail) (.viewNew ty ins.a (ins.b == 0)) s
  | .viewGet =>
      let ty ← memTyOfIndex m ins.type
      let tail ← match s with
        | .i64 :: tail => pure tail
        | _ => throw s!"function {fnName fn} instruction {pc}: view.get expects an i64 handle"
      fallthrough (ty :: tail) (.viewGet ty) s
  | .viewSet =>
      let ty ← memTyOfIndex m ins.type
      let tail ← match s with
        | valTy :: .i64 :: tail =>
            if valTy == ty then pure tail
            else throw s!"function {fnName fn} instruction {pc}: view.set value type mismatch"
        | _ => throw s!"function {fnName fn} instruction {pc}: view.set expects value and handle"
      fallthrough (ty :: tail) (.viewSet ty) s
  | .viewTarget =>
      let tail ← match s with
        | .i64 :: tail => pure tail
        | _ => throw s!"function {fnName fn} instruction {pc}: view.target expects an i64 handle"
      fallthrough (.i64 :: tail) (.viewTarget (ins.a != 0)) s
  | .viewIndexAddr =>
      let ty ← memTyOfIndex m ins.type
      let tail ← match s with
        | idxTy :: .i64 :: tail =>
            if idxTy.isInt then pure tail
            else throw s!"function {fnName fn} instruction {pc}: view.index.addr index must be integer"
        | _ => throw s!"function {fnName fn} instruction {pc}: view.index.addr expects index and handle"
      fallthrough (.i64 :: tail) (.viewIndexAddr ty (ins.a != 0)) s
  | .viewIndexGet =>
      let ty ← memTyOfIndex m ins.type
      let tail ← match s with
        | idxTy :: .i64 :: tail =>
            if idxTy.isInt then pure tail
            else throw s!"function {fnName fn} instruction {pc}: view.index.get index must be integer"
        | _ => throw s!"function {fnName fn} instruction {pc}: view.index.get expects index and handle"
      fallthrough (ty :: tail) (.viewIndexGet ty) s
  | .viewIndexSet =>
      let ty ← memTyOfIndex m ins.type
      let tail ← match s with
        | valTy :: idxTy :: .i64 :: tail =>
            if valTy == ty && idxTy.isInt then pure tail
            else throw s!"function {fnName fn} instruction {pc}: view.index.set type mismatch"
        | _ => throw s!"function {fnName fn} instruction {pc}: view.index.set expects value, index and handle"
      fallthrough (ty :: tail) (.viewIndexSet ty) s
  | .callBuiltin =>
      let sig ← match builtinSig ins.a with
        | some sig => pure sig
        | none => throw s!"function {fnName fn} instruction {pc}: builtin id {ins.a} is outside the memory subset"
      if ins.b != sig.args.length then
        throw s!"function {fnName fn} instruction {pc}: builtin {ins.a} argument count {ins.b} != expected {sig.args.length}"
      let expectedRetIdx := match sig.ret with
        | none => 0
        | some ty => match ty with
            | .bool => 1 | .i32 => 2 | .i64 => 3 | .u32 => 4 | .u64 => 5
            | _ => 0
      if ins.type != expectedRetIdx then
        throw s!"function {fnName fn} instruction {pc}: builtin {ins.a} result type index {ins.type} != expected {expectedRetIdx}"
      let tail ← match stripPrefix? sig.args s with
        | some tail => pure tail
        | none => throw s!"function {fnName fn} instruction {pc}: builtin {ins.a} argument stack does not match expected prefix"
      if pc + 1 >= fnSize then
        throw s!"function {fnName fn} instruction {pc}: builtin call falls off the end"
      match sig.ret with
      | none => pure (#[.builtinVoid ins.a sig.args], #[s], [(pc + 1, tail)])
      | some retTy => pure (#[.builtinRet ins.a sig.args retTy], #[s], [(pc + 1, retTy :: tail)])
  | .ret =>
      if ins.type != fn.retType then
        throw s!"function {fnName fn} instruction {pc}: ret type index {ins.type} != function return type {fn.retType}"
      if fn.retType == 0 then
        if s != [] then
          throw s!"function {fnName fn} instruction {pc}: void ret expects empty stack, got {repr s}"
        pure (#[.pushBool false, .ret], #[[], [.bool]], [])
      else
        let ty ← memTyOfIndex m fn.retType
        if s != [ty] then
          throw s!"function {fnName fn} instruction {pc}: ret expects stack {repr [ty]}, got {repr s}"
        pure (#[.ret], #[s], [])
  | other =>
      throw s!"function {fnName fn} instruction {pc}: opcode {repr other} is outside the memory stack-IR subset"

/-! ## Static pre-scan of every instruction (including unreachable code) -/

def checkMeta (m : Module) (env : Lore.MemoryIr.TypeEnv)
    (fn : Function) (labels : Array (Option Nat))
    (pc : Nat) (ins : Instr) : Except String Unit := do
  let requireType (idx : Nat) : Except String Ty := memTyOfIndex m idx
  let requireRange (label : String) (idx count : Nat) : Except String Unit := do
    if idx >= count then
      throw s!"function {fnName fn} instruction {pc}: {label} index {idx} out of range (count {count})"
  if ins.b > 4294967295 then
    throw s!"function {fnName fn} instruction {pc}: operand b exceeds u32"
  match ins.op with
  | .nop | .dup | .pop => pure ()
  | .label =>
      if ins.a >= fn.nLabels then
        throw s!"function {fnName fn} instruction {pc}: label id {ins.a} out of range"
  | .pushI32 => if ins.type != 2 then throw s!"function {fnName fn} instruction {pc}: push.i32 requires type index 2"
  | .pushI64 => if ins.type != 3 then throw s!"function {fnName fn} instruction {pc}: push.i64 requires type index 3"
  | .pushU32 => if ins.type != 4 then throw s!"function {fnName fn} instruction {pc}: push.u32 requires type index 4"
  | .pushU64 => if ins.type != 5 then throw s!"function {fnName fn} instruction {pc}: push.u64 requires type index 5"
  | .pushBool => if ins.type != 1 then throw s!"function {fnName fn} instruction {pc}: push.bool requires type index 1"
  | .loadLocal | .storeLocal =>
      requireRange "local" ins.a fn.locals.size
      let loc := fn.locals[ins.a]!
      if ins.type != loc.type then
        throw s!"function {fnName fn} instruction {pc}: local access type {ins.type} != local type {loc.type}"
      let _ ← requireType loc.type
      pure ()
  | .loadGlobal | .storeGlobal =>
      requireRange "global" ins.a m.globals.size
      let glb := m.globals[ins.a]!
      if ins.type != glb.type then
        throw s!"function {fnName fn} instruction {pc}: global access type {ins.type} != global type {glb.type}"
      let _ ← requireType glb.type
      pure ()
  | .neg | .not | .bitnot =>
      let uop ← match unOpOf ins.op with
        | some u => pure u
        | none => throw s!"function {fnName fn} instruction {pc}: unsupported unary opcode"
      let ty ← requireType ins.type
      match Lore.MemoryIr.unaryResult uop ty with
      | some _ => pure ()
      | none => throw s!"function {fnName fn} instruction {pc}: unary undefined on {repr ty}"
  | .add | .sub | .mul | .div | .mod | .bitand | .bitor | .bitxor | .shl | .shr =>
      let bop ← match binOpOf ins.op with
        | some b => pure b
        | none => throw s!"function {fnName fn} instruction {pc}: unsupported binary opcode"
      let ty ← requireType ins.type
      match Lore.MemoryIr.binaryResult bop ty with
      | some _ => pure ()
      | none => throw s!"function {fnName fn} instruction {pc}: binary undefined on {repr ty}"
  | .eq | .ne | .lt | .le | .gt | .ge =>
      let cop ← match cmpOpOf ins.op with
        | some c => pure c
        | none => throw s!"function {fnName fn} instruction {pc}: unsupported comparison opcode"
      let ty ← requireType ins.type
      match Lore.MemoryIr.cmpResult cop ty with
      | some _ => pure ()
      | none => throw s!"function {fnName fn} instruction {pc}: comparison undefined on {repr ty}"
  | .cast =>
      if ins.b >= 512 then
        throw s!"function {fnName fn} instruction {pc}: cast flags exceed supported bits"
      let toTy ← requireType ins.type
      match castKindTy ins.a with
      | some t => if t != toTy then throw s!"function {fnName fn} instruction {pc}: cast target kind/type mismatch"
      | none => throw s!"function {fnName fn} instruction {pc}: unsupported cast target kind {ins.a}"
      match castKindTy (ins.b % 256) with
      | some _ => pure ()
      | none => throw s!"function {fnName fn} instruction {pc}: unsupported cast source kind {ins.b % 256}"
      if !(toTy.isInt) then
        throw s!"function {fnName fn} instruction {pc}: cast target is not an integer type"
  | .jmp | .jz | .jnz =>
      if ins.a >= fn.nLabels then
        throw s!"function {fnName fn} instruction {pc}: jump label id {ins.a} out of range"
      match labels[ins.a]? with
      | some (some _) => pure ()
      | _ => throw s!"function {fnName fn} instruction {pc}: jump target label L{ins.a} is undefined"
  | .structNew =>
      requireRange "struct field count" 0 1
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: type index {ins.type} out of range"
      if t.kind != .struct then throw s!"function {fnName fn} instruction {pc}: struct.new requires a struct type"
      if ins.a != t.fields.size then throw s!"function {fnName fn} instruction {pc}: struct.new field count mismatch"
      match env.structFields? ins.type with
      | some _ => pure ()
      | none => throw s!"function {fnName fn} instruction {pc}: struct type missing from type environment"
      for f in t.fields do
        let _ ← requireType f.type
      pure ()
  | .structGet | .structSet =>
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: type index {ins.type} out of range"
      if t.kind != .struct then throw s!"function {fnName fn} instruction {pc}: struct access requires a struct type"
      if ins.a >= t.fields.size then throw s!"function {fnName fn} instruction {pc}: struct field index out of range"
      let _ ← requireType t.fields[ins.a]!.type
      pure ()
  | .arrayNew =>
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: type index {ins.type} out of range"
      if t.kind != .array then throw s!"function {fnName fn} instruction {pc}: array.new requires an array type"
      if t.len < 0 || ins.a != t.len.toNat then
        throw s!"function {fnName fn} instruction {pc}: array.new count does not match declared length"
      let _ ← requireType t.elem
      pure ()
  | .arrayGet | .arraySet =>
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: type index {ins.type} out of range"
      if t.kind != .array || t.len < 0 then throw s!"function {fnName fn} instruction {pc}: array access requires an array type"
      let _ ← requireType t.elem
      pure ()
  | .laddrLocal => requireRange "local" ins.a fn.locals.size
  | .laddrGlobal => requireRange "global" ins.a m.globals.size
  | .lfieldAddr =>
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: lfield.addr type index out of range"
      if t.kind != .struct then throw s!"function {fnName fn} instruction {pc}: lfield.addr requires a struct type"
      if ins.a >= t.fields.size then throw s!"function {fnName fn} instruction {pc}: lfield.addr field index out of range"
      pure ()
  | .larrayAddr =>
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: larray.addr type index out of range"
      if t.kind != .array || t.len < 0 then throw s!"function {fnName fn} instruction {pc}: larray.addr requires an array type"
      let _ ← requireType t.elem
      pure ()
  | .ptrLoad | .boxGet | .viewGet =>
      let _ ← requireType ins.type
      pure ()
  | .ptrStore | .boxNew | .boxSet | .viewSet | .viewNew | .viewIndexGet | .viewIndexSet | .viewIndexAddr =>
      let _ ← requireType ins.type
      if ins.op == .viewNew && ins.b > 1 then
        throw s!"function {fnName fn} instruction {pc}: view.new mutability flag must be 0 or 1"
      pure ()
  | .boxFree | .viewTarget => pure ()
  | .callBuiltin =>
      match builtinSig ins.a with
      | none => throw s!"function {fnName fn} instruction {pc}: builtin id {ins.a} is outside the memory subset"
      | some sig =>
          if ins.b != sig.args.length then
            throw s!"function {fnName fn} instruction {pc}: builtin argument count mismatch"
          let expectedRetIdx := match sig.ret with
            | none => 0
            | some ty => match ty with
                | .bool => 1 | .i32 => 2 | .i64 => 3 | .u32 => 4 | .u64 => 5
                | _ => 0
          if ins.type != expectedRetIdx then
            throw s!"function {fnName fn} instruction {pc}: builtin result type index mismatch"
  | .ret =>
      if ins.type != fn.retType then
        throw s!"function {fnName fn} instruction {pc}: ret type != function return type"
      if fn.retType != 0 then
        let _ ← requireType fn.retType
      pure ()
  | other =>
      throw s!"function {fnName fn} instruction {pc}: opcode {repr other} is outside the memory subset"

/-! ## Reachability / stack dataflow -/

def buildLabels (fn : Function) : Except String (Array (Option Nat)) := Id.run do
  let mut labels : Array (Option Nat) := Array.mkArray fn.nLabels none
  for pc in [:fn.instrs.size] do
    let ins := fn.instrs[pc]!
    if ins.op == .label then
      if ins.a >= fn.nLabels then
        return .error s!"function {fnName fn} instruction {pc}: label id {ins.a} out of range"
      match labels[ins.a]! with
      | some _ =>
          return .error s!"function {fnName fn} instruction {pc}: duplicate definition of label L{ins.a}"
      | none => labels := labels.set! ins.a (some pc)
  return .ok labels

def resolveOld (labels : Array (Option Nat)) (label : Nat) : Nat :=
  match labels[label]? with
  | some (some pc) => pc
  | _ => 0

def addEdge (stacks : Array (Option (List Ty)))
    (queue : List (Nat × List Ty)) (pc : Nat) (s : List Ty) :
    Except String (Array (Option (List Ty)) × List (Nat × List Ty)) := do
  match stacks[pc]? with
  | none => throw s!"branch/fallthrough target {pc} is out of bounds"
  | some existing =>
      match existing with
      | some prev =>
          if prev == s then pure (stacks, queue)
          else throw s!"stack type conflict at instruction {pc}: incoming {repr s}, previously {repr prev}"
      | none =>
          pure (stacks.set! pc (some s), queue ++ [(pc, s)])

def addEdges (stacks : Array (Option (List Ty)))
    (queue : List (Nat × List Ty)) :
    List (Nat × List Ty) → Except String (Array (Option (List Ty)) × List (Nat × List Ty))
  | [] => pure (stacks, queue)
  | e :: es => do
      let (stacks, queue) ← addEdge stacks queue e.1 e.2
      addEdges stacks queue es

def propagate (m : Module) (env : Lore.MemoryIr.TypeEnv)
    (fn : Function) (labels : Array (Option Nat))
    (fuel : Nat) (stacks : Array (Option (List Ty)))
    (queue : List (Nat × List Ty)) : Except String (Array (Option (List Ty))) :=
  match fuel with
  | 0 =>
      match queue with
      | [] => pure stacks
      | _ => throw "stack type inference did not converge"
  | fuel + 1 =>
      match queue with
      | [] => pure stacks
      | (pc, s) :: rest =>
          match fn.instrs[pc]? with
          | none => throw s!"internal: queued instruction {pc} out of range"
          | some ins =>
              match instrStep m env fn (resolveOld labels) fn.instrs.size pc ins s with
              | .error e => .error e
              | .ok (_, _, edges) => do
                  let (stacks, queue) ← addEdges stacks rest edges
                  propagate m env fn labels fuel stacks queue

def expandLen (ins : Instr) : Nat :=
  match ins.op with
  | .ret => if ins.type == 0 then 2 else 1
  | _ => 1

/-! ## Raw validated function and executable static checker -/

structure Raw where
  env : Lore.MemoryIr.TypeEnv
  code : Array SInstr
  stackTypes : Array (List Ty)
  localTys : List Ty
  globalTys : List Ty
  retTy : Ty
  deriving Repr

def Raw.toProgram (r : Raw) : Program :=
  { env := r.env
    code := r.code
    stackTypes := r.stackTypes
    localTys := r.localTys
    globalTys := r.globalTys
    retTy := r.retTy }

private def nextAtBool (r : Raw) (pc : Nat) (st : List Ty) : Bool :=
  decide (pc + 1 < r.code.size) && (r.stackTypes[pc + 1]? == some st)

private def targetAtBool (r : Raw) (target : Nat) (st : List Ty) : Bool :=
  decide (target < r.code.size) && (r.stackTypes[target]? == some st)

def checkInstrBool (r : Raw) (pc : Nat) (instr : SInstr) (s : List Ty) : Bool :=
  let nextAt (st : List Ty) := nextAtBool r pc st
  let targetAt (target : Nat) (st : List Ty) := targetAtBool r target st
  match instr with
  | .nop => nextAt s
  | .label _ => nextAt s
  | .pushBool _ => nextAt (.bool :: s)
  | .pushI32 _ => nextAt (.i32 :: s)
  | .pushI64 _ => nextAt (.i64 :: s)
  | .pushU32 _ => nextAt (.u32 :: s)
  | .pushU64 _ => nextAt (.u64 :: s)
  | .loadLocal idx ty => (r.localTys[idx]? == some ty) && nextAt (ty :: s)
  | .storeLocal idx ty =>
      match s with
      | t :: tail => (t == ty) && (r.localTys[idx]? == some ty) && nextAt tail
      | [] => false
  | .loadGlobal idx ty => (r.globalTys[idx]? == some ty) && nextAt (ty :: s)
  | .storeGlobal idx ty =>
      match s with
      | t :: tail => (t == ty) && (r.globalTys[idx]? == some ty) && nextAt tail
      | [] => false
  | .unary op ty =>
      match s with
      | t :: tail =>
          (t == ty) &&
            (match Lore.MemoryIr.unaryResult op ty with
             | some rty => nextAt (rty :: tail)
             | none => false)
      | [] => false
  | .binary op ty =>
      match s with
      | t2 :: t1 :: tail =>
          (t2 == ty) && (t1 == ty) &&
            (match Lore.MemoryIr.binaryResult op ty with
             | some rty => nextAt (rty :: tail)
             | none => false)
      | _ => false
  | .cmp op ty =>
      match s with
      | t2 :: t1 :: tail =>
          (t2 == ty) && (t1 == ty) &&
            (match Lore.MemoryIr.cmpResult op ty with
             | some rty => nextAt (rty :: tail)
             | none => false)
      | _ => false
  | .cast fromTy toTy _ =>
      match s with
      | t :: tail =>
          (t == fromTy) && fromTy.isInt && toTy.isInt && nextAt (toTy :: tail)
      | [] => false
  | .dup =>
      match s with
      | t :: tail => nextAt (t :: t :: tail)
      | [] => false
  | .pop =>
      match s with
      | _ :: tail => nextAt tail
      | [] => false
  | .jmp target => targetAt target s
  | .jz target =>
      match s with
      | Ty.bool :: tail => targetAt target tail && nextAt tail
      | _ => false
  | .jnz target =>
      match s with
      | Ty.bool :: tail => targetAt target tail && nextAt tail
      | _ => false
  | .structNew id =>
      match r.env.structFields? id with
      | some fts => (s.take fts.length == fts) && nextAt (.struct id :: s.drop fts.length)
      | none => false
  | .structGet id fieldIdx =>
      match s with
      | Ty.struct sid :: tail =>
          match r.env.structFields? id with
          | some fts =>
              match fts[fieldIdx]? with
              | some fieldTy => (sid == id) && nextAt (fieldTy :: tail)
              | none => false
          | none => false
      | _ => false
  | .structSet id fieldIdx =>
      match s with
      | tval :: Ty.struct sid :: tail =>
          match r.env.structFields? id with
          | some fts =>
              match fts[fieldIdx]? with
              | some fieldTy =>
                  (sid == id) && (tval == fieldTy) && nextAt (.struct id :: tail)
              | none => false
          | none => false
      | _ => false
  | .arrayNew elemTy len =>
      (s.take len == List.replicate len elemTy) &&
        nextAt (.array elemTy len :: s.drop len)
  | .arrayGet elemTy idxTy =>
      match s with
      | t :: arrTy :: tail =>
          (t == idxTy) && idxTy.isInt &&
            (match arrTy with
             | .array e len => (e == elemTy) && nextAt (elemTy :: tail)
             | _ => false)
      | _ => false
  | .arraySet elemTy idxTy =>
      match s with
      | valTy :: idxTy' :: arrTy :: tail =>
          (valTy == elemTy) && (idxTy' == idxTy) && idxTy.isInt &&
            (match arrTy with
             | .array e len => (e == elemTy) && nextAt (.array elemTy len :: tail)
             | _ => false)
      | _ => false
  | .laddrLocal idx => decide (idx < r.localTys.length) && nextAt (.i64 :: s)
  | .laddrGlobal idx => decide (idx < r.globalTys.length) && nextAt (.i64 :: s)
  | .lfieldAddr id fieldIdx =>
      match s with
      | .i64 :: tail =>
          (match r.env.structFields? id with
           | some fts => decide (fieldIdx < fts.length) && nextAt (.i64 :: tail)
           | none => false)
      | _ => false
  | .larrayAddr elemTy len =>
      match s with
      | idxTy :: .i64 :: tail => idxTy.isInt && nextAt (.i64 :: tail)
      | _ => false
  | .ptrLoad ty =>
      match s with
      | .i64 :: tail => nextAt (ty :: tail)
      | _ => false
  | .ptrStore ty =>
      match s with
      | valTy :: .i64 :: tail => (valTy == ty) && nextAt (ty :: tail)
      | _ => false
  | .boxNew elemTy =>
      match s with
      | t :: tail => (t == elemTy) && nextAt (.i64 :: tail)
      | _ => false
  | .boxGet elemTy =>
      match s with
      | .i64 :: tail => nextAt (elemTy :: tail)
      | _ => false
  | .boxSet elemTy =>
      match s with
      | valTy :: .i64 :: tail => (valTy == elemTy) && nextAt (.i64 :: tail)
      | _ => false
  | .boxFree =>
      match s with
      | .i64 :: tail => nextAt tail
      | _ => false
  | .viewNew ty len readonly =>
      match s with
      | .i64 :: .i64 :: tail => nextAt (.i64 :: tail)
      | _ => false
  | .viewGet ty =>
      match s with
      | .i64 :: tail => nextAt (ty :: tail)
      | _ => false
  | .viewSet ty =>
      match s with
      | valTy :: .i64 :: tail => (valTy == ty) && nextAt (ty :: tail)
      | _ => false
  | .viewTarget _ =>
      match s with
      | .i64 :: tail => nextAt (.i64 :: tail)
      | _ => false
  | .viewIndexAddr elemTy _ =>
      match s with
      | idxTy :: .i64 :: tail => idxTy.isInt && nextAt (.i64 :: tail)
      | _ => false
  | .viewIndexGet elemTy =>
      match s with
      | idxTy :: .i64 :: tail => idxTy.isInt && nextAt (elemTy :: tail)
      | _ => false
  | .viewIndexSet elemTy =>
      match s with
      | valTy :: idxTy :: .i64 :: tail =>
          (valTy == elemTy) && idxTy.isInt && nextAt (elemTy :: tail)
      | _ => false
  | .builtinVoid f argTys =>
      match stripPrefix? argTys s with
      | some tail => nextAt tail
      | none => false
  | .builtinRet f argTys retTy =>
      match stripPrefix? argTys s with
      | some tail => nextAt (retTy :: tail)
      | none => false
  | .ret => s == [r.retTy]

theorem checkInstrBool_sound {r : Raw} {pc : Nat} {instr : SInstr} {s : List Ty}
    (h : checkInstrBool r pc instr s = true) :
    Lore.MemoryIr.InstrTyped r.toProgram pc instr s := by
  cases instr with
  | nop =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.MemoryIr.InstrTyped]
      unfold Lore.MemoryIr.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | label id =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.MemoryIr.InstrTyped]
      unfold Lore.MemoryIr.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushBool b =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.MemoryIr.InstrTyped]
      unfold Lore.MemoryIr.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushI32 v =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.MemoryIr.InstrTyped]
      unfold Lore.MemoryIr.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushI64 v =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.MemoryIr.InstrTyped]
      unfold Lore.MemoryIr.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushU32 v =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.MemoryIr.InstrTyped]
      unfold Lore.MemoryIr.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushU64 v =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.MemoryIr.InstrTyped]
      unfold Lore.MemoryIr.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | loadLocal idx ty =>
      simp only [checkInstrBool, Bool.and_eq_true] at h
      rcases h with ⟨hloc, hnext⟩
      simp only [Lore.MemoryIr.InstrTyped]
      unfold Lore.MemoryIr.NextAt
      simp only [Raw.toProgram]
      have hloc' : r.localTys[idx]? = some ty := by simpa using hloc
      have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (ty :: s) := by
        simp [nextAtBool, Bool.and_eq_true] at hnext
        exact hnext
      exact ⟨hloc', hnext'⟩
  | storeLocal idx ty =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          simp only [Bool.and_eq_true] at h
          rcases h with ⟨⟨hty, hloc⟩, hnext⟩
          have hteq : t = ty := by simpa using hty
          have hloc' : r.localTys[idx]? = some ty := by simpa using hloc
          have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some tail := by
            simp [nextAtBool, Bool.and_eq_true] at hnext
            exact hnext
          simp only [Lore.MemoryIr.InstrTyped]
          unfold Lore.MemoryIr.NextAt
          simp only [Raw.toProgram]
          refine ⟨tail, ?_, hloc', hnext'⟩
          simp [hteq]
  | loadGlobal idx ty =>
      simp only [checkInstrBool, Bool.and_eq_true] at h
      rcases h with ⟨hglb, hnext⟩
      simp only [Lore.MemoryIr.InstrTyped]
      unfold Lore.MemoryIr.NextAt
      simp only [Raw.toProgram]
      have hglb' : r.globalTys[idx]? = some ty := by simpa using hglb
      have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (ty :: s) := by
        simp [nextAtBool, Bool.and_eq_true] at hnext
        exact hnext
      exact ⟨hglb', hnext'⟩
  | storeGlobal idx ty =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          simp only [Bool.and_eq_true] at h
          rcases h with ⟨⟨hty, hglb⟩, hnext⟩
          have hteq : t = ty := by simpa using hty
          have hglb' : r.globalTys[idx]? = some ty := by simpa using hglb
          have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some tail := by
            simp [nextAtBool, Bool.and_eq_true] at hnext
            exact hnext
          simp only [Lore.MemoryIr.InstrTyped]
          unfold Lore.MemoryIr.NextAt
          simp only [Raw.toProgram]
          refine ⟨tail, ?_, hglb', hnext'⟩
          simp [hteq]
  | unary op ty =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          simp only [Bool.and_eq_true] at h
          rcases h with ⟨hty, hres⟩
          have hteq : t = ty := by simpa using hty
          have hres' : ∃ rty, Lore.MemoryIr.unaryResult op ty = some rty ∧
              pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
            split at hres
            · rename_i rty hr
              have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                simp [nextAtBool, Bool.and_eq_true] at hres
                exact hres
              exact ⟨rty, hr, hn⟩
            · simp at hres
          rcases hres' with ⟨rty, hr, hn⟩
          simp only [Lore.MemoryIr.InstrTyped]
          unfold Lore.MemoryIr.NextAt
          simp only [Raw.toProgram]
          refine ⟨tail, rty, ?_, hr, hn⟩
          simp [hteq]
  | binary op ty =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t2 rest =>
          cases rest with
          | nil => simp at h
          | cons t1 tail =>
              simp only [Bool.and_eq_true] at h
              rcases h with ⟨⟨ht2, ht1⟩, hres⟩
              have h2 : t2 = ty := by simpa using ht2
              have h1 : t1 = ty := by simpa using ht1
              have hres' : ∃ rty, Lore.MemoryIr.binaryResult op ty = some rty ∧
                  pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                split at hres
                · rename_i rty hr
                  have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                    simp [nextAtBool, Bool.and_eq_true] at hres
                    exact hres
                  exact ⟨rty, hr, hn⟩
                · simp at hres
              rcases hres' with ⟨rty, hr, hn⟩
              simp only [Lore.MemoryIr.InstrTyped]
              unfold Lore.MemoryIr.NextAt
              simp only [Raw.toProgram]
              refine ⟨tail, rty, ?_, hr, hn⟩
              simp [h2, h1]
  | cmp op ty =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t2 rest =>
          cases rest with
          | nil => simp at h
          | cons t1 tail =>
              simp only [Bool.and_eq_true] at h
              rcases h with ⟨⟨ht2, ht1⟩, hres⟩
              have h2 : t2 = ty := by simpa using ht2
              have h1 : t1 = ty := by simpa using ht1
              have hres' : ∃ rty, Lore.MemoryIr.cmpResult op ty = some rty ∧
                  pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                split at hres
                · rename_i rty hr
                  have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                    simp [nextAtBool, Bool.and_eq_true] at hres
                    exact hres
                  exact ⟨rty, hr, hn⟩
                · simp at hres
              rcases hres' with ⟨rty, hr, hn⟩
              simp only [Lore.MemoryIr.InstrTyped]
              unfold Lore.MemoryIr.NextAt
              simp only [Raw.toProgram]
              refine ⟨tail, rty, ?_, hr, hn⟩
              simp [h2, h1]
  | cast fromTy toTy checked =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          simp only [Bool.and_eq_true] at h
          rcases h with ⟨⟨⟨ht, hint1⟩, hint2⟩, hnext⟩
          have hteq : t = fromTy := by simpa using ht
          have hi1 : fromTy.isInt = true := by simpa using hint1
          have hi2 : toTy.isInt = true := by simpa using hint2
          have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (toTy :: tail) := by
            simp [nextAtBool, Bool.and_eq_true] at hnext
            exact hnext
          simp only [Lore.MemoryIr.InstrTyped]
          unfold Lore.MemoryIr.NextAt
          simp only [Raw.toProgram]
          refine ⟨tail, ?_, hi1, hi2, hnext'⟩
          simp [hteq]
  | dup =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          simp only [Lore.MemoryIr.InstrTyped]
          unfold Lore.MemoryIr.NextAt
          simp only [Raw.toProgram]
          have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (t :: t :: tail) := by
            simp [nextAtBool, Bool.and_eq_true] at h
            exact h
          exact ⟨t, tail, rfl, hn⟩
  | pop =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          simp only [Lore.MemoryIr.InstrTyped]
          unfold Lore.MemoryIr.NextAt
          simp only [Raw.toProgram]
          have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some tail := by
            simp [nextAtBool, Bool.and_eq_true] at h
            exact h
          exact ⟨t, tail, rfl, hn⟩
  | jmp target =>
      simp only [checkInstrBool, targetAtBool] at h
      simp only [Lore.MemoryIr.InstrTyped]
      unfold Lore.MemoryIr.TargetAt
      simp only [Raw.toProgram]
      have ht : target < r.code.size ∧ r.stackTypes[target]? = some s := by
        simp [Bool.and_eq_true] at h
        exact h
      exact ht
  | jz target =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          cases t with
          | bool =>
              simp only [Bool.and_eq_true] at h
              rcases h with ⟨htgt, hnext⟩
              have htgt' : target < r.code.size ∧ r.stackTypes[target]? = some tail := by
                simp [targetAtBool, Bool.and_eq_true] at htgt
                exact htgt
              have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some tail := by
                simp [nextAtBool, Bool.and_eq_true] at hnext
                exact hnext
              simp only [Lore.MemoryIr.InstrTyped]
              unfold Lore.MemoryIr.TargetAt Lore.MemoryIr.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, htgt', hnext'⟩
          | i32 | i64 | u32 | u64 | struct _ | array _ _ => simp at h
  | jnz target =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          cases t with
          | bool =>
              simp only [Bool.and_eq_true] at h
              rcases h with ⟨htgt, hnext⟩
              have htgt' : target < r.code.size ∧ r.stackTypes[target]? = some tail := by
                simp [targetAtBool, Bool.and_eq_true] at htgt
                exact htgt
              have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some tail := by
                simp [nextAtBool, Bool.and_eq_true] at hnext
                exact hnext
              simp only [Lore.MemoryIr.InstrTyped]
              unfold Lore.MemoryIr.TargetAt Lore.MemoryIr.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, htgt', hnext'⟩
          | i32 | i64 | u32 | u64 | struct _ | array _ _ => simp at h
  | structNew id =>
      cases hlook : r.env.structFields? id with
      | none => simp [checkInstrBool, hlook] at h
      | some fts =>
          simp only [checkInstrBool, hlook, Bool.and_eq_true, beq_iff_eq] at h
          rcases h with ⟨htake, hnext⟩
          have hnext' : pc + 1 < r.code.size ∧
              r.stackTypes[pc + 1]? = some (.struct id :: s.drop fts.length) := by
            simp [nextAtBool, Bool.and_eq_true] at hnext
            exact hnext
          simp only [Lore.MemoryIr.InstrTyped]
          unfold Lore.MemoryIr.NextAt
          simp only [Raw.toProgram]
          refine ⟨s.drop fts.length, fts, hlook, ?_, hnext'⟩
          calc
            s = s.take fts.length ++ s.drop fts.length :=
              (List.take_append_drop fts.length s).symm
            _ = fts ++ s.drop fts.length := by rw [htake]
  | structGet id fieldIdx =>
      cases s with
      | nil => simp [checkInstrBool] at h
      | cons head tail =>
          cases head with
          | struct sid =>
              cases hlook : r.env.structFields? id with
              | none => simp [checkInstrBool, hlook] at h
              | some fts =>
                  cases hfts : fts[fieldIdx]? with
                  | none => simp [checkInstrBool, hlook, hfts] at h
                  | some fieldTy =>
                      simp only [checkInstrBool, hlook, hfts, Bool.and_eq_true, beq_iff_eq] at h
                      rcases h with ⟨hsid, hnext⟩
                      have hsid' : sid = id := hsid
                      subst sid
                      have hnext' : pc + 1 < r.code.size ∧
                          r.stackTypes[pc + 1]? = some (fieldTy :: tail) := by
                        simp [nextAtBool, Bool.and_eq_true] at hnext
                        exact hnext
                      simp only [Lore.MemoryIr.InstrTyped]
                      unfold Lore.MemoryIr.NextAt
                      simp only [Raw.toProgram]
                      exact ⟨tail, fts, fieldTy, hlook, hfts, rfl, hnext'⟩
          | bool | i32 | i64 | u32 | u64 | array _ _ => simp [checkInstrBool] at h
  | structSet id fieldIdx =>
      cases s with
      | nil => simp [checkInstrBool] at h
      | cons tval rest1 =>
          cases rest1 with
          | nil => simp [checkInstrBool] at h
          | cons head tail =>
              cases head with
              | struct sid =>
                  cases hlook : r.env.structFields? id with
                  | none => simp [checkInstrBool, hlook] at h
                  | some fts =>
                      cases hfts : fts[fieldIdx]? with
                      | none => simp [checkInstrBool, hlook, hfts] at h
                      | some fieldTy =>
                          simp only [checkInstrBool, hlook, hfts, Bool.and_eq_true, beq_iff_eq] at h
                          rcases h with ⟨⟨hsid, htval⟩, hnext⟩
                          have hsid' : sid = id := hsid
                          subst sid
                          have htval' : tval = fieldTy := htval
                          subst tval
                          have hnext' : pc + 1 < r.code.size ∧
                              r.stackTypes[pc + 1]? = some (.struct id :: tail) := by
                            simp [nextAtBool, Bool.and_eq_true] at hnext
                            exact hnext
                          simp only [Lore.MemoryIr.InstrTyped]
                          unfold Lore.MemoryIr.NextAt
                          simp only [Raw.toProgram]
                          exact ⟨tail, fts, fieldTy, hlook, hfts, rfl, hnext'⟩
              | bool | i32 | i64 | u32 | u64 | array _ _ => simp [checkInstrBool] at h
  | arrayNew elemTy len =>
      simp only [checkInstrBool, Bool.and_eq_true] at h
      rcases h with ⟨htake, hnext⟩
      have htake' : s.take len = List.replicate len elemTy := by simpa using htake
      have hnext' : pc + 1 < r.code.size ∧
          r.stackTypes[pc + 1]? = some (.array elemTy len :: s.drop len) := by
        simp [nextAtBool, Bool.and_eq_true] at hnext
        exact hnext
      simp only [Lore.MemoryIr.InstrTyped]
      unfold Lore.MemoryIr.NextAt
      simp only [Raw.toProgram]
      refine ⟨s.drop len, ?_, hnext'⟩
      calc
        s = s.take len ++ s.drop len := (List.take_append_drop len s).symm
        _ = List.replicate len elemTy ++ s.drop len := by rw [htake']
  | arrayGet elemTy idxTy =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t rest1 =>
          cases rest1 with
          | nil => simp at h
          | cons arrTy tail =>
              simp only [Bool.and_eq_true] at h
              rcases h with ⟨⟨ht, hint⟩, harr⟩
              have hteq : t = idxTy := by simpa using ht
              have hi : idxTy.isInt = true := by simpa using hint
              cases arrTy with
              | array e alen =>
                  simp only [Bool.and_eq_true, beq_iff_eq] at harr
                  rcases harr with ⟨he, hnext⟩
                  have he' : e = elemTy := he
                  subst e
                  have hnext' : pc + 1 < r.code.size ∧
                      r.stackTypes[pc + 1]? = some (elemTy :: tail) := by
                    simp [nextAtBool, Bool.and_eq_true] at hnext
                    exact hnext
                  simp only [Lore.MemoryIr.InstrTyped]
                  unfold Lore.MemoryIr.NextAt
                  simp only [Raw.toProgram]
                  refine ⟨tail, alen, ?_, hi, hnext'⟩
                  simp [hteq]
              | bool | i32 | i64 | u32 | u64 | struct _ => simp at harr
  | arraySet elemTy idxTy =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons valTy rest1 =>
          cases rest1 with
          | nil => simp at h
          | cons idxTy' rest2 =>
              cases rest2 with
              | nil => simp at h
              | cons arrTy tail =>
                  simp only [Bool.and_eq_true] at h
                  rcases h with ⟨⟨⟨hval, hidxeq⟩, hint⟩, harr⟩
                  have hval' : valTy = elemTy := by simpa using hval
                  have hidx' : idxTy' = idxTy := by simpa using hidxeq
                  have hi : idxTy.isInt = true := by simpa using hint
                  subst valTy
                  subst idxTy'
                  cases arrTy with
                  | array e alen =>
                      simp only [Bool.and_eq_true, beq_iff_eq] at harr
                      rcases harr with ⟨he, hnext⟩
                      have he' : e = elemTy := he
                      subst e
                      have hnext' : pc + 1 < r.code.size ∧
                          r.stackTypes[pc + 1]? = some (.array elemTy alen :: tail) := by
                        simp [nextAtBool, Bool.and_eq_true] at hnext
                        exact hnext
                      simp only [Lore.MemoryIr.InstrTyped]
                      unfold Lore.MemoryIr.NextAt
                      simp only [Raw.toProgram]
                      refine ⟨tail, alen, ?_, hi, hnext'⟩
                      simp
                  | bool | i32 | i64 | u32 | u64 | struct _ => simp at harr
  | laddrLocal idx =>
      simp only [checkInstrBool, Bool.and_eq_true] at h
      rcases h with ⟨hidx, hnext⟩
      have hidx' : idx < r.localTys.length := by simpa using hidx
      have hnext' : pc + 1 < r.code.size ∧
          r.stackTypes[pc + 1]? = some (.i64 :: s) := by
        simp [nextAtBool, Bool.and_eq_true] at hnext
        exact hnext
      simp only [Lore.MemoryIr.InstrTyped]
      unfold Lore.MemoryIr.NextAt
      simp only [Raw.toProgram]
      exact ⟨hidx', hnext'⟩
  | laddrGlobal idx =>
      simp only [checkInstrBool, Bool.and_eq_true] at h
      rcases h with ⟨hidx, hnext⟩
      have hidx' : idx < r.globalTys.length := by simpa using hidx
      have hnext' : pc + 1 < r.code.size ∧
          r.stackTypes[pc + 1]? = some (.i64 :: s) := by
        simp [nextAtBool, Bool.and_eq_true] at hnext
        exact hnext
      simp only [Lore.MemoryIr.InstrTyped]
      unfold Lore.MemoryIr.NextAt
      simp only [Raw.toProgram]
      exact ⟨hidx', hnext'⟩
  | lfieldAddr id fieldIdx =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons head tail =>
          cases head with
          | i64 =>
              cases hlook : r.env.structFields? id with
              | none => rw [hlook] at h; simp at h
              | some fts =>
                  rw [hlook] at h
                  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
                  rcases h with ⟨hbound, hnext⟩
                  have hnext' : pc + 1 < r.code.size ∧
                      r.stackTypes[pc + 1]? = some (.i64 :: tail) := by
                    simp [nextAtBool, Bool.and_eq_true] at hnext
                    exact hnext
                  simp only [Lore.MemoryIr.InstrTyped]
                  unfold Lore.MemoryIr.NextAt
                  simp only [Raw.toProgram]
                  exact ⟨fts, hlook, hbound, tail, rfl, hnext'⟩
          | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | larrayAddr elemTy len =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons idxTy rest1 =>
          cases rest1 with
          | nil => simp at h
          | cons head tail =>
              cases head with
              | i64 =>
                  simp only [Bool.and_eq_true] at h
                  rcases h with ⟨hint, hnext⟩
                  have hi : idxTy.isInt = true := by simpa using hint
                  have hnext' : pc + 1 < r.code.size ∧
                      r.stackTypes[pc + 1]? = some (.i64 :: tail) := by
                    simp [nextAtBool, Bool.and_eq_true] at hnext
                    exact hnext
                  simp only [Lore.MemoryIr.InstrTyped]
                  unfold Lore.MemoryIr.NextAt
                  simp only [Raw.toProgram]
                  exact ⟨tail, idxTy, rfl, hi, hnext'⟩
              | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | ptrLoad ty =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons head tail =>
          cases head with
          | i64 =>
              have hnext' : pc + 1 < r.code.size ∧
                  r.stackTypes[pc + 1]? = some (ty :: tail) := by
                simp [nextAtBool, Bool.and_eq_true] at h
                exact h
              simp only [Lore.MemoryIr.InstrTyped]
              unfold Lore.MemoryIr.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, hnext'⟩
          | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | ptrStore ty =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons valTy rest1 =>
          cases rest1 with
          | nil => simp at h
          | cons head tail =>
              cases head with
              | i64 =>
                  simp only [Bool.and_eq_true] at h
                  rcases h with ⟨hval, hnext⟩
                  have hv : valTy = ty := by simpa using hval
                  subst valTy
                  have hnext' : pc + 1 < r.code.size ∧
                      r.stackTypes[pc + 1]? = some (ty :: tail) := by
                    simp [nextAtBool, Bool.and_eq_true] at hnext
                    exact hnext
                  simp only [Lore.MemoryIr.InstrTyped]
                  unfold Lore.MemoryIr.NextAt
                  simp only [Raw.toProgram]
                  exact ⟨tail, rfl, hnext'⟩
              | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | boxNew elemTy =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          simp only [Bool.and_eq_true] at h
          rcases h with ⟨ht, hnext⟩
          have hteq : t = elemTy := by simpa using ht
          subst hteq
          have hnext' : pc + 1 < r.code.size ∧
              r.stackTypes[pc + 1]? = some (.i64 :: tail) := by
            simp [nextAtBool, Bool.and_eq_true] at hnext
            exact hnext
          simp only [Lore.MemoryIr.InstrTyped]
          unfold Lore.MemoryIr.NextAt
          simp only [Raw.toProgram]
          exact ⟨tail, rfl, hnext'⟩
  | boxGet elemTy =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons head tail =>
          cases head with
          | i64 =>
              have hnext' : pc + 1 < r.code.size ∧
                  r.stackTypes[pc + 1]? = some (elemTy :: tail) := by
                simp [nextAtBool, Bool.and_eq_true] at h
                exact h
              simp only [Lore.MemoryIr.InstrTyped]
              unfold Lore.MemoryIr.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, hnext'⟩
          | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | boxSet elemTy =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons valTy rest1 =>
          cases rest1 with
          | nil => simp at h
          | cons head tail =>
              cases head with
              | i64 =>
                  simp only [Bool.and_eq_true] at h
                  rcases h with ⟨hval, hnext⟩
                  have hv : valTy = elemTy := by simpa using hval
                  subst valTy
                  have hnext' : pc + 1 < r.code.size ∧
                      r.stackTypes[pc + 1]? = some (.i64 :: tail) := by
                    simp [nextAtBool, Bool.and_eq_true] at hnext
                    exact hnext
                  simp only [Lore.MemoryIr.InstrTyped]
                  unfold Lore.MemoryIr.NextAt
                  simp only [Raw.toProgram]
                  exact ⟨tail, rfl, hnext'⟩
              | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | boxFree =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons head tail =>
          cases head with
          | i64 =>
              have hnext' : pc + 1 < r.code.size ∧
                  r.stackTypes[pc + 1]? = some tail := by
                simp [nextAtBool, Bool.and_eq_true] at h
                exact h
              simp only [Lore.MemoryIr.InstrTyped]
              unfold Lore.MemoryIr.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, hnext'⟩
          | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | viewNew ty len readonly =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons h1 rest1 =>
          cases rest1 with
          | nil => simp at h
          | cons head tail =>
              cases h1 with
              | i64 =>
                  cases head with
                  | i64 =>
                      have hnext' : pc + 1 < r.code.size ∧
                          r.stackTypes[pc + 1]? = some (.i64 :: tail) := by
                        simp [nextAtBool, Bool.and_eq_true] at h
                        exact h
                      simp only [Lore.MemoryIr.InstrTyped]
                      unfold Lore.MemoryIr.NextAt
                      simp only [Raw.toProgram]
                      exact ⟨tail, rfl, hnext'⟩
                  | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
              | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | viewGet ty =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons head tail =>
          cases head with
          | i64 =>
              have hnext' : pc + 1 < r.code.size ∧
                  r.stackTypes[pc + 1]? = some (ty :: tail) := by
                simp [nextAtBool, Bool.and_eq_true] at h
                exact h
              simp only [Lore.MemoryIr.InstrTyped]
              unfold Lore.MemoryIr.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, hnext'⟩
          | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | viewSet ty =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons valTy rest1 =>
          cases rest1 with
          | nil => simp at h
          | cons head tail =>
              cases head with
              | i64 =>
                  simp only [Bool.and_eq_true] at h
                  rcases h with ⟨hval, hnext⟩
                  have hv : valTy = ty := by simpa using hval
                  subst valTy
                  have hnext' : pc + 1 < r.code.size ∧
                      r.stackTypes[pc + 1]? = some (ty :: tail) := by
                    simp [nextAtBool, Bool.and_eq_true] at hnext
                    exact hnext
                  simp only [Lore.MemoryIr.InstrTyped]
                  unfold Lore.MemoryIr.NextAt
                  simp only [Raw.toProgram]
                  exact ⟨tail, rfl, hnext'⟩
              | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | viewTarget requireMut =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons head tail =>
          cases head with
          | i64 =>
              have hnext' : pc + 1 < r.code.size ∧
                  r.stackTypes[pc + 1]? = some (.i64 :: tail) := by
                simp [nextAtBool, Bool.and_eq_true] at h
                exact h
              simp only [Lore.MemoryIr.InstrTyped]
              unfold Lore.MemoryIr.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, hnext'⟩
          | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | viewIndexAddr elemTy requireMut =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons idxTy rest1 =>
          cases rest1 with
          | nil => simp at h
          | cons head tail =>
              cases head with
              | i64 =>
                  simp only [Bool.and_eq_true] at h
                  rcases h with ⟨hint, hnext⟩
                  have hi : idxTy.isInt = true := by simpa using hint
                  have hnext' : pc + 1 < r.code.size ∧
                      r.stackTypes[pc + 1]? = some (.i64 :: tail) := by
                    simp [nextAtBool, Bool.and_eq_true] at hnext
                    exact hnext
                  simp only [Lore.MemoryIr.InstrTyped]
                  unfold Lore.MemoryIr.NextAt
                  simp only [Raw.toProgram]
                  exact ⟨tail, idxTy, rfl, hi, hnext'⟩
              | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | viewIndexGet elemTy =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons idxTy rest1 =>
          cases rest1 with
          | nil => simp at h
          | cons head tail =>
              cases head with
              | i64 =>
                  simp only [Bool.and_eq_true] at h
                  rcases h with ⟨hint, hnext⟩
                  have hi : idxTy.isInt = true := by simpa using hint
                  have hnext' : pc + 1 < r.code.size ∧
                      r.stackTypes[pc + 1]? = some (elemTy :: tail) := by
                    simp [nextAtBool, Bool.and_eq_true] at hnext
                    exact hnext
                  simp only [Lore.MemoryIr.InstrTyped]
                  unfold Lore.MemoryIr.NextAt
                  simp only [Raw.toProgram]
                  exact ⟨tail, idxTy, rfl, hi, hnext'⟩
              | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | viewIndexSet elemTy =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons valTy rest1 =>
          cases rest1 with
          | nil => simp at h
          | cons idxTy rest2 =>
              cases rest2 with
              | nil => simp at h
              | cons head tail =>
                  cases head with
                  | i64 =>
                      simp only [Bool.and_eq_true] at h
                      rcases h with ⟨⟨hval, hidx⟩, hnext⟩
                      have hv : valTy = elemTy := by simpa using hval
                      have hi : idxTy.isInt = true := by simpa using hidx
                      subst valTy
                      have hnext' : pc + 1 < r.code.size ∧
                          r.stackTypes[pc + 1]? = some (elemTy :: tail) := by
                        simp [nextAtBool, Bool.and_eq_true] at hnext
                        exact hnext
                      simp only [Lore.MemoryIr.InstrTyped]
                      unfold Lore.MemoryIr.NextAt
                      simp only [Raw.toProgram]
                      exact ⟨tail, idxTy, rfl, hi, hnext'⟩
                  | bool | i32 | u32 | u64 | struct _ | array _ _ => simp [checkInstrBool] at h
  | builtinVoid f argTys =>
      simp only [checkInstrBool] at h
      cases hsp : stripPrefix? argTys s with
      | none => rw [hsp] at h; simp at h
      | some tail =>
          rw [hsp] at h
          have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some tail := by
            simp [nextAtBool, Bool.and_eq_true] at h
            exact h
          have hsp' : s = argTys ++ tail := stripPrefix?_some hsp
          simp only [Lore.MemoryIr.InstrTyped]
          unfold Lore.MemoryIr.NextAt
          simp only [Raw.toProgram]
          exact ⟨tail, hsp', hnext'⟩
  | builtinRet f argTys retTy =>
      simp only [checkInstrBool] at h
      cases hsp : stripPrefix? argTys s with
      | none => rw [hsp] at h; simp at h
      | some tail =>
          rw [hsp] at h
          have hnext' : pc + 1 < r.code.size ∧
              r.stackTypes[pc + 1]? = some (retTy :: tail) := by
            simp [nextAtBool, Bool.and_eq_true] at h
            exact h
          have hsp' : s = argTys ++ tail := stripPrefix?_some hsp
          simp only [Lore.MemoryIr.InstrTyped]
          unfold Lore.MemoryIr.NextAt
          simp only [Raw.toProgram]
          exact ⟨tail, hsp', hnext'⟩
  | ret =>
      simp only [checkInstrBool] at h
      have hs : s = [r.retTy] := by simpa using h
      simp only [Lore.MemoryIr.InstrTyped]
      simp only [Raw.toProgram]
      exact hs

/-! ## Executable static checker and module validation -/

def allBelow (n : Nat) (p : Nat → Bool) : Bool :=
  match n with
  | 0 => true
  | n + 1 => p n && allBelow n p

theorem allBelow_sound {n : Nat} {p : Nat → Bool}
    (h : allBelow n p = true) : ∀ i, i < n → p i = true := by
  induction n with
  | zero => intro i hi; exact absurd hi (Nat.not_lt_zero i)
  | succ n ih =>
      intro i hi
      simp only [allBelow, Bool.and_eq_true] at h
      rcases h with ⟨hpn, hrest⟩
      by_cases hin : i < n
      · exact ih hrest i hin
      · have heq : i = n := by
          apply Nat.eq_of_le_of_lt_succ (Nat.le_of_not_lt hin) hi
        subst heq
        exact hpn

def checkRaw (r : Raw) : Bool :=
  (r.stackTypes.size == r.code.size + 1) &&
    allBelow r.code.size (fun pc =>
      match r.code[pc]?, r.stackTypes[pc]? with
      | some instr, some s => checkInstrBool r pc instr s
      | _, _ => false)

theorem checkRaw_sound {r : Raw} (h : checkRaw r = true) :
    r.toProgram.WellTyped := by
  simp only [checkRaw, Bool.and_eq_true] at h
  rcases h with ⟨hsize, hall⟩
  have hsize' : r.stackTypes.size = r.code.size + 1 := by
    simpa using hsize
  refine ⟨?_, ?_⟩
  · simpa [Raw.toProgram] using hsize'
  · intro pc instr s hpc hcode hsty
    have hcheck := allBelow_sound (n := r.code.size) hall pc hpc
    have hcode' : r.code[pc]? = some instr := by simpa [Raw.toProgram] using hcode
    have hsty' : r.stackTypes[pc]? = some s := by simpa [Raw.toProgram] using hsty
    simp only [hcode', hsty'] at hcheck
    exact checkInstrBool_sound hcheck

def checkModuleShape (m : Module) : Except String Unit := do
  if m.types.size < 8 then
    throw "module type table is missing primitive entries"
  for i in [:m.types.size] do
    let t := m.types[i]!
    if t.kind == .array || t.kind == .struct then
      let _ ← memTyOfIndex m i
  for g in m.globals do
    let _ ← memTyOfIndex m g.type
  for fn in m.functions do
    if fn.isExtern then
      throw s!"function {fnName fn}: extern functions are outside the memory subset"
    if fn.instrs.size == 0 then
      throw s!"function {fnName fn}: empty function body"
    if fn.retType != 0 then
      let _ ← memTyOfIndex m fn.retType
    for pt in fn.params do
      let _ ← memTyOfIndex m pt
    for loc in fn.locals do
      let _ ← memTyOfIndex m loc.type

def validateFunctionCore (m : Module) (fnIdx : Nat) : Except String Raw := do
  checkModuleShape m
  let env ← buildTypeEnv m
  let fn ← match m.functions[fnIdx]? with
    | some fn => pure fn
    | none => throw s!"function index {fnIdx} is outside the module function table"
  let labels ← buildLabels fn
  for pc in [:fn.instrs.size] do
    checkMeta m env fn labels pc fn.instrs[pc]!
  let n := fn.instrs.size
  let stacks0 : Array (Option (List Ty)) := Array.mkArray n none
  let (stacks0, queue0) ← addEdge stacks0 [] 0 []
  let stacks ← propagate m env fn labels (n + 1) stacks0 queue0
  let localTys ← fn.locals.toList.mapM (fun l => memTyOfIndex m l.type)
  let globalTys ← m.globals.toList.mapM (fun g => memTyOfIndex m g.type)
  let retTy ← if fn.retType == 0 then pure Lore.MemoryIr.Ty.bool else memTyOfIndex m fn.retType
  let mut starts : Array Nat := Array.mkArray n 0
  let mut cursor := 0
  for pc in [:n] do
    match stacks[pc]! with
    | some _ =>
        starts := starts.set! pc cursor
        cursor := cursor + expandLen fn.instrs[pc]!
    | none => pure ()
  let mut code : Array SInstr := #[]
  let mut stackTypes : Array (List Ty) := #[]
  for pc in [:n] do
    match stacks[pc]! with
    | none => pure ()
    | some s =>
        let resolveNew (lbl : Nat) : Nat :=
          match labels[lbl]? with
          | some (some oldpc) => starts[oldpc]!
          | _ => 0
        match instrStep m env fn resolveNew n pc fn.instrs[pc]! s with
        | .error e => throw e
        | .ok (emitted, before, _) =>
            code := code ++ emitted
            stackTypes := stackTypes ++ before
  let stackTypesFinal := stackTypes.push []
  pure {
    env := env
    code := code
    stackTypes := stackTypesFinal
    localTys := localTys
    globalTys := globalTys
    retTy := retTy
  }

def validateFunction (m : Module) (fnIdx : Nat) : Except String Program :=
  match validateFunctionCore m fnIdx with
  | .error e => .error e
  | .ok raw =>
      if checkRaw raw then
        .ok raw.toProgram
      else
        .error s!"function index {fnIdx}: constructed memory semantics program failed static stack/type check (invalid CFG or stack discipline)"

theorem validateFunction_sound {m : Module} {fnIdx : Nat} {p : Program}
    (h : validateFunction m fnIdx = .ok p) : p.WellTyped := by
  unfold validateFunction at h
  split at h
  · cases h
  · rename_i raw _hcore
    by_cases hc : checkRaw raw = true
    · simp only [hc, if_pos] at h
      injection h with hp
      subst hp
      exact checkRaw_sound hc
    · simp only [hc, if_pos, Bool.false_eq_true] at h
      simp at h

def validateAllFunctions (m : Module) : Except String (Array Program) :=
  match m.functions.size with
  | n =>
      (List.range n).mapM (fun i => validateFunction m i) |>.map (fun ps => ps.toArray)

def findMainIndex (m : Module) : Except String Nat := do
  let mut found : Option Nat := none
  for i in [:m.functions.size] do
    match m.functions[i]!.name with
    | some "main" =>
        if found.isSome then
          throw "module has multiple main functions"
        found := some i
    | _ => pure ()
  match found with
  | some i => pure i
  | none => throw "module has no main function"

def validateModule (m : Module) : Except String Program :=
  match validateAllFunctions m with
  | .error e => .error e
  | .ok _ =>
      match findMainIndex m with
      | .error e => .error e
      | .ok idx => validateFunction m idx

theorem validateModule_sound {m : Module} {p : Program}
    (h : validateModule m = .ok p) : p.WellTyped := by
  unfold validateModule at h
  split at h
  · cases h
  · split at h
    · cases h
    · rename_i idx _hidx
      exact validateFunction_sound h

def validateSource (input : String) : Except String Program := do
  let module ← Lore.IrJson.parseModule input
  validateModule module

/-! ## Derived safety corollaries from `MemoryIrSafety.lean` -/

theorem validateModule_progress {m : Module} {p : Program}
    (h : validateModule m = .ok p)
    {pc : Nat} {stack locals globals : List Val} {heap : List Lore.MemoryIr.Cell}
    (hs : Lore.MemoryIr.State.WellTyped p
      (.running pc stack locals globals heap)) :
    ∃ st', p.step (.running pc stack locals globals heap) = some st' :=
  Lore.MemoryIr.progress (validateModule_sound h) hs
    ⟨pc, stack, locals, globals, heap, rfl⟩

theorem validateModule_preservation {m : Module} {p : Program}
    (h : validateModule m = .ok p)
    {st st' : State}
    (hs : Lore.MemoryIr.State.WellTyped p st)
    (hstep : p.step st = some st') :
    Lore.MemoryIr.State.WellTyped p st' :=
  Lore.MemoryIr.preservation (validateModule_sound h) hs hstep

private def rejectsBadInput (input : String) : Bool :=
  match validateSource input with
  | .error _ => true
  | .ok _ => false

#guard rejectsBadInput "{"
#guard rejectsBadInput "{\"schema\":\"lore-ir\",\"version\":2}"

end Lore.ValidateMemory

private partial def readStdinAll : IO ByteArray := do
  let stdin ← IO.getStdin
  let rec go (acc : ByteArray) : IO ByteArray := do
    let chunk ← stdin.read 65536
    if chunk.isEmpty then pure acc else go (acc ++ chunk)
  go ByteArray.empty

open Lore.ValidateMemory in
def main : IO Unit := do
  let bytes ← readStdinAll
  let input ← match String.fromUTF8? bytes with
    | some s => pure s
    | none => throw (IO.userError "stdin is not valid UTF-8")
  match validateSource input with
  | .ok p =>
      IO.println s!"accept: {p.code.size} instructions (memory)"
  | .error msg =>
      IO.eprintln s!"reject: {msg}"
      IO.Process.exit 1
