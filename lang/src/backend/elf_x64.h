/*
 * elf_x64.h — in-process freestanding ELF64 x86-64 executable emitter.
 *
 * Emits small, deterministic Linux x86-64 ET_EXEC binaries with no libc,
 * no CRT, no interpreter and no relocations.  Programs are described as a
 * list of raw-syscall operations (write to an fd, exit with a status) over
 * read-only or writable data blobs.
 *
 * All emitters return 0 (ELF_X64_OK) on success and a negative
 * ElfX64Error on failure.  On success *out_buf is a malloc'd buffer owned
 * by the caller and released with elf_x64_free(); *out_len is its size.
 */
#ifndef LANG_BACKEND_ELF_X64_H
#define LANG_BACKEND_ELF_X64_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ELF_X64_OK = 0,
    ELF_X64_ERR_INVALID = -1,  /* NULL pointer / malformed description */
    ELF_X64_ERR_NOMEM = -2,    /* allocation failure */
    ELF_X64_ERR_BAD_OP = -3,   /* unknown op kind */
    ELF_X64_ERR_BAD_BLOB = -4, /* op references a missing blob */
    ELF_X64_ERR_BAD_RANGE = -5,/* op offset/length outside blob */
    ELF_X64_ERR_TOO_LARGE = -6 /* program does not fit fixed ELF limits */
} ElfX64Error;

typedef enum {
    ELF_X64_OP_WRITE = 1, /* syscall 1 (write) to fd from blob slice */
    ELF_X64_OP_EXIT = 2   /* syscall 60 (exit) with exit_code */
} ElfX64OpKind;

/* A contiguous byte blob; concatenated in order into the data area.
 * The emitter does not take ownership of the pointer. */
typedef struct {
    const uint8_t *data;
    size_t len;
} ElfX64Blob;

/* One syscall-level operation.  For WRITE: fd, blob, offset, length.
 * For EXIT: exit_code (other fields ignored). */
typedef struct {
    int kind;
    uint32_t fd;
    uint32_t blob;
    size_t offset;
    size_t length;
    int exit_code;
} ElfX64Op;

/* A complete freestanding program.
 *
 * Blobs are laid out consecutively in the data area.  If data_writable is
 * nonzero, data is placed in a second page-aligned R+W PT_LOAD segment;
 * otherwise it is appended to the single R+X segment (read-only, tiny).
 * If the last op is not EXIT, an implicit exit(0) is appended.
 */
typedef struct {
    const ElfX64Blob *blobs;
    size_t blob_count;
    const ElfX64Op *ops;
    size_t op_count;
    int data_writable;
} ElfX64Program;

/* Build a hello-world executable that writes `message` (NUL-terminated,
 * may be empty) to fd 1 and exits 0. */
int elf_x64_build_hello(const char *message, uint8_t **out_buf, size_t *out_len);

/* Emit an executable for an arbitrary syscall-op program description. */
int elf_x64_emit_executable(const ElfX64Program *prog, uint8_t **out_buf,
                            size_t *out_len);

/* Free a buffer returned by the emitters.  Accepts NULL. */
void elf_x64_free(uint8_t *buf);

/* Fixed virtual base address of the emitted image. */
#define ELF_X64_BASE_VADDR 0x400000u

#ifdef __cplusplus
}
#endif

#endif /* LANG_BACKEND_ELF_X64_H */
