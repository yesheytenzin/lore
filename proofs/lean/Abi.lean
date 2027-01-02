import Std

namespace Lore.Backend.Abi

def u64Max : Nat := 18446744073709551615

def checkedAdd (a b : Nat) : Option Nat :=
  if a + b <= u64Max then some (a + b) else none

def checkedMul (a b : Nat) : Option Nat :=
  if a * b <= u64Max then some (a * b) else none

def alignUp (value alignment : Nat) : Option Nat :=
  if alignment <= 1 then
    some value
  else
    let rem := value % alignment
    if rem == 0 then some value else checkedAdd value (alignment - rem)

inductive LeafKind where
  | integer
  | f64
  deriving DecidableEq, Repr

structure Guard where
  tagOffset : Nat
  variant : Nat
  deriving DecidableEq, Repr

structure Leaf where
  offset : Nat
  width : Nat
  kind : LeafKind
  guards : List Guard
  deriving DecidableEq, Repr

structure Field where
  size : Nat
  alignment : Nat
  leaves : List Leaf
  deriving DecidableEq, Repr, Inhabited

def scalar (size alignment : Nat) (kind : LeafKind) : Field :=
  { size := size, alignment := alignment,
    leaves := [{ offset := 0, width := size, kind := kind, guards := [] }] }

def boolField : Field := scalar 1 1 .integer
def i32Field : Field := scalar 4 4 .integer
def u32Field : Field := scalar 4 4 .integer
def i64Field : Field := scalar 8 8 .integer
def u64Field : Field := scalar 8 8 .integer
def f64Field : Field := scalar 8 8 .f64

def strField : Field :=
  { size := 16, alignment := 8,
    leaves :=
      [ { offset := 0, width := 8, kind := .integer, guards := [] }
      , { offset := 8, width := 8, kind := .integer, guards := [] } ] }

def shiftLeaf (delta : Nat) (leaf : Leaf) : Option Leaf := do
  let offset ← checkedAdd leaf.offset delta
  let guards ← leaf.guards.mapM fun guard => do
    let tagOffset ← checkedAdd guard.tagOffset delta
    pure { guard with tagOffset := tagOffset }
  pure { leaf with offset := offset, guards := guards }

def shiftLeaves (delta : Nat) (leaves : List Leaf) : Option (List Leaf) :=
  leaves.mapM (shiftLeaf delta)

def addGuard (guard : Guard) (leaves : List Leaf) : List Leaf :=
  leaves.map fun leaf => { leaf with guards := guard :: leaf.guards }

def recordField (fields : List Field) : Option Field := do
  let (endOffset, maxAlignment, leaves) ←
    fields.foldlM (fun (state : Nat × Nat × List Leaf) field => do
      let (offset, alignment, priorLeaves) := state
      let aligned ← alignUp offset field.alignment
      let placed ← shiftLeaves aligned field.leaves
      let nextOffset ← checkedAdd aligned field.size
      pure (nextOffset, max alignment field.alignment, priorLeaves ++ placed))
      (0, 1, [])
  let size ← alignUp endOffset maxAlignment
  pure { size := if fields.isEmpty then 1 else size,
         alignment := maxAlignment, leaves := leaves }

def arrayField (count : Nat) (element : Field) : Option Field := do
  let stride ← alignUp element.size element.alignment
  let size ← checkedMul count stride
  let leaves ← (List.range count).foldlM (fun prior index => do
    let base ← checkedMul index stride
    let placed ← shiftLeaves base element.leaves
    pure (prior ++ placed)) []
  pure { size := size, alignment := element.alignment, leaves := leaves }

def variantField (payload : List Field) : Option Field :=
  if payload.isEmpty then
    some { size := 1, alignment := 1, leaves := [] }
  else
    recordField payload

def enumField (variants : List (List Field)) : Option Field := do
  let initialOffset := if variants.isEmpty then 5 else 4
  let (endOffset, maxAlignment, payloadLeaves) ←
    (List.range variants.length).foldlM
      (fun (state : Nat × Nat × List Leaf) index => do
        let payload ← variantField (variants[index]!)
        let (offset, alignment, priorLeaves) := state
        let aligned ← alignUp offset payload.alignment
        let placed ← shiftLeaves aligned payload.leaves
        let nextOffset ← checkedAdd aligned payload.size
        let guarded := addGuard { tagOffset := 0, variant := index } placed
        pure (nextOffset, max alignment payload.alignment,
              priorLeaves ++ guarded))
      (initialOffset, 4, [])
  let size ← alignUp endOffset maxAlignment
  pure { size := size, alignment := maxAlignment,
         leaves :=
           { offset := 0, width := 4, kind := .integer, guards := [] }
             :: payloadLeaves }

inductive X64Mode where
  | registers
  | memory
  deriving DecidableEq, Repr

inductive Eightbyte where
  | none
  | sse
  | integer
  deriving DecidableEq, Repr

def mergeEightbyte (left right : Eightbyte) : Eightbyte :=
  match left, right with
  | .none, other => other
  | other, .none => other
  | .integer, _ => .integer
  | _, .integer => .integer
  | .sse, .sse => .sse

def effectiveSize (field : Field) : Nat :=
  if field.size == 0 then 1 else field.size

def x64Mode (field : Field) : X64Mode :=
  if effectiveSize field <= 16 then .registers else .memory

def leafTouchesEightbyte (index : Nat) (leaf : Leaf) : Bool :=
  leaf.offset / 8 <= index &&
    index <= (leaf.offset + leaf.width - 1) / 8

def eightbyteClass (field : Field) (index : Nat) : Eightbyte :=
  let found := field.leaves.filter (leafTouchesEightbyte index)
  if found.isEmpty then
    .integer
  else
    found.foldl (fun current leaf =>
      mergeEightbyte current
        (if leaf.kind == .f64 then .sse else .integer)) .none

def x64Eightbytes (field : Field) : List Eightbyte :=
  if x64Mode field == .memory then
    []
  else
    (List.range ((effectiveSize field + 7) / 8)).map
      (eightbyteClass field)

inductive ArmMode where
  | hfa
  | registers
  | indirect
  deriving DecidableEq, Repr

def isHfa (field : Field) : Bool :=
  let count := field.leaves.length
  1 <= count && count <= 4 &&
    effectiveSize field == 8 * count &&
    field.leaves.all (fun leaf => leaf.kind == .f64)

def armMode (field : Field) : ArmMode :=
  if isHfa field then .hfa
  else if effectiveSize field <= 16 then .registers
  else .indirect

def guardsActive (tagAt : Nat → Nat) (leaf : Leaf) : Bool :=
  leaf.guards.all (fun guard => tagAt guard.tagOffset == guard.variant)

theorem checkedAdd_result_bounded {a b result : Nat}
    (h : checkedAdd a b = some result) :
    result = a + b ∧ result <= u64Max := by
  simp only [checkedAdd] at h
  split at h <;> simp_all

theorem checkedMul_result_bounded {a b result : Nat}
    (h : checkedMul a b = some result) :
    result = a * b ∧ result <= u64Max := by
  simp only [checkedMul] at h
  split at h <;> simp_all

theorem x64_mode_boundary_16 :
    x64Mode { size := 16, alignment := 8, leaves := [] } = .registers := by
  decide

theorem x64_mode_boundary_17 :
    x64Mode { size := 17, alignment := 8, leaves := [] } = .memory := by
  decide

theorem arm_hfa_three_f64 :
    armMode (arrayField 3 f64Field).get! = .hfa := by
  decide

theorem arm_hfa_four_f64 :
    armMode (arrayField 4 f64Field).get! = .hfa := by
  decide

theorem arm_five_f64_is_indirect :
    armMode (arrayField 5 f64Field).get! = .indirect := by
  decide

theorem mixed_f64_and_integer_is_not_hfa :
    armMode (recordField [f64Field, i64Field]).get! = .registers := by
  decide

theorem nested_enum_inactive_guard_blocks_copy :
    ((enumField [[i32Field], [f64Field]]).bind
      fun field => field.leaves[2]?.map (guardsActive (fun _ => 0))) =
        some false := by
  decide

end Lore.Backend.Abi
