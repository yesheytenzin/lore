# Migration Guide

This guide covers mechanical migrations supported by `lang lint` and
`lang fix`. The deprecation lifecycle and stability tiers are defined in
[`stability.md`](stability.md) and [`../spec/version.md`](../spec/version.md).

## Workflow

Always lint and dry-run before writing. `fix --check` never touches the
filesystem and exits `1` when a rewrite is pending; `fix --apply` (alias
`--write`) writes atomically via temporary file + rename and exits `0`.

```sh
build/lang lint --json path/to/file.lore
build/lang fix --check --rule all path/to/file.lore
build/lang fix --apply --rule all path/to/file.lore
build/lang lint --json path/to/file.lore   # must now be clean
```

`--rule lint` applies only structured lint fixes; `--rule all` applies them,
iterates to a fixed point (bounded at 8 passes, failing loudly on conflicts or
non-convergence), then formats. Overlapping edits are merged only when they
are identical deletions/replacements; contradictory edits fail with exit `1`.

## Rules

| Rule | Code | Rewrite |
| --- | --- | --- |
| `unused-value` | `W0101` | removes pure expression statements whose result is ignored |
| `unused-local` | `W0102` | removes local declarations with no initializer or a pure initializer |
| `unreachable` | `W0104` | removes statements after a guaranteed terminator |
| `unused-import` | `W0105` | removes unused non-`pub` explicit alias or wildcard imports |
| `redundant-cast` | `W0106` | removes `as T` when semantic resolution proves operand and target types are identical |
| `deprecated` / `migration` | `W0200` | rewrites reference sites to the resolved `@deprecated(REPLACEMENT)` name, including imported declarations and aliases/wildcards |
| `lint` | all structured | all of the above without formatting |
| `whitespace` / `format` | — | canonical formatter |
| `all` | all | structured lint fixes then formatting |

Suppressed findings (`// @allow(CODE)` on the previous/current line) are
never fixed. Findings without a safe structured fix (for example an unused
local with a side-effecting initializer, or a deprecated declaration whose
replacement does not resolve) are reported but left untouched.

## Deprecation example

`lib.lore`:

```lore
@deprecated(new_api)
pub fn old_api(value: i32) -> i32 {
    return value + 1;
}

pub fn new_api(value: i32) -> i32 {
    return value + 1;
}
```

`main.lore`:

```lore
import lib as dep;

fn main() -> i32 {
    return dep::old_api(41);
}
```

`lang lint main.lore --json` reports `W0200` on `dep::old_api` with
`"fix":{"label":"Apply deprecated replacement","edits":[{"start":...,"end":...,
"replacement":"new_api"}]}`. `lang fix --apply --rule migration main.lore`
rewrites the call to `dep::new_api(41)`; the fix also works for wildcard
imports (`import lib::*;` → unqualified `new_api`) and root-local deprecated
declarations whose replacement is imported. When the replacement cannot be
resolved, `W0200` has no `fix` object and `migration` is a no-op for that site.

## Redundant casts

`lang lint` resolves types through the merged module/semantic pass, so
`x as i32` where `x` is already `i32` reports `W0106`. The fix deletes only
the `as i32` suffix, preserving source parentheses and evaluation order;
atomic and parenthesized operands are never re-associated.

## Compatibility corpus receipts

Run the committed positive, negative, and migration corpus:

```sh
python3 tests/compat/test_compat.py
```

Each migration case is copied to a temporary directory, checked to be
unchanged by `fix --check`, migrated with `fix --apply`, compared byte-for-
byte with `expected/`, then verified idempotent and `lint`/`check` clean.
Removed surface such as `--backend=c` is asserted to fail loudly with exit
`2`. Add a fixture for every future breaking change before removing or
renaming a form.
