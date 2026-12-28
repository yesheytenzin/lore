# Compile-scale gate (`scale_gate.py`)

`scale_gate.py` is the compile-scale CI harness for the Lang scaffold. It
generates a deterministic package corpus with [`gen.py`](gen.py), times three
incremental `build/lang check <root> --json` scenarios, asserts correctness
and incremental behavior, optionally compares against
[`spec/budgets.toml`](../../spec/budgets.toml) `[compile.targets]`, and writes
a schema-version-1 JSON receipt.

```
benchmarks/scale/
  gen.py             deterministic synthetic corpus generator (read-only here)
  scale_gate.py      this harness
  test_scale_gate.py stdlib unittest self-tests
  README.md          this file
```

See [`docs/scale.md`](../../docs/scale.md) for the fuller design/limitations
write-up, and [`plan/07-benchmarks.md`](../../../plan/07-benchmarks.md) /
[`plan/02-targets.md`](../../../plan/02-targets.md) §3.1 for the targets.

## Quick start

From the `lang/` scaffold root:

```sh
make                         # build build/lang if needed
python3 benchmarks/scale/scale_gate.py --quick \
  --bin build/lang --workdir /tmp/lang-scale-quick --json /tmp/lang-scale.json
python3 benchmarks/scale/test_scale_gate.py -v
```

Exit codes: `0` pass, `1` gate/assertion failure (budget overrun or failed
sanity/incremental assertion; receipt still written), `2` usage/setup/tooling
error (missing binary, bad budgets, generator failure, malformed `lang check`
JSON, large-corpus refusal).

## Modes and arguments

| Mode | Default corpus | Notes |
|---|---|---|
| `--quick` (default) | 20,000 LOC / 4 packages | CI smoke; correctness + incremental sanity only |
| `--standard` | 1,000,000 LOC / 20 packages | Use with `--gate` to enforce `incremental_check_1m_loc_ms` |
| `--full` | 100,000,000 LOC / 4000 packages | Explicit opt-in only; 100M budgets apply with `--gate` when run |
| custom `--loc` | `max(1, loc // 25000)` packages unless `--packages` set | CLI override; no mode flags selects custom shape |

Other flags:

- `--packages N`, `--topology {linear,wide,deep,mix}`, `--profile
  {monomorphic,generic,mixed}`, `--seed N` (defaults: topology `mix`, profile
  `mixed`, seed `1`).
- `--workdir DIR` (default `build/scale-gate`): scratch directory; the harness
  replaces `DIR/corpus` and `DIR/store`, generates into `DIR/corpus`, and sets
  `LANG_STORE=DIR/store`.
- `--bin PATH` (default `build/lang`; relative paths also resolve against the
  `lang/` root).
- `--budgets PATH` (default `lang/spec/budgets.toml`).
- `--json PATH`: write the deterministic receipt (sorted keys, no timestamps
  or scratch paths).
- `--gate` / `--budgets-gate`: enable `[compile.targets]` enforcement **only
  when the corpus LOC matches a budgeted scale** (1M or 100M). Quick/other
  sizes remain measurement-only under `--gate`.
- `--allow-large`: permit corpora above 5,000,000 LOC. Without `--allow-large`
  or explicit `--full`, >5M LOC is refused with exit `2` before generation.
- `--timeout S`: optional per-check timeout in seconds (`0` = none).

## Scenarios

1. **cold check** — fresh corpus and empty `LANG_STORE`; all files must be
   checked (`files_checked == files_total`, `files_cached == 0`, exit `0`,
   `ok == true`).
2. **warm no-op** — same store, no source changes; JSON must report
   `files_checked == 0` and `files_cached == files_total`.
3. **leaf body edit** — deterministic change of one numeric literal inside a
   function body in the leaf package `pkg_0000` (first `.lore` file, first
   non-comment numeric literal); JSON must report `files_checked == 1` and
   `files_cached == files_total - 1`. If the driver rechecks a different
   number, the harness fails with an explicit message instead of accepting it.
4. **Quick sanity** — `warm_check_ms < cold_check_ms`. There is no absolute
   millisecond budget without `--gate` on a budgeted scale.

A `pub` signature edit scenario is **not** measured yet: `gen.py` currently
emits no `pub` declarations. Only the leaf body edit is timed; this limitation
is explicit in the receipt/scenarios and docs.

## Corpus shapes and compatibility normalization

`gen.py` produces package directories `pkg_NNNN/` with `lang.toml`,
`src/mod_NNN.lore`, an `import pkg_...;` edge in the first module of dependent
packages, and deterministic code-shaped blocks:

- topologies: `linear` (chain), `wide` (fan-out from `pkg_0000`), `deep`
  (binary tree), `mix` (deterministic mix);
- profiles: `monomorphic` (loops/branches), `generic` (generic struct/fn),
  `mixed` (alternating).

The generator output in this scaffold is not directly checkable by the current
parser/driver: it emits C-style `for (u64 i = 0; i < 3; i = i + 1)` loops
(the parser accepts `for x in iter`), manifests point `entry` at
`src/mod_00.lore` while files are named `src/mod_000.lore`, and there is no
workspace-root manifest for cross-package `import pkg_NNNN;` resolution when
checking the corpus root. `scale_gate.py` therefore applies a small,
deterministic, idempotent compatibility pass after `gen.py` (without editing
`gen.py`):

- fix `entry = "src/mod_00.lore"` to `src/mod_000.lore` when only the
  three-digit filename exists;
- add a root `lang.toml` listing each package as a path dependency (only if
  absent);
- rewrite the generated C-style loop header/tail into `u64 i = 0; while (i <
  3) { ...; i = i + 1; }` (only when the exact generated pattern is present).

For the quick 20,000-LOC shape this yields 48 `.lore` files and 21,327 actual
lines (the 2-line-per-block loop rewrite makes actual lines slightly above the
20,000 target). The pass becomes a no-op if `gen.py`/the driver are aligned
later.

## Receipt schema and budgets

Receipt (`schema_version == 1`, `kind == "scale-gate"`), key-sorted JSON:

```json
{
  "schema_version": 1,
  "kind": "scale-gate",
  "loc": 20000,
  "packages": 4,
  "topology": "mix",
  "profile": "mixed",
  "host": {"platform": "...", "machine": "x86_64",
           "processor": "unknown", "cpu_count": 12},
  "scenarios": {"cold_check_ms": 31.979, "warm_check_ms": 6.911,
                "leaf_edit_check_ms": 7.312},
  "counts": {"cold_files_checked": 48, "warm_files_checked": 0,
             "edit_files_checked": 1},
  "budgets": {"file": "spec/budgets.toml", "compile_targets": {},
              "scale": null, "gate_requested": false,
              "enforced": false, "checks": [], "ok": true},
  "ok": true
}
```

Where budget checks apply (only when `--gate` is set **and** `--loc` is within
1% of a target scale):

| Corpus scale | Scenario timed | Budget key (`spec/budgets.toml`) |
|---|---|---|
| 1M LOC | `leaf_edit_check_ms` | `incremental_check_1m_loc_ms` = 20 ms |
| 100M LOC | `cold_check_ms` | `cold_check_100m_loc_s` = 3 s |
| 100M LOC | `warm_check_ms` | `noop_check_ms` = 10 ms |
| 100M LOC | `leaf_edit_check_ms` | `incremental_check_100m_loc_ms` = 100 ms |

`hello_check_ms` is not measured by this corpus gate, `incremental_check_100m_sig_ms`
is not measured because there are no `pub` signatures, and build/test-selection/
parallel-scaling budgets from `plan/02-targets.md` §3.1 are out of scope for
this harness. Budgets are loaded with `tomllib`; missing/malformed tables are
setup errors (exit `2`).

## Measured quick-mode baseline on this host

Command actually run from `lang/`:

```sh
python3 benchmarks/scale/scale_gate.py --quick \
  --bin build/lang --workdir /tmp/lang-scale-quick --json /tmp/lang-scale.json
```

Host: Linux x86_64, 12 logical CPUs (Intel i5-11400H, 6 cores/12 threads),
15 GiB RAM, current load ~0.9. Result: `PASS` in one quick-mode trial (local
receipt `/tmp/lang-scale.json`, not committed):

| Scenario | Time | files_checked |
|---|---:|---:|
| cold check (fresh store) | 31.979 ms | 48 |
| warm no-op (same store) | 6.911 ms | 0 |
| leaf body edit (same store) | 7.312 ms | 1 |

No `--gate` absolute budgets were enforced; these are local smoke numbers,
not headline compile-scale claims. An earlier identical run measured
30.908 / 6.492 / 6.953 ms, illustrating normal run-to-run noise.

## Tests

```sh
python3 benchmarks/scale/test_scale_gate.py -v
```

11 tests (~0.6 s here): pure `compare_budget` boundary tests, 1M/100M/quick
budget-selection tests, failing-budget synthetic scenarios, and real-binary
CLI integration on a 12k-LOC corpus (receipt determinism, warm `checked == 0`,
edit `checked == 1`, quick `--gate` no-budget behavior, missing binary exit
`2`, missing budgets exit `2`, >5M LOC refusal without `--allow-large`).
Integration tests skip if `build/lang` has not been built.

## Limitations

- No 64+ core machine here: 100M cold/incremental budgets from
  `plan/02-targets.md` target a 64–128-core workstation and cannot be
  validated on this host; `--full` is opt-in and not run for CI.
- Checks only: builds, test selection, incremental test runs, and 1→64-core
  parallel scaling are not measured.
- No `pub` signature edit, no whitespace-only edit, and no mid-chain/root
  topology edit scenario yet.
- One trial per scenario (no median over runs) and no PMU/load-average fields
  in the receipt; quick numbers include process startup and are noisy.
- The generator compatibility normalization is a scaffold bridge, not a
  replacement for fixing the generator/driver grammar alignment.
