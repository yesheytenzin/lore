# LLVM Release Pipeline (`src/build/llvm_pipeline`)

This document describes the deterministic LLVM release pipeline implemented by
`src/build/llvm_pipeline.h` and `src/build/llvm_pipeline.c`. It sits on top of
the existing deterministic LLVM IR emitter (`lang_emit_llvm` in
`src/codegen/emit_llvm.*`) and `clang`, and adds the release stages requested
by the backend checklist:

- **LTO** (`-flto`);
- **PGO generate / use** (`-fprofile-instr-generate`, an optional training run,
  `llvm-profdata merge` when available, and `-fprofile-instr-use=<profile>`);
- **AutoFDO** sample-profile use (`-fprofile-sample-use=<profile>`);
- **BOLT** post-link optimization (`llvm-bolt`, when available);
- deterministic flags and environment (`-frandom-seed`, `LC_ALL=C`, no
  timestamps), atomic output installation, and graceful fallback/skip when
  optional tools or profiles are unavailable.

The existing `lang build --backend=llvm` CLI path continues to use the simpler
`lang_build_llvm_file` baseline in `src/build/build.c`; this module is the new
release-oriented C API and is compiled into the compiler library automatically
by the `src/build/*.c` wildcard in the `Makefile`.

## API

Include `build/llvm_pipeline.h`. All entry points return `0` on success, `1` on
a compile/verify/build failure, and `2` on usage or I/O errors. `options` and
`report` may be `NULL`: a `NULL` options pointer uses
`lang_llvm_pipeline_options_init` defaults, and a `NULL` report discards status
information.

```c
#include "build/llvm_pipeline.h"

LangLlvmPipelineOptions opts;
lang_llvm_pipeline_options_init(&opts); /* opt_level 2, deterministic seed */

LangLlvmPipelineReport report;
lang_llvm_pipeline_report_init(&report);

/* From a verified LangIrModule. */
int rc = lang_llvm_pipeline_build_module(mod, "app", &opts, &report);

/* Or from a Lang source path or textual LLVM IR path. */
rc = lang_llvm_pipeline_build_path("app.lore", "app", &opts, &report);
```

The main entry points:

| Function | Purpose |
|---|---|
| `void lang_llvm_pipeline_options_init(LangLlvmPipelineOptions *options)` | Deterministic defaults: `opt_level = 2`, AUTO input, all optional stages off, default seed. |
| `void lang_llvm_pipeline_report_init(LangLlvmPipelineReport *report)` | Zero a report (all stage statuses `SKIPPED`). |
| `const char *lang_llvm_pipeline_stage_status_name(LangLlvmStageStatus status)` | Stable status names: `skipped`, `used`, `fallback`, `failed`. |
| `int lang_llvm_pipeline_build_module(const LangIrModule *mod, const char *out_path, const LangLlvmPipelineOptions *options, LangLlvmPipelineReport *report)` | Emit IR with `lang_emit_llvm` and build an executable. The module is not modified. |
| `int lang_llvm_pipeline_build_path(const char *input_path, const char *out_path, const LangLlvmPipelineOptions *options, LangLlvmPipelineReport *report)` | Build from a Lang source file or textual LLVM IR (`input_kind`). |
| `void lang_llvm_pipeline_report_print(FILE *out, const LangLlvmPipelineReport *report, int json)` | Print a one-line human summary or a deterministic `schema_version` 1 JSON object. |

### Input selection

`options->input_kind` controls `lang_llvm_pipeline_build_path`:

- `LANG_LLVM_INPUT_AUTO` (default): files ending in `.ll`/`.llvm`, or files
  whose header looks like LLVM IR (`source_filename`, `target triple`, or a
  leading `;` comment), are treated as textual LLVM IR; everything else is
  compiled as Lang source (parse → link imports → inject builtins → type check
  → lower → verify → optimize at `opt_level`).
- `LANG_LLVM_INPUT_SOURCE`: force Lang source compilation.
- `LANG_LLVM_INPUT_IR`: force textual LLVM IR input.

IR input is copied into the build's temporary work directory as `input.ll`;
source/module input is emitted to the same deterministic file name. The
module header still uses `source_filename = "lang"`, so no caller path leaks
into the final executable.

### Options

| Field | Meaning |
|---|---|
| `opt_level` | LLVM optimization level `0..3`; `-O<n>` is passed to clang. For source input it also drives `lang_ir_optimize_module` (`>= 1`). |
| `input_kind` | Input classification as above. |
| `lto` | Pass `-flto` to clang/clang link. |
| `pgo_mode` | `NONE`, `GENERATE` (`-fprofile-instr-generate`), or `USE` (`-fprofile-instr-use=<profile>`). |
| `pgo_profile_path` | Output `.profdata` for `GENERATE`, input `.profdata` for `USE`. Required in both modes (return `2` if missing). |
| `pgo_raw_profile_path` | Optional raw profile path for `GENERATE`; default `<pgo_profile_path>.raw`. |
| `pgo_train` | In `GENERATE`, run the instrumented executable after linking, before merging. Requires `pgo_mode == GENERATE`. |
| `train_argv`, `train_argc` | Arguments after `argv[0]` for the training run. `argv[0]` is the freshly linked instrumented executable. |
| `autofdo_profile_path` | Sample profile passed as `-fprofile-sample-use=<path>` when the file is readable. |
| `bolt` | Run `llvm-bolt` on the linked executable when available. |
| `bolt_profile_path` | Optional BOLT data profile passed as `-data=<path>` when readable. |
| `clang_path`, `llvm_profdata_path`, `llvm_bolt_path` | Explicit tool overrides. |
| `random_seed` | Value for `-frandom-seed=<seed>`; `NULL`/empty uses `LANG_LLVM_PIPELINE_DEFAULT_SEED` (`lang-llvm-pipeline`). |
| `keep_temps` | Keep the per-build temporary directory next to the output and report its path in `report->retained_work_dir`. |
| `verbose` | Print each external command to stderr before running it. |

Tool lookup order for each external tool is: explicit option field → environment
variable (`CLANG`, `LLVM_PROFDATA`, `LLVM_BOLT`) → PATH search for `clang`,
`llvm-profdata`, `llvm-bolt`.

### Report

`LangLlvmPipelineReport` records:

- stage statuses `lto`, `pgo`, `autofdo`, `bolt` (`SKIPPED`, `USED`, `FALLBACK`,
  `FAILED`);
- `input_was_ir` (`0` source/module, `1` textual IR);
- PGO details `pgo_instrumented`, `pgo_trained`, `pgo_profile_written`;
- tool discovery `clang_available`, `llvm_profdata_available`,
  `llvm_bolt_available`;
- `clang_invocations` (includes fallback retries);
- `retained_work_dir` when `keep_temps` is set.

`lang_llvm_pipeline_report_print(..., json=1)` emits stable JSON, for example:

```json
{"schema_version":1,"input":"source","lto":"used","pgo":"used","autofdo":"skipped","bolt":"skipped","pgo_instrumented":false,"pgo_trained":false,"pgo_profile_written":false,"clang_available":true,"llvm_profdata_available":true,"llvm_bolt_available":false,"clang_invocations":1,"retained_work_dir":""}
```

## Pipeline stages

```
LangIrModule OR source.lore OR input.ll
  -> compile source (frontend/loader/sema/lower/verify/optimize) if needed
  -> emit/copy deterministic textual LLVM IR (input.ll in temp work dir)
  -> clang -x ir -O<n> -Wno-override-module -frandom-seed=<seed> -fno-ident
           [-flto]
           [-fprofile-instr-generate | -fprofile-instr-use=<p>]
           [-fprofile-sample-use=<sample>]
           -o <work>/linked.bin input.ll
  -> [PGO generate only] run linked.bin with LLVM_PROFILE_FILE=<raw>
           and merge raw -> .profdata with llvm-profdata merge -sparse
  -> [BOLT if enabled and available] llvm-bolt linked.bin -o bolted.bin
           -reorder-blocks=ext-tsp -reorder-functions=hfsort -split-functions
           [-data=<bolt profile>]
  -> chmod 0755; atomic rename into out_path
```

The executable is linked directly inside the temporary directory created in
the output's directory, then installed with `rename(2)`. A failed build never
replaces an existing output file.

### PGO generate

`--pgo=generate --pgo-profile=<file.profdata>` passes
`-fprofile-instr-generate` and creates an instrumented executable at
`out_path` (`pgo_instrumented = 1`).

If `pgo_train` is set:

1. The instrumented executable is run with
   `train_argv[0..train_argc-1]` as arguments (stdout redirected to
   `/dev/null`, stderr inherited). Its runtime writes a raw profile selected by
   `LLVM_PROFILE_FILE=<raw>` (default `<pgo_profile_path>.raw`, or
   `pgo_raw_profile_path`).
2. A non-empty raw profile is required; training failure or a missing profile
   fails the build with return `1`.
3. If `llvm-profdata` is found, `llvm-profdata merge -sparse <raw> -o
   <pgo_profile_path>` creates the merged profile; `pgo_profile_written = 1`.
   The default `<pgo_profile_path>.raw` is removed after a successful merge;
   an explicitly supplied `pgo_raw_profile_path` is kept.
4. If `llvm-profdata` is missing, generation still succeeds gracefully:
   `pgo = fallback`, `pgo_profile_written = 0`, and the raw profile is kept at
   the raw path so it can be merged later when the tool is available.

Without `pgo_train`, only the instrumented executable is produced
(`pgo = used`, `pgo_profile_written = 0`) for external training.

### PGO use

`--pgo=use --pgo-profile=<file.profdata>` passes
`-fprofile-instr-use=<file.profdata>` to clang. If the profile is unreadable,
the pipeline warns, performs a non-PGO build, sets `pgo = fallback`, and still
returns `0`. If clang rejects the profile (for example a corrupt or mismatched
profile), the build is retried without PGO and also reports `fallback`.

### AutoFDO

When `autofdo_profile_path` names a readable file, clang receives
`-fprofile-sample-use=<path>`. If the file is missing/unreadable, AutoFDO is
skipped with a warning (`autofdo = skipped`) and the build continues. If clang
fails with AutoFDO enabled, the pipeline retries without the sample profile and
reports `autofdo = fallback`.

### LTO

`lto` adds `-flto`. If clang fails to link with LTO (for example because the
linker lacks an LLVM LTO plugin), the pipeline warns, retries without `-flto`,
reports `lto = fallback`, and continues. A successful LTO build reports
`lto = used`.

### BOLT

When `bolt` is set:

- `llvm-bolt` is resolved from `llvm_bolt_path`, `LLVM_BOLT`, or PATH. If it is
  missing, BOLT is skipped with a warning (`bolt = skipped`) and the pre-BOLT
  executable is installed.
- Otherwise the pipeline runs:
  `llvm-bolt <linked.bin> -o <bolted.bin> -reorder-blocks=ext-tsp
  -reorder-functions=hfsort -split-functions [-data=<bolt_profile_path>]`.
- If BOLT succeeds and writes a non-empty output, that executable is installed
  (`bolt = used`). If BOLT fails, the pipeline warns, keeps the pre-BOLT
  executable, and reports `bolt = fallback`.

BOLT profile collection/instrumentation is intentionally left to external
tooling; `bolt_profile_path` is optional.

## Determinism

Every external process (clang, instrumented training binary, llvm-profdata,
llvm-bolt) is launched with a fixed environment:

- `LC_ALL=C`, `LANG=C`, `TZ=UTC`;
- `SOURCE_DATE_EPOCH=0`, `ZERO_AR_DATE=1`;
- `LLVM_PROFILE_FILE` only for the PGO training process.

Clang always receives:

- `-x ir` and `-O<n>`;
- `-Wno-override-module` (the emitted IR fixes the target triple);
- `-frandom-seed=<seed>` (default `lang-llvm-pipeline`, overridable for
  reproducible builds);
- `-fno-ident`.

The pipeline never embeds timestamps, host names, PIDs, or build directories:

- emitted IR uses `source_filename = "lang"`;
- IR is staged under a fixed `input.ll` name inside a temporary directory that
  is removed after the build (unless `keep_temps` is set);
- the output is installed by `rename(2)` with mode `0755`;
- `llvm-profdata merge` output is deterministic for deterministic training runs
  (raw profile bytes may differ in metadata, but merged `.profdata` and PGO-use
  executables match byte-for-byte);
- the tests verify byte-identical executables across runs separated by wall
  clock time and distinct temporary directories, and byte-identical merged PGO
  profiles.

## Fallback and skip matrix

| Stage | Condition | Behavior | Report status |
|---|---|---|---|
| Clang | not found | error, return `1`, no output installed | `clang_available = 0` |
| LTO | clang link fails with `-flto` | retry without `-flto` | `fallback` |
| PGO use | profile path unreadable | build without PGO, warning | `fallback` |
| PGO use | clang rejects profile | retry without PGO, warning | `fallback` |
| PGO generate | `llvm-profdata` not found | keep instrumented binary and raw profile, warning | `fallback` |
| PGO generate | training run fails or writes no raw profile | error, return `1` | `failed` |
| AutoFDO | sample profile unreadable | build without sample profile, warning | `skipped` |
| AutoFDO | clang fails with sample profile | retry without sample profile, warning | `fallback` |
| BOLT | `llvm-bolt` not found | install pre-BOLT executable, warning | `skipped` |
| BOLT | `llvm-bolt` fails or writes no output | install pre-BOLT executable, warning | `fallback` |

Usage errors (bad `opt_level`, missing required profile path, invalid training
argument configuration, missing input/output path) return `2`. Compilation,
verification, clang, training, and profile-merge failures return `1`.

## Tests

Run the pipeline test suite from the repository root:

```sh
python3 tests/build/test_llvm_pipeline.py
```

`tests/build/test_llvm_pipeline.py` compiles
`tests/build/test_llvm_pipeline.c` with the project's strict warnings-as-errors
flags, then runs:

- real clang source/module/IR builds, program execution, and byte-identical
  reproducibility checks (when `clang` is available);
- real LTO builds;
- PGO generate (training + `llvm-profdata merge`), deterministic merged
  profiles, PGO use, deterministic PGO-use executables, and missing-tool/profile
  fallbacks (when `clang`/`llvm-profdata` are available);
- AutoFDO sample-profile builds and missing-profile skip;
- BOLT missing-tool skip with a recording fake `llvm-bolt`, successful BOLT
  invocation with fixed flags/environment, and BOLT failure fallback;
- a recording fake clang that verifies exact flags (`-x ir`, `-On`,
  `-frandom-seed`, `-fno-ident`, `-flto`, `-fprofile-instr-generate`,
  `-fprofile-instr-use`, `-fprofile-sample-use`) and deterministic environment
  variables, plus LTO/PGO/AutoFDO clang fallback retries;
- temp-directory cleanup and `keep_temps` reporting;
- compile/usage error handling.

## Limitations

- `clang` is required to produce a native executable. If it is missing, the
  pipeline fails cleanly; there is no implicit fallback to the direct x86-64
  backend.
- Only executable output is supported. Object-only/static-library builds and
  multi-module LTO link steps are not part of this API; use `clang` directly
  for those.
- The baseline `lang build --backend=llvm` CLI path has not been switched to
  this pipeline yet (this change is additive and does not modify existing
  files); the API is ready for CLI wiring in a follow-up.
- PGO generation merges one raw profile per build and does not aggregate
  profiles from multiple training runs or multiple binaries.
- AutoFDO profile generation/collection is external (`perf` / `llvm-profgen`
  or equivalent). This module only passes `-fprofile-sample-use` and verifies
  the profile file is readable; the emitted IR has no debug line tables, so
  sample profiles keyed on source lines may have limited effect unless built
  with appropriate IR/debug information.
- BOLT is assumed to be a standalone `llvm-bolt` binary on PATH (or configured
  explicitly). BOLT profile collection (`-instrument`/`perf2bolt`) is not
  automated, and fixed BOLT flags (`ext-tsp`, `hfsort`, `-split-functions`)
  may vary in effect across LLVM versions; failures fall back cleanly.
- Deterministic binaries assume a deterministic clang/LLVM and linker on the
  same host/toolchain configuration, matching the limitations in
  [`build.md`](build.md). LTO/PGO/BOLT artifacts are reproducible for the same
  toolchain and inputs, not necessarily across toolchain versions.
- `keep_temps` retains the temporary directory next to the output and prints
  its path; callers are responsible for deleting it.
