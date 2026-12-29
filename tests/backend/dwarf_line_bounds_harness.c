/* Unit harness for the DWARF32 unit_length bounds helper
 * (src/backend/dwarf_line.c).
 *
 * Exercises the 32-bit overflow guard directly around the UINT32_MAX
 * boundary (including lengths that would underflow the old
 * `UINT32_MAX - prog_len - 6` expression) and verifies that a real built
 * `.debug_line` image uses the same computed unit_length.
 */
#include "backend/dwarf_line.h"

#include <stdint.h>
#include <stdio.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                           \
    do {                                                                      \
        g_checks++;                                                           \
        if (!(cond)) {                                                        \
            g_failures++;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
        }                                                                     \
    } while (0)

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}

int main(void)
{
    const size_t max32 = (size_t)UINT32_MAX;
    uint32_t len = 999u;

    CHECK(dwarf_line_unit_length(0u, 0u, &len) == DWARF_LINE_OK &&
          len == 6u);
    len = 0u;
    CHECK(dwarf_line_unit_length(20u, 0u, &len) == DWARF_LINE_OK &&
          len == 26u);
    CHECK(dwarf_line_unit_length(0u, 20u, &len) == DWARF_LINE_OK &&
          len == 26u);
    CHECK(dwarf_line_unit_length(max32 - 6u, 0u, &len) == DWARF_LINE_OK &&
          len == UINT32_MAX);
    CHECK(dwarf_line_unit_length(0u, max32 - 6u, &len) == DWARF_LINE_OK &&
          len == UINT32_MAX);
    CHECK(dwarf_line_unit_length(1u, max32 - 7u, &len) == DWARF_LINE_OK &&
          len == UINT32_MAX);

    /* Values that overflow 32 bits, including prog.len near UINT32_MAX that
     * used to underflow the guard arithmetic. */
    len = 999u;
    CHECK(dwarf_line_unit_length(max32 - 5u, 0u, &len) ==
              DWARF_LINE_ERR_TOO_LARGE &&
          len == 0u);
    len = 999u;
    CHECK(dwarf_line_unit_length(0u, max32 - 5u, &len) ==
              DWARF_LINE_ERR_TOO_LARGE &&
          len == 0u);
    len = 999u;
    CHECK(dwarf_line_unit_length(max32, 0u, &len) ==
              DWARF_LINE_ERR_TOO_LARGE &&
          len == 0u);
    len = 999u;
    CHECK(dwarf_line_unit_length(0u, max32, &len) ==
              DWARF_LINE_ERR_TOO_LARGE &&
          len == 0u);
    len = 999u;
    CHECK(dwarf_line_unit_length(max32 - 6u, 1u, &len) ==
              DWARF_LINE_ERR_TOO_LARGE &&
          len == 0u);
    len = 999u;
    CHECK(dwarf_line_unit_length(max32 - 2u, 1u, &len) ==
              DWARF_LINE_ERR_TOO_LARGE &&
          len == 0u);
    len = 999u;
    CHECK(dwarf_line_unit_length(4u, SIZE_MAX, &len) ==
              DWARF_LINE_ERR_TOO_LARGE &&
          len == 0u);
    len = 999u;
    CHECK(dwarf_line_unit_length(SIZE_MAX, SIZE_MAX, &len) ==
              DWARF_LINE_ERR_TOO_LARGE &&
          len == 0u);
    CHECK(dwarf_line_unit_length(0u, 0u, NULL) == DWARF_LINE_ERR_INVALID);

    /* A real serialized unit uses the same unit_length computation. */
    DwarfLineOptions opts = { 0u };
    DwarfLineBuilder *builder = NULL;
    CHECK(dwarf_line_builder_new(&opts, &builder) == DWARF_LINE_OK &&
          builder != NULL);
    if (builder != NULL) {
        uint32_t file = 0u;
        CHECK(dwarf_line_add_file(builder, "src/main.lore", &file) ==
              DWARF_LINE_OK);
        CHECK(dwarf_line_add_row(builder, file, 0x1000u, 10u, 1u) ==
              DWARF_LINE_OK);
        CHECK(dwarf_line_end_sequence(builder, 0x1004u) == DWARF_LINE_OK);
        uint8_t *buf = NULL;
        size_t out_len = 0u;
        CHECK(dwarf_line_build(builder, &buf, &out_len) == DWARF_LINE_OK);
        if (buf != NULL) {
            CHECK(out_len >= 10u);
            if (out_len >= 10u) {
                uint32_t unit_len = read_le32(buf);
                CHECK(unit_len == (uint32_t)(out_len - 4u));
            }
            dwarf_line_free_buffer(buf);
        }
        dwarf_line_builder_free(builder);
    }

    if (g_failures != 0) {
        fprintf(stderr, "dwarf_line bounds: %d/%d checks failed\n",
                g_failures, g_checks);
        return 1;
    }
    printf("dwarf_line bounds: %d checks passed\n", g_checks);
    return 0;
}
