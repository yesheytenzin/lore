/*
 * Test harness for src/build/link_pipeline.{h,c}.
 *
 * Usage:
 *   link_pipeline_harness link-exe <out> <options_mask> <link_flags>
 *                                <entry_mode> <entry_symbol|-> <obj>...
 *   link_pipeline_harness link-rel <out> <obj>...
 *   link_pipeline_harness link-files-exe <out> <obj>...
 *   link_pipeline_harness link-files-rel <out> <obj>...
 *   link_pipeline_harness diag <exe|rel> <options_mask> <link_flags>
 *                            <entry_mode> <entry_symbol|-> <obj>...
 *   link_pipeline_harness selftest <tmpdir>
 *
 * Entry modes: auto, symbol, startup.
 * `diag` prints one JSON diagnostic object per line via
 * lang_link_render_diagnostic(..., json=1) and a final `result <code>` line.
 */
#include "build/link_pipeline.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int read_file(const char *path, uint8_t **out_buf, size_t *out_len) {
    *out_buf = NULL;
    *out_len = 0u;
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        fprintf(stderr, "harness: cannot open '%s': %s\n", path,
                strerror(errno));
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
    size_t got = len == 0u ? 0u : fread(buf, 1u, len, f);
    int crc = fclose(f);
    if (got != len || crc != 0) {
        free(buf);
        return 1;
    }
    *out_buf = buf;
    *out_len = len;
    return 0;
}

static int parse_entry_mode(const char *s, int *out) {
    if (strcmp(s, "auto") == 0) {
        *out = LANG_LINK_ENTRY_AUTO;
        return 0;
    }
    if (strcmp(s, "symbol") == 0) {
        *out = LANG_LINK_ENTRY_SYMBOL;
        return 0;
    }
    if (strcmp(s, "startup") == 0) {
        *out = LANG_LINK_ENTRY_STARTUP_MAIN;
        return 0;
    }
    return 1;
}

static int parse_kind(const char *s, int *out) {
    if (strcmp(s, "exe") == 0) {
        *out = LANG_LINK_OUTPUT_EXECUTABLE;
        return 0;
    }
    if (strcmp(s, "rel") == 0) {
        *out = LANG_LINK_OUTPUT_RELOCATABLE;
        return 0;
    }
    if (strcmp(s, "pie") == 0) {
        *out = LANG_LINK_OUTPUT_PIE;
        return 0;
    }
    if (strcmp(s, "shared") == 0) {
        *out = LANG_LINK_OUTPUT_SHARED;
        return 0;
    }
    if (strcmp(s, "dynamic") == 0) {
        *out = LANG_LINK_OUTPUT_DYNAMIC;
        return 0;
    }
    return 1;
}

static int load_objects(char **paths, int count, LangLinkInput **out_inputs,
                        uint8_t ***out_bufs) {
    LangLinkInput *inputs = (LangLinkInput *)calloc(
        (size_t)(count == 0 ? 1 : count), sizeof *inputs);
    uint8_t **bufs =
        (uint8_t **)calloc((size_t)(count == 0 ? 1 : count), sizeof *bufs);
    if (inputs == NULL || bufs == NULL) {
        free(inputs);
        free(bufs);
        return 1;
    }
    for (int i = 0; i < count; i++) {
        if (read_file(paths[i], &bufs[i], &inputs[i].size) != 0) {
            for (int j = 0; j < i; j++) {
                free(bufs[j]);
            }
            free(inputs);
            free(bufs);
            return 1;
        }
        inputs[i].data = bufs[i];
        inputs[i].name = paths[i];
    }
    *out_inputs = inputs;
    *out_bufs = bufs;
    return 0;
}

static void free_objects(LangLinkInput *inputs, uint8_t **bufs, int count) {
    if (bufs != NULL) {
        for (int i = 0; i < count; i++) {
            free(bufs[i]);
        }
    }
    free(bufs);
    free(inputs);
}

static int cmd_link(const char *out_path, int kind, unsigned options,
                    unsigned link_flags, int entry_mode,
                    const char *entry_symbol, char **paths, int count) {
    LangLinkInput *inputs = NULL;
    uint8_t **bufs = NULL;
    if (load_objects(paths, count, &inputs, &bufs) != 0) {
        return 1;
    }
    LangLinkOptions opts;
    lang_link_options_init(&opts);
    opts.output_kind = kind;
    opts.options = options;
    opts.link_flags = link_flags;
    opts.entry_mode = entry_mode;
    opts.entry_symbol = entry_symbol;
    uint8_t *buf = NULL;
    size_t len = 0u;
    int rc = lang_link_objects(inputs, (size_t)count, &opts, &buf, &len);
    int fail = 0;
    if (rc != LANG_LINK_OK) {
        fprintf(stderr, "harness: lang_link_objects failed: %d (%s)\n", rc,
                lang_link_error_name(rc));
        fail = 1;
    } else {
        unsigned mode = lang_link_default_file_mode(kind);
        if (lang_link_write_file_atomic(out_path, buf, len, mode) != 0) {
            fprintf(stderr, "harness: atomic write failed: %s\n",
                    strerror(errno));
            fail = 1;
        }
        lang_link_free(buf);
    }
    free_objects(inputs, bufs, count);
    return fail;
}

static int cmd_link_files(const char *out_path, int kind, char **paths,
                          int count) {
    LangLinkOptions opts;
    lang_link_options_init(&opts);
    opts.output_kind = kind;
    const char *const *cpaths = (const char *const *)paths;
    int rc = lang_link_files(cpaths, (size_t)count, &opts, out_path);
    if (rc != LANG_LINK_OK) {
        fprintf(stderr, "harness: lang_link_files failed: %d (%s)\n", rc,
                lang_link_error_name(rc));
        return 1;
    }
    return 0;
}

/* Link shared/dynamic output with optional DT_NEEDED libraries, custom
 * dynamic linker and explicit entry symbol. */
static int cmd_link_opts(const char *out_path, int kind, int argc,
                         char **argv) {
    const char **needed = (const char **)calloc((size_t)(argc + 1),
                                                sizeof *needed);
    char **paths = (char **)calloc((size_t)(argc + 1), sizeof *paths);
    if (needed == NULL || paths == NULL) {
        free(needed);
        free(paths);
        return 2;
    }
    int nneeded = 0;
    int npaths = 0;
    const char *dynamic_linker = NULL;
    int entry_mode = LANG_LINK_ENTRY_AUTO;
    const char *entry_symbol = NULL;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--needed") == 0 && i + 1 < argc) {
            needed[nneeded++] = argv[++i];
        } else if (strcmp(a, "--dynamic-linker") == 0 && i + 1 < argc) {
            dynamic_linker = argv[++i];
        } else if (strcmp(a, "--entry") == 0 && i + 1 < argc) {
            entry_mode = LANG_LINK_ENTRY_SYMBOL;
            entry_symbol = argv[++i];
        } else {
            paths[npaths++] = argv[i];
        }
    }
    LangLinkInput *inputs = NULL;
    uint8_t **bufs = NULL;
    if (load_objects(paths, npaths, &inputs, &bufs) != 0) {
        free(needed);
        free(paths);
        return 1;
    }
    LangLinkOptions opts;
    lang_link_options_init(&opts);
    opts.output_kind = kind;
    opts.entry_mode = entry_mode;
    opts.entry_symbol = entry_symbol;
    opts.needed_libraries = nneeded > 0 ? needed : NULL;
    opts.needed_library_count = (size_t)nneeded;
    opts.dynamic_linker = dynamic_linker;
    uint8_t *buf = NULL;
    size_t len = 0u;
    int rc = lang_link_objects(inputs, (size_t)npaths, &opts, &buf, &len);
    int fail = 0;
    if (rc != LANG_LINK_OK) {
        fprintf(stderr, "harness: lang_link_objects failed: %d (%s)\n", rc,
                lang_link_error_name(rc));
        fail = 1;
    } else {
        unsigned mode = lang_link_default_file_mode(kind);
        if (lang_link_write_file_atomic(out_path, buf, len, mode) != 0) {
            fprintf(stderr, "harness: atomic write failed: %s\n",
                    strerror(errno));
            fail = 1;
        }
        lang_link_free(buf);
    }
    free_objects(inputs, bufs, npaths);
    free(needed);
    free(paths);
    return fail;
}

static void json_diag_sink(void *user_data, const LangLinkDiagnostic *diag) {
    FILE *out = (FILE *)user_data;
    lang_link_render_diagnostic(out, diag, 1);
}

static int cmd_diag(int kind, unsigned options, unsigned link_flags,
                    int entry_mode, const char *entry_symbol, char **paths,
                    int count) {
    LangLinkInput *inputs = NULL;
    uint8_t **bufs = NULL;
    if (load_objects(paths, count, &inputs, &bufs) != 0) {
        return 2;
    }
    LangLinkOptions opts;
    lang_link_options_init(&opts);
    opts.output_kind = kind;
    opts.options = options;
    opts.link_flags = link_flags;
    opts.entry_mode = entry_mode;
    opts.entry_symbol = entry_symbol;
    opts.on_diagnostic = json_diag_sink;
    opts.diag_user_data = stdout;
    uint8_t *buf = NULL;
    size_t len = 0u;
    int rc = lang_link_objects(inputs, (size_t)count, &opts, &buf, &len);
    printf("result %d\n", rc);
    if (rc == LANG_LINK_OK) {
        lang_link_free(buf);
    }
    free_objects(inputs, bufs, count);
    return 0;
}

typedef struct {
    int count;
    int last_code;
    int last_severity;
    char last_message[256];
    char last_object[256];
} CaptureDiag;

static void capture_diag(void *user_data, const LangLinkDiagnostic *diag) {
    CaptureDiag *cap = (CaptureDiag *)user_data;
    cap->count++;
    cap->last_code = diag->code;
    cap->last_severity = diag->severity;
    if (diag->message != NULL) {
        (void)snprintf(cap->last_message, sizeof cap->last_message, "%s",
                       diag->message);
    }
    if (diag->object_name != NULL) {
        (void)snprintf(cap->last_object, sizeof cap->last_object, "%s",
                       diag->object_name);
    }
}

static int selftest_fail(const char *msg) {
    fprintf(stderr, "selftest FAIL: %s\n", msg);
    return 1;
}

static int cmd_selftest(const char *tmpdir) {
    LangLinkOptions opts;
    memset(&opts, 0xA5, sizeof opts);
    lang_link_options_init(&opts);
    LangLinkOptions zero;
    memset(&zero, 0, sizeof zero);
    if (memcmp(&opts, &zero, sizeof opts) != 0) {
        return selftest_fail("lang_link_options_init did not zero options");
    }
    if (lang_link_default_file_mode(LANG_LINK_OUTPUT_EXECUTABLE) != 0755u ||
        lang_link_default_file_mode(LANG_LINK_OUTPUT_RELOCATABLE) != 0644u) {
        return selftest_fail("default file modes are wrong");
    }
    static const int codes[] = {
        LANG_LINK_OK,          LANG_LINK_ERR_INVALID,
        LANG_LINK_ERR_NOMEM,   LANG_LINK_ERR_TOO_LARGE,
        LANG_LINK_ERR_BAD_ELF, LANG_LINK_ERR_UNSUPPORTED,
        LANG_LINK_ERR_UNDEFINED, LANG_LINK_ERR_DUPLICATE,
        LANG_LINK_ERR_RELOC,   LANG_LINK_ERR_RANGE,
        LANG_LINK_ERR_IO,      LANG_LINK_ERR_UNAVAILABLE,
    };
    for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        const char *name = lang_link_error_name(codes[i]);
        const char *msg = lang_link_error_message(codes[i]);
        if (name == NULL || name[0] == '\0' || msg == NULL || msg[0] == '\0') {
            return selftest_fail("error name/message is empty");
        }
    }

    char path[1024];
    (void)snprintf(path, sizeof path, "%s/atomic.bin", tmpdir);
    static const uint8_t payload[] = { 'a', 'b', 'c', '\n' };
    if (lang_link_write_file_atomic(path, payload, sizeof payload, 0755u) !=
        0) {
        return selftest_fail("atomic write failed");
    }
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size != (off_t)sizeof payload ||
        (st.st_mode & 0777) != 0755) {
        return selftest_fail("atomic write metadata wrong");
    }
    uint8_t *buf = NULL;
    size_t len = 0u;
    if (read_file(path, &buf, &len) != 0 || len != sizeof payload ||
        memcmp(buf, payload, sizeof payload) != 0) {
        free(buf);
        return selftest_fail("atomic write content wrong");
    }
    free(buf);
    static const uint8_t replacement[] = { 0x00u, 0xffu };
    if (lang_link_write_file_atomic(path, replacement, sizeof replacement,
                                    0644u) != 0) {
        return selftest_fail("atomic replace failed");
    }
    if (stat(path, &st) != 0 || st.st_size != (off_t)sizeof replacement ||
        (st.st_mode & 0777) != 0644) {
        return selftest_fail("atomic replace metadata wrong");
    }
    if (lang_link_write_file_atomic(path, NULL, 0u, 0600u) != 0 ||
        stat(path, &st) != 0 || st.st_size != 0) {
        return selftest_fail("zero-length atomic write failed");
    }
    char badpath[1024];
    (void)snprintf(badpath, sizeof badpath, "%s/no-such-dir/out", tmpdir);
    errno = 0;
    if (lang_link_write_file_atomic(badpath, payload, sizeof payload,
                                    0644u) == 0) {
        return selftest_fail("atomic write into missing dir succeeded");
    }
    errno = 0;
    if (lang_link_write_file_atomic(NULL, payload, sizeof payload, 0644u) ==
            0 ||
        errno != EINVAL) {
        return selftest_fail("atomic write with NULL path did not fail");
    }
    errno = 0;
    if (lang_link_write_file_atomic(path, NULL, 1u, 0644u) == 0 ||
        errno != EINVAL) {
        return selftest_fail("atomic write with NULL data did not fail");
    }
    lang_link_free(NULL);

    CaptureDiag cap;
    memset(&cap, 0, sizeof cap);
    LangLinkOptions diag_opts;
    lang_link_options_init(&diag_opts);
    diag_opts.on_diagnostic = capture_diag;
    diag_opts.diag_user_data = &cap;
    buf = NULL;
    len = 0u;
    int rc = lang_link_objects(NULL, 0u, &diag_opts, &buf, &len);
    if (rc != LANG_LINK_ERR_INVALID || buf != NULL || len != 0u ||
        cap.count < 1 || cap.last_code != LANG_LINK_ERR_INVALID ||
        cap.last_severity != LANG_LINK_DIAG_ERROR) {
        return selftest_fail("invalid-objects diagnostics wrong");
    }
    LangLinkInput bad_input;
    memset(&bad_input, 0, sizeof bad_input);
    bad_input.name = "not-an-object";
    static const uint8_t junk[] = { 1u, 2u, 3u };
    bad_input.data = junk;
    bad_input.size = sizeof junk;
    rc = lang_link_objects(&bad_input, 1u, &diag_opts, &buf, &len);
    if (rc != LANG_LINK_ERR_BAD_ELF || buf != NULL || len != 0u ||
        cap.last_code != LANG_LINK_ERR_BAD_ELF ||
        strcmp(cap.last_object, "not-an-object") != 0 ||
        strstr(cap.last_message, "truncated ELF header") == NULL) {
        return selftest_fail("malformed object diagnostics wrong");
    }
    LangLinkOptions bad_opts;
    lang_link_options_init(&bad_opts);
    bad_opts.output_kind = 99;
    bad_opts.on_diagnostic = capture_diag;
    bad_opts.diag_user_data = &cap;
    rc = lang_link_objects(&bad_input, 1u, &bad_opts, &buf, &len);
    if (rc != LANG_LINK_ERR_INVALID ||
        cap.last_code != LANG_LINK_ERR_INVALID) {
        return selftest_fail("invalid option diagnostics wrong");
    }
    printf("selftest: OK\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "selftest") == 0) {
        return cmd_selftest(argv[2]);
    }
    if (argc >= 8 && strcmp(argv[1], "link-exe") == 0) {
        int entry_mode = 0;
        if (parse_entry_mode(argv[5], &entry_mode) != 0) {
            return 2;
        }
        const char *entry_symbol =
            strcmp(argv[6], "-") == 0 ? NULL : argv[6];
        unsigned options = (unsigned)strtoul(argv[3], NULL, 0);
        unsigned flags = (unsigned)strtoul(argv[4], NULL, 0);
        return cmd_link(argv[2], LANG_LINK_OUTPUT_EXECUTABLE, options, flags,
                        entry_mode, entry_symbol, &argv[7], argc - 7);
    }
    if (argc >= 8 && strcmp(argv[1], "link-pie") == 0) {
        int entry_mode = 0;
        if (parse_entry_mode(argv[5], &entry_mode) != 0) {
            return 2;
        }
        const char *entry_symbol =
            strcmp(argv[6], "-") == 0 ? NULL : argv[6];
        unsigned options = (unsigned)strtoul(argv[3], NULL, 0);
        unsigned flags = (unsigned)strtoul(argv[4], NULL, 0);
        return cmd_link(argv[2], LANG_LINK_OUTPUT_PIE, options, flags,
                        entry_mode, entry_symbol, &argv[7], argc - 7);
    }
    if (argc >= 3 && strcmp(argv[1], "link-shared") == 0) {
        return cmd_link_opts(argv[2], LANG_LINK_OUTPUT_SHARED, argc - 3,
                             &argv[3]);
    }
    if (argc >= 3 && strcmp(argv[1], "link-dynamic") == 0) {
        return cmd_link_opts(argv[2], LANG_LINK_OUTPUT_DYNAMIC, argc - 3,
                             &argv[3]);
    }
    if (argc >= 4 && strcmp(argv[1], "link-rel") == 0) {
        return cmd_link(argv[2], LANG_LINK_OUTPUT_RELOCATABLE, 0u, 0u,
                        LANG_LINK_ENTRY_AUTO, NULL, &argv[3], argc - 3);
    }
    if (argc >= 4 && strcmp(argv[1], "link-files-exe") == 0) {
        return cmd_link_files(argv[2], LANG_LINK_OUTPUT_EXECUTABLE, &argv[3],
                              argc - 3);
    }
    if (argc >= 4 && strcmp(argv[1], "link-files-rel") == 0) {
        return cmd_link_files(argv[2], LANG_LINK_OUTPUT_RELOCATABLE, &argv[3],
                              argc - 3);
    }
    if (argc >= 8 && strcmp(argv[1], "diag") == 0) {
        int kind = 0;
        if (parse_kind(argv[2], &kind) != 0) {
            return 2;
        }
        unsigned options = (unsigned)strtoul(argv[3], NULL, 0);
        unsigned flags = (unsigned)strtoul(argv[4], NULL, 0);
        int entry_mode = 0;
        if (parse_entry_mode(argv[5], &entry_mode) != 0) {
            return 2;
        }
        const char *entry_symbol =
            strcmp(argv[6], "-") == 0 ? NULL : argv[6];
        return cmd_diag(kind, options, flags, entry_mode, entry_symbol,
                        &argv[7], argc - 7);
    }
    fprintf(stderr,
            "usage: %s selftest <tmpdir> | link-exe <out> <opts> <flags> "
            "<mode> <sym|-> <obj>... | link-pie <out> <opts> <flags> "
            "<mode> <sym|-> <obj>... | "
            "link-shared <out> [--needed LIB]... <obj>... | "
            "link-dynamic <out> [--dynamic-linker PATH] [--needed LIB]... "
            "[--entry SYM] <obj>... | link-rel <out> <obj>... | "
            "link-files-exe|rel <out> <obj>... | diag "
            "<exe|rel|pie|shared|dynamic> <opts> "
            "<flags> <mode> <sym|-> <obj>...\n",
            argv[0]);
    return 2;
}
