# Lang

This repository contains the implementation of a new systems programming
language. The design and roadmap live in [`plan/`](plan/README.md), and release
notes are tracked in [`CHANGELOG.md`](CHANGELOG.md). Every
capability listed below is exercised by `make gate`; unimplemented slices are
documented honestly in the Status section.

## Layout

```
.
  Makefile                 build + all tests + gate targets
  spec/                    normative spec: 00-08 + concurrency, ffi, runtime,
                           contracts, modules, packages, tooling, stdlib,
                           bootstrap, diagnostics, features, budgets, version
  grammar/grammar.ebnf     draft grammar (60 productions, cap 110)
  src/
    main.c                 CLI dispatcher
    frontend/              lexer, arena AST, recursive-descent parser, minimal
                           type checker, diagnostics (human + JSON), module
                           loader/linker (imports, namespacing, E0340/E0341)
    driver/                incremental multi-file check: package/module graph,
                           import cycles/missing imports, store-backed cache
                           with body-vs-signature interface invalidation
    vm/                    tree-walking VM (`lang run`): functions/recursion,
                           scalars, loops, arrays, structs/enums/match, defer,
                           print builtins, traps R0001-R0004 (exit 101), contract checks
    check/                 ownership/origin/linearity checker: moves, borrows,
                           views/last-use liveness, linear consume, escapes,
                           uninitialized reads (E0301-E0306)
    ir/                    stack-machine IR lowering + verifier (E0000 checks)
                           + optimizer (-O1+: const fold/prop, DCE, block cleanup)
                           + structs/enums/match/strings lowering
    codegen/               deterministic C11 emitter
    build/                 native build pipeline via fork/execvp cc, atomic
                           install, --emit=ir|c
    verify/                contract/refinement verifier: obligations from
                           requires/ensures/where, interval + linear analysis,
                           proved/runtime-checked/unproved/failed/waived, JSON,
                           waiver files
    query/                 parallel query engine: memoization, content-hash
                           deps, red-green validation, early cutoff, cycle
                           detection, pthread worker pool, qe_eval_roots
    store/                 persistent content-addressed store: SHA-256 keys,
                           append log, atomic index/compaction, crash recovery,
                           flock, LRU budget eviction
    backend/               freestanding ELF64 x86-64 emitter (raw syscalls,
                           hello = 166 bytes, deterministic)
    tools/                 fmt (token-stream, idempotent), lint (W0101 with
                           suppressions), fix (unused-value, format, all),
                           doc (/// check + Markdown), audit (unchecked/extern/
                           raw-ptr/waiver scan)
    lsp/                   JSON-RPC 2.0 language server: lifecycle, full-sync
                           diagnostics (UTF-16), hover, definition, symbols
    pkg/                   package manager: manifest (TOML subset, semver),
                           path-dependency resolver, deterministic lang.lock
                           with tree SHA-256, vendor/verify, fetch --locked/
                           --offline, audit (forbidden keys E0345)
  tests/
    unit/                  query (9789 checks), frontend (293), store (2010),
                           driver (117), vm (88), ir (29), verify (95),
                           tools (144), pkg (289), ownership (109)
    frontend/ backend/ build/ lsp/ vm/ verify/ tools/ pkg/ ownership/
    conformance/           self-describing .lore tests (expect-error, expect-trap,
                           expect-lint, expect) + codes/ registry fixtures
    differential/          VM-vs-native parity harness and corpus
    fuzz/                  deterministic mutation fuzz smoke harness
  benchmarks/
    scale/gen.py           deterministic 1K..100M-LOC corpus generator
    harness/bbench.py      timing/RSS receipt harness
    harness/bench_gate.py  receipt evaluator vs spec/budgets.toml
    harness/test_bench_gate.py  19 unittest cases
    METHODOLOGY.md, README.md
  scripts/
    spec-check.py          spec/grammar/features/diagnostics/budgets lockstep
    run_conformance.py     runs conformance directives through the CLI
    release.sh / release.py deterministic release bundle + SBOM + signing
    check-tree-sitter.py   tree-sitter grammar/keyword validation
    gate.sh                definition-of-done gate (13 steps)
  docs/                    query-engine.md, store.md, backend-elf.md, build.md,
                           lsp.md, releases.md, scale.md, stdlib.md,
                           layout.md
  editors/tree-sitter-lang/ Tree-sitter grammar, queries, Neovim/VSCode
                           highlighting files, and validation metadata
  build/, .lang/           generated (git-ignored)
```

## Quick start

```sh
make                                # build build/lang + all unit test binaries
make unit                           # query/frontend/store/driver/vm/ir/verify/tools/pkg/ownership
make spec-check                     # spec/features/diagnostics/budgets lockstep
make conformance                    # tests/conformance via check/run/lint
make python-tests                   # bbench + bench_gate + LSP + release tests
make release-test                   # release tool self-test + unit tests
make build-tests                    # IR/C/native build integration tests
make elf-test                       # freestanding ELF backend test
make gate                           # full definition-of-done gate
```

CLI examples:

```sh
build/lang version --json
build/lang check tests/conformance/hello.lore --json
build/lang check <package-dir>                  # incremental multi-file check
build/lang own tests/ownership/err_use_after_move.lore
build/lang run tests/vm/hello.lore              # VM; traps exit 101
build/lang build tests/vm/fib.lore -o /tmp/fib  # IR verify -> C -> cc
build/lang build --emit=ir tests/vm/hello.lore
build/lang verify tests/verify/proved.lore --list
build/lang fmt --check tests/tools/formatted.lore
build/lang lint tests/conformance/lint_unused_value.lore --json
build/lang fix --write --rule unused-value file.lore
build/lang pkg tree tests/pkg/fixtures/basic/root --json
build/lang pkg lock tests/pkg/fixtures/basic/root
build/lang lsp --stdio
build/lang test tests/conformance
build/lang test --list tests/conformance/hello.lore
build/lang test --changed --engine=native tests/conformance/hello.lore
build/lang qe-demo --json
```

Generate a corpus and time a command:

```sh
python3 benchmarks/scale/gen.py --loc 1000000 --packages 20 --out /tmp/c1m
python3 benchmarks/harness/bbench.py time --runs 5 --json /tmp/receipt.json -- \
  build/lang check tests/conformance/hello.lore
python3 benchmarks/harness/bench_gate.py --help
```

## CI

GitHub Actions runs the definition-of-done gate and Python tooling
suites on every push and pull request (`.github/workflows/ci.yml`).

## Status

- [x] spec/budgets/features/diagnostics skeleton + expanded spec docs + `spec-check`
- [x] deterministic scale generator (1K..100M LOC profiles/topologies)
- [x] benchmark harness (bbench receipts, bench_gate evaluator, self-tests, methodology)
- [x] parallel query engine (pthread pool, early cutoff, cycle detection, ASan/UBSan/TSan clean)
- [x] persistent content-addressed store (crash-safe, corruption-recovering)
- [x] frontend: lexer/AST/parser/type checker, human + JSON diagnostics, `lang check`
- [x] incremental multi-file driver: package/module graph, store cache, interface invalidation
- [x] ownership/origin/linearity checker: E0301–E0306, `lang own`
- [x] VM interpreter (`lang run`): traps R0001–R0004, exit 101
- [x] IR + verifier + direct x86-64/ARM64 backends, copy-and-patch fast backend (549 templates, 4-reg cache), and LLVM release pipeline (`lang build`, `--backend=direct|arm64|fast|llvm`, `--target=x86_64|aarch64`, `--emit=ir|asm|obj|elf|pie`, `--min-size`, `--lto`, PGO/AutoFDO/BOLT, `lang link`)
- [x] contract/refinement verifier (`lang verify`): obligations + interval/linear analysis + waivers
- [x] tools: fmt, lint (W0101 + suppression), fix (`unused-value`, `format`, `all`)
- [x] package manager: manifest, lock, vendor, fetch, audit (`E0345`)
- [x] LSP server (diagnostics/hover/definition/symbols, incremental sync, lint warnings, workspace index, UTF-16)
- [x] conformance runner + fixtures (11 pass; E0000 internal covered by `tests/unit/test_ir.c`)
- [x] freestanding ELF64 x86-64 emitter: 166-byte hello, no libc, deterministic
- [x] native parser/sema support for `linear`/`copy`; ownership wired into `lang check` by default
- [x] IR optimizer (`-O1+`: const folding/prop/DCE/jump cleanup + copy propagation + `-O2`/`-O3` small-function inlining, stats/verified) + `--min-size` IR pass (CFG dead blocks, pure dead expressions, unused locals/types, globals/strings/ICF); structs/enums/match/strings in IR + direct/ARM64/fast/LLVM backends with deterministic `.debug_line`
- [x] in-language stdlib (`stdlib/`: prelude, core, math, text, collections, io, testing) imported as namespaced modules (`import std::math; math::gcd_i32(...)`) and tested on VM + native build
- [x] module linking in VM + build: recursive `std::*` and relative imports, cycle/missing diagnostics, reachable-function lowering
- [x] 35 reserved keywords; primitive type names (`i32`, `str`, ...) are prelude type identifiers; `as` casts and `unchecked "reason" { ... }` blocks run on VM + native build
- [x] `lang doc` (doc-comment check + Markdown), `lang audit` (unchecked/extern/raw-ptr/waiver scan), `lang test` (in-language tests on VM/native direct engine with `--engine`, reachability-based `--list`/`--changed` receipts and `--all`), `lang bench` (scale gate)
- [x] compile-scale gate (`benchmarks/scale/scale_gate.py`): cold/warm/leaf-edit check receipts, quick/standard/full modes
- [x] `make gate` running all of the above (16 steps)
- [x] release tooling (`scripts/release.sh`): deterministic source/binary tarballs, SPDX + CycloneDX SBOMs, provenance, `SHA256SUMS`, optional minisign/GPG signing, offline self-test; `SECURITY.md` + `docs/releases.md`
- [x] Tree-sitter grammar + editor highlighting (Neovim/VSCode), validated against the 35 reserved keywords
- [ ] Full runtime/memory benchmark corpus vs Rust/C (TPDE fast backend and LLVM LTO/PGO/AutoFDO/BOLT foundations implemented)
- [ ] 100M-LOC scale run on 64+ cores (script supports `--full`; not run in CI); concurrency/async runtime + TSan suite
- [x] `lang check` single-file import resolution/linking (`E0340`/`E0341`, imported modules checked)
- [x] `defer`/`errdefer` cleanup, labeled loops/labeled `break`/`continue`, `?`/`??` propagation, `From` conversions, deterministic `drop`, runtime contracts (`R0004`), and `needs`/`provide` effect checks in IR, VM, and native backends
- [x] Deterministic DWARF v4 `.debug_line`/`.debug_info`/`.debug_abbrev`/`.debug_str` and `.eh_frame` across native backends (including fast executables); static PIE and `--shared` shared-object output
- [x] Payload-binding and string-literal match patterns with nested destructuring and ownership/linearity checks across VM and native backends
- [x] Module privacy (`E0371`), `pub` interfaces, `self::`/`super::`, aliases, wildcards, and re-exports
- [x] Fast backend relocatable objects/GAS assembly (`--emit=obj|asm`), R-only/RW segment separation, liveness DSE, RAX/RDX cache, fused templates and benchmark receipts; ARM64 hardware scalar FP/SIMD f64 lowering
- [x] Direct per-function/constant ELF sections and `size_pass` compact `--min-size` executable layout
- [x] Optional shared `librt` linking for direct/ARM64/fast (`--runtime=shared`) with direct `lang_rt_*` calls, lock-free bounded channels, coalescing allocator, growable handle tables, dedicated timer thread, targeted cancellation wakeups, and worker growth
- [x] Generic/trait monomorphization and concurrency source syntax (`chan[T]`, spawn/scope, mutex/atomic/rwlock, Task[T]) across VM and native useful paths
- [x] AArch64 built-in linker (ET_REL, static EXEC/PIE, GOT/PLT, QEMU tests), built-in AArch64 shared-runtime linking (no external ld), and fast PIE/shared objects with callee-saved liveness allocator
- [x] Fixed-size array return types and nested array/field lvalue assignment across VM/IR/native backends; task return values + `stdlib/sync` + `stdlib/tasks`
- [x] `Box[T]` heap indirection for recursive aggregates, generic traits/associated types/generic impls/From, runtime ABI v6 reclamation API, AArch64 shared/dynamic/ICF linking, SSE2 vectorization, fast cross-block register pins
- [x] Dynamic executable/CRT/libc linking (`lang link --dynamic`, PT_INTERP/DT_NEEDED/PLT/GOT, system libc and CRT tests), cold `--min-size` layout, and proof-based check elision
- [x] LLVM ARM64 target builds (`--target=aarch64`, shared `librt_arm64.S`, freestanding clang/lld startup, QEMU tests)
- [x] Full aggregate DWARF type DIEs, lexical block ranges, richer CFI and `.eh_frame_hdr`
- [x] Built-in ELF linker CLI (`lang link`; archives, `--gc-sections`, `--icf`/`--min-size`, static PIE, `--shared` shared objects and `.so` inputs, detailed relocation diagnostics), ABI v6 `librt` concurrency/reclamation runtime (x86-64 implementation linked by LLVM backend plus AArch64 Linux implementation with 145-symbol parity validated under QEMU; heap/string reclamation stats+safe free, coalescing allocator, refcounted handles, guarded stacks, extended atomics/channels/rwlock/condvar/once, timed waits, cancellation wakeups, per-worker-queue work-stealing M:N task pool with pooled task stacks/TCBs, delayed tasks, timers, graceful shutdown, 65536-slot handles, pthread/TSan protocol harness), direct-vs-LLVM differential + reproducibility suites
- [x] runtime contract checks (`requires`/`ensures`/`invariant`/`decreases`) with `R0004` across VM/IR/direct/ARM64/fast/LLVM; effects `needs`/`provide` checking (`E0370`)
- [x] Payload-binding patterns (`Shape::Circle(r)`, `Option::Some(x)`, nested sub-patterns) and string literal patterns (escapes, deterministic byte equality) in grammar/parser/sema/ownership/IR/VM and direct/ARM64/fast/LLVM backends; immutable arm-scoped bindings with linearity checks; concrete Option/Result-shaped enums and prelude shims supported
- [x] Generic struct/enum/function monomorphization plus static traits/impls (methods, default methods, supertraits, coherence, generic bounds) across VM/IR/direct/ARM64/fast/LLVM
- [ ] Associated types/generic impls/orphan rules, FFI execution, package git/registry deps, LSP rename/semantic tokens, self-hosting subset (Phase 6)

## Non-negotiables (from `../plan/`)

- No safe-code UB; every defined runtime failure is a trapped `R####`.
- No claim without a committed receipt; `make gate` is the definition of done.
- Budgets are enforced in CI; feature/grammar/diagnostic/spec/test land together.
