# Backend and IR Lean checks

Run `bash tests/lean/test_x64_lowering.sh` for the bounded x86-64
lowering/encoding refinement slice (15 `#guard` checks) and
`make proof-audit` to lint proof modules, verify the manifest theorem
signatures, compile every module with pinned Lean, run the kernel `#print
axioms` audit for manifest theorems, and write `build/proof-audit.json`
(dependency graph + coverage matrix). Run `make lean-proofs` to run the proof
audit plus the Lean proof modules and differential Lean-backend tests. Run
with the pinned toolchain from `lean-toolchain` (Lean v4.10.0).

## Modules

- `Abi.lean`, `Backend.lean` — composable ABI/layout model and backend lemmas:
  aggregate field layout, array/enum placement, scalar leaves and tag guards,
  SysV/AAPCS64 classification, overflow bounds, HFA boundaries, and
  PC-relative relocation bias invariance.
- `IrJson.lean` — typed Lean representation and strict decoder for the
  versioned JSON emitted by `lang build --emit=ir-json`. The gate parses real
  C-frontend output covering embedded-NUL strings, aggregates/enums, exact
  floating-point bits, and runtime contract instructions.
- `IrJsonCli.lean` — CLI wrapper for `IrJson.lean` (`lean --run IrJsonCli.lean
  < module.ir.json`).
- `SemanticsExtended.lean`, `SafetyExtended.lean` — extended formal semantics
  and safety proofs for strings with explicit bounds traps, checked/unchecked
  32/64-bit and narrow `i8`/`i16`/`u8`/`u16` integer casts with overflow traps
  and wrap/sign-or-zero extension, bit-exact f64 classification/comparison
  (Float-backed arithmetic documented), and immutable arrays with bounds traps.
- `OwnershipSemantics.lean`, `OwnershipSafety.lean` — executable ownership,
  borrowing, view-lifetime and partial-move abstract machine (frame slots,
  `.live fields`/`.boxed cell`/`.moved`/`.dropped`, shared/exclusive loans,
  view descriptors, frame exit and return-escape check), a fail-closed
  sequential ownership/borrow plan checker (`runPlanOp`/`checkOwnershipPlan`)
  preserving `OwnsOk` with no trap, with machine-checked
  move/use-after-move exclusion, partial-move field preservation and exact
  remaining-field drop lists, double-drop/double-free exclusion, loan conflicts,
  borrowed-owner move/drop rejection, view dangling/local-origin escape
  rejection, box-ownership preservation, and a bridge to
  `MemorySemantics`/`MemorySafety` (`HeapSlotsOk` and freed raw-pointer traps).
- `CleanupSemantics.lean`, `CleanupSafety.lean` — executable small-step scope
  cleanup machine for `drop`/`defer`/`errdefer` (LIFO defers with non-error
  `errdefer` skip, reverse-order drops, moved-binding skip, partial-move
  remaining fields, early-return/error/normal paths, trap abort), with proved
  exact cleanup trace formula, per-id defer exactness, field-drop exactness,
  path-uniformity, progress, terminal stuckness and exact step bound.  The
  scope limits (no VM/IR/native lowering refinement or source checker proof)
  are stated in the modules and `docs/lean-verification.md`. Also adds the
  fail-closed `checkCleanupPlan` done/no-trap gate, normal-exit trace and static
  repeat/loop expansion.
- `AggregateSemantics.lean`, `AggregateSafety.lean` — formal semantics and
  safety proofs for structs with field byte offsets, arrays with length and
  bounds traps, enums with tag validity/payload traps, single-slot
  `enumPayloadAt` extraction, scalar unary/binary/comparison/assert operations
  used by real pattern lowering, defensive pattern matching/destructuring, and
  conservative exhaustiveness soundness. Includes progress/preservation,
  concrete `#guard` examples, and trap corollaries.
- `ConcurrencySemantics.lean`, `ConcurrencySafety.lean` — executable
  interleaving model for structured concurrency: tasks/spawn/join, shared
  locations with immutable/mutex/rwlock guard modes, mutex/rwlock ownership
  lock/unlock, atomics with runtime ordering validation (0..4 load/store/RMW
  legality) under a documented sequential-consistency abstraction, bounded
  FIFO channels with send/recv/close and ghost send/receive histories,
  recursive `Send`/`Share` markers, and explicit traps.  `ConcurrencySafety`
  proves message conservation (`sent = received ++ queue`), mutex/rwlock
  mutual exclusion, guarded-access/data-race-freedom invariants, invalid
  lock/close/use/marker/ordering trap theorems, progress/deadlock properties,
  join-cycle/self-deadlock traps, and concrete `#guard` checks (34 total).
- `RuntimeAbi.lean`, `RuntimeAbiSafety.lean` — executable model and
  machine-checked contracts for the core `librt` runtime/ABI: trap codes
  `R0001`..`R0008` with code/message/exit mappings (`101` trap, `1`
  fatal/assert), checked signed/unsigned arithmetic and bounds checks,
  string descriptors (length, checked read, concat length-overflow/OOM fatal,
  checked/clamped slice, equality, lexicographic compare), array/aggregate
  copy bounds, allocator alignment/capacity/size-class arithmetic,
  v6 handle token encoding/decoding/table lookup bounds, and x86-64/AArch64/
  RISC-V 64 register/syscall conventions (including RISC-V Linux syscall
  numbers and Linux syscall-return decoding). `RuntimeAbiSafety` proves
  fail-closed trap theorems, no-overflow and in-bounds success properties,
  deterministic mappings, and concrete `#guard` checks (133 total). This is a
  model of the ABI arithmetic and contracts, not a refinement proof of the
  assembly implementations or the kernel.
- `RuntimeAbiMachine.lean`, `RuntimeAbiRefinement.lean` — bounded executable
  x86-64/AArch64 runtime helper machines and refinements: in addition to the
  earlier bounds/add_i32/assert/str_len/slot-decode/size-class/exit tails,
  exact-byte `sub_i32`, `neg_i32`, AArch64 `assert`, `abi_version`, and
  `futex_wake` syscall-number/terminal outcomes, plus x86-64/AArch64 i64
  add/sub helper byte/execution guards; 124 total `#guard` checks. Limits:
  trap/fatal stubs and kernel syscalls are abstract; futex register-argument
  setup and i64 arithmetic contract refinement are not proved.
- `RuntimeAbiLifecycle.lean`, `RuntimeAbiLifecycleSafety.lean` — executable
  stateful lifecycle model for the `librt` allocator accounting surface
  (`lang_rt_alloc`/`lang_rt_free`/`lang_rt_str_free`: 16-byte aligned capacity,
  `live_bytes`/`peak_live_bytes`/`alloc_count`/`alloc_bytes`/`free_count`/
  `double_free_count`, same-capacity free-block reuse, pointer validation) and
  ABI v6 handle-table transitions (`handleInsert`/`handleAcquire`/
  `handleRelease`: first-absent slot insertion, 4096-slot initial growth and
  doubling to 1048576, live-generation lookup, release generation advance and
  stale-token rejection). Proves heap/table invariant preservation, fail-closed
  unchanged-state outcomes for null/invalid/full/duplicate paths, executable
  `HeapState.Contract`/`HandleTable.Contract` predicate soundness, and a
  universal valid-handle token encode/decode round-trip, with 36 `#guard`
  checks. Also models futex wait/wake waiter conservation/no-overwake,
  startup ABI-version handshake, and exit-status/exit-group mappings with
  fail-closed theorems. Model only: no refinement of `librt_x64.S`/
  `librt_arm64.S`, no chunk/free-list splitting/coalescing/trimming/magazines/
  `realloc`, refcounts/table locking/arenas, kernel futex scheduling, channel/
  mutex implementation transitions, or generation wrap-around reuse after
  `2^31` releases.
- `Semantics.lean`, `Safety.lean` — formal small-step semantics for the core
  stack-machine IR subset (integer/bool values, locals/globals, arithmetic,
  comparisons, branches, calls, returns) and machine-checked progress and
  preservation theorems, with representative safety corollaries. No
  `sorry`/`admit`/new axioms.
- `ContractSemantics.lean`, `ContractSafety.lean` — executable contract and
  refinement obligation model (`requires`/`ensures`/`invariant`/`decreases`/
  `refinement` clauses, proved/runtime-checked/unproved/failed/waived statuses,
  bounded deterministic predicate evaluation, deterministic site identity and
  source-order collision ordinals, waivers, summaries, and a counted loop
  measure model), with machine-checked soundness properties: runtime checks
  trap on false/ill-typed predicates, proved obligations never evaluate false
  on compliant states in the bounded domain, waivers cannot masquerade as
  proved, identity binding is deterministic, and a strictly decreasing natural
  measure cannot time out, plus compositional bounded-domain call summaries
  (`CallSummary`, `checkSummary`, `checkCallRequires`, `compose_call_sound`) and
  runtime call-contract soundness/fail-closed theorems.  This proves properties
  of the model, not a refinement of `src/verify/verify.c` or an SMT solver.
- `OptimizerSemantics.lean`, `OptimizerProofs.lean` — executable core-CFG
  optimizer model (constant folding/algebraic and DUP identities, intra-block
  copy propagation, dead pure-instruction elimination, unused-local store
  elimination, branch inversion/literal-branch folding, jump/branch-to-
  fallthrough cleanup, unreachable-block neutralization) with observation/trap
  semantics, machine-checked preservation of returned values, traps/faults,
  nontermination and step budgets, well-typedness preservation, concrete
  `#guard` examples, and a finite-composition theorem (`star_observes`,
  `star_wellTyped`). Scope is the scalar basic-block model, not a refinement of
  `src/ir/optimize.c`.
- `SsaSemantics.lean` — executable model of the internal scalar
  register/SSA IR shape (`src/ir/ssa.h`): typed virtual registers/parameters,
  register instructions and typed call oracles, explicit `jmp`/`brIf`/`ret`
  terms, phi-like block parameters evaluated in parallel on block entry,
  fuel-based block-step observation, and a fail-closed structural/type
  validator. Proves `validateFunction_sound` to `WellFormed` plus typed
  operand/operation/instruction/body/phi/block-step preservation
  (`stepBlock_typed`). This is a model, not a decoder for an emitted SSA
  artifact (the C compiler has no SSA emission flag/JSON) and not a refinement
  of `src/ir/ssa.c`; dominance is not checked and unsupported constructs fail
  closed.
- `ValidateOptimizer.lean` — executable translation-validation checker for the
  modeled scalar core-CFG optimizer pass subset (`Pass` certificates for fold,
  copyProp, deadPure, unused-store elimination, branch/flow cleanup, and
  conservative no-incoming-edge dead-block deletion). Rejects side-condition
  failures and structural replay mismatches; proves replay steps are `OptStep`
  and `checkTransformation_sound` (membership in `Star OptStep`, `WellTyped`
  preservation, observation/halting equivalence under explicit `SameOracles`).
  Not a refinement of `src/ir/optimize.c` and not arbitrary output validation.
- `X64Encode.lean` — x86-64 instruction-encoding helpers and proved byte-range
  and exact-length invariants (REX, ModRM, ALU register-register, mov
  register-register/imm64, push/pop, immediates, relative call/jmp/jcc, ret,
  syscall).
- `Validate.lean` — executable IR type/stack/CFG validator for the scalar IR
  subset, translating real `IrJson.Module` into `Semantics.Program`, with
  machine-checked soundness (`validateModule_sound : validateModule m = .ok p
  -> p.WellTyped`) and derived progress/preservation corollaries.
- `SourceTypeSystem.lean` — executable typing relation/checker for a source
  subset with all five scalar types, generic unary/binary/comparison ops,
  `if` expressions, mutable local assignment, nested conditional statement
  blocks and early `return`; compiler into `Semantics.Program`; proved
  `infer_sound`, `checkBlock_sound_accepts`,
  `checkFunction_source_wellTyped`, `checkFunction_sound` (`p.WellTyped`),
  `checkFunction_progress`, `checkFunction_preservation`, evaluator
  type-preservation/return theorems (`evalExpr_typed`, `evalBlock_typed`,
  `evalBlock_returns`), and compositional formal-IR value preservation
  (`compileExpr_runs`, `compileBlock_runs_accepted`,
  `checkFunction_value_preservation` over actual `Program.step`), with 17
  `#guard` checks.  Additional executable layers model fixed arrays, tuples and
  tagged enums (`ATy`/`AVal`/`AExpr`, `inferA`, `evalA` type preservation with
  fail-closed out-of-bounds/missing-variant failures) and fuel-bounded loops
  with `break`/`continue` (`LStmt`, `checkLBlock_sound`, `evalLBlock_typed`,
  explicit timeout); total 42 `#guard` checks.  It is a source-subset model,
  not a refinement of the C frontend or production compiler; the aggregate and
  loop layers are not compiled into the scalar `Fn`→formal IR path, scalar
  `Fn` has no ownership/views/contracts/calls/FFI, and production compiler
  observable-value preservation is not proved.
- `CompilerChain.lean` — integrated fail-closed acceptance gate for modeled
  source bundles (`supportGate`, `checkSourceBundle_sound`,
  `bundle_value_and_safety`): couples source typing/formal-IR validator
  acceptance, canonical ownership-plan `OwnsOk` preservation, cleanup-plan
  done/no-trap acceptance, bounded call-summary composition, and source runtime
  contract checks. For straight-line scalar source functions,
  `compileLinearSource` builds a single-block `Optimizer.Cfg`,
  `checkLinearCfg`/`cfgOfBody_wellTyped` prove CFG well-typedness, and
  `linear_source_optimizer_value_preservation` composes source evaluation,
  formal IR `RunsTo`, and accepted optimizer translation validation to prove
  the optimized CFG observes the same returned value. 14 `#guard` checks;
  limits: straight-line scalar subset only for the optimizer bridge, plans are
  checked alongside rather than lowered, not a production refinement.
- `EscapeBoundary.lean` — executable boundary model for `unchecked`,
  raw-pointer, `extern "C"`/FFI and inline-asm escapes: escape sites with
  reasons/obligations, site-bound approved/justified waivers, audited
  primitives, and safe/escape call graph.  Proves accepted programs route
  non-safe primitive calls only through authorized audited escape sites, safe
  nodes never call non-safe primitives, and unaudited sites or invalid waivers
  never authorize calls; not a refinement of `lang audit`/`lang verify` or C
  ABI/FFI implementations.
- `DynamicBoundary.lean` — closed-world static-image boundary model excluding
  dynamic imports, dynamic relocations, loader symbols and shared-object writer
  features; proves accepted images have no dynamic feature and each dynamic
  feature is rejected, documenting the TCB exclusion rather than proving a
  dynamic loader/shared-library implementation safe.
- `ValidateExtendedCore.lean` (CLI wrapper `ValidateExtended.lean`) — executable
  validator/translator from real `IrJson.Module` into `SemanticsExtended.Program` covering strings,
  checked/unchecked 32/64-bit and narrow `i8`/`i16`/`u8`/`u16` integer casts,
  f64 constants/arithmetic/comparisons and homogeneous arrays;
  `validateModule_sound` proves `Lore.SemanticsExt.Program.WellTyped`, and
  progress/preservation corollaries inherit the explicit trap semantics.
  Bool/str/aggregate/non-integer casts, extern calls and other opcodes fail
  closed with explicit errors.
- `ValidateAggregateCore.lean` (CLI wrapper `ValidateAggregate.lean`) — executable validator/translator from real
  `IrJson.Module` into `AggregateSemantics.Program` covering structs (including
  heterogeneous field types), arrays, enums, and the primitive scalar/tag/
  payload/control-flow operations emitted for pattern matching, match-fallback
  `assert`, globals (embedded as extra typed locals), and aggregate/scalar
  calls with aggregate result types via a deterministic type-preserving call
  oracle. `validateModule_sound` proves
  `Lore.SemanticsAgg.Program.WellTyped` with derived trap-safe progress/
  preservation; `defaultVal_spec` proves the default oracle's value. Call
  soundness is oracle-relative (not an interprocedural callee proof); f64/str
  aggregate types, casts, boxes/pointers/views, externs and non-`assert`
  builtins are rejected explicitly.
- `MemoryIrSemantics.lean`, `MemoryIrSafety.lean` — executable real-IR-shaped
  memory stack machine with scalar/array/struct values, `i64` handles for Box
  cells/pointers/views, structural local/global/field/array paths, Box
  new/get/set/free, pointer load/store/arithmetic offsets, view
  new/get/set/target/index operations, and explicit null/dangling/freed/
  double-free/read-only/bounds/field/type traps. Machine-checked `progress`,
  `preservation`, path-write well-formedness (`setPath_preserves`,
  `readPtr_wellFormed`), heap invariant preservation (`heapWellFormed_setAt`,
  `writePtr_preserves`) and typed operation specs. Limitations: monotone
  single-value cells without reuse/OOM, structural rather than byte paths,
  pointer arithmetic must resolve at offset zero, no user calls/enums/f64/str.
- `ValidateMemoryCore.lean` (CLI wrapper `ValidateMemory.lean`) — executable validator/translator from real
  `IrJson.Module` into `MemoryIrSemantics.Program` for the memory subset
  (scalars/arrays/structs, Box/pointer/view operations, globals, scalar
  builtins); `validateModule_sound` proves `Program.WellTyped` with derived
  progress/preservation corollaries from `MemoryIrSafety`. Unsupported opcodes,
  types, casts, calls, externs and malformed metadata fail closed.
- `RiscvEncode.lean` — RISC-V RV64I instruction-word encoders (R/I/S/B/U/J
  formats for ALU, immediate logical/shift ops, byte/half/word/double
  load/store, branches including unsigned, jump, LUI/AUIPC, ecall/ebreak) with
  proved 32-bit word bounds and 4-byte little-endian serialization; also adds
  the RV64M multiply/divide/remainder words (`mul`/`mulh`/`mulhsu`/`mulhu`/
  `div`/`divu`/`rem`/`remu`) used by the bounded lowering slice.
- `RiscvDecode.lean`, `RiscvSemantics.lean` — decoder round-trip theorems for
  every encoded RV64I/RV64M instruction in the subset and a small-step RISC-V
  register/memory/PC machine model with per-instruction semantics and
  composition lemmas (`compose_addi_add`, `compose_sd_ld_roundtrip`).
- `RiscvElf.lean` — direct RISC-V 64 ELF64 static emitter for bounded validated
  programs (`hello` write+exit via `ecall`, and `loop` arithmetic/load/store),
  with symbolic branch fixups, W^X RX/RW `PT_LOAD` segments, `.text`/`.data`/
  `.shstrtab` sections, and a proved structural self-check (`checkElf64_sound`,
  `Elf64RiscvExecutable.wx`, `emitHello_elf`, `emitLoop_elf`); emits raw bytes
  without cc/as/ld. Execution is not run here (no `qemu-riscv64` installed).
- `RiscvLowering.lean` — bounded fail-closed RISC-V scalar lowering/encoding
  refinement slice from the formal scalar stack IR (`Semantics.lean`) to
  actual `RiscvEncode` words decoded/executed by
  `RiscvDecode`/`RiscvSemantics`: i64/u64/bool literals, local/global
  load/store, dup/pop/nop/label, add/sub/mul/div/mod on i64/u64 with explicit
  signed-overflow/divzero/INT64_MIN/-1 traps (guards branch over an illegal
  word), jmp/jz/jnz with explicit branch-target obligations, conditional
  0-/1-argument calls under an explicit `CalleeContract`, ret, and direct
  `print_nl` write syscall 64. Include 23 `#guard` checks (exact emitted
  bytes, lengths, executable encoded add run, encoded div-by-zero trap, and
  Interp arithmetic/trap outputs). Limits: scalar subset only, support gate
  rejects i32/u32/floats/strings/aggregates/pointers/views/casts/externs,
  comparisons/unknown builtins and >1-arg calls (comparison lowering exists
  syntactically but is fail-closed in the support gate and unproved); base
  RV64I plus RV64M multiply/divide/remainder words are used (no pure-base
  software mul/div proof); no whole-program/interprocedural callee-body
  simulation; no production `src/backend/riscv64*`/`RiscvElf`/ELF/linker/
  loader/kernel/print-formatter refinement.
- `ElfLinkProofs.lean` — executable model and proved invariants for the
  built-in static linker: checked ELF64 header/section-header/program-header
  layout arithmetic, PT_LOAD offset/vaddr congruence, W^X RX/RW flags,
  file/memory sizes and BSS zero-fill bounds, relocation value bounds and
  write-window preservation, PC-relative load-bias invariance, SHT_REL
  implicit addend sign extension, PLT/GOT slot allocation bounds,
  strong/weak/common symbol precedence, GC reachability closure, and ICF
  alias byte/offset/symbol-remap invariants; adds an extended RISC-V
  relocation model (`RiscvRelocKind`, `relocateRiscv`), per-architecture
  relocation matrix, and fail-closed static/PIE/shared W^X output policy
  checker (`checkOutputPolicy_sound`, IFUNC/TLSDESC/W+X/dynamic-on-static/
  odd-width rejection theorems).
- `ElfRefinement.lean` — structural word-to-ELF bridge across x86-64, AArch64
  and RISC-V: byte-validity and 4-byte length for encoded word sections,
  x86-64 encoded sample section validity, RISC-V hello text first-word decode,
  emitted static ELF contract/flags/page-alignment bridge to `ElfLinkProofs`,
  RISC-V relocation-matrix entries and a static output-policy theorem. Limits:
  structural only, not arbitrary-module emitter/linker/loader equivalence.
- `X64Decode.lean`, `X64Semantics.lean` — decoder for the canonical x86-64
  encodings in `X64Encode.lean` with round-trip/range theorems, plus a small
  executable x86-64 register/flags/memory/RIP machine semantics with per-
  instruction correctness theorems (`movRR_semantics`, `aluRR_*`,
  `movImm64_semantics`, `pushR_semantics`, `popR_semantics`, `retq_semantics`,
  `callRel32_semantics`, `jmpRel32`/`jccRel32`, `push_pop_roundtrip`,
  `compose_movRR_aluRR_add`).
- `X64Lowering.lean` — bounded fail-closed x86-64 lowering refinement slice:
  instruction selection from the formal scalar stack IR (`Semantics.lean`) to
  actual `X64Encode` words decoded/executed by `X64Decode`/`X64Semantics`,
  proving `FrameRelated`/memory-slot preservation and behavior/trap
  correspondence for literals, locals/globals load/store, dup/pop/nop/label,
  add/sub/mul/div/mod (`i64`/`u64`), setcc/movzx comparisons, jmp/jz/jnz,
  conditional 0-/1-arg call entry/continuation (`CalleeContract`), ret, and
  direct `print_nl` write syscall.  Includes 15 `#guard` checks (exact emitted
  bytes, executable encoded sequence run, `Interp.runModule` arithmetic/trap
  outputs) and explicit limits: no whole-program/interprocedural callee-body
  simulation, no `src/`/`ElfX64Core`/ELF/linker/kernel/print-formatter proof,
  scalar subset only, x86-64 only; `X64Lowering` rejects unsupported IR at the
  support gate rather than emitting it.
- `A64Encode.lean` — AArch64 instruction-word encoders (MOVZ/MOVK/MOV,
  ADD/SUB/AND/ORR/EOR, LDR/STR, B/BL/B.cond, RET, SVC) with proved 32-bit word
  bounds, 4-byte little-endian serialization, and branch word/field bounds.
- `A64Decode.lean`, `A64Semantics.lean` — AArch64 decoder for the canonical
  encodings in `A64Encode.lean` with round-trip, field-range, and exact 4-byte
  consumption theorems; small-step machine model for `x0..x30`/XZR/SP, NZCV,
  little-endian memory, PC, and abstract SVC log, with per-instruction
  semantics theorems (`movz_semantics`, `movk_semantics`, `mov_semantics`,
  `addImm_semantics`/`subImm_semantics`, `addReg_semantics`/`subReg_semantics`,
  `andReg_semantics`/`orrReg_semantics`/`eorReg_semantics`, `ldr_semantics`,
  `str_semantics`, `b_semantics`, `bl_semantics`, `bCond_taken_semantics`/
  `bCond_not_taken_semantics`, `ret_semantics`, `svc_semantics`) plus
  `movz_movk_composition`, `str_ldr_roundtrip`, and
  `stepBytes_decode_advance`.
- `X64Emit.lean` — executable Lean x86-64 GNU-assembly backend slice for real
  `ir-json` modules: functions/calls/extern calls, locals/globals/init,
  canonical 64-bit slots for scalar/string ops, branches/loops, string
  descriptors, print/eprint/assert/contract/str_len builtins, and syscall-only
  runtime helpers. Unsupported instructions return explicit errors.
- `ElfA64.lean` — direct AArch64 ELF64 static executable emitter from real
  `ir-json`, own machine-code encoder and ELF writer (no clang/ld/cc/libc),
  W^X RX/RW segments, syscall-only runtime, QEMU differential tests.
- `ElfX64Core.lean` (CLI wrapper `ElfX64.lean`) — direct x86-64 ELF64 static
  executable emitter from real `ir-json`, with its own machine-code encoder
  and ELF writer (no assembler, linker, compiler, or libc), W^X RX/RW load
  segments, and syscall-only runtime helpers.
- `RealBackendX64.lean` — bounded verified Lean x86-64 production backend:
  real `ir-json` decode (builtin ids through 70), support-gated three-model
  dispatch (`ValidateExtendedCore`, `ValidateAggregateCore`,
  `ValidateMemoryCore`) proved sound via `validateX64ModuleAny_sound`/
  `X64Validated`, directed ELF64 emission with no `cc`/`as`/`ld` for
  f64/casts/arrays/structs/enums/Box/pointers/views/calls<=32/stdio/traps,
  and a proved ELF64 structural self-check (W^X RX/RW segments, page
  congruence, bounds, entry-in-RX). Includes machine-checked
  header/alignment/flag layout lemmas and differential execution tests
  against direct/VM.
- `A64Emit.lean` — executable Lean AArch64 GNU-assembly backend slice for real
  `ir-json`, with syscall-only runtime helpers and QEMU differential tests.
- `A64Lowering.lean` — bounded fail-closed AArch64 scalar instruction-selection/
  lowering refinement slice from the formal scalar stack IR (`Semantics.lean`)
  to actual `A64Encode` words decoded/executed by `A64Decode`/`A64Semantics`,
  proving emitted-word/state/trap correspondence for literals, locals/globals
  load/store, dup/pop/nop/label, i64/u64 add/sub/mul/div/mod with explicit
  overflow/divzero/min-by-minus-one trap guards, comparison core with an
  explicit condition/word-shape premise, jmp/jz/jnz, conditional 0-/1-arg calls
  under `CalleeContract`, ret, and direct `print_nl` write syscall 64; includes
  executable byte/run/Interp `#guard` checks and explicit limits (no
  whole-program/interprocedural callee-body simulation, no production
  `A64Emit`/`ElfA64`/ELF/linker/runtime formatter refinement, scalar subset
  only; signed relational comparisons rejected).
- `Interp.lean` — executable interpreter for the scalar/string/control-flow
  IR subset, with differential tests against the native direct backend.

## Lean local-import note

Lean 4.10 does not add the current directory to the module search path for
local imports. Build the decoder module once and set `LEAN_PATH`:

    cd proofs/lean
    lean -o IrJson.olean IrJson.lean
    LEAN_PATH=. lean Interp.lean
    LEAN_PATH=. lean X64Emit.lean
    lean -o ElfX64Core.olean ElfX64Core.lean
    LEAN_PATH=. lean ElfX64.lean
    LEAN_PATH=. lean RealBackendX64.lean

Run the interpreter:

    LEAN_PATH=. lean --run Interp.lean < program.ir.json
    LEAN_PATH=. lean --run Interp.lean -- --exit-code-file code.txt < program.ir.json

Run the x86-64 emitter:

    LEAN_PATH=. lean --run X64Emit.lean -- --input program.ir.json --output program.s

Program stdout goes verbatim to stdout; `eprint_*` output and runtime trap
messages go verbatim to stderr; the process exits with the guest exit status.
`--exit-code-file PATH` writes the decimal exit status followed by a newline.

## Tests

- `tests/lean/test_proof_audit.py` — deterministic proof-audit regression
  tests: forbidden-token injection, missing/weakened manifest theorems,
  manifest axiom/token weakening, non-compiling module failure, pinned-Lean
  success/determinism, and disallowed-axiom parsing.
- `tests/lean/test_semantics_safety.sh` — forbidden-token check and Lean check
  for `Semantics.lean`/`Safety.lean`.
- `tests/lean/test_source_type_escape_dynamic.sh` — forbidden-token check,
  `#guard` count floors (17/10/7), standalone Lean compilation of
  `SourceTypeSystem.lean`, `EscapeBoundary.lean` and `DynamicBoundary.lean`,
  and `#check` coverage of their theorem surfaces.
- `tests/lean/test_ownership_cleanup.sh` — forbidden-token check, `#guard`
  count floor, standalone Lean check for the four ownership/cleanup modules,
  and `#check` coverage of the ownership/move/view/escape/partial-move and
  cleanup/drop/defer/errdefer theorem surfaces.
- `tests/lean/test_aggregate_semantics.sh` — forbidden-token check (`sorry`,
  `admit`, `axiom`, `native_decide`, `unsafe`) and standalone Lean check for
  `AggregateSemantics.lean`/`AggregateSafety.lean`.
- `tests/lean/test_concurrency_semantics.sh` — forbidden-token check, `#guard`
  count floor, standalone Lean check for `ConcurrencySemantics.lean`/
  `ConcurrencySafety.lean`, and `#check` coverage of the concurrency theorem
  surface.
- `tests/lean/test_runtime_abi.sh` — forbidden-token check, `#guard` count
  floor, `librt.h` constant pin checks, standalone Lean verification of
  `RuntimeAbi.lean`/`RuntimeAbiSafety.lean`, and `#check` coverage of the
  runtime trap/arithmetic/string/copy/allocator/handle/syscall theorem
  surface.
- `tests/lean/test_runtime_abi_lifecycle.sh` — forbidden-token check, `#guard`
  floor, `librt.h`/assembly transition pin checks, standalone Lean verification
  of `RuntimeAbiLifecycle.lean`/`RuntimeAbiLifecycleSafety.lean`, and `#check`
  coverage of the allocator-accounting/handle-lifecycle theorem surface.
- `tests/lean/test_lean_interp.py` — differential interpreter tests vs the
  native direct backend.
- `tests/lean/test_lean_x64.py` — end-to-end x86-64 assembly emitter tests:
  real `lang --emit=ir-json`, Lean emitter, assemble/link, execute, compare
  against the native direct backend.
- `tests/lean/test_lean_elf.py` — direct Lean x86-64 ELF executable tests with
  no external assembler/linker; validates ELF headers and RX/RW segments.
- `tests/lean/test_lean_real_backend.py` — differential tests for
  `RealBackendX64.lean`: real `lang --emit=ir-json`, validation, direct ELF64
  emission, native execution vs the direct backend (scalar/branches/loops/
  recursion/globals/strings/stdio/contracts/traps), malformed/stack-ill-typed/
  unsupported rejection, ELF self-check invariants, deterministic output, and
  emission with `PATH=/nonexistent` to rule out external tool invocation.
- `tests/lean/test_lean_a64.py` — AArch64 backend tests: emit assembly, cross
  assemble/link, execute under QEMU, compare against the direct ARM64 backend.
- `tests/lean/test_elf_link_proofs.sh` — forbidden-token check and standalone
  Lean verification of `ElfLinkProofs.lean` in a temporary directory.
- `tests/lean/test_elf_refinement.sh` — forbidden-token check, `#guard` floor,
  standalone compilation of the encoder/decoder/ELF/linker bridge chain, and
  theorem-surface checks for `ElfRefinement.lean` and the extended
  `ElfLinkProofs.lean` relocation/policy model.
- `tests/lean/test_x64_decode.sh` — forbidden-token check and Lean verification
  of `X64Encode.lean`, `X64Decode.lean`, and `X64Semantics.lean`.
- `tests/lean/test_a64_decode.sh` — forbidden-token check and Lean verification
  of `A64Encode.lean`, `A64Decode.lean`, and `A64Semantics.lean`.
- `tests/lean/test_a64_lowering.sh` — forbidden-token check, `#guard` count
  floor, standalone Lean compilation of the AArch64 lowering chain, and
  theorem-surface checks for `A64Lowering.lean`.
- `tests/lean/test_lean_a64_elf.py` — direct Lean AArch64 ELF executable tests
  under QEMU with ELF header/segment validation.
- `tests/lean/test_riscv_lowering.sh` — forbidden-token check, `#guard` count
  floor, standalone Lean compilation of the RISC-V lowering chain
  (`RiscvEncode`/`RiscvDecode`/`RiscvSemantics`/`Semantics`/`IrJson`/`Interp`/
  `RiscvLowering`), and theorem-surface checks for `RiscvLowering.lean` and
  the RV64M encoder/decoder/semantics additions.
- `tests/lean/test_semantics_extended.sh` — forbidden-token check and Lean
  verification for `SemanticsExtended.lean`/`SafetyExtended.lean`.
- `tests/lean/test_contract_semantics.sh` — forbidden-token check, Lean
  verification, and executable `#guard`/theorem-surface checks for
  `ContractSemantics.lean`/`ContractSafety.lean`.
- `tests/lean/test_lean_validator.py` — real-IR accept/reject, malformed
  stack/type and unsupported-construct tests for `Validate.lean`,
  `ValidateExtended.lean`, `ValidateAggregate.lean` and `ValidateMemory.lean`
  (declarations live in `ValidateAggregateCore.lean`/`ValidateMemoryCore.lean`
  so the production backend can import them without root `main` clashes; the
  wrappers keep the CLI entry points);
  it also builds the dependency `.olean`s for the extended/aggregate/memory
  safety modules and scans the proof files for forbidden tokens.
- `tests/lean/test_optimizer_semantics.sh` — forbidden-token check, standalone
  Lean verification of `OptimizerSemantics.lean`/`OptimizerProofs.lean`, and
  theorem-surface checks for optimizer preservation/composition results.
- `tests/lean/test_ssa_and_validation.sh` — forbidden-token check, executable
  `#guard` floor, standalone pinned-Lean verification of
  `SsaSemantics.lean`/`ValidateOptimizer.lean` (with `Safety`/optimizer
  dependencies), and theorem-surface `#check`s for SSA validator/typing
  preservation and optimizer translation-validation soundness.

## Honest scope

The ABI theorems remain proofs about models, not proofs of the C compiler or
backend implementations.  The ownership/cleanup modules likewise prove
properties of executable abstract machines, not refinement of the frontend
ownership/cleanup checker or VM/IR/native lowering; `Box`/pointer/view operations are now bridged for the bounded memory subset by
`ValidateMemory.lean`/`MemoryIrSemantics.lean`/`MemoryIrSafety.lean`, while
`defer`/`drop` lowering to control flow/helper locals remains outside the
`Validate*.lean` bridges rather than silently accepted by them. `Semantics.lean`/`Safety.lean` cover the scalar core
subset only; `SemanticsExtended.lean`/`SafetyExtended.lean` add string/cast/f64/
array model slices; `AggregateSemantics.lean`/`AggregateSafety.lean` add
struct/array/enum/pattern model slices (field offsets, tag/bounds/field traps,
defensive matching, conservative exhaustiveness soundness). Full recursive
type definitions, pattern guards, complete matrix exhaustiveness, pointers/
views, heap/ownership, interprocedural frames, and target machine-code
correctness are not yet proved.
`X64Encode.lean` proves byte/encoding invariants for its instruction encoders,
not that `X64Emit.lean`'s textual assembly is semantically equivalent to the
IR. `X64Lowering.lean` proves a bounded per-instruction x86-64 lowering/
encoding refinement slice from the formal scalar stack IR (with explicit call
contract/trap limits and no whole-program or production-emitter refinement).
`A64Lowering.lean` proves a bounded per-instruction AArch64 lowering/encoding
refinement slice with explicit callee/trap/word-shape limits, signed
multiplication/modulo model notes, and no production-emitter/ELF/whole-program
refinement. `RiscvLowering.lean` adds the analogous bounded RISC-V scalar
lowering slice (base RV64I plus RV64M mul/div/rem words) with explicit trap,
branch-target and callee-contract limits and no whole-program, production
backend, or `RiscvElf`/ELF/linker/runtime refinement; comparisons remain
outside its proved support gate. `ContractSemantics.lean`/`ContractSafety.lean` prove soundness properties
for an executable obligation model (including bounded finite-domain
classification and natural-measure loops); they do not yet prove refinement of
`src/verify/verify.c`, SMT-solver soundness, loop-clause parsing, or
interprocedural contract/call-site obligation discharge. `A64Decode.lean`/`A64Semantics.lean` prove decoder/small-step properties
for the encoded subset only: the NZCV-setting instruction forms, traps/faults,
instruction fetch from memory, full AArch64 ISA, kernel SVC exception entry,
and correspondence to `A64Emit.lean`/`ElfA64.lean` are not yet proved. Instruction selection, whole-program codegen simulation, linker section
layout, dynamic loading, DWARF generation, runtime concurrency primitives, and
the C optimizer and SSA implementation are not refined (`SsaSemantics`/
`ValidateOptimizer` are model-level, and the latter only validates certified
replay of the documented core-CFG subset), and whole-program optimizer/backend
correctness is not yet formally proved. `RuntimeAbi.lean`/
`RuntimeAbiSafety.lean` prove arithmetic/bounds/encoding/register-contract
properties of an executable runtime/ABI model, and
`RuntimeAbiLifecycle.lean`/`RuntimeAbiLifecycleSafety.lean` prove accounting,
reuse, valid-token round-trip/transition, futex waiter-conservation, and
startup/exit mapping contracts of an executable stateful model, not a
refinement proof of `librt_x64.S`/`librt_arm64.S`, kernel syscall/futex
behavior, allocator free-list/coalescing/magazine implementation, or
concurrency/scheduler implementation. `ElfRefinement.lean` adds only a
structural encoded-word/ELF flag/policy bridge to `ElfLinkProofs.lean`; it is
not a refinement of the C linker or an arbitrary-module emitter. `SourceTypeSystem.lean` proves soundness, evaluator type preservation and
formal-IR value preservation only for its modeled scalar/early-return source
subset and is not a refinement of the C frontend/checker or production
compiler;
`EscapeBoundary.lean` and `DynamicBoundary.lean` prove properties of abstract
boundary models, not of the production audit/verify tooling, C ABI/FFI code,
dynamic loader or shared libraries (which remain excluded from the verified
safety claim and in the TCB). `ElfLinkProofs.lean` proves
- `tests/lean/test_optimizer_semantics.sh` — forbidden-token check, standalone
  Lean verification of `OptimizerSemantics.lean`/`OptimizerProofs.lean`, and
  theorem-surface checks for optimizer preservation/composition results.
linker invariants for an executable specification model (checked arithmetic,
fixed-base non-PIE layout, relocation/GOT/PLT slot models, symbol precedence,
and GC/ICF remap postconditions), not a refinement of the C linker; TLS/shared
layout details and the C GC worklist/ICF size-pass algorithms remain outside
that model.
