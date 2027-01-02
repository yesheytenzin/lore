# Stability Tiers and Version Policy

`VERSION` is the single source of truth for the toolchain version and
`spec/stability.toml` is the machine-readable policy checked by
`tests/compat/test_compat.py`. The normative rules live in
[`../spec/version.md`](../spec/version.md).

## Current line

`0.0.1-scaffold` is a **frozen experimental scaffold line**. It is frozen in
the sense that every observable change is tracked against a baseline, not
that it promises compatibility: syntax, diagnostics, runtime ABI, and tool
JSON may still change, but each breaking change must land with:

1. a registered diagnostic or migration warning (existing codes never change
   meaning silently);
2. a `lang fix` migration/codemod where a mechanical rewrite is safe;
3. negative and migration fixtures in `tests/compat/` plus the relevant
   conformance/unit/LSP tests;
4. spec, changelog, and migration-guide updates.

The next promoted line (`0.1.0`) is not declared by this change; promotion to
the **preview** tier requires the exit criteria recorded in
`spec/stability.toml` (clean strict/spec/gate receipts, no open P0
correctness/security defects, published migration notes).

## Tiers

| Tier | Compatibility promise | Promotion / exit |
| --- | --- | --- |
| `experimental` | None; breaking changes still require diagnostic + migration + corpus receipt | Current line |
| `preview` | Additive within the minor line; breaking changes follow the deprecation cycle | Clean gates, no open P0 defects, published migration notes |
| `stable` | Source, additive schema-version-1 JSON, and documented CLI contract | Complete proof/safety gates, supported-target parity, two clean gate releases |
| `deprecated` | Accepted for the deprecation window with `W0200` and a fix path | Removal only after the window and migration requirements |

## Versioning rules

- Adding a diagnostic code, lint rule, JSON field, CLI flag, or language form
  is additive; existing code meanings, spans, and exit codes do not change
  silently.
- Removing or renaming a source form requires a migration diagnostic, a
  `lang fix` rule, and both negative and migration fixtures in the
  compatibility corpus.
- Tool JSON documents carry `schema_version: 1` and evolve additively;
  schema bumps require a reviewed spec change and migration notes.
- Store and runtime ABI formats carry explicit version checks
  (`spec/version.md`, `docs/store.md`, `docs/librt-abi.md`).
- Deterministic inputs (same source, overlays, flags, compiler) must produce
  byte-identical diagnostics, fixes, and tool JSON.

## Deprecation cycle

1. **Mark**: annotate the declaration `@deprecated(REPLACEMENT)` (or
   `@deprecated` when no replacement exists).
2. **Warn**: `lang lint` and LSP diagnostics emit `W0200` at every reference,
   including cross-module references resolved through aliases, wildcards, and
   re-exports. A structured fix is offered only when the replacement resolves
   in the reference scope.
3. **Migrate**: `lang fix --rule migration` (alias `deprecated`) rewrites
   reference sites; `lang fix --check` is non-mutating and `--apply` writes
   atomically. Unresolved replacements warn without a guessed edit.
4. **Verify**: migration fixtures under `tests/compat/migration/` assert
   byte-exact output, idempotent `--check`, and a clean `lint`/`check`.
5. **Remove**: only after the minimum window in `spec/stability.toml`
   (currently at least one release and 30 days) and only with the
   migration-diagnostic + fix-rule + corpus updates.

## Compatibility corpus

`tests/compat/` is the executable contract for current and migrated code:

- `positive/` — current syntax is accepted and lint-clean;
- `negative/` — deprecated or lint-rejected constructs produce the exact
  expected `W####` code deterministically;
- `migration/` — committed input/expected trees migrated with
  `lang fix --apply --rule ...` and verified byte-for-byte;
- `manifest.json` — schema-versioned case list;
- `test_compat.py` — offline runner plus `spec/stability.toml` and removed
  surface checks (for example `--backend=c` is a loud exit-2 usage error).

Run it after `make -s all`:

```sh
python3 tests/compat/test_compat.py
```
