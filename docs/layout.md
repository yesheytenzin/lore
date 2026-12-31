# Aggregate Layout Engine (`--layout=`)

`src/ir/layout.{h,c}` is the first slice of checklist item 63: a
deterministic IR-level aggregate layout planner with end-to-end field-index
remapping. The default mode preserves the existing declaration-order layout
and ABI byte-for-byte. `--layout=compact` opts into compact struct field
reordering.

## CLI

The layout mode is accepted by `build`, `test` (native engine), and `run`:

```sh
lang build --layout=decl file.lore       # default; existing layout/ABI
lang build --layout=compact file.lore    # reorder/remap struct fields
lang build -O0 --layout=compact --emit=ir file.lore
lang run --layout=compact file.lore      # accepted; VM semantics unchanged
```

Invalid values exit with status 2 and an `expected decl|compact` diagnostic.
The mode is code-generation-only; the VM reference interpreter always runs
source semantics directly, so its output is identical for both modes.

## Compact layout pass

`lang_ir_layout_module(mod, LANG_IR_LAYOUT_COMPACT, issues, stats)` runs on a
verified `LangIrModule` after lowering and before the IR verifier/optimizer:

1. Measure each LangIR type with the natural compact aggregate model
   (`lang_ir_layout_type_measure`): `bool` 1/1, `i32`/`u32` 4/4,
   `i64`/`u64`/`f64` 8/8, `str` 16/8 (LLVM `{ ptr, i64 }`), arrays as
   repeated elements, structs with natural alignment/padding, enums as the
   LLVM `{ i32 tag, payload-union }` shape.
2. For every struct type with more than one field, compute a total order over
   fields: descending alignment, descending size, then original declaration
   index. Because ties break by original index, the permutation is a pure
   function of the IR (no pointer/host dependence).
3. Rewrite the type's field table and all IR field references consistently:
   - `STRUCT_GET`, `STRUCT_SET`, and `LFIELD_ADDR` field indices are remapped
     old-index to new-index;
   - `STRUCT_NEW` keeps source evaluation order (values already on the stack
     in declaration order) and shuffles them through fresh `__layout_tmp_*`
     locals into the new field order before construction, preserving
     evaluation order and side effects.
4. The pass is idempotent: a second `compact` run makes no changes.

All backends consume aggregate fields through the IR type table and these
instructions, so the remapping works across direct x86-64, direct AArch64,
fast copy-and-patch, LLVM, and the verifier. Native slot backends keep their
8-byte-per-field representation (no size change yet, but ABI-visible order is
consistent everywhere); the LLVM aggregate layout benefits from reduced
padding. `--emit=ir` shows the reordered fields and remapped indices.

## Semantics and compatibility

- Default mode is `decl` (`LANG_IR_LAYOUT_DECL`), a no-op. Existing IR dumps,
  DWARF field order, slot/LLVM ABI, and differential parity are unchanged
  unless `--layout=compact` is selected.
- `compact` preserves language semantics, trap/check order, and evaluation
  order; the verifier validates both input and post-pass IR. Supported
  aggregate operations include struct construction, field read/write,
  compound assignment, nested structs, arrays of structs, views over fields,
  and struct payloads in enums.
- The pass fails closed with `E0000` issues on malformed IR or allocation
  failure; the caller aborts compilation rather than emitting invalid IR.

## API

```c
#include "ir/layout.h"

int lang_ir_layout_mode_parse(const char *name, LangIrLayoutMode *out);
const char *lang_ir_layout_mode_name(LangIrLayoutMode mode);
void lang_ir_set_layout_mode(LangIrLayoutMode mode); /* process default */
LangIrLayoutMode lang_ir_get_layout_mode(void);

int lang_ir_layout_type_measure(const LangIrModule *mod, uint32_t type,
                                uint64_t *out_size, uint64_t *out_align);
int lang_ir_layout_module(LangIrModule *mod, LangIrLayoutMode mode,
                          LangIrIssueList *issues,
                          LangIrLayoutStats *stats);
```

`LangIrLayoutStats` reports `struct_types_total`, `struct_types_reordered`,
`fields_reordered`, `struct_new_rewritten`, `field_refs_remapped`, and
`locals_added`. It is zeroed on entry and only populated on success.

## Tests

- `tests/unit/test_ir.c`: `test_compact_layout_reorder` (measurement, default
  preservation, field order/remap, verifier validity, idempotence).
- `tests/cli/test_build_cli.py`: `test_compact_layout_flag` (CLI validation,
  VM independence, deterministic IR, declaration default equivalence, and
  output parity on direct/fast/AArch64-via-QEMU/LLVM backends when available).

## Remaining for issue #63

Niche/tag packing for enums (unused payload ranges/tag-width shrinking), SoA
splitting for hot array-of-struct loops, inline small-string representation in
runtime/IR, true compact slot packing for native backends, and ABI/debug
metadata tests for those additional representations.
