# Deterministic Performance No-Regression Gate

`scripts/perf-gate.py` is the blocking structural no-regression gate for every
Lore backend and optimization level (`make perf-gate`). It compiles one small
deterministic fixture (`benchmarks/perf-gate/fixture.lore`) across the matrix

- backends: `direct`, `fast`, `arm64`, `llvm`;
- variants: `-O0`, `-O1`, `-O2`, `-O3`, `--min-size`, `--min-size -O3`;
- LLVM-only release variant: `-O3 --lto`.

In addition to the default scalar fixture (`benchmarks/perf-gate/fixture.lore`),
a focused fixture (`benchmarks/perf-gate/fixture_loops.lore`) exercises the
new runtime-corpus patterns (array-view heapsort, 16x16 f64 matrix multiply,
and streaming hash mix) across the same backend/optimization matrix. Its
expected stdout is stored in `fixture_loops.expected` and its baselines in
`benchmarks/perf-gate/loops-baselines.json`; the focused gate is run by
`make perf-gate` and `scripts/gate.sh` alongside the default gate.

Lore has no separate debug/release build-mode CLI switches; `-O0` is the
debug-equivalent profile, `-O3` the release-equivalent profile, and
`--min-size` the size profile (the receipt records these profile labels).
Every case is built, executed (arm64 under `qemu-aarch64-static` or
`qemu-aarch64`), and checked for identical stdout (`144\n1168012\n-123456789\n`),
exit status `0`, and finite ELF structure.

## What is gated

The gate compares deterministic, host-independent ELF structural metrics
against the committed baseline
[`benchmarks/perf-gate/baselines.json`](../benchmarks/perf-gate/baselines.json)
and the focused baseline
[`benchmarks/perf-gate/loops-baselines.json`](../benchmarks/perf-gate/loops-baselines.json):

- `image_size_bytes` — total executable file size;
- `load_filesz_bytes` / `load_memsz_bytes` — sum of `PT_LOAD` file/memory sizes;
- `code_bytes` — sum of executable (`SHF_EXECINSTR`) sections;
- `rodata_bytes` / `data_bytes` / `bss_bytes` — allocated read-only, writable
  file-backed, and `NOBITS` section totals;
- `section_count` — ELF section header count.

For every case, every metric must be `<=` its stored baseline value; any
increase fails with the exact `baseline -> actual (+delta)` line. Build wall
time is recorded in the receipt only as informational (`timing_gating: false`)
and is **never** used as a threshold on a shared host. There are no speed
superiority claims and no wall-time thresholds in this gate.

## Refreshed baseline notes

The baselines were explicitly refreshed after two measured code-generation
changes on top of the previous committed toolchain:

- direct x86-64 immediate materialization (`x_mov_imm64`) now uses the exact
  shortest encoding: `movl $imm32, r32` for zero-extended `u32` values,
  sign-extending `movq $imm32, r64` for negative `int32` values, and
  `movabsq` only when the full 64-bit constant is required. The older
  all-ones-high-bits condition was replaced by an explicit sign-extension
  round-trip check. This reduced default fixture code bytes (`direct/O1..O3`)
  from `2788` to `2366` and focused loops fixture code bytes (`direct/O0..O3`)
  from `37915` to `32670` (image `55728` -> `51400`);
- shared x86-64 string equality/ordering now uses baseline SSE2 16/32-byte
  compare loops with scalar tails (deterministic checksum unchanged), which
  adds 96 code bytes to the whole-runtime LLVM link.

The baseline refresh also reconciled pre-existing fast/llvm entries whose
committed values predated earlier fast-backend and shared-runtime changes in
HEAD (`fast` image +200 B and section count 14 -> 15; LLVM image +12456 B).
No timing field is gated here; those remain informational.

## Baseline update escape hatch

A legitimate improvement (or an intentional toolchain/fixture change) is
accepted only by an explicit, reviewed command:

```sh
python3 scripts/perf-gate.py --update-baselines
```

This rebuilds and re-executes the full matrix, refuses to write if any case
fails parity/structure, and rewrites `benchmarks/perf-gate/baselines.json`
(deterministic key-sorted JSON including fixture SHA-256 and pinned Lang/clang
versions). There is no implicit baseline refresh, `--force`, or waiver path.
The gate fails loudly (exit `2`) if the fixture or pinned toolchain versions
differ from the baseline, if `build/lang`/`clang`/QEMU is missing, or if a
toolchain manifest is malformed; build/output/metric regressions exit `1`.

## Receipt and commands

```sh
make perf-gate
python3 scripts/perf-gate.py --workdir /tmp/perf-gate --json /tmp/perf-gate.json
python3 benchmarks/perf-gate/test_perf_gate.py -v
```

`--json PATH` writes a schema-version-1 `kind: "perf-gate"` receipt with
`mode` (`check`/`update-baselines`), fixture/toolchain metadata, per-case
flags/command/metrics/output hashes/build timing, and `comparison.rows`
(per-metric baseline/actual/delta/ok) plus `comparison.failures`.
`scripts/gate.sh` runs the self-test and check-mode full matrices for both
the default fixture and the focused `fixture_loops` fixture (25 cases each);
the matrices use only deterministic ELF parsing and pinned tools.

For a fixture with a different expected output, pass
`--expected-stdout-file PATH`; the exact file bytes are checked against every
executed artifact and recorded as `expected_stdout_sha256` in the baseline and
receipt. Update a focused baseline explicitly with the same `--fixture`,
`--expected-stdout-file`, and `--baseline` flags plus
`--update-baselines`.

## Limits

- The focused `fixture_loops` baseline gates deterministic image/code/rodata
  sizes for the new array/matrix/hash patterns on every backend and profile;
  its build wall time is informational only.
- This is a no-regression guard for code/image size and backend/optimization
  parity, not a runtime or compile-speed benchmark; use
  `benchmarks/runtime/runtime_bench.py` and
  `benchmarks/compile/compile_bench.py` for those (their timing receipts stay
  explicit and host-dependent).
- Baselines are tied to the pinned Lang/clang versions and fixture hash;
  changing either requires the documented baseline update.
- `arm64` requires a QEMU user emulator; `llvm` requires the pinned clang.
  The gate honors `CLANG` when set, otherwise it scans `PATH` for an
  executable named `clang` whose version matches the pin (so a distro/Lean
  clang earlier in `PATH` does not silently change artifacts) and passes it
  explicitly to `lang build`; no matching pinned clang fails with exit `2`
  listing checked versions rather than skipping cases.
