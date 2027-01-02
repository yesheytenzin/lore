/*
 * elf_exec.h — deterministic ELF64 x86-64/AArch64/RISC-V 64 executable
 * emitter and built-in static linker for the direct backends.
 *
 * The emitter builds Linux ET_EXEC/ET_DYN images directly from code,
 * read-only data, writable data and bss sections, optionally prepending a
 * generated `_start` that aligns the stack, calls `main` and exits with
 * main's return value.  Writable data/bss are placed in a separate
 * page-aligned R+W PT_LOAD segment; text (and read-only data) live in an
 * R+X segment, so no loadable segment is writable and executable at the
 * same time.
 *
 * Output is a pure function of the caller's description: no timestamps,
 * build IDs, host paths or other non-deterministic data are emitted.
 *
 * The built-in linker accepts ELF64 x86-64 and AArch64 (EM_AARCH64)
 * relocatable objects (ET_REL, homogeneous per link) with
 * `.text`/`.rodata`/`.data`/`.bss` (plus `.xxx.*` subsections), merges
 * sections and symbols, resolves global/weak/common symbols, applies RELA
 * relocations (x86-64: 64, 32, 32S, PC32, PLT32, PC64, GOTPCREL and the
 * GOTPCRELX forms; AArch64: ABS64/32/16, PREL64/32/16, ADRP/ADR page and
 * low-12 forms, MOVW absolute/page-relative groups, CONDBR19/LD_PREL_LO19,
 * JUMP26/CALL26 and ADR_GOT_PAGE/LD64_GOT_LO12_NC/GOT_LD_PREL19),
 * creates GOT slots, optional PLT stubs and self-relocating static PIE
 * startup code, and emits an executable, a static PIE or a merged
 * relocatable object.  Both machines also support shared/dynamic output:
 * deterministic ET_DYN shared libraries and ET_EXEC dynamic executables
 * with PT_DYNAMIC, .dynsym/.dynstr/.hash, .rela.dyn/.rela.plt, PLT/GOT
 * (x86-64 `ff 25` stubs, AArch64 16-byte `adrp/ldr/br/nop` stubs), PLT/GOT
 * dynamic relocations, and (for dynamic executables) PT_INTERP and
 * DT_NEEDED libc resolution.  AArch64 defaults to
 * `/lib/ld-linux-aarch64.so.1`.  Link-time `--icf` folding via size_pass
 * handles both x86-64 and the AArch64 relocation subset.
 *
 * All emitters return 0 (ELF_EXEC_OK) on success and a negative
 * ElfExecError on failure.  On success *out_buf is a malloc'd buffer
 * owned by the caller and released with elf_exec_free(); *out_len is its
 * size.
 */
#ifndef LANG_BACKEND_ELF_EXEC_H
#define LANG_BACKEND_ELF_EXEC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ELF_EXEC_DEFAULT_BASE 0x400000u
#define ELF_EXEC_PAGE_SIZE 0x1000u

/* Target machine for elf_exec_emit() and linker input selection. */
enum {
    ELF_EXEC_MACHINE_X86_64 = 0,
    ELF_EXEC_MACHINE_AARCH64 = 1,
    ELF_EXEC_MACHINE_RISCV64 = 2
};

typedef enum {
    ELF_EXEC_OK = 0,
    ELF_EXEC_ERR_INVALID = -1,     /* malformed arguments/description */
    ELF_EXEC_ERR_NOMEM = -2,       /* allocation failure */
    ELF_EXEC_ERR_TOO_LARGE = -3,   /* image exceeds fixed layout limits */
    ELF_EXEC_ERR_BAD_ELF = -4,     /* malformed input ELF object */
    ELF_EXEC_ERR_UNSUPPORTED = -5, /* unsupported ELF/reloc construct */
    ELF_EXEC_ERR_UNDEFINED = -6,   /* unresolved strong symbol */
    ELF_EXEC_ERR_DUPLICATE = -7,   /* duplicate strong definition */
    ELF_EXEC_ERR_RELOC = -8,       /* relocation overflow/invalid target */
    ELF_EXEC_ERR_RANGE = -9        /* symbol/section/line out of range */
} ElfExecError;

/* Options for elf_exec_emit() and executable linker output. */
enum {
    ELF_EXEC_OPT_SECTION_TABLE = 1u << 0,
    ELF_EXEC_OPT_SYMBOL_TABLE = 1u << 1,
    ELF_EXEC_OPT_DEBUG_LINE = 1u << 2
};

/* Entry style for elf_exec_emit(). */
enum {
    /* Entry is at text + entry_offset; caller supplied the startup code. */
    ELF_EXEC_ENTRY_EXPLICIT = 0,
    /* Emit `_start` that aligns the stack, calls main and exits. */
    ELF_EXEC_ENTRY_STARTUP_MAIN = 1
};

/* Section kinds used by symbol descriptions. */
enum {
    ELF_EXEC_SECTION_TEXT = 0,
    ELF_EXEC_SECTION_RODATA = 1,
    ELF_EXEC_SECTION_DATA = 2,
    ELF_EXEC_SECTION_BSS = 3,
    ELF_EXEC_SECTION_ABS = 4,
    ELF_EXEC_SECTION_TLS_DATA = 5,
    ELF_EXEC_SECTION_TLS_BSS = 6
};

/* Symbol bindings (ELF STB_* values). */
enum {
    ELF_EXEC_SYM_LOCAL = 0,
    ELF_EXEC_SYM_GLOBAL = 1,
    ELF_EXEC_SYM_WEAK = 2
};

/* Symbol types (ELF STT_* values). */
enum {
    ELF_EXEC_TYPE_NOTYPE = 0,
    ELF_EXEC_TYPE_OBJECT = 1,
    ELF_EXEC_TYPE_FUNC = 2,
    ELF_EXEC_TYPE_SECTION = 3,
    ELF_EXEC_TYPE_TLS = 6
};

/* Optional debug-line row.  `offset` is a byte offset into the user text
 * (excluding any generated startup bytes); `line` is 1-based. */
typedef struct {
    uint32_t offset;
    uint32_t line;
    uint32_t column;
} ElfExecLineEntry;

/* Extra symbol for the emitter's optional symbol table.  For section
 * kinds, `value` is an offset relative to the start of that user section
 * (for TEXT, relative to the start of the caller's text, before any
 * generated startup bytes).  For ABS, `value` is the absolute address. */
typedef struct {
    const char *name;
    int section; /* ELF_EXEC_SECTION_* */
    uint64_t value;
    uint64_t size;
    int bind; /* ELF_EXEC_SYM_* */
    int type; /* ELF_EXEC_TYPE_* */
} ElfExecSymbol;

/* One R_X86_64_RELATIVE dynamic relocation for static PIE output.  `offset`
 * is the link-time virtual address of the 8-byte field to patch (which must
 * live in the writable data segment) and `addend` is the link-time target
 * address.  The self-relocating startup applies every entry before calling
 * `main`: *(load_bias + offset) = load_bias + addend. */
typedef struct {
    uint64_t offset;
    uint64_t addend;
} ElfExecRela;

/* One deferred PC-relative relocation in a non-alloc debug/unwind section.
 * The linker writes a section-relative placeholder during merging; the final
 * emitter subtracts the section's virtual address once layout is known.
 * `section` uses the linker's internal debug-section ordinal (0 debug_line,
 * 1 debug_info, 2 debug_abbrev, 3 debug_str, 4 debug_loc, 5 eh_frame,
 * 6 eh_frame_hdr); `width` is 4 or 8 bytes. */
typedef struct {
    uint8_t section;
    uint8_t width;
    uint64_t offset;
} ElfExecDbgPcrel;

/* Description of an executable image. */
typedef struct {
    int machine; /* ELF_EXEC_MACHINE_*; 0 (x86-64) when zero-initialized */
    const uint8_t *text; /* user machine code (may be NULL if text_size==0) */
    size_t text_size;
    const uint8_t *rodata;
    size_t rodata_size;
    const uint8_t *data;
    size_t data_size;
    size_t bss_size;
    size_t bss_align; /* 0 means 16; must be a power of two */
    /* Optional TLS image: .tdata template bytes, trailing .tbss NOBITS
     * size and combined alignment.  When tls_size or tls_tbss_size is
     * nonzero the image emits PT_TLS, `.tdata`/`.tbss` sections and
     * writable-segment storage for the template. */
    const uint8_t *tls_data;
    size_t tls_size;
    size_t tls_tbss_size;
    size_t tls_align; /* 0 means 1; must be a power of two */
    uint64_t base_vaddr; /* 0 means ELF_EXEC_DEFAULT_BASE; page aligned */
    int entry_mode; /* ELF_EXEC_ENTRY_* */
    size_t entry_offset; /* EXPLICIT: offset into user text */
    size_t main_offset; /* STARTUP_MAIN: offset into user text */
    /* Optional runtime initializer called by the static-PIE startup before
     * main (AArch64 __lang_rt_init); ignored when init_defined == 0. */
    int init_defined;
    size_t init_offset;
    const ElfExecSymbol *symbols;
    size_t symbol_count;
    const char *debug_file; /* source name for .debug_line */
    const ElfExecLineEntry *lines;
    size_t line_count;
    unsigned options; /* ELF_EXEC_OPT_* */
    /* Static PIE output: when nonzero, emit an ET_DYN image whose PT_LOAD
     * segments are based at virtual address 0, with a PT_DYNAMIC table
     * (DT_RELA/DT_RELASZ/DT_RELAENT/DT_NULL), a `.rela.dyn` table of
     * R_X86_64_RELATIVE entries built from `relas`, and a self-relocating
     * `_start` that computes the load bias, applies those relocations and
     * then calls the entry function (entry_mode must be
     * ELF_EXEC_ENTRY_STARTUP_MAIN and base_vaddr must be 0). */
    int pie;
    const ElfExecRela *relas;
    size_t rela_count;
    /* Optional linker-script .text placement (non-PIE executables). */
    uint64_t script_text_vaddr;
    uint64_t script_text_align;
    /* Optional prebuilt non-alloc debug/unwind sections (merged & relocated
     * from input objects by the built-in linker). */
    const uint8_t *raw_debug_line;
    size_t raw_debug_line_len;
    const uint8_t *debug_info;
    size_t debug_info_len;
    const uint8_t *debug_abbrev;
    size_t debug_abbrev_len;
    const uint8_t *debug_str;
    size_t debug_str_len;
    const uint8_t *debug_loc;
    size_t debug_loc_len;
    const uint8_t *eh_frame;
    size_t eh_frame_len;
    /* Optional deferred PC-relative fixups in the debug/unwind sections
     * above; applied by elf_exec_emit() with the final section addresses. */
    const ElfExecDbgPcrel *debug_pcrels;
    size_t debug_pcrel_count;
} ElfExecImage;

/* Emit an ET_EXEC (or ET_DYN static PIE when image->pie is set) Linux
 * x86-64 image for `image`. */
int elf_exec_emit(const ElfExecImage *image, uint8_t **out_buf,
                  size_t *out_len);

/* Free a buffer returned by any emitter/linker in this module. */
void elf_exec_free(uint8_t *buf);

/* --------------------------------------------------------------------- */
/* Built-in static linker                                                 */
/* --------------------------------------------------------------------- */

/* One input ELF64 x86-64 ET_REL object.  `data` is borrowed and must
 * remain valid for the duration of the link call.  `name` is optional and
 * used only as a diagnostic label. */
typedef struct {
    const uint8_t *data;
    size_t size;
    const char *name;
} ElfLinkObject;

enum {
    ELF_LINK_OUTPUT_EXECUTABLE = 0,
    ELF_LINK_OUTPUT_RELOCATABLE = 1,
    /* Static PIE: deterministic ET_DYN executable with PT_LOAD segments
     * based at 0, a PT_DYNAMIC table, R_X86_64_RELATIVE entries for
     * absolute data/GOT pointers and a self-relocating startup. */
    ELF_LINK_OUTPUT_PIE = 2,
    /* Shared object: deterministic ET_DYN shared library with PT_DYNAMIC,
     * `.dynsym`/`.dynstr`/`.hash`, optional DT_SONAME/DT_RPATH/DT_RUNPATH,
     * `.rela.dyn`/`.rela.plt`, `.plt`,
     * `.got`/`.got.plt`, exported defined global symbols, and dynamic
     * relocations for PIC data/GOT/PLT references.  Undefined symbols in
     * inputs become dynamic undefined symbols resolved by the loader. */
    ELF_LINK_OUTPUT_SHARED = 3,
    /* Dynamic executable: deterministic ET_EXEC image (base_vaddr default
     * 0x400000) with PT_INTERP, PT_DYNAMIC, PT_LOAD segments, `.dynsym`/
     * `.dynstr`/`.hash`, `.rela.dyn`/`.rela.plt`, `.plt`/`.got`/`.got.plt`
     * and DT_NEEDED libraries.  Undefined globals are resolved by the
     * dynamic loader through PLT/GOT/dynamic relocations (for example libc
     * `puts`/`exit`).  A generated `_start` calls `main` and then libc
     * `exit` when no input defines `_start`; CRT objects passed as ordinary
     * ET_REL inputs (for example `crt1.o`) are linked normally. */
    ELF_LINK_OUTPUT_DYNAMIC = 4,
    /* Dynamic PIE executable: deterministic ET_DYN image (base_vaddr must
     * be 0) with PT_INTERP, PT_DYNAMIC, `.dynsym`/`.dynstr`/`.hash`,
     * `.rela.dyn`/`.rela.plt`, `.plt`/`.got`/`.got.plt`, DT_NEEDED and
     * DT_FLAGS_1/DF_1_PIE.  Absolute 64-bit data relocations become
     * R_*_RELATIVE dynamic relocations (as for shared output) so the image
     * is load-address independent; non-PIC 32-bit absolute and absolute
     * instruction relocations are rejected as not PIE-compatible. */
    ELF_LINK_OUTPUT_DYNAMIC_PIE = 5
};

/* How the executable entry point is chosen. */
enum {
    /* `_start` if defined, otherwise synthesize startup calling `main`. */
    ELF_LINK_ENTRY_AUTO = 0,
    /* Use `entry_symbol` (default "_start") directly, no startup code. */
    ELF_LINK_ENTRY_SYMBOL = 1,
    /* Synthesize startup calling `entry_symbol` (default "main"). */
    ELF_LINK_ENTRY_STARTUP_MAIN = 2
};

/* Link options.  For relocatable output only the fields relevant to
 * symbol resolution and section merging are used. */
enum {
    /* Route eligible R_X86_64_PLT32 calls through generated PLT stubs
     * (each stub jumps indirectly through a read-only GOT slot). */
    ELF_LINK_FLAG_FORCE_PLT = 1u << 0,
    /* Garbage-collect unreachable allocated input sections (text,
     * rodata, data) for executable output.  Roots are the entry symbol
     * (plus its startup wrapper).  Relocations in retained sections keep
     * their target sections alive recursively.  `.bss` is always retained
     * so common/local-common allocation stays stable.  Relocatable output
     * treats every defined global symbol as a root. */
    ELF_LINK_FLAG_GC_SECTIONS = 1u << 1,
    /* Identical Code Folding for executable output: fold byte-, relocation-
     * and target-equivalent live code sections (and merge identical live
     * read-only data sections) onto one representative.  Folding is
     * computed by `size_pass_run()` over an adapter model of the live input
     * sections and then verified against full ELF relocation semantics;
     * symbols defined in folded sections are remapped to the representative
     * address and relocations in folded duplicates are dropped.  Writable
     * data sections are never folded.  Relocatable output applies this
     * flag after GC, folding duplicate live sections onto a representative
     * and remapping symbols/relocations like executable output. */
    ELF_LINK_FLAG_ICF_SECTIONS = 1u << 2,
    /* Lazy PLT binding for x86-64 dynamic/shared output: omit BIND_NOW and
     * emit resolver-style PLT0/PLT entries with initialized GOT.PLT slots. */
    ELF_LINK_FLAG_LAZY_BIND = 1u << 3,
    /* Shared-library interposition: route calls to defined default-
     * visibility functions through PLT JUMP_SLOT relocations so a
     * preloaded/preempting definition can override them at runtime. */
    ELF_LINK_FLAG_INTERPOSE = 1u << 4
};

/* Detailed context for the most recent link failure.  All string pointers
 * are borrowed from the input objects or static storage and are only valid
 * while the input objects stay alive.  Zero-initialized `code` means no
 * detail was recorded. */
typedef struct {
    int code;                   /* ElfExecError */
    size_t object_index;        /* SIZE_MAX when not tied to an object */
    const char *object_name;    /* borrowed diagnostic label */
    const char *section_name;   /* input section containing the site */
    uint64_t section_offset;    /* relocation offset within that section */
    uint32_t reloc_type;        /* EM_X86_64 relocation type */
    const char *symbol_name;    /* referenced symbol, if known */
    int64_t addend;             /* relocation addend */
    const char *detail;         /* static failure reason */
} ElfLinkErrorInfo;

/* Absolute symbol injected from a linker script symbol assignment. */
typedef struct {
    const char *name;
    uint64_t value;
    int provide; /* only define if not already defined by an input object */
} ElfLinkScriptSymbol;

/* Version definition exported by a shared-object (.so) input. */
typedef struct {
    const char *library; /* SONAME / DT_NEEDED name of the .so */
    const char *version; /* version name from the .so's DT_VERDEF */
} ElfLinkSharedVer;

typedef struct {
    uint64_t base_vaddr; /* 0 means ELF_EXEC_DEFAULT_BASE */
    int output_kind; /* ELF_LINK_OUTPUT_*; used by elf_link() */
    int entry_mode; /* ELF_LINK_ENTRY_* */
    const char *entry_symbol; /* NULL picks the mode's default */
    unsigned options; /* ELF_EXEC_OPT_* for executable output */
    unsigned link_flags; /* ELF_LINK_FLAG_* */
    const ElfExecLineEntry *lines;
    size_t line_count;
    const char *debug_file;
    /* Shared/dynamic output only: DT_NEEDED library names (for example a
     * `.so` filename or SONAME) emitted in order into `.dynamic`/`.dynstr`,
     * so undefined dynamic symbols can be resolved from those dependencies. */
    const char *const *needed_libraries;
    size_t needed_library_count;
    /* Optional version definitions discovered from shared-object inputs,
     * used to bind undefined versioned symbols (`sym@VER`) to the matching
     * DT_NEEDED library in `.gnu.version_r`. */
    const ElfLinkSharedVer *shared_versions;
    size_t shared_version_count;
    /* Dynamic executable output only: PT_INTERP interpreter path.  NULL
     * selects the Linux x86-64 default "/lib64/ld-linux-x86-64.so.2". */
    const char *dynamic_linker;
    /* Shared/dynamic output metadata.  `soname` emits DT_SONAME (the
     * library name consumers record as DT_NEEDED); `rpath` emits DT_RPATH
     * (deprecated search path consulted before LD_LIBRARY_PATH); `runpath`
     * emits DT_RUNPATH (search path consulted after LD_LIBRARY_PATH).  A
     * NULL pointer omits the corresponding tag; empty strings are rejected.
     * All three are rejected for non-shared/non-dynamic output. */
    const char *soname;
    const char *rpath;
    const char *runpath;
    /* Optional linker-script subset: exact .text VMA (0 = unspecified) and
     * minimum .text alignment (0/1 = natural), absolute symbol assignments. */
    uint64_t script_text_vaddr;
    uint64_t script_text_align;
    const ElfLinkScriptSymbol *script_symbols;
    size_t script_symbol_count;
    /* Optional: filled with relocation/symbol context on failure. */
    ElfLinkErrorInfo *error_info;
} ElfLinkOptions;

/* Stable human-readable name for a supported EM_X86_64 relocation type
 * (for example "R_X86_64_PC32"); unknown types return "R_X86_64_UNKNOWN". */
const char *elf_reloc_type_name(uint32_t type);

/* Machine-aware relocation name (ELF_EXEC_MACHINE_*). */
const char *elf_reloc_type_name_for_machine(int machine, uint32_t type);

/* Link objects according to options (options may be NULL for defaults). */
int elf_link(const ElfLinkObject *objects, size_t object_count,
             const ElfLinkOptions *options, uint8_t **out_buf,
             size_t *out_len);

/* Convenience wrappers that force executable / relocatable / PIE / shared
 * output. */
int elf_link_executable(const ElfLinkObject *objects, size_t object_count,
                        const ElfLinkOptions *options, uint8_t **out_buf,
                        size_t *out_len);
int elf_link_relocatable(const ElfLinkObject *objects, size_t object_count,
                         const ElfLinkOptions *options, uint8_t **out_buf,
                         size_t *out_len);
int elf_link_pie(const ElfLinkObject *objects, size_t object_count,
                 const ElfLinkOptions *options, uint8_t **out_buf,
                 size_t *out_len);
int elf_link_shared(const ElfLinkObject *objects, size_t object_count,
                    const ElfLinkOptions *options, uint8_t **out_buf,
                    size_t *out_len);
int elf_link_dynamic(const ElfLinkObject *objects, size_t object_count,
                     const ElfLinkOptions *options, uint8_t **out_buf,
                     size_t *out_len);
int elf_link_dynamic_pie(const ElfLinkObject *objects, size_t object_count,
                         const ElfLinkOptions *options, uint8_t **out_buf,
                         size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_ELF_EXEC_H */
