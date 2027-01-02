#ifndef LANG_BUILD_LLVM_PIPELINE_H
#define LANG_BUILD_LLVM_PIPELINE_H

#include "../ir/ir.h"

#include <stdio.h>

/* ---------------------------------------------------------------------- */
/* LLVM release pipeline                                                   */
/* ---------------------------------------------------------------------- */
/*
 * This pipeline sits on top of `lang_emit_llvm`, `clang`, and the shared
 * Lang runtime ABI v6 (`src/runtime/librt_x64.S` for x86-64,
 * `src/runtime/librt_arm64.S` for AArch64). It builds a deterministic native
 * executable from either a verified `LangIrModule`, a Lang source file, or a
 * textual LLVM IR (`.ll`) file by assembling the shared runtime and linking
 * it with the generated IR, and optionally applies:
 *
 *   - LTO                  (`-flto`);
 *   - PGO generation       (`-fprofile-instr-generate`, one or more training
 *                           runs with distinct raw profiles, and a single
 *                           `llvm-profdata merge -sparse` when available);
 *   - PGO use              (`-fprofile-instr-use=<profile>`);
 *   - AutoFDO sample use   (`-fprofile-sample-use=<profile>`);
 *   - BOLT post-link pass  (`llvm-bolt`, when available).
 *
 * All external tools run with a fixed deterministic environment (`LC_ALL=C`,
 * `LANG=C`, `TZ=UTC`, `SOURCE_DATE_EPOCH=0`, `ZERO_AR_DATE=1`) and clang
 * always receives `-frandom-seed=<seed>`. Optional stages fall back or are
 * skipped when their external tools or profile files are unavailable; see
 * `docs/llvm-pipeline.md` for the exact fallback matrix.
 *
 * Public entry points return 0 on success, 1 on a compile/verify/build
 * failure, and 2 on usage or I/O errors. `options` and `report` may be NULL;
 * a NULL options pointer uses `lang_llvm_pipeline_options_init` defaults and
 * a NULL report pointer discards status information.
 */

#ifdef __cplusplus
extern "C" {
#endif

#define LANG_LLVM_PIPELINE_DEFAULT_SEED "lang-llvm-pipeline"
#define LANG_LLVM_PIPELINE_WORK_DIR_MAX 1024
#define LANG_LLVM_PIPELINE_TOOL_PATH_MAX 4096
#define LANG_LLVM_PIPELINE_BOLT_DETAIL_MAX 64

typedef enum LangLlvmTarget {
  LANG_LLVM_TARGET_X86_64 = 0,
  LANG_LLVM_TARGET_AARCH64 = 1,
  LANG_LLVM_TARGET_RISCV64 = 2
} LangLlvmTarget;

typedef enum LangLlvmInputKind {
  LANG_LLVM_INPUT_AUTO = 0,
  LANG_LLVM_INPUT_SOURCE = 1,
  LANG_LLVM_INPUT_IR = 2
} LangLlvmInputKind;

typedef enum LangLlvmOutputKind {
  LANG_LLVM_OUTPUT_EXECUTABLE = 0,
  LANG_LLVM_OUTPUT_OBJECT = 1,
  LANG_LLVM_OUTPUT_ASSEMBLY = 2,
  /* Textual LLVM IR: the emitted module (including debug metadata) is
   * installed verbatim. No external tool runs and no optional optimization
   * stage applies. Distinct from Lang IR (`lang build --emit=ir` with a
   * non-LLVM backend), which emits Lang's own stack IR. */
  LANG_LLVM_OUTPUT_IR = 3,
  /* Shared library (`-shared -fPIC`). Emitted Lang modules use
   * LANG_LLVM_EMIT_SHARED (no C main wrapper, globals initializer registered
   * in llvm.global_ctors) and the shared runtime object is linked in.
   * PGO training/BOLT are rejected because they need an executable. */
  LANG_LLVM_OUTPUT_SHARED = 4
} LangLlvmOutputKind;

typedef enum LangLlvmPgoMode {
  LANG_LLVM_PGO_NONE = 0,
  LANG_LLVM_PGO_GENERATE = 1,
  LANG_LLVM_PGO_USE = 2
} LangLlvmPgoMode;

typedef enum LangLlvmStageStatus {
  LANG_LLVM_STAGE_SKIPPED = 0,
  LANG_LLVM_STAGE_USED = 1,
  LANG_LLVM_STAGE_FALLBACK = 2,
  LANG_LLVM_STAGE_FAILED = 3
} LangLlvmStageStatus;

typedef struct LangLlvmPipelineOptions {
  /* LLVM optimization level 0..3. `lang_llvm_pipeline_options_init` sets 2. */
  int opt_level;
  /* Native target: x86-64 (default, links against the host libc/CRT),
   * AArch64 Linux (freestanding `--target=aarch64-linux-gnu -nostdlib`).
   * RISC-V 64 Linux (`--target=riscv64-linux-gnu`) is supported for
   * object/assembly/IR emission; executable/shared linking requires a
   * RISC-V shared runtime that is not provided and fails closed.
   * `lang_llvm_pipeline_options_init` sets X86_64. */
  LangLlvmTarget target;
  /* Run the deterministic IR min-size pass before LLVM emission. */
  int min_size;
  /* Frontend module parse workers (1 = sequential; default). Parsed IR and
   * output artifacts are identical for any worker count. */
  unsigned jobs;
  /* Output product: linked executable (default), relocatable object,
   * textual assembly, or textual LLVM IR.  Object/assembly outputs compile the
   * emitted LLVM IR with `clang -c` / `clang -S` and do not link the runtime
   * or run BOLT.  IR output installs the emitted textual LLVM IR verbatim
   * without invoking any external tool. */
  LangLlvmOutputKind output_kind;
  /* Input classification for the `..._build_path` entry point. AUTO treats
   * `.ll`/`.llvm` files (and files whose header looks like LLVM IR) as IR and
   * everything else as Lang source. Ignored by `..._build_module`. */
  LangLlvmInputKind input_kind;

  /* PGO mode. GENERATE requires pgo_profile_path; USE treats
   * pgo_profile_path as the input `.profdata`. */
  LangLlvmPgoMode pgo_mode;
  const char *pgo_profile_path;
  /* Additional `.profdata` inputs merged with `pgo_profile_path` when
   * `pgo_mode == LANG_LLVM_PGO_USE` (up to 64). Supports aggregating profiles
   * collected from separate builds/binaries via `llvm-profdata merge`. */
  const char *const *pgo_extra_profiles;
  int pgo_extra_profile_count;
  /* Optional raw profile base path for GENERATE. Defaults to
   * `<pgo_profile_path>.raw`. For `pgo_runs == 1` the raw profile is written
   * to this exact path; for `pgo_runs > 1` run `i` (0-based) writes
   * `<base>.<i>`. Auto-named raw profiles are removed after a successful
   * merge; an explicitly supplied base is kept after a successful merge.
   * Any raw profiles created by a failed build are removed. */
  const char *pgo_raw_profile_path;
  /* When nonzero in GENERATE mode, run the instrumented executable after
   * clang links it and merge the resulting raw profile(s) with llvm-profdata. */
  int pgo_train;
  /* Number of instrumented training runs executed when pgo_train is set.
   * Must be >= 1; `lang_llvm_pipeline_options_init` sets 1. Each run writes a
   * distinct raw profile and all raw profiles are merged in run order with
   * `llvm-profdata merge -sparse`. */
  int pgo_runs;
  /* Arguments passed to the instrumented executable during training (argv[0]
   * is supplied by the pipeline). May be NULL when train_argc == 0. */
  const char *const *train_argv;
  int train_argc;

  /* AutoFDO sample profile for `-fprofile-sample-use=<path>`. */
  const char *autofdo_profile_path;

  /* Optional deterministic Lang IR execution profile for the shared IR
   * hot/cold basic-block layout pass before LLVM emission. NULL disables. */
  const char *ir_profile_path;

  /* Optional runtime block-counter instrumentation output path embedded in
   * executable builds. NULL disables. */
  const char *profile_out_path;

  /* Optional optimization toggles. */
  int lto;
  int bolt;
  /* Optional BOLT data profile (`-data=<path>`). */
  const char *bolt_profile_path;

  /* Tool overrides. NULL/empty falls back to CLANG / LLVM_PROFDATA /
   * LLVM_BOLT (or LLVM_BOLT_PATH) environment variables, then `clang` /
   * `llvm-profdata` / `llvm-bolt` discovery. BOLT discovery also tries
   * versioned `llvm-bolt-<N>` binaries on PATH and standard LLVM install
   * directories (`/usr/lib/llvm-<ver>/bin`, ...). */
  const char *clang_path;
  const char *llvm_profdata_path;
  const char *llvm_bolt_path;
  /* Optional linker override for AArch64 cross-links (passed to clang as
   * `--ld-path=<path>`). NULL/empty falls back to the LANG_LLVM_LLD
   * environment variable, then `ld.lld`/`lld` discovery. */
  const char *lld_path;
  /* Optional target sysroot passed to every clang invocation as
   * `--sysroot=<path>` (target headers/libraries/CRT are resolved inside
   * this directory; no guessed fallback). NULL/empty leaves clang's default
   * search paths for the selected target. */
  const char *sysroot;

  /* Shared Lang runtime assembly source. NULL/empty uses the target default
   * (`src/runtime/librt_x64.S` for x86-64, `src/runtime/librt_arm64.S` for
   * AArch64), then the LANG_LLVM_RUNTIME environment variable, then
   * repository-root discovery relative to the compiler source, current
   * working directory, and executable path. */
  const char *runtime_path;

  /* `-frandom-seed=<seed>`. NULL/empty uses LANG_LLVM_PIPELINE_DEFAULT_SEED. */
  const char *random_seed;

  /* Keep the per-build temporary work directory next to the output and
   * report its path in `report->retained_work_dir`. */
  int keep_temps;
  /* Print external commands to stderr before running them. */
  int verbose;
} LangLlvmPipelineOptions;

typedef struct LangLlvmPipelineReport {
  LangLlvmStageStatus lto;
  LangLlvmStageStatus pgo;
  LangLlvmStageStatus autofdo;
  LangLlvmStageStatus bolt;
  /* Output product produced by this build. */
  LangLlvmOutputKind output_kind;
  /* Target selected for this build. */
  LangLlvmTarget target;
  /* 1 when the input was textual LLVM IR, 0 for source/module input. */
  int input_was_ir;
  /* PGO generation details. */
  int pgo_instrumented;
  int pgo_trained;
  int pgo_profile_written;
  /* Training executions performed and non-empty raw profiles collected. */
  int pgo_runs;
  int pgo_trained_raws;
  /* Tool discovery results. */
  int clang_available;
  int llvm_profdata_available;
  int llvm_bolt_available;
  /* BOLT details (populated even when BOLT is disabled/unavailable). */
  char bolt_tool[LANG_LLVM_PIPELINE_TOOL_PATH_MAX];
  int bolt_profile_used;
  /* Stable detail token: "disabled", "not_run", "not_found", "used",
   * "used_without_profile", or "failed". */
  char bolt_detail[LANG_LLVM_PIPELINE_BOLT_DETAIL_MAX];
  /* Structured PGO detail token: "disabled", "not_run", "instrumented",
   * "trained", "trained_no_profdata", "profile_written", "profile_used",
   * "profile_unavailable", "profile_rejected", or "failed". */
  char pgo_detail[LANG_LLVM_PIPELINE_BOLT_DETAIL_MAX];
  /* Structured AutoFDO detail token: "disabled", "not_run", "profile_used",
   * "profile_unavailable", "profile_rejected", or "failed". */
  char autofdo_detail[LANG_LLVM_PIPELINE_BOLT_DETAIL_MAX];
  /* Number of clang invocations (runtime assembly, AArch64 startup
   * assembly, and IR compile/link, including fallback retries). */
  int clang_invocations;
  /* Path of the retained temporary work directory when keep_temps is set. */
  char retained_work_dir[LANG_LLVM_PIPELINE_WORK_DIR_MAX];
} LangLlvmPipelineReport;

/* Populate `options` with deterministic defaults (opt_level 2, no optional
 * stages, default seed, tool overrides unset). Safe with NULL. */
void lang_llvm_pipeline_options_init(LangLlvmPipelineOptions *options);

/* Zero-initialise a report (all stage statuses SKIPPED). Safe with NULL. */
void lang_llvm_pipeline_report_init(LangLlvmPipelineReport *report);

/* Human/stable names: "skipped", "used", "fallback", "failed". */
const char *lang_llvm_pipeline_stage_status_name(LangLlvmStageStatus status);

/* Human/stable target names: "x86_64", "aarch64", or "unknown". */
const char *lang_llvm_pipeline_target_name(LangLlvmTarget target);

/* Human/stable output names: "executable", "object", "assembly", "ir", or
 * "unknown". */
const char *lang_llvm_pipeline_output_name(LangLlvmOutputKind output);

/* Build a native executable from a verified `LangIrModule`. The module is not
 * modified. `out_path` is installed atomically on success. */
int lang_llvm_pipeline_build_module(const LangIrModule *mod,
                                    const char *out_path,
                                    const LangLlvmPipelineOptions *options,
                                    LangLlvmPipelineReport *report);

/* Build a native executable from a Lang source path or textual LLVM IR path
 * (selected by `options->input_kind`; AUTO by default). */
int lang_llvm_pipeline_build_path(const char *input_path, const char *out_path,
                                  const LangLlvmPipelineOptions *options,
                                  LangLlvmPipelineReport *report);

/* Multi-module / static-library LTO entry point.
 *
 * Link one or more relocatable objects (`.o`), static archives (`.a`),
 * shared libraries (`.so`) and textual LLVM IR files (`.ll`/`.llvm`) into a
 * native executable using the same deterministic environment, target/lld
 * handling, shared-runtime link, LTO fallback, PGO use/AutoFDO and BOLT
 * stages as `lang_llvm_pipeline_build_path`.
 *
 * Inputs are linked in caller order (important for static archives). LLVM IR
 * inputs are compiled to deterministic fixed-name objects in the build work
 * directory first; `.o`/`.a`/`.so` inputs are passed through unchanged.
 * `options->lto` enables `-flto` on both IR compilation and the final link;
 * if the link fails with LTO it retries without `-flto` and reports `fallback`.
 * `options->lld_path` (or `LANG_LLVM_LLD`/discovery) selects the AArch64
 * linker. `output_kind` other than EXECUTABLE and input-kind options are not
 * applicable and rejected with return 2. `input_count` must be >= 1 and every
 * input must be readable. */
int lang_llvm_pipeline_link(const char *const *input_paths,
                            size_t input_count, const char *out_path,
                            const LangLlvmPipelineOptions *options,
                            LangLlvmPipelineReport *report);

/* Alias for `lang_llvm_pipeline_link` used by CLI/multi-module callers. */
int lang_llvm_pipeline_build_multi(const char *const *input_paths,
                                   size_t input_count, const char *out_path,
                                   const LangLlvmPipelineOptions *options,
                                   LangLlvmPipelineReport *report);

/* Print a deterministic one-line human summary (`json == 0`) or a
 * schema_version 1 JSON object (`json != 0`) describing stage statuses and
 * tool availability. Safe with NULL output/report (no-op). */
void lang_llvm_pipeline_report_print(FILE *out,
                                     const LangLlvmPipelineReport *report,
                                     int json);

#ifdef __cplusplus
}
#endif

#endif /* LANG_BUILD_LLVM_PIPELINE_H */
