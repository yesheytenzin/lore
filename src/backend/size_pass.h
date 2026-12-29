/*
 * size_pass.h — deterministic freestanding `--min-size` optimization pass.
 *
 * This module is a pure, self-contained size-optimization stage for a
 * freestanding backend (the `size` profile in plan/05-backends.md).  It
 * consumes a simple description of sections, functions, constants and
 * relocations and produces a compact, deterministic layout plus alias and
 * symbol tables and a size report.  In production it is consumed by the
 * built-in static linker's link-time ICF path (`ELF_LINK_FLAG_ICF_SECTIONS`,
 * `lang link --icf` / `--min-size` in src/backend/elf_exec.c), which feeds
 * live allocated sections as items and applies the fold classes after
 * ELF-accurate verification; the packed layout below is available for a
 * direct executable writer.  The pass performs, in order:
 *
 *   1. reachability / dead-function, dead-constant and dead-section GC
 *      from roots (the entry function, `SP_SYMBOL_F_ROOT` symbols and
 *      `SP_SECTION_F_RETAIN` sections);
 *   2. identical code folding (ICF) and constant/string merging using an
 *      exact canonical equivalence over code bytes, relocation layout and
 *      relocation targets (including recursive/cyclic reference graphs);
 *   3. compact deterministic layout: output sections sorted by permission
 *      class (CODE, RODATA, DATA) then input index, items sorted stably by
 *      (size, name, input index);
 *   4. a size report breakdown and alias tables (input -> output item) and
 *      a rewritten symbol table.
 *
 * Everything is deterministic: the result is a pure function of the input,
 * with no timestamps, pointer values, randomness or host/endianness
 * dependence.  Names in the result are borrowed from the input and must
 * outlive the result; all other result storage is owned by the result and
 * released with size_pass_result_free().
 *
 * Input model
 * -----------
 * - Sections carry a name, a permission kind (CODE/RODATA/DATA), an
 *   alignment (0 or 1 means unaligned; otherwise a power of two) and flags
 *   (`SP_SECTION_F_RETAIN` marks every item in the section as a GC root).
 * - Functions live in CODE sections.  Constants (strings or opaque blobs)
 *   live in RODATA or DATA sections.  Both have raw bytes and a reloc list.
 * - A relocation has a byte offset inside its owner, a kind
 *   (`ABS64` = 8 bytes, `ABS32`/`PC32` = 4 bytes), a target kind and index
 *   into the input function/constant arrays, and a signed addend.  Relocs
 *   may appear in any order in the input; they are normalized by offset.
 *   Relocations must not overlap.  Relocs inside constants are supported
 *   (for pointer tables and similar data).
 * - `entry_function` is a function index or `SP_NO_INDEX`; it is always a
 *   root.  Symbols with `SP_SYMBOL_F_ROOT` are additional roots.  Symbols
 *   are also rewritten in the result, so ICF/merging never leaves a stale
 *   symbol pointing at a folded or dead item.
 *
 * What "equivalent" means for ICF / merging
 * -----------------------------------------
 * Functions fold and constants merge only with items of the same kind and
 * the same section permission class (so read-only constants never move into
 * writable sections or vice versa), with identical bytes, identical
 * normalized relocation records (offset, kind, target kind, addend) and
 * equivalent relocation targets.  Target
 * equivalence is the greatest fixed point, computed by deterministic
 * partition refinement, so two structurally identical recursive clones
 * fold into one while self/cyclic references are handled correctly.  The
 * output `digest` is an FNV-1a 64-bit key over that canonical record
 * (targets represented by final class id); equality is always checked
 * structurally, never by digest alone.  The digest is a stable diagnostic
 * key within a module, not a collision-proof cross-module content hash.
 * Alignment, names and sections do not prevent folding/merging; a merged
 * item takes the maximum alignment of its members and the representative's
 * name and section.  The representative is the member with the lowest
 * input index.
 *
 * Consuming the result
 * --------------------
 * The result is a packed layout starting at image offset 0:
 *   - `result.sections[]` in emitted order.  `section.offset` is the
 *     section's offset in the packed image and is aligned to
 *     `section.alignment` (which is raised to cover every item alignment
 *     inside it).  `section.size` covers the section's items and internal
 *     alignment padding; `section.payload_bytes + section.padding_bytes ==
 *     section.size`.  Gaps between sections are alignment padding and are
 *     counted in `report.layout_padding_bytes`.
 *   - `result.functions[]` / `result.constants[]` in layout order.  Each has
 *     `input_index` (the representative input item whose bytes are copied),
 *     `output_section`, `offset` relative to that section and
 *     `image_offset` relative to the packed image.  Copy the representative
 *     input bytes to `image_offset`; alignment bytes must be zero.
 *   - `relocs` on output items are already remapped: `target_index` indexes
 *     `result.functions` (for `SP_TARGET_FUNCTION`) or `result.constants`
 *     (for `SP_TARGET_CONSTANT`), and the list is sorted by offset.  Reloc
 *     semantics are `ABS64/ABS32: S + A` and `PC32: S + A - P`, where `S` is
 *     the target item's final address and `P` is the address of the 4-byte
 *     field being patched.
 *   - `function_aliases`/`constant_aliases` map every input index to its
 *     output index (or `SP_NO_INDEX` if dead), with representative input
 *     index and folded/merged flags.  `symbols[]` mirrors the input symbols
 *     with rewritten output targets; dead non-root symbols have `alive = 0`.
 *   - `entry_output_function` is the output index of the entry function (or
 *     `SP_NO_INDEX` when no entry was supplied).
 *
 * An ELF object writer emits one section per result section (SHF_ALLOC plus
 * SHF_EXECINSTR for CODE, SHF_WRITE for DATA), copies item bytes at
 * `section.offset + item.offset`, emits one symbol per live result symbol at
 * the item address plus input-section symbols if desired, and turns each
 * remapped output relocation into a static relocation against the target
 * output item's symbol.  An ELF executable writer (such as a future
 * elf_x64.c consumer) allocates `result.image_size` bytes, copies sections
 * at a base address aligned to `result.image_alignment` (or rebases all
 * section/image offsets by an aligned constant), patches relocations once
 * section/item virtual addresses are known (writing little-endian target
 * address + addend, or PC-relative displacement for PC32), and sets
 * `e_entry` from `sections[functions[entry_output_function].output_section]
 * .offset + functions[entry_output_function].offset`.  No relocations or
 * symbol table need be emitted by the executable writer.
 *
 * All entry points are C11 with no external dependencies.
 */
#ifndef LANG_BACKEND_SIZE_PASS_H
#define LANG_BACKEND_SIZE_PASS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Sentinel for "no index" in input and output indexes. */
#define SP_NO_INDEX UINT32_MAX

typedef enum {
    SP_OK = 0,
    SP_ERR_INVALID = -1,   /* malformed input / null required pointer */
    SP_ERR_NOMEM = -2,     /* allocation failure */
    SP_ERR_RANGE = -3,     /* relocation offset outside its owner */
    SP_ERR_OVERLAP = -4,   /* overlapping relocations */
    SP_ERR_TOO_LARGE = -5  /* index or size overflow */
} SpError;

typedef enum {
    SP_SECTION_CODE = 1,   /* executable code */
    SP_SECTION_RODATA = 2, /* read-only data / strings */
    SP_SECTION_DATA = 3    /* writable data */
} SpSectionKind;

#define SP_SECTION_F_RETAIN 0x1u /* keep section and GC-root all its items */

typedef struct {
    const char *name; /* non-NULL */
    SpSectionKind kind;
    uint32_t alignment; /* 0/1 = unaligned, else power of two */
    uint32_t flags;     /* SP_SECTION_F_RETAIN */
} SpSection;

typedef enum {
    SP_CONST_STRING = 1,
    SP_CONST_BLOB = 2
} SpConstantKind;

typedef enum {
    SP_RELOC_ABS64 = 1, /* 8-byte absolute address: S + A */
    SP_RELOC_ABS32 = 2, /* 4-byte absolute address: S + A */
    SP_RELOC_PC32 = 3   /* 4-byte pc-relative: S + A - P */
} SpRelocKind;

typedef enum {
    SP_TARGET_FUNCTION = 1,
    SP_TARGET_CONSTANT = 2
} SpTargetKind;

/* Input relocation, and output relocation with target_index remapped to the
 * output function/constant table.  Sorted by offset in normalized output. */
typedef struct {
    size_t offset;
    SpRelocKind kind;
    SpTargetKind target_kind;
    uint32_t target_index;
    int64_t addend;
} SpReloc;

typedef struct {
    const char *name; /* non-NULL */
    uint32_t section; /* must reference a SP_SECTION_CODE section */
    const uint8_t *code;
    size_t code_len;
    uint32_t alignment;
    const SpReloc *relocs;
    size_t reloc_count;
} SpFunction;

typedef struct {
    const char *name; /* optional; used in deterministic layout tie-break */
    uint32_t section; /* must reference RODATA or DATA */
    SpConstantKind kind;
    const uint8_t *data;
    size_t len;
    uint32_t alignment;
    const SpReloc *relocs;
    size_t reloc_count;
} SpConstant;

#define SP_SYMBOL_F_ROOT 0x1u /* symbol target is a GC root */

typedef struct {
    const char *name; /* non-NULL */
    SpTargetKind target_kind;
    uint32_t target_index; /* index into input functions/constants */
    uint32_t flags;        /* SP_SYMBOL_F_ROOT */
} SpSymbol;

typedef struct {
    const SpSection *sections;
    size_t section_count;
    const SpFunction *functions;
    size_t function_count;
    const SpConstant *constants;
    size_t constant_count;
    const SpSymbol *symbols;
    size_t symbol_count;
    uint32_t entry_function; /* SP_NO_INDEX if none */
} SpInput;

/* One surviving (and possibly folded/merged) function. */
typedef struct {
    uint32_t input_index;    /* representative input function */
    const char *name;        /* borrowed from representative */
    uint32_t input_section;  /* representative's input section */
    uint32_t output_section; /* index into SpResult.sections */
    size_t offset;           /* relative to output section */
    size_t image_offset;     /* relative to packed image start */
    size_t size;             /* code bytes */
    uint32_t alignment;      /* max alignment of folded members */
    SpReloc *relocs;         /* owned by result; remapped target indexes */
    size_t reloc_count;
    uint64_t digest;         /* canonical ICF key */
    uint32_t alias_count;    /* input functions represented (>= 1) */
} SpOutputFunction;

/* One surviving (and possibly merged) constant. */
typedef struct {
    uint32_t input_index;
    const char *name;
    uint32_t input_section;
    uint32_t output_section;
    size_t offset;
    size_t image_offset;
    size_t size;          /* data bytes */
    uint32_t alignment;   /* max alignment of merged members */
    SpConstantKind kind;
    SpReloc *relocs;      /* owned by result; remapped target indexes */
    size_t reloc_count;
    uint64_t digest;
    uint32_t alias_count;
} SpOutputConstant;

typedef struct {
    uint32_t input_index;
    uint32_t output_index;          /* SP_NO_INDEX when dead */
    uint32_t representative_input;  /* SP_NO_INDEX when dead */
    uint8_t alive;
    uint8_t folded;                 /* aliased to another function */
} SpFunctionAlias;

typedef struct {
    uint32_t input_index;
    uint32_t output_index;          /* SP_NO_INDEX when dead */
    uint32_t representative_input;  /* SP_NO_INDEX when dead */
    uint8_t alive;
    uint8_t merged;                 /* merged into another constant */
} SpConstantAlias;

typedef struct {
    const char *name;        /* borrowed from input symbol */
    SpTargetKind target_kind;
    uint32_t input_target;   /* original input function/constant index */
    uint32_t output_index;   /* rewritten output index, or SP_NO_INDEX */
    uint32_t representative_input;
    uint8_t alive;
    uint8_t folded;          /* target was folded/merged */
    uint8_t is_root;         /* input symbol had SP_SYMBOL_F_ROOT */
} SpOutputSymbol;

typedef struct {
    uint32_t input_index;
    const char *name;
    SpSectionKind kind;
    uint32_t alignment;    /* max of input and item alignments (>= 1) */
    uint32_t flags;
    size_t offset;         /* offset in packed image */
    size_t size;           /* payload + internal padding, no leading gap */
    size_t payload_bytes;  /* sum of item sizes */
    size_t padding_bytes;  /* size - payload_bytes */
    size_t function_count;
    size_t constant_count;
} SpOutputSection;

typedef struct {
    size_t input_section_count;
    size_t output_section_count;
    size_t dead_section_count;
    size_t input_function_count;
    size_t live_function_count;
    size_t dead_function_count;
    size_t output_function_count;
    size_t folded_function_count;
    size_t input_constant_count;
    size_t live_constant_count;
    size_t dead_constant_count;
    size_t output_constant_count;
    size_t merged_constant_count;
    size_t input_code_bytes;
    size_t input_data_bytes;
    size_t input_item_bytes;
    size_t live_code_bytes;
    size_t live_data_bytes;
    size_t live_item_bytes;
    size_t dead_bytes;
    size_t icf_saved_bytes;
    size_t merged_saved_bytes;
    size_t gross_saved_bytes;    /* dead + ICF + merge savings */
    size_t output_code_bytes;
    size_t output_rodata_bytes;
    size_t output_data_bytes;
    size_t output_payload_bytes;
    size_t layout_padding_bytes; /* output_image_bytes - output_payload_bytes */
    size_t output_image_bytes;   /* packed image size */
} SpSizeReport;

typedef struct {
    SpOutputSection *sections;
    size_t section_count;
    SpOutputFunction *functions;
    size_t function_count;
    SpOutputConstant *constants;
    size_t constant_count;
    SpFunctionAlias *function_aliases;
    size_t function_alias_count;
    SpConstantAlias *constant_aliases;
    size_t constant_alias_count;
    SpOutputSymbol *symbols;
    size_t symbol_count;
    SpSizeReport report;
    size_t image_size;
    uint32_t image_alignment;       /* max output alignment (>= 1) */
    uint32_t entry_output_function; /* SP_NO_INDEX if none */
} SpResult;

/* Initialize a result to the empty state.  Safe on NULL (no-op). */
void size_pass_result_init(SpResult *result);

/* Release result-owned storage and reset the result.  Safe on NULL or an
 * already-freed/initialized result.  Does not free borrowed input names. */
void size_pass_result_free(SpResult *result);

/* Run GC + ICF/merging + compact layout on `input`, writing `out`.
 *
 * `out` is initialized by the call (pass uninitialized storage; do not pass a
 * live result without freeing it first).  Returns SP_OK (0) on success or a
 * negative SpError.  On error `out` is left as an empty initialized result
 * and may still be passed to size_pass_result_free().  `input` and all
 * buffers it points to are read-only and remain owned by the caller.
 *
 * Empty inputs/results (no sections, or no surviving items/sections) are
 * valid and return SP_OK: counts are zero, `image_size` is 0 and tables with
 * zero entries are NULL.  Zero-count allocations are never reported as
 * SP_ERR_NOMEM. */
int size_pass_run(const SpInput *input, SpResult *out);

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_SIZE_PASS_H */
