/*
 * dwarf_info.h — deterministic minimal DWARF v4 compile-unit metadata and
 * .eh_frame CIE/FDE call-frame records for the direct backends.
 *
 * The builder emits four self-contained section images:
 *   - `.debug_info`    : one DW_TAG_compile_unit, deterministic type DIEs
 *                        (including full aggregate/array/enum/pointer type
 *                        trees when a DwarfTypePool is supplied), and
 *                        DW_TAG_subprogram children carrying low_pc/high_pc,
 *                        name, decl_file/decl_line, return type, frame_base
 *                        via DW_OP_call_frame_cfa, formal parameters, and
 *                        nested lexical blocks with local variables and
 *                        range-aware location expressions,
 *   - `.debug_abbrev`  : fixed deterministic abbreviation table,
 *   - `.debug_str`     : deduplicated, sorted string table,
 *   - `.eh_frame`      : one CIE plus one FDE per function with PC ranges
 *                        and CFA/return-address rules for x86-64, AArch64
 *                        or RISC-V 64 (RV64I).
 *
 * dwarf_eh_frame_hdr_build() builds a matching `.eh_frame_hdr`
 * binary-search table for executable, PIE, shared and dynamic linked outputs
 * (version 1, pcrel/sdata4 pointer, udata4 count, datarel/sdata4 sorted
 * table), accepting both the minimal empty-augmentation CIE layout and
 * standard zR augmentation records with fixed-size/LEB128 FDE encodings.
 *
 * All emitted bytes are a pure function of the input module: no timestamps,
 * host paths, PIDs, randomness or build IDs. Absolute host paths are never
 * embedded by callers; `source_name` is expected to be an already-sanitized
 * logical relative name (the same name recorded in `.debug_line`).
 *
 * Address convention matches the `.debug_line` builder: relocatable objects
 * carry `.text`-relative offsets and freestanding executables carry final
 * virtual addresses.  dwarf_info_build() reports no relocations;
 * dwarf_info_build_ex() additionally reports every field that depends on a
 * section address so object writers can emit `.rela.debug_*` and
 * `.rela.eh_frame`, and can emit `.debug_loc` location lists.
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
    DWARF_ARCH_AARCH64 = 1,
    DWARF_ARCH_RISCV64 = 2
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
/* Source-level type classification for DWARF type DIEs.
 *
 * A DwarfType either references a node in the optional DwarfTypePool carried
 * by DwarfInfoModule (`type_index` >= 1, enabling full aggregate DIE trees),
 * or falls back to the legacy closed set of base types when `type_index` is
 * 0 (used by callers that do not build a type pool). */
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
    DWARF_TYPE_OPAQUE,
    DWARF_TYPE_POINTER,
    DWARF_TYPE_CHAR
} DwarfTypeKind;

typedef struct {
    DwarfTypeKind kind;
    const char *name;  /* fallback/display name when type_index == 0 */
    uint32_t type_index; /* 1-based DwarfTypePool index, 0 = legacy */
} DwarfType;

/* Opaque, caller-owned pool of type descriptors.  Indices are 1-based so a
 * zero-initialized DwarfType naturally selects the legacy behaviour. */
typedef struct DwarfTypePool DwarfTypePool;

typedef struct {
    const char *name;       /* field name (copied by the pool) */
    uint32_t type;          /* 1-based pool index of the field type */
    uint64_t byte_offset;   /* byte offset inside the enclosing struct */
} DwarfFieldInfo;

typedef struct {
    const char *name;       /* enumerator name (copied by the pool) */
    int64_t value;          /* enumerator const value */
} DwarfEnumValueInfo;

DwarfTypePool *dwarf_type_pool_new(void);
void dwarf_type_pool_free(DwarfTypePool *pool);
size_t dwarf_type_pool_count(const DwarfTypePool *pool);

/* Allocate an empty type entry.  Returns its 1-based index, or 0 on error.
 * `name` is copied (NULL is allowed and means anonymous). */
uint32_t dwarf_type_pool_alloc(DwarfTypePool *pool, DwarfTypeKind kind,
                               const char *name);
int dwarf_type_pool_set_pointer(DwarfTypePool *pool, uint32_t index,
                                uint32_t target);
int dwarf_type_pool_set_array(DwarfTypePool *pool, uint32_t index,
                              uint32_t elem, int64_t len);
int dwarf_type_pool_set_fields(DwarfTypePool *pool, uint32_t index,
                               const DwarfFieldInfo *fields,
                               size_t n_fields);
int dwarf_type_pool_set_enum(DwarfTypePool *pool, uint32_t index,
                             uint32_t underlying,
                             const DwarfEnumValueInfo *values,
                             size_t n_values);
/* Explicit aggregate byte size override (0 keeps the legacy field/array
 * default). Used by compact layouts whose native cells are smaller than
 * 8 bytes per field/element. */
int dwarf_type_pool_set_size(DwarfTypePool *pool, uint32_t index,
                             uint64_t byte_size);
/* Allocate a narrow integer basic type (1/2/4 bytes, signed or unsigned) for
 * compact field/array DWARF types. Returns 0 on error. */
uint32_t dwarf_type_pool_add_int(DwarfTypePool *pool, uint8_t bytes,
                                 int is_signed);

/* Convenience wrappers for leaf types used by IR/type-lowering callers. */
uint32_t dwarf_type_pool_add_pointer(DwarfTypePool *pool, uint32_t target);
uint32_t dwarf_type_pool_add_array(DwarfTypePool *pool, uint32_t elem,
                                   int64_t len);
uint32_t dwarf_type_pool_add_struct(DwarfTypePool *pool, const char *name,
                                    const DwarfFieldInfo *fields,
                                    size_t n_fields);
uint32_t dwarf_type_pool_add_enum(DwarfTypePool *pool, const char *name,
                                  uint32_t underlying,
                                  const DwarfEnumValueInfo *values,
                                  size_t n_values);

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
    uint64_t low_pc;  /* inclusive PC range start (function address space) */
    uint64_t high_pc; /* exclusive PC range end */
    DwarfLoc loc;     /* location valid throughout [low_pc, high_pc) */
} DwarfLocRange;

typedef struct {
    const char *name; /* non-empty source variable name */
    DwarfType type;
    uint32_t decl_line; /* 1-based declaration line; 0 treated as 1 */
    DwarfLoc loc;
    /* Optional PC range [loc_low, loc_high) in which `loc` is valid, in the
     * same address space as the function's low_pc.  Zero/empty means valid
     * throughout the enclosing scope.  Only used for variables in lexical
     * blocks when DWARF_INFO_LOC_LISTS is requested. */
    uint64_t loc_low;
    uint64_t loc_high;
    /* Optional multi-range location list.  When non-NULL and non-empty these
     * ranges replace loc/loc_low/loc_high and are emitted as one sorted
     * DWARF v4 .debug_loc list (ranges are in the same address space as the
     * function's low_pc).  Entries must be sorted, non-overlapping and have
     * high_pc > low_pc; malformed input fails the build. */
    DwarfLocRange *loc_ranges;
    size_t n_loc_ranges;
} DwarfVarInfo;

/* Nested lexical block with a PC range and optional local variables. */
typedef struct DwarfLexBlock {
    uint64_t low_pc;
    uint64_t high_pc;
    DwarfVarInfo *vars;
    size_t n_vars;
    struct DwarfLexBlock *children;
    size_t n_children;
} DwarfLexBlock;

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
    /* Optional nested lexical blocks (emitted as children of the subprogram
     * after the implicit locals block).  Their PC ranges are inclusive-exclusive
     * and should lie inside [low_pc, high_pc]. */
    const DwarfLexBlock *blocks;
    size_t n_blocks;
    /* Optional callee-saved registers saved in the frame as 8-byte words at
     * CFA - 16 - 8*k (x86-64 SSA lowering).  DWARF register numbers.  When
     * saved_factored is non-NULL its entries replace the default k+3
     * factored CFA offsets (used by the fast x86-64 backend whose frame
     * slots live below its spill area). */
    const uint32_t *saved_regs;
    const uint64_t *saved_factored;
    size_t n_saved;
    /* Optional linker/code symbol name for runtime backtrace metadata
     * (`__lang_bt_meta`).  Ignored by .debug_info/.eh_frame emission. */
    const char *link_name;
} DwarfFuncInfo;

typedef struct {
    DwarfArch arch;
    const char *source_name; /* compile-unit file name (logical relative) */
    const char *comp_dir;    /* deterministic comp dir; NULL -> "." */
    uint64_t text_low;       /* compile-unit low_pc */
    uint64_t text_high;      /* exclusive compile-unit high_pc */
    const DwarfFuncInfo *funcs;
    size_t n_funcs;
    /* Optional type descriptor pool for full aggregate type DIEs.  When NULL
     * (or for DwarfType entries with type_index == 0) only base types are
     * emitted using the legacy opaque layout. */
    const DwarfTypePool *type_pool;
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

/* What a relocated debug/unwind field refers to. */
typedef enum {
    DWARF_RELOC_TEXT = 0, /* code address; addend is the unsplit offset */
    DWARF_RELOC_ABBREV,
    DWARF_RELOC_STR,
    DWARF_RELOC_LINE,
    DWARF_RELOC_LOC,
    DWARF_RELOC_TARGET_COUNT
} DwarfRelocTarget;

/* One absolute relocation site, `size` (4 or 8) bytes wide. */
typedef struct {
    size_t offset;
    uint8_t size;
    DwarfRelocTarget target;
    uint64_t addend;
} DwarfReloc;

/* Relocation sites in ascending offset order. */
typedef struct {
    DwarfReloc *v;
    size_t n;
    size_t cap;
} DwarfRelocList;

typedef struct {
    uint8_t *info;
    size_t info_len;
    uint8_t *abbrev;
    size_t abbrev_len;
    uint8_t *str;
    size_t str_len;
    uint8_t *eh_frame;
    size_t eh_frame_len;
    uint8_t *loc; /* `.debug_loc`; NULL when no list was needed */
    size_t loc_len;
    DwarfRelocList info_relocs;
    DwarfRelocList eh_frame_relocs;
    DwarfRelocList loc_relocs;
} DwarfInfoImages;

enum {
    /* Record relocation sites.  The compile unit then omits
     * DW_AT_low_pc/DW_AT_high_pc, because one range cannot describe
     * functions that a linker moves or drops independently. */
    DWARF_INFO_RELOCATABLE = 1u << 0,
    /* Emit `.debug_loc` lists for block variables whose valid range is
     * narrower than their lexical block. */
    DWARF_INFO_LOC_LISTS = 1u << 1
};

/* Extended builder.  With flags == 0 the four base images are identical to
 * dwarf_info_build().  Returns 0 on success; release the result with
 * dwarf_info_images_free().  On failure `out` is zeroed. */
int dwarf_info_build_ex(const DwarfInfoModule *mod, unsigned flags,
                        DwarfInfoImages *out);
void dwarf_info_images_free(DwarfInfoImages *images);

/* Append the DW_LNE_set_address operand sites of a 32-bit DWARF v2-v4
 * `.debug_line` image to `out` (targets are DWARF_RELOC_TEXT).  Returns
 * nonzero on malformed input or allocation failure; the caller frees
 * `out->v` in either case. */
int dwarf_line_collect_relocs(const uint8_t *line, size_t len,
                              DwarfRelocList *out);

/* Runtime backtrace metadata blob (`LBT1`): function address ranges,
 * source names/locations and DWARF CFI instruction streams (the same
 * DW_CFA opcodes used in .eh_frame) for raw-frame unwinding and
 * symbolization by `lang_rt_backtrace_print`.  Each entry's start field is
 * a zero placeholder that the backend relocates to the function symbol.
 * `reloc_offsets[i]` is the byte offset of that field in `data` and
 * `func_indices[i]` indexes `mod->funcs`. */
typedef struct DwarfBtMeta {
    uint8_t *data;
    size_t len;
    size_t count;
    uint32_t *reloc_offsets;
    size_t *func_indices;
} DwarfBtMeta;

int dwarf_bt_meta_build(const DwarfInfoModule *mod, DwarfBtMeta *out);
void dwarf_bt_meta_free(DwarfBtMeta *m);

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
