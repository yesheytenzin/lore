import IrJson
import SafetyExtended

/-!
# Verified bridge from real `lore-ir` JSON to the extended semantics

`ValidateExtended.lean` extends the scalar bridge in `Validate.lean` to the
value/type features modelled in `SemanticsExtended.lean`/`SafetyExtended.lean`:

* `f64` constants, locals/globals, negation, arithmetic and IEEE comparisons;
* strings via string literals, `str_len`, `str_get`, string comparisons and the
  string builtins (`print_str`, `eprint_str`, `str_len`, `str_concat`, ...);
* checked/unchecked casts between 32/64-bit integer types (the narrow
  frontend kinds are explicitly rejected because the formal model has no
  narrow integer types);
* homogeneous array construction (`array_new`), indexing and functional
  update (`array_get`/`array_set`), including nested array element types.

The validator decodes real `lang build --emit=ir-json` modules with
`IrJson.parseModule`, rejects every instruction or metadata entry outside this
subset with a deterministic error, translates each function into a
`Lore.SemanticsExt.Program`, and checks the static stack/type certificate.
`validateModuleExt_sound` proves the translation result satisfies
`Lore.SemanticsExt.Program.WellTyped`; `validateModuleExt_progress` and
`validateModuleExt_preservation` derive the trap-safe progress/preservation
corollaries from `SafetyExtended.lean`.

The CLI reads one module JSON from stdin and prints `accept: ...` or
`reject: ...` (exit 1 for rejection).
-/

namespace Lore.ValidateExtended

open Lore.IrJson

abbrev Ty := Lore.SemanticsExt.Ty
abbrev Val := Lore.SemanticsExt.Val
abbrev UnOp := Lore.SemanticsExt.UnOp
abbrev BinOp := Lore.SemanticsExt.BinOp
abbrev CmpOp := Lore.SemanticsExt.CmpOp
abbrev SInstr := Lore.SemanticsExt.Instr
abbrev Program := Lore.SemanticsExt.Program
abbrev State := Lore.SemanticsExt.State

/-! ## Type mapping -/

def extTyOfKind : TypeKind → Option Ty
  | .bool => some .bool
  | .i32 => some .i32
  | .i64 => some .i64
  | .u32 => some .u32
  | .u64 => some .u64
  | .f64 => some .f64
  | .str => some .str
  | _ => none

/-- Map a module type index to the extended semantics type.  `fuel` prevents
non-termination on malformed cyclic array type tables; the public wrapper
allows at most `types.size + 1` nesting levels. -/
def extTyOfIndexGo (m : Module) : Nat → Nat → Except String Ty
  | 0, idx => .error s!"type index {idx} has cyclic or too-deep array nesting"
  | fuel + 1, idx =>
      match m.types[idx]? with
      | none => .error s!"type index {idx} is outside the module type table"
      | some t =>
          match extTyOfKind t.kind with
          | some ty => .ok ty
          | none =>
              if t.kind == .array then
                match m.types[t.elem]? with
                | none =>
                    .error s!"array type {idx} has element type {t.elem} outside the module type table"
                | some _ =>
                    match extTyOfIndexGo m fuel t.elem with
                    | .ok elemTy => .ok (.array elemTy)
                    | .error e => .error e
              else
                .error s!"type index {idx} has kind {repr t.kind}, which is outside the extended subset (bool/i32/i64/u32/u64/f64/str/array)"

def extTyOfIndex (m : Module) (idx : Nat) : Except String Ty :=
  extTyOfIndexGo m (m.types.size + 1) idx

def extPrimIndex : Ty → Nat
  | .bool => 1
  | .i32 => 2
  | .i64 => 3
  | .u32 => 4
  | .u64 => 5
  | .f64 => 6
  | .str => 7
  | .array _ => 0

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

/-- Frontend `LangTypeKind` values used by `LIR_CAST`: the storage slot type
in the IR type table plus, for narrow integer targets, the narrow kind whose
range/wrapping semantics applies. -/
def castKindInfo : Nat → Option (Ty × Option Lore.SemanticsExt.NarrowKind)
  | 2 => some (.i32, some .i8)    -- LANG_TYPE_I8 (stored in i32)
  | 3 => some (.i32, some .i16)   -- LANG_TYPE_I16 (stored in i32)
  | 4 => some (.i32, none)        -- LANG_TYPE_I32
  | 5 => some (.i64, none)        -- LANG_TYPE_I64
  | 6 => some (.u32, some .u8)    -- LANG_TYPE_U8 (stored in u32)
  | 7 => some (.u32, some .u16)   -- LANG_TYPE_U16 (stored in u32)
  | 8 => some (.u32, none)        -- LANG_TYPE_U32
  | 9 => some (.u64, none)        -- LANG_TYPE_U64
  | 10 => some (.i64, none)       -- LANG_TYPE_ISIZE
  | 11 => some (.u64, none)       -- LANG_TYPE_USIZE
  | _ => none

def castKindTy (k : Nat) : Option Ty := (castKindInfo k).map (·.1)

structure BuiltinSig where
  args : List Ty
  ret : Option Ty
  deriving Repr, Inhabited

/-- Signatures for all compiler builtin ids (`src/frontend/ast.c`).  `args`
is top-of-stack first.  Void results are represented by `none` and expanded in
the stack embedding. -/
def builtinSig : Nat → Option BuiltinSig
  | 0 => some { args := [.str], ret := none }                     -- print_str
  | 1 => some { args := [.i32], ret := none }                     -- print_i32
  | 2 => some { args := [.i64], ret := none }                     -- print_i64
  | 3 => some { args := [.u32], ret := none }                     -- print_u32
  | 4 => some { args := [.u64], ret := none }                     -- print_u64
  | 5 => some { args := [.bool], ret := none }                    -- print_bool
  | 6 => some { args := [], ret := none }                         -- print_nl
  | 7 => some { args := [.str], ret := none }                     -- eprint_str
  | 8 => some { args := [], ret := none }                         -- eprint_nl
  | 9 => some { args := [.bool], ret := none }                    -- assert
  | 10 => some { args := [.str], ret := some .u64 }              -- str_len
  | 11 => some { args := [.str, .str], ret := some .str }        -- str_concat
  | 12 => some { args := [], ret := some .i32 }                  -- os_args_count
  | 13 => some { args := [.i32], ret := some .str }              -- os_arg
  | 14 => some { args := [.str], ret := some .str }              -- os_env
  | 15 => some { args := [.str], ret := some .bool }             -- os_env_exists
  | 16 => some { args := [.i32], ret := none }                   -- os_exit
  | 17 => some { args := [], ret := some .str }                  -- os_cwd
  | 18 => some { args := [.str], ret := some .i32 }              -- os_chdir
  | 19 => some { args := [.str], ret := some .bool }             -- os_file_exists
  | 20 => some { args := [.str], ret := some .str }              -- os_file_read
  | 21 => some { args := [.str, .str], ret := some .i32 }        -- os_file_write
  | 22 => some { args := [.str], ret := some .i32 }              -- os_file_remove
  | 23 => some { args := [.str, .str], ret := some .i32 }        -- os_file_append
  | 24 => some { args := [.str], ret := some .i64 }              -- os_file_size
  | 25 => some { args := [.str, .str], ret := some .i32 }        -- os_file_copy
  | 26 => some { args := [.str], ret := some .i32 }              -- os_mkdir
  | 27 => some { args := [.str], ret := some .i32 }              -- os_rmdir
  | 28 => some { args := [.str, .str], ret := some .i32 }        -- os_rename
  | 29 => some { args := [.str], ret := some .bool }             -- os_dir_exists
  | 30 => some { args := [.str, .str], ret := some .i32 }        -- os_spawn
  | 31 => some { args := [.i32], ret := some .i32 }              -- os_wait
  | 32 => some { args := [], ret := some .i64 }                  -- os_wall_time_secs
  | 33 => some { args := [], ret := some .i64 }                  -- os_wall_time_ns
  | 34 => some { args := [.i32, .str], ret := some .i32 }        -- os_fd_open
  | 35 => some { args := [.i32, .i32], ret := some .str }        -- os_fd_read
  | 36 => some { args := [.str, .i32], ret := some .i64 }        -- os_fd_write
  | 37 => some { args := [.i64, .i32], ret := some .i64 }        -- os_fd_seek_set
  | 38 => some { args := [.i64, .i32], ret := some .i64 }        -- os_fd_seek_cur
  | 39 => some { args := [.i64, .i32], ret := some .i64 }        -- os_fd_seek_end
  | 40 => some { args := [.i32], ret := some .i32 }              -- os_fd_close
  | 41 => some { args := [.i32], ret := some .str }              -- os_fd_stat
  | 42 => some { args := [.str], ret := some .str }              -- os_stat
  | 43 => some { args := [.str], ret := some .str }              -- os_lstat
  | 44 => some { args := [.i64, .i32], ret := some .i32 }        -- os_fd_truncate
  | 45 => some { args := [.i64, .str], ret := some .i32 }        -- os_truncate
  | 46 => some { args := [.i32, .str], ret := some .i32 }        -- os_chmod
  | 47 => some { args := [.i32, .i32], ret := some .i32 }        -- os_fchmod
  | 48 => some { args := [.str, .str], ret := some .i32 }        -- os_symlink
  | 49 => some { args := [.str], ret := some .str }              -- os_readlink
  | 50 => some { args := [], ret := some .i64 }                  -- os_pipe
  | 51 => some { args := [.str], ret := some .str }              -- os_list_dir
  | 52 => some { args := [], ret := some .str }                  -- os_env_raw
  | 53 => some { args := [.str, .str], ret := some .i32 }        -- os_spawn_ex
  | 65 => some { args := [.bool], ret := none }                  -- contract check
  | _ => none

private def fnName (fn : Function) : String := fn.name.getD "<anonymous>"

private def decodeStringDesc (m : Module) (idx : Nat) : Except String Lore.SemanticsExt.StrDesc := do
  let s ← match m.strings[idx]? with
    | some s => pure s
    | none => throw s!"string index {idx} is outside the string table"
  let bytes ← match Lore.IrJson.decodeHex s.hex with
    | .ok b => pure b
    | .error e => throw s!"string {idx}: {e}"
  if s.len != bytes.length then
    throw s!"string {idx}: decoded byte length does not match declared length"
  pure ⟨bytes⟩

/-! ## Stack-prefix helpers -/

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

def instrStep (m : Module) (fn : Function) (resolve : Nat → Nat) (fnSize : Nat)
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
  | .pushF64 =>
      if ins.type != 6 then
        throw s!"function {fnName fn} instruction {pc}: push.f64 requires type f64 (index 6)"
      fallthrough (.f64 :: s) (.pushF64 (BitVec.ofNat 64 ins.f64Bits)) s
  | .pushStr =>
      if ins.type != 7 then
        throw s!"function {fnName fn} instruction {pc}: push.str requires type str (index 7)"
      let desc ← decodeStringDesc m ins.a
      fallthrough (.str :: s) (.pushStr desc) s
  | .loadLocal =>
      let loc ← match fn.locals[ins.a]? with
        | some l => pure l
        | none => throw s!"function {fnName fn} instruction {pc}: local index {ins.a} out of range"
      if ins.type != loc.type then
        throw s!"function {fnName fn} instruction {pc}: load.local type index {ins.type} does not match local {ins.a} type {loc.type}"
      let ty ← extTyOfIndex m loc.type
      fallthrough (ty :: s) (.loadLocal ins.a ty) s
  | .storeLocal =>
      let loc ← match fn.locals[ins.a]? with
        | some l => pure l
        | none => throw s!"function {fnName fn} instruction {pc}: local index {ins.a} out of range"
      if ins.type != loc.type then
        throw s!"function {fnName fn} instruction {pc}: store.local type index {ins.type} does not match local {ins.a} type {loc.type}"
      let ty ← extTyOfIndex m loc.type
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
      let ty ← extTyOfIndex m glb.type
      fallthrough (ty :: s) (.loadGlobal ins.a ty) s
  | .storeGlobal =>
      let glb ← match m.globals[ins.a]? with
        | some g => pure g
        | none => throw s!"function {fnName fn} instruction {pc}: global index {ins.a} out of range"
      if ins.type != glb.type then
        throw s!"function {fnName fn} instruction {pc}: store.global type index {ins.type} does not match global {ins.a} type {glb.type}"
      let ty ← extTyOfIndex m glb.type
      let tail ← match s with
        | t :: tail =>
            if t == ty then pure tail
            else throw s!"function {fnName fn} instruction {pc}: store.global expects {repr ty} on top, got {repr t}"
        | [] => throw s!"function {fnName fn} instruction {pc}: store.global stack underflow"
      fallthrough tail (.storeGlobal ins.a ty) s
  | .neg | .not | .bitnot =>
      let uop ← match unOpOf ins.op with
        | some u => pure u
        | none => throw s!"function {fnName fn} instruction {pc}: internal unary mapping error"
      let ty ← extTyOfIndex m ins.type
      let rty ← match Lore.SemanticsExt.unaryResult uop ty with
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
      let ty ← extTyOfIndex m ins.type
      let rty ← match Lore.SemanticsExt.binaryResult bop ty with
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
      let ty ← extTyOfIndex m ins.type
      let rty ← match Lore.SemanticsExt.cmpResult cop ty with
        | some r => pure r
        | none => throw s!"function {fnName fn} instruction {pc}: comparison {repr cop} undefined on {repr ty}"
      let tail ← match s with
        | t2 :: t1 :: tail =>
            if t2 == ty && t1 == ty then pure tail
            else throw s!"function {fnName fn} instruction {pc}: comparison expects {repr ty} twice on stack, got {repr t2}, {repr t1}"
        | _ => throw s!"function {fnName fn} instruction {pc}: comparison stack underflow (need two {repr ty})"
      fallthrough (rty :: tail) (.cmp cop ty) s
  | .strLen =>
      if ins.type != 4 then
        throw s!"function {fnName fn} instruction {pc}: str.len requires result type u32 (index 4)"
      let tail ← match s with
        | Lore.SemanticsExt.Ty.str :: tail => pure tail
        | _ => throw s!"function {fnName fn} instruction {pc}: str.len expects str on top, got stack {repr s}"
      fallthrough (.u32 :: tail) .strLen s
  | .strGet =>
      if ins.type != 4 then
        throw s!"function {fnName fn} instruction {pc}: str.get requires result type u32 (index 4)"
      let (idxTy, tail) ← match s with
        | idxTy :: Lore.SemanticsExt.Ty.str :: tail =>
            if idxTy.isInt then pure (idxTy, tail)
            else throw s!"function {fnName fn} instruction {pc}: str.get index type {repr idxTy} is not an integer type"
        | _ => throw s!"function {fnName fn} instruction {pc}: str.get expects index and str on stack, got stack {repr s}"
      fallthrough (.u32 :: tail) (.strGet idxTy) s
  | .cast =>
      if ins.b >= 512 then
        throw s!"function {fnName fn} instruction {pc}: cast source flags {ins.b} contain unsupported bits"
      let toTy ← extTyOfIndex m ins.type
      let fromTy ← match s with
        | t :: _ => pure t
        | [] => throw s!"function {fnName fn} instruction {pc}: cast stack underflow"
      let targetInfo ← match castKindInfo ins.a with
        | some info => pure info
        | none => throw s!"function {fnName fn} instruction {pc}: cast target kind {ins.a} is not a supported integer kind"
      if targetInfo.1 != toTy then
        throw s!"function {fnName fn} instruction {pc}: cast target kind {ins.a} disagrees with target type {repr toTy}"
      let sourceInfo ← match castKindInfo (ins.b % 256) with
        | some info => pure info
        | none => throw s!"function {fnName fn} instruction {pc}: cast source kind {ins.b % 256} is not a supported integer kind"
      if sourceInfo.1 != fromTy then
        throw s!"function {fnName fn} instruction {pc}: cast source kind {ins.b % 256} disagrees with stack type {repr fromTy}"
      let tail ← match s with
        | t :: tail =>
            if t == fromTy then pure tail
            else throw s!"function {fnName fn} instruction {pc}: cast expects {repr fromTy} on top, got {repr t}"
        | [] => throw s!"function {fnName fn} instruction {pc}: cast stack underflow"
      let checked := (ins.b &&& 0x100) == 0
      match targetInfo.2 with
      | some nk =>
          if Lore.SemanticsExt.narrowCastResult fromTy toTy nk != some toTy then
            throw s!"function {fnName fn} instruction {pc}: cast from {repr fromTy} to {repr toTy} is outside the extended narrow integer cast model"
          fallthrough (toTy :: tail) (.narrowCast fromTy toTy nk checked) s
      | none =>
          if Lore.SemanticsExt.castResult fromTy toTy != some toTy then
            throw s!"function {fnName fn} instruction {pc}: cast from {repr fromTy} to {repr toTy} is outside the extended integer cast model"
          fallthrough (toTy :: tail) (.cast fromTy toTy checked) s
  | .arrayNew =>
      let arrTy ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: array.new type index {ins.type} out of range"
      if arrTy.kind != .array then
        throw s!"function {fnName fn} instruction {pc}: array.new type index {ins.type} is not an array type"
      if arrTy.len < 0 then
        throw s!"function {fnName fn} instruction {pc}: array.new type has a negative length"
      let elemTy ← extTyOfIndex m arrTy.elem
      if ins.a != arrTy.len.toNat then
        throw s!"function {fnName fn} instruction {pc}: array.new count {ins.a} does not match array type length {arrTy.len}"
      if s.take ins.a != List.replicate ins.a elemTy then
        throw s!"function {fnName fn} instruction {pc}: array.new expects {ins.a} elements of {repr elemTy} on the stack"
      let tail := s.drop ins.a
      fallthrough (.array elemTy :: tail) (.arrayNew elemTy ins.a) s
  | .arrayGet =>
      let arrTy ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: array.get type index {ins.type} out of range"
      if arrTy.kind != .array then
        throw s!"function {fnName fn} instruction {pc}: array.get type index {ins.type} is not an array type"
      let elemTy ← extTyOfIndex m arrTy.elem
      let (idxTy, tail) ← match s with
        | idxTy :: Lore.SemanticsExt.Ty.array ty :: tail =>
            if ty == elemTy && idxTy.isInt then pure (idxTy, tail)
            else throw s!"function {fnName fn} instruction {pc}: array.get type/index mismatch (need {repr (Lore.SemanticsExt.Ty.array elemTy)} with integer index)"
        | _ => throw s!"function {fnName fn} instruction {pc}: array.get expects index and array on stack, got stack {repr s}"
      fallthrough (elemTy :: tail) (.arrayGet elemTy idxTy) s
  | .arraySet =>
      let arrTy ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: array.set type index {ins.type} out of range"
      if arrTy.kind != .array then
        throw s!"function {fnName fn} instruction {pc}: array.set type index {ins.type} is not an array type"
      let elemTy ← extTyOfIndex m arrTy.elem
      let (idxTy, tail) ← match s with
        | valTy :: idxTy :: Lore.SemanticsExt.Ty.array ty :: tail =>
            if ty == elemTy && valTy == elemTy && idxTy.isInt then pure (idxTy, tail)
            else throw s!"function {fnName fn} instruction {pc}: array.set expects element, integer index and {repr (Lore.SemanticsExt.Ty.array elemTy)} on the stack"
        | _ => throw s!"function {fnName fn} instruction {pc}: array.set stack shape mismatch (need element, index, array)"
      fallthrough (.array elemTy :: tail) (.arraySet elemTy idxTy) s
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
        | Lore.SemanticsExt.Ty.bool :: tail => pure tail
        | _ => throw s!"function {fnName fn} instruction {pc}: branch condition must be bool, got stack {repr s}"
      if pc + 1 >= fnSize then
        throw s!"function {fnName fn} instruction {pc}: branch falls off the end"
      let target := resolve ins.a
      let instr : SInstr := if ins.op == .jz then .jz target else .jnz target
      pure (#[instr], #[s], [(target, tail), (pc + 1, tail)])
  | .call =>
      let callee ← match m.functions[ins.a]? with
        | some f => pure f
        | none => throw s!"function {fnName fn} instruction {pc}: call target {ins.a} out of range"
      if callee.isExtern then
        throw s!"function {fnName fn} instruction {pc}: call to extern function {fnName callee} is outside the extended subset"
      if ins.b != callee.params.size then
        throw s!"function {fnName fn} instruction {pc}: call argument count {ins.b} != callee parameter count {callee.params.size}"
      if ins.type != callee.retType then
        throw s!"function {fnName fn} instruction {pc}: call result type {ins.type} != callee return type {callee.retType}"
      let paramTys ← callee.params.toList.mapM (extTyOfIndex m)
      let argTys := paramTys.reverse
      let tail ← match stripPrefix? argTys s with
        | some tail => pure tail
        | none => throw s!"function {fnName fn} instruction {pc}: call argument stack {repr s} does not match expected prefix {repr argTys} (top first)"
      if pc + 1 >= fnSize then
        throw s!"function {fnName fn} instruction {pc}: call falls off the end"
      if callee.retType == 0 then
        let before2 := Lore.SemanticsExt.Ty.bool :: tail
        pure (#[.call ins.a argTys .bool, .pop], #[s, before2], [(pc + 1, tail)])
      else
        let retTy ← extTyOfIndex m callee.retType
        pure (#[.call ins.a argTys retTy], #[s], [(pc + 1, retTy :: tail)])
  | .callBuiltin =>
      let sig ← match builtinSig ins.a with
        | some sig => pure sig
        | none =>
            throw s!"function {fnName fn} instruction {pc}: unsupported or unknown builtin id {ins.a}"
      if ins.b != sig.args.length then
        throw s!"function {fnName fn} instruction {pc}: builtin {ins.a} argument count {ins.b} != expected {sig.args.length}"
      let expectedRetIdx := match sig.ret with
        | none => 0
        | some ty => extPrimIndex ty
      if ins.type != expectedRetIdx then
        throw s!"function {fnName fn} instruction {pc}: builtin {ins.a} result type index {ins.type} != expected {expectedRetIdx}"
      let tail ← match stripPrefix? sig.args s with
        | some tail => pure tail
        | none => throw s!"function {fnName fn} instruction {pc}: builtin {ins.a} argument stack {repr s} does not match expected prefix {repr sig.args} (top first)"
      if pc + 1 >= fnSize then
        throw s!"function {fnName fn} instruction {pc}: builtin call falls off the end"
      match sig.ret with
      | none =>
          let before2 := Lore.SemanticsExt.Ty.bool :: tail
          pure (#[.callBuiltin ins.a sig.args .bool, .pop], #[s, before2], [(pc + 1, tail)])
      | some retTy =>
          pure (#[.callBuiltin ins.a sig.args retTy], #[s], [(pc + 1, retTy :: tail)])
  | .ret =>
      if ins.type != fn.retType then
        throw s!"function {fnName fn} instruction {pc}: ret type index {ins.type} != function return type {fn.retType}"
      if fn.retType == 0 then
        if s != [] then
          throw s!"function {fnName fn} instruction {pc}: void ret expects empty stack, got {repr s}"
        pure (#[.pushBool false, .ret], #[[], [.bool]], [])
      else
        let ty ← extTyOfIndex m fn.retType
        if s != [ty] then
          throw s!"function {fnName fn} instruction {pc}: ret expects stack {repr [ty]}, got {repr s}"
        pure (#[.ret], #[s], [])
  | other =>
      throw s!"function {fnName fn} instruction {pc}: opcode {repr other} is outside the extended stack-IR subset (strings/casts/f64/arrays + scalar core)"

/-! ## Static pre-scan of every instruction (including unreachable code) -/

def checkMeta (m : Module) (fn : Function) (labels : Array (Option Nat))
    (pc : Nat) (ins : Instr) : Except String Unit := do
  let requireType (idx : Nat) : Except String Ty := extTyOfIndex m idx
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
  | .pushF64 =>
      if ins.type != 6 then throw s!"function {fnName fn} instruction {pc}: push.f64 requires type index 6"
  | .pushStr =>
      if ins.type != 7 then throw s!"function {fnName fn} instruction {pc}: push.str requires type index 7"
      let _ ← decodeStringDesc m ins.a
      pure ()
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
      match Lore.SemanticsExt.unaryResult uop ty with
      | some _ => pure ()
      | none => throw s!"function {fnName fn} instruction {pc}: unary {repr uop} undefined on {repr ty}"
  | .add | .sub | .mul | .div | .mod | .bitand | .bitor | .bitxor | .shl | .shr =>
      let bop ← match binOpOf ins.op with
        | some b => pure b
        | none => throw s!"function {fnName fn} instruction {pc}: unsupported binary opcode"
      let ty ← requireType ins.type
      match Lore.SemanticsExt.binaryResult bop ty with
      | some _ => pure ()
      | none => throw s!"function {fnName fn} instruction {pc}: binary {repr bop} undefined on {repr ty}"
  | .eq | .ne | .lt | .le | .gt | .ge =>
      let cop ← match cmpOpOf ins.op with
        | some c => pure c
        | none => throw s!"function {fnName fn} instruction {pc}: unsupported comparison opcode"
      let ty ← requireType ins.type
      match Lore.SemanticsExt.cmpResult cop ty with
      | some _ => pure ()
      | none => throw s!"function {fnName fn} instruction {pc}: comparison {repr cop} undefined on {repr ty}"
  | .strLen =>
      if ins.type != 4 then throw s!"function {fnName fn} instruction {pc}: str.len requires result type index 4"
  | .strGet =>
      if ins.type != 4 then throw s!"function {fnName fn} instruction {pc}: str.get requires result type index 4"
  | .cast =>
      if ins.b >= 512 then
        throw s!"function {fnName fn} instruction {pc}: cast source flags {ins.b} contain unsupported bits"
      let toTy ← requireType ins.type
      match castKindInfo ins.a with
      | some targetInfo =>
          if targetInfo.1 != toTy then
            throw s!"function {fnName fn} instruction {pc}: cast target kind/type mismatch"
          match targetInfo.2 with
          | some nk =>
              if Lore.SemanticsExt.narrowCastResult targetInfo.1 toTy nk != some toTy then
                throw s!"function {fnName fn} instruction {pc}: cast target kind/type mismatch"
          | none =>
              if Lore.SemanticsExt.castResult targetInfo.1 toTy != some toTy then
                throw s!"function {fnName fn} instruction {pc}: cast target kind/type mismatch"
      | none =>
          throw s!"function {fnName fn} instruction {pc}: cast target kind {ins.a} is not a supported integer kind"
      match castKindInfo (ins.b % 256) with
      | some _ => pure ()
      | none =>
          throw s!"function {fnName fn} instruction {pc}: cast source kind {ins.b % 256} is not a supported integer kind"
  | .arrayNew =>
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: array.new type index {ins.type} out of range"
      if t.kind != .array then
        throw s!"function {fnName fn} instruction {pc}: array.new type is not an array"
      if t.len < 0 || ins.a != t.len.toNat then
        throw s!"function {fnName fn} instruction {pc}: array.new count does not match declared array length"
      let _ ← requireType t.elem
      pure ()
  | .arrayGet | .arraySet =>
      let t ← match m.types[ins.type]? with
        | some t => pure t
        | none => throw s!"function {fnName fn} instruction {pc}: array operation type index {ins.type} out of range"
      if t.kind != .array then
        throw s!"function {fnName fn} instruction {pc}: array operation type is not an array"
      let _ ← requireType t.elem
      pure ()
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
        throw s!"function {fnName fn} instruction {pc}: call to extern function {fnName callee} is outside the extended subset"
      if ins.b != callee.params.size then
        throw s!"function {fnName fn} instruction {pc}: call argument count {ins.b} != callee parameter count {callee.params.size}"
      if ins.type != callee.retType then
        throw s!"function {fnName fn} instruction {pc}: call result type {ins.type} != callee return type {callee.retType}"
      for pt in callee.params do
        let _ ← requireType pt
      if callee.retType != 0 then
        let _ ← requireType callee.retType
      pure ()
  | .callBuiltin =>
      let sig ← match builtinSig ins.a with
        | some sig => pure sig
        | none => throw s!"function {fnName fn} instruction {pc}: unsupported or unknown builtin id {ins.a}"
      if ins.b != sig.args.length then
        throw s!"function {fnName fn} instruction {pc}: builtin {ins.a} argument count mismatch"
      let expectedRetIdx := match sig.ret with
        | none => 0
        | some ty => extPrimIndex ty
      if ins.type != expectedRetIdx then
        throw s!"function {fnName fn} instruction {pc}: builtin {ins.a} result type index mismatch"
  | .ret =>
      if ins.type != fn.retType then
        throw s!"function {fnName fn} instruction {pc}: ret type {ins.type} != function return type {fn.retType}"
      if fn.retType != 0 then
        let _ ← requireType fn.retType
      pure ()
  | other =>
      throw s!"function {fnName fn} instruction {pc}: opcode {repr other} is outside the extended stack-IR subset"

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

def propagate (m : Module) (fn : Function) (labels : Array (Option Nat))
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
              match instrStep m fn (resolveOld labels) fn.instrs.size pc ins s with
              | .error e => .error e
              | .ok (_, _, edges) => do
                  let (stacks, queue) ← addEdges stacks rest edges
                  propagate m fn labels fuel stacks queue

def expandLen (ins : Instr) : Nat :=
  match ins.op with
  | .call | .callBuiltin | .ret =>
      if ins.type == 0 then 2 else 1
  | _ => 1

/-! ## Raw validated function and executable static checker -/

structure Raw where
  code : Array SInstr
  stackTypes : Array (List Ty)
  localTys : List Ty
  globalTys : List Ty
  retTy : Ty
  deriving Repr, Inhabited

def defaultVal : Ty → Val
  | .bool => .bool false
  | .i32 => .i32 0
  | .i64 => .i64 0
  | .u32 => .u32 0
  | .u64 => .u64 0
  | .f64 => .f64 0
  | .str => .str ⟨[]⟩
  | .array elemTy => .arr elemTy []

theorem defaultVal_valTy (ty : Ty) : Lore.SemanticsExt.valTy (defaultVal ty) = ty := by
  cases ty <;> rfl

theorem defaultVal_wellFormed (ty : Ty) :
    Lore.SemanticsExt.Val.WellFormed (defaultVal ty) := by
  cases ty with
  | bool => exact .bool false
  | i32 => exact .i32 0
  | i64 => exact .i64 0
  | u32 => exact .u32 0
  | u64 => exact .u64 0
  | f64 => exact .f64 0
  | str => exact .str ⟨[]⟩
  | array elemTy => exact .arr (Lore.SemanticsExt.ElemsWellFormed.nil elemTy)

/-- Type-safe deterministic default oracle used for abstract calls/builtins. -/
def defaultOracle (_f : Nat) (_argTys : List Ty) (retTy : Ty) (_args : List Val) : Val :=
  defaultVal retTy

theorem defaultOracle_safe (f : Nat) (argTys : List Ty) (retTy : Ty)
    (args : List Val) (_h : Lore.SemanticsExt.TypedVals args argTys) :
    Lore.SemanticsExt.valTy (defaultOracle f argTys retTy args) = retTy ∧
      Lore.SemanticsExt.Val.WellFormed (defaultOracle f argTys retTy args) :=
  ⟨defaultVal_valTy retTy, defaultVal_wellFormed retTy⟩

def Raw.toProgram (r : Raw) : Program :=
  { code := r.code
    stackTypes := r.stackTypes
    localTys := r.localTys
    globalTys := r.globalTys
    retTy := r.retTy
    callFn := defaultOracle
    builtinFn := defaultOracle }

def checkInstrBool (r : Raw) (pc : Nat) (instr : SInstr) (s : List Ty) : Bool :=
  let nextAt (st : List Ty) : Bool :=
    decide (pc + 1 < r.code.size) && (r.stackTypes[pc + 1]? == some st)
  let targetAt (target : Nat) (st : List Ty) : Bool :=
    decide (target < r.code.size) && (r.stackTypes[target]? == some st)
  match instr with
  | .nop => nextAt s
  | .label _ => nextAt s
  | .pushBool _ => nextAt (.bool :: s)
  | .pushI32 _ => nextAt (.i32 :: s)
  | .pushI64 _ => nextAt (.i64 :: s)
  | .pushU32 _ => nextAt (.u32 :: s)
  | .pushU64 _ => nextAt (.u64 :: s)
  | .pushF64 _ => nextAt (.f64 :: s)
  | .pushStr _ => nextAt (.str :: s)
  | .loadLocal idx ty =>
      (r.localTys[idx]? == some ty) && nextAt (ty :: s)
  | .storeLocal idx ty =>
      match s with
      | t :: tail => (t == ty) && (r.localTys[idx]? == some ty) && nextAt tail
      | [] => false
  | .loadGlobal idx ty =>
      (r.globalTys[idx]? == some ty) && nextAt (ty :: s)
  | .storeGlobal idx ty =>
      match s with
      | t :: tail => (t == ty) && (r.globalTys[idx]? == some ty) && nextAt tail
      | [] => false
  | .unary op ty =>
      match s with
      | t :: tail =>
          (t == ty) &&
            (match Lore.SemanticsExt.unaryResult op ty with
             | some rty => nextAt (rty :: tail)
             | none => false)
      | [] => false
  | .binary op ty =>
      match s with
      | t2 :: t1 :: tail =>
          (t2 == ty) && (t1 == ty) &&
            (match Lore.SemanticsExt.binaryResult op ty with
             | some rty => nextAt (rty :: tail)
             | none => false)
      | _ => false
  | .cmp op ty =>
      match s with
      | t2 :: t1 :: tail =>
          (t2 == ty) && (t1 == ty) &&
            (match Lore.SemanticsExt.cmpResult op ty with
             | some rty => nextAt (rty :: tail)
             | none => false)
      | _ => false
  | .strLen =>
      match s with
      | Lore.SemanticsExt.Ty.str :: tail => nextAt (.u32 :: tail)
      | _ => false
  | .strGet idxTy =>
      match s with
      | t :: strTy :: tail =>
          (t == idxTy) && (strTy == .str) && idxTy.isInt &&
            nextAt (.u32 :: tail)
      | _ => false
  | .cast fromTy toTy _checked =>
      match s with
      | t :: tail =>
          (t == fromTy) &&
            (Lore.SemanticsExt.castResult fromTy toTy == some toTy) &&
            nextAt (toTy :: tail)
      | [] => false
  | .narrowCast fromTy toTy nk _checked =>
      match s with
      | t :: tail =>
          (t == fromTy) &&
            (Lore.SemanticsExt.narrowCastResult fromTy toTy nk == some toTy) &&
            nextAt (toTy :: tail)
      | [] => false
  | .arrayNew elemTy len =>
      (s.take len == List.replicate len elemTy) &&
        nextAt (.array elemTy :: s.drop len)
  | .arrayLen elemTy =>
      match s with
      | Lore.SemanticsExt.Ty.array t :: tail =>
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
      | Lore.SemanticsExt.Ty.bool :: tail => targetAt target tail && nextAt tail
      | _ => false
  | .jnz target =>
      match s with
      | Lore.SemanticsExt.Ty.bool :: tail => targetAt target tail && nextAt tail
      | _ => false
  | .call _ argTys retTy =>
      match stripPrefix? argTys s with
      | some tail => nextAt (retTy :: tail)
      | none => false
  | .callBuiltin _ argTys retTy =>
      match stripPrefix? argTys s with
      | some tail => nextAt (retTy :: tail)
      | none => false
  | .ret => s == [r.retTy]

theorem checkInstrBool_sound {r : Raw} {pc : Nat} {instr : SInstr} {s : List Ty}
    (h : checkInstrBool r pc instr s = true) :
    Lore.SemanticsExt.InstrTyped r.toProgram pc instr s := by
  cases instr with
  | nop =>
      simp only [checkInstrBool] at h
      simp only [Lore.SemanticsExt.InstrTyped]
      unfold Lore.SemanticsExt.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | label id =>
      simp only [checkInstrBool] at h
      simp only [Lore.SemanticsExt.InstrTyped]
      unfold Lore.SemanticsExt.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushBool b =>
      simp only [checkInstrBool] at h
      simp only [Lore.SemanticsExt.InstrTyped]
      unfold Lore.SemanticsExt.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushI32 v =>
      simp only [checkInstrBool] at h
      simp only [Lore.SemanticsExt.InstrTyped]
      unfold Lore.SemanticsExt.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushI64 v =>
      simp only [checkInstrBool] at h
      simp only [Lore.SemanticsExt.InstrTyped]
      unfold Lore.SemanticsExt.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushU32 v =>
      simp only [checkInstrBool] at h
      simp only [Lore.SemanticsExt.InstrTyped]
      unfold Lore.SemanticsExt.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushU64 v =>
      simp only [checkInstrBool] at h
      simp only [Lore.SemanticsExt.InstrTyped]
      unfold Lore.SemanticsExt.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushF64 bits =>
      simp only [checkInstrBool] at h
      simp only [Lore.SemanticsExt.InstrTyped]
      unfold Lore.SemanticsExt.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | pushStr str =>
      simp only [checkInstrBool] at h
      simp only [Lore.SemanticsExt.InstrTyped]
      unfold Lore.SemanticsExt.NextAt
      simp only [Raw.toProgram]
      simpa [Bool.and_eq_true] using h
  | loadLocal idx ty =>
      simp only [checkInstrBool, Bool.and_eq_true] at h
      rcases h with ⟨hloc, hnext⟩
      simp only [Lore.SemanticsExt.InstrTyped]
      unfold Lore.SemanticsExt.NextAt
      simp only [Raw.toProgram]
      have hloc' : r.localTys[idx]? = some ty := by simpa using hloc
      have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (ty :: s) := by
        simp [Bool.and_eq_true] at hnext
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
            simp [Bool.and_eq_true] at hnext
            exact hnext
          simp only [Lore.SemanticsExt.InstrTyped]
          unfold Lore.SemanticsExt.NextAt
          simp only [Raw.toProgram]
          refine ⟨tail, ?_, hloc', hnext'⟩
          simp [hteq]
  | loadGlobal idx ty =>
      simp only [checkInstrBool, Bool.and_eq_true] at h
      rcases h with ⟨hglb, hnext⟩
      have hglb' : r.globalTys[idx]? = some ty := by simpa using hglb
      have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (ty :: s) := by
        simp [Bool.and_eq_true] at hnext
        exact hnext
      simp only [Lore.SemanticsExt.InstrTyped]
      unfold Lore.SemanticsExt.NextAt
      simp only [Raw.toProgram]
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
            simp [Bool.and_eq_true] at hnext
            exact hnext
          simp only [Lore.SemanticsExt.InstrTyped]
          unfold Lore.SemanticsExt.NextAt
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
          have hres' : ∃ rty, Lore.SemanticsExt.unaryResult op ty = some rty ∧
              pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
            split at hres
            · rename_i rty hr
              have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                simp [Bool.and_eq_true] at hres
                exact hres
              exact ⟨rty, hr, hn⟩
            · simp at hres
          rcases hres' with ⟨rty, hr, hn⟩
          simp only [Lore.SemanticsExt.InstrTyped]
          unfold Lore.SemanticsExt.NextAt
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
              have hres' : ∃ rty, Lore.SemanticsExt.binaryResult op ty = some rty ∧
                  pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                split at hres
                · rename_i rty hr
                  have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                    simp [Bool.and_eq_true] at hres
                    exact hres
                  exact ⟨rty, hr, hn⟩
                · simp at hres
              rcases hres' with ⟨rty, hr, hn⟩
              simp only [Lore.SemanticsExt.InstrTyped]
              unfold Lore.SemanticsExt.NextAt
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
              have hres' : ∃ rty, Lore.SemanticsExt.cmpResult op ty = some rty ∧
                  pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                split at hres
                · rename_i rty hr
                  have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (rty :: tail) := by
                    simp [Bool.and_eq_true] at hres
                    exact hres
                  exact ⟨rty, hr, hn⟩
                · simp at hres
              rcases hres' with ⟨rty, hr, hn⟩
              simp only [Lore.SemanticsExt.InstrTyped]
              unfold Lore.SemanticsExt.NextAt
              simp only [Raw.toProgram]
              refine ⟨tail, rty, ?_, hr, hn⟩
              simp [h2, h1]
  | strLen =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          cases t with
          | str =>
              have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (Lore.SemanticsExt.Ty.u32 :: tail) := by
                simp [Bool.and_eq_true] at h
                exact h
              simp only [Lore.SemanticsExt.InstrTyped]
              unfold Lore.SemanticsExt.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, hn⟩
          | bool | i32 | i64 | u32 | u64 | f64 | array _ => simp at h
  | strGet idxTy =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t rest =>
          cases rest with
          | nil => simp at h
          | cons strTy tail =>
              simp only [Bool.and_eq_true] at h
              rcases h with ⟨⟨⟨ht, hstr⟩, hint⟩, hnext⟩
              have hteq : t = idxTy := by simpa using ht
              have hstreq : strTy = .str := by simpa using hstr
              have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (.u32 :: tail) := by
                simp [Bool.and_eq_true] at hnext
                exact hnext
              simp only [Lore.SemanticsExt.InstrTyped]
              unfold Lore.SemanticsExt.NextAt
              simp only [Raw.toProgram]
              refine ⟨tail, ?_, hint, hnext'⟩
              simp [hteq, hstreq]
  | cast fromTy toTy checked =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          simp only [Bool.and_eq_true] at h
          rcases h with ⟨⟨ht, hcast⟩, hnext⟩
          have hteq : t = fromTy := by simpa using ht
          have hcast' : Lore.SemanticsExt.castResult fromTy toTy = some toTy := by
            simpa using hcast
          have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (toTy :: tail) := by
            simp [Bool.and_eq_true] at hnext
            exact hnext
          simp only [Lore.SemanticsExt.InstrTyped]
          unfold Lore.SemanticsExt.NextAt
          simp only [Raw.toProgram]
          refine ⟨tail, ?_, hcast', hnext'⟩
          simp [hteq]
  | narrowCast fromTy toTy nk checked =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          simp only [Bool.and_eq_true] at h
          rcases h with ⟨⟨ht, hcast⟩, hnext⟩
          have hteq : t = fromTy := by simpa using ht
          have hcast' : Lore.SemanticsExt.narrowCastResult fromTy toTy nk = some toTy := by
            simpa using hcast
          have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (toTy :: tail) := by
            simp [Bool.and_eq_true] at hnext
            exact hnext
          simp only [Lore.SemanticsExt.InstrTyped]
          unfold Lore.SemanticsExt.NextAt
          simp only [Raw.toProgram]
          refine ⟨tail, ?_, hcast', hnext'⟩
          simp [hteq]
  | arrayNew elemTy len =>
      simp only [checkInstrBool, Bool.and_eq_true] at h
      rcases h with ⟨htake, hnext⟩
      have htake' : s.take len = List.replicate len elemTy := by simpa using htake
      have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (.array elemTy :: s.drop len) := by
        simp [Bool.and_eq_true] at hnext
        exact hnext
      simp only [Lore.SemanticsExt.InstrTyped]
      unfold Lore.SemanticsExt.NextAt
      simp only [Raw.toProgram]
      refine ⟨s.drop len, ?_, hnext'⟩
      calc
        s = s.take len ++ s.drop len := (List.take_append_drop len s).symm
        _ = List.replicate len elemTy ++ s.drop len := by rw [htake']
  | arrayLen elemTy =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          cases t with
          | array other =>
              simp only [Bool.and_eq_true] at h
              rcases h with ⟨hty, hnext⟩
              have hty' : other = elemTy := by simpa using hty
              subst hty'
              have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (.u64 :: tail) := by
                simp [Bool.and_eq_true] at hnext
                exact hnext
              simp only [Lore.SemanticsExt.InstrTyped]
              unfold Lore.SemanticsExt.NextAt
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
              have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (elemTy :: tail) := by
                simp [Bool.and_eq_true] at hnext
                exact hnext
              simp only [Lore.SemanticsExt.InstrTyped]
              unfold Lore.SemanticsExt.NextAt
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
                  have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (.array elemTy :: tail) := by
                    simp [Bool.and_eq_true] at hnext
                    exact hnext
                  simp only [Lore.SemanticsExt.InstrTyped]
                  unfold Lore.SemanticsExt.NextAt
                  simp only [Raw.toProgram]
                  refine ⟨tail, ?_, hint, hnext'⟩
                  simp [hval', hidx', harr']
  | dup =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          simp only [Lore.SemanticsExt.InstrTyped]
          unfold Lore.SemanticsExt.NextAt
          simp only [Raw.toProgram]
          have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (t :: t :: tail) := by
            simp [Bool.and_eq_true] at h
            exact h
          exact ⟨t, tail, rfl, hn⟩
  | pop =>
      simp only [checkInstrBool] at h
      cases s with
      | nil => simp at h
      | cons t tail =>
          simp only [Lore.SemanticsExt.InstrTyped]
          unfold Lore.SemanticsExt.NextAt
          simp only [Raw.toProgram]
          have hn : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some tail := by
            simp [Bool.and_eq_true] at h
            exact h
          exact ⟨t, tail, rfl, hn⟩
  | jmp target =>
      simp only [checkInstrBool] at h
      simp only [Lore.SemanticsExt.InstrTyped]
      unfold Lore.SemanticsExt.TargetAt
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
                simp [Bool.and_eq_true] at htgt
                exact htgt
              have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some tail := by
                simp [Bool.and_eq_true] at hnext
                exact hnext
              simp only [Lore.SemanticsExt.InstrTyped]
              unfold Lore.SemanticsExt.TargetAt Lore.SemanticsExt.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, htgt', hnext'⟩
          | i32 | i64 | u32 | u64 | f64 | str | array _ => simp at h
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
                simp [Bool.and_eq_true] at htgt
                exact htgt
              have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some tail := by
                simp [Bool.and_eq_true] at hnext
                exact hnext
              simp only [Lore.SemanticsExt.InstrTyped]
              unfold Lore.SemanticsExt.TargetAt Lore.SemanticsExt.NextAt
              simp only [Raw.toProgram]
              exact ⟨tail, rfl, htgt', hnext'⟩
          | i32 | i64 | u32 | u64 | f64 | str | array _ => simp at h
  | call f argTys retTy =>
      simp only [checkInstrBool] at h
      cases hsp : stripPrefix? argTys s with
      | none => rw [hsp] at h; simp at h
      | some tail =>
          rw [hsp] at h
          have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (retTy :: tail) := by
            simp [Bool.and_eq_true] at h
            exact h
          have hsp' : s = argTys ++ tail := stripPrefix?_some hsp
          simp only [Lore.SemanticsExt.InstrTyped]
          unfold Lore.SemanticsExt.NextAt
          simp only [Raw.toProgram]
          exact ⟨tail, hsp', hnext'⟩
  | callBuiltin f argTys retTy =>
      simp only [checkInstrBool] at h
      cases hsp : stripPrefix? argTys s with
      | none => rw [hsp] at h; simp at h
      | some tail =>
          rw [hsp] at h
          have hnext' : pc + 1 < r.code.size ∧ r.stackTypes[pc + 1]? = some (retTy :: tail) := by
            simp [Bool.and_eq_true] at h
            exact h
          have hsp' : s = argTys ++ tail := stripPrefix?_some hsp
          simp only [Lore.SemanticsExt.InstrTyped]
          unfold Lore.SemanticsExt.NextAt
          simp only [Raw.toProgram]
          exact ⟨tail, hsp', hnext'⟩
  | ret =>
      simp only [checkInstrBool] at h
      have hs : s = [r.retTy] := by simpa using h
      simp only [Lore.SemanticsExt.InstrTyped]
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
  refine ⟨?_, ?_, ?_, ?_⟩
  · simpa [Raw.toProgram] using hsize'
  · intro pc instr s hpc hcode hsty
    have hcheck := allBelow_sound (n := r.code.size) hall pc hpc
    have hcode' : r.code[pc]? = some instr := by simpa [Raw.toProgram] using hcode
    have hsty' : r.stackTypes[pc]? = some s := by simpa [Raw.toProgram] using hsty
    simp only [hcode', hsty'] at hcheck
    exact checkInstrBool_sound hcheck
  · intro f argTys retTy args hargs
    exact defaultOracle_safe f argTys retTy args hargs
  · intro f argTys retTy args hargs
    exact defaultOracle_safe f argTys retTy args hargs

/-! ## Module/function validation -/

def checkModuleShape (m : Module) : Except String Unit := do
  if m.types.size < 8 then
    throw "module type table is missing primitive entries"
  for i in [:m.types.size] do
    let t := m.types[i]!
    if t.kind != .void then
      let _ ← extTyOfIndex m i
  for g in m.globals do
    let _ ← extTyOfIndex m g.type
  for fn in m.functions do
    if fn.isExtern then
      throw s!"function {fnName fn}: extern functions are outside the extended subset"
    if fn.instrs.size == 0 then
      throw s!"function {fnName fn}: empty function body"
    if fn.retType != 0 then
      let _ ← extTyOfIndex m fn.retType
    for pt in fn.params do
      let _ ← extTyOfIndex m pt
    for loc in fn.locals do
      let _ ← extTyOfIndex m loc.type

def validateFunctionCore (m : Module) (fnIdx : Nat) : Except String Raw := do
  checkModuleShape m
  let fn ← match m.functions[fnIdx]? with
    | some fn => pure fn
    | none => throw s!"function index {fnIdx} is outside the module function table"
  let labels ← buildLabels fn
  for pc in [:fn.instrs.size] do
    checkMeta m fn labels pc fn.instrs[pc]!
  let n := fn.instrs.size
  let stacks0 : Array (Option (List Ty)) := Array.mkArray n none
  let (stacks0, queue0) ← addEdge stacks0 [] 0 []
  let stacks ← propagate m fn labels (n + 1) stacks0 queue0
  let localTys ← fn.locals.toList.mapM (fun l => extTyOfIndex m l.type)
  let globalTys ← m.globals.toList.mapM (fun g => extTyOfIndex m g.type)
  let retTy ← if fn.retType == 0 then pure Lore.SemanticsExt.Ty.bool else extTyOfIndex m fn.retType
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
        match instrStep m fn resolveNew n pc fn.instrs[pc]! s with
        | .error e => throw e
        | .ok (emitted, before, _) =>
            code := code ++ emitted
            stackTypes := stackTypes ++ before
  let stackTypesFinal := stackTypes.push []
  pure {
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
        .error s!"function index {fnIdx}: constructed extended semantics program failed static stack/type check (invalid CFG or stack discipline)"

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

/-! ## Derived safety corollaries from `SafetyExtended.lean` -/

theorem validateModule_progress {m : Module} {p : Program}
    (h : validateModule m = .ok p)
    {pc : Nat} {stack locals globals : List Val}
    (hs : Lore.SemanticsExt.State.WellTyped p
      (.running pc stack locals globals)) :
    ∃ st', p.step (.running pc stack locals globals) = some st' :=
  Lore.SemanticsExt.progress (validateModule_sound h) hs
    ⟨pc, stack, locals, globals, rfl⟩

theorem validateModule_preservation {m : Module} {p : Program}
    (h : validateModule m = .ok p)
    {st st' : State}
    (hs : Lore.SemanticsExt.State.WellTyped p st)
    (hstep : p.step st = some st') :
    Lore.SemanticsExt.State.WellTyped p st' :=
  Lore.SemanticsExt.preservation (validateModule_sound h) hs hstep

private def rejectsBadInput (input : String) : Bool :=
  match validateSource input with
  | .error _ => true
  | .ok _ => false

#guard rejectsBadInput "{"
#guard rejectsBadInput "{\"schema\":\"lore-ir\",\"version\":2}"

end Lore.ValidateExtended
