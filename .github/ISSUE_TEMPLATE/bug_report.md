---
name: Bug report
about: Report a compiler, runtime, tooling, or gate defect
labels: bug
---

## Environment

- Lore version (`lore version --json`):
- OS/architecture:
- Commit/checkout:

## Minimal reproducer

```lore
// smallest .lore file or command that reproduces the issue
```

Command line:

```sh
lore ...
```

## Expected behavior

## Actual behavior

Include exit code, stdout/stderr, and JSON output (`--json`) where applicable.

## Gate output

Paste the relevant failing command output from `make gate` (or the narrowest
gate target, e.g. `make spec-check`, `make test`, `make compat-test`).

## Additional context

- [ ] Checked the relevant docs (`docs/reference/stability.md`,
      `docs/reference/errors.md`) and existing issues.
- [ ] For security issues, I did **not** file a public issue and followed
      [`SECURITY.md`](../../SECURITY.md).
