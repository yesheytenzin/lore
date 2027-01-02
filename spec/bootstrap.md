# 19 — Self-Hosting and Bootstrap Plan

Normative keywords follow RFC 2119. Self-hosting (writing the compiler in
Lang itself) is a later fixpoint milestone (`plan/03-language.md` §7,
`plan/08-roadmap.md` Phase 6). This file defines the bootstrap subset,
pipeline stages, equality gates, exclusions, and retirement criteria so the
plan is testable rather than aspirational.

Implementation status: a Lore-written stage0 frontend/checker/IR lowerer
(closed-subset lexer, parser, name resolver, static type checker, ownership/
borrow/linear/cleanup checker, bounded contract checker for `requires`/
`ensures`/`assert` with `contract_check` IR lowering, canonical AST JSON,
canonical token source, checked/typed AST JSON, lowered stack-IR JSON,
deterministic registered diagnostics `E0001`/`E0002`/`E0100`/`E0200`/
`E0201`/`E0301`–`E0305` and IR `R0004` trap semantics), a Lore-written
static x86-64 ELF64 backend (`bootstrap/src/backend_x64.lore`) for the
bounded scalar/string/struct/fixed-array/view/ownership/call/contract IR
subset plus bitwise/shift operators and `os_args_count`/`os_arg`/
`os_file_exists`/`os_file_size`/`os_file_read`/`encoding::byte_to_str`, and
two Lore-written stage1 artifact drivers exist under `bootstrap/` with the
pinned offline receipt gate `make bootstrap-check`. The backend emits
deterministic static ELF bytes directly (no `cc`/`as`/`ld` or process spawn),
uses a deterministic blob/chunk-backed table and text builder so the full
stage0/backend self-sources compile, rejects unsupported items/types/ops/
builtins with `E0200`, and the ELF corpus is structurally validated and
executed by an independent Python x86-64 emulator (including `R0001` bounds,
`R0008` read-only-view traps, bitwise/shift low-level opcodes, and lazy sparse
large-bss regions). The Lore-written stage0 frontend and backend are compiled
by the Lore pipeline from their full self-sources into real deterministic
static Linux x86-64 ELF stage1 compiler binaries; native stage1 execution
reproduces the pinned host stage0 artifacts for the full self-source/corpus/
stdlib set, and stage1_backend reproduces both stage1 compiler ELFs
byte-for-byte (stage2 == stage1 fixpoint, including the self-hosted stdlib
bundle). The stage1 artifact drivers run under the independent emulator with
an offline virtual file table for corpus and driver self-source artifacts,
and the compiled stage1 frontend is independently emulator-validated on a
tiny virtual source. Dual stdlib compilation is implemented for a documented
bootstrap-visible subset (`bootstrap/stdlib/encoding.lore`, compiled by host,
stage0 and stage1 with an emulated/native ELF self-test) while every full
`stdlib/*.lore` file outside the subset fails closed with deterministic
registered diagnostics and matching stage1 diagnostics. See `docs/bootstrap.md`
for exact subset/semantics (including fixed arrays, explicit local `move`,
`linear` locals, local `view`/`view mut` borrows, LIFO `defer` lowering,
bitwise/shift operators, `pub` visibility markers, and bounded pure function
contracts/`assert`), artifact/ELF-fixpoint, stage1/stage2 ELF-fixpoint and
VM-native parity evidence, and explicit gaps (lexical view loans rather than
NLL, no implicit non-Copy/partial moves, no `errdefer`/error propagation or
`drop`-decl checking, no `invariant`/`decreases`/loop/refinement contracts or
impure/generic contracts, no generics/traits, no heap reclamation/drop or
runtime `R0007` view descriptors in the ELF backend, and full stdlib
compilation outside the documented bootstrap-visible subset).
## §19.1 Bootstrap subset

- Stage1+ compiler sources MUST be written in the **bootstrap subset**: a
  deliberately small, fully specified part of Lang that the stage0 compiler
  can check/compile reliably and that has minimal runtime needs. The current
  stage0 subset is narrower than the target list below: it has explicit
  local moves/linear locals/local views/LIFO `defer` with ownership diagnostics
  `E0301`–`E0305` and bounded pure function `requires`/`ensures` clauses plus
  `assert` lowered to `contract_check`, but `errdefer`/error propagation, drop
  declarations, generics/traits, `match`/`for`/`loop`,
  `invariant`/`decreases`/loop/refinement/impure/generic contracts, views
  outside locals and implicit non-Copy moves remain rejected or unimplemented
  (see `docs/bootstrap.md`).
- The subset includes: explicit-typed functions/structs/enums/generics with
  static trait bounds, `Option`/`Result` with `?`/`??`, fixed arrays/views/
  `buf[T]`/`str`, `match` with exhaustiveness, loops with
  `break`/`continue`, `defer`/`errdefer`, linear resources for files/
  buffers, modules/imports/pub, contracts/refinement subset needed for
  compiler invariants, and `unchecked` only in audited low-level primitives
  (arena/ptr/ffi wrappers).
- The subset explicitly excludes (from bootstrap code, not necessarily from
  the full language): `provide`-heavy test capability magic beyond what
  self-tests need, optional/deferred stdlib (`net`, `http`, `sql`, `ui`), property-
  test generators inside the compiler build, and any syntax not frozen and
  tested in the main conformance suite. Bootstrap code MUST avoid reliance on
  implementation-defined layout beyond the documented layout engine
  (except through its own `core` wrappers).
- A machine-readable marker/allowlist documents the exact subset (spec +
  feature matrix rows `bootstrap.*`); adding a language feature to the
  bootstrap subset requires that feature to be accepted, conformance-tested,
  and stage0-compatible. Compiler sources are checked with a subset lint so
  drift is caught mechanically.

## §19.2 Stages

- **Stage0**: a trusted host implementation of the compiler (C reference
  implementation in `plan/04-compiler.md`, or pinned previous Lang release).
  Stage0 builds/checks the stage1 compiler from the bootstrap source tree
  using a pinned compiler version/target/toolchain, with deterministic flags
  documented in the bootstrap receipt. The current lane builds the
  Lore-written `stage0` frontend/checker/IR lowerer, the Lore-written static
  x86-64 ELF64 backend, and two Lore-written stage1 artifact drivers
  (canonical AST/IR and static ELF64 fixpoint/structural checks) compiled by
  that Lore pipeline and executed by the independent Python emulator. The
  full self-sources `bootstrap/src/stage0.lore` and
  `bootstrap/src/backend_x64.lore` are also compiled by the Lore pipeline to
  real static ELF stage1 compiler binaries; native stage1 execution matches
  the host stage0 artifacts and stage1_backend reproduces the stage1 ELFs
  byte-for-byte (`stage2 == stage1`), while `stage1_stage0` is additionally
  validated in the independent emulator on a tiny virtual source.
- **Stage1**: the Lang-written compiler compiled by stage0. Stage1 must run
  the full test suite used for compiler acceptance (unit/conformance/
  differential/verify gates as feasible), not just self-compile. Known
  stage0 bugs are documented; stage1 tests are the compatibility gate.
- **Stage2**: stage1 compiles the same compiler source → stage2 binary
  (and libraries). Stage2 is produced without any C-implementation
  involvement beyond the pinned runtime ABI/headers if shared; ideally
  stage2 links only `librt` and platform libc.
- **Stage3**: stage2 compiles the same source → stage3 binary. Stage3 is the
  fixpoint check binary; stage2 and stage3 MUST be byte-identical (or
  deterministic-content-identical under documented equivalent forms) for
  the fixpoint gate. Stage3 also compiles the stdlib and runs the same test
  suite producing identical results.
- Stage artifacts, compiler source tree hash, stage0 binary/version, runtime
  header hash, target triple, flags, and test results are recorded in
  receipts (JSON `schema_version: 1`) under the build/benchmark evidence
  rules (`plan/07-benchmarks.md` §2.5 style, deterministic metadata).

## §19.3 Fixpoint equality

- Fixpoint equality gate: `stage2 == stage3` byte-for-byte for binaries,
  object/IR outputs where applicable, and emitted diagnostics for the same
  inputs (modulo ignored build metadata explicitly zeroed). Any nondeterminism
  (timestamps, paths, hash-map iteration order, concurrency ordering) MUST be
  eliminated or canonicalized before this gate; nondeterminism is a bug
  (`§08.5`, `§12.7`).
- Equality also covers: compiler self-check output on the compiler source
  tree and stdlib, conformance outputs (stdout/stderr/exit/trap frames) run
  by stage2 and stage3 on the full test corpus, and generated C headers/IR
  inspection artifacts under deterministic flags. The current stage0 gate
  already applies this artifact-fixpoint rule to canonical AST JSON,
  canonical source, checked/typed AST JSON, and bootstrap IR JSON across the
  canonicalization chain, plus native build/default-run parity and byte-identical static ELF
  emission across the canonical IR chain for the bounded ELF corpus (with
  independent structural validation/emulation). Stage1 compiler artifacts are
  now emitted from the full self-sources by the Lore pipeline and checked with
  native execution parity against host stage0 and byte-identical
  stage1_backend(stage1_stage0_ir(source)) == stage1_compiler_elf(source)
  (`stage2 == stage1`) for both self-sources and the bootstrap-visible stdlib
  bundle; extending this to the complete production compiler outside the
  closed subset remains open.
- If a profile embeds unavoidable addresses (e.g. PIE/native code), the
  bootstrap gate uses the documented deterministic profile(s) (same as
  reproducibility tests in `plan/02-targets.md` §4 release-test) and compares
  normalized artifacts; the semantics/IR equality requirement is never
  relaxed. Reproducible build flags are pinned in the bootstrap recipe.
- Fixpoint failure blocks the self-hosting milestone release and opens a
  determinism bug with diff artifacts; CI stores stage receipts and diff
  summaries for triage.

## §19.4 Hosting and trusted base

- The stage0 host compiler/toolchain is pinned by version and content hash
  in `bootstrap/` metadata (lockfile-style). Stage0 is only used for the
  first build chain; the long-term supported path can start from a signed
  bootstrap binary release plus source verification and reproducible rebuild
  instructions (no trusting opaque releases without provenance).
- The shared runtime `librt` and C FFI boundary remain part of the trusted
  computing base (`plan/06-safety.md` §7) during and after bootstrap;
  bootstrap documentation lists exact TCB files/APIs and audited `unchecked`
  sites (`§13.6`). Bootstrapping does not silently expand TCB scope.
- No network access in bootstrap builds; package/dependency sources are
  vendored/pinned in-tree (stdlib + compiler sources), consistent with
  offline rules (`packages.md` §15.5).
- Cross-target bootstrap (x86-64 Linux and ARM64 Linux initially) uses the
  documented cross-emit/foreign-link rules (`plan/05-backends.md` §5); the
  fixpoint gate runs at minimum on the primary target and on all tier-1
  targets before a release claiming them.

## §19.5 Exclusions and staging work

- The self-hosted compiler initially needs not include: LLVM release backend
  generators if they remain external C/C++ toolchains behind the same
  verified IR (they are TCB-external lowering validated by tests); full LSP
  server beyond documented basic capabilities; optional stdlib modules;
  Lean/Coq verification tooling (separate phase). These exclusions are
  explicit in the milestone scope and listed in the bootstrap status doc.
- Bootstrap compiler sources MUST still preserve all safety guarantees:
  ownership/origin/linear checks are enforced on the compiler itself, its
  diagnostics are stable and tested, and its `unchecked` sites are audited.
  A self-hosted compiler that bypasses language safety or determinism is not
  acceptable even if it compiles itself.
- Once stage2==stage3, the C reference compiler enters maintenance mode for
  conformance authority/differential testing and may be retired per `§19.6`.

## §19.6 Retirement criteria for stage0/C implementation

- Stage0/C reference implementation can be retired from the build path when:
  1. stage2==stage3 fixpoint gate passes on all tier-1 targets and in CI
     reproducibly with recorded receipts;
  2. the self-hosted compiler passes the full acceptance test suite
     (spec-check, conformance/differential VM-native, fuzz/sanitizers smoke,
     verify/audit gates, stdlib doc tests, benchmark correctness/parity);
  3. bootstrap reproducibility has been verified by at least two independent
     rebuilds from the pinned source/toolchain with matching hashes;
  4. no in-tree build step depends on the retired implementation, and the
     reference interpreter remains available as an independent semantic
     oracle (`plan/06-safety.md` §6) or its retirement is separately justified
     and documented;
  5. trusted-core docs, waiver registry, and bootstrap instructions are
     updated and reviewed, with the signed bootstrap artifact provenance
     recorded.
- Retirement is a reviewed milestone with a rollback plan: the last known
  good stage0/pinned compiler artifact and exact recipe remain archived for
  recovery. The reference interpreter stays for conformance oracles longer
  than the C compiler if needed, since it is an independent check on the
  self-hosted implementation.
- Before retirement, every commit that changes compiler behavior keeps the
  C reference compiler in sync only as needed to validate the transition;
  after retirement, language changes follow the normal self-hosted
  bootstrapping update process (stage0 = previous pinned Lang compiler
  release; fixpoint re-verified on each release).

## §19.7 Bootstrap tests and gates

- `make bootstrap` (or documented equivalent) runs the full chain: stage0
  build of stage1 → stage1 self-test suite → stage2 → stage3 → fixpoint
  comparison → receipt generation, with deterministic flags and offline
  vendored inputs. Failure modes report stage and diff artifact paths. The
  current `make bootstrap-check` gate builds stage0 and `backend_x64` twice
  byte-identically, verifies artifact fixpoints, native build/default-run parity, ELF
  emission across the canonical IR chain, structural validation and
  independent emulator execution, exact trap/R0001/R0004/R0008 output, loud
  `E0200` rejection of malformed/unsupported IR, and runs the Lore-written
  stage1 artifact drivers under the independent emulator with an offline
  virtual file table, builds and natively runs self-hosted stage1 frontend/
  backend ELF compilers with stage1/stage2 byte-identical fixpoint checks,
  emulator-validates the stage1 frontend on a tiny virtual source, compiles
  the bootstrap-visible stdlib subset through host/stage0/stage1 with
  emulated ELF execution, and records deterministic fail-closed diagnostics
  with stage1 parity for every full `stdlib/*.lore` file outside the subset.
- The stage chain is exercised in CI on a bounded schedule/nightly (full
  LLVM/release variants may be lighter/fewer targets) and is a release gate
  before any self-hosted release. Timing/size metrics for self-hosted
  compiler builds are recorded as receipts for the compile-time budgets
  (`plan/02-targets.md`), without weakening correctness gates for speed.
- Bootstrap-specific diagnostics (e.g. subset violation, stage0 feature
  missing) are added to `diagnostics.md` with tests before emission; until
  registered, subset violations are reported through existing generic
  diagnostics or tool output, never unregistered codes (`§08.7`). The stage0
  ownership/cleanup checker uses only already-registered `E0301`–`E0305`
  codes with exact spans; `errdefer` and unsupported nested/control-flow defer
  shapes fail closed with `E0200` in the subset.
