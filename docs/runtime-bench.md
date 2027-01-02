# Runtime / Memory / Binary-Size Benchmark Harness

`benchmarks/runtime/runtime_bench.py` implements a deterministic,
parity-checked runtime, memory/RSS, startup, and binary-size benchmark corpus
comparing Lore with pinned C (`gcc`), Rust (`rustc`), Go (`go`), and Zig (`zig`).
It complements the compile-speed harness in [`compile-bench.md`](compile-bench.md)
and the large compile-scale gate in [`scale.md`](scale.md).

The harness is Python 3.11+ stdlib only (plus the pinned compilers), fails
loudly when a required tool or corpus file is missing or its version does not
match the pin, verifies exact stdout parity against a Python reference for
**every** build profile, and writes a schema-version-1 JSON receipt with
median/p95/variance statistics, peak RSS, binary sizes, startup latency, and an
explicit evaluation of the targets in [`spec/budgets.toml`](../spec/budgets.toml).
It does **not** claim runtime, memory, or binary-size superiority unless the
measured thresholds pass.

## Layout

```
benchmarks/runtime/
  runtime_bench.py       harness, fixtures, allocation probes, launcher, receipts, budget checks
  launcher.c             tiny static fork/wait4 measurement parent (accurate child RSS)
  test_runtime_bench.py  stdlib unittest suite (pure + real all-tool integration)
  toolchains.json        pinned lang/gcc/rustc/go/zig versions
  results/quick-seed1.json  recorded quick receipt on the development host
  hello/   compute/   alloc/   chain/   sort/   matmul/   hash/   json/   strbuild/
    bench.toml           workload category, iterations, description
    expected.txt         committed seed-1 expected stdout (checked by the harness)
    notes.md             algorithm, parity, and per-language notes
    lang/main.lore  c/main.c  rust/main.rs  go/main.go  zig/main.zig
    <tool>/probe.*         untimed allocation-byte probes for alloc/chain/strbuild
```

## Workloads and deterministic fixtures

The seed (`--seed`, default `1`) derives every argument from
`SHA-256("<label>|<seed>")` (same deterministic integer helper as the compile
harness). Arguments are passed on `argv` and are runtime-opaque; the Python
reference computes the expected stdout from the same seed/fixture. For seed 1
the committed `expected.txt` is checked against the reference before any
build, and any mismatch is a setup error.

| Workload | Category | Fixture arguments | Output | What it measures |
| --- | --- | --- | --- | --- |
| `hello` | startup | none | `hello\n` | startup latency, baseline binary size |
| `compute` | runtime | `a` (seed), `n=2,000,000` | final LCG value | hot loop / integer compute |
| `alloc` | memory | `a` (seed), `n=300,000` | XOR accumulator `^ a` | heap allocation/free throughput, allocator RSS |
| `chain` | memory | `a` (seed), `n=200,000` | sum of node values | live-heap growth and traversal (peak RSS) |
| `sort` | runtime | `a` (seed), `rounds=200` | final checksum | 256-element in-place heapsort over seeded values |
| `matmul` | runtime | `a` (seed), `rounds=40` | checksum of result cells | 20x20 f64 matrix multiply |
| `hash` | runtime | `a` (seed), `n=2,000,000` | final 32-bit hash | streaming FNV-1a 32-bit mix loop |
| `json` | runtime | seeded pretty JSON document, `rounds=400` | `total_len total_hash` | JSON validation + compact serialization |
| `strbuild` | memory | `a` (seed), `n=6,000` | `len hash` | immutable string-token append churn |

Same algorithm/data structure in every language (per-workload details live in
each `notes.md`):

- **compute**: `x = (x * 1103515245 + 12345) % 2147483647`, repeated `n` times.
  All intermediates are bounded below `2^63`, so checked and wrapping 64-bit
  arithmetic agree and no overflow trap fires.
- **alloc**: allocate one heap `u64`, store `i + a`, XOR it into the
  accumulator, retire the allocation. The loop then XORs `a` so the result
  depends on both fixture arguments. Escape barriers keep the allocation
  observable in optimizing compilers: C `volatile` pointer sink, Rust
  `std::hint::black_box`, Go package-global pointer sink, Zig volatile global
  pointer. C/Rust/Zig/Lore free/destroy each slot; Go leaves retirement to GC.
- **chain**: build a live singly linked list of `n` nodes holding `i + a`,
  traverse it and print the sum. Nodes remain reachable through the traversal;
  all languages intentionally leave the nodes for process exit (Rust uses
  `mem::forget` to avoid recursive drop; Go relies on GC). This is the
  live-memory/RSS workload.
- **sort**: refill a fixed 256-element `u64` array from the shared LCG,
  heapsort it in place with the same iterative implementation, sum the sorted
  elements, and fold into the modulo-`1000000007` checksum for each round.
- **matmul**: fill two 20x20 `f64` matrices with exact small integers derived
  from the round and seed, compute `C = A * B` with the same row-major
  i/j/k loop, cast exact integer cells to `i64`, and add modulo `1000000007`.
- **hash**: advance the LCG once per iteration, take the low byte, and fold it
  into an FNV-1a 32-bit state (`h = ((h ^ b) * 16777619) & 0xffffffff`).
- **json**: the harness generates a deterministic pretty-printed JSON document
  from the seed (id/name/bools/tags/metrics/values/nested object) and passes
  it as `argv[1]`. Each round validates it and serializes compact JSON
  (whitespace stripped outside strings, token spelling preserved), summing the
  compact length and FNV-1a 32-bit hash. Lore uses `json::validate` +
  `json::compact`; the rivals use an equivalent recursive-descent
  parser/serializer over the same simple ASCII/integer subset.
- **strbuild**: append one of four fixed word tokens selected by the shared
  LCG to an initially empty string, then print the final length and FNV-1a
  32-bit hash. All five implementations use the same immutable-append
  algorithm (new buffer, copy prefix+token, release old), because Lore's
  current string surface has no mutable builder; this is an honest allocation
  workload for that surface, not a best-case builder comparison.

Per-workload deviations and parity notes are in each `notes.md`.

## Deterministic allocation-byte counters

The `alloc`, `chain`, and `strbuild` workloads also ship a per-language
untimed probe (`<tool>/probe.*`) that executes the same workload with a
counter and prints the expected workload stdout followed by one
`alloc_bytes=<N>` line. Probes are built and run in a separate probe directory
**after** all timed runs; the timed binaries and launcher measurement path are
unchanged, so counters cannot corrupt timing. Each probe is executed twice and
must produce byte-identical output or the benchmark fails.

Counter methods (recorded per probe in the receipt as `method`):

| Tool | Method | Reported bytes |
| --- | --- | --- |
| Lore | `lang_rt_heap_alloc_bytes()` runtime counter | allocated block capacity bytes (rounded to 16) |
| C | `--wrap=malloc,--wrap=free` wrapper + glibc `malloc_usable_size` | usable allocator bytes |
| Rust | `#[global_allocator]` wrapper + glibc `malloc_usable_size` | usable allocator bytes |
| Go | `runtime.MemStats.TotalAlloc` delta with GC disabled | runtime allocated bytes |
| Zig | requested payload byte counter around `smp_allocator` allocations | requested payload bytes |

Each probe subtracts its counter snapshot taken after argument parsing, so only
workload allocations are counted. Results are reported per tool and workload
(`allocation_bytes`, `allocation_probe`), per rival comparison
(`alloc_bytes_ratio_vs_lang = lang_alloc / rival_alloc`), in `aggregates`
(`alloc_bytes_ratio_geomean_vs`), in the printed text summary (`allocB=`), and
in the embedded `status.allocation_bytes` / `status.allocation_probe_ok`.
Methods are intentionally labelled and are not treated as identical allocator
internals; `spec/budgets.toml` `max_alloc_bytes_geomean_ratio_vs_rust` is
evaluated when all memory-workload probes are present. Startup allocation
counts (`max_startup_allocations`) remain unmeasured, so the memory
superiority claim remains false.

## Runtime helper fast-path receipt (shared librt)

The shared runtime helpers have a deterministic, parity-gated microbenchmark
that complements the full workload receipt above:

```sh
git show <baseline>:src/runtime/librt_x64.S > /tmp/librt_base.S
python3 tests/runtime/bench_runtime_helpers.py --repeats 5 \
  --baseline-source /tmp/librt_base.S \
  --json benchmarks/runtime/results/runtime-helpers-x64.json
```

The prior slice's receipt at
[`benchmarks/runtime/results/runtime-helpers-x64.json`](../benchmarks/runtime/results/runtime-helpers-x64.json)
records its historical 8-byte-chunk string comparison and allocator fast-path
baseline (`str_eq` 5.42x, `str_cmp` 8.61x, checksum `1878f4cc328ad600`).

The current allocation/copy/synchronization slice extends the driver and
records a new receipt against the immediately preceding HEAD runtime (`HEAD`
sha `ed0984fe...`, source digests and full samples are stored in the JSON):

```sh
python3 tests/runtime/bench_runtime_helpers.py --repeats 7 \
  --baseline-source /tmp/librt_base.S \
  --json benchmarks/runtime/results/runtime-alloc-sync-x64.json
```

[`benchmarks/runtime/results/runtime-alloc-sync-x64.json`](../benchmarks/runtime/results/runtime-alloc-sync-x64.json)
records byte-identical deterministic checksums (`97750c4bc5da4eef`) for the
baseline and current x86-64 runtime across all 7 repeats on the shared/noisy
development host. Timing is informational (configurable-workload nanoseconds,
median of 7 runs), not a superiority claim:

| Runtime family | Baseline median | Current median | Baseline/current |
| --- | ---: | ---: | ---: |
| `str_eq` (32-byte unrolled) | 126.67 ms | 75.00 ms | 1.69x |
| `str_cmp` (32-byte unrolled) | 123.40 ms | 75.98 ms | 1.62x |
| small `memcpy`/`memset` (0..32 B) | 13.56 ms | 7.44 ms | 1.82x |
| large `memcpy` (1..4096 B) | 17.50 ms | 17.68 ms | 0.99x (unchanged path) |
| large `memset` (1..4096 B) | 15.27 ms | 15.24 ms | 1.00x (unchanged path) |
| bounded channel try send/recv (8 B) | 26.65 ms | 17.00 ms | 1.57x |
| uncontended mutex lock/unlock | 28.75 ms | 10.25 ms | 2.80x |
| `str_concat` / alloc-free magazine | 7.00 / 8.97 ms | 5.66 / 8.14 ms | 1.24x / 1.10x (unchanged paths, noise) |

The measured wins come from: 32-byte unrolled equality/ordering loops (with
8-byte and byte tails preserving first-difference ordering); exact-range
small-copy `memcpy`/`memset` specializations for lengths up to 32 bytes and
32-byte streaming loops on AArch64; inline `<= 8`-byte channel payloads
inside ring slots (no per-message heap allocate/free) plus power-of-two ring
index masking while non-power-of-two capacities retain the exact divide
fallback and logical capacity bound; and caching each OS thread's kernel
`gettid` in its TCB so uncontended mutex lock/trylock avoids a syscall.
Long x86-64 copies and `str_concat` retain their `rep movsb`/`rep stosb`
paths. QEMU validates AArch64 correctness but is not timed as a performance
claim.

Correctness/safety coverage:

- `python3 tests/runtime/test_runtime_opt.py` builds
  `tests/runtime/runtime_opt_harness.c` against the current x86-64 runtime and
  checks lengths 0..96, offsets 0..7, canary preservation, concat/allocator
  accounting, realloc/double-free behavior, deterministic repeat output,
  channel caps 1/2/3/5/7/16/37 with typed sizes 1/4/8/12/16/24 (inline and
  heap paths, full/empty `-EAGAIN`, FIFO order, ring wrap, close/destroy and
  live-byte leak accounting), and fork-checked trap/fatal exit codes and
  diagnostics (`R0001`/`R0002`/`R0003` exit 101; assertion/string-overflow
  fatal exit 1).
- `python3 tests/backend/test_runtime_strings.py` checks string
  equality/ordering/concat across lengths 0..129 via default native `lang run`, direct/fast/LLVM
  x86-64, direct/fast AArch64 under QEMU (when available), including
  `--runtime=shared` links, plus trap-code parity (`R0001`/`R0002`/`R0003`)
  across the same backends.
- On the shared-host perf-gate fixture, omitting unused direct x86-64 string
  helper bodies reduced direct `code_bytes` from 2802/2788 to 2451/2437
  bytes and replacing emulated byte loads with `ldrb`/`strb` plus chunk loops
  reduced arm64/fast-arm64 `code_bytes` by 40 bytes. LLVM links the whole
  `librt_x64.S` text and grew by 208 bytes from the runtime changes; the
  perf-gate baselines at HEAD already report pre-existing fast/llvm drift, so
  no perf-gate pass claim is made here.

The SSE2 string-compare slice replaces the shared x86-64 scalar 8-byte chunk
equality/ordering loops with baseline-SSE2 16/32-byte `pcmpeqb`/`pmovmskb`
loops plus the same scalar tails. The deterministic checksum is unchanged
(`97750c4bc5da4eef`) and the timing receipt
[`benchmarks/runtime/results/runtime-string-sse2-x64.json`](../benchmarks/runtime/results/runtime-string-sse2-x64.json)
(9 repeats, baseline extracted from `HEAD:src/runtime/librt_x64.S`) records
`str_eq` 75.59 -> 58.25 ms (1.24x) and `str_cmp` 76.13 -> 59.29 ms (1.22x)
on this shared/noisy host; unrelated helper families stayed within noise
(`memcpy` 1.01x, `memset` 1.02x, `concat` 1.00x, `alloc` 1.01x). No
superiority claim is made; the checksum and cross-backend parity tests gate
correctness.

Limits: these receipts cover x86-64 shared helper timing and cross-backend
string/trap parity only; `tests/runtime/test_librt_receipt.py` separately
checks deterministic 4x4 MPMC channel stress (checksum
`327bc1499b22045c`, identical before/after), allocator coalescing/churn and
GC stats, but there is no separate mutex/futex contention timing receipt yet.
The full nine-workload quick receipt was not regenerated (targeted
after-change checks still show alloc ~13.0 ms, json ~43.2 ms, strbuild
~31.1 ms, so runtime/memory superiority remains false), no formal refinement
proof of the modified assembly/emitters is claimed, and concurrency
contention receipts remain open under OPT-6/OPT-7.

## Deterministic machine metadata and pinned-host regression gate

Every receipt carries deterministic machine metadata from
`benchmarks/harness/hostmeta.py`: OS/kernel (`system`, `release`,
`platform`), CPU (`machine`, `cpu_model`, `cpu_vendor`, `cpu_count`,
`cpu_flags_sha256`), memory (`memory_gib`), page size, libc, and a
`fingerprint_sha256` over the stable hardware/OS fields (no timestamps,
hostnames, paths, or process ids). The same metadata is shared by
`runtime_bench.py`, `compile_bench.py`, and the compile-scale harness.

`benchmarks/runtime/regression_budgets.json` (`kind:
"pinned-host-regression-budgets"`, `claim_status: "not-claimed"`) defines the
same-machine no-regression thresholds:

- `max_wall_median_ratio=1.15`, `max_wall_p95_ratio=1.35`,
  `max_cpu_median_ratio=1.20`, `max_rss_median_ratio=1.10`,
  `max_variance_ratio=2.5`, and `max_alloc_bytes_ratio=1.0` (exact
  allocation-byte regression check);
- host qualification `min_logical_cpus=8`, `min_memory_gib=8.0`,
  `require_host_fingerprint=true`.

An explicit baseline is recorded only from a successful run on a qualified
host with `--write-regression-baseline PATH`; it embeds the host metadata and
fingerprint, pinned toolchain versions, seed, workload/run/warmup config,
fixture hashes, per-workload/tool median/p95/variance wall/CPU/RSS metrics,
and allocation-byte counters. `--regression-gate PATH` refuses an unqualified
host or fingerprint mismatch before running (exit `2`, explicit
`not-claimed`), then compares the fresh receipt and fails on any budget
violation (exit `1`); a matching baseline that passes reports `status:
"passed"`/`claimed: true`. No pinned-host runtime baseline is committed for
this shared/12-CPU host, so no pinned-host runtime regression claim is made;
self-tests cover pass/fail/not-claimed/allocation-regression paths.

## Pinned toolchains and fail-loud policy

`benchmarks/runtime/toolchains.json` pins all five required tools to exact
version tokens:

| Tool | Binary | Version command | Pinned version |
| --- | --- | --- | --- |
| Lore | `build/lang` (or `--lang-bin`) | `version` | `0.0.1-scaffold` |
| C | `gcc` | `--version` | `16.2.1` |
| Rust | `rustc` | `--version` | `1.100.1` |
| Go | `go` | `version` | `go1.27.5` |
| Zig | `zig` | `version` | `0.17.1` |

Missing tools, failed version commands, unparsable version output, pin
mismatches, missing workloads/sources/manifests/`expected.txt`, missing
budgets, or an invalid `--workloads` list print an actionable error and exit
`2`. The measurement launcher must also compile with the pinned `gcc`; failure
is a setup error. There is no silent skip or fallback.

`--status` emits a standalone schema-version-1 JSON status document
(`kind: "runtime-bench-status"`) with `ok`, per-tool `available` / `version` /
`pinned` / `pinned_version` / `binary`, and `missing` / `mismatched` / `errors`
lists. Updating a pin is an explicit manifest edit, not automatic acceptance.

## Build profiles, flags, and parity

Every workload is built in two profiles; both outputs are executed and checked
for exact stdout parity before timing:

| Tool | `release` (timed) | `size` (binary-size profile, parity-checked) |
| --- | --- | --- |
| Lore | `lang build <src> -O3 -o <out>` (direct backend) | `lang build <src> --min-size -o <out>` |
| C | `gcc -std=c11 -O3 <src> -o <out>` | `gcc -std=c11 -Os -s -ffunction-sections -fdata-sections -Wl,--gc-sections` |
| Rust | `rustc --edition=2021 -C opt-level=3 -C lto=fat -C codegen-units=1 -C panic=abort` | same with `-C opt-level=z -C strip=symbols` |
| Go | `go build -trimpath -o <out> main.go` | `go build -trimpath -ldflags=-s -w -o <out> main.go` |
| Zig | `zig build-exe <src> -O ReleaseFast -fstrip -femit-bin=<out>` | `zig build-exe <src> -O ReleaseSmall -fstrip -femit-bin=<out>` |

Go builds use an isolated `GOCACHE` under the workdir, `GOPROXY=off`,
`GOTOOLCHAIN=local`, `GOTELEMETRY=off`, and `CGO_ENABLED=0`. Zig uses
`std.process.Init.Minimal` and `std.os.linux.write` on Linux (Zig 0.17's full
`std.process.Init` pulls in the threaded I/O runtime, which would distort the
tiny startup/size workloads); allocation/chain/strbuild workloads use
`std.heap.smp_allocator`. All timings are direct executable invocations with
no shell wrapper.

## Measurement methodology and launcher

Release binaries are warmed up (`--warmups`, quick: 1) and then run `--runs`
times (quick: 5, standard: 10). Each run goes through the static
`launcher.c` measurement parent:

- `fork` + `execv` (not a large Python `posix_spawn`/`vfork` parent), stdout
  redirected to a scratch file, stderr discarded;
- monotonic wall clock around the child run, `wait4` for child user/sys CPU
  and kernel-reported `ru_maxrss` (KiB);
- configurable timeout with process-group kill (`exit=-9`, `timed_out=true`);
- the captured stdout is compared byte-for-byte on every timed run.

The tiny static launcher matters for peak-RSS honesty: measuring a short-lived
child from a Python parent via `posix_spawn`/`vfork` can charge the Python
parent's resident set (tens of MiB) to the child's `ru_maxrss`, hiding real
small-program RSS differences. The static launcher's child floor is ~256 KiB
on this host.

Statistics per workload/tool: `wall_ms`, `cpu_ms` (user+sys), and `maxrss_kb`
each report `median`, `p95` (nearest-rank), `variance` (sample), `stdev`, `min`,
`max`, plus raw runs. No timestamps, scratch paths, or absolute home paths are
written; paths in commands use placeholders such as `<source>`, `<out>`,
`<lang>`, and `<workdir>/go-cache`.

## Receipt, status, and budget checks

`--json PATH` writes key-sorted indented JSON (`schema_version: 1`,
`kind: "runtime-bench"`). Top-level fields:

- `ok`, `mode` (`quick`/`standard`), `seed`, `config` (`runs`, `warmups`,
  `workloads`, `timeout_s`), deterministic `host` metadata (`platform`,
  `system`, `release`, `machine`, `processor`, `cpu_model`, `cpu_vendor`,
  `cpu_count`, `cpu_flags_sha256`, `memory_gib`, `page_size`, `libc`,
  `fingerprint_sha256`), `tools` (probe entries);
- `fixtures` per workload: `args`, `iterations`, `fixture_sha256`,
  `expected_stdout`, `expected_stdout_sha256` (for `json`, `args[0]` is the
  full seeded pretty-printed document);
- `corpus` per workload: `category` and `sources` paths;
- `workloads.<name>`: `category`, `description`, `iterations`,
  `allocations_per_run`, `args`, expected/stdout hashes, `languages.<tool>`:
  `ok`, `source`, `source_sha256`, `builds.release`/`builds.size` (`ok`,
  `command`, `env`, `binary_size_bytes`, `output_matches`, `output_sha256`),
  `timing` (`runs`, `warmups`, `raw_runs`, `summary.wall_ms`/`cpu_ms`/
  `maxrss_kb`), and for memory workloads `allocation_probe`
  (`command`, `alloc_bytes`, `method`, `deterministic_repeat`,
  `output_matches_workload`) plus `allocation_bytes`;
- `comparisons.<name>.<rival>`: `wall_ratio_vs_lang` (`rival_median /
  lang_median`, >1 means Lore is faster), `rss_ratio_vs_lang` (`lang_rss /
  rival_rss`, <1 means Lore uses less RSS), `alloc_bytes_ratio_vs_lang`
  (`lang_alloc / rival_alloc`, <1 means Lore allocated fewer bytes) for
  memory workloads, and release/size binary-size ratios (`lang_bytes /
  rival_bytes`, <1 means Lore is smaller);
- `aggregates`: geomean ratios vs each rival for wall/RSS/alloc bytes/size/
  release size, `startup_latency_ms` per tool (from `hello`), and
  `runtime_workloads`;
- `budget_checks`: evaluation of `[runtime.targets]`, `[memory.targets]`, and
  `[size.targets]` from `spec/budgets.toml` against the primary Rust rival and
  all timed workloads, with per-check `measured`/`limit`/`ok`, `unmeasured`
  target keys, and `superiority_claims` (`runtime`, `memory`, `binary_size`);
- `status`: embedded `runtime-bench-status` document (`ok` = harness parity,
  `all_tools_available`, `all_versions_pinned`, `parity_ok`, `workloads_ok`,
  `fastest_wall_tool`, `smallest_size_tool`, `startup_latency_ms`,
  `allocation_bytes` per memory workload/tool, `allocation_probe_ok`,
  `superiority_claims`);
- `gate`: `requested` and `ok` (only meaningful with `--gate`), `reasons`.

Exit codes: `0` harness/parity pass (and budget gate pass if `--gate` was
requested), `1` build/parity/timing failure (receipt still written) or
`--gate` with unmet budget targets, `2` setup/toolchain/corpus error.

Budget claims are deliberately conservative:

- `superiority_claims.runtime` requires every benchmark wall ratio vs Rust
  >= `min_ratio_every_benchmark`, geomean >= `min_geomean_ratio`, and loss
  fraction <= `max_loss_fraction`.
- `superiority_claims.memory` requires RSS geomean/any targets **and**
  allocation-byte geomean target to pass, and no unmeasured memory targets.
  Allocation-byte probes are now measured for all memory workloads, but
  startup allocation counts (`max_startup_allocations`) remain unmeasured, so
  that key stays in `unmeasured` and memory superiority is never claimed.
- `superiority_claims.binary_size` requires the freestanding `hello` size
  budget and all `size`-profile geomean ratios vs Zig/Rust/Go to pass.
- `--gate` exit 1 currently matches this honest baseline and is not part of
  the default gate.

## Measured quick baseline (development host, shared/noisy)

Command:

```sh
python3 benchmarks/runtime/runtime_bench.py --quick --seed 1 \
  --workdir /tmp/runtime-quick \
  --json benchmarks/runtime/results/quick-seed1.json
```

Receipt: [`benchmarks/runtime/results/quick-seed1.json`](../benchmarks/runtime/results/quick-seed1.json).
Host: Linux x86_64 (`Linux-7.4.0-1-omarchy-x86_64-with-glibc2.44`),
`11th Gen Intel(R) Core(TM) i5-11400H @ 2.70GHz`, 12 logical CPUs, 15.33 GiB
RAM, deterministic host fingerprint `43c782c90b1e893d...` (shared/noisy
development host). Quick preset: `runs=5`, `warmups=1`; all five tools
available and pinned; `PASS`, exit `0`, exact stdout parity for every
profile/tool/run and deterministic repeated allocation probes. The full
nine-workload quick run took **~100 s** wall time on this host (dominated by
Rust LTO and Zig builds; timed execution itself is mostly the
`chain`/`json`/`strbuild` workloads).

Median wall time in ms (p95 in parentheses):

| Workload | Lang | gcc | rustc | go | zig |
| --- | ---: | ---: | ---: | ---: | ---: |
| `hello` | 0.241 (0.255) | 0.443 (0.446) | 0.545 (0.612) | 0.975 (1.068) | 0.241 (0.347) |
| `compute` | 11.039 (11.741) | 7.901 (7.926) | 7.790 (7.824) | 8.840 (9.011) | 6.640 (6.744) |
| `alloc` | 12.813 (14.005) | 1.833 (1.866) | 2.033 (2.178) | 3.432 (3.481) | 4.698 (5.278) |
| `chain` | 85.264 (85.466) | 4.326 (4.375) | 4.516 (4.955) | 4.442 (4.638) | 3.338 (3.842) |
| `sort` | 14.804 (14.828) | 2.462 (2.538) | 2.308 (2.392) | 3.383 (4.065) | 2.382 (2.626) |
| `matmul` | 5.059 (5.158) | 0.558 (0.571) | 0.655 (0.673) | 1.165 (1.186) | 0.437 (0.439) |
| `hash` | 11.080 (11.705) | 8.379 (8.470) | 7.857 (8.355) | 9.405 (9.797) | 6.720 (6.762) |
| `json` | 36.419 (38.531) | 0.777 (0.793) | 0.753 (0.820) | 1.695 (1.796) | 0.557 (0.563) |
| `strbuild` | 32.209 (33.660) | 1.473 (1.609) | 1.788 (1.823) | 9.708 (11.405) | 1.165 (1.234) |

Median peak RSS in KiB and binary size in bytes (`release` / `size`):

| Workload | Lang RSS / size | gcc RSS / size | rustc RSS / size | go RSS / size | zig RSS / size |
| --- | --- | --- | --- | --- | --- |
| `hello` | 256 / 6264 / 248 | 1664 / 16008 / 14464 | 2128 / 1947152 / 281864 | 1920 / 2337981 / 1507488 | 384 / 227400 / 136520 |
| `compute` | 256 / 111560 / 109376 | 1796 / 16024 / 14472 | 2116 / 1960664 / 285424 | 2004 / 2366575 / 1527968 | 384 / 229016 / 141368 |
| `alloc` | 256 / 111672 / 109576 | 1836 / 16152 / 14488 | 2084 / 1960536 / 285504 | 4436 / 2366929 / 1527968 | 384 / 229928 / 142232 |
| `chain` | 21888 / 111952 / 109856 | 8068 / 16072 / 14480 | 8384 / 1960552 / 285520 | 5332 / 2367047 / 1527968 | 3456 / 229848 / 142208 |
| `sort` | 256 / 128912 / 126984 | 1796 / 16080 / 14480 | 2232 / 1961952 / 286400 | 2004 / 2367813 / 1527968 | 384 / 229576 / 141728 |
| `matmul` | 256 / 158696 / 156784 | 1824 / 16080 / 14480 | 2164 / 1964424 / 286416 | 2004 / 2367175 / 1527968 | 384 / 231128 / 141728 |
| `hash` | 256 / 111640 / 109488 | 1796 / 16024 / 14472 | 2200 / 1960680 / 285440 | 2004 / 2366847 / 1527968 | 384 / 229160 / 141384 |
| `json` | 11776 / 175272 / 145984 | 1796 / 16304 / 14512 | 2160 / 1967136 / 287848 | 2268 / 2379203 / 1536160 | 384 / 233416 / 144712 |
| `strbuild` | 91776 / 117016 / 112400 | 1972 / 16328 / 14568 | 2380 / 1961960 / 286128 | 8276 / 2367131 / 1527968 | 512 / 231064 / 143408 |

Allocation-byte probes (`alloc_bytes` per run, deterministic repeats):

| Workload | Lang | gcc | rustc | go | zig |
| --- | ---: | ---: | ---: | ---: | ---: |
| `alloc` | 9,600,000 | 7,200,000 | 7,200,000 | 2,400,000 | 2,400,000 |
| `chain` | 12,800,016 | 4,800,000 | 4,800,000 | 3,200,000 | 3,200,000 |
| `strbuild` | 85,655,744 | 85,565,848 | 85,560,016 | 89,782,160 | 85,514,905 |

Startup latency (`hello` wall median): Lang 0.241 ms, zig 0.241 ms, gcc
0.443 ms, rustc 0.545 ms, go 0.975 ms.

Budget evaluation on this receipt (`budget_checks.superiority_claims`:
`runtime=false`, `memory=false`, `binary_size=true`):

- **Runtime:** ratios vs rustc (hello, compute, alloc, chain, sort, matmul,
  hash, json, strbuild) are `[2.261411, 0.705680, 0.158667, 0.052965,
  0.155904, 0.129472, 0.709116, 0.020676, 0.055512]`, geomean `0.182113`
  (< 1.052632), loss fraction `0.888889` (> 0.10), min ratio `0.020676`
  (< 0.952381) — fails.
- **Memory:** RSS geomean ratio vs rustc `0.487296` (passes 0.90), but
  `strbuild` RSS ratio is `38.561345` (> 1.05; Lore retained ~91.8 MiB from
  immutable string appends while rivals stay under 10 MiB), and `json` RSS is
  5.45x; measured allocation-byte ratios vs rustc are `1.333333` (alloc),
  `2.66667` (chain), and `1.001119` (strbuild), geomean `1.526855` (> 0.85
  target); startup allocation counts remain unmeasured — fails/no claim.
- **Binary size:** size-profile geomean ratios are `0.430487` vs zig
  (`<= 0.90`), `0.213549` vs rustc (`<= 0.25`), and `0.039966` vs go
  (`<= 0.10`, all pass), and freestanding `hello` is **248 bytes <= 4096**
  budget (one R+X PT_LOAD with zero writable bytes; immutable string
  descriptors live in RODATA) — passes, `binary_size` claim true.

## Honest gaps and remaining performance work

- **Runtime/memory losses; binary-size claim passes.** Lore passes the
  freestanding `hello` 4 KiB budget (248 B) and the size-profile geomean
  budgets vs Rust/Go/Zig, and is smallest on `hello`, but loses wall time on
  every runtime/memory workload: `compute` ~1.4x vs rustc, `alloc` ~6.7x vs
  gcc, `chain` ~29x vs zig, `sort` ~6x vs rustc, `matmul` ~8.3x vs rustc,
  `hash` ~1.4x vs rustc, `json` ~67x vs rustc, and `strbuild` ~19x vs zig.
  It allocates 1.33x/2.67x Rust's allocator-reported bytes on `alloc`/`chain`,
  retains ~92 MiB RSS on `strbuild` (immutable append churn) and ~11.5 MiB on
  `json` (stdlib string concatenation), loses size-profile size to gcc on
  every non-hello workload, and uses 2.6x Rust's RSS on `chain`; the refreshed
  shared-host quick receipt still meets only the binary-size claim. `task.md`
  keeps P1/P2/OPT-7 and #107–#110 partial.
- **Allocation bytes measured, startup allocations still missing.** Untimed
  deterministic probes record allocation bytes for `alloc`/`chain`/`strbuild`
  with labelled per-runtime methods (see above); `max_startup_allocations`
  remains unmeasured and the probe methods are not byte-for-byte identical
  allocator internals, so no memory superiority claim is made.
- **Corpus size and scope.** Nine small-to-medium workloads, not the full
  25–35 production suite in `plan/07-benchmarks.md`; no full applications
  (HTTP/JSON service, order book), no PMU counters, no A/A noise-floor control,
  no CPU pinning, no interleaved ABBA ordering beyond sequential
  warmups/runs. The JSON fixture is a bounded ~350-byte document and the
  string builder intentionally models the current immutable-append surface.
- **Host.** Shared development desktop with concurrent load, not a dedicated
  pinned benchmark host; timings are honest smoke evidence and vary between
  runs. The committed receipt has no timestamps/paths and static fields are
  reproducible; timing fields naturally vary.
- **Profiles/backends.** Runtime builds use Lore's direct `-O3` backend and
  `--min-size` for size; the LLVM release backend and PGO/AutoFDO/BOLT are not
  measured here. Rust release follows METHODOLOGY (no strip); size profile is
  stripped. Zig uses the minimal Linux I/O/write path noted above; Zig release
  binaries are not comparable to its optional libc/-fstrip variants beyond the
  recorded flags.
- **Gate.** `scripts/gate.sh` runs only `runtime_bench.py --status` and the
  fast pure self-tests; the full quick benchmark takes ~100 s on this host and
  stays an explicit `make runtime-bench` / `make python-tests` step. `--gate`
  still fails on the current baseline (runtime/memory targets) and is
  explicit-only.

## Commands

```sh
make                                          # build build/lang
python3 benchmarks/runtime/runtime_bench.py --status \
  --json /tmp/runtime-status.json
make runtime-bench                            # quick receipt -> build/runtime-bench.json
python3 benchmarks/runtime/runtime_bench.py --quick --seed 1 \
  --workdir /tmp/runtime-quick --json /tmp/runtime-quick.json
python3 benchmarks/runtime/runtime_bench.py --quick --workloads hello \
  --runs 1 --warmups 0 --workdir /tmp/runtime-hello \
  --json /tmp/runtime-hello.json
python3 benchmarks/runtime/runtime_bench.py --quick --gate \
  --workdir /tmp/runtime-gate --json /tmp/runtime-gate.json
python3 benchmarks/runtime/test_runtime_bench.py -v          # all tests (~60 s)
python3 benchmarks/runtime/test_runtime_bench.py PureTests   # fast (~5 s)
```
