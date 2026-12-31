/*
 * dwarf_info.h — deterministic minimal DWARF v4 compile-unit metadata and
 * .eh_frame CIE/FDE call-frame records for the direct backends.
 *
 * The builder emits four self-contained section images:
 *   - `.debug_info`    : one DW_TAG_compile_unit, deterministic base-type
 *                        DIEs, and DW_TAG_subprogram children carrying
 *                        low_pc/high_pc, name, decl_file/decl_line, return
 *                        type, frame_base via DW_OP_call_frame_cfa, formal
 *                        parameters, and a function-body lexical block with
 *                        local variables and location expressions,
 *   - `.debug_abbrev`  : fixed deterministic abbreviation table,
 *   - `.debug_str`     : deduplicated, sorted string table,
 *   - `.eh_frame`      : one CIE plus one FDE per function with PC ranges
 *                        and CFA/return-address rules for x86-64 or AArch64.
 *
 * dwarf_eh_frame_hdr_build() optionally builds a matching `.eh_frame_hdr`
 * binary-search table for executables (version 1, pcrel/sdata4 pointer,
 * udata4 count, datarel/sdata4 sorted table).
 *
 * All emitted bytes are a pure function of the input module: no timestamps,
 * host paths, PIDs, randomness or build IDs. Absolute host paths are never
 * embedded by callers; `source_name` is expected to be an already-sanitized
 * logical relative name (the same name recorded in `.debug_line`).
 *
 * Address convention matches the `.debug_line` builder: relocatable objects
 * carry `.text`-relative offsets and freestanding executables carry final
 * virtual addresses. No relocations are emitted.
 */
#ifndef LANG_BACKEND_DWARF_INFO_H
#define LANG_BACKEND_DWARF_INFO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DWARF_ARCH_X86_64 = 0,
    DWARF_ARCH_AARCH64 = 1
} DwarfArch;

/* One source-level function for DWARF DIEs and CFI FDEs.
 *
 * name       : non-empty source-level function name (DW_AT_name)
 * low_pc     : function start address (or .text offset for objects)
 * high_pc    : exclusive function end address; must be > low_pc to be
 *              described (empty/invalid ranges are ignored)
 * decl_file  : 1-based .debug_line file index (0 is treated as 1)
 * decl_line  : 1-based declaration line (0 is treated as 1)
 * body_pc    : AArch64 address after the full prologue (stack adjustment);
 *              ignored for x86-64
 * frame_size : AArch64 post-prologue stack adjustment in bytes; ignored
 *              for x86-64
 */
/* Source-level type classification for DWARF type DIEs.  Primitive kinds
 * map to fixed base types; aggregate/string kinds are represented as opaque
 * 8-byte address-encoded base types using `name` when supplied. */
typedef enum {
    DWARF_TYPE_NONE = 0, /* no DW_AT_type (e.g. void return) */
    DWARF_TYPE_VOID,
    DWARF_TYPE_BOOL,
    DWARF_TYPE_I32,
    DWARF_TYPE_I64,
    DWARF_TYPE_U32,
    DWARF_TYPE_U64,
    DWARF_TYPE_F64,
    DWARF_TYPE_STR,
    DWARF_TYPE_ARRAY,
    DWARF_TYPE_STRUCT,
    DWARF_TYPE_ENUM,
    DWARF_TYPE_OPAQUE
} DwarfTypeKind;

typedef struct {
    DwarfTypeKind kind;
    const char *name; /* STRUCT/ENUM/OPAQUE name; NULL uses a fallback */
} DwarfType;

/* Variable location expression description. */
typedef enum {
    DWARF_LOC_NONE = 0, /* no location available (optimized out/unknown) */
    DWARF_LOC_FBREG,    /* DW_OP_fbreg <signed offset> relative to frame base */
    DWARF_LOC_REG       /* DW_OP_regN / DW_OP_regx <dwarf register number> */
} DwarfLocKind;

typedef struct {
    DwarfLocKind kind;
    int64_t offset; /* DWARF_LOC_FBREG */
    uint32_t reg;   /* DWARF_LOC_REG */
} DwarfLoc;

typedef struct {
    const char *name; /* non-empty source variable name */
    DwarfType type;
    uint32_t decl_line; /* 1-based declaration line; 0 treated as 1 */
    DwarfLoc loc;
} DwarfVarInfo;

typedef struct {
    const char *name;
    uint64_t low_pc;
    uint64_t high_pc;
    uint32_t decl_file;
    uint32_t decl_line;
    uint64_t body_pc;
    uint32_t frame_size;
    /* Optional richer debug metadata.  Callers that zero-initialize this
     * struct (and leave these fields zero/NULL) keep the minimal subprogram
     * DIE without parameters, locals or return type. */
    DwarfType ret_type;
    const DwarfVarInfo *params; /* formal parameters, in source order */
    size_t n_params;
    const DwarfVarInfo *locals; /* non-parameter local variables */
    size_t n_locals;
} DwarfFuncInfo;

typedef struct {
    DwarfArch arch;
    const char *source_name; /* compile-unit file name (logical relative) */
    const char *comp_dir;    /* deterministic comp dir; NULL -> "." */
    uint64_t text_low;       /* compile-unit low_pc */
    uint64_t text_high;      /* exclusive compile-unit high_pc */
    const DwarfFuncInfo *funcs;
    size_t n_funcs;
} DwarfInfoModule;

/*
 * Build all four section images. On success returns 0 and stores malloc'd
 * buffers in the out parameters; release each with dwarf_info_free_buffer()
 * (or free()). On failure returns nonzero and leaves all outputs NULL/0.
 * `mod` and its strings must be non-NULL; `funcs` may be NULL when n_funcs
 * is 0.
 */
int dwarf_info_build(const DwarfInfoModule *mod,
                     uint8_t **out_info, size_t *out_info_len,
                     uint8_t **out_abbrev, size_t *out_abbrev_len,
                     uint8_t **out_str, size_t *out_str_len,
                     uint8_t **out_eh_frame, size_t *out_eh_frame_len);

/* Release a buffer returned by dwarf_info_build(). Accepts NULL. */
void dwarf_info_free_buffer(uint8_t *buf);

/*
 * Build a deterministic DWARF `.eh_frame_hdr` binary-search table describing
 * an `.eh_frame` section image.
 *
 * The emitted header uses version 1 with:
 *   eh_frame_ptr_enc = DW_EH_PE_pcrel | DW_EH_PE_sdata4  (0x1b)
 *   fde_count_enc    = DW_EH_PE_udata4                   (0x03)
 *   table_enc        = DW_EH_PE_datarel | DW_EH_PE_sdata4(0x3b)
 * The eh_frame_ptr field is a signed 32-bit PC-relative displacement from
 * its own address (hdr_vaddr + 4) to eh_frame_vaddr.  Table entries are
 * sorted by initial_location and each pair (initial_location, fde_address)
 * is a signed 32-bit displacement relative to hdr_vaddr.
 *
 * Parses the CIE/FDE records in eh_frame (absolute 8-byte initial_location
 * and address_range, matching dwarf_info_build).  Returns 0 and stores a
 * malloc'd buffer in *out_buf / *out_len; release with
 * dwarf_info_free_buffer().  Returns nonzero (and leaves outputs NULL/0) on
 * malformed input or if an encoded displacement does not fit in signed 32
 * bits.
 */
int dwarf_eh_frame_hdr_build(const uint8_t *eh_frame, size_t eh_frame_len,
                             uint64_t eh_frame_vaddr, uint64_t hdr_vaddr,
                             uint8_t **out_buf, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_DWARF_INFO_H */
