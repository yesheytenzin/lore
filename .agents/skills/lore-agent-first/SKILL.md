---
name: lore-agent-first
description: Design Lore language, CLI, diagnostics, docs, tests, and workflows so AI coding agents can use them reliably and fast — machine-readable JSON, deterministic outputs, explicit failures, sub-second incremental feedback, single-command gates, searchable docs, reproducible packages, and bounded verification queries.
license: MIT
---

# Lore Agent-First Design

Lore is built for both humans and AI agents. Safety, speed, and fast
compilation do not automatically make a language agent-friendly; design and
measure agent ergonomics as a first-class goal. Full rationale and acceptance
targets: `docs/ai-agent-ergonomics.md`; strict change rules:
`docs/strict-engineering.md`; task tracking: `task.md`.

## Required properties for agent-facing features

- **Unambiguous surface:** small orthogonal grammar, one canonical spelling,
  no macros/hidden control flow in core, `lore fmt` canonicalization, and a
  spec/grammar rule plus diagnostic for every accepted/rejected form.
- **Fast incremental loop:** content-addressed query/store cache, early cutoff,
  parallel scheduling, `lang check --json` usable interactively, and no hidden
  state between runs. Cache hits and misses must produce identical outcomes.
- **Machine-readable diagnostics:** stable schema version, registered `E####`/
  `R####`/`W####` code, exact byte and line/column spans, deterministic order,
  notes/help, and minimal verified `fix` edits. Human and JSON output must be
  generated from the same diagnostic object, never divergent paths.
- **Determinism:** byte-identical diagnostics, artifacts, and tool output across
  directories/locales/repeated runs/parallelism. `--no-cache` must be semantic.
- **Single-command workflows:** document copy-pasteable commands for build,
  check, test, fmt `--check`, lint, verify, doc `--check`, and the full gate;
  uniform exit codes; `--json` on automation-facing commands; `--help` accurate
  and snapshot-tested.
- **Fail loudly and actionably:** safe-code UB is impossible; unsupported or
  malformed input produces a stable diagnostic or trap, never a silent default.
  Limit diagnostics, output size, recursion, and timeouts.
- **Complete tooling:** LSP hover/definition/references/rename/completion/
  signature help/semantic tokens/code actions/workspace index/cancellation;
  tree-sitter highlighting; editor integration tested.
- **Grounded docs/examples:** every feature has spec + grammar + diagnostics +
  tests + doc-tested example; `lore-index` (or equivalent) keeps symbol/opcode/
  diagnostic/test/Make-target lookup fresh.
- **Reproducible dependencies:** optional manifest, deterministic lock with
  hashes, vendoring/offline mode, no implicit network in build/check.
- **Test ergonomics:** in-language tests, clear assertion diffs, property/fuzz
  tests with deterministic seeds, reachability-based skip-unchanged test
  selection, explicit `--engine`/`--target` receipts.
- **Bounded verification queries:** contract/obligation/waiver/proof-coverage
  queries with cached results and bounded time/memory; normal builds never
  re-elaborate large proofs; releases check proofs in a dedicated gate.

## Agent-first implementation rules

- Do not add alternate spellings, implicit conversions, hidden environment
  behavior, or GUI-only workflows that agents cannot reliably discover.
- Prefer structured JSON + stable codes over prose-only errors; keep prose
  concise and deterministic.
- Any new command/flag/output needs tests for JSON schema, determinism, exit
  codes, no-side-effect check modes, and failure limits.
- Measure agent-facing quality with a task evaluation harness; repeated agent
  mistakes become tests, diagnostics, docs fixes, or checklist rules — not
  folklore.
- Follow `lore-strict-engineering` for all edits: no monkeypatches, no skipped
  checks, no uncertain acceptance, no dead code, reuse before adding.

## Checklist

- [ ] Feature has spec/grammar/diagnostic/test/doc coverage.
- [ ] JSON schema versioned and golden-tested; human/JSON paths share data.
- [ ] Determinism tested (repeat, clean cache, parallel, different cwd/locale).
- [ ] Unsupported/malformed input fails loudly with code + span; no fallback.
- [ ] Single documented command/gate works on a clean checkout.
- [ ] Existing tooling/helpers reused; dead/duplicate code removed.
- [ ] `task.md` acceptance targets and real measurements updated where relevant.
