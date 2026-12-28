# 17 — Command-Line Tooling, Formatter, Linter, Docs, LSP

Normative keywords follow RFC 2119. The CLI is a stable machine interface:
deterministic structured output (`schema_version: 1`), stable exit codes
(`0` success, `1` failure, `2` usage error, `101` runtime trap), and no
network access during check/build/run/test/verify/fmt/lint/doc/lsp/bench
(`08-errors.md` §08.2, `plan/04-compiler.md` §5).

## §17.1 Command surface

- `lang <command> [options] [paths...]`. Commands:
  `check`, `build`, `run`, `test`, `verify`, `fmt`, `lint`, `fix`, `doc`,
  `lsp`, `bench`, `pkg`, `audit`, `version` (`plan/04-compiler.md` §5,
  `plan/05-backends.md` §6).
- Default target selection: with no path, the current package/file per
  discovery rules; explicit paths may be files, directories, or packages.
  Missing/ambiguous target is a usage error (`2`) or diagnostic (`1` as
  appropriate) documented per command; conflicts (e.g. `--release` with
  `--min-size`) are usage errors (`2`).
- All commands accept `--json` where structured output is defined (`check`,
  `build`, `run`, `test`, `verify`, `lint`, `fix`, `doc --json`, `bench`,
  `pkg`, `audit`, `version`); human output goes to stderr, structured output
  to stdout. `--quiet`/`--verbose`/color control never alter machine JSON.
- Shared engine: commands share the query engine/store and respect
  `--store DIR`/`LANG_STORE`, `--no-store`, `--threads N`, `--target`,
  `--profile` flags as documented; store/cache is an optimization only and
  `--no-store` must produce identical semantics (`§12.7`).
- Commands MUST NOT modify source files except explicit mutating commands
  (`fmt` without `--check`, `fix`, `pkg add/remove/update/fetch/vendor`).
  `check`/`verify` are strictly read-only on sources.

## §17.2 Command semantics

- `lang check [paths]`: parse/resolve/typecheck/ownership/effects/contracts
  only (no codegen); exit `0` if no errors, `1` on diagnostics/limit errors.
  Supports `--max-errors N`, `--deny-warnings`, `--json`.
- `lang build [paths]`: build dev profile default; `--release` selects LLVM
  tier (requires toolchain; error if missing); `--min-size` selects
  freestanding size profile and reports size breakdown; `--emit=ir|obj|asm|c`
  writes deterministic inspection output without touching caches;
  `--emit=c-header` for FFI headers; output location via `--out-dir`/config.
- `lang run [file]`: build (dev or flags selected like `build`, `--release`
  allowed) and execute; program exit code is propagated (`101` for traps),
  program stdout/stderr passed through, compiler output on stderr.
- `lang test [paths]`: discover and run tests using the query engine's
  reachability selection (`plan/04-compiler.md` §2.4); supports directed/
  sharded runs (`--filter`, `--seed`, `--native`, `--json`), test directives
  per `08-errors.md`; exit `0` all pass, `1` test failure, `101` trap.
- `lang verify [paths]`: obligation extraction/discharge, `--list`,
  `--json`, policy/module selection, `--no-cache`; behavior in
  `contracts.md` §13.8. `lang audit`: read-only report of `unchecked` blocks
  and waivers, fails on unjustified entries (`§13.6`).
- `lang fmt [paths]`: canonical formatter (§17.6); `--check` reports
  unformatted files without writing (exit `1` if any differ); idempotent.
  `lang lint`: runs registered lints (`W####`) with structured fixes;
  `--deny-warnings`/config controls exit behavior.
- `lang fix [paths]`: applies lint/codemod fixes deterministically, supports
  `--apply`/dry-run and conflict detection; round-trips must converge and
  preserve semantics (`§17.7`). `lang doc [paths]`: doc generation and doc
  example tests (`§17.8`); no network.
- `lang lsp`: language server over stdio/JSON-RPC (§17.9). `lang bench`:
  benchmark harness/runner integration (`plan/07-benchmarks.md`); receipts
  JSON `schema_version: 1`. `lang pkg`: manifest/lock/vendor/registry
  operations (`packages.md` §15), explicit network only for fetch/update/
  publish-style subcommands.
- `lang version`: prints compiler/build version, spec/version info, target
  defaults, and store format; `--json` includes `schema_version: 1` and
  version fields; no work besides reporting.

## §17.3 Common flags and targets

- Profile/target: `--release`, `--min-size`, `--target=<triple>`,
  `--emit=<kind>`, `--out-dir DIR`, `--profile NAME`; profile selection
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
- Baseline severity: `W0101` unused value in non-void context
  (`diagnostics.md`). `--deny-warnings` promotes warnings to failure exit
  `1`; lint config is strict/documented and does not allow loading arbitrary
  code.
- Structured fixes are shared with `fix` and LSP quick-fixes: applying a fix
  must parse/typecheck cleanly in isolation or be marked suggested/safe vs
  interactive accordingly; all suggested fixes are tested for convergence
  (`fix(fix(x)) == fix(x)`).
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
  checked for broken targets in CI (`plan/03-language.md` §8 docs in same
  change as feature).

## §17.7 LSP contract

- `lang lsp` speaks JSON-RPC/LSP over stdio using the shared query engine
  and incremental store (`plan/04-compiler.md` §2.4). Capabilities at minimum:
  publishDiagnostics, hover, definition, references, completion, document
  symbols, workspace symbols, formatting, code actions (structured fixes),
  and cancellation/priority for interactive queries.
- Positions/encodings follow LSP UTF-16 code units for protocol fields,
  converting from byte/line/column spans deterministically; multi-byte/
  invalid UTF-8 boundary handling is tested. LSP never blocks interactive
  requests behind long batch work (cancellable queries, priority).
- Diagnostics pushed to the editor are identical to `check --json` codes/
  spans/messages for the same document state; stale results are cancelled on
  edit (generation counters), never shown as current. Document state is
  in-memory overlay, not necessarily written to disk.
- Code actions from `W####` fixes and `lang fix` share the same edit data and
  conflict rules; applying a code action respects editor ranges and revalidates
  before applying. Formatting uses `lang fmt` canonical style.
- Server is crash-safe and total over malformed client messages: invalid
  JSON-RPC requests return standard errors, not panics; logs go to stderr
  (configurable) and never corrupt protocol stdout.

## §17.8 Bench, audit, package, and version tooling

- `lang bench`: runs benchmark targets with the pinned harness rules
  (`plan/07-benchmarks.md`): parity check before timing, deterministic seeds,
  receipts JSON `schema_version: 1` with command/versions/host/runs/medians/
  parity fields, median/stddev, and no network. Fails overhead budgets only
  via explicit gates, not hidden heuristics.
- `lang audit`: lists every `unchecked` block/waiver with file/span/reason/
  justification status and `lang verify` obligation summary; `--json` schema
  versioned; exit `1` when unjustified entries exist or required policy is
  unmet (`§13.6`). Never mutates sources; report paths deterministic.
- `lang pkg` subcommands: `add`, `remove`, `update`, `tree`, `fetch`,
  `vendor`, later `publish`/registry auth; all mutate manifest/lock/vendor
  atomically and deterministically (`packages.md` §15). Lockfile/manifest
  output formatting is canonical and stable.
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
