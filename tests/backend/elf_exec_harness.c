/* Test harness for the ELF64 executable emitter + static linker.
 *
 * Usage:
 *   elf_exec_harness direct <out> <options_mask>
 *   elf_exec_harness explicit <out>
 *   elf_exec_harness link-exe <out> <options_mask> <link_flags>
 *                              <entry_mode> <entry_symbol|-> <obj>...
 *   elf_exec_harness link-rel <out> <obj>...
 *
 * Entry mode strings: auto, symbol, startup.
 * Exits 0 on success, 1 on failure.
 */
#include "backend/elf_exec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int write_file(const char *path, const uint8_t *buf, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return 1;
    }
    size_t n = fwrite(buf, 1u, len, f);
    int rc = fclose(f);
    return n == len && rc == 0 ? 0 : 1;
}

static int read_file(const char *path, uint8_t **out_buf, size_t *out_len)
{
    *out_buf = NULL;
    *out_len = 0u;
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        fprintf(stderr, "cannot open %s\n", path);
        return 1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return 1;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return 1;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return 1;
    }
    size_t len = (size_t)sz;
    uint8_t *buf = (uint8_t *)malloc(len == 0u ? 1u : len);
    if (buf == NULL) {
        fclose(f);
        return 1;
    }
    size_t got = fread(buf, 1u, len, f);
    int rc = fclose(f);
    if (got != len || rc != 0) {
        free(buf);
        return 1;
    }
    *out_buf = buf;
    *out_len = len;
    return 0;
}

/* main: write "ok\n" from the stack, return 7. */
static const uint8_t k_main_code[] = {
    0x48u, 0x83u, 0xecu, 0x10u,             /* sub rsp, 16 */
    0xc7u, 0x04u, 0x24u, 0x6fu, 0x6bu, 0x0au, 0x00u, /* [rsp]="ok\n" */
    0xb8u, 0x01u, 0x00u, 0x00u, 0x00u,       /* mov eax, 1 */
    0xbfu, 0x01u, 0x00u, 0x00u, 0x00u,       /* mov edi, 1 */
    0x48u, 0x89u, 0xe6u,                     /* mov rsi, rsp */
    0xbau, 0x03u, 0x00u, 0x00u, 0x00u,       /* mov edx, 3 */
    0x0fu, 0x05u,                            /* syscall */
    0x48u, 0x83u, 0xc4u, 0x10u,              /* add rsp, 16 */
    0xb8u, 0x07u, 0x00u, 0x00u, 0x00u,       /* mov eax, 7 */
    0xc3u                                    /* ret */
};

static int cmd_direct(const char *path, unsigned options)
{
    static const uint8_t rodata[] = { 'r', 'o', '\n' };
    static const uint8_t data[] = { 0x11u, 0x22u, 0x33u, 0x44u };
    static const ElfExecLineEntry lines[] = {
        { 0u, 12u, 5u },
        { 7u, 13u, 3u },
        { 20u, 14u, 1u },
    };
    static const ElfExecSymbol syms[] = {
        { "ro_sym", ELF_EXEC_SECTION_RODATA, 0u, 3u,
          ELF_EXEC_SYM_LOCAL, ELF_EXEC_TYPE_OBJECT },
        { "data_sym", ELF_EXEC_SECTION_DATA, 0u, 4u,
          ELF_EXEC_SYM_GLOBAL, ELF_EXEC_TYPE_OBJECT },
        { "bss_sym", ELF_EXEC_SECTION_BSS, 0u, 16u,
          ELF_EXEC_SYM_GLOBAL, ELF_EXEC_TYPE_OBJECT },
    };
    ElfExecImage img;
    memset(&img, 0, sizeof img);
    img.text = k_main_code;
    img.text_size = sizeof k_main_code;
    img.rodata = rodata;
    img.rodata_size = sizeof rodata;
    img.data = data;
    img.data_size = sizeof data;
    img.bss_size = 16u;
    img.bss_align = 16u;
    img.entry_mode = ELF_EXEC_ENTRY_STARTUP_MAIN;
    img.main_offset = 0u;
    img.symbols = syms;
    img.symbol_count = sizeof syms / sizeof syms[0];
    img.debug_file = "tests/backend/direct.lore";
    img.lines = lines;
    img.line_count = sizeof lines / sizeof lines[0];
    img.options = options;
    uint8_t *buf = NULL;
    size_t len = 0u;
    int rc = elf_exec_emit(&img, &buf, &len);
    if (rc != ELF_EXEC_OK) {
        fprintf(stderr, "elf_exec_emit failed: %d\n", rc);
        return 1;
    }
    int fail = write_file(path, buf, len);
    elf_exec_free(buf);
    return fail;
}

static int cmd_explicit(const char *path)
{
    static const uint8_t code[] = {
        0xb8u, 0x3cu, 0x00u, 0x00u, 0x00u, /* mov eax, 60 */
        0xbfu, 0x05u, 0x00u, 0x00u, 0x00u, /* mov edi, 5 */
        0x0fu, 0x05u                       /* syscall */
    };
    ElfExecImage img;
    memset(&img, 0, sizeof img);
    img.text = code;
    img.text_size = sizeof code;
    img.entry_mode = ELF_EXEC_ENTRY_EXPLICIT;
    img.entry_offset = 0u;
    uint8_t *buf = NULL;
    size_t len = 0u;
    int rc = elf_exec_emit(&img, &buf, &len);
    if (rc != ELF_EXEC_OK) {
        fprintf(stderr, "elf_exec_emit (explicit) failed: %d\n", rc);
        return 1;
    }
    int fail = write_file(path, buf, len);
    elf_exec_free(buf);
    return fail;
}

static int parse_entry_mode(const char *s, int *mode)
{
    if (strcmp(s, "auto") == 0) {
        *mode = ELF_LINK_ENTRY_AUTO;
        return 0;
    }
    if (strcmp(s, "symbol") == 0) {
        *mode = ELF_LINK_ENTRY_SYMBOL;
        return 0;
    }
    if (strcmp(s, "startup") == 0) {
        *mode = ELF_LINK_ENTRY_STARTUP_MAIN;
        return 0;
    }
    return 1;
}

static int load_objects(char **paths, int count, ElfLinkObject **out_objs,
                        uint8_t ***out_bufs)
{
    ElfLinkObject *objs =
        (ElfLinkObject *)calloc((size_t)count, sizeof(ElfLinkObject));
    uint8_t **bufs = (uint8_t **)calloc((size_t)count, sizeof(uint8_t *));
    if (objs == NULL || bufs == NULL) {
        free(objs);
        free(bufs);
        return 1;
    }
    for (int i = 0; i < count; i++) {
        if (read_file(paths[i], &bufs[i], &objs[i].size) != 0) {
            for (int j = 0; j < i; j++) {
                free(bufs[j]);
            }
            free(objs);
            free(bufs);
            return 1;
        }
        objs[i].data = bufs[i];
        objs[i].name = paths[i];
    }
    *out_objs = objs;
    *out_bufs = bufs;
    return 0;
}

static int cmd_link_exe(int argc, char **argv, int print_info)
{
    if (argc < 7) {
        return 2;
    }
    const char *path = argv[2];
    unsigned options = (unsigned)strtoul(argv[3], NULL, 0);
    unsigned link_flags = (unsigned)strtoul(argv[4], NULL, 0);
    int entry_mode = 0;
    if (parse_entry_mode(argv[5], &entry_mode) != 0) {
        return 2;
    }
    const char *entry_symbol = strcmp(argv[6], "-") == 0 ? NULL : argv[6];
    int n_objs = argc - 7;
    if (n_objs <= 0) {
        return 2;
    }
    ElfLinkObject *objs = NULL;
    uint8_t **bufs = NULL;
    if (load_objects(&argv[7], n_objs, &objs, &bufs) != 0) {
        return 1;
    }
    ElfLinkOptions opts;
    memset(&opts, 0, sizeof opts);
    opts.output_kind = ELF_LINK_OUTPUT_EXECUTABLE;
    opts.entry_mode = entry_mode;
    opts.entry_symbol = entry_symbol;
    opts.options = options;
    opts.link_flags = link_flags;
    ElfLinkErrorInfo info;
    memset(&info, 0, sizeof info);
    if (print_info) {
        opts.error_info = &info;
    }
    uint8_t *buf = NULL;
    size_t len = 0u;
    int rc = elf_link_executable(objs, (size_t)n_objs, &opts, &buf, &len);
    int fail = 0;
    if (rc != ELF_EXEC_OK) {
        fprintf(stderr, "elf_link_executable failed: %d\n", rc);
        fail = 1;
    } else {
        fail = write_file(path, buf, len);
        elf_exec_free(buf);
    }
    if (print_info) {
        printf("rc %d\n", rc);
        if (info.code != 0) {
            printf("error_code %d\n", info.code);
            printf("error_object_index %zu\n", info.object_index);
            if (info.object_name != NULL) {
                printf("error_object %s\n", info.object_name);
            }
            if (info.section_name != NULL) {
                printf("error_section %s\n", info.section_name);
            }
            printf("error_offset %llu\n",
                   (unsigned long long)info.section_offset);
            printf("error_type %u %s\n", info.reloc_type,
                   elf_reloc_type_name(info.reloc_type));
            if (info.symbol_name != NULL) {
                printf("error_symbol %s\n", info.symbol_name);
            }
            printf("error_addend %lld\n", (long long)info.addend);
            if (info.detail != NULL) {
                printf("error_detail %s\n", info.detail);
            }
        }
    }
    for (int i = 0; i < n_objs; i++) {
        free(bufs[i]);
    }
    free(bufs);
    free(objs);
    return fail;
}

static int cmd_link_rel(int argc, char **argv)
{
    if (argc < 4) {
        return 2;
    }
    const char *path = argv[2];
    int n_objs = argc - 3;
    ElfLinkObject *objs = NULL;
    uint8_t **bufs = NULL;
    if (load_objects(&argv[3], n_objs, &objs, &bufs) != 0) {
        return 1;
    }
    uint8_t *buf = NULL;
    size_t len = 0u;
    int rc = elf_link_relocatable(objs, (size_t)n_objs, NULL, &buf, &len);
    int fail = 0;
    if (rc != ELF_EXEC_OK) {
        fprintf(stderr, "elf_link_relocatable failed: %d\n", rc);
        fail = 1;
    } else {
        fail = write_file(path, buf, len);
        elf_exec_free(buf);
    }
    for (int i = 0; i < n_objs; i++) {
        free(bufs[i]);
    }
    free(bufs);
    free(objs);
    return fail;
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "direct") == 0) {
        return cmd_direct(argv[2], (unsigned)strtoul(argv[3], NULL, 0));
    }
    if (argc == 3 && strcmp(argv[1], "explicit") == 0) {
        return cmd_explicit(argv[2]);
    }
    if (argc >= 7 && strcmp(argv[1], "link-exe") == 0) {
        return cmd_link_exe(argc, argv, 0);
    }
    if (argc >= 7 && strcmp(argv[1], "link-exe-info") == 0) {
        return cmd_link_exe(argc, argv, 1);
    }
    if (argc >= 4 && strcmp(argv[1], "link-rel") == 0) {
        return cmd_link_rel(argc, argv);
    }
    fprintf(stderr,
            "usage: %s direct <out> <opts> | explicit <out> |\n"
            "       link-exe <out> <opts> <flags> <mode> <sym|-> <obj>... |\n"
            "       link-exe-info <out> <opts> <flags> <mode> <sym|-> <obj>... |\n"
            "       link-rel <out> <obj>...\n",
            argv[0]);
    return 2;
}
