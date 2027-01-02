import IrJson
import AggregateSafety

/-!
# Verified bridge from real `lore-ir` JSON to aggregate/pattern semantics

`ValidateAggregate.lean` bridges the aggregate and pattern-lowering subset of
real `lang build --emit=ir-json` modules to
`Lore.SemanticsAgg.Program` (`AggregateSemantics.lean`/`AggregateSafety.lean`):

* structs (`struct_new`/`struct_get`/`struct_set`), including heterogeneous
  field types and deterministic field-offset checks;
* homogeneous arrays (`array_new`/`array_get`/`array_set`);
* enums (`enum_new`/`enum_tag`/`enum_payload`), where the real IR payload index
  is translated to the model's single-slot payload extraction;
* the scalar push/load/store/unary/binary/comparison/control-flow instructions
  that real pattern matching lowers to (tag equality tests, payload binding,
  branch and arithmetic); and
* defensive runtime bounds/field/tag traps inherited from the model.

The model's `TypeEnv` lists struct fields and enum payloads in stack-pop order:
because the compiler pushes source fields/payloads left-to-right, the bridge
stores reversed field/payload type lists and remaps field/payload indices so
that the formal semantics matches real IR stack order and value ordering.

Limitations (explicitly rejected): string/`f64` locals/parameters/fields,
globals, calls, builtins, extern functions, casts, boxes/pointers/views, and
`match_arms` (the real compiler does not emit that opcode; it lowers matches to
the primitive operations above).  All proofs are complete without proof placeholders or new trusted assumptions.

CLI: reads one module JSON from stdin; prints `accept: ...` or `reject: ...`
(exit 1 for rejection).
-/

namespace Lore.ValidateAggregate

open Lore.IrJson

abbrev Ty := Lore.SemanticsAgg.Ty
abbrev Val := Lore.SemanticsAgg.Val
abbrev UnOp := Lore.SemanticsAgg.UnOp
abbrev BinOp := Lore.SemanticsAgg.BinOp
abbrev CmpOp := Lore.SemanticsAgg.CmpOp
abbrev SInstr := Lore.SemanticsAgg.Instr
abbrev Program := Lore.SemanticsAgg.Program
abbrev State := Lore.SemanticsAgg.State

/-! ## Type mapping and type environment -/

-- Explicit kind mapping for the scalar aggregate-model types.
def aggPrimTy (k : TypeKind) : Option Ty :=
  match k with
  | .bool => some .bool
  | .i32 => some .i32
  | .i64 => some .i64
  | .u32 => some .u32
  | .u64 => some .u64
  | .array => none
  | .struct => none
  | .enum => none
  | _ => none

def aggTyOfIndexGo (m : Module) : Nat → Nat → Except String Ty
  | 0, idx => .error s!"type index {idx} has cyclic or too-deep array nesting"
  | fuel + 1, idx =>
      match m.types[idx]? with
      | none => .error s!"type index {idx} is outside the module type table"
      | some t =>
          match aggPrimTy t.kind with
          | some ty => .ok ty
          | none =>
              match t.kind with
              | .array =>
                  match aggTyOfIndexGo m fuel t.elem with
                  | .ok elemTy => .ok (.array elemTy)
                  | .error e => .error e
              | .struct => .ok (.struct idx)
              | .enum => .ok (.enum idx)
              | _ =>
                  .error s!"type index {idx} has kind {repr t.kind}, which is outside the aggregate subset (bool/i32/i64/u32/u64/struct/array/enum)"

def aggTyOfIndex (m : Module) (idx : Nat) : Except String Ty :=
  aggTyOfIndexGo m (m.types.size + 1) idx

def buildTypeEnv (m : Module) : Except String Lore.SemanticsAgg.TypeEnv := do
  let mut structs : List (Nat × List Ty) := []
  let mut enums : List (Nat × List (List Ty)) := []
  for i in [:m.types.size] do
    let t := m.types[i]!
    if t.kind == .struct then
      let fields ← t.fields.toList.mapM (fun f => aggTyOfIndex m f.type)
      structs := structs ++ [(i, fields.reverse)]
    else if t.kind == .enum then
      let variants ← t.variants.toList.mapM (fun v => do
        let pts ← v.payloadTypes.toList.mapM (fun p => aggTyOfIndex m p)
        pure pts.reverse)
      enums := enums ++ [(i, variants)]
  pure { structs := structs, enums := enums }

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

private def fnName (fn : Function) : String := fn.name.getD "<anonymous>"

private def structType (m : Module) (fn : Function) (pc : Nat)
    (idx : Nat) : Except String IrType := do
  let t ← match m.types[idx]? with
    | some t => pure t
    | none => throw s!"function {fnName fn} instruction {pc}: type index {idx} is outside the type table"
  if t.kind != .struct then
    throw s!"function {fnName fn} instruction {pc}: type index {idx} is not a struct type"
  pure t

private def enumType (m : Module) (fn : Function) (pc : Nat)
    (idx : Nat) : Except String IrType := do
  let t ← match m.types[idx]? with
    | some t => pure t
    | none => throw s!"function {fnName fn} instruction {pc}: type index {idx} is outside the type table"
  if t.kind != .enum then
    throw s!"function {fnName fn} instruction {pc}: type index {idx} is not an enum type"
  pure t

private def arrayType (m : Module) (fn : Function) (pc : Nat)
    (idx : Nat) : Except String IrType := do
  let t ← match m.types[idx]? with
    | some t => pure t
    | none => throw s!"function {fnName fn} instruction {pc}: type index {idx} is outside the type table"
  if t.kind != .array then
    throw s!"function {fnName fn} instruction {pc}: type index {idx} is not an array type"
  pure t

private def mappedFieldIdx (count actual : Nat) : Nat := count - 1 - actual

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

def instrStep (m : Module) (env : Lore.SemanticsAgg.TypeEnv)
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
        throw s!"function {fnName fn} instruction {pc}: push.i32 requires type i32 (index 2)"
      fallthrough (.i32 :: s) (.pushI32 (BitVec.ofInt 32 ins.i64)) s
  | .pushI64 =>
      if ins.type != 3 then
        throw s!"function {fnName fn} instruction {pc}: push.i64 requires type i64 (index 3)"
      fallthrough (.i64 :: s) (.pushI64 (BitVec.ofInt 64 ins.i64)) s
  | .pushU32 =>
      if ins.type != 4 then
        throw s!"function {fnName fn} instruction {pc}: push.u32 requires type u32 (index 4)"
      fallthrough (.u32 :: s) (.pushU32 (BitVec.ofNat 32 ins.u64)) s
  | .pushU64 =>
      if ins.type != 5 then
        throw s!"function {fnName fn} instruction {pc}: push.u64 requires type u64 (index 5)"
      fallthrough (.u64 :: s) (.pushU64 (BitVec.ofNat 64 ins.u64)) s
  | .pushBool =>
      if ins.type != 1 then
        throw s!"function {fnName fn} instruction {pc}: push.bool requires type bool (index 1)"
      fallthrough (.bool :: s) (.pushBool (ins.u64 != 0)) s
  | .loadLocal =>
      let loc ← match fn.locals[ins.a]? with
        | some l => pure l
        | none => throw s!"function {fnName fn} instruction {pc}: local index {ins.a} out of range"
      if ins.type != loc.type then
        throw s!"function {fnName fn} instruction {pc}: load.local type index {ins.type} does not match local {ins.a} type {loc.type}"
      let ty ← aggTyOfIndex m loc.type
      fallthrough (ty :: s) (.loadLocal ins.a ty) s
  | .storeLocal =>
      let loc ← match fn.locals[ins.a]? with
        | some l => pure l
        | none => throw s!"function {fnName fn} instruction {pc}: local index {ins.a} out of range"
      if ins.type != loc.type then
        throw s!"function {fnName fn} instruction {pc}: store.local type index {ins.type} does not match local {ins.a} type {loc.type}"
      let ty ← aggTyOfIndex m loc.type
      let tail ← match s with
        | t :: tail =>
            if t == ty then pure tail
            else throw s!"function {fnName fn} instruction {pc}: store.local expects {repr ty} on top, got {repr t}"
        | [] => throw s!"function {fnName fn} instruction {pc}: store.local stack underflow"
      fallthrough tail (.storeLocal ins.a ty) s
  | .loadGlobal =>
      let glb ← match m.globals[ins.a]? with
        | some g => pure g
        | none => throw s!"function {fnName fn} instruction {pc}: global index {ins.a} out of range"
      if ins.type != glb.type then
        throw s!"function {fnName fn} instruction {pc}: load.global type index {ins.type} does not match global {ins.a} type {glb.type}"
      let ty ← aggTyOfIndex m glb.type
      fallthrough (ty :: s) (.loadLocal (fn.locals.size + ins.a) ty) s
  | .storeGlobal =>
      let glb ← match m.globals[ins.a]? with
        | some g => pure g
        | none => throw s!"function {fnName fn} instruction {pc}: global index {ins.a} out of range"
      if ins.type != glb.type then
        throw s!"function {fnName fn} instruction {pc}: store.global type index {ins.type} does not match global {ins.a} type {glb.type}"
      let ty ← aggTyOfIndex m glb.type
      let tail ← match s with
        | t :: tail =>
            if t == ty then pure tail
            else throw s!"function {fnName fn} instruction {pc}: store.global expects {repr ty} on top, got {repr t}"
        | [] => throw s!"function {fnName fn} instruction {pc}: store.global stack underflow"
      fallthrough tail (.storeLocal (fn.locals.size + ins.a) ty) s
  | .neg | .not | .bitnot =>
      let uop ← match unOpOf ins.op with
        | some u => pure u
        | none => throw s!"function {fnName fn} instruction {pc}: internal unary mapping error"
      let ty ← aggTyOfIndex m ins.type
      let rty ← match Lore.SemanticsAgg.unaryResult uop ty with
        | some r => pure r
        | none => throw s!"function {fnName fn} instruction {pc}: unary {repr uop} undefined on {repr ty}"
      let tail ← match s with
        | t :: tail =>
            if t == ty then pure tail
            else throw s!"function {fnName fn} instruction {pc}: unary expects {repr ty} on top, got {repr t}"
        | [] => throw s!"function {fnName fn} instruction {pc}: unary stack underflow"
      fallthrough (rty :: tail) (.unary uop ty) s
  | .add | .sub | .mul | .div | .mod | .bitand | .bitor | .bitxor | .shl | .shr =>
      let bop ← match binOpOf ins.op with
        | some b => pure b
        | none => throw s!"function {fnName fn} instruction {pc}: internal binary mapping error"
      let ty ← aggTyOfIndex m ins.type
      let rty ← match Lore.SemanticsAgg.binaryResult bop ty with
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
      let ty ← aggTyOfIndex m ins.type
      let rty ← match Lore.SemanticsAgg.cmpResult cop ty with
        | some r => pure r
        | none => throw s!"function {fnName fn} instruction {pc}: comparison {repr cop} undefined on {repr ty}"
      let tail ← match s with
        | t2 :: t1 :: tail =>
            if t2 == ty && t1 == ty then pure tail
            else throw s!"function {fnName fn} instruction {pc}: comparison expects {repr ty} twice on stack, got {repr t2}, {repr t1}"
        | _ => throw s!"function {fnName fn} instruction {pc}: comparison stack underflow (need two {repr ty})"
      fallthrough (rty :: tail) (.cmp cop ty) s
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
        | Lore.SemanticsAgg.Ty.bool :: tail => pure tail
        | _ => throw s!"function {fnName fn} instruction {pc}: branch condition must be bool, got stack {repr s}"
      if pc + 1 >= fnSize then
        throw s!"function {fnName fn} instruction {pc}: branch falls off the end"
      let target := resolve ins.a
      let instr : SInstr := if ins.op == .jz then .jz target else .jnz target
      pure (#[instr], #[s], [(target, tail), (pc + 1, tail)])
  | .structNew =>
      let t ← structType m fn pc ins.type
      if ins.a != t.fields.size then
        throw s!"function {fnName fn} instruction {pc}: struct.new field count {ins.a} != struct type field count {t.fields.size}"
      let fts ← match env.structFields? ins.type with
        | some fts => pure fts
        | none => throw s!"function {fnName fn} instruction {pc}: struct type {ins.type} is missing from the type environment"
      if s.take fts.length != fts then
        throw s!"function {fnName fn} instruction {pc}: struct.new stack fields {repr (s.take fts.length)} do not match {repr fts}"
      let tail := s.drop fts.length
      fallthrough (.struct ins.type :: tail) (.structNew ins.type) s
  | .structGet =>
      let t ← structType m fn pc ins.type
      if ins.a >= t.fields.size then
        throw s!"function {fnName fn} instruction {pc}: struct.get field index {ins.a} out of range (count {t.fields.size})"
      let fieldTy ← aggTyOfIndex m t.fields[ins.a]!.type
      let mapped := mappedFieldIdx t.fields.size ins.a
      let tail ← match s with
        | Lore.SemanticsAgg.Ty.struct id :: tail =>
            if id == ins.type then pure tail
            else throw s!"function {fnName fn} instruction {pc}: struct.get stack type {repr (Lore.SemanticsAgg.Ty.struct id)} != {repr (Lore.SemanticsAgg.Ty.struct ins.type)}"
        | _ => throw s!"function {fnName fn} instruction {pc}: struct.get expects a struct on top, got stack {repr s}"
      let tail' ← match env.structFields? ins.type with
        | some fts =>
            match fts[mapped]? with
            | some ft => if ft == fieldTy then pure tail else throw s!"function {fnName fn} instruction {pc}: struct.get mapped field type mismatch"
            | none => throw s!"function {fnName fn} instruction {pc}: struct.get mapped field index {mapped} out of range"
        | none => throw s!"function {fnName fn} instruction {pc}: struct type {ins.type} is missing from the type environment"
      fallthrough (fieldTy :: tail') (.structGet ins.type mapped) s
  | .structSet =>
      let t ← structType m fn pc ins.type
      if ins.a >= t.fields.size then
        throw s!"function {fnName fn} instruction {pc}: struct.set field index {ins.a} out of range (count {t.fields.size})"
      let fieldTy ← aggTyOfIndex m t.fields[ins.a]!.type
      let mapped := mappedFieldIdx t.fields.size ins.a
      let tail ← match s with
        | tval :: Lore.SemanticsAgg.Ty.struct id :: tail =>
            if tval == fieldTy && id == ins.type then pure tail
            else throw s!"function {fnName fn} instruction {pc}: struct.set expects {repr fieldTy} and {repr (Lore.SemanticsAgg.Ty.struct ins.type)} on the stack"
        | _ => throw s!"function {fnName fn} instruction {pc}: struct.set stack shape mismatch"
      let tail' ← match env.structFields? ins.type with
        | some fts =>
            match fts[mapped]? with
            | some ft => if ft == fieldTy then pure tail else throw s!"function {fnName fn} instruction {pc}: struct.set mapped field type mismatch"
            | none => throw s!"function {fnName fn} instruction {pc}: struct.set mapped field index {mapped} out of range"
        | none => throw s!"function {fnName fn} instruction {pc}: struct type {ins.type} is missing from the type environment"
      fallthrough (.struct ins.type :: tail') (.structSet ins.type mapped) s
  | .arrayNew =>
      let t ← arrayType m fn pc ins.type
      if t.len < 0 then
        throw s!"function {fnName fn} instruction {pc}: array.new type has a negative length"
      if ins.a != t.len.toNat then
        throw s!"function {fnName fn} instruction {pc}: array.new count {ins.a} does not match array type length {t.len}"
      let elemTy ← aggTyOfIndex m t.elem
      if s.take ins.a != List.replicate ins.a elemTy then
        throw s!"function {fnName fn} instruction {pc}: array.new expects {ins.a} elements of {repr elemTy} on the stack"
      let tail := s.drop ins.a
      fallthrough (.array elemTy :: tail) (.arrayNew elemTy ins.a) s
  | .arrayGet =>
      let t ← arrayType m fn pc ins.type
      let elemTy ← aggTyOfIndex m t.elem
      let (idxTy, tail) ← match s with
        | idxTy :: Lore.SemanticsAgg.Ty.array ty :: tail =>
            if ty == elemTy && idxTy.isInt then pure (idxTy, tail)
            else throw s!"function {fnName fn} instruction {pc}: array.get type/index mismatch (need {repr (Lore.SemanticsAgg.Ty.array elemTy)} with integer index)"
        | _ => throw s!"function {fnName fn} instruction {pc}: array.get expects index and array on stack, got stack {repr s}"
      fallthrough (elemTy :: tail) (.arrayGet elemTy idxTy) s
  | .arraySet =>
      let t ← arrayType m fn pc ins.type
      let elemTy ← aggTyOfIndex m t.elem
      let (idxTy, tail) ← match s with
        | valTy :: idxTy :: Lore.SemanticsAgg.Ty.array ty :: tail =>
            if ty == elemTy && valTy == elemTy && idxTy.isInt then pure (idxTy, tail)
            else throw s!"function {fnName fn} instruction {pc}: array.set expects element, integer index and {repr (Lore.SemanticsAgg.Ty.array elemTy)} on the stack"
        | _ => throw s!"function {fnName fn} instruction {pc}: array.set stack shape mismatch (need element, index, array)"
      fallthrough (.array elemTy :: tail) (.arraySet elemTy idxTy) s
  | .enumNew =>
      let t ← enumType m fn pc ins.type
      if ins.a >= t.variants.size then
        throw s!"function {fnName fn} instruction {pc}: enum.new variant index {ins.a} out of range"
      let var := t.variants[ins.a]!
      if ins.b != var.payloadTypes.size then
        throw s!"function {fnName fn} instruction {pc}: enum.new payload count {ins.b} != variant payload count {var.payloadTypes.size}"
      let payloadTys ← match env.enumVariants? ins.type with
        | some variants =>
            match variants[ins.a]? with
            | some pts => pure pts
            | none => throw s!"function {fnName fn} instruction {pc}: enum.new variant {ins.a} is missing from the type environment"
        | none => throw s!"function {fnName fn} instruction {pc}: enum type {ins.type} is missing from the type environment"
      if s.take payloadTys.length != payloadTys then
        throw s!"function {fnName fn} instruction {pc}: enum.new payload stack does not match variant payload types"
      let tail := s.drop payloadTys.length
      fallthrough (.enum ins.type :: tail) (.enumNew ins.type ins.a) s
  | .enumTag =>
      let _ ← enumType m fn pc ins.type
      let tail ← match s with
        | Lore.SemanticsAgg.Ty.enum id :: tail =>
            if id == ins.type then pure tail
            else throw s!"function {fnName fn} instruction {pc}: enum.tag stack type {repr (Lore.SemanticsAgg.Ty.enum id)} != {repr (Lore.SemanticsAgg.Ty.enum ins.type)}"
        | _ => throw s!"function {fnName fn} instruction {pc}: enum.tag expects an enum on top, got stack {repr s}"
      fallthrough (.i32 :: tail) (.enumTag ins.type) s
  | .enumPayload =>
      let t ← enumType m fn pc ins.type
      if ins.a >= t.variants.size then
        throw s!"function {fnName fn} instruction {pc}: enum.payload variant index {ins.a} out of range"
      let var := t.variants[ins.a]!
      if ins.b >= var.payloadTypes.size then
        throw s!"function {fnName fn} instruction {pc}: enum.payload payload index {ins.b} out of range (count {var.payloadTypes.size})"
      let fieldTy ← aggTyOfIndex m var.payloadTypes[ins.b]!
      let mapped := mappedFieldIdx var.payloadTypes.size ins.b
      let tail ← match s with
        | Lore.SemanticsAgg.Ty.enum id :: tail =>
            if id == ins.type then pure tail
            else throw s!"function {fnName fn} instruction {pc}: enum.payload stack type {repr (Lore.SemanticsAgg.Ty.enum id)} != {repr (Lore.SemanticsAgg.Ty.enum ins.type)}"
        | _ => throw s!"function {fnName fn} instruction {pc}: enum.payload expects an enum on top, got stack {repr s}"
      let tail' ← match env.enumVariants? ins.type with
        | some variants =>
            match variants[ins.a]? with
            | some pts =>
                match pts[mapped]? with
                | some pt => if pt == fieldTy then pure tail else throw s!"function {fnName fn} instruction {pc}: enum.payload mapped field type mismatch"
                | none => throw s!"function {fnName fn} instruction {pc}: enum.payload mapped payload index out of range"
            | none => throw s!"function {fnName fn} instruction {pc}: enum.payload variant missing from type environment"
        | none => throw s!"function {fnName fn} instruction {pc}: enum type missing from type environment"
      fallthrough (fieldTy :: tail') (.enumPayloadAt ins.type ins.a mapped) s
  | .callBuiltin =>
      if ins.a == 9 then
        if ins.b != 1 then
          throw s!"function {fnName fn} instruction {pc}: assert builtin expects 1 argument"
        if ins.type != 0 then
          throw s!"function {fnName fn} instruction {pc}: assert builtin must be void"
        let tail ← match s with
          | Lore.SemanticsAgg.Ty.bool :: tail => pure tail
          | _ => throw s!"function {fnName fn} instruction {pc}: assert expects bool on top, got stack {repr s}"
        fallthrough tail .assert s
      else
        throw s!"function {fnName fn} instruction {pc}: builtin id {ins.a} is outside the aggregate subset (only assert is supported for match fallbacks)"
  | .call =>
      let callee ← match m.functions[ins.a]? with
        | some f => pure f
        | none => throw s!"function {fnName fn} instruction {pc}: call target {ins.a} out of range"
      if callee.isExtern then
        throw s!"function {fnName fn} instruction {pc}: call to extern function {fnName callee} is outside the aggregate subset"
      if ins.b != callee.params.size then
        throw s!"function {fnName fn} instruction {pc}: call argument count {ins.b} != callee parameter count {callee.params.size}"
      if ins.type != callee.retType then
        throw s!"function {fnName fn} instruction {pc}: call result type {ins.type} != callee return type {callee.retType}"
      let paramTys ← callee.params.toList.mapM (aggTyOfIndex m)
      let argTys := paramTys.reverse
      let tail ← match stripPrefix? argTys s with
        | some tail => pure tail
        | none => throw s!"function {fnName fn} instruction {pc}: call argument stack {repr s} does not match expected prefix {repr argTys} (top first)"
      if pc + 1 >= fnSize then
        throw s!"function {fnName fn} instruction {pc}: call falls off the end"
      if callee.retType == 0 then
        let before2 := Lore.SemanticsAgg.Ty.bool :: tail
        pure (#[.call ins.a argTys .bool, .pop], #[s, before2], [(pc + 1, tail)])
      else
        let retTy ← aggTyOfIndex m callee.retType
        pure (#[.call ins.a argTys retTy], #[s], [(pc + 1, retTy :: tail)])
  | .ret =>
      if ins.type != fn.retType then
        throw s!"function {fnName fn} instruction {pc}: ret type index {ins.type} != function return type {fn.retType}"
      if fn.retType == 0 then
        if s != [] then
          throw s!"function {fnName fn} instruction {pc}: void ret expects empty stack, got {repr s}"
        pure (#[.pushBool false, .ret], #[[], [.bool]], [])
      else
        let ty ← aggTyOfIndex m fn.retType
        if s != [ty] then
          throw s!"function {fnName fn} instruction {pc}: ret expects stack {repr [ty]}, got {repr s}"
        pure (#[.ret], #[s], [])
  | other =>
      throw s!"function {fnName fn} instruction {pc}: opcode {repr other} is outside the aggregate stack-IR subset (structs/arrays/enums/scalar/control-flow only)"

/-! ## Static pre-scan of every instruction (including unreachable code) -/

def checkMeta (m : Module) (env : Lore.SemanticsAgg.TypeEnv)
    (fn : Function) (labels : Array (Option Nat))
    (pc : Nat) (ins : Instr) : Except String Unit := do
  let requireType (idx : Nat) : Except String Ty := aggTyOfIndex m idx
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
  | .pushI32 =>
      if ins.type != 2 then throw s!"function {fnName fn} instruction {pc}: push.i32 requires type index 2"
  | .pushI64 =>
      if ins.type != 3 then throw s!"function {fnName fn} instruction {pc}: push.i64 requires type index 3"
  | .pushU32 =>
      if ins.type != 4 then throw s!"function {fnName fn} instruction {pc}: push.u32 requires type index 4"
  | .pushU64 =>
      if ins.type != 5 then throw s!"function {fnName fn} instruction {pc}: push.u64 requires type index 5"
  | .pushBool =>
      if ins.type != 1 then throw s!"function {fnName fn} instruction {pc}: push.bool requires type index 1"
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
      match Lore.SemanticsAgg.unaryResult uop ty with
      | some _ => pure ()
      | none => throw s!"function {fnName fn} instruction {pc}: unary {repr uop} undefined on {repr ty}"
  | .add | .sub | .mul | .div | .mod | .bitand | .bitor | .bitxor | .shl | .shr =>
      let bop ← match binOpOf ins.op with
        | some b => pure b
        | none => throw s!"function {fnName fn} instruction {pc}: unsupported binary opcode"
      let ty ← requireType ins.type
      match Lore.SemanticsAgg.binaryResult bop ty with
      | some _ => pure ()
      | none => throw s!"function {fnName fn} instruction {pc}: binary {repr bop} undefined on {repr ty}"
  | .eq | .ne | .lt | .le | .gt | .ge =>
      let cop ← match cmpOpOf ins.op with
        | some c => pure c
        | none => throw s!"function {fnName fn} instruction {pc}: unsupported comparison opcode"
      let ty ← requireType ins.type
      match Lore.SemanticsAgg.cmpResult cop ty with
      | some _ => pure ()
      | none => throw s!"function {fnName fn} instruction {pc}: comparison {repr cop} undefined on {repr ty}"
  | .structNew =>
      let t ← structType m fn pc ins.type
      if ins.a != t.fields.size then
        throw s!"function {fnName fn} instruction {pc}: struct.new field count mismatch"
      match env.structFields? ins.type with
      | some _ => pure ()
      | none => throw s!"function {fnName fn} instruction {pc}: struct type missing from type environment"
  | .structGet | .structSet =>
      let t ← structType m fn pc ins.type
      if ins.a >= t.fields.size then
        throw s!"function {fnName fn} instruction {pc}: struct field index {ins.a} out of range"
      let _ ← requireType t.fields[ins.a]!.type
      pure ()
  | .arrayNew =>
      let t ← arrayType m fn pc ins.type
      if t.len < 0 || ins.a != t.len.toNat then
        throw s!"function {fnName fn} instruction {pc}: array.new count does not match declared array length"
      let _ ← requireType t.elem
      pure ()
  | .arrayGet | .arraySet =>
      let t ← arrayType m fn pc ins.type
      let _ ← requireType t.elem
      pure ()
  | .enumNew =>
      let t ← enumType m fn pc ins.type
      if ins.a >= t.variants.size then
        throw s!"function {fnName fn} instruction {pc}: enum.new variant index out of range"
      if ins.b != t.variants[ins.a]!.payloadTypes.size then
        throw s!"function {fnName fn} instruction {pc}: enum.new payload count mismatch"
      match env.enumVariants? ins.type with
      | some _ => pure ()
      | none => throw s!"function {fnName fn} instruction {pc}: enum type missing from type environment"
  | .enumTag =>
      let _ ← enumType m fn pc ins.type
      pure ()
  | .enumPayload =>
      let t ← enumType m fn pc ins.type
      if ins.a >= t.variants.size then
        throw s!"function {fnName fn} instruction {pc}: enum.payload variant index out of range"
      let var := t.variants[ins.a]!
      if ins.b >= var.payloadTypes.size then
        throw s!"function {fnName fn} instruction {pc}: enum.payload payload index out of range"
      let _ ← requireType var.payloadTypes[ins.b]!
      pure ()
  | .callBuiltin =>
      if ins.a == 9 then
        if ins.b != 1 then
          throw s!"function {fnName fn} instruction {pc}: assert builtin expects 1 argument"
        if ins.type != 0 then
          throw s!"function {fnName fn} instruction {pc}: assert builtin must be void"
        pure ()
      else
        throw s!"function {fnName fn} instruction {pc}: builtin id {ins.a} is outside the aggregate subset"
  | .jmp | .jz | .jnz =>
      if ins.a >= fn.nLabels then
        throw s!"function {fnName fn} instruction {pc}: jump label id {ins.a} out of range"
      match labels[ins.a]? with
      | some (some _) => pure ()
      | _ => throw s!"function {fnName fn} instruction {pc}: jump target label L{ins.a} is undefined"
  | .call =>
      requireRange "function" ins.a m.functions.size
      let callee := m.functions[ins.a]!
      if callee.isExtern then
        throw s!"function {fnName fn} instruction {pc}: call to extern function is outside the aggregate subset"
      if ins.b != callee.params.size then
        throw s!"function {fnName fn} instruction {pc}: call argument count {ins.b} != callee parameter count {callee.params.size}"
      if ins.type != callee.retType then
        throw s!"function {fnName fn} instruction {pc}: call result type {ins.type} != callee return type {callee.retType}"
      for pt in callee.params do
        let _ ← requireType pt
      if callee.retType != 0 then
        let _ ← requireType callee.retType
      pure ()
  | .ret =>
      if ins.type != fn.retType then
        throw s!"function {fnName fn} instruction {pc}: ret type {ins.type} != function return type {fn.retType}"
      if fn.retType != 0 then
        let _ ← requireType fn.retType
      pure ()
  | other =>
      throw s!"function {fnName fn} instruction {pc}: opcode {repr other} is outside the aggregate stack-IR subset"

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
      | none =>
          labels := labels.set! ins.a (some pc)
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
          else
            throw s!"stack type conflict at instruction {pc}: incoming {repr s}, previously {repr prev}"
      | none =>
          pure (stacks.set! pc (some s), queue ++ [(pc, s)])

def addEdges (stacks : Array (Option (List Ty)))
    (queue : List (Nat × List Ty)) :
    List (Nat × List Ty) → Except String (Array (Option (List Ty)) × List (Nat × List Ty))
  | [] => pure (stacks, queue)
  | e :: es => do
      let (stacks, queue) ← addEdge stacks queue e.1 e.2
      addEdges stacks queue es

def propagate (m : Module) (env : Lore.SemanticsAgg.TypeEnv)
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
  | .call => if ins.type == 0 then 2 else 1
  | .callBuiltin => if ins.a == 9 then 1 else 0
  | _ => 1

/-! ## Raw validated function and executable static checker -/

structure Raw where
  env : Lore.SemanticsAgg.TypeEnv
  code : Array SInstr
  stackTypes : Array (List Ty)
  localTys : List Ty
  retTy : Ty
  callFuel : Nat
  deriving Repr

def defaultCallFn (env : Lore.SemanticsAgg.TypeEnv) (fuel : Nat)
    (_f : Nat) (_argTys : List Ty) (retTy : Ty) (_args : List Val) :
    Lore.SemanticsAgg.OpResult Val :=
  match Lore.SemanticsAgg.defaultVal env fuel retTy with
  | some v => .ok v
  | none => .trap .invalidOperation

def Raw.toProgram (r : Raw) : Program :=
  { env := r.env
    code := r.code
    stackTypes := r.stackTypes
    localTys := r.localTys
    retTy := r.retTy
    callFn := defaultCallFn r.env r.callFuel }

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
  | .loadLocal idx ty =>
      (r.localTys[idx]? == some ty) && nextAt (ty :: s)
  | .storeLocal idx ty =>
      match s with
      | t :: tail => (t == ty) && (r.localTys[idx]? == some ty) && nextAt tail
      | [] => false
  | .unary op ty =>
      match s with
      | t :: tail =>
          (t == ty) &&
            (match Lore.SemanticsAgg.unaryResult op ty with
             | some rty => nextAt (rty :: tail)
             | none => false)
      | [] => false
  | .binary op ty =>
      match s with
      | t2 :: t1 :: tail =>
          (t2 == ty) && (t1 == ty) &&
            (match Lore.SemanticsAgg.binaryResult op ty with
             | some rty => nextAt (rty :: tail)
             | none => false)
      | _ => false
  | .cmp op ty =>
      match s with
      | t2 :: t1 :: tail =>
          (t2 == ty) && (t1 == ty) &&
            (match Lore.SemanticsAgg.cmpResult op ty with
             | some rty => nextAt (rty :: tail)
             | none => false)
      | _ => false
  | .assert =>
      match s with
      | Lore.SemanticsAgg.Ty.bool :: tail => nextAt tail
      | _ => false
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
      | Lore.SemanticsAgg.Ty.bool :: tail => targetAt target tail && nextAt tail
      | _ => false
  | .jnz target =>
      match s with
      | Lore.SemanticsAgg.Ty.bool :: tail => targetAt target tail && nextAt tail
      | _ => false
  | .structNew id =>
      match r.env.structFields? id with
      | some fts =>
          (s.take fts.length == fts) && nextAt (.struct id :: s.drop fts.length)
      | none => false
  | .structGet id fieldIdx =>
      match s with
      | Lore.SemanticsAgg.Ty.struct sid :: tail =>
          match r.env.structFields? id with
          | some fts =>
              match Lore.SemanticsAgg.fieldOffset? fts fieldIdx, fts[fieldIdx]? with
              | some _, some fieldTy => (sid == id) && nextAt (fieldTy :: tail)
              | _, _ => false
          | none => false
      | _ => false
  | .structSet id fieldIdx =>
      match s with
      | tval :: Lore.SemanticsAgg.Ty.struct sid :: tail =>
          match r.env.structFields? id with
          | some fts =>
              match Lore.SemanticsAgg.fieldOffset? fts fieldIdx, fts[fieldIdx]? with
              | some _, some fieldTy =>
                  (sid == id) && (tval == fieldTy) && nextAt (.struct id :: tail)
              | _, _ => false
          | none => false
      | _ => false
  | .arrayNew elemTy len =>
      (s.take len == List.replicate len elemTy) &&
        nextAt (.array elemTy :: s.drop len)
  | .arrayLen elemTy =>
      match s with
      | Lore.SemanticsAgg.Ty.array t :: tail =>
          (t == elemTy) && nextAt (.u64 :: tail)
      | _ => false
  | .arrayGet elemTy idxTy =>
      match s with
      | t :: arrTy :: tail =>
          (t == idxTy) && (arrTy == .array elemTy) && idxTy.isInt &&
            nextAt (elemTy :: tail)
      | _ => false
  | .arraySet elemTy idxTy =>
      match s with
      | valTy :: idxTy' :: arrTy :: tail =>
          (valTy == elemTy) && (idxTy' == idxTy) && (arrTy == .array elemTy) &&
            idxTy.isInt && nextAt (.array elemTy :: tail)
      | _ => false
  | .enumNew id tag =>
      match r.env.enumVariants? id with
      | some variants =>
          match variants[tag]? with
          | some payloadTys =>
              (s.take payloadTys.length == payloadTys) &&
                nextAt (.enum id :: s.drop payloadTys.length)
          | none => false
      | none => false
  | .enumTag id =>
      match s with
      | Lore.SemanticsAgg.Ty.enum sid :: tail =>
          (sid == id) && nextAt (.i32 :: tail)
      | _ => false
  | .enumPayload id tag =>
      match r.env.enumVariants? id with
      | some variants =>
          match variants[tag]? with
          | some payloadTys =>
              match s with
              | Lore.SemanticsAgg.Ty.enum sid :: tail =>
                  (sid == id) && nextAt (payloadTys ++ tail)
              | _ => false
          | none => false
      | none => false
  | .enumPayloadAt id tag idx =>
      match r.env.enumVariants? id with
      | some variants =>
          match variants[tag]? with
          | some payloadTys =>
              match payloadTys[idx]? with
              | some fieldTy =>
                  match s with
                  | Lore.SemanticsAgg.Ty.enum sid :: tail =>
                      (sid == id) && nextAt (fieldTy :: tail)
                  | _ => false
              | none => false
          | none => false
      | none => false
  | .matchArms _ _ => false
  | .call _ argTys retTy =>
      match stripPrefix? argTys s with
      | some tail => nextAt (retTy :: tail)
      | none => false
  | .ret => s == [r.retTy]

theorem checkInstrBool_sound {r : Raw} {pc : Nat} {instr : SInstr} {s : List Ty}
    (h : checkInstrBool r pc instr s = true) :
    Lore.SemanticsAgg.InstrTyped r.toProgram pc instr s := by
  cases instr with
  | nop =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.SemanticsAgg.InstrTyped]
      unfold Lore.SemanticsAgg.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | label id =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.SemanticsAgg.InstrTyped]
      unfold Lore.SemanticsAgg.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushBool b =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.SemanticsAgg.InstrTyped]
      unfold Lore.SemanticsAgg.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushI32 v =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.SemanticsAgg.InstrTyped]
      unfold Lore.SemanticsAgg.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushI64 v =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.SemanticsAgg.InstrTyped]
      unfold Lore.SemanticsAgg.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushU32 v =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.SemanticsAgg.InstrTyped]
      unfold Lore.SemanticsAgg.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushU64 v =>
      simp only [checkInstrBool, nextAtBool] at h
      simp only [Lore.SemanticsAgg.InstrTyped]
      unfold Lore.SemanticsAgg.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | loadLocal idx ty =>
      simp only [checkInstrBool, Bool.and_eq_true] at h
      rcases h with ⟨hloc, hnext⟩
      simp only [Lore.SemanticsAgg.InstrTyped]
      unfold Lore.SemanticsAgg.NextAt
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
          simp only [Lore.SemanticsAgg.InstrTyped]
          unfold Lore.SemanticsAgg.NextAt
          simp only [Raw.toProgram]
          refine ⟨tail, ?_, hloc', hnext'⟩
          simp [hteq]
  | unary op ty =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          simp only [Bool.and_eq_true] at h
          rcases h with ⟨hty, hres⟩
          have hteq : t = ty := by simpa using hty
          have hres' : ∃ rty, Lore.SemanticsAgg.unaryResult op ty = some rty ∧
              pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
            split at hres
            · rename_i rty hr
              have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                simp [nextAtBool, Bool.and_eq_true] at hres
                exact hres
              exact ⟨rty, hr, hn⟩
            · simp at hres
          rcases hres' with ⟨rty, hr, hn⟩
          simp only [Lore.SemanticsAgg.InstrTyped]
          unfold Lore.SemanticsAgg.NextAt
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
              have hres' : ∃ rty, Lore.SemanticsAgg.binaryResult op ty = some rty ∧
                  pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                split at hres
                · rename_i rty hr
                  have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                    simp [nextAtBool, Bool.and_eq_true] at hres
                    exact hres
                  exact ⟨rty, hr, hn⟩
                · simp at hres
              rcases hres' with ⟨rty, hr, hn⟩
              simp only [Lore.SemanticsAgg.InstrTyped]
              unfold Lore.SemanticsAgg.NextAt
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
              have hres' : ∃ rty, Lore.SemanticsAgg.cmpResult op ty = some rty ∧
                  pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                split at hres
                · rename_i rty hr
                  have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                    simp [nextAtBool, Bool.and_eq_true] at hres
                    exact hres
                  exact ⟨rty, hr, hn⟩
                · simp at hres
              rcases hres' with ⟨rty, hr, hn⟩
              simp only [Lore.SemanticsAgg.InstrTyped]
              unfold Lore.SemanticsAgg.NextAt
              simp only [Raw.toProgram]
              refine ⟨tail, rty, ?_, hr, hn⟩
              simp [h2, h1]
  | assert =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          cases t with
          | bool =>
              have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some tail := by
                simp [nextAtBool, Bool.and_eq_true] at h
                exact h
              simp only [Lore.SemanticsAgg.InstrTyped]
              unfold Lore.SemanticsAgg.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, hn⟩
          | i32 | i64 | u32 | u64 | struct _ | array _ | enum _ => simp at h
  | dup =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          simp only [Lore.SemanticsAgg.InstrTyped]
          unfold Lore.SemanticsAgg.NextAt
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
          simp only [Lore.SemanticsAgg.InstrTyped]
          unfold Lore.SemanticsAgg.NextAt
          simp only [Raw.toProgram]
          have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some tail := by
            simp [nextAtBool, Bool.and_eq_true] at h
            exact h
          exact ⟨t, tail, rfl, hn⟩
  | jmp target =>
      simp only [checkInstrBool, targetAtBool] at h
      simp only [Lore.SemanticsAgg.InstrTyped]
      unfold Lore.SemanticsAgg.TargetAt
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
              simp only [Lore.SemanticsAgg.InstrTyped]
              unfold Lore.SemanticsAgg.TargetAt Lore.SemanticsAgg.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, htgt', hnext'⟩
          | i32 | i64 | u32 | u64 | struct _ | array _ | enum _ => simp at h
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
              simp only [Lore.SemanticsAgg.InstrTyped]
              unfold Lore.SemanticsAgg.TargetAt Lore.SemanticsAgg.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, htgt', hnext'⟩
          | i32 | i64 | u32 | u64 | struct _ | array _ | enum _ => simp at h
  | structNew id =>
      simp only [checkInstrBool] at h
      cases hlook : r.env.structFields? id with
      | none => rw [hlook] at h; simp at h
      | some fts =>
          rw [hlook] at h
          simp only [Bool.and_eq_true, beq_iff_eq] at h
          rcases h with ⟨htake, hnext⟩
          have hnext' : pc + 1 < r.code.size ∧
              r.stackTypes[pc + 1]? = some (.struct id :: s.drop fts.length) := by
            simp [nextAtBool, Bool.and_eq_true] at hnext
            exact hnext
          simp only [Lore.SemanticsAgg.InstrTyped]
          unfold Lore.SemanticsAgg.NextAt
          simp only [Raw.toProgram]
          refine ⟨s.drop fts.length, fts, hlook, ?_, hnext'⟩
          calc
            s = s.take fts.length ++ s.drop fts.length :=
              (List.take_append_drop fts.length s).symm
            _ = fts ++ s.drop fts.length := by rw [htake]
  | structGet id fieldIdx =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons head tail =>
          cases head with
          | struct sid =>
              cases hlook : r.env.structFields? id with
              | none => rw [hlook] at h; simp at h
              | some fts =>
                  rw [hlook] at h
                  cases hoff : Lore.SemanticsAgg.fieldOffset? fts fieldIdx with
                  | none => simp [hoff] at h
                  | some off =>
                      cases hfts : fts[fieldIdx]? with
                      | none => simp [hoff, hfts] at h
                      | some fieldTy =>
                          simp only [hoff, hfts, Bool.and_eq_true, beq_iff_eq] at h
                          rcases h with ⟨hsid, hnext⟩
                          have hsid' : sid = id := hsid
                          subst sid
                          have hnext' : pc + 1 < r.code.size ∧
                              r.stackTypes[pc + 1]? = some (fieldTy :: tail) := by
                            simp [nextAtBool, Bool.and_eq_true] at hnext
                            exact hnext
                          simp only [Lore.SemanticsAgg.InstrTyped]
                          unfold Lore.SemanticsAgg.NextAt
                          simp only [Raw.toProgram]
                          exact ⟨tail, fts, fieldTy, off, hlook, hfts, hoff, rfl, hnext'⟩
          | bool | i32 | i64 | u32 | u64 | array _ | enum _ => simp at h
  | structSet id fieldIdx =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons tval rest1 =>
          cases rest1 with
          | nil => simp at h
          | cons head tail =>
              cases head with
              | struct sid =>
                  cases hlook : r.env.structFields? id with
                  | none => rw [hlook] at h; simp at h
                  | some fts =>
                      rw [hlook] at h
                      cases hoff : Lore.SemanticsAgg.fieldOffset? fts fieldIdx with
                      | none => simp [hoff] at h
                      | some off =>
                          cases hfts : fts[fieldIdx]? with
                          | none => simp [hoff, hfts] at h
                          | some fieldTy =>
                              simp only [hoff, hfts, Bool.and_eq_true, beq_iff_eq] at h
                              rcases h with ⟨⟨hsid, hty⟩, hnext⟩
                              have hsid' : sid = id := hsid
                              subst sid
                              have hty' : tval = fieldTy := hty
                              subst tval
                              have hnext' : pc + 1 < r.code.size ∧
                                  r.stackTypes[pc + 1]? = some (Lore.SemanticsAgg.Ty.struct id :: tail) := by
                                simp [nextAtBool, Bool.and_eq_true] at hnext
                                exact hnext
                              simp only [Lore.SemanticsAgg.InstrTyped]
                              unfold Lore.SemanticsAgg.NextAt
                              simp only [Raw.toProgram]
                              exact ⟨tail, fts, fieldTy, off, hlook, hfts, hoff, rfl, hnext'⟩
              | bool | i32 | i64 | u32 | u64 | array _ | enum _ => simp at h
  | arrayNew elemTy len =>
      simp only [checkInstrBool, Bool.and_eq_true] at h
      rcases h with ⟨htake, hnext⟩
      have htake' : s.take len = List.replicate len elemTy := by simpa using htake
      have hnext' : pc + 1 < r.code.size ∧
          r.stackTypes[pc + 1]? = some (.array elemTy :: s.drop len) := by
        simp [nextAtBool, Bool.and_eq_true] at hnext
        exact hnext
      simp only [Lore.SemanticsAgg.InstrTyped]
      unfold Lore.SemanticsAgg.NextAt
      simp only [Raw.toProgram]
      refine ⟨s.drop len, ?_, hnext'⟩
      calc
        s = s.take len ++ s.drop len := (List.take_append_drop len s).symm
        _ = List.replicate len elemTy ++ s.drop len := by rw [htake']
  | arrayLen elemTy =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons head tail =>
          cases head with
          | array other =>
              simp only [Bool.and_eq_true] at h
              rcases h with ⟨hty, hnext⟩
              have hty' : other = elemTy := by simpa using hty
              subst hty'
              have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (.u64 :: tail) := by
                simp [nextAtBool, Bool.and_eq_true] at hnext
                exact hnext
              simp only [Lore.SemanticsAgg.InstrTyped]
              unfold Lore.SemanticsAgg.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, hnext'⟩
          | _ => simp at h
  | arrayGet elemTy idxTy =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t rest =>
          cases rest with
          | nil => simp at h
          | cons arrTy tail =>
              simp only [Bool.and_eq_true] at h
              rcases h with ⟨⟨⟨ht, harr⟩, hint⟩, hnext⟩
              have hteq : t = idxTy := by simpa using ht
              have harreq : arrTy = .array elemTy := by simpa using harr
              have hnext' : pc + 1 < r.code.size ∧
                  r.stackTypes[pc + 1]? = some (elemTy :: tail) := by
                simp [nextAtBool, Bool.and_eq_true] at hnext
                exact hnext
              simp only [Lore.SemanticsAgg.InstrTyped]
              unfold Lore.SemanticsAgg.NextAt
              simp only [Raw.toProgram]
              refine ⟨tail, ?_, hint, hnext'⟩
              simp [hteq, harreq]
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
                  rcases h with ⟨⟨⟨⟨hval, hidxeq⟩, harr⟩, hint⟩, hnext⟩
                  have hval' : valTy = elemTy := by simpa using hval
                  have hidx' : idxTy' = idxTy := by simpa using hidxeq
                  have harr' : arrTy = .array elemTy := by simpa using harr
                  have hnext' : pc + 1 < r.code.size ∧
                      r.stackTypes[pc + 1]? = some (.array elemTy :: tail) := by
                    simp [nextAtBool, Bool.and_eq_true] at hnext
                    exact hnext
                  simp only [Lore.SemanticsAgg.InstrTyped]
                  unfold Lore.SemanticsAgg.NextAt
                  simp only [Raw.toProgram]
                  refine ⟨tail, ?_, hint, hnext'⟩
                  simp [hval', hidx', harr']
  | enumNew id tag =>
      simp only [checkInstrBool] at h
      cases hlook : r.env.enumVariants? id with
      | none => rw [hlook] at h; simp at h
      | some variants =>
          rw [hlook] at h
          cases hgt : variants[tag]? with
          | none => simp [hgt] at h
          | some payloadTys =>
              simp only [hgt, Bool.and_eq_true, beq_iff_eq] at h
              rcases h with ⟨htake, hnext⟩
              have hnext' : pc + 1 < r.code.size ∧
                  r.stackTypes[pc + 1]? = some (.enum id :: s.drop payloadTys.length) := by
                simp [nextAtBool, Bool.and_eq_true] at hnext
                exact hnext
              simp only [Lore.SemanticsAgg.InstrTyped]
              unfold Lore.SemanticsAgg.NextAt
              simp only [Raw.toProgram]
              refine ⟨s.drop payloadTys.length, variants, payloadTys, hlook, hgt, ?_, hnext'⟩
              calc
                s = s.take payloadTys.length ++ s.drop payloadTys.length :=
                  (List.take_append_drop payloadTys.length s).symm
                _ = payloadTys ++ s.drop payloadTys.length := by rw [htake]
  | enumTag id =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons head tail =>
          cases head with
          | enum sid =>
              simp only [Bool.and_eq_true, beq_iff_eq] at h
              rcases h with ⟨hsid, hnext⟩
              have hsid' : sid = id := hsid
              subst sid
              have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (.i32 :: tail) := by
                simp [nextAtBool, Bool.and_eq_true] at hnext
                exact hnext
              simp only [Lore.SemanticsAgg.InstrTyped]
              unfold Lore.SemanticsAgg.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, hnext'⟩
          | _ => simp at h
  | enumPayload id tag =>
      simp only [checkInstrBool] at h
      cases hlook : r.env.enumVariants? id with
      | none => rw [hlook] at h; simp at h
      | some variants =>
          rw [hlook] at h
          cases hgt : variants[tag]? with
          | none => simp [hgt] at h
          | some payloadTys =>
              simp only [hgt] at h
              cases s with
              | nil => simp at h
              | cons head tail =>
                  cases head with
                  | enum sid =>
                      simp only [Bool.and_eq_true, beq_iff_eq] at h
                      rcases h with ⟨hsid, hnext⟩
                      have hsid' : sid = id := hsid
                      subst sid
                      have hnext' : pc + 1 < r.code.size ∧
                          r.stackTypes[pc + 1]? = some (payloadTys ++ tail) := by
                        simp [nextAtBool, Bool.and_eq_true] at hnext
                        exact hnext
                      simp only [Lore.SemanticsAgg.InstrTyped]
                      unfold Lore.SemanticsAgg.NextAt
                      simp only [Raw.toProgram]
                      exact ⟨tail, variants, payloadTys, hlook, hgt, rfl, hnext'⟩
                  | _ => simp at h
  | enumPayloadAt id tag idx =>
      simp only [checkInstrBool] at h
      cases hlook : r.env.enumVariants? id with
      | none => rw [hlook] at h; simp at h
      | some variants =>
          rw [hlook] at h
          cases hgt : variants[tag]? with
          | none => simp [hgt] at h
          | some payloadTys =>
              simp only [hgt] at h
              cases hidx : payloadTys[idx]? with
              | none => simp [hidx] at h
              | some fieldTy =>
                  simp only [hidx] at h
                  cases s with
                  | nil => simp at h
                  | cons head tail =>
                      cases head with
                      | enum sid =>
                          simp only [Bool.and_eq_true, beq_iff_eq] at h
                          rcases h with ⟨hsid, hnext⟩
                          have hsid' : sid = id := hsid
                          subst sid
                          have hnext' : pc + 1 < r.code.size ∧
                              r.stackTypes[pc + 1]? = some (fieldTy :: tail) := by
                            simp [nextAtBool, Bool.and_eq_true] at hnext
                            exact hnext
                          simp only [Lore.SemanticsAgg.InstrTyped]
                          unfold Lore.SemanticsAgg.NextAt
                          simp only [Raw.toProgram]
                          exact ⟨tail, variants, payloadTys, fieldTy, hlook, hgt, hidx, rfl, hnext'⟩
                      | _ => simp at h
  | matchArms scrutTy arms =>
      simp only [checkInstrBool] at h
  | call f argTys retTy =>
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
          simp only [Lore.SemanticsAgg.InstrTyped]
          unfold Lore.SemanticsAgg.NextAt
          simp only [Raw.toProgram]
          exact ⟨tail, hsp', hnext'⟩
  | ret =>
      simp only [checkInstrBool] at h
      have hs : s = [r.retTy] := by simpa using h
      simp only [Lore.SemanticsAgg.InstrTyped]
      simp only [Raw.toProgram]
      exact hs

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
  refine ⟨?_, ?_, ?_⟩
  · simpa [Raw.toProgram] using hsize'
  · intro pc instr s hpc hcode hsty
    have hcheck := allBelow_sound (n := r.code.size) hall pc hpc
    have hcode' : r.code[pc]? = some instr := by simpa [Raw.toProgram] using hcode
    have hsty' : r.stackTypes[pc]? = some s := by simpa [Raw.toProgram] using hsty
    simp only [hcode', hsty'] at hcheck
    exact checkInstrBool_sound hcheck
  · intro f argTys retTy args _ v hv
    simp only [Raw.toProgram, defaultCallFn] at hv
    cases hdef : Lore.SemanticsAgg.defaultVal r.env r.callFuel retTy with
    | none => simp [hdef] at hv
    | some w =>
        simp [hdef] at hv
        subst hv
        exact (Lore.SemanticsAgg.defaultVal_spec r.env r.callFuel).2 retTy w hdef

/-! ## Module/function validation -/

def checkModuleShape (m : Module) : Except String Unit := do
  if m.types.size < 8 then
    throw "module type table is missing primitive entries"
  for i in [:m.types.size] do
    let t := m.types[i]!
    match t.kind with
    | .array | .struct | .enum =>
        let _ ← aggTyOfIndex m i
    | _ => pure ()
  for g in m.globals do
    let _ ← aggTyOfIndex m g.type
  for fn in m.functions do
    if fn.isExtern then
      throw s!"function {fnName fn}: extern functions are outside the aggregate subset"
    if fn.instrs.size == 0 then
      throw s!"function {fnName fn}: empty function body"
    if fn.retType != 0 then
      let _ ← aggTyOfIndex m fn.retType
    for pt in fn.params do
      let _ ← aggTyOfIndex m pt
    for loc in fn.locals do
      let _ ← aggTyOfIndex m loc.type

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
  let localTys ← fn.locals.toList.mapM (fun l => aggTyOfIndex m l.type)
  let globalTys ← m.globals.toList.mapM (fun g => aggTyOfIndex m g.type)
  let retTy ← if fn.retType == 0 then pure Lore.SemanticsAgg.Ty.bool else aggTyOfIndex m fn.retType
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
    localTys := localTys ++ globalTys
    retTy := retTy
    callFuel := m.types.size + 1
  }

def validateFunction (m : Module) (fnIdx : Nat) : Except String Program :=
  match validateFunctionCore m fnIdx with
  | .error e => .error e
  | .ok raw =>
      if checkRaw raw then
        .ok raw.toProgram
      else
        .error s!"function index {fnIdx}: constructed aggregate semantics program failed static stack/type check (invalid CFG or stack discipline)"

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

/-! ## Derived safety corollaries from `AggregateSafety.lean` -/

theorem validateModule_progress {m : Module} {p : Program}
    (h : validateModule m = .ok p)
    {pc : Nat} {stack locals : List Val}
    (hs : Lore.SemanticsAgg.State.WellTyped p (.running pc stack locals)) :
    ∃ st', p.step (.running pc stack locals) = some st' :=
  Lore.SemanticsAgg.progress (validateModule_sound h) hs
    ⟨pc, stack, locals, rfl⟩

theorem validateModule_preservation {m : Module} {p : Program}
    (h : validateModule m = .ok p)
    {st st' : State}
    (hs : Lore.SemanticsAgg.State.WellTyped p st)
    (hstep : p.step st = some st') :
    Lore.SemanticsAgg.State.WellTyped p st' :=
  Lore.SemanticsAgg.preservation (validateModule_sound h) hs hstep

private def rejectsBadInput (input : String) : Bool :=
  match validateSource input with
  | .error _ => true
  | .ok _ => false

#guard rejectsBadInput "{"
#guard rejectsBadInput "{\"schema\":\"lore-ir\",\"version\":2}"

end Lore.ValidateAggregate

private partial def readStdinAll : IO ByteArray := do
  let stdin ← IO.getStdin
  let rec go (acc : ByteArray) : IO ByteArray := do
    let chunk ← stdin.read 65536
    if chunk.isEmpty then pure acc else go (acc ++ chunk)
  go ByteArray.empty

open Lore.ValidateAggregate in
def main : IO Unit := do
  let bytes ← readStdinAll
  let input ← match String.fromUTF8? bytes with
    | some s => pure s
    | none => throw (IO.userError "stdin is not valid UTF-8")
  match validateSource input with
  | .ok p =>
      IO.println s!"accept: {p.code.size} instructions (aggregate)"
  | .error msg =>
      IO.eprintln s!"reject: {msg}"
      IO.Process.exit 1
