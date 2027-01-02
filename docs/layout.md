# Aggregate Layout Engine (`--layout=`)

`src/ir/layout.{h,c}` is the layout engine slice of checklist item 63: a
deterministic IR-level aggregate layout planner with end-to-end field-index
remapping, narrow byte/halfword native cells for source narrow integers, and
compact enum scalar packing/niches. The default mode preserves the existing
declaration-order layout and ABI byte-for-byte. `--layout=compact` opts into
compact struct field ordering, narrow field/array storage, and enum
packing/niches.

## CLI

The layout mode is accepted by `build`, `test` (native engine), and `run`:

```sh
lang build --layout=decl file.lore       # default; existing layout/ABI
lang build --layout=compact file.lore    # reorder/remap/pack aggregates
lang build -O0 --layout=compact --emit=ir file.lore
lang run --layout=compact file.lore      # accepted; default native semantics unchanged
```

Invalid values exit with status 2 and an `expected decl|compact` diagnostic.
The mode is code-generation-only; the VM reference interpreter always runs
source semantics directly, so its output is identical for both modes.

## Compact layout pass

`lang_ir_layout_module(mod, LANG_IR_LAYOUT_COMPACT, issues, stats)` runs on a
verified `LangIrModule` after lowering and before the IR verifier/optimizer:

1. Plan enum packings (below), then plan compact storage widths for non
   `@repr(c)`, non extern-reachable structs and arrays. Source narrow integer
   kinds survive lowering as `LangIrField.src_kind` / `LangIrType.elem_src_kind`
   (the IR primitive type remains `i32`/`u32`, so value typing is unchanged):
   - `bool` 1 byte (existing IR/LLVM natural width);
   - `i8`/`u8` 1 byte, `i16`/`u16` 2 bytes, `i32`/`u32` 4 bytes;
   - `i64`/`u64`/`f64`/pointers/handles/aggregates 8 bytes;
   - packed enums use their scalar storage width (1/2/4/8 bytes).
   `i8/i16/u8/u16`/narrow-enum widths are recorded as `compact_width`
   (struct fields) or `compact_elem_width` (arrays) only when narrower than
   the IR type; `f32` maps to the f64 IR representation and stays 8 bytes
   (not narrowed yet).
2. Compute a total field order for every non-`@repr(c)` struct with more than
   one field: descending compact/source alignment and size, then original
   declaration index. Because ties break by original index the permutation is
   a pure function of the IR (no pointer/host dependence).
3. Rewrite the type's field table and all IR field references consistently:
   - `STRUCT_GET`, `STRUCT_SET`, and `LFIELD_ADDR` field indices are remapped
     old-index to new-index;
   - `STRUCT_NEW` keeps source evaluation order (values already on the stack
     in declaration order) and shuffles them through fresh `__layout_tmp_*`
     locals into the new field order before construction, preserving
     evaluation order and side effects.
4. Pin layout-sensitive storage:
   - fields/arrays in `@repr(c)` or extern-reachable aggregate types keep
     their natural IR width/order (native cells remain 8-byte pinned for
     extern ABI interop, LLVM keeps C/IR field types);
   - fields addressed by `LFIELD_ADDR` and arrays reached by `LARRAY_ADDR`,
     `VIEW_NEW`, or `VIEW_INDEX_*` clear their compact width in the LLVM/DWARF
     model and stay 8-byte native cells, because pointer and view accesses are
     always 64-bit.
   `--emit=ir-json` exposes `compact_width` on reordered fields and
   `compact_elem_width` on narrow arrays only when compact metadata is active
   (declaration layout JSON output is unchanged).
5. The pass is idempotent: a second `compact` run makes no changes.

All backends consume aggregate fields through the IR type table and these
instructions, so the remapping works across direct x86-64 (stack and SSA),
direct AArch64, fast x86-64, fast AArch64, LLVM, and the verifier. The direct
RISC-V 64 backend still rejects structs/enums/arrays with explicit `E0000`
fail-closed diagnostics, so no compact aggregate layout is claimed there.

## Native heap cells and LLVM inline aggregates

Under `--layout=compact`, direct x86-64/AArch64 and fast x86-64/AArch64 heap
cells store each scalar field/element at its real width:

- `1` byte: `bool`, `u8`/`i8`, and packed enums with <=8 storage bits;
- `2` bytes: `u16`/`i16`, and packed enums with 9..16 storage bits;
- `4` bytes: `i32`/`u32`, and packed enums with 17..32 storage bits;
- `8` bytes: `i64`/`u64`/`f64`/pointers/aggregates/enums with >32 storage bits.

Signed narrow loads sign-extend (`movsbq`/`movswq`, `ldrsb`/`ldrsh`) and
unsigned loads zero-extend; stores truncate to the cell width. Struct cells
are allocated word-rounded (`native_words = ceil(sum(field widths)/8)`) and
copied by whole 8-byte words for aggregate assignment/field updates/array
copies; array strides are the narrow element width and array cells are
word-rounded the same way. `native_assign_offsets` places 8/4/2/1-byte slots
in descending width order so every slot remains naturally aligned with no
interior padding. Extern/repr-c/addressed slots are pinned to 8 bytes and
counted in `native_slots_pinned`.

LLVM inline aggregates use the same `compact_width`/`compact_elem_width`
metadata directly: struct fields and fixed-array elements are emitted as
`i8`/`i16`/`i32`/`i64` storage types, and `STRUCT_NEW`/`GET`/`SET` plus
`ARRAY_NEW`/`GET`/`SET` insert `trunc` and `sext`/`zext` only at the storage
boundary (signed `i8`/`i16` fields sign-extend back to `i32`; unsigned and
packed-enum storage zero-extends). Field/array copies stay native LLVM
aggregate load/store ops.

DWARF stays consistent with the concrete representation on each backend:

- LLVM `.debug_info` describes compact structs with their compact byte size,
  compact member offsets, and narrow signed/unsigned base types (`i8`/`i16`/
  `u8`/`u16`/`u32`), and compact arrays with their narrow element type/total
  bytes.
- Direct/fast x86-64 and AArch64 `.debug_info` emit `DW_TAG_member` native
  cell offsets, compact aggregate byte sizes (`8 * native_words`), and narrow
  integer DIE types via `dwarf_type_pool_add_int`/`set_size`; default
  declaration layout keeps the existing 8-bytes-per-field debug shape.
- `@repr(c)` structs keep declaration layout and are never reordered or
  narrowed; the `--emit=c-header` layout remains verified by the FFI tests.

All backends keep native/VM parity for field reads/writes, compound
assignment, nested structs, arrays of structs, fixed-array copies, views over
fields/arrays (including narrow `i8`/`u16`), struct payloads in enums, and
owned `Box` handle enums.

## Enum packing and niches

Under `--layout=compact`, the pass inspects every enum type and packs eligible
enums into a single 64-bit scalar value carried in the existing 8-byte value
slot (narrower storage applies when nested in structs/arrays). Backends no
longer allocate a heap enum cell for packed values and decode tag/payload
arithmetically; the IR type stays `LIR_T_ENUM`, so typing, verifier, optimizer,
SSA, calls, structs/arrays containing enums, and DWARF metadata keep working
unchanged.

Packing modes (stored in `LangIrType.enum_packing` and queried through
`lang_ir_enum_packing`):

- **Bool niche** (`LANG_IR_ENUM_PACK_BOOL`): chosen when every variant has
  zero or one `bool` payload (including tag-only enums). The value is
  `(variant << 1) | payload_bit`; nullary variants use bit 0 = 0, and
  `Option[bool]` maps to `Some(false)=0`, `Some(true)=1`, `None=2`. Tag
  capacity is `2^31` (31-bit tag fits the 32-bit tag result); storage bits are
  `1 + ceil(log2(n_variants))`, so `Option[bool]`/small bool enums use a
  1-byte struct/array slot when compact.
- **Word-packed** (`LANG_IR_ENUM_PACK_WORD32`): chosen when every variant has
  zero or one 32-bit payload (`bool`/`i32`/`u32` source kinds; not all bool),
  preserving `(variant << 32) | low32(payload)`. Tag capacity is `2^31` for
  the i32 tag result; storage is 8 bytes except a single-variant case can
  use 4 bytes.
- **Bit-field multi/wide packing** (`LANG_IR_ENUM_PACK_FIELDS`): all other
  packable shapes, including multi-payload variants and narrower `i8`/`u8`/
  `i16`/`u16` payloads, and single-variant 64-bit `i64`/`u64` payloads.
  Payloads are packed little-endian by declaration index below the tag
  (`bool`=1 bit, `i8`/`u8`=8, `i16`/`u16`=16, `i32`/`u32`=32,
  `i64`/`u64`=64) as `(variant << enum_payload_bits) | packed_payload`.
  `enum_payload_bits` is the maximum payload bit width over variants; the
  layout planner reserves `ceil(log2(n_variants))` tag bits and selects FIELDS
  only when `payload_bits + tag_bits <= 64` (a single-variant enum needs no
  tag bits and may use all 64 bits). Metadata helpers
  `lang_ir_enum_payload_bits`, `lang_ir_enum_tag_shift`,
  `lang_ir_enum_payload_width`, `lang_ir_enum_payload_shift`,
  `lang_ir_enum_payload_signed`, and `lang_ir_enum_storage_width` expose the
  layout to emitters.
- **Null-handle niche** (`LANG_IR_ENUM_PACK_NICHE64`): two-variant option
  shape with exactly one nullary variant and one single-payload variant whose
  source payload is a non-null 64-bit handle (`Box[T]`, `view`/`view mut`,
  function values; raw pointers are nullable and are not eligible). `0`
  encodes the nullary variant and any non-zero handle encodes the payload
  variant; no tag bits are spent, so `Option[Box[T]]` needs no heap allocation
  or tag. `lang_ir_enum_niche_nullary`/`payload` expose the two variant
  indices. Multi-nullary or multi-payload handle enums stay unpacked (safe
  fallback).

All other shapes safely fall back to the declaration/heap representation
(`LANG_IR_ENUM_PACK_NONE`): payloads of `f32`/`f64`/`str`/array/struct/enum
type, multi-variant `i64`/`u64` payloads (payload plus tag exceeds 64 bits),
multi-nullary handle options, zero-variant enums, or malformed variant tables.
Fallback is per enum type, so a module can mix packed and heap enums freely.
The pass is idempotent and restores prior packing flags/metadata if planning
or rewriting fails.

The encodings are applied consistently in direct x86-64 stack and SSA
emitters, direct AArch64, fast x86-64, fast AArch64 (including disabling
heap-specific fused `enum.tag`/`enum.payload` local templates for packed
enums), and the LLVM emitter (packed enums are emitted as `type i64` scalar
values with shift/mask/trunc/sext/zext and `icmp/select` for NICHE64). The VM
executes source semantics directly and is unaffected.

`LangIrLayoutStats` gains `enum_niche64_packed`, `enum_wide_payload_packed`
(FIELDS with payload bits > 32), and `enum_narrow_storage` (packed enum
storage width < 8 bytes). Packed enums measure as 8/8 standalone via
`lang_ir_layout_type_measure`; struct fields/array elements use their
`compact_width`/`compact_elem_width` when narrower.

## Layout/size statistics

`LangIrLayoutStats` reports (zeroed on entry/error):

- structs: `struct_types_total`, `struct_types_reordered`, `fields_reordered`,
  `struct_new_rewritten`, `field_refs_remapped`, `locals_added`;
- LLVM-model metadata: `struct_types_measured`, `struct_compact_bytes`,
  `struct_slot_bytes`, `array_types_measured`, `compact_fields_narrowed`,
  `compact_arrays_narrowed`, `soa_candidate_arrays`, `soa_loop_sites`;
- enums: `enum_types_total`, `enum_types_packed`, `enum_bool_niche_packed`,
  `enum_word32_packed`, `enum_fields_packed`, `enum_niche64_packed`,
  `enum_wide_payload_packed`, `enum_narrow_storage`;
- native cells: `native_struct_bytes` (sum of word-rounded packed struct
  cells), `native_fields_narrowed`, `native_fields_byte`,
  `native_fields_half`, `native_fields_word`, `native_arrays_narrowed`,
  `native_slots_pinned`.

Per-type IR JSON also exports `native_words`, `native_elem_width`,
`native_fields[]` (`offset`, `width`, `shift`, `is_signed`), conditional
`compact_width` fields, `compact_elem_width`, and NICHE64 variant indices,
which tests use as machine-readable layout receipts.

## Semantics and compatibility

- Default mode is `decl` (`LANG_IR_LAYOUT_DECL`), a no-op. Existing IR dumps,
  DWARF field order, slot/LLVM ABI, and differential parity are unchanged
  unless `--layout=compact` is selected.
- `compact` preserves language semantics, trap/check order, evaluation order,
  ownership/drop order (declaration order, not layout order), and move/drop
  rules. Supported aggregate operations include struct construction, field
  read/write, compound assignment, nested structs, arrays of structs, fixed
  array copies, narrow arrays/fields, views/pointers over fields and arrays,
  and struct/handle payloads in enums.
- Uninitialized locals remain rejected by the frontend (`E0001`) and
  ownership errors (`E0301`) are layout-independent; both are checked in the
  compact parity tests. Bounds/cast trap codes (`R0001`/`R0002`) match across
  VM and all supported native/LLVM paths.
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
int lang_ir_layout_field_span(const LangIrModule *mod, uint32_t struct_type,
                              uint32_t field, uint64_t *out_offset,
                              uint64_t *out_size, uint64_t *out_align);
int lang_ir_layout_field_offset(const LangIrModule *mod, uint32_t struct_type,
                                uint32_t field, uint64_t *out_offset);
int lang_ir_layout_module(LangIrModule *mod, LangIrLayoutMode mode,
                          LangIrIssueList *issues,
                          LangIrLayoutStats *stats);
```

`lang_ir_native_field/elem/struct_words/array_words` expose the native cell
model; `lang_ir_enum_packing`, `lang_ir_enum_payload_bits`,
`lang_ir_enum_tag_shift`, `lang_ir_enum_payload_width/shift/signed`,
`lang_ir_enum_storage_width`, and `lang_ir_enum_niche_nullary/payload` expose
enum encoding metadata.

## SoA, small strings, and remaining limits

- **Struct-of-arrays**: `lang_ir_layout_soa_candidate` and `soa_*` stats are
  conservative eligibility analysis only. No SoA conversion is performed by
  the layout pass because arrays may alias through pointers/views, structs may
  be copied/returned/passed as values, and address-taken elements/fields pin
  layout; a future transform must be a separate verified pass with fail-closed
  alias/copy checks. The pass never rewrites array storage into SoA.
- **Inline small strings**: `lang_ir_layout_small_string_max/set` are a
  deterministic budget hook only; no inline small-string representation or
  string-operation rewrite is performed yet.
- **RISC-V**: direct RISC-V 64 remains a scalar/str subset and rejects
  structs/enums/arrays with explicit `E0000`; compact aggregate layout is not
  claimed there.
- Remaining issue #63 work: full SoA codegen with alias proof, inline
  small-string representation/runtime, f32 narrow 4-byte cells, and
  Lean-verified layout/enum-packing refinement (current coverage is
  differential/unit/backend tests plus verifier-output preservation).

## Tests

- `tests/unit/test_ir.c`: `test_compact_layout_reorder`,
  `test_compact_layout_enum_packing`,
  `test_compact_layout_narrow_wide_niche` (narrow byte/halfword fields and
  arrays, signed/unsigned metadata, aligned native offsets, BOOL/FIELDS/wide
  64-bit/NICHE64 enums, safe fallbacks, size stats, idempotence, verifier
  validity), and `test_compact_layout_pinning_and_fail_closed` (addressed
  narrow fields stay pinned; malformed struct layout fails closed with `E0000`
  and zero stats).
- `tests/backend/test_layout_compact.py`: VM/direct/fast/ARM64/fast-ARM64/
  LLVM parity for narrow fields/arrays, struct/array copies, view-over-narrow-
  field pinning, packed/narrow/wide/niche enums and heap fallbacks, JSON
  layout/offset/native-width receipts, deterministic compact IR JSON, LLVM and
  native LLVM-DWARF verification (compact sizes/offsets/narrow types,
  `llvm-dwarfdump --verify`), VM/native bounds `R0001` and cast `R0002` trap
  parity, uninitialized-local and ownership diagnostics across layouts, and
  RISC-V aggregate fail-closed behavior.
- `tests/cli/test_build_cli.py::test_compact_layout_flag`: CLI validation,
  VM independence, deterministic IR, declaration default equivalence, and
  native/LLVM parity.
