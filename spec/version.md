# Versioning

- `VERSION` at the repository root is the single source of truth:
  `0.0.1-scaffold` for the scaffold.
- `spec/budgets.toml` has `schema_version = 1` (receipts and tool JSON also
  use `schema_version: 1`).
- Store format has an explicit version; compiler build identity is part of
  cache keys so stale entries are never read.
- Stability tiers and the deprecation cycle land in Phase 6 (see
  `../plan/08-roadmap.md`).

Compatibility rules:
- Removing/renaming a syntax form requires a migration diagnostic + `lang fix`
  rule + compatibility corpus fixture.
- Adding a diagnostic code is additive; existing codes never change meaning.
- Grammar/spec/features/diagnostics/tests/docs/changelog land in the same
  change for any language-visible feature.
