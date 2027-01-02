# 17 — Command-Line Tooling, Formatter, Linter, Docs, LSP

Normative keywords follow RFC 2119. The CLI is a stable machine interface:
deterministic structured output (`schema_version: 1`), stable exit codes
(`0` success, `1` failure, `2` usage error, `101` runtime trap), and no
network access during check/build/run/test/verify/fmt/lint/doc/lsp/bench
(`08-errors.md` §08.2, `plan/04-compiler.md` §5).

## §17.1 Command surface

- `lang <command> [options] [paths...]`. Commands:
  `check`, `build`, `run`, `test`, `verify`, `fmt`, `lint`, `fix`, `doc`,
  `lsp`, `bench`, `pkg`, `audit`, `report`, `version`
  (`plan/04-compiler.md` §5, `plan/05-backends.md` §6).
- Implementation status: the current CLI additionally implements `own`,
  `link`, `qe-demo`, and `help`. Implemented options are those shown by
  `lang --help` and documented in `docs/build.md`; normative flags below not
  yet present in the CLI (for example `--release`, `--out-dir`,
  `--max-errors`, `--deny-warnings`, `--no-store`, `--threads`, `--profile`,
  `--color`, `--emit=c`, and remote package registry
  authenticate/publish transport) remain planned and MUST NOT be assumed by
  scripts until implemented. Local package `pkg add/remove/update/publish`
  are implemented as documented in `packages.md` §15. `lang test --seed N` is
  implemented. The C backend and `--emit=c` are removed;
  `--emit=c-header` is implemented for deterministic FFI C headers.
  `--jobs N` (1..1024, default 1) is implemented for `check` and `build`
  frontend module parse/check workers; worker count never changes
  diagnostics, JSON, or emitted bytes.
- Default target selection: with no path, the current package/file per
  discovery rules; explicit paths may be files, directories, or packages.
  Missing/ambiguous target is a usage error (`2`) or diagnostic (`1` as
  appropriate) documented per command; conflicts (e.g. `--release` with
  `--min-size`) are usage errors (`2`).
- All commands accept `--json` where structured output is defined (`check`,
  `build`, `run`, `test`, `verify`, `lint`, `fix`, `doc --json`, `bench`,
  `report`, `pkg`, `audit`, `version`); human output goes to stderr,
  structured output to stdout. `--quiet`/`--verbose`/color control never
  alter machine JSON.
- Shared engine: commands share the query engine/store and source-file query
  graph (`source-v1`) and respect `--store DIR`/`LANG_STORE`, `--no-store`,
  `--threads N`, `--target`, `--profile` flags as documented; store/cache is
  an optimization only and `--no-store`/`--no-cache` must produce identical
  semantics (`§12.7`). `check` and `build` implement `--no-cache`, disabling
  persistent cache reads/writes (no store directory is created and
  `check --json` reports `files_cached: 0`) with identical diagnostics and
  output bytes. `lint`/`fix` route source imports through the shared graph
  across fix passes; LSP binds the same graph on foreground and background
  diagnostic threads with per-document revision generations.
- Commands MUST NOT modify source files except explicit mutating commands
  (`fmt` without `--check`, `fix`, `pkg add/remove/update/fetch/vendor`).
  `check`/`verify` are strictly read-only on sources.

## §17.2 Command semantics

- `lang check [paths]`: parse/resolve/typecheck/ownership/effects/contracts
  only (no codegen); exit `0` if no errors, `1` on diagnostics/limit errors.
  Supports `--max-errors N`, `--deny-warnings`, `--json`.
- `lang build [paths]`: build dev profile default (direct x86-64/AArch64);
  `--release` selects LLVM tier (planned; currently use `--backend=llvm -O1..-O3`;
  requires toolchain and errors if missing); `--min-size` selects freestanding
  size profile and reports size breakdown; `--emit=ir|ir-json|asm|obj|elf|pie|shared|c-header`
  writes deterministic inspection output (the C `--emit=c` form was removed);
  build-cache-enabled builds, standalone emit outputs, multi-input final-link
  results, and LLVM pipeline executable/object/assembly/IR/shared artifacts
  use the deterministic content-addressed cache (`--cache-dir`/`--no-cache`/
  `--cache-report`; `docs/build.md`) keyed by complete module/input graphs,
  options, compiler version/executable SHA-256, profiles, sysroot, linker,
  and toolchain
  fingerprints, with digest verification, atomic writes, stale/corrupt
  recovery, and byte-identical `--no-cache` output; `--emit=c-header` emits
  deterministic FFI C headers from `extern "C"` and `@repr(c)` declarations;
  `--backend=riscv64` selects the bounded direct RV64I backend and supports
  `--emit=asm|obj|elf`, freestanding executable builds, matching
  `--target=riscv64[‑linux‑gnu]` selection, and linking extra object/archive
  inputs through the built-in RISC-V ELF linker, while rejecting
  `--emit=pie|shared`, `--runtime=shared`, and mismatched `--target=...` with
  explicit exit-2 diagnostics; unsupported IR constructs in that subset fail
  with registered `E0000` diagnostics (`§17.10`);
  `--backend=lean-x64` selects the bounded verified Lean x86-64 backend and
  supports executable output plus backend-independent `--emit=ir|ir-json`,
  requiring the pinned Lean 4.10.0 toolchain only for this backend and failing
  closed with exit 1 (script exit 3 for unsupported subset features), no
  fallback, and no `cc`/`as`/`ld` invocation; `--backend=auto` selects the same
  verified path for supported programs and permits native fallback only with
  explicit `--fallback=native|direct|fast` (`none` default; `§17.11`);
  `--ir-profile=PATH` feeds a strict deterministic `lore-ir-profile v1`
  entry/block/edge/call profile (`docs/optimizer.md`) with `-O1`..`-O3`
  (legacy entry/block-only v1 profiles are accepted; failures including
  malformed records, duplicate keys, non-CFG edges and unknown call targets are
  `E0372`; `-O0` rejects it) and applies hot/cold block layout plus stable
  function reordering; `--profile-out=PATH` instruments executable builds to
  collect entry/block, conditional branch target/fallthrough edge and direct
  call counters and write canonical `lore-ir-profile v1` text on normal return
  from `main` (direct/fast/ARM64/LLVM; rejected with exit 2 for `riscv64`,
  `--emit`, multiple inputs or combined `--ir-profile`); `lang profile merge
  [-o PATH] PROFILE...` (also `--out PATH`/`--out=PATH`) deterministically sums
  and sorts entry/block/edge/call counts, failing malformed/duplicate/unknown/
  overflow/unreadable inputs with `E0372`; output location is `-o PATH` (with
  `--out-dir` planned).
- Optimization/codegen contract: `-O0` is a no-op optimizer path, `-O1`
  performs verified cleanup/proof-check elision, and `-O2`/`-O3` add
  deterministic inlining, SSA-CFG/global CSE, loop transforms, multiply-derived
  chain affine strength reduction and tail-call lowering; every pass is
  verifier-bracketed and fails closed on malformed IR/allocation failure.
  Independently of the optimizer, native backend tail-call lowering emits
  frame-teardown tail jumps for verified direct `CALL`+`RET` sites whose
  scalar register-only signatures fit the target ABI (direct/fast x86-64 and
  AArch64, direct RV64I, LLVM `musttail` with exact matching non-extern
  signature); aggregate/variadic/extern-aggregate/stack-argument/defer/
  non-tail sites stay ordinary calls or fail closed with `E0000` where the
  target does not support the construct. Native tail lowering preserves
  argument evaluation, checks, stdout, exit status and registered trap codes;
  eliminated frames are not shown in trap backtraces. Deterministic receipts
  include backend `tail_calls_native` counters plus `affine_derived_chains`
  and shared range-proof flags documented in `docs/optimizer.md`.
- `lang run [file]`: build (dev or flags selected like `build`, `--release`
  allowed) and execute; program exit code is propagated (`101` for traps),
  program stdout/stderr passed through, compiler output on stderr.
- `lang test [paths]`: discover and run tests using the query engine's
  reachability selection (`plan/04-compiler.md` §2.4); supports directed/
  sharded runs (`--filter`, `--seed`, `--native`, `--json`), test directives
  per `08-errors.md`; exit `0` all pass, `1` test failure, `101` trap.
  `--seed N` accepts only unsigned decimal `u64` values (default `1`; malformed
  values are usage error `2`); the seed is part of test cache digests and
  exposed to tests as `LANG_TEST_SEED`. In-language test JSON receipts include
  `mode`, `seed`, `selected`, `changed`, `passed`, `failed`, `skipped`,
  `cached`, per-test `results` (`file`, `name`, `status`, `exit`, `line`,
  `column`, `end_line`, `end_column`, `message`, `trap`, `stdout`, `digest`,
  `changed`) and a `failures` array with the same location/message fields;
  `--list --json` reports `seed`/`selected`/`changed` plus each test's digest,
  span, and changed flag. VM and native assertion failures carry expected/
  actual/diff diagnostics and non-zero source spans.
- `lang verify [paths]`: obligation extraction/discharge, `--list`,
  `--json`, `--waivers FILE` (policy/module selection and `--no-cache` are
  planned); behavior in `contracts.md` §13.8. `lang audit`: read-only report
  of `unchecked` blocks, raw pointers, `extern "C"`/`extern "lang"`, FFI
  `@repr(c)`, inline asm, waivers, and discovered stdlib/runtime APIs;
  `--json`, `--config`, `--waivers FILE`, and `--inventory FILE` are
  implemented; duplicate/blanket/unknown/stale/unbound waivers and inventory
  gaps fail with `E0346` (exit `1`, malformed registry exit `2`; `§13.6`).
- `lang fmt [paths]`: canonical formatter (§17.6); `--check` reports
  unformatted files without writing (exit `1` if any differ); idempotent.
  `lang lint`: runs registered lints (`W####`) with structured fixes;
  `--deny-warnings`/config controls exit behavior. Implemented rules:
  `W0101` unused value, `W0102` unused local, `W0103` unused parameter,
  `W0104` unreachable statement, `W0105` unused explicit alias/wildcard import,
  `W0106` redundant cast (semantic type equality; fix deletes the `as T`
  suffix), `W0107` self-assignment (`x = x;`, fix removes the statement), and
  `W0200` use of `@deprecated` declaration (including imported declarations). Cross-module deprecation/import analysis uses the shared
  loader and semantic pass (`lang_program_load_source_overlays` +
  `lang_check_module`); imported LSP buffers are consulted as in-memory
  overlays rather than disk files, and loader content hashes provide
  deterministic graph/input invalidation.
- `lang fix [paths]`: applies lint/codemod fixes deterministically, supports
  `--write`/`--apply` (alias) / `--check` (dry-run) and conflict detection;
  round-trips must converge and preserve semantics (`§17.7`). Implemented
  rules: `unused-value` (`W0101`), `unused-local` (`W0102` pure/no-initializer
  declarations only), `unreachable` (`W0104`), `unused-import` (`W0105` unused
  explicit alias/wildcard import removal), `redundant-cast` (`W0106` suffix
  deletion), `self-assignment` (`W0107` statement removal),
  `deprecated`/`migration` (`W0200` reference rewrite to the
  replacement named by `@deprecated(NAME)`, including imported
  declarations/replacements), `lint` (all structured lint fixes, iterated to a
  fixed point), `whitespace`/`format`, and `all` (lint fixes then format).
  `lang doc [paths]`: doc generation (`--check`, `--json`, `--out DIR`) and
  doc example tests (`--test`, `§17.8`); no network.
- `lang lsp`: language server over stdio/JSON-RPC (§17.9). `lang bench`:
  benchmark harness/runner integration (`plan/07-benchmarks.md`); receipts
  JSON `schema_version: 1`. `lang pkg`: manifest/lock/vendor/registry
  operations (`packages.md` §15), explicit network only for fetch/update/
  publish-style subcommands.
- `lang version`: prints compiler/build version, spec/version info, target
  defaults, and store format; `--json` includes `schema_version: 1` and
  version fields; no work besides reporting.
- `lang report <proof-status|safety-status|compile-speed|performance>
  [--json] [--from PATH] [--waivers PATH]`: read-only summary of deterministic
  artifacts (`build/proof-audit.json`, `lang audit --json` output at
  `build/safety-audit.json` with optional waiver map, compile-bench
  receipt/status, runtime-bench receipt/status). Output is `schema_version: 1`
  with `kind`, `ok`, source paths and SHA-256 digests, summary, and
  diagnostics; no timestamps are added. Missing/malformed artifacts fail with
  registered diagnostics `E0350`/`E0351` and exit `2`; a valid artifact that
  reports failure produces `ok: false` and exit `1` (runtime benchmark budget
  failures are not reported as success). `--help` is snapshot-tested.

## §17.3 Common flags and targets

- Profile/target: `--release`, `--min-size`, `--target=<triple>`,
  `--sysroot DIR`, `--emit=<kind>`, `--out-dir DIR`, `--profile NAME`;
  supported `--target` targets are Linux ELF x86-64, AArch64 and RISC-V 64
  (`--target` accepts the short names and Linux ELF triples; macOS/Darwin and
  Windows triples are rejected with an explicit unsupported-target exit-2
  diagnostic, and mismatched target/backend combinations fail loudly).
  `--target=riscv64`/`riscv64-linux-gnu` selects the direct RV64I backend for
  `lang build`, and `lang link --target=riscv64...` links `EM_RISCV` objects
  with the built-in linker (`§17.10.1`).  Profile selection
  follows `plan/05-backends.md` §6 (dev default; missing release/size
  toolchain is exit `1`; conflicting flags exit `2`).
- Build/config overrides for tests/benchmarks: `--threads N`, `--store DIR`,
  `--no-store`, `--max-errors N`, `--deny-warnings`, `--json`,
  `--color=auto|always|never`. Environment variables are documented,
  minimal, and never required for semantics; any env affecting output joins
  cache keys.
- Deterministic tool resolution: external LLVM/linker/C compiler paths
  discovered via documented rules and recorded in build receipts; missing
  toolchain gives actionable error and exit `1`, never silent fallback to a
  different profile.
- All flags with values validate syntax/types; unknown flags/commands are
  usage errors (`2`) with usage text on stderr and no source side effects.
  `--json` on usage error emits a minimal JSON error if stdout contract is
  requested (per `§08.4`).

## §17.4 Formatter contract

- `lang fmt` preserves semantics and comments, parses via the same CST/parser
  with trivia attached, and is **idempotent**: `fmt(fmt(x)) == fmt(x)` tested
  across the conformance corpus. Formatting never changes token meaning,
  evaluation order, or source spans in a way that changes diagnostics
  semantics (re-check after format).
- Deterministic style: fixed indentation (spaces, width configured), LF line
  endings, canonical spacing/punctuation, preserved blank-line policy
  documented and tested, trailing newline; configuration is a small strict
  schema (width, maybe indent) with no arbitrary code. Default style is
  documented in tooling reference and golden tests.
- Comment preservation: line/block/doc comments stay attached to the same
  syntactic element; formatting does not drop, duplicate, or reorder
  comments; `fmt --check` reports diffs deterministically with spans.
- `fmt` refuses to rewrite files with syntax errors (or leaves them
  unchanged with diagnostics, exit `1`), preserves CRLF/encoding policy per
  `§01.1` and warning on non-normalized input as configured; writes are
  atomic per file to avoid partial output.
- Format-on-save/LSP formatting uses the same API and output; CI can enforce
  `fmt --check` as a gate without needing a separate implementation.

## §17.5 Linter contract

- Lints are registered `W####` diagnostics (`diagnostics.md`) with stable
  code, message golden, span, and optional structured fix (edits with byte
  ranges replacement text, conflict/label metadata). Lints must be
  deterministic, side-effect-free, and bounded (no unbounded traversal; run
  on parsed/checked AST per query).
- Suppression: `W0199` suppression directive with reason (inline/attribute
  form frozen with lint feature); suppressed diagnostics are counted and
  available in JSON/report, never silently hide errors (errors are never
  suppressible this way).
- Baseline severity: `W0101` unused value in non-void context, `W0102` unused
  local, `W0103` unused parameter, `W0104` unreachable statement, `W0105`
  unused explicit alias/wildcard import, `W0106` redundant cast resolved by
  semantic analysis, `W0107` self-assignment, and `W0200` deprecated
  declaration (`diagnostics.md`). `--deny-warnings` promotes
  warnings to failure exit `1`; lint config is strict/documented and does not
  allow loading arbitrary code. `W0102`/`W0103` ignore names starting with
  `_`; suppression directives name exact codes (or `*`/`all`) and suppress
  only those codes on lines L and L+1.
- Structured fixes are shared with `fix` and LSP quick-fixes: applying a fix
  must parse/typecheck cleanly in isolation or be marked suggested/safe vs
  interactive accordingly; all suggested fixes are tested for convergence
  (`fix(fix(x)) == fix(x)`). Each lint JSON diagnostic carries an optional
  `fix` object (`label` plus `edits` with byte `start`/`end` and JSON-escaped
  `replacement` text). `W0102` only offers a fix when the initializer is
  absent or side-effect-free; `W0105` only warns on non-`pub` explicit `as`
  alias or wildcard imports and offers whole-statement removal when no alias
  binding or wildcard-imported item/namespace is referenced; `W0106` only
  fires when resolved operand and target types are structurally equal and its
  edit deletes only the suffix so source parentheses/order are preserved;
  `W0107` offers whole-statement removal for `x = x;` expression statements;
  `W0200` only offers a rewrite when the `@deprecated(NAME)` replacement
  resolves in the reference scope across same-module/imported bindings.
  Overlay-aware analysis uses supplied source bytes (first matching overlay
  wins) for the root and every imported module; module content hashes are
  deterministic over those bytes so invalidation never depends on mtime or
  hash iteration order. `lang fix` detects overlapping/conflicting edits and
  fails loudly; `lang lint --json` reports suppressed counts as
  `"suppressed": N` when non-zero.
- `lang lint`/LSP diagnostics ordering and dedup follow `§08.5`
  (span/code ordering); no lint may depend on hash iteration order or timing.

## §17.6 Documentation tooling

- `///` doc comments attach to declarations (lexer keeps trivia; doc tooling
  reads before formatting strips nothing) and support Markdown text plus
  fenced runnable Lang examples. Doc comments on `pub` items are required by
  lint only when enabled (not default error) and recorded in docs output.
- `lang doc` generates deterministic HTML/text/JSON (schema versioned)
  documentation from module public interfaces; output has no timestamps/host
  paths and sorted stable ordering. Missing/broken doc references produce
  warnings/diagnostics with spans.
- Doc examples are executable and tested by `lang test --doc` (or `doc
  --test`): each example compiles/runs with expected output assertions
  (`// expect:` directives per `08-errors.md`), offline and deterministic.
  Failing doc example is a test failure (`1`).
- Doc links to spec sections/other modules resolve deterministically and are
  checked for broken targets and `#heading` anchors (GitHub-style slugs with
  duplicate `-N` suffixes and percent-decoded fragments, same-file or linked
  Markdown file) in CI (`E0352`/`E0354`; `plan/03-language.md` §8 docs in same
  change as feature).

## §17.7 LSP contract

Implementation status: `lang lsp --stdio` implements lifecycle, incremental
sync and UTF-16 positions, diagnostics with lint warnings, hover, definition,
references, rename/prepareRename, context-aware completion/resolve, signature
help, semantic tokens (full/delta/range), document/workspace symbols, code
actions, formatting, workspace indexing with cross-request parse/summary
caching and deterministic invalidation, tracing/config, and asynchronous
in-flight cancellation with interactive-over-background prioritization
(`docs/lsp.md`).

- `lang lsp` speaks JSON-RPC/LSP over stdio and reuses the shared frontend
  loader (with open-buffer overlays), lint engine, and path+content-hash
  session/disk summary cache (`plan/04-compiler.md` §2.4). Capabilities at
  minimum: publishDiagnostics, hover, definition, references, completion,
  document symbols, workspace symbols, formatting, code actions (structured
  fixes), and cancellation/priority for interactive queries. Parse/summary
  caches are keyed by canonical path + SHA-256 content hash, invalidated by
  `didOpen`/`didChange`/`didClose` and observed disk edits/deletes/renames,
  optionally persisted per workspace/`LANG_LSP_CACHE` with atomic checksummed
  entries; corrupt cache entries log loudly to stderr, are removed, and are
  recomputed with deterministic protocol output.
- Positions/encodings follow LSP UTF-16 code units for protocol fields,
  converting from byte/line/column spans deterministically; multi-byte/
  invalid UTF-8 boundary handling is tested. Foreground messages execute FIFO
  on a session worker while diagnostics run as background snapshot jobs;
  interactive requests take priority and `$/cancelRequest` cancels queued or
  in-flight requests at checkpoints, suppressing cancelled responses. LSP
  never blocks interactive requests behind long batch work.
- Diagnostics pushed to the editor are identical to `check --json` codes/
  spans/messages for the same document state (including cross-module
  resolution through the loader with all open documents as overlays);
  stale/superseded diagnostics and closed-document snapshots are cancelled or
  dropped on edit/close, never shown as current. Document state is in-memory
  overlay, never written to disk; background diagnostic jobs snapshot all open
  documents so imported-module checking/lint sees the same overlays and
  content generation as foreground requests.
- Code actions from `W####` fixes and `lang fix` share the same edit data and
  conflict rules; applying a code action respects editor ranges and revalidates
  before applying. Formatting uses `lang fmt` canonical style.
- Server is crash-safe and total over malformed client messages: invalid
  JSON-RPC requests return standard errors, not panics; logs (including cache
  corruption/recovery messages) go to stderr and never corrupt protocol
  stdout, and no unsolicited protocol output is emitted while idle. Cancellation
  checkpoints exist in workspace indexing, formatting token/item loops,
  lexer/parser item loops, lint traversal, and type-based feature loops;
  `sema` type checking remains a single boundary call. Background diagnostic
  snapshots inherit cancellation and the shared source query graph; document
  revision generations drop stale background results, and cache/store budgets
  evict `.summary` files/store records without changing deterministic output.

## §17.8 Bench, audit, package, and version tooling

- `lang bench`: runs benchmark targets with the pinned harness rules
  (`plan/07-benchmarks.md`): parity check before timing, deterministic seeds,
  receipts JSON `schema_version: 1` with command/versions/host/runs/medians/
  parity fields, median/stddev, and no network. Fails overhead budgets only
  via explicit gates, not hidden heuristics.
- `lang audit`: lists every `unchecked` block/impl, raw pointer, `extern
  "C"`/`extern "lang"`, `@repr(c)`, inline asm, waiver, and discovered
  stdlib/runtime API with deterministic site IDs, file/span/detail/
  justification status; `--json` schema versioned; `--waivers FILE` binds a
  strict waiver registry and `--inventory FILE` enforces the machine-readable
  stdlib/runtime safety inventory; exit `1` when unjustified entries exist or
  required policy/waiver/inventory binding is unmet (`§13.6`), exit `2` on
  malformed inputs. Never mutates sources; report paths deterministic.
- `lang pkg` subcommands: implemented `tree`, `lock`, `fetch`, `vendor`,
  `audit`, `add` (path/git/subpath and registry `name@version`/`--version`),
  `remove`, `update`, and local `publish` (with workspace member discovery,
  single workspace-root lock/cache/vendor, optional Ed25519 index signing via
  `--key PEM`, `--symlink-policy reject|follow`, and opt-in bounded HTTP
  registry fetch for explicit network commands; HTTPS/TLS and remote registry
  auth/publish remain fail-loud unsupported/planned). Mutating commands write
  manifest/lock/vendor/registry metadata atomically and deterministically
  (`packages.md` §15). Lockfile/manifest output formatting is canonical and
  stable.
- `lang version --json`: includes compiler version/build id, spec/version
  schema, store format version, supported targets, and default profile;
  stable field names, no host-specific nondeterminism except documented host
  tuple fields.

## §17.9 Determinism and CI integration

- Tool outputs (diagnostics JSON, formatted files, lint fixes, doc output,
  benchmarks receipts metadata, audit/verify reports) MUST be deterministic
  for identical inputs/compiler/flags (`§08.5`). `--json` documents every
  object with `schema_version: 1`; schema additions are additive within v1.
- Exit codes are uniform across commands per `§08.2`; tests assert exact
  exit codes and stdout/stderr separation for success, compile error, usage
  error, test failure, and trap.
- `make gate` runs spec-check, formatter check, lint, doc tests, conformance/
  differential/fuzz/sanitizer/verify/bench gates (`plan/06-safety.md` §8,
  `plan/02-targets.md` §4); tooling changes must keep all gate commands
  offline and bounded.
- No command may hang on hostile/oversized input: all file/JSON/doc/package
  parsing respects limits and emits diagnostics (`§08.6`). Tooling output
  limits (max errors, bounded fixes/diagnostics) are enforced consistently
  across CLI and LSP.

## §17.10 RISC-V 64 direct backend selection

- `lang build --backend=riscv64 [--emit=asm|obj|elf] ...` selects the direct
  in-process RV64I backend (`src/backend/riscv64*.{h,c}`). It emits
  deterministic ELF64 `EM_RISCV` objects/executables and a GAS-style RV64I
  listing with no external assembler, linker, libc, or CRT; executable entry
  `_start` calls the runtime string initializer, global initializer when
  present, and `main`, then `exit_group(2)`.
- The accepted source/IR subset covers scalar `bool`/`i32`/`u32`/`i64`/
  `u64`/`f64` values, checked arithmetic and casts, comparisons, control flow,
  user/extern calls with arbitrary argument counts, globals, string literals
  with length/byte/equality/ordering/concatenation helpers, print/assert/
  contract/exit builtins, raw Linux `write`/`exit_group`/`mmap` syscalls,
  arrays, structs, enums/match, Box cells, raw pointers, borrowed views, and
  extern `"C"` scalar/`bool`/`str`/`f64` calls. Other OS builtins and extern
  aggregate ABI shapes fail closed with `E0000` diagnostics naming the
  backend, function, and instruction.
- `--backend=riscv64` rejects `--emit=pie|shared` with exit-2 diagnostics while
  `--runtime=shared` links `librt_riscv64.S` and the adapter object through
  the built-in linker; matching `--target=riscv64`/`riscv64-linux-gnu` selects
  this backend and links extra object/archive inputs through the built-in
  linker (`§17.10.1`). `--emit=ir`/`ir-json` remain backend-independent. The
  LLVM pipeline accepts `--target=riscv64` for object/assembly/IR emission
  (RV64I without compressed instructions) and fails closed for executable or
  shared output.
- Verification lives in `tests/backend/test_riscv64_direct.py`: strict C
  harness build, ELF/object/section/symbol/relocation/`readelf`/`llvm-objdump`
  checks, determinism, E0000 rejection paths, and execution on an independent
  Python RV64I+RV64D ELF loader/emulator with stdout/exit/stderr parity
  against expected results and the VM (including aggregates/views/f64/>8
  args/string concat). `tests/runtime/test_librt_riscv64.py` and
  `tests/runtime/test_shared_runtime.py` verify the RISC-V runtime and
  inline/shared parity. The Lean `RiscvElf` emitter remains a distinct
  bounded artifact and is not claimed as a refinement of this production
  backend; full-language refinement proofs and unconditional QEMU receipts
  remain tracked in `task.md` (BE-20/BE-21).

## §17.10.1 RISC-V 64 ELF linker and target support

- `lang link --target=riscv64` and `--target=riscv64-linux-gnu` link
  homogeneous ELF64 `ET_REL` `EM_RISCV` objects and ordinary/thin `ar`
  archives into deterministic static `ET_EXEC`, static PIE `ET_DYN`, shared
  `ET_DYN`, dynamic `ET_EXEC`/dynamic PIE, and merged relocatable `ET_REL`
  outputs. The built-in linker performs strict machine checking (mismatched
  or mixed x86-64/AArch64/RISC-V inputs fail with structured diagnostics),
  emits W^X `PT_LOAD` segments, and supports the common RV64I relocations:
  `R_RISCV_NONE`, `32`, `64`, `BRANCH`, `JAL`, `CALL`, `CALL_PLT`,
  `GOT_HI20`, `PCREL_HI20`, `PCREL_LO12_I`, `PCREL_LO12_S`, `HI20`,
  `LO12_I`, `LO12_S`, `ADD8/16/32/64`, `SUB8/16/32/64`, `32_PCREL`,
  `PLT32`, `RELAX` (no-op; no linker relaxation) and `ALIGN` (no-op), plus
  TLS Variant I local-exec (`R_RISCV_TPREL_HI20`/`LO12_I`/`LO12_S`/`ADD`/
  `I`/`S`), initial-exec (`R_RISCV_TLS_GOT_HI20` + paired `PCREL_LO12_I/S`),
  and general/local-dynamic (`R_RISCV_TLS_GD_HI20` + paired `PCREL_LO12_I/S`)
  with `.tdata`/`.tbss` merge and `PT_TLS`. RISC-V `tp` points at the TLS
  block base (Variant I, `TPREL = S + A`).
  `PCREL_LO12_I/S` resolves its paired `PCREL_HI20`/`GOT_HI20`/
  `TLS_GOT_HI20`/`TLS_GD_HI20` at the labeled AUIPC; missing pairs, malformed
  instruction shapes, unsupported relocation types (for example
  `R_RISCV_TLSDESC_*`, RVC, GP-relative, ULEB128, `IRELATIVE` or unknown
  types), out-of-range branches, and absolute/PIE conflicts fail closed with
  structured diagnostics. TLSDESC specifically reports an explicit
  `RISC-V TLSDESC TLS model is not supported` error.
- Shared/dynamic output emits RISC-V dynamic tables (`.dynsym`/`.dynstr`/
  `.hash`/`.gnu.hash`/`.rela.dyn`/`.rela.plt`/`.got`/`.got.plt`/
  `.dynamic`), `R_RISCV_RELATIVE` for local GOT/data targets, `R_RISCV_64`
  for dynamic absolute references, `R_RISCV_JUMP_SLOT` plus 16-byte
  AUIPC/LD/JALR PLT stubs for `CALL_PLT`, eager `BIND_NOW` binding, and
  dynamic TLS relocations `R_RISCV_TLS_DTPMOD64`, `R_RISCV_TLS_DTPREL64`,
  and `R_RISCV_TLS_TPREL64` (with `DF_STATIC_TLS` for TLSIE). Local-exec
  relocations in `--shared`, `--lazy`, RISC-V TLSDESC, and `--emit=pie|shared`
  from the direct `--backend=riscv64` encoder remain unsupported and fail
  closed; `--runtime=shared` links the RISC-V ABI v6 runtime
  (`librt_riscv64.S`) through the built-in static linker. Relocatable output
  preserves RISC-V sections, symbols, and `.rela.*` records (including TLS and
  `RELAX`/`ALIGN`) for a later link.
- `lang build --target=riscv64...` selects the direct RV64I backend;
  `lang build --backend=riscv64 [--target=riscv64...] --emit=obj` objects link
  through `lang link --target=riscv64...` or `lang build` multi-input linking.
  `lang build --backend=llvm --target=riscv64...` supports
  `--emit=obj|asm|ir` with `--target=riscv64-linux-gnu -march=rv64i -mabi=lp64`
  and fails closed for executable/shared output (RISC-V runtime uses non-PIC
  absolute data relocations and no dynamic-loader execution receipt exists).
- Verification lives in `tests/build/test_riscv64_link.py` (strict linker
  harness build, handcrafted relocations across static/PIE/shared/relocatable
  outputs, independent RV64I ELF emulator execution including TLSLE/TLSIE/
  TLSGD static+PIE, relocatable TLS round-trip, shared TLS dynamic-table
  readelf/llvm-readelf checks, fail-closed TLSDESC/shared-LE/non-TLS/
  malformed diagnostics, determinism, machine-mismatch and unsupported/
  overflow relocation failures, direct backend object linking including a
  linked aggregate/f64/Box/view program, and CLI/LLVM target selection) plus
  `tests/backend/test_riscv64_direct.py`, `tests/runtime/test_librt_riscv64.py`
  and `tests/runtime/test_shared_runtime.py`.
  Machine-checked refinement of the C linker/backend remains pending
  (VER-16/BE-20/BE-22).

## §17.11 Verified Lean x86-64 backend selection

- `lang build --backend=lean-x64 <file> -o ELF` emits real compiler `lore-ir`
  JSON through the normal frontend/IR pipeline and invokes the verified Lean
  backend (`proofs/lean/RealBackendX64.lean`) through
  `scripts/lean-x64-backend.py`, producing a deterministic static Linux
  x86-64 ELF64 executable with no external `cc`, `as`, `ld`, LLVM, libc, or
  CRT.  `python3 scripts/lean-x64-backend.py <source.lore> -o ELF` (or
  `--ir-json FILE`, `--source FILE`) exposes the same path directly.
  `--backend=auto` selects this verified path for supported programs and fails
  closed on unsupported IR; native fallback occurs only with an explicit
  `--fallback=native|direct|fast` (valid only with `auto`; `none` is default)
  and never on malformed IR, validation failure, or toolchain error.
- The bounded backend subset covers scalar `bool`/`i32`/`i64`/`u32`/`u64`/
  `f64`/`str` values, arithmetic/bitwise/comparisons (including IEEE-aware
  `f64` comparisons), control flow, direct calls with up to 32 parameters
  (first six in registers, remaining stack arguments), integer/narrow
  checked-or-unchecked casts, locals/globals, arrays, structs, enums,
  Box/pointers/views/laddr/lfield/larray, string literals/`str_len`/`str_get`/
  comparisons, print/eprint/assert/contract builtins, and exact trap outputs
  (`R0001` bounds, `R0002` overflow/cast range, `R0003` divide by zero,
  `R0004` contract, `R0005` null pointer, `R0007` dangling view, `R0008`
  read-only view).  Valid IR using features outside that subset (externs,
  function addresses/values, `str_concat`/OS/network builtins, f64<->int
  casts, aggregate+print combinations, narrow memory casts, dynamic linking)
  fails loudly with script exit `3` / CLI exit `1`, a message naming the
  bounded subset, and no output artifact; no silent fallback backend is
  selected.  Validation is machine-checked through model-specific dispatchers
  (`ValidateExtendedCore`, `ValidateAggregateCore`, `ValidateMemoryCore`) with
  `validateX64ModuleAny_sound` proving each accepted module satisfies its
  model's `WellTyped` contract and support gate, plus ELF64 structural
  self-check.
- The wrapper resolves and verifies the exact pinned toolchain version from
  `proofs/lean/lean-toolchain` (`--lean`/`LANG_LEAN`/`LEAN`, PATH, or elan);
  missing or mismatched Lean, missing compiler/source, malformed JSON, and
  usage errors fail with exit `2`.  It caches dependency `.olean` files in a
  content-hash directory under `build/lean-x64-cache` (`--cache-dir`/
  `LANG_LEAN_CACHE`), compiling independent dependency levels in parallel, and
  caches emitted ELF results keyed by the dependency closure and IR bytes with
  atomic writes, header re-validation, corruption recovery, `--cache-report`
  JSON receipts, and `--no-cache`/`LANG_LEAN_BACKEND_CACHE=0` bypass.  It runs
  the Lean backend with `PATH=/nonexistent`, verifies the emitted ELF64
  header/machine, and atomically installs a `0755` executable.  Normal builds
  and other backends never require Lean.
- `--backend=lean-x64` and `--backend=auto` support executable builds and
  backend-independent `--emit=ir|ir-json`; `--emit=asm|obj|elf|pie|shared|
  c-header`, `--runtime=shared`, `--target`, `--ir-profile`, `--profile-out`,
  and linked extra inputs are rejected with exit-2 diagnostics.  `-O0..-O3`
  and `--min-size` are forwarded through real `ir-json` emission.
- Differential verification: `tests/differential/run_diff.py` defaults to
  `direct-llvm` and supports engine `lean-x64` primarily in pair
  `direct-lean-x64` (native direct vs verified Lean x86-64), comparing stdout,
  exit status, and `R####` trap codes; legacy `vm-*` pairs pass explicit
  `--vm` and fail closed unless the compiler was built with `make WITH_VM=1`.
  Preset `lean-x64` covers 41 supported fixtures (`tests/lean/x64_corpus`,
  differential/conformance fixtures); `lean-x64-fast` covers 12.
  `--allow-unsupported` records explicit `unsupported` results (never passes)
  only for `lean-x64` pairs, and `--min-passed N` rejects empty-effective-corpus
  runs.  `make lean-diff` runs the positive/failure wrapper+CLI suite
  (`tests/lean/test_lean_backend_cli.py`), differential self-tests
  (`tests/lean/test_lean_differential.py`), and curated direct-vs-Lean parity,
  wired into `scripts/gate.sh` and CI.  `make lean-diff-full` runs full-corpus
  native direct-vs-Lean parity with unsupported accounting and is wired into
  nightly CI with uploaded JSON receipts.
- Limits: validation-to-`WellTyped` and ELF structural self-check are proved,
  but emitted machine-code semantic equivalence, full-language coverage,
  aggregate/memory validator refinement to the emitter, a heap/free model,
  removing the C direct backend, and default-path replacement remain open
  (BE-19/C4/VER-19/CI-121).
