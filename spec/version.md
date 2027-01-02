# Versioning

- `VERSION` at the repository root is the single source of truth:
  `0.0.1-scaffold` is the frozen experimental scaffold line.
- `spec/stability.toml` (schema_version 1) is the machine-readable stability
  and deprecation policy; `docs/stability.md` and `docs/migration.md` are the
  human guides and `tests/compat/` is the executable compatibility corpus.
- `spec/budgets.toml` has `schema_version = 1` (receipts and tool JSON also
  use `schema_version: 1`).
- Store format has an explicit version; compiler build identity is part of
  cache keys so stale entries are never read.

## §1.1 Stability tiers

- `experimental`: no compatibility promise; every breaking change still
  requires a diagnostic, migration path, compatibility fixture, and
  changelog entry. `0.0.1-scaffold` is in this tier (`current_tier` in
  `spec/stability.toml`) and is version-frozen for change tracking only.
- `preview`: additive changes within the minor line; promotion requires clean
  strict/spec/gate receipts, no open P0 correctness/security defects, and
  published migration notes.
- `stable`: committed source, schema-version-1 additive tool JSON, and
  documented CLI contract; promotion requires complete proof/safety gates,
  supported-target parity, and two consecutive clean gate releases.
- `deprecated`: accepted for the declared window and emits `W0200` with a
  migration fix when a replacement resolves; removal follows the cycle below.

No tier promotion or version bump is implied by documentation alone: changing
`VERSION` requires updating `spec/stability.toml`, `CHANGELOG.md`, release
fixtures, and receipts in the same reviewed change.

## §1.2 Deprecation cycle

1. Mark a declaration `@deprecated` or `@deprecated(REPLACEMENT)`
   (`06-declarations.md` §06.16).
2. `lang lint` and LSP diagnostics report `W0200` at every reference,
   including cross-module references resolved through aliases, wildcards, and
   re-exports (using in-memory overlays for unsaved buffers).
3. A structured fix is attached only when the replacement resolves in the
   reference scope; `lang fix --rule migration` (alias `deprecated`) applies
   it deterministically. Unresolved replacements warn without a guessed edit.
4. The minimum window in `spec/stability.toml` is at least one release and 30
   days, with negative + migration fixtures in `tests/compat/`.
5. Removal requires the migration diagnostic, fix rule, corpus updates,
   changelog, and spec change in the same commit.

## §1.3 Compatibility corpus

`tests/compat/manifest.json` (schema_version 1) enumerates positive,
negative, and migration cases exercised offline by
`tests/compat/test_compat.py`: positive fixtures must `check` and `lint`
clean, negative fixtures must emit the exact deterministic `W####` code,
migration fixtures assert byte-exact `lang fix` output, idempotent
`--check`, and clean re-lint/re-check. Removed CLI surfaces (for example
`--backend=c`) are asserted to fail loudly with exit 2. Details are in
`docs/stability.md` and `docs/migration.md`.

## §1.4 Compatibility rules

- Removing/renaming a syntax form requires a migration diagnostic + `lang fix`
  rule + compatibility corpus fixture.
- Adding a diagnostic code is additive; existing codes never change meaning.
- Grammar/spec/features/diagnostics/tests/docs/changelog land in the same
  change for any language-visible feature.
- In-memory overlays are the source of truth for unsaved LSP buffers; module
  analysis exposes deterministic content hashes for invalidation.
