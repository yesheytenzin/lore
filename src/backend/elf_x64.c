/*
 * elf_x64.c — in-process freestanding ELF64 x86-64 executable emitter.
 *
 * Layout (single R+X segment, default):
 *   file 0x0000: ELF header (64 bytes)
 *   file 0x0040: 1 program header (56 bytes)
 *   code_off   : machine code, entry at ELF_X64_BASE_VADDR + code_off
 *   data_off   : read-only blob bytes (code_off + code_len)
 *
 * Layout (data_writable != 0 and data present):
 *   same header with 2 program headers (64 + 112 bytes), R+X segment covers
 *   headers + code, R+W segment starts at page-aligned data_off.
 */
#include "backend/elf_x64.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define ELF_HEADER_SIZE 64u
#define ELF_PHDR_SIZE 56u
#define ELF_PAGE_SIZE 0x1000u
#define PT_LOAD 1u
#define PF_X 1u
#define PF_W 2u
#define PF_R 4u
#define ET_EXEC 2u
#define EM_X86_64 62u

/* x86-64 encodings used by the emitter. */
#define OP_MOV_EAX_IMM32_LEN 5u
#define OP_MOV_EDI_IMM32_LEN 5u
#define OP_LEA_RSI_RIP_LEN 7u
#define OP_MOV_EDX_IMM32_LEN 5u
#define OP_SYSCALL_LEN 2u
#define OP_XOR_EDI_EDI_LEN 2u

#define WRITE_OP_CODE_LEN \
    (OP_MOV_EAX_IMM32_LEN + OP_MOV_EDI_IMM32_LEN + OP_LEA_RSI_RIP_LEN + \
     OP_MOV_EDX_IMM32_LEN + OP_SYSCALL_LEN)

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} OutBuf;

static int buf_reserve(OutBuf *b, size_t need)
{
    if (need <= b->cap) {
        return ELF_X64_OK;
    }
    size_t cap = b->cap ? b->cap : 256u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            return ELF_X64_ERR_TOO_LARGE;
        }
        cap *= 2u;
    }
    uint8_t *p = (uint8_t *)realloc(b->data, cap);
    if (p == NULL) {
        return ELF_X64_ERR_NOMEM;
    }
    b->data = p;
    b->cap = cap;
    return ELF_X64_OK;
}

static int buf_put(OutBuf *b, const uint8_t *src, size_t len)
{
    if (len == 0) {
        return ELF_X64_OK;
    }
    if (len > SIZE_MAX - b->len) {
        return ELF_X64_ERR_TOO_LARGE;
    }
    int rc = buf_reserve(b, b->len + len);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    memcpy(b->data + b->len, src, len);
    b->len += len;
    return ELF_X64_OK;
}

static int buf_put_zero(OutBuf *b, size_t len)
{
    if (len == 0) {
        return ELF_X64_OK;
    }
    if (len > SIZE_MAX - b->len) {
        return ELF_X64_ERR_TOO_LARGE;
    }
    int rc = buf_reserve(b, b->len + len);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    memset(b->data + b->len, 0, len);
    b->len += len;
    return ELF_X64_OK;
}

static int buf_put_u8(OutBuf *b, uint8_t v)
{
    return buf_put(b, &v, 1u);
}

static int buf_put_u16(OutBuf *b, uint16_t v)
{
    uint8_t bytes[2];
    bytes[0] = (uint8_t)(v & 0xffu);
    bytes[1] = (uint8_t)((v >> 8) & 0xffu);
    return buf_put(b, bytes, sizeof bytes);
}

static int buf_put_u32(OutBuf *b, uint32_t v)
{
    uint8_t bytes[4];
    bytes[0] = (uint8_t)(v & 0xffu);
    bytes[1] = (uint8_t)((v >> 8) & 0xffu);
    bytes[2] = (uint8_t)((v >> 16) & 0xffu);
    bytes[3] = (uint8_t)((v >> 24) & 0xffu);
    return buf_put(b, bytes, sizeof bytes);
}

static int buf_put_u64(OutBuf *b, uint64_t v)
{
    uint8_t bytes[8];
    for (unsigned i = 0; i < 8u; i++) {
        bytes[i] = (uint8_t)((v >> (8u * i)) & 0xffu);
    }
    return buf_put(b, bytes, sizeof bytes);
}

static int emit_mov_eax_imm32(OutBuf *b, uint32_t imm)
{
    int rc = buf_put_u8(b, 0xb8u);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    return buf_put_u32(b, imm);
}

static int emit_mov_edi_imm32(OutBuf *b, uint32_t imm)
{
    int rc = buf_put_u8(b, 0xbfu);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    return buf_put_u32(b, imm);
}

static int emit_mov_edx_imm32(OutBuf *b, uint32_t imm)
{
    int rc = buf_put_u8(b, 0xbau);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    return buf_put_u32(b, imm);
}

static int emit_lea_rsi_rip(OutBuf *b, int32_t disp)
{
    static const uint8_t prefix[3] = { 0x48u, 0x8du, 0x35u };
    int rc = buf_put(b, prefix, sizeof prefix);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    return buf_put_u32(b, (uint32_t)disp);
}

static int emit_syscall(OutBuf *b)
{
    static const uint8_t bytes[2] = { 0x0fu, 0x05u };
    return buf_put(b, bytes, sizeof bytes);
}

static int emit_xor_edi_edi(OutBuf *b)
{
    static const uint8_t bytes[2] = { 0x31u, 0xffu };
    return buf_put(b, bytes, sizeof bytes);
}

static int validate_program(const ElfX64Program *prog, size_t *out_data_len)
{
    if (prog == NULL) {
        return ELF_X64_ERR_INVALID;
    }
    if (prog->blob_count > 0u && prog->blobs == NULL) {
        return ELF_X64_ERR_INVALID;
    }
    if (prog->op_count > 0u && prog->ops == NULL) {
        return ELF_X64_ERR_INVALID;
    }
    size_t data_len = 0;
    for (size_t i = 0; i < prog->blob_count; i++) {
        const ElfX64Blob *blob = &prog->blobs[i];
        if (blob->len > 0u && blob->data == NULL) {
            return ELF_X64_ERR_INVALID;
        }
        if (blob->len > SIZE_MAX - data_len) {
            return ELF_X64_ERR_TOO_LARGE;
        }
        data_len += blob->len;
    }
    for (size_t i = 0; i < prog->op_count; i++) {
        const ElfX64Op *op = &prog->ops[i];
        if (op->kind == ELF_X64_OP_EXIT) {
            continue;
        }
        if (op->kind != ELF_X64_OP_WRITE) {
            return ELF_X64_ERR_BAD_OP;
        }
        if ((size_t)op->blob >= prog->blob_count) {
            return ELF_X64_ERR_BAD_BLOB;
        }
        const ElfX64Blob *blob = &prog->blobs[op->blob];
        if (op->offset > blob->len || op->length > blob->len - op->offset) {
            return ELF_X64_ERR_BAD_RANGE;
        }
    }
    *out_data_len = data_len;
    return ELF_X64_OK;
}

static int exit_code_len(const ElfX64Op *op)
{
    return (op->exit_code == 0) ? (int)OP_XOR_EDI_EDI_LEN
                                : (int)OP_MOV_EDI_IMM32_LEN;
}

static size_t code_length(const ElfX64Program *prog)
{
    size_t len = 0;
    for (size_t i = 0; i < prog->op_count; i++) {
        const ElfX64Op *op = &prog->ops[i];
        if (op->kind == ELF_X64_OP_WRITE) {
            len += WRITE_OP_CODE_LEN;
        } else {
            len += OP_MOV_EAX_IMM32_LEN;
            len += (size_t)exit_code_len(op);
            len += OP_SYSCALL_LEN;
        }
    }
    int has_exit = 0;
    for (size_t i = 0; i < prog->op_count; i++) {
        if (prog->ops[i].kind == ELF_X64_OP_EXIT) {
            has_exit = 1;
        }
    }
    if (!has_exit) {
        /* Implicit exit(0): mov eax, 60; xor edi, edi; syscall. */
        len += OP_MOV_EAX_IMM32_LEN + OP_XOR_EDI_EDI_LEN + OP_SYSCALL_LEN;
    }
    return len;
}

static int emit_exit(OutBuf *b, int exit_code)
{
    int rc = emit_mov_eax_imm32(b, 60u);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    if (exit_code == 0) {
        rc = emit_xor_edi_edi(b);
    } else {
        rc = emit_mov_edi_imm32(b, (uint32_t)exit_code);
    }
    if (rc != ELF_X64_OK) {
        return rc;
    }
    return emit_syscall(b);
}

static int emit_program_code(OutBuf *code, const ElfX64Program *prog,
                             const size_t *blob_offsets, uint64_t code_vaddr,
                             uint64_t data_vaddr)
{
    for (size_t i = 0; i < prog->op_count; i++) {
        const ElfX64Op *op = &prog->ops[i];
        if (op->kind == ELF_X64_OP_EXIT) {
            int rc = emit_exit(code, op->exit_code);
            if (rc != ELF_X64_OK) {
                return rc;
            }
            continue;
        }
        /* syscall write(fd, data + blob_offset + offset, length) */
        int rc = emit_mov_eax_imm32(code, 1u);
        if (rc != ELF_X64_OK) {
            return rc;
        }
        rc = emit_mov_edi_imm32(code, op->fd);
        if (rc != ELF_X64_OK) {
            return rc;
        }
        uint64_t target = data_vaddr + (uint64_t)blob_offsets[op->blob] +
                          (uint64_t)op->offset;
        uint64_t next = code_vaddr + (uint64_t)code->len +
                        (uint64_t)OP_LEA_RSI_RIP_LEN;
        if (target > next) {
            uint64_t diff = target - next;
            if (diff > (uint64_t)INT32_MAX) {
                return ELF_X64_ERR_TOO_LARGE;
            }
            rc = emit_lea_rsi_rip(code, (int32_t)diff);
        } else {
            uint64_t diff = next - target;
            if (diff > (uint64_t)INT32_MAX + 1u) {
                return ELF_X64_ERR_TOO_LARGE;
            }
            rc = emit_lea_rsi_rip(code, (int32_t)(-(int64_t)diff));
        }
        if (rc != ELF_X64_OK) {
            return rc;
        }
        if (op->length > (uint64_t)UINT32_MAX) {
            return ELF_X64_ERR_TOO_LARGE;
        }
        rc = emit_mov_edx_imm32(code, (uint32_t)op->length);
        if (rc != ELF_X64_OK) {
            return rc;
        }
        rc = emit_syscall(code);
        if (rc != ELF_X64_OK) {
            return rc;
        }
    }
    int has_exit = 0;
    for (size_t i = 0; i < prog->op_count; i++) {
        if (prog->ops[i].kind == ELF_X64_OP_EXIT) {
            has_exit = 1;
        }
    }
    if (!has_exit) {
        return emit_exit(code, 0);
    }
    return ELF_X64_OK;
}

static int emit_ehdr(OutBuf *out, uint64_t entry, unsigned phnum)
{
    /* e_ident */
    static const uint8_t ident[16] = {
        0x7fu, 'E', 'L', 'F', 2u, 1u, 1u, 0u,
        0u,    0u,  0u,  0u,  0u, 0u, 0u, 0u
    };
    int rc = buf_put(out, ident, sizeof ident);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u16(out, (uint16_t)ET_EXEC);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u16(out, (uint16_t)EM_X86_64);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u32(out, 1u); /* e_version */
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u64(out, entry);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u64(out, (uint64_t)ELF_HEADER_SIZE); /* e_phoff */
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u64(out, 0u); /* e_shoff: no section table */
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u32(out, 0u); /* e_flags */
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u16(out, (uint16_t)ELF_HEADER_SIZE);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u16(out, (uint16_t)ELF_PHDR_SIZE);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u16(out, (uint16_t)phnum);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u16(out, 0u); /* e_shentsize */
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u16(out, 0u); /* e_shnum */
    if (rc != ELF_X64_OK) {
        return rc;
    }
    return buf_put_u16(out, 0u); /* e_shstrndx */
}

static int emit_phdr(OutBuf *out, uint32_t flags, uint64_t offset,
                     uint64_t vaddr, uint64_t filesz, uint64_t memsz)
{
    int rc = buf_put_u32(out, PT_LOAD);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u32(out, flags);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u64(out, offset);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u64(out, vaddr);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u64(out, vaddr); /* p_paddr */
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u64(out, filesz);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    rc = buf_put_u64(out, memsz);
    if (rc != ELF_X64_OK) {
        return rc;
    }
    return buf_put_u64(out, (uint64_t)ELF_PAGE_SIZE);
}

static size_t align_up(size_t value, size_t align)
{
    size_t rem = value % align;
    if (rem == 0u) {
        return value;
    }
    return value + (align - rem);
}

int elf_x64_emit_executable(const ElfX64Program *prog, uint8_t **out_buf,
                            size_t *out_len)
{
    if (out_buf != NULL) {
        *out_buf = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0u;
    }
    if (out_buf == NULL || out_len == NULL) {
        return ELF_X64_ERR_INVALID;
    }
    size_t data_len = 0;
    int rc = validate_program(prog, &data_len);
    if (rc != ELF_X64_OK) {
        return rc;
    }

    size_t code_len = code_length(prog);
    int has_data = data_len > 0u;
    int writable = has_data && prog->data_writable != 0;
    unsigned phnum = writable ? 2u : 1u;
    size_t header_size = ELF_HEADER_SIZE + (size_t)phnum * ELF_PHDR_SIZE;

    if (code_len > SIZE_MAX - header_size) {
        return ELF_X64_ERR_TOO_LARGE;
    }
    size_t code_off = header_size;
    size_t data_off = code_off + code_len;
    if (writable) {
        if (data_off > SIZE_MAX - ELF_PAGE_SIZE) {
            return ELF_X64_ERR_TOO_LARGE;
        }
        data_off = align_up(data_off, (size_t)ELF_PAGE_SIZE);
    }
    if (data_len > SIZE_MAX - data_off) {
        return ELF_X64_ERR_TOO_LARGE;
    }
    size_t total_len = data_off + data_len;
    if (data_off > (size_t)UINT64_MAX - (size_t)ELF_X64_BASE_VADDR) {
        return ELF_X64_ERR_TOO_LARGE;
    }

    uint64_t base = (uint64_t)ELF_X64_BASE_VADDR;
    uint64_t code_vaddr = base + (uint64_t)code_off;
    uint64_t data_vaddr = base + (uint64_t)data_off;

    size_t *blob_offsets = NULL;
    if (prog->blob_count > 0u) {
        blob_offsets = (size_t *)calloc(prog->blob_count, sizeof *blob_offsets);
        if (blob_offsets == NULL) {
            return ELF_X64_ERR_NOMEM;
        }
        size_t pos = 0;
        for (size_t i = 0; i < prog->blob_count; i++) {
            blob_offsets[i] = pos;
            pos += prog->blobs[i].len;
        }
    }

    OutBuf code = { NULL, 0u, 0u };
    rc = emit_program_code(&code, prog, blob_offsets, code_vaddr, data_vaddr);
    if (rc == ELF_X64_OK && code.len != code_len) {
        rc = ELF_X64_ERR_INVALID;
    }
    if (rc != ELF_X64_OK) {
        free(blob_offsets);
        free(code.data);
        return rc;
    }

    OutBuf out = { NULL, 0u, 0u };
    rc = emit_ehdr(&out, code_vaddr, phnum);
    if (rc == ELF_X64_OK) {
        uint64_t rx_filesz = writable
                                 ? (uint64_t)(code_off + code_len)
                                 : (uint64_t)total_len;
        rc = emit_phdr(&out, PF_R | PF_X, 0u, base, rx_filesz, rx_filesz);
    }
    if (rc == ELF_X64_OK && writable) {
        rc = emit_phdr(&out, PF_R | PF_W, (uint64_t)data_off, data_vaddr,
                       (uint64_t)data_len, (uint64_t)data_len);
    }
    if (rc == ELF_X64_OK && out.len != header_size) {
        rc = ELF_X64_ERR_INVALID;
    }
    if (rc == ELF_X64_OK) {
        rc = buf_put(&out, code.data, code.len);
    }
    if (rc == ELF_X64_OK && out.len < data_off) {
        rc = buf_put_zero(&out, data_off - out.len);
    }
    if (rc == ELF_X64_OK) {
        for (size_t i = 0; i < prog->blob_count; i++) {
            rc = buf_put(&out, prog->blobs[i].data, prog->blobs[i].len);
            if (rc != ELF_X64_OK) {
                break;
            }
        }
    }
    free(blob_offsets);
    free(code.data);
    if (rc != ELF_X64_OK) {
        free(out.data);
        return rc;
    }
    if (out.len != total_len) {
        free(out.data);
        return ELF_X64_ERR_INVALID;
    }
    *out_buf = out.data;
    *out_len = out.len;
    return ELF_X64_OK;
}

int elf_x64_build_hello(const char *message, uint8_t **out_buf, size_t *out_len)
{
    if (out_buf != NULL) {
        *out_buf = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0u;
    }
    if (message == NULL || out_buf == NULL || out_len == NULL) {
        return ELF_X64_ERR_INVALID;
    }
    size_t msg_len = strlen(message);
    ElfX64Blob blob;
    blob.data = (const uint8_t *)message;
    blob.len = msg_len;
    ElfX64Op op;
    memset(&op, 0, sizeof op);
    op.kind = ELF_X64_OP_WRITE;
    op.fd = 1u;
    op.blob = 0u;
    op.offset = 0u;
    op.length = msg_len;
    ElfX64Program prog;
    prog.blobs = &blob;
    prog.blob_count = 1u;
    prog.ops = &op;
    prog.op_count = 1u;
    prog.data_writable = 0;
    return elf_x64_emit_executable(&prog, out_buf, out_len);
}

void elf_x64_free(uint8_t *buf)
{
    free(buf);
}
