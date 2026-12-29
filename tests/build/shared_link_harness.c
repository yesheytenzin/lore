/* Test harness for shared-object linker output (elf_exec + link_pipeline). */
#include "backend/elf_exec.h"
#include "build/link_pipeline.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int read_file(const char *path, uint8_t **out, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long n = ftell(f);
    if (n < 0) {
        fclose(f);
        return -1;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)n == 0u ? 1u : (size_t)n);
    if (buf == NULL) {
        fclose(f);
        return -1;
    }
    if (n > 0 && fread(buf, 1u, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);
    *out = buf;
    *out_len = (size_t)n;
    return 0;
}

static int write_file(const char *path, const uint8_t *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return -1;
    }
    if (len > 0u && fwrite(data, 1u, len, f) != len) {
        fclose(f);
        return -1;
    }
    if (fclose(f) != 0) {
        return -1;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr,
                "usage: %s <elf-shared|elf-shared-sym|elf-pie|pipe-shared> "
                "<out> <obj>...\n",
                argv[0]);
        return 2;
    }
    const char *mode = argv[1];
    const char *out_path = argv[2];
    size_t count = (size_t)(argc - 3);
    uint8_t **bufs = (uint8_t **)calloc(count, sizeof *bufs);
    size_t *lens = (size_t *)calloc(count, sizeof *lens);
    ElfLinkObject *objects =
        (ElfLinkObject *)calloc(count, sizeof *objects);
    const char **paths = (const char **)calloc(count, sizeof *paths);
    if (bufs == NULL || lens == NULL || objects == NULL || paths == NULL) {
        free(bufs);
        free(lens);
        free(objects);
        free(paths);
        return 2;
    }
    for (size_t i = 0; i < count; i++) {
        paths[i] = argv[3 + (int)i];
        if (read_file(paths[i], &bufs[i], &lens[i]) != 0) {
            fprintf(stderr, "cannot read %s\n", paths[i]);
            for (size_t k = 0; k < i; k++) {
                free(bufs[k]);
            }
            free(bufs);
            free(lens);
            free(objects);
            free(paths);
            return 2;
        }
        objects[i].data = bufs[i];
        objects[i].size = lens[i];
        objects[i].name = paths[i];
    }
    int rc = 0;
    if (strcmp(mode, "elf-shared") == 0 ||
        strcmp(mode, "elf-shared-sym") == 0 ||
        strcmp(mode, "elf-pie") == 0) {
        uint8_t *out = NULL;
        size_t out_len = 0u;
        ElfLinkOptions opts;
        memset(&opts, 0, sizeof opts);
        ElfLinkErrorInfo info;
        memset(&info, 0, sizeof info);
        opts.error_info = &info;
        if (strcmp(mode, "elf-shared-sym") == 0) {
            opts.options =
                ELF_EXEC_OPT_SECTION_TABLE | ELF_EXEC_OPT_SYMBOL_TABLE;
            rc = elf_link_shared(objects, count, &opts, &out, &out_len);
        } else if (strcmp(mode, "elf-pie") == 0) {
            rc = elf_link_pie(objects, count, &opts, &out, &out_len);
        } else {
            rc = elf_link_shared(objects, count, &opts, &out, &out_len);
        }
        if (rc != 0) {
            fprintf(stderr, "rc=%d detail=%s\n", rc,
                    info.detail == NULL ? "" : info.detail);
        } else if (write_file(out_path, out, out_len) != 0) {
            fprintf(stderr, "cannot write %s\n", out_path);
            rc = 1;
        }
        elf_exec_free(out);
    } else if (strcmp(mode, "pipe-shared") == 0) {
        LangLinkOptions opts;
        lang_link_options_init(&opts);
        opts.output_kind = LANG_LINK_OUTPUT_SHARED;
        rc = lang_link_files(paths, count, &opts, out_path);
    } else {
        fprintf(stderr, "unknown mode %s\n", mode);
        rc = 2;
    }
    for (size_t i = 0; i < count; i++) {
        free(bufs[i]);
    }
    free(bufs);
    free(lens);
    free(objects);
    free(paths);
    return rc == 0 ? 0 : 1;
}
