# Tooling guide

M5 commands accept `--json` where documented, `--color=auto|always|never`
(`--no-color`, `NO_COLOR`), and `--max-errors <N>`; see
[`docs/reference/cli.md`](../reference/cli.md).

## Format

```sh
lore fmt file.lore                 # rewrite in canonical style (atomic)
lore fmt --check stdlib examples  # diff + exit 1 on drift
lore fmt --stdin < file.lore       # print canonical form to stdout
lore fmt --json --check file.lore
```

Formatting is idempotent, comment-preserving, width-aware (`--line-width=N`,
default 100), and parse-only; files with parse errors are never modified. The
same formatter powers LSP `textDocument/formatting`. See `spec/style.md`.

### Formatter configuration

A project may add `lore.fmt.toml` (nearest ancestor of each file; current
directory for `--stdin`) with a required schema version and optional width:

```toml
schema = 1
line_width = 80
```

The canonical style stays fixed; only `line_width` is configurable. Missing
`lore.fmt.toml` keeps the width-100 default. Unknown/duplicate keys, wrong
types, unsupported schemas, malformed or oversized files, and symlinked
configs fail with exit 2 before any source is touched. Precedence is defaults
< config < `LORE_FMT_LINE_WIDTH` < `--line-width=N`; select an explicit file
with `--config <path>` (or `LORE_FMT_CONFIG`) or ignore discovery with
`--no-config`. `lore fmt --json` reports each file's effective `line_width`,
and LSP formatting resolves the same config.

## Lint

```sh
lore lint file.lore
lore lint file.lore --json
lore lint file.lore --fix
lore lint file.lore --allow W0101 --deny W0104
```

Rules: `W0101` unused local, `W0102` unreachable statement, `W0103` ignored
`Option`/`Result`, `W0104` redundant cast, `W0105` shadowing, `W0106` empty
block, `W0199` bad suppression. Suppress with
`// lint: allow(W0104): reason` (same or preceding line). `--fix` applies
structured fixes atomically; `--deny` reports a code as `error[W####]`.

## Docs and tests

```sh
lore doc --check                  # generated reference matches doc comments
lore doc build                    # regenerate docs/reference/stdlib/*.md
lore test tests/stdlib            # run *_test/conformance .lore files
lore test -run pattern tests/conformance
lore test --docs                  # execute fenced lore blocks in docs/
lore test --native tests/conformance/m4
lore test tests/my_test.lore       # runs @test functions in a mainless file
```

Doc comments use `//` directly above a declaration, with a summary, `@param`/`@returns`, `@example` (fenced
`lore` block), and optional `@panics`/`@cost`/`@module`. Doc examples are
executed by `lore test --docs`; add `// expect:` directives or adjacent
`Expected output:` text blocks.

## Language server

```sh
lore lsp --stdio
LORE_LSP_LOG=/tmp/lore-lsp.log lore lsp --stdio
```

The server supports initialize/shutdown/exit, didOpen/didChange (full or
range)/didSave/didClose with in-memory buffers, publishDiagnostics (parity
with `lore check --json`, UTF-16 positions), hover, definition/declaration,
completion, document/workspace symbols, formatting, and quick-fix code
actions. See editor configs under [`editors/`](../../editors/README.md) and
[`docs/internals/lsp.md`](../internals/lsp.md).

## Benchmarks

```sh
lore bench --compile --check      # regression ceilings + compile/startup/footprint budgets
lore bench --compile --strict     # production runtime targets (C/Rust parity)
lore bench --json                 # JSON summary on stdout
make bench                        # release build + tools/bench/run_bench.py --check --compile
make bench-strict                 # enforce production runtime targets
```

Results are written to `benchmarks/results/summary.json` and `summary.md`; see
[`benchmarks/README.md`](../../benchmarks/README.md) for methodology.

## Packages

```sh
lore add util --path ../util
lore update
lore tree --json
lore fetch --locked
lore vendor && lore vendor --check
lore build --locked --offline
lore run --release --no-cache
```

See [modules.md](modules.md), `spec/packages.md`, and
[`docs/internals/packages.md`](../internals/packages.md).

## M5 additions

* `lore fix [files...] [--rule <name>] [--check] [--json] [--write]` applies
  migration/codemod rules (`deprecated-item`, `redundant-cast`,
  `unreachable-statement`) shared with `lore lint --fix`; `--check` is a
  non-mutating dry run and parse/type errors skip all writes.
* `lore version --json` prints a versioned object; `lore run --json` captures
  program output in a deterministic JSON envelope (compile errors keep the
  diagnostics JSON schema).
* Lint JSON includes `endLine`/`endCol`, `notes`, `help`, and structured
  `fix`; `W0200` flags deprecated items (the `os_channel_*` wrappers) and
  `lore lint --fix`/`lore fix` replace them with `chan_*`.
* `make gate` is the single definition-of-done command (mirrors CI and runs
  compatibility/fix/agent/onboarding/complexity/bootstrap/selfhost checks);
  `make bootstrap selfhost-test` runs the self-hosting subset lane.
