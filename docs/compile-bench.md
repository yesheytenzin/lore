# Compile-Speed Benchmark Harness

`benchmarks/compile/compile_bench.py` compares Lore's compile latency and peak
RSS with pinned C (`gcc`, `clang`), Go (`go`), and Rust (`rustc`, `cargo`) on a
small deterministic parity corpus. It is Python 3 stdlib only, fails loudly
when a required tool is missing or has the wrong pinned version, verifies exact
stdout parity by executing every produced binary, and writes a schema-version-1
JSON receipt with median/p95/variance statistics.

This harness is complementary to the `lang check`-only synthetic compile-scale
gate in [`scale.md`](scale.md). It has two modes:

- the default small parity corpus measuring clean/warm/incremental/multi-module
  programs across pinned Lore/C/Go/Rust tools, one-file/root/import/whitespace
  edits, and a capped Lore `1..N`-job `lang build` scaling curve;
- `--scale`, a build-scale mode with a streaming deterministic synthetic
  multi-module package generator (`scale_corpus.py`, exact module/line control
  up to the 100M-LOC target without a committed fixture), clean/incremental/
  root/import/whitespace scenarios, and an N-module `--jobs 1..N` parallel
  scaling curve capped at `--max-jobs` (hard ceiling 64). It refuses missing
  tools and oversubscription loudly, records per-point wall/CPU/peak-RSS
  median/p95/variance, and verifies byte-identical stdout and emitted
  executables.

`scale_budgets.json` stores proposed thresholds for compile-speed claims.
Normal CI and plain `--scale` runs never enforce host-dependent timing
thresholds. The separate `--scale-gate` pinned-host mode enforces them only on
a host meeting the configured qualification requirements (>=64 logical CPUs
and >=64 GiB RAM for the 100M-LOC claim); on any other host it exits `2` with
an explicit `claimed=false`/`not-claimed` status. No 100M-LOC or 64-core run
has been executed in this worktree, and no compile-speed claim is made.

## Layout

```
benchmarks/compile/
  compile_bench.py        harness, measurement, scale mode, claim status
  scale_corpus.py         streaming deterministic synthetic package generator
  scale_budgets.json      pinned-host claim thresholds + qualification shape
  test_compile_bench.py   stdlib unittest suite (pure + real-tool integration)
  toolchains.json         pinned compiler versions for lang/gcc/clang/go/rustc/cargo
  results/quick-seed1.json        recorded small parity receipt (dev host)
  results/scale-quick-seed1.json  recorded 8x400-LOC scale smoke receipt
  results/claim-status.json       explicit claimed=false/not-claimed status
```

## Quick start

From the repository root:

```sh
make                                     # build build/lang
make compile-bench                       # quick preset -> build/compile-bench.json
python3 benchmarks/compile/compile_bench.py --status --json /tmp/compile-status.json
python3 benchmarks/compile/test_compile_bench.py -v
```

Other examples:

```sh
# explicit quick run and custom corpus shape
python3 benchmarks/compile/compile_bench.py --quick --seed 1 \
  --workdir /tmp/compile-bench --json /tmp/compile-bench.json

# small ad-hoc run (cap the 1..N-job scaling curve at 4)
python3 benchmarks/compile/compile_bench.py \
  --runs 3 --warmups 1 --modules 4 --funcs-per-module 2 --max-jobs 4 \
  --workdir /tmp/compile-bench --json /tmp/compile-bench.json

# compile-scale smoke (8 modules x 400 lines = 3,200 module LOC)
make compile-scale
python3 benchmarks/compile/compile_bench.py --scale --scale-quick \
  --workdir /tmp/compile-scale --json /tmp/compile-scale.json

# custom synthetic package / explicit scaling jobs
python3 benchmarks/compile/scale_corpus.py --modules 16 \
  --lines-per-module 500 --seed 7 --out /tmp/pkg-a
python3 benchmarks/compile/compile_bench.py --scale \
  --scale-modules 16 --scale-lines-per-module 500 \
  --runs 3 --warmups 1 --scale-jobs 1,2,4,8 \
  --workdir /tmp/compile-scale --json /tmp/compile-scale.json

# explicit not-claimed status + pinned-host gate (refuses unqualified hosts)
python3 benchmarks/compile/compile_bench.py --claim-status \
  --json /tmp/claim-status.json
python3 benchmarks/compile/compile_bench.py --scale --scale-gate --scale-full \
  --workdir /data/compile-scale-100m --json /tmp/compile-scale-gate.json
```

Exit codes: `0` pass, `1` benchmark failure (compile failure, timeout, output
mismatch, or pinned-host gate threshold failure; receipt still written),
`2` usage/setup/toolchain/qualification error (missing binary, unparsable
version, pin mismatch, malformed manifest, invalid options, oversubscription,
or `--scale-gate` on an unqualified host/scale shape; the qualification status
JSON is still written). The workdir is scratch and is replaced at the start of
a run.

## Deterministic machine metadata and regression budgets

Both small and scale modes use the shared `benchmarks/harness/hostmeta.py`
metadata (`system`, `release`, `platform`, `machine`, `cpu_model`,
`cpu_vendor`, `cpu_count`, `cpu_flags_sha256`, `memory_gib`, `page_size`,
`libc`, and `fingerprint_sha256` over stable hardware/OS fields; no
timestamps/hostnames/paths). `scale_budgets.json` accepts an optional
`qualified_host.host_fingerprint` SHA-256; when present the pinned-host gate
also refuses any other machine fingerprint.

`benchmarks/compile/regression_budgets.json` (`kind:
"pinned-host-regression-budgets"`, `claim_status: "not-claimed"`) defines
same-machine no-regression budgets for the small harness and its scaling
curve: `max_wall_median_ratio=1.15`, `max_wall_p95_ratio=1.30`,
`max_cpu_median_ratio=1.20`, `max_rss_median_ratio=1.10`,
`max_variance_ratio=2.0`, with host qualification shape
(`min_logical_cpus=8`, `min_memory_gib=8.0`, `require_host_fingerprint=true`).

```sh
# record a baseline only on a qualified host from a successful run
python3 benchmarks/compile/compile_bench.py --quick \
  --write-regression-baseline /tmp/compile-baseline.json --json /tmp/run.json
# fail on regression, wrong host, or unqualified host before running
python3 benchmarks/compile/compile_bench.py --quick \
  --regression-gate /tmp/compile-baseline.json --json /tmp/run.json
```

The baseline embeds host metadata/fingerprint, pinned toolchain versions,
seed/config/corpus hashes, and per-scenario/tool + per-scaling-job
median/p95/variance wall/CPU/RSS metrics. Evaluation compares all families
against the configured ratios, requires exact seed/config/corpus/toolchain
agreement, and returns `passed`/`failed`/`not-claimed` (unqualified host or
fingerprint mismatch). No pinned-host regression baseline is committed for
this 12-CPU shared host, so no speed claim is derived from it; self-tests
cover pass/fail/not-claimed and the CLI refuses a mismatched host with exit
`2` before running.

## Toolchains and fail-loud policy

`benchmarks/compile/toolchains.json` pins all six required tools to exact
version tokens:

| Tool | Binary | Version command | Pinned version |
| --- | --- | --- | --- |
| Lore | `build/lang` (or `--lang-bin`) | `version` | `0.0.1-scaffold` |
| C | `gcc` | `--version` | `16.2.1` |
| C | `clang` | `--version` | `23.1.7` |
| Go | `go` | `version` | `go1.27.5` |
| Rust | `rustc` | `--version` | `1.100.1` |
| Rust | `cargo` | `--version` | `1.100.1` |

Every required tool must be present on `PATH` (or be the executable named by
`--lang-bin`) and its parsed version must equal the pin. There is no silent
skip: a missing tool, failed version command, unparsable output, or mismatch
prints an actionable error and exits `2`.

`--status` emits a standalone JSON status document (`kind:
"compile-bench-status"`, `schema_version: 1`) with `ok`, per-tool `available` /
`version` / `pinned` / `pinned_version` / `binary` fields, and `missing`,
`mismatched`, `errors` lists:

```json
{
  "schema_version": 1,
  "kind": "compile-bench-status",
  "ok": true,
  "tools": {
    "gcc": {"available": true, "binary": "gcc", "pinned": true,
            "pinned_version": "16.2.1", "version": "16.2.1"}
  },
  "missing": [],
  "mismatched": [],
  "errors": []
}
```

Updating a toolchain version is an explicit edit to `toolchains.json` (and the
docs/receipt baseline), not an automatic acceptance.

## Corpus and exact output parity

The generator is deterministic in `--seed` with parameters `--modules`
(default 4 quick / 6 standard) and `--funcs-per-module` (default 2 quick / 4
standard). Each logical function is a bounded `u64` transform:

```
y = x + a; y = y ^ (y >> 7); y = y + b;
if y > c { y = y - d } else { y = y + e }
```

with constants derived from SHA-256 of `(label, seed, function_index)`. The
root applies all `modules * funcs_per_module` functions in order and prints one
decimal integer. Generated programs exist in equivalent single-file and
multi-module shapes:

- single-file: one source file with all functions plus the print entry point;
- multi-module: `part_0` … `part_{M-1}` dependency chain (`part_m` calls
  `part_{m-1}`'s public entry), with root `main` calling the last part.

Per-language shapes:

- **Lore**: `.lore` files; multi-module uses `import part_N;` and `pub fn`.
  Builds with `lang build` (direct backend, default `-O0`).
- **C**: `.c` files; multi-module uses `extern` declarations across
  translation units. Clean builds `gcc`/`clang -std=c11 -O0` in one compiler
  driver invocation; multi-module incremental precompiles objects then times a
  single driver invocation that compiles the edited module and links the other
  objects.
- **Go**: single `main.go` or a `go.mod` module with `partN` packages and a
  root `main`. Uses `go build -buildvcs=false` with `CGO_ENABLED=0`,
  `GOPROXY=off`, `GOTOOLCHAIN=local`, and an isolated `GOCACHE`. The template
  cache is prewarmed once with an equivalent `fmt` probe (untimed) so clean
  trials reuse the Go standard library cache but not corpus package results.
- **Rust (`rustc`)**: `main.rs` with `mod part_N;` files; `rustc --edition=2021
  -C opt-level=0`. Warm/incremental scenarios enable `-C incremental=<dir>`.
- **Rust (`cargo`)**: stdlib-only `Cargo.toml` (`[workspace]`, no
  dependencies) and `src/main.rs` / `src/part_N.rs`; `cargo build --offline
  --quiet` with `CARGO_NET_OFFLINE=true` and a fresh target directory per
  trial.

The Python reference implementation computes the expected integer for the
original and edited variants. Every timed compile is followed by executing the
produced binary (outside the timed measurement) and requiring exit code `0`
and byte-identical stdout (`"<integer>\n"`). `--json` receipts record the
expected output, its SHA-256, the per-run output SHA-256, and an explicit
`output_matches` flag. Any mismatch is a benchmark failure.

## Scenarios

| Scenario | Preparation | Timed operation |
| --- | --- | --- |
| `single_clean` | Fresh directory, isolated caches (Go template copied) | Clean compile of one source file |
| `single_warm` | Create a fresh copy of the original corpus and build it untimed | Rebuild the unchanged source (warm tool caches / OS cache; Go/cargo can be no-op cache hits) |
| `single_incremental` | Build original untimed, then change one constant in `step_0` | Rebuild the edited single file |
| `multi_clean` | Fresh directory, isolated caches | Clean compile of all modules and root |
| `multi_incremental` | Build original untimed, then change one constant in the first step of the last module (one-file edit) | Rebuild using the tool's incremental path: C recompiles one object and links the rest; Go/cargo reuse caches; `rustc` uses incremental state; Lore rebuilds from source |
| `single_whitespace` | Build original untimed, then append a whitespace-only comment line to the single root file | Rebuild the edited root (same expected stdout) |
| `multi_root_edit` | Build original untimed, then change the root `main` initial constant (`init -> (init+1)%1000`) | Rebuild the edited root (expected stdout changes deterministically) |
| `multi_import_edit` | Build original untimed, then edit only the root import/include/module block (Lore adds a second alias import, C swaps its two `#include` lines, Go swaps import order, Rust swaps module declaration order) | Rebuild the edited root (same expected stdout) |

Each scenario/tool performs `--warmups` untimed full iterations (setup +
timed compile + parity check discarded) followed by `--runs` timed iterations.
Every timed iteration gets a fresh trial directory so caches cannot leak across
iterations.

## N-module parallel build and 1→N core scaling

Every run also records a Lore-only scaling receipt (`receipt.scaling`,
independent of the cross-language scenarios) over the same generated
multi-module corpus. `--max-jobs N` (default `64`) caps the curve; the job
list is deterministic powers of two from `1` up to `min(os.cpu_count(),
max_jobs)` plus the capped core count if not a power of two (for example 12
available cores capped at 64 gives `[1, 2, 4, 8, 12]`, and 128 available
cores gives `[1, 2, 4, 8, 16, 32, 64]`). Each point builds the
N-module corpus with `lang build ... --jobs J`, runs `--warmups` + `--runs`
fresh trials, checks exact stdout parity, and records
`summary.wall_ms`/`cpu_ms`/`maxrss_kb` (median, p95, nearest-rank, variance,
stdev, min, max) and raw runs. The emitted executable SHA-256 must be
identical across every run and every `J`, and `parallel_build` summarizes the
capped `J` point (jobs, modules, output parity, binary identity, summary,
raw runs). The receipt's `status.scaling_ok` is true only when every point
passes parity and all binaries are byte-identical; failure is a benchmark
failure. No scaling speedup claim is made (the full 1→64 target still needs a
64-core host). Lore's `lang build` now has a persistent deterministic build
cache (see `docs/build.md`); the existing recorded receipts were produced
before the cache landed and still measure warm-process/OS-cache rebuilds, so
their timings are not an incremental-reuse claim.

## Receipt schema and statistics

`--json PATH` writes key-sorted, indented JSON (`schema_version: 1`, `kind:
"compile-bench"`). No timestamps, scratch paths, or absolute home paths are
written; the corpus source hashes, tool versions, commands (with placeholders
such as `<lang>`, `<fresh-template-copy>`, `<trial>`), host shape, and static
configuration reproduce across runs, while timing fields naturally vary.

Top-level fields:

- `ok`, `mode` (`quick`/`standard`), `seed`, `config` (`runs`, `warmups`,
  `modules`, `funcs_per_module`, `funcs_total`, `timeout_s`, `max_jobs`);
- `corpus`: deterministic `single_source_sha256` and `multi_source_sha256`
  per tool, `scenario_source_sha256` per scenario/tool, and
  `expected_stdout_sha256` / `expected_stdout` per scenario;
- `host`: deterministic machine metadata (`platform`, `system`, `release`, `machine`, `processor`, `cpu_model`, `cpu_vendor`, `cpu_count`, `cpu_flags_sha256`, `memory_gib`, `page_size`, `libc`, `fingerprint_sha256`);
- `tools`: probed version/pin status per tool;
- `scenarios`: for each scenario and tool, `ok`, `command`, `env`,
  `source_lines`, `expected_stdout_sha256`, `output_matches`, `raw_runs`, and
  `summary`:
  - `wall_ms`, `cpu_ms`, `maxrss_kb`: each with `median`, `p95`
    (nearest-rank), `variance` (sample variance), `stdev`, `min`, `max`;
  - `lines_per_second_median` (source lines / median wall time);
- `comparisons`: per scenario and non-Lang tool, `wall_ratio_vs_lang`
  (`rival_median / lang_median`, > 1 means Lang is faster) and
  `rss_ratio_vs_lang` (`lang_rss / rival_rss`, < 1 means Lang uses less RSS);
- `scaling`: `ok`, `tool`, `available_cores`, `max_jobs`, `capped_jobs`,
  `jobs`, `modules`, `expected_stdout_sha256`, `parallel_build`,
  `binary_identical_across_jobs`, `output_matches`, `curve` (per-job receipts
  with full wall/CPU/RSS summaries), and `reasons`;
- `status`: embedded `compile-bench-status` document (`ok`,
  `all_tools_available`, `all_versions_pinned`, `parity_ok`, `scenarios_ok`,
  `scaling_ok`, `fastest_wall_tool`);
- `reasons`: deterministic failure details (empty on pass).

Wall time uses the monotonic clock; CPU time and peak RSS come from `os.wait4`
(child `ru_utime`/`ru_stime`/`ru_maxrss`). Timed compile commands are direct
tool invocations (no shell wrappers); setup commands are untimed and fail
loudly.

## Compile-scale mode (`--scale`)

### Synthetic package generator (`scale_corpus.py`)

`scale_corpus.py` streams a deterministic Lore package to disk:

```
src/main.lore        root importing part_{M-1}, printing one u64
src/part_0.lore      module 0: run_0 + step functions
...
src/part_{M-1}.lore  imports/calls part_{M-2}, run_{M-1} + step functions
```

Every module file has exactly `--lines-per-module` lines (deterministic u64
`step_*` functions, `pub fn run_<m>`, and deterministic trailing comment lines
to hit the exact target); the root has 7 lines. Thus `M` modules x `L` lines
targets exactly `M*L` module LOC and `M*L + 7` source lines, with
`M=4000, L=25000` matching the 100M-LOC target without a committed fixture.
All bytes are a pure function of `(seed, module, function/line index)`;
`--check-same A B` compares full trees hierarchically, and `--edit
{value,root,import,whitespace}` emits the deterministic edit variants. The
CLI refuses corpora above 5,000,000 LOC unless `--allow-large` is passed;
the harness has an explicit `--scale-full` mode for the 100M shape so an
accidental invocation never silently starts a massive build.

Generator edit semantics:

- `value`: changes one numeric constant in the first step of the last module
  (same line count, expected stdout changes);
- `root`: changes the root `print_u64` initializer (`init -> (init+1)%1000`,
  expected stdout changes);
- `import`: adds an alias import line to the root (expected stdout unchanged);
- `whitespace`: appends a comment-only line to the root (expected stdout
  unchanged).

### Harness scenarios and scaling

`--scale` generates one base package per run, then hardlinks/copies a fresh
trial tree per timed iteration so source files stay immutable while build
outputs/caches are isolated. Scenarios are `clean`, `incremental`,
`root_edit`, `import_edit`, and `whitespace_edit`; all use
`lang build src/main.lore -o app --jobs 1`. `incremental`/edit scenarios build
the base tree untimed, apply exactly the declared edit file set, then time the
rebuild. Every run executes the produced binary and requires exit `0` and
byte-identical stdout; repeated runs within a scenario and every scaling point
must emit the same executable SHA-256. The scaling curve builds the package
with `--jobs J` for deterministic powers of two from `1` up to
`min(available_cores, max_jobs)` plus the capped core count. `--max-jobs` is
capped at 64 (values outside `1..64` fail setup); `--scale-jobs` accepts an
explicit strictly-increasing list starting at 1 and refuses any entry above
available cores or 64 as oversubscription. Every point records `wall_ms`,
`cpu_ms`, and `maxrss_kb` summaries with median, nearest-rank p95, sample
variance, stdev, min, max, `lines_per_second_median`, raw runs, artifact hashes,
and output/artifact parity flags.

Presets: `--scale-quick` (default) uses `8` modules x `400` lines, `runs=2`,
`warmups=0`; `--scale-full` uses `4000` modules x `25000` lines = 100M module
LOC, `runs=1`, `warmups=0`, and requires `--max-jobs 64` / a 64-core host for
the pinned-host gate. `--scale-modules`/`--scale-lines-per-module` override the
shape; custom shapes above 5M LOC require `--allow-large` or `--scale-full`.
Scale mode probes the pinned `lang` toolchain (missing binary or version
mismatch exits `2`); it does not run the C/Go/Rust comparison matrix (that is
the default small harness mode).

### Budgets and pinned-host claim gate

`scale_budgets.json` (`schema_version=1`, `kind="compile-scale-budgets"`)
holds:

- `qualified_host`: `min_logical_cpus=64`, `min_memory_gib=64.0`;
- `required_scale`: `modules=4000`, `lines_per_module=25000`,
  `target_loc=100000000`, `max_jobs=64`, `scaling_jobs=64`;
- `scenarios` and `thresholds` (`clean_wall_ms_max=10000`,
  `incremental/root_edit/import_edit/whitespace_edit_wall_ms_max=500`,
  `*_maxrss_kb_max=8388608`, `parallel_speedup_min=40`), mirroring the
  development-build/parallel targets
  in `spec/budgets.toml` and `plan/02-targets.md`.

Malformed/missing budget files are setup errors. Plain `--scale` always
records `claim.claimed=false`, `claim.status="not-claimed"`, and
`budgets.gate_requested=false`; it never enforces timing thresholds on shared
hosts. `--scale-gate` (pinned-host gate mode) first checks host qualification
and the required scale shape. On refusal it writes a
`compile-scale-claim-status` JSON (`claimed=false`, `status="not-claimed"`,
explicit reasons) and exits `2` before generating the corpus. On a qualified
host with the required shape it evaluates all scenario wall/RSS checks,
required-scale matching, parallel speedup at the configured jobs, and artifact
identity; `claim.status` becomes `passed`/`claimed=true` only if every check
passes, otherwise `failed` with reasons and exit `1`. `--claim-status` emits
the standalone explicit status document (`claimed=false`,
`status="not-claimed"`) and is committed at
`benchmarks/compile/results/claim-status.json`.

On the current 12-logical-CPU / ~15 GiB development host the committed claim
status is `not-claimed` (requirements and reasons are in the JSON); no
100M-LOC build or 64-core gate was run.

### Measured compile-scale smoke receipt (development host)

```sh
python3 benchmarks/compile/compile_bench.py --scale --scale-quick --seed 1 \
  --workdir /tmp/compile-scale-quick \
  --json benchmarks/compile/results/scale-quick-seed1.json
```

Receipt: [`benchmarks/compile/results/scale-quick-seed1.json`](../benchmarks/compile/results/scale-quick-seed1.json).
Host: Linux x86_64, 12 logical CPUs, 15.33 GiB RAM, deterministic host
fingerprint `43c782c90b1e893d...` (shared/noisy development host); 8 modules x
400 lines (3,200 module LOC / 3,207 source lines); `PASS`, exit `0`, all five
scenarios and scaling points `[1,2,4,8,12]` output/artifact identical;
`claim=not-claimed` because this is a measurement-only run. Median wall ms on
the refreshed shared-host receipt: clean 153.238, incremental 159.195, root
155.497, import 154.517, whitespace 155.168; scaling medians 155.051 (jobs 1),
155.148 (2), 153.663 (4), 157.083 (8), 171.591 (12) with ~29 MiB peak RSS.
This tiny smoke corpus is dominated by process startup and host noise on the
shared host and demonstrates correctness/receipt shape only; it is not a
threading speedup or 100M-LOC claim.

## Measured quick baseline (development host, shared/noisy)

Command:

```sh
python3 benchmarks/compile/compile_bench.py --quick \
  --workdir /tmp/compile-bench \
  --json benchmarks/compile/results/quick-seed1.json
```

Receipt: [`benchmarks/compile/results/quick-seed1.json`](../benchmarks/compile/results/quick-seed1.json).
Host: Linux x86_64, 12 logical CPUs (`11th Gen Intel(R) Core(TM)
i5-11400H @ 2.70GHz`), 15.33 GiB RAM, deterministic host fingerprint
`43c782c90b1e893d...`. The refreshed run overlapped other CPU-heavy jobs on
the same shared desktop host, so the single quick receipt has large variance
and outliers (for example the `single_clean`/`single_incremental` Lore and Go
medians/p95s are visibly inflated). It is retained as an honest noisy smoke
receipt, not a headline performance claim.

Quick preset: seed `1`, `modules=4`, `funcs_per_module=2`, `runs=3`,
`warmups=1`, `max_jobs=64` (12 available cores → jobs `1/2/4/8/12`); all six
tools present and pinned; `PASS`, exit `0`, parity `true` for every
tool/scenario and every scaling point; Lore executables byte-identical across
all jobs.

Median wall ms (p95 in parentheses) from that receipt:

| Scenario | lang | gcc | clang | go | rustc | cargo |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| single_clean | 232.27 (234.23) | 29.00 (30.14) | 38.52 (39.31) | 388.12 (464.35) | 48.85 (52.18) | 78.74 (79.20) |
| single_warm | 148.04 (154.68) | 29.14 (29.78) | 39.29 (42.91) | 26.24 (28.49) | 41.29 (44.04) | 12.90 (13.09) |
| single_incremental | 258.30 (623.09) | 29.04 (30.14) | 39.24 (40.41) | 288.55 (423.94) | 51.54 (51.84) | 93.74 (173.91) |
| single_whitespace | 117.93 (119.82) | 29.34 (29.86) | 40.48 (40.68) | 272.01 (322.57) | 49.01 (49.71) | 56.13 (59.10) |
| multi_clean | 116.15 (116.53) | 83.00 (84.82) | 115.58 (122.27) | 160.48 (162.17) | 51.60 (60.98) | 93.64 (109.62) |
| multi_incremental | 133.13 (184.42) | 25.65 (25.72) | 43.70 (45.78) | 142.60 (145.25) | 52.01 (52.53) | 60.27 (61.47) |
| multi_root_edit | 113.79 (114.81) | 26.61 (27.70) | 40.43 (45.18) | 119.90 (122.22) | 52.01 (54.83) | 66.61 (74.92) |
| multi_import_edit | 113.47 (114.00) | 26.91 (30.49) | 40.02 (42.04) | 108.72 (110.64) | 46.63 (58.38) | 59.30 (62.16) |

Peak RSS median (`maxrss_kb`) on `single_clean`: lang ~29 MiB, gcc ~34 MiB,
clang ~83 MiB, go ~63 MiB, rustc ~92 MiB, cargo ~105 MiB. These are local,
noisy observations only; see the limitations below.

Scaling receipt (4-module corpus, 12 available cores, `max_jobs=64`; jobs [1, 2, 4, 8, 12]; exact median/p95/variance for each point is in the committed receipt):

| jobs | wall median ms | p95 ms | variance | peak RSS KiB | binary SHA-256 |
| ---: | ---: | ---: | ---: | ---: | --- |
| 1 | 111.611 | 116.497 | 11.012 | 29452 | identical |
| 2 | 110.859 | 111.300 | 0.407 | 29452 | identical |
| 4 | 111.819 | 115.278 | 4.398 | 29452 | identical |
| 8 | 113.107 | 117.426 | 10.411 | 29452 | identical |
| 12 | 113.806 | 114.515 | 2.306 | 29452 | identical |

The deterministic output/binary-identity checks pass, but this tiny corpus is
dominated by process startup/host load and shows no scaling speedup claim; the
full 1→64-core target needs a 64-core host and larger modules.

## Gate integration

- `make compile-bench` runs the quick preset and writes
  `build/compile-bench.json`; `make compile-scale` runs the scale quick smoke
  and writes `build/compile-scale.json`.
- `scripts/gate.sh` runs `--status --json build/compile-bench-status.json` and
  asserts all six tools are available and pinned, then runs
  `benchmarks/compile/test_compile_bench.py`. The self-test suite includes a
  real-tool integration run (`runs=1`, `modules=2`, `funcs=1`, seed 7) that
  checks schema, parity, all tools/scenarios, comparisons, scaling
  receipts/binary identity, and deterministic corpus hashes. It also covers
  the synthetic generator determinism/large-guard/edits, budget validation,
  claim-evaluation pass/fail/unqualified cases, oversubscription/missing-tool
  fail-loud errors, an unqualified `--scale-gate` exit-2 status check, and a
  small real `--scale` receipt (3 modules x 40 lines, jobs 1/2). No
  host-dependent timing threshold is enforced in gate/CI; the full quick/scale
  timing runs stay explicit targets because they are load-sensitive.
  `scripts/perf-gate.py` remains the deterministic structural regression gate.

## Honest gaps and limitations

- **No speed-superiority or 100M-LOC claim.** Thresholds are configured in
  `scale_budgets.json` and enforced only by the separate pinned-host
  `--scale-gate`; no qualified >=64-core host run has been executed here, and
  `results/claim-status.json` explicitly remains `claimed=false`,
  `status="not-claimed"`. The recorded small parity receipt still does not
  show Lore beating all pinned C/Go baselines, so `task.md` keeps C2/CS-69
  and 64/65 open. Cross-language ratios remain in the default small mode;
  the 100M-LOC scale mode measures Lore only (no C/Go scale comparison yet).
- **Scale mode is a harness, not a completed scale run.** The generator and
  scale harness are deterministic and self-tested on small shapes; the full
  100M-LOC (`--scale-full`) / 64-core gate requires a qualified 64-core,
  64+ GiB host. On this 12-CPU/15 GiB host a 1→64-core curve and the 100M-LOC
  build were intentionally not run. The recorded `scale-quick-seed1.json`
  uses 8x400 LOC and is only a smoke receipt.
- **Toolchain scope.** Only the six pinned tools above are measured. Rust is
  represented twice (`rustc` and `cargo`). Go's standard library is prewarmed
  in an isolated cache template; its template-copy/prewarm cost is untimed.
- **Build semantics differ by language.** C multi-module incremental uses
  separate compilation and a link-only driver invocation; Rust uses
  `-C incremental` in warm/incremental scenarios; Go/cargo benefit from their
  native caches. Lore's `lang build` now has a deterministic native build
  cache (single-source executables and multi-source objects; see
  `docs/build.md`), but the recorded harness receipts predate that cache and
  its fresh-trial scenario layout; no speed-superiority claim is made from
  them. `lang build --jobs N` parallelizes imported-module parsing and
  multi-input native object emit; this harness invokes `lang build` with the
  default `--jobs 1` so its numbers measure the single-worker baseline.
- **Flags.** All tools use fixed development-profile flags (`-O0`/default
  direct, Rust opt-level 0, Go default build). Release/LTO/PGO/min-size builds
  are out of scope here.
- **Host noise.** Shared desktop/CI load is not controlled or recorded in the
  receipt (no PMU counters, pinning, or load-average field). The committed
  quick receipt was collected under concurrent load; use repeated runs on a
  quiet pinned host before drawing conclusions.
- **Single compiler+link measurement.** Peak RSS is the maximum of the timed
  direct child tree as reported by `wait4`; there is no per-phase frontend /
  codegen / link breakdown. The scaling curve currently measures Lore only;
  rival parallel-build harnesses are not included.
