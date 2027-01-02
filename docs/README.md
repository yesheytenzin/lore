# Lore Documentation Index

This is the navigation index for Lore's documentation, specification,
implementation plan, delivery tasks, and project skills. New here? Start with
the [walkthrough](walkthrough.md) and the repository [README](../README.md).

## Start here

- [Walkthrough](walkthrough.md) — copy-pasteable install/build, check, run,
  build, verify, test, package, debug, Lean proof, and AI-agent workflows.
- [Repository README](../README.md) — project overview, layout, quick start,
  status, and non-negotiables.
- [Changelog](../CHANGELOG.md) — unreleased changes and the
  `0.0.1-scaffold` release notes.
- [Stability and migration](stability.md) · [Migration guide](migration.md) —
  tiers, deprecation cycle, codemods, and the compatibility corpus.
- [Security policy](../SECURITY.md) — reporting and release security process.
- [Releases](releases.md) — deterministic bundles, SBOMs, provenance, signing,
  and offline self-tests.

## Compiler, runtime, and tooling documentation

| Document | Contents |
| --- | --- |
| [build.md](build.md) | Build pipeline, IR, optimizer, verifier, direct/ARM64/fast/LLVM backends, CLI and API |
| [optimizer.md](optimizer.md) | IR optimizer passes: GVN/CSE, tail calls, loop transforms, profile layout, receipts and limits |
| [query-engine.md](query-engine.md) | Multithreaded incremental query engine, memoization, early cutoff, cycle detection |
| [store.md](store.md) | Persistent content-addressed store, crash recovery, atomic index, locking, eviction |
| [librt-abi.md](librt-abi.md) | Shared ABI-versioned runtime (`librt`) surface, concurrency primitives, known limitations |
| [link-pipeline.md](link-pipeline.md) | Built-in ELF linker (x86-64/AArch64/RISC-V 64), relocations, PIE/shared/dynamic/TLS, linker scripts, limitations |
| [backend-elf.md](backend-elf.md) | Freestanding ELF64 x86-64 backend |
| [backend-arm64.md](backend-arm64.md) | AArch64 machine-code/ELF backend foundation |
| [arm64-direct.md](arm64-direct.md) | Direct AArch64 backend implementation and parity details |
| [riscv64-direct.md](riscv64-direct.md) | Direct RV64I backend (bounded subset), RISC-V target/linker/LLVM selection, ELF/object layout, emulator tests, limitations |
| [fast-dev.md](fast-dev.md) | Copy-and-patch fast development backend (`--backend=fast`) |
| [fast-arm64.md](fast-arm64.md) | Fast AArch64 backend slice |
| [llvm-pipeline.md](llvm-pipeline.md) | LLVM release pipeline, LTO/PGO/AutoFDO/BOLT, shared output, fallbacks |
| [min-size.md](min-size.md) | IR-level `--min-size` pass |
| [size-pass.md](size-pass.md) | Freestanding section GC/ICF/compact layout pass |
| [layout.md](layout.md) | Aggregate layout engine and `--layout=decl\|compact` |
| [vectorize.md](vectorize.md) | Safe SSE2/AVX2/NEON packed loop vectorization and integer min/max reductions on direct x86-64 and AArch64 |
| [lsp.md](lsp.md) | Language server protocol, capabilities, incremental sync, UTF-16 spans |
| [stdlib.md](stdlib.md) | In-language standard library modules, APIs, and known limitations |
| [packages.md](packages.md) | Package manifest, lockfile, dependency resolution, vendoring, and offline build commands |
| [releases.md](releases.md) | Release bundles, SBOM, provenance, signing, and verification |
| [stability.md](stability.md) | Stability tiers, version freeze policy, deprecation cycle, compatibility corpus |
| [migration.md](migration.md) | Lint/fix migration workflow, codemod rules, deprecation and cast examples |
| [scale.md](scale.md) | Compile-scale gate and benchmark receipts |
| [golden.md](golden.md) | Deterministic golden snapshot corpus/harness for diagnostics, IR, IR JSON, asm, object, and ELF outputs |
| [fuzzing.md](fuzzing.md) | Seeded parser/IR/linker/DWARF/package/CLI fuzzing, ASan/UBSan fail-loud harnesses, minimized regression corpus, and proof-coverage/safety regression gates |
| [bootstrap.md](bootstrap.md) | Lore-written stage0 bootstrap frontend/checker/IR lowerer and static x86-64 ELF64 backend: supported subset, ownership/borrow/linear/defer checks, typed AST/IR JSON, ELF layout/traps/emulator, offline pin receipt, artifact/ELF fixpoint, tests, and remaining gaps |
| [compile-bench.md](compile-bench.md) | Reproducible compile-speed harness vs pinned C/Go/Rust with parity and receipts |
| [runtime-bench.md](runtime-bench.md) | Reproducible runtime/memory/startup/binary-size harness vs pinned C/Rust/Go/Zig with parity, receipts, and budget checks |
| [perf-gate.md](perf-gate.md) | Deterministic backend/optimization no-regression gate with stored size/code baselines |
| [strict-engineering.md](strict-engineering.md) | Strict implementation rules, review checklist, automated checks |
| [ai-agent-ergonomics.md](ai-agent-ergonomics.md) | Agent-first design requirements, measured target, harness |
| [lean-verification.md](lean-verification.md) | Current Lean-verified core, proof audit/coverage, proof gaps, required proof chain |
| [tcb.md](tcb.md) | TCB audit, trust boundary, supply chain/toolchain pinning, FFI/runtime/OS/hardware limits, threat model |

### Language feature notes

| Document | Contents |
| --- | --- |
| [box-indirection.md](box-indirection.md) | `Box[T]` heap indirection and recursive aggregates |
| [pointers.md](pointers.md) | Nullable raw `ptr[T]` pointers and `unchecked` gating |
| [views.md](views.md) | Borrowed views and slice views |
| [tuples.md](tuples.md) | Tuple types, literals, element access, destructuring, equality, copy/move |
| [fn-values.md](fn-values.md) | Non-capturing `fn(T...) -> R` function values, indirect calls, layout/ABI, diagnostics, limits |
| [derive.md](derive.md) | Bounded `@derive(Copy)` / `@derive(Eq)` semantics, eligibility, diagnostics, caching |
| [array-returns.md](array-returns.md) | Fixed-size array returns, extern-C array ABI, recursive aggregate status |
| [generic-traits.md](generic-traits.md) | Generic traits, associated types, generic impls, and generic `From` |
| [effects.md](effects.md) | `needs`/`provide`, service/provider declarations, compile-time substitution, diagnostics, and limits |
| [librt-abi.md](librt-abi.md) | Runtime ABI reference and concurrency contract |

## Specification

The normative specification lives in `spec/` together with
`grammar/grammar.ebnf`, `spec/features.toml`, `spec/rule-matrix.toml`,
`spec/budgets.toml`, and `spec/diagnostics.md`. `scripts/spec-check.py` keeps
them in lockstep.

| Spec file | Contents |
| --- | --- |
| [00-overview.md](../spec/00-overview.md) | Goals, execution model, conformance, document map, change process |
| [01-lexical.md](../spec/01-lexical.md) | Encoding, comments, keywords, literals, operators, limits |
| [02-grammar.md](../spec/02-grammar.md) | Grammar conventions, top-level items, types, statements, expressions |
| [03-types.md](../spec/03-types.md) | Types, generic bounds, ownership summary, effects, contracts |
| [04-expressions.md](../spec/04-expressions.md) | Evaluation order, operators, traps, casts, aggregates, views, calls, `?`/`??` |
| [05-statements.md](../spec/05-statements.md) | Blocks, declarations, assignment, control flow, match, cleanup, labeled loops |
| [06-declarations.md](../spec/06-declarations.md) | Functions, generics, structs, enums, traits, globals, drop, tests, effects, `main`, bounded `@derive` |
| [07-memory.md](../spec/07-memory.md) | Values, moves, views/origins, linearity, drops, `Send`/`Share`, `unchecked` |
| [08-errors.md](../spec/08-errors.md) | Diagnostics, phase order, exit codes, traps, JSON, determinism, limits |
| [concurrency.md](../spec/concurrency.md) | Structured concurrency, channels, locks, atomics, tasks, runtime, TSan gates |
| [ffi.md](../spec/ffi.md) | `extern "C"`, `@repr(c)`, pointers, callbacks, ownership, headers |
| [ffi.md](ffi.md) | Implemented `@repr(c)` layout, deterministic `--emit=c-header`, C layout tests |
| [runtime.md](../spec/runtime.md) | Verified IR, verifier invariants, optimizer, runtime ABI, layout, debug info, caching |
| [contracts.md](../spec/contracts.md) | Contracts, refinement types, obligations, solver, waivers, proof cache, `lang verify` |
| [modules.md](../spec/modules.md) | Modules, imports, aliases, wildcards, re-exports, prelude, `pub` visibility |
| [packages.md](../spec/packages.md) | Manifest, lockfile, semver, dependency sources, vendor/offline, cache keys |
| [tooling.md](../spec/tooling.md) | CLI surface, command semantics, flags, formatter, linter, docs, LSP, bench/audit/pkg |
| [stdlib.md](../spec/stdlib.md) | Standard library layout and API sketches |
| [bootstrap.md](../spec/bootstrap.md) | Self-hosting subset, stages, fixpoint equality, exclusions, retirement criteria |
| [diagnostics.md](../spec/diagnostics.md) | Registered `E####`/`R####`/`W####` codes |
| [features.toml](../spec/features.toml) | Feature matrix linking spec sections, grammar, status, and tests |
| [rule-matrix.toml](../spec/rule-matrix.toml) | Executable-spec rule matrix: every feature/diagnostic/rule mapped to spec section, parser/checker/conformance/unit tests, and Lean coverage/theorems |
| [doc-coverage.toml](../spec/doc-coverage.toml) | Documentation coverage manifest: every feature maps to a spec section, indexed docs page, and doc-tested or executable example |
| [budgets.toml](../spec/budgets.toml) | Versioned simplicity, compile, runtime, memory, safety budgets |
| [version.md](../spec/version.md) | Version source of truth, stability tiers, deprecation cycle, compatibility corpus, schema/store versions |
| [stability.toml](../spec/stability.toml) | Machine-readable stability tiers and deprecation policy |

Grammar and editor metadata:

- [grammar/grammar.ebnf](../grammar/grammar.ebnf) — machine-validated EBNF
- [editors/tree-sitter-lang](../editors/tree-sitter-lang) — tree-sitter grammar,
  queries, Neovim/VSCode highlighting, validation metadata

## Plan, tasks, and delivery status

| Document | Contents |
| --- | --- |
| [task.md](../task.md) | Master delivery tasks, milestone gates, verified/pending scope |
| [plan/README.md](../plan/README.md) | Plan overview, goals, bet, limits, first 90 days |
| [plan/01-research.md](../plan/01-research.md) | State-of-the-art research and competitor analysis |
| [plan/02-targets.md](../plan/02-targets.md) | Definitions of fast/smallest/safest and measurable targets |
| [plan/03-language.md](../plan/03-language.md) | Language surface, ownership, effects, refinement, concurrency, stdlib, budgets |
| [plan/04-compiler.md](../plan/04-compiler.md) | Query-based store-backed incremental compiler architecture |
| [plan/05-backends.md](../plan/05-backends.md) | Fast baseline backend, LLVM release backend, size profile, linker, targets |
| [plan/06-safety.md](../plan/06-safety.md) | Safety contract, verification stack, `unchecked`, TCB, test matrix |
| [plan/07-benchmarks.md](../plan/07-benchmarks.md) | Scale corpus, production benchmarks, methodology, CI gates |
| [plan/08-roadmap.md](../plan/08-roadmap.md) | Phased roadmap with deliverables, exit gates, staffing |
| [plan/09-risks.md](../plan/09-risks.md) | Risks, mitigations, conflicts, explicit non-promises |
| [plan/10-master-checklist.md](../plan/10-master-checklist.md) | Implementation checklist with completed/partial/open status |

## Proofs, benchmarks, tests, and scripts

- [proofs/lean/README.md](../proofs/lean/README.md) — Lean proof modules,
  manifest, local imports, differential tests, honest scope;
  [lean-verification.md](lean-verification.md) is the higher-level verified-backend plan;
  [tcb.md](tcb.md) audits the trust boundary and threat model.
- [benchmarks/README.md](../benchmarks/README.md) and
  [benchmarks/METHODOLOGY.md](../benchmarks/METHODOLOGY.md) — scale corpus,
  benchmark harness, receipt methodology.
- [`benchmarks/compile/`](../benchmarks/compile/) — compile-speed parity harness, pinned toolchains, self-tests, and recorded receipt.
- [`benchmarks/runtime/`](../benchmarks/runtime/) — runtime/memory/binary-size parity corpus, harness, pinned toolchains, self-tests, and recorded quick receipt.
- `docs/examples/` — runnable doc-tested `.lore` examples referenced by
  `spec/doc-coverage.toml` and executed by `build/lang doc --test docs/examples`.
- `tests/` — self-describing `tests/conformance/` fixtures,
  `tests/ownership/`, `tests/verify/`, `tests/vm/`, `tests/build/`,
  `tests/backend/`, `tests/runtime/`, `tests/lean/`, `tests/lsp/`,
  `tests/pkg/`, `tests/tools/`, `tests/compat/`, `tests/golden/`, and
  `tests/cli/`.
- `scripts/` — `spec-check.py`, `strict-check.py`, `agent-check.py`,
  `agent-eval.py`, `report.py` (`lang report` proof/safety/compile-speed/
  performance artifacts), `run_conformance.py`, `release.py`, `gate.sh`, and
  `check-tree-sitter.py`.
- [Makefile](../Makefile) — build, unit, spec-check, strict-check,
  agent-check, agent-eval, golden-check, lean-proofs, conformance, build/CLI
  tests, gate.

## Project skills and agent guidance

Lore-specific skills (read these before changing matching areas):

- [lore-strict-engineering](../.agents/skills/lore-strict-engineering/SKILL.md)
  — mandatory strict change policy: no monkeypatching, skips, placeholders,
  uncertain acceptance, dead code, or unverified claims.
- [lore-agent-first](../.agents/skills/lore-agent-first/SKILL.md) — agent-first
  grammar, diagnostics, determinism, tooling, and evidence checklist.
- [lore-index](../.agents/skills/lore-index/SKILL.md) — repository lookup
  index guidance and data layout.
- [agent-ergonomics](../.agents/skills/agent-ergonomics/SKILL.md) — design
  rules for machine-readable, deterministic agent-facing surfaces.
- [learn-from-mistakes](../.agents/skills/learn-from-mistakes/SKILL.md) —
  persistent lessons registry and verification protocol.

Full skills inventory and inherited generic skills:
[.agents/skills/ROADMAP.md](../.agents/skills/ROADMAP.md) lists every skill
under `.agents/skills/<name>/SKILL.md` with its coverage scope, plus imported
skills and attribution in
[.agents/skills/UPSTREAM-ATTRIBUTION.md](../.agents/skills/UPSTREAM-ATTRIBUTION.md).
The complete skill directories in this repository are:

**Foundation and meta:** [language-blueprint](../.agents/skills/language-blueprint/SKILL.md),
[language-project-layout](../.agents/skills/language-project-layout/SKILL.md),
[spec-and-grammar](../.agents/skills/spec-and-grammar/SKILL.md),
[language-docs](../.agents/skills/language-docs/SKILL.md),
[c-best-practices](../.agents/skills/c-best-practices/SKILL.md),
[simplicity-guard](../.agents/skills/simplicity-guard/SKILL.md),
[makefile](../.agents/skills/makefile/SKILL.md),
[learn-from-mistakes](../.agents/skills/learn-from-mistakes/SKILL.md),
[linus-review](../.agents/skills/linus-review/SKILL.md),
[contribution-and-community](../.agents/skills/contribution-and-community/SKILL.md)

**Compiler pipeline:** [lexer-and-parser](../.agents/skills/lexer-and-parser/SKILL.md),
[type-system](../.agents/skills/type-system/SKILL.md),
[ownership-and-memory-model](../.agents/skills/ownership-and-memory-model/SKILL.md),
[ir-and-bytecode](../.agents/skills/ir-and-bytecode/SKILL.md),
[native-codegen](../.agents/skills/native-codegen/SKILL.md),
[optimizer-and-benchmarks](../.agents/skills/optimizer-and-benchmarks/SKILL.md),
[debug-info-and-tooling](../.agents/skills/debug-info-and-tooling/SKILL.md),
[concurrency-model](../.agents/skills/concurrency-model/SKILL.md),
[cli-and-build-system](../.agents/skills/cli-and-build-system/SKILL.md),
[compiler-frontend](../.agents/skills/compiler-frontend/SKILL.md),
[code-generation-and-backends](../.agents/skills/code-generation-and-backends/SKILL.md),
[compiler-optimizations-deep](../.agents/skills/compiler-optimizations-deep/SKILL.md),
[llvm-ir-and-passes](../.agents/skills/llvm-ir-and-passes/SKILL.md),
[llvm-passes](../.agents/skills/llvm-passes/SKILL.md),
[jit-compilation](../.agents/skills/jit-compilation/SKILL.md),
[interpreters](../.agents/skills/interpreters/SKILL.md)

**Runtime, safety, and verification:** [runtime-and-ffi](../.agents/skills/runtime-and-ffi/SKILL.md),
[diagnostics-and-errors](../.agents/skills/diagnostics-and-errors/SKILL.md),
[contracts-and-proofs](../.agents/skills/contracts-and-proofs/SKILL.md),
[test-and-conformance-harness](../.agents/skills/test-and-conformance-harness/SKILL.md),
[fuzzing](../.agents/skills/fuzzing/SKILL.md),
[fuzzing-and-property-tests](../.agents/skills/fuzzing-and-property-tests/SKILL.md),
[formal-verification](../.agents/skills/formal-verification/SKILL.md),
[sanitizers](../.agents/skills/sanitizers/SKILL.md),
[binary-hardening](../.agents/skills/binary-hardening/SKILL.md),
[security-and-threat-model](../.agents/skills/security-and-threat-model/SKILL.md),
[memory-safe-c-cpp](../.agents/skills/memory-safe-c-cpp/SKILL.md),
[memory-model](../.agents/skills/memory-model/SKILL.md),
[abi-and-calling-conventions](../.agents/skills/abi-and-calling-conventions/SKILL.md),
[rust-ffi](../.agents/skills/rust-ffi/SKILL.md)

**Tooling, ecosystem, and release:** [stdlib-design](../.agents/skills/stdlib-design/SKILL.md),
[formatter-and-lint](../.agents/skills/formatter-and-lint/SKILL.md),
[lsp-and-editors](../.agents/skills/lsp-and-editors/SKILL.md),
[bootstrap-and-self-hosting](../.agents/skills/bootstrap-and-self-hosting/SKILL.md),
[package-manager](../.agents/skills/package-manager/SKILL.md),
[compatibility-and-migration](../.agents/skills/compatibility-and-migration/SKILL.md),
[ci-and-release](../.agents/skills/ci-and-release/SKILL.md),
[agent-ergonomics](../.agents/skills/agent-ergonomics/SKILL.md),
[lore-agent-first](../.agents/skills/lore-agent-first/SKILL.md),
[lore-strict-engineering](../.agents/skills/lore-strict-engineering/SKILL.md),
[lore-index](../.agents/skills/lore-index/SKILL.md),
[examples-and-benchmarks-corpus](../.agents/skills/examples-and-benchmarks-corpus/SKILL.md)

**Deep reference (imported upstream):**
[assembly-x86](../.agents/skills/assembly-x86/SKILL.md),
[assembly-arm](../.agents/skills/assembly-arm/SKILL.md),
[assembly-riscv](../.agents/skills/assembly-riscv/SKILL.md),
[cpu-cache-opt](../.agents/skills/cpu-cache-opt/SKILL.md),
[memory-hierarchy-and-caches](../.agents/skills/memory-hierarchy-and-caches/SKILL.md),
[cpu-pipelines-and-hazards](../.agents/skills/cpu-pipelines-and-hazards/SKILL.md),
[dwarf-debug-format](../.agents/skills/dwarf-debug-format/SKILL.md),
[gdb](../.agents/skills/gdb/SKILL.md),
[lldb](../.agents/skills/lldb/SKILL.md),
[debug-optimized-builds](../.agents/skills/debug-optimized-builds/SKILL.md),
[core-dumps](../.agents/skills/core-dumps/SKILL.md),
[concurrency-debugging](../.agents/skills/concurrency-debugging/SKILL.md),
[wasm-wasmtime](../.agents/skills/wasm-wasmtime/SKILL.md),
[wasm-emscripten](../.agents/skills/wasm-emscripten/SKILL.md),
[gcc](../.agents/skills/gcc/SKILL.md),
[clang](../.agents/skills/clang/SKILL.md),
[pgo](../.agents/skills/pgo/SKILL.md),
[elf-inspection](../.agents/skills/elf-inspection/SKILL.md),
[binutils](../.agents/skills/binutils/SKILL.md),
[linkers-lto](../.agents/skills/linkers-lto/SKILL.md),
[dynamic-linking](../.agents/skills/dynamic-linking/SKILL.md),
[build-acceleration](../.agents/skills/build-acceleration/SKILL.md),
[static-analysis](../.agents/skills/static-analysis/SKILL.md),
[linux-perf](../.agents/skills/linux-perf/SKILL.md),
[flamegraphs](../.agents/skills/flamegraphs/SKILL.md),
[valgrind](../.agents/skills/valgrind/SKILL.md),
[heaptrack](../.agents/skills/heaptrack/SKILL.md),
[hardware-counters](../.agents/skills/hardware-counters/SKILL.md),
[cargo-workflows](../.agents/skills/cargo-workflows/SKILL.md)
