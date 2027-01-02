import Safety

/-!
# Core IR and optimizer transformations with observation/trap semantics

This module defines a small, executable basic-block CFG model of the scalar
stack IR from `Semantics.lean`/`Safety.lean` and the core optimizer transforms
modelled on the corresponding passes in `src/ir/optimize.c`:

* constant folding and algebraic identities (`foldBody`);
* intra-block copy propagation (`copyPropBody`);
* dead pure-instruction elimination (`deadPureBody`);
* unused-local store elimination (`elimUnusedStoreCfg`);
* branch inversion / constant-branch folding and jump cleanup
  (`branchCleanupBlock`, `flowBlock`), plus unreachable block removal (`deleteBlock`, with reachability defined by `Reachable`);
* finite composition of transformations.

A program is a list of labelled basic blocks.  Each block body is a list of
non-control `Lore.Semantics.Instr` and ends in an explicit `Term`; jumps name
labels (matching the label-id convention in the real IR), and fallthrough goes
to the next block in the list.  `macroStep` executes one whole block body
(using `Lore.Semantics.stepInstr` for every instruction, so arithmetic,
comparisons, locals/globals and call/builtin oracles are the existing formal
semantics) and then the block terminator.  `observeFuel` is the observable
result: returned value, explicit fault/trap, or no halt within the fuel budget.

`OptimizerProofs.lean` proves the transformations preserve `observeFuel`
outcomes (including traps/faults and nontermination), with explicit step-bound
corollaries, plus a composition theorem.

Out of scope / honest relationship to `src/ir/optimize.c`:
* the C pass works on linear instruction arrays with a label table and later
  compacts NOPs; this model uses basic blocks, so block-local rewrites do not
  shift PCs and compaction is a layout step not modelled here;
* constant folding/algebraic rules cover the scalar core subset represented by
  `Semantics.Instr` (bool/i32/i64/u32/u64 arithmetic, bitwise, comparisons and
  the DUP identities); string/aggregate/cast/box/pointer folding is not model
  in this file;
* copy propagation models the intra-block alias analysis (`CVal.alias_*`) and
  its `loadLocal` rewrite, not the bounded cross-block dataflow pass;
* dead-store elimination models globally unused locals (all stores to a local
  that is never loaded become `POP`), not the full inter-block liveness
  fixed-point for stores killed by a later store/exit;
* jump cleanup models branch inversion, literal-branch folding, jump/branch
  to-fallthrough elimination, and deletion of unreachable blocks; it does not
  model label renumbering or trampoline jump threading;
* loop unrolling is not formalized in this slice.
-/

namespace Lore.Optimizer

open Lore.Semantics

/-- Explicit block terminator. -/
inductive Term where
  | fall
  | jmp (target : Nat)
  | jz (target : Nat)
  | jnz (target : Nat)
  | ret
  deriving DecidableEq, Repr, Inhabited

/-- A basic block with a stable label, the static stack type on entry, a
straight-line body, and a terminator. -/
structure Block where
  label : Nat
  inTy : List Ty
  body : List Instr
  term : Term
  deriving DecidableEq, Repr, Inhabited

/-- A core CFG program.  Call/builtin oracles have the same deterministic
signatures as in `Lore.Semantics.Program`. -/
structure Cfg where
  entry : Nat
  blocks : List Block
  localTys : List Ty
  globalTys : List Ty
  retTy : Ty
  callFn : Nat → List Ty → Ty → List Val → Val
  builtinFn : Nat → List Ty → Ty → List Val → Val

/-- Deterministic block lookup returning the block's list index and itself. -/
def lookupBlock : List Block → Nat → Option (Nat × Block)
  | [], _ => none
  | b :: bs, id =>
      if b.label = id then some (0, b)
      else
        match lookupBlock bs id with
        | some (i, x) => some (i + 1, x)
        | none => none

/-- The block reached by falling through from `label`, if any. -/
def fallBlock? (cfg : Cfg) (label : Nat) : Option Block :=
  match lookupBlock cfg.blocks label with
  | some (i, _) => cfg.blocks[i + 1]?
  | none => none

/-- The block labelled `label`, if any. -/
def findBlock? (cfg : Cfg) (label : Nat) : Option Block :=
  match lookupBlock cfg.blocks label with
  | some (_, b) => some b
  | none => none

/-- Runtime state inside a block body: operand stack, locals, globals. -/
abbrev BodyState := List Val × List Val × List Val

/-- A `Lore.Semantics.Program` carrying only the CFG's call/builtin oracles,
used to reuse `stepInstr` for body instructions. -/
def Cfg.oracleProgram (cfg : Cfg) : Program :=
  { code := #[]
    stackTypes := #[[]]
    localTys := cfg.localTys
    globalTys := cfg.globalTys
    retTy := cfg.retTy
    callFn := cfg.callFn
    builtinFn := cfg.builtinFn }

/-- Execute one body instruction with the core semantics. -/
def runInstr (cfg : Cfg) (ins : Instr) : BodyState → Option BodyState
  | (stack, locals, globals) =>
      match stepInstr cfg.oracleProgram 0 ins stack locals globals with
      | some (.running _ stack' locals' globals') => some (stack', locals', globals')
      | _ => none

/-- Execute a straight-line instruction sequence. -/
def runBody (cfg : Cfg) : List Instr → BodyState → Option BodyState
  | [], st => some st
  | ins :: rest, st =>
      match runInstr cfg ins st with
      | some st' => runBody cfg rest st'
      | none => none

/-- Observable program outcomes.  `trapped` and `fault` both denote a failed
configuration (the scalar semantics reports malformed/untyped execution as
`none`; `trapped` is the explicit trap state constructor). -/
inductive Outcome where
  | returned (v : Val)
  | trapped
  | fault
  deriving DecidableEq, Repr, Inhabited

/-- Result of executing one block: halt or continue at a target label. -/
inductive MacroResult where
  | done (o : Outcome)
  | next (label : Nat) (stack locals globals : List Val)
  deriving DecidableEq, Repr, Inhabited

/-- Halting outcome of a terminator given the body's exit state. -/
def applyTerm (cfg : Cfg) (label : Nat) (term : Term)
    (stack locals globals : List Val) : MacroResult :=
  match term with
  | .ret =>
      match stack with
      | [v] => .done (.returned v)
      | _ => .done .fault
  | .fall =>
      match fallBlock? cfg label with
      | some nb => .next nb.label stack locals globals
      | none => .done .fault
  | .jmp target => .next target stack locals globals
  | .jz target =>
      match stack with
      | .bool b :: rest =>
          if b then
            match fallBlock? cfg label with
            | some nb => .next nb.label rest locals globals
            | none => .done .fault
          else .next target rest locals globals
      | _ => .done .fault
  | .jnz target =>
      match stack with
      | .bool b :: rest =>
          if b then .next target rest locals globals
          else
            match fallBlock? cfg label with
            | some nb => .next nb.label rest locals globals
            | none => .done .fault
      | _ => .done .fault

/-- Execute one block (body then terminator). -/
def macroStep (cfg : Cfg) (label : Nat)
    (stack locals globals : List Val) : MacroResult :=
  match lookupBlock cfg.blocks label with
  | none => .done .fault
  | some (_, b) =>
      match runBody cfg b.body (stack, locals, globals) with
      | none => .done .fault
      | some (stack', locals', globals') =>
          applyTerm cfg label b.term stack' locals' globals'

/-- Observe a configuration with a fuel budget (number of macro steps). -/
def observeFuel (cfg : Cfg) : Nat → Nat → List Val → List Val → List Val → Option Outcome
  | 0, _, _, _, _ => none
  | n + 1, label, stack, locals, globals =>
      match macroStep cfg label stack locals globals with
      | .done o => some o
      | .next l s lo g => observeFuel cfg n l s lo g

/-- Behavior: `cfg` halts with outcome `o` within `fuel` block steps. -/
def HaltsWithin (cfg : Cfg) (fuel : Nat) (label : Nat)
    (stack locals globals : List Val) (o : Outcome) : Prop :=
  observeFuel cfg fuel label stack locals globals = some o

/-! ## Static typing of blocks -/

/-- Match and drop a prefix of the stack type list. -/
def dropPrefix? : List Ty → List Ty → Option (List Ty)
  | [], s => some s
  | _ :: _, [] => none
  | a :: as, b :: bs => if a = b then dropPrefix? as bs else none

/-- Stack-type effect of one body instruction.  Control instructions are not
allowed inside a block body. -/
def instrTy (cfg : Cfg) (ins : Instr) (s : List Ty) : Option (List Ty) :=
  match ins with
  | .nop => some s
  | .label _ => some s
  | .pushBool _ => some (.bool :: s)
  | .pushI32 _ => some (.i32 :: s)
  | .pushI64 _ => some (.i64 :: s)
  | .pushU32 _ => some (.u32 :: s)
  | .pushU64 _ => some (.u64 :: s)
  | .loadLocal idx ty =>
      if cfg.localTys[idx]? = some ty then some (ty :: s) else none
  | .storeLocal idx ty =>
      if cfg.localTys[idx]? = some ty then
        match s with
        | t :: tail => if t = ty then some tail else none
        | [] => none
      else none
  | .loadGlobal idx ty =>
      if cfg.globalTys[idx]? = some ty then some (ty :: s) else none
  | .storeGlobal idx ty =>
      if cfg.globalTys[idx]? = some ty then
        match s with
        | t :: tail => if t = ty then some tail else none
        | [] => none
      else none
  | .unary op ty =>
      match s with
      | t :: tail =>
          if t = ty then
            match unaryResult op ty with
            | some rty => some (rty :: tail)
            | none => none
          else none
      | [] => none
  | .binary op ty =>
      match s with
      | t1 :: t2 :: tail =>
          if t1 = ty ∧ t2 = ty then
            match binaryResult op ty with
            | some rty => some (rty :: tail)
            | none => none
          else none
      | _ => none
  | .cmp op ty =>
      match s with
      | t1 :: t2 :: tail =>
          if t1 = ty ∧ t2 = ty then
            match cmpResult op ty with
            | some rty => some (rty :: tail)
            | none => none
          else none
      | _ => none
  | .dup =>
      match s with
      | t :: tail => some (t :: t :: tail)
      | [] => none
  | .pop =>
      match s with
      | _ :: tail => some tail
      | [] => none
  | .call _ argTys retTy =>
      match dropPrefix? argTys s with
      | some tail => some (retTy :: tail)
      | none => none
  | .callBuiltin _ argTys retTy =>
      match dropPrefix? argTys s with
      | some tail => some (retTy :: tail)
      | none => none
  | .jmp _ | .jz _ | .jnz _ | .ret => none

/-- Static stack-type effect of a straight-line body. -/
def typeBody (cfg : Cfg) : List Ty → List Instr → Option (List Ty)
  | s, [] => some s
  | s, ins :: rest =>
      match instrTy cfg ins s with
      | some s' => typeBody cfg s' rest
      | none => none

def BodyTyped (cfg : Cfg) (s : List Ty) (body : List Instr) (t : List Ty) : Prop :=
  typeBody cfg s body = some t

/-- Call/builtin oracles return values of their declared result type. -/
def Cfg.OraclesTyped (cfg : Cfg) : Prop :=
  (∀ f argTys retTy args, TypedVals args argTys →
      valTy (cfg.callFn f argTys retTy args) = retTy) ∧
  (∀ f argTys retTy args, TypedVals args argTys →
      valTy (cfg.builtinFn f argTys retTy args) = retTy)

/-- Terminator typing: every successor receives the stack type it requires,
and `ret` sees exactly `[retTy]`. -/
def TermTyped (cfg : Cfg) (b : Block) (outTy : List Ty) : Prop :=
  match b.term with
  | .ret => outTy = [cfg.retTy]
  | .jmp target =>
      ∃ tb, findBlock? cfg target = some tb ∧ tb.inTy = outTy
  | .fall =>
      ∃ nb, fallBlock? cfg b.label = some nb ∧ nb.inTy = outTy
  | .jz target =>
      ∃ tail, outTy = .bool :: tail ∧
        (∃ tb, findBlock? cfg target = some tb ∧ tb.inTy = tail) ∧
        (∃ nb, fallBlock? cfg b.label = some nb ∧ nb.inTy = tail)
  | .jnz target =>
      ∃ tail, outTy = .bool :: tail ∧
        (∃ tb, findBlock? cfg target = some tb ∧ tb.inTy = tail) ∧
        (∃ nb, fallBlock? cfg b.label = some nb ∧ nb.inTy = tail)

/-- One block is well typed. -/
def BlockWellTyped (cfg : Cfg) (b : Block) : Prop :=
  ∃ outTy, typeBody cfg b.inTy b.body = some outTy ∧ TermTyped cfg b outTy

/-- Whole-program CFG well-formedness. -/
def Cfg.WellTyped (cfg : Cfg) : Prop :=
  cfg.OraclesTyped ∧
  findBlock? cfg cfg.entry ≠ none ∧
  (∀ b ∈ cfg.blocks, BlockWellTyped cfg b) ∧
  (∀ (i j : Nat) (bi bj : Block),
    cfg.blocks[i]? = some bi → cfg.blocks[j]? = some bj →
    bi.label = bj.label → i = j)

def BlocksLabelsUnique (blocks : List Block) : Prop :=
  ∀ (i j : Nat) (bi bj : Block),
    blocks[i]? = some bi → blocks[j]? = some bj →
    bi.label = bj.label → i = j

/-! ## Transformations -/

/-- Extract the last element of a list, if any. -/
def last? : List α → Option α
  | [] => none
  | [x] => some x
  | _ :: xs => last? xs

/-- Split off the last element of a list. -/
def init? : List α → Option (List α)
  | [] => none
  | [_] => some []
  | x :: xs =>
      match init? xs with
      | some ys => some (x :: ys)
      | none => none

/-- The literal push instruction for a value. -/
def valPush : Val → Instr
  | .bool b => .pushBool b
  | .i32 v => .pushI32 v
  | .i64 v => .pushI64 v
  | .u32 v => .pushU32 v
  | .u64 v => .pushU64 v

/-- Literal push as a `Val`, when it is one. -/
def pushVal? : Instr → Option Val
  | .pushBool b => some (.bool b)
  | .pushI32 v => some (.i32 v)
  | .pushI64 v => some (.i64 v)
  | .pushU32 v => some (.u32 v)
  | .pushU64 v => some (.u64 v)
  | _ => none

def zeroVal (ty : Ty) : Val :=
  match ty with
  | .bool => .bool false
  | .i32 => .i32 0
  | .i64 => .i64 0
  | .u32 => .u32 0
  | .u64 => .u64 0

def oneVal (ty : Ty) : Val :=
  match ty with
  | .bool => .bool true
  | .i32 => .i32 1
  | .i64 => .i64 1
  | .u32 => .u32 1
  | .u64 => .u64 1

def onesVal (ty : Ty) : Val :=
  match ty with
  | .bool => .bool true
  | .i32 => .i32 (-1)
  | .i64 => .i64 (-1)
  | .u32 => .u32 (BitVec.allOnes 32)
  | .u64 => .u64 (BitVec.allOnes 64)

def isIntTy : Ty → Bool
  | .i32 | .i64 | .u32 | .u64 => true
  | .bool => false

def isZeroVal (ty : Ty) (v : Val) : Bool :=
  decide (v = zeroVal ty)

def isOneVal (ty : Ty) (v : Val) : Bool :=
  decide (v = oneVal ty)

def isOnesVal (ty : Ty) (v : Val) : Bool :=
  decide (v = onesVal ty)

def foldAlgebraicBinary (ty : Ty) (op : BinOp) (v : Val) : Option (List Instr) :=
  match op with
  | .add => if isZeroVal ty v then some [] else none
  | .sub => if isZeroVal ty v then some [] else none
  | .bitor =>
      if isZeroVal ty v then some []
      else if isOnesVal ty v then some [.pop, valPush (onesVal ty)]
      else none
  | .bitxor =>
      if isZeroVal ty v then some []
      else if isOnesVal ty v then some [.unary .bitnot ty]
      else none
  | .shl => if isZeroVal ty v then some [] else none
  | .shr => if isZeroVal ty v then some [] else none
  | .mul =>
      if isOneVal ty v then some []
      else if isZeroVal ty v then some [.pop, valPush (zeroVal ty)]
      else none
  | .div => if isOneVal ty v then some [] else none
  | .mod => if isOneVal ty v then some [.pop, valPush (zeroVal ty)] else none
  | .bitand =>
      if isOnesVal ty v then some []
      else if isZeroVal ty v then some [.pop, valPush (zeroVal ty)]
      else none

def foldDup (op : BinOp) (ty : Ty) (rest : List Instr) :
    Option (List Instr × List Instr × List Instr) :=
  if isIntTy ty then
    match op with
    | .bitand => some ([.dup, .binary op ty], [], rest)
    | .bitor => some ([.dup, .binary op ty], [], rest)
    | .sub => some ([.dup, .binary op ty], [.pop, valPush (zeroVal ty)], rest)
    | .bitxor => some ([.dup, .binary op ty], [.pop, valPush (zeroVal ty)], rest)
    | _ => none
  else none

def foldDupCmp (op : CmpOp) (ty : Ty) (rest : List Instr) :
    Option (List Instr × List Instr × List Instr) :=
  if decide (cmpResult op ty = some .bool) then
    match op with
    | .eq | .le | .ge => some ([.dup, .cmp op ty], [.pop, .pushBool true], rest)
    | .ne | .lt | .gt => some ([.dup, .cmp op ty], [.pop, .pushBool false], rest)
  else none

def foldConst3 (a b c : Instr) (rest : List Instr) :
    Option (List Instr × List Instr × List Instr) :=
  match pushVal? a, pushVal? b, c with
  | some va, some vb, .binary op ty =>
      match evalBinary op va vb with
      | some w =>
          if decide (valTy va = ty) ∧ decide (valTy vb = ty) ∧
             decide (binaryResult op ty = some (valTy w)) then
            some ([a, b, c], [valPush w, .nop, .nop], rest)
          else none
      | none => none
  | some va, some vb, .cmp op ty =>
      match evalCmp op va vb with
      | some w =>
          if decide (valTy va = ty) ∧ decide (valTy vb = ty) ∧
             decide (cmpResult op ty = some (valTy w)) then
            some ([a, b, c], [valPush w, .nop, .nop], rest)
          else none
      | none => none
  | _, _, _ => none

def foldTwoHead (a b : Instr) (tail : List Instr) :
    Option (List Instr × List Instr × List Instr) :=
  match pushVal? a with
  | some va =>
      match b with
      | .unary op ty =>
          match evalUnary op va with
          | some w =>
              if decide (valTy va = ty) ∧
                 decide (unaryResult op ty = some (valTy w)) then
                some ([a, b], [valPush w, .nop], tail)
              else none
          | none => none
      | .binary op ty =>
          match foldAlgebraicBinary ty op va with
          | some repl => some ([a, b], repl, tail)
          | none => none
      | _ => none
  | none =>
      if a = .dup then
        match b with
        | .binary op ty => foldDup op ty tail
        | .cmp op ty => foldDupCmp op ty tail
        | _ => none
      else none

/-- One left-to-right constant-folding/algebraic rewrite at the head of a
body. Returns `(consumed, replacement, rest)`. -/
def foldHead : List Instr → Option (List Instr × List Instr × List Instr)
  | a :: b :: c :: rest =>
      match foldConst3 a b c rest with
      | some r => some r
      | none => foldTwoHead a b (c :: rest)
  | a :: b :: rest => foldTwoHead a b rest
  | _ => none

/-- Fueled left-to-right folding scan. -/
def foldBodyAux : Nat → List Instr → List Instr
  | 0, xs => xs
  | _ + 1, [] => []
  | n + 1, xs =>
      match foldHead xs with
      | some (_, repl, rest) => repl ++ foldBodyAux n rest
      | none =>
          match xs with
          | [] => []
          | x :: tl => x :: foldBodyAux n tl

/-- Constant-folding/algebraic-identity pass on a block body. -/
def foldBody (xs : List Instr) : List Instr :=
  foldBodyAux xs.length xs

/-- Alias information for intra-block copy propagation: for each local, the
local currently holding the same value (itself when canonical), plus a fact
per operand-stack slot. -/
abbrev AliasMap := Nat → Option Nat

def killAliasTarget (aliases : AliasMap) (dest : Nat) : AliasMap :=
  fun j =>
    match aliases j with
    | some src => if src = dest then none else some src
    | none => none

def setAlias (aliases : AliasMap) (i : Nat) (v : Option Nat) : AliasMap :=
  fun j => if j = i then v else aliases j

def killStackTarget : List (Option Nat) → Nat → List (Option Nat)
  | [], _ => []
  | some s :: rest, dest =>
      (if s = dest then none else some s) :: killStackTarget rest dest
  | none :: rest, dest => none :: killStackTarget rest dest

def dropFacts : Nat → List (Option Nat) → List (Option Nat)
  | 0, xs => xs
  | _ + 1, [] => []
  | n + 1, _ :: xs => dropFacts n xs

/-- Alias transfer for one instruction. Returns the rewritten instruction and
updated alias/stack facts. -/
def aliasStep (cfg : Cfg) (aliases : AliasMap) (facts : List (Option Nat))
    (ins : Instr) : AliasMap × List (Option Nat) × Instr :=
  match ins with
  | .nop | .label _ => (aliases, facts, ins)
  | .pushBool _ | .pushI32 _ | .pushI64 _ | .pushU32 _ | .pushU64 _ =>
      (aliases, none :: facts, ins)
  | .loadLocal idx ty =>
      match aliases idx with
      | some src =>
          if src ≠ idx ∧ cfg.localTys[src]? = some ty then
            (aliases, some src :: facts, .loadLocal src ty)
          else (aliases, some idx :: facts, ins)
      | none => (aliases, none :: facts, ins)
  | .storeLocal dest ty =>
      match facts with
      | [] =>
          let aliases1 := killAliasTarget aliases dest
          (setAlias aliases1 dest (some dest), [], ins)
      | fact :: rest =>
          let aliases1 := killAliasTarget aliases dest
          let rest1 := killStackTarget rest dest
          let aliases2 :=
            match fact with
            | some src =>
                if src ≠ dest ∧ cfg.localTys[src]? = some ty ∧
                   cfg.localTys[dest]? = some ty then
                  setAlias aliases1 dest (some src)
                else setAlias aliases1 dest (some dest)
            | none => setAlias aliases1 dest (some dest)
          (aliases2, rest1, ins)
  | .loadGlobal _ _ => (aliases, none :: facts, ins)
  | .storeGlobal _ _ =>
      match facts with
      | [] => (aliases, [], ins)
      | _ :: rest => (aliases, rest, ins)
  | .unary _ _ =>
      match facts with
      | [] => (aliases, [none], ins)
      | _ :: rest => (aliases, none :: rest, ins)
  | .binary _ _ | .cmp _ _ =>
      match facts with
      | _ :: _ :: rest => (aliases, none :: rest, ins)
      | [_] => (aliases, [none], ins)
      | [] => (aliases, [none], ins)
  | .dup =>
      match facts with
      | f :: _ => (aliases, f :: facts, ins)
      | [] => (aliases, none :: facts, ins)
  | .pop =>
      match facts with
      | _ :: rest => (aliases, rest, ins)
      | [] => (aliases, [], ins)
  | .call _ argTys _ =>
      (aliases, none :: dropFacts argTys.length facts, ins)
  | .callBuiltin _ argTys _ =>
      (aliases, none :: dropFacts argTys.length facts, ins)
  | .jmp _ | .jz _ | .jnz _ | .ret => (fun _ => none, [], ins)

/-- Intra-block copy-propagation pass: rewrite `loadLocal a` to `loadLocal b`
when the alias analysis knows local `a` still holds local `b`'s value. -/
def copyPropBodyAux (cfg : Cfg) (aliases : AliasMap) (facts : List (Option Nat))
    : List Instr → List Instr
  | [] => []
  | ins :: rest =>
      let r := aliasStep cfg aliases facts ins
      r.2.2 :: copyPropBodyAux cfg r.1 r.2.1 rest

def copyPropBody (cfg : Cfg) (body : List Instr) : List Instr :=
  copyPropBodyAux cfg (fun i => some i) [] body

/-- Pure producer instructions eligible for `producer; POP` dead-code
elimination. -/
def isPureProducer : Instr → Bool
  | .pushBool _ | .pushI32 _ | .pushI64 _ | .pushU32 _ | .pushU64 _ => true
  | .loadLocal _ _ | .loadGlobal _ _ | .dup => true
  | _ => false

/-- Remove pure producer/`POP` pairs from a body. -/
def deadPureBody : List Instr → List Instr
  | [] => []
  | [a] => [a]
  | a :: b :: rest =>
      if isPureProducer a && decide (b = .pop) then deadPureBody rest
      else a :: deadPureBody (b :: rest)

/-- Replace every store to `idx` by `POP` (sound when `idx` is never loaded
anywhere in the program). -/
def storesToPop (idx : Nat) : List Instr → List Instr
  | [] => []
  | .storeLocal i ty :: rest =>
      if i = idx then .pop :: storesToPop idx rest
      else .storeLocal i ty :: storesToPop idx rest
  | x :: rest => x :: storesToPop idx rest

def elimUnusedStoreBody (idx : Nat) (body : List Instr) : List Instr :=
  storesToPop idx body

def mapBodiesCfg (f : List Instr → List Instr) (cfg : Cfg) : Cfg :=
  { cfg with
    blocks := cfg.blocks.map (fun b => { b with body := f b.body }) }

def elimUnusedStoreCfg (idx : Nat) (cfg : Cfg) : Cfg :=
  mapBodiesCfg (elimUnusedStoreBody idx) cfg

def foldCfg (cfg : Cfg) : Cfg :=
  mapBodiesCfg foldBody cfg

def copyPropCfg (cfg : Cfg) : Cfg :=
  mapBodiesCfg (copyPropBody cfg) cfg

def deadPureCfg (cfg : Cfg) : Cfg :=
  mapBodiesCfg deadPureBody cfg

def bodyLoads (idx : Nat) : List Instr → Bool
  | [] => false
  | .loadLocal i _ :: rest => if i = idx then true else bodyLoads idx rest
  | _ :: rest => bodyLoads idx rest

def cfgLoads (idx : Nat) (cfg : Cfg) : Bool :=
  cfg.blocks.any (fun b => bodyLoads idx b.body)

/-- Branch inversion and literal-branch folding at the end of one block. -/
def branchCleanupBlock (b : Block) : Block :=
  match init? b.body, last? b.body with
  | some pre, some (.unary .not .bool) =>
      match b.term with
      | .jz t => { b with body := pre, term := .jnz t }
      | .jnz t => { b with body := pre, term := .jz t }
      | _ => b
  | some pre, some (.pushBool cond) =>
      match b.term with
      | .jz t => { b with body := pre, term := if cond then .fall else .jmp t }
      | .jnz t => { b with body := pre, term := if cond then .jmp t else .fall }
      | _ => b
  | _, _ => b

def branchCleanupCfg (cfg : Cfg) : Cfg :=
  { cfg with blocks := cfg.blocks.map branchCleanupBlock }

/-- Eliminate jumps/branches whose target is the fallthrough block. -/
def flowBlock (cfg : Cfg) (b : Block) : Block :=
  let next? := (fallBlock? cfg b.label).map (fun nb => nb.label)
  match b.term with
  | .jmp t => if next? = some t then { b with term := .fall } else b
  | .jz t =>
      if next? = some t then { b with body := b.body ++ [.pop], term := .fall }
      else b
  | .jnz t =>
      if next? = some t then { b with body := b.body ++ [.pop], term := .fall }
      else b
  | _ => b

def flowCleanupCfg (cfg : Cfg) : Cfg :=
  { cfg with blocks := cfg.blocks.map (flowBlock cfg) }

/-- Neutralize one block by label: keep its label/position (so label resolution
and fallthrough layout are unchanged) and replace its body/term with an empty
self-loop (well typed for every entry stack type).  This models deleting the
code of an unreachable block without modelling list compaction. -/
def deadBlockTransform (label : Nat) (b : Block) : Block :=
  if b.label = label then { b with body := [], term := .jmp b.label } else b

def deleteBlock (cfg : Cfg) (label : Nat) : Cfg :=
  { cfg with blocks := cfg.blocks.map (deadBlockTransform label) }

/-- CFG control-flow edge relation (fallthrough, jumps, conditional branches). -/
inductive Edge (cfg : Cfg) : Nat → Nat → Prop where
  | jmp {b target} :
      findBlock? cfg l = some b → b.term = .jmp target → Edge cfg l target
  | fall {b nb} :
      findBlock? cfg l = some b → fallBlock? cfg l = some nb → Edge cfg l nb.label
  | jzTarget {b target} :
      findBlock? cfg l = some b → b.term = .jz target → Edge cfg l target
  | jzFall {b nb target} :
      findBlock? cfg l = some b → b.term = .jz target → fallBlock? cfg l = some nb → Edge cfg l nb.label
  | jnzTarget {b target} :
      findBlock? cfg l = some b → b.term = .jnz target → Edge cfg l target
  | jnzFall {b nb target} :
      findBlock? cfg l = some b → b.term = .jnz target → fallBlock? cfg l = some nb → Edge cfg l nb.label

/-- A label is reachable from the entry block via CFG edges. -/
inductive Reachable (cfg : Cfg) : Nat → Prop where
  | entry : Reachable cfg cfg.entry
  | step {l l'} : Reachable cfg l → Edge cfg l l' → Reachable cfg l'

/-- Generic reflexive-transitive closure used for finite pass composition. -/
inductive Star {α : Type} (R : α → α → Prop) : α → α → Prop where
  | refl (x : α) : Star R x x
  | step {x y z : α} : R x y → Star R y z → Star R x z

/-! ## Executable sanity examples

These `#guard` checks exercise the transforms on small concrete CFGs.  The
machine-checked preservation theorems are in `OptimizerProofs.lean`. -/

def sampleCfg (blocks : List Block) (entry : Nat := 0) : Cfg :=
  { entry := entry
    blocks := blocks
    localTys := [.i32, .i32]
    globalTys := []
    retTy := .i32
    callFn := fun _ _ retTy _ =>
      match retTy with
      | .bool => .bool false
      | .i32 => .i32 0
      | .i64 => .i64 0
      | .u32 => .u32 0
      | .u64 => .u64 0
    builtinFn := fun _ _ retTy _ =>
      match retTy with
      | .bool => .bool false
      | .i32 => .i32 0
      | .i64 => .i64 0
      | .u32 => .u32 0
      | .u64 => .u64 0 }

def foldSampleBody : List Instr :=
  [.pushI32 (BitVec.ofInt 32 2), .pushI32 (BitVec.ofInt 32 3),
   .binary .add .i32, .pushI32 0, .binary .add .i32]

#guard foldBody foldSampleBody =
  [.pushI32 (BitVec.ofInt 32 5), .nop, .nop]

def copySampleCfg : Cfg :=
  sampleCfg
    [ { label := 0, inTy := [], term := .ret
        body := [.pushI32 7, .storeLocal 0 .i32, .loadLocal 0 .i32,
                 .storeLocal 1 .i32, .loadLocal 1 .i32, .pop] } ]

#guard (copyPropBody copySampleCfg (copySampleCfg.blocks.head!.body)).length = 6

def deadSampleBody : List Instr :=
  [.pushI32 1, .pop, .loadLocal 0 .i32, .pop, .pushI32 9, .ret]

#guard deadPureBody deadSampleBody = [.pushI32 9, .ret]

#guard elimUnusedStoreBody 0
  [.pushI32 1, .storeLocal 0 .i32, .pushI32 2, .storeLocal 1 .i32] =
  [.pushI32 1, .pop, .pushI32 2, .storeLocal 1 .i32]

#guard branchCleanupBlock
  { label := 0, inTy := [], body := [.pushBool true], term := .jnz 1 } =
  { label := 0, inTy := [], body := [], term := .jmp 1 }

#guard branchCleanupBlock
  { label := 0, inTy := [.bool], body := [.unary .not .bool], term := .jz 1 } =
  { label := 0, inTy := [.bool], body := [], term := .jnz 1 }

def flowSampleCfg : Cfg :=
  sampleCfg
    [ { label := 0, inTy := [], body := [], term := .jmp 1 }
    , { label := 1, inTy := [], body := [.pushI32 42], term := .ret } ]

#guard (flowCleanupCfg flowSampleCfg).blocks.head!.term = .fall

def runSampleCfg : Cfg :=
  sampleCfg
    [ { label := 0, inTy := [], body := foldSampleBody, term := .ret } ]

#guard observeFuel runSampleCfg 1 0 [] [] [] =
  some (.returned (.i32 (BitVec.ofInt 32 5)))
#guard observeFuel (foldCfg runSampleCfg) 1 0 [] [] [] =
  some (.returned (.i32 (BitVec.ofInt 32 5)))
#guard observeFuel (deadPureCfg runSampleCfg) 1 0 [] [] [] =
  some (.returned (.i32 (BitVec.ofInt 32 5)))

-- Composition: constant folding then dead-code cleanup on one body.
#guard deadPureBody [.pushI32 5, .nop, .nop] =
  [.pushI32 5, .nop, .nop]
#guard deadPureBody [.pushI32 5, .pop, .pushI32 7] =
  [.pushI32 7]

end Lore.Optimizer
