# IR-Level `--min-size` Pass

`src/ir/min_size.{h,c}` implements a deterministic IR-level size optimization
pass for checklist item 14 (`plan/05-backends.md` §4). It consumes a verified
`LangIrModule` **before native emission** and shrinks the module so backends
never emit dead or duplicated code, globals, strings, locals or aggregate
types.

It complements, rather than replaces, the existing generic backend size pass
in `src/backend/size_pass.{h,c}` (see `docs/size-pass.md`). The IR pass works
on semantic functions, strings and globals; `size_pass` works later on raw
native bytes, sections and relocations (GC + ICF + compact layout) for
freestanding ELF writers. See [Integration with the backend size
pass](#integration-with-the-backend-size-pass).

## API

```c
#include "ir/min_size.h"

int lang_ir_min_size_module(LangIrModule *mod,
                            LangIrMinSizeStats *stats, /* optional */
                            LangIrIssueList *issues);  /* required, initialised */
void lang_ir_min_size_stats_init(LangIrMinSizeStats *stats);
```

- `lang_ir_min_size_module()` verifies the input, runs the pass, verifies the
  output and returns `0` on success or nonzero on failure. `issues` receives
  deterministic `E0000` diagnostics on failure.
- `stats` may be `NULL`. When non-NULL it is zeroed on entry and populated on
  success with:

| Field | Meaning |
| --- | --- |
| `functions_before/after/removed` | Function table size before, after and total decrease. |
| `functions_dead` | Unreachable functions removed (`removed = dead + folded`). |
| `functions_folded` | Duplicate reachable bodies folded into representatives. |
| `globals_before/after/removed` | Global table size and dead-global decrease. |
| `dead_global_stores` | `STORE_GLOBAL` instructions rewritten to `POP`. |
| `strings_before/after/removed` | String table size and total decrease (`removed = dead + deduped`). |
| `strings_dead` | Strings referenced only by removed code. |
| `strings_deduped` | Equal live strings merged. |
| `types_before/after/removed` | Type table size and unused non-primitive aggregate types compacted away. Primitives `0..7` are always kept. |
| `locals_before/after/removed` | Total local-table entries (including parameters) before/after and total decrease (locals of dead/folded functions plus pruned unused locals in surviving functions). |
| `instrs_before/after/removed` | Total instructions across functions (includes unreachable-block removal, branch/jump cleanup, dead-stack cleanup and dead-store lowering). `instrs_removed` is the net reduction (0 if cold layout added more synthetic labels than it removed). |
| `instrs_added` | Net instruction increase from synthetic cold-layout labels (`after - before` when positive, otherwise 0). |
| `jumps_threaded` | Jumps retargeted past label-only trampoline blocks. |
| `jumps_removed` | Unconditional jumps removed because their target is the fallthrough label. |
| `conditionals_folded` | Conditional branches to the fallthrough lowered to a stack-balancing `POP`. |
| `branches_inverted` | `NOT; JZ/JNZ` sequences rewritten to the opposite branch with `NOT` deleted. |
| `cold_blocks_moved` | Terminated cold blocks relocated after the hot code (early-return arms and skipped `else` arms). |
| `cold_branch_inversions` | Hot-fallthrough branch inversions that target a newly outlined cold arm (each adds one synthetic `LABEL`). |
| `cold_instrs_moved` | Instructions relocated by hot/cold layout. |
| `peepholes_applied` | Local size peepholes applied (`DUP;STORE;POP -> STORE`, identity local round-trip removal, `DUP;POP`, `NOT;NOT`, constant bool/branch folds). |
| `peephole_estimated_bytes_saved` | Deterministic conservative x86-64 byte-estimate receipt for the peephole rewrites above. |

The pass is deterministic: it is a pure function of the input IR, with no
timestamps, pointer ordering, randomness or host-endianness dependence.
Running it twice is a no-op on the second run.

Recommended pipeline order for the size profile:

```text
parse -> check -> lower -> verify -> optimize (-O/-Oz) -> min_size -> verify
      -> native backend emission
```

The optimizer is skipped at `-O0` and runs more aggressively at higher levels
(see `docs/build.md`). In particular `-O2/-O3` inlining and loop-invariant
hoisting can append locals, labels and preheader store/load instructions;
running `min_size` after the optimizer cleans up any newly unreachable code,
unused labels, strings or locals introduced by those transforms while keeping
the optimized execution hot path. The optimizer and `min_size` both re-verify
their input/output and are deterministic, so the combined pipeline is
deterministic for a fixed source and opt level. The IR min-size pass also
performs deterministic hot/cold block layout (moving early-return and
skipped-else cold arms after hot code) and branch inversion, with stats
documented below.

## Pass pipeline

The pass runs these deterministic stages. The dead-stack/dead-global/string
stages iterate to a fixed point so exposing a new unused global or string in
one stage is handled in the same invocation, which keeps the pass idempotent.

### 1. Within-function unreachable blocks

Each defined function's CFG is traversed from instruction `0` (fallthrough
edges, label targets and conditional fallthrough). Instructions not reachable
are removed, preserving the relative order of the rest, and surviving labels
are densely renumbered with all `LABEL`/`JMP`/`JZ`/`JNZ` operands rewritten.
This deterministic cold-block removal runs before function reachability, so a
call that only existed in an unreachable block no longer keeps its callee
alive. Extern declarations have no body and are untouched.

### 1a. Local `-Oz` instruction-peepholes

Before layout cleanup (and even at `-O0 --min-size`, where the optimizer is a
no-op), each function is rewritten by semantics-preserving local peepholes:

- `DUP; STORE_LOCAL x; POP` becomes `STORE_LOCAL x` (the common compound
  assignment tail whose stack result is discarded; stack shape and local write
  are identical);
- `LOAD_LOCAL x; STORE_LOCAL x` is removed (round-trip identity on the same
  local);
- `DUP; POP` and `NOT; NOT` (bool) are removed;
- `PUSH_BOOL c; NOT` folds to `PUSH_BOOL !c`;
- `PUSH_BOOL c; JZ/JNZ L` folds to `JMP L` or is removed when the branch is
  statically not taken (condition evaluation is a literal push, so no side
  effect or trap is skipped).

The loop alternates these peepholes with cold layout, branch cleanup and
unreachable-block removal to a bounded fixed point, so removing a tail can
expose another local identity or branch cleanup in the same invocation. The
per-rewrite size receipt uses a fixed conservative x86-64 byte table
(`peephole_estimated_bytes_saved`) and is deterministic; it is an estimate
only, never used for correctness decisions.

### 1b. Branch layout / jump cleanup

A size-oriented CFG cleanup runs even at `-O0 --min-size` (where the optimizer
is a no-op) and is alternated with unreachable-block removal to a bounded
fixed point:

- jumps whose target label is resolved through one or more label-only
  trampoline blocks (`L: JMP M`) are retargeted to the final target;
- unconditional `JMP L` whose target label is in the immediate fallthrough
  label chain after the jump is deleted;
- a conditional `JZ/JNZ L` to that same fallthrough target is replaced with a
  stack-balancing `POP` (the condition value is still evaluated, only the
  branch disappears).

All three preserve evaluation order, trap behavior and stack shapes, and
threading can expose now-unreachable trampoline blocks that the re-run
reachability phase collects. In addition, a `NOT; JZ/JNZ` pair becomes the
opposite branch on the original boolean (the `NOT` is deleted; the branch is
the sole consumer of the boolean).

### 1c. Deterministic hot/cold layout

The pass then lays out cold basic blocks after the hot code, alternating with
branch cleanup and reachability to a bounded fixed point:

- A terminated (`RET`/`JMP`) cold block that is the forward target of a
  conditional branch and sits immediately after an unconditional `JMP` (the
  skipped `else` arm) is moved to the end of the function; the now-fallthrough
  `JMP` that skipped it is deleted by branch cleanup.
- A terminated unlabeled block immediately after a conditional branch, just
  before the branch target (the early-return cold arm), is moved to the end
  with a fresh `LABEL` while the conditional branch is inverted to target it.
  The hot continuation now falls through without taking a branch.
- A block is only considered cold when it is branch-free apart from its final
  `RET`/`JMP`, and the function tail is terminated, so reordering never changes
  fallthrough semantics. The transform drains cold blocks out of the hot
  region (a cold block with no hot block after it is left alone), which makes
  the layout idempotent; labels are compacted afterwards. Runtime
  trap/assert/contract error paths themselves stay as shared outlined
  `lang_trap_*` backend stubs (reported by `DirectX64SizeStats`).

### 2. Dead-stack cleanup, dead globals and strings (fixed point)

#### Dead pure stack expressions

A self-contained, pure stack segment whose only consumer is `POP` is removed.
The segment may consist of literal pushes, `LOAD_LOCAL`, `LOAD_GLOBAL`, `DUP`,
`POP`, `NOT`, `BITNOT`, integer bitwise operators, numeric/bool comparisons,
and arithmetic/unary operations that can be constant-evaluated with a proof
that they do not trap. Labels and any side-effecting or control-flow
instruction are barriers, so branch targets and observable behavior are never
crossed. This generalizes the old adjacent `PUSH_*; POP` cancellation to
`LOAD_LOCAL; POP`, `DUP; POP`, constant expressions such as
`PUSH 1; PUSH 2; ADD; POP` (when checked non-overflowing), etc.

The pass fails closed per operation:

- division/remainder by zero, signed `MIN / -1`, overflowing signed
  arithmetic, out-of-range shifts and casts are never removed;
- arithmetic whose operands are not proven constants is never removed (it
  could trap on overflow/underflow);
- constant signed and unsigned shifts are evaluated only when the count is
  proven non-negative and within the operand width; negative or out-of-range
  shift counts (R0002 traps) keep the expression;
- calls, builtins, memory/aggregate/string operations, stores, local/global
  writes and everything with potential allocation or trap behavior are kept;
- `LOAD_LOCAL`/`LOAD_GLOBAL` are pure reads, but their discarded expressions
  are only removed when the surrounding stack segment is self-contained and
  side-effect-free.

#### Dead globals

A global that is never the target of a reachable `LIR_LOAD_GLOBAL` is
unobservable: the IR has no pointers to globals and no other op reads them.
Every `LIR_STORE_GLOBAL` targeting such a global is rewritten to `LIR_POP`
(same stack effect), which preserves evaluation of the right-hand side,
including calls, traps and other side effects. The global entry is then
removed and remaining globals are densely renumbered. A side-effect-free
initializer/store RHS (for example a constant expression) then disappears via
the dead-stack cleanup on the next fixed-point iteration; a RHS containing a
call, trapping op or other effect is preserved.

**External visibility assumption.** `LangIrGlobal` has no linkage or export
attribute, so the pass cannot ask whether a global is externally visible.
It relies on the conservative structural rule above: only reachable
`LIR_LOAD_GLOBAL`/`LIR_STORE_GLOBAL` instructions in module function bodies
can name a module global. Extern declarations are bodyless functions
(verified to have zero instructions), there is no address-of-global op, and
every backend emits globals under internal/local names (LLVM `internal
global`, direct backends `lang_global_<index>`), so code outside the module
cannot observe or link against them. The decision is isolated in
`global_externally_visible()` in `min_size.c`; if IR ever gains an export /
linkage flag or a pointer-to-global operation, that predicate must treat such
globals as roots so they are never deleted. Writable globals are never merged
or value-deduplicated, and a global that is loaded anywhere in reachable code
is always kept.

#### Strings

Only strings referenced by `LIR_PUSH_STR` in surviving functions are live.
Live strings are merged by exact `(length, bytes)` equality into canonical
entries; the lowest original index represents each unique value. Dead and
duplicate entries are freed and `PUSH_STR` operands are renumbered densely.
Permissions and mutability are not an issue: IR strings are immutable
read-only constants, and the frontend already interns equal literals, so
merging produces identical value semantics. Running this after dead-stack and
dead-store cleanup means a string referenced only by a discarded literal
expression or dead initializer becomes dead and is removed in the same pass.

### 3. Unused local compaction

For each defined function, non-parameter locals not referenced by any
`LOAD_LOCAL`/`STORE_LOCAL` are removed from the local table. Parameters are
always preserved with their original indexes (`0..n_params-1`), name and
types, so function ABI/verifier parameter checks are unchanged. Remaining
locals are densely renumbered and all local operands rewritten; removed local
names are freed. This runs before function folding, so functions that differ
only by unused local-table entries can fold.

### 4. Reachability / function GC and identical function folding (ICF)

Function reachability is computed after unreachable-block removal and used by
the earlier dead-global/string stages to ignore code in unreachable functions.
Roots are the non-extern `main` function and, when `mod->has_init` is set,
`mod->init_func` (the synthesised global initializer called by startup before
`main`). A breadth-first traversal follows every `LIR_CALL` target; all other
functions are unreachable and removed here. Extern functions are kept alive
only when called (they are declarations with no body and are never folded).
If no non-extern `main` exists, the pass fails closed with an `E0000` issue
without modifying the module.

Reachable defined functions are folded when they have equal:

- `ret_type`, parameter count and parameter types;
- local count and local types (local names are not semantically observable);
- label count;
- canonical instruction streams: opcode, type and operand fields, with
  `f64` compared by bit pattern and line/column debug metadata ignored.

Call operands are compared by greatest-fixed-point partition refinement:
functions start in one class, then classes are refined using canonical call
targets (target class for defined functions, original index for extern
declarations) until no class splits. This handles recursive and mutually
recursive clones correctly: two structurally identical recursive functions
fold into one, with calls rewritten to the representative.

The representative is the lowest input index in the class, **except** that
`main` is always chosen as its class representative so native backends can
still find the entry function by name. `mod->init_func` is rewritten when the
initializer folds or moves. All surviving `LIR_CALL` targets are remapped to
their new dense indexes; dead and folded function bodies are freed.

### 5. Unused type compaction

Starting from every type referenced by surviving globals, function
signatures/locals and instructions (including extern declarations because
their ABI signature is observable), the pass transitively marks referenced
aggregate types through array element, struct field and enum payload types.
Unreachable non-primitive entries are freed and the remaining type table is
compacted in original order; all references in globals, function signatures,
locals, instructions and type definitions are renumbered. Primitive types
`0..LANG_IR_PRIM_COUNT-1` are never removed and keep their fixed indexes
(0..7). The IR has no exportable type-layout/linkage metadata; backends emit
only used code/data, so removing an unreferenced aggregate type entry does not
change runtime semantics. If future IR gains externally visible type metadata
or cross-module layout exports, that must become a GC root in
`phase_types()` just like the global caveat above.

## Safety and fail-closed behaviour

- `lang_ir_verify_module()` runs before the pass. Invalid IR (bad opcodes,
  out-of-range table indexes, stack/type errors, malformed control flow)
  returns nonzero with deterministic `E0000` issues and leaves the module
  untouched.
- The pass runs `lang_ir_verify_module()` again after transformation; any
  failure returns nonzero so the caller discards the result.
- Semantics preserved by construction:
  - unreachable-block removal only drops instructions not reachable in the
    function CFG, preserving reachable instruction order and remapping labels;
  - dead-stack cleanup only removes pure, side-effect-free segments whose
    operations cannot trap for the proven operand values; potential traps
    (division by zero, overflow, casts, bounds) and side effects stay;
  - dead function removal only drops code unreachable from `main`/init;
  - dead-global stores become stack-equivalent `POP`, preserving side
    effects/traps until dead pure stack cleanup proves the RHS safe;
  - string merging is exact-value and read-only;
  - unused local removal preserves all parameters/indexes and rewrites all
    local operands, with verifier validation afterwards;
  - function folding requires exact signature/body equivalence modulo
    recursive call classes and keeps `main`;
  - unused type removal preserves primitives, transitively keeps every type
    referenced by surviving entities and rewrites all type references;
  - hot/cold layout only moves whole branch-free `RET`/`JMP` blocks that are
    reachable branch targets, preserves explicit labels/edges, and adds at
    most one synthetic `LABEL` per early-return cold arm so the condition can
    branch to the outlined cold path while the hot path falls through.
- OOM or internal errors return nonzero with `E0000`. `stats` is zeroed on
  entry and only published on success, so failures never leave stale or
  partial statistics. Instruction totals and report subtractions are
  overflow-checked. Each stage allocates and validates before mutating, so a
  failing stage leaves its own input intact; earlier stages commit valid
  intermediate transformations, so on a late failure the module may be
  partially but still semantically equivalent. Callers must not continue
  compilation on a nonzero return.
- Dead-global elimination assumes globals (and unreferenced aggregate type
  entries) are module-private; no IR export attribute or address-of-global op
  exists (see [Dead globals](#dead-globals) and the type stage above).

## Integration with the backend size pass

`src/backend/size_pass.{h,c}` is a pure, generic pass over `SpInput`
(`SpSection`, `SpFunction`, `SpConstant`, `SpSymbol`, `SpReloc`), independent
of `LangIrModule`. It performs:

1. reachability/GC of functions, constants and sections from `entry_function`
   plus `SP_SYMBOL_F_ROOT`/`SP_SECTION_F_RETAIN` roots;
2. byte-level identical code folding and constant/string merging using
   relocation-aware greatest-fixed-point equivalence;
3. compact deterministic section layout (`CODE`, `RODATA`, `DATA`), alias and
   symbol rewriting, and a full byte/count `SpSizeReport`.

The two passes are intentionally layered:

- `min_size` runs **at IR level**, before native emission, so whole IR
  functions, globals, strings and instructions disappear before any backend
  encodes them. It is backend-independent (direct x64, LLVM, ARM64, future
  backends) and understands IR signatures, calls, globals and strings.
- `size_pass` runs **at native-data level**, after code generation, where
  functions have machine-code bytes and relocations and constants have raw
  bytes. It is the freestanding ELF layout/ICF stage and reports exact
  packed-image bytes.

The direct x86-64 backend now exposes per-function code segments (recorded in
`Cg.csegs`) and per-constant data symbols, and has a faithful internal
converter to `SpInput` inside `direct_x64_emit_executable_min_size_ex()`:
functions/runtime helpers/traps/startup become `CODE` functions, per-symbol
rodata/data/bss become constants, code fixups become PC32 relocations, data
descriptor pointers become ABS64 relocations, and `_start` is the GC root.
`size_pass_run()` drives GC, ICF/constant merging and compact layout; the
direct writer emits a compatible stripped `ET_EXEC` from the result (code +
rodata in the R+X segment, page-aligned R+W data, no debug/unwind/section
header table) and reports `DirectX64SizeStats`.  In the size profile,
immutable string descriptors (`{data pointer, length}`) are emitted in
`RODATA` rather than `DATA`, so read-only-only programs need no R+W page; the
writer also aligns the common R+X file base to the largest code/rodata section
alignment so each size-pass item keeps its required alignment.  For
`benchmarks/runtime/hello/lang/main.lore`, `lang build --min-size` now emits
248 bytes: `output_code_bytes=91`, `output_rodata_bytes=22`,
`output_data_bytes=0`, `output_payload_bytes=113`, `output_image_bytes=120`
(7 bytes layout padding), ELF header + one 56-byte R+X `PT_LOAD` header (120
bytes) and 8 bytes of file-base alignment to 0x80, with entry `0x400080`.
Previously the 16-byte descriptor stayed writable, forcing a second
page-aligned R+W `PT_LOAD` at `0x1000` and a 4112-byte file (two PT_LOADs:
`0x111` bytes R+X plus 16-byte R+W).  `lang build --min-size`
(and `--emit=elf`) uses this path; `lang build --min-size --emit=obj` uses the
IR pass plus per-function/per-constant object sections so link-time
`--gc-sections` / `--icf` / `--min-size` can collect/fold them individually.
`min_size`'s `LangIrMinSizeStats` still provides deterministic IR-level
counts, and `DirectX64SizeStats` provides the native section-level report.

## Tests

- `tests/unit/test_min_size.c` – strict C unit harness covering unreachable
  block/label removal, dead-stack cleanup covering known constants,
  unknown-operand safe identities (`x+0`, `x*0`, `x/1`, in-range shifts) and
  preserved trapping
  expressions (division by zero, overflowing/unknown signed arithmetic),
  dead-global store rewriting and init-expression cleanup, fixed-point
  string/global interaction, side-effect preservation, unused-local pruning
  with parameter preservation and renumbering, unused-type pruning with
  transitive references and renumbering, reachability GC of dead chains, dead
  and duplicate string handling, identical and recursive function folding,
  `main` representative preservation, verifier validity, determinism,
  idempotence, stats invariants and fail-closed invalid/missing-main IR.
- `tests/backend/min_size_harness.c` – end-to-end driver (frontend + direct
  x86-64 backend) exposing `stats`, `emit-asm` and `emit-exe` with/without the
  pass.
- `tests/backend/test_min_size.py` – compiles and runs the unit harness and
  end-to-end driver with the project's strict warnings-as-errors flags, then
  asserts reported reductions, smaller assembly/executable output, identical
  program stdout/exit status, deterministic output, and a freestanding
  `hello --min-size` regression: `<= 4096` bytes, one R+X `PT_LOAD`, zero
  writable data bytes, non-empty RODATA/byte receipt, identical rebuild bytes,
  and `hello\n` output/exit status.

Run:

```sh
python3 tests/backend/test_min_size.py
```

## Limitations / next steps

- Source lowering already performs source-item reachability and string
  interning, so on plain source programs the pass's main wins are unreachable
  block cleanup, dead constant/trap-free expression cleanup, function folding,
  dead-global/string removal, and unused local/type compaction for
  IR produced by earlier transforms/alternate consumers. It still provides
  full IR GC for consumers that hand it unfiltered IR.
- Dead-stack cleanup removes only self-contained pure segments ending in
  `POP`. Known-constant integer comparisons, boolean `NOT`, integer bitwise
  not/and/or/xor, and safe constant arithmetic extend the removable proof;
  overflow/div-by-zero/zero-divisor cases still fail closed. Unknown-operand
  identities with a literal safe RHS are also removable: `x+0`, `x-0`, `x*0`,
  `x*1`, `x/1`, `x%1`, and shifts by an in-range literal count (so the R0002
  count trap cannot fire). Arithmetic whose operands are both unknown
  (`x+1` can overflow), division/remainder with unknown/unsafe divisors, casts,
  array/string bounds checks, calls and all memory writes are still kept. It
  is not a general `-Oz` optimizer or constant-folding pass; non-trapping
  proofs beyond these identities are left to earlier optimization passes.
- Unreachable-block removal is per-function CFG reachability; it does not
  propagate constants through branches or reorder/split blocks for profile
  layout. Branch cleanup does remove fallthrough jumps, fold
  branch-to-fallthrough conditionals to `POP`, and thread label-only
  trampolines, including at `-O0 --min-size`. All surviving reachable labels
  are preserved and compacted on dead-block removal; source-order layout is
  otherwise retained.
- Unused locals are non-parameter local-table entries with no
  `LOAD_LOCAL`/`STORE_LOCAL` reference. Write-only locals still referenced by a
  `STORE_LOCAL` are kept because stores may evaluate trapping/side-effecting
  RHS values.
- Unused type compaction removes non-primitive aggregate types with no
  reference from surviving globals/functions/instructions/types. Primitive
  types 0..7 are fixed and never removed.
- Functions are folded only when structurally identical; functions with
  different but equivalent instruction sequences are not canonicalised.
- Dead-global elimination cannot detect externally exported globals because
  the IR has no linkage/export attribute; it is only safe because backends
  currently keep globals module-private. Adding cross-module visibility to
  the IR requires extending `global_externally_visible()` first. The same
  caveat applies to externally visible type metadata if the IR ever gains it.
- Wired into the CLI: `lang build --min-size` applies this pass for the
  direct/ARM64/fast/LLVM emitters and `--emit=ir|asm|obj|elf`; for direct
  x86-64 executable/`--emit=elf` output the section-level `size_pass` then
  runs GC/ICF/compact layout (`direct_x64_emit_executable_min_size_ex`,
  `DirectX64SizeStats`, including `outlined_trap_functions` /
  `outlined_trap_bytes` receipts for surviving shared cold `lang_trap_*`
  stubs, `proof_checks_elided` for redundant checks removed by IR
  constant/range proofs, `isel_peepholes` / `isel_peephole_saved_bytes`
  for `-Oz` encoder peepholes: zero-extended 32-bit `movl` immediates, int8
  ALU immediates via `0x83`, count-1 shift encodings via `0xD1`, and SSA
  identity folds (`+0`, `-1` masks, `x^x`/`x-x`, `*0`/`*1`, `/1`, `%1`,
  shift-by-0), and
  `loops_vectorized` / `vector_packed_elements` / `vector_tail_elements` /
  `vector_loop_bytes`, AVX2 dispatch `vector_avx2_loops` /
  `vector_avx2_packed_elements` / `vector_avx2_loop_bytes`, and integer
  min/max reduction `vector_reduction_loops` / `vector_reduction_elements`)
  for safe packed loop vectorization/reductions documented in
  `docs/vectorize.md`), and
  direct objects plus `lang link --gc-sections` /
  `--icf` / `--min-size` provide per-function/per-constant link-time
  collection and folding.  Other backends do not consume `size_pass` yet.
  The direct min-size executable path keeps `.bss` symbols unmerged via
  unique model tags, never folds writable data, omits DWARF/unwind/section
  headers, and falls back to the normal direct executable if `size_pass.c` is
  not linked into a standalone harness.
