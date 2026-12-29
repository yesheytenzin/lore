/*
 * dwarf_line.c — deterministic DWARF v4 .debug_line builder (x86-64).
 *
 * Self-contained: emits the complete `.debug_line` section image with
 * fixed little-endian DWARF32 framing, relative deterministic file/dir
 * tables, zero mtime/length fields and a minimal standard-opcode line
 * program. See dwarf_line.h for the public API and integration notes.
 */
#include "backend/dwarf_line.h"

#include <stdlib.h>
#include <string.h>

#define DWARF_LINE_VERSION 4u
#define DWARF_LINE_MIN_INST_LENGTH 1u
#define DWARF_LINE_MAX_OPS_PER_INST 1u
#define DWARF_LINE_DEFAULT_IS_STMT 1u
#define DWARF_LINE_LINE_BASE (-5)
#define DWARF_LINE_LINE_RANGE 14u
#define DWARF_LINE_OPCODE_BASE 13u
#define DWARF_LINE_ADDRESS_SIZE 8u

/* Standard opcodes used by the emitter. */
#define DW_LNS_copy 1u
#define DW_LNS_advance_pc 2u
#define DW_LNS_advance_line 3u
#define DW_LNS_set_file 4u
#define DW_LNS_set_column 5u

/* Extended opcodes used by the emitter. */
#define DW_LNE_end_sequence 1u
#define DW_LNE_set_address 2u

#define EV_ROW 0u
#define EV_END_SEQUENCE 1u

typedef struct {
    char *path; /* normalized/validated relative logical path */
    char *dir;  /* directory component, empty string for same dir */
    char *name; /* basename */
} DwarfLineFile;

typedef struct {
    uint64_t address;
    uint32_t file_id;
    uint32_t line;
    uint32_t column;
    uint8_t kind;
} DwarfLineEvent;

struct DwarfLineBuilder {
    uint32_t flags;
    DwarfLineFile *files;
    size_t file_count;
    size_t file_cap;
    DwarfLineEvent *events;
    size_t event_count;
    size_t event_cap;
    int in_sequence;
    uint64_t last_seq_addr;
};

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
    int err;
} ByteBuf;

static void bb_free(ByteBuf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    b->err = DWARF_LINE_OK;
}

static void bb_reserve(ByteBuf *b, size_t extra)
{
    if (b->err != DWARF_LINE_OK) {
        return;
    }
    if (extra > SIZE_MAX - b->len) {
        b->err = DWARF_LINE_ERR_TOO_LARGE;
        return;
    }
    size_t need = b->len + extra;
    if (need <= b->cap) {
        return;
    }
    size_t cap = b->cap != 0u ? b->cap : 256u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            cap = need;
            break;
        }
        cap *= 2u;
    }
    uint8_t *p = (uint8_t *)realloc(b->data, cap);
    if (p == NULL) {
        b->err = DWARF_LINE_ERR_NOMEM;
        return;
    }
    b->data = p;
    b->cap = cap;
}

static void bb_put(ByteBuf *b, const void *src, size_t len)
{
    if (len == 0u) {
        return;
    }
    bb_reserve(b, len);
    if (b->err != DWARF_LINE_OK) {
        return;
    }
    memcpy(b->data + b->len, src, len);
    b->len += len;
}

static void bb_put_u8(ByteBuf *b, uint8_t v)
{
    bb_put(b, &v, 1u);
}

static void bb_put_u16(ByteBuf *b, uint16_t v)
{
    uint8_t bytes[2];
    bytes[0] = (uint8_t)(v & 0xffu);
    bytes[1] = (uint8_t)((v >> 8) & 0xffu);
    bb_put(b, bytes, sizeof bytes);
}

static void bb_put_u32(ByteBuf *b, uint32_t v)
{
    uint8_t bytes[4];
    bytes[0] = (uint8_t)(v & 0xffu);
    bytes[1] = (uint8_t)((v >> 8) & 0xffu);
    bytes[2] = (uint8_t)((v >> 16) & 0xffu);
    bytes[3] = (uint8_t)((v >> 24) & 0xffu);
    bb_put(b, bytes, sizeof bytes);
}

static void bb_put_u64(ByteBuf *b, uint64_t v)
{
    uint8_t bytes[8];
    for (unsigned i = 0u; i < 8u; i++) {
        bytes[i] = (uint8_t)((v >> (8u * i)) & 0xffu);
    }
    bb_put(b, bytes, sizeof bytes);
}

static void bb_put_uleb128(ByteBuf *b, uint64_t v)
{
    uint64_t u = v;
    do {
        uint8_t byte = (uint8_t)(u & 0x7fu);
        u >>= 7;
        if (u != 0u) {
            byte = (uint8_t)(byte | 0x80u);
        }
        bb_put_u8(b, byte);
    } while (u != 0u);
}

static void bb_put_sleb128(ByteBuf *b, int64_t v)
{
    uint64_t u = (uint64_t)v;
    int neg = v < 0 ? 1 : 0;
    for (;;) {
        uint8_t byte = (uint8_t)(u & 0x7fu);
        u >>= 7;
        if (neg != 0) {
            u |= (~(uint64_t)0) << 57;
        }
        int last = ((u == 0u && (byte & 0x40u) == 0u) ||
                    (u == UINT64_MAX && (byte & 0x40u) != 0u));
        if (last != 0) {
            bb_put_u8(b, byte);
            return;
        }
        bb_put_u8(b, (uint8_t)(byte | 0x80u));
        if (b->err != DWARF_LINE_OK) {
            return;
        }
    }
}

static void bb_put_cstr(ByteBuf *b, const char *s)
{
    bb_put(b, s, strlen(s) + 1u);
}

static int is_ascii_alpha(unsigned char c)
{
    return (c >= (unsigned char)'A' && c <= (unsigned char)'Z') ||
           (c >= (unsigned char)'a' && c <= (unsigned char)'z');
}

static int path_is_absolute(const char *p)
{
    if (p[0] == '/' || p[0] == '\\') {
        return 1;
    }
    if (is_ascii_alpha((unsigned char)p[0]) != 0 && p[1] == ':') {
        return 1;
    }
    return 0;
}

static int utf8_valid(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    while (*p != 0u) {
        unsigned char c = *p;
        if (c < 0x80u) {
            p++;
            continue;
        }
        size_t need = 0u;
        unsigned char lo = 0x80u;
        unsigned char hi = 0xbfu;
        if (c >= 0xc2u && c <= 0xdfu) {
            need = 1u;
        } else if (c == 0xe0u) {
            need = 2u;
            lo = 0xa0u;
        } else if (c >= 0xe1u && c <= 0xecu) {
            need = 2u;
        } else if (c == 0xedu) {
            need = 2u;
            hi = 0x9fu;
        } else if (c >= 0xeeu && c <= 0xefu) {
            need = 2u;
        } else if (c == 0xf0u) {
            need = 3u;
            lo = 0x90u;
        } else if (c >= 0xf1u && c <= 0xf3u) {
            need = 3u;
        } else if (c == 0xf4u) {
            need = 3u;
            hi = 0x8fu;
        } else {
            return 0;
        }
        p++;
        for (size_t i = 0u; i < need; i++) {
            unsigned char d = *p;
            if (i == 0u) {
                if (d < lo || d > hi) {
                    return 0;
                }
            } else if (d < 0x80u || d > 0xbfu) {
                return 0;
            }
            p++;
        }
    }
    return 1;
}

int dwarf_line_normalize_path(const char *path, char *out, size_t out_cap)
{
    if (path == NULL || out == NULL || out_cap == 0u) {
        return DWARF_LINE_ERR_INVALID;
    }
    size_t len = strlen(path);
    if (len == 0u) {
        return DWARF_LINE_ERR_BAD_PATH;
    }
    if (path_is_absolute(path) != 0) {
        return DWARF_LINE_ERR_BAD_PATH;
    }
    if (utf8_valid(path) == 0) {
        return DWARF_LINE_ERR_BAD_PATH;
    }
    if (len > SIZE_MAX / sizeof(size_t) - 1u) {
        return DWARF_LINE_ERR_TOO_LARGE;
    }
    char *tmp = (char *)malloc(len + 1u);
    size_t *starts = (size_t *)malloc((len + 1u) * sizeof(size_t));
    size_t *lens = (size_t *)malloc((len + 1u) * sizeof(size_t));
    if (tmp == NULL || starts == NULL || lens == NULL) {
        free(tmp);
        free(starts);
        free(lens);
        return DWARF_LINE_ERR_NOMEM;
    }

    size_t count = 0u;
    size_t outlen = 0u;
    const char *p = path;
    while (*p != '\0') {
        while (*p == '/' || *p == '\\') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *start = p;
        while (*p != '\0' && *p != '/' && *p != '\\') {
            p++;
        }
        size_t clen = (size_t)(p - start);
        if (clen == 1u && start[0] == '.') {
            continue;
        }
        if (clen == 2u && start[0] == '.' && start[1] == '.') {
            if (count > 0u) {
                size_t top_start = starts[count - 1u];
                size_t top_len = lens[count - 1u];
                const char *top = tmp + top_start;
                int top_is_parent = (top_len == 2u && top[0] == '.' &&
                                     top[1] == '.') ? 1 : 0;
                if (top_is_parent == 0) {
                    count--;
                    outlen = count == 0u ? 0u : top_start - 1u;
                    continue;
                }
            }
        }
        if (count > 0u) {
            tmp[outlen++] = '/';
        }
        starts[count] = outlen;
        lens[count] = clen;
        memcpy(tmp + outlen, start, clen);
        outlen += clen;
        count++;
    }
    if (outlen == 0u) {
        free(tmp);
        free(starts);
        free(lens);
        return DWARF_LINE_ERR_BAD_PATH;
    }
    if (outlen >= out_cap) {
        free(tmp);
        free(starts);
        free(lens);
        return DWARF_LINE_ERR_TOO_LARGE;
    }
    memcpy(out, tmp, outlen);
    out[outlen] = '\0';
    free(tmp);
    free(starts);
    free(lens);
    return DWARF_LINE_OK;
}

static char *dup_n(const char *s, size_t n)
{
    char *copy = (char *)malloc(n + 1u);
    if (copy == NULL) {
        return NULL;
    }
    if (n != 0u) {
        memcpy(copy, s, n);
    }
    copy[n] = '\0';
    return copy;
}

int dwarf_line_builder_new(const DwarfLineOptions *options,
                           DwarfLineBuilder **out_builder)
{
    if (out_builder == NULL) {
        return DWARF_LINE_ERR_INVALID;
    }
    *out_builder = NULL;
    uint32_t flags = 0u;
    if (options != NULL) {
        flags = options->flags;
        if ((flags & ~DWARF_LINE_OPT_NORMALIZE_PATHS) != 0u) {
            return DWARF_LINE_ERR_INVALID;
        }
    }
    DwarfLineBuilder *b =
        (DwarfLineBuilder *)calloc(1u, sizeof(DwarfLineBuilder));
    if (b == NULL) {
        return DWARF_LINE_ERR_NOMEM;
    }
    b->flags = flags;
    *out_builder = b;
    return DWARF_LINE_OK;
}

void dwarf_line_builder_free(DwarfLineBuilder *builder)
{
    if (builder == NULL) {
        return;
    }
    for (size_t i = 0u; i < builder->file_count; i++) {
        free(builder->files[i].path);
        free(builder->files[i].dir);
        free(builder->files[i].name);
    }
    free(builder->files);
    free(builder->events);
    free(builder);
}

int dwarf_line_add_file(DwarfLineBuilder *builder, const char *path,
                        uint32_t *out_file)
{
    if (builder == NULL || path == NULL) {
        return DWARF_LINE_ERR_INVALID;
    }
    size_t len = strlen(path);
    if (len == 0u) {
        return DWARF_LINE_ERR_BAD_PATH;
    }

    char *stored = NULL;
    if ((builder->flags & DWARF_LINE_OPT_NORMALIZE_PATHS) != 0u) {
        stored = (char *)malloc(len + 1u);
        if (stored == NULL) {
            return DWARF_LINE_ERR_NOMEM;
        }
        int rc = dwarf_line_normalize_path(path, stored, len + 1u);
        if (rc != DWARF_LINE_OK) {
            free(stored);
            return rc;
        }
    } else {
        if (path_is_absolute(path) != 0 || path[len - 1u] == '/') {
            return DWARF_LINE_ERR_BAD_PATH;
        }
        stored = dup_n(path, len);
        if (stored == NULL) {
            return DWARF_LINE_ERR_NOMEM;
        }
    }

    for (size_t i = 0u; i < builder->file_count; i++) {
        if (strcmp(builder->files[i].path, stored) == 0) {
            free(stored);
            if (out_file != NULL) {
                *out_file = (uint32_t)(i + 1u);
            }
            return DWARF_LINE_OK;
        }
    }
    if (builder->file_count >= (size_t)UINT32_MAX) {
        free(stored);
        return DWARF_LINE_ERR_TOO_LARGE;
    }

    const char *slash = strrchr(stored, '/');
    size_t dir_len = 0u;
    const char *name_src = stored;
    if (slash != NULL) {
        dir_len = (size_t)(slash - stored);
        name_src = slash + 1;
    }
    char *dir = dup_n(stored, dir_len);
    char *name = dup_n(name_src, strlen(name_src));
    if (dir == NULL || name == NULL) {
        free(stored);
        free(dir);
        free(name);
        return DWARF_LINE_ERR_NOMEM;
    }

    if (builder->file_count == builder->file_cap) {
        size_t cap = builder->file_cap != 0u ? builder->file_cap * 2u : 8u;
        if (cap < builder->file_cap ||
            cap > SIZE_MAX / sizeof(DwarfLineFile)) {
            free(stored);
            free(dir);
            free(name);
            return DWARF_LINE_ERR_TOO_LARGE;
        }
        DwarfLineFile *p = (DwarfLineFile *)realloc(
            builder->files, cap * sizeof(DwarfLineFile));
        if (p == NULL) {
            free(stored);
            free(dir);
            free(name);
            return DWARF_LINE_ERR_NOMEM;
        }
        builder->files = p;
        builder->file_cap = cap;
    }
    size_t idx = builder->file_count;
    builder->files[idx].path = stored;
    builder->files[idx].dir = dir;
    builder->files[idx].name = name;
    builder->file_count++;
    if (out_file != NULL) {
        *out_file = (uint32_t)(idx + 1u);
    }
    return DWARF_LINE_OK;
}

static int event_append(DwarfLineBuilder *builder, DwarfLineEvent ev)
{
    if (builder->event_count == builder->event_cap) {
        size_t cap = builder->event_cap != 0u ? builder->event_cap * 2u : 16u;
        if (cap < builder->event_cap ||
            cap > SIZE_MAX / sizeof(DwarfLineEvent)) {
            return DWARF_LINE_ERR_TOO_LARGE;
        }
        DwarfLineEvent *p = (DwarfLineEvent *)realloc(
            builder->events, cap * sizeof(DwarfLineEvent));
        if (p == NULL) {
            return DWARF_LINE_ERR_NOMEM;
        }
        builder->events = p;
        builder->event_cap = cap;
    }
    builder->events[builder->event_count++] = ev;
    return DWARF_LINE_OK;
}

int dwarf_line_add_row(DwarfLineBuilder *builder, uint32_t file,
                       uint64_t address, uint32_t line, uint32_t column)
{
    if (builder == NULL) {
        return DWARF_LINE_ERR_INVALID;
    }
    if (file == 0u || (size_t)file > builder->file_count) {
        return DWARF_LINE_ERR_BAD_FILE;
    }
    if (builder->in_sequence != 0 && address < builder->last_seq_addr) {
        return DWARF_LINE_ERR_BAD_ADDRESS;
    }
    DwarfLineEvent ev;
    ev.address = address;
    ev.file_id = file;
    ev.line = line;
    ev.column = column;
    ev.kind = EV_ROW;
    int rc = event_append(builder, ev);
    if (rc != DWARF_LINE_OK) {
        return rc;
    }
    builder->in_sequence = 1;
    builder->last_seq_addr = address;
    return DWARF_LINE_OK;
}

int dwarf_line_end_sequence(DwarfLineBuilder *builder, uint64_t end_address)
{
    if (builder == NULL) {
        return DWARF_LINE_ERR_INVALID;
    }
    if (builder->in_sequence == 0) {
        return DWARF_LINE_ERR_INVALID;
    }
    if (end_address < builder->last_seq_addr) {
        return DWARF_LINE_ERR_BAD_ADDRESS;
    }
    DwarfLineEvent ev;
    ev.address = end_address;
    ev.file_id = 0u;
    ev.line = 0u;
    ev.column = 0u;
    ev.kind = EV_END_SEQUENCE;
    int rc = event_append(builder, ev);
    if (rc != DWARF_LINE_OK) {
        return rc;
    }
    builder->in_sequence = 0;
    return DWARF_LINE_OK;
}

static int cmp_file_order(const void *a, const void *b)
{
    const DwarfLineFile *const *fa = (const DwarfLineFile *const *)a;
    const DwarfLineFile *const *fb = (const DwarfLineFile *const *)b;
    return strcmp((*fa)->path, (*fb)->path);
}

static int cmp_cstr_ptr(const void *a, const void *b)
{
    const char *const *sa = (const char *const *)a;
    const char *const *sb = (const char *const *)b;
    return strcmp(*sa, *sb);
}

static uint32_t find_dir_index(char *const *dirs, size_t count,
                               const char *dir)
{
    size_t lo = 0u;
    size_t hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        int c = strcmp(dirs[mid], dir);
        if (c == 0) {
            return (uint32_t)(mid + 1u);
        }
        if (c < 0) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return 0u;
}

static void emit_set_address(ByteBuf *prog, uint64_t address)
{
    bb_put_u8(prog, 0u); /* extended opcode escape */
    bb_put_uleb128(prog, 1u + DWARF_LINE_ADDRESS_SIZE);
    bb_put_u8(prog, DW_LNE_set_address);
    bb_put_u64(prog, address);
}

static void emit_end_sequence(ByteBuf *prog)
{
    bb_put_u8(prog, 0u); /* extended opcode escape */
    bb_put_uleb128(prog, 1u);
    bb_put_u8(prog, DW_LNE_end_sequence);
}

int dwarf_line_unit_length(size_t header_len, size_t prog_len,
                           uint32_t *out_unit_length)
{
    /* unit_length counts version (2) + header_length (4) + bodies. */
    const size_t prefix = 6u;
    const size_t max32 = (size_t)UINT32_MAX;
    if (out_unit_length == NULL) {
        return DWARF_LINE_ERR_INVALID;
    }
    *out_unit_length = 0u;
    /* Explicitly reject values that would make the subtraction below
     * underflow (e.g. prog_len near UINT32_MAX). */
    if (header_len > max32 - prefix) {
        return DWARF_LINE_ERR_TOO_LARGE;
    }
    if (prog_len > max32 - prefix - header_len) {
        return DWARF_LINE_ERR_TOO_LARGE;
    }
    *out_unit_length = (uint32_t)(prefix + header_len + prog_len);
    return DWARF_LINE_OK;
}

int dwarf_line_build(const DwarfLineBuilder *builder, uint8_t **out_buf,
                     size_t *out_len)
{
    if (out_buf == NULL || out_len == NULL) {
        return DWARF_LINE_ERR_INVALID;
    }
    *out_buf = NULL;
    *out_len = 0u;
    if (builder == NULL) {
        return DWARF_LINE_ERR_INVALID;
    }

    int rc = DWARF_LINE_OK;
    const DwarfLineFile **order = NULL;
    uint32_t *file_map = NULL;
    char **dirs = NULL;
    size_t dir_count = 0u;
    ByteBuf header;
    ByteBuf prog;
    ByteBuf section;
    memset(&header, 0, sizeof header);
    memset(&prog, 0, sizeof prog);
    memset(&section, 0, sizeof section);

    size_t nfiles = builder->file_count;
    if (nfiles > 0u) {
        order = (const DwarfLineFile **)malloc(
            nfiles * sizeof(const DwarfLineFile *));
        file_map = (uint32_t *)calloc(nfiles + 1u, sizeof(uint32_t));
        dirs = (char **)malloc(nfiles * sizeof(char *));
        if (order == NULL || file_map == NULL || dirs == NULL) {
            rc = DWARF_LINE_ERR_NOMEM;
            goto cleanup;
        }
        for (size_t i = 0u; i < nfiles; i++) {
            order[i] = &builder->files[i];
        }
        qsort(order, nfiles, sizeof(const DwarfLineFile *), cmp_file_order);
        for (size_t pos = 0u; pos < nfiles; pos++) {
            size_t internal = (size_t)(order[pos] - builder->files);
            file_map[internal + 1u] = (uint32_t)(pos + 1u);
        }
        for (size_t pos = 0u; pos < nfiles; pos++) {
            if (order[pos]->dir[0] != '\0') {
                dirs[dir_count++] = order[pos]->dir;
            }
        }
        if (dir_count > 1u) {
            qsort(dirs, dir_count, sizeof(char *), cmp_cstr_ptr);
            size_t unique = 1u;
            for (size_t i = 1u; i < dir_count; i++) {
                if (strcmp(dirs[i], dirs[unique - 1u]) != 0) {
                    dirs[unique++] = dirs[i];
                }
            }
            dir_count = unique;
        }
    }

    /* Header body: fixed DWARF v4 parameters, dirs, files. */
    bb_put_u8(&header, (uint8_t)DWARF_LINE_MIN_INST_LENGTH);
    bb_put_u8(&header, (uint8_t)DWARF_LINE_MAX_OPS_PER_INST);
    bb_put_u8(&header, (uint8_t)DWARF_LINE_DEFAULT_IS_STMT);
    bb_put_u8(&header, (uint8_t)(int8_t)DWARF_LINE_LINE_BASE);
    bb_put_u8(&header, (uint8_t)DWARF_LINE_LINE_RANGE);
    bb_put_u8(&header, (uint8_t)DWARF_LINE_OPCODE_BASE);
    static const uint8_t std_opcode_lengths[DWARF_LINE_OPCODE_BASE - 1u] = {
        0u, 1u, 1u, 1u, 1u, 0u, 0u, 0u, 1u, 0u, 0u, 1u
    };
    bb_put(&header, std_opcode_lengths, sizeof std_opcode_lengths);
    for (size_t i = 0u; i < dir_count; i++) {
        bb_put_cstr(&header, dirs[i]);
    }
    bb_put_u8(&header, 0u); /* end of include_directories */
    for (size_t pos = 0u; pos < nfiles; pos++) {
        const DwarfLineFile *f = order[pos];
        uint32_t dir_idx =
            f->dir[0] == '\0' ? 0u : find_dir_index(dirs, dir_count, f->dir);
        if (f->dir[0] != '\0' && dir_idx == 0u) {
            rc = DWARF_LINE_ERR_INVALID;
            goto cleanup;
        }
        bb_put_cstr(&header, f->name);
        bb_put_uleb128(&header, dir_idx);
        bb_put_uleb128(&header, 0u); /* mtime: deterministic, no timestamp */
        bb_put_uleb128(&header, 0u); /* file length: unknown */
    }
    bb_put_u8(&header, 0u); /* end of file_names */
    if (header.err != DWARF_LINE_OK) {
        rc = header.err;
        goto cleanup;
    }

    /* Line number program. */
    int seq_active = 0;
    uint64_t cur_addr = 0u;
    uint32_t cur_file = 1u;
    uint32_t cur_line = 1u;
    uint32_t cur_col = 0u;
    for (size_t i = 0u; i < builder->event_count; i++) {
        const DwarfLineEvent *ev = &builder->events[i];
        if (ev->kind == EV_ROW) {
            if (seq_active == 0) {
                emit_set_address(&prog, ev->address);
                cur_addr = ev->address;
                cur_file = 1u;
                cur_line = 1u;
                cur_col = 0u;
                seq_active = 1;
            } else if (ev->address > cur_addr) {
                bb_put_u8(&prog, DW_LNS_advance_pc);
                bb_put_uleb128(&prog, ev->address - cur_addr);
                cur_addr = ev->address;
            }
            uint32_t dwarf_file = file_map[ev->file_id];
            if (dwarf_file != cur_file) {
                bb_put_u8(&prog, DW_LNS_set_file);
                bb_put_uleb128(&prog, dwarf_file);
                cur_file = dwarf_file;
            }
            if (ev->line != cur_line) {
                int64_t delta =
                    (int64_t)ev->line - (int64_t)cur_line;
                bb_put_u8(&prog, DW_LNS_advance_line);
                bb_put_sleb128(&prog, delta);
                cur_line = ev->line;
            }
            if (ev->column != cur_col) {
                bb_put_u8(&prog, DW_LNS_set_column);
                bb_put_uleb128(&prog, ev->column);
                cur_col = ev->column;
            }
            bb_put_u8(&prog, DW_LNS_copy);
        } else {
            if (ev->address > cur_addr) {
                bb_put_u8(&prog, DW_LNS_advance_pc);
                bb_put_uleb128(&prog, ev->address - cur_addr);
                cur_addr = ev->address;
            }
            emit_end_sequence(&prog);
            seq_active = 0;
        }
    }
    if (builder->in_sequence != 0) {
        if (builder->last_seq_addr == UINT64_MAX) {
            rc = DWARF_LINE_ERR_TOO_LARGE;
            goto cleanup;
        }
        uint64_t end_addr = builder->last_seq_addr + 1u;
        if (end_addr > cur_addr) {
            bb_put_u8(&prog, DW_LNS_advance_pc);
            bb_put_uleb128(&prog, end_addr - cur_addr);
            cur_addr = end_addr;
        }
        emit_end_sequence(&prog);
        seq_active = 0;
    }
    (void)seq_active;
    if (prog.err != DWARF_LINE_OK) {
        rc = prog.err;
        goto cleanup;
    }

    uint32_t unit_len = 0u;
    rc = dwarf_line_unit_length(header.len, prog.len, &unit_len);
    if (rc != DWARF_LINE_OK) {
        goto cleanup;
    }
    bb_put_u32(&section, unit_len);
    bb_put_u16(&section, (uint16_t)DWARF_LINE_VERSION);
    bb_put_u32(&section, (uint32_t)header.len);
    bb_put(&section, header.data, header.len);
    bb_put(&section, prog.data, prog.len);
    if (section.err != DWARF_LINE_OK) {
        rc = section.err;
        goto cleanup;
    }
    *out_buf = section.data;
    *out_len = section.len;
    section.data = NULL;
    section.len = 0u;
    section.cap = 0u;
    rc = DWARF_LINE_OK;

cleanup:
    free(order);
    free(file_map);
    free(dirs);
    bb_free(&header);
    bb_free(&prog);
    bb_free(&section);
    return rc;
}

void dwarf_line_free_buffer(uint8_t *buf)
{
    free(buf);
}
