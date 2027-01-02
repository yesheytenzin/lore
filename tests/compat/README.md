# Compatibility corpus

Self-contained positive, negative, and migration fixtures checked by
`tests/compat/test_compat.py` against `build/lang` (offline, deterministic).

- `positive/`: current source spelling accepted by `check` and clean under
  `lint`; guards against accidental rejection or warnings on supported code.
- `negative/`: deprecated or lint-rejected constructs with the exact expected
  `W####` code.
- `migration/`: input trees copied to a temporary directory, migrated with
  `lang fix --apply --rule <rule>`, and compared byte-for-byte with the
  committed expected tree; re-running `fix --check` must be a no-op and the
  result must `lint`/`check` clean.
- `manifest.json`: schema-versioned case list consumed by the test script.
