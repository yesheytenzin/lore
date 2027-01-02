# IR Optimizer: GVN, Tail Calls, Affine Induction and Nested Unrolling

`src/ir/optimize.c` runs deterministic, verifier-bracketed passes on the typed
stack IR. `-O0` is a no-op; `-O1` runs the cleanup fixpoint; `-O2`/`-O3` add
interprocedural and loop transforms. Every pass fails closed on verifier
failure or allocation failure with `E0000`, never silently skipping a rewrite
step. The shared `LangIrOptimizeStats` record (`src/ir/optimize.h`) publishes
deterministic counters that are zeroed on entry and only committed on success.

## Pure-expression CSE / value numbering (`-O1`)

The CSE pass hash-conses pure scalar expressions over literals, local loads
with a per-block version, and pure unary/binary/cast/string-length operations.
Two scopes share the same canonical keys:

- **Local CSE**: repeated expressions in one basic block with unchanged local
  versions are merged. Stores to a local bump its version, so values computed
  before and after an assignment are distinct keys.
- **Global CSE**: an expression whose leaves are all literals or function-wide
  read-only scalar locals is shared across blocks when the first occurrence's
  block dominates every later occurrence. Dominance is computed as dense
  bitsets over reachable CFG blocks with a fixed block-count budget.

The first occurrence stays in place and stores a copy to a fresh `$cse<N>`
temporary (`DUP; STORE_LOCAL`); each later occurrence replaces its complete,
contiguous expression tree with a single `LOAD_LOCAL` of the temporary. A
replacement is accepted only when the tree span has net stack effect `+1` and
every non-NOP instruction in the span belongs to the tree, so the rewrite
cannot drop an unrelated side effect or trap. Overlapping candidate trees are
resolved deterministically from the outermost (postorder-latest) root first.

GVN extensions:

- **Commutative operand canonicalization**: integer `add`/`mul`/bitwise ops
  and all equality/inequality comparisons intern their two operand value
  numbers in ascending order, so `a + b` and `b + a` (and `a & b` vs
  `b & a`, `a == b` vs `b == a`, ...) share one temporary. Floating-point
  `add`/`mul` stay ordered so NaN payload and signed-zero behavior are never
  canonicalized; ordered comparisons are not commutative.
- **Global load value numbering**: scalar `LOAD_GLOBAL` is a value-numbered
  leaf. Globals never stored in the function and not reachable through any
  `LIR_CALL` in the function are function-wide read-only keys, so repeated
  loads share across dominating blocks just like read-only locals. Otherwise
  each global carries a per-block version incremented by `STORE_GLOBAL` and
  `LIR_CALL`, preventing reuse across a mutation while still sharing loads in
  the same version. The first read-only global load materializes a `$cse<N>`
  temporary with the same `DUP; STORE_LOCAL` protocol.

Trapping pure operations are safe to share this way: the first occurrence
dominates the later one with identical operand values/versions, so if the
first traps the later is unreachable, and if the first succeeds the later
cannot trap. Heap/aggregate accesses are not CSE leaves or operations and
therefore never get reordered or reused across mutations. This pass is also
skipped for functions containing address/view operations, matching the rest
of the optimizer's aliasing policy.

Receipts: `cse_expressions`, `cse_local_reuses`, `cse_global_reuses`,
`cse_temporaries`, `cse_commutative_reuses` (matches that required operand
canonicalization) and `cse_global_load_reuses` (eliminated `LOAD_GLOBAL`
instances).

## Self tail-call elimination (`-O2`/`-O3`)

A direct self call immediately followed by its matching `RET` (only NOPs in
between) is lowered to a loop backedge when the call site's stack depth is
exactly the parameter count above the function base. A new loop label is
placed at function entry; the call/return pair becomes reverse-order parameter
stores (`STORE_LOCAL` pops the top argument into the last parameter first) and
a jump to the loop label. This keeps all arithmetic checks, argument
evaluation order, stdout ordering and traps intact, and lets deep direct tail
recursion run in constant stack space.

Cases that are not direct self tail calls stay unchanged here: non-tail
recursion (`n + f(n - 1)`), `defer`/drop cleanup interposed between the call
and `RET` (which must run per recursion level), values left below the argument
stack, and direct calls to other functions/ABI targets. Tail-call frames
eliminated by this loop rewrite are no longer present in trap backtraces,
matching the existing inlining behavior (trap message/exit status and stdout
are preserved; backtrace frame lines reflect the optimized call structure).

Receipt: `self_tail_calls`.

## Direct/mutual tail-call trampoline (`-O2`/`-O3`)

A direct tail call to a distinct non-extern function (`CALL g(...); RET` with
only NOPs between and CFG stack depth equal to `g`'s parameter count) is
lowered through a target-independent IR trampoline. Weakly connected
components of these tail-call edges are rewritten deterministically in
function-index order:

- Every participating function keeps its original name, signature, parameter
  and return types as a wrapper. Its original body moves to an appended
  internal function with a hidden low-level signature: one `i64` pointer
  parameter per state field and an `i32` status result.
- The wrapper allocates one local per state field (a dense target id, each
  member's parameter fields, and one shared result field when non-void), copies
  its initial arguments into its own fields, and loops dispatching on the
  target id. Each dispatch passes the addresses of the state locals to the
  selected internal function. Status `0` returns the result field; status `1`
  loops for the next internal call.
- Internal functions load their original parameters through the state
  pointers and keep their original body and locals (remapped). A transformed
  tail call pops its already-evaluated arguments into temporaries in reverse
  order, writes the target id and callee fields, and returns status `1` with
  an `i32` `RET`; every other `RET` stores the result field and returns status
  `0`.

State lives in the wrapper's stack frame, so ordinary/non-tail calls remain
reentrant and thread-safe, pointers to arbitrary parameter/result types
(including strings/aggregates and `f64`) preserve their IR representation, and
all backends (direct x86-64/ARM64, fast x86-64, LLVM) consume the same
transformed IR. Deep mutual recursion therefore runs in constant stack space.
Argument evaluation and its traps happen at the original call site before any
state write; NOP-only separation guarantees no `defer`/drop cleanup or other
effect is crossed or reordered. Non-tail recursion, calls to extern/ABI
functions, calls to functions with mismatched return shapes, and tail calls
with extra stack values below the arguments remain ordinary calls. A trap
inside a lowered callee reports the optimized wrapper/internal frame structure,
as with inlining/self tail calls; the trap code/message and stdout are
preserved.

The `--min-size` local compaction phase now treats `LADDR_LOCAL` as a local use
and remaps it together with `LOAD_LOCAL`/`STORE_LOCAL`, so address-taken state
locals survive compaction unchanged.

Receipts: `tail_calls_lowered` (tail sites rewritten), `tail_trampoline_groups`
(connected components wrapped), and `tail_internal_functions` (appended
internal functions).

## Direct x86-64 immediate materialization peephole (`-O0`..`-O3`)

`x_mov_imm64` in `src/backend/direct_x64.c` now selects the exact shortest
value-preserving encoding in every optimization profile, not only `--min-size`:
`movl $imm32, r32` for values `<= UINT32_MAX` (zero-extends), `movq $imm32,
r64` for values equal to their sign-extended low 32 bits (including negative
`int32` constants), and `movabsq` only for full 64-bit constants. The old
all-ones-high-bits predicate was replaced by an explicit
`(uint64_t)(int64_t)(int32_t)imm == imm` round-trip check, so values such as
`0xFFFFFFFF00000001` cannot be mis-encoded. `isel_peephole` receipts remain
counted in `--min-size` mode; default-profile savings are measured by the
deterministic structural gate: fixture code bytes `2788 -> 2366` (`direct/O1..
O3`) and focused loops fixture code bytes `37915 -> 32670` / image `55728 ->
51400`. `tests/backend/test_direct.py` checks all encoding forms and runtime
parity at `-O0` and `-O1`; the refreshed perf-gate baselines gate regressions.

## Native backend tail-call lowering (`-O0`..`-O3`)

The optimizer's self-loop and trampoline rewrites are target-independent and
run at `-O2`/`-O3`. Independently, each code generator lowers direct tail
calls that reach it using the target ABI when that ABI supports it. The shared
deterministic eligibility predicate in `src/ir/tailcall.h` accepts only a
verified `LIR_CALL` followed (through NOPs only, never labels/cleanup) by its
matching `LIR_RET`:

- caller, callee and call result/return types must be identical scalar word
  types (`bool`/`i32`/`i64`/`u32`/`u64`/`f64`/`str`/`fn`), never aggregate
  `array`/`struct`/`enum` signatures;
- the target must pass every parameter in registers (x86-64: <=6 integer/word
  and <=8 `f64`; AArch64: <=8 integer/word and <=8 `f64`; RISC-V: <=8
  integer/word, no `f64` and no extern calls);
- backend-specific ABI checks also reject extern aggregate marshalling/sret
  and, for LLVM, any non-exact signature or extern declaration;
- a caller that has taken the address of a local slot (`LADDR_LOCAL`, e.g. a
  builtin or view taking `&local`) is excluded conservatively, because frame
  teardown before a tail jump would leave that pointer argument dangling.

Eligible call sites emit native tail jumps after normal epilogue/frame
teardown:

- **Direct x86-64 (stack and SSA paths)** pop the shadow frame, load arguments
  from the current frame slots/vregs, restore any saved callee-saved registers,
  restore `rsp`/`rbp`, and `jmp` to the callee symbol (leaving the callee's
  return in `rax`/`xmm0`). Deterministic receipt:
  `DirectX64SizeStats.tail_calls_native`.
- **Fast x86-64** flushes cached slot values, pops the shadow frame, reloads
  register arguments, restores dirty callee-saved registers, tears down the
  frame and emits a `jmp rel32`; receipt: `FastDevStats.tail_calls_native`.
- **Direct/fast AArch64** pop the shadow frame, load `x`/`d` arguments, restore
  `x29`/`x30` and `sp`, and `b` to the callee without touching `x30`, so the
  callee returns directly to the original caller; receipt:
  `DirectArm64Stats.tail_calls_native`.
- **Direct RISC-V 64** loads `a0..a7`, destroys its own `s0`/`sp` frame without
  reloading `ra`, and emits `jal x0, callee` (keeping the caller's `ra`);
  aggregate/f64/extern/>8-argument sites fail closed in the existing bounded
  backend analyzer or remain ordinary calls.
- **LLVM** emits `call void @lang_rt_frame_pop()` followed by
  `musttail call` and an immediate `ret` when the caller and callee have the
  exact same lowered LLVM signature and the callee is non-extern/non-sret.
  Non-matching, extern, aggregate or non-tail sites stay normal calls.

Unsupported aggregate, variadic, extern-aggregate, stack-argument (on the
direct register-only targets), defer-cleanup and non-tail sites are left as
ordinary calls; no placeholder or fallback tail jump is emitted, and a target
that cannot lower the IR still fails closed with `E0000`. Argument evaluation,
overflow/divide checks, stdout and trap codes are unchanged; as with inlining
and the optimizer trampolines, eliminated stack frames do not appear in trap
backtraces. `tests/backend/test_optimizer_backends.py` verifies native jumps
(asm/LLVM IR), deep constant-stack execution and trap parity on
direct/fast/LLVM/AArch64-QEMU/RISC-V emulator, plus malformed/negative
eligibility cases.

## Affine induction strength reduction (`-O2`/`-O3`)

For canonical straight-line counted loops (`label; iv; limit; cmp; branch;
body; update blocks...; jmp`), the latch suffix may contain one or more
adjacent canonical update blocks (`u = u +/- literal`) for the loop's
induction variables, including derived/auxiliary induction variables such as
`j = j + 2` next to `i = i + 1`. Each adjacent `u * k` (`k` literal either
operand order, or a loop-invariant local multiplier with unit-magnitude
effective step) is replaced by a loop-carried `$aff<N>` accumulator. The
header must have no incoming edges other than fallthrough and the loop latch,
the body has no labels/branches/returns/calls, and no body store to any
induction variable or to a local limit (nor to a symbolic multiplier). The
latch delta is `k * step_u` for `ADD` and `-(k * step_u)` for `SUB`, computed
exactly in the induction variable's integer type. Accumulators are keyed by
`(induction variable, multiplier)`, so derived counters with the same
multiplier keep independent recurrences.

Two lowering paths share the same matcher:

- **Literal initial value and limit (proof-gated)**: bounded static
  simulation (at most `AFFINE_MAX_ITERS = 65536` iterations) proves every
  original `iv * k` value, the extra post-latch product, and the delta fit
  exactly in the declared integer type. The `$aff` initializer is placed
  before the header and one accumulator update is placed at the latch.
  Zero-trip loops, overflowing products, loops whose trip count exceeds the
  bound, and calls inside the body stay untouched.
- **Non-literal initial value or limit (exact peel)**: the preamble evaluates
  the original condition, the peeled first iteration computes the original
  checked `MUL` at the original multiply site and saves it in `$aff`, then
  the main loop updates the accumulator with a checked `ADD` of the exact
  delta at that same source position. Because `prev + delta` equals the
  original `u * k` mathematically, the checked `ADD` traps `R0002` exactly
  when the original `MUL` would, after the same preceding body side effects;
  a zero-trip loop only runs the preamble condition and cannot gain a trap.
  The condition, latch updates and backedge are copied verbatim; the original
  loop label moves to the main header. This path is restricted to signed
  integer induction types, where checked `ADD`/`MUL` traps agree across the
  VM and all native backends, and requires each literal delta to fit.
  Distinct multipliers in the same loop share one `$aff` temporary.

- **Symbolic multipliers (exact peel)**: `u * m` where `m` is a loop-invariant
  local and `u`'s effective step magnitude is one (for example `i = i + 1`
  or `i = i - 1`) uses the same peeled protocol. The first product still runs
  the original checked `MUL`; the main loop advances the accumulator with the
  checked `ADD`/`SUB` of `m` at the original multiply site. No intermediate
  `m * step` product is formed, so overflow traps occur exactly where the
  original multiply would; `m` is reloaded each iteration from its invariant
  local slot. Symbolic multipliers with other step magnitudes and symbolic
  steps are not rewritten (their `m * step` proof remains open).

Static literal-bound lowering is used only when every candidate multiplier is
literal and every candidate induction variable has a detected literal initial
value; derived variables with non-literal initialization and all symbolic
multipliers take the exact peeled path.

- **Multiply-derived induction variables (`j = i * k`)**: adjacent latch
  update blocks may include a multiply-derived assignment of the form
  `LOAD i; PUSH k; MUL; DUP; STORE j; POP` (`k` literal, either operand order).
  The loop is canonicalized only when the base `i` is another canonical
  induction variable of the same integer type whose latch update executes
  before the derived assignment (`i = i +/- s` then `j = i * k`), `k * s`
  fits the declared type, and the preheader proves the invariant
  `j == i * k` either by a matching `j = i * k` initialization or by both
  locals holding literals satisfying the relation. The derived variable then
  has an exact additive step `k * s`, so it participates in loop conditions
  (`while j < limit`) and in `j * m` / `i * m` strength reduction just like a
  canonical latch variable. Traps remain at the original latch multiply and
  at the checked accumulator add/multiply sites; the peeled path keeps the
  first body multiply exact. Rejected forms (missing preheader proof, base
  updated after the derived assignment, non-literal/non-fitting multiplier,
  or a derived base) leave the loop untouched. Receipt:
  `affine_multiply_derived_ivs` (multiply-derived latch IVs canonicalized by
  an applied loop transform).

- **Multiply-derived chains (`j = i * k1; h = j * k2`)**: derived latch
  updates are resolved in dependency order up to `AFFINE_MAX_IVS`, requiring
  each base update to execute before its derived update and each checked
  `effective_step * k` product to fit the declared type. Every link is proved
  at the preheader either directly (`h == j * k2`) or, when dead-store cleanup
  removed an intermediate local's entry store, via the exact transitive
  literal relation against the chain root (`h == i * (k1*k2)`). A derived
  local whose entry value is never read before its own latch update has no
  entry-relation obligation; such chains become exact additive recurrences and
  participate in body multiply reduction, loop conditions and array/address
  scaling (`a[k]`, `i * 4 + j`) just like single-link derived IVs. Reverse
  latch order, missing root relation, overflowing chain multipliers/steps or
  read-before-update locals without a proof leave the loop untouched.
  Receipt: `affine_derived_chains` (derived IVs whose base is also derived).

Because the literal-path latch update is placed after the canonical
increment, a later 2x partial-unroll pass declines the transformed loop
rather than duplicating the update.

Receipts: `affine_strength_reductions` (replaced multiply instances),
`affine_temporaries`, `affine_peeled_loops` (loops lowered through the exact
peeled path), `affine_derived_reductions` (reductions on induction variables
other than the loop-condition variable), and `affine_symbolic_reductions`
(reductions with a symbolic local multiplier).

## Nested counted-loop unrolling (`-O2`/`-O3`)

After an inner counted loop is fully unrolled, the driver runs the cleanup
fixpoint (which removes now-unused labels/jump trampolines) and retries loop
unrolling up to eight deterministic rounds. This lets a straight-line outer
counted loop become eligible once its inner loop has disappeared, within the
existing per-loop 8-iteration / 32-body-instruction and 4096-instruction
function bounds. Trap rejection rules are unchanged: any loop whose
intermediate increments could overflow or trap is never unrolled.


## Shared range/check-elision analysis

`src/ir/ssa.c` computes per-instruction proof flags shared by every backend
and by optimizer assert/contract elision. In addition to constant/copy and
branch-refined interval analysis over CFGs, the current pass:

- proves `LANG_IR_PROOF_INDEX_BOUNDS` for `LARRAY_ADDR` element addresses
  against the static array length (direct x86-64, fast x86-64, direct/fast
  AArch64 where proof consumption is wired, and LLVM now elide the redundant
  bounds check);
- validates pointer/view/address-taking IR in the SSA CFG stack checker
  (`LADDR_LOCAL`/`LADDR_GLOBAL`/`LFIELD_ADDR`/`LARRAY_ADDR`/`PTR_*`/`VIEW_*`),
  so functions using local views no longer drop to the conservative linear
  range fallback;
- tracks address-taken locals per local slot instead of invalidating every
  local on any `LADDR_LOCAL`: taking an array element address preserves
  scalar loop-counter ranges, and only pointer/view writes or calls reset
  locals whose address actually escaped. Address computation/reads
  (`LARRAY_ADDR`, `PTR_LOAD`, `VIEW_GET`, `VIEW_INDEX_GET`) do not invalidate
  unrelated counters.

Together with interval multiplication and nested-loop branch refinement, this
proves bounds and signed-overflow checks for nested counted loops whose indices
are multiply-derived/address-scaled (`i * 4 + j`, `idx * 2 + j * 4`) when the
guards bound the components, while out-of-range/unknown guards stay
fail-closed. Receipts: `tests/unit/test_ssa.c` (LARRAY_ADDR in/out of range,
nested multiply-derived index bounds and multiply overflow proofs) and
`tests/backend/test_optimizer_backends.py` cross-backend address-scaling
execution parity.

## Packed loop vectorization (`docs/vectorize.md`)

Backend lowering shares one conservative counted-loop matcher
(`src/backend/vector_loop.c`): direct x86-64 emits VEX/AVX2 four-lane packed
loops when runtime CPUID/XGETBV detects AVX2 and falls back to baseline SSE2
two-lane loops otherwise, while direct AArch64 emits NEON two-lane packed
loops for the same pure-expression grammar, with constant-splat stores,
scalar tails, exact signed-overflow trap parity (`R0002`) and scalar fallback
for unsupported ops (integer division/modulo, general reductions, dynamic
bounds, calls/branches). AVX2 additionally vectorizes `i32`/`i64`/`f64` (and
unsigned integer) comparisons into canonical bool arrays; SSE2 hosts keep
those loops scalar. A second matcher shape lowers canonical integer
`i32`/`u32`/`i64`/`u64` min/max reduction loops (`if a[i] < m { m = a[i]; }`
and equivalent orientations) with associative/idempotent packed compare-
select lanes, scalar horizontal combine/tails, u64 sign-bit bias, no
arithmetic traps to reorder, and explicit scalar fallback for SSE2/counts
below four/f64/sums/unsupported bodies. The ISA can be pinned with
`LANG_X64_VECTOR_ISA=auto|sse2|avx2` (invalid or unsupported requests fail
closed with `E0000`). Both backends publish deterministic `loops_vectorized` /
`vector_packed_elements` / `vector_tail_elements` / `vector_loop_bytes`
receipts, x86-64 AVX2-specific `vector_avx2_loops` /
`vector_avx2_packed_elements` / `vector_avx2_loop_bytes`, and
`vector_reduction_loops` / `vector_reduction_elements`; see
`docs/vectorize.md` for the lane-semantics subset, dispatch/override policy
and test coverage. AArch64/SVE, SSE2 packed min/max, integer/f64 sum
reductions, f64 min/max reductions (NaN/order-sensitive), in-binary multi-ISA
dispatch and formal translation-validation certificates remain open under
OPT-3.

## Formal verification slice (`proofs/lean/OptimizerSemantics.lean`, `OptimizerProofs.lean`)

A Lean model of the scalar CFG stack IR now formalizes and proves
semantics preservation for a core slice of these passes:

- constant folding and algebraic/DUP identities across typed bodies
  (`foldBody_sound`, `observeFuel_foldCfg`);
- intra-block copy propagation (`copyPropBody_sound`,
  `observeFuel_copyPropCfg`);
- dead pure-instruction elimination and unused-local store elimination
  (`deadPureBody_sound`, `observeFuel_deadPureCfg`,
  `observeFuel_elimUnusedStore`);
- branch inversion / literal-branch folding, jump-to-fallthrough and
  branch-to-fallthrough cleanup, and unreachable-block neutralization
  (`observeFuel_branchCleanup`, `observeFuel_flowCleanup`,
  `observeFuel_deleteBlock`);
- well-typed preservation for each transform and closure under finite
  composition (`OptStep`, `star_observes`, `star_wellTyped`, `star_haltsWithin_iff`, `star_diverges_iff`).

The observation semantics is fuel-indexed (`observeFuel`) with returned
values, traps/faults, stuck steps and nontermination represented explicitly;
proofs cover both typed and malformed/trap outcomes and exact step budgets for
the one-step transforms (dead-block neutralization and body passes preserve the
same fuel bound). `#guard` examples in `OptimizerSemantics.lean` exercise the
executable transforms and `tests/lean/test_optimizer_semantics.sh` checks the
proof modules without `sorry`/`admit`/new axioms.

Scope is intentionally narrower than `src/ir/optimize.c`: the Lean model uses
basic blocks and does not model linear compaction/label renumbering, cross-block
constant propagation, global CSE/value numbering, inlining, self/mutual tail-call
lowering and trampoline state, scalar replacement, range-proof/check elision,
derived/symbolic affine strength reduction, or loop unrolling/LICM. Unreachable block deletion is modelled by
replacing the dead block with an empty well-typed self-loop at the same label
(table layout unchanged), not by list compaction. It is a proof about the
formal model, not a refinement proof of the C optimizer implementation.

## Profile-guided IR hot/cold block layout (`--ir-profile`, `-O1`..`-O3`)

`lang build --ir-profile=PATH` (and the explicit
`lang_ir_optimize_module_profile` API) feeds a deterministic textual execution
profile into the shared typed stack IR after the normal optimizer passes. The
format is versioned and line-oriented; blank lines and `#` comments are
ignored:

```
lore-ir-profile v1
function branchy
entry 1000
block 0 990
edge 0 1 900
edge 0 2 90
call helper 3
end
```

`entry <count>` supplies the function entry/call count (also the entry-block
count), `block <label-id> <count>` supplies a count for the block whose IR dump
label is `L<label-id>` (decimal label id), `edge <from-label> <to-label>
<count>` supplies the executed count for one CFG edge (conditional branch
target or fallthrough), and `call <callee-name> <count>` supplies the number
of direct calls from the section function to `<callee-name>`. Each
`function <name>` section ends with `end`. Counts are unsigned decimal 64-bit
values; `edge` and `call` records are optional per function, so legacy v1
profiles with only `entry`/`block` records remain accepted unchanged, while a
section must still contain at least one count record. The parser is strict
about the header version, token counts, unsigned bounds, duplicate
functions/entries/blocks/edges/calls, unterminated sections, empty function
sections, unknown directives and unreadable files; the layout pass additionally
fails closed on unknown functions/labels/call targets, calls not present in the
caller, and edges that are not actual CFG edges. Every malformed or unsupported
profile fails closed with the registered `E0372` diagnostic (never silently
ignored), and a profile with `-O0` is rejected as well. The pass preserves all
instruction line/column metadata for debug line mappings; only explicit jumps
and branch inversions are inserted where fallthrough changes.

After block/edge parsing, the pass propagates branch weights with
deterministic flow conservation over the basic-block CFG: explicit profile
edge counts take precedence over proportional distribution (an unspecified
sibling edge receives the remaining block count), known block counts seed the
entry and profiled blocks, each known conditional block distributes its count
over successors in proportion to known successor weights (equal split when
neither successor is known), unknown blocks accumulate incoming edge weights
(including explicitly profiled edges), and single-successor blocks forward
their full count. The bounded 16-round fixed point is saturated and
independent of hash/pointer order.

Layout selection starts at the entry block and greedily places the highest
weighted unplaced successor next (tie-breaking by stable label id), starting a
new chain at the highest-weight unplaced block when the current chain ends.
The resulting hot/cold order puts hot paths contiguously and cold blocks at the
end. Conditional branches are canonicalized for the selected fallthrough: the
branch is kept when the original fallthrough is next, inverted (`jz`/`jnz` and
target label) when the hot branch target becomes next, or followed by an
explicit `JMP` to the original fallthrough when neither successor is next;
non-terminating blocks similarly get an explicit `JMP` when their original
fallthrough is no longer adjacent. Unlabeled fallthrough blocks receive a
fresh deterministic label when needed; label ids are not renumbered while a
profile is active so profile keys remain stable across repeated optimizer runs
and repeated compiles. Bytecode/VM and every native/LLVM backend consume the
same laid-out IR.

After block layout, the pass deterministically orders module functions by
profile weight (entry count, then incoming call count, then block/edge totals),
stable by current module order on ties. Function reordering rewrites direct
call and function-address indices, `init_functions`, and preserves all call
targets so every shared-IR backend emits the reordered object layout
consistently; a second run with the same profile is a no-op.

All profile layout counters are published in `LangIrOptimizeStats` and remain
zero when no layout change is applied (including repeat runs): `pg_layout_functions`,
`pg_layout_blocks_reordered`, `pg_layout_jumps_added`,
`pg_layout_branches_inverted`, `pg_layout_fallthroughs_selected`,
`pg_layout_hot_blocks`, `pg_layout_cold_blocks`, `pg_layout_branch_weights`,
`pg_layout_profile_blocks`, `pg_layout_profile_edges`,
`pg_layout_profile_calls`, and `pg_layout_function_reorders`. Without
`--ir-profile` no layout code runs and outputs remain byte-identical to the
baseline optimizer; with a profile, repeated builds/IR dumps/binaries are
byte-identical and re-optimizing the same module is idempotent. Exact stdout,
exit status, trap codes and register/drop order are preserved under profile
layout across direct x86-64, fast x86-64, direct AArch64 (QEMU) and LLVM,
including trapping and deferred branches.

Limits: profiles supply entry/block/edge/direct-call counts only (no sampled
PCs, indirect-call counts, or per-function size thresholds); keys blocks by IR
label ids so the profile must be generated for the same source and optimization
level (runtime `--profile-out` builds preserve lowering label ids to match
guided `--ir-profile` builds). LLVM's separate PGO/AutoFDO/BOLT pipeline remains
orthogonal; this layout pass also runs on the shared IR before LLVM emission
when `--ir-profile` is given.

## Runtime profile collection and deterministic merging

`lang build -O1..-O3 --profile-out=PATH` instruments the optimized shared IR
with deterministic entry/block/edge/call execution counters and emits a normal
native executable whose semantics, stdout, exit status, trap codes and
`defer`/`drop` ordering are unchanged. Instrumentation adds zero-initialized
`U64` counter globals, increments the entry and each explicitly labeled basic
block at block entry, assigns deterministic fresh labels to unlabeled logical
blocks (matching the layout pass), counts each conditional branch's target and
fallthrough edges through a local out-of-line trampoline (fallthrough counts
execute before the next block label so jumps skip them), and counts each direct
call site per `(caller, callee)` pair before the call (counter overflow on all
records fails loudly through the registered `R0004` contract trap). It appends
a small IR decimal-formatting helper plus a `main` wrapper and writes the
canonical `lore-ir-profile v1` entry/block/edge/call text to the embedded
`PATH` after the original `main` returns normally. Before entering the original
`main`, the wrapper removes any stale file at `PATH`, so a trapping, `os_exit`,
or early process exit leaves no old profile behind. Runtime profile builds
preserve lowering label ids (`lang_ir_optimize_module_profile_opts(...,
preserve_labels=1)`) so the collected label/edge keys match guided
`--ir-profile` builds. The generated helper uses only existing IR ops and
`str_concat`/`os_file_write`, so the same instrumentation works on direct
x86-64, fast x86-64, direct AArch64, fast AArch64 and LLVM;
`--backend=riscv64` rejects `--profile-out` with an explicit usage error
(exit 2) because that bounded backend does not support the required shared
string/OS builtins. Instrumented binaries automatically select the shared
runtime; the current instrumentation is not thread-atomic (single-threaded
deterministic programs only), is rejected with `--emit`, multiple inputs, and
combined `--ir-profile`, and embeds `PATH` in the executable/cache key so
repeated builds remain byte-identical for the same `PATH`.

`lang profile merge [-o PATH] PROFILE...` (also `--out PATH`/`--out=PATH`)
parses every input strictly with the same `lore-ir-profile v1` parser, sums
entry, block, edge and call counts (missing records contribute zero), sorts
functions by name, blocks by label id, edges by `(from,to)` and calls by callee
name, and writes canonical text to stdout or `PATH`. Malformed/unreadable
inputs, duplicate records, unknown call targets and counter sums that exceed
`UINT64_MAX` fail closed with registered `E0372`; merge output is byte-identical
regardless of input order and is accepted directly by
`lang build --ir-profile=PATH`, changing hot/cold block layout and function
order deterministically.
`docs/build.md`, `spec/tooling.md` and `spec/diagnostics.md` document the CLI
and error contract.

Receipts: `tests/unit/test_ir.c` covers legacy and edge/call parsing,
malformed directive/duplicate/unknown-edge/non-CFG/unknown-call failures,
merge summation/sorting/canonical text for entry/block/edge/call,
counter-overflow failure, edge-directed layout and hot-function reorder
determinism/idempotence, instrumentation helper/wrapper shape, verifier
validity and invalid output-path `E0372`; `tests/backend/test_optimizer_backends.py`
covers loop/branch/entry counter values, edge counts per branch source, call
counts, repeated build/profile determinism, multiple-run merging with different
argument-driven trip counts plus merge order-independence/idempotence, legacy
profile compatibility, runtime-profile feedback layout and function-order
changes with deterministic guided builds across direct/fast/LLVM/AArch64,
malformed/duplicate/unknown/overflow/missing diagnostics, guide-time profile
overflow, trap/defer parity with stale-profile removal on traps, and fail-loud
`riscv64`/`--emit`/combined `--ir-profile` rejections;
`tests/cli/test_build_cli.py` covers canonical profile merge CLI output and
legacy/malformed CLI compatibility.

## Backend integration and parity

Because CSE/GVN, self tail-call elimination, affine induction reduction and
nested unrolling all operate on typed stack IR before SSA/backend lowering,
every backend (direct x86-64, direct AArch64, fast x86-64 and LLVM) consumes
the same transformed IR. The range-proof/check-elision passes and backend trap
stubs keep overflow, bounds, divide-by-zero and contract traps at the same
semantic positions; native backend tail-call lowering is an independent
per-backend ABI transform for tail sites that reach codegen (including `-O0`/
`-O1`, extern scalar calls the optimizer leaves alone, and sites outside the
optimizer's scalar loop/trampoline rewrite).

The fast x86-64 backend also fixes its fused RIP-relative immediate
global-store relocation: the 11-byte `movq imm32, sym(%rip)` template ends
four bytes after the displacement field, so its PC-relative fixup uses an
addend of `-4`/`-8` consistently for executables, objects and assembly.
Without that, initialized globals stored `7` four bytes past the global slot
and read back as zero; this is exercised by the global-load GVN parity tests.

Tests and receipts:

- `tests/unit/test_ir.c`: CSE local/global stats, determinism, idempotence and
  trapping-expression parity; commutative operand canonicalization and f64
  order preservation; read-only vs mutated/call-killed global-load GVN;
  self tail-call stats, defer rejection, deep constant-stack recursion, trap
  parity and determinism; direct/mutual tail-call stats, defer rejection,
  argument-order/trap/deep constant-stack parity, idempotence and
  determinism; naive/affine/nested loop stats, overflow rejection,
  zero-trip rejection and execution parity; exact peeled non-literal affine
  stats, decrement delta, zero-trip preservation, idempotence, determinism
  and trap parity; derived-IV and symbolic-multiplier affine stats,
  idempotence, determinism, overflow trap parity and min-size parity;
  multiply-derived latch IV (`j = i * k`) condition/body reduction stats,
  idempotence and overflow trap parity; strict `lore-ir-profile v1` parser
  malformed-case rejection, `E0372` unknown/missing profile failures,
  profile-guided hot/cold layout receipts, no-profile receipt zeroing,
  repeat determinism/idempotence, and stdout/trap/defer parity; plus
  deterministic profile merge summation/sorting/overflow failures,
  runtime instrumentation helper/wrapper verifier checks, and multiply-derived
  chain reduction stats/idempotence/determinism/trap parity plus the direct
  x86-64 native tail-jump receipt.
- `tests/backend/test_optimizer_backends.py`: builds positive and trapping
  fixtures (including mutual tail recursion, symbolic affine and mutual tail
  trap) at `-O0`/`-O2` for direct x86-64, fast x86-64, LLVM and (with QEMU)
  direct AArch64, comparing stdout/exit/trap code with the VM and checking
  deterministic `-O2` binaries and IR dumps. It also validates native tail
  lowering at `-O0`/`-O1` (direct x86-64 `jmp`/AArch64 `b`/RISC-V `jal x0`
  structural asm checks, LLVM `musttail`, deep constant-stack recursion and
  trap parity on direct/fast/LLVM/AArch64-QEMU/RISC-V emulator), negative
  eligibility (aggregate/extern-aggregate/non-tail/defer/stack-argument sites
  stay ordinary calls; RISC-V fails closed), affine derived-chain and
  address-scaling parity across direct/fast/LLVM/AArch64, and builds a
  deferred/trapping branch fixture with `--ir-profile`, checks hot/cold layout
  IR changes,
  repeat-build byte identity for IR and every backend executable, cross-backend
  parity/trap/defer preservation, and `E0372` failures for malformed, missing
  and `-O0` profile invocations; runtime `--profile-out` collection, merging
  across runs, feedback-guided layout determinism, trap/defer parity,
  stale-profile removal on trap, and fail-loud unsupported/combined modes.
- `tests/differential/corpus/optimizer_tail_cse.lore`,
  `optimizer_tail_trap.lore`, `optimizer_mutual_tail.lore`,
  `optimizer_affine_trap.lore`, `optimizer_affine_derived_symbolic.lore`,
  `optimizer_cse_global_comm.lore`, `optimizer_affine_peeled.lore`,
  `optimizer_affine_peeled_trap.lore`, `optimizer_multiply_derived.lore`,
  `optimizer_profile_layout.lore`, `optimizer_profile_functions.lore`,
  `optimizer_derived_chain.lore` and `optimizer_address_scaling.lore`:
  direct-vs-LLVM differential fixtures
  (the optimizer fixtures also run at `-O0..-O3`).
- `tests/backend/test_direct.py` (`--min-size`/strength tests) and the full
  unit/backend/differential suites run in `scripts/gate.sh`.

## Remaining scope

- Native backend tail-call lowering now covers direct scalar register-only
  self/direct calls on direct/fast x86-64, direct/fast AArch64, direct RISC-V
  (raless `jal x0`) and LLVM (`musttail` with exact matching signature). The
  `-O2` direct/mutual tail predicates still use the shared IR trampoline (so
  deep recursion is constant-stack before backend lowering); extra live stack
  values below arguments, aggregate/variadic/aggregate-extern signatures,
  defer/drop-interposed calls and LLVM calls with non-matching or extern
  signatures remain ordinary calls/fail closed. `-O2` optimizer lowering is
  not a formal refinement proof of the native emitters, and trap backtraces
  reflect the optimized/tail-jumped frame shape.
- Multiply-derived latch IV chains (`j = i * k1; h = j * k2`) and their
  derived conditions/body/address scaling are handled with dependency-ordered
  preheader/root relation proofs (`affine_derived_chains`). Symbolic non-unit
  step magnitudes, symbolic loop steps with an overflow proof, symbolic chain
  multipliers, and multiply-derived expressions beyond literal multipliers
  remain open; literal-initialized derived latch variables, symbolic unit-step
  multipliers, and non-literal initial values/limits are handled today.
- Profile-guided IR layout covers deterministic block reordering, explicit
  branch-edge weighting, branch-weight propagation, fallthrough selection and
  stable function reordering from entry/block/edge/call profiles; runtime
  entry/block/edge/call collection (`--profile-out`) and deterministic profile
  merging (`lang profile merge`) are implemented for direct/fast/AArch64/LLVM
  with legacy v1 compatibility. Remaining: indirect-call profiling,
  atomic/thread-safe counter updates for concurrent programs, trap/early-exit
  profile flushing, profile keys that survive optimizer label changes across
  optimization levels, and more compact block-key schemes.
- Local aggregate scalar replacement covers non-escaping local
  struct/fixed-array/nested locals and, at `-O2`/`-O3`, aggregates passed to
  small inlined callees (the callee body becomes local and is then replaced).
  General interprocedural parameter/return flattening across non-inlined,
  exported or extern ABI functions, dynamic local-array indexing, and
  address-taken/escaped aggregates remain open because changing exported
  signatures would alter the documented ABI.


## Runtime/helper fast paths and code-size reductions

A low-risk runtime/backend slice targets helper-call and copy/comparison
overheads without changing IR semantics:

- **Direct x86-64 inline string helpers**: `__lang_rt_str_eq`,
  `__lang_rt_str_cmp`, and `__lang_rt_str_concat` are emitted only when the
  module contains a corresponding string comparison or concat operation
  (`LIR_ADD` with `str` type, `LIR_B_STR_CONCAT`, or string `EQ`/`NE`/ordering
  comparisons). Equality and ordering compare 8-byte chunks while at least 8
  bytes remain and then use a byte tail; equality keeps the exact length
  check and ordered comparison keeps the unsigned byte first-difference and
  length tie-break semantics. Concatenation keeps the existing `rep movsb`
  copies and allocation/overflow fatal paths. On the perf-gate fixture this
  removes unused helper bodies from modules without string operations
  (`direct/O0` code bytes 2802 -> 2451; optimized 2788 -> 2437) while leaving
  trapping/allocation behavior unchanged.
- **AArch64 embedded helpers (direct + fast)**: `__lang_rt_memcpy`,
  `__lang_rt_str_eq`, and `__lang_rt_str_cmp` replace the previous
  aligned-word byte-emulation sequences with `ldrb`/`strb` byte accesses and
  unaligned 8-byte `ldr`/`str` chunk loops with byte tails (AArch64 permits
  unaligned normal-memory access). Concatenation continues to call the
  embedded `memcpy`. This reduces embedded helper code and byte-load
  instruction count while preserving equality/ordering/concat results;
  arm64/fast-arm64 perf-gate fixture `code_bytes` dropped by 40 bytes in the
  O0/O1/O2/O3/min-size-O3 cases.
- **Shared runtime (`src/runtime/librt_x64.S`, `librt_arm64.S`)**: per-thread
  magazine alloc/free fast paths check the TLS-ready flag/thread pointer
  directly (falling back to the lazy bootstrap only once), x86-64 saves only
  `rbx` on the magazine path, and string equality/ordering use 32-byte
  unrolled chunk loops with 8-byte and byte tails (first-difference byte
  ordering preserved). `lang_rt_memcpy`/`memset` have exact-range overlapping
  small-copy specializations for lengths up to 32 bytes (never reading or
  writing outside `[0,len)`), 32-byte streaming loops on AArch64, and keep
  forward `rep movsb`/`rep stosb` for larger x86-64 copies. Bounded-channel
  ring slots store payloads of at most 8 bytes inline (zero per-message
  heap allocation) while larger payloads remain heap-owned; capacities that
  are powers of two use mask indexing and other capacities keep the exact
  division fallback, preserving the logical bound and FIFO/MPMC protocol.
  Mutex lock/trylock cache the owning OS thread's kernel tid in its TCB
  (`TCB_OS_TID`) so uncontended acquisition avoids a `gettid` syscall. The
  prior shared-host helper receipt is
  `benchmarks/runtime/results/runtime-helpers-x64.json`
  (`str_eq` 5.42x, `str_cmp` 8.61x, alloc/free ~1.03x); the current
  allocation/copy/synchronization receipt is
  `benchmarks/runtime/results/runtime-alloc-sync-x64.json`
  (`str_eq` 1.69x, `str_cmp` 1.62x, small copy 1.82x, channel 1.57x,
  mutex 2.80x; identical checksum `97750c4bc5da4eef`, noisy shared host,
  timing informational).

Validation: `tests/runtime/test_runtime_opt.py` (boundary lengths/offsets,
canaries, allocator accounting, double-free/realloc, channel inline/heap
sizes/caps/FIFO/full/wrap/leak accounting, fork-checked trap/fatal exit
codes/diagnostics), `tests/backend/test_runtime_strings.py`
(VM/direct/fast/LLVM/QEMU-arm64 + shared-runtime string parity and
`R0001`/`R0002`/`R0003` trap parity), `tests/runtime/test_librt.py`,
`tests/runtime/test_librt_arm64.py`, backend direct/fast/arm64/fast-arm64
suites. Limits: no formal refinement of the modified assembly or C emitters
is proved; arm64 helper timing under QEMU is not claimed; LLVM links the
whole `librt_x64.S` text (its perf-gate fixture code bytes grew by 208 bytes)
and the perf-gate baselines at HEAD already contained pre-existing fast/llvm
regressions, so this slice does not claim a perf-gate pass or runtime/memory
superiority.
