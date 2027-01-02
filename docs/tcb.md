# Trusted Computing Base (TCB) Audit and Threat Model

This document is the audited trust boundary for Lore's safety claims, current
Lean proof artifacts, compiler/backend implementation, runtime, release
artifacts, and toolchain. It is written to be conservative: a component is
trusted if the present proof/verification evidence depends on it, even when
that component is unverified or only tested.

The machine-readable proof evidence is produced by `scripts/proof_audit.py`
from the checked-in manifest (`proofs/lean/proof-manifest.json`) and written to
`build/proof-audit.json` by `make proof-audit`. `lean-verification.md`
lists the formal model modules and their explicit non-claims. This document
does not upgrade a model proof into a proof of the C implementation; see
[Current claim scope](#current-claim-scope) below.

## Current claim scope

What is actually proved today:

- Lean checks the theorem statements and proof terms in `proofs/lean/*.lean`
  against the pinned Lean kernel and toolchain.
- The checked manifest pins 537 key theorem signatures across the formal
  model modules; the audit rejects missing or weakened declarations, forbidden
  proof tokens, non-compiling modules, and disallowed kernel axioms.
- The model theorems cover the documented slices (scalar core, extended
  string/cast/f64/array slice including narrow integer casts, aggregate/pattern
  slice with globals/calls, contract obligation model, memory/ownership slice,
  real-IR-shaped memory/Box/pointer/view slice, concurrency interleaving model,
  IR-JSON validator bridges, ABI/layout models, x86-64/AArch64/RISC-V encoding
  and small-step decoder/semantics slices, the bounded x86-64 scalar lowering/
  encoding refinement slice in `X64Lowering.lean`, and the ELF linker model).

What is **not** proved today:

- The production C frontend/typechecker/ownership checker, IR, optimizer,
  C/assembly/LLVM backends, built-in linker implementation, VM, shared
  `librt` runtime, or generated native binaries are not refinements of the
  Lean models. In particular `SourceTypeSystem.lean` is a source-subset model
  (scalar expressions, assignments, structured if-blocks and early returns with
  modeled checker soundness, evaluator type preservation and formal-IR value
  preservation, plus separate executable aggregate/tuple/fixed-array/enum and
  fuel-bounded loop/break/continue layers), and `CompilerChain.lean` only couples
  modeled accepted source bundles through modeled ownership/cleanup/contract
  plans and a straight-line single-block optimizer CFG bridge; none is a
  refinement of the C frontend or production compiler; `ContractSemantics.lean` is an abstract
  finite-domain obligation/waiver model, not a refinement of the bounded
  interval/linear/DNF solver, `E0353` formula validation, call-site
  propagation, or receipts in `src/verify/verify.c`; and `EscapeBoundary.lean`
  is a boundary contract model, not a refinement of `lang audit`/`lang
  verify` or C ABI/FFI semantics.
- Dynamic loading and shared libraries are excluded from the verified safety
  claim. `DynamicBoundary.lean` models the closed-world static-image boundary
  and proves rejection of dynamic imports, dynamic relocations, loader symbols
  and shared-object output; the real dynamic loader/shared-library runtime,
  if used, remains outside the claim and in the TCB.
- The Lean emitters (`X64Emit`, `A64Emit`, `ElfX64Core`, `ElfA64`) and
  `Interp.lean` are executable, differentially tested models; they are not
  proved equivalent to the formal semantics or native backends.
- `RealBackendX64.lean` has machine-checked validation-to-`WellTyped`
  soundness, a proved ELF64 structural contract (header/phdr layout, W^X,
  page congruence, segment bounds, entry-in-RX, and self-check soundness), and
  bounded differential execution tests; it is reached through
  `--backend=lean-x64`/`scripts/lean-x64-backend.py`, which pin Lean 4.10.0,
  run emission with `PATH=/nonexistent`, reject unsupported features without
  fallback, and are tested on every gate/CI run with nightly full-corpus
  receipts. It is not yet a proof that emitted machine code or runtime helpers
  implement the formal IR semantics. The
  bounded `X64Lowering.lean` slice proves per-instruction encoding/trap
  refinement for an enumerated scalar subset of the formal stack IR (with an
  explicit callee contract for calls), not whole-program equivalence or
  refinement of `ElfX64Core` emission.
- The Lean kernel and compiler, host OS, CPU/hardware, C compiler/libc/LLVM,
  external assemblers/linkers (when used), package manager, and release
  signing infrastructure are trusted.
- Supported and claimed native targets are Linux ELF64 x86-64 and Linux
  ELF64 AArch64 only.  macOS/Darwin and Windows are explicitly **excluded**
  from the safety claim and supported target set: their object formats
  (Mach-O/PE), calling conventions, CRT/runtime, and CI runners are not
  implemented or proved, and the CLI rejects such target triples with a
  fail-loud `unsupported target` diagnostic rather than guessing ELF output.
- Dynamic loading and shared-library boundaries (the system dynamic loader,
  `DT_NEEDED`/`.so` dependencies, PLT/GOT lazy or eager binding, symbol
  interposition, dynamic TLS/TLSDESC resolution, shared-library constructors
  and destructors) are explicitly **outside the safety claim** and treated as
  TCB.  The built-in linker's shared/dynamic/TLS/GC/ICF output, external
  `ld`/`lld`/`cc` paths, and `STT_GNU_IFUNC` symbols (explicitly rejected by
  the built-in linker) are tested implementation surfaces, not proved ones.
- No claim is made for untested targets, weak-memory hardware reordering,
  the full language surface, or the whole optimizer/backend chain.  `task.md`
  tracks the remaining verification work.

## Trust boundary

At proof-check time the trust boundary is:

```text
proofs/lean/*.lean + proof-manifest.json + scripts/proof_audit.py
        |
        v
pinned Lean toolchain (4.10.0): frontend/elaborator -> kernel
        |
        v
Linux kernel + CPU/hardware + Python 3 standard library
        |
        v
checked proof report (build/proof-audit.json)
```

At compiler/runtime execution time the trust boundary additionally includes:

```text
lang C compiler -> optimizer -> selected backend (direct/fast/LLVM) ->
  emitted machine code/object/ELF or LLVM IR ->
  built-in linker or external as/ld/cc/llvm tools -> OS loader -> runtime
  (librt/VM) -> program execution
```

Everything inside either boundary is part of the TCB unless a later proof
connects it to the verified model. The gates test behavior but do not remove
these components from the TCB. Dynamic loading, shared objects, `dlopen`/
`dlsym`-style loader interfaces, and runtime library substitution are excluded
from the verified closed-world safety claim: the model boundary is enforced by
`DynamicBoundary.lean`, while any process that loads dynamic/shared code leaves
the verified claim.

## Component audit

| Component | Why trusted | Evidence / controls today | Residual risk and reduction path |
| --- | --- | --- | --- |
| **Lean kernel** | Defines the trusted type theory that checks every theorem; kernel bugs could validate false proofs | Lean 4.10.0 kernel from the pinned toolchain; all proof modules compile under that toolchain; no third-party Lean dependencies or Mathlib | Kernel implementation is not independently audited here; future kernel/version changes require re-running `make proof-audit` and TCB review |
| **Lean compiler/elaborator and frontend** | Elaboration, macro expansion, `decide`, `simp`, tactic execution produce proof terms handed to the kernel | `make lean-proofs` and `make proof-audit` compile every module; `sorry`/`admit`/`axiom`/`unsafe`/`native_decide`/`implemented_by` are scanned; manifest signatures are exact-normalized; `#print axioms` checks key theorems | Compiler frontend/elaborator is large and trusted; a compiler bug that emits a kernel-accepted but wrong term is in the TCB; cannot rely on `native_decide` or unsafe codegen (forbidden in proof modules) |
| **Proof sources and manifest** | Statements are the claimed safety properties; weakened statements or missing proofs would invalidate claims | `proofs/lean/proof-manifest.json` pins module list, exact normalized signatures, required forbidden tokens, allowed axioms, and the coverage matrix; static audit rejects missing/unlisted modules, missing/renamed/weakened manifest theorems, unknown coverage references, and nonstandard allowed axioms; dependency graph is recorded in the report | Manifest edits are review-gated by Git; a reviewer must confirm a changed theorem statement is not a weakening. Material proof changes require manifest/coverage review; `task.md` and the report distinguish model-proved, partial, executable-only, and infrastructure entries |
| **Proof audit tooling** | Decides whether module checks, forbidden-token scans, manifest matching, and axiom audit pass | `scripts/proof_audit.py` uses Python standard library only; deterministic sorted JSON including `proof_source_sha256` over `proofs/lean/*.lean` + manifest + toolchain pin; `tests/lean/test_proof_audit.py` regression-tests token injection, missing/weakened theorems, manifest axiom/token weakening, compile failure, disallowed-axiom parsing, and report determinism; release attestation rejects stale proof-audit digests | The script itself is trusted code in this repository; changes to it need normal review/tests. It is not a proof checker: Lean remains the checker; the source digest is integrity binding, not a proof of the tool's correctness |
| **Pinned Lean toolchain** | Version and stdlib semantics determine accepted proofs; an unpinned or different Lean could change elaboration or kernel behavior | `proofs/lean/lean-toolchain` pins `leanprover/lean4:v4.10.0`; `resolve_lean` requires that exact version from `--lean`, `LEAN_BIN`/`LEAN`, the matching elan toolchain, or `PATH`; mismatch is a hard failure; report records the detected version line | Toolchain binaries are not bit-reproducibly verified or signed by this repository; elan fetch/cache and network supply chain remain trusted. CI/developers must provision the pinned 4.10.0 toolchain; future pin bumps require re-running all proof gates and TCB review |
| **Python interpreter** | Runs the audit script and test harnesses | Standard library only, tests run under the repository Python 3 setup | Python runtime is trusted for tooling; it is not part of the theorem kernel and cannot alter a Lean proof-check result without also compromising the reported output |
| **OS and hardware** | Runs Lean, compilers, linkers, tests, and produced programs; supplies CPU instructions, memory ordering, floating-point and syscall behavior | Linux x86-64 host for proof checks; QEMU/available cross tools for AArch64 tests; differential/native tests; documented target ISA/ABI assumptions | OS kernel, filesystem integrity, user accounts, CPU microcode, and hardware faults are outside formal proof; physical hardware/ISA semantics remain explicitly TCB (D-1). No proof of hardware fault freedom or side-channel resistance |
| **C compiler implementation (`src/`, `build/lang`)** | Production parser/typechecker/ownership checker/IR verifier/optimizer/backends emit executable behavior | Conformance, property/mutation and fuzz tests; differential DS/LLVM/direct tests; sanitizer matrix; golden snapshots; `lang audit`/`verify`; strict-engineering gate | The C implementation is not verified against the Lean models; miscompilation/unsoundness bugs can violate safety claims. Reduction path: replace backend/optimizer components with verified Lean production path (S5/VER-1..VER-19/BE-19) and prove correspondence |
| **Legacy tree-walking VM (opt-in)** | Optional `lang run --vm`/`lang test --vm` legacy engine (`make WITH_VM=1`); not part of default `make all`/run/test paths | Opt-in VM unit tests (`make vm-tests`); default conformance/backend/stdlib/CLI suites run without it; explicit VM requests fail closed when not built | Not a refinement of the Lean semantics; legacy-only when enabled, and remaining semantic differences (for example stricter unsigned overflow traps) are not used as default oracles |
| **Runtime (`librt`, assembly helpers, allocator, clocks, threads, channels, traps)** | Generated native programs depend on `src/runtime/librt*`, `librt_x64.S`/`librt_arm64.S`/`librt_riscv64.S`, syscalls, allocator and synchronization primitives | Runtime unit/integration tests, TSan race suite, concurrency parity tests, trap tests, model-level concurrency proofs in `ConcurrencySafety.lean`, stateful model contracts in `RuntimeAbiLifecycle.lean`/`RuntimeAbiLifecycleSafety.lean`, and bounded instruction-level refinement of selected assembly helpers; stateful futex wait/wake waiter conservation and startup/exit mapping also modeled in `RuntimeAbiMachine.lean`/`RuntimeAbiRefinement.lean` | The C/assembly runtime is not fully refined to the formal model; only the documented bounded helper slice is connected by byte-decoding/contract theorems (trap/fatal stubs and kernel syscalls are abstract) and the stateful allocator-accounting/handle-lifecycle contracts are model-level, while memory/stack/calls, allocator free lists/coalescing/magazines/`realloc`, string loops/copies, locks/atomics, timers/cancellation, stack unwinding, panic/backtrace, and the raw Linux filesystem/descriptor/pipe/process-spawn-ex and IPv4/IPv6/AF_UNIX socket syscall wrappers, resolv.conf/hosts input for DNS, (`os_fd_*`, `os_stat`/`os_lstat`, `os_pipe`, `os_list_dir`, `os_spawn_ex`, `os_net_*`, `os_net_*6`, etc.) remain trusted. Atomics model sequential consistency, not weak-memory hardware. Future proof target: VER-17/CONC-82 and a proved runtime/ABI contract |
| **Lean bounded runtime machine models (`RuntimeAbiMachine`, `RuntimeAbiRefinement`)** | Model exact assembled bytes and contract refinements for bounded x86-64/AArch64 helper sequences (`lang_rt_bounds`, add/sub/neg i32, `lang_rt_assert`, `lang_rt_str_len`, `lang_rt_abi_version`, `lang_rt_futex_wake`, i64 add/sub byte/execution guards, AArch64 slot decode/size-class, exit-group syscall tails) | Compiled and audited by `make proof-audit` (991/991 manifest theorems, 0 forbidden tokens, 0 kernel axiom violations); byte-level/execution `#guard` checks and theorem-surface checks in `tests/lean/test_runtime_abi_machine.sh` | Not a full assembly/runtime refinement: decoders fail closed and only the enumerated fixed helper sequences are modeled; signed i64 arithmetic/argument setup for futex lacks full contract theorems; trap/fatal stubs and kernel syscalls are abstract sites/logs; no memory, stack, calls, allocator bookkeeping, concurrency/locks, other helpers, or backend machine-code equivalence; production `librt` remains trusted |
| **Lean stateful runtime lifecycle models (`RuntimeAbiLifecycle`, `RuntimeAbiLifecycleSafety`)** | Model allocator alloc/free/str-free accounting, same-capacity free-block reuse, ABI v6 handle-table insert/acquire/release transitions, futex waiter conservation/no-overwake, startup ABI handshake, and exit-status/exit-group mapping with invariant preservation, fail-closed unchanged-state/abort theorems, contract predicate soundness, and universal valid-handle token encode/decode round-trip | Compiled and audited by `make proof-audit` (991/991 manifest theorems, 0 forbidden tokens, 0 kernel axiom violations); `#guard`/theorem-surface checks in `tests/lean/test_runtime_abi_lifecycle.sh` | Not an assembly/runtime refinement: states are abstract block/entry/futex/startup records, and chunk geometry/free-list splitting/coalescing/trimming/magazines/`realloc`, cross-thread locks/arenas, object refcounts/callbacks, table locking/growth allocation, kernel futex scheduling, channel/mutex implementation transitions, kernel exit behavior, and generation wrap-around token reuse after `2^31` releases are outside this model; production `librt` remains trusted |
| **Built-in linker and ELF/object writers** | Produces final executables/shared objects; relocation/trap bugs can corrupt binaries | Linker tests (`test_link_pipeline.py`, `test_arm64_link.py`, `test_linker_gaps.py`, `test_tls_runtime.py`, `test_shared_link.py`, `test_dynamic_link.py`, `test_riscv64_link.py`), QEMU/direct/emulator execution tests, reproducibility tests, model invariants in `ElfLinkProofs.lean`, structured rejection of unknown relocations/`STT_GNU_IFUNC` and mismatched `--target` machines, closed-world static boundary model in `DynamicBoundary.lean` | `ElfLinkProofs.lean` proves properties of a Lean model, not the C linker (`src/backend/elf_exec.c`); Linux x86-64/AArch64/RISC-V 64 PIE/shared/TLS/dynamic/GC/ICF/relocatable debug edge cases and the dynamic-loader boundary remain in TCB (RISC-V lazy/TLSDESC are rejected; RISC-V TLS LE/IE/GD/LD tables are checked structurally and static/PIE TLS executes on the Python emulator/QEMU where available, while RISC-V shared/dynamic output has no loader execution receipt; RISC-V `librt_riscv64.S` and the built-in-linked shared-runtime executables are exercised by QEMU selftests and inline/shared parity tests but remain trusted). macOS/Windows object formats are unsupported/rejected. Future target: VER-16 and linker refinement/translation validation |
| **External assembler/linker/compiler and LLVM** | Used by some backends/ABI tests/differential paths (`cc`, `as`, `ld`, `clang`, `lld`, `llvm-*`, QEMU where tool-dependent) | Version-pinned benchmark/toolchain manifests in benchmark harnesses; deterministic tool discovery with explicit env overrides (`LANG_RUNTIME_AS`, `CLANG`, `LANG_LLVM_LLD`), `--sysroot` propagation/validation, fail-loud missing-tool and unsupported-target checks; differential tests | External tools are outside the verified production path claim. They are trusted whenever selected or used as test oracles; production default aims to emit machine code/ELF directly from Lean (C4/VER-18). LLVM IR/LTO/PGO/BOLT output and cross toolchains/sysroot contents are not formally verified |
| **Lean SSA/register-IR and optimizer translation-validation models (`SsaSemantics`, `ValidateOptimizer`)** | `SsaSemantics` models the internal scalar register/SSA shape and validator/typed-step preservation; `ValidateOptimizer` is an executable fail-closed checker that accepts only exact certified replay of the documented core-CFG pass subset (with executable side conditions and explicit oracle-agreement premise in its soundness theorem) | Compiled and audited by `make proof-audit`; kernel axiom audit of manifest soundness/preservation theorems; executable `#guard` accept/reject/run tests and theorem-surface checks in `tests/lean/test_ssa_and_validation.sh` | Neither is a refinement of the C compiler: `src/ir/ssa.c` remains trusted (there is no emitted SSA artifact/decoder), `src/ir/optimize.c` is not connected to the checker, arbitrary non-replay optimizer output is not validated, and dominance/liveness/regalloc/backend lowering are outside these models; production code and generated binaries remain trusted |
| **Lean source/ownership/cleanup/contract/optimizer chain models (`SourceTypeSystem`, `OwnershipSemantics`/`OwnershipSafety`, `CleanupSemantics`/`CleanupSafety`, `ContractSemantics`/`ContractSafety`, `CompilerChain`)** | Model-level acceptance gates and soundness/value theorems for a scalar source subset, separate aggregate/loop typing/evaluation layers, sequential ownership/borrow plans, static cleanup plans/repeat expansion, bounded-domain call summaries, and a straight-line source→single-block optimizer CFG bridge; `CompilerChain` couples gate acceptance with formal-IR value preservation and optimizer translation validation | Compiled and audited by `make proof-audit` (643/643 manifest theorems, 0 forbidden tokens, 0 kernel axiom violations); executable `#guard` accept/reject/run and theorem-surface checks in `tests/lean/test_compiler_chain.sh`, `test_source_type_escape_dynamic.sh`, `test_ownership_cleanup.sh`, `test_contract_semantics.sh`, and `test_ssa_and_validation.sh` | Not refinements of the C frontend/type checker/borrow checker/cleanup lowering/verifier/optimizer; aggregate/loop layers and ownership/cleanup/contract plans are not lowered through the optimizer bridge; optimizer bridge accepts only straight-line scalar functions with certified replay and explicit `SameOracles`; no single integrated full-language safety theorem; production compiler, VM, runtime, and generated binaries remain trusted |
| **Lean memory/IR validator models (`MemoryIrSemantics`, `MemoryIrSafety`, `ValidateMemory`, `ValidateExtendedCore`, `ValidateAggregate`)** | Used as model-level validation/trap-contract bridges over real `ir-json`; `ValidateMemory` validates Box/pointer/view operations into abstract single-value cells/structural paths, narrow casts use `SemanticsExtended` ranges/wrapping, aggregate globals are embedded as extra typed locals and aggregate calls use a type-preserving oracle | Compiled and audited by `make proof-audit`; `#print axioms` audit over manifest soundness/progress/preservation theorems; differential accept/reject tests in `tests/lean/test_lean_validator.py` | These are not refinements of the C frontend/IR verifier, byte-level memory layout, allocator lifecycle, or VM/native implementations; aggregate call oracle does not prove interprocedural callee behavior and the memory subset rejects user calls/externs/enums/f64/str/narrow casts; production code and generated binaries remain trusted |
| **Lean executable models (`X64Emit`, `A64Emit`, `ElfX64Core`, `ElfA64`, `Interp`, `RealBackendX64`)** | Used by differential tests and as specification-adjacent executable slices; `RealBackendX64` is the bounded Lean x86-64 backend entry point | Compiled and differentially tested by `make lean-proofs`/`make lean-diff`; `RealBackendX64` additionally has machine-checked validation-to-`WellTyped` (extended/aggregate/memory model dispatch) and ELF64 structural self-check theorems, while coverage marks the emitters `executable-only`/`partial` | No formal semantic-equivalence proof of emitted machine code/runtime helpers/heap arena to the IR or native outputs; the backend subset rejects externs/function addresses/str_concat/f64<->int casts/aggregate+print/narrow memory casts/dynamic linking; not part of the proved safety theorem yet |
| **Lean bounded x86-64 lowering refinement model (`X64Lowering`)** | Models instruction selection from the formal scalar stack IR to actual `X64Encode`/`X64Decode`/`X64Semantics` x86-64 words; executable support gate rejects unsupported instructions/types/signatures; 15 `#guard` checks cover exact bytes, an executable encoded-sequence run, and `Interp` arithmetic/trap outputs | Compiled and audited by `make proof-audit` (991/991 manifest theorems, 0 forbidden tokens, 0 kernel axiom violations); theorem-surface checks and `#guard` checks in `tests/lean/test_x64_lowering.sh` | Only the enumerated bounded scalar subset (`i64`/`u64`/bool, ≤1-argument direct calls, `print_nl`); no whole-program/interprocedural callee execution, no signed relational comparison wrapper, no production `src/`/`ElfX64Core`/ELF/linker/loader/kernel/print-formatter refinement, and no production backend refinement (bounded AArch64/RISC-V lowering are separate models). Remaining compiler/backend links stay in TCB |
| **RISC-V 64 direct backend/runtime (`riscv64_direct.c`, `librt_riscv64.S`)** | Emits direct RV64I/RV64D code and freestanding runtime with raw syscalls for the documented bounded subset/ABI v6 surface | `tests/backend/test_riscv64_direct.py` (independent Python RV64I+RV64D emulator, `readelf`/`llvm-objdump`, VM parity), `tests/build/test_riscv64_link.py` (built-in linker/TLS/shared/aggregate/f64 QEMU+emulator), `tests/runtime/test_librt_riscv64.py` (220-symbol parity + QEMU selftests/traps), `tests/runtime/test_shared_runtime.py` (inline/shared parity) | Not a formal refinement of `RiscvEncode`/`RiscvDecode`/`RiscvSemantics`/`RiscvElf`; f64 uses hardware RV64D; runtime uses RV64A atomics and trusted syscalls; extern aggregate ABI shapes, LLVM RISC-V executable/shared output, TLSDESC/lazy, and direct PIC output remain unsupported/fail-closed; no proof of the production C backend/runtime |
| **Lean bounded RISC-V lowering refinement model (`RiscvLowering`)** | Models fail-closed scalar stack-IR selection to RV64I/RV64M `RiscvEncode` words with explicit trap/branch/callee contracts; 23 `#guard` checks | Compiled and audited by `make proof-audit`; theorem-surface and `#guard` checks in `tests/lean/test_riscv_lowering.sh` | Bounded scalar subset only (no comparisons/fluents/aggregates/>1-arg calls); no whole-program or production `src/backend/riscv64*`/`RiscvElf`/ELF/linker/runtime refinement |
| **FFI and `unchecked`/unsafe surfaces** | Allow safe code to call `extern "C"`, raw pointers/views, inline/bare machine assumptions, and `unchecked` blocks/impls | `lang audit` records deterministically-identified sites (unchecked, raw pointer, extern C/lang, `@repr(c)`, inline asm, source waivers) and discovered stdlib/runtime APIs; strict waiver registry binding rejects duplicate/blanket/unknown/stale/unbound entries with `E0346`; `spec/safety-inventory.json` enumerates 828 stdlib runtime-touching APIs plus 2 runtime primitive declarations with audited status/evidence; `lang verify` checks obligations and rejects stale waivers; `@repr(c)` layout/header checks; fuzz/conformance tests; proof-gated `unchecked` for marker traits; waiver budget policy; TCB docs; abstract audited-site/obligation/waiver/call-graph boundary model in `EscapeBoundary.lean` with machine-checked authorization/no-safe-call theorems | Every unsafe boundary is a trust hole unless its precondition/invariant is discharged and reviewed. The Lean `EscapeBoundary` model is not a refinement of `lang audit`/`lang verify`, C ABI, callbacks/variadics, ownership transfer, inline asm, external libraries, or waiver policy; claims remain limited to tested/audited surfaces; see `ffi.md`, `pointers.md`, `views.md`, and `../plan/06-safety.md`. `lang audit --allow-unproved-unchecked` is explicitly non-default and must not be used in a verified release claim |
| **Package manager and inputs** | Reads untrusted `.lore`, manifests, lockfiles, vendored trees; package code can enter builds | Bounded parsing, deterministic diagnostics, symlink policy, integrity/tree hashes, offline defaults, fuzz/property tests, path-escape tests | Remote registry/signature protocol is not complete (`task.md` #102); untrusted inputs can cause resource exhaustion within documented/limited bounds; package source is not verified unless trusted by policy. External dependencies/third-party tools remain outside the TCB |
| **Release and supply chain** | Produces tarballs, SBOMs, provenance, formal-artifact attestation, checksums, optional signatures used to distribute the compiler | `scripts/release.py` deterministic tarballs/SBOM/provenance/SHA256SUMS plus JSON/canonical-text release attestation binding proof commit/tree digest, pinned Lean toolchain/version, proof-audit summary/digest (module/theorem/forbidden-token/axiom results), canonical `spec/target-matrix.json` declarations/exclusions, compile/runtime/perf-gate receipt digests/status, compiler binary/source hashes, and SBOM/checksum references; `check --recompute` verifies the attestation against current formal inputs; `verify-inputs` is wired into `scripts/gate.sh`; fail-closed on missing/malformed/stale proof audit, target matrix, or benchmark receipts; `scripts/release.py self-test` and `tests/release/test_release.py` cover positive/recompute and tamper/missing/mismatch/stale failure paths; documented verification and optional signing flow in `releases.md`; SECURITY.md vulnerability process | Attestation records supplied proof-audit/benchmark evidence and does not independently rerun Lean or benchmarks during packaging; proof/benchmark harnesses remain trusted tooling. Host `cc`/linker may not produce bit-identical compiler binaries; signing keys/environment and CI runner integrity are external; SBOMs describe shipped files but do not prove source-to-binary reproducibility; no formal proof of release script. Users must verify hashes/signatures, provenance, and recompute attestations before trusting binaries |
| **CI and gate infrastructure** | Runs tests and reports pass/fail; compromised CI could fake green results | `scripts/gate.sh`, `make gate`, pinned proof audit, Python/release self-tests, `release.py verify-inputs` checking supplied proof audit/target matrix/benchmark receipts in the gate, strict-check; CI runs the gate and stores the proof report artifact | Runner image, GitHub Actions, network-fetched tools and caches are trusted; CI does not currently provide reproducible builds for all host toolchains. The proof audit report and release attestation are evidence artifacts; the attestation is not an authenticity guarantee unless externally signed with a trusted key |

## Axiom and proof-token policy

`proofs/lean/proof-manifest.json` requires the auditor to reject these tokens
in Lean code (outside comments/strings) in every `proofs/lean/*.lean` module:

- `sorry`, `admit`, `axiom`, `unsafe`, `native_decide`, `implemented_by`.

The kernel axiom audit generates a temporary Lean file importing the manifest
theorem modules and runs `#print axioms` for every manifest theorem with the
pinned toolchain. Only the standard Lean kernel axioms are allowed:

- `propext`
- `Classical.choice`
- `Quot.sound`

Any additional axiom, missing theorem output, or parse failure fails the
audit. `Classical.choice` is accepted as part of Lean's standard classical
logic; proofs that can be constructive but use classical reasoning remain
subject to normal review.

## Supply chain and toolchain pinning

- **Lean pin:** `proofs/lean/lean-toolchain` is the single source of truth
  (`leanprover/lean4:v4.10.0`). The manifest and audit check the pin, and the
  audit refuses to run against any other Lean version. Developers/CI install
  the matching elan toolchain; toolchain binaries and elan's download/cache are
  trusted external artifacts.
- **Repository dependencies:** proof checking uses the Lean standard library
  only; there is no Mathlib or fetched Lean dependency. Python tooling uses
  the standard library only. C/runtime/LLVM builds use host toolchains and
  system libraries (libc/pthreads, etc.), which are trusted for native builds.
- **Release integrity:** `scripts/release.py` creates deterministic artifacts
  with normalized metadata, SPDX 2.3/CycloneDX 1.5 SBOMs, provenance metadata,
  a deterministic formal-artifact release attestation (JSON plus canonical
  text), and `SHA256SUMS`; optional minisign/GPG signatures require external
  keys and cover the attestation and checksum manifest as well as binaries and
  SBOMs. The attestation binds proof commit/tree digest, Lean pin/version,
  proof-audit summary/digest, `spec/target-matrix.json` supported/excluded
  declarations, benchmark receipt digests/status, compiler binary/source
  hashes, and SBOM/checksum references without wall-clock/host metadata.
  `release check --recompute` detects stale/mismatched inputs. Verification
  and signing workflow are documented in `releases.md`. Release signing keys
  must stay outside the repository and CI artifacts.
- **Threat of pin drift:** The audit resolves the exact pinned toolchain
  version and fails on a mismatch. Updating the pin or adding another Lean
  dependency is a TCB change reviewed with all proof checks re-run.
- **Threat of manifest weakening:** Allowed axioms are restricted to the
  standard set; forbidden tokens are required by the manifest and enforced by
  the script; theorem signatures are exact-normalized; coverage theorem
  references must be manifest-audited. Reviewers must inspect manifest and
  proof diffs for weakened statements.
- **CI cache/runner trust:** CI results are evidence for the checked commit on
  the runner image; release provenance records commit/dirty/epoch metadata.
  Do not treat an unsigned local/CI artifact as an attestation without
  independent verification.

## Threat model

| Threat | Assets / boundary | Mitigation today | Residual risk |
| --- | --- | --- | --- |
| False theorem accepted via `sorry`/`admit`/new axiom or `native_decide`/unsafe codegen | Proof soundness | Forbidden-token scan over all proof modules; manifest signature checks; `#print axioms` kernel audit; only standard axioms allowed | Kernel/elaborator bug; manifest/theorem weakening not noticed by reviewer; proof not in manifest could still be changed (all modules still compiled and tokens scanned, but only manifest theorems have axiom/type regression coverage) |
| Theorem removed or weakened to a trivial statement | Claim integrity | Manifest exact normalized signatures; regression tests mutate/remove manifest theorem and assert failure; coverage task references must resolve | New theorem not yet in manifest; coverage status/limits text is reviewed prose and not a proof checker |
| Proof module stops compiling | Proof validity | Audit compiles every module with pinned Lean; differential Lean checks in `make lean-proofs`; regression test injects compile error | Toolchain/environment mismatch can fail loudly; compiler bugs remain TCB |
| Malicious/tampered Lean toolchain or elan cache | Proof trust | Exact toolchain version pin and refusal on mismatch; CI/local reproducibility via gate | Version string spoofing and compromised binaries/cache; no independent binary signature check in repo |
| Compiler/runtime miscompilation or optimizer bug | Generated program safety | Tests, fuzzing, differential/native parity, sanitizers, contract/verify gate | C compiler/runtime/linker not formally refined; new code/features can bypass proof-model assumptions |
| Unsafe/FFI escape in safe code | Memory/type safety | `lang audit` site listing/waivers, `lang verify` obligations, proof-gated unchecked markers, `@repr(c)` checks, conformance/FFI tests | Audited/waived invariants are human obligations; callbacks/variadics/ownership helpers and unknown external code remain risky; waiver settings can disable strictness if misconfigured |
| Linker relocation/GC/ICF bug or external tool substitution | Executable integrity | Linker/model tests, execution/QEMU tests, reproducibility checks, fail-loud tool selection | `ElfLinkProofs` model not C linker; external `ld`/`as`/`cc`/LLVM trusted when used |
| Hardware/OS fault, fault injection, weak-memory reordering | Runtime semantics | Explicitly outside proved model; target notes and tests; concurrency model is sequential-consistency abstraction, not hardware litmus proof | Unbounded: OS bug, CPU erratum, weak memory, power fault, side channels are not mitigated by current proof |
| Release artifact tampering or non-reproducible binary | Distribution trust | Deterministic tarballs/SBOM/provenance/SHA256SUMS; optional signatures; verification docs; release self-tests | Host `cc` non-bit-reproducibility; signing key compromise; CI compromise; unsigned artifacts/distribution channel compromise |
| Untrusted source/manifest/lockfile input | Compiler process/availability | Bounded parsing, deterministic diagnostics, fuzzing/property tests, path/symlink policy, offline defaults | Resource exhaustion within limits; incomplete remote registry/signing protocol; external package code trust |
| Malicious or untrusted FFI C library / inline asm | Runtime memory safety | Boundary documented and gated by `unchecked`/audit and modeled in `EscapeBoundary.lean`; tests on representative ABI | External C code is outside assertion of safety; model is not a refinement of C ABI/FFI implementation; no sandbox for arbitrary programs |
| Dynamic loading / shared library / plugin code | Safety claim and TCB | Closed-world static-image exclusion predicate and theorems in `DynamicBoundary.lean`; backend/model paths reject dynamic linking features | Any actual dynamic loader/shared library/plugin execution is outside the verified claim and trusted; OS loader and external libraries remain TCB |

## Review triggers and required updates

Any change to the following requires a TCB review and re-run of
`make proof-audit` plus the relevant gates:

1. `proofs/lean/lean-toolchain` pin, Lean version, or proof dependencies;
2. any `proofs/lean/*.lean` theorem statement, manifest entry, allowed axiom,
   forbidden-token set, or coverage status/limits;
3. `scripts/proof_audit.py`, its manifest format, or CI proof-audit wiring;
4. `src/` compiler/verifier/optimizer/backends, `src/runtime/*`, `librt*`,
   linker, ABI/FFI layout, `unchecked`/waiver policy, or package resolution;
5. release scripts, SBOM/provenance/signing, or CI runner/toolchain provisioning;
6. any claim in `README.md`, `lean-verification.md`, `SECURITY.md`, or
   release notes that upgrades model proofs or tests to a whole-compiler or
   all-target guarantee.

## Remaining gaps tracked in `task.md`

- **S3 / VER-22:** this document defines the current TCB; independent external
  audit of the pinned Lean kernel and host build/release chain is not yet
  performed.
- **S4/S5/VER-1..VER-19:** full calculus, ownership/borrow checker, optimizer,
  backend, runtime, and linker refinement proofs remain open; model proofs are
  not C implementation proofs.
- **S7/VER-17/CONC-82:** runtime primitives and assembly/C concurrency code
  need refinement against a proved ABI/memory model (and weak-memory model if
  claimed). A bounded instruction-level refinement slice now covers selected
  `librt` helper sequences (`RuntimeAbiMachine`/`RuntimeAbiRefinement`), and
  model-level contracts cover allocator accounting/reuse and handle lifecycle
  transitions including futex wait/wake and startup/exit mappings
  (`RuntimeAbiLifecycle`/`RuntimeAbiLifecycleSafety`); trap stubs, kernel
  syscalls/futex scheduling, channel/mutex implementation internals,
  chunk/free-list/coalescing/magazine/`realloc` bookkeeping, refcounts/locks,
  other helpers, and the concurrency/scheduler implementation remain trusted.
- **S8/VER-10:** `EscapeBoundary.lean` models audited sites, obligations,
  site-bound approved waivers, non-safe primitive calls and safe-path
  exclusion; it is not a refinement of `lang audit`/`lang verify` or C/extern
  semantics, and full production waiver/site coverage still needs review.
- **VER-18:** `DynamicBoundary.lean` models the closed-world static-image
  exclusion boundary and proves rejection of dynamic imports/relocations,
  loader symbols and shared-object output; actual dynamic loading/shared
  libraries remain outside the safety claim and in the TCB.
- **S9/VER-20/21:** the audit and regression tests enforce forbidden tokens,
  manifest theorem signatures, compilation, dependency/coverage reporting,
  and kernel axioms for manifest theorems; arbitrary future theorems not in the
  manifest and the kernel/toolchain itself remain trusted or outside audit.
- **S10/CI-122:** deterministic release attestations now bind proof
  commit/tree digest, pinned Lean toolchain, proof-audit summary/digest,
  target-matrix supported/excluded declarations, benchmark receipt
  digests/status, compiler hashes, and SBOM/checksums, with fail-closed
  validation and recompute checks; optional minisign/GPG signing is supported
  and documented. Remaining trust limits: the attestation does not rerun Lean
  or benchmarks during packaging and is not authentic without an external
  trusted signature; independent external audit of the proof/release toolchain
  remains part of S3/VER-22.
- **D-1:** physical hardware/ISA semantics are documented as TCB, not proved.
