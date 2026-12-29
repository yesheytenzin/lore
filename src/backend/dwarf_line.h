/*
 * dwarf_line.h — deterministic DWARF v4 .debug_line line-table builder.
 *
 * Self-contained builder for little-endian x86-64 DWARF v4 line tables.
 * The caller records logical source file names and code address -> (file,
 * line, column) rows as code is emitted, then serializes a complete
 * `.debug_line` section image.
 *
 * Output is a pure function of the recorded files/rows and options:
 *   - no timestamps or file lengths (both ULEB128 0),
 *   - no absolute paths (absolute paths are rejected),
 *   - include directories and file entries are deduplicated and sorted by
 *     byte-wise lexicographic order,
 *   - no pointer values, host paths, PIDs, randomness or build IDs.
 * Identical calls produce byte-identical `.debug_line` sections.
 *
 * File handles returned by dwarf_line_add_file() are stable 1-based
 * identifiers used in rows. The serialized DWARF file numbers are assigned
 * deterministically in sorted normalized-path order and remapped inside
 * dwarf_line_build(), so registration order does not affect the emitted
 * file table (only the recorded row order affects the line program).
 *
 * Emitted DWARF v4 header parameters (x86-64):
 *   minimum_instruction_length = 1
 *   maximum_operations_per_instruction = 1
 *   default_is_stmt = 1
 *   line_base = -5, line_range = 14, opcode_base = 13
 *   standard_opcode_lengths = { 0,1,1,1,1,0,0,0,1,0,0,1 }
 * Addresses are 64-bit little-endian scalars in DW_LNE_set_address. The
 * line program uses standard opcodes (DW_LNS_advance_pc, set_file,
 * advance_line, set_column, copy) and extended set_address/end_sequence.
 *
 * Integration notes for ELF/object writers:
 *   - Emit the returned bytes as a SHT_PROGBITS section named ".debug_line",
 *     alignment 1. No .debug_info is required for tools such as
 *     `readelf --debug-dump=decodedline` or `llvm-dwarfdump --debug-line`.
 *   - Pass final code addresses for a linked ET_EXEC (for example
 *     ELF_X64_BASE_VADDR + code_offset), or section-relative offsets for a
 *     relocatable object whose .text starts at 0. Because DW_LNE_set_address
 *     embeds raw 64-bit addresses, a relocatable object that will be linked
 *     at a nonzero base needs either link-time relocation of the address
 *     operands or final addresses supplied by the caller.
 *   - Call dwarf_line_end_sequence() with the end of each emitted code
 *     region so the final row has a non-empty address range. If omitted,
 *     dwarf_line_build() closes an open sequence at last_address + 1.
 */
#ifndef LANG_BACKEND_DWARF_LINE_H
#define LANG_BACKEND_DWARF_LINE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DWARF_LINE_OK = 0,
    DWARF_LINE_ERR_INVALID = -1,    /* NULL/malformed argument or builder */
    DWARF_LINE_ERR_NOMEM = -2,      /* allocation failure */
    DWARF_LINE_ERR_BAD_ADDRESS = -3,/* decreasing address / bad end addr */
    DWARF_LINE_ERR_BAD_FILE = -4,   /* unknown file handle in a row */
    DWARF_LINE_ERR_BAD_PATH = -5,   /* empty, absolute or invalid path */
    DWARF_LINE_ERR_TOO_LARGE = -6   /* encoding/output limit exceeded */
} DwarfLineError;

/* Options bit flags. */
#define DWARF_LINE_OPT_NORMALIZE_PATHS 0x1u

typedef struct {
    uint32_t flags; /* DWARF_LINE_OPT_* */
} DwarfLineOptions;

/* Opaque line-table builder. */
typedef struct DwarfLineBuilder DwarfLineBuilder;

/*
 * Create a builder. options may be NULL for defaults (no path normalization).
 * On success returns DWARF_LINE_OK and stores the allocated builder in
 * *out_builder. Release with dwarf_line_builder_free().
 */
int dwarf_line_builder_new(const DwarfLineOptions *options,
                           DwarfLineBuilder **out_builder);

/* Free a builder created by dwarf_line_builder_new(). Accepts NULL. */
void dwarf_line_builder_free(DwarfLineBuilder *builder);

/*
 * Normalize a logical source path.
 *
 * Validates UTF-8, converts '\' to '/', collapses repeated separators,
 * removes "." components and resolves internal "name/.." pairs. Leading
 * ".." components are preserved (still relative). Absolute paths (leading
 * '/' or '\', or a drive prefix like "C:/") and empty results are rejected
 * with DWARF_LINE_ERR_BAD_PATH. Normalization never makes a path longer
 * than the input, so a buffer of strlen(path) + 1 bytes is always enough.
 *
 * out must be non-NULL and out_cap > 0. On success out is NUL-terminated
 * and contains the normalized path.
 */
int dwarf_line_normalize_path(const char *path, char *out, size_t out_cap);

/*
 * Record a logical source file name and return its 1-based handle in
 * *out_file (may be NULL if the caller only needs it to exist). Duplicate
 * paths return the same handle. When DWARF_LINE_OPT_NORMALIZE_PATHS is set
 * the path is normalized before deduplication; otherwise it is validated
 * (non-empty, relative, not ending in '/') and stored verbatim.
 *
 * Absolute paths are always rejected with DWARF_LINE_ERR_BAD_PATH.
 * The builder copies the path; the caller retains ownership of `path`.
 */
int dwarf_line_add_file(DwarfLineBuilder *builder, const char *path,
                        uint32_t *out_file);

/*
 * Append a row: code address -> (file handle, line, column).
 *
 * file is a handle returned by dwarf_line_add_file(). Within one sequence
 * addresses must be non-decreasing (equal addresses are allowed); a
 * decreasing address returns DWARF_LINE_ERR_BAD_ADDRESS. After
 * dwarf_line_end_sequence() a new sequence may start at any address and
 * will be emitted with its own DW_LNE_set_address.
 *
 * line is the 1-based source line (0 is permitted for "unknown"), column
 * is 0 for unspecified or a 1-based source column.
 */
int dwarf_line_add_row(DwarfLineBuilder *builder, uint32_t file,
                       uint64_t address, uint32_t line, uint32_t column);

/*
 * Close the current sequence at end_address (>= last row address) by
 * emitting DW_LNE_end_sequence. Returns DWARF_LINE_ERR_INVALID if no
 * sequence is open. If the last row is at end_address the final row has a
 * zero-length range; pass the first address after the sequence when
 * possible.
 */
int dwarf_line_end_sequence(DwarfLineBuilder *builder, uint64_t end_address);

/*
 * Compute the DWARF32 unit_length for a line-table unit whose header body
 * and line program are `header_len` and `prog_len` bytes. The unit_length
 * field covers the 2-byte version, 4-byte header_length and both bodies
 * (6 + header_len + prog_len) and must fit in 32 bits. Returns
 * DWARF_LINE_ERR_TOO_LARGE when the sum would exceed UINT32_MAX (including
 * inputs that would otherwise underflow the bound check), and
 * DWARF_LINE_ERR_INVALID when out_unit_length is NULL.
 */
int dwarf_line_unit_length(size_t header_len, size_t prog_len,
                           uint32_t *out_unit_length);

/*
 * Serialize the complete DWARF v4 `.debug_line` section image.
 *
 * Returns DWARF_LINE_OK and stores a malloc'd buffer in *out_buf and its
 * length in *out_len. Release the buffer with dwarf_line_free_buffer().
 * The builder is not modified and may be serialized repeatedly; busy
 * builders with an unclosed sequence are auto-closed for serialization
 * only (last row address + 1).
 */
int dwarf_line_build(const DwarfLineBuilder *builder, uint8_t **out_buf,
                     size_t *out_len);

/* Free a buffer returned by dwarf_line_build(). Accepts NULL. */
void dwarf_line_free_buffer(uint8_t *buf);

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_DWARF_LINE_H */
