# 10 — Master implementation checklist

Status key: `[x]` completed in this tree, `[~]` partial/started, `[ ]` not yet
implemented. Updated 2026-12-29 during the parallel implementation batch.

> Architecture note: the VM is not part of the production architecture. Direct
> x86-64/ARM64 and LLVM backends are the only code-generation engines; the task
> list below is scoped to direct + LLVM only.

## Backend / codegen

- [x] 1. Extract SSA/register IR from stack IR (liveness, CFG, register allocation)
- [x] 2. Direct x86-64 backend: instruction selection, regalloc, SysV ABI, calls/returns (SSA linear-scan lowering with callee-saved registers/spills and stack-slot fallback)
- [x] 3. `--emit=asm` textual assembly
- [x] 4. `--emit=obj` ELF object (sections, symbols, relocations, line tables) (DWARF v4 `.debug_line` emitted in objects and executables)
- [x] 5. Direct ELF64 executable emitter for real programs (startup, stack, data/bss, W^X)
- [x] 6. Direct ARM64 backend + QEMU parity (`--backend=arm64`, asm/object/ELF, QEMU-verified parity)
- [x] 7. `lang build` uses direct backend; no C generation, no cc dependency
- [x] 8. CLI backend selection `direct|arm64|fast|llvm`; remove `--backend=c` / `--emit=c`
- [x] 9. `--emit=ir|asm|obj|elf` only
- [x] 10. TPDE-style/copy-and-patch fast dev backend (`--backend=fast`, 549 templates, deterministic ELF/object/asm, cross-block local interference-graph coloring with Chaitin-Briggs simplify/spill priority and copy coalescing)
- [x] 11. LLVM release backend: LLVM IR, LTO, PGO/AutoFDO, BOLT (deterministic pipeline + CLI flags; BOLT gracefully skipped if tool absent)
- [x] 12. Linker integration (wild/mold or built-in static linker; relocs/PLT/GOT) (`lang link` CLI around built-in static linker)
- [x] 13. Shared ABI-versioned `librt`: alloc, strings, traps/frames, atomics, threads, channels, tasks (ABI v5 x64/LLVM and AArch64 Linux assembly; LLVM links shared `librt_x64.S`; direct/ARM64/fast use equivalent self-contained helpers; refcounted handles + guarded thread stacks; ARM64 full 143-symbol parity tested under QEMU)
- [x] 14. Freestanding `--min-size` profile (no libc/CRT, section GC/ICF, compact layout) (`--min-size` IR pass wired to CLI; freestanding direct ELF; standalone section size pass)
- [x] 15. Cross-engine parity: direct vs LLVM (stdout/exit/traps) (full corpus differential harness direct-vs-LLVM)
- [x] 16. Deterministic/reproducible native binaries + debug line info (byte-identical direct/LLVM rebuild tests; `.debug_line` in direct objects/executables)
- [x] 17. Delete C backend: remove `src/codegen/emit_c.*`, `lang_emit_c*` APIs, cc fork/exec, C golden tests/build assumptions
- [x] 18. Rewrite build docs/README/Makefile/scripts/gate for direct+LLVM only

## Language frontend & semantics

- [x] 19. Generic function calls in native backend (frontend lazy monomorphization `src/frontend/mono.c` emits concrete mangled functions per canonical type args; explicit and uniquely inferred type arguments; instantiated bodies re-checked, recursive generic calls and str-specialized operations included; VM/IR/direct/ARM64/fast/LLVM parity)
- [x] 20. Generic structs/enums + monomorphization in IR/direct/LLVM (generic struct/enum templates instantiated into concrete IR/VM/native aggregate items keyed by `(template, canonical args)` with shared instances, nested generic types, fields/payload substitution and concrete instantiation diagnostics; recursive by-value recursion rejection remains tracked by #23)
- [x] 21. Generic enum payload construction/matching + destructuring (`Option::Some(x)`) (concrete + generic Option/Result-shaped enums, generic payload construction with explicit/expected/inferred type arguments, generic payload-binding patterns and nested patterns across parser/sema/mono/ownership/IR/VM/direct/ARM64/fast/LLVM, including `Option[T]`/`Result[T,E]` and retained prelude shims)
- [x] 22. Payload-binding patterns (`Shape::Circle(r)`); string literal patterns (nested payload sub-patterns with `_`/identifier/int/bool/decoded-string literals, immutable arm-scoped bindings with type/scope/linearity/ownership checks, IR lowering to existing enum.tag/enum.payload/STR-equality ops inherited by VM/direct/ARM64/fast/LLVM; arity/type/enum mismatches rejected with E0201/E0200/E0100); float literal patterns and nested positional struct patterns (`Point(x, 0)`) lowered via existing F64 equality and struct.get ops across VM/direct/ARM64/fast/LLVM (`E0201`/`E0200`/`E0100` diagnostics)
- [~] 23. Recursive aggregates via indirection (implemented `Box[T]` non-null heap indirection with `box(x)`/`*b`/`*b = v`/`box_free(b)`, recursive structs/enums through `Box` across sema/ownership/IR/VM/direct/fast/ARM64/LLVM, `E0200` rejection of `Box[void]`/views and by-value recursion, `E0301` use-after-free/move checks, conformance/VM/IR/ownership/differential tests — see `docs/box-indirection.md`; implemented non-null borrowed views `view T`/`view mut T` and slices `view [T]` with `&`/`&mut`/`*` lvalues, `E0302`/`E0305` diagnostics and VM execution (bounds/read-only/dangling checks); native direct/fast/ARM64/LLVM view lowering implemented via opaque runtime descriptor handles; implemented nullable raw pointers `ptr[T]` with `ptr_null[T]()`, `&place`-to-ptr, `*p` load/store/field/index paths, `p +/- n` arithmetic, `E0207` unchecked gating, `R0005` null-deref trap on VM and all native backends across sema/ownership/IR/VM/direct/fast/ARM64/LLVM with conformance/differential/ownership/VM tests — see `docs/pointers.md`; remaining: non-null dangling-pointer lifetime analysis, native runtime dangling/read-only view defense, native optimizer aliasing for views/pointers, broader lifetime/unsafe gating)
- [x] 24. Array return types in IR/direct/LLVM (fixed-size array returns + array locals/params/copies/index/assignment and nested array/field lvalues across VM/IR/direct/ARM64/fast/LLVM; generalized lvalue lowering evaluates index operands once in root-to-leaf order after RHS; fixed-size extern-C array params/returns accepted (C aggregate ABI, LLVM coercion implemented), unsized array views/void arrays rejected with `E0200`; conformance/differential/VM/IR/frontend/backend/stdlib tests and docs)
- [ ] 25. Unsized arrays/slices unifying with fixed arrays
- [~] 26. Traits/impls checking, static dispatch, coherence, bounds, associated types, default methods (implemented: trait method signatures + default bodies, supertraits with method search/impl requirements, `impl Trait for Type` required/extra/signature checks, per-`(trait,type)` coherence conflicts, static method dispatch on receiver concrete types and generic bounds lowered to hidden per-impl functions in IR/VM/direct/ARM64/fast/LLVM, generic bounds on fns/structs/enums validated at template and monomorphization including through supertraits; generic trait/impl declarations with trait type args and bounds, associated-type declarations/bindings and signature substitution, generic impl methods with receiver/argument/expected inference, generic/concrete coherence overlap and shared VM/IR/direct/ARM64/fast/LLVM lowering — see `docs/generic-traits.md`; remaining: generic-bound associated-type projections, generic trait default-method attachment, orphan/foreign rules, exclusive-borrow receiver checking)
- [x] 27. Fix `impl Trait for Type` parsing collision with `for`
- [x] 28. Effects `needs`/`provide` checking; contextual `needs`/`provide` parsing; call-site subset checking against `needs ∪ provide` with `E0370` on functions/tests (accepted subset: opaque path labels; service declarations/module resolution and compile-time `provide` impl substitution remain planned)
- [~] 29. `?` / `??` propagation and `From` conversion semantics (concrete and monomorphized generic Option[T]/Result[T,E] two-variant enums across VM/IR/all native backends; identity error conversion plus declared `impl From for Target { fn from(...) -> Target }` including generic `impl[T] From for Wrap[T]` specialized at `?` conversion sites; missing conversions/unusable `?` rejected E0200; impl/trait checking and coherence landed under #26; remaining: error-set annotations)
- [~] 30. Usable generic `Option`/`Result`; remove `OptionI32`/`ResultI32` shims (generic Option[T]/Result[T,E] work end-to-end including payload patterns, `?`/`??`, inference and nested expected types; compatibility shims and tag helpers retained so existing prelude callers/tests keep working — removal is a follow-up breaking change)
- [~] 31. `errdefer` semantics; deterministic drop (`errdefer` runs LIFO with `defer` on `?` and explicit `Err`/`None` returns and is skipped on normal returns across VM/IR/direct/ARM64/fast/LLVM; local `drop Type { ... }` runs after defers in reverse declaration order on every structured exit with `self` value copy; remaining: assignment/overwrite drops, parameter/temporary/match-payload drops, move-aware drop flags, ownership-checker integration/borrow validation for drop bodies, generic/recursive drop checks — see #70)
- [x] 32. `defer` in IR + direct/LLVM backends (LIFO cleanup on all scope exits; VM/ARM64/fast parity; errdefer error path landed under #31)
- [x] 33. Compound assignment `+= -= *= /= %=`
- [~] 34. `goto`, labeled loops, labeled `break`/`continue` in IR/direct/LLVM (labeled loops/break/continue done in VM + all native backends; `goto` remains deferred per §05.11)
- [x] 35. Execute in-language `test "..." { }` declarations (`lang test` runs VM by default or native direct backend with `--native`/`--engine=vm|native`, `--json`, `--filter`, `--list`, `--changed`/`--all`, `@skip`/`@ignore`, bool/trap reporting)
- [ ] 36. Tuples, function values/closures, variadics
- [ ] 37. Macros/derive system
- [ ] 38. Operator overloading (if accepted)
- [x] 39. String interpolation `$"..."` (str/bool/integer/f64 holes; `[<|>|^][0][width][.precision][d|x|X|b|o|f]` format specifiers); character literals; byte strings (`b"..."` -> `u8[N]` array literals with escapes)
- [x] 40. `const`/global loading in IR/direct/LLVM (IR `LOAD_GLOBAL`/`STORE_GLOBAL`, data initializers, direct/ARM64/fast/LLVM/VM tests and reproducibility coverage)
- [x] 41. `lang check` accepting struct constructors (`Point(3,4)`) and builtin prelude
- [~] 42. Remove `extern "lang"` boilerplate; builtin prelude surface added, full print/println/assert_eq unification pending
- [x] 43. Checked narrowing casts; float→int trap parity direct/LLVM (integer narrowing/signedness casts trap `R0002` out of range in VM/IR/direct/ARM64/fast/LLVM; LLVM gained NaN/inf/range float→int checks and signed/unsigned parity; unchecked blocks retain truncating casts; conformance/differential parity fixtures added)
- [~] 44. `unchecked` requires cond precondition, `unchecked impl`, unsafe-op gating enforcement (non-empty reason string required at parse/sema; optional `requires cond` precondition accepted before block or as first block statement, runtime-checked `R0004` across VM/direct/ARM64/fast/LLVM; direct calls to non-`lang` extern/FFI functions outside `unchecked` rejected `E0200`; remaining: `unchecked impl`, raw-pointer/unsafe primitive gating once raw pointer types exist, verify/waiver recording integration)
- [x] 45. Module privacy E0371 / `pub` enforcement (declarations, types, functions, imports, public interface/field leak checks; loader propagation + single-file linked check)
- [x] 46. `self::`/`super::`, import aliases, wildcards, re-exports (`import`/`use`, `as`, `::*`, `pub import`/`pub use`, transitive re-exports, cycle/missing/collision diagnostics, LSP indexing)
- [x] 47. `lang check` single-file import linking
- [x] 48. Machine-validate grammar against parser; parser keyword/grammar validation added, drift checks ongoing

## Compiler architecture / incremental / optimizer

- [ ] 49. Integrate query engine into compiler (currently `qe-demo` only)
- [ ] 50. Persistent store-backed query graph + interface hashes in pipeline
- [ ] 51. Red-green/early-cutoff invalidation in compiler pipeline
- [ ] 52. Work-stealing scheduler, help-on-wait, cancellation/priority/preview
- [ ] 53. Per-item scheduling + parallel frontend/typecheck
- [ ] 54. SIMD/multithreaded lexer
- [ ] 55. Sharded interning; arena lifecycle/free-on-emit
- [ ] 56. Precompiled stdlib/runtime headers
- [ ] 57. Multi-module parallel emit; incremental build of one module + link
- [x] 58. Test-selection reachability graph; `lang test` skip-unchanged (per-program module/import reachability closure hashed into per-test source/import receipts under `--cache-dir`/`$LANG_TEST_CACHE`; `--list`, `--changed`, `--all`, engine separation; 100M-scale timing remains tracked by #64)
- [ ] 59. Store scale: 100M size/RSS, crash/torn-write, cache budgets, concurrent readers
- [~] 60. Optimizer: inlining, SSA/loop opts, copy/scalar replacement (implemented: deterministic small-function inlining at -O2/-O3, constant folding + local/cross-block copy propagation, CFG liveness dead-local-store and redundant-store cleanup, constant branch folding/jump threading/dead-block cleanup, safe algebraic identity + power-of-two div/mod strength reduction, loop-invariant pure-expression hoisting, bounded full/2x counted-loop unrolling, SSA extraction (`src/ir/ssa.c`) with range facts feeding proof elision in the direct x86-64 backend and shared stack-IR range-proof analysis (`lang_ir_range_proof_compute`) now ported to direct ARM64, fast, and LLVM emitters with fail-closed fallback, fast `proof_checks_elided` stats receipt and parity/trap tests, deterministic stats counters and -O0..-O3/min-size parity+trap tests, verifier-backed scalar replacement of non-escaping local structs into scalar field locals with deterministic `scalar_replacements`/`scalar_locals_added` stats and parity/idempotence tests; remaining: local array and nested/escaped aggregate scalar replacement, broader loop strength reduction/affine induction analysis, profile-guided IR layout)
- [~] 61. Proof-backed bounds/overflow check elision (implemented: IR constant folding of checked casts/arithmetic with R0002 trap preservation, direct x86-64 SSA range proofs eliding bounds/string-index/overflow/div-zero/assert checks with `proof_checks_elided` receipts and `-Oz` encoder peepholes, plus shared range-proof bounds/string/div/overflow check elision in ARM64, fast, and LLVM emitters (fail-closed fallback, fast stats receipt, directed parity/trap tests), CFG fixed-point range dataflow with range-joined cross-block/loop-invariant facts, exact comparison folding and shared assert/contract check elision in ARM64/fast/LLVM; remaining: branch-refined loop induction-variable intervals, nested counted-loop/affine LSR, and direct x86-64 use of the shared assert/contract proof flags)
- [~] 62. Static devirtualization; PGO-driven optimization (implemented: LLVM pipeline LTO, multi-run PGO generate/use with QEMU-wrapped AArch64 training, AutoFDO sample-profile use, BOLT discovery/post-link pass, and `--emit=obj|asm`; trait dispatch is already static via monomorphized per-impl functions; remaining: profile-guided IR optimization/hot-cold ordering outside LLVM and dynamic-dispatch devirtualization once trait objects exist)
- [~] 63. Layout engine: niche enums, field reorder, SoA, small strings, compact layout (implemented: `--layout=compact` deterministic compact-layout pass — natural alignment/size field reordering with end-to-end IR/type field-index remapping (including `struct.new` operand shuffling via locals), declaration-default ABI preservation, idempotent verifier-backed pass with stats, CLI `--layout=decl|compact` on build/run/test, docs/layout.md, unit + CLI parity tests across direct/fast/ARM64/LLVM; compact enum niche/tag packing into one 64-bit scalar for bool-payload enums (`(tag<<1)|bool`, classic `Option[bool]` 0/1/2 patterns) and single bool/i32/u32 payload enums (`(tag<<32)|payload`), with safe per-type heap fallback for multi-payload/wide/aggregate payloads, layout metadata/stats/idempotence, direct x86-64 stack+SSA/AArch64/fast x86-64 (fusions gated)/LLVM `type i64` codegen, VM semantics unchanged, parity tests; remaining: true compact slot/byte-offset packing in native structs/arrays, SoA transforms for array-of-struct loops, inline small strings, wider/multi-payload enum packing, DWARF/ABI coverage)
- [ ] 64. 100M-LOC full scale run on ≥64-core host
- [ ] 65. Thread scaling curve 1→64 cores; peak RSS receipts; root/import/whitespace edit scenarios

## Safety / ownership / contracts / verification

- [x] 66. Runtime contract checks (`requires`/`ensures`/`invariant`/`decreases`) in IR/direct/ARM64/fast/LLVM/VM: sema typechecking/purity subset, `result` binding in `ensures`, entry/exit lowering to internal IR contract builtin, registered `R0004` trap (`contract_violation`, exit 101), conformance/unit/native parity tests (loop contracts, strict recursive `decreases`, and proof-driven check elision remain follow-ups)
- [ ] 67. Runtime refinement enforcement
- [ ] 68. `lang verify` SMT/Z3 backend
- [ ] 69. Obligation cache, `--verify-explain`, richer predicate support
- [ ] 70. Ownership: partial moves, view escape in aggregates, error-path `errdefer` interactions
- [ ] 71. Waiver registry/policy (`allow_unproved_unchecked`), obligation-site binding across verify/audit
- [~] 72. Trap registry expansion beyond R0001–R0003 + direct/LLVM frame/backtrace parity (runtime `lang_rt_backtrace_print` uses the thread-local shadow frame stack and falls back to a bounded frame-pointer chain walk with raw `  at 0x...` addresses when no shadow frames are active on x86-64 and AArch64/QEMU; automatic compiler frame-push/pop emission and static source descriptors now cover direct x86-64, direct AArch64, fast x86-64 and LLVM prologues/epilogues/returns so nested trap backtraces show real source functions without manual hooks, with standalone inline-runtime shadow helpers; focused direct/fast/AArch64/LLVM nested-backtrace tests added; full `.eh_frame`/DWARF CFI unwinding and raw-address symbolization remain)
- [ ] 73. Lean/Coq proofs of type/ownership/verifier soundness
- [ ] 74. TCB audit document
- [~] 75. Model-checking library, property tests with shrinking, mutation/fuzz harness (deterministic fuzz smoke added)

## Concurrency / async

- [~] 76. `chan[T]`, `mutex[T]`, `atomic[T]` types/runtime (core built-in generic handle types + ABI v6 lowering in VM, direct x86-64 shared runtime and LLVM; channel payloads accept any non-void Send type including strings, arrays, structs and enums with heap-snapshot/pointer-slot transfer; mutex/rwlock embedded payload guards remain pending)
- [~] 77. `spawn`, `scope`, structured tasks, timers, cancellation (spawn with up to six Send arguments, join/join_value/cancel, scope auto-join, sleep/monotonic/timed ops implemented in VM + direct x86-64 shared runtime + LLVM; task return values transfer any non-void Send type via join_value/join_timeout_value; signal-based cancellation wakeups (SIGUSR1 via tgkill + targeted futex handshake, saved/restored SIGUSR1 action, no polling fallback slice) implemented on x86-64 and AArch64/QEMU; delayed spawn, closures and timer-handle callbacks pending)
- [~] 78. Lock-free bounded channels, futex waits, work-stealing M:N runtime (futex M:N per-worker-queue work-stealing scheduler, bounded/try/timed channels, timers, pooled stacks, 65536-slot handle hinting in ABI v5; channel rings are strictly lock-free Vyukov bounded MPMC queues on x86-64 and AArch64 with lock-free fast paths, close synchronized via CHAN_ACTIVE, and MPMC contention stress in the deterministic runtime bench; work-stealing queues and scheduler bookkeeping still share the scheduler spinlock)
- [~] 79. `Send`/`Share` checks and race-freedom enforcement (recursive Send checks for chan/mutex/atomic/rwlock/Task and send-bound diagnostics; generic trait-impl Share checking pending)
- [~] 80. TSan concurrency suite in CI/gate (pthread/TSan ABI v5 protocol harness wired into gate with skip-when-unavailable; raw assembly not instrumented)
- [~] 81. `sync/tasks` stdlib (compiler built-in concurrency surface documented in spec/concurrency.md §10.0; stdlib modules pending)

## Standard library

- [ ] 82. `Vec`, `Map`, `Set`, slices, arenas/regions
- [ ] 83. Generic `Option`/`Result` combinators + payload extraction
- [ ] 84. `io`: files, buffered writers/readers, formatting, `Read`/`Write` traits
- [ ] 85. `fs/os/time/process`
- [ ] 86. json, toml, csv, regex, compress (deflate/zstd), hash (BLAKE3/SHA)
- [ ] 87. sync, tasks, property testing, verify stdlib
- [x] 88. Native-build array-returning helpers (`swap_pair_*`, `reverse_*`) (array return types #24; `tests/stdlib/test_stdlib.py` builds and runs `core` and `collections` drivers natively)
- [ ] 89. Replace limit functions with const/global where semantics allow
- [ ] 90. Reduce remaining width/arity-suffixed stdlib APIs
- [ ] 91. Optional web/network/UI stdlib scopes per spec

## Tooling

- [x] 92. fmt: config file, width/style options, comment/CST preservation, organize imports
- [ ] 93. lint: rules beyond W0101, structured fixes, W0200 deprecation
- [ ] 94. fix: migration/deprecation codemods, compatibility corpus
- [x] 95. doc: full reference tree generation, doc-tests (`lang doc --out DIR`, `--test`)
- [x] 96. audit: policy config, waiver enforcement, improve raw-pointer heuristics
- [x] 97. test: execute in-language tests, reachability selection, `--native`/engine flags (execution + `--vm`/`--native`/`--engine=vm|native` + filtering/JSON + directory delegation + module reachability selection with `--list`, `--changed`/`--all`, and skip-unchanged receipts under a cache dir)
- [x] 98. LSP: incremental sync, warnings/lints, cross-file/workspace index
- [ ] 99. LSP: references, rename, code actions, signature help, semantic tokens
- [ ] 100. LSP: context-aware completion, resolve, cancellation, tracing/config
- [x] 101. Tree-sitter grammar + editor integrations/highlighting
- [ ] 102. Package manager: git/registry/network/signed registry protocol
- [ ] 103. Package manager: add/remove/update, workspaces, richer TOML, symlink policy
- [x] 104. Register E0345 in diagnostics registry
- [x] 105. Release tooling: tarballs, SBOM, provenance/signing, CVE/security process
- [~] 106. Onboarding walkthrough, docs site, changelog (changelog added, walkthrough/site pending)

## Benchmarks / scale / CI / testing

- [ ] 107. Runtime benchmark corpus in Lang/C/Rust/Zig/Go with parity outputs
- [ ] 108. Memory/RSS benchmark corpus
- [ ] 109. Binary-size suite vs Zig/C/Rust; real-program hello ≤ 4 KiB
- [ ] 110. Pinned-host receipts and gates for runtime/memory/size/compile
- [x] 111. CI workflows (`.github/workflows/ci.yml`)
- [~] 112. Nightly full suite + sanitizer matrix; nightly workflow + ASan/UBSan build tests added, TSan suite pending
- [~] 113. Fuzz targets/corpora (mutation fuzz smoke harness added)
- [~] 114. Property/mutation testing in gate (fuzz + differential harnesses added)
- [ ] 115. Differential harness direct vs LLVM over full corpus
- [ ] 116. Golden diagnostics/IR/asm/obj/ELF snapshots
- [x] 117. Expand conformance suite; run `tests/conformance/codes/*`
- [x] 118. Remove/make testable skipped E0000 fixture

## Bootstrap / proofs / compatibility / platform

- [ ] 119. Self-hosting compiler subset in Lang
- [ ] 120. Pinned stage0, stage1/stage2/stage3 fixpoint equality
- [ ] 121. Dual stdlib bootstrap; offline reproducible bootstrap
- [ ] 122. Stability tiers, deprecation cycle, compatibility corpus, migration guide
- [x] 123. Versioned changelog/release notes (`CHANGELOG.md`)
- [ ] 124. ARM64, macOS/Windows, cross-compile, dynamic linking
- [ ] 125. Spec cleanup: reconcile planned/deferred markers
- [~] 126. Features matrix expansion beyond 17 (expanded to 23 features)
- [~] 127. Diagnostics registry expansion to planned codes/traps/lints (E0345 registered)
- [x] 128. Enforce budgets for builtins and prelude_items
- [x] 129. Grammar machine validation in spec-check
- [ ] 130. Version freeze/stability beyond `0.0.1-scaffold`

## Explicitly deferred / non-goals

- [ ] 131. GC/RC/allocator interfaces
- [ ] 132. Custom calling conventions
- [ ] 133. Package build scripts
- [ ] 134. Registry publisher API
- [ ] 135. Distributed caches
- [ ] 136. Forced preemption of pure-compute tasks
- [ ] 137. User-defined/generic exceptions
- [ ] 138. Higher-kinded/blanket traits
- [ ] 139. Dynamic trait objects/blanket impls
- [ ] 140. Dependent types beyond refinement subset
- [ ] 141. Full self-hosting before subset fixpoint
- [ ] 142. Macros beyond cached derive (if rejected)

C remains allowed only as an `extern "C"` FFI ABI target and benchmark
competitor; it is not to remain in the Lang build/codegen pipeline.
