/* Test harness for the deterministic DWARF v4 .debug_line builder.
 * Usage:
 *   dwarf_line_harness emit <outfile>
 *   dwarf_line_harness emit-alt <outfile>
 *   dwarf_line_harness emit-raw <outfile>
 *   dwarf_line_harness self-check
 * Exits 0 on success, 1 on builder/write/test error.
 */
#include "backend/dwarf_line.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int write_file(const char *path, const uint8_t *buf, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return 1;
    }
    size_t written = fwrite(buf, 1u, len, f);
    int close_rc = fclose(f);
    if (written != len || close_rc != 0) {
        return 1;
    }
    return 0;
}

static const char *const SAMPLE_PATHS[5] = {
    "src\\main.lore",
    "./src//util.lore",
    "include/../src/main.lore",
    "top.lore",
    "src/caf\xc3\xa9.lore"
};

static int emit_sample(const char *path, int reverse)
{
    DwarfLineOptions opts;
    opts.flags = DWARF_LINE_OPT_NORMALIZE_PATHS;
    DwarfLineBuilder *b = NULL;
    int rc = dwarf_line_builder_new(&opts, &b);
    if (rc != DWARF_LINE_OK) {
        fprintf(stderr, "builder_new failed: %d\n", rc);
        return 1;
    }

    uint32_t handles[5];
    for (size_t i = 0u; i < 5u; i++) {
        size_t idx = reverse != 0 ? (4u - i) : i;
        rc = dwarf_line_add_file(b, SAMPLE_PATHS[idx], &handles[idx]);
        if (rc != DWARF_LINE_OK) {
            fprintf(stderr, "add_file[%zu] failed: %d\n", idx, rc);
            dwarf_line_builder_free(b);
            return 1;
        }
    }
    if (handles[0] != handles[2]) {
        fprintf(stderr, "normalized duplicate path did not deduplicate\n");
        dwarf_line_builder_free(b);
        return 1;
    }

    rc = dwarf_line_add_row(b, handles[0], 0x400078u, 10u, 3u);
    if (rc == DWARF_LINE_OK) {
        rc = dwarf_line_add_row(b, handles[1], 0x40007cu, 20u, 0u);
    }
    if (rc == DWARF_LINE_OK) {
        rc = dwarf_line_add_row(b, handles[3], 0x400080u, 1u, 1u);
    }
    if (rc == DWARF_LINE_OK) {
        rc = dwarf_line_add_row(b, handles[0], 0x400088u, 11u, 5u);
    }
    if (rc == DWARF_LINE_OK) {
        rc = dwarf_line_add_row(b, handles[4], 0x40008cu, 100u, 2u);
    }
    if (rc == DWARF_LINE_OK) {
        rc = dwarf_line_end_sequence(b, 0x400090u);
    }
    if (rc == DWARF_LINE_OK) {
        rc = dwarf_line_add_row(b, handles[1], 0x400100u, 42u, 5u);
    }
    if (rc == DWARF_LINE_OK) {
        rc = dwarf_line_add_row(b, handles[1], 0x400108u, 43u, 5u);
    }
    if (rc != DWARF_LINE_OK) {
        fprintf(stderr, "row/end_sequence setup failed: %d\n", rc);
        dwarf_line_builder_free(b);
        return 1;
    }
    /* Deliberately leave the second sequence open to exercise the deterministic
     * auto-close at last row address + 1 (0x400109). */
    uint8_t *buf = NULL;
    size_t len = 0u;
    rc = dwarf_line_build(b, &buf, &len);
    dwarf_line_builder_free(b);
    if (rc != DWARF_LINE_OK) {
        fprintf(stderr, "dwarf_line_build failed: %d\n", rc);
        return 1;
    }
    int fail = write_file(path, buf, len);
    dwarf_line_free_buffer(buf);
    return fail;
}

static int emit_raw(const char *path)
{
    /* Normalization disabled: path is stored verbatim but must be relative. */
    DwarfLineBuilder *b = NULL;
    int rc = dwarf_line_builder_new(NULL, &b);
    if (rc != DWARF_LINE_OK) {
        return 1;
    }
    uint32_t f = 0u;
    rc = dwarf_line_add_file(b, "src/raw.lore", &f);
    if (rc == DWARF_LINE_OK) {
        rc = dwarf_line_add_row(b, f, 0u, 7u, 0u);
    }
    if (rc == DWARF_LINE_OK) {
        rc = dwarf_line_end_sequence(b, 4u);
    }
    if (rc != DWARF_LINE_OK) {
        fprintf(stderr, "emit_raw setup failed: %d\n", rc);
        dwarf_line_builder_free(b);
        return 1;
    }
    uint8_t *buf = NULL;
    size_t len = 0u;
    rc = dwarf_line_build(b, &buf, &len);
    dwarf_line_builder_free(b);
    if (rc != DWARF_LINE_OK) {
        fprintf(stderr, "emit_raw build failed: %d\n", rc);
        return 1;
    }
    int fail = write_file(path, buf, len);
    dwarf_line_free_buffer(buf);
    return fail;
}

static int check_rc(int got, int want, const char *what)
{
    if (got != want) {
        fprintf(stderr, "self-check %s: got %d, wanted %d\n", what, got, want);
        return 1;
    }
    return 0;
}

static int cmd_self_check(void)
{
    int failed = 0;
    char buf[64];

    int rc = dwarf_line_normalize_path("src\\main.lore", buf, sizeof buf);
    failed |= check_rc(rc, DWARF_LINE_OK, "normalize backslash rc");
    if (rc == DWARF_LINE_OK) {
        failed |= check_rc(strcmp(buf, "src/main.lore") == 0 ? 0 : 1, 0,
                           "normalize backslash value");
    }
    rc = dwarf_line_normalize_path("./a//b/../c.lore", buf, sizeof buf);
    failed |= check_rc(rc, DWARF_LINE_OK, "normalize dotdot rc");
    if (rc == DWARF_LINE_OK) {
        failed |= check_rc(strcmp(buf, "a/c.lore") == 0 ? 0 : 1, 0,
                           "normalize dotdot value");
    }
    rc = dwarf_line_normalize_path("../a/../b", buf, sizeof buf);
    failed |= check_rc(rc, DWARF_LINE_OK, "normalize leading dotdot rc");
    if (rc == DWARF_LINE_OK) {
        failed |= check_rc(strcmp(buf, "../b") == 0 ? 0 : 1, 0,
                           "normalize leading dotdot value");
    }
    rc = dwarf_line_normalize_path("src/caf\xc3\xa9.lore", buf, sizeof buf);
    failed |= check_rc(rc, DWARF_LINE_OK, "normalize utf8 rc");
    if (rc == DWARF_LINE_OK) {
        failed |= check_rc(strcmp(buf, "src/caf\xc3\xa9.lore") == 0 ? 0 : 1, 0,
                           "normalize utf8 value");
    }
    failed |= check_rc(dwarf_line_normalize_path("/abs/path", buf, sizeof buf),
                       DWARF_LINE_ERR_BAD_PATH, "normalize absolute");
    failed |= check_rc(dwarf_line_normalize_path("C:\\foo", buf, sizeof buf),
                       DWARF_LINE_ERR_BAD_PATH, "normalize drive");
    failed |= check_rc(dwarf_line_normalize_path("bad\xff.lore", buf, sizeof buf),
                       DWARF_LINE_ERR_BAD_PATH, "normalize invalid utf8");
    failed |= check_rc(dwarf_line_normalize_path("a/..", buf, sizeof buf),
                       DWARF_LINE_ERR_BAD_PATH, "normalize empty result");
    /* Buffer too small for normalized result: "a/c.lore" needs 9 bytes. */
    char small[4];
    failed |= check_rc(
        dwarf_line_normalize_path("./a//b/../c.lore", small, sizeof small),
        DWARF_LINE_ERR_TOO_LARGE, "normalize small buffer");

    DwarfLineOptions opts;
    opts.flags = DWARF_LINE_OPT_NORMALIZE_PATHS;
    DwarfLineBuilder *b = NULL;
    failed |= check_rc(dwarf_line_builder_new(&opts, &b), DWARF_LINE_OK,
                       "builder_new");
    if (b != NULL) {
        uint32_t h = 0u;
        failed |= check_rc(dwarf_line_add_file(b, "/etc/passwd", &h),
                           DWARF_LINE_ERR_BAD_PATH, "add absolute path");
        failed |= check_rc(dwarf_line_add_file(b, "C:/foo", &h),
                           DWARF_LINE_ERR_BAD_PATH, "add drive path");
        failed |= check_rc(dwarf_line_add_file(b, "", &h),
                           DWARF_LINE_ERR_BAD_PATH, "add empty path");
        failed |= check_rc(dwarf_line_add_file(b, "bad\xff.lore", &h),
                           DWARF_LINE_ERR_BAD_PATH, "add invalid utf8");
        failed |= check_rc(dwarf_line_add_file(b, "./src//x.lore", &h),
                           DWARF_LINE_OK, "add normalized file");
        failed |= check_rc((int)h, 1, "first file handle");
        failed |= check_rc(dwarf_line_add_file(b, "src/./x.lore", &h),
                           DWARF_LINE_OK, "add duplicate normalized file");
        failed |= check_rc((int)h, 1, "duplicate file handle");
        failed |= check_rc(dwarf_line_add_row(b, 99u, 0x10u, 1u, 0u),
                           DWARF_LINE_ERR_BAD_FILE, "row bad file");
        failed |= check_rc(dwarf_line_add_row(b, h, 0x100u, 5u, 1u),
                           DWARF_LINE_OK, "row first");
        failed |= check_rc(dwarf_line_add_row(b, h, 0x0f0u, 6u, 1u),
                           DWARF_LINE_ERR_BAD_ADDRESS, "row decreasing addr");
        failed |= check_rc(dwarf_line_end_sequence(b, 0x80u),
                           DWARF_LINE_ERR_BAD_ADDRESS, "end before last row");
        failed |= check_rc(dwarf_line_end_sequence(b, 0x104u),
                           DWARF_LINE_OK, "end sequence");
        failed |= check_rc(dwarf_line_end_sequence(b, 0x108u),
                           DWARF_LINE_ERR_INVALID, "end twice");
        failed |= check_rc(dwarf_line_add_row(b, h, 0x80u, 2u, 0u),
                           DWARF_LINE_OK, "row new sequence lower addr");
        dwarf_line_builder_free(b);
    }

    DwarfLineBuilder *raw = NULL;
    failed |= check_rc(dwarf_line_builder_new(NULL, &raw), DWARF_LINE_OK,
                       "raw builder_new");
    if (raw != NULL) {
        uint32_t h = 0u;
        failed |= check_rc(dwarf_line_add_file(raw, "/abs", &h),
                           DWARF_LINE_ERR_BAD_PATH, "raw absolute");
        failed |= check_rc(dwarf_line_add_file(raw, "C:rel", &h),
                           DWARF_LINE_ERR_BAD_PATH, "raw drive");
        failed |= check_rc(dwarf_line_add_file(raw, "dir/", &h),
                           DWARF_LINE_ERR_BAD_PATH, "raw trailing slash");
        failed |= check_rc(dwarf_line_add_file(raw, "src\\raw.lore", &h),
                           DWARF_LINE_OK, "raw relative backslash");
        dwarf_line_builder_free(raw);
    }

    if (failed == 0) {
        printf("self-check: OK\n");
    }
    return failed != 0 ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "self-check") == 0) {
        return cmd_self_check();
    }
    if (argc == 3 && strcmp(argv[1], "emit") == 0) {
        return emit_sample(argv[2], 0);
    }
    if (argc == 3 && strcmp(argv[1], "emit-alt") == 0) {
        return emit_sample(argv[2], 1);
    }
    if (argc == 3 && strcmp(argv[1], "emit-raw") == 0) {
        return emit_raw(argv[2]);
    }
    fprintf(stderr,
            "usage: %s emit|emit-alt|emit-raw <outfile> | self-check\n",
            argv[0]);
    return 2;
}
