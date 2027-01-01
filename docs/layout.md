# Aggregate Layout Engine (`--layout=`)

`src/ir/layout.{h,c}` is the layout engine slice of checklist item 63: a
deterministic IR-level aggregate layout planner with end-to-end field-index
remapping and compact enum scalar packing. The default mode preserves the
existing declaration-order layout and ABI byte-for-byte. `--layout=compact`
opts into compact struct field reordering and niche/tag-packed enums.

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

## Niche / tag-packed enums

Under `--layout=compact`, the same pass inspects every enum type and packs
eligible enums into a single 64-bit scalar value carried in the existing
8-byte value slot. Backends no longer allocate a heap enum cell for packed
values and decode tag/payload arithmetically; the IR type stays `LIR_T_ENUM`,
so typing, verifier, optimizer, SSA, calls, structs/arrays containing enums,
and DWARF metadata keep working unchanged.

Two deterministic encodings are selected (stored in `LangIrType.enum_packing`
and queried through `lang_ir_enum_packing`):

- **Bool niche** (`LANG_IR_ENUM_PACK_BOOL`): chosen when every variant has
  zero or one `bool` payload (including tag-only enums). The value is
  `(variant << 1) | payload_bit`; nullary variants use bit 0 = 0, and
  `Option[bool]` maps to `Some(false)=0`, `Some(true)=1`, `None=2` (the spare
  bool bit patterns hold the tag). Tag capacity is 2^63.
- **Word-packed** (`LANG_IR_ENUM_PACK_WORD32`): chosen when every variant has
  zero or one payload of type `bool`, `i32`, or `u32`, and not all payloads
  are bool. The value is `(variant << 32) | low32(payload)`; tag extraction
  shifts right 32 and payload extraction sign/zero-extends the low 32 bits.
  Tag capacity is 2^31 for the i32 tag result.
- **Bit-field multi-payload** (`LANG_IR_ENUM_PACK_FIELDS`): chosen when at
  least one variant carries multiple `bool`/`i32`/`u32` payloads. Payloads are
  packed little-endian by declaration index (bool = 1 bit, i32/u32 = 32
  bits) below the tag: `(variant << enum_payload_bits) | packed_payload`.
  `enum_payload_bits` is the maximum payload bit width over variants; the
  layout planner reserves `ceil(log2(n_variants))` tag bits and only selects
  FIELDS when `payload_bits + tag_bits <= 64` (a single-variant enum needs no
  tag bits and may use all 64 bits). Metadata helpers
  `lang_ir_enum_payload_bits`, `lang_ir_enum_tag_shift`,
  `lang_ir_enum_payload_width` and `lang_ir_enum_payload_shift` expose the
  layout to emitters.

All other shapes safely fall back to the declaration/heap representation
(`LANG_IR_ENUM_PACK_NONE`): any variant with payloads of
`i64`/`u64`/`f64`/`str`/array/struct/enum type, a multi-payload packing that
cannot fit payload bits plus tag bits in 64 bits, zero-variant enums, or
malformed variant tables. Fallback is per enum type, so a module can mix
packed and heap enums freely. The pass is idempotent and restores prior
packing flags if planning fails.

The encodings (including multi-payload FIELDS shifts/masks) are applied
consistently in the direct x86-64 stack and SSA emitters, direct AArch64, fast
x86-64 and fast AArch64 (including disabling heap-specific fused
`enum.tag`/`enum.payload` local templates for packed enums), and the LLVM
emitter (packed enums are emitted as `type i64` with shift/mask/trunc
operations). `--backend=fast --target=aarch64` supports declaration and all
three packed enum layouts with parity tests under `tests/backend/test_fast_arm64.py`.
The VM executes source semantics directly and is unaffected.

`LangIrLayoutStats` gains `enum_types_total`, `enum_types_packed`,
`enum_bool_niche_packed`, `enum_word32_packed`, and `enum_fields_packed`. Packed enums measure as
8/8 via `lang_ir_layout_type_measure`, and struct field reordering sees the
packed measurement.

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
`lang_ir_layout_field_span` (in `ir/ir.h`, implemented by `layout.c`) lets
native byte-addressable consumers query a compact field's byte offset plus
its natural size/alignment; it returns `-1` when layout metadata is absent
or the field is out of range.

## Tests

- `tests/unit/test_ir.c`: `test_compact_layout_reorder` (measurement, default
  preservation, field order/remap, `lang_ir_layout_field_span` compact
  metadata, verifier validity, idempotence) and
  `test_compact_layout_enum_packing` (bool niche + word32 selection, safe
  fallback for i64/multi-payload enums, stats, measurement, idempotence,
  verifier validity, and direct-backend execution parity). Additional
  optimizer coverage checks SRA fail-closed behavior for dynamic array indices
  and escaping aggregate arguments.
- `tests/cli/test_build_cli.py`: `test_compact_layout_flag` (CLI validation,
  VM independence, deterministic IR, declaration default equivalence, and
  output parity on direct/fast/AArch64-via-QEMU/LLVM backends when available;
  fixture includes struct/enum field reordering and packed bool/i32 payload
  enums).

Under `--layout=compact`, the direct x86-64 backend now consumes packed
native heap cells: struct fields and array elements of `bool`/`i32`/`u32`
are stored in 1/4-byte cells (signed narrow loads sign-extend; aliased or
extern-exchanged aggregates stay pinned to 8-byte slots), struct cells are
word-rounded and copied by word, and DWARF member offsets use the packed
offsets. New receipts in `LangIrLayoutStats`: `native_struct_bytes`,
`native_fields_narrowed`, `native_arrays_narrowed`, `native_slots_pinned`.
`lang_ir_native_field/elem/struct_words/array_words` expose this cell model;
default declaration mode always returns 8-byte slots.

## Remaining for issue #63

SoA splitting for hot array-of-struct loops, inline small-string
representation in runtime/IR, native compact-cell consumption in the ARM64,
fast x86-64 and fast ARM64 emitters (direct x86-64 consumes packed cells;
the other native emitters still allocate 8-byte slots per field/value), `i64`/
pointer-niche payload enums, and ABI/debug metadata tests for those additional
representations.
