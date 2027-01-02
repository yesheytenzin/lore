# AI-Agent Ergonomics as a First-Class Language Goal

Lore must be one of the easiest languages for AI coding agents to use
reliably. Safety, runtime performance, and compile speed do not automatically
provide this: a language can be fast and safe yet hard for agents if its syntax
is ambiguous, errors are vague, or feedback loops are slow and stateful. Agent
ergonomics is therefore a required design goal alongside safety, performance,
and compile speed, with measurable acceptance criteria.

## What agents need from Lore

1. **Simple, unambiguous grammar and predictable semantics.** One canonical
   way to express each construct; no macros or hidden control flow in the core;
   `lore fmt` produces the canonical form; parser and spec reject ambiguous
   constructs with stable diagnostic codes.
2. **Fast incremental feedback.** Sub-second `lang check` on small files and
   sub-second incremental checks/tests on real projects where possible; a
   clear, bounded failure budget; no hidden global state between runs.
3. **Machine-readable diagnostics.** Every diagnostic has a stable code, exact
   byte/line/column spans, structured `--json` output, a deterministic schema,
   related notes, and a structured minimal fix when mechanically safe.
4. **Deterministic builds and behavior.** Same inputs and flags produce
   byte-identical artifacts, diagnostics ordering, and tool output. No
   timestamps, random IDs, unordered hash iteration, absolute paths, network
   access, or environment surprises in normal builds.
5. **Single-command workflows with uniform exit codes.** Agents can discover
   and run `build`, `check`, `test`, `fmt --check`, `lint`, `verify`, `doc
   --check`, and the full gate through documented commands and `--json` modes.
6. **Loud, actionable safety failures.** Safe code never has undefined
   behavior; failures are registered `E####` diagnostics or `R####` traps with
   exact spans and context. No silent fallback or best-effort output.
7. **Complete LSP/tooling.** Goto-definition, references, rename, completion,
   signature help, semantic tokens, code actions, workspace indexing, and
   incremental synchronization with machine-usable responses.
8. **Searchable, grounded docs and examples.** Every feature has a spec entry,
   grammar rule, tests, and runnable example; docs are doc-tested; `lore-index`
   or equivalent gives agents a fast map of symbols, diagnostics, opcodes,
   tests, and Make targets.
9. **Simple, reproducible dependencies.** Optional manifest with deterministic
   lockfile, pinned hashes, offline/vendored operation, and no hidden network
   fetches in build/check modes.
10. **Excellent test ergonomics.** In-language tests, clear assertion diffs,
    property/fuzz tests, deterministic seeds, reachable test selection, and
    documented commands for positive, negative, and trap cases.
11. **Bounded verification interface.** Agents can query contracts, proof
    obligations, waiver status, and proof coverage without re-elaborating huge
    proof terms on every edit; proof checking is cached and kept out of normal
    compile loops while still gating releases.

## Measurable acceptance targets

These targets are tracked in `task.md` under the AI-agent ergonomics section and
must be measured, not assumed:

- `lang check --json` schema is versioned, stable, and covered by golden tests;
- clean `lang check` on a small file is comfortably interactive, and warm
  incremental check avoids rechecking unchanged interfaces;
- repeated builds produce byte-identical artifacts and diagnostics in different
  working directories and locales;
- no diagnostic lacks a registered code/span contract; fixes are validated by
  applying them in tests;
- LSP requests are cancellation-safe and deterministic;
- every agent-facing workflow has a documented single command and a machine
  JSON mode where applicable;
- the measured evaluation harness (`scripts/agent-eval.py`) emits a
  versioned receipt for cold/warm check latency, diagnostic usefulness and
  determinism, machine-surface coverage, bounded proof-check latency, and
  repeated-mistake classes, with regressions blocking the gate; model-driven
  task-success/edit-feasibility evaluation remains tracked in `task.md` AG-12.

## Non-negotiable boundaries

- Agent-friendliness must not weaken safety: no unsafe escape hatch is added
  just to make an agent's generated code compile.
- Agent-friendliness must not weaken determinism: no hidden state or
  environment-dependent behavior.
- Agent tooling must follow `docs/strict-engineering.md`: no skipped checks,
  no monkeypatching, no uncertain acceptance, no dead code, and no duplicate
  implementations of diagnostics/schemas/harnesses.

## Automated enforcement

Run `make agent-check` (also part of `make gate` and CI). The checker
(`scripts/agent-check.py`) verifies on the real compiler binary:

- version/check/lint JSON schema version and required keys;
- stable diagnostic codes (`E####`/`W####`/`R####`), exact spans, no ANSI
  leaks, and deterministic byte-identical stdout across runs/locales/cwd;
- exit-code contracts (0 success, 1 diagnostics, 2 usage/unknown command, 101
  trap) and documented `--help` command surface;
- side-effect-free `--check` modes and deterministic output;
- reproducible build artifacts and correct VM execution/trap behavior;
- the static strict-policy gate (`make strict-check`).

Run `make agent-eval` (also part of `make gate` and CI; `python3
scripts/agent-eval.py --quick` for the fast gate receipt, `--json PATH` for a
saved receipt, `--self-test` for harness self-tests). The harness writes
`schema_version: 1` JSON with pinned host/compiler/toolchain metadata and no
timestamps or absolute paths, and exits nonzero after writing the receipt when
a policy/regression check fails:

- cold/warm `lang check --json` latency (median/p95 over runs) on a small
  isolated fixture package, verifying cache-hit/cold counts and that the
  fixture is untouched; each invocation uses a temporary isolated `LANG_STORE`;
- diagnostic quality: valid schema-versioned JSON, registered `E/W/R####` codes,
  valid non-inverted spans, expected codes/exit codes, and byte-identical
  output across repeated runs, `LC_ALL=C`, and a different working directory;
- machine surface: deterministic `--help` listing documented commands plus
  JSON schema coverage for version/check/own/verify/fmt/lint/doc/audit/pkg/
  test/qe-demo;
- proof-check boundedness: targeted Lean check timing/config receipt against a
  pinned proof module and `proofs/lean/lean-toolchain`, with proof tree
  unchanged and p95 within the configured budget;
- repeated mistakes: `scripts/strict-check.py` must report zero violations
  across its tracked rule classes.

Default regression budgets are 5000 ms for check median/p95 and 60000 ms for
proof p95; the receipt records measured values and honors
`--check-budget-ms`/`--proof-budget-ms` overrides for failure-path tests.
Runtime measurements and remaining model-driven agent evaluation are tracked
under `AG-12`/`AG-16` in `task.md` and produce receipts.

## Related project skills and documents

- `.agents/skills/agent-ergonomics/SKILL.md` — language/tooling design rules.
- `.agents/skills/lore-strict-engineering/SKILL.md` — strict implementation
  and review policy.
- `.agents/skills/lore-agent-first/SKILL.md` — project checklist for
  agent-first language/tooling work.
- `docs/strict-engineering.md` — no monkeypatch/skip/uncertain/dead/duplicate
  rules and evidence requirements.
- `task.md` — master checklist and measurable milestone gates.
- `docs/lean-verification.md` — verified-core scope, TCB, and proof plan.
