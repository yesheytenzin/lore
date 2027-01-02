/-!
# Executable runtime/ABI contract model for `librt`

This module models the core observable contracts of the Lore shared runtime
(`src/runtime/librt.h`, `librt_x64.S`, `librt_arm64.S`):

* registered trap codes `R0001`..`R0008`, their code strings, default messages,
  trap/fatal exit statuses, assertions, and deterministic output lines;
* checked signed/unsigned arithmetic helpers with explicit `R0002`/`R0003`
  trap outcomes and fail-closed bounds checks (`R0001`);
* string descriptors (`data`, `len`), checked byte reads, length, concat
  overflow/OOM rejection, checked and clamped slices, byte equality, and
  lexicographic compare;
* array/aggregate byte-copy bounds, element-count/byte-size overflow checks,
  and fail-closed copy results;
* allocator capacity/alignment/size-class arithmetic (`16`-byte alignment,
  `4096`-byte small-block limit, `256` small classes, `512`-byte cache limit,
  `32` cache classes), allocation range checks, and heap-stats request checks;
* handle-table token encoding/decoding/bounds for the v6 31-bit generation and
  20-bit slot layout (base 4096 slots, max 1048576 slots), plus generation
  lookup/reuse checks;
* x86-64 System V AMD64 and AArch64 AAPCS64 register/syscall conventions used
  by the two assembly runtimes, including `LangStr` register/offset layout and
  raw Linux syscall return decoding.

The model is executable and deterministic and is proved in
`RuntimeAbiSafety.lean`.

## Honest scope

These are machine-checked proofs about this executable model, not a refinement
proof of the assembly files.  In particular the model does not model machine
registers, instruction encodings, memory aliasing, concurrency/locks, the
kernel, or every allocator/bookkeeping detail of the assembly implementations;
it captures the ABI arithmetic, bounds, trap mappings, encoding layout, and
register-assignment contracts that callers depend on.  String slicing is not a
`librt` symbol; the checked slice models the fail-closed bounds contract and
the clamped slice models `stdlib/text.lore`'s documented clamping behavior.
-/

namespace Lore.RuntimeAbi

/-! ## Constants shared with `librt.h` / the assembly implementations -/

def maxU64 : Nat := 2 ^ 64 - 1
def maxU32 : Nat := 2 ^ 32 - 1
def maxI32 : Int := 2 ^ 31 - 1
def minI32 : Int := -(2 ^ 31)
def maxI64 : Int := 2 ^ 63 - 1
def minI64 : Int := -(2 ^ 63)

def trapExitCode : Nat := 101
def fatalExitCode : Nat := 1
def abiVersion : Nat := 6
def futexWakeOp : Nat := 1

def heapAlignment : Nat := 16
def heapHeaderBytes : Nat := 16
def heapMaxSmall : Nat := 4096
def heapSmallClasses : Nat := 256
def heapCacheMax : Nat := 512
def heapCacheClasses : Nat := 32
def heapStatsBytes : Nat := 80

def handleSlotBits : Nat := 12
def handleBaseSlots : Nat := 4096
def handleMaxSlots : Nat := 1048576
def handleGenBits : Nat := 31
def handleGenMod : Nat := 2 ^ 31
def handleExtShift : Nat := 43
def handleExt2Shift : Nat := 47

def errEINVAL : Int := -22
def errETIMEDOUT : Int := -110
def errECANCELED : Int := -125

/-! ## Trap codes, messages, exit status, and assertions -/

inductive TrapCode where
  | r0001
  | r0002
  | r0003
  | r0004
  | r0005
  | r0006
  | r0007
  | r0008
  deriving DecidableEq, BEq, Repr, Inhabited

/-- Registered trap code strings printed inside `[...]`. -/
def TrapCode.code : TrapCode → String
  | .r0001 => "R0001"
  | .r0002 => "R0002"
  | .r0003 => "R0003"
  | .r0004 => "R0004"
  | .r0005 => "R0005"
  | .r0006 => "R0006"
  | .r0007 => "R0007"
  | .r0008 => "R0008"

/-- Registered default messages (diagnostic names per `spec/diagnostics.md`). -/
def TrapCode.message : TrapCode → String
  | .r0001 => "index out of bounds"
  | .r0002 => "integer overflow"
  | .r0003 => "divide by zero"
  | .r0004 => "contract violation"
  | .r0005 => "null pointer dereference"
  | .r0006 => "concurrency_error"
  | .r0007 => "dangling view reference"
  | .r0008 => "mutation through read-only view"

/-- Every registered runtime trap exits with status 101. -/
def TrapCode.exitStatus : TrapCode → Nat
  | _ => trapExitCode

/-- Complete trap output line written to stderr before optional frame lines. -/
def TrapCode.trapLine (c : TrapCode) : String :=
  "lang: runtime error [" ++ c.code ++ "]: " ++ c.message ++ "\n"

def fatalLine (msg : String) : String :=
  "lang: runtime error: " ++ msg ++ "\n"

/-- All registered trap codes in deterministic order. -/
def TrapCode.all : List TrapCode :=
  [.r0001, .r0002, .r0003, .r0004, .r0005, .r0006, .r0007, .r0008]

/-- Generic fail-closed outcome for runtime-model operations. -/
inductive AbiResult (α : Type) where
  | ok (value : α)
  | trap (code : TrapCode)
  | fatal (msg : String)
  deriving Repr

instance [BEq α] : BEq (AbiResult α) where
  beq
    | .ok a, .ok b => a == b
    | .trap a, .trap b => a == b
    | .fatal a, .fatal b => a == b
    | _, _ => false

def AbiResult.isOk {α : Type} : AbiResult α → Bool
  | .ok _ => true
  | _ => false

def AbiResult.isTrap {α : Type} : AbiResult α → Bool
  | .trap _ => true
  | _ => false

def AbiResult.isFatal {α : Type} : AbiResult α → Bool
  | .fatal _ => true
  | _ => false

def AbiResult.exitStatus? {α : Type} : AbiResult α → Option Nat
  | .ok _ => none
  | .trap c => some c.exitStatus
  | .fatal _ => some fatalExitCode

/-- `lang_rt_assert`: true returns normally, false calls fatal with the
registered assertion message (exit 1). -/
def runtimeAssert (v : Bool) : AbiResult Unit :=
  if v then .ok () else .fatal "assertion failed"

/-- Direct `lang_rt_trap_bounds` / `_overflow` / `_divzero` stub mappings. -/
def trapBounds : AbiResult α := .trap .r0001
def trapOverflow : AbiResult α := .trap .r0002
def trapDivzero : AbiResult α := .trap .r0003

/-! ## Checked arithmetic and bounds helpers -/

def I32InRange (x : Int) : Prop := minI32 ≤ x ∧ x ≤ maxI32
def I64InRange (x : Int) : Prop := minI64 ≤ x ∧ x ≤ maxI64
def U32InRange (x : Nat) : Prop := x ≤ maxU32
def U64InRange (x : Nat) : Prop := x ≤ maxU64

def checkI32 (x : Int) : AbiResult Int :=
  if minI32 ≤ x ∧ x ≤ maxI32 then .ok x else .trap .r0002

def checkI64 (x : Int) : AbiResult Int :=
  if minI64 ≤ x ∧ x ≤ maxI64 then .ok x else .trap .r0002

def checkU32 (x : Nat) : AbiResult Nat :=
  if x ≤ maxU32 then .ok x else .trap .r0002

def checkU64 (x : Nat) : AbiResult Nat :=
  if x ≤ maxU64 then .ok x else .trap .r0002

def addI32 (a b : Int) : AbiResult Int := checkI32 (a + b)
def subI32 (a b : Int) : AbiResult Int := checkI32 (a - b)
def mulI32 (a b : Int) : AbiResult Int := checkI32 (a * b)
def negI32 (a : Int) : AbiResult Int := checkI32 (-a)

def addI64 (a b : Int) : AbiResult Int := checkI64 (a + b)
def subI64 (a b : Int) : AbiResult Int := checkI64 (a - b)
def mulI64 (a b : Int) : AbiResult Int := checkI64 (a * b)
def negI64 (a : Int) : AbiResult Int := checkI64 (-a)

def divI32 (a b : Int) : AbiResult Int :=
  if b = 0 then .trap .r0003
  else if a = minI32 ∧ b = -1 then .trap .r0002
  else checkI32 (a / b)

def modI32 (a b : Int) : AbiResult Int :=
  if b = 0 then .trap .r0003
  else if a = minI32 ∧ b = -1 then .trap .r0002
  else checkI32 (a % b)

def divI64 (a b : Int) : AbiResult Int :=
  if b = 0 then .trap .r0003
  else if a = minI64 ∧ b = -1 then .trap .r0002
  else checkI64 (a / b)

def modI64 (a b : Int) : AbiResult Int :=
  if b = 0 then .trap .r0003
  else if a = minI64 ∧ b = -1 then .trap .r0002
  else checkI64 (a % b)

def divU32 (a b : Nat) : AbiResult Nat :=
  if b = 0 then .trap .r0003 else checkU32 (a / b)

def modU32 (a b : Nat) : AbiResult Nat :=
  if b = 0 then .trap .r0003 else checkU32 (a % b)

def divU64 (a b : Nat) : AbiResult Nat :=
  if b = 0 then .trap .r0003 else checkU64 (a / b)

def modU64 (a b : Nat) : AbiResult Nat :=
  if b = 0 then .trap .r0003 else checkU64 (a % b)

/-- `lang_rt_bounds(index, len)`: succeeds exactly when `index < len`. -/
def boundsCheck (index len : Nat) : AbiResult Unit :=
  if index < len then .ok () else .trap .r0001

/-! ## Strings -/

/-- By-value `LangStr { const uint8_t *data; uint64_t len; }` abstraction. -/
structure StrDesc where
  data : List Nat
  len : Nat
  deriving DecidableEq, BEq, Repr, Inhabited

def StrDesc.WellFormed (s : StrDesc) : Prop :=
  s.len = s.data.length ∧ s.len ≤ maxU64

/-- Literal/build helper that keeps descriptor length consistent with data. -/
def strOfBytes (xs : List Nat) : StrDesc :=
  { data := xs, len := xs.length }

def strLen (s : StrDesc) : Nat := s.len

/-- Checked byte read; malformed descriptors also fail closed. -/
def strReadByte (s : StrDesc) (i : Nat) : AbiResult Nat :=
  if i < s.len then
    match s.data[i]? with
    | some b => .ok b
    | none => .trap .r0001
  else .trap .r0001

def listSlice (xs : List Nat) (start count : Nat) : List Nat :=
  (xs.drop start).take count

/-- Fail-closed checked slice: out-of-range spans trap `R0001`. -/
def strSliceChecked (s : StrDesc) (start count : Nat) : AbiResult StrDesc :=
  if start ≤ s.len ∧ count ≤ s.len - start then
    .ok { data := listSlice s.data start count, len := count }
  else .trap .r0001

/-- Clamping slice matching `stdlib/text.lore`'s documented `text::slice`
behavior (`start >= len` or `count == 0` yields empty, otherwise clamps to
available bytes; saturating arithmetic avoids length overflow). -/
def strSliceClamped (s : StrDesc) (start count : Nat) : StrDesc :=
  if s.len ≤ start ∨ count = 0 then strOfBytes []
  else if count ≤ s.len - start then
    { data := listSlice s.data start count, len := count }
  else
    { data := listSlice s.data start (s.len - start), len := s.len - start }

/-- Concatenation with explicit allocation-success flag so both the length
overflow fatal and allocation-failure fatal paths are modeled. -/
def strConcatModel (a b : StrDesc) (allocSucceeds : Bool) : AbiResult StrDesc :=
  if a.len + b.len > maxU64 then .fatal "string too large"
  else if !allocSucceeds then .fatal "out of memory"
  else .ok { data := a.data ++ b.data, len := a.len + b.len }

def strConcat (a b : StrDesc) : AbiResult StrDesc :=
  strConcatModel a b true

/-- Byte equality matching `lang_rt_str_eq` (1 equal, 0 not). -/
def strEqual (a b : StrDesc) : Bool := a.len == b.len && a.data == b.data

def strEqResult (a b : StrDesc) : Int := if strEqual a b then 1 else 0

/-- Lexicographic unsigned-byte comparison with shorter-prefix ordering. -/
def compareBytes : List Nat → List Nat → Int
  | [], [] => 0
  | [], _ :: _ => -1
  | _ :: _, [] => 1
  | x :: xs, y :: ys =>
      if x < y then -1
      else if y < x then 1
      else compareBytes xs ys

def strCompare (a b : StrDesc) : Int := compareBytes a.data b.data

def strCompareResult (a b : StrDesc) : AbiResult Int :=
  .ok (strCompare a b)

/-! ## Arrays and aggregate copy bounds -/

structure ArrayDesc where
  elemSize : Nat
  len : Nat
  deriving DecidableEq, BEq, Repr, Inhabited

abbrev copyRangeValid (dstLen srcLen dstOffset srcOffset size : Nat) : Prop :=
  dstLen ≤ maxU64 ∧ srcLen ≤ maxU64 ∧
  dstOffset ≤ dstLen ∧ size ≤ dstLen - dstOffset ∧
  srcOffset ≤ srcLen ∧ size ≤ srcLen - srcOffset ∧
  size ≤ maxU64

/-- Shared checked byte-copy range used by aggregate copies and raw memcpy. -/
def checkedCopyRange
    (dstLen srcLen dstOffset srcOffset size : Nat) : AbiResult Unit :=
  if copyRangeValid dstLen srcLen dstOffset srcOffset size then .ok ()
  else .trap .r0001

def aggregateCopy
    (dstLen srcLen dstOffset srcOffset size : Nat) : AbiResult Unit :=
  checkedCopyRange dstLen srcLen dstOffset srcOffset size

/-- Array copy checks element-size agreement, element ranges, array byte-size
no-overflow, and copied byte-size no-overflow. -/
def arrayCopy
    (dst src : ArrayDesc) (dstIndex srcIndex count : Nat) : AbiResult Unit :=
  if dst.elemSize = 0 ∨ dst.elemSize ≠ src.elemSize ∨
      dstIndex > dst.len ∨ count > dst.len - dstIndex ∨
      srcIndex > src.len ∨ count > src.len - srcIndex then
    .trap .r0001
  else if dst.len * dst.elemSize > maxU64 ∨
          src.len * src.elemSize > maxU64 ∨
          count * dst.elemSize > maxU64 then
    .trap .r0002
  else .ok ()

/-- Actual byte-list copy with bounds checks, used for concrete copy checks. -/
def copyBytes
    (dst src : List Nat) (dstOffset srcOffset count : Nat) : AbiResult (List Nat) :=
  if dstOffset ≤ dst.length ∧ count ≤ dst.length - dstOffset ∧
      srcOffset ≤ src.length ∧ count ≤ src.length - srcOffset ∧
      count ≤ maxU64 then
    let part := (src.drop srcOffset).take count
    .ok (dst.take dstOffset ++ part ++ dst.drop (dstOffset + count))
  else .trap .r0001

/-! ## Allocator and handle-table arithmetic -/

inductive AllocOutcome where
  | ok (capacity : Nat)
  | null
  deriving DecidableEq, BEq, Repr

/-- Align a requested size to a 16-byte capacity; `size == 0` gets 16 bytes.
The result also requires room for the 16-byte block header without u64 wrap. -/
def alignUp16 (size : Nat) : Option Nat :=
  if size = 0 then some 16
  else if size % 16 = 0 then
    if size > maxU64 - heapHeaderBytes then none else some size
  else
    let cap := size + (16 - size % 16)
    if cap > maxU64 - heapHeaderBytes then none else some cap

def allocCapacity (size : Nat) : AllocOutcome :=
  match alignUp16 size with
  | some cap => .ok cap
  | none => .null

structure AllocBlock where
  payload : Nat
  capacity : Nat
  deriving DecidableEq, BEq, Repr

/-- Allocate a block at an aligned bump cursor, reserving the 16-byte header.
Unlike the runtime public API this internal model can fail closed (`none`) on
an unaligned cursor or any range overflow. -/
def allocBlockAt (cursor size : Nat) : Option AllocBlock :=
  match alignUp16 size with
  | none => none
  | some cap =>
      if cursor % heapAlignment = 0 ∧
          cursor + heapHeaderBytes + cap ≤ maxU64 then
        some { payload := cursor + heapHeaderBytes, capacity := cap }
      else none

/-- Exact 16-byte small size class index `capacity/16 - 1` for capacities in
`{16, 32, ..., 4096}`; `none` outside the small range or unaligned. -/
def sizeClass (capacity : Nat) : Option Nat :=
  if heapAlignment ≤ capacity ∧ capacity ≤ heapMaxSmall ∧
      capacity % heapAlignment = 0 then
    some (capacity / heapAlignment - 1)
  else none

/-- Per-thread magazine class for capacities up to 512 bytes (32 classes). -/
def cacheClass (capacity : Nat) : Option Nat :=
  if heapAlignment ≤ capacity ∧ capacity ≤ heapCacheMax ∧
      capacity % heapAlignment = 0 then
    some (capacity / heapAlignment - 1)
  else none

def heapStatsRequestOk (outIsNull : Bool) (size : Nat) : Bool :=
  !outIsNull && heapStatsBytes ≤ size

def heapStatsRequestStatus (outIsNull : Bool) (size : Nat) : Int :=
  if heapStatsRequestOk outIsNull size then 0 else errEINVAL

/-- ABI v6 handle token payload: 31-bit generation, 20-bit slot. -/
structure Handle where
  gen : Nat
  slot : Nat
  deriving DecidableEq, BEq, Repr, Inhabited

def Handle.Valid (h : Handle) : Prop :=
  h.gen < handleGenMod ∧ h.slot < handleMaxSlots

def encodeHandleRaw (h : Handle) : Nat :=
  (h.slot % handleBaseSlots) +
  (h.gen % handleGenMod) * handleBaseSlots +
  ((h.slot / handleBaseSlots) % 16) * (2 ^ handleExtShift) +
  ((h.slot / 65536) % 16) * (2 ^ handleExt2Shift)

def encodeHandle (h : Handle) : Option Nat :=
  if h.gen < handleGenMod ∧ h.slot < handleMaxSlots then
    some (encodeHandleRaw h)
  else none

def decodeSlotRaw (token : Nat) : Nat :=
  (token % handleBaseSlots) +
  ((token / 2 ^ handleExtShift) % 16) * handleBaseSlots +
  ((token / 2 ^ handleExt2Shift) % 16) * 65536

def decodeGenRaw (token : Nat) : Nat :=
  (token / handleBaseSlots) % handleGenMod

def handleFitsTokenRange (token : Nat) : Prop := token < 2 ^ 51

def nextGeneration (g : Nat) : Nat := (g + 1) % handleGenMod

structure HandleEntry where
  present : Bool
  objectId : Nat
  gen : Nat
  deriving DecidableEq, BEq, Repr

/-- Table lookup mirroring generation/capacity validation; invalid or stale
tokens return `none` (caller returns `-EINVAL`) without touching an object. -/
def lookupHandle
    (cap : Nat) (entries : List HandleEntry) (h : Handle) : Option Nat :=
  if h.gen < handleGenMod ∧ h.slot < cap ∧ cap ≤ handleMaxSlots then
    match entries[h.slot]? with
    | some e => if e.present ∧ e.gen = h.gen then some e.objectId else none
    | none => none
  else none

/-- A stale token with `entry.gen != token.gen` must be rejected. -/
def handleAccept
    (cap : Nat) (entries : List HandleEntry) (h : Handle) : Bool :=
  (lookupHandle cap entries h).isSome

/-! ## Syscall and ABI register conventions -/

inductive Arch where
  | x86_64
  | arm64
  | riscv64
  deriving DecidableEq, BEq, Repr, Inhabited

structure AbiLayout where
  argRegs : List String
  retReg : String
  calleeSaved : List String
  stackAlign : Nat
  syscallNrReg : String
  syscallArgRegs : List String
  syscallRetReg : String
  syscallInstr : String
  strFirstRegs : List String
  strSecondRegs : List String
  strReturnRegs : List String
  deriving DecidableEq, BEq, Repr

def abiLayout : Arch → AbiLayout
  | .x86_64 =>
      { argRegs := ["rdi", "rsi", "rdx", "rcx", "r8", "r9"]
        retReg := "rax"
        calleeSaved := ["rbx", "rbp", "r12", "r13", "r14", "r15"]
        stackAlign := 16
        syscallNrReg := "rax"
        syscallArgRegs := ["rdi", "rsi", "rdx", "r10", "r8", "r9"]
        syscallRetReg := "rax"
        syscallInstr := "syscall"
        strFirstRegs := ["rdi", "rsi"]
        strSecondRegs := ["rdx", "rcx"]
        strReturnRegs := ["rax", "rdx"] }
  | .arm64 =>
      { argRegs := ["x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7"]
        retReg := "x0"
        calleeSaved := ["x19", "x20", "x21", "x22", "x23", "x24",
                        "x25", "x26", "x27", "x28", "x29", "x30"]
        stackAlign := 16
        syscallNrReg := "x8"
        syscallArgRegs := ["x0", "x1", "x2", "x3", "x4", "x5"]
        syscallRetReg := "x0"
        syscallInstr := "svc #0"
        strFirstRegs := ["x0", "x1"]
        strSecondRegs := ["x2", "x3"]
        strReturnRegs := ["x0", "x1"] }
  | .riscv64 =>
      { argRegs := ["a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7"]
        retReg := "a0"
        calleeSaved := ["s0", "s1", "s2", "s3", "s4", "s5",
                        "s6", "s7", "s8", "s9", "s10", "s11"]
        stackAlign := 16
        syscallNrReg := "a7"
        syscallArgRegs := ["a0", "a1", "a2", "a3", "a4", "a5"]
        syscallRetReg := "a0"
        syscallInstr := "ecall"
        strFirstRegs := ["a0", "a1"]
        strSecondRegs := ["a2", "a3"]
        strReturnRegs := ["a0", "a1"] }

def argRegAt (arch : Arch) (i : Nat) : Option String :=
  (abiLayout arch).argRegs[i]?

def strFieldOffsetData : Nat := 0
def strFieldOffsetLen : Nat := 8
def strDescriptorBytes : Nat := 16

inductive Syscall where
  | read
  | write
  | close
  | lseek
  | access
  | faccessat
  | getcwd
  | chdir
  | unlink
  | openat
  | mmap
  | mprotect
  | munmap
  | schedYield
  | nanosleep
  | clone
  | exit
  | exitGroup
  | archPrctl
  | clockGettime
  | clockNanosleep
  | gettid
  | futex
  | rtSigaction
  | tgkill
  | getpid
  | madvise
  deriving DecidableEq, BEq, Repr, Inhabited

/-- Raw Linux syscall numbers matching the `.equ SYS_*` constants in
`librt_x64.S` and `librt_arm64.S`.  `none` means the runtime uses a different
entry point on that architecture (e.g. x86-64 `access` vs AArch64 `faccessat`). -/
def syscallNumber : Arch → Syscall → Option Nat
  | .x86_64, .read => some 0
  | .x86_64, .write => some 1
  | .x86_64, .close => some 3
  | .x86_64, .lseek => some 8
  | .x86_64, .access => some 21
  | .x86_64, .faccessat => none
  | .x86_64, .getcwd => some 79
  | .x86_64, .chdir => some 80
  | .x86_64, .unlink => some 87
  | .x86_64, .openat => some 257
  | .x86_64, .mmap => some 9
  | .x86_64, .mprotect => some 10
  | .x86_64, .munmap => some 11
  | .x86_64, .schedYield => some 24
  | .x86_64, .nanosleep => some 35
  | .x86_64, .clone => some 56
  | .x86_64, .exit => some 60
  | .x86_64, .exitGroup => some 231
  | .x86_64, .archPrctl => some 158
  | .x86_64, .clockGettime => some 228
  | .x86_64, .clockNanosleep => some 230
  | .x86_64, .gettid => some 186
  | .x86_64, .futex => some 202
  | .x86_64, .rtSigaction => some 13
  | .x86_64, .tgkill => some 234
  | .x86_64, .getpid => some 39
  | .x86_64, .madvise => some 28
  | .arm64, .read => some 63
  | .arm64, .write => some 64
  | .arm64, .close => some 57
  | .arm64, .lseek => some 62
  | .arm64, .access => none
  | .arm64, .faccessat => some 48
  | .arm64, .getcwd => some 17
  | .arm64, .chdir => some 49
  | .arm64, .unlink => some 35
  | .arm64, .openat => some 56
  | .arm64, .mmap => some 222
  | .arm64, .mprotect => some 226
  | .arm64, .munmap => some 215
  | .arm64, .schedYield => some 124
  | .arm64, .nanosleep => none
  | .arm64, .clone => some 220
  | .arm64, .exit => some 93
  | .arm64, .exitGroup => some 94
  | .arm64, .archPrctl => none
  | .arm64, .clockGettime => some 113
  | .arm64, .clockNanosleep => some 115
  | .arm64, .gettid => some 178
  | .arm64, .futex => some 98
  | .arm64, .rtSigaction => some 134
  | .arm64, .tgkill => some 131
  | .arm64, .getpid => some 172
  | .arm64, .madvise => some 233
  | .riscv64, .read => some 63
  | .riscv64, .write => some 64
  | .riscv64, .close => some 57
  | .riscv64, .lseek => some 62
  | .riscv64, .access => none
  | .riscv64, .faccessat => some 48
  | .riscv64, .getcwd => some 17
  | .riscv64, .chdir => some 49
  | .riscv64, .unlink => some 35
  | .riscv64, .openat => some 56
  | .riscv64, .mmap => some 222
  | .riscv64, .mprotect => some 226
  | .riscv64, .munmap => some 215
  | .riscv64, .schedYield => some 124
  | .riscv64, .nanosleep => some 101
  | .riscv64, .clone => some 220
  | .riscv64, .exit => some 93
  | .riscv64, .exitGroup => some 94
  | .riscv64, .archPrctl => none
  | .riscv64, .clockGettime => some 113
  | .riscv64, .clockNanosleep => some 115
  | .riscv64, .gettid => some 178
  | .riscv64, .futex => some 98
  | .riscv64, .rtSigaction => some 134
  | .riscv64, .tgkill => some 131
  | .riscv64, .getpid => some 172
  | .riscv64, .madvise => some 233

inductive SyscallReturn where
  | value (raw : Int)
  | error (errno : Nat)
  deriving DecidableEq, BEq, Repr

/-- Linux raw syscall convention: values in `[-4095, -1]` are `-errno`. -/
def decodeSyscallReturn (raw : Int) : SyscallReturn :=
  if -4095 ≤ raw ∧ raw < 0 then .error (Int.toNat (-raw))
  else .value raw

end Lore.RuntimeAbi
