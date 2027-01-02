/*
 * link_pipeline.h — CLI-ready linker pipeline around the built-in static
 * ELF64 x86-64 linker in src/backend/elf_exec.{h,c}.
 *
 * The pipeline links one or more ET_REL ELF64 x86-64 objects (including
 * objects emitted by the direct x86-64 backend) or Unix `ar` archives
 * (`.a`, ordinary ELF64 ET_REL members extracted on demand) into a
 * deterministic executable, static PIE, shared `ET_DYN` object or merged
 * relocatable object.  For shared output, ET_DYN `.so` inputs are accepted
 * and become `DT_NEEDED` dependencies.  It validates inputs, emits
 * structured diagnostics, and installs file outputs atomically (temporary
 * file in the destination directory, fsync, rename).
 *
 * All link entry points return 0 (LANG_LINK_OK) on success and a negative
 * LangLinkError on failure.  Output buffers are owned by the caller and
 * released with lang_link_free().
 */
#ifndef LANG_BUILD_LINK_PIPELINE_H
#define LANG_BUILD_LINK_PIPELINE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Status codes.  The first nine values intentionally match ElfExecError in
 * src/backend/elf_exec.h; IO and unavailable-linker errors extend them. */
typedef enum {
    LANG_LINK_OK = 0,
    LANG_LINK_ERR_INVALID = -1,     /* malformed arguments/options */
    LANG_LINK_ERR_NOMEM = -2,       /* allocation failure */
    LANG_LINK_ERR_TOO_LARGE = -3,   /* image or object exceeds limits */
    LANG_LINK_ERR_BAD_ELF = -4,     /* malformed input ELF object */
    LANG_LINK_ERR_UNSUPPORTED = -5, /* unsupported ELF/reloc construct */
    LANG_LINK_ERR_UNDEFINED = -6,   /* unresolved strong symbol/entry */
    LANG_LINK_ERR_DUPLICATE = -7,   /* duplicate strong definition */
    LANG_LINK_ERR_RELOC = -8,       /* relocation overflow/invalid target */
    LANG_LINK_ERR_RANGE = -9,       /* symbol/section/line out of range */
    LANG_LINK_ERR_IO = -10,         /* file read/write failure */
    LANG_LINK_ERR_UNAVAILABLE = -11 /* built-in linker not linked in */
} LangLinkError;

/* Optional expected input machine for `LangLinkOptions.target_machine`.
 * 0 accepts either supported machine (the normal auto-detected behavior);
 * the supported targets are Linux ELF64 x86-64, AArch64 and RISC-V 64. */
#define LANG_LINK_MACHINE_ANY 0
#define LANG_LINK_MACHINE_X86_64 62
#define LANG_LINK_MACHINE_AARCH64 183
#define LANG_LINK_MACHINE_RISCV64 243

/* One in-memory input ELF64 x86-64, AArch64 or RISC-V 64 relocatable object.  `data` is borrowed
 * for the duration of the link call; `name` is an optional diagnostic
 * label (paths are recommended when linking files). */
typedef struct {
    const uint8_t *data;
    size_t size;
    const char *name;
} LangLinkInput;

typedef enum {
    LANG_LINK_OUTPUT_EXECUTABLE = 0,
    LANG_LINK_OUTPUT_RELOCATABLE = 1,
    /* Static PIE: deterministic ET_DYN executable with PT_LOAD segments
     * based at 0, a PT_DYNAMIC table (DT_RELA/DT_RELASZ/DT_RELAENT/
     * DT_NULL), R_X86_64_RELATIVE entries for absolute data/GOT pointers
     * and a self-relocating startup that applies them before calling the
     * entry function.  Selected by `lang link --pie`. */
    LANG_LINK_OUTPUT_PIE = 2,
    /* Shared object: deterministic ET_DYN shared library with dynamic
     * symbol/string/hash tables, dynamic relocations, PLT/GOT support and
     * exported defined global symbols.  Selected by `lang link --shared`. */
    LANG_LINK_OUTPUT_SHARED = 3,
    /* Dynamic executable: deterministic ET_EXEC executable with PT_INTERP,
     * PT_DYNAMIC, `.dynsym`/`.dynstr`/`.hash`, `.rela.dyn`/`.rela.plt`,
     * PLT/GOT, DT_NEEDED and undefined symbols resolved by the dynamic
     * loader (for example libc `puts`/`exit`).  Selected by
     * `lang link --dynamic` or `--dynamic-linker PATH`. */
    LANG_LINK_OUTPUT_DYNAMIC = 4,
    /* Dynamic PIE executable: deterministic ET_DYN executable linked at
     * virtual address 0 with PT_INTERP, PT_DYNAMIC, `.dynsym`/`.dynstr`/
     * `.hash`, `.rela.dyn`/`.rela.plt`, PLT/GOT, DT_NEEDED and
     * DT_FLAGS_1/DF_1_PIE, relocated by the dynamic loader.  Absolute
     * 64-bit data relocations become R_*_RELATIVE dynamic relocations;
     * non-PIC 32-bit absolute/instruction relocations are rejected.
     * Selected by `lang link --dynamic-pie`. */
    LANG_LINK_OUTPUT_DYNAMIC_PIE = 5
} LangLinkOutputKind;

typedef enum {
    /* `_start` if defined, otherwise synthesize startup calling `main`. */
    LANG_LINK_ENTRY_AUTO = 0,
    /* Use entry_symbol (default "_start") directly, no startup code. */
    LANG_LINK_ENTRY_SYMBOL = 1,
    /* Synthesize startup calling entry_symbol (default "main"). */
    LANG_LINK_ENTRY_STARTUP_MAIN = 2
} LangLinkEntryMode;

/* Executable output options (mapped to ELF_EXEC_OPT_*). */
enum {
    LANG_LINK_OPT_SECTION_TABLE = 1u << 0,
    LANG_LINK_OPT_SYMBOL_TABLE = 1u << 1,
    LANG_LINK_OPT_DEBUG_LINE = 1u << 2
};

/* Linker behavior flags (mapped to ELF_LINK_FLAG_*). */
enum {
    /* Route eligible R_X86_64_PLT32 calls through generated PLT stubs. */
    LANG_LINK_FLAG_FORCE_PLT = 1u << 0,
    /* Garbage-collect unreachable allocated input sections for executable
     * output (entry symbol is the root; `.bss` is retained). */
    LANG_LINK_FLAG_GC_SECTIONS = 1u << 1,
    /* Fold identical live executable sections (ICF) and merge identical
     * read-only data sections in executable output.  The fold decision is
     * computed by the section-level size pass (`src/backend/size_pass.{h,c}`)
     * and verified against the linker's full relocation semantics; symbols
     * and relocations are rewritten to the surviving representative.  The
     * `lang link --min-size` CLI flag enables GC + ICF and
     * `lang link --icf` enables ICF alone.  Applies to relocatable output too. */
    LANG_LINK_FLAG_ICF = 1u << 2,
    /* Lazy PLT binding for x86-64 dynamic/shared output: omit DT_BIND_NOW /
     * DF_BIND_NOW / DF_1_NOW and emit resolver-style PLT stubs.  The default
     * (flag clear) is eager BIND_NOW binding. */
    LANG_LINK_FLAG_LAZY_BIND = 1u << 3,
    /* Shared-library semantics: calls to defined default-visibility
     * functions use PLT JUMP_SLOT relocations so runtime interposition
     * (LD_PRELOAD / earlier DSO) can override them. */
    LANG_LINK_FLAG_INTERPOSE = 1u << 4
};

/* Optional deterministic debug-line row.  `offset` is a byte offset into
 * the linked user .text (excluding any generated startup bytes). */
typedef struct {
    uint32_t offset;
    uint32_t line;
    uint32_t column;
} LangLinkLineEntry;

typedef enum {
    LANG_LINK_DIAG_NOTE = 0,
    LANG_LINK_DIAG_WARNING = 1,
    LANG_LINK_DIAG_ERROR = 2
} LangLinkSeverity;

/* A diagnostic delivered to the callback.  `message` and `object_name` are
 * only valid during the callback invocation.  `object_index` is SIZE_MAX
 * when the diagnostic is not tied to one input object. */
typedef struct {
    int severity; /* LangLinkSeverity */
    int code;     /* LangLinkError, or LANG_LINK_OK for notes */
    size_t object_index;
    const char *object_name;
    const char *message;
} LangLinkDiagnostic;

typedef void (*LangLinkDiagnosticFn)(void *user_data,
                                     const LangLinkDiagnostic *diag);

typedef struct {
    /* 0 selects the built-in default base address.  Otherwise must be
     * page-aligned (4096). */
    uint64_t base_vaddr;
    int output_kind; /* LangLinkOutputKind */
    /* Optional expected input ELF machine (LANG_LINK_MACHINE_*).  When
     * nonzero, every preflighted input object must match this machine or
     * the link fails with LANG_LINK_ERR_UNSUPPORTED.  `--target` sets this
     * to reject cross-architecture inputs instead of guessing output. */
    int target_machine;
    int entry_mode;  /* LangLinkEntryMode; ignored for relocatable output */
    const char *entry_symbol; /* NULL picks the entry mode's default */
    unsigned options;    /* LANG_LINK_OPT_* */
    unsigned link_flags; /* LANG_LINK_FLAG_* */
    const LangLinkLineEntry *lines;
    size_t line_count;
    const char *debug_file; /* source name for .debug_line */
    /* Dynamic executable only: PT_INTERP interpreter path; NULL selects the
     * Linux x86-64 default "/lib64/ld-linux-x86-64.so.2". */
    const char *dynamic_linker;
    /* Shared/dynamic output: extra DT_NEEDED library names (SONAMEs or
     * filenames) emitted before names derived from `.so` input files. */
    const char *const *needed_libraries;
    size_t needed_library_count;
    /* Shared/dynamic output metadata: DT_SONAME value (`--soname`),
     * DT_RPATH (`--rpath --disable-new-dtags`) and DT_RUNPATH (`--rpath`
     * with default new dtags, or `--runpath`).  NULL omits the tag; empty
     * strings and rpath+runpath together are rejected, as is any of them
     * for executable/PIE/relocatable output. */
    const char *soname;
    const char *rpath;
    const char *runpath;
    /* Optional GNU ld linker script path for the supported subset:
     * ENTRY(sym), `. = ADDR;` base address, `.text ADDR` / `.text ALIGN(n)`
     * placement, SECTIONS grouping entries for .text/.rodata/.data/.bss, and
     * absolute symbol assignments (`sym = 0x...;`, `PROVIDE(...)`).  More
     * elaborate placement/alignment directives produce structured
     * LANG_LINK_ERR_UNSUPPORTED diagnostics. */
    const char *linker_script_path;
    /* Output file mode for lang_link_files(); 0 picks 0755 for executables,
     * dynamic executables, PIE and shared objects, and 0644 for relocatable
     * objects. */
    unsigned file_mode;
    /* If on_diagnostic is NULL, diagnostics are rendered to stderr. */
    LangLinkDiagnosticFn on_diagnostic;
    void *diag_user_data;
} LangLinkOptions;

/* Zero-initialize `options` to the default configuration (executable,
 * entry AUTO, default base).  Passing NULL options to any link function is
 * equivalent to passing a default-initialized structure. */
void lang_link_options_init(LangLinkOptions *options);

/* Stable error-code names ("ok", "invalid", ..., "unavailable") and
 * one-line human descriptions. */
const char *lang_link_error_name(int code);
const char *lang_link_error_message(int code);

/* Render one diagnostic as human-readable text or as a single JSON object
 * line (schema_version 1).  `out` must be non-NULL. */
void lang_link_render_diagnostic(FILE *out, const LangLinkDiagnostic *diag,
                                 int json);

/* Link in-memory objects to a malloc'd executable or merged relocatable
 * object.  On failure *out_buf is NULL and *out_len is 0. */
int lang_link_objects(const LangLinkInput *objects, size_t object_count,
                      const LangLinkOptions *options, uint8_t **out_buf,
                      size_t *out_len);

/* Read object files (or Unix `ar` archives, detected by magic) from `paths`,
 * then link them as with lang_link_objects().  File read failures return
 * LANG_LINK_ERR_IO (or LANG_LINK_ERR_TOO_LARGE for oversized inputs). */
int lang_link_object_files(const char *const *paths, size_t path_count,
                           const LangLinkOptions *options, uint8_t **out_buf,
                           size_t *out_len);

/* Full file-to-file pipeline: read input objects, link, and atomically
 * install the output at `output_path`.  If linking fails, `output_path` is
 * left untouched. */
int lang_link_files(const char *const *paths, size_t path_count,
                    const LangLinkOptions *options, const char *output_path);

/* Atomically write `size` bytes to `path` with Unix mode `mode` (0 picks
 * 0644): creates a temporary file in the destination directory, writes and
 * fsyncs it, then renames it into place.  Returns 0 on success, -1 with
 * errno set on failure; the destination is untouched on failure and any
 * temporary file is removed. */
int lang_link_write_file_atomic(const char *path, const uint8_t *data,
                                size_t size, unsigned mode);

/* Default file mode for an output kind: 0755 executable/PIE/shared, 0644
 * relocatable. */
unsigned lang_link_default_file_mode(int output_kind);

/* Release a buffer returned by lang_link_objects()/_object_files(). */
void lang_link_free(uint8_t *buf);

#ifdef __cplusplus
}
#endif

#endif /* LANG_BUILD_LINK_PIPELINE_H */
