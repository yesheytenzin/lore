# Lean Verification and Verified Backend Plan

Lore's goal is a verified compilation path in Lean: the safe language should be
proved free of the specified undefined behaviors, and the code generator,
object/ELF writer, linker, and runtime ABI assumptions should be connected to
that proof rather than only tested.

## Current verified core (early stage)

The repository now contains the first executable and machine-checked slices.
None of these is yet a proof of the whole Lore compiler or all backends.

| Module | What it provides | What it does not prove yet |
| --- | --- | --- |
| `proofs/lean/Abi.lean`, `Backend.lean` | Executable ABI/layout model for aggregates, arrays, enums, eightbyte/HFA classification, overflow bounds, PC-relative relocation bias | Parity with the production classifier for every target; RISC-V psABI; full compiler correspondence |
| `proofs/lean/SemanticsExtended.lean`, `SafetyExtended.lean` | Extended semantics/safety for strings (bounds traps), checked/unchecked casts (overflow traps), f64 classification/comparison and immutable arrays (bounds traps), with progress/preservation and trap corollaries | Bit-exact hardware IEEE arithmetic (Lean Float-backed), full heap/aggregate/pointer semantics, interprocedural frames |
| `proofs/lean/ContractSemantics.lean`, `ContractSafety.lean` | Executable contract/refinement obligation model (clause kinds, obligation statuses, bounded deterministic predicate evaluation, runtime trap checks, site identity/ordinals, waiver policy, bounded-domain classification, modeled loop measure) with proved soundness properties: runtime checks trap on false/ill-typed predicates, proved obligations are never false on compliant domain states, waivers cannot become/masquerade as proved, identity binding is deterministic, and strictly decreasing natural measures cannot time out. It also models compositional call summaries (`CallSummary`, bounded-domain `checkSummary`/`checkCallRequires`/`checkImplies`, `compose_call_sound`) and runtime call pre/post checking (`runCallContract_ok_props`/`runCallContract_fail_closed`). Production model alignment documented: `src/verify/verify.c` now mirrors the deterministic site/ordinal IDs, status set, waiver non-promotion, `E0353` formula rejection, and bounded proof receipts, and adds an in-process interval + boolean-DNF + exact linear Fourier-Motzkin solver plus same-module call-site `requires` checks and `ensures` fact propagation | No refinement proof of `src/verify/verify.c` or its bounded linear/DNF solver against this finite-domain model; SMT/Z3 solver integration and proof-cache correspondence; loop-clause grammar/parsing; integer-to-ordinal measure lowering; full recursive/interprocedural call-to-call discharge; general non-finite-state verification or solver completeness outside the bounded fragment |
| `proofs/lean/MemorySemantics.lean`, `MemorySafety.lean` | Executable lifecycle/memory/ownership model: monotone heap cells with live/freed tombstones, `Box` slot ownership/move/free, nullable raw pointers and arithmetic, borrowed view descriptors (owner token, length, read-only, bounds), explicit traps; progress/preservation/determinism plus use-after-free, dangling, double-free/move-after-free, read-only-view and bounds trap theorems and successful-access validity lemmas | Flat no-reuse heap without OOM/concurrency; boxes modelled as unique slots rather than source syntax; lifetimes/aliasing/borrow-checker soundness and correspondence to the C backend/VM runtime are not proved (see module scope notes) |
| `proofs/lean/OwnershipSemantics.lean`, `OwnershipSafety.lean` | Executable ownership/borrowing/view/partial-move abstract machine: frame slots with `.uninit`/`.live fields`/`.boxed cell`/`.moved`/`.dropped` states, whole/field moves, explicit drops and box frees, shared/exclusive loans, view descriptors with owner/loan liveness, return-escape check and frame exit; machine-checked move/use-after-move exclusion, partial-move field preservation and exact remaining-field drop lists, double-drop/double-free exclusion, loan conflict rejection, borrowed-owner move/drop rejection, view dangling/lifetime traps, local-origin escape rejection, box-ownership invariant preservation, a bridge to `MemorySemantics`/`MemorySafety` (`HeapSlotsOk`, double-free and freed raw-pointer trap theorems), and a fail-closed sequential ownership/borrow plan checker (`runPlanOp`, `checkOwnershipPlan`) preserving `OwnsOk` with no trap on accepted plans | Abstract model only: no refinement of the C/VM/frontend ownership checker or diagnostics, no interprocedural NLL/liveness inference, no allocator reuse/OOM, no full linear/generic/trait ownership calculus; real-IR Box ops currently lower to extern calls and are outside the existing validator bridges |
| `proofs/lean/CleanupSemantics.lean`, `CleanupSafety.lean` | Executable small-step cleanup machine for `drop`/`defer`/`errdefer`: LIFO defer stack, non-error `errdefer` skip, reverse-order local drops, moved-binding skip, partial-move remaining-field drops in ascending field order, explicit trap/no-cleanup behavior, and statements for move/partial-move/explicit-drop/early-return/error/trap; machine-checked exact cleanup trace formula, defers-before-drops, per-id defer count/membership exactness, errdefer skip, field-drop exactness, path-uniform normal/early-return/error cleanup, progress, terminal stuckness, and exact cleaning step bound `defers.length + locals.length + 1`, plus fail-closed `checkCleanupPlan` done/no-trap acceptance, normal-exit trace, and static `repeatStatements`/`repeatStatement` expansion | Abstract scope model only: not a refinement of VM/IR/native lowering of deferred blocks/drop flags, dynamic loop `break`/`continue`/CFG lowering, panic/unwind profiles, or source linear/cleanup checking; no real-IR cleanup-validator bridge in this slice |
| `proofs/lean/AggregateSemantics.lean`, `AggregateSafety.lean` | Aggregate/pattern semantics and safety: structs with explicit field byte offsets, arrays with length/bounds traps, enum tags/payloads/tag validity traps, defensive pattern matching/destructuring, conservative exhaustiveness soundness, and progress/preservation with concrete `#guard`/trap corollaries | Full recursive/nominal type definitions, pattern guards, complete matrix/decision-tree exhaustiveness, heap allocation/ownership/drop, pointer/aliasing semantics, lowering correspondence to the C compiler/backends |
| `proofs/lean/ConcurrencySemantics.lean`, `ConcurrencySafety.lean` | Executable interleaving concurrency model: tasks with spawn/join, shared locations with immutable/mutex/rwlock protection, mutex/rwlock ownership lock/unlock, atomics with runtime ordering-code validation and sequential-consistency abstraction, bounded FIFO channels with send/recv/close and ghost histories, `Send`/`Share` marker predicates, explicit traps; machine-checked channel message conservation (no lost/duplicated messages), mutex/rwlock mutual exclusion, guarded-access data-race-freedom invariant, invalid lock/close/use/marker/ordering trap theorems, progress/deadlock properties, and 34 concrete `#guard` checks | Not a refinement of the C/assembly `librt` runtime or VM; atomics model ordering legality and sequential consistency, not weak-memory reordering or hardware litmus outcomes; timers, timeouts, cancellation, poisoning, and structured scope-exit joins are not modeled; marker violations are model-level explicit traps rather than frontend diagnostics |
| `proofs/lean/RuntimeAbi.lean`, `RuntimeAbiSafety.lean` | Executable core runtime/ABI model: trap codes `R0001`–`R0008` with code/message/exit mappings (`101` trap, `1` fatal/assert), checked arithmetic/bounds helpers, string descriptor length/read/concat/slice/compare bounds behavior, array/aggregate copy bounds, allocator alignment/capacity/size-class arithmetic, v6 handle token encoding/decoding/table lookup, and x86-64/AArch64/RISC-V 64 register/syscall conventions (including RISC-V Linux syscall numbers and Linux syscall-return decoding); machine-checked fail-closed trap theorems, no-overflow/in-bounds success properties, deterministic mappings, and 133 concrete `#guard` checks | Not a refinement of `src/runtime/librt_x64.S`/`librt_arm64.S` or the kernel; does not model machine registers/instruction execution, memory aliasing, actual allocator free lists/coalescing/magazine bookkeeping, concurrency/locks, or every runtime entry point; V6 handle slot-page/generation conventions and syscall-return decoding are model-level, string slicing is model-level (checked fail-closed and the documented stdlib clamping contract), and valid-handle encode/decode round-trip is checked concretely in `RuntimeAbiSafety` and proved universally in `RuntimeAbiLifecycleSafety` |
| `proofs/lean/RuntimeAbiLifecycle.lean`, `RuntimeAbiLifecycleSafety.lean` | Executable stateful runtime/ABI lifecycle model: allocator `lang_rt_alloc`/`lang_rt_free`/`lang_rt_str_free` accounting and same-capacity free-block reuse (`live_bytes`, `peak_live_bytes`, `alloc_count`, `alloc_bytes`, `free_count`, `double_free_count`), ABI v6 handle-table insert/acquire/release transitions (first-absent slot/grow, generation-preserving insert, live-generation acquire, release generation advance, stale-token rejection), futex wait/wake waiter-conservation transitions, startup ABI-version handshake, and trap/fatal/ok exit-status plus exit-group syscall request mappings; machine-checked accounting/well-formedness preservation, null/invalid/full unchanged-state fail-closed theorems, executable `HeapState.Contract`/`HandleTable.Contract` predicate soundness, universal valid-token encode/decode round-trip, futex conservation/no-overwake, startup fail-closed abort, and 36 `#guard` checks | Model only: no refinement of `src/runtime/librt_x64.S`/`librt_arm64.S` or the kernel; excludes bump chunk geometry/free-list scan-splitting/coalescing/trimming/magazine limits, `realloc`, cross-thread locks/arenas, object refcounts/release callbacks, table locking/growth allocation, kernel futex scheduling, channel/mutex implementation transitions, and generation wrap-around slot-token reuse after `2^31` releases; states are abstract block/entry/futex/startup records, not machine memory |
| `proofs/lean/RuntimeAbiMachine.lean`, `RuntimeAbiRefinement.lean` | Executable bounded instruction-level x86-64/AArch64 machines with fail-closed byte/word decoders for exact assembled helper-body encodings, plus machine-checked contract refinements for `lang_rt_bounds` (both arches -> `boundsCheck`), `lang_rt_add_i32`/`sub_i32`/`neg_i32` (both arches -> `addI32`/`subI32`/`negI32`, including signed-overflow flags and 32-bit sign-extension), `lang_rt_assert` (both arches -> `runtimeAssert`), `lang_rt_str_len` (both arches -> `strLen`), `lang_rt_abi_version` (both arches -> `abiVersion`), x86-64/AArch64 `lang_rt_futex_wake` exact bodies (syscall numbers 202/98), AArch64 `.Lhandle_acquire` slot decode (`ubfx`/`orr lsl` -> `decodeSlotRaw`), AArch64 `.Lalloc_core` size-class index (`lsr`/`sub` -> `sizeClass`), and x86-64/AArch64 `exit_group` syscall tails (`syscallNumber`); 124 byte-level/execution `#guard` checks (including exact bodies for x64/A64 add/sub_i64 bytes with decode/run guards but no signed i64 contract theorem) | Only this enumerated bounded slice; trap/fatal stubs and kernel syscalls are abstract site/log events; futex register-argument setup and i64 helper arithmetic are byte/execution-guarded rather than full contract theorems; memory/stack/calls, allocator free lists/coalescing/magazines, string copy/compare loops, locks/atomics/scheduler, panic/backtrace, and all other runtime helpers remain unrefined TCB |
| `proofs/lean/DynamicBoundary.lean` | Executable closed-world static-image boundary model and exclusion theorems: accepted images contain no dynamic imports, dynamic relocations, loader symbols, or shared-object writer feature; each dynamic feature is rejected (`checkStaticImage_sound`, rejection theorems, `#guard` checks) | Models and documents TCB exclusion only; does not prove a dynamic loader/shared-library implementation safe and is not a refinement of the C linker or OS loader |
| `proofs/lean/OptimizerSemantics.lean`, `OptimizerProofs.lean` | Executable core-CFG optimizer model for scalar folding/algebraic identities, intra-block copy propagation, dead pure/unused-local-store elimination, branch inversion/literal-branch folding, jump/branch-to-fallthrough cleanup and unreachable-block neutralization; `#guard` examples; proofs of returned-value/trap/fault/nontermination/step-bound preservation, `WellTyped` preservation, and finite composition (`star_observes`, `star_wellTyped`) | Not a refinement of `src/ir/optimize.c`; no cross-block propagation, CSE, inlining, tail calls, scalar replacement, range-check elision, loop unrolling/LICM/strength reduction, label compaction or trampoline jump threading; basic-block layout model |
| `proofs/lean/SsaSemantics.lean` | Executable model of the internal scalar register/SSA IR shape (`src/ir/ssa.h`): typed virtual registers/parameters, straight-line register ops and abstract typed calls, explicit `jmp`/`brIf`/`ret` terms, phi-like block parameters with parallel predecessor/entry evaluation, fuel-based block-step observation returning value/trap/timeout, and a fail-closed structural/type validator (`checkFunction`/`validateFunction`). Machine-checked `validateFunction_sound` to `WellFormed`, operand/argument typing (`evalUses_typed'`), operation/instruction/body typing preservation (`execOp_typed`, `execInstr_typed'`, `runBody_typed`), parallel phi entry typing preservation (`applyPhis_typed`), and typed block-step preservation (`stepBlock_typed`); concrete `#guard` accept/reject/run checks | The compiler exposes no `--emit=ssa`/SSA JSON output; SSA is internal and this is not a decoder for an emitted SSA artifact nor a refinement of `src/ir/ssa.c`. Validator checks ownership/uniqueness/typing/phi-shape/terminator facts but not dominance; runtime missing uses fail closed; no liveness/interference/register allocation/spilling, strings/aggregates/f64/pointers/trap metadata, machine lowering, or interprocedural call semantics |
| `proofs/lean/ValidateOptimizer.lean` | Executable fail-closed translation-validation checker for the modeled scalar optimizer pass subset: `Pass` certificates for fold, copy transport/propagation, dead-pure, unused-store, branch/flow cleanup, and dead-block deletion; checks executable side conditions (`cfgLoads`, conservative no-incoming-edge) and exact structural replay match, rejecting mismatches/unsupported shapes with explicit errors. Machine-checked `runPass_optStep`, `runSequence_optStep`, `noIncomingEdge_not_reachable`, `runSequence_oracles`, and `checkTransformation_sound`: accepted certificates lie in `Star OptStep`, preserve `WellTyped` and preserve observations/halting/fuel equivalence under explicit `SameOracles`; concrete `#guard` accept/reject checks | Not a refinement of `src/ir/optimize.c` and not arbitrary optimizer-output verification; only candidates matching certified replay of the documented core-CFG pass subset are accepted; requires explicit oracle-agreement premise for executable structural equality; dead-block side condition is conservative; excludes SSA construction/regalloc, CSE, inlining, scalar replacement, range-check elision, loops/LICM/unrolling/strength reduction/vectorization, label compaction, and backend/ELF semantic equivalence |
| `proofs/lean/Semantics.lean`, `Safety.lean` | Small-step semantics for the scalar stack-machine core (integer/bool values, locals/globals, arithmetic, comparisons, branches, calls/returns) plus `progress`, `preservation`, and multi-step preservation | Strings, floats, casts, aggregates, pointers, views, heap, interprocedural frames, concurrency, runtime traps |
| `proofs/lean/IrJson.lean` | Strict decoder for `lang build --emit=ir-json` schema v1; validates table indices, types, string hex (including reusable `decodeHex`), labels, and extern/local layout | Proof that accepted JSON maps to the formal IR |
| `proofs/lean/Validate.lean` | Executable stack/type/CFG validator bridging real `ir-json` to `Semantics.Program`; machine-checked `validateModule_sound : validateModule m = .ok p -> p.WellTyped`, plus progress/preservation corollaries for the scalar subset | Non-scalar IR features, full interprocedural frame semantics, and runtime/oracle correspondence |
| `proofs/lean/SourceTypeSystem.lean` | Executable source-subset typing/checker model for all five scalar types, generic unary/binary/comparison ops, typed locals, `if` expressions, mutable local assignment, structured conditional statement blocks and early `return`; `infer_sound`/`checkBlock_sound_accepts` tie checkers to inductive `ExprHasTy`/`BlockHasTy`, `checkFunction_sound` compiles accepted functions to `Semantics.Program.WellTyped` via the proved IR validator, `checkFunction_source_wellTyped`/`progress`/`preservation` inherit formal safety, `evalExpr_typed`/`evalBlock_typed`/`evalBlock_returns` prove evaluator total type preservation/always-return, and `compileExpr_runs`/`compileBlock_runs_accepted`/`checkFunction_value_preservation` prove compositional `RunsTo` agreement between the source evaluator and actual formal IR steps for accepted programs. Additional executable layers model fixed arrays, tuples and tagged enums (`ATy`/`AVal`/`AExpr`, `inferA`, `evalA`, `inferA` soundness and `evalA_typed`/`evalAList_typed` type preservation with fail-closed out-of-bounds/missing-variant failures) and fuel-bounded `loop`/`break`/`continue` statements (`LStmt`, `checkLBlock_sound`, `evalLBlock_typed` type preservation, explicit timeout); 42 `#guard` checks | Standalone modeled source layers only; not a refinement of the C frontend/type checker or production compiler; aggregate/tuple/array/enum and loop layers are separate executable/typing models not compiled into the scalar `Fn`→formal IR path; scalar `Fn` has no ownership/views/contracts/calls/FFI; loops are fuel-bounded (arbitrary termination not proved); source evaluator and formal IR semantics are models, and production compiler observable-value preservation is not proved |
| `proofs/lean/CompilerChain.lean` | Integrated fail-closed acceptance gate (`supportGate`, `checkSourceBundle`) coupling accepted scalar source functions/formal IR (`checkFunction_sound`), canonical ownership-plan preservation (`checkOwnershipPlan_ownsOk`), cleanup-plan done/no-trap acceptance (`checkCleanupPlan_done`), bounded call-summary composition (`compose_call_sound`), and source runtime contract checks (`source_contract_ok_props`); `bundle_value_and_safety` packages the source→formal-IR value theorem with these checks. For straight-line source functions (assignments/final return, linear expressions), `compileLinearSource` produces a single-block `Optimizer.Cfg`, executable `checkLinearCfg` soundness proves `Cfg.WellTyped`, and `linear_source_optimizer_value_preservation` composes source evaluation, formal IR `RunsTo`, and accepted `ValidateOptimizer.checkTransformation` replay to prove the optimized CFG is well typed and observes the same returned value | Explicit fail-closed budgets (≤16 locals, ≤64 ownership ops, ≤64 cleanup statements); aggregate/loop layers and ownership/cleanup/contract plans are checked alongside but not lowered through optimization; the optimizer bridge rejects conditionals/loops/aggregates/calls/externs and is not a refinement of the production C frontend/optimizer; not an integrated theorem for the full safe language |
| `proofs/lean/EscapeBoundary.lean` | Executable model of the `unchecked`/raw-pointer/FFI escape boundary: escape kinds, audit sites/reasons, obligations, approved/justified site-bound waivers, audited primitives, and safe/escape call graph; proved that accepted programs route non-safe primitive calls only through authorized audited escape sites, safe nodes never call non-safe primitives, and unaudited sites or invalid waivers never authorize calls | Abstract boundary contract model only; not a refinement of `lang audit`/`lang verify`, waiver policy, C ABI/callbacks/variadics, inline assembly, or external library behavior |
| `proofs/lean/ValidateExtendedCore.lean` (CLI wrapper `ValidateExtended.lean`) | Executable validator/translator from real `ir-json` to `SemanticsExtended.Program` for strings (literals, `str_len`/`str_get`, comparisons, string builtins), checked/unchecked 32/64-bit and narrow `i8`/`i16`/`u8`/`u16` integer casts, f64 constants/arithmetic/comparisons, and homogeneous arrays (including nested array types); machine-checked `validateFunction_sound`, `validateModule_sound`, plus `validateModule_progress`/`validateModule_preservation` trap-safety corollaries | Bool/str/aggregate casts and non-integer sources are explicitly rejected; Float-backed f64 arithmetic keeps the documented model/trusted-primitive caveat; no interprocedural frame/real-call correspondence |
| `proofs/lean/ValidateAggregate.lean` | Executable validator/translator from real `ir-json` to `AggregateSemantics.Program` for heterogeneous structs, arrays, enums, real-IR pattern-lowering primitives (`enum_tag`/`enum_payload`/scalar comparisons/branches/arithmetic), match-fallback `assert`, globals (embedded as extra typed locals), and aggregate/scalar calls with aggregate result types via a deterministic type-preserving call oracle (`callFn`); machine-checked `validateFunction_sound`, `validateModule_sound`, plus `validateModule_progress`/`validateModule_preservation` | Call soundness is relative to the oracle (type/well-formedness preserved; callee bodies are validated by `validateAllFunctions` but interprocedural callee semantics are not refined); explicitly rejects f64/str aggregate fields, casts, boxes/pointers/views, externs and non-`assert` builtins; real IR has no `match_arms` opcode; TypeEnv field/payload order is reversed to match compiler stack order |
| `proofs/lean/MemoryIrSemantics.lean`, `MemoryIrSafety.lean`, `ValidateMemory.lean` | Executable real-IR-shaped memory stack model and validator for scalar/array/struct operations, `Box` new/get/set/free, `laddr.local`/`laddr.global`/`lfield.addr`/`larray.addr`, raw pointer load/store and pointer arithmetic offsets, and borrowed view new/get/set/target/index operations; handles occupy `i64` slots as in real IR; explicit traps for null/dangling/freed/double-free/read-only/bounds/field/type errors; machine-checked `progress`, `preservation`, path/heap well-formedness preservation (`writePtr_preserves`, `setPath_preserves`, `readPtr_wellFormed`, `heapWellFormed_setAt`) and `ValidateMemory.validateModule_sound` plus progress/preservation corollaries | Abstract single-value heap cells monotone-indexed without reuse/OOM, structural local/global/field/array paths rather than byte addresses, pointer arithmetic offset must be zero to resolve; no user calls, enum/f64/str types, narrow casts or externs (rejected fail-closed); no refinement of the C backend/VM memory layout or allocator |
| `proofs/lean/Interp.lean` | Executable interpreter for the scalar/string/control-flow IR subset with differential tests | A proof that the interpreter matches the formal semantics or the native backends |
| `proofs/lean/X64Encode.lean` | x86-64 byte encoders for REX/ModRM, ALU register-register, mov, push/pop, immediates, relative call/jmp/jcc, ret, syscall; proved byte bounds and exact lengths | Full encoder/decoder/instruction-selection integration |
| `proofs/lean/X64Decode.lean`, `X64Semantics.lean` | Decoder round-trip/range theorems for the canonical encodings; small-step x86-64 register/flags/memory/RIP semantics with per-instruction correctness theorems and composition examples | Traps/faults, instruction fetch from memory, full ISA, and linking the semantics proof to the higher-level IR semantics |
| `proofs/lean/X64Emit.lean` | Lean x86-64 GNU-assembly backend slice for real `ir-json`; syscall-only runtime helpers and differential execution tests | All IR features; whole-program correctness proof |
| `proofs/lean/ElfA64.lean` | Direct AArch64 ELF64 static executable emitter from real `ir-json`, own encoder/ELF writer, W^X RX/RW segments, no external tools, QEMU tests | External symbols/relocations/shared; all IR features; formal emitter proof |
| `proofs/lean/ElfLinkProofs.lean` | Executable model and machine-checked invariants for the built-in static linker: checked ELF64 header/section-header/program-header layout arithmetic, PT_LOAD offset/vaddr congruence, RX/RW W^X flags, file/memory sizes and BSS zero-fill bounds, relocation value bounds (ABS64/32/32S, PC32/64, PLT32, GOTPCREL-family, AArch64 ABS/PREL/CALL26/JUMP26, extended RISC-V NONE/32/64/HI20/LO12/PCREL/BRANCH/JAL/CALL/CALL_PLT/GOT_HI20/TLS built-ins), PC-relative load-bias invariance, write-bounds preservation, SHT_REL sign-extended implicit addends, PLT/GOT slot allocation bounds, strong/weak/common symbol precedence, GC reachability closure, ICF alias byte/offset/symbol-remap invariants, a per-architecture relocation matrix with width/pc-relative/dynamic flags, and a fail-closed static/PIE/shared W^X output-policy checker rejecting W+X, IFUNC/TLSDESC, dynamic features on static outputs, and non-matrix widths | Not a refinement proof of `src/backend/elf_exec.c`; models fixed-base non-PIE layout (TLS/shared/PIE layouts share the checked arithmetic but are not fully modelled), uses checked 64-bit arithmetic where C wraps in some 64-bit relocation paths, models shared-header/PHDR placement through explicit segment-containment premises, models GC/ICF postconditions rather than the C worklist/size-pass algorithms, and policy/matrix checks are structural models not loader/emitter validation |
| `proofs/lean/ElfRefinement.lean` | Structural word-to-ELF bridge: total byte-validity and `4 * word-count` length for flattened RISC-V/AArch64 encoded word sections, concrete x86-64 encoder section byte validity, RISC-V hello text length/first-word decode through `RiscvDecode`, emitted static ELF contract + RX/RW flag word match + page-alignment bridge to `ElfLinkProofs`, RISC-V relocation-matrix entry/width agreement, and a static RISC-V output-policy acceptance theorem; 42 combined bridge/linker `#guard` checks with `ElfLinkProofs` | Structural/word-level bridge only; does not prove arbitrary-module word-to-ELF emission, `ElfX64Core`/`ElfA64`/`RiscvElf` source lowering equivalence, C linker behaviour, PIE/shared loader execution, dynamic loading, or machine-code execution equivalence |
| `proofs/lean/ElfX64Core.lean` (CLI wrapper `ElfX64.lean`) | Direct x86-64 ELF64 static executable emitter from real `ir-json`, own machine-code encoder and ELF writer, W^X RX/RW segments, no external assembler/linker/compiler/libc | External symbol/relocation/shared support; all IR features; formal proof that the emitter matches IR semantics |
| `proofs/lean/RealBackendX64.lean` | Bounded Lean x86-64 production backend CLI: decodes real `ir-json` (builtin ids synchronized with the compiler's 0..70 internal table including network ids 54..69 and contract check 70), validates it through a support-gated three-model dispatch (`ValidateExtendedCore` for scalar/string/f64/integer-narrow casts/arrays, `ValidateAggregateCore` for structs/arrays/enums/aggregate globals/calls/assert, `ValidateMemoryCore` for Box/pointer/view/laddr/casts/scalar builtins), and proves `validateX64Module_sound` plus `validateX64ModuleAny_sound`/`X64Validated` so accepted modules satisfy the corresponding formal `WellTyped` contract and gate. Emits static x86-64 ELF64 machine code without `cc`/`as`/`ld` (f64 SSE, int/narrow casts, heap-backed structs/arrays/enums/Box/pointer/view descriptors, >6 stack arguments up to 32, syscall-only runtime helpers, trap messages R0001/R0002/R0003/R0004/R0005/R0007/R0008), structurally self-checks the emitted bytes (`checkElf64_sound`, `Elf64Executable.wx`/`segment_bounds`/`entry_in_rx`, `buildExecutable_elf`, `buildExecutable_validates`), and runs through `scripts/lean-x64-backend.py`/`lang build --backend=lean-x64|auto` with parallel dependency `.olean` cache and content-addressed ELF result cache | Bounded subset only (no externs, function addresses, `str_concat`/OS/network builtins, f64<->int casts, aggregate+print combinations, narrow memory casts, dynamic linking; aggregate+memory programs use model-specific validators; emitted machine code is not yet proved semantically equivalent to the formal IR and runtime helpers/heap arena remain executable-only) |
| `proofs/lean/X64Lowering.lean` | Bounded, fail-closed x86-64 instruction-selection/lowering refinement slice from the formal scalar stack IR (`Lore.Semantics`) to actual `X64Encode` machine words decoded/executed by `X64Decode`/`X64Semantics`: 64-bit/boolean literals, local/global load/store, dup/pop/nop/label, add/sub/mul/div/mod on `i64`/`u64` with signed-overflow and divide-zero/`INT64_MIN/-1` trap outcomes (`ud2`/faulting `idiv`/`div`), setcc/movzx comparisons, jmp/jz/jnz with explicit branch-target obligations, 0-/1-argument direct calls with explicit entry+return `CalleeContract` continuation, ret, and direct `print_nl` write syscall; 15 executable `#guard` checks include exact emitted bytes, an executable machine run of real encoded add/push sequence, and `Interp.runModule` arithmetic/trap outputs; `FrameRelated`/`LocalsOn`/`GlobalsOn`/`StackOn` state-relation lemmas, relation update/preservation theorems, and `stepInstrTrap` refinement corollaries for representative unsigned add, signed add overflow/non-overflow, divzero, and ret | Bounded scalar subset only (`i32`/`u32`, f64/str, aggregates, pointers/views, casts, externs, unknown builtins and >1-argument calls are rejected by the support gate); signed division uses `intTruncDiv`/`intTruncRem` matching `Interp` rather than `Semantics`' unsigned approximation; `lower_cmp_bits` leaves the general `evalCmp`-to-`setcc` correspondence as a premise/partial wrapper, and signed relational comparisons are rejected; call continuation is conditional on the explicit callee contract (no interprocedural callee-body or whole-program simulation proof); no `src/`/`ElfX64Core` emission refinement, ELF/linker/loader, kernel syscall, or print formatter proof; only x86-64 is refined here |
| `proofs/lean/RiscvEncode.lean`, `RiscvDecode.lean`, `RiscvSemantics.lean` | RISC-V RV64I R/I/S/B/U/J encoders (ALU, immediate arithmetic/logical/shifts, byte/half/word/double loads/stores, branches including `bltu`/`bgeu`, jumps, `lui`/`auipc`, `ecall`/`ebreak`) with proved 32-bit word bounds, 4-byte little-endian serialization, decoder round trips (`decode_*` / `decodeInstr_*`), and small-step machine semantics per instruction (`stepBytes_*`); includes `RiscvAbi.lean` LP64/LP64D ABI slice | Instruction-selection/whole-program lowering proof; traps/faults and memory mapping are abstract; no equivalence to a production C lowering |
| `proofs/lean/RiscvElf.lean` | Direct RISC-V 64 ELF64 static emitter (`lean --run RiscvElf.lean -- --program hello|loop --output out.elf`): own assembler over `RiscvEncode`, symbolic label/branch fixups with range checks, little-endian `EM_RISCV` ELF64 header, W^X RX/RW `PT_LOAD` program headers, `.text`/`.data`/`.shstrtab` section headers, and a proved post-emission structural self-check (`checkElf64_sound`, `Elf64RiscvExecutable.wx`/`segment_bounds`/`entry_in_rx`/`text_section`, `emitHello_elf`, `emitLoop_elf`, concrete word/decoder lemmas); emits hello/write+exit via `ecall` and an arithmetic/loop+store/load program with no external assembler/linker/compiler | Bounded handwritten program subset only (not lowered from real IR); no whole-program machine-code/IR equivalence proof; emitted ELF is structurally validated and disassembled where tools exist but not executed because no qemu-riscv64 is installed in this environment; no direct C/RISC-V backend object/ELF path yet (BE-20 open) |
| `proofs/lean/A64Emit.lean` | Lean AArch64 GNU-assembly backend slice for real `ir-json`, syscall-only runtime, QEMU differential tests | Direct AArch64 machine-code/ELF emission; all IR features; formal semantics proof |
| `proofs/lean/A64Encode.lean` | AArch64 instruction-word encoders for MOVZ/MOVK/MOV/ADD/SUB/AND/ORR/EOR/LDR/STR/B/BL/B.cond/RET/SVC plus lowering extensions ADDS/SUBS/MUL/MSUB/SMULH/UDIV/SDIV/CSEL/CSINC/CSET/ASR63/UDF and `bCondRel_imm_one`; proved 32-bit word bounds, 4-byte serialization, and branch field/range lemmas | Decoder/semantics proofs are in `A64Decode.lean`/`A64Semantics.lean`; direct AArch64 object/ELF emission |
| `proofs/lean/A64Decode.lean`, `A64Semantics.lean` | Decoder round-trip/field-range/exact 4-byte advance theorems for the canonical AArch64 encodings, including the lowering-extension encodings (ADDS/SUBS/MUL/MSUB/SMULH/UDIV/SDIV/CSEL/CSINC/ASR63/UDF) with decode/stepWord lemmas; small-step machine model for `x0..x30`/XZR/SP, NZCV, little-endian memory, PC, and abstract SVC log, with per-instruction semantics, NZCV condition inversion, and MOVZ/MOVK, STR/LDR composition theorems | Traps/faults, instruction fetch from memory, full ISA, kernel SVC exception entry, and correspondence to the AArch64 emitter/ELF backend |
| `proofs/lean/A64Lowering.lean` | Bounded fail-closed AArch64 scalar instruction-selection/lowering refinement slice from the formal scalar stack IR (`Lore.Semantics`) to actual `A64Encode` words decoded/executed by `A64Decode`/`A64Semantics`: `i64`/`u64`/`bool` literals via MOVZ/MOVK, locals/globals load/store, dup/pop/nop/label, add/sub/mul/div/mod on `i64`/`u64` with signed-overflow `udf` guards and divide-by-zero / `INT64_MIN/-1` trap outcomes, comparison lowering with explicit condition/word-shape premise, jmp/jz/jnz with explicit branch-target obligations, conditional 0-/1-argument direct calls with explicit entry+return `CalleeContract`, ret, and direct `print_nl` (`write` syscall 64); `FrameRelated`/memory-region relation and preservation lemmas, step corollaries, and concrete byte/run/Interp `#guard` checks | Bounded scalar subset only: support gate rejects `i32`/`u32`, floats/strings, aggregates/pointers/views/casts, externs, unknown builtins and >1-arg calls; comparison wrapper retains explicit word-shape premise and signed relational comparisons are rejected; signed multiplication overflow uses the standard `smulh`/sign-extension criterion; signed modulo formal step result is the emitted `msub` residue expression; no whole-program/interprocedural callee-body simulation; no `src/`/`A64Emit`/`ElfA64`/ELF/linker/loader/kernel/print-formatter refinement; no RISC-V lowering proof |
| `proofs/lean/RiscvLowering.lean` | Bounded fail-closed RISC-V scalar lowering/encoding refinement slice from formal stack IR (`Lore.Semantics`) to actual `RiscvEncode` words decoded/run by `RiscvDecode`/`RiscvSemantics`: `i64`/`u64`/`bool` literals via base-2048 `addi`/`slli` materialization, local/global load/store, dup/pop/nop/label, add/sub/mul/div/mod on `i64`/`u64` with explicit signed-overflow/divzero/`INT64_MIN/-1` trap outcomes (branch over illegal word), jmp/jz/jnz with explicit target obligations, conditional 0-/1-argument calls under explicit `CalleeContract`, ret, and direct `print_nl` (`write` syscall 64 via `ecall`); 23 executable `#guard` checks (exact bytes/lengths, executable encoded add run, encoded div-by-zero trap, Interp arithmetic/trap) | Bounded scalar subset only; support gate rejects `i32`/`u32`/floats/strings/aggregates/pointers/views/casts/externs/comparisons/unknown builtins and >1-arg calls; base RV64I plus added RV64M mul/div/rem words (no pure-base software mul/div proof); no whole-program/interprocedural callee-body simulation; no `src/backend/riscv64*`/`RiscvElf`/ELF/linker/loader/kernel/print-formatter refinement; not a full production backend proof |

Contract/refinement production alignment receipt (VER-7/AG-11): `lang verify`
now uses deterministic `verify-v1` receipts, normalized formulas, `E0353`
formula-rejection diagnostics, bounded boolean-DNF + exact linear
Fourier-Motzkin refutation (limits 12 variables / 160 constraints / 24
branches / 48 literals), same-module call-site `requires` obligations with
`ensures` propagation for direct call bindings/returns, and fail-closed
residual/runtime-checked statuses. `tests/unit/test_verify.c` exercises
proved/failed linear/disjunctive/boolean obligations, call contracts,
overflow/div-zero/malformed formula rejection, waiver receipt validation, and
byte-identical query output. The Lean `ContractSemantics` model remains an
abstract finite-domain soundness model, not a refinement proof of the
production solver; see `spec/contracts.md` §13.5 for exact limits.

Commands:

```sh
make proof-audit
make lean-proofs
# or, specifically:
python3 scripts/proof_audit.py --report build/proof-audit.json \
  --cache-report build/proof-cache-receipt.json
python3 scripts/proof_audit.py --no-cache --quiet
LANG_PROOF_CACHE=0 python3 scripts/proof_audit.py --cache-dir .lang-cache/proof
python3 tests/lean/test_proof_audit.py
python3 tests/tools/test_proof_separation.py
bash tests/lean/test_semantics_safety.sh
bash tests/lean/test_optimizer_semantics.sh
bash tests/lean/test_ssa_and_validation.sh
bash tests/lean/test_contract_semantics.sh
bash tests/lean/test_memory_semantics.sh
bash tests/lean/test_ownership_cleanup.sh
python3 tests/lean/test_lean_interp.py
python3 tests/lean/test_lean_x64.py
python3 tests/lean/test_lean_elf.py
python3 tests/lean/test_lean_real_backend.py
python3 tests/lean/test_lean_backend_cli.py
python3 tests/lean/test_lean_differential.py
python3 tests/differential/run_diff.py --pair direct-lean-x64 --corpus lean-x64
python3 tests/differential/run_diff.py --pair direct-lean-x64 --corpus lean-x64
python3 tests/lean/test_lean_riscv_elf.py
python3 tests/lean/test_lean_a64.py
python3 tests/lean/test_lean_validator.py
bash tests/lean/test_source_type_escape_dynamic.sh
bash tests/lean/test_x64_lowering.sh
bash tests/lean/test_aggregate_semantics.sh
bash tests/lean/test_concurrency_semantics.sh
bash tests/lean/test_runtime_abi.sh
bash tests/lean/test_runtime_abi_machine.sh
bash tests/lean/test_runtime_abi_lifecycle.sh
bash tests/lean/test_elf_link_proofs.sh
bash tests/lean/test_x64_decode.sh
bash tests/lean/test_a64_decode.sh
bash tests/lean/test_a64_lowering.sh
# extended/aggregate/memory validator bridges are compiled and differentially tested by:
python3 tests/lean/test_lean_validator.py
```

The gate runs the deterministic proof audit and rejects `sorry`, `admit`,
`axiom`, `unsafe`, `native_decide`, and `implemented_by` in
`proofs/lean/*.lean`; it also runs Lean checks over real
`lang --emit=ir-json` output.

### Source-subset typing and value-preservation receipt (VER-3/VER-4/VER-5/S4/S5 slice)

`proofs/lean/SourceTypeSystem.lean` now models an executable checker for scalar
bool/`i32`/`i64`/`u32`/`u64` expressions (all `Semantics.UnOp`/`BinOp`/`CmpOp`
forms and `if` expressions) plus statement blocks with mutable local
assignment, nested conditional blocks and early `return`.  The executable
expressions/block checkers are proved sound (`infer_sound`,
`checkBlock_sound_accepts`); accepted functions are compiled to formal stack IR
and proved well-typed, progress-safe and preservation-safe
(`checkFunction_source_wellTyped`, `checkFunction_sound`,
`checkFunction_progress`, `checkFunction_preservation`).  The source evaluator
is proved total and type-preserving on well-typed expressions/blocks and
returning on all-return blocks (`evalExpr_typed`, `evalBlock_typed`,
`evalBlock_returns`), and the compiler is proved to execute in formal IR to
the same returned value for every well-typed initial local state
(`compileExpr_runs`, `compileBlock_runs_accepted`,
`checkFunction_value_preservation` over an inductive `RunsTo` closure of actual
`Lore.Semantics.Program.step`).  Seventeen `#guard` checks cover accepted and
rejected programs plus run/evaluator agreement.  `OwnershipSafety.lean` adds
`viewWrite_readonly_traps`, ``viewWrite_bounds_traps`, `viewRead_bounds_traps`, and the fail-closed sequential ownership/borrow plan checker (`runPlanOp`, `checkOwnershipPlan`, `checkOwnershipPlan_ownsOk`, `accepted_plan_safe`) with `#guard` accept/reject examples.  Exact limits: these
are standalone models, not refinements of `src/frontend`, the production
ownership checker, or the production compiler; there is no ownership/views/
loans, tuple/fixed-array/enum/aggregate, string/float/cast, contract,
interprocedural-call or FFI modeling in this source subset, and no production
observable-value refinement is claimed.

Receipts: `bash tests/lean/test_source_type_escape_dynamic.sh` = passed
(17/10/7 `#guard` checks, new theorem-surface `#check`s);
`bash tests/lean/test_ownership_cleanup.sh` = passed (33 `#guard` checks, new
view-trap `#check`s); `python3 tests/lean/test_proof_audit.py` = 10 tests
passed; `make -s proof-audit` = OK (61 modules, 547/547 manifest theorems
verified, 0 forbidden-token violations, theorem graph 2311 nodes/3489 edges,
kernel axiom audit executed 547 theorems/0 violations, coverage entries 47
[executable-only=1, infrastructure=3, model-proved=2, partial=41]);
`make -s strict-check` = OK (1023 files scanned); `make -s spec-check` = OK (version=0.0.1-scaffold, features=51, codes=41 [E26 R8 W7], grammar_draft_productions=74/110, conformance_files=255, rule_matrix_entries=116).  Full
`bash scripts/gate.sh` was not run for this slice.

### Integrated source/ownership/cleanup/contract/optimizer chain receipt (VER-3/4/5/6/7/9/13/S4/S5/S10 slice)

`SourceTypeSystem.lean` now also models fixed arrays, tuples and tagged enums
with fail-closed projection/index/payload failures and executable `inferA`/
`evalA` type preservation, plus fuel-bounded `loop`/`break`/`continue`
statement checking and type-preserving evaluation (explicit timeout on fuel
exhaustion).  `OwnershipSemantics.lean`/`OwnershipSafety.lean` add a fail-closed
sequential ownership/borrow plan checker preserving `OwnsOk` with no trap;
`CleanupSemantics.lean`/`CleanupSafety.lean` add a done/no-trap cleanup-plan
gate, normal-exit trace and static repeat expansion; `ContractSemantics.lean`/
`ContractSafety.lean` add bounded-domain compositional call summaries and
runtime call-contract soundness/fail-closed theorems.  `CompilerChain.lean`
couples these gates with the proved formal-IR validator and adds a
straight-line source→single-block-CFG bridge whose accepted optimizer
translation-validation certificate proves the optimized CFG is `WellTyped` and
returns the same source-evaluator/formal-IR value.

Receipts for this slice:
`bash tests/lean/test_compiler_chain.sh` = passed (14 chain `#guard` checks,
22 theorem-surface checks; 42 source `#guard` checks);
`bash tests/lean/test_source_type_escape_dynamic.sh` = passed (42/10/7
`#guard` checks); `bash tests/lean/test_ownership_cleanup.sh` = passed (53
`#guard` checks); `bash tests/lean/test_contract_semantics.sh` = passed (43
`#guard` checks); `bash tests/lean/test_optimizer_semantics.sh` = passed (12
`#guard` checks); `bash tests/lean/test_ssa_and_validation.sh` = passed (27
`#guard` checks); `make -s proof-audit` = OK (63 modules, 643/643 manifest
theorems verified, 0 forbidden-token violations, theorem graph 2744 nodes/4605
edges, kernel axiom audit executed 643 theorems/0 violations, coverage entries
61 [executable-only=1, infrastructure=3, model-proved=2, partial=55], 10
proof-audit regression tests passed); `make -s strict-check` = OK (1031 files
scanned); `make -s spec-check` = OK (version=0.0.1-scaffold, features=51,
codes=41 [E26 R8 W7], grammar_draft_productions=74/110,
conformance_files=255, rule_matrix_entries=116).  Full `scripts/gate.sh` was
not run.

Honest limits: this is still model-level work, not a refinement of the
production C frontend/type checker/borrow checker/cleanup lowering/verifier/
optimizer.  The aggregate/tuple/fixed-array/enum and loop layers are separate
executable typing/evaluation models and are not compiled to formal IR or
lowered by the optimizer bridge; loop evaluation is fuel-bounded with explicit
timeout.  Ownership plans are sequential with no branching or interprocedural
borrow propagation; cleanup plans cover static statement lists/repeat
unrolling, not dynamic loop lowering; call summaries are bounded finite-domain
certificates without recursive summary induction or SMT completeness.  The
optimizer bridge accepts only straight-line scalar source functions
(conditionals, loops, aggregates, calls and externs fail closed) and validates
only certified replay of the modeled optimizer pass subset under explicit
`SameOracles`; no single integrated theorem for the full safe language is
claimed.

### Bounded x86-64 lowering receipt (VER-15/S5/S6 slice)

`bash tests/lean/test_x64_lowering.sh` = passed (15 `#guard` checks, 24
theorem-surface `#check`s); `make -s proof-audit` = OK (58 modules, 425/425
manifest theorems verified, 0 forbidden-token violations, 0 kernel axiom
violations, 38 coverage entries); `bash tests/lean/test_x64_decode.sh` =
passed; `bash tests/lean/test_semantics_safety.sh` = passed; `make -s
strict-check` = OK (910 files scanned). Full gate was not run. This proves only
the bounded scalar x86-64 lowering/encoding slice described above, not
whole-program/interprocedural/backend/ELF/linker/loader/runtime refinement or
other target lowering.

### Bounded AArch64 lowering receipt (VER-15/VER-16/VER-19/S5/S6 slice)

`bash tests/lean/test_a64_lowering.sh` = passed (17 `#guard` checks, 37
theorem-surface `#check`s, including 6 exact emitted-byte guards, a manual
encoded add-sequencing machine run, and Interp arithmetic/trap examples);
`make -s proof-audit` = OK (59 modules, 501/501 manifest theorems verified, 0
forbidden-token violations, 0 kernel axiom violations, 43 coverage entries);
`bash tests/lean/test_a64_decode.sh` = passed; `python3
tests/lean/test_lean_a64_elf.py` = passed; `make -s strict-check` = OK (982
files scanned). Full gate was not run. This proves only the bounded scalar
AArch64 lowering/encoding slice described above (with explicit comparison
shape/callee/trap and signed multiplication/modulo model limits), not
whole-program/interprocedural callee-body or production `A64Emit`/`ElfA64`/
ELF/linker/loader/runtime/formatter refinement, and not RISC-V lowering.

### Bounded RISC-V lowering receipt (VER-15/VER-16/VER-19/S5/S6 slice)

`bash tests/lean/test_riscv_lowering.sh` = passed (23 `#guard` checks, 44
theorem-surface `#check`s); `make -s proof-audit` = OK (62 modules, 606/606
manifest theorems verified, 0 forbidden-token violations, theorem graph 2647
nodes/4478 edges, kernel axiom audit executed 606 theorems/0 violations,
coverage entries 50 [executable-only=1, infrastructure=3, partial=46]); `bash
tests/lean/test_riscv_decode.sh` = passed (encoder/decoder/semantics/ABI/ELF
compile checks); `python3 tests/lean/test_lean_riscv_elf.py` = passed
(structural/encoding ELF checks, no QEMU); `make -s strict-check` = OK (1025
files scanned); `make -s spec-check` = OK (features=51 codes=41
grammar_draft_productions=74/110 conformance_files=255
rule_matrix_entries=116). Full gate was not run. This proves only the bounded RISC-V scalar lowering/encoding slice
described above (RV64I base plus RV64M mul/div/rem words; comparisons,
>1-argument calls, signed relational/extern/aggregate/float/string IR, and
whole-program/interprocedural callee bodies are rejected or unproved), not
production `src/backend/riscv64*`, `RiscvElf`, ELF/linker/loader/runtime/
kernel/print-formatter refinement, or any full production backend claim.

Combined post-merge `make -s proof-audit` = OK (66 modules, 991/991 manifest theorems verified, 0 forbidden-token violations, theorem graph 2842 nodes/4678 edges, kernel axiom audit executed 991 theorems/0 violations, coverage entries 66 [executable-only=1, infrastructure=3, model-proved=2, partial=60], 10 proof-audit regression tests passed).

### Stateful runtime/ABI lifecycle receipt (VER-17/S7 slice)

`bash tests/lean/test_runtime_abi_lifecycle.sh` = passed (23 `#guard` checks,
26 theorem-surface `#check`s); `bash tests/lean/test_runtime_abi.sh` = passed
(123 `#guard` checks); `bash tests/lean/test_runtime_abi_machine.sh` = passed
(59 `#guard` checks); `make -s proof-audit` = OK (61 modules, 537/537 manifest
theorems verified, 0 forbidden-token violations, 0 kernel axiom violations,
theorem graph 2271 nodes/3439 edges, 45 coverage entries [executable-only=1,
infrastructure=3, partial=41], 10 proof-audit regression tests passed);
`make -s strict-check` = OK (1014 files scanned); `make -s build/lang` +
`python3 scripts/spec-check.py --root .` = OK (features=51, codes=41,
grammar_draft_productions=74/110, conformance_files=251,
rule_matrix_entries=116). Full `bash scripts/gate.sh` was not run. This proves
only the bounded stateful allocator-accounting/reuse and handle-table
transition model described above, not whole-runtime/assembly refinement,
allocator chunk/free-list/coalescing/magazine/realloc internals, refcounts,
locking/arenas, startup/exit, or kernel behavior.

### Expanded runtime/ABI and ELF word-refinement receipt (VER-14/VER-15/VER-16/VER-17/VER-19/S6/S7 slice)

`RuntimeAbi` now includes the RISC-V 64 register/syscall convention model and
Linux syscall-number table. `RuntimeAbiMachine`/`RuntimeAbiRefinement` add
fail-closed exact-byte models/refinements for x86-64 and AArch64
`lang_rt_sub_i32`, `lang_rt_neg_i32`, AArch64 `lang_rt_assert`,
`lang_rt_abi_version`, and `lang_rt_futex_wake` syscall-number/terminal
outcomes, plus byte/execution guards for x86-64/AArch64 i64 add/sub helper
bodies (not full signed-i64 contract theorems). `RuntimeAbiLifecycle`/
`RuntimeAbiLifecycleSafety` add a futex waiter-conservation model and a
startup ABI-version/exit-status/exit-group mapping with fail-closed theorems.
`ElfLinkProofs` extends relocation models to RISC-V and a per-architecture
matrix/policy model covering W^X, PIE/shared dynamic feature gating, IFUNC/
TLSDESC rejection, and width checks. `ElfRefinement` connects encoded word
byte sections, `RiscvElf` structural contracts/flags/first-word decode, and
RISC-V relocation-matrix entries to the linker contract model. Limits: all
runtime additions remain bounded assembly-helper/contract models or structural
byte-level checks; kernel futex scheduling, full runtime/librt refinement,
whole-program/i64 runtime arithmetic refinement, C linker/emitter refinement,
object-file relocation application for arbitrary modules, loader execution,
and complete all-target lowering remain open TCB.

Receipts: `make -s proof-audit` = OK (63 modules, 991/991 manifest theorems
verified, 0 forbidden-token violations, theorem graph 2784 nodes/4598 edges,
kernel axiom audit 963 theorems/0 violations, 57 coverage entries
[executable-only=1, infrastructure=3, model-proved=2, partial=51], 10
proof-audit regression tests passed); `bash tests/lean/test_runtime_abi.sh`
= passed (133 `#guard` checks); `bash
tests/lean/test_runtime_abi_machine.sh` = passed (124 `#guard` checks);
`bash tests/lean/test_runtime_abi_lifecycle.sh` = passed (36 `#guard`
checks); `bash tests/lean/test_elf_link_proofs.sh` = passed; `bash
tests/lean/test_elf_refinement.sh` = passed (42 combined bridge/linker
`#guard` checks); `python3 scripts/strict-check.py` = OK (1031 files);
`make -s build/lang` + `python3 scripts/spec-check.py --root .` = OK
(features=51, codes=41, grammar_draft_productions=74/110,
conformance_files=255, rule_matrix_entries=116). Full `bash
scripts/gate.sh` was not run.

## Lean x86-64 backend CLI/script path and differential CI (BE-19/C4/CI-121/VER-19/VER-23 slice)

The bounded verified Lean x86-64 backend is now reachable through two
documented integration paths, both consuming real compiler `ir-json` and
never selecting a fallback backend:

- **Direct CLI:** `lang build --backend=lean-x64 <file> -o <elf>` emits real
  `lore-ir` JSON with the normal frontend/IR pipeline (honoring `-O0..-O3` and
  `--min-size`), invokes `scripts/lean-x64-backend.py`, and installs the
  resulting static x86-64 `ET_EXEC` ELF64 atomically. `--backend=auto` selects
  this verified path for supported programs and fails closed on unsupported IR;
  native fallback (`direct`/`fast`) happens only with explicit
  `--fallback=native|direct|fast` (never on malformed IR/validation/toolchain
  failures). `--emit=ir` and `--emit=ir-json` remain backend-independent and
  work with these selectors; `--emit=asm|obj|elf|pie|shared|c-header`,
  `--runtime=shared`, `--target`, `--ir-profile`, `--profile-out`, and linked
  extra inputs are rejected with exit `2` diagnostics. Normal
  `--backend=direct|arm64|fast|riscv64|llvm` builds never load this path and
  require neither Lean nor Python beyond the existing compiler/toolchain
  requirements.
- **Standalone script:** `python3 scripts/lean-x64-backend.py <source.lore> -o
  <elf> [--opt 0..3] [--lang PATH] [--keep-ir FILE]` or `--ir-json FILE` (or
  `--source FILE`) runs only the Lean backend. It validates the consumed IR in
  Lean, invokes the pinned Lean 4.10.0 toolchain (`--lean`/`LANG_LEAN`, PATH or
  elan toolchain verified against `proofs/lean/lean-toolchain`), compiles the
  needed proof dependency `.olean`s into a content-hash cache
  (`build/lean-x64-cache`, or `--cache-dir`/`LANG_LEAN_CACHE`), compiles
  independent dependency levels in parallel, caches resolved-version checks
  and emitted ELF results keyed by dependency closure and IR bytes
  (`--cache-report`, corruption recovery, `--no-cache` /
  `LANG_LEAN_BACKEND_CACHE=0`), and runs the Lean backend with
  `PATH=/nonexistent` so `cc`, `as`, `ld`, or any other external tool cannot
  be consulted for emission. The script re-checks the ELF64 header/machine
  before atomically installing a `0755` executable.
  Exit codes are `0` success, `1` malformed IR/Lean failure, `2`
  usage/IO/environment or wrong/missing pinned-toolchain failure, and `3` valid
  IR outside the bounded backend subset (reported loudly, no fallback).
  Missing source/compiler, malformed JSON, unsupported f64/aggregate/array/
  cast/extern/function-value/dynamic features, wrong Lean version, or a
  missing Lean toolchain all fail closed and leave no output artifact.
- **Differential harness:** `tests/differential/run_diff.py` now supports the
  `lean-x64` engine and hyphenated pairs `direct-lean-x64` (legacy `vm-lean-x64` is opt-in only)
  (`parse_pair` matches known engine names). It builds the Lean ELF from each
  `.lore` source via the script with the same `-O` level, executes it, and
  compares stdout, exit status, and trap codes (`R####`) against direct/VM.
  Named corpora: `lean-x64` is a curated 41-fixture supported corpus spanning
  VM fixtures, optimizer differential fixtures, conformance contracts/traps,
  and `tests/lean/x64_corpus/` (arith/wide/shift/comparison, strings, globals,
  recursion, assertion, f64, casts, arrays, structs, enums, Box/pointers/
  views, 8-arg calls, and trap diagnostics); `lean-x64-fast` is a 12-fixture
  representative subset.
  `--allow-unsupported` (only valid for pairs including `lean-x64`) records a
  valid-subset rejection as an explicit `unsupported` result rather than a
  failure, never as a pass; without it any unsupported rejection fails.
  `--min-passed N` prevents an empty-effective-corpus false green. The
  default full-corpus direct-vs-Lean run uses `direct-lean-x64 --corpus full
  --allow-unsupported --min-passed 69` (legacy `vm-lean-x64` is opt-in only
  and requires `make WITH_VM=1`); on the baseline full corpus it reports
  `passed=69`, `unsupported=81`, `skipped=178` (frontend compile-error
  fixtures), `failed=0`, and the supported direct corpus reports `passed=41`,
  `unsupported=0`, `skipped=0`; JSON receipts carry
  `passed/skipped/unsupported/failed/results`.
- **Gate/CI wiring:** `make lean-diff` runs the script/CLI positive/failure
  suite, differential harness self-tests, and curated direct-vs-Lean parity
  (also wired into `scripts/gate.sh` and a dedicated `lean-diff` job in
  `.github/workflows/ci.yml` with pinned Lean installation).
  `make lean-diff-full` runs the full-corpus direct-vs-Lean differential
  (explicit unsupported accounting and `--min-passed`) plus the
  supported-corpus direct differential, emits
  `build/lean-x64-full-direct-diff.json` and `build/lean-x64-direct-diff.json`,
  and is wired into a nightly workflow job that uploads both receipts.

Tests and receipts: `python3 tests/lean/test_lean_backend_cli.py` covers 184
positive/failure checks (source/ir-json emission, isolated-PATH determinism,
runnable ELF64, unsupported exit-3 with no artifact, malformed IR, missing
compiler/Lean, wrong Lean version, same-input/output rejection, CLI positive
determinism, backend-independent ir-json, unsupported CLI failure, rejected
flag combinations, missing-Lean CLI failure, a direct build succeeding with
Lean off PATH, supported f64/array/struct/memory cases, result-cache miss/hit/
corruption/bypass reports, and `auto` select-plus-explicit-fallback behavior).
`python3 tests/lean/test_lean_differential.py` covers 33 checks (corpus
breadth, fast direct/VM parity, unsupported default failure, explicit
`unsupported` accounting, `--min-passed`, invalid option handling).
`python3 tests/lean/test_lean_real_backend.py` passes 23 embedded differential
cases including f64, casts, arrays, structs, enums, Box/pointers/views,
8-argument calls and trap diagnostics after synchronizing compiler builtin ids
through 70 (network ids 54..69 + contract check 70) across `IrJson`,
`ValidateExtendedCore`, `ValidateMemoryCore`, `RealBackendX64`, `ElfX64Core`,
`X64Emit`, `A64Emit`, `ElfA64`, `Interp`, `Validate`, and `ValidateMemory`.
Limits: the bounded backend subset still excludes externs, function values,
`str_concat`/OS/network builtins, f64<->int casts, aggregate+print
combinations, narrow memory casts and dynamic linking; aggregate/memory
validators are model-specific and not refined to the emitter; whole-program
machine-code semantic equivalence and default `--backend=direct` replacement
remain open (BE-19/C4/VER-19). Normal builds do not invoke Lean, and proof
checking stays in CI/Lean-specific targets.

## Proof linting, kernel audit, and coverage (VER-20/21/22)

`scripts/proof_audit.py` (Python standard library only) is the deterministic
proof-audit entry point. It reads the checked-in manifest
`proofs/lean/proof-manifest.json` and writes `build/proof-audit.json`:

- **Forbidden-token lint:** scans every `proofs/lean/*.lean` module outside
  comments and string literals for the manifest's required forbidden tokens
  (`sorry`, `admit`, `axiom`, `unsafe`, `native_decide`, `implemented_by`).
- **Pinned Lean resolution:** reads `proofs/lean/lean-toolchain`
  (`leanprover/lean4:v4.10.0`), finds that exact toolchain (explicit flag/env,
  matching elan toolchain, or `PATH`), and fails on a missing or mismatched
  version.
- **Module graph and compilation:** records local imports, rejects missing or
  cyclic local modules and unlisted proof modules, and compiles every module in
  a private temporary directory under the pinned Lean toolchain.
- **Manifest theorem signature gate:** pins 425 key theorem declarations across
  the proof modules by exact normalized statement. Missing, renamed,
  relocated, or weakened declarations fail the audit; the manifest's required
  forbidden tokens and allowed axioms cannot be silently weakened either.
- **Kernel axiom audit:** generates a Lean file per manifest theorem module
  (separately to avoid standalone-model namespace collisions), runs
  `#print axioms` for each manifest theorem, and accepts only `propext`,
  `Classical.choice`, and `Quot.sound`. Missing or unexpected output fails.
- **Proof-check cache:** successful module compilation plus `#print axioms`
  audit results are stored in a deterministic content-addressed cache under
  `.lang-cache/proof/<key>.json` (override with `--cache-dir DIR` or
  `LANG_PROOF_CACHE_DIR`). The key hashes the proof-tree source digest, every
  `proofs/lean/*.lean` file, `proofs/lean/proof-manifest.json`, the pinned and
  detected Lean toolchain identity, Lean compile/audit flags and locale
  (`LEAN_PATH=.`, `LANG=C`, `LC_ALL=C`), the audit script content hash, and
  the ordered module dependency closure with per-module source hashes. Cache
  writes use a per-directory `flock` lock, temp-file + `fsync` + atomic
  `rename`, directory `fsync`, and a SHA-256 payload checksum. Reads reject
  missing, truncated/invalid, key-mismatched, checksum-mismatched, and
  untrusted-payload entries and rebuild them; the cached audit must cover
  exactly the manifest theorems/modules with only allowed axioms and no
  violations. Static lint/manifest/coverage checks and pinned-Lean resolution
  always run before a cache hit, failed audits are never cached, and a hit
  never spawns module compilation or `#print axioms` (only `lean --version`
  for toolchain verification). Disable with `--no-cache` or
  `LANG_PROOF_CACHE=0`; `--cache` explicitly enables it. `--cache-report PATH`
  (or `LANG_PROOF_CACHE_REPORT`) writes a deterministic
  `proof-cache-receipt` JSON with status (`hit`/`miss`/`bypass`), key inputs,
  artifact checksum, rebuild reason, and Lean invocation count; the
  `build/proof-audit.json` report includes only deterministic cache identity
  (`proof_cache.format`/`key`/`key_inputs`), so hit, miss, and bypass reports
  are byte-identical. `lang report proof-status` reads both uncached and
  cached reports (optionally surfacing `proof_cache_format`/`proof_cache_key`).
- **Build separation:** the Makefile resolves Lean only inside proof targets;
  `make all`, `make build/lang`, `lang build`, and `lang check` never resolve
  or spawn Lean or run proof checking. `tests/tools/test_proof_separation.py`
  runs a trap `lean` executable in `PATH`/`LEAN`/`LEAN_BIN` during `make all`
  plus `lang build`/`check` and asserts zero invocations, and checks
  `make -n -B all`/`build/lang` recipes for proof invocations; it is wired
  into `scripts/gate.sh` and `make python-tests`.
- **Theorem dependency graph and coverage matrix:** emits the full static
  theorem graph (nodes/edges), module import graph, and task/feature/module/
  theorem coverage matrix with explicit `partial`/`executable-only`/
  `infrastructure` statuses and limits. Coverage statuses are honest summaries,
  not extra proofs.
- **Regression tests:** `tests/lean/test_proof_audit.py` injects each
  forbidden token, removes and weakens manifest theorems, attempts to add an
  axiom or drop a required token, breaks module compilation, checks
  disallowed-axiom parsing, verifies success on a clean module, and checks
  byte-identical repeated reports. It also exercises a warm cache hit with
  zero elaboration invocations and bounded time, source/toolchain edits
  invalidating keys, truncated and checksum-tampered entries rebuilding,
  deterministic cache artifacts and receipts across cache directories,
  `--no-cache`/environment bypass and invalid-config failures, missing Lean
  failing loudly even when a warm cache exists, and rejection of
  untrusted cached audit payloads.
- **Coverage/safety regression baseline:** `scripts/regression-gate.py`
  compares the proof audit and stdlib safety audit with
  `spec/regression-baseline.json` and fails on stale proofs, removed or
  weakened coverage entries, removed modules/theorems/artifacts, changed
  coverage limits, new unchecked/extern/raw/asm/FFI sites or waivers, policy
  weakening, or removed/changed safety inventory entries; see
  [`fuzzing.md`](fuzzing.md).

Local cache/separation receipt (worktree host, not a pinned benchmark):
`python3 scripts/proof_audit.py --report build/proof-audit.json
--cache-report build/proof-cache-receipt.json` = OK (58 modules, 425/425
manifest theorems, 0 forbidden-token violations, 2057 graph nodes/2742 edges,
kernel axiom audit executed 425/0 violations, 38 coverage entries
`executable-only=1, infrastructure=3, partial=34`; first cold miss
`lean_invocations=94`, ~123 s; warm hit `lean_invocations=0`, ~1.2 s raw
audit; key
`8b1c134e11211ed457e8ae982db0ecd08e6adfdacf9563bbcd73c79b0d8f6335`,
artifact checksum
`6188b78358c88298a11d0f942079c975c8b4960a57e0039eee2416967db6f021`);

`python3 tests/lean/test_proof_audit.py` = 10 tests passed;
`python3 tests/tools/test_proof_separation.py` = 2 tests passed;
`make -s proof-audit` = OK; `build/lang report proof-status --json --from
build/proof-audit.json` = OK (425/425 theorems, kernel audit executed);
`make -s strict-check` = OK (951 files scanned), `make -s spec-check` = OK.
`make -s lean-proofs` shell stages through `test_x64_decode.sh` and the
standalone Lean compiles pass (including a fixed `LEAN_PATH=.` for
`ElfX64Core`), but the target stops later at the pre-existing
`IrJsonCli` builtin-table mismatch on `tests/conformance/contract_runtime_ok.lore`
(not caused by the cache/separation changes) and is not claimed as a pass.
Limits: caching covers the audit's module compilation and kernel-axiom
elaboration, not the separate Lean differential test scripts run by
`make lean-proofs`; there is no cache size/LRU/eviction budget or garbage
collection (remove `.lang-cache/proof` or pass `--cache-dir`/`--no-cache`),
the pinned Lean compiler/kernel and Python audit script remain TCB, and no
prebuilt/pinned verified compiler artifact is shipped yet (the remaining
CS-67 item). `make proof-audit` never trusts a cache entry for a changed
source/manifest/toolchain/flag/dependency closure or a corrupt/checksum-bad/
untrusted payload, and release attestations still bind the deterministic
`proof_source_sha256` and audit contents independently of cache state.

The current TCB, trust boundary, supply chain/toolchain pinning, FFI/runtime/
linker assumptions, and threat model are audited in
[`docs/tcb.md`](tcb.md).

## Trusted computing base

The safety claim is relative to the documented TCB in
[`docs/tcb.md`](tcb.md): the Lean kernel/compiler and pinned Lean 4.10.0
toolchain, the Python audit script/interpreter, the operating system and
hardware (published ISA/ABI assumptions, not proved), and the current C
compiler/VM/runtime/linker/external-toolchain and FFI/`unchecked` surfaces.
External assemblers, linkers, `cc`, and LLVM are **outside** a fully verified
backend claim. They may remain temporarily as differential or release oracles,
but the production default path must eventually emit machine code and ELF
directly from Lean. The audit does not prove the C implementation; see
`docs/tcb.md` and the coverage limits in `proofs/lean/proof-manifest.json`.

## Required proof chain

1. Safe core calculus, memory/ownership/borrowing/concurrency semantics, and
   type-system/verifier soundness.
2. Real IR decoder/validator connected to the formal semantics.
3. Every optimizer pass proved semantics-preserving (or translation-validated
   with a Lean-checkable certificate).
4. ABI/layout classifier proved equivalent to the generated lowering for each
   target.
5. Instruction selection and machine-code encoding proved to implement the
   formal instruction semantics for x86-64, AArch64, RISC-V 64, and any other
   claimed target.
6. ELF/object writer and linker relocation/layout proofs, including W^X,
   PIE/shared behavior if claimed, and deterministic output.
7. Runtime/ABI model for traps, allocation, strings/arrays, atomics, threads,
   channels, and tasks, matching the generated code contract. The trap/
   arithmetic/string/copy/allocator/handle/register contract slice is modeled
   in `RuntimeAbi.lean`/`RuntimeAbiSafety.lean`, and `RuntimeAbiMachine.lean`/
   `RuntimeAbiRefinement.lean` prove a bounded instruction-level refinement
   slice for selected helper sequences; full assembly/runtime refinement and
   the concurrency/scheduler implementation remain open.
8. TCB audit, proof coverage matrix, and reproducible proof/release gates.

## Architecture-specific notes

- **x86-64:** SysV AMD64 ABI and little-endian ELF64; `RealBackendX64.lean`
  now runs a bounded validated direct path from real `ir-json` to static
  ELF64 machine code with no external `cc`/`as`/`ld`, plus a proved ELF64
  structural self-check; `X64Lowering.lean` additionally proves a bounded
  instruction-level refinement slice from the formal scalar stack IR to
  actual encoded x86-64 words (with explicit trap and call-contract limits);
  whole-program machine-code semantics, interprocedural callee-body
  correspondence, and the full language surface remain pending.
- **AArch64:** AAPCS64 ABI, 32-bit little-endian instruction words, `x0..x7`
  argument registers, `x8` indirect-result pointer for large aggregates;
  encoder word-bound lemmas, decoder round trips, and small-step machine
  semantics for the encoded subset exist, and an assembly backend slice is in
  progress.
- **RISC-V 64:** RV64I encoder/decoder/semantics coverage and a bounded direct
  Lean ELF64 static emitter (`RiscvElf.lean`) now exist: hello/write+exit via
  `ecall` and an arithmetic/loop program with load/store, emitted without
  external tools and checked for ELF64 layout, W^X RX/RW segments, entry in RX,
  `.text` presence, and instruction encoding word bounds.  QEMU execution is
  not verified in this environment (no `qemu-riscv64` installed) and the
  emitter is not yet driven by real `ir-json` lowering; `RiscvElf` emits
  bounded validated programs and remains distinct from the production C
  backend. `RiscvLowering.lean` adds a bounded fail-closed scalar
  lowering/encoding refinement slice from formal stack IR to actual
  `RiscvEncode` words (RV64I + RV64M mul/div/rem) with explicit trap/
  branch-target/callee-contract obligations, 23 `#guard` examples, and no
  whole-program or production backend/ELF/linker/runtime refinement. A bounded direct RV64I production backend now exists in
  `src/backend/riscv64*.{h,c}` (`--backend=riscv64`, scalar/string/calls/
  globals/stdio/trap subset, ELF64 objects/executables, independent Python
  RV64I emulator tests), but it has no Lean refinement proof, full-language
  lowering, RISC-V linker/target/LLVM path, or QEMU execution receipt
  (BE-20/BE-21 remain open/partial). The full IR lowering/semantics proof and
  all-architectures claim remain required.
- **macOS/Windows:** explicitly outside the current supported and verified
  target set (Mach-O/PE object formats, calling conventions, runtime, and CI
  runners are not implemented or proved).  The CLI rejects Darwin/macOS and
  Windows target triples with a fail-loud `unsupported target` error instead
  of emitting Linux ELF output, so they are never implicitly covered by the
  safety claim.
- **Dynamic loading/shared libraries (VER-18):** explicitly excluded from the
  safety claim; the system dynamic loader, `.so` dependencies, lazy/eager
  binding, TLS descriptor resolution, interposition, and shared-library
  constructor/destructor boundaries are documented TCB (`docs/tcb.md`).  The
  built-in linker can emit and link deterministic Linux x86-64/AArch64
  shared/dynamic ELF objects as an FFI/toolchain surface with tests, but
  those paths and `STT_GNU_IFUNC` (explicitly rejected) are not verified by
  Lean proofs.

## Claim discipline

Do not describe a model proof as a proof of the C implementation. A safety
claim is valid only for the exact verified target list and the documented TCB,
and a performance or compile-speed claim is valid only for the locked,
reproducible benchmark corpus and pinned baselines in `task.md`.
