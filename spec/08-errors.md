# 08 — Errors, Diagnostics, Traps, and Exit Status

Normative keywords follow RFC 2119. `spec/diagnostics.md` is the single
registry of emitted codes (`E####`, `R####`, `W####`); this file defines
rendering, process behavior, JSON shape, determinism, and robustness rules.
A code MUST NOT be emitted until registered in `diagnostics.md` with at
least one covering test directive (`spec-check` enforces this): a
`tests/conformance/` or `tests/ownership/` fixture for source-triggerable
codes, or a unit/CLI test under `tests/unit/` or `tests/cli/` for internal-only
(`E0000`) and tool/package diagnostics (`E0345`, `E0346`, `E0350`–`E0353`,
`E0372`). `spec/rule-matrix.toml` maps every code to its rule, spec section,
trigger fixture/unit test, and Lean status where safety-relevant.

## §08.1 Diagnostic model

- Diagnostics have: a stable code (`E####` compile error, `R####` runtime
  trap, `W####` lint warning), a severity (`error`, `warning`, `note`), a
  primary span (file, byte range, line, column), zero or more secondary
  spans/labels, a message, and optional structured fix suggestions.
- Every diagnostic MUST carry a source span unless it is a phase/tool error
  with no source location (e.g. usage error); spans use byte offsets plus
  line/column from `§01.1`.
- Message wording is normative and covered by golden fixtures; the code and
  span are the machine contract, the rendered message is the human contract.
  Messages MUST be actionable: name the offending identifier/type and
  suggest a fix when one is known and tested.
- Ownership/borrow errors MUST include dual spans (borrow creation and
  conflicting use/escape) plus an origin note where applicable (`§07.3`).
- Warnings (`W####`) do not change exit status by default; `--deny-warnings`
  promotes them to failure (usage/tooling flag, `tooling.md` §17).
- One diagnostic per phase/invocation by default (the first error in fixed
  phase/span order); `--max-errors N` collects up to a bounded number and
  always remains deterministic. Error recovery MUST NOT emit bogus cascading
  semantic errors from a syntax error.

## §08.2 Phase order and exit codes

- Phase order is fixed: ingest/limits → parse → resolve → typecheck →
  ownership/borrow/linear/effects/contracts → lower/verify IR → codegen/link
  → run. The first failing phase stops compilation unless `--max-errors`
  requests more per phase.
- Process exit codes:
  - `0` — success (check passed, build succeeded, tests passed, verify green).
  - `1` — compile/verify/build failure or a failed check (conformance/test
    failure, audit failure, usage of unproved waiver as failure).
  - `2` — usage error (unknown flag, missing argument, conflicting flags,
    unreadable path supplied by CLI misuse).
  - `101` — runtime trap (defined runtime failure `R####`), including
    `lang run` of a program that traps; traps flush stderr and exit 101 in
    every backend.
- A failed test that reported a normal error result (not a trap) exits `1`;
  a trap during a test reports the `R####` and exits `101` per the run.
- Human-readable output goes to stderr by default; structured JSON requested
  with `--json` goes to stdout. Program output (`lang run`) is the program's
  own stdout/stderr, with compiler diagnostics on stderr.
- Errors MUST NOT panic/abort the compiler process; internal invariant
  violations emit `E0000` with phase context and exit `1` (or `2` only if the
  failure is a usage error). Compiler panic/abort is always a bug.

## §08.3 Runtime traps

- Registered traps (initial registry in `diagnostics.md`):
  - `R0001` `bounds_error` — index/slice range out of bounds (`§04.7`).
  - `R0002` `overflow` — checked arithmetic overflow/underflow, invalid
    shift/div edge (`MIN / -1`), (`§04.3`).
  - `R0003` `divide_by_zero` — integer division/remainder by zero (`§04.3`).
  - `R0004` `contract_violation` — runtime contract check failed
    (`requires`/`ensures`/`invariant`/`decreases`, `unchecked requires`,
    `§13.2`).
  - `R0005` `null_pointer` — null `ptr[T]` dereference or null pointer
    arithmetic (`§07.3`, `docs/pointers.md`).
  - `R0006` `concurrency_error` — negative delay for delayed spawn or timer
    arm, shared-runtime task/timer handle allocation failure, or linear
    guard acquisition/access/unlock failure (including write through a read
    guard) (`§10.0`, `§10.6`, `§10.8`).
  - `R0007` `dangling_view` — invalid view handle, dead owning frame/binding,
    or view into a freed `Box`.
  - `R0008` `read_only_view` — write or mutable reborrow through a read-only
    view.
- Traps are **defined runtime failures**, never undefined behavior. A trap
  reports code, message, and a source-located frame (module, function, line,
  column). Debug/dev builds include full frames; release builds flush stderr
  and exit 101 with at least the trap code and location (`plan/06-safety.md`
  §3). All backends (reference interpreter, VM, native dev, native release)
  produce identical trap code/report shape and exit status.
- Untrapping arithmetic/access is possible only in `unchecked` with a proof
  or documented invariant; disabling checks globally is not a language
  feature (profile flags that alter checks MUST be documented and tested for
  parity where allowed).
- Planned/reserved trap codes (NOT yet in `diagnostics.md`; each must be
  added with conformance tests before emission):
  - invalid unwrap of `None`/`Err`;
  - invalid integer/float/bool cast;
  - allocation/capacity failure (checked abort/result boundary);
  - unreachable statement reached (`unreachable`);
  - invalid enum tag / corrupted value in unchecked paths;
  - concurrency boundary violations (e.g. mutex misuse detected in debug);
  - error-result boundary (uncaught error crossing a non-result boundary).
- Tests use directives `// expect-trap: R####`,
  `// expect-trap-location: L:C func`, and `// expect-trap-frames: N`
  (`plan/06-safety.md` §3). A trap frame's source span MUST fall within the
  originating expression's span; trap rendering is deterministic.

## §08.4 JSON output (`schema_version: 1`)

- `--json` structured outputs MUST include `"schema_version": 1` at the top
  level and be emitted as a single deterministic JSON document on stdout
  (pretty-printing optional, stable key order preferred; arrays ordered by
  the deterministic rules in `§08.5`).
- Diagnostic object fields (minimum schema):
  ```json
  {
    "schema_version": 1,
    "kind": "diagnostic",
    "code": "E0200",
    "severity": "error",
    "phase": "typecheck",
    "message": "type mismatch: expected i32, found bool",
    "spans": [
      {"file": "main.lore", "start": 42, "end": 47,
       "line": 3, "column": 5, "label": "expected i32"}
    ],
    "fixes": [],
    "notes": []
  }
  ```
- Runs/tests/verify reports have their own documented top-level fields but
  MUST include `schema_version: 1`, `status`, and ordered results; verify
  obligations include `id`, `status` (`proved`/`runtime-checked`/`unproved`/
  `waived`), span, and solver time (`contracts.md` §13.8).
- JSON MUST be valid UTF-8, MUST escape control characters, and MUST NOT
  include host-dependent timestamps, absolute paths when a project-relative
  path is stable, or hash-map iteration order. Field additions are additive
  within schema v1; breaking changes bump the schema version.
- Usage errors with `--json` MAY emit a JSON error with `"code": "usage"`
  (not a diagnostic code) and exit `2`; compile/trap diagnostics use the
  registered codes and exit `1`/`101`.

## §08.5 Ordering and determinism

- Diagnostics are ordered deterministically: by phase order, then by file
  path (lexicographic normalized path), then primary span start byte, then
  code. Ties are broken by a stable secondary key to avoid parallel
  nondeterminism; parallel checking MUST gather and sort results (or
  reproduce the sequential order) before output.
- Cache hits, clean builds, single-threaded and multi-threaded runs MUST
  emit byte-identical structured outputs for the same inputs, compiler build,
  flags, and target (`plan/04-compiler.md` §2.2). Any nondeterministic
  ordering is a bug (`E0000` only if detected internally).
- Fix suggestions have deterministic order (source order then edit offset);
  overlapping fixes are not emitted together; applying all suggested fixes
  in one pass must converge (`fix` idempotence rules in `tooling.md` §17.7).
- Stream separation: stdout is reserved for structured output or program
  output; diagnostics and progress go to stderr. Progress/coloring MUST be
  disabled for non-TTY/JSON and never changes machine output.

## §08.6 Fuzzing, limits, and robustness

- Every input surface is parsed by total, bounds-checked code with explicit
  limits: source files (`§01.7`), manifest/lock (toml parser), store entries,
  IR/bytecode, JSON options, package archives, and network-free inputs.
- Exceeding a limit emits `E0001` (source limits) or the appropriate declared
  limit diagnostic with the limit named; it MUST NOT crash, stack-overflow,
  hang, or allocate unboundedly. Parser nesting/recursion is explicitly
  bounded (e.g. depth 512 per `§01.7`).
- Fuzz targets MUST exist for lexer, parser, typechecker, borrow/linear
  checker, IR verifier, bytecode/IR codecs, store reader, manifest/lockfile
  parser, and diagnostic JSON serializers. Sanitizer configurations
  (ASan/UBSan/TSan for runtime) run in CI (`plan/04-compiler.md` §5,
  `plan/06-safety.md` §6).
- Malformed store/cache entries are dropped and recomputed, never trusted;
  store opens reject bad magic/unknown versions without modification, recover
  torn trailing records by truncating to the last valid boundary, verify
  digest/header metadata before accepting index entries, and do not silently
  fall back on malformed configuration (e.g. an invalid cache budget emits a
  loud diagnostic); malformed external artifacts (objects/IR from disk) fail
  verification with `E0000` context or a dedicated input diagnostic, never
  execute.
- Diagnostics themselves are bounded: message length caps, bounded number of
  notes/fixes/spans, and `--max-errors` bound prevents output flooding on
  hostile input.

## §08.7 Error handling in the language vs the compiler

- Language-level errors are values: `Result[T, E]` and `Option[T]` from the
  prelude, propagated with `?` and defaulted with `??` (`§04.9`); there are
  no exceptions and no unwinding in safe code. Runtime traps are reserved for
  defined failures (bounds/overflow/div-zero, contract violation, unwrap
  policy) and cannot be caught as values.
- Compiler diagnostics are not catchable values; tools consume the JSON
  schema and stable codes. A fix that changes code must be validated by
  re-running the frontend and round-trip tests.
- Contract/verification failures (`§13`) are compile/verify diagnostics with
  stable obligation IDs and exit `1`; runtime contract checks trap with the
  registered `R0004` code (exit `101`) across VM and native backends.
- Registered compile diagnostics include ownership `E0301`–`E0307`, modules
  `E0340`/`E0341`/`E0371`, effects `E0370`/`E0373`, pointer gating `E0207`,
  contracts/verify `E0346`/`E0353`, tooling `E0345`/`E0350`–`E0352`/`E0372`
  (`diagnostics.md`). Remaining reserved ranges (additional refinement/FFI/
  layout details, etc.) remain reserved until registered with tests and
  `spec/rule-matrix.toml` mappings; implementations MUST NOT emit unregistered
  codes.
