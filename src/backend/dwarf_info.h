/*
 * dwarf_info.h — deterministic minimal DWARF v4 compile-unit metadata and
 * .eh_frame CIE/FDE call-frame records for the direct backends.
 *
 * The builder emits four self-contained section images:
 *   - `.debug_info`    : one DW_TAG_compile_unit with DW_TAG_subprogram
 *                        children (low_pc/high_pc, name, decl_file/decl_line,
 *                        frame_base via DW_OP_call_frame_cfa),
 *   - `.debug_abbrev`  : fixed deterministic abbreviation table,
 *   - `.debug_str`     : deduplicated, sorted string table,
 *   - `.eh_frame`      : one CIE plus one FDE per function with PC ranges
 *                        and CFA/return-address rules for x86-64 or AArch64.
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
typedef struct {
    const char *name;
    uint64_t low_pc;
    uint64_t high_pc;
    uint32_t decl_file;
    uint32_t decl_line;
    uint64_t body_pc;
    uint32_t frame_size;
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

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_DWARF_INFO_H */
