/* Test harness for the freestanding ELF64 emitter.
 * Usage:
 *   elf_harness hello <message> <outfile>
 *   elf_harness multi <outfile>
 *   elf_harness writable <outfile>
 * Exits 0 on success, 1 on emitter/write error.
 */
#include "backend/elf_x64.h"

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

static int cmd_hello(const char *message, const char *path)
{
    uint8_t *buf = NULL;
    size_t len = 0;
    int rc = elf_x64_build_hello(message, &buf, &len);
    if (rc != ELF_X64_OK) {
        fprintf(stderr, "elf_x64_build_hello failed: %d\n", rc);
        return 1;
    }
    int fail = write_file(path, buf, len);
    elf_x64_free(buf);
    return fail;
}

static int cmd_multi(const char *path)
{
    static const uint8_t b0[] = { 'o', 'n', 'e', '\n' };
    static const uint8_t b1[] = { 't', 'w', 'o', '\n' };
    static const uint8_t b2[] = { 't', 'h', 'r', 'e', 'e', '\n' };
    ElfX64Blob blobs[3];
    blobs[0].data = b0;
    blobs[0].len = sizeof b0;
    blobs[1].data = b1;
    blobs[1].len = sizeof b1;
    blobs[2].data = b2;
    blobs[2].len = sizeof b2;

    ElfX64Op ops[4];
    memset(ops, 0, sizeof ops);
    for (size_t i = 0; i < 3u; i++) {
        ops[i].kind = ELF_X64_OP_WRITE;
        ops[i].fd = 1u;
        ops[i].blob = (uint32_t)i;
        ops[i].offset = 0u;
        ops[i].length = blobs[i].len;
    }
    ops[3].kind = ELF_X64_OP_EXIT;
    ops[3].exit_code = 7;

    ElfX64Program prog;
    prog.blobs = blobs;
    prog.blob_count = 3u;
    prog.ops = ops;
    prog.op_count = 4u;
    prog.data_writable = 0;

    uint8_t *buf = NULL;
    size_t len = 0;
    int rc = elf_x64_emit_executable(&prog, &buf, &len);
    if (rc != ELF_X64_OK) {
        fprintf(stderr, "elf_x64_emit_executable failed: %d\n", rc);
        return 1;
    }
    int fail = write_file(path, buf, len);
    elf_x64_free(buf);
    return fail;
}

static int cmd_writable(const char *path)
{
    static const uint8_t data[] = { 'w', 'd', 'a', 't', 'a', '\n' };
    ElfX64Blob blob;
    blob.data = data;
    blob.len = sizeof data;
    ElfX64Op op;
    memset(&op, 0, sizeof op);
    op.kind = ELF_X64_OP_WRITE;
    op.fd = 1u;
    op.blob = 0u;
    op.length = sizeof data;

    ElfX64Program prog;
    prog.blobs = &blob;
    prog.blob_count = 1u;
    prog.ops = &op;
    prog.op_count = 1u;
    prog.data_writable = 1;

    uint8_t *buf = NULL;
    size_t len = 0;
    int rc = elf_x64_emit_executable(&prog, &buf, &len);
    if (rc != ELF_X64_OK) {
        fprintf(stderr, "elf_x64_emit_executable failed: %d\n", rc);
        return 1;
    }
    int fail = write_file(path, buf, len);
    elf_x64_free(buf);
    return fail;
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "hello") == 0) {
        return cmd_hello(argv[2], argv[3]);
    }
    if (argc == 3 && strcmp(argv[1], "multi") == 0) {
        return cmd_multi(argv[2]);
    }
    if (argc == 3 && strcmp(argv[1], "writable") == 0) {
        return cmd_writable(argv[2]);
    }
    fprintf(stderr,
            "usage: %s hello <message> <out> | multi <out> | writable <out>\n",
            argv[0]);
    return 2;
}
