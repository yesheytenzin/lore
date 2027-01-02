# LLVM Release Pipeline (`src/build/llvm_pipeline`)

This document describes the deterministic LLVM release pipeline implemented by
`src/build/llvm_pipeline.h` and `src/build/llvm_pipeline.c`. It sits on top of
the deterministic LLVM IR emitter (`lang_emit_llvm` in
`src/codegen/emit_llvm.*`), `clang`, and the shared Lang runtime ABI v6
(`src/runtime/librt_x64.S` for x86-64 and `src/runtime/librt_arm64.S` for
AArch64 Linux), and adds the release stages requested by the backend
checklist:

- **Target selection**: `options->target` / `--target=x86_64|aarch64|riscv64`
  (CLI alias `--llvm-target`) chooses the x86-64 native target (default), a
  freestanding AArch64 Linux cross-build (`--target=aarch64-linux-gnu
  -nostdlib -ffreestanding`, `ld.lld` via `--ld-path=` when available), or
  RISC-V 64 object/assembly/IR code generation
  (`--target=riscv64-linux-gnu -march=rv64i -mabi=lp64`). LLVM RISC-V
  executable/shared linking is fail-closed (use the direct `--backend=riscv64
  --runtime=shared` path for freestanding RISC-V executables; the shipped
  `librt_riscv64.S` uses non-PIC absolute data relocations and there is no
  RISC-V dynamic-loader execution receipt);
- **Shared runtime linking**: emitted IR declares the shared `lang_rt_*` ABI
  helpers and defines none of them; the pipeline assembles the target runtime
  (`librt_x64.S` or `librt_arm64.S`) to a deterministic object and links it
  into every executable;
- **LTO** (`-flto`);
- **PGO generate / use** (`-fprofile-instr-generate`, one or more optional
  training runs with distinct raw profiles, a single deterministic
  `llvm-profdata merge -sparse` when available, and
  `-fprofile-instr-use=<profile>`);
- **AutoFDO** sample-profile use (`-fprofile-sample-use=<profile>`);
- **BOLT** post-link optimization (`llvm-bolt`, discovered from an explicit
  path, environment variables, PATH including versioned `llvm-bolt-<N>` names,
  or standard LLVM install directories when available);
- **Textual LLVM IR output**: `options->output_kind =
  LANG_LLVM_OUTPUT_IR` (`lang build --backend=llvm --emit=ir`) installs the
  emitted LLVM IR module directly, without invoking any external tool;
- **DWARF debug metadata**: every emitted module carries a deterministic
  `DICompileUnit`, a `DIFile` with the full source directory + leaf file name,
  one `DISubprogram` per function, type DIEs
  (`DIBasicType`/`DIDerivedType`/`DICompositeType`/`DIEnumerator`/`DISubrange`)
  for primitive, string/pointer, struct, array and enum types (payload enums
  use a `DW_TAG_variant_part` with per-variant union-like member DIEs and
  discriminator), one `DILocalVariable` plus `llvm.dbg.declare` per named
  parameter/local, `llvm.dbg.value` for SSA assignments to non-address-taken
  scalar parameters/locals, and per-instruction `DILocation`s with source
  columns (column 0 when unknown), so objects/assembly and executables expose
  real `.debug_line` *and* `.debug_info` tables for debuggers, AutoFDO sample
  profiles and post-link symbolization. When LLVM objects are linked through
  the built-in linker, their standard `zR`-augmented `.eh_frame` and debug
  sections are merged, PC-relative `.eh_frame` FDE fields are finalized after
  layout (with `.eh_frame_hdr` synthesized for every non-relocatable output
  kind), and unsupported/unresolved debug relocations fail closed;
- deterministic flags and environment (`-frandom-seed`, `LC_ALL=C`, no
  timestamps), atomic output installation, and graceful fallback/skip when
  optional tools or profiles are unavailable.

The `lang build --backend=llvm` CLI path uses this pipeline (including the
shared runtime link). The older `lang_build_llvm_file` API in
`src/build/build.c` has no CLI caller; it only emits/compiles IR and does not
assemble or link the shared runtime, so new callers should use
`lang_llvm_pipeline_*`. This module is compiled into the compiler library
automatically by the `src/build/*.c` wildcard in the `Makefile`.

## Shared runtime and emitted IR

There is one shared runtime implementation per LLVM target: x86-64 links
`src/runtime/librt_x64.S` and AArch64 links `src/runtime/librt_arm64.S` (both
ABI v6, declared in `src/runtime/librt.h` and `src/runtime/librt_llvm.ll`).
`src/codegen/emit_llvm.c` never defines a strong `lang_rt_*` symbol:

- shared ABI helpers (`lang_rt_trap`, `lang_rt_fatal`, `lang_rt_assert`,
  `lang_rt_bounds`, checked arithmetic, `lang_rt_str_len`,
  `lang_rt_str_concat`, `lang_rt_str_eq`, `lang_rt_str_cmp`, and all
  `lang_rt_print_*`/`lang_rt_eprint_*` helpers) are emitted as LLVM
  `declare` directives only;
- the LLVM-only contract check helper `__lang_llvm_contract_check` is emitted
  with private `internal` linkage under the `__lang_llvm_*` prefix, so it
  cannot collide with the shared runtime symbol namespace;
- the emitted IR has no libc helper definitions of its own; traps, printing,
  string allocation, and checked arithmetic have the same messages, exit codes
  (`R0001`/`R0002`/`R0003`/`R0004` exit `101`, fatal/assert exit `1`), and ABI semantics
  as the shared runtime used by the direct backend.

The runtime assembly source is resolved in this order:

1. `options->runtime_path` when non-empty (a missing explicit path is an
   error);
2. the `LANG_LLVM_RUNTIME` environment variable when non-empty (a missing
   path is an error);
3. repository-root discovery of the target default
   (`src/runtime/librt_x64.S` for x86-64, `src/runtime/librt_arm64.S` for
   AArch64) checked from the compiled source path (`__FILE__`), ancestors of
   the current working directory, and ancestors of the running executable
   (`/proc/self/exe`).

If no readable runtime source can be found, the pipeline prints a clear error
naming the target's runtime path and
`LANG_LLVM_RUNTIME`/`options->runtime_path` and fails with return `1` before
installing an output. The pipeline assembles the runtime once with:

```
# x86-64 (default, unchanged argv)
clang -c -x assembler-with-cpp -fno-ident -o <work>/librt.o <runtime.src>

# AArch64
clang --target=aarch64-linux-gnu -nostdlib -ffreestanding \
      -c -x assembler-with-cpp -fno-ident -o <work>/librt.o <runtime.src>
```

For AArch64 the pipeline also writes a fixed `start.S` into the work directory
(assembled as `start.o`) defining `_start`: it clears the frame pointer/link
register, calls the emitted C-ABI `main` (which runs any global initializer),
and performs `exit_group(main())` via raw syscall. This replaces the host CRT
that x86-64 builds get from clang, so the AArch64 output is a freestanding
static executable. The startup text and fixed object names keep output
deterministic and never embed the work directory.

Assembling to the fixed work-directory name `librt.o` keeps the linked
executable deterministic: passing a `.S` input directly to a clang link lets
clang name its temporary object nondeterministically
(`librt_x64-<random>.o`), which leaks into the executable's `STT_FILE` symbol.

## Build cache integration

When invoked through `lang build --backend=llvm` or the path/link pipeline API
with the global build cache enabled, deterministic LLVM pipeline outputs are
cached under the same `--cache-dir`/`LANG_BUILD_CACHE_DIR` cache as native
builds. Executable/object/assembly/IR/shared artifacts are keyed by the
compiler version/executable SHA-256 and cache format, output kind, target, optimization/min-size,
IR-profile/profile-out, LLVM LTO/PGO/AutoFDO/BOLT/seed/tool options, the
complete ordered module graph for Lang sources (canonical path, source and
public-interface SHA-256, import edges), ordered input content hashes for
`.ll`/`.o`/`.a`/`.so` multi-input links, resolved clang/lld/llvm-profdata/
llvm-bolt path+content fingerprints, shared-runtime source content, sysroot
path+state, and PGO (primary/extra)/AutoFDO/BOLT profile content hashes.
Hits install the artifact atomically (mode 0755 executable/shared, 0644
object/assembly/IR), record the same cache receipt schema (artifact
`llvm-executable`, `llvm-object`, `llvm-assembly`, `llvm-ir`, `llvm-shared`),
and return byte-identical output without invoking clang. Miss/stale/corrupt
entries run the normal pipeline and store the result; corrupt entries warn,
are removed, and are rebuilt. `--no-cache` records `disabled` entries and
creates no cache directory. PGO generation/training (`--pgo=generate`,
`--pgo-train`), `--keep-temps`, and `--verbose` bypass the cache so profile
writing/training/retained-work-dir/command-log side effects and diagnostics
are never skipped. Profiles, tool overrides, sysroot, linker selection, target
or option changes produce distinct keys and stale receipts; the direct
`lang_llvm_pipeline_build_module` API (no source path graph) is not cached.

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
| `const char *lang_llvm_pipeline_target_name(LangLlvmTarget target)` | Stable target names: `x86_64`, `aarch64`, `riscv64`, `unknown`. |
| `const char *lang_llvm_pipeline_output_name(LangLlvmOutputKind output)` | Stable output names: `executable`, `object`, `assembly`, `ir`, `unknown`. |
| `int lang_llvm_pipeline_build_module(const LangIrModule *mod, const char *out_path, const LangLlvmPipelineOptions *options, LangLlvmPipelineReport *report)` | Emit IR with `lang_emit_llvm` and build an executable. The module is not modified. |
| `int lang_llvm_pipeline_build_path(const char *input_path, const char *out_path, const LangLlvmPipelineOptions *options, LangLlvmPipelineReport *report)` | Build from a Lang source file or textual LLVM IR (`input_kind`). |
| `int lang_llvm_pipeline_link(const char *const *input_paths, size_t input_count, const char *out_path, const LangLlvmPipelineOptions *options, LangLlvmPipelineReport *report)` | Multi-module/static-library link: link Lang source, object, archive, shared-library and LLVM-IR inputs in caller order with the shared runtime, optional LTO and explicit AArch64 lld. `lang_llvm_pipeline_build_multi` is an alias. |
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
| `output_kind` | `LANG_LLVM_OUTPUT_EXECUTABLE` (default), `LANG_LLVM_OUTPUT_OBJECT`, `LANG_LLVM_OUTPUT_ASSEMBLY`, or `LANG_LLVM_OUTPUT_IR`. Invalid values return `2`. Object/assembly outputs run `clang -c`/`clang -S` on the emitted IR without linking the runtime or running BOLT/PGO training; IR output installs the emitted textual LLVM IR verbatim (see "Output kinds"). |
| `target` | `LANG_LLVM_TARGET_X86_64` (default), `LANG_LLVM_TARGET_AARCH64`, or `LANG_LLVM_TARGET_RISCV64`. Invalid enum values return `2`. AArch64 selects `librt_arm64.S`, `--target=aarch64-linux-gnu -nostdlib -ffreestanding -static`, the generated `_start` stub, and `--ld-path=<lld>` when lld is found. RISC-V 64 selects clang `--target=riscv64-linux-gnu -march=rv64i -mabi=lp64 -ffreestanding` for `--emit=obj|asm|ir` and returns `2` with an explicit diagnostic for executable/shared output (RISC-V runtime uses non-PIC absolute data relocations and no dynamic-loader execution receipt exists). Emitted IR uses an explicit host-independent target triple (`x86_64-pc-linux-gnu` / `aarch64-unknown-linux-gnu` / `riscv64-unknown-linux-gnu`) via `LANG_LLVM_EMIT_TARGET_*` flags, so `--target=aarch64|riscv64 --emit=ir` works on an x86-64 host. When no AArch64 linker is found, the pipeline prints a warning naming `ld.lld`/`LANG_LLVM_LLD` and relies on clang's default cross linker. |
| `input_kind` | Input classification as above. |
| `lto` | Pass `-flto` to clang/clang link. |
| `pgo_mode` | `NONE`, `GENERATE` (`-fprofile-instr-generate`), or `USE` (`-fprofile-instr-use=<profile>`). |
| `pgo_profile_path` | Output `.profdata` for `GENERATE`, input `.profdata` for `USE`. Required in both modes (return `2` if missing). |
| `pgo_raw_profile_path` | Optional raw profile base path for `GENERATE`; default `<pgo_profile_path>.raw`. With `pgo_runs == 1` the raw profile is written to the exact path; with `pgo_runs > 1`, run `i` (0-based) writes `<base>.<i>`. Auto-named raw profiles are removed after a successful merge; an explicitly supplied base is kept after a successful merge. Any raw profiles created by a failed build are removed. |
| `pgo_train` | In `GENERATE`, run the instrumented executable after linking, before merging. Requires `pgo_mode == GENERATE`. |
| `pgo_runs` | Number of training executions in `GENERATE` + `pgo_train` (`>= 1`, default `1`, maximum `1000`). Each run writes a distinct raw profile; all raw profiles are merged in run order with one `llvm-profdata merge -sparse`. |
| `train_argv`, `train_argc` | Arguments after `argv[0]` for each training run. `argv[0]` is the freshly linked instrumented executable. |
| `autofdo_profile_path` | Sample profile passed as `-fprofile-sample-use=<path>` when the file is readable. |
| `bolt` | Run `llvm-bolt` on the linked executable when available. |
| `bolt_profile_path` | Optional BOLT data profile passed as `-data=<path>` when readable. |
| `clang_path`, `llvm_profdata_path`, `llvm_bolt_path` | Explicit tool overrides. |
| `lld_path` | Optional AArch64 linker override passed to clang as `--ld-path=<path>`; `NULL`/empty falls back to `LANG_LLVM_LLD`, then `ld.lld`/`lld` on `PATH`, then standard LLVM install directories. An explicit/env path that is not executable fails the build with return `1`. Ignored for x86-64. |
| `runtime_path` | Explicit shared runtime assembly source (default search described above; target-specific default). |
| `random_seed` | Value for `-frandom-seed=<seed>`; `NULL`/empty uses `LANG_LLVM_PIPELINE_DEFAULT_SEED` (`lang-llvm-pipeline`). |
| `keep_temps` | Keep the per-build temporary directory next to the output and report its path in `report->retained_work_dir`. |
| `verbose` | Print each external command to stderr before running it. |

Tool lookup order for each external tool is: explicit option field → environment
variable (`CLANG`, `LLVM_PROFDATA`, `LLVM_BOLT` or `LLVM_BOLT_PATH`) → PATH
search for `clang`, `llvm-profdata`, `llvm-bolt`. Explicit overrides never fall
back to automatic discovery. When no explicit BOLT override/environment is set,
BOLT discovery additionally tries:

1. `llvm-bolt` on `PATH`;
2. versioned `llvm-bolt-<N>` binaries on `PATH` (highest numeric version wins;
   ties are resolved by lexicographically smallest full path);
3. standard LLVM install layouts: `llvm-bolt` in `/usr/local/opt/llvm/bin`,
   `/opt/homebrew/opt/llvm/bin`, `/usr/local/llvm/bin`, `/opt/llvm/bin`,
   `/usr/lib/llvm/bin`, `/usr/lib64/llvm/bin`, and
   `/usr/lib/llvm-<N>/bin/llvm-bolt` (or versioned `llvm-bolt-*` inside) under
   `/usr/lib`, `/usr/lib64`, `/usr/local`, and `/opt` (highest numeric LLVM
   suffix wins).

### Report

`LangLlvmPipelineReport` records:

- `target` (`X86_64`, `AARCH64`, or `RISCV64`; stable names `x86_64` /
  `aarch64` / `riscv64`);
- `output_kind` (`EXECUTABLE`, `OBJECT`, `ASSEMBLY`, `IR`; stable names
  `executable` / `object` / `assembly` / `ir`);
- stage statuses `lto`, `pgo`, `autofdo`, `bolt` (`SKIPPED`, `USED`, `FALLBACK`,
  `FAILED`);
- `input_was_ir` (`0` source/module, `1` textual IR);
- PGO details `pgo_instrumented`, `pgo_trained`, `pgo_profile_written`,
  `pgo_runs` (training executions actually performed) and `pgo_trained_raws`
  (non-empty raw profiles collected from those runs);
- tool discovery `clang_available`, `llvm_profdata_available`,
  `llvm_bolt_available`;
- BOLT details: `bolt_tool` (discovered/configured executable path, or empty),
  `bolt_profile_used` (`1` when a readable, non-empty BOLT data profile was
  passed via `-data=`), and `bolt_detail` with one of the stable tokens
  `disabled`, `not_run`, `not_found`, `used`, `used_without_profile`, or
  `failed`;
- structured PGO/AutoFDO details: `pgo_detail` (`disabled`, `not_run`,
  `instrumented`, `trained`, `trained_no_profdata`, `profile_written`,
  `profile_used`, `profile_unavailable`, `profile_rejected`, `failed`) and
  `autofdo_detail` (`disabled`, `not_run`, `profile_used`,
  `profile_unavailable`, `profile_rejected`, `failed`), so callers can
  distinguish "disabled" from "skipped because the profile file was missing,
  unreadable or empty" and "fell back because clang rejected the profile";
- `clang_invocations` (runtime assembly, AArch64 startup assembly, and IR
  compile/link, including fallback retries; a normal x86-64 build is `2` and
  a normal AArch64 build is `3`);
- `retained_work_dir` when `keep_temps` is set.

`lang_llvm_pipeline_report_print(..., json=1)` emits stable JSON, for example:

```json
{"schema_version":1,"target":"x86_64","output":"executable","input":"source","lto":"used","pgo":"used","autofdo":"skipped","bolt":"skipped","pgo_instrumented":true,"pgo_trained":true,"pgo_profile_written":true,"pgo_runs":3,"pgo_trained_raws":3,"clang_available":true,"llvm_profdata_available":true,"llvm_bolt_available":false,"bolt_tool":"","bolt_profile_used":false,"bolt_detail":"disabled","pgo_detail":"profile_written","autofdo_detail":"disabled","clang_invocations":2,"retained_work_dir":""}
```

The human one-line summary starts with
`llvm-pipeline: target=<target> output=<output> input=<input> ...`.

### Output kinds

- `LANG_LLVM_OUTPUT_EXECUTABLE` (`lang build --backend=llvm`): the full
  pipeline below, ending in a linked executable installed with mode `0755`.
- `LANG_LLVM_OUTPUT_OBJECT` (`--emit=obj`) / `LANG_LLVM_OUTPUT_ASSEMBLY`
  (`--emit=asm`): the emitted IR (still containing debug metadata) is
  compiled with `clang -c` / `clang -S`. The runtime is not assembled or
  linked, BOLT is not run and PGO training is rejected (`bolt`/`pgo_train`
  return `2`). Missing/unreadable PGO-use profiles report `fallback`, missing
  AutoFDO samples report `skipped`, and clang failures with LTO/PGO/AutoFDO
  retry without that optional stage with `fallback` status. Output files are
  installed with mode `0644`.
- `LANG_LLVM_OUTPUT_IR` (`--emit=ir` with `--backend=llvm`): the emitted
  textual LLVM IR module is installed verbatim with mode `0644`; **no**
  external tool runs (`clang_invocations = 0`, `clang_available = false`) and
  LTO/PGO/AutoFDO/BOLT stay `skipped`. PGO generation, PGO training and BOLT
  are rejected with return `2` because they need a linked executable, and the
  CLI rejects `--lto`/`--pgo`/`--autofdo` with `--emit=ir`.

`lang build --emit=ir` *without* `--backend=llvm` still emits Lang's own
stack IR (`ir v1`), which is unrelated to this pipeline's LLVM IR output.
The pluggable-backend IR API (`lang_emit_llvm*` in `src/build/build.h`,
sometimes called `--emit=llvm` in older notes; it is not a CLI spelling) is
unchanged by IR output support.

## Pipeline stages

```
LangIrModule OR source.lore OR input.ll
  -> compile source (frontend/loader/sema/lower/verify/optimize) if needed
  -> emit/copy deterministic textual LLVM IR (input.ll in temp work dir)
     (+ DWARF DICompileUnit/DIFile with source dir/leaf, DISubprogram,
        type DIEs, DILocalVariable + llvm.dbg.declare, DILocation metadata)
  -> [output_kind == IR] chmod 0644; atomic rename input.ll into out_path; done
  -> locate target shared runtime
           x86_64:  src/runtime/librt_x64.S
           aarch64: src/runtime/librt_arm64.S
  -> clang [--target=aarch64-linux-gnu -nostdlib -ffreestanding]
           -c -x assembler-with-cpp -fno-ident
           -o <work>/librt.o <runtime source>
  -> [aarch64 only] write deterministic <work>/start.S and assemble
           <work>/start.o (same target/freestanding flags)
  -> clang [--target=aarch64-linux-gnu -nostdlib -ffreestanding -static
            [--ld-path=<lld>] -Wl,--build-id=none -Wl,-e,_start]
           -x ir -O<n> -Wno-override-module -frandom-seed=<seed> -fno-ident
           [-flto]
           [-fprofile-instr-generate | -fprofile-instr-use=<p>]
           [-fprofile-sample-use=<sample>]
           -o <work>/linked.bin input.ll -x none <work>/librt.o
           [<work>/start.o for aarch64]
  -> [PGO generate + train only] run linked.bin N times with
           LLVM_PROFILE_FILE=<distinct raw per run> and merge all raws in
           run order: llvm-profdata merge -sparse raw0 ... rawN-1 -o <profile>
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

If `pgo_train` is set, the instrumented executable is run `N = pgo_runs`
times (CLI `--pgo-train --pgo-runs=N`, default `N = 1`, validated as
`1 <= N <= 1000`; `N < 1` is a usage error with return `2`). Each run uses a
distinct raw profile path:

- `N == 1`: the raw path is `pgo_raw_profile_path` when supplied, otherwise
  `<pgo_profile_path>.raw`;
- `N > 1`: run `i` (0-based, in order `0 .. N-1`) uses `<base>.<i>`, where
  `<base>` is `pgo_raw_profile_path` when supplied, otherwise
  `<pgo_profile_path>.raw`.

The training steps are:

1. Before each run, any stale file at that run's raw path is unlinked. The
   instrumented executable is then run with `train_argv[0..train_argc-1]` as
   arguments (stdout redirected to `/dev/null`, stderr inherited). Its runtime
   writes the raw profile selected by `LLVM_PROFILE_FILE=<raw_i>`.
2. Each run must exit `0` and produce a non-empty raw profile. A failing run or
   missing raw profile fails the build with return `1`, sets
   `pgo = failed`, and removes every raw profile created by this build. The
   report records how many runs succeeded (`pgo_runs`) and how many non-empty
   raw profiles were collected (`pgo_trained_raws`); on success both equal `N`
   and `pgo_trained = 1`.
3. If `llvm-profdata` is found, the pipeline runs exactly one merge in run
   order: `llvm-profdata merge -sparse <raw_0> [<raw_1> ... <raw_N-1>] -o
   <pgo_profile_path>`. Success sets `pgo = used`,
   `pgo_profile_written = 1`. Auto-named raw profiles are removed after the
   merge; an explicitly supplied `pgo_raw_profile_path` base (or its per-run
   `<base>.<i>` files) is kept. Merge failure sets `pgo = failed`, removes
   the partial output profile and all raw profiles created by this build, and
   returns `1`.
4. If `llvm-profdata` is missing, generation still succeeds gracefully:
   `pgo = fallback`, `pgo_profile_written = 0`, `pgo_runs = N`,
   `pgo_trained_raws = N`, and all raw profiles are kept at their raw paths so
   they can be merged later when the tool is available.

Without `pgo_train`, only the instrumented executable is produced
(`pgo = used`, `pgo_profile_written = 0`, `pgo_runs = 0`,
`pgo_trained_raws = 0`) for external training.

With a fixed toolchain and deterministic training runs, repeated builds with
the same `N` produce byte-identical merged `.profdata` files.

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

- `llvm-bolt` discovery order is: explicit `llvm_bolt_path`/CLI
  `--bolt-tool=PATH` → `LLVM_BOLT` → `LLVM_BOLT_PATH` → `llvm-bolt` on `PATH`
  → highest-version `llvm-bolt-<N>` on `PATH` → standard LLVM install layouts
  (`/usr/lib/llvm-<N>/bin/llvm-bolt`, etc.; see the tool lookup section). An
  explicit override or environment variable that names a missing/non-executable
  file does **not** fall back to another discovered tool.
- If no executable is found, BOLT is skipped with a warning
  (`bolt = skipped`, `llvm_bolt_available = 0`, `bolt_tool = ""`,
  `bolt_detail = "not_found"`) and the pre-BOLT executable is installed.
- Otherwise the pipeline runs:
  `llvm-bolt <linked.bin> -o <bolted.bin> -reorder-blocks=ext-tsp
  -reorder-functions=hfsort -split-functions [-data=<bolt_profile_path>]`.
  If a requested `bolt_profile_path` is unreadable, the pipeline warns and runs
  `llvm-bolt` without `-data=` (`bolt_profile_used = 0`).
- If BOLT succeeds and writes a non-empty output, that executable is installed:
  `bolt = used`, `bolt_tool` is the resolved path, `bolt_profile_used = 1` only
  when a readable data profile was passed, and `bolt_detail` is `used` (or
  `used_without_profile` when a requested profile was unreadable).
- If BOLT fails, exits nonzero, or writes no/empty output, the pipeline warns,
  deletes any partial `bolted.bin`, keeps the pre-BOLT executable, and reports
  `bolt = fallback` with `bolt_detail = "failed"` and
  `bolt_profile_used = 0`.
- When BOLT is not requested, `bolt = skipped`, `bolt_detail = "disabled"` (or
  `not_run` if the build failed before reaching the BOLT stage), and
  `bolt_tool` still records any discovered executable for diagnostics.

BOLT profile collection/instrumentation is intentionally left to external
tooling; `bolt_profile_path` is optional. Because BOLT support and behavior
vary across LLVM releases and some binaries need relocation information for a
successful rewrite, a real `llvm-bolt` invocation that fails still produces a
working pre-BOLT executable through the documented fallback. The test suite
runs a real `llvm-bolt` only when one is discoverable on the host and always
runs the deterministic fake-tool coverage.

## Determinism

Every external process (clang, instrumented training binary, llvm-profdata,
llvm-bolt) is launched with a fixed environment:

- `LC_ALL=C`, `LANG=C`, `TZ=UTC`;
- `SOURCE_DATE_EPOCH=0`, `ZERO_AR_DATE=1`;
- `LLVM_PROFILE_FILE` only for the PGO training process.

Clang always receives:

- for runtime assembly: `-c -x assembler-with-cpp -fno-ident` with the resolved
  runtime source and fixed `-o <work>/librt.o`;
- for the IR compile/link: `-x ir` and `-O<n>`, plus `-x none <work>/librt.o`
  so the runtime object is linked;
- for AArch64 only: `--target=aarch64-linux-gnu -nostdlib -ffreestanding` on
  both assembly and link steps, plus `-static`, `--ld-path=<lld>` (when lld is
  found), `-Wl,--build-id=none`, `-Wl,-e,_start`, and the generated `start.o`
  on the link step; x86-64 argv is unchanged and passes none of these;
- `-Wno-override-module` (the emitted IR fixes the target triple);
- `-frandom-seed=<seed>` (default `lang-llvm-pipeline`, overridable for
  reproducible builds);
- `-fno-ident`.

The pipeline never embeds timestamps, host names, PIDs, or build directories:

- emitted IR uses `source_filename = "lang"` and defines no `lang_rt_*`
  runtime symbols of its own;
- `DIFile` splits the source path into `filename` (leaf) and `directory`
  (full normalised parent path). Relative source paths keep their full
  relative directory (`src/app/main.lore` -> directory `src/app`); absolute
  paths are relativised against the current working directory when the
  source lives under it, and absolute out-of-tree paths collapse to an empty
  directory (leaf only), so emitted IR and binaries never depend on the host
  checkout/temporary directory and stay byte-identical across build
  directories;
- IR and the assembled runtime are staged under fixed `input.ll`, `librt.o`,
  and (for AArch64) `start.S`/`start.o` names inside a temporary directory
  that is removed after the build (unless `keep_temps` is set);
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
| Target | invalid `options->target` | usage error, return `2` | n/a |
| Shared runtime | source missing/unreadable | error naming the target runtime (`librt_x64.S`/`librt_arm64.S`) and `LANG_LLVM_RUNTIME`, return `1`, no output installed, clang not run | `clang_invocations = 0` |
| AArch64 lld | explicit `lld_path`/`LANG_LLVM_LLD` not executable | error, return `1`, no output installed | n/a |
| AArch64 lld | not found | warning names `ld.lld`/`LANG_LLVM_LLD`; clang uses its default cross linker, build fails cleanly (return `1`) if that linker cannot link AArch64 | n/a |
| LTO | clang link fails with `-flto` | retry without `-flto` | `fallback` |
| PGO use | profile path unreadable | build without PGO, warning | `fallback` |
| PGO use | clang rejects profile | retry without PGO, warning | `fallback` |
| PGO generate (any run) | `pgo_runs < 1` | usage error, return `2` | `pgo_runs = 0` |
| PGO generate | `llvm-profdata` not found | keep instrumented binary and all per-run raw profiles, warning | `fallback` |
| PGO generate | any training run N of M fails or writes no raw profile | error, return `1`, remove raw profiles created by the build | `failed` |
| PGO generate | `llvm-profdata merge` fails | error, return `1`, remove partial profile and raw profiles created by the build | `failed` |
| AutoFDO | sample profile unreadable | build without sample profile, warning | `skipped` |
| AutoFDO | clang fails with sample profile | retry without sample profile, warning | `fallback` |
| BOLT | `llvm-bolt` not found | install pre-BOLT executable, warning, `bolt_detail = not_found` | `skipped` |
| BOLT | `llvm-bolt` fails or writes no output | install pre-BOLT executable, warning, `bolt_detail = failed` | `fallback` |
| BOLT | requested profile unreadable | run llvm-bolt without `-data=`, warning, `bolt_profile_used = 0` | `used` (`used_without_profile`) or `fallback` |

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

- real clang source/module/IR builds linked with `librt_x64.S`, program
  execution, runtime symbol presence, and byte-identical reproducibility checks
  (when `clang` is available);
- runtime source lookup via `options->runtime_path`/`--runtime`, the
  `LANG_LLVM_RUNTIME` environment variable, repository/executable discovery
  from another working directory, and clear failure when the runtime is
  missing;
- real LTO builds;
- PGO generate (training + `llvm-profdata merge`), single-run `N=1` and
  multi-run `N=3` aggregation, deterministic merged profiles, PGO use,
  deterministic PGO-use executables, failure/cleanup and missing-tool/profile
  fallbacks (real tools when available, plus deterministic fake
  clang/llvm-profdata coverage for N=1, N=3, failure cleanup and merge argv
  order);
- AutoFDO sample-profile builds and missing-profile skip;
- BOLT missing-tool skip, explicit/`LLVM_BOLT`/versioned-PATH discovery,
  successful BOLT invocation with fixed flags/environment, report details
  (`bolt_tool`, `bolt_profile_used`, `bolt_detail`), unreadable-profile
  behavior, BOLT failure fallback, and a real `llvm-bolt` invocation only when
  one is discoverable on the host;
- a recording fake clang that verifies exact flags (`-c -x assembler-with-cpp`
  for `librt_x64.S`, `-x ir`, `-On`, `-frandom-seed`, `-fno-ident`, `-flto`,
  `-fprofile-instr-generate`, `-fprofile-instr-use`, `-fprofile-sample-use`,
  `-x none <work>/librt.o`) and deterministic environment variables, plus
  LTO/PGO/AutoFDO clang fallback retries, and verifies x86-64 receives none of
  the cross-target flags;
- target validation and AArch64 selection: invalid targets return `2` before
  clang runs; fake-clang checks prove `--target=aarch64` selects
  `librt_arm64.S` (not `librt_x64.S`), assembles the deterministic `start.S`
  stub, passes `--target=aarch64-linux-gnu -nostdlib -ffreestanding -static
  --ld-path=<lld> -Wl,--build-id=none -Wl,-e,_start`, honours explicit
  `runtime_path`/`--runtime` and `LANG_LLVM_LLD`, and rejects invalid
  `--lld`/missing runtime before linking; real AArch64 builds (when clang and
  an AArch64 linker/`ld.lld` are available) verify `readelf -h` reports
  `Machine: AArch64` / `Type: EXEC`, `readelf -l` has no `PT_INTERP`/
  `PT_DYNAMIC`, runtime symbols are linked, output bytes are identical across
  runs, and the program runs under `qemu-aarch64-static`/`qemu-aarch64` when
  available (otherwise the execution check skips cleanly);
- `tests/unit/test_llvm_emit.py` links emitted IR with `librt_x64.S`, checks
  exact trap/assert stderr and exit codes, verifies with nm/readelf that the
  IR defines no strong `lang_rt_*` symbols, that `librt_x64.S` supplies every
  referenced helper, and that the linked executable contains each used
  runtime helper once;
- multi-module/static-library link API (`lang_llvm_pipeline_link`): object and
  archive inputs in caller order, LTO with fallback, LLVM IR input compiled to
  a deterministic object before linking, AArch64 target/lld handling, missing
  input error, and non-executable output rejection (fake clang);
- `--emit=obj` missing-profile and LTO fallback statuses;
- DWARF `.debug_info` verification with `llvm-dwarfdump` when available:
  subprogram/formal-parameter/variable/base-type DIEs, named parameter `n`,
  and aggregate/string type DIEs (structure, member, array, enumeration,
  pointer) plus full `DIFile(filename, directory)` for absolute and relative
  source paths;
- multi-source Lang input links (one `main` module plus a library module
  without `main`, byte-identical output, duplicate-`main` rejection) and
  structured `pgo_detail`/`autofdo_detail` tokens for missing/empty/rejected
  profiles, PGO generate without training, and empty BOLT profiles;
- AArch64 `--emit=obj`/`--emit=asm` without any AArch64 linker (AArch64
  machine in `readelf -h`);
- AArch64 emitted IR target triple and no-lld warning guidance;
- temp-directory cleanup and `keep_temps` reporting;
- compile/usage error handling.

## Static-library / multi-object flow

`lang_llvm_pipeline_link` wraps multi-module LTO and static-library linking.
It accepts a caller-ordered list of Lang source files, `.o`, `.a`, `.so` and
textual LLVM IR (`.ll`/`.llvm`) inputs, compiles IR and Lang source inputs to
deterministic fixed-name objects (`input_<i>.ll`/`input_<i>.o`) in the build
work directory, appends the target shared runtime (and AArch64 `start.o`), and
links them with clang.

A Lang source input without a `main` function is lowered as a library module
(`lang_ir_lower_library_module`; `LANG_LLVM_EMIT_LIBRARY` omits the C ABI
`@main` wrapper and the missing-main diagnostic). Exactly one source input may
define `main`; two or more fail before clang runs with
`multiple Lang source inputs define main`. Every emitted module marks
`@__lang_bt_meta` as `weak global`, so multiple Lang objects coexist in one
link (the runtime's weak reference resolves to one table). Cross-module calls
use C ABI `extern "C"` declarations; Lang-private function symbols remain
per-module `lang_fn_<index>_<name>` (colliding names at the same index across
two modules are an ordinary duplicate-symbol link error, as with any objects).
`options->lto` passes `-flto` to both IR/source-object compilation and the
final link, with the same no-LTO fallback as single-input builds;
`options->lld_path`/`LANG_LLVM_LLD` applies to AArch64. PGO use, AutoFDO, PGO
training and BOLT stages are shared with the executable pipeline.

The CLI exposes the same entry point:

```sh
# Compile each Lang module to a deterministic relocatable object.
lang build --backend=llvm --emit=obj -O2 -o mod_a.o mod_a.lore
lang build --backend=llvm --emit=obj -O2 -o mod_b.o mod_b.lore

# Create a static archive (deterministic ZERO_AR_DATE/ar order).
ar rcs libmods.a mod_a.o mod_b.o

# Or link multiple Lang source inputs directly (one defines main; the others
# are compiled as library modules without main in a single invocation).
lang build --backend=llvm -O2 -o app main.lore lib_a.lore lib_b.lore

# Link objects/archives with LTO and the shared runtime via the LLVM pipeline.
lang build --backend=llvm -O2 --lto -o app main.o libmods.a
# AArch64 cross link with an explicit linker:
lang build --backend=llvm --target=aarch64 --lld=/path/to/ld.lld \
    -O2 --lto -o app-arm64 main.o libmods.a
```

`lang build --backend=llvm --emit=ir` accepts `--min-size` (IR min-size pass
for source input) and installs the textual LLVM IR; multiple inputs are only
accepted for executable output. Each object carries `.debug_line` metadata
from the emitted IR, so the final link preserves source line information.

## Limitations

- Fixed-size array values are LLVM aggregate `{ [N x T] }` values; array
  returns and nested array/field lvalues are supported across IR/VM/LLVM
  (covered by `tests/conformance/array_returns.lore` and
  `tests/backend/test_array_returns.py`). Recursive by-value aggregate types
  are rejected by the frontend (`E0200`); recursion through `Box[T]` is
  supported across IR/LLVM. Fixed-size arrays are valid extern-C aggregate
  parameters/returns and the emitter coerces them to C ABI declarations/calls
  for the selected x86-64/AArch64 target; unsized array views in extern
  signatures are rejected with `E0200`.

- `clang` is required to produce a native executable. If it is missing, the
  pipeline fails cleanly; there is no implicit fallback to the direct x86-64
  backend.
- `--target=x86_64` (default) links against the host libc/CRT via clang and
  requires an x86-64 Linux host/toolchain. `--target=aarch64` cross-builds a
  freestanding static AArch64 Linux executable with
  `--target=aarch64-linux-gnu -nostdlib`; it needs clang with the AArch64
  backend and an AArch64-capable linker (normally `ld.lld`, discovered via
  `lld_path`/`LANG_LLVM_LLD`/`PATH`/standard LLVM directories and passed as
  `--ld-path=`). If no AArch64 linker is installed the build fails cleanly
  with clang's linker error. Running the AArch64 executable requires
  `qemu-aarch64-static`/`qemu-aarch64` on an x86-64 host; tests skip execution
  cleanly when no emulator is present. PGO training of AArch64 binaries runs
  the instrumented executable through `qemu-aarch64-static`/`qemu-aarch64`
  (or the `QEMU` environment override) and fails cleanly when no emulator is
  available. BOLT behavior is unchanged and only exercised on hosts where
  `llvm-bolt` supports the target binary.
- The legacy `lang_build_llvm_file` entry point in `src/build/build.c` is a
  thin wrapper over `lang_llvm_pipeline_build_path` (it links the shared
  runtime); new code should still prefer `lang_llvm_pipeline_build_*` to set
  options and inspect reports.
- The emitted textual IR (the `lang_emit_llvm*` API and
  `--backend=llvm --emit=ir`) contains runtime declarations only; callers
  linking it manually must include `src/runtime/librt_x64.S` (assembled as a
  fixed-name object to keep output deterministic).
- Outputs are executables, relocatable objects (`--emit=obj`), textual
  assembly (`--emit=asm`), and textual LLVM IR (`--emit=ir` with
  `--backend=llvm`). Object/assembly output compiles the emitted LLVM IR
  with `clang -c`/`-S` and does not link the runtime or run BOLT/PGO training
  (`--bolt` and `--pgo-train` are rejected with exit 2 for those emit modes).
  IR output is self-contained LLVM IR text (runtime helpers remain
  `declare`d, so manual linking still needs `src/runtime/librt_x64.S`); it
  never invokes clang, so `--lto`/`--pgo`/`--autofdo`/`--bolt` are rejected
  for `--emit=ir`. Multi-module/static-library link steps use
  `lang_llvm_pipeline_link` (or `lang build --backend=llvm <inputs...>`),
  which also accepts multiple Lang source files directly (compiled per module
  to objects in one invocation; one module may define `main`, the rest are
  library modules). Archive creation remains external (`ar`).
  `--target=aarch64 --emit=obj|asm` works without an AArch64 linker (no link
  step) and produces AArch64 objects/assembly with DWARF metadata;
  `--emit=shared` / `LANG_LLVM_OUTPUT_SHARED` produces an ET_DYN shared
  library with `-shared -fPIC` and the shared runtime object linked in.
  Emitted Lang modules use `LANG_LLVM_EMIT_SHARED` (no C `main` wrapper,
  globals initializer in `llvm.global_ctors`); PGO generation/training and
  BOLT are rejected for shared output while PGO use, AutoFDO and LTO are
  supported. Linking `.so` inputs into executables remains supported.
  Lang source without `main` is accepted for shared output; functions only
  reachable from `main` are still subject to normal module reachability.
- PGO generation aggregates `pgo_runs` training runs of the same
  instrumented binary in one build (up to 1000). For linked builds, repeated
  `--pgo-profile` flags / `options->pgo_extra_profiles` (up to 64) in
  `--pgo=use` mode merge profiles from separate builds/binaries with
  `llvm-profdata merge -sparse` in the work directory before applying
  `-fprofile-instr-use`; missing/unmergeable extras fall back cleanly
  without PGO and `llvm-profdata` absence uses the primary profile only.
- AutoFDO profile generation/collection is external (`perf` / `llvm-profgen`
  or equivalent). This module only passes `-fprofile-sample-use` and verifies
  the profile file is readable and non-empty (missing/unreadable/empty sample
  profiles are skipped with `autofdo = skipped`,
  `autofdo_detail = profile_unavailable`). Emitted modules carry DWARF
  `DILocation` line metadata, type DIEs and `DILocalVariable`/
  `llvm.dbg.declare` entries for named parameters and locals plus
  `llvm.dbg.value` for SSA scalar assignments (columns are now emitted from
  source spans where available; struct member byte offsets are emitted when
  the compact layout pass supplies them; enum payload storage is described
  through a per-variant `DW_TAG_variant_part` and member union DIEs; objects
  and assembler do not emit full location lists for optimized spilled values
  across all scopes). `LANG_LLVM_EMIT_SHARED` is wired through
  `LANG_LLVM_OUTPUT_SHARED` and `lang build --backend=llvm --emit=shared`.
- BOLT requires a standalone `llvm-bolt` binary (discovered from an explicit
  path/env, PATH including versioned names, or standard LLVM install
  directories). BOLT profile collection (`-instrument`/`perf2bolt`) is not
  automated, and fixed BOLT flags (`ext-tsp`, `hfsort`, `-split-functions`)
  may vary in effect across LLVM versions; failures fall back cleanly to the
  pre-BOLT executable. If the host has no `llvm-bolt` package available, BOLT
  remains skipped and only the deterministic fake-tool tests run.
- Deterministic binaries assume a deterministic clang/LLVM and linker on the
  same host/toolchain configuration, matching the limitations in
  [`build.md`](build.md). LTO/PGO/BOLT artifacts are reproducible for the same
  toolchain and inputs, not necessarily across toolchain versions.
- `keep_temps` retains the temporary directory next to the output and prints
  its path; callers are responsible for deleting it.
