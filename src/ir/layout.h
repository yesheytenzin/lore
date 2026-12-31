#ifndef LANG_IR_LAYOUT_H
#define LANG_IR_LAYOUT_H

#include "ir.h"

/* Deterministic aggregate layout planner (issue #63, first slice).
 *
 * The default layout mode (`LANG_IR_LAYOUT_DECL`) preserves the existing
 * declaration-order aggregate ABI byte-for-byte; passing `--layout=compact`
 * selects `LANG_IR_LAYOUT_COMPACT`.
 *
 * The compact pass currently implements deterministic struct field
 * reordering: fields are sorted by descending natural alignment, then
 * descending size, then original declaration index (a total order, so the
 * result is a pure function of the IR with no pointer/host dependence). The
 * type's field table is reordered and every field-index reference is remapped
 * consistently through the whole IR:
 *
 *   - `STRUCT_GET` / `STRUCT_SET` / `LFIELD_ADDR` `a` operands are remapped;
 *   - `STRUCT_NEW` keeps its source evaluation order (values already on the
 *     operand stack in declaration order) and shuffles them through fresh
 *     locals into the new field order before constructing the aggregate.
 *
 * Because all backends (VM reference semantics, direct x86-64, direct AArch64,
 * fast, and LLVM) consume aggregate fields through these IR operations and
 * the type table's field indexes, the remapping is end-to-end and preserves
 * language semantics. Native slot backends keep their 8-byte slot model; the
 * LLVM aggregate layout benefits from reduced padding.
 *
 * Compact mode also selects niche/tag-packed enum scalar encodings
 * (`LangIrEnumPacking` on LangIrType): bool-payload/tag-only enums use
 * `(tag << 1) | payload_bit`, single bool/i32/u32 payload enums use
 * `(tag << 32) | payload`; all other enums fall back to the heap layout.
 * Backends decode these scalars without heap allocation while the VM keeps
 * source semantics. SoA transforms, inline small strings, and true compact
 * native slot packing remain future slices of issue #63. */

typedef enum LangIrLayoutMode {
  LANG_IR_LAYOUT_DECL = 0,
  LANG_IR_LAYOUT_COMPACT = 1
} LangIrLayoutMode;

/* Layout statistics published by the compact pass (zeroed on entry/error). */
typedef struct LangIrLayoutStats {
  size_t struct_types_total;
  size_t struct_types_reordered;
  size_t fields_reordered;
  size_t struct_new_rewritten;
  size_t field_refs_remapped;
  size_t locals_added;
  size_t enum_types_total;
  size_t enum_types_packed;
  size_t enum_bool_niche_packed;
  size_t enum_word32_packed;
} LangIrLayoutStats;

/* Parse "decl" / "declaration" / "compact" (case-sensitive). Returns 0 and
 * writes *out on success, -1 on an unknown name. */
int lang_ir_layout_mode_parse(const char *name, LangIrLayoutMode *out);
const char *lang_ir_layout_mode_name(LangIrLayoutMode mode);

/* Process-wide default layout mode used by the source build/emit pipelines.
 * Initialized to LANG_IR_LAYOUT_DECL so existing library callers and ABI are
 * unchanged unless a caller (or the CLI `--layout=` flag) opts in. */
void lang_ir_set_layout_mode(LangIrLayoutMode mode);
LangIrLayoutMode lang_ir_get_layout_mode(void);

/* Natural compact size/alignment (LLVM aggregate model) of a LangIR type:
 * bool=1/1, i32/u32=4/4, i64/u64/f64=8/8, str=16/8, arrays/structs/enums laid
 * out with natural alignment and struct tail padding. Recursive cycles fall
 * back to 8/8. Returns 0 on success. */
int lang_ir_layout_type_measure(const LangIrModule *mod, uint32_t type,
                                uint64_t *out_size, uint64_t *out_align);

/* Apply the selected layout to a verified LangIrModule. DECL is a no-op.
 * COMPACT runs the deterministic field-reordering pass; `issues` must be
 * initialized by the caller. `stats` may be NULL. Planning failures leave the
 * IR untouched; any failure returns 1 and callers must discard the module.
 * Preserves verifier validity and semantics. */
int lang_ir_layout_module(LangIrModule *mod, LangIrLayoutMode mode,
                          LangIrIssueList *issues, LangIrLayoutStats *stats);

void lang_ir_layout_stats_init(LangIrLayoutStats *stats);

#endif /* LANG_IR_LAYOUT_H */
