/*
 * elf_exec.c — deterministic ELF64 x86-64 executable emitter and built-in
 * static linker.
 *
 * See backend/elf_exec.h for the public contract.  This file deliberately
 * depends only on the C standard library and emits every byte itself; there
 * is no host tool invocation and no timestamp/build-id/random data.
 */
#include "backend/elf_exec.h"

#include "backend/size_pass.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* Optional deterministic .eh_frame_hdr builder (dwarf_info.c).  Weak so the
 * standalone linker harness can link without dwarf_info.c. */
extern int dwarf_eh_frame_hdr_build(const uint8_t *eh_frame,
                                    size_t eh_frame_len,
                                    uint64_t eh_frame_vaddr,
                                    uint64_t hdr_vaddr,
                                    uint8_t **out_buf,
                                    size_t *out_len) __attribute__((weak));

static int apply_dbg_pcrel(uint8_t *buf, size_t len,
                           const ElfExecDbgPcrel *fix, size_t count,
                           int dg, uint64_t section_vaddr,
                           const ElfLinkOptions *opts);

#define ELF_HDR_SIZE 64u
#define ELF_PHDR_SIZE 56u
#define ELF_SHDR_SIZE 64u
#define ELF_SYM_SIZE 24u
#define ELF_RELA_SIZE 24u
#define ELF_REL_SIZE 16u
#define ELF_PAGE_SIZE 0x1000u

#define ET_REL 1u
#define ET_EXEC 2u
#define ET_DYN 3u
#define EM_X86_64 62u
#define EM_AARCH64 183u
#define EM_RISCV 243u

#define PT_LOAD 1u
#define PT_DYNAMIC 2u
#define PT_INTERP 3u
#define PT_GNU_STACK 0x6474e551u
#define PT_PHDR 6u
#define ELF_DEFAULT_DYNAMIC_LINKER "/lib64/ld-linux-x86-64.so.2"
#define ELF_DEFAULT_DYNAMIC_LINKER_AARCH64 "/lib/ld-linux-aarch64.so.1"
#define ELF_DEFAULT_DYNAMIC_LINKER_RISCV64 "/lib/ld-linux-riscv64-lp64d.so.1"
#define PF_X 1u
#define PF_W 2u
#define PF_R 4u

#define SHT_NULL 0u
#define SHT_PROGBITS 1u
#define SHT_SYMTAB 2u
#define SHT_STRTAB 3u
#define SHT_RELA 4u
#define SHT_HASH 5u
#define SHT_DYNAMIC 6u
#define SHT_NOBITS 8u
#define SHT_REL 9u
#define SHT_DYNSYM 11u
#define SHT_INIT_ARRAY 14u
#define SHT_FINI_ARRAY 15u
#define SHT_GNU_HASH 0x6ffffff6u
#define SHT_GNU_VERDEF 0x6ffffffdu
#define SHT_GNU_VERNEED 0x6ffffffeu
#define SHT_GNU_VERSYM 0x6fffffffu
#define PT_TLS 7u
#define SHF_TLS 0x400u

/* Dynamic section tags used by shared-object output. */
#define DT_NULL 0u
#define DT_NEEDED 1u
#define DT_PLTRELSZ 2u
#define DT_PLTGOT 3u
#define DT_HASH 4u
#define DT_GNU_HASH 0x6ffffef5u
#define DT_VERSYM 0x6ffffff0u
#define DT_VERDEF 0x6ffffffcu
#define DT_VERDEFNUM 0x6ffffffdu
#define DT_VERNEED 0x6ffffffeu
#define DT_VERNEEDNUM 0x6fffffffu
#define DT_STRTAB 5u
#define DT_SYMTAB 6u
#define DT_RELA 7u
#define DT_RELASZ 8u
#define DT_RELAENT 9u
#define DT_STRSZ 10u
#define DT_SYMENT 11u
#define DT_SONAME 14u
#define DT_RPATH 15u
#define DT_PLTREL 20u
#define DT_JMPREL 23u
#define DT_BIND_NOW 24u
#define DT_INIT_ARRAY 25u
#define DT_FINI_ARRAY 26u
#define DT_INIT_ARRAYSZ 27u
#define DT_FINI_ARRAYSZ 28u
#define DT_RUNPATH 29u
#define DT_FLAGS 30u
#define DT_RELACOUNT 0x6ffffff9u
#define DT_FLAGS_1 0x6ffffffbu
#define DF_BIND_NOW 0x8u
#define DF_STATIC_TLS 0x10u
#define DF_1_NOW 0x1u
#define DF_1_PIE 0x08000000u
#define VER_FLG_BASE 0x1u
#define VER_FLG_WEAK 0x2u
#define VERSYM_HIDDEN 0x8000u

#define SHF_WRITE 0x1u
#define SHF_ALLOC 0x2u
#define SHF_EXECINSTR 0x4u
#define SHF_INFO_LINK 0x40u

#define SHN_UNDEF 0u
#define SHN_ABS 0xfff1u
#define SHN_COMMON 0xfff2u
#define SHN_XINDEX 0xffffu

#define STB_LOCAL 0u
#define STB_GLOBAL 1u
#define STB_WEAK 2u
#define STB_GNU_UNIQUE 10u

#define STT_NOTYPE 0u
#define STT_OBJECT 1u
#define STT_FUNC 2u
#define STT_SECTION 3u
#define STT_TLS 6u
#define STT_GNU_IFUNC 10u

/* x86-64 relocation types understood by the static linker. */
#define R_X86_64_NONE 0u
#define R_X86_64_64 1u
#define R_X86_64_PC32 2u
#define R_X86_64_PLT32 4u
#define R_X86_64_GOTPCREL 9u
#define R_X86_64_DTPMOD64 16u
#define R_X86_64_DTPOFF64 17u
#define R_X86_64_TPOFF64 18u
#define R_X86_64_TLSGD 19u
#define R_X86_64_TLSLD 20u
#define R_X86_64_DTPOFF32 21u
#define R_X86_64_GOTTPOFF 22u
#define R_X86_64_TPOFF32 23u
#define R_X86_64_GOTPC32_TLSDESC 34u
#define R_X86_64_TLSDESC_CALL 35u
#define R_X86_64_TLSDESC 36u
#define R_X86_64_32 10u
#define R_X86_64_GLOB_DAT 6u
#define R_X86_64_JUMP_SLOT 7u
#define R_X86_64_RELATIVE 8u
#define R_X86_64_32S 11u
#define R_X86_64_PC64 24u
#define R_X86_64_GOTPCRELX 41u
#define R_X86_64_REX_GOTPCRELX 42u

/* AArch64 relocation types understood by the static linker. */
#define R_AARCH64_NONE 0u
#define R_AARCH64_ABS64 257u
#define R_AARCH64_ABS32 258u
#define R_AARCH64_ABS16 259u
#define R_AARCH64_PREL64 260u
#define R_AARCH64_PREL32 261u
#define R_AARCH64_PREL16 262u
#define R_AARCH64_MOVW_UABS_G0 263u
#define R_AARCH64_MOVW_UABS_G0_NC 264u
#define R_AARCH64_MOVW_UABS_G1 265u
#define R_AARCH64_MOVW_UABS_G1_NC 266u
#define R_AARCH64_MOVW_UABS_G2 267u
#define R_AARCH64_MOVW_UABS_G2_NC 268u
#define R_AARCH64_MOVW_UABS_G3 269u
#define R_AARCH64_MOVW_SABS_G0 270u
#define R_AARCH64_MOVW_SABS_G1 271u
#define R_AARCH64_MOVW_SABS_G2 272u
#define R_AARCH64_LD_PREL_LO19 273u
#define R_AARCH64_ADR_PREL_LO21 274u
#define R_AARCH64_ADR_PREL_PG_HI21 275u
#define R_AARCH64_ADR_PREL_PG_HI21_NC 276u
#define R_AARCH64_ADD_ABS_LO12_NC 277u
#define R_AARCH64_LDST8_ABS_LO12_NC 278u
#define R_AARCH64_TSTBR14 279u
#define R_AARCH64_CONDBR19 280u
#define R_AARCH64_JUMP26 282u
#define R_AARCH64_CALL26 283u
#define R_AARCH64_LDST16_ABS_LO12_NC 284u
#define R_AARCH64_LDST32_ABS_LO12_NC 285u
#define R_AARCH64_LDST64_ABS_LO12_NC 286u
#define R_AARCH64_LDST128_ABS_LO12_NC 299u
#define R_AARCH64_TLSGD_ADR_PREL21 512u
#define R_AARCH64_TLSGD_ADR_PAGE21 513u
#define R_AARCH64_TLSGD_ADD_LO12_NC 514u
#define R_AARCH64_TLSLD_ADR_PREL21 517u
#define R_AARCH64_TLSLD_ADR_PAGE21 518u
#define R_AARCH64_TLSLD_ADD_LO12_NC 519u
#define R_AARCH64_TLSLD_LD_PREL19 522u
#define R_AARCH64_TLSLD_ADD_DTPREL_HI12 528u
#define R_AARCH64_TLSLD_ADD_DTPREL_LO12 529u
#define R_AARCH64_TLSLD_ADD_DTPREL_LO12_NC 530u
#define R_AARCH64_TLSLD_LDST8_DTPREL_LO12 531u
#define R_AARCH64_TLSLD_LDST8_DTPREL_LO12_NC 532u
#define R_AARCH64_TLSLD_LDST16_DTPREL_LO12 533u
#define R_AARCH64_TLSLD_LDST16_DTPREL_LO12_NC 534u
#define R_AARCH64_TLSLD_LDST32_DTPREL_LO12 535u
#define R_AARCH64_TLSLD_LDST32_DTPREL_LO12_NC 536u
#define R_AARCH64_TLSLD_LDST64_DTPREL_LO12 537u
#define R_AARCH64_TLSLD_LDST64_DTPREL_LO12_NC 538u
#define R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21 541u
#define R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC 542u
#define R_AARCH64_TLSIE_LD_GOTTPREL_PREL19 543u
#define R_AARCH64_TLSLE_MOVW_TPREL_G2 544u
#define R_AARCH64_TLSLE_MOVW_TPREL_G1 545u
#define R_AARCH64_TLSLE_MOVW_TPREL_G1_NC 546u
#define R_AARCH64_TLSLE_MOVW_TPREL_G0 547u
#define R_AARCH64_TLSLE_MOVW_TPREL_G0_NC 548u
#define R_AARCH64_TLSLE_ADD_TPREL_HI12 549u
#define R_AARCH64_TLSLE_ADD_TPREL_LO12 550u
#define R_AARCH64_TLSLE_ADD_TPREL_LO12_NC 551u
#define R_AARCH64_TLSLE_LDST8_TPREL_LO12 552u
#define R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC 553u
#define R_AARCH64_TLSLE_LDST16_TPREL_LO12 554u
#define R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC 555u
#define R_AARCH64_TLSLE_LDST32_TPREL_LO12 556u
#define R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC 557u
#define R_AARCH64_TLSLE_LDST64_TPREL_LO12 558u
#define R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC 559u
#define R_AARCH64_TLSDESC_LD_PREL19 560u
#define R_AARCH64_TLSDESC_ADR_PREL21 561u
#define R_AARCH64_TLSDESC_ADR_PAGE21 562u
#define R_AARCH64_TLSDESC_LD64_LO12 563u
#define R_AARCH64_TLSDESC_ADD_LO12 564u
#define R_AARCH64_TLSDESC_LDR 567u
#define R_AARCH64_TLSDESC_ADD 568u
#define R_AARCH64_TLSDESC_CALL 569u
#define R_AARCH64_TLSLE_LDST128_TPREL_LO12 570u
#define R_AARCH64_TLSLE_LDST128_TPREL_LO12_NC 571u
#define R_AARCH64_TLSLD_LDST128_DTPREL_LO12 572u
#define R_AARCH64_TLSLD_LDST128_DTPREL_LO12_NC 573u
#define R_AARCH64_TLS_DTPMOD 1028u
#define R_AARCH64_TLS_DTPREL 1029u
#define R_AARCH64_TLS_TPREL 1030u
#define R_AARCH64_TLSDESC 1031u
#define R_AARCH64_MOVW_PREL_G0 287u
#define R_AARCH64_MOVW_PREL_G0_NC 288u
#define R_AARCH64_MOVW_PREL_G1 289u
#define R_AARCH64_MOVW_PREL_G1_NC 290u
#define R_AARCH64_MOVW_PREL_G2 291u
#define R_AARCH64_MOVW_PREL_G2_NC 292u
#define R_AARCH64_MOVW_PREL_G3 293u
#define R_AARCH64_GOTREL64 307u
#define R_AARCH64_GOTREL32 308u
#define R_AARCH64_GOT_LD_PREL19 309u
#define R_AARCH64_ADR_GOT_PAGE 311u
#define R_AARCH64_LD64_GOT_LO12_NC 312u
#define R_AARCH64_LD64_GOTPAGE_LO15 313u
#define R_AARCH64_GLOB_DAT 1025u
#define R_AARCH64_JUMP_SLOT 1026u
#define R_AARCH64_RELATIVE 1027u

#define ELF_AARCH64_STARTUP_LEN 52u
#define ELF_AARCH64_PIE_STARTUP_LEN 168u
#define ELF_AARCH64_DYN_STARTUP_LEN 32u

/* RISC-V 64 relocation types understood by the static linker. */
#define R_RISCV_NONE 0u
#define R_RISCV_32 1u
#define R_RISCV_64 2u
#define R_RISCV_RELATIVE 3u
#define R_RISCV_COPY 4u
#define R_RISCV_JUMP_SLOT 5u
#define R_RISCV_TLS_DTPMOD32 6u
#define R_RISCV_TLS_DTPMOD64 7u
#define R_RISCV_TLS_DTPREL32 8u
#define R_RISCV_TLS_DTPREL64 9u
#define R_RISCV_TLS_TPREL32 10u
#define R_RISCV_TLS_TPREL64 11u
#define R_RISCV_TLSDESC 12u
#define R_RISCV_BRANCH 16u
#define R_RISCV_JAL 17u
#define R_RISCV_CALL 18u
#define R_RISCV_CALL_PLT 19u
#define R_RISCV_GOT_HI20 20u
#define R_RISCV_TLS_GOT_HI20 21u
#define R_RISCV_TLS_GD_HI20 22u
#define R_RISCV_PCREL_HI20 23u
#define R_RISCV_PCREL_LO12_I 24u
#define R_RISCV_PCREL_LO12_S 25u
#define R_RISCV_HI20 26u
#define R_RISCV_LO12_I 27u
#define R_RISCV_LO12_S 28u
#define R_RISCV_TPREL_HI20 29u
#define R_RISCV_TPREL_LO12_I 30u
#define R_RISCV_TPREL_LO12_S 31u
#define R_RISCV_TPREL_ADD 32u
#define R_RISCV_ADD8 33u
#define R_RISCV_ADD16 34u
#define R_RISCV_ADD32 35u
#define R_RISCV_ADD64 36u
#define R_RISCV_SUB8 37u
#define R_RISCV_SUB16 38u
#define R_RISCV_SUB32 39u
#define R_RISCV_SUB64 40u
#define R_RISCV_GOT32_PCREL 41u
#define R_RISCV_ALIGN 43u
#define R_RISCV_RVC_BRANCH 44u
#define R_RISCV_RVC_JUMP 45u
#define R_RISCV_RVC_LUI 46u
#define R_RISCV_GPREL_I 47u
#define R_RISCV_GPREL_S 48u
#define R_RISCV_TPREL_I 49u
#define R_RISCV_TPREL_S 50u
#define R_RISCV_RELAX 51u
#define R_RISCV_SUB6 52u
#define R_RISCV_SET6 53u
#define R_RISCV_SET8 54u
#define R_RISCV_SET16 55u
#define R_RISCV_SET32 56u
#define R_RISCV_32_PCREL 57u
#define R_RISCV_IRELATIVE 58u
#define R_RISCV_PLT32 59u
#define R_RISCV_SET_ULEB128 60u
#define R_RISCV_SUB_ULEB128 61u
#define R_RISCV_TLSDESC_HI20 62u
#define R_RISCV_TLSDESC_LOAD_LO12 63u
#define R_RISCV_TLSDESC_ADD_LO12 64u
#define R_RISCV_TLSDESC_CALL 65u

#define ELF_RISCV_STARTUP_LEN 24u
#define ELF_RISCV_PIE_STARTUP_LEN 156u
#define ELF_RISCV_DYN_STARTUP_LEN 48u

/* Section group indices used by the linker. */
enum {
    GRP_TEXT = 0,
    GRP_RODATA = 1,
    GRP_DATA = 2,
    GRP_BSS = 3,
    GRP_TDATA = 4,
    GRP_TBSS = 5,
    GRP_INIT_ARRAY = 6,
    GRP_FINI_ARRAY = 7,
    GRP_COUNT = 8
};

enum {
    DBG_LINE = 0,
    DBG_INFO = 1,
    DBG_ABBREV = 2,
    DBG_STR = 3,
    DBG_LOC = 4,
    DBG_EH_FRAME = 5,
    DBG_EH_FRAME_HDR = 6,
    DBG_COUNT = 7
};

static const char *dbg_section_name(int dg)
{
    switch (dg) {
    case DBG_LINE:
        return ".debug_line";
    case DBG_INFO:
        return ".debug_info";
    case DBG_ABBREV:
        return ".debug_abbrev";
    case DBG_STR:
        return ".debug_str";
    case DBG_LOC:
        return ".debug_loc";
    case DBG_EH_FRAME:
        return ".eh_frame";
    case DBG_EH_FRAME_HDR:
        return ".eh_frame_hdr";
    default:
        return "";
    }
}

static uint64_t dbg_section_align(int dg)
{
    return (dg == DBG_EH_FRAME || dg == DBG_EH_FRAME_HDR) ? 8u : 1u;
}

static int dbg_classify_section(const char *name, uint32_t type)
{
    if (name == NULL) {
        return -1;
    }
    if (type != SHT_PROGBITS && type != 0x70000001u /* SHT_X86_64_UNWIND */) {
        return -1;
    }
    if (strcmp(name, ".debug_line") == 0) {
        return DBG_LINE;
    }
    if (strcmp(name, ".debug_info") == 0) {
        return DBG_INFO;
    }
    if (strcmp(name, ".debug_abbrev") == 0) {
        return DBG_ABBREV;
    }
    if (strcmp(name, ".debug_str") == 0) {
        return DBG_STR;
    }
    if (strcmp(name, ".debug_loc") == 0) {
        return DBG_LOC;
    }
    if (strcmp(name, ".eh_frame") == 0) {
        return DBG_EH_FRAME;
    }
    return -1;
}

static int is_writable_data_group(int g)
{
    return g == GRP_DATA || g == GRP_INIT_ARRAY || g == GRP_FINI_ARRAY;
}

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} Buf;

typedef struct {
    uint64_t base;
    uint64_t startup_len;
    int writable;
    unsigned phnum;
    uint64_t header_size;
    uint64_t text_off;
    uint64_t text_sec_vaddr;
    uint64_t text_vaddr;
    uint64_t rodata_off;
    uint64_t rodata_vaddr;
    uint64_t rx_end;
    uint64_t data_off;
    uint64_t data_vaddr;
    uint64_t bss_vaddr;
    uint64_t rw_filesz;
    uint64_t rw_memsz;
    uint64_t load_file_end;
    uint64_t bss_align;
    uint64_t bss_align_eff;
    int pie;
    uint64_t rela_off;
    uint64_t rela_vaddr;
    uint64_t rela_size;
    uint64_t dynamic_off;
    uint64_t dynamic_vaddr;
    uint64_t dynamic_size;
    uint64_t tls_off;
    uint64_t tls_vaddr;
    uint64_t tls_size;
    uint64_t tls_memsz;
    uint64_t tls_align;
    uint64_t tls_tbss_off;
    uint32_t tls_tdata_idx;
    uint32_t tls_tbss_idx;
} ExecLayout;

/* --------------------------------------------------------------------- */
/* Small byte buffer and encoding helpers                                 */
/* --------------------------------------------------------------------- */

static int buf_reserve(Buf *b, size_t extra)
{
    if (extra > SIZE_MAX - b->len) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    size_t need = b->len + extra;
    if (need <= b->cap) {
        return ELF_EXEC_OK;
    }
    size_t cap = b->cap == 0u ? 256u : b->cap;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            cap = need;
            break;
        }
        cap *= 2u;
    }
    uint8_t *p = (uint8_t *)realloc(b->data, cap);
    if (p == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }
    b->data = p;
    b->cap = cap;
    return ELF_EXEC_OK;
}

static int buf_put(Buf *b, const void *src, size_t n)
{
    int rc = buf_reserve(b, n);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (n > 0u) {
        memcpy(b->data + b->len, src, n);
        b->len += n;
    }
    return ELF_EXEC_OK;
}

static int buf_u8(Buf *b, uint8_t v)
{
    return buf_put(b, &v, 1u);
}

static int buf_u16(Buf *b, uint16_t v)
{
    uint8_t p[2];
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    return buf_put(b, p, 2u);
}

static int buf_u32(Buf *b, uint32_t v)
{
    uint8_t p[4];
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
    return buf_put(b, p, 4u);
}

static int buf_u64(Buf *b, uint64_t v)
{
    uint8_t p[8];
    for (unsigned i = 0; i < 8u; i++) {
        p[i] = (uint8_t)((v >> (i * 8u)) & 0xffu);
    }
    return buf_put(b, p, 8u);
}

static int buf_zeros(Buf *b, size_t n)
{
    int rc = buf_reserve(b, n);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (n > 0u) {
        memset(b->data + b->len, 0, n);
        b->len += n;
    }
    return ELF_EXEC_OK;
}

static int buf_pad_to(Buf *b, uint64_t off)
{
    if (off < (uint64_t)b->len) {
        return ELF_EXEC_ERR_INVALID;
    }
    uint64_t delta = off - (uint64_t)b->len;
    if (delta > (uint64_t)SIZE_MAX) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    return buf_zeros(b, (size_t)delta);
}

static void buf_free(Buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0u;
    b->cap = 0u;
}

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64(const uint8_t *p)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < 8u; i++) {
        v |= (uint64_t)p[i] << (i * 8u);
    }
    return v;
}

static int64_t rd_i64(const uint8_t *p)
{
    uint64_t u = rd_u64(p);
    int64_t v;
    memcpy(&v, &u, sizeof v);
    return v;
}

static void wr_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void wr_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void wr_u64(uint8_t *p, uint64_t v)
{
    for (unsigned i = 0; i < 8u; i++) {
        p[i] = (uint8_t)((v >> (i * 8u)) & 0xffu);
    }
}

static int append_uleb(Buf *b, uint64_t v)
{
    do {
        uint8_t byte = (uint8_t)(v & 0x7fu);
        v >>= 7;
        if (v != 0u) {
            byte = (uint8_t)(byte | 0x80u);
        }
        int rc = buf_u8(b, byte);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
    } while (v != 0u);
    return ELF_EXEC_OK;
}

static int append_sleb(Buf *b, int64_t value)
{
    int64_t v = value;
    for (;;) {
        uint8_t byte = (uint8_t)((uint64_t)v & 0x7fu);
        v >>= 7;
        int sign = (int)(byte & 0x40u) != 0;
        int done = (v == 0 && !sign) || (v == -1 && sign);
        if (!done) {
            byte = (uint8_t)(byte | 0x80u);
        }
        int rc = buf_u8(b, byte);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (done) {
            break;
        }
    }
    return ELF_EXEC_OK;
}

static int align_up_u64(uint64_t v, uint64_t a, uint64_t *out)
{
    if (a == 0u) {
        a = 1u;
    }
    uint64_t rem = v % a;
    if (rem == 0u) {
        *out = v;
        return ELF_EXEC_OK;
    }
    if (v > UINT64_MAX - (a - rem)) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    *out = v + (a - rem);
    return ELF_EXEC_OK;
}

static int add_u64(uint64_t a, uint64_t b, uint64_t *out)
{
    if (a > UINT64_MAX - b) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    *out = a + b;
    return ELF_EXEC_OK;
}

static int is_power_of_two(uint64_t v)
{
    return v != 0u && (v & (v - 1u)) == 0u;
}

static int u64_to_u32(uint64_t v, uint32_t *out)
{
    if (v > (uint64_t)UINT32_MAX) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    *out = (uint32_t)v;
    return ELF_EXEC_OK;
}

/* --------------------------------------------------------------------- */
/* Shared executable layout                                               */
/* --------------------------------------------------------------------- */

#define ELF_PIE_DYNAMIC_SIZE 64u /* 4 entries * 16 bytes */

static int compute_layout(uint64_t base, int pie, size_t startup_len,
                          size_t text_size, size_t rodata_size,
                          size_t data_size, size_t bss_size, size_t bss_align,
                          size_t rela_size, uint64_t script_text_vaddr,
                          uint64_t script_text_align, size_t tls_size,
                          size_t tls_tbss_size, size_t tls_align_in,
                          ExecLayout *lay)
{
    memset(lay, 0, sizeof *lay);
    if (pie) {
        if (base != 0u || script_text_vaddr != 0u ||
            script_text_align > 1u) {
            return ELF_EXEC_ERR_INVALID;
        }
    } else if (script_text_vaddr != 0u) {
        if (script_text_vaddr < (uint64_t)ELF_PAGE_SIZE) {
            return ELF_EXEC_ERR_INVALID;
        }
    } else if (base == 0u) {
        base = (uint64_t)ELF_EXEC_DEFAULT_BASE;
    }
    if (script_text_vaddr == 0u &&
        base % (uint64_t)ELF_PAGE_SIZE != 0u) {
        return ELF_EXEC_ERR_INVALID;
    }
    uint64_t bss_align_eff = bss_align == 0u ? 16u : (uint64_t)bss_align;
    if (!is_power_of_two(bss_align_eff)) {
        return ELF_EXEC_ERR_INVALID;
    }
    uint64_t tls_align_eff = tls_align_in == 0u ? 1u : (uint64_t)tls_align_in;
    if (!is_power_of_two(tls_align_eff) || tls_align_eff > (1u << 24)) {
        return ELF_EXEC_ERR_INVALID;
    }
    int has_tls = (tls_size > 0u || tls_tbss_size > 0u);
    uint64_t tls_off_mem = 0u;
    uint64_t tls_memsz = 0u;
    if (has_tls) {
        int rc0 = align_up_u64((uint64_t)tls_size, tls_align_eff,
                               &tls_off_mem);
        if (rc0 != ELF_EXEC_OK) {
            return rc0;
        }
        if (tls_tbss_size > 0u) {
            if ((uint64_t)tls_tbss_size > UINT64_MAX - tls_off_mem) {
                return ELF_EXEC_ERR_TOO_LARGE;
            }
            int rrc = align_up_u64(tls_off_mem + (uint64_t)tls_tbss_size,
                                   tls_align_eff, &tls_memsz);
            if (rrc != ELF_EXEC_OK) {
                return rrc;
            }
        } else {
            tls_memsz = (uint64_t)tls_size;
            tls_off_mem = tls_memsz;
        }
    }
    lay->tls_size = (uint64_t)tls_size;
    lay->tls_memsz = tls_memsz;
    lay->tls_align = tls_align_eff;
    lay->tls_tbss_off = tls_off_mem;
    lay->base = base;
    lay->pie = pie;
    lay->startup_len = (uint64_t)startup_len;
    lay->bss_align = (uint64_t)bss_align;
    lay->bss_align_eff = bss_align_eff;
    if (pie) {
        /* ET_DYN always maps a writable segment for the dynamic table and
         * a PT_DYNAMIC program header alongside the PT_LOADs. */
        lay->writable = 1;
        lay->phnum = 3u + (has_tls ? 1u : 0u);
    } else {
        lay->writable =
            (data_size > 0u || bss_size > 0u || has_tls) ? 1 : 0;
        lay->phnum = lay->writable ? 2u : 1u;
        if (has_tls && lay->writable) {
            lay->phnum++;
        }
    }
    lay->header_size = (uint64_t)ELF_HDR_SIZE +
                       (uint64_t)lay->phnum * (uint64_t)ELF_PHDR_SIZE;

    int rc = ELF_EXEC_OK;
    if (!pie && script_text_vaddr != 0u) {
        uint64_t page_base =
            script_text_vaddr & ~(uint64_t)(ELF_PAGE_SIZE - 1);
        uint64_t off = script_text_vaddr - page_base;
        if (off < lay->header_size) {
            if (page_base < (uint64_t)ELF_PAGE_SIZE) {
                return ELF_EXEC_ERR_INVALID;
            }
            page_base -= (uint64_t)ELF_PAGE_SIZE;
            off += (uint64_t)ELF_PAGE_SIZE;
        }
        if ((off % 16u) != 0u) {
            return ELF_EXEC_ERR_INVALID;
        }
        base = page_base;
        lay->base = base;
        lay->text_off = off;
    } else {
        uint64_t text_align = 16u;
        if (!pie && script_text_align > 1u) {
            if (!is_power_of_two(script_text_align) ||
                script_text_align > (uint64_t)ELF_PAGE_SIZE) {
                return ELF_EXEC_ERR_INVALID;
            }
            if (script_text_align > text_align) {
                text_align = script_text_align;
            }
        }
        rc = align_up_u64(lay->header_size, text_align, &lay->text_off);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
    }
    rc = add_u64(base, lay->text_off, &lay->text_sec_vaddr);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    rc = add_u64(lay->text_sec_vaddr, lay->startup_len, &lay->text_vaddr);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    uint64_t text_end = 0;
    rc = add_u64(lay->text_off, lay->startup_len, &text_end);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    rc = add_u64(text_end, (uint64_t)text_size, &text_end);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    rc = align_up_u64(text_end, 8u, &lay->rodata_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    rc = add_u64(base, lay->rodata_off, &lay->rodata_vaddr);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (pie) {
        uint64_t ro_end = 0;
        rc = add_u64(lay->rodata_off, (uint64_t)rodata_size, &ro_end);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        rc = align_up_u64(ro_end, 8u, &lay->rela_off);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        rc = add_u64(base, lay->rela_off, &lay->rela_vaddr);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if ((uint64_t)rela_size > UINT64_MAX - lay->rela_off) {
            return ELF_EXEC_ERR_TOO_LARGE;
        }
        lay->rela_size = (uint64_t)rela_size;
        rc = add_u64(lay->rela_off, lay->rela_size, &lay->rx_end);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
    } else {
        rc = add_u64(lay->rodata_off, (uint64_t)rodata_size, &lay->rx_end);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
    }
    if (lay->writable) {
        rc = align_up_u64(lay->rx_end, (uint64_t)ELF_PAGE_SIZE,
                          &lay->data_off);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        rc = add_u64(base, lay->data_off, &lay->data_vaddr);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (pie) {
            uint64_t data_file_end = 0;
            rc = add_u64(lay->data_off, (uint64_t)data_size, &data_file_end);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            rc = align_up_u64(data_file_end, 8u, &lay->dynamic_off);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            rc = add_u64(base, lay->dynamic_off, &lay->dynamic_vaddr);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            lay->dynamic_size = (uint64_t)ELF_PIE_DYNAMIC_SIZE;
            uint64_t dynamic_end = 0;
            rc = add_u64(lay->dynamic_off, lay->dynamic_size,
                         &dynamic_end);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            uint64_t after_file = dynamic_end;
            if (has_tls) {
                rc = align_up_u64(dynamic_end, tls_align_eff,
                                  &lay->tls_off);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
                rc = add_u64(base, lay->tls_off, &lay->tls_vaddr);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
                if (lay->tls_size > UINT64_MAX - lay->tls_off) {
                    return ELF_EXEC_ERR_TOO_LARGE;
                }
                after_file = lay->tls_off + lay->tls_size;
                uint64_t bss_start_mem = 0;
                rc = add_u64(lay->tls_vaddr, lay->tls_memsz,
                             &bss_start_mem);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
                rc = align_up_u64(bss_start_mem, bss_align_eff,
                                  &lay->bss_vaddr);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
            } else {
                uint64_t bss_start = 0;
                rc = add_u64(base, dynamic_end, &bss_start);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
                rc = align_up_u64(bss_start, bss_align_eff,
                                  &lay->bss_vaddr);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
            }
            lay->rw_filesz = after_file - lay->data_off;
            uint64_t rw_memsz = 0;
            rc = add_u64(lay->bss_vaddr - lay->data_vaddr,
                         (uint64_t)bss_size, &rw_memsz);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            lay->rw_memsz = rw_memsz;
            lay->load_file_end = after_file;
        } else {
            uint64_t data_end = 0;
            rc = add_u64(lay->data_vaddr, (uint64_t)data_size, &data_end);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            uint64_t after_file = 0;
            rc = add_u64(lay->data_off, (uint64_t)data_size, &after_file);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            uint64_t bss_start = data_end;
            if (has_tls) {
                rc = align_up_u64(after_file, tls_align_eff,
                                  &lay->tls_off);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
                rc = add_u64(base, lay->tls_off, &lay->tls_vaddr);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
                if (lay->tls_size > UINT64_MAX - lay->tls_off) {
                    return ELF_EXEC_ERR_TOO_LARGE;
                }
                after_file = lay->tls_off + lay->tls_size;
                rc = add_u64(lay->tls_vaddr, lay->tls_memsz,
                             &bss_start);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
            }
            rc = align_up_u64(bss_start, bss_align_eff, &lay->bss_vaddr);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            uint64_t rw_memsz = 0;
            rc = add_u64(lay->bss_vaddr - lay->data_vaddr,
                         (uint64_t)bss_size, &rw_memsz);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            lay->rw_filesz = after_file - lay->data_off;
            lay->rw_memsz = rw_memsz;
            lay->load_file_end = after_file;
        }
    } else {
        lay->data_off = lay->rx_end;
        rc = add_u64(base, lay->rx_end, &lay->data_vaddr);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        lay->bss_vaddr = lay->data_vaddr;
        lay->rw_filesz = 0u;
        lay->rw_memsz = 0u;
        lay->load_file_end = lay->rx_end;
    }
    /* Keep the image comfortably inside canonical user space so signed
     * 32-bit relocation arithmetic is well-defined. */
    uint64_t end_addr = 0;
    rc = add_u64(lay->data_vaddr, lay->rw_memsz > 0u ? lay->rw_memsz :
                                                       lay->rw_filesz,
                 &end_addr);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (end_addr > 0x00007fffffffffffULL) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    return ELF_EXEC_OK;
}

/* --------------------------------------------------------------------- */
/* Symbol table helpers shared by emitter and linker                      */
/* --------------------------------------------------------------------- */

typedef struct {
    const char *name;
    uint8_t bind;
    uint8_t type;
    uint8_t other;
    uint16_t shndx;
    uint64_t value;
    uint64_t size;
    uint16_t version;
    uint8_t has_version;
    const char *ver_name;
    const char *ver_file;
    uint8_t ver_is_need;
    uint8_t ver_hidden;
    uint8_t has_ver_name;
} OutSym;

typedef struct {
    OutSym *syms;
    size_t count;
    size_t cap;
} OutSymVec;

static void outsym_free(OutSymVec *v)
{
    free(v->syms);
    v->syms = NULL;
    v->count = 0u;
    v->cap = 0u;
}

static int outsym_push(OutSymVec *v, OutSym s)
{
    if (v->count == v->cap) {
        size_t ncap = v->cap == 0u ? 16u : v->cap * 2u;
        if (ncap < v->cap || ncap > SIZE_MAX / sizeof(OutSym)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        OutSym *p = (OutSym *)realloc(v->syms, ncap * sizeof(OutSym));
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        v->syms = p;
        v->cap = ncap;
    }
    v->syms[v->count++] = s;
    return ELF_EXEC_OK;
}

/* Serialize a symbol vector into .symtab/.strtab.  Syms must already have
 * locals before globals; first_global is the index of the first global
 * symbol. */
static int serialize_symtab(const OutSymVec *v, size_t first_global,
                            Buf *symtab, Buf *strtab)
{
    Buf st = { NULL, 0u, 0u };
    Buf str = { NULL, 0u, 0u };
    int rc = buf_u8(&str, 0u);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    uint32_t *name_off = NULL;
    if (v->count > 0u) {
        name_off = (uint32_t *)calloc(v->count, sizeof *name_off);
        if (name_off == NULL) {
            buf_free(&str);
            return ELF_EXEC_ERR_NOMEM;
        }
    }
    for (size_t i = 0; i < v->count; i++) {
        const OutSym *s = &v->syms[i];
        if (s->name != NULL && s->name[0] != '\0') {
            size_t n = strlen(s->name) + 1u;
            if (str.len > (size_t)UINT32_MAX) {
                free(name_off);
                buf_free(&str);
                return ELF_EXEC_ERR_TOO_LARGE;
            }
            name_off[i] = (uint32_t)str.len;
            rc = buf_put(&str, s->name, n);
            if (rc != ELF_EXEC_OK) {
                free(name_off);
                buf_free(&str);
                return rc;
            }
        }
    }
    for (size_t i = 0; i < v->count; i++) {
        const OutSym *s = &v->syms[i];
        uint8_t info = (uint8_t)((s->bind << 4) | (s->type & 0x0fu));
        rc = buf_u32(&st, name_off[i]);
        if (rc == ELF_EXEC_OK) {
            rc = buf_u8(&st, info);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u8(&st, s->other);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u16(&st, s->shndx);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&st, s->value);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&st, s->size);
        }
        if (rc != ELF_EXEC_OK) {
            break;
        }
    }
    free(name_off);
    if (rc != ELF_EXEC_OK) {
        buf_free(&st);
        buf_free(&str);
        return rc;
    }
    (void)first_global;
    *symtab = st;
    *strtab = str;
    return ELF_EXEC_OK;
}

/* --------------------------------------------------------------------- */
/* Debug line (.debug_line, DWARF v4)                                     */
/* --------------------------------------------------------------------- */

typedef struct {
    uint32_t offset;
    uint32_t line;
    uint32_t column;
    size_t order;
} LineRow;

static int line_row_cmp(const void *pa, const void *pb)
{
    const LineRow *a = (const LineRow *)pa;
    const LineRow *b = (const LineRow *)pb;
    if (a->offset < b->offset) {
        return -1;
    }
    if (a->offset > b->offset) {
        return 1;
    }
    if (a->order < b->order) {
        return -1;
    }
    if (a->order > b->order) {
        return 1;
    }
    return 0;
}

static int build_debug_line(const ElfExecImage *image, const ExecLayout *lay,
                            Buf *out)
{
    static const uint8_t std_lens[12] = {
        0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1
    };
    LineRow *rows = NULL;
    if (image->line_count > 0u) {
        rows = (LineRow *)calloc(image->line_count, sizeof *rows);
        if (rows == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        for (size_t i = 0; i < image->line_count; i++) {
            rows[i].offset = image->lines[i].offset;
            rows[i].line = image->lines[i].line == 0u
                               ? 1u
                               : image->lines[i].line;
            rows[i].column = image->lines[i].column;
            rows[i].order = i;
        }
        qsort(rows, image->line_count, sizeof *rows, line_row_cmp);
    }
    const char *file = image->debug_file;
    if (file == NULL || file[0] == '\0') {
        file = "<unknown>";
    }

    Buf body = { NULL, 0u, 0u };
    int rc = buf_u16(&body, 4u); /* DWARF version */
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&body, 0u); /* header_length placeholder */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 1u); /* minimum_instruction_length */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 1u); /* maximum_operations_per_instruction */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 1u); /* default_is_stmt */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, (uint8_t)(int8_t)-5); /* line_base */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 14u); /* line_range */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 13u); /* opcode_base */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_put(&body, std_lens, sizeof std_lens);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 0u); /* include_directories terminator */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_put(&body, file, strlen(file) + 1u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = append_uleb(&body, 0u); /* directory index */
    }
    if (rc == ELF_EXEC_OK) {
        rc = append_uleb(&body, 0u); /* mtime (deterministic) */
    }
    if (rc == ELF_EXEC_OK) {
        rc = append_uleb(&body, 0u); /* file size (deterministic) */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 0u); /* file_names terminator */
    }
    if (rc != ELF_EXEC_OK) {
        free(rows);
        buf_free(&body);
        return rc;
    }
    uint64_t header_len = (uint64_t)body.len - 6u;
    uint32_t header_len32;
    rc = u64_to_u32(header_len, &header_len32);
    if (rc != ELF_EXEC_OK) {
        free(rows);
        buf_free(&body);
        return rc;
    }
    wr_u32(body.data + 2u, header_len32);

    uint64_t first_addr = lay->text_vaddr;
    if (image->line_count > 0u) {
        first_addr += (uint64_t)rows[0].offset;
    }
    /* DW_LNE_set_address */
    rc = buf_u8(&body, 0u);
    if (rc == ELF_EXEC_OK) {
        rc = append_uleb(&body, 9u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 2u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&body, first_addr);
    }
    uint64_t cur_addr = first_addr;
    uint32_t cur_line = 1u;
    uint32_t cur_col = 0u;
    for (size_t i = 0; rc == ELF_EXEC_OK && i < image->line_count; i++) {
        uint64_t addr = lay->text_vaddr + (uint64_t)rows[i].offset;
        if (addr > cur_addr) {
            rc = buf_u8(&body, 2u); /* DW_LNS_advance_pc */
            if (rc == ELF_EXEC_OK) {
                rc = append_uleb(&body, addr - cur_addr);
            }
            cur_addr = addr;
        }
        if (rc == ELF_EXEC_OK && rows[i].line != cur_line) {
            int64_t delta = (int64_t)rows[i].line - (int64_t)cur_line;
            rc = buf_u8(&body, 3u); /* DW_LNS_advance_line */
            if (rc == ELF_EXEC_OK) {
                rc = append_sleb(&body, delta);
            }
            cur_line = rows[i].line;
        }
        if (rc == ELF_EXEC_OK && rows[i].column != cur_col) {
            rc = buf_u8(&body, 5u); /* DW_LNS_set_column */
            if (rc == ELF_EXEC_OK) {
                rc = append_uleb(&body, (uint64_t)rows[i].column);
            }
            cur_col = rows[i].column;
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u8(&body, 1u); /* DW_LNS_copy */
        }
    }
    if (rc == ELF_EXEC_OK) {
        /* DW_LNE_end_sequence */
        rc = buf_u8(&body, 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = append_uleb(&body, 1u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&body, 1u);
    }
    free(rows);
    if (rc != ELF_EXEC_OK) {
        buf_free(&body);
        return rc;
    }
    uint32_t unit_len32;
    rc = u64_to_u32((uint64_t)body.len, &unit_len32);
    if (rc != ELF_EXEC_OK) {
        buf_free(&body);
        return rc;
    }
    rc = buf_u32(out, unit_len32);
    if (rc == ELF_EXEC_OK) {
        rc = buf_put(out, body.data, body.len);
    }
    buf_free(&body);
    return rc;
}

/* --------------------------------------------------------------------- */
/* Section header table helpers                                           */
/* --------------------------------------------------------------------- */

typedef struct {
    uint32_t name;
    uint32_t type;
    uint64_t flags;
    uint64_t addr;
    uint64_t offset;
    uint64_t size;
    uint32_t link;
    uint32_t info;
    uint64_t addralign;
    uint64_t entsize;
} Shdr;

static int buf_shdr(Buf *b, const Shdr *sh)
{
    int rc = buf_u32(b, sh->name);
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(b, sh->type);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(b, sh->flags);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(b, sh->addr);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(b, sh->offset);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(b, sh->size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(b, sh->link);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(b, sh->info);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(b, sh->addralign);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(b, sh->entsize);
    }
    return rc;
}

static int shstr_add(Buf *b, const char *s, uint32_t *off_out)
{
    if (b->len > (size_t)UINT32_MAX) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    *off_out = (uint32_t)b->len;
    return buf_put(b, s, strlen(s) + 1u);
}

/* --------------------------------------------------------------------- */
/* Direct executable emitter                                              */
/* --------------------------------------------------------------------- */

/* Generated _start:
 *   31 ed             xor ebp, ebp
 *   5f                pop rdi             ; argc
 *   48 89 e6          mov rsi, rsp        ; argv
 *   48 83 e4 f0       and rsp, -16        ; 16-byte stack alignment
 *   e8 <disp32>       call main
 *   89 c7             mov edi, eax
 *   b8 3c 00 00 00    mov eax, 60         ; exit
 *   0f 05             syscall
 *   0f 0b             ud2
 */
static const uint8_t k_startup_template[26] = {
    0x31u, 0xedu, 0x5fu, 0x48u, 0x89u, 0xe6u, 0x48u, 0x83u, 0xe4u,
    0xf0u, 0xe8u, 0x00u, 0x00u, 0x00u, 0x00u, 0x89u, 0xc7u, 0xb8u,
    0x3cu, 0x00u, 0x00u, 0x00u, 0x0fu, 0x05u, 0x0fu, 0x0bu
};

/* Generated `_start` for static PIE (ET_DYN):
 *
 *   lea  rbx, [rip+0]        ; rbx = runtime address of next instruction
 *   sub  rbx, <link addr+7>  ; rbx = load bias (runtime - link address)
 *   lea  rdx, [rip+.<dynamic>] ; rdx = runtime address of .dynamic
 *   xor  ecx, ecx            ; DT_RELA value (link-time address)
 *   xor  r8d, r8d            ; DT_RELASZ value
 *   mov  r9d, 24             ; default DT_RELAENT
 * .dyn_loop:
 *   mov  r10, [rdx]          ; d_tag
 *   test r10, r10
 *   jz   .dyn_done
 *   cmp  r10, 7              ; DT_RELA:  save d_val in rcx
 *   cmp  r10, 8              ; DT_RELASZ: save d_val in r8
 *   cmp  r10, 9              ; DT_RELAENT: save d_val in r9
 *   add  rdx, 16
 *   jmp  .dyn_loop
 * .dyn_done:
 *   ... if rcx==0 or r8==0 skip to .relocs_done
 *   add  rcx, rbx            ; runtime pointer to .rela.dyn
 *   add  r8, rcx             ; runtime end pointer
 * .rela_loop:
 *   cmp  rcx, r8
 *   jae  .relocs_done
 *   mov  r10, [rcx]          ; r_offset (link-time)
 *   mov  r11, [rcx+16]       ; r_addend (link-time target)
 *   add  r10, rbx            ; runtime destination address
 *   add  r11, rbx            ; runtime target address
 *   mov  [r10], r11          ; apply R_X86_64_RELATIVE
 *   add  rcx, r9             ; next entry
 *   jmp  .rela_loop
 * .relocs_done:
 *   xor ebp, ebp; pop rdi; mov rsi, rsp; and rsp, -16
 *   call <entry function>
 *   mov edi, eax; mov eax, 60; syscall; ud2
 *
 * Inline data/rel32 placeholders are patched by pie_startup_build().  The
 * loop preserves the initial stack (argc/argv) and only reads the dynamic
 * table emitted in the writable PT_LOAD segment. */
#define ELF_PIE_STARTUP_LEN 164u

static const uint8_t k_pie_startup_template[ELF_PIE_STARTUP_LEN] = {
    0x48u, 0x8du, 0x1du, 0x00u, 0x00u, 0x00u, 0x00u, /* 0: lea rbx,[rip+0] */
    0x48u, 0x81u, 0xebu, 0x00u, 0x00u, 0x00u, 0x00u, /* 7: sub rbx,imm32 */
    0x48u, 0x8du, 0x15u, 0x00u, 0x00u, 0x00u, 0x00u, /* 14: lea rdx,[rip+d] */
    0x31u, 0xc9u,                                     /* 21: xor ecx,ecx */
    0x45u, 0x31u, 0xc0u,                              /* 23: xor r8d,r8d */
    0x41u, 0xb9u, 0x18u, 0x00u, 0x00u, 0x00u,        /* 26: mov r9d,24 */
    0x4cu, 0x8bu, 0x12u,                              /* 32: mov r10,[rdx] */
    0x4du, 0x85u, 0xd2u,                              /* 35: test r10,r10 */
    0x0fu, 0x84u, 0x28u, 0x00u, 0x00u, 0x00u,        /* 38: jz 84 */
    0x49u, 0x83u, 0xfau, 0x07u,                       /* 44: cmp r10,7 */
    0x75u, 0x06u,                                     /* 48: jne 56 */
    0x48u, 0x8bu, 0x4au, 0x08u,                       /* 50: mov rcx,[rdx+8] */
    0xebu, 0x16u,                                     /* 54: jmp 78 */
    0x49u, 0x83u, 0xfau, 0x08u,                       /* 56: cmp r10,8 */
    0x75u, 0x06u,                                     /* 60: jne 68 */
    0x4cu, 0x8bu, 0x42u, 0x08u,                       /* 62: mov r8,[rdx+8] */
    0xebu, 0x0au,                                     /* 66: jmp 78 */
    0x49u, 0x83u, 0xfau, 0x09u,                       /* 68: cmp r10,9 */
    0x75u, 0x04u,                                     /* 72: jne 78 */
    0x4cu, 0x8bu, 0x4au, 0x08u,                       /* 74: mov r9,[rdx+8] */
    0x48u, 0x83u, 0xc2u, 0x10u,                       /* 78: add rdx,16 */
    0xebu, 0xccu,                                     /* 82: jmp 32 */
    0x48u, 0x85u, 0xc9u,                              /* 84: test rcx,rcx */
    0x0fu, 0x84u, 0x2du, 0x00u, 0x00u, 0x00u,        /* 87: jz 138 */
    0x4du, 0x85u, 0xc0u,                              /* 93: test r8,r8 */
    0x0fu, 0x84u, 0x24u, 0x00u, 0x00u, 0x00u,        /* 96: jz 138 */
    0x48u, 0x01u, 0xd9u,                              /* 102: add rcx,rbx */
    0x49u, 0x01u, 0xc8u,                              /* 105: add r8,rcx */
    0x4cu, 0x39u, 0xc1u,                              /* 108: cmp rcx,r8 */
    0x0fu, 0x83u, 0x15u, 0x00u, 0x00u, 0x00u,        /* 111: jae 138 */
    0x4cu, 0x8bu, 0x11u,                              /* 117: mov r10,[rcx] */
    0x4cu, 0x8bu, 0x59u, 0x10u,                       /* 120: mov r11,[rcx+16] */
    0x49u, 0x01u, 0xdau,                              /* 124: add r10,rbx */
    0x49u, 0x01u, 0xdbu,                              /* 127: add r11,rbx */
    0x4du, 0x89u, 0x1au,                              /* 130: mov [r10],r11 */
    0x4cu, 0x01u, 0xc9u,                              /* 133: add rcx,r9 */
    0xebu, 0xe2u,                                     /* 136: jmp 108 */
    0x31u, 0xedu,                                     /* 138: xor ebp,ebp */
    0x5fu,                                            /* 140: pop rdi */
    0x48u, 0x89u, 0xe6u,                              /* 141: mov rsi,rsp */
    0x48u, 0x83u, 0xe4u, 0xf0u,                       /* 144: and rsp,-16 */
    0xe8u, 0x00u, 0x00u, 0x00u, 0x00u,                /* 148: call main */
    0x89u, 0xc7u,                                     /* 153: mov edi,eax */
    0xb8u, 0x3cu, 0x00u, 0x00u, 0x00u,                /* 155: mov eax,60 */
    0x0fu, 0x05u,                                     /* 160: syscall */
    0x0fu, 0x0bu                                      /* 162: ud2 */
};

static int pie_startup_build(uint8_t *out, const ExecLayout *lay,
                             uint64_t main_addr)
{
    memcpy(out, k_pie_startup_template, ELF_PIE_STARTUP_LEN);
    /* Link-time address of the instruction after `lea rbx,[rip+0]`. */
    uint64_t next = lay->text_sec_vaddr + 7u;
    if (next > (uint64_t)INT32_MAX) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    wr_u32(out + 10u, (uint32_t)next);
    /* lea rdx,[rip+disp] -> dynamic table vaddr. */
    uint64_t lea_next = lay->text_sec_vaddr + 21u;
    int64_t disp = (int64_t)lay->dynamic_vaddr - (int64_t)lea_next;
    if (disp > (int64_t)INT32_MAX || disp < (int64_t)INT32_MIN) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    wr_u32(out + 17u, (uint32_t)(int32_t)disp);
    /* call <entry function>. */
    uint64_t call_next = lay->text_sec_vaddr + 153u;
    disp = (int64_t)main_addr - (int64_t)call_next;
    if (disp > (int64_t)INT32_MAX || disp < (int64_t)INT32_MIN) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    wr_u32(out + 149u, (uint32_t)(int32_t)disp);
    return ELF_EXEC_OK;
}

/* ---- AArch64 startup builders ---------------------------------------- */

static uint32_t a64_insn_movz(unsigned rd, uint16_t imm16)
{
    return 0xd2800000u | ((uint32_t)imm16 << 5) | (rd & 0x1fu);
}

static uint32_t a64_insn_movk(unsigned rd, uint16_t imm16, unsigned hw)
{
    return 0xf2800000u | ((hw & 3u) << 21) | ((uint32_t)imm16 << 5) |
           (rd & 0x1fu);
}

static uint32_t a64_insn_add_reg(unsigned rd, unsigned rn, unsigned rm)
{
    return 0x8b000000u | ((rm & 0x1fu) << 16) | ((rn & 0x1fu) << 5) |
           (rd & 0x1fu);
}

static uint32_t a64_insn_sub_reg(unsigned rd, unsigned rn, unsigned rm)
{
    return 0xcb000000u | ((rm & 0x1fu) << 16) | ((rn & 0x1fu) << 5) |
           (rd & 0x1fu);
}

static uint32_t a64_insn_add_imm(unsigned rd, unsigned rn, uint32_t imm12)
{
    return 0x91000000u | ((imm12 & 0xfffu) << 10) | ((rn & 0x1fu) << 5) |
           (rd & 0x1fu);
}

static uint32_t a64_insn_ldr_imm(unsigned rt, unsigned rn, uint32_t off)
{
    return 0xf9400000u | (((off >> 3) & 0xfffu) << 10) |
           ((rn & 0x1fu) << 5) | (rt & 0x1fu);
}

static uint32_t a64_insn_str_imm(unsigned rt, unsigned rn, uint32_t off)
{
    return 0xf9000000u | (((off >> 3) & 0xfffu) << 10) |
           ((rn & 0x1fu) << 5) | (rt & 0x1fu);
}

static uint32_t a64_insn_cmp_reg(unsigned rn, unsigned rm)
{
    return 0xeb000000u | ((rm & 0x1fu) << 16) | ((rn & 0x1fu) << 5) | 31u;
}

static uint32_t a64_insn_bcond(unsigned cond, int32_t imm_insns)
{
    return 0x54000000u | (((uint32_t)imm_insns & 0x7ffffu) << 5) |
           (cond & 0xfu);
}

static uint32_t a64_insn_bl(int32_t imm_insns)
{
    return 0x94000000u | ((uint32_t)imm_insns & 0x03ffffffu);
}

static void a64_put_movabs(uint8_t *out, size_t *idx, unsigned rd,
                           uint64_t value)
{
    uint16_t g0 = (uint16_t)(value & 0xffffu);
    uint16_t g1 = (uint16_t)((value >> 16) & 0xffffu);
    uint16_t g2 = (uint16_t)((value >> 32) & 0xffffu);
    uint16_t g3 = (uint16_t)((value >> 48) & 0xffffu);
    wr_u32(out + (*idx) * 4u, a64_insn_movz(rd, g0));
    (*idx)++;
    wr_u32(out + (*idx) * 4u, a64_insn_movk(rd, g1, 1u));
    (*idx)++;
    wr_u32(out + (*idx) * 4u, a64_insn_movk(rd, g2, 2u));
    (*idx)++;
    wr_u32(out + (*idx) * 4u, a64_insn_movk(rd, g3, 3u));
    (*idx)++;
}

/* ET_EXEC `_start`: align sp, optionally run `__lang_rt_init` (string and
 * frame descriptors live in BSS and need runtime initialization), bl main,
 * exit(x0) via Linux syscall 93.  Fixed 52-byte sequence so layout stays
 * independent of which objects are linked. */
static int aarch64_startup_build(uint8_t *out, const ExecLayout *lay,
                                 uint64_t main_addr, uint64_t init_addr)
{
    uint64_t pc = lay->text_sec_vaddr + 36u;
    int64_t delta = (int64_t)main_addr - (int64_t)pc;
    if ((delta % 4) != 0) {
        return ELF_EXEC_ERR_RANGE;
    }
    int64_t words = delta / 4;
    if (words < -33554432 || words > 33554431) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    wr_u32(out + 0u, 0x910003e9u); /* add x9, sp, #0 */
    wr_u32(out + 4u, 0x927ced29u); /* and x9, x9, #~0xf */
    wr_u32(out + 8u, 0x9100013fu); /* add sp, x9, #0 */
    size_t midx = 3u; /* instruction index 12/4 */
    a64_put_movabs(out, &midx, 9u, init_addr);
    /* cbz x9, +2 instructions (skip blr x9) */
    wr_u32(out + 28u, 0xB4000049u);
    wr_u32(out + 32u, 0xD63F0120u); /* blr x9 */
    wr_u32(out + 36u, a64_insn_bl((int32_t)words));
    wr_u32(out + 40u, a64_insn_movz(8u, 93u));
    wr_u32(out + 44u, 0xD4000001u); /* svc #0 */
    wr_u32(out + 48u, 0x14000000u); /* b . */
    return ELF_EXEC_OK;
}

/* Static-PIE `_start` for AArch64: compute the page-aligned load bias from
 * PC, apply every R_AARCH64_RELATIVE entry in `.rela.dyn`, then `blr` the
 * entry function and exit with its return value.  All 35 instructions are
 * emitted unconditionally so the startup length is a fixed constant. */
static int aarch64_pie_startup_build(uint8_t *out, const ExecLayout *lay,
                                     uint64_t main_addr, uint64_t init_addr)
{
    size_t k = 0u;
    uint64_t rela_end = lay->rela_vaddr + lay->rela_size;
    wr_u32(out + (k++) * 4u, 0x10000013u); /* adr x19, . */
    a64_put_movabs(out, &k, 20u, lay->text_sec_vaddr);
    wr_u32(out + (k++) * 4u, a64_insn_sub_reg(19u, 19u, 20u));
    a64_put_movabs(out, &k, 20u, lay->rela_vaddr);
    wr_u32(out + (k++) * 4u, a64_insn_add_reg(20u, 20u, 19u));
    a64_put_movabs(out, &k, 21u, rela_end);
    wr_u32(out + (k++) * 4u, a64_insn_add_reg(21u, 21u, 19u));
    wr_u32(out + (k++) * 4u, a64_insn_cmp_reg(20u, 21u));
    wr_u32(out + (k++) * 4u, a64_insn_bcond(2u, 9)); /* b.hs done */
    /* loop (index 18): */
    wr_u32(out + (k++) * 4u, a64_insn_ldr_imm(22u, 20u, 0u));
    wr_u32(out + (k++) * 4u, a64_insn_ldr_imm(23u, 20u, 16u));
    wr_u32(out + (k++) * 4u, a64_insn_add_reg(22u, 19u, 22u));
    wr_u32(out + (k++) * 4u, a64_insn_add_reg(23u, 19u, 23u));
    wr_u32(out + (k++) * 4u, a64_insn_str_imm(23u, 22u, 0u));
    wr_u32(out + (k++) * 4u, a64_insn_add_imm(20u, 20u, 24u));
    wr_u32(out + (k++) * 4u, a64_insn_cmp_reg(20u, 21u));
    wr_u32(out + (k++) * 4u, a64_insn_bcond(3u, -7)); /* b.lo loop */
    /* done (index 26): optional runtime initializer, then main. */
    a64_put_movabs(out, &k, 9u, init_addr);
    wr_u32(out + (k++) * 4u,
           0xB4000000u | (3u << 5) | 9u); /* cbz x9, +3 (skip add/blr) */
    wr_u32(out + (k++) * 4u, a64_insn_add_reg(9u, 9u, 19u));
    wr_u32(out + (k++) * 4u, 0xd63f0120u); /* blr x9 */
    a64_put_movabs(out, &k, 9u, main_addr);
    wr_u32(out + (k++) * 4u, a64_insn_add_reg(9u, 9u, 19u));
    wr_u32(out + (k++) * 4u, 0xd63f0120u); /* blr x9 */
    wr_u32(out + (k++) * 4u, a64_insn_movz(8u, 94u));
    wr_u32(out + (k++) * 4u, 0xd4000001u); /* svc #0 */
    wr_u32(out + (k++) * 4u, 0x14000000u); /* b . */
    return k * 4u == (size_t)ELF_AARCH64_PIE_STARTUP_LEN
               ? ELF_EXEC_OK
               : ELF_EXEC_ERR_INVALID;
}

/* ---- RISC-V 64 machine-code helpers ----------------------------------- */

static uint32_t rv_insn_lui(unsigned rd, uint32_t imm20)
{
    return ((imm20 & 0xfffffu) << 12) | ((rd & 0x1fu) << 7) | 0x37u;
}

static uint32_t rv_insn_auipc(unsigned rd, uint32_t imm20)
{
    return ((imm20 & 0xfffffu) << 12) | ((rd & 0x1fu) << 7) | 0x17u;
}

static uint32_t rv_insn_addi(unsigned rd, unsigned rs1, int32_t imm12)
{
    return (((uint32_t)imm12 & 0xfffu) << 20) | ((rs1 & 0x1fu) << 15) |
           ((rd & 0x1fu) << 7) | 0x13u;
}

static uint32_t rv_insn_slli(unsigned rd, unsigned rs1, unsigned shamt)
{
    return ((shamt & 0x3fu) << 20) | ((rs1 & 0x1fu) << 15) |
           (1u << 12) | ((rd & 0x1fu) << 7) | 0x13u;
}

static uint32_t rv_insn_srli(unsigned rd, unsigned rs1, unsigned shamt)
{
    return ((shamt & 0x3fu) << 20) | ((rs1 & 0x1fu) << 15) |
           (5u << 12) | ((rd & 0x1fu) << 7) | 0x13u;
}

static uint32_t rv_insn_add(unsigned rd, unsigned rs1, unsigned rs2)
{
    return ((rs2 & 0x1fu) << 20) | ((rs1 & 0x1fu) << 15) |
           ((rd & 0x1fu) << 7) | 0x33u;
}

static uint32_t rv_insn_sub(unsigned rd, unsigned rs1, unsigned rs2)
{
    return (0x20u << 25) | ((rs2 & 0x1fu) << 20) |
           ((rs1 & 0x1fu) << 15) | ((rd & 0x1fu) << 7) | 0x33u;
}

static uint32_t rv_insn_ld(unsigned rd, unsigned rs1, int32_t imm12)
{
    return (((uint32_t)imm12 & 0xfffu) << 20) | ((rs1 & 0x1fu) << 15) |
           (3u << 12) | ((rd & 0x1fu) << 7) | 0x03u;
}

static uint32_t rv_insn_sd(unsigned rs2, unsigned rs1, int32_t imm12)
{
    uint32_t u = (uint32_t)imm12 & 0xfffu;
    return (((u >> 5) & 0x7fu) << 25) | ((rs2 & 0x1fu) << 20) |
           ((rs1 & 0x1fu) << 15) | (3u << 12) | ((u & 0x1fu) << 7) |
           0x23u;
}

static uint32_t rv_insn_jalr(unsigned rd, unsigned rs1, int32_t imm12)
{
    return (((uint32_t)imm12 & 0xfffu) << 20) | ((rs1 & 0x1fu) << 15) |
           ((rd & 0x1fu) << 7) | 0x67u;
}

static uint32_t rv_insn_jal(unsigned rd, int32_t rel)
{
    uint32_t u = (uint32_t)rel;
    uint32_t imm = ((u >> 20) & 1u) << 31 |
                   ((u >> 1) & 0x3ffu) << 21 |
                   ((u >> 11) & 1u) << 20 |
                   ((u >> 12) & 0xffu) << 12;
    return imm | ((rd & 0x1fu) << 7) | 0x6fu;
}

static uint32_t rv_insn_bgeu(unsigned rs1, unsigned rs2, int32_t rel)
{
    uint32_t u = (uint32_t)rel;
    uint32_t imm = ((u >> 12) & 1u) << 31 |
                   ((u >> 5) & 0x3fu) << 25 |
                   ((rs2 & 0x1fu) << 20) |
                   ((rs1 & 0x1fu) << 15) |
                   (7u << 12) |
                   ((u >> 1) & 0xfu) << 8 |
                   ((u >> 11) & 1u) << 7;
    return imm | 0x63u;
}

static uint32_t rv_insn_ecall(void)
{
    return 0x00000073u;
}

static uint32_t rv_insn_nop(void)
{
    return 0x00000013u;
}

static uint32_t rv_hi20_from_delta(int64_t delta)
{
    uint64_t u = (uint64_t)delta + 0x800u;
    return (uint32_t)((u >> 12) & 0xfffffu);
}

static int rv_delta_fits_s32(int64_t delta)
{
    return delta >= INT32_MIN && delta <= INT32_MAX;
}

/* Emit a fixed four-instruction sequence that loads a zero-extended 32-bit
 * link-time address into `rd`. */
static int rv_emit_li32(uint8_t *out, size_t *idx, unsigned rd,
                        uint64_t value)
{
    if (value > (uint64_t)UINT32_MAX) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    uint32_t v = (uint32_t)value;
    uint32_t hi = ((v + 0x800u) >> 12) & 0xfffffu;
    int32_t lo = (int32_t)(v & 0xfffu);
    wr_u32(out + (*idx) * 4u, rv_insn_lui(rd, hi));
    (*idx)++;
    wr_u32(out + (*idx) * 4u, rv_insn_addi(rd, rd, lo));
    (*idx)++;
    wr_u32(out + (*idx) * 4u, rv_insn_slli(rd, rd, 32u));
    (*idx)++;
    wr_u32(out + (*idx) * 4u, rv_insn_srli(rd, rd, 32u));
    (*idx)++;
    return ELF_EXEC_OK;
}

/* Emit an AUIPC+JALR call pair at instructions idx and idx+1. */
static int rv_emit_call_pair(uint8_t *out, size_t *idx, unsigned rd,
                             unsigned tmp, uint64_t target, uint64_t pc)
{
    int64_t delta = (int64_t)target - (int64_t)pc;
    if (!rv_delta_fits_s32(delta) || (delta & 3) != 0) {
        return ELF_EXEC_ERR_RELOC;
    }
    uint32_t hi = rv_hi20_from_delta(delta);
    uint32_t lo = (uint32_t)delta & 0xfffu;
    wr_u32(out + (*idx) * 4u, rv_insn_auipc(tmp, hi));
    (*idx)++;
    wr_u32(out + (*idx) * 4u, rv_insn_jalr(rd, tmp, (int32_t)lo));
    (*idx)++;
    return ELF_EXEC_OK;
}

static int riscv_startup_build(uint8_t *out, const ExecLayout *lay,
                               uint64_t main_addr, uint64_t init_addr)
{
    size_t k = 0u;
    uint64_t start_va = lay->text_sec_vaddr;
    if (init_addr != 0u) {
        int rc = rv_emit_call_pair(out, &k, 1u, 5u, init_addr, start_va);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
    } else {
        wr_u32(out + k * 4u, rv_insn_nop());
        k++;
        wr_u32(out + k * 4u, rv_insn_nop());
        k++;
    }
    uint64_t main_pc = start_va + (uint64_t)k * 4u;
    int rc = rv_emit_call_pair(out, &k, 1u, 1u, main_addr, main_pc);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    wr_u32(out + k * 4u, rv_insn_addi(17u, 0u, 94));
    k++;
    wr_u32(out + k * 4u, rv_insn_ecall());
    k++;
    return k * 4u == (size_t)ELF_RISCV_STARTUP_LEN ? ELF_EXEC_OK
                                                   : ELF_EXEC_ERR_INVALID;
}

/* Static-PIE startup: compute the load bias, apply every R_RISCV_RELATIVE
 * entry in `.rela.dyn`, call the optional runtime initializer and `main`,
 * then exit_group.  Fixed 39-instruction sequence (156 bytes). */
static int riscv_pie_startup_build(uint8_t *out, const ExecLayout *lay,
                                   uint64_t main_addr, uint64_t init_addr)
{
    size_t k = 0u;
    uint64_t start_va = lay->text_sec_vaddr;
    int rc = ELF_EXEC_OK;
    wr_u32(out + k * 4u, rv_insn_auipc(5u, 0u));
    k++;
    rc = rv_emit_li32(out, &k, 6u, start_va);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    wr_u32(out + k * 4u, rv_insn_sub(5u, 5u, 6u));
    k++;
    rc = rv_emit_li32(out, &k, 6u, lay->rela_vaddr);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    wr_u32(out + k * 4u, rv_insn_add(6u, 6u, 5u));
    k++;
    rc = rv_emit_li32(out, &k, 7u, lay->rela_vaddr + lay->rela_size);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    wr_u32(out + k * 4u, rv_insn_add(7u, 7u, 5u));
    k++;
    /* Loop at instruction 16: apply 24-byte R_RISCV_RELATIVE entries. */
    wr_u32(out + k * 4u, rv_insn_bgeu(6u, 7u, 32));
    k++;
    wr_u32(out + k * 4u, rv_insn_ld(28u, 6u, 0));
    k++;
    wr_u32(out + k * 4u, rv_insn_ld(29u, 6u, 16));
    k++;
    wr_u32(out + k * 4u, rv_insn_add(28u, 28u, 5u));
    k++;
    wr_u32(out + k * 4u, rv_insn_add(29u, 29u, 5u));
    k++;
    wr_u32(out + k * 4u, rv_insn_sd(29u, 28u, 0));
    k++;
    wr_u32(out + k * 4u, rv_insn_addi(6u, 6u, 24));
    k++;
    wr_u32(out + k * 4u, rv_insn_jal(0u, -28));
    k++;
    if (init_addr != 0u) {
        rc = rv_emit_li32(out, &k, 28u, init_addr);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        wr_u32(out + k * 4u, rv_insn_add(28u, 28u, 5u));
        k++;
        wr_u32(out + k * 4u, rv_insn_jalr(1u, 28u, 0));
        k++;
    } else {
        for (int i = 0; i < 6; i++) {
            wr_u32(out + k * 4u, rv_insn_nop());
            k++;
        }
    }
    rc = rv_emit_li32(out, &k, 28u, main_addr);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    wr_u32(out + k * 4u, rv_insn_add(28u, 28u, 5u));
    k++;
    wr_u32(out + k * 4u, rv_insn_jalr(1u, 28u, 0));
    k++;
    wr_u32(out + k * 4u, rv_insn_addi(17u, 0u, 94));
    k++;
    wr_u32(out + k * 4u, rv_insn_ecall());
    k++;
    wr_u32(out + k * 4u, rv_insn_jal(0u, 0));
    k++;
    return k * 4u == (size_t)ELF_RISCV_PIE_STARTUP_LEN
               ? ELF_EXEC_OK
               : ELF_EXEC_ERR_INVALID;
}

static size_t exec_startup_length(int pie, int machine)
{
    if (machine == ELF_EXEC_MACHINE_AARCH64) {
        return pie ? (size_t)ELF_AARCH64_PIE_STARTUP_LEN
                   : (size_t)ELF_AARCH64_STARTUP_LEN;
    }
    if (machine == ELF_EXEC_MACHINE_RISCV64) {
        return pie ? (size_t)ELF_RISCV_PIE_STARTUP_LEN
                   : (size_t)ELF_RISCV_STARTUP_LEN;
    }
    return pie ? (size_t)ELF_PIE_STARTUP_LEN : 26u;
}

static int validate_image(const ElfExecImage *image)
{
    if (image == NULL) {
        return ELF_EXEC_ERR_INVALID;
    }
    if (image->machine != ELF_EXEC_MACHINE_X86_64 &&
        image->machine != ELF_EXEC_MACHINE_AARCH64 &&
        image->machine != ELF_EXEC_MACHINE_RISCV64) {
        return ELF_EXEC_ERR_INVALID;
    }
    if ((image->text_size > 0u && image->text == NULL) ||
        (image->rodata_size > 0u && image->rodata == NULL) ||
        (image->data_size > 0u && image->data == NULL) ||
        (image->tls_size > 0u && image->tls_data == NULL) ||
        (image->symbol_count > 0u && image->symbols == NULL) ||
        (image->line_count > 0u && image->lines == NULL)) {
        return ELF_EXEC_ERR_INVALID;
    }
    unsigned known = ELF_EXEC_OPT_SECTION_TABLE |
                     ELF_EXEC_OPT_SYMBOL_TABLE | ELF_EXEC_OPT_DEBUG_LINE;
    if ((image->options & ~known) != 0u) {
        return ELF_EXEC_ERR_INVALID;
    }
    if (image->tls_align != 0u && !is_power_of_two((uint64_t)image->tls_align)) {
        return ELF_EXEC_ERR_INVALID;
    }
    if (image->pie) {
        if (image->base_vaddr != 0u ||
            image->entry_mode != ELF_EXEC_ENTRY_STARTUP_MAIN) {
            return ELF_EXEC_ERR_INVALID;
        }
        if (image->rela_count > 0u && image->relas == NULL) {
            return ELF_EXEC_ERR_INVALID;
        }
        if (image->rela_count > SIZE_MAX / ELF_RELA_SIZE) {
            return ELF_EXEC_ERR_TOO_LARGE;
        }
    } else if (image->rela_count != 0u) {
        return ELF_EXEC_ERR_INVALID;
    }
    if (image->entry_mode == ELF_EXEC_ENTRY_STARTUP_MAIN) {
        if (image->text_size == 0u || image->main_offset >= image->text_size) {
            return ELF_EXEC_ERR_RANGE;
        }
        if (image->init_defined && image->init_offset >= image->text_size) {
            return ELF_EXEC_ERR_RANGE;
        }
    } else if (image->entry_mode == ELF_EXEC_ENTRY_EXPLICIT) {
        if (image->text_size == 0u ||
            image->entry_offset >= image->text_size) {
            return ELF_EXEC_ERR_RANGE;
        }
    } else {
        return ELF_EXEC_ERR_INVALID;
    }
    for (size_t i = 0; i < image->symbol_count; i++) {
        const ElfExecSymbol *s = &image->symbols[i];
        if (s->section < ELF_EXEC_SECTION_TEXT ||
            s->section > ELF_EXEC_SECTION_TLS_BSS) {
            return ELF_EXEC_ERR_INVALID;
        }
        if (s->bind < ELF_EXEC_SYM_LOCAL || s->bind > ELF_EXEC_SYM_WEAK) {
            return ELF_EXEC_ERR_INVALID;
        }
        if (s->type > ELF_EXEC_TYPE_SECTION &&
            s->type != ELF_EXEC_TYPE_TLS) {
            return ELF_EXEC_ERR_INVALID;
        }
        if (s->section == ELF_EXEC_SECTION_TEXT) {
            if (s->value > (uint64_t)image->text_size) {
                return ELF_EXEC_ERR_RANGE;
            }
        } else if (s->section == ELF_EXEC_SECTION_RODATA) {
            if (s->value > (uint64_t)image->rodata_size) {
                return ELF_EXEC_ERR_RANGE;
            }
        } else if (s->section == ELF_EXEC_SECTION_DATA) {
            if (s->value > (uint64_t)image->data_size) {
                return ELF_EXEC_ERR_RANGE;
            }
        } else if (s->section == ELF_EXEC_SECTION_BSS) {
            if (s->value > (uint64_t)image->bss_size) {
                return ELF_EXEC_ERR_RANGE;
            }
        } else if (s->section == ELF_EXEC_SECTION_TLS_DATA) {
            if (s->value > (uint64_t)image->tls_size) {
                return ELF_EXEC_ERR_RANGE;
            }
        } else if (s->section == ELF_EXEC_SECTION_TLS_BSS) {
            uint64_t al = image->tls_align == 0u ? 1u
                                                  : (uint64_t)image->tls_align;
            uint64_t base = (uint64_t)image->tls_size;
            if (image->tls_tbss_size > 0u) {
                uint64_t rem = base % al;
                if (rem != 0u) {
                    if (base > UINT64_MAX - (al - rem)) {
                        return ELF_EXEC_ERR_RANGE;
                    }
                    base += al - rem;
                }
                base += (uint64_t)image->tls_tbss_size;
            }
            if (s->value > base) {
                return ELF_EXEC_ERR_RANGE;
            }
        }
    }
    return ELF_EXEC_OK;
}

static int image_has_symbol_named(const ElfExecImage *image, const char *name)
{
    for (size_t i = 0; i < image->symbol_count; i++) {
        const char *sn = image->symbols[i].name;
        if (sn != NULL && strcmp(sn, name) == 0) {
            return 1;
        }
    }
    return 0;
}

static int build_exec_symtab(const ElfExecImage *image, const ExecLayout *lay,
                             Buf *symtab, Buf *strtab, uint32_t *first_global)
{
    OutSymVec vec;
    memset(&vec, 0, sizeof vec);
    OutSym null_sym;
    memset(&null_sym, 0, sizeof null_sym);
    int rc = outsym_push(&vec, null_sym);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    size_t local_count = 0u;
    for (int pass = 0; pass < 2 && rc == ELF_EXEC_OK; pass++) {
        int want_local = pass == 0;
        for (size_t i = 0; i < image->symbol_count && rc == ELF_EXEC_OK;
             i++) {
            const ElfExecSymbol *s = &image->symbols[i];
            if ((s->bind == ELF_EXEC_SYM_LOCAL) != want_local) {
                continue;
            }
            OutSym o;
            memset(&o, 0, sizeof o);
            o.name = s->name == NULL ? "" : s->name;
            o.bind = (uint8_t)s->bind;
            o.type = (uint8_t)s->type;
            o.size = s->size;
            switch (s->section) {
            case ELF_EXEC_SECTION_TEXT:
                o.shndx = 1u;
                o.value = lay->text_vaddr + s->value;
                break;
            case ELF_EXEC_SECTION_RODATA:
                o.shndx = 2u;
                o.value = lay->rodata_vaddr + s->value;
                break;
            case ELF_EXEC_SECTION_DATA:
                o.shndx = 3u;
                o.value = lay->data_vaddr + s->value;
                break;
            case ELF_EXEC_SECTION_BSS:
                o.shndx = 4u;
                o.value = lay->bss_vaddr + s->value;
                break;
            case ELF_EXEC_SECTION_TLS_DATA:
                o.shndx = (uint16_t)lay->tls_tdata_idx;
                o.value = lay->tls_vaddr + s->value;
                break;
            case ELF_EXEC_SECTION_TLS_BSS:
                o.shndx = (uint16_t)lay->tls_tbss_idx;
                o.value = lay->tls_vaddr + s->value;
                break;
            default:
                o.shndx = SHN_ABS;
                o.value = s->value;
                break;
            }
            rc = outsym_push(&vec, o);
            if (rc == ELF_EXEC_OK && want_local) {
                local_count++;
            }
        }
        if (pass == 0 && rc == ELF_EXEC_OK &&
            image->entry_mode == ELF_EXEC_ENTRY_STARTUP_MAIN) {
            if (!image_has_symbol_named(image, "_start")) {
                OutSym o;
                memset(&o, 0, sizeof o);
                o.name = "_start";
                o.bind = STB_GLOBAL;
                o.type = STT_FUNC;
                o.shndx = 1u;
                o.value = lay->text_sec_vaddr;
                o.size = lay->startup_len;
                rc = outsym_push(&vec, o);
            }
            if (rc == ELF_EXEC_OK &&
                !image_has_symbol_named(image, "main")) {
                OutSym o;
                memset(&o, 0, sizeof o);
                o.name = "main";
                o.bind = STB_GLOBAL;
                o.type = STT_FUNC;
                o.shndx = 1u;
                o.value = lay->text_vaddr + (uint64_t)image->main_offset;
                o.size = 0u;
                rc = outsym_push(&vec, o);
            }
        }
    }
    if (rc != ELF_EXEC_OK) {
        outsym_free(&vec);
        return rc;
    }
    *first_global = (uint32_t)(1u + local_count);
    rc = serialize_symtab(&vec, 1u + local_count, symtab, strtab);
    outsym_free(&vec);
    return rc;
}

int elf_exec_emit(const ElfExecImage *image, uint8_t **out_buf,
                  size_t *out_len)
{
    if (out_buf != NULL) {
        *out_buf = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0u;
    }
    if (out_buf == NULL || out_len == NULL) {
        return ELF_EXEC_ERR_INVALID;
    }
    int rc = validate_image(image);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    size_t startup_len = 0u;
    if (image->entry_mode == ELF_EXEC_ENTRY_STARTUP_MAIN) {
        startup_len = exec_startup_length(image->pie, image->machine);
    }
    size_t rela_size = image->rela_count * (size_t)ELF_RELA_SIZE;
    ExecLayout lay;
    rc = compute_layout(image->base_vaddr, image->pie, startup_len,
                        image->text_size, image->rodata_size,
                        image->data_size, image->bss_size, image->bss_align,
                        rela_size, image->script_text_vaddr,
                        image->script_text_align, image->tls_size,
                        image->tls_tbss_size, image->tls_align, &lay);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    {
        uint32_t tidx = 5u;
        if (image->tls_size > 0u) {
            lay.tls_tdata_idx = tidx++;
        }
        if (image->tls_tbss_size > 0u) {
            lay.tls_tbss_idx = tidx++;
        }
    }
    if (lay.load_file_end > (uint64_t)SIZE_MAX) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    if (image->pie) {
        if (image->data_size < 8u && image->rela_count > 0u) {
            return ELF_EXEC_ERR_RANGE;
        }
        for (size_t i = 0; i < image->rela_count; i++) {
            uint64_t off = image->relas[i].offset;
            if (off < lay.data_vaddr ||
                off - lay.data_vaddr >
                    (uint64_t)image->data_size - 8u) {
                return ELF_EXEC_ERR_RANGE;
            }
        }
    }
    unsigned options = image->options;
    int want_symbols = (options & ELF_EXEC_OPT_SYMBOL_TABLE) != 0u;
    int want_debug = (options & ELF_EXEC_OPT_DEBUG_LINE) != 0u;
    uint8_t *eh_hdr_gen = NULL;
    size_t eh_hdr_gen_len = 0u;
    uint8_t *extra_dbg_mut[DBG_COUNT];
    memset(extra_dbg_mut, 0, sizeof extra_dbg_mut);
    if (image->eh_frame != NULL && image->eh_frame_len > 0u &&
        dwarf_eh_frame_hdr_build != NULL) {
        if (dwarf_eh_frame_hdr_build(image->eh_frame, image->eh_frame_len,
                                     0u, 0u, &eh_hdr_gen,
                                     &eh_hdr_gen_len) != 0 ||
            eh_hdr_gen == NULL || eh_hdr_gen_len == 0u) {
            free(eh_hdr_gen);
            return ELF_EXEC_ERR_INVALID;
        }
    }
    const uint8_t *extra_dbg_data[DBG_COUNT] = {
        want_debug ? NULL : image->raw_debug_line,
        image->debug_info,
        image->debug_abbrev,
        image->debug_str,
        image->debug_loc,
        image->eh_frame,
        eh_hdr_gen
    };
    size_t extra_dbg_len[DBG_COUNT] = {
        want_debug ? 0u : image->raw_debug_line_len,
        image->debug_info_len,
        image->debug_abbrev_len,
        image->debug_str_len,
        image->debug_loc_len,
        image->eh_frame_len,
        eh_hdr_gen_len
    };
    int have_extra_dbg = 0;
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        if (extra_dbg_data[dg] != NULL && extra_dbg_len[dg] > 0u) {
            have_extra_dbg = 1;
        }
    }
    int want_sections =
        ((options & (ELF_EXEC_OPT_SECTION_TABLE | ELF_EXEC_OPT_SYMBOL_TABLE |
                     ELF_EXEC_OPT_DEBUG_LINE)) != 0u) ||
        have_extra_dbg;

    Buf symtab = { NULL, 0u, 0u };
    Buf strtab = { NULL, 0u, 0u };
    uint32_t first_global = 1u;
    if (want_symbols) {
        rc = build_exec_symtab(image, &lay, &symtab, &strtab, &first_global);
    }
    Buf debug = { NULL, 0u, 0u };
    if (rc == ELF_EXEC_OK && want_debug) {
        rc = build_debug_line(image, &lay, &debug);
    }
    Buf rela = { NULL, 0u, 0u };
    Buf dynamic = { NULL, 0u, 0u };
    if (rc == ELF_EXEC_OK && image->pie) {
        for (size_t i = 0; i < image->rela_count && rc == ELF_EXEC_OK; i++) {
            rc = buf_u64(&rela, image->relas[i].offset);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&rela,
                             image->machine == ELF_EXEC_MACHINE_AARCH64
                                 ? (uint64_t)R_AARCH64_RELATIVE
                                 : (image->machine ==
                                            ELF_EXEC_MACHINE_RISCV64
                                        ? (uint64_t)R_RISCV_RELATIVE
                                        : (uint64_t)R_X86_64_RELATIVE));
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&rela, image->relas[i].addend);
            }
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynamic, 7u); /* DT_RELA */
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynamic, lay.rela_vaddr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynamic, 8u); /* DT_RELASZ */
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynamic, lay.rela_size);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynamic, 9u); /* DT_RELAENT */
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynamic, (uint64_t)ELF_RELA_SIZE);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynamic, 0u); /* DT_NULL */
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynamic, 0u);
        }
        if (rc == ELF_EXEC_OK && rela.len != rela_size) {
            rc = ELF_EXEC_ERR_INVALID;
        }
        if (rc == ELF_EXEC_OK &&
            dynamic.len != (size_t)lay.dynamic_size) {
            rc = ELF_EXEC_ERR_INVALID;
        }
    }
    if (rc != ELF_EXEC_OK) {
        buf_free(&symtab);
        buf_free(&strtab);
        buf_free(&debug);
        buf_free(&rela);
        buf_free(&dynamic);
        return rc;
    }

    Buf shstr = { NULL, 0u, 0u };
    Shdr sh[32];
    memset(sh, 0, sizeof sh);
    uint32_t shnum = 0u;
    uint32_t text_idx = 0u, rodata_idx = 0u, data_idx = 0u, bss_idx = 0u;
    uint32_t symtab_idx = 0u, strtab_idx = 0u, debug_idx = 0u;
    uint32_t extra_dbg_idx[DBG_COUNT];
    uint64_t extra_dbg_off[DBG_COUNT];
    memset(extra_dbg_idx, 0, sizeof extra_dbg_idx);
    memset(extra_dbg_off, 0, sizeof extra_dbg_off);
    uint32_t rela_idx = 0u, dynamic_idx = 0u, dynstr_idx = 0u;
    uint32_t shstr_idx = 0u;
    uint64_t symtab_off = 0u, strtab_off = 0u, debug_off = 0u;
    uint64_t dynstr_off = 0u;
    uint64_t shstr_off = 0u, shoff = 0u, total_len = lay.load_file_end;
    if (want_sections) {
        rc = buf_u8(&shstr, 0u);
        if (rc != ELF_EXEC_OK) {
            goto cleanup;
        }
        uint32_t n = 1u;
        text_idx = n++;
        rodata_idx = n++;
        data_idx = n++;
        bss_idx = n++;
        uint32_t tdata_idx = 0u, tbss_idx = 0u;
        if (image->tls_size > 0u) {
            tdata_idx = n++;
        }
        if (image->tls_tbss_size > 0u) {
            tbss_idx = n++;
        }
        if (image->pie) {
            rela_idx = n++;
            dynamic_idx = n++;
            dynstr_idx = n++;
        }
        if (want_symbols) {
            symtab_idx = n++;
            strtab_idx = n++;
        }
        if (want_debug) {
            debug_idx = n++;
        }
        for (int dg = 0; dg < DBG_COUNT; dg++) {
            if (extra_dbg_data[dg] != NULL && extra_dbg_len[dg] > 0u) {
                extra_dbg_idx[dg] = n++;
            }
        }
        shstr_idx = n++;
        shnum = n;
        if (shnum > sizeof sh / sizeof sh[0]) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
            goto cleanup;
        }
        /* Reserve section 0 (null) and assign names in index order. */
        for (uint32_t idx = 1u; idx < shnum; idx++) {
            const char *nm = "";
            if (idx == text_idx) {
                nm = ".text";
            } else if (idx == rodata_idx) {
                nm = ".rodata";
            } else if (idx == data_idx) {
                nm = ".data";
            } else if (idx == bss_idx) {
                nm = ".bss";
            } else if (idx == tdata_idx) {
                nm = ".tdata";
            } else if (idx == tbss_idx) {
                nm = ".tbss";
            } else if (idx == rela_idx) {
                nm = ".rela.dyn";
            } else if (idx == dynamic_idx) {
                nm = ".dynamic";
            } else if (idx == dynstr_idx) {
                nm = ".dynstr";
            } else if (idx == symtab_idx) {
                nm = ".symtab";
            } else if (idx == strtab_idx) {
                nm = ".strtab";
            } else if (idx == debug_idx) {
                nm = ".debug_line";
            } else if (idx == shstr_idx) {
                nm = ".shstrtab";
            } else {
                for (int dg = 0; dg < DBG_COUNT; dg++) {
                    if (extra_dbg_idx[dg] != 0u && idx == extra_dbg_idx[dg]) {
                        nm = dbg_section_name(dg);
                        break;
                    }
                }
            }
            rc = shstr_add(&shstr, nm, &sh[idx].name);
            if (rc != ELF_EXEC_OK) {
                goto cleanup;
            }
        }
        sh[text_idx].type = SHT_PROGBITS;
        sh[text_idx].flags = SHF_ALLOC | SHF_EXECINSTR;
        sh[text_idx].addr = lay.text_sec_vaddr;
        sh[text_idx].offset = lay.text_off;
        sh[text_idx].size = lay.startup_len + (uint64_t)image->text_size;
        sh[text_idx].addralign = 16u;

        sh[rodata_idx].type = SHT_PROGBITS;
        sh[rodata_idx].flags = SHF_ALLOC;
        sh[rodata_idx].addr = lay.rodata_vaddr;
        sh[rodata_idx].offset = lay.rodata_off;
        sh[rodata_idx].size = (uint64_t)image->rodata_size;
        sh[rodata_idx].addralign = 8u;

        sh[data_idx].type = SHT_PROGBITS;
        sh[data_idx].flags = SHF_ALLOC | SHF_WRITE;
        sh[data_idx].addr = lay.writable ? lay.data_vaddr : 0u;
        sh[data_idx].offset = lay.writable ? lay.data_off : 0u;
        sh[data_idx].size = (uint64_t)image->data_size;
        sh[data_idx].addralign = 8u;

        sh[bss_idx].type = SHT_NOBITS;
        sh[bss_idx].flags = SHF_ALLOC | SHF_WRITE;
        sh[bss_idx].addr = lay.writable ? lay.bss_vaddr : 0u;
        sh[bss_idx].offset =
            lay.writable ? lay.data_off + (lay.bss_vaddr - lay.data_vaddr)
                         : 0u;
        sh[bss_idx].size = (uint64_t)image->bss_size;
        sh[bss_idx].addralign = lay.bss_align_eff;
        if (tdata_idx != 0u) {
            sh[tdata_idx].type = SHT_PROGBITS;
            sh[tdata_idx].flags = SHF_ALLOC | SHF_WRITE | SHF_TLS;
            sh[tdata_idx].addr = lay.tls_vaddr;
            sh[tdata_idx].offset = lay.tls_off;
            sh[tdata_idx].size = (uint64_t)image->tls_size;
            sh[tdata_idx].addralign = lay.tls_align;
        }
        if (tbss_idx != 0u) {
            sh[tbss_idx].type = SHT_NOBITS;
            sh[tbss_idx].flags = SHF_ALLOC | SHF_WRITE | SHF_TLS;
            sh[tbss_idx].addr = lay.tls_vaddr + lay.tls_tbss_off;
            sh[tbss_idx].offset = lay.tls_off + lay.tls_tbss_off;
            sh[tbss_idx].size = (uint64_t)image->tls_tbss_size;
            sh[tbss_idx].addralign = lay.tls_align;
        }

        if (image->pie) {
            sh[rela_idx].type = SHT_RELA;
            sh[rela_idx].flags = SHF_ALLOC;
            sh[rela_idx].addr = lay.rela_vaddr;
            sh[rela_idx].offset = lay.rela_off;
            sh[rela_idx].size = lay.rela_size;
            sh[rela_idx].link = want_symbols ? symtab_idx : 0u;
            sh[rela_idx].info = 0u;
            sh[rela_idx].addralign = 8u;
            sh[rela_idx].entsize = ELF_RELA_SIZE;

            sh[dynamic_idx].type = SHT_DYNAMIC;
            sh[dynamic_idx].flags = SHF_ALLOC | SHF_WRITE;
            sh[dynamic_idx].addr = lay.dynamic_vaddr;
            sh[dynamic_idx].offset = lay.dynamic_off;
            sh[dynamic_idx].size = lay.dynamic_size;
            sh[dynamic_idx].link = dynstr_idx;
            sh[dynamic_idx].info = 0u;
            sh[dynamic_idx].addralign = 8u;
            sh[dynamic_idx].entsize = 16u;

            sh[dynstr_idx].type = SHT_STRTAB;
            sh[dynstr_idx].size = 1u;
            sh[dynstr_idx].addralign = 1u;
        }

        if (want_symbols) {
            sh[symtab_idx].type = SHT_SYMTAB;
            sh[symtab_idx].addr = 0u;
            sh[symtab_idx].size = (uint64_t)symtab.len;
            sh[symtab_idx].link = strtab_idx;
            sh[symtab_idx].info = first_global;
            sh[symtab_idx].addralign = 8u;
            sh[symtab_idx].entsize = ELF_SYM_SIZE;

            sh[strtab_idx].type = SHT_STRTAB;
            sh[strtab_idx].size = (uint64_t)strtab.len;
            sh[strtab_idx].addralign = 1u;
        }
        if (want_debug) {
            sh[debug_idx].type = SHT_PROGBITS;
            sh[debug_idx].size = (uint64_t)debug.len;
            sh[debug_idx].addralign = 1u;
        }
        for (int dg = 0; dg < DBG_COUNT; dg++) {
            if (extra_dbg_idx[dg] != 0u) {
                uint32_t idx = extra_dbg_idx[dg];
                sh[idx].type = SHT_PROGBITS;
                sh[idx].size = (uint64_t)extra_dbg_len[dg];
                sh[idx].addralign = dbg_section_align(dg);
            }
        }
        sh[shstr_idx].type = SHT_STRTAB;
        sh[shstr_idx].size = (uint64_t)shstr.len;
        sh[shstr_idx].addralign = 1u;

        uint64_t cursor = lay.load_file_end;
        if (want_symbols) {
            rc = align_up_u64(cursor, 8u, &cursor);
            if (rc != ELF_EXEC_OK) {
                goto cleanup;
            }
            symtab_off = cursor;
            sh[symtab_idx].offset = symtab_off;
            rc = add_u64(cursor, (uint64_t)symtab.len, &cursor);
            if (rc != ELF_EXEC_OK) {
                goto cleanup;
            }
            strtab_off = cursor;
            sh[strtab_idx].offset = strtab_off;
            rc = add_u64(cursor, (uint64_t)strtab.len, &cursor);
            if (rc != ELF_EXEC_OK) {
                goto cleanup;
            }
        }
        if (want_debug) {
            debug_off = cursor;
            sh[debug_idx].offset = debug_off;
            rc = add_u64(cursor, (uint64_t)debug.len, &cursor);
            if (rc != ELF_EXEC_OK) {
                goto cleanup;
            }
        }
        for (int dg = 0; dg < DBG_COUNT; dg++) {
            if (extra_dbg_idx[dg] != 0u) {
                rc = align_up_u64(cursor, dbg_section_align(dg), &cursor);
                if (rc != ELF_EXEC_OK) {
                    goto cleanup;
                }
                extra_dbg_off[dg] = cursor;
                sh[extra_dbg_idx[dg]].offset = cursor;
                rc = add_u64(cursor, (uint64_t)extra_dbg_len[dg], &cursor);
                if (rc != ELF_EXEC_OK) {
                    goto cleanup;
                }
            }
        }
        if (image->debug_pcrel_count > 0u) {
            for (int dg = 0; dg < DBG_COUNT; dg++) {
                int need = 0;
                for (size_t fi = 0u; fi < image->debug_pcrel_count; fi++) {
                    if ((int)image->debug_pcrels[fi].section == dg) {
                        need = 1;
                        break;
                    }
                }
                if (!need) {
                    continue;
                }
                if (extra_dbg_idx[dg] == 0u || extra_dbg_data[dg] == NULL ||
                    extra_dbg_len[dg] == 0u) {
                    rc = ELF_EXEC_ERR_INVALID;
                    goto cleanup;
                }
                uint8_t *copy = (uint8_t *)malloc(extra_dbg_len[dg]);
                if (copy == NULL) {
                    rc = ELF_EXEC_ERR_NOMEM;
                    goto cleanup;
                }
                memcpy(copy, extra_dbg_data[dg], extra_dbg_len[dg]);
                rc = apply_dbg_pcrel(copy, extra_dbg_len[dg],
                                     image->debug_pcrels,
                                     image->debug_pcrel_count, dg,
                                     lay.base + extra_dbg_off[dg], NULL);
                if (rc != ELF_EXEC_OK) {
                    free(copy);
                    goto cleanup;
                }
                extra_dbg_mut[dg] = copy;
                extra_dbg_data[dg] = copy;
            }
        }
        if (eh_hdr_gen != NULL && extra_dbg_idx[DBG_EH_FRAME] != 0u &&
            extra_dbg_idx[DBG_EH_FRAME_HDR] != 0u) {
            uint64_t eh_vaddr = lay.base + extra_dbg_off[DBG_EH_FRAME];
            uint64_t hdr_vaddr = lay.base + extra_dbg_off[DBG_EH_FRAME_HDR];
            uint8_t *rebuilt = NULL;
            size_t rebuilt_len = 0u;
            if (dwarf_eh_frame_hdr_build(extra_dbg_data[DBG_EH_FRAME],
                                         extra_dbg_len[DBG_EH_FRAME],
                                         eh_vaddr, hdr_vaddr, &rebuilt,
                                         &rebuilt_len) != 0 ||
                rebuilt == NULL || rebuilt_len != eh_hdr_gen_len) {
                free(rebuilt);
                rc = ELF_EXEC_ERR_INVALID;
                goto cleanup;
            }
            free(eh_hdr_gen);
            eh_hdr_gen = rebuilt;
            extra_dbg_data[DBG_EH_FRAME_HDR] = eh_hdr_gen;
            sh[extra_dbg_idx[DBG_EH_FRAME]].addr = eh_vaddr;
            sh[extra_dbg_idx[DBG_EH_FRAME_HDR]].addr = hdr_vaddr;
        }
        if (image->pie) {
            dynstr_off = cursor;
            sh[dynstr_idx].offset = dynstr_off;
            rc = add_u64(cursor, 1u, &cursor);
            if (rc != ELF_EXEC_OK) {
                goto cleanup;
            }
        }
        shstr_off = cursor;
        sh[shstr_idx].offset = shstr_off;
        rc = add_u64(cursor, (uint64_t)shstr.len, &cursor);
        if (rc != ELF_EXEC_OK) {
            goto cleanup;
        }
        rc = align_up_u64(cursor, 8u, &shoff);
        if (rc != ELF_EXEC_OK) {
            goto cleanup;
        }
        rc = add_u64(shoff, (uint64_t)shnum * (uint64_t)ELF_SHDR_SIZE,
                     &total_len);
        if (rc != ELF_EXEC_OK) {
            goto cleanup;
        }
    }
    if (total_len > (uint64_t)SIZE_MAX) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto cleanup;
    }

    Buf out = { NULL, 0u, 0u };
    static const uint8_t ident[16] = {
        0x7fu, 'E', 'L', 'F', 2u, 1u, 1u, 0u,
        0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
    };
    uint64_t entry = lay.text_sec_vaddr;
    if (image->entry_mode == ELF_EXEC_ENTRY_EXPLICIT) {
        entry = lay.text_vaddr + (uint64_t)image->entry_offset;
    }
    rc = buf_put(&out, ident, sizeof ident);
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)(image->pie ? ET_DYN : ET_EXEC));
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, image->machine == ELF_EXEC_MACHINE_AARCH64
                              ? (uint16_t)EM_AARCH64
                              : (image->machine ==
                                         ELF_EXEC_MACHINE_RISCV64
                                     ? (uint16_t)EM_RISCV
                                     : (uint16_t)EM_X86_64));
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, 1u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, entry);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, (uint64_t)ELF_HDR_SIZE);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, shoff);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)ELF_HDR_SIZE);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)ELF_PHDR_SIZE);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)lay.phnum);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, want_sections ? (uint16_t)ELF_SHDR_SIZE : 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, want_sections ? (uint16_t)shnum : 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, want_sections ? (uint16_t)shstr_idx : 0u);
    }
    /* Program header 0: R+X. */
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, PT_LOAD);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, PF_R | PF_X);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.base);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.base);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.rx_end);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.rx_end);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, (uint64_t)ELF_PAGE_SIZE);
    }
    if (rc == ELF_EXEC_OK && lay.writable) {
        rc = buf_u32(&out, PT_LOAD);
        if (rc == ELF_EXEC_OK) {
            rc = buf_u32(&out, PF_R | PF_W);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.data_off);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.data_vaddr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.data_vaddr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.rw_filesz);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.rw_memsz);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, (uint64_t)ELF_PAGE_SIZE);
        }
    }
    if (rc == ELF_EXEC_OK && image->pie) {
        rc = buf_u32(&out, PT_DYNAMIC);
        if (rc == ELF_EXEC_OK) {
            rc = buf_u32(&out, PF_R | PF_W);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.dynamic_off);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.dynamic_vaddr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.dynamic_vaddr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.dynamic_size);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.dynamic_size);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, 8u);
        }
    }
    if (rc == ELF_EXEC_OK &&
        (image->tls_size > 0u || image->tls_tbss_size > 0u)) {
        rc = buf_u32(&out, PT_TLS);
        if (rc == ELF_EXEC_OK) rc = buf_u32(&out, PF_R);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&out, lay.tls_off);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&out, lay.tls_vaddr);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&out, lay.tls_vaddr);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&out, lay.tls_size);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&out, lay.tls_memsz);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&out, lay.tls_align);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.text_off);
    }
    if (rc == ELF_EXEC_OK &&
        image->entry_mode == ELF_EXEC_ENTRY_STARTUP_MAIN) {
        if (image->machine == ELF_EXEC_MACHINE_AARCH64) {
            uint8_t st[ELF_AARCH64_PIE_STARTUP_LEN];
            uint64_t main_addr =
                lay.text_vaddr + (uint64_t)image->main_offset;
            if (image->pie) {
                uint64_t init_addr =
                    image->init_defined
                        ? lay.text_vaddr + (uint64_t)image->init_offset
                        : 0u;
                rc = aarch64_pie_startup_build(st, &lay, main_addr,
                                               init_addr);
            } else {
                uint64_t init_addr =
                    image->init_defined
                        ? lay.text_vaddr + (uint64_t)image->init_offset
                        : 0u;
                rc = aarch64_startup_build(st, &lay, main_addr, init_addr);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, st, image->pie
                                        ? (size_t)ELF_AARCH64_PIE_STARTUP_LEN
                                        : (size_t)ELF_AARCH64_STARTUP_LEN);
            }
        } else if (image->machine == ELF_EXEC_MACHINE_RISCV64) {
            uint8_t st[ELF_RISCV_PIE_STARTUP_LEN];
            uint64_t main_addr =
                lay.text_vaddr + (uint64_t)image->main_offset;
            uint64_t init_addr =
                image->init_defined
                    ? lay.text_vaddr + (uint64_t)image->init_offset
                    : 0u;
            if (image->pie) {
                rc = riscv_pie_startup_build(st, &lay, main_addr, init_addr);
            } else {
                rc = riscv_startup_build(st, &lay, main_addr, init_addr);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, st, image->pie
                                        ? (size_t)ELF_RISCV_PIE_STARTUP_LEN
                                        : (size_t)ELF_RISCV_STARTUP_LEN);
            }
        } else if (image->pie) {
            uint8_t st[ELF_PIE_STARTUP_LEN];
            uint64_t main_addr =
                lay.text_vaddr + (uint64_t)image->main_offset;
            rc = pie_startup_build(st, &lay, main_addr);
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, st, sizeof st);
            }
        } else {
            uint8_t st[sizeof k_startup_template];
            memcpy(st, k_startup_template, sizeof st);
            int64_t disp = (int64_t)lay.startup_len +
                           (int64_t)image->main_offset - 15;
            if (disp > (int64_t)INT32_MAX || disp < (int64_t)INT32_MIN) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
            } else {
                wr_u32(st + 11u, (uint32_t)(int32_t)disp);
                rc = buf_put(&out, st, sizeof st);
            }
        }
    }
    if (rc == ELF_EXEC_OK && image->text_size > 0u) {
        rc = buf_put(&out, image->text, image->text_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.rodata_off);
    }
    if (rc == ELF_EXEC_OK && image->rodata_size > 0u) {
        rc = buf_put(&out, image->rodata, image->rodata_size);
    }
    if (rc == ELF_EXEC_OK && image->pie) {
        rc = buf_pad_to(&out, lay.rela_off);
        if (rc == ELF_EXEC_OK && rela.len > 0u) {
            rc = buf_put(&out, rela.data, rela.len);
        }
    }
    if (rc == ELF_EXEC_OK && lay.writable) {
        rc = buf_pad_to(&out, lay.data_off);
        if (rc == ELF_EXEC_OK && image->data_size > 0u) {
            rc = buf_put(&out, image->data, image->data_size);
        }
        if (rc == ELF_EXEC_OK && image->pie) {
            rc = buf_pad_to(&out, lay.dynamic_off);
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, dynamic.data, dynamic.len);
            }
        }
        if (rc == ELF_EXEC_OK && image->tls_size > 0u) {
            rc = buf_pad_to(&out, lay.tls_off);
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, image->tls_data, image->tls_size);
            }
        }
    }
    if (rc == ELF_EXEC_OK && want_sections) {
        if (want_symbols) {
            rc = buf_pad_to(&out, symtab_off);
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, symtab.data, symtab.len);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_pad_to(&out, strtab_off);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, strtab.data, strtab.len);
            }
        }
        if (rc == ELF_EXEC_OK && want_debug) {
            rc = buf_pad_to(&out, debug_off);
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, debug.data, debug.len);
            }
        }
        for (int dg = 0; rc == ELF_EXEC_OK && dg < DBG_COUNT; dg++) {
            if (extra_dbg_idx[dg] != 0u) {
                rc = buf_pad_to(&out, extra_dbg_off[dg]);
                if (rc == ELF_EXEC_OK) {
                    rc = buf_put(&out, extra_dbg_data[dg], extra_dbg_len[dg]);
                }
            }
        }
        if (rc == ELF_EXEC_OK && image->pie) {
            rc = buf_pad_to(&out, dynstr_off);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u8(&out, 0u);
            }
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_pad_to(&out, shstr_off);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_put(&out, shstr.data, shstr.len);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_pad_to(&out, shoff);
        }
        for (uint32_t i = 0; rc == ELF_EXEC_OK && i < shnum; i++) {
            rc = buf_shdr(&out, &sh[i]);
        }
    }
    if (rc == ELF_EXEC_OK && (uint64_t)out.len != total_len) {
        rc = ELF_EXEC_ERR_INVALID;
    }
    if (rc != ELF_EXEC_OK) {
        buf_free(&out);
        goto cleanup;
    }
    *out_buf = out.data;
    *out_len = out.len;
cleanup:
    buf_free(&symtab);
    buf_free(&strtab);
    buf_free(&debug);
    buf_free(&rela);
    buf_free(&dynamic);
    buf_free(&shstr);
    free(eh_hdr_gen);
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        free(extra_dbg_mut[dg]);
    }
    return rc;
}

void elf_exec_free(uint8_t *buf)
{
    free(buf);
}

const char *elf_reloc_type_name_for_machine(int machine, uint32_t type)
{
    if (machine == ELF_EXEC_MACHINE_RISCV64) {
        switch (type) {
        case R_RISCV_NONE: return "R_RISCV_NONE";
        case R_RISCV_32: return "R_RISCV_32";
        case R_RISCV_64: return "R_RISCV_64";
        case R_RISCV_RELATIVE: return "R_RISCV_RELATIVE";
        case R_RISCV_COPY: return "R_RISCV_COPY";
        case R_RISCV_JUMP_SLOT: return "R_RISCV_JUMP_SLOT";
        case R_RISCV_TLS_DTPMOD32: return "R_RISCV_TLS_DTPMOD32";
        case R_RISCV_TLS_DTPMOD64: return "R_RISCV_TLS_DTPMOD64";
        case R_RISCV_TLS_DTPREL32: return "R_RISCV_TLS_DTPREL32";
        case R_RISCV_TLS_DTPREL64: return "R_RISCV_TLS_DTPREL64";
        case R_RISCV_TLS_TPREL32: return "R_RISCV_TLS_TPREL32";
        case R_RISCV_TLS_TPREL64: return "R_RISCV_TLS_TPREL64";
        case R_RISCV_TLSDESC: return "R_RISCV_TLSDESC";
        case R_RISCV_BRANCH: return "R_RISCV_BRANCH";
        case R_RISCV_JAL: return "R_RISCV_JAL";
        case R_RISCV_CALL: return "R_RISCV_CALL";
        case R_RISCV_CALL_PLT: return "R_RISCV_CALL_PLT";
        case R_RISCV_GOT_HI20: return "R_RISCV_GOT_HI20";
        case R_RISCV_TLS_GOT_HI20: return "R_RISCV_TLS_GOT_HI20";
        case R_RISCV_TLS_GD_HI20: return "R_RISCV_TLS_GD_HI20";
        case R_RISCV_PCREL_HI20: return "R_RISCV_PCREL_HI20";
        case R_RISCV_PCREL_LO12_I: return "R_RISCV_PCREL_LO12_I";
        case R_RISCV_PCREL_LO12_S: return "R_RISCV_PCREL_LO12_S";
        case R_RISCV_HI20: return "R_RISCV_HI20";
        case R_RISCV_LO12_I: return "R_RISCV_LO12_I";
        case R_RISCV_LO12_S: return "R_RISCV_LO12_S";
        case R_RISCV_TPREL_HI20: return "R_RISCV_TPREL_HI20";
        case R_RISCV_TPREL_LO12_I: return "R_RISCV_TPREL_LO12_I";
        case R_RISCV_TPREL_LO12_S: return "R_RISCV_TPREL_LO12_S";
        case R_RISCV_TPREL_ADD: return "R_RISCV_TPREL_ADD";
        case R_RISCV_ADD8: return "R_RISCV_ADD8";
        case R_RISCV_ADD16: return "R_RISCV_ADD16";
        case R_RISCV_ADD32: return "R_RISCV_ADD32";
        case R_RISCV_ADD64: return "R_RISCV_ADD64";
        case R_RISCV_SUB8: return "R_RISCV_SUB8";
        case R_RISCV_SUB16: return "R_RISCV_SUB16";
        case R_RISCV_SUB32: return "R_RISCV_SUB32";
        case R_RISCV_SUB64: return "R_RISCV_SUB64";
        case R_RISCV_GOT32_PCREL: return "R_RISCV_GOT32_PCREL";
        case R_RISCV_ALIGN: return "R_RISCV_ALIGN";
        case R_RISCV_RVC_BRANCH: return "R_RISCV_RVC_BRANCH";
        case R_RISCV_RVC_JUMP: return "R_RISCV_RVC_JUMP";
        case R_RISCV_RVC_LUI: return "R_RISCV_RVC_LUI";
        case R_RISCV_GPREL_I: return "R_RISCV_GPREL_I";
        case R_RISCV_GPREL_S: return "R_RISCV_GPREL_S";
        case R_RISCV_TPREL_I: return "R_RISCV_TPREL_I";
        case R_RISCV_TPREL_S: return "R_RISCV_TPREL_S";
        case R_RISCV_RELAX: return "R_RISCV_RELAX";
        case R_RISCV_SUB6: return "R_RISCV_SUB6";
        case R_RISCV_SET6: return "R_RISCV_SET6";
        case R_RISCV_SET8: return "R_RISCV_SET8";
        case R_RISCV_SET16: return "R_RISCV_SET16";
        case R_RISCV_SET32: return "R_RISCV_SET32";
        case R_RISCV_32_PCREL: return "R_RISCV_32_PCREL";
        case R_RISCV_IRELATIVE: return "R_RISCV_IRELATIVE";
        case R_RISCV_PLT32: return "R_RISCV_PLT32";
        case R_RISCV_SET_ULEB128: return "R_RISCV_SET_ULEB128";
        case R_RISCV_SUB_ULEB128: return "R_RISCV_SUB_ULEB128";
        case R_RISCV_TLSDESC_HI20: return "R_RISCV_TLSDESC_HI20";
        case R_RISCV_TLSDESC_LOAD_LO12: return "R_RISCV_TLSDESC_LOAD_LO12";
        case R_RISCV_TLSDESC_ADD_LO12: return "R_RISCV_TLSDESC_ADD_LO12";
        case R_RISCV_TLSDESC_CALL: return "R_RISCV_TLSDESC_CALL";
        default: return "R_RISCV_UNKNOWN";
        }
    }
    if (machine != ELF_EXEC_MACHINE_AARCH64) {
        return elf_reloc_type_name(type);
    }
    switch (type) {
    case R_AARCH64_NONE:
        return "R_AARCH64_NONE";
    case R_AARCH64_ABS64:
        return "R_AARCH64_ABS64";
    case R_AARCH64_ABS32:
        return "R_AARCH64_ABS32";
    case R_AARCH64_ABS16:
        return "R_AARCH64_ABS16";
    case R_AARCH64_PREL64:
        return "R_AARCH64_PREL64";
    case R_AARCH64_PREL32:
        return "R_AARCH64_PREL32";
    case R_AARCH64_PREL16:
        return "R_AARCH64_PREL16";
    case R_AARCH64_MOVW_UABS_G0:
        return "R_AARCH64_MOVW_UABS_G0";
    case R_AARCH64_MOVW_UABS_G0_NC:
        return "R_AARCH64_MOVW_UABS_G0_NC";
    case R_AARCH64_MOVW_UABS_G1:
        return "R_AARCH64_MOVW_UABS_G1";
    case R_AARCH64_MOVW_UABS_G1_NC:
        return "R_AARCH64_MOVW_UABS_G1_NC";
    case R_AARCH64_MOVW_UABS_G2:
        return "R_AARCH64_MOVW_UABS_G2";
    case R_AARCH64_MOVW_UABS_G2_NC:
        return "R_AARCH64_MOVW_UABS_G2_NC";
    case R_AARCH64_MOVW_UABS_G3:
        return "R_AARCH64_MOVW_UABS_G3";
    case R_AARCH64_MOVW_SABS_G0:
        return "R_AARCH64_MOVW_SABS_G0";
    case R_AARCH64_MOVW_SABS_G1:
        return "R_AARCH64_MOVW_SABS_G1";
    case R_AARCH64_MOVW_SABS_G2:
        return "R_AARCH64_MOVW_SABS_G2";
    case R_AARCH64_LD_PREL_LO19:
        return "R_AARCH64_LD_PREL_LO19";
    case R_AARCH64_ADR_PREL_LO21:
        return "R_AARCH64_ADR_PREL_LO21";
    case R_AARCH64_ADR_PREL_PG_HI21:
        return "R_AARCH64_ADR_PREL_PG_HI21";
    case R_AARCH64_ADR_PREL_PG_HI21_NC:
        return "R_AARCH64_ADR_PREL_PG_HI21_NC";
    case R_AARCH64_ADD_ABS_LO12_NC:
        return "R_AARCH64_ADD_ABS_LO12_NC";
    case R_AARCH64_LDST8_ABS_LO12_NC:
        return "R_AARCH64_LDST8_ABS_LO12_NC";
    case R_AARCH64_LDST16_ABS_LO12_NC:
        return "R_AARCH64_LDST16_ABS_LO12_NC";
    case R_AARCH64_LDST32_ABS_LO12_NC:
        return "R_AARCH64_LDST32_ABS_LO12_NC";
    case R_AARCH64_LDST64_ABS_LO12_NC:
        return "R_AARCH64_LDST64_ABS_LO12_NC";
    case R_AARCH64_LDST128_ABS_LO12_NC:
        return "R_AARCH64_LDST128_ABS_LO12_NC";
    case R_AARCH64_TLSGD_ADR_PREL21:
        return "R_AARCH64_TLSGD_ADR_PREL21";
    case R_AARCH64_TLSGD_ADR_PAGE21:
        return "R_AARCH64_TLSGD_ADR_PAGE21";
    case R_AARCH64_TLSGD_ADD_LO12_NC:
        return "R_AARCH64_TLSGD_ADD_LO12_NC";
    case R_AARCH64_TLSLD_ADR_PREL21:
        return "R_AARCH64_TLSLD_ADR_PREL21";
    case R_AARCH64_TLSLD_ADR_PAGE21:
        return "R_AARCH64_TLSLD_ADR_PAGE21";
    case R_AARCH64_TLSLD_ADD_LO12_NC:
        return "R_AARCH64_TLSLD_ADD_LO12_NC";
    case R_AARCH64_TLSLD_LD_PREL19:
        return "R_AARCH64_TLSLD_LD_PREL19";
    case R_AARCH64_TLSLD_ADD_DTPREL_HI12:
        return "R_AARCH64_TLSLD_ADD_DTPREL_HI12";
    case R_AARCH64_TLSLD_ADD_DTPREL_LO12:
        return "R_AARCH64_TLSLD_ADD_DTPREL_LO12";
    case R_AARCH64_TLSLD_ADD_DTPREL_LO12_NC:
        return "R_AARCH64_TLSLD_ADD_DTPREL_LO12_NC";
    case R_AARCH64_TLSLD_LDST8_DTPREL_LO12:
        return "R_AARCH64_TLSLD_LDST8_DTPREL_LO12";
    case R_AARCH64_TLSLD_LDST8_DTPREL_LO12_NC:
        return "R_AARCH64_TLSLD_LDST8_DTPREL_LO12_NC";
    case R_AARCH64_TLSLD_LDST16_DTPREL_LO12:
        return "R_AARCH64_TLSLD_LDST16_DTPREL_LO12";
    case R_AARCH64_TLSLD_LDST16_DTPREL_LO12_NC:
        return "R_AARCH64_TLSLD_LDST16_DTPREL_LO12_NC";
    case R_AARCH64_TLSLD_LDST32_DTPREL_LO12:
        return "R_AARCH64_TLSLD_LDST32_DTPREL_LO12";
    case R_AARCH64_TLSLD_LDST32_DTPREL_LO12_NC:
        return "R_AARCH64_TLSLD_LDST32_DTPREL_LO12_NC";
    case R_AARCH64_TLSLD_LDST64_DTPREL_LO12:
        return "R_AARCH64_TLSLD_LDST64_DTPREL_LO12";
    case R_AARCH64_TLSLD_LDST64_DTPREL_LO12_NC:
        return "R_AARCH64_TLSLD_LDST64_DTPREL_LO12_NC";
    case R_AARCH64_TLSLD_LDST128_DTPREL_LO12:
        return "R_AARCH64_TLSLD_LDST128_DTPREL_LO12";
    case R_AARCH64_TLSLD_LDST128_DTPREL_LO12_NC:
        return "R_AARCH64_TLSLD_LDST128_DTPREL_LO12_NC";
    case R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21:
        return "R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21";
    case R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC:
        return "R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC";
    case R_AARCH64_TLSIE_LD_GOTTPREL_PREL19:
        return "R_AARCH64_TLSIE_LD_GOTTPREL_PREL19";
    case R_AARCH64_TLSLE_MOVW_TPREL_G2:
        return "R_AARCH64_TLSLE_MOVW_TPREL_G2";
    case R_AARCH64_TLSLE_MOVW_TPREL_G1:
        return "R_AARCH64_TLSLE_MOVW_TPREL_G1";
    case R_AARCH64_TLSLE_MOVW_TPREL_G1_NC:
        return "R_AARCH64_TLSLE_MOVW_TPREL_G1_NC";
    case R_AARCH64_TLSLE_MOVW_TPREL_G0:
        return "R_AARCH64_TLSLE_MOVW_TPREL_G0";
    case R_AARCH64_TLSLE_MOVW_TPREL_G0_NC:
        return "R_AARCH64_TLSLE_MOVW_TPREL_G0_NC";
    case R_AARCH64_TLSLE_ADD_TPREL_HI12:
        return "R_AARCH64_TLSLE_ADD_TPREL_HI12";
    case R_AARCH64_TLSLE_ADD_TPREL_LO12:
        return "R_AARCH64_TLSLE_ADD_TPREL_LO12";
    case R_AARCH64_TLSLE_ADD_TPREL_LO12_NC:
        return "R_AARCH64_TLSLE_ADD_TPREL_LO12_NC";
    case R_AARCH64_TLSLE_LDST8_TPREL_LO12:
        return "R_AARCH64_TLSLE_LDST8_TPREL_LO12";
    case R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC:
        return "R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC";
    case R_AARCH64_TLSLE_LDST16_TPREL_LO12:
        return "R_AARCH64_TLSLE_LDST16_TPREL_LO12";
    case R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC:
        return "R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC";
    case R_AARCH64_TLSLE_LDST32_TPREL_LO12:
        return "R_AARCH64_TLSLE_LDST32_TPREL_LO12";
    case R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC:
        return "R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC";
    case R_AARCH64_TLSLE_LDST64_TPREL_LO12:
        return "R_AARCH64_TLSLE_LDST64_TPREL_LO12";
    case R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC:
        return "R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC";
    case R_AARCH64_TLSLE_LDST128_TPREL_LO12:
        return "R_AARCH64_TLSLE_LDST128_TPREL_LO12";
    case R_AARCH64_TLSLE_LDST128_TPREL_LO12_NC:
        return "R_AARCH64_TLSLE_LDST128_TPREL_LO12_NC";
    case R_AARCH64_TLSDESC_LD_PREL19:
        return "R_AARCH64_TLSDESC_LD_PREL19";
    case R_AARCH64_TLSDESC_ADR_PREL21:
        return "R_AARCH64_TLSDESC_ADR_PREL21";
    case R_AARCH64_TLSDESC_ADR_PAGE21:
        return "R_AARCH64_TLSDESC_ADR_PAGE21";
    case R_AARCH64_TLSDESC_LD64_LO12:
        return "R_AARCH64_TLSDESC_LD64_LO12";
    case R_AARCH64_TLSDESC_ADD_LO12:
        return "R_AARCH64_TLSDESC_ADD_LO12";
    case R_AARCH64_TLSDESC_LDR:
        return "R_AARCH64_TLSDESC_LDR";
    case R_AARCH64_TLSDESC_ADD:
        return "R_AARCH64_TLSDESC_ADD";
    case R_AARCH64_TLSDESC_CALL:
        return "R_AARCH64_TLSDESC_CALL";
    case R_AARCH64_TLS_DTPMOD:
        return "R_AARCH64_TLS_DTPMOD";
    case R_AARCH64_TLS_DTPREL:
        return "R_AARCH64_TLS_DTPREL";
    case R_AARCH64_TLS_TPREL:
        return "R_AARCH64_TLS_TPREL";
    case R_AARCH64_TLSDESC:
        return "R_AARCH64_TLSDESC";
    case R_AARCH64_TSTBR14:
        return "R_AARCH64_TSTBR14";
    case R_AARCH64_CONDBR19:
        return "R_AARCH64_CONDBR19";
    case R_AARCH64_JUMP26:
        return "R_AARCH64_JUMP26";
    case R_AARCH64_CALL26:
        return "R_AARCH64_CALL26";
    case R_AARCH64_MOVW_PREL_G0:
        return "R_AARCH64_MOVW_PREL_G0";
    case R_AARCH64_MOVW_PREL_G0_NC:
        return "R_AARCH64_MOVW_PREL_G0_NC";
    case R_AARCH64_MOVW_PREL_G1:
        return "R_AARCH64_MOVW_PREL_G1";
    case R_AARCH64_MOVW_PREL_G1_NC:
        return "R_AARCH64_MOVW_PREL_G1_NC";
    case R_AARCH64_MOVW_PREL_G2:
        return "R_AARCH64_MOVW_PREL_G2";
    case R_AARCH64_MOVW_PREL_G2_NC:
        return "R_AARCH64_MOVW_PREL_G2_NC";
    case R_AARCH64_MOVW_PREL_G3:
        return "R_AARCH64_MOVW_PREL_G3";
    case R_AARCH64_GOTREL64:
        return "R_AARCH64_GOTREL64";
    case R_AARCH64_GOTREL32:
        return "R_AARCH64_GOTREL32";
    case R_AARCH64_GOT_LD_PREL19:
        return "R_AARCH64_GOT_LD_PREL19";
    case R_AARCH64_ADR_GOT_PAGE:
        return "R_AARCH64_ADR_GOT_PAGE";
    case R_AARCH64_LD64_GOT_LO12_NC:
        return "R_AARCH64_LD64_GOT_LO12_NC";
    case R_AARCH64_LD64_GOTPAGE_LO15:
        return "R_AARCH64_LD64_GOTPAGE_LO15";
    case R_AARCH64_RELATIVE:
        return "R_AARCH64_RELATIVE";
    case R_AARCH64_GLOB_DAT:
        return "R_AARCH64_GLOB_DAT";
    case R_AARCH64_JUMP_SLOT:
        return "R_AARCH64_JUMP_SLOT";
    default:
        return "R_AARCH64_UNKNOWN";
    }
}

const char *elf_reloc_type_name(uint32_t type)
{
    switch (type) {
    case R_X86_64_NONE:
        return "R_X86_64_NONE";
    case R_X86_64_64:
        return "R_X86_64_64";
    case R_X86_64_PC32:
        return "R_X86_64_PC32";
    case R_X86_64_PLT32:
        return "R_X86_64_PLT32";
    case R_X86_64_GOTPCREL:
        return "R_X86_64_GOTPCREL";
    case R_X86_64_32:
        return "R_X86_64_32";
    case R_X86_64_32S:
        return "R_X86_64_32S";
    case R_X86_64_PC64:
        return "R_X86_64_PC64";
    case R_X86_64_GOTPCRELX:
        return "R_X86_64_GOTPCRELX";
    case R_X86_64_REX_GOTPCRELX:
        return "R_X86_64_REX_GOTPCRELX";
    case R_X86_64_DTPMOD64:
        return "R_X86_64_DTPMOD64";
    case R_X86_64_DTPOFF64:
        return "R_X86_64_DTPOFF64";
    case R_X86_64_TPOFF64:
        return "R_X86_64_TPOFF64";
    case R_X86_64_TLSGD:
        return "R_X86_64_TLSGD";
    case R_X86_64_TLSLD:
        return "R_X86_64_TLSLD";
    case R_X86_64_DTPOFF32:
        return "R_X86_64_DTPOFF32";
    case R_X86_64_GOTTPOFF:
        return "R_X86_64_GOTTPOFF";
    case R_X86_64_TPOFF32:
        return "R_X86_64_TPOFF32";
    case R_X86_64_GOTPC32_TLSDESC:
        return "R_X86_64_GOTPC32_TLSDESC";
    case R_X86_64_TLSDESC_CALL:
        return "R_X86_64_TLSDESC_CALL";
    case R_X86_64_TLSDESC:
        return "R_X86_64_TLSDESC";
    default:
        return "R_X86_64_UNKNOWN";
    }
}

/* Linker implementation follows. */

/* --------------------------------------------------------------------- */
/* Built-in static linker: parsed input model                             */
/* --------------------------------------------------------------------- */

typedef struct LinkSection LinkSection;
struct LinkSection {
    int group; /* >=0 merged group, -1 ignored */
    uint64_t out_off;
    uint64_t orig_off; /* pre-GC merged offset */
    uint64_t size;
    uint64_t align;
    uint32_t sh_type;
    uint32_t sh_flags;
    uint32_t sh_link;
    uint32_t sh_info;
    uint64_t sh_entsize;
    uint64_t file_off;
    const uint8_t *data;
    const char *name;
    uint8_t alive; /* GC liveness; 1 when GC is disabled */
    uint8_t icf_folded;  /* folded into icf_rep by ICF */
    LinkSection *icf_rep; /* representative section when folded */
    int dbg_group;       /* >=0 merged debug/unwind bucket, -1 otherwise */
    uint64_t dbg_out_off;
};

typedef struct {
    const char *name;
    uint8_t bind;
    uint8_t type;
    uint8_t other;
    uint16_t shndx;
    int group; /* >=0 defined in group; -1 undef/unallocated; -2 ignored section */
    int dbg_group; /* >=0 defined in merged debug/unwind bucket, -1 otherwise */
    int is_abs;
    int is_undef;
    int is_common;
    int global_index;
    uint64_t value; /* mapped group offset, absolute value, or 0 */
    uint64_t size;
    uint64_t common_align;
    uint32_t section_index; /* input section index or UINT32_MAX */
    uint8_t alive;          /* GC liveness; 1 when GC is disabled */
    uint16_t version;       /* ELF symbol version index (versym) */
    uint8_t has_version;
    const char *ver_name;   /* named version (from @VER or .gnu.version_d/r) */
    const char *ver_file;   /* library name if from .gnu.version_r */
    uint8_t ver_is_need;
    uint8_t ver_hidden;     /* 1 = non-default defined version (VERSYM_HIDDEN) */
    uint8_t has_ver_name;
} LinkSym;

typedef struct {
    const uint8_t *data;
    size_t size;
    const char *name;
    LinkSection *sections;
    size_t section_count;
    LinkSym *syms;
    size_t sym_count;
    int has_symtab;
    uint32_t symtab_sec;
    uint32_t strtab_sec;
    const uint8_t *strtab;
    size_t strtab_len;
    uint32_t *sym_to_out; /* used for relocatable output */
} LinkObj;

typedef struct {
    const char *name;
    uint8_t bind;
    uint8_t type;
    uint8_t other;
    int defined;
    int kind; /* 1 group, 2 absolute */
    int group;
    uint64_t value;
    uint64_t size;
    int is_common;
    uint64_t common_align;
    uint8_t def_bind;
    uint32_t out_index;
    size_t def_obj;        /* object index of group definition */
    uint32_t def_section;  /* input section index of group definition */
    uint8_t alive;         /* GC liveness */
    uint16_t version;
    uint8_t has_version;
    const char *ver_name;
    const char *ver_file;
    uint8_t ver_is_need;
    uint8_t ver_hidden;
    uint8_t has_ver_name;
    size_t alias_target;   /* SIZE_MAX unless resolved to versioned default */
} GlobalSym;

typedef struct {
    const char *name;
    uint16_t flags;
    uint16_t ndx;
    const char **parents;
    size_t parent_count;
    size_t parent_cap;
} VerDefRec;

typedef struct {
    VerDefRec *items;
    size_t count;
    size_t cap;
    int saw_verdef_section;
    const char *base_name;
} VerDefList;

typedef struct {
    const char *name;
    uint16_t flags;
    uint16_t ndx;
} VerNeedAuxRec;

typedef struct {
    const char *file;
    VerNeedAuxRec *aux;
    size_t aux_count;
    size_t aux_cap;
} VerNeedFileRec;

typedef struct {
    VerNeedFileRec *items;
    size_t count;
    size_t cap;
    int saw_verneed_section;
} VerNeedList;

typedef struct {
    GlobalSym *items;
    size_t count;
    size_t cap;
} GlobalVec;

typedef struct {
    int group;
    uint64_t offset;       /* merged offset of relocation site */
    uint64_t input_offset; /* offset within source input section */
    size_t obj_index;      /* object owning the relocation site */
    uint32_t src_section;  /* source input section index */
    uint32_t sym_index;
    uint32_t type;
    int64_t addend;
} LinkReloc;

typedef struct {
    LinkReloc *items;
    size_t count;
    size_t cap;
} RelocVec;

typedef struct {
    uint64_t group_size[GRP_COUNT];
    uint64_t group_align[GRP_COUNT];
    LinkObj *objs;
    size_t obj_count;
    GlobalVec globals;
    RelocVec relocs[GRP_COUNT];
    uint64_t dbg_size[DBG_COUNT];
    RelocVec dbg_relocs[DBG_COUNT];
    ElfExecDbgPcrel *dbg_pcrels;
    size_t dbg_pcrel_count;
    size_t dbg_pcrel_cap;
    int arch; /* 0 = unset, otherwise EM_X86_64, EM_AARCH64 or EM_RISCV */
    uint64_t tls_memsz;
    uint64_t tls_align;
    uint64_t tls_tbss_off;
    uint64_t tls_tbss_size;
    VerDefList verdefs;
    VerNeedList verneeds;
} LinkCtx;

static void verdef_list_free(VerDefList *vl)
{
    if (vl == NULL) {
        return;
    }
    for (size_t i = 0; i < vl->count; i++) {
        free(vl->items[i].parents);
    }
    free(vl->items);
    memset(vl, 0, sizeof *vl);
}

static void verneed_list_free(VerNeedList *vl)
{
    if (vl == NULL) {
        return;
    }
    for (size_t i = 0; i < vl->count; i++) {
        free(vl->items[i].aux);
    }
    free(vl->items);
    memset(vl, 0, sizeof *vl);
}

static int verdef_list_add(VerDefList *vl, const char *name, uint16_t flags,
                           const char *const *parents, size_t parent_count,
                           size_t *out_idx)
{
    if (name == NULL || name[0] == '\0') {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    size_t idx = SIZE_MAX;
    for (size_t i = 0; i < vl->count; i++) {
        if (strcmp(vl->items[i].name, name) == 0) {
            idx = i;
            break;
        }
    }
    if (idx == SIZE_MAX) {
        if (vl->count == vl->cap) {
            size_t ncap = vl->cap == 0u ? 8u : vl->cap * 2u;
            if (ncap < vl->cap || ncap > SIZE_MAX / sizeof(VerDefRec)) {
                return ELF_EXEC_ERR_NOMEM;
            }
            VerDefRec *p =
                (VerDefRec *)realloc(vl->items, ncap * sizeof(VerDefRec));
            if (p == NULL) {
                return ELF_EXEC_ERR_NOMEM;
            }
            vl->items = p;
            vl->cap = ncap;
        }
        idx = vl->count++;
        memset(&vl->items[idx], 0, sizeof vl->items[idx]);
        vl->items[idx].name = name;
        vl->items[idx].flags = flags;
    }
    VerDefRec *rec = &vl->items[idx];
    for (size_t pi = 0; pi < parent_count; pi++) {
        const char *pname = parents[pi];
        if (pname == NULL || pname[0] == '\0') {
            continue;
        }
        int exists = 0;
        for (size_t k = 0; k < rec->parent_count; k++) {
            if (strcmp(rec->parents[k], pname) == 0) {
                exists = 1;
                break;
            }
        }
        if (exists) {
            continue;
        }
        if (rec->parent_count == rec->parent_cap) {
            size_t ncap = rec->parent_cap == 0u ? 4u : rec->parent_cap * 2u;
            if (ncap < rec->parent_cap ||
                ncap > SIZE_MAX / sizeof(const char *)) {
                return ELF_EXEC_ERR_NOMEM;
            }
            const char **pp = (const char **)realloc(
                rec->parents, ncap * sizeof(const char *));
            if (pp == NULL) {
                return ELF_EXEC_ERR_NOMEM;
            }
            rec->parents = pp;
            rec->parent_cap = ncap;
        }
        rec->parents[rec->parent_count++] = pname;
    }
    if (out_idx != NULL) {
        *out_idx = idx;
    }
    return ELF_EXEC_OK;
}

static int verneed_list_add(VerNeedList *vl, const char *file,
                            const char *name, uint16_t flags,
                            size_t *out_file_idx, size_t *out_aux_idx)
{
    if (file == NULL || file[0] == '\0' || name == NULL || name[0] == '\0') {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    size_t fi = SIZE_MAX;
    for (size_t i = 0; i < vl->count; i++) {
        if (strcmp(vl->items[i].file, file) == 0) {
            fi = i;
            break;
        }
    }
    if (fi == SIZE_MAX) {
        if (vl->count == vl->cap) {
            size_t ncap = vl->cap == 0u ? 8u : vl->cap * 2u;
            if (ncap < vl->cap ||
                ncap > SIZE_MAX / sizeof(VerNeedFileRec)) {
                return ELF_EXEC_ERR_NOMEM;
            }
            VerNeedFileRec *p = (VerNeedFileRec *)realloc(
                vl->items, ncap * sizeof(VerNeedFileRec));
            if (p == NULL) {
                return ELF_EXEC_ERR_NOMEM;
            }
            vl->items = p;
            vl->cap = ncap;
        }
        fi = vl->count++;
        memset(&vl->items[fi], 0, sizeof vl->items[fi]);
        vl->items[fi].file = file;
    }
    VerNeedFileRec *frec = &vl->items[fi];
    size_t ai = SIZE_MAX;
    for (size_t j = 0; j < frec->aux_count; j++) {
        if (strcmp(frec->aux[j].name, name) == 0) {
            ai = j;
            if ((flags & VER_FLG_WEAK) == 0u) {
                frec->aux[j].flags =
                    (uint16_t)(frec->aux[j].flags & ~VER_FLG_WEAK);
            }
            break;
        }
    }
    if (ai == SIZE_MAX) {
        if (frec->aux_count == frec->aux_cap) {
            size_t ncap = frec->aux_cap == 0u ? 4u : frec->aux_cap * 2u;
            if (ncap < frec->aux_cap ||
                ncap > SIZE_MAX / sizeof(VerNeedAuxRec)) {
                return ELF_EXEC_ERR_NOMEM;
            }
            VerNeedAuxRec *ap = (VerNeedAuxRec *)realloc(
                frec->aux, ncap * sizeof(VerNeedAuxRec));
            if (ap == NULL) {
                return ELF_EXEC_ERR_NOMEM;
            }
            frec->aux = ap;
            frec->aux_cap = ncap;
        }
        ai = frec->aux_count++;
        memset(&frec->aux[ai], 0, sizeof frec->aux[ai]);
        frec->aux[ai].name = name;
        frec->aux[ai].flags = flags;
    }
    if (out_file_idx != NULL) {
        *out_file_idx = fi;
    }
    if (out_aux_idx != NULL) {
        *out_aux_idx = ai;
    }
    return ELF_EXEC_OK;
}

static uint16_t verdef_find_ndx(const VerDefList *vl, const char *name)
{
    if (vl == NULL || name == NULL) {
        return 0u;
    }
    for (size_t i = 0; i < vl->count; i++) {
        if (strcmp(vl->items[i].name, name) == 0) {
            return vl->items[i].ndx;
        }
    }
    return 0u;
}

static uint16_t verneed_find_ndx(const VerNeedList *vl, const char *file,
                                 const char *name)
{
    if (vl == NULL || name == NULL) {
        return 0u;
    }
    for (size_t i = 0; i < vl->count; i++) {
        if (file != NULL && strcmp(vl->items[i].file, file) != 0) {
            continue;
        }
        for (size_t j = 0; j < vl->items[i].aux_count; j++) {
            if (strcmp(vl->items[i].aux[j].name, name) == 0) {
                return vl->items[i].aux[j].ndx;
            }
        }
    }
    return 0u;
}

/* Split `sym`, `sym@VER`, or `sym@@VER`.  Returns 0 on valid syntax,
 * ELF_EXEC_ERR_BAD_ELF on malformed suffixes like `sym@` or `sym@@@V`. */
static int split_sym_version(const char *full, size_t *base_len,
                             const char **ver_out, int *is_default_out)
{
    *ver_out = NULL;
    *is_default_out = 0;
    if (full == NULL) {
        *base_len = 0u;
        return ELF_EXEC_OK;
    }
    const char *at = strchr(full, '@');
    if (at == NULL) {
        *base_len = strlen(full);
        return ELF_EXEC_OK;
    }
    if (at == full) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    *base_len = (size_t)(at - full);
    const char *v = at + 1;
    int is_def = 0;
    if (*v == '@') {
        is_def = 1;
        v++;
    }
    if (*v == '\0' || strchr(v, '@') != NULL) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    *ver_out = v;
    *is_default_out = is_def;
    return ELF_EXEC_OK;
}

static void ctx_free(LinkCtx *ctx)
{
    if (ctx == NULL) {
        return;
    }
    verdef_list_free(&ctx->verdefs);
    verneed_list_free(&ctx->verneeds);
    for (size_t i = 0; i < GRP_COUNT; i++) {
        free(ctx->relocs[i].items);
        ctx->relocs[i].items = NULL;
        ctx->relocs[i].count = 0u;
        ctx->relocs[i].cap = 0u;
    }
    for (size_t i = 0; i < DBG_COUNT; i++) {
        free(ctx->dbg_relocs[i].items);
        ctx->dbg_relocs[i].items = NULL;
        ctx->dbg_relocs[i].count = 0u;
        ctx->dbg_relocs[i].cap = 0u;
    }
    free(ctx->dbg_pcrels);
    ctx->dbg_pcrels = NULL;
    ctx->dbg_pcrel_count = 0u;
    ctx->dbg_pcrel_cap = 0u;
    free(ctx->globals.items);
    ctx->globals.items = NULL;
    ctx->globals.count = 0u;
    ctx->globals.cap = 0u;
    if (ctx->objs != NULL) {
        for (size_t i = 0; i < ctx->obj_count; i++) {
            free(ctx->objs[i].sections);
            free(ctx->objs[i].syms);
            free(ctx->objs[i].sym_to_out);
        }
        free(ctx->objs);
        ctx->objs = NULL;
    }
    ctx->obj_count = 0u;
}

static int reloc_push(RelocVec *v, const LinkReloc *r)
{
    if (v->count == v->cap) {
        size_t ncap = v->cap == 0u ? 32u : v->cap * 2u;
        if (ncap < v->cap || ncap > SIZE_MAX / sizeof(LinkReloc)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        LinkReloc *p =
            (LinkReloc *)realloc(v->items, ncap * sizeof(LinkReloc));
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        v->items = p;
        v->cap = ncap;
    }
    v->items[v->count++] = *r;
    return ELF_EXEC_OK;
}

static int get_cstr(const uint8_t *tab, size_t len, uint32_t off,
                    const char **out)
{
    if (tab == NULL || (size_t)off >= len) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const uint8_t *start = tab + off;
    const uint8_t *nul = (const uint8_t *)memchr(start, 0, len - (size_t)off);
    if (nul == NULL) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    *out = (const char *)start;
    return ELF_EXEC_OK;
}

static int read_shdr(const uint8_t *data, size_t size, uint64_t off,
                     Shdr *out)
{
    if (off > (uint64_t)size || (uint64_t)ELF_SHDR_SIZE > (uint64_t)size - off) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const uint8_t *p = data + (size_t)off;
    out->name = rd_u32(p);
    out->type = rd_u32(p + 4u);
    out->flags = rd_u64(p + 8u);
    out->addr = rd_u64(p + 16u);
    out->offset = rd_u64(p + 24u);
    out->size = rd_u64(p + 32u);
    out->link = rd_u32(p + 40u);
    out->info = rd_u32(p + 44u);
    out->addralign = rd_u64(p + 48u);
    out->entsize = rd_u64(p + 56u);
    return ELF_EXEC_OK;
}

static int section_name_matches(const char *name, const char *base)
{
    size_t n = strlen(base);
    if (strcmp(name, base) == 0) {
        return 1;
    }
    return strncmp(name, base, n) == 0 && name[n] == '.';
}

static int global_get_or_add(LinkCtx *ctx, const char *name, uint8_t bind,
                             uint8_t type, uint8_t other, size_t *out_idx)
{
    for (size_t i = 0; i < ctx->globals.count; i++) {
        if (strcmp(ctx->globals.items[i].name, name) == 0) {
            GlobalSym *g = &ctx->globals.items[i];
            if (bind != STB_WEAK) {
                g->bind = STB_GLOBAL;
            }
            if (g->type == STT_NOTYPE && type != STT_NOTYPE) {
                g->type = type;
            }
            if (g->other == 0u && other != 0u) {
                g->other = other;
            }
            *out_idx = i;
            return ELF_EXEC_OK;
        }
    }
    if (ctx->globals.count == ctx->globals.cap) {
        size_t ncap = ctx->globals.cap == 0u ? 32u : ctx->globals.cap * 2u;
        if (ncap < ctx->globals.cap ||
            ncap > SIZE_MAX / sizeof(GlobalSym)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        GlobalSym *p = (GlobalSym *)realloc(
            ctx->globals.items, ncap * sizeof(GlobalSym));
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        ctx->globals.items = p;
        ctx->globals.cap = ncap;
    }
    GlobalSym *g = &ctx->globals.items[ctx->globals.count];
    memset(g, 0, sizeof *g);
    g->name = name;
    g->bind = bind == STB_WEAK ? STB_WEAK : STB_GLOBAL;
    g->type = type;
    g->other = other;
    g->def_obj = SIZE_MAX;
    g->def_section = UINT32_MAX;
    g->alive = 1u;
    g->alias_target = SIZE_MAX;
    *out_idx = ctx->globals.count;
    ctx->globals.count++;
    return ELF_EXEC_OK;
}

static int update_global_definition(GlobalSym *g, int kind, int group,
                                    uint64_t value, uint64_t size,
                                    uint8_t bind, uint8_t type,
                                    size_t def_obj, uint32_t def_section)
{
    int new_strong = bind != STB_WEAK;
    if (type != STT_NOTYPE && g->type == STT_NOTYPE) {
        g->type = type;
    }
    if (!g->defined) {
        g->defined = 1;
        g->is_common = 0;
        g->kind = kind;
        g->group = group;
        g->value = value;
        g->size = size;
        g->def_bind = new_strong ? STB_GLOBAL : STB_WEAK;
        g->def_obj = def_obj;
        g->def_section = def_section;
        g->alive = 1u;
        return ELF_EXEC_OK;
    }
    if (g->is_common) {
        /* Any real definition overrides a common/tentative symbol. */
        g->is_common = 0;
        g->defined = 1;
        g->kind = kind;
        g->group = group;
        g->value = value;
        g->size = size;
        g->def_bind = new_strong ? STB_GLOBAL : STB_WEAK;
        g->def_obj = def_obj;
        g->def_section = def_section;
        g->alive = 1u;
        return ELF_EXEC_OK;
    }
    int old_strong = g->def_bind != STB_WEAK;
    if (new_strong && old_strong) {
        return ELF_EXEC_ERR_DUPLICATE;
    }
    if (new_strong && !old_strong) {
        g->kind = kind;
        g->group = group;
        g->value = value;
        g->size = size;
        g->def_bind = STB_GLOBAL;
        g->def_obj = def_obj;
        g->def_section = def_section;
        g->alive = 1u;
    }
    return ELF_EXEC_OK;
}

static int parse_object(LinkCtx *ctx, const ElfLinkObject *in, LinkObj *obj,
                        const ElfLinkOptions *opts)
{
    size_t obj_index = (size_t)(obj - ctx->objs);
    memset(obj, 0, sizeof *obj);
    if (in == NULL || in->data == NULL || in->size < ELF_HDR_SIZE) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const uint8_t *data = in->data;
    size_t size = in->size;
    obj->data = data;
    obj->size = size;
    obj->name = in->name;
    if (memcmp(data, "\x7f" "ELF", 4) != 0 || data[4] != 2u ||
        data[5] != 1u || data[6] != 1u) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    uint16_t machine = rd_u16(data + 18u);
    if (rd_u16(data + 16u) != (uint16_t)ET_REL ||
        (machine != (uint16_t)EM_X86_64 &&
         machine != (uint16_t)EM_AARCH64 &&
         machine != (uint16_t)EM_RISCV) ||
        rd_u32(data + 20u) != 1u) {
        return ELF_EXEC_ERR_UNSUPPORTED;
    }
    if (ctx->arch == 0) {
        ctx->arch = (int)machine;
    } else if (ctx->arch != (int)machine) {
        return ELF_EXEC_ERR_UNSUPPORTED;
    }
    if (rd_u16(data + 52u) != (uint16_t)ELF_HDR_SIZE) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    uint64_t shoff = rd_u64(data + 40u);
    uint32_t shentsize = rd_u16(data + 58u);
    uint32_t shnum = rd_u16(data + 60u);
    uint32_t shstrndx = rd_u16(data + 62u);
    if (shoff == 0u || shentsize != (uint32_t)ELF_SHDR_SIZE) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    if (shoff > (uint64_t)size ||
        (uint64_t)ELF_SHDR_SIZE > (uint64_t)size - shoff) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    Shdr sh0;
    int rc = read_shdr(data, size, shoff, &sh0);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (shnum == 0u) {
        if (sh0.size == 0u || sh0.size > (uint64_t)UINT32_MAX) {
            return ELF_EXEC_ERR_BAD_ELF;
        }
        shnum = (uint32_t)sh0.size;
    }
    if (shstrndx == (uint32_t)SHN_XINDEX) {
        shstrndx = sh0.link;
    }
    if (shnum == 0u || (uint64_t)shnum > (uint64_t)size / ELF_SHDR_SIZE) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    if ((uint64_t)shnum * (uint64_t)ELF_SHDR_SIZE >
        (uint64_t)size - shoff) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    if (shstrndx >= shnum) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    Shdr shstr_sh;
    rc = read_shdr(data, size,
                   shoff + (uint64_t)shstrndx * (uint64_t)ELF_SHDR_SIZE,
                   &shstr_sh);
    if (rc != ELF_EXEC_OK || shstr_sh.offset > (uint64_t)size ||
        shstr_sh.size > (uint64_t)size - shstr_sh.offset) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const uint8_t *shstr = data + (size_t)shstr_sh.offset;
    size_t shstr_len = (size_t)shstr_sh.size;

    obj->section_count = (size_t)shnum;
    obj->sections =
        (LinkSection *)calloc(obj->section_count, sizeof(LinkSection));
    if (obj->sections == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }
    for (size_t i = 0; i < obj->section_count; i++) {
        obj->sections[i].group = -1;
    }
    for (uint32_t i = 1u; i < shnum; i++) {
        Shdr sh;
        rc = read_shdr(data, size,
                       shoff + (uint64_t)i * (uint64_t)ELF_SHDR_SIZE, &sh);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        const char *name = "";
        rc = get_cstr(shstr, shstr_len, sh.name, &name);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        LinkSection *ls = &obj->sections[i];
        ls->group = -1;
        ls->dbg_group = -1;
        ls->size = sh.size;
        ls->align = sh.addralign == 0u ? 1u : sh.addralign;
        ls->sh_type = sh.type;
        ls->sh_flags = (uint32_t)sh.flags;
        ls->sh_link = sh.link;
        ls->sh_info = sh.info;
        ls->sh_entsize = sh.entsize;
        ls->file_off = sh.offset;
        ls->name = name;
        int group = -1;
        if ((sh.type == SHT_NOBITS || sh.type == SHT_PROGBITS) &&
            section_name_matches(name, ".bss")) {
            group = GRP_BSS;
        } else if (sh.type == SHT_PROGBITS &&
                   section_name_matches(name, ".tdata")) {
            group = GRP_TDATA;
        } else if (sh.type == SHT_NOBITS &&
                   section_name_matches(name, ".tbss")) {
            group = GRP_TBSS;
        } else if (sh.type == SHT_INIT_ARRAY ||
                   (sh.type == SHT_PROGBITS &&
                    (section_name_matches(name, ".init_array") ||
                     section_name_matches(name, ".ctors")))) {
            group = GRP_INIT_ARRAY;
        } else if (sh.type == SHT_FINI_ARRAY ||
                   (sh.type == SHT_PROGBITS &&
                    (section_name_matches(name, ".fini_array") ||
                     section_name_matches(name, ".dtors")))) {
            group = GRP_FINI_ARRAY;
        } else if (sh.type == SHT_PROGBITS) {
            if (section_name_matches(name, ".text")) {
                group = GRP_TEXT;
            } else if (section_name_matches(name, ".rodata")) {
                group = GRP_RODATA;
            } else if (section_name_matches(name, ".data")) {
                group = GRP_DATA;
            }
        }
        if (group < 0) {
            int dg = dbg_classify_section(name, sh.type);
            if (dg >= 0 && sh.size > 0u) {
                if (sh.offset > (uint64_t)size ||
                    sh.size > (uint64_t)size - sh.offset) {
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                uint64_t dalign = dbg_section_align(dg);
                uint64_t doff = 0u;
                rc = align_up_u64(ctx->dbg_size[dg], dalign, &doff);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
                if (sh.size > UINT64_MAX - doff) {
                    return ELF_EXEC_ERR_TOO_LARGE;
                }
                ls->dbg_group = dg;
                ls->dbg_out_off = doff;
                ls->data = data + (size_t)sh.offset;
                ctx->dbg_size[dg] = doff + sh.size;
            }
            continue;
        }
        if (!is_power_of_two(ls->align) ||
            ls->align > (1u << 24)) {
            return ELF_EXEC_ERR_UNSUPPORTED;
        }
        if (sh.type == SHT_PROGBITS || sh.type == SHT_INIT_ARRAY ||
            sh.type == SHT_FINI_ARRAY) {
            if (sh.offset > (uint64_t)size ||
                sh.size > (uint64_t)size - sh.offset) {
                return ELF_EXEC_ERR_BAD_ELF;
            }
            ls->data = data + (size_t)sh.offset;
        } else {
            ls->data = NULL;
        }
        uint64_t off = 0;
        rc = align_up_u64(ctx->group_size[group], ls->align, &off);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (ls->size > UINT64_MAX - off) {
            return ELF_EXEC_ERR_TOO_LARGE;
        }
        ls->group = group;
        ls->out_off = off;
        ls->orig_off = off;
        ls->alive = 1u;
        ctx->group_size[group] = off + ls->size;
        if (ls->align > ctx->group_align[group]) {
            ctx->group_align[group] = ls->align;
        }
    }

    obj->symtab_sec = UINT32_MAX;
    obj->strtab_sec = UINT32_MAX;
    for (uint32_t i = 1u; i < shnum; i++) {
        if (obj->sections[i].sh_type == SHT_SYMTAB) {
            if (obj->symtab_sec != UINT32_MAX) {
                return ELF_EXEC_ERR_UNSUPPORTED;
            }
            obj->symtab_sec = i;
        }
    }
    if (obj->symtab_sec == UINT32_MAX) {
        return ELF_EXEC_OK;
    }
    LinkSection *st = &obj->sections[obj->symtab_sec];
    if (st->sh_link == 0u || st->sh_link >= shnum) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    obj->strtab_sec = st->sh_link;
    LinkSection *strsec = &obj->sections[obj->strtab_sec];
    if (strsec->file_off > (uint64_t)size ||
        strsec->size > (uint64_t)size - strsec->file_off) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    obj->strtab = data + (size_t)strsec->file_off;
    obj->strtab_len = (size_t)strsec->size;
    if (st->sh_entsize != (uint64_t)ELF_SYM_SIZE) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    if (st->file_off > (uint64_t)size ||
        st->size > (uint64_t)size - st->file_off ||
        st->size % ELF_SYM_SIZE != 0u) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    size_t sym_count = (size_t)(st->size / ELF_SYM_SIZE);
    obj->syms = (LinkSym *)calloc(sym_count == 0u ? 1u : sym_count,
                                  sizeof(LinkSym));
    if (obj->syms == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }
    obj->sym_count = sym_count;
    obj->has_symtab = 1;
    for (size_t i = 0; i < sym_count; i++) {
        const uint8_t *p = data + (size_t)st->file_off +
                           i * (size_t)ELF_SYM_SIZE;
        uint32_t name_off = rd_u32(p);
        uint8_t info = p[4];
        uint8_t other = p[5];
        uint16_t shndx = rd_u16(p + 6u);
        uint64_t value = rd_u64(p + 8u);
        uint64_t sz = rd_u64(p + 16u);
        const char *name = "";
        if (name_off != 0u) {
            rc = get_cstr(obj->strtab, obj->strtab_len, name_off, &name);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
        }
        LinkSym *s = &obj->syms[i];
        memset(s, 0, sizeof *s);
        s->section_index = UINT32_MAX;
        s->alive = 1u;
        s->name = name;
        s->bind = (uint8_t)(info >> 4);
        s->type = (uint8_t)(info & 0x0fu);
        if (s->type == STT_GNU_IFUNC) {
            if (opts != NULL && opts->error_info != NULL) {
                opts->error_info->detail =
                    "STT_GNU_IFUNC symbols are unsupported";
            }
            return ELF_EXEC_ERR_UNSUPPORTED;
        }
        s->other = other;
        s->shndx = shndx;
        s->group = -1;
        s->dbg_group = -1;
        s->global_index = -1;
        s->size = sz;
        if (shndx == (uint16_t)SHN_UNDEF) {
            s->is_undef = 1;
        } else if (shndx == (uint16_t)SHN_ABS) {
            s->is_abs = 1;
            s->value = value;
        } else if (shndx == (uint16_t)SHN_COMMON) {
            s->is_common = 1;
            s->common_align = value == 0u ? 1u : value;
        } else if (shndx < shnum) {
            LinkSection *target = &obj->sections[shndx];
            if (target->group >= 0) {
                if (value > target->size) {
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                s->group = target->group;
                s->value = target->out_off + value;
                s->section_index = shndx;
            } else if (target->dbg_group >= 0) {
                if (value > target->size) {
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                s->group = -2;
                s->dbg_group = target->dbg_group;
                s->value = target->dbg_out_off + value;
                s->section_index = shndx;
            } else {
                s->group = -2;
            }
        } else {
            return ELF_EXEC_ERR_BAD_ELF;
        }
    }

    typedef struct {
        uint16_t input_ndx;
        uint8_t is_need;
        const char *file;
        const char *name;
    } ObjVerEntry;
    ObjVerEntry *obj_vers = NULL;
    size_t obj_ver_count = 0u;
    size_t obj_ver_cap = 0u;

    for (uint32_t vi = 1u; vi < shnum; vi++) {
        LinkSection *vs = &obj->sections[vi];
        if (vs->sh_type != SHT_GNU_VERDEF && vs->sh_type != SHT_GNU_VERNEED) {
            continue;
        }
        if (vs->file_off > (uint64_t)size ||
            vs->size > (uint64_t)size - vs->file_off) {
            free(obj_vers);
            return ELF_EXEC_ERR_BAD_ELF;
        }
        if (vs->sh_link == 0u || vs->sh_link >= shnum) {
            free(obj_vers);
            return ELF_EXEC_ERR_BAD_ELF;
        }
        LinkSection *vstr = &obj->sections[vs->sh_link];
        if (vstr->file_off > (uint64_t)size ||
            vstr->size > (uint64_t)size - vstr->file_off) {
            free(obj_vers);
            return ELF_EXEC_ERR_BAD_ELF;
        }
        const uint8_t *vstr_data = data + (size_t)vstr->file_off;
        size_t vstr_len = (size_t)vstr->size;
        const uint8_t *sec_base = data + (size_t)vs->file_off;
        size_t sec_len = (size_t)vs->size;
        if (vs->sh_type == SHT_GNU_VERDEF) {
            ctx->verdefs.saw_verdef_section = 1;
            size_t pos = 0u;
            size_t guard = 0u;
            while (pos < sec_len && sec_len - pos >= 20u) {
                if (++guard > 65536u) {
                    free(obj_vers);
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                const uint8_t *p = sec_base + pos;
                uint16_t vd_version = rd_u16(p);
                uint16_t vd_flags = rd_u16(p + 2u);
                uint16_t vd_ndx = rd_u16(p + 4u);
                uint16_t vd_cnt = rd_u16(p + 6u);
                uint32_t vd_aux = rd_u32(p + 12u);
                uint32_t vd_next = rd_u32(p + 16u);
                if (vd_version != 1u || vd_cnt == 0u ||
                    (size_t)vd_aux > sec_len - pos) {
                    free(obj_vers);
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                const char *vname = NULL;
                const char **parents = NULL;
                size_t pcount = 0u;
                if (vd_cnt > 1u) {
                    parents = (const char **)calloc((size_t)(vd_cnt - 1u),
                                                    sizeof(const char *));
                    if (parents == NULL) {
                        free(obj_vers);
                        return ELF_EXEC_ERR_NOMEM;
                    }
                }
                size_t apos = pos + (size_t)vd_aux;
                for (uint16_t ai = 0u; ai < vd_cnt; ai++) {
                    if (apos > sec_len || sec_len - apos < 8u) {
                        free(parents);
                        free(obj_vers);
                        return ELF_EXEC_ERR_BAD_ELF;
                    }
                    uint32_t vda_name = rd_u32(sec_base + apos);
                    uint32_t vda_next = rd_u32(sec_base + apos + 4u);
                    const char *aname = NULL;
                    rc = get_cstr(vstr_data, vstr_len, vda_name, &aname);
                    if (rc != ELF_EXEC_OK) {
                        free(parents);
                        free(obj_vers);
                        return rc;
                    }
                    if (ai == 0u) {
                        vname = aname;
                    } else if (parents != NULL) {
                        parents[pcount++] = aname;
                    }
                    if (ai + 1u < vd_cnt) {
                        if (vda_next == 0u ||
                            (size_t)vda_next > sec_len - apos) {
                            free(parents);
                            free(obj_vers);
                            return ELF_EXEC_ERR_BAD_ELF;
                        }
                        apos += (size_t)vda_next;
                    }
                }
                if ((vd_flags & VER_FLG_BASE) != 0u) {
                    if (ctx->verdefs.base_name == NULL && vname != NULL &&
                        vname[0] != '\0') {
                        ctx->verdefs.base_name = vname;
                    }
                } else {
                    rc = verdef_list_add(&ctx->verdefs, vname,
                                         (uint16_t)(vd_flags & ~VER_FLG_BASE),
                                         parents, pcount, NULL);
                    if (rc != ELF_EXEC_OK) {
                        free(parents);
                        free(obj_vers);
                        return rc;
                    }
                    if (obj_ver_count == obj_ver_cap) {
                        size_t ncap =
                            obj_ver_cap == 0u ? 8u : obj_ver_cap * 2u;
                        ObjVerEntry *np = (ObjVerEntry *)realloc(
                            obj_vers, ncap * sizeof *np);
                        if (np == NULL) {
                            free(parents);
                            free(obj_vers);
                            return ELF_EXEC_ERR_NOMEM;
                        }
                        obj_vers = np;
                        obj_ver_cap = ncap;
                    }
                    obj_vers[obj_ver_count].input_ndx = vd_ndx;
                    obj_vers[obj_ver_count].is_need = 0u;
                    obj_vers[obj_ver_count].file = NULL;
                    obj_vers[obj_ver_count].name = vname;
                    obj_ver_count++;
                }
                free(parents);
                if (vd_next == 0u) {
                    break;
                }
                if ((size_t)vd_next > sec_len - pos) {
                    free(obj_vers);
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                pos += (size_t)vd_next;
            }
        } else {
            ctx->verneeds.saw_verneed_section = 1;
            size_t pos = 0u;
            size_t guard = 0u;
            while (pos < sec_len && sec_len - pos >= 16u) {
                if (++guard > 65536u) {
                    free(obj_vers);
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                const uint8_t *p = sec_base + pos;
                uint16_t vn_version = rd_u16(p);
                uint16_t vn_cnt = rd_u16(p + 2u);
                uint32_t vn_file = rd_u32(p + 4u);
                uint32_t vn_aux = rd_u32(p + 8u);
                uint32_t vn_next = rd_u32(p + 12u);
                if (vn_version != 1u ||
                    (vn_cnt > 0u && (size_t)vn_aux > sec_len - pos)) {
                    free(obj_vers);
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                const char *fname = NULL;
                rc = get_cstr(vstr_data, vstr_len, vn_file, &fname);
                if (rc != ELF_EXEC_OK) {
                    free(obj_vers);
                    return rc;
                }
                size_t apos = pos + (size_t)vn_aux;
                for (uint16_t ai = 0u; ai < vn_cnt; ai++) {
                    if (apos > sec_len || sec_len - apos < 16u) {
                        free(obj_vers);
                        return ELF_EXEC_ERR_BAD_ELF;
                    }
                    uint16_t vna_flags = rd_u16(sec_base + apos + 4u);
                    uint16_t vna_other = rd_u16(sec_base + apos + 6u);
                    uint32_t vna_name = rd_u32(sec_base + apos + 8u);
                    uint32_t vna_next = rd_u32(sec_base + apos + 12u);
                    const char *vname = NULL;
                    rc = get_cstr(vstr_data, vstr_len, vna_name, &vname);
                    if (rc != ELF_EXEC_OK) {
                        free(obj_vers);
                        return rc;
                    }
                    rc = verneed_list_add(&ctx->verneeds, fname, vname,
                                          vna_flags, NULL, NULL);
                    if (rc != ELF_EXEC_OK) {
                        free(obj_vers);
                        return rc;
                    }
                    if (obj_ver_count == obj_ver_cap) {
                        size_t ncap =
                            obj_ver_cap == 0u ? 8u : obj_ver_cap * 2u;
                        ObjVerEntry *np = (ObjVerEntry *)realloc(
                            obj_vers, ncap * sizeof *np);
                        if (np == NULL) {
                            free(obj_vers);
                            return ELF_EXEC_ERR_NOMEM;
                        }
                        obj_vers = np;
                        obj_ver_cap = ncap;
                    }
                    obj_vers[obj_ver_count].input_ndx = vna_other;
                    obj_vers[obj_ver_count].is_need = 1u;
                    obj_vers[obj_ver_count].file = fname;
                    obj_vers[obj_ver_count].name = vname;
                    obj_ver_count++;
                    if (ai + 1u < vn_cnt) {
                        if (vna_next == 0u ||
                            (size_t)vna_next > sec_len - apos) {
                            free(obj_vers);
                            return ELF_EXEC_ERR_BAD_ELF;
                        }
                        apos += (size_t)vna_next;
                    }
                }
                if (vn_next == 0u) {
                    break;
                }
                if ((size_t)vn_next > sec_len - pos) {
                    free(obj_vers);
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                pos += (size_t)vn_next;
            }
        }
    }

    for (uint32_t vi = 1u; vi < shnum; vi++) {
        LinkSection *vs = &obj->sections[vi];
        if (vs->sh_type != SHT_GNU_VERSYM) {
            continue;
        }
        if (vs->size != (uint64_t)obj->sym_count * 2u ||
            vs->file_off > (uint64_t)size ||
            vs->size > (uint64_t)size - vs->file_off) {
            free(obj_vers);
            return ELF_EXEC_ERR_BAD_ELF;
        }
        for (size_t si = 0; si < obj->sym_count; si++) {
            const uint8_t *vp = data + (size_t)vs->file_off + si * 2u;
            uint16_t raw = rd_u16(vp);
            obj->syms[si].version = raw;
            obj->syms[si].has_version = 1u;
            uint16_t vndx = (uint16_t)(raw & 0x7fffu);
            if (vndx >= 2u) {
                for (size_t oi = 0u; oi < obj_ver_count; oi++) {
                    if (obj_vers[oi].input_ndx == vndx) {
                        obj->syms[si].ver_name = obj_vers[oi].name;
                        obj->syms[si].ver_file = obj_vers[oi].file;
                        obj->syms[si].ver_is_need = obj_vers[oi].is_need;
                        obj->syms[si].ver_hidden =
                            (raw & VERSYM_HIDDEN) != 0u ? 1u : 0u;
                        obj->syms[si].has_ver_name = 1u;
                        break;
                    }
                }
            }
        }
    }
    free(obj_vers);

    /* Extract named version suffixes (`sym@VER` / `sym@@VER`) on symbols. */
    for (size_t si = 0; si < obj->sym_count; si++) {
        LinkSym *s = &obj->syms[si];
        if (s->name == NULL || s->name[0] == '\0') {
            continue;
        }
        size_t blen = 0u;
        const char *vname = NULL;
        int is_def = 0;
        rc = split_sym_version(s->name, &blen, &vname, &is_def);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (vname != NULL) {
            s->ver_name = vname;
            s->has_ver_name = 1u;
            if (s->is_undef) {
                s->ver_is_need = 1u;
                s->ver_hidden = 0u;
            } else {
                s->ver_is_need = 0u;
                s->ver_hidden = (uint8_t)(is_def ? 0u : 1u);
                rc = verdef_list_add(&ctx->verdefs, vname, 0u, NULL, 0u,
                                     NULL);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
            }
        }
    }

    for (size_t i = 0; i < obj->sym_count; i++) {
        LinkSym *s = &obj->syms[i];
        if (s->bind == STB_LOCAL) {
            if (s->is_common) {
                if (!is_power_of_two(s->common_align) ||
                    s->common_align > (1u << 24)) {
                    return ELF_EXEC_ERR_UNSUPPORTED;
                }
                uint64_t off = 0;
                rc = align_up_u64(ctx->group_size[GRP_BSS],
                                  s->common_align, &off);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
                if (s->size > UINT64_MAX - off) {
                    return ELF_EXEC_ERR_TOO_LARGE;
                }
                s->group = GRP_BSS;
                s->value = off;
                s->is_common = 0;
                ctx->group_size[GRP_BSS] = off + s->size;
                if (s->common_align > ctx->group_align[GRP_BSS]) {
                    ctx->group_align[GRP_BSS] = s->common_align;
                }
            }
            continue;
        }
        if (s->bind != STB_GLOBAL && s->bind != STB_WEAK &&
            s->bind != STB_GNU_UNIQUE) {
            return ELF_EXEC_ERR_UNSUPPORTED;
        }
        if (s->name[0] == '\0') {
            continue;
        }
        uint8_t gbind = s->bind == STB_WEAK ? STB_WEAK : STB_GLOBAL;
        size_t gi = 0;
        rc = global_get_or_add(ctx, s->name, gbind, s->type, s->other,
                               &gi);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        s->global_index = (int)gi;
        GlobalSym *g = &ctx->globals.items[gi];
        if (s->has_version && !g->has_version) {
            g->version = s->version;
            g->has_version = 1u;
        }
        if (s->has_ver_name && (!g->has_ver_name || !s->is_undef)) {
            g->ver_name = s->ver_name;
            g->ver_file = s->ver_file;
            g->ver_is_need = s->ver_is_need;
            g->ver_hidden = s->ver_hidden;
            g->has_ver_name = 1u;
        }
        if (s->is_common) {
            if (!g->defined || g->is_common) {
                if (!is_power_of_two(s->common_align) ||
                    s->common_align > (1u << 24)) {
                    return ELF_EXEC_ERR_UNSUPPORTED;
                }
                g->defined = 1;
                g->is_common = 1;
                g->kind = 0;
                g->group = -1;
                g->value = 0u;
                g->def_bind = STB_GLOBAL;
                if (s->common_align > g->common_align) {
                    g->common_align = s->common_align;
                }
                if (s->size > g->size) {
                    g->size = s->size;
                }
            }
            continue;
        }
        if (s->group >= 0 || s->is_abs) {
            int kind = s->is_abs ? 2 : 1;
            int group = s->is_abs ? -1 : s->group;
            rc = update_global_definition(g, kind, group, s->value, s->size,
                                          s->bind, s->type, obj_index,
                                          s->section_index);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
        } else if (s->is_undef) {
            if (gbind == STB_GLOBAL) {
                g->bind = STB_GLOBAL;
            }
        }
    }
    return ELF_EXEC_OK;
}

static int finalize_tls_layout(LinkCtx *ctx)
{
    uint64_t tdata_size = ctx->group_size[GRP_TDATA];
    uint64_t tbss_size = ctx->group_size[GRP_TBSS];
    if (tdata_size == 0u && tbss_size == 0u) {
        ctx->tls_memsz = 0u;
        ctx->tls_align = 1u;
        ctx->tls_tbss_off = 0u;
        return ELF_EXEC_OK;
    }
    uint64_t align = ctx->group_align[GRP_TDATA];
    if (ctx->group_align[GRP_TBSS] > align) {
        align = ctx->group_align[GRP_TBSS];
    }
    if (align == 0u) {
        align = 1u;
    }
    if (!is_power_of_two(align) || align > (1u << 24)) {
        return ELF_EXEC_ERR_UNSUPPORTED;
    }
    uint64_t tbss_off = 0u;
    int rc = align_up_u64(tdata_size, align, &tbss_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    ctx->tls_align = align;
    ctx->tls_tbss_off = tbss_off;
    ctx->tls_tbss_size = tbss_size;
    if (tbss_size == 0u) {
        ctx->tls_memsz = tdata_size;
        return ELF_EXEC_OK;
    }
    /* Shift every .tbss section, symbol and global into the unified TLS
     * layout that starts with .tdata and is followed by .tbss. */
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->section_count; si++) {
            LinkSection *ls = &obj->sections[si];
            if (ls->group != GRP_TBSS) {
                continue;
            }
            if (ls->out_off > UINT64_MAX - tbss_off ||
                ls->orig_off > UINT64_MAX - tbss_off) {
                return ELF_EXEC_ERR_TOO_LARGE;
            }
            ls->out_off += tbss_off;
            ls->orig_off += tbss_off;
        }
        for (size_t si = 0; si < obj->sym_count; si++) {
            LinkSym *sym = &obj->syms[si];
            if (sym->group == GRP_TBSS) {
                sym->value += tbss_off;
            }
        }
    }
    for (size_t gi = 0; gi < ctx->globals.count; gi++) {
        GlobalSym *g = &ctx->globals.items[gi];
        if (g->defined && g->kind == 1 && g->group == GRP_TBSS) {
            g->value += tbss_off;
        }
    }
    if (tbss_size > UINT64_MAX - tbss_off) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    uint64_t rounded = 0u;
    rc = align_up_u64(tbss_off + tbss_size, align, &rounded);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    ctx->tls_memsz = rounded;
    ctx->group_size[GRP_TBSS] = ctx->tls_memsz;
    return ELF_EXEC_OK;
}

/* Resolve undefined versioned/unversioned global references against defined
 * versioned definitions (`foo` -> `foo@@VER`, `foo@VER` -> `foo@@VER`, or
 * `foo@VER` -> defined `foo` carrying version `VER`). */
static void resolve_versioned_globals(LinkCtx *ctx)
{
    for (size_t gi = 0; gi < ctx->globals.count; gi++) {
        GlobalSym *g = &ctx->globals.items[gi];
        if (g->defined || g->name == NULL || g->name[0] == '\0') {
            continue;
        }
        size_t g_blen = 0u;
        const char *g_ver = NULL;
        int g_def = 0;
        if (split_sym_version(g->name, &g_blen, &g_ver, &g_def) !=
            ELF_EXEC_OK) {
            continue;
        }
        if (g_ver == NULL && g->has_ver_name && g->ver_name != NULL) {
            g_ver = g->ver_name;
        }
        for (size_t di = 0; di < ctx->globals.count; di++) {
            if (di == gi) {
                continue;
            }
            const GlobalSym *d = &ctx->globals.items[di];
            if (!d->defined || d->name == NULL || d->name[0] == '\0') {
                continue;
            }
            size_t d_blen = 0u;
            const char *d_ver = NULL;
            int d_def = 0;
            if (split_sym_version(d->name, &d_blen, &d_ver, &d_def) !=
                ELF_EXEC_OK) {
                continue;
            }
            if (d_blen != g_blen || memcmp(d->name, g->name, g_blen) != 0) {
                continue;
            }
            if (d_ver == NULL && d->has_ver_name && d->ver_name != NULL) {
                d_ver = d->ver_name;
                d_def = d->ver_hidden == 0u ? 1 : 0;
            }
            if (g_ver == NULL) {
                /* Unversioned reference matches a default versioned def. */
                if (d_ver != NULL && d_def) {
                    g->alias_target = di;
                    break;
                }
            } else {
                /* Versioned reference matches any defined symbol with the
                 * same version name (whether default @@VER or hidden @VER). */
                if (d_ver != NULL && strcmp(d_ver, g_ver) == 0) {
                    g->alias_target = di;
                    break;
                }
            }
        }
    }
}

static int allocate_commons(LinkCtx *ctx)
{
    for (size_t i = 0; i < ctx->globals.count; i++) {
        GlobalSym *g = &ctx->globals.items[i];
        if (!g->is_common) {
            continue;
        }
        uint64_t align = g->common_align == 0u ? 1u : g->common_align;
        if (!is_power_of_two(align) || align > (1u << 24)) {
            return ELF_EXEC_ERR_UNSUPPORTED;
        }
        uint64_t off = 0;
        int rc = align_up_u64(ctx->group_size[GRP_BSS], align, &off);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (g->size > UINT64_MAX - off) {
            return ELF_EXEC_ERR_TOO_LARGE;
        }
        g->defined = 1;
        g->is_common = 0;
        g->kind = 1;
        g->group = GRP_BSS;
        g->value = off;
        g->def_bind = STB_GLOBAL;
        g->def_obj = SIZE_MAX;
        g->def_section = UINT32_MAX;
        g->alive = 1u;
        ctx->group_size[GRP_BSS] = off + g->size;
        if (align > ctx->group_align[GRP_BSS]) {
            ctx->group_align[GRP_BSS] = align;
        }
    }
    return ELF_EXEC_OK;
}

static uint64_t reloc_width(uint32_t type)
{
    switch (type) {
    case R_X86_64_64:
    case R_X86_64_PC64:
        return 8u;
    case R_X86_64_PC32:
    case R_X86_64_PLT32:
    case R_X86_64_GOTPCREL:
    case R_X86_64_32:
    case R_X86_64_32S:
    case R_X86_64_GOTPCRELX:
    case R_X86_64_REX_GOTPCRELX:
    case R_X86_64_TLSGD:
    case R_X86_64_TLSLD:
    case R_X86_64_DTPOFF32:
    case R_X86_64_GOTTPOFF:
    case R_X86_64_TPOFF32:
    case R_X86_64_GOTPC32_TLSDESC:
        return 4u;
    case R_X86_64_DTPMOD64:
    case R_X86_64_DTPOFF64:
    case R_X86_64_TPOFF64:
        return 8u;
    case R_X86_64_TLSDESC_CALL:
        return 1u;
    default:
        return 0u;
    }
}

static uint64_t arm64_reloc_width(uint32_t type)
{
    switch (type) {
    case R_AARCH64_NONE:
        return 0u;
    case R_AARCH64_ABS64:
    case R_AARCH64_PREL64:
    case R_AARCH64_GOTREL64:
        return 8u;
    case R_AARCH64_ABS16:
    case R_AARCH64_PREL16:
        return 2u;
    case R_AARCH64_ABS32:
    case R_AARCH64_PREL32:
    case R_AARCH64_GOTREL32:
    case R_AARCH64_MOVW_UABS_G0:
    case R_AARCH64_MOVW_UABS_G0_NC:
    case R_AARCH64_MOVW_UABS_G1:
    case R_AARCH64_MOVW_UABS_G1_NC:
    case R_AARCH64_MOVW_UABS_G2:
    case R_AARCH64_MOVW_UABS_G2_NC:
    case R_AARCH64_MOVW_UABS_G3:
    case R_AARCH64_MOVW_SABS_G0:
    case R_AARCH64_MOVW_SABS_G1:
    case R_AARCH64_MOVW_SABS_G2:
    case R_AARCH64_LD_PREL_LO19:
    case R_AARCH64_ADR_PREL_LO21:
    case R_AARCH64_ADR_PREL_PG_HI21:
    case R_AARCH64_ADR_PREL_PG_HI21_NC:
    case R_AARCH64_ADD_ABS_LO12_NC:
    case R_AARCH64_LDST8_ABS_LO12_NC:
    case R_AARCH64_LDST16_ABS_LO12_NC:
    case R_AARCH64_LDST32_ABS_LO12_NC:
    case R_AARCH64_LDST64_ABS_LO12_NC:
    case R_AARCH64_LDST128_ABS_LO12_NC:
    case R_AARCH64_TSTBR14:
    case R_AARCH64_CONDBR19:
    case R_AARCH64_JUMP26:
    case R_AARCH64_CALL26:
    case R_AARCH64_MOVW_PREL_G0:
    case R_AARCH64_MOVW_PREL_G0_NC:
    case R_AARCH64_MOVW_PREL_G1:
    case R_AARCH64_MOVW_PREL_G1_NC:
    case R_AARCH64_MOVW_PREL_G2:
    case R_AARCH64_MOVW_PREL_G2_NC:
    case R_AARCH64_MOVW_PREL_G3:
    case R_AARCH64_GOT_LD_PREL19:
    case R_AARCH64_ADR_GOT_PAGE:
    case R_AARCH64_LD64_GOT_LO12_NC:
    case R_AARCH64_LD64_GOTPAGE_LO15:
    case R_AARCH64_TLSGD_ADR_PREL21:
    case R_AARCH64_TLSGD_ADR_PAGE21:
    case R_AARCH64_TLSGD_ADD_LO12_NC:
    case R_AARCH64_TLSLD_ADR_PREL21:
    case R_AARCH64_TLSLD_ADR_PAGE21:
    case R_AARCH64_TLSLD_ADD_LO12_NC:
    case R_AARCH64_TLSLD_LD_PREL19:
    case R_AARCH64_TLSLD_ADD_DTPREL_HI12:
    case R_AARCH64_TLSLD_ADD_DTPREL_LO12:
    case R_AARCH64_TLSLD_ADD_DTPREL_LO12_NC:
    case R_AARCH64_TLSLD_LDST8_DTPREL_LO12:
    case R_AARCH64_TLSLD_LDST8_DTPREL_LO12_NC:
    case R_AARCH64_TLSLD_LDST16_DTPREL_LO12:
    case R_AARCH64_TLSLD_LDST16_DTPREL_LO12_NC:
    case R_AARCH64_TLSLD_LDST32_DTPREL_LO12:
    case R_AARCH64_TLSLD_LDST32_DTPREL_LO12_NC:
    case R_AARCH64_TLSLD_LDST64_DTPREL_LO12:
    case R_AARCH64_TLSLD_LDST64_DTPREL_LO12_NC:
    case R_AARCH64_TLSLD_LDST128_DTPREL_LO12:
    case R_AARCH64_TLSLD_LDST128_DTPREL_LO12_NC:
    case R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21:
    case R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC:
    case R_AARCH64_TLSIE_LD_GOTTPREL_PREL19:
    case R_AARCH64_TLSLE_MOVW_TPREL_G2:
    case R_AARCH64_TLSLE_MOVW_TPREL_G1:
    case R_AARCH64_TLSLE_MOVW_TPREL_G1_NC:
    case R_AARCH64_TLSLE_MOVW_TPREL_G0:
    case R_AARCH64_TLSLE_MOVW_TPREL_G0_NC:
    case R_AARCH64_TLSLE_ADD_TPREL_HI12:
    case R_AARCH64_TLSLE_ADD_TPREL_LO12:
    case R_AARCH64_TLSLE_ADD_TPREL_LO12_NC:
    case R_AARCH64_TLSLE_LDST8_TPREL_LO12:
    case R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC:
    case R_AARCH64_TLSLE_LDST16_TPREL_LO12:
    case R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC:
    case R_AARCH64_TLSLE_LDST32_TPREL_LO12:
    case R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC:
    case R_AARCH64_TLSLE_LDST64_TPREL_LO12:
    case R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC:
    case R_AARCH64_TLSLE_LDST128_TPREL_LO12:
    case R_AARCH64_TLSLE_LDST128_TPREL_LO12_NC:
    case R_AARCH64_TLSDESC_LD_PREL19:
    case R_AARCH64_TLSDESC_ADR_PREL21:
    case R_AARCH64_TLSDESC_ADR_PAGE21:
    case R_AARCH64_TLSDESC_LD64_LO12:
    case R_AARCH64_TLSDESC_ADD_LO12:
    case R_AARCH64_TLSDESC_LDR:
    case R_AARCH64_TLSDESC_ADD:
    case R_AARCH64_TLSDESC_CALL:
        return 4u;
    default:
        return 0u;
    }
}

static uint64_t riscv_reloc_width(uint32_t type)
{
    switch (type) {
    case R_RISCV_NONE:
    case R_RISCV_RELAX:
    case R_RISCV_ALIGN:
    case R_RISCV_SET_ULEB128:
    case R_RISCV_SUB_ULEB128:
        return 0u;
    case R_RISCV_ADD8:
    case R_RISCV_SUB8:
    case R_RISCV_SET8:
        return 1u;
    case R_RISCV_ADD16:
    case R_RISCV_SUB16:
    case R_RISCV_SET16:
    case R_RISCV_RVC_BRANCH:
    case R_RISCV_RVC_JUMP:
    case R_RISCV_RVC_LUI:
        return 2u;
    case R_RISCV_32:
    case R_RISCV_BRANCH:
    case R_RISCV_JAL:
    case R_RISCV_GOT_HI20:
    case R_RISCV_TLS_GOT_HI20:
    case R_RISCV_TLS_GD_HI20:
    case R_RISCV_PCREL_HI20:
    case R_RISCV_PCREL_LO12_I:
    case R_RISCV_PCREL_LO12_S:
    case R_RISCV_HI20:
    case R_RISCV_LO12_I:
    case R_RISCV_LO12_S:
    case R_RISCV_TPREL_HI20:
    case R_RISCV_TPREL_LO12_I:
    case R_RISCV_TPREL_LO12_S:
    case R_RISCV_TPREL_ADD:
    case R_RISCV_ADD32:
    case R_RISCV_SUB32:
    case R_RISCV_GOT32_PCREL:
    case R_RISCV_GPREL_I:
    case R_RISCV_GPREL_S:
    case R_RISCV_TPREL_I:
    case R_RISCV_TPREL_S:
    case R_RISCV_SET32:
    case R_RISCV_32_PCREL:
    case R_RISCV_PLT32:
    case R_RISCV_TLSDESC_HI20:
    case R_RISCV_TLSDESC_LOAD_LO12:
    case R_RISCV_TLSDESC_ADD_LO12:
        return 4u;
    case R_RISCV_64:
    case R_RISCV_RELATIVE:
    case R_RISCV_JUMP_SLOT:
    case R_RISCV_TLS_DTPMOD32:
    case R_RISCV_TLS_DTPMOD64:
    case R_RISCV_TLS_DTPREL32:
    case R_RISCV_TLS_DTPREL64:
    case R_RISCV_TLS_TPREL32:
    case R_RISCV_TLS_TPREL64:
    case R_RISCV_TLSDESC:
    case R_RISCV_ADD64:
    case R_RISCV_SUB64:
    case R_RISCV_IRELATIVE:
        return 8u;
    case R_RISCV_CALL:
    case R_RISCV_CALL_PLT:
    case R_RISCV_COPY:
        return 8u;
    case R_RISCV_TLSDESC_CALL:
        return 4u;
    case R_RISCV_SUB6:
    case R_RISCV_SET6:
        return 1u;
    default:
        return 0u;
    }
}

static uint64_t reloc_width_for_arch(int arch, uint32_t type)
{
    if (arch == (int)EM_AARCH64) {
        return arm64_reloc_width(type);
    }
    if (arch == (int)EM_RISCV) {
        return riscv_reloc_width(type);
    }
    return reloc_width(type);
}

static void record_link_error_site(const LinkCtx *ctx,
                                   const ElfLinkOptions *opts, int code,
                                   size_t obj_index,
                                   const char *section_name,
                                   uint64_t section_offset,
                                   uint32_t reloc_type,
                                   const char *symbol_name, int64_t addend,
                                   const char *detail)
{
    if (ctx == NULL || opts == NULL || opts->error_info == NULL) {
        return;
    }
    ElfLinkErrorInfo *info = opts->error_info;
    memset(info, 0, sizeof *info);
    info->code = code;
    info->object_index = obj_index;
    if (obj_index < ctx->obj_count) {
        info->object_name = ctx->objs[obj_index].name;
    }
    info->section_name = section_name;
    info->section_offset = section_offset;
    info->reloc_type = reloc_type;
    info->symbol_name = symbol_name;
    info->addend = addend;
    info->detail = detail;
}

static const char *reloc_symbol_name(const LinkCtx *ctx,
                                     const LinkReloc *rel)
{
    if (ctx == NULL || rel == NULL || rel->obj_index >= ctx->obj_count) {
        return NULL;
    }
    const LinkObj *obj = &ctx->objs[rel->obj_index];
    if ((size_t)rel->sym_index >= obj->sym_count) {
        return NULL;
    }
    const LinkSym *s = &obj->syms[rel->sym_index];
    if (s->name != NULL && s->name[0] != '\0') {
        return s->name;
    }
    if (s->global_index >= 0 &&
        (size_t)s->global_index < ctx->globals.count) {
        const char *gname = ctx->globals.items[s->global_index].name;
        if (gname != NULL && gname[0] != '\0') {
            return gname;
        }
    }
    if (s->type == STT_SECTION &&
        (size_t)s->section_index < obj->section_count) {
        return obj->sections[s->section_index].name;
    }
    return NULL;
}

static void record_reloc_error(const LinkCtx *ctx,
                               const ElfLinkOptions *opts, int code,
                               const LinkReloc *rel, const char *detail)
{
    if (ctx == NULL || rel == NULL || rel->obj_index >= ctx->obj_count) {
        return;
    }
    const LinkObj *obj = &ctx->objs[rel->obj_index];
    const char *section_name = NULL;
    if ((size_t)rel->src_section < obj->section_count) {
        section_name = obj->sections[rel->src_section].name;
    }
    record_link_error_site(ctx, opts, code, rel->obj_index, section_name,
                           rel->input_offset, rel->type,
                           reloc_symbol_name(ctx, rel), rel->addend, detail);
}

static int reloc_implicit_addend_signed(int arch, uint32_t type)
{
    if (arch == (int)EM_RISCV) {
        switch (type) {
        case R_RISCV_BRANCH:
        case R_RISCV_JAL:
        case R_RISCV_CALL:
        case R_RISCV_CALL_PLT:
        case R_RISCV_PCREL_HI20:
        case R_RISCV_PCREL_LO12_I:
        case R_RISCV_PCREL_LO12_S:
        case R_RISCV_GOT_HI20:
        case R_RISCV_32_PCREL:
        case R_RISCV_PLT32:
            return 1;
        default:
            return 0;
        }
    }
    if (arch == (int)EM_AARCH64) {
        switch (type) {
        case R_AARCH64_PREL32:
        case R_AARCH64_PREL16:
        case R_AARCH64_ADR_PREL_LO21:
        case R_AARCH64_ADR_PREL_PG_HI21:
        case R_AARCH64_ADR_PREL_PG_HI21_NC:
        case R_AARCH64_CONDBR19:
        case R_AARCH64_LD_PREL_LO19:
        case R_AARCH64_JUMP26:
        case R_AARCH64_CALL26:
        case R_AARCH64_TSTBR14:
        case R_AARCH64_MOVW_PREL_G0:
        case R_AARCH64_MOVW_PREL_G0_NC:
        case R_AARCH64_MOVW_PREL_G1:
        case R_AARCH64_MOVW_PREL_G1_NC:
        case R_AARCH64_MOVW_PREL_G2:
        case R_AARCH64_MOVW_PREL_G2_NC:
        case R_AARCH64_MOVW_PREL_G3:
        case R_AARCH64_MOVW_SABS_G0:
        case R_AARCH64_MOVW_SABS_G1:
        case R_AARCH64_MOVW_SABS_G2:
        case R_AARCH64_GOT_LD_PREL19:
        case R_AARCH64_ADR_GOT_PAGE:
        case R_AARCH64_LD64_GOTPAGE_LO15:
            return 1;
        default:
            return 0;
        }
    }
    switch (type) {
    case R_X86_64_PC32:
    case R_X86_64_PLT32:
    case R_X86_64_PC64:
    case R_X86_64_GOTPCREL:
    case R_X86_64_GOTPCRELX:
    case R_X86_64_REX_GOTPCRELX:
    case R_X86_64_32S:
    case R_X86_64_TLSGD:
    case R_X86_64_TLSLD:
    case R_X86_64_DTPOFF32:
    case R_X86_64_TPOFF32:
    case R_X86_64_GOTTPOFF:
    case R_X86_64_GOTPC32_TLSDESC:
        return 1;
    default:
        return 0;
    }
}

/* SHT_REL stores the addend in the relocation target field itself. */
static int64_t reloc_implicit_addend(const LinkSection *target,
                                     uint64_t rel_off, int arch,
                                     uint32_t type, uint64_t width)
{
    if (target->data == NULL || target->size == 0u ||
        rel_off > target->size || width > target->size - rel_off) {
        return 0;
    }
    const uint8_t *p = target->data + (size_t)rel_off;
    uint64_t raw = 0u;
    for (uint64_t i = 0u; i < width && i < 8u; i++) {
        raw |= (uint64_t)p[i] << (8u * i);
    }
    if (reloc_implicit_addend_signed(arch, type) && width < 8u) {
        unsigned shift = (unsigned)(64u - 8u * width);
        int64_t sval;
        memcpy(&sval, &raw, sizeof sval);
        sval = (sval << shift) >> shift;
        return sval;
    }
    return (int64_t)raw;
}

static int parse_relocations(LinkCtx *ctx, const ElfLinkOptions *opts)
{
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 1; si < obj->section_count; si++) {
            LinkSection *ls = &obj->sections[si];
            int is_rel = ls->sh_type == SHT_REL;
            if (!is_rel && ls->sh_type != SHT_RELA) {
                continue;
            }
            if (is_rel && ctx->arch == (int)EM_RISCV) {
                return ELF_EXEC_ERR_UNSUPPORTED;
            }
            if (ls->sh_info == 0u || ls->sh_info >= obj->section_count) {
                return ELF_EXEC_ERR_BAD_ELF;
            }
            LinkSection *target = &obj->sections[ls->sh_info];
            int is_dbg_target = (target->group < 0 && target->dbg_group >= 0);
            if (target->group < 0 && !is_dbg_target) {
                continue;
            }
            (void)opts;
            if (!obj->has_symtab) {
                return ELF_EXEC_ERR_BAD_ELF;
            }
            uint64_t entsize = is_rel ? (uint64_t)ELF_REL_SIZE
                                      : (uint64_t)ELF_RELA_SIZE;
            if (ls->sh_entsize != entsize) {
                return ELF_EXEC_ERR_BAD_ELF;
            }
            if (ls->file_off > (uint64_t)obj->size ||
                ls->size > (uint64_t)obj->size - ls->file_off ||
                ls->size % entsize != 0u) {
                return ELF_EXEC_ERR_BAD_ELF;
            }
            size_t count = (size_t)(ls->size / entsize);
            for (size_t ri = 0; ri < count; ri++) {
                const uint8_t *p = obj->data + (size_t)ls->file_off +
                                   ri * (size_t)entsize;
                uint64_t r_offset = rd_u64(p);
                uint64_t r_info = rd_u64(p + 8u);
                uint32_t sym_idx = (uint32_t)(r_info >> 32);
                uint32_t type = (uint32_t)(r_info & 0xffffffffu);
                if ((size_t)sym_idx >= obj->sym_count) {
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                uint64_t width = reloc_width_for_arch(ctx->arch, type);
                if (r_offset > target->size ||
                    width > target->size - r_offset) {
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                int64_t r_addend = is_rel
                    ? reloc_implicit_addend(target, r_offset, ctx->arch,
                                            type, width)
                    : rd_i64(p + 16u);
                uint64_t base_off = is_dbg_target ? target->dbg_out_off
                                                  : target->out_off;
                uint64_t limit_sz = is_dbg_target
                                        ? ctx->dbg_size[target->dbg_group]
                                        : ctx->group_size[target->group];
                if (base_off > UINT64_MAX - r_offset) {
                    return ELF_EXEC_ERR_TOO_LARGE;
                }
                uint64_t off = base_off + r_offset;
                if (off > limit_sz) {
                    return ELF_EXEC_ERR_BAD_ELF;
                }
                LinkReloc r;
                memset(&r, 0, sizeof r);
                r.group = is_dbg_target ? target->dbg_group : target->group;
                r.offset = off;
                r.input_offset = r_offset;
                r.obj_index = oi;
                r.src_section = ls->sh_info;
                r.sym_index = sym_idx;
                r.type = type;
                r.addend = r_addend;
                RelocVec *dst_rv = is_dbg_target
                                       ? &ctx->dbg_relocs[target->dbg_group]
                                       : &ctx->relocs[target->group];
                int rc = reloc_push(dst_rv, &r);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
            }
        }
    }
    return ELF_EXEC_OK;
}

/* --------------------------------------------------------------------- */
/* Unix ar archive input expansion (direct elf_link() support)           */
/* --------------------------------------------------------------------- */

typedef struct {
    const char **items;
    size_t count;
    size_t cap;
} ElfNameVec;

typedef struct {
    const uint8_t *data;
    size_t size;
    ElfNameVec defs;
    ElfNameVec undefs;
    int selected;
} ElfArMember;

typedef struct {
    ElfArMember *members;
    size_t count;
} ElfAr;

typedef struct {
    ElfLinkObject *owned;
    size_t count;
} ElfArchiveExpansion;

static void elf_namevec_free(ElfNameVec *v)
{
    free(v->items);
    v->items = NULL;
    v->count = 0u;
    v->cap = 0u;
}

static int elf_namevec_push(ElfNameVec *v, const char *name)
{
    if (v->count == v->cap) {
        size_t ncap = v->cap == 0u ? 16u : v->cap * 2u;
        if (ncap < v->cap || ncap > SIZE_MAX / sizeof *v->items) {
            return ELF_EXEC_ERR_NOMEM;
        }
        const char **p =
            (const char **)realloc(v->items, ncap * sizeof *v->items);
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        v->items = p;
        v->cap = ncap;
    }
    v->items[v->count++] = name;
    return ELF_EXEC_OK;
}

static int elf_namevec_contains(const ElfNameVec *v, const char *name)
{
    for (size_t i = 0; i < v->count; i++) {
        if (strcmp(v->items[i], name) == 0) {
            return 1;
        }
    }
    return 0;
}

static int elf_namevec_add_unique(ElfNameVec *v, const char *name)
{
    if (elf_namevec_contains(v, name)) {
        return ELF_EXEC_OK;
    }
    return elf_namevec_push(v, name);
}

static int elf_section_group_of(const char *name, uint32_t type)
{
    if ((type == SHT_NOBITS || type == SHT_PROGBITS) &&
        section_name_matches(name, ".bss")) {
        return GRP_BSS;
    }
    if (type == SHT_INIT_ARRAY ||
        (type == SHT_PROGBITS &&
         (section_name_matches(name, ".init_array") ||
          section_name_matches(name, ".ctors")))) {
        return GRP_INIT_ARRAY;
    }
    if (type == SHT_FINI_ARRAY ||
        (type == SHT_PROGBITS &&
         (section_name_matches(name, ".fini_array") ||
          section_name_matches(name, ".dtors")))) {
        return GRP_FINI_ARRAY;
    }
    if (type == SHT_PROGBITS) {
        if (section_name_matches(name, ".text")) {
            return GRP_TEXT;
        }
        if (section_name_matches(name, ".rodata")) {
            return GRP_RODATA;
        }
        if (section_name_matches(name, ".data")) {
            return GRP_DATA;
        }
    }
    return -1;
}

static int elf_ar_decimal(const uint8_t *p, size_t n, uint64_t *out)
{
    size_t i = 0u;
    while (i < n && p[i] == ' ') {
        i++;
    }
    if (i == n || p[i] < '0' || p[i] > '9') {
        return 0;
    }
    uint64_t v = 0u;
    while (i < n && p[i] >= '0' && p[i] <= '9') {
        uint64_t d = (uint64_t)(p[i] - '0');
        if (v > (UINT64_MAX - d) / 10u) {
            return 0;
        }
        v = v * 10u + d;
        i++;
    }
    while (i < n && p[i] == ' ') {
        i++;
    }
    return i == n ? (*out = v, 1) : 0;
}

static int elf_scan_symbol_names(const uint8_t *data, size_t size,
                                 ElfNameVec *defs, ElfNameVec *undefs)
{
    if (data == NULL || size < ELF_HDR_SIZE ||
        memcmp(data, "\x7f" "ELF", 4) != 0 || data[4] != 2u ||
        data[5] != 1u || data[6] != 1u) {
        return ELF_EXEC_OK;
    }
    if (rd_u16(data + 16u) != (uint16_t)ET_REL ||
        (rd_u16(data + 18u) != (uint16_t)EM_X86_64 &&
         rd_u16(data + 18u) != (uint16_t)EM_AARCH64 &&
         rd_u16(data + 18u) != (uint16_t)EM_RISCV) ||
        rd_u32(data + 20u) != 1u ||
        rd_u16(data + 52u) != (uint16_t)ELF_HDR_SIZE) {
        return ELF_EXEC_OK;
    }
    uint64_t shoff = rd_u64(data + 40u);
    uint32_t shentsize = rd_u16(data + 58u);
    uint32_t shnum = rd_u16(data + 60u);
    uint32_t shstrndx = rd_u16(data + 62u);
    if (shoff == 0u || shentsize != (uint32_t)ELF_SHDR_SIZE ||
        shoff > (uint64_t)size ||
        (uint64_t)ELF_SHDR_SIZE > (uint64_t)size - shoff) {
        return ELF_EXEC_OK;
    }
    Shdr sh0;
    if (read_shdr(data, size, shoff, &sh0) != ELF_EXEC_OK) {
        return ELF_EXEC_OK;
    }
    if (shnum == 0u) {
        if (sh0.size == 0u || sh0.size > (uint64_t)UINT32_MAX) {
            return ELF_EXEC_OK;
        }
        shnum = (uint32_t)sh0.size;
    }
    if (shstrndx == (uint32_t)SHN_XINDEX) {
        shstrndx = sh0.link;
    }
    if (shnum == 0u ||
        (uint64_t)shnum > (uint64_t)size / (uint64_t)ELF_SHDR_SIZE ||
        (uint64_t)shnum * (uint64_t)ELF_SHDR_SIZE >
            (uint64_t)size - shoff ||
        shstrndx >= shnum) {
        return ELF_EXEC_OK;
    }
    Shdr shstr_sh;
    if (read_shdr(data, size,
                  shoff + (uint64_t)shstrndx * (uint64_t)ELF_SHDR_SIZE,
                  &shstr_sh) != ELF_EXEC_OK ||
        shstr_sh.offset > (uint64_t)size ||
        shstr_sh.size > (uint64_t)size - shstr_sh.offset) {
        return ELF_EXEC_OK;
    }
    const uint8_t *shstr = data + (size_t)shstr_sh.offset;
    size_t shstr_len = (size_t)shstr_sh.size;
    uint32_t symtab_sec = UINT32_MAX;
    Shdr symtab_sh;
    memset(&symtab_sh, 0, sizeof symtab_sh);
    for (uint32_t i = 1u; i < shnum; i++) {
        Shdr sh;
        if (read_shdr(data, size,
                      shoff + (uint64_t)i * (uint64_t)ELF_SHDR_SIZE,
                      &sh) != ELF_EXEC_OK) {
            return ELF_EXEC_OK;
        }
        if (sh.type == SHT_SYMTAB) {
            if (symtab_sec != UINT32_MAX) {
                return ELF_EXEC_OK;
            }
            symtab_sec = i;
            symtab_sh = sh;
        }
    }
    if (symtab_sec == UINT32_MAX || symtab_sh.link == 0u ||
        symtab_sh.link >= shnum ||
        symtab_sh.entsize != (uint64_t)ELF_SYM_SIZE ||
        symtab_sh.offset > (uint64_t)size ||
        symtab_sh.size > (uint64_t)size - symtab_sh.offset ||
        symtab_sh.size % ELF_SYM_SIZE != 0u) {
        return ELF_EXEC_OK;
    }
    Shdr str_sh;
    if (read_shdr(data, size,
                  shoff + (uint64_t)symtab_sh.link *
                              (uint64_t)ELF_SHDR_SIZE,
                  &str_sh) != ELF_EXEC_OK ||
        str_sh.offset > (uint64_t)size ||
        str_sh.size > (uint64_t)size - str_sh.offset) {
        return ELF_EXEC_OK;
    }
    const uint8_t *str = data + (size_t)str_sh.offset;
    size_t str_len = (size_t)str_sh.size;
    size_t sym_count = (size_t)(symtab_sh.size / ELF_SYM_SIZE);
    for (size_t i = 0; i < sym_count; i++) {
        const uint8_t *p = data + (size_t)symtab_sh.offset +
                           i * (size_t)ELF_SYM_SIZE;
        uint32_t name_off = rd_u32(p);
        uint8_t info = p[4];
        uint16_t shndx = rd_u16(p + 6u);
        uint8_t bind = (uint8_t)(info >> 4);
        if (bind == STB_LOCAL) {
            continue;
        }
        if (bind != STB_GLOBAL && bind != STB_WEAK &&
            bind != STB_GNU_UNIQUE) {
            continue;
        }
        const char *name = "";
        if (name_off != 0u &&
            get_cstr(str, str_len, name_off, &name) != ELF_EXEC_OK) {
            continue;
        }
        if (name[0] == '\0') {
            continue;
        }
        if (shndx == (uint16_t)SHN_UNDEF) {
            if (bind == STB_GLOBAL || bind == STB_GNU_UNIQUE) {
                int rc = elf_namevec_push(undefs, name);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
            }
            continue;
        }
        int is_def = 0;
        if (shndx == (uint16_t)SHN_ABS || shndx == (uint16_t)SHN_COMMON) {
            is_def = 1;
        } else if (shndx < shnum) {
            Shdr tsh;
            const char *tname = "";
            if (read_shdr(data, size,
                          shoff + (uint64_t)shndx *
                                      (uint64_t)ELF_SHDR_SIZE,
                          &tsh) == ELF_EXEC_OK &&
                get_cstr(shstr, shstr_len, tsh.name, &tname) ==
                    ELF_EXEC_OK &&
                elf_section_group_of(tname, tsh.type) >= 0) {
                is_def = 1;
            }
        }
        if (is_def) {
            int rc = elf_namevec_push(defs, name);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
        }
    }
    return ELF_EXEC_OK;
}

static void elf_ar_free(ElfAr *ar)
{
    if (ar == NULL) {
        return;
    }
    for (size_t i = 0; i < ar->count; i++) {
        elf_namevec_free(&ar->members[i].defs);
        elf_namevec_free(&ar->members[i].undefs);
    }
    free(ar->members);
    ar->members = NULL;
    ar->count = 0u;
}

static int elf_ar_parse(const uint8_t *data, size_t size, ElfAr *out)
{
    memset(out, 0, sizeof *out);
    uint64_t off = 8u;
    const uint8_t *long_data = NULL;
    size_t long_len = 0u;
    int have_long = 0;
    while (off < (uint64_t)size) {
        if ((uint64_t)size - off < 60u) {
            goto fail;
        }
        const uint8_t *hdr = data + (size_t)off;
        uint64_t msize = 0u;
        if (!elf_ar_decimal(hdr + 48u, 10u, &msize) ||
            hdr[58] != '`' || hdr[59] != '\n' ||
            msize > (uint64_t)size - off - 60u) {
            goto fail;
        }
        const uint8_t *payload = data + (size_t)(off + 60u);
        size_t payload_len = (size_t)msize;
        size_t field_len = 16u;
        while (field_len > 0u && hdr[field_len - 1u] == ' ') {
            field_len--;
        }
        char namebuf[17];
        memcpy(namebuf, hdr, field_len);
        namebuf[field_len] = '\0';
        const uint8_t *member_name = (const uint8_t *)namebuf;
        size_t member_name_len = field_len;
        int skip = 0;
        if (field_len == 1u && namebuf[0] == '/') {
            skip = 1;
        } else if (field_len == 2u && namebuf[0] == '/' &&
                   namebuf[1] == '/') {
            long_data = payload;
            long_len = payload_len;
            have_long = 1;
            skip = 1;
        } else if (field_len >= 7u &&
                   memcmp(namebuf, "/SYM64/", 7u) == 0) {
            skip = 1;
        } else if (field_len >= 3u && namebuf[0] == '#' &&
                   namebuf[1] == '1' && namebuf[2] == '/') {
            uint64_t ext_len = 0u;
            if (!elf_ar_decimal((const uint8_t *)namebuf + 3u,
                                field_len - 3u, &ext_len) ||
                ext_len > (uint64_t)payload_len) {
                goto fail;
            }
            member_name = payload;
            member_name_len = (size_t)ext_len;
            while (member_name_len > 0u &&
                   member_name[member_name_len - 1u] == '\0') {
                member_name_len--;
            }
            payload += (size_t)ext_len;
            payload_len -= (size_t)ext_len;
        } else if (field_len > 1u && namebuf[0] == '/') {
            uint64_t long_off = 0u;
            if (!elf_ar_decimal((const uint8_t *)namebuf + 1u,
                                field_len - 1u, &long_off) ||
                !have_long || long_off >= (uint64_t)long_len) {
                goto fail;
            }
            const uint8_t *start = long_data + (size_t)long_off;
            size_t avail = long_len - (size_t)long_off;
            size_t nlen = 0u;
            while (nlen < avail && start[nlen] != '/' &&
                   start[nlen] != '\n' && start[nlen] != '\0') {
                nlen++;
            }
            member_name = start;
            member_name_len = nlen;
        } else if (member_name_len > 0u &&
                   member_name[member_name_len - 1u] == '/') {
            member_name_len--;
        }
        if (!skip) {
            if (member_name_len == 0u) {
                goto fail;
            }
            ElfArMember *nm = (ElfArMember *)realloc(
                out->members, (out->count + 1u) * sizeof *out->members);
            if (nm == NULL) {
                goto fail_nomem;
            }
            out->members = nm;
            ElfArMember *m = &out->members[out->count];
            memset(m, 0, sizeof *m);
            m->data = payload;
            m->size = payload_len;
            int rc = elf_scan_symbol_names(m->data, m->size, &m->defs,
                                           &m->undefs);
            if (rc != ELF_EXEC_OK) {
                out->count++;
                elf_ar_free(out);
                return rc;
            }
            out->count++;
        }
        off += 60u + msize;
        if ((off & 1u) != 0u && off < (uint64_t)size) {
            off++;
        }
    }
    return ELF_EXEC_OK;

fail_nomem:
    elf_ar_free(out);
    return ELF_EXEC_ERR_NOMEM;
fail:
    elf_ar_free(out);
    return ELF_EXEC_ERR_BAD_ELF;
}

static int elf_expand_archives(const ElfLinkObject *objects,
                               size_t object_count,
                               const ElfLinkOptions *opts,
                               ElfArchiveExpansion *out)
{
    memset(out, 0, sizeof *out);
    size_t archive_count = 0u;
    for (size_t i = 0; i < object_count; i++) {
        if (objects[i].data == NULL || objects[i].size < 8u) {
            continue;
        }
        if (memcmp(objects[i].data, "!<thin>\n", 8u) == 0) {
            if (opts->error_info != NULL) {
                opts->error_info->code = ELF_EXEC_ERR_UNSUPPORTED;
                opts->error_info->object_index = i;
                opts->error_info->object_name = objects[i].name;
                opts->error_info->detail = "thin ar archives are not supported";
            }
            return ELF_EXEC_ERR_UNSUPPORTED;
        }
        if (memcmp(objects[i].data, "!<arch>\n", 8u) == 0) {
            archive_count++;
        }
    }
    if (archive_count == 0u) {
        return ELF_EXEC_OK;
    }
    size_t *slot_by_input = (size_t *)malloc(object_count * sizeof *slot_by_input);
    ElfAr *archives = (ElfAr *)calloc(archive_count, sizeof *archives);
    if (slot_by_input == NULL || archives == NULL) {
        free(slot_by_input);
        free(archives);
        return ELF_EXEC_ERR_NOMEM;
    }
    for (size_t i = 0; i < object_count; i++) {
        slot_by_input[i] = SIZE_MAX;
    }
    size_t aslot = 0u;
    int rc = ELF_EXEC_OK;
    for (size_t i = 0; i < object_count; i++) {
        if (objects[i].data == NULL || objects[i].size < 8u ||
            memcmp(objects[i].data, "!<arch>\n", 8u) != 0) {
            continue;
        }
        slot_by_input[i] = aslot;
        rc = elf_ar_parse(objects[i].data, objects[i].size,
                          &archives[aslot]);
        if (rc != ELF_EXEC_OK) {
            if (opts->error_info != NULL) {
                opts->error_info->code = rc;
                opts->error_info->object_index = i;
                opts->error_info->object_name = objects[i].name;
                opts->error_info->detail = rc == ELF_EXEC_ERR_NOMEM
                                               ? "out of memory"
                                               : "malformed ar archive";
            }
            goto fail;
        }
        aslot++;
    }
    ElfNameVec defined;
    ElfNameVec unresolved;
    memset(&defined, 0, sizeof defined);
    memset(&unresolved, 0, sizeof unresolved);
    for (size_t i = 0; i < object_count && rc == ELF_EXEC_OK; i++) {
        if (slot_by_input[i] != SIZE_MAX) {
            continue;
        }
        ElfNameVec defs;
        ElfNameVec undefs;
        memset(&defs, 0, sizeof defs);
        memset(&undefs, 0, sizeof undefs);
        rc = elf_scan_symbol_names(objects[i].data, objects[i].size, &defs,
                                   &undefs);
        for (size_t k = 0; k < defs.count && rc == ELF_EXEC_OK; k++) {
            rc = elf_namevec_add_unique(&defined, defs.items[k]);
        }
        for (size_t k = 0; k < undefs.count && rc == ELF_EXEC_OK; k++) {
            rc = elf_namevec_add_unique(&unresolved, undefs.items[k]);
        }
        elf_namevec_free(&defs);
        elf_namevec_free(&undefs);
    }
    if (rc == ELF_EXEC_OK &&
        opts->output_kind != ELF_LINK_OUTPUT_RELOCATABLE &&
        opts->output_kind != ELF_LINK_OUTPUT_SHARED) {
        const char *roots[2];
        size_t nroots = 0u;
        if (opts->entry_mode == ELF_LINK_ENTRY_SYMBOL) {
            roots[nroots++] = opts->entry_symbol != NULL
                                  ? opts->entry_symbol
                                  : "_start";
        } else if (opts->entry_mode == ELF_LINK_ENTRY_STARTUP_MAIN) {
            roots[nroots++] = opts->entry_symbol != NULL ? opts->entry_symbol
                                                         : "main";
        } else {
            roots[nroots++] = "_start";
            roots[nroots++] = "main";
        }
        for (size_t k = 0; k < nroots && rc == ELF_EXEC_OK; k++) {
            rc = elf_namevec_add_unique(&unresolved, roots[k]);
        }
    }
    int changed = 1;
    while (changed && rc == ELF_EXEC_OK) {
        changed = 0;
        for (size_t a = 0; a < archive_count && rc == ELF_EXEC_OK; a++) {
            for (size_t m = 0; m < archives[a].count; m++) {
                ElfArMember *mem = &archives[a].members[m];
                if (mem->selected) {
                    continue;
                }
                int need = 0;
                for (size_t k = 0; k < mem->defs.count; k++) {
                    const char *name = mem->defs.items[k];
                    if (elf_namevec_contains(&unresolved, name) &&
                        !elf_namevec_contains(&defined, name)) {
                        need = 1;
                        break;
                    }
                }
                if (!need) {
                    continue;
                }
                mem->selected = 1;
                changed = 1;
                for (size_t k = 0; k < mem->defs.count && rc == ELF_EXEC_OK;
                     k++) {
                    rc = elf_namevec_add_unique(&defined,
                                                mem->defs.items[k]);
                }
                for (size_t k = 0; k < mem->undefs.count &&
                                   rc == ELF_EXEC_OK;
                     k++) {
                    rc = elf_namevec_add_unique(&unresolved,
                                                mem->undefs.items[k]);
                }
            }
        }
    }
    elf_namevec_free(&defined);
    elf_namevec_free(&unresolved);
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }
    size_t out_count = 0u;
    for (size_t i = 0; i < object_count; i++) {
        if (slot_by_input[i] == SIZE_MAX) {
            out_count++;
        } else {
            ElfAr *ar = &archives[slot_by_input[i]];
            for (size_t m = 0; m < ar->count; m++) {
                if (ar->members[m].selected) {
                    out_count++;
                }
            }
        }
    }
    if (out_count == 0u) {
        rc = ELF_EXEC_ERR_INVALID;
        goto fail;
    }
    ElfLinkObject *items =
        (ElfLinkObject *)calloc(out_count, sizeof *items);
    if (items == NULL) {
        rc = ELF_EXEC_ERR_NOMEM;
        goto fail;
    }
    size_t pos = 0u;
    for (size_t i = 0; i < object_count; i++) {
        if (slot_by_input[i] == SIZE_MAX) {
            items[pos++] = objects[i];
            continue;
        }
        ElfAr *ar = &archives[slot_by_input[i]];
        for (size_t m = 0; m < ar->count; m++) {
            if (!ar->members[m].selected) {
                continue;
            }
            items[pos].data = ar->members[m].data;
            items[pos].size = ar->members[m].size;
            items[pos].name = objects[i].name;
            pos++;
        }
    }
    out->owned = items;
    out->count = out_count;
    for (size_t a = 0; a < archive_count; a++) {
        elf_ar_free(&archives[a]);
    }
    free(archives);
    free(slot_by_input);
    return ELF_EXEC_OK;

fail:
    for (size_t a = 0; a < archive_count; a++) {
        elf_ar_free(&archives[a]);
    }
    free(archives);
    free(slot_by_input);
    return rc;
}

typedef struct {
    int is_global;
    size_t obj_index;
    uint32_t sym_index;
    size_t global_index;
    int defined;
    int kind; /* 0 undefined/zero, 1 group, 2 abs */
    int group;
    uint64_t value;
} ResolvedSym;

/* Locate a defined local function symbol (e.g. __lang_rt_init) in linked
 * text and return its group offset.  Local symbol values are remapped by
 * GC/ICF before this is called. */
static int find_defined_text_sym_offset(const LinkCtx *ctx, const char *name,
                                        uint64_t *out)
{
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        const LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->sym_count; si++) {
            const LinkSym *ls = &obj->syms[si];
            if (ls->name == NULL || strcmp(ls->name, name) != 0) {
                continue;
            }
            if (ls->is_undef || ls->group != GRP_TEXT) {
                continue;
            }
            *out = ls->value;
            return 1;
        }
    }
    return 0;
}

static int find_global_named(const LinkCtx *ctx, const char *name,
                             size_t *out_idx)
{
    for (size_t i = 0; i < ctx->globals.count; i++) {
        if (strcmp(ctx->globals.items[i].name, name) == 0) {
            *out_idx = i;
            return 1;
        }
    }
    return 0;
}

static int resolve_reloc_sym(const LinkCtx *ctx, size_t obj_index,
                             uint32_t sym_index, int executable,
                             ResolvedSym *out)
{
    memset(out, 0, sizeof *out);
    if (obj_index >= ctx->obj_count) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const LinkObj *obj = &ctx->objs[obj_index];
    if ((size_t)sym_index >= obj->sym_count) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const LinkSym *s = &obj->syms[sym_index];
    out->is_global = s->bind != STB_LOCAL;
    out->obj_index = obj_index;
    out->sym_index = sym_index;
    if (!out->is_global) {
        if (s->group >= 0) {
            out->defined = 1;
            out->kind = 1;
            out->group = s->group;
            out->value = s->value;
            return ELF_EXEC_OK;
        }
        if (s->is_abs) {
            out->defined = 1;
            out->kind = 2;
            out->value = s->value;
            return ELF_EXEC_OK;
        }
        if (s->group == -2) {
            return ELF_EXEC_ERR_UNSUPPORTED;
        }
        return ELF_EXEC_ERR_UNDEFINED;
    }
    if (s->global_index < 0) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    size_t gi = (size_t)s->global_index;
    if (gi >= ctx->globals.count) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    if (ctx->globals.items[gi].alias_target != SIZE_MAX &&
        ctx->globals.items[gi].alias_target < ctx->globals.count) {
        gi = ctx->globals.items[gi].alias_target;
    }
    const GlobalSym *g = &ctx->globals.items[gi];
    out->global_index = gi;
    if (g->defined) {
        out->defined = 1;
        if (g->kind == 2) {
            out->kind = 2;
            out->value = g->value;
        } else if (g->kind == 1 && g->group >= 0) {
            out->kind = 1;
            out->group = g->group;
            out->value = g->value;
        } else {
            return ELF_EXEC_ERR_BAD_ELF;
        }
        return ELF_EXEC_OK;
    }
    if (g->bind == STB_WEAK) {
        out->defined = 0;
        out->kind = 0;
        out->value = 0u;
        return ELF_EXEC_OK;
    }
    if (executable) {
        return ELF_EXEC_ERR_UNDEFINED;
    }
    out->defined = 0;
    out->kind = 0;
    out->value = 0u;
    return ELF_EXEC_OK;
}

enum {
    GOT_KIND_NORMAL = 0,
    GOT_KIND_TPOFF = 1,
    GOT_KIND_TLSGD = 2,
    GOT_KIND_TLSLD = 3,
    GOT_KIND_TLSDESC = 4
};

typedef struct {
    int is_global;
    size_t obj_index;
    uint32_t sym_index;
    size_t global_index;
    uint8_t got_kind;
} SymKey;

static SymKey resolved_key_kind(const ResolvedSym *r, uint8_t got_kind)
{
    SymKey k;
    if (got_kind == GOT_KIND_TLSLD) {
        k.is_global = 0;
        k.obj_index = SIZE_MAX;
        k.sym_index = 0u;
        k.global_index = 0u;
        k.got_kind = GOT_KIND_TLSLD;
        return k;
    }
    k.is_global = r->is_global;
    k.obj_index = r->obj_index;
    k.sym_index = r->sym_index;
    k.global_index = r->global_index;
    k.got_kind = got_kind;
    return k;
}

static SymKey resolved_key(const ResolvedSym *r)
{
    return resolved_key_kind(r, GOT_KIND_NORMAL);
}

static int key_equal(const SymKey *a, const SymKey *b)
{
    if (a->got_kind != b->got_kind || a->is_global != b->is_global) {
        return 0;
    }
    if (a->is_global) {
        return a->global_index == b->global_index;
    }
    return a->obj_index == b->obj_index && a->sym_index == b->sym_index;
}

typedef struct {
    SymKey key;
    ResolvedSym res;
    uint64_t off;
    uint8_t kind;
    uint64_t slot_size;
} GotEntry;

typedef struct {
    GotEntry *items;
    size_t count;
    size_t cap;
} GotVec;

typedef struct {
    SymKey key;
    uint64_t off;
    size_t got_index;
} PltEntry;

typedef struct {
    PltEntry *items;
    size_t count;
    size_t cap;
} PltVec;

static int got_find(const GotVec *gv, const SymKey *key, size_t *idx)
{
    for (size_t i = 0; i < gv->count; i++) {
        if (key_equal(&gv->items[i].key, key)) {
            *idx = i;
            return 1;
        }
    }
    return 0;
}

static int got_get_or_add_kind(GotVec *gv, const ResolvedSym *res,
                               uint8_t kind, uint64_t *rodata_size,
                               size_t *idx_out)
{
    SymKey key = resolved_key_kind(res, kind);
    size_t idx = 0;
    if (got_find(gv, &key, &idx)) {
        *idx_out = idx;
        return ELF_EXEC_OK;
    }
    if (gv->count == gv->cap) {
        size_t ncap = gv->cap == 0u ? 16u : gv->cap * 2u;
        if (ncap < gv->cap || ncap > SIZE_MAX / sizeof(GotEntry)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        GotEntry *p =
            (GotEntry *)realloc(gv->items, ncap * sizeof(GotEntry));
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        gv->items = p;
        gv->cap = ncap;
    }
    uint64_t slot_sz = (kind == GOT_KIND_TLSGD || kind == GOT_KIND_TLSLD ||
                        kind == GOT_KIND_TLSDESC)
                           ? 16u
                           : 8u;
    uint64_t off = 0;
    int rc = align_up_u64(*rodata_size, 8u, &off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (off > UINT64_MAX - slot_sz) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    *rodata_size = off + slot_sz;
    GotEntry *e = &gv->items[gv->count];
    e->key = key;
    e->res = *res;
    e->off = off;
    e->kind = kind;
    e->slot_size = slot_sz;
    *idx_out = gv->count;
    gv->count++;
    return ELF_EXEC_OK;
}

static int got_get_or_add(GotVec *gv, const ResolvedSym *res,
                          uint64_t *rodata_size, size_t *idx_out)
{
    return got_get_or_add_kind(gv, res, GOT_KIND_NORMAL, rodata_size,
                               idx_out);
}

static int plt_find(const PltVec *pv, const SymKey *key, size_t *idx)
{
    for (size_t i = 0; i < pv->count; i++) {
        if (key_equal(&pv->items[i].key, key)) {
            *idx = i;
            return 1;
        }
    }
    return 0;
}

static int plt_get_or_add(PltVec *pv, const SymKey *key, size_t got_index,
                          uint64_t *text_size, uint64_t *off_out,
                          size_t *idx_out)
{
    size_t idx = 0;
    if (plt_find(pv, key, &idx)) {
        *off_out = pv->items[idx].off;
        *idx_out = idx;
        return ELF_EXEC_OK;
    }
    if (pv->count == pv->cap) {
        size_t ncap = pv->cap == 0u ? 16u : pv->cap * 2u;
        if (ncap < pv->cap || ncap > SIZE_MAX / sizeof(PltEntry)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        PltEntry *p =
            (PltEntry *)realloc(pv->items, ncap * sizeof(PltEntry));
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        pv->items = p;
        pv->cap = ncap;
    }
    uint64_t off = 0;
    int rc = align_up_u64(*text_size, 16u, &off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if (off > UINT64_MAX - 16u) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    *text_size = off + 16u;
    PltEntry *e = &pv->items[pv->count];
    e->key = *key;
    e->off = off;
    e->got_index = got_index;
    *off_out = off;
    *idx_out = pv->count;
    pv->count++;
    return ELF_EXEC_OK;
}

static int sym_address(const uint64_t group_vaddr[GRP_COUNT],
                       const ResolvedSym *r, uint64_t *out)
{
    if (!r->defined || r->kind == 0) {
        *out = 0u;
        return ELF_EXEC_OK;
    }
    if (r->kind == 2) {
        *out = r->value;
        return ELF_EXEC_OK;
    }
    if (r->kind == 1 && r->group >= 0 && r->group < GRP_COUNT) {
        return add_u64(group_vaddr[r->group], r->value, out);
    }
    return ELF_EXEC_ERR_BAD_ELF;
}

/* Compute signed 32-bit `pos + add - neg` and report overflow. */
static int calc_s32(uint64_t pos, int64_t add, uint64_t neg, uint32_t *out)
{
    int64_t ps;
    int64_t ns;
    memcpy(&ps, &pos, sizeof ps);
    memcpy(&ns, &neg, sizeof ns);
    if ((ns > 0 && ps < INT64_MIN + ns) ||
        (ns < 0 && ps > INT64_MAX + ns)) {
        return ELF_EXEC_ERR_RELOC;
    }
    int64_t base = ps - ns;
    if (add > 0 && base > INT64_MAX - add) {
        return ELF_EXEC_ERR_RELOC;
    }
    if (add < 0 && base < INT64_MIN - add) {
        return ELF_EXEC_ERR_RELOC;
    }
    int64_t val = base + add;
    if (val < (int64_t)INT32_MIN || val > (int64_t)INT32_MAX) {
        return ELF_EXEC_ERR_RELOC;
    }
    *out = (uint32_t)(int32_t)val;
    return ELF_EXEC_OK;
}

static int calc_u32(uint64_t pos, int64_t add, uint32_t *out)
{
    uint64_t val;
    if (add < 0) {
        uint64_t mag = (uint64_t)(-(add + 1)) + 1u;
        if (pos < mag) {
            return ELF_EXEC_ERR_RELOC;
        }
        val = pos - mag;
    } else {
        if (pos > UINT64_MAX - (uint64_t)add) {
            return ELF_EXEC_ERR_RELOC;
        }
        val = pos + (uint64_t)add;
    }
    if (val > (uint64_t)UINT32_MAX) {
        return ELF_EXEC_ERR_RELOC;
    }
    *out = (uint32_t)val;
    return ELF_EXEC_OK;
}

static int calc_delta64(uint64_t pos, int64_t add, uint64_t neg, int64_t *out);

static int apply_reloc(uint8_t *buf, uint64_t buf_size, uint64_t off,
                       uint32_t type, uint64_t S, int64_t A, uint64_t P,
                       int use_plt, uint64_t L, int use_got, uint64_t G)
{
    uint64_t width = reloc_width(type);
    if (off > buf_size || width > buf_size - off) {
        return ELF_EXEC_ERR_RELOC;
    }
    uint8_t *p = buf + (size_t)off;
    switch (type) {
    case R_X86_64_NONE:
        return ELF_EXEC_OK;
    case R_X86_64_64: {
        uint64_t val = S + (uint64_t)A;
        wr_u64(p, val);
        return ELF_EXEC_OK;
    }
    case R_X86_64_PC64: {
        uint64_t val = S + (uint64_t)A - P;
        wr_u64(p, val);
        return ELF_EXEC_OK;
    }
    case R_X86_64_32: {
        uint32_t v = 0;
        int rc = calc_u32(S, A, &v);
        if (rc == ELF_EXEC_OK) {
            wr_u32(p, v);
        }
        return rc;
    }
    case R_X86_64_32S: {
        uint32_t v = 0;
        int rc = calc_s32(S, A, 0u, &v);
        if (rc == ELF_EXEC_OK) {
            wr_u32(p, v);
        }
        return rc;
    }
    case R_X86_64_PC32:
    case R_X86_64_PLT32: {
        uint64_t target = S;
        if (type == R_X86_64_PLT32 && use_plt) {
            target = L;
        }
        uint32_t v = 0;
        int rc = calc_s32(target, A, P, &v);
        if (rc == ELF_EXEC_OK) {
            wr_u32(p, v);
        }
        return rc;
    }
    case R_X86_64_GOTPCREL:
    case R_X86_64_GOTPCRELX:
    case R_X86_64_REX_GOTPCRELX:
    case R_X86_64_TLSGD:
    case R_X86_64_TLSLD:
    case R_X86_64_GOTTPOFF:
    case R_X86_64_GOTPC32_TLSDESC: {
        if (!use_got) {
            return ELF_EXEC_ERR_RELOC;
        }
        uint32_t v = 0;
        int rc = calc_s32(G, A, P, &v);
        if (rc == ELF_EXEC_OK) {
            wr_u32(p, v);
        }
        return rc;
    }
    case R_X86_64_TLSDESC_CALL:
        return ELF_EXEC_OK;
    case R_X86_64_DTPMOD64: {
        wr_u64(p, S);
        return ELF_EXEC_OK;
    }
    case R_X86_64_DTPOFF64:
    case R_X86_64_TPOFF64: {
        uint64_t val = S + (uint64_t)A;
        wr_u64(p, val);
        return ELF_EXEC_OK;
    }
    case R_X86_64_DTPOFF32:
    case R_X86_64_TPOFF32: {
        int64_t val = 0;
        int rc = calc_delta64(S, A, 0u, &val);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (val < INT32_MIN || val > INT32_MAX) {
            return ELF_EXEC_ERR_RELOC;
        }
        wr_u32(p, (uint32_t)(int32_t)val);
        return ELF_EXEC_OK;
    }
    default:
        return ELF_EXEC_ERR_UNSUPPORTED;
    }
}

static int calc_delta64(uint64_t pos, int64_t add, uint64_t neg, int64_t *out)
{
    int64_t ps;
    int64_t ns;
    memcpy(&ps, &pos, sizeof ps);
    memcpy(&ns, &neg, sizeof ns);
    if ((ns > 0 && ps < INT64_MIN + ns) ||
        (ns < 0 && ps > INT64_MAX + ns)) {
        return ELF_EXEC_ERR_RELOC;
    }
    int64_t base = ps - ns;
    if (add > 0 && base > INT64_MAX - add) {
        return ELF_EXEC_ERR_RELOC;
    }
    if (add < 0 && base < INT64_MIN - add) {
        return ELF_EXEC_ERR_RELOC;
    }
    *out = base + add;
    return ELF_EXEC_OK;
}

static int calc_abs_u64(uint64_t pos, int64_t add, uint64_t *out)
{
    if (add < 0) {
        uint64_t mag = (uint64_t)(-(add + 1)) + 1u;
        if (pos < mag) {
            return ELF_EXEC_ERR_RELOC;
        }
        *out = pos - mag;
    } else {
        if (pos > UINT64_MAX - (uint64_t)add) {
            return ELF_EXEC_ERR_RELOC;
        }
        *out = pos + (uint64_t)add;
    }
    return ELF_EXEC_OK;
}

static int arm64_patch_adrp(uint8_t *p, uint64_t value, uint64_t pc,
                            int nocheck)
{
    uint64_t target_page = value & ~UINT64_C(0xfff);
    uint64_t pc_page = pc & ~UINT64_C(0xfff);
    int64_t delta = (int64_t)target_page - (int64_t)pc_page;
    if ((delta % INT64_C(4096)) != 0) {
        return ELF_EXEC_ERR_RELOC;
    }
    int64_t pages = delta / INT64_C(4096);
    if (!nocheck &&
        (pages < -INT64_C(1048576) || pages > INT64_C(1048575))) {
        return ELF_EXEC_ERR_RELOC;
    }
    uint32_t u = (uint32_t)((uint64_t)pages & UINT64_C(0x1fffff));
    uint32_t word = rd_u32(p);
    uint32_t bits = ((u & 3u) << 29) | (((u >> 2) & 0x7ffffu) << 5);
    wr_u32(p, (word & ~0x60ffffe0u) | bits);
    return ELF_EXEC_OK;
}

static int arm64_patch_adr(uint8_t *p, int64_t delta)
{
    if (delta < -INT64_C(1048576) || delta > INT64_C(1048575)) {
        return ELF_EXEC_ERR_RELOC;
    }
    uint32_t u = (uint32_t)((uint64_t)delta & UINT64_C(0x1fffff));
    uint32_t word = rd_u32(p);
    uint32_t bits = ((u & 3u) << 29) | (((u >> 2) & 0x7ffffu) << 5);
    wr_u32(p, (word & ~0x60ffffe0u) | bits);
    return ELF_EXEC_OK;
}

static int arm64_patch_lo12(uint8_t *p, uint64_t value, unsigned shift)
{
    uint32_t imm = (uint32_t)(((value & UINT64_C(0xfff)) >> shift) & 0xfffu);
    uint32_t word = rd_u32(p);
    wr_u32(p, (word & ~0x003ffc00u) | (imm << 10));
    return ELF_EXEC_OK;
}

static int arm64_patch_movw(uint8_t *p, uint64_t raw_value, int64_t svalue,
                            unsigned group, int is_signed, int check)
{
    if (group > 3u) {
        return ELF_EXEC_ERR_RELOC;
    }
    if (check && group < 3u) {
        unsigned bits = 16u * (group + 1u);
        if (is_signed) {
            int64_t lim = INT64_C(1) << (bits - 1u);
            if (svalue < -lim || svalue > lim - 1) {
                return ELF_EXEC_ERR_RELOC;
            }
        } else if ((raw_value >> bits) != 0u) {
            return ELF_EXEC_ERR_RELOC;
        }
    }
    uint64_t value = is_signed ? (uint64_t)svalue : raw_value;
    uint32_t imm16 = (uint32_t)((value >> (16u * group)) & UINT64_C(0xffff));
    uint32_t word = rd_u32(p);
    wr_u32(p, (word & ~0x001fffe0u) | (imm16 << 5));
    return ELF_EXEC_OK;
}

static int arm64_branch_words(uint64_t target, int64_t add, uint64_t pc,
                              unsigned bits, int64_t *out_words)
{
    int64_t delta = 0;
    int rc = calc_delta64(target, add, pc, &delta);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    if ((delta % 4) != 0) {
        return ELF_EXEC_ERR_RELOC;
    }
    int64_t words = delta / 4;
    int64_t lo = -(INT64_C(1) << (bits - 1u));
    int64_t hi = (INT64_C(1) << (bits - 1u)) - 1;
    if (words < lo || words > hi) {
        return ELF_EXEC_ERR_RELOC;
    }
    *out_words = words;
    return ELF_EXEC_OK;
}

static int apply_reloc_arm64(uint8_t *buf, uint64_t buf_size, uint64_t off,
                             uint32_t type, uint64_t S, int64_t A, uint64_t P,
                             int use_plt, uint64_t L, int use_got,
                             uint64_t G, uint64_t GB)
{
    uint64_t width = arm64_reloc_width(type);
    if (off > buf_size || width > buf_size - off) {
        return ELF_EXEC_ERR_RELOC;
    }
    uint8_t *p = buf + (size_t)off;
    switch (type) {
    case R_AARCH64_NONE:
        return ELF_EXEC_OK;
    case R_AARCH64_ABS64: {
        uint64_t val = S + (uint64_t)A;
        wr_u64(p, val);
        return ELF_EXEC_OK;
    }
    case R_AARCH64_PREL64: {
        uint64_t val = S + (uint64_t)A - P;
        wr_u64(p, val);
        return ELF_EXEC_OK;
    }
    case R_AARCH64_ABS32: {
        uint64_t v = 0;
        int rc = calc_abs_u64(S, A, &v);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (v > UINT64_C(0xffffffff)) {
            return ELF_EXEC_ERR_RELOC;
        }
        wr_u32(p, (uint32_t)v);
        return ELF_EXEC_OK;
    }
    case R_AARCH64_ABS16: {
        uint64_t v = 0;
        int rc = calc_abs_u64(S, A, &v);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (v > UINT64_C(0xffff)) {
            return ELF_EXEC_ERR_RELOC;
        }
        wr_u16(p, (uint16_t)v);
        return ELF_EXEC_OK;
    }
    case R_AARCH64_PREL32: {
        int64_t delta = 0;
        int rc = calc_delta64(S, A, P, &delta);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (delta < INT32_MIN || delta > INT32_MAX) {
            return ELF_EXEC_ERR_RELOC;
        }
        wr_u32(p, (uint32_t)(int32_t)delta);
        return ELF_EXEC_OK;
    }
    case R_AARCH64_PREL16: {
        int64_t delta = 0;
        int rc = calc_delta64(S, A, P, &delta);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (delta < INT16_MIN || delta > INT16_MAX) {
            return ELF_EXEC_ERR_RELOC;
        }
        wr_u16(p, (uint16_t)(int16_t)delta);
        return ELF_EXEC_OK;
    }
    case R_AARCH64_ADR_PREL_PG_HI21:
    case R_AARCH64_ADR_PREL_PG_HI21_NC: {
        uint64_t value = 0;
        int rc = calc_abs_u64(S, A, &value);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        return arm64_patch_adrp(p, value, P,
                                type == R_AARCH64_ADR_PREL_PG_HI21_NC);
    }
    case R_AARCH64_ADR_PREL_LO21: {
        int64_t delta = 0;
        int rc = calc_delta64(S, A, P, &delta);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        return arm64_patch_adr(p, delta);
    }
    case R_AARCH64_ADD_ABS_LO12_NC: {
        uint64_t value = 0;
        int rc = calc_abs_u64(S, A, &value);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        return arm64_patch_lo12(p, value, 0u);
    }
    case R_AARCH64_LDST8_ABS_LO12_NC:
    case R_AARCH64_LDST16_ABS_LO12_NC:
    case R_AARCH64_LDST32_ABS_LO12_NC:
    case R_AARCH64_LDST64_ABS_LO12_NC:
    case R_AARCH64_LDST128_ABS_LO12_NC: {
        uint64_t value = 0;
        int rc = calc_abs_u64(S, A, &value);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        unsigned shift = 0u;
        if (type == R_AARCH64_LDST16_ABS_LO12_NC) {
            shift = 1u;
        } else if (type == R_AARCH64_LDST32_ABS_LO12_NC) {
            shift = 2u;
        } else if (type == R_AARCH64_LDST64_ABS_LO12_NC) {
            shift = 3u;
        } else if (type == R_AARCH64_LDST128_ABS_LO12_NC) {
            shift = 4u;
        }
        return arm64_patch_lo12(p, value, shift);
    }
    case R_AARCH64_MOVW_UABS_G0:
    case R_AARCH64_MOVW_UABS_G0_NC:
    case R_AARCH64_MOVW_UABS_G1:
    case R_AARCH64_MOVW_UABS_G1_NC:
    case R_AARCH64_MOVW_UABS_G2:
    case R_AARCH64_MOVW_UABS_G2_NC:
    case R_AARCH64_MOVW_UABS_G3: {
        uint64_t value = 0;
        int rc = calc_abs_u64(S, A, &value);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        unsigned group = 0u;
        if (type == R_AARCH64_MOVW_UABS_G1 ||
            type == R_AARCH64_MOVW_UABS_G1_NC) {
            group = 1u;
        } else if (type == R_AARCH64_MOVW_UABS_G2 ||
                   type == R_AARCH64_MOVW_UABS_G2_NC) {
            group = 2u;
        } else if (type == R_AARCH64_MOVW_UABS_G3) {
            group = 3u;
        }
        int check = (type == R_AARCH64_MOVW_UABS_G0 ||
                     type == R_AARCH64_MOVW_UABS_G1 ||
                     type == R_AARCH64_MOVW_UABS_G2);
        return arm64_patch_movw(p, value, (int64_t)value, group, 0, check);
    }
    case R_AARCH64_MOVW_SABS_G0:
    case R_AARCH64_MOVW_SABS_G1:
    case R_AARCH64_MOVW_SABS_G2: {
        int64_t sval = 0;
        int rc = calc_delta64(S, A, 0u, &sval);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        unsigned group = type == R_AARCH64_MOVW_SABS_G0
                             ? 0u
                             : (type == R_AARCH64_MOVW_SABS_G1 ? 1u : 2u);
        return arm64_patch_movw(p, (uint64_t)sval, sval, group, 1, 1);
    }
    case R_AARCH64_MOVW_PREL_G0:
    case R_AARCH64_MOVW_PREL_G0_NC:
    case R_AARCH64_MOVW_PREL_G1:
    case R_AARCH64_MOVW_PREL_G1_NC:
    case R_AARCH64_MOVW_PREL_G2:
    case R_AARCH64_MOVW_PREL_G2_NC:
    case R_AARCH64_MOVW_PREL_G3: {
        int64_t delta = 0;
        int rc = calc_delta64(S, A, P, &delta);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        unsigned group = 0u;
        if (type == R_AARCH64_MOVW_PREL_G1 ||
            type == R_AARCH64_MOVW_PREL_G1_NC) {
            group = 1u;
        } else if (type == R_AARCH64_MOVW_PREL_G2 ||
                   type == R_AARCH64_MOVW_PREL_G2_NC) {
            group = 2u;
        } else if (type == R_AARCH64_MOVW_PREL_G3) {
            group = 3u;
        }
        int check = (group < 3u && type != R_AARCH64_MOVW_PREL_G0_NC &&
                     type != R_AARCH64_MOVW_PREL_G1_NC &&
                     type != R_AARCH64_MOVW_PREL_G2_NC);
        return arm64_patch_movw(p, (uint64_t)delta, delta, group, 1,
                                 check);
    }
    case R_AARCH64_LD_PREL_LO19:
    case R_AARCH64_CONDBR19: {
        int64_t words = 0;
        int rc = arm64_branch_words(S, A, P, 19u, &words);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        uint32_t mask = type == R_AARCH64_LD_PREL_LO19 ? 0x00ffffe0u
                                                       : 0x00ffffe0u;
        wr_u32(p, (rd_u32(p) & ~mask) |
                       (((uint32_t)words & 0x7ffffu) << 5));
        return ELF_EXEC_OK;
    }
    case R_AARCH64_TSTBR14: {
        int64_t words = 0;
        int rc = arm64_branch_words(S, A, P, 14u, &words);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        wr_u32(p, (rd_u32(p) & ~0x0007ffe0u) |
                       (((uint32_t)words & 0x3fffu) << 5));
        return ELF_EXEC_OK;
    }
    case R_AARCH64_JUMP26:
    case R_AARCH64_CALL26: {
        uint64_t target = use_plt ? L : S;
        int64_t words = 0;
        int rc = arm64_branch_words(target, A, P, 26u, &words);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        wr_u32(p, (rd_u32(p) & ~0x03ffffffu) |
                       ((uint32_t)words & 0x03ffffffu));
        return ELF_EXEC_OK;
    }
    case R_AARCH64_ADR_GOT_PAGE:
    case R_AARCH64_TLSGD_ADR_PAGE21:
    case R_AARCH64_TLSLD_ADR_PAGE21:
    case R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21:
    case R_AARCH64_TLSDESC_ADR_PAGE21: {
        if (!use_got) {
            return ELF_EXEC_ERR_RELOC;
        }
        return arm64_patch_adrp(p, G, P, 0);
    }
    case R_AARCH64_TLSGD_ADR_PREL21:
    case R_AARCH64_TLSLD_ADR_PREL21:
    case R_AARCH64_TLSDESC_ADR_PREL21: {
        if (!use_got) {
            return ELF_EXEC_ERR_RELOC;
        }
        int64_t delta = 0;
        int rc = calc_delta64(G, A, P, &delta);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        return arm64_patch_adr(p, delta);
    }
    case R_AARCH64_LD64_GOT_LO12_NC:
    case R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC:
    case R_AARCH64_TLSDESC_LD64_LO12: {
        if (!use_got) {
            return ELF_EXEC_ERR_RELOC;
        }
        return arm64_patch_lo12(p, G, 3u);
    }
    case R_AARCH64_LD64_GOTPAGE_LO15: {
        if (!use_got) {
            return ELF_EXEC_ERR_RELOC;
        }
        uint64_t page = GB & ~UINT64_C(0xfff);
        uint64_t val = G - page;
        if ((G & 7u) != 0u || (val & 7u) != 0u || val > UINT64_C(0x7fff)) {
            return ELF_EXEC_ERR_RELOC;
        }
        uint32_t imm = (uint32_t)((val >> 3) & UINT64_C(0xfff));
        uint32_t word = rd_u32(p);
        wr_u32(p, (word & ~0x003ffc00u) | (imm << 10));
        return ELF_EXEC_OK;
    }
    case R_AARCH64_TLSGD_ADD_LO12_NC:
    case R_AARCH64_TLSLD_ADD_LO12_NC:
    case R_AARCH64_TLSDESC_ADD_LO12: {
        if (!use_got) {
            return ELF_EXEC_ERR_RELOC;
        }
        return arm64_patch_lo12(p, G, 0u);
    }
    case R_AARCH64_GOT_LD_PREL19:
    case R_AARCH64_TLSLD_LD_PREL19:
    case R_AARCH64_TLSIE_LD_GOTTPREL_PREL19:
    case R_AARCH64_TLSDESC_LD_PREL19: {
        if (!use_got) {
            return ELF_EXEC_ERR_RELOC;
        }
        int64_t words = 0;
        int rc = arm64_branch_words(G, A, P, 19u, &words);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        wr_u32(p, (rd_u32(p) & ~0x00ffffe0u) |
                       (((uint32_t)words & 0x7ffffu) << 5));
        return ELF_EXEC_OK;
    }
    case R_AARCH64_TLSDESC_LDR:
    case R_AARCH64_TLSDESC_ADD:
    case R_AARCH64_TLSDESC_CALL:
        return ELF_EXEC_OK;
    case R_AARCH64_GOTREL64: {
        if (!use_got) {
            return ELF_EXEC_ERR_RELOC;
        }
        uint64_t val = G + (uint64_t)A;
        wr_u64(p, val);
        return ELF_EXEC_OK;
    }
    case R_AARCH64_GOTREL32: {
        if (!use_got) {
            return ELF_EXEC_ERR_RELOC;
        }
        uint64_t v = 0;
        int rc = calc_abs_u64(G, A, &v);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (v > UINT64_C(0xffffffff)) {
            return ELF_EXEC_ERR_RELOC;
        }
        wr_u32(p, (uint32_t)v);
        return ELF_EXEC_OK;
    }
    case R_AARCH64_TLSLD_ADD_DTPREL_HI12:
    case R_AARCH64_TLSLE_ADD_TPREL_HI12: {
        int64_t val = 0;
        int rc = calc_delta64(S, A, 0u, &val);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (val < 0 || val > 0xffffff) {
            return ELF_EXEC_ERR_RELOC;
        }
        uint32_t imm = ((uint32_t)val >> 12) & 0xfffu;
        uint32_t word = rd_u32(p);
        wr_u32(p, (word & ~0x003ffc00u) | (imm << 10));
        return ELF_EXEC_OK;
    }
    case R_AARCH64_TLSLD_ADD_DTPREL_LO12:
    case R_AARCH64_TLSLE_ADD_TPREL_LO12: {
        int64_t val = 0;
        int rc = calc_delta64(S, A, 0u, &val);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        if (val < 0 || val > 0xfff) {
            return ELF_EXEC_ERR_RELOC;
        }
        return arm64_patch_lo12(p, (uint64_t)val, 0u);
    }
    case R_AARCH64_TLSLD_ADD_DTPREL_LO12_NC:
    case R_AARCH64_TLSLE_ADD_TPREL_LO12_NC: {
        int64_t val = 0;
        int rc = calc_delta64(S, A, 0u, &val);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        uint64_t v = (uint64_t)val;
        return arm64_patch_lo12(p, v, 0u);
    }
    case R_AARCH64_TLSLD_LDST8_DTPREL_LO12:
    case R_AARCH64_TLSLD_LDST8_DTPREL_LO12_NC:
    case R_AARCH64_TLSLD_LDST16_DTPREL_LO12:
    case R_AARCH64_TLSLD_LDST16_DTPREL_LO12_NC:
    case R_AARCH64_TLSLD_LDST32_DTPREL_LO12:
    case R_AARCH64_TLSLD_LDST32_DTPREL_LO12_NC:
    case R_AARCH64_TLSLD_LDST64_DTPREL_LO12:
    case R_AARCH64_TLSLD_LDST64_DTPREL_LO12_NC:
    case R_AARCH64_TLSLD_LDST128_DTPREL_LO12:
    case R_AARCH64_TLSLD_LDST128_DTPREL_LO12_NC:
    case R_AARCH64_TLSLE_LDST8_TPREL_LO12:
    case R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC:
    case R_AARCH64_TLSLE_LDST16_TPREL_LO12:
    case R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC:
    case R_AARCH64_TLSLE_LDST32_TPREL_LO12:
    case R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC:
    case R_AARCH64_TLSLE_LDST64_TPREL_LO12:
    case R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC:
    case R_AARCH64_TLSLE_LDST128_TPREL_LO12:
    case R_AARCH64_TLSLE_LDST128_TPREL_LO12_NC: {
        int64_t val = 0;
        int rc = calc_delta64(S, A, 0u, &val);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        unsigned shift = 0u;
        int checked = 0;
        switch (type) {
        case R_AARCH64_TLSLD_LDST8_DTPREL_LO12:
        case R_AARCH64_TLSLE_LDST8_TPREL_LO12:
            shift = 0u; checked = 1; break;
        case R_AARCH64_TLSLD_LDST8_DTPREL_LO12_NC:
        case R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC:
            shift = 0u; break;
        case R_AARCH64_TLSLD_LDST16_DTPREL_LO12:
        case R_AARCH64_TLSLE_LDST16_TPREL_LO12:
            shift = 1u; checked = 1; break;
        case R_AARCH64_TLSLD_LDST16_DTPREL_LO12_NC:
        case R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC:
            shift = 1u; break;
        case R_AARCH64_TLSLD_LDST32_DTPREL_LO12:
        case R_AARCH64_TLSLE_LDST32_TPREL_LO12:
            shift = 2u; checked = 1; break;
        case R_AARCH64_TLSLD_LDST32_DTPREL_LO12_NC:
        case R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC:
            shift = 2u; break;
        case R_AARCH64_TLSLD_LDST64_DTPREL_LO12:
        case R_AARCH64_TLSLE_LDST64_TPREL_LO12:
            shift = 3u; checked = 1; break;
        case R_AARCH64_TLSLD_LDST64_DTPREL_LO12_NC:
        case R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC:
            shift = 3u; break;
        case R_AARCH64_TLSLD_LDST128_DTPREL_LO12:
        case R_AARCH64_TLSLE_LDST128_TPREL_LO12:
            shift = 4u; checked = 1; break;
        default:
            shift = 4u; break;
        }
        if (checked && (val < 0 || val > 0xfff)) {
            return ELF_EXEC_ERR_RELOC;
        }
        return arm64_patch_lo12(p, (uint64_t)val, shift);
    }
    case R_AARCH64_TLSLE_MOVW_TPREL_G2:
    case R_AARCH64_TLSLE_MOVW_TPREL_G1:
    case R_AARCH64_TLSLE_MOVW_TPREL_G1_NC:
    case R_AARCH64_TLSLE_MOVW_TPREL_G0:
    case R_AARCH64_TLSLE_MOVW_TPREL_G0_NC: {
        int64_t val = 0;
        int rc = calc_delta64(S, A, 0u, &val);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        unsigned group = 0u;
        int check = 0;
        if (type == R_AARCH64_TLSLE_MOVW_TPREL_G2) {
            group = 2u; check = 1;
        } else if (type == R_AARCH64_TLSLE_MOVW_TPREL_G1) {
            group = 1u; check = 1;
        } else if (type == R_AARCH64_TLSLE_MOVW_TPREL_G1_NC) {
            group = 1u;
        } else if (type == R_AARCH64_TLSLE_MOVW_TPREL_G0) {
            group = 0u; check = 1;
        }
        return arm64_patch_movw(p, (uint64_t)val, val, group, 1, check);
    }
    default:
        return ELF_EXEC_ERR_UNSUPPORTED;
    }
}

static int riscv_patch_u(uint8_t *p, int64_t delta, uint32_t want_opcode)
{
    uint32_t word = rd_u32(p);
    if (want_opcode != 0u && (word & 0x7fu) != want_opcode) {
        return ELF_EXEC_ERR_RELOC;
    }
    if (!rv_delta_fits_s32(delta)) {
        return ELF_EXEC_ERR_RELOC;
    }
    uint32_t hi = rv_hi20_from_delta(delta);
    wr_u32(p, (word & 0x00000fffu) | (hi << 12));
    return ELF_EXEC_OK;
}

static int riscv_patch_hi20_abs(uint8_t *p, uint64_t value)
{
    uint32_t word = rd_u32(p);
    if ((word & 0x7fu) != 0x37u) {
        return ELF_EXEC_ERR_RELOC;
    }
    if (value > (uint64_t)INT32_MAX) {
        return ELF_EXEC_ERR_RELOC;
    }
    uint32_t hi = (uint32_t)((value + 0x800u) >> 12) & 0xfffffu;
    wr_u32(p, (word & 0x00000fffu) | (hi << 12));
    return ELF_EXEC_OK;
}

static void riscv_patch_lo12_i(uint8_t *p, uint64_t value)
{
    uint32_t word = rd_u32(p);
    uint32_t lo = (uint32_t)value & 0xfffu;
    wr_u32(p, (word & 0x000fffffu) | (lo << 20));
}

static int riscv_patch_lo12_s(uint8_t *p, uint64_t value)
{
    uint32_t word = rd_u32(p);
    if ((word & 0x7fu) != 0x23u) {
        return ELF_EXEC_ERR_RELOC;
    }
    uint32_t lo = (uint32_t)value & 0xfffu;
    wr_u32(p, (word & ~0xfe000f80u) | (((lo >> 5) & 0x7fu) << 25) |
                   ((lo & 0x1fu) << 7));
    return ELF_EXEC_OK;
}

/* Resolve the value produced by the HI20 relocation paired with a
 * R_RISCV_PCREL_LO12_I/S relocation.  The LO12 symbol names the local label
 * at the matching AUIPC/GOT_HI20/TLS_GOT_HI20/TLS_GD_HI20 instruction. */
static int riscv_pcrel_lo_target(const LinkCtx *ctx,
                                 const uint64_t grp_vaddr[GRP_COUNT],
                                 const GotVec *gots, uint64_t got_base_vaddr,
                                 int executable, const ResolvedSym *lo_res,
                                 uint64_t *out)
{
    uint64_t hi_pc = 0u;
    int rc = sym_address(grp_vaddr, lo_res, &hi_pc);
    if (rc != ELF_EXEC_OK) {
        return ELF_EXEC_ERR_RELOC;
    }
    for (int g = 0; g < GRP_COUNT; g++) {
        const RelocVec *rv = &ctx->relocs[g];
        for (size_t ri = 0; ri < rv->count; ri++) {
            const LinkReloc *hi = &rv->items[ri];
            if (hi->type != R_RISCV_PCREL_HI20 &&
                hi->type != R_RISCV_GOT_HI20 &&
                hi->type != R_RISCV_TLS_GOT_HI20 &&
                hi->type != R_RISCV_TLS_GD_HI20) {
                continue;
            }
            uint64_t p_hi = 0u;
            rc = add_u64(grp_vaddr[g], hi->offset, &p_hi);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            if (p_hi != hi_pc) {
                continue;
            }
            ResolvedSym hr;
            rc = resolve_reloc_sym(ctx, hi->obj_index, hi->sym_index,
                                   executable, &hr);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            int64_t delta = 0;
            if (hi->type == R_RISCV_PCREL_HI20) {
                uint64_t hs = 0u;
                rc = sym_address(grp_vaddr, &hr, &hs);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
                rc = calc_delta64(hs, hi->addend, p_hi, &delta);
            } else {
                uint8_t gk = GOT_KIND_NORMAL;
                if (hi->type == R_RISCV_TLS_GOT_HI20) {
                    gk = GOT_KIND_TPOFF;
                } else if (hi->type == R_RISCV_TLS_GD_HI20) {
                    gk = GOT_KIND_TLSGD;
                }
                SymKey key = resolved_key_kind(&hr, gk);
                size_t gi = 0u;
                if (!got_find(gots, &key, &gi)) {
                    return ELF_EXEC_ERR_RELOC;
                }
                uint64_t gv = 0u;
                rc = add_u64(got_base_vaddr, gots->items[gi].off, &gv);
                if (rc == ELF_EXEC_OK) {
                    rc = calc_delta64(gv, hi->addend, p_hi, &delta);
                }
            }
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            if (!rv_delta_fits_s32(delta)) {
                return ELF_EXEC_ERR_RELOC;
            }
            *out = (uint64_t)delta;
            return ELF_EXEC_OK;
        }
    }
    return ELF_EXEC_ERR_RELOC;
}

static int apply_reloc_riscv(uint8_t *buf, uint64_t buf_size, uint64_t off,
                             uint32_t type, uint64_t S, int64_t A,
                             uint64_t P, int use_plt, uint64_t L,
                             int use_got, uint64_t G)
{
    uint64_t width = riscv_reloc_width(type);
    if (off > buf_size || width > buf_size - off) {
        return ELF_EXEC_ERR_RELOC;
    }
    uint8_t *p = buf + (size_t)off;
    switch (type) {
    case R_RISCV_NONE:
    case R_RISCV_RELAX:
    case R_RISCV_ALIGN:
        return ELF_EXEC_OK;
    case R_RISCV_64: {
        uint64_t val = S + (uint64_t)A;
        wr_u64(p, val);
        return ELF_EXEC_OK;
    }
    case R_RISCV_32: {
        uint64_t v = 0;
        int rc = calc_abs_u64(S, A, &v);
        if (rc != ELF_EXEC_OK || v > UINT64_C(0xffffffff)) {
            return ELF_EXEC_ERR_RELOC;
        }
        wr_u32(p, (uint32_t)v);
        return ELF_EXEC_OK;
    }
    case R_RISCV_32_PCREL:
    case R_RISCV_PLT32: {
        uint64_t target = (type == R_RISCV_PLT32 && use_plt) ? L : S;
        int64_t delta = 0;
        int rc = calc_delta64(target, A, P, &delta);
        if (rc != ELF_EXEC_OK) {
            return ELF_EXEC_ERR_RELOC;
        }
        if (delta < INT32_MIN || delta > INT32_MAX) {
            return ELF_EXEC_ERR_RELOC;
        }
        wr_u32(p, (uint32_t)(int32_t)delta);
        return ELF_EXEC_OK;
    }
    case R_RISCV_BRANCH: {
        uint32_t word = rd_u32(p);
        if ((word & 0x7fu) != 0x63u) {
            return ELF_EXEC_ERR_RELOC;
        }
        int64_t delta = 0;
        int rc = calc_delta64(S, A, P, &delta);
        if (rc != ELF_EXEC_OK || (delta & 1) != 0 || delta < -4096 ||
            delta > 4094) {
            return ELF_EXEC_ERR_RELOC;
        }
        uint32_t u = (uint32_t)delta;
        uint32_t imm = ((u >> 12) & 1u) << 31 |
                       ((u >> 5) & 0x3fu) << 25 |
                       ((u >> 1) & 0xfu) << 8 |
                       ((u >> 11) & 1u) << 7;
        wr_u32(p, (word & ~0xfe000f80u) | imm);
        return ELF_EXEC_OK;
    }
    case R_RISCV_JAL: {
        uint32_t word = rd_u32(p);
        if ((word & 0x7fu) != 0x6fu) {
            return ELF_EXEC_ERR_RELOC;
        }
        int64_t delta = 0;
        int rc = calc_delta64(S, A, P, &delta);
        if (rc != ELF_EXEC_OK || (delta & 1) != 0 || delta < -1048576 ||
            delta > 1048574) {
            return ELF_EXEC_ERR_RELOC;
        }
        uint32_t u = (uint32_t)delta;
        uint32_t imm = ((u >> 20) & 1u) << 31 |
                       ((u >> 1) & 0x3ffu) << 21 |
                       ((u >> 11) & 1u) << 20 |
                       ((u >> 12) & 0xffu) << 12;
        wr_u32(p, (word & 0x00000fffu) | imm);
        return ELF_EXEC_OK;
    }
    case R_RISCV_CALL:
    case R_RISCV_CALL_PLT: {
        uint64_t target = (type == R_RISCV_CALL_PLT && use_plt) ? L : S;
        int64_t delta = 0;
        int rc = calc_delta64(target, A, P, &delta);
        if (rc != ELF_EXEC_OK || (delta & 1) != 0) {
            return ELF_EXEC_ERR_RELOC;
        }
        uint32_t auipc = rd_u32(p);
        uint32_t jalr = rd_u32(p + 4u);
        if ((auipc & 0x7fu) != 0x17u || (jalr & 0x7fu) != 0x67u) {
            return ELF_EXEC_ERR_RELOC;
        }
        if (!rv_delta_fits_s32(delta)) {
            return ELF_EXEC_ERR_RELOC;
        }
        uint32_t hi = rv_hi20_from_delta(delta);
        uint32_t lo = (uint32_t)delta & 0xfffu;
        wr_u32(p, (auipc & 0x00000fffu) | (hi << 12));
        wr_u32(p + 4u, (jalr & 0x000fffffu) | (lo << 20));
        return ELF_EXEC_OK;
    }
    case R_RISCV_PCREL_HI20: {
        int64_t delta = 0;
        int rc = calc_delta64(S, A, P, &delta);
        if (rc != ELF_EXEC_OK) {
            return ELF_EXEC_ERR_RELOC;
        }
        return riscv_patch_u(p, delta, 0x17u);
    }
    case R_RISCV_GOT_HI20: {
        if (!use_got) {
            return ELF_EXEC_ERR_RELOC;
        }
        int64_t delta = 0;
        int rc = calc_delta64(G, A, P, &delta);
        if (rc != ELF_EXEC_OK) {
            return ELF_EXEC_ERR_RELOC;
        }
        return riscv_patch_u(p, delta, 0x17u);
    }
    case R_RISCV_HI20: {
        uint64_t v = 0;
        int rc = calc_abs_u64(S, A, &v);
        if (rc != ELF_EXEC_OK) {
            return ELF_EXEC_ERR_RELOC;
        }
        return riscv_patch_hi20_abs(p, v);
    }
    case R_RISCV_LO12_I:
    case R_RISCV_PCREL_LO12_I: {
        uint64_t v = 0;
        if (type == R_RISCV_PCREL_LO12_I) {
            if (A != 0) {
                return ELF_EXEC_ERR_RELOC;
            }
            v = S;
        } else {
            int rc = calc_abs_u64(S, A, &v);
            if (rc != ELF_EXEC_OK) {
                return ELF_EXEC_ERR_RELOC;
            }
        }
        uint32_t op = rd_u32(p) & 0x7fu;
        if (op != 0x03u && op != 0x13u && op != 0x1bu && op != 0x67u) {
            return ELF_EXEC_ERR_RELOC;
        }
        riscv_patch_lo12_i(p, v);
        return ELF_EXEC_OK;
    }
    case R_RISCV_LO12_S:
    case R_RISCV_PCREL_LO12_S: {
        uint64_t v = 0;
        if (type == R_RISCV_PCREL_LO12_S) {
            if (A != 0) {
                return ELF_EXEC_ERR_RELOC;
            }
            v = S;
        } else {
            int rc = calc_abs_u64(S, A, &v);
            if (rc != ELF_EXEC_OK) {
                return ELF_EXEC_ERR_RELOC;
            }
        }
        return riscv_patch_lo12_s(p, v);
    }
    case R_RISCV_TLS_GOT_HI20:
    case R_RISCV_TLS_GD_HI20: {
        if (!use_got) {
            return ELF_EXEC_ERR_RELOC;
        }
        int64_t delta = 0;
        int rc = calc_delta64(G, A, P, &delta);
        if (rc != ELF_EXEC_OK) {
            return ELF_EXEC_ERR_RELOC;
        }
        return riscv_patch_u(p, delta, 0x17u);
    }
    case R_RISCV_TPREL_HI20: {
        int64_t val = 0;
        int rc = calc_delta64(S, A, 0u, &val);
        if (rc != ELF_EXEC_OK) {
            return ELF_EXEC_ERR_RELOC;
        }
        return riscv_patch_u(p, val, 0x37u);
    }
    case R_RISCV_TPREL_LO12_I:
    case R_RISCV_TPREL_I: {
        uint64_t v = 0;
        int rc = calc_abs_u64(S, A, &v);
        if (rc != ELF_EXEC_OK) {
            return ELF_EXEC_ERR_RELOC;
        }
        uint32_t op = rd_u32(p) & 0x7fu;
        if (op != 0x03u && op != 0x13u && op != 0x1bu && op != 0x67u) {
            return ELF_EXEC_ERR_RELOC;
        }
        riscv_patch_lo12_i(p, v);
        return ELF_EXEC_OK;
    }
    case R_RISCV_TPREL_LO12_S:
    case R_RISCV_TPREL_S: {
        uint64_t v = 0;
        int rc = calc_abs_u64(S, A, &v);
        if (rc != ELF_EXEC_OK) {
            return ELF_EXEC_ERR_RELOC;
        }
        return riscv_patch_lo12_s(p, v);
    }
    case R_RISCV_TPREL_ADD: {
        uint32_t word = rd_u32(p);
        if ((word & 0xfe00007fu) != 0x33u ||
            ((word >> 12) & 0x7u) != 0u ||
            ((word >> 20) & 0x1fu) != 4u) {
            return ELF_EXEC_ERR_RELOC;
        }
        return ELF_EXEC_OK;
    }
    case R_RISCV_ADD8:
    case R_RISCV_ADD16:
    case R_RISCV_ADD32:
    case R_RISCV_ADD64:
    case R_RISCV_SUB8:
    case R_RISCV_SUB16:
    case R_RISCV_SUB32:
    case R_RISCV_SUB64: {
        int is_sub = type == R_RISCV_SUB8 || type == R_RISCV_SUB16 ||
                     type == R_RISCV_SUB32 || type == R_RISCV_SUB64;
        uint64_t val = S + (uint64_t)A;
        if (is_sub) {
            val = ~val + 1u;
        }
        if (width == 1u) {
            p[0] = (uint8_t)(p[0] + (uint8_t)val);
        } else if (width == 2u) {
            wr_u16(p, (uint16_t)(rd_u16(p) + (uint16_t)val));
        } else if (width == 4u) {
            wr_u32(p, rd_u32(p) + (uint32_t)val);
        } else {
            wr_u64(p, rd_u64(p) + val);
        }
        return ELF_EXEC_OK;
    }
    default:
        return ELF_EXEC_ERR_UNSUPPORTED;
    }
}

static int arm64_build_plt_stub(uint8_t *out, uint64_t stub_addr,
                                uint64_t slot_addr)
{
    uint64_t target_page = slot_addr & ~UINT64_C(0xfff);
    uint64_t stub_page = stub_addr & ~UINT64_C(0xfff);
    int64_t delta = (int64_t)target_page - (int64_t)stub_page;
    if ((delta % INT64_C(4096)) != 0) {
        return ELF_EXEC_ERR_RELOC;
    }
    int64_t pages = delta / INT64_C(4096);
    if (pages < -INT64_C(1048576) || pages > INT64_C(1048575)) {
        return ELF_EXEC_ERR_RELOC;
    }
    uint32_t u = (uint32_t)((uint64_t)pages & UINT64_C(0x1fffff));
    uint32_t adrp = 0x90000000u | ((u & 3u) << 29) |
                    (((u >> 2) & 0x7ffffu) << 5) | 16u;
    uint32_t lo12 = ((uint32_t)(slot_addr & UINT64_C(0xfff)) >> 3) & 0xfffu;
    uint32_t ldr = 0xf9400000u | (lo12 << 10) | (16u << 5) | 17u;
    wr_u32(out + 0u, adrp);
    wr_u32(out + 4u, ldr);
    wr_u32(out + 8u, 0xd61f0220u); /* br x17 */
    wr_u32(out + 12u, 0xd503201fu); /* nop */
    return ELF_EXEC_OK;
}

/* AArch64 lazy PLT stub: adrp/ldr/add/br so x16 holds the GOT.PLT slot
 * address on entry to PLT0 for the dynamic resolver. */
static int arm64_build_plt_stub_lazy(uint8_t *out, uint64_t stub_addr,
                                     uint64_t slot_addr)
{
    uint64_t target_page = slot_addr & ~UINT64_C(0xfff);
    uint64_t stub_page = stub_addr & ~UINT64_C(0xfff);
    int64_t delta = (int64_t)target_page - (int64_t)stub_page;
    if ((delta % INT64_C(4096)) != 0) {
        return ELF_EXEC_ERR_RELOC;
    }
    int64_t pages = delta / INT64_C(4096);
    if (pages < -INT64_C(1048576) || pages > INT64_C(1048575)) {
        return ELF_EXEC_ERR_RELOC;
    }
    uint32_t u = (uint32_t)((uint64_t)pages & UINT64_C(0x1fffff));
    uint32_t adrp = 0x90000000u | ((u & 3u) << 29) |
                    (((u >> 2) & 0x7ffffu) << 5) | 16u;
    uint32_t lo = (uint32_t)(slot_addr & UINT64_C(0xfff));
    uint32_t ldr = 0xf9400000u | ((lo >> 3) << 10) |
                   (16u << 5) | 17u;
    uint32_t add = 0x91000210u | (lo << 10);
    wr_u32(out + 0u, adrp);
    wr_u32(out + 4u, ldr);
    wr_u32(out + 8u, add);
    wr_u32(out + 12u, 0xd61f0220u); /* br x17 */
    return ELF_EXEC_OK;
}

/* RISC-V 64 eager PLT stub (16 bytes):
 *   auipc t3, %pcrel_hi(slot)   ; t3 = &GOT.PLT slot
 *   ld    t3, %pcrel_lo(t3)
 *   jalr  t1, 0(t3)             ; jump to resolved target (ra preserved)
 *   nop
 */
static int riscv_build_plt_stub(uint8_t *out, uint64_t stub_addr,
                                uint64_t slot_addr)
{
    int64_t delta = (int64_t)slot_addr - (int64_t)stub_addr;
    if (!rv_delta_fits_s32(delta)) {
        return ELF_EXEC_ERR_RELOC;
    }
    uint32_t hi = rv_hi20_from_delta(delta);
    uint32_t lo = (uint32_t)delta & 0xfffu;
    wr_u32(out + 0u, rv_insn_auipc(28u, hi));
    wr_u32(out + 4u, rv_insn_ld(28u, 28u, (int32_t)lo));
    wr_u32(out + 8u, rv_insn_jalr(6u, 28u, 0));
    wr_u32(out + 12u, rv_insn_nop());
    return ELF_EXEC_OK;
}

static int build_exec_symbols(const LinkCtx *ctx,
                              const uint64_t group_vaddr[GRP_COUNT],
                              ElfExecSymbol **out_syms, size_t *out_count)
{
    size_t cap = ctx->globals.count;
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        cap += ctx->objs[oi].sym_count;
    }
    ElfExecSymbol *syms =
        (ElfExecSymbol *)calloc(cap == 0u ? 1u : cap, sizeof *syms);
    if (syms == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }
    size_t count = 0u;
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        const LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->sym_count; si++) {
            const LinkSym *s = &obj->syms[si];
            if (s->bind != STB_LOCAL || s->type == STT_SECTION ||
                s->name[0] == '\0' || !s->alive) {
                continue;
            }
            ElfExecSymbol e;
            memset(&e, 0, sizeof e);
            e.name = s->name;
            e.size = s->size;
            e.bind = ELF_EXEC_SYM_LOCAL;
            e.type = s->type <= STT_SECTION ? (int)s->type
                                            : ELF_EXEC_TYPE_NOTYPE;
            if (s->group >= 0) {
                e.section = s->group == GRP_TDATA
                                ? ELF_EXEC_SECTION_TLS_DATA
                                : s->group == GRP_TBSS
                                      ? ELF_EXEC_SECTION_TLS_BSS
                                      : s->group;
                e.value = s->value;
            } else if (s->is_abs) {
                e.section = ELF_EXEC_SECTION_ABS;
                e.value = s->value;
            } else {
                continue;
            }
            syms[count++] = e;
        }
    }
    for (size_t gi = 0; gi < ctx->globals.count; gi++) {
        const GlobalSym *g = &ctx->globals.items[gi];
        if (!g->defined || g->name == NULL || g->name[0] == '\0' ||
            !g->alive) {
            continue;
        }
        ElfExecSymbol e;
        memset(&e, 0, sizeof e);
        e.name = g->name;
        e.size = g->size;
        e.bind = g->def_bind == STB_WEAK ? ELF_EXEC_SYM_WEAK
                                          : ELF_EXEC_SYM_GLOBAL;
        e.type = g->type <= STT_SECTION ? (int)g->type
                                        : ELF_EXEC_TYPE_NOTYPE;
        if (g->kind == 2) {
            e.section = ELF_EXEC_SECTION_ABS;
            e.value = g->value;
        } else if (g->kind == 1 && g->group >= 0) {
            e.section = g->group == GRP_TDATA
                            ? ELF_EXEC_SECTION_TLS_DATA
                            : g->group == GRP_TBSS
                                  ? ELF_EXEC_SECTION_TLS_BSS
                                  : g->group;
            e.value = g->value;
        } else {
            continue;
        }
        syms[count++] = e;
    }
    (void)group_vaddr;
    *out_syms = syms;
    *out_count = count;
    return ELF_EXEC_OK;
}

typedef struct {
    size_t obj;
    uint32_t sec;
} GcWorkItem;

static void gc_mark_section(LinkCtx *ctx, size_t obj_index, uint32_t sec_index,
                            GcWorkItem *queue, size_t *tail)
{
    if (obj_index >= ctx->obj_count) {
        return;
    }
    LinkObj *obj = &ctx->objs[obj_index];
    if ((size_t)sec_index >= obj->section_count) {
        return;
    }
    LinkSection *ls = &obj->sections[sec_index];
    if (ls->group < 0 || ls->group == GRP_BSS || ls->alive) {
        return;
    }
    ls->alive = 1u;
    queue[*tail].obj = obj_index;
    queue[*tail].sec = sec_index;
    (*tail)++;
}

static void gc_mark_section_by_value(LinkCtx *ctx, int group, uint64_t value,
                                     GcWorkItem *queue, size_t *tail)
{
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->section_count; si++) {
            LinkSection *ls = &obj->sections[si];
            if (ls->group != group) {
                continue;
            }
            if (value >= ls->orig_off &&
                value - ls->orig_off < ls->size) {
                gc_mark_section(ctx, oi, (uint32_t)si, queue, tail);
                return;
            }
        }
    }
}

/* --------------------------------------------------------------------- */
/* Link-time section-level ICF (size_pass-backed)                         */
/* --------------------------------------------------------------------- */

static int dyn_is_got_reloc(int arch, uint32_t type);
static int dyn_is_plt_reloc(int arch, uint32_t type);

/* Canonical relocation target for section-level ICF.  Targets that resolve
 * into an ICF-eligible allocated section are represented item-relative so
 * equivalent folded sections yield equal targets; every other target (bss,
 * absolute, undefined, GOT/PLT slot) is pinned by a deterministic key and
 * modelled in size_pass by a unique phantom constant. */
typedef enum {
    ICF_TGT_ITEM = 0,
    ICF_TGT_PIN_SECTION = 1,
    ICF_TGT_PIN_GLOBAL = 2,
    ICF_TGT_PIN_GOT = 3,
    ICF_TGT_PIN_PLT = 4,
    ICF_TGT_PIN_ABS = 5,
    ICF_TGT_PIN_ZERO = 6,
    ICF_TGT_PIN_UNDEF = 7
} IcfTargetKind;

typedef struct {
    IcfTargetKind kind;
    uint32_t item;        /* ICF_TGT_ITEM: SpInput item index */
    uint8_t item_is_func; /* ICF_TGT_ITEM: item lives in functions[] */
    size_t obj;           /* pinned section / GOT owner object */
    uint32_t sec;         /* pinned section index */
    uint64_t value;       /* global index, GOT/PLT key, or absolute value */
    uint32_t sym_index;   /* local GOT symbol index */
    const char *name;     /* undefined symbol name */
    uint32_t phantom;     /* phantom SpInput constant index (pinned) */
    int64_t addend;       /* canonical addend (A + target offset delta) */
} IcfTarget;

typedef struct {
    size_t offset; /* offset inside the owning section */
    SpRelocKind sp_kind;
    uint32_t type; /* ELF relocation type */
    IcfTarget tgt;
} IcfReloc;

typedef struct {
    IcfTargetKind kind;
    size_t obj;
    uint32_t sec;
    uint64_t value;
    uint32_t sym_index;
    const char *name;
} IcfPhantomKey;

typedef struct {
    IcfPhantomKey key;
    uint32_t const_index; /* SpInput constant index */
} IcfPhantom;

typedef struct {
    size_t member; /* flat section id */
    size_t rep;    /* flat section id of representative */
} IcfFold;

typedef struct {
    LinkCtx *ctx;
    int force_plt;
    size_t total_sections;
    size_t *obj_base;   /* [obj_count + 1] */
    size_t *flat_obj;   /* [total_sections] */
    uint32_t *flat_sec; /* [total_sections] */
    size_t *rel_first;  /* [total_sections] offset in group reloc vector */
    size_t *rel_num;    /* [total_sections] relocation count */
    uint8_t *eligible;  /* [total_sections] */
    uint32_t *item_of;  /* [total_sections] item index or SP_NO_INDEX */
    uint8_t *item_is_func;
    size_t nfunc;
    size_t nconst;      /* includes phantoms */
    size_t nconst_real; /* live eligible RODATA/DATA sections */
    size_t *func_flat;
    size_t *const_flat;
    SpFunction *funcs;
    SpConstant *consts;
    SpReloc *sp_relocs;
    IcfReloc *irelocs;
    size_t nreloc;
    size_t *reloc_start;
    size_t *reloc_count;
    IcfPhantom *phantoms;
    size_t nphantoms;
    size_t phantom_cap;
    uint8_t *phantom_data;
    size_t *rep_of;  /* [total_sections] canonical representative */
    uint8_t *folded; /* [total_sections] still folded */
    IcfFold *folds;
    size_t nfolds;
    size_t fold_cap;
    IcfReloc *scratch;
    size_t scratch_cap;
    uint8_t *out_has_phantom;
} IcfPlan;

static void icf_plan_free(IcfPlan *p)
{
    if (p == NULL) {
        return;
    }
    free(p->obj_base);
    free(p->flat_obj);
    free(p->flat_sec);
    free(p->rel_first);
    free(p->rel_num);
    free(p->eligible);
    free(p->item_of);
    free(p->item_is_func);
    free(p->func_flat);
    free(p->const_flat);
    free(p->funcs);
    free(p->consts);
    free(p->sp_relocs);
    free(p->irelocs);
    free(p->reloc_start);
    free(p->reloc_count);
    free(p->phantoms);
    free(p->phantom_data);
    free(p->rep_of);
    free(p->folded);
    free(p->folds);
    free(p->scratch);
    free(p->out_has_phantom);
    memset(p, 0, sizeof *p);
}

static const LinkSection *icf_section_at(const IcfPlan *p, size_t flat)
{
    return &p->ctx->objs[p->flat_obj[flat]].sections[p->flat_sec[flat]];
}

static LinkSection *icf_section_mut(IcfPlan *p, size_t flat)
{
    return &p->ctx->objs[p->flat_obj[flat]].sections[p->flat_sec[flat]];
}

static int icf_reloc_supported(int arch, uint32_t type)
{
    if (arch == (int)EM_RISCV) {
        switch (type) {
        case R_RISCV_NONE:
        case R_RISCV_32:
        case R_RISCV_64:
        case R_RISCV_BRANCH:
        case R_RISCV_JAL:
        case R_RISCV_CALL:
        case R_RISCV_CALL_PLT:
        case R_RISCV_GOT_HI20:
        case R_RISCV_PCREL_HI20:
        case R_RISCV_PCREL_LO12_I:
        case R_RISCV_PCREL_LO12_S:
        case R_RISCV_HI20:
        case R_RISCV_LO12_I:
        case R_RISCV_LO12_S:
        case R_RISCV_ADD32:
        case R_RISCV_SUB32:
        case R_RISCV_ADD64:
        case R_RISCV_SUB64:
        case R_RISCV_32_PCREL:
        case R_RISCV_PLT32:
            return 1;
        default:
            return 0;
        }
    }
    if (arch == (int)EM_AARCH64) {
        switch (type) {
        case R_AARCH64_NONE:
        case R_AARCH64_ABS64:
        case R_AARCH64_ABS32:
        case R_AARCH64_ABS16:
        case R_AARCH64_PREL64:
        case R_AARCH64_PREL32:
        case R_AARCH64_PREL16:
        case R_AARCH64_MOVW_UABS_G0:
        case R_AARCH64_MOVW_UABS_G0_NC:
        case R_AARCH64_MOVW_UABS_G1:
        case R_AARCH64_MOVW_UABS_G1_NC:
        case R_AARCH64_MOVW_UABS_G2:
        case R_AARCH64_MOVW_UABS_G2_NC:
        case R_AARCH64_MOVW_UABS_G3:
        case R_AARCH64_MOVW_SABS_G0:
        case R_AARCH64_MOVW_SABS_G1:
        case R_AARCH64_MOVW_SABS_G2:
        case R_AARCH64_LD_PREL_LO19:
        case R_AARCH64_ADR_PREL_LO21:
        case R_AARCH64_ADR_PREL_PG_HI21:
        case R_AARCH64_ADR_PREL_PG_HI21_NC:
        case R_AARCH64_ADD_ABS_LO12_NC:
        case R_AARCH64_LDST8_ABS_LO12_NC:
        case R_AARCH64_LDST16_ABS_LO12_NC:
        case R_AARCH64_LDST32_ABS_LO12_NC:
        case R_AARCH64_LDST64_ABS_LO12_NC:
        case R_AARCH64_LDST128_ABS_LO12_NC:
        case R_AARCH64_TSTBR14:
        case R_AARCH64_CONDBR19:
        case R_AARCH64_JUMP26:
        case R_AARCH64_CALL26:
        case R_AARCH64_MOVW_PREL_G0:
        case R_AARCH64_MOVW_PREL_G0_NC:
        case R_AARCH64_MOVW_PREL_G1:
        case R_AARCH64_MOVW_PREL_G1_NC:
        case R_AARCH64_MOVW_PREL_G2:
        case R_AARCH64_MOVW_PREL_G2_NC:
        case R_AARCH64_MOVW_PREL_G3:
        case R_AARCH64_GOT_LD_PREL19:
        case R_AARCH64_ADR_GOT_PAGE:
        case R_AARCH64_LD64_GOT_LO12_NC:
        case R_AARCH64_LD64_GOTPAGE_LO15:
            return 1;
        default:
            return 0;
        }
    }
    switch (type) {
    case R_X86_64_NONE:
    case R_X86_64_64:
    case R_X86_64_PC32:
    case R_X86_64_PC64:
    case R_X86_64_PLT32:
    case R_X86_64_GOTPCREL:
    case R_X86_64_GOTPCRELX:
    case R_X86_64_REX_GOTPCRELX:
    case R_X86_64_32:
    case R_X86_64_32S:
        return 1;
    default:
        return 0;
    }
}

/* size_pass only needs relocation width plus skeleton identity; for AArch64
 * map 8-byte relocations to ABS64 and 4-byte (instruction/word) relocations
 * to ABS32.  Exact ELF types are still compared during fixed-point
 * verification. */
static int icf_sp_kind(int arch, uint32_t type, SpRelocKind *out)
{
    if (arch == (int)EM_RISCV) {
        uint64_t w = riscv_reloc_width(type);
        if (w == 8u) {
            *out = SP_RELOC_ABS64;
            return 1;
        }
        if (w == 4u) {
            *out = SP_RELOC_ABS32;
            return 1;
        }
        return 0;
    }
    if (arch == (int)EM_AARCH64) {
        uint64_t w = arm64_reloc_width(type);
        if (w == 8u) {
            *out = SP_RELOC_ABS64;
            return 1;
        }
        if (w == 4u || w == 2u) {
            *out = SP_RELOC_ABS32;
            return 1;
        }
        return 0;
    }
    switch (type) {
    case R_X86_64_64:
    case R_X86_64_PC64:
        *out = SP_RELOC_ABS64;
        return 1;
    case R_X86_64_32:
    case R_X86_64_32S:
        *out = SP_RELOC_ABS32;
        return 1;
    case R_X86_64_PC32:
    case R_X86_64_PLT32:
    case R_X86_64_GOTPCREL:
    case R_X86_64_GOTPCRELX:
    case R_X86_64_REX_GOTPCRELX:
        *out = SP_RELOC_PC32;
        return 1;
    default:
        return 0;
    }
}

static int icf_phantom_key_eq(const IcfPhantomKey *a,
                              const IcfPhantomKey *b)
{
    if (a->kind != b->kind || a->obj != b->obj || a->sec != b->sec ||
        a->value != b->value || a->sym_index != b->sym_index) {
        return 0;
    }
    if (a->kind == ICF_TGT_PIN_UNDEF) {
        const char *na = a->name == NULL ? "" : a->name;
        const char *nb = b->name == NULL ? "" : b->name;
        return strcmp(na, nb) == 0;
    }
    return 1;
}

static int icf_add_phantom(IcfPlan *p, const IcfPhantomKey *key,
                           uint32_t *out_const)
{
    for (size_t i = 0; i < p->nphantoms; i++) {
        if (icf_phantom_key_eq(&p->phantoms[i].key, key)) {
            *out_const = p->phantoms[i].const_index;
            return ELF_EXEC_OK;
        }
    }
    if (p->nphantoms == p->phantom_cap) {
        size_t ncap = p->phantom_cap == 0u ? 8u : p->phantom_cap * 2u;
        if (ncap < p->phantom_cap ||
            ncap > SIZE_MAX / sizeof(IcfPhantom)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        IcfPhantom *q =
            (IcfPhantom *)realloc(p->phantoms, ncap * sizeof(IcfPhantom));
        if (q == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        p->phantoms = q;
        p->phantom_cap = ncap;
    }
    uint64_t idx = (uint64_t)p->nconst_real + (uint64_t)p->nphantoms;
    if (idx >= (uint64_t)SP_NO_INDEX) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    IcfPhantom *ph = &p->phantoms[p->nphantoms];
    ph->key = *key;
    ph->const_index = (uint32_t)idx;
    p->nphantoms++;
    *out_const = ph->const_index;
    return ELF_EXEC_OK;
}

static int icf_bind_phantom(IcfPlan *p, IcfTarget *t)
{
    IcfPhantomKey key;
    memset(&key, 0, sizeof key);
    key.kind = t->kind;
    key.obj = t->obj;
    key.sec = t->sec;
    key.value = t->value;
    key.sym_index = t->sym_index;
    key.name = t->kind == ICF_TGT_PIN_UNDEF ? t->name : NULL;
    uint32_t const_index = 0u;
    int rc = icf_add_phantom(p, &key, &const_index);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    t->phantom = const_index;
    return ELF_EXEC_OK;
}

/* Map one ELF relocation to a canonical ICF target.  The caller has already
 * verified that the relocation type is supported for ICF (`icf_reloc_
 * supported`).  Pinned targets are registered as phantom constants. */
static int icf_map_target(IcfPlan *p, const LinkReloc *rel, IcfTarget *t)
{
    LinkCtx *ctx = p->ctx;
    memset(t, 0, sizeof *t);
    t->addend = rel->addend;
    if (rel->obj_index >= ctx->obj_count) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const LinkObj *obj = &ctx->objs[rel->obj_index];
    if ((size_t)rel->sym_index >= obj->sym_count) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    const LinkSym *sym = &obj->syms[rel->sym_index];

    int arch = ctx->arch;

    /* GOT slots are keyed by the resolved symbol key (SymKey). */
    if (dyn_is_got_reloc(arch, rel->type)) {
        if (sym->bind != STB_LOCAL) {
            if (sym->global_index < 0) {
                t->kind = ICF_TGT_PIN_UNDEF;
                t->name = sym->name;
            } else {
                t->kind = ICF_TGT_PIN_GOT;
                t->obj = SIZE_MAX;
                t->sym_index = UINT32_MAX;
                t->value = (uint64_t)sym->global_index;
            }
        } else {
            t->kind = ICF_TGT_PIN_GOT;
            t->obj = rel->obj_index;
            t->sym_index = rel->sym_index;
            t->value = 0u;
        }
        return icf_bind_phantom(p, t);
    }

    int have_def = 0;
    int have_pin_global = 0;
    int have_pin_section = 0;
    int have_abs = 0;
    int have_zero = 0;
    int have_undef = 0;
    int is_global_sym = 0;
    size_t def_obj = 0u;
    size_t pin_obj = 0u;
    size_t gidx = 0u;
    uint32_t def_sec = UINT32_MAX;
    uint32_t pin_sec = 0u;
    uint64_t def_delta = 0u;
    uint64_t abs_value = 0u;
    const char *undef_name = "";

    if (sym->bind == STB_LOCAL) {
        if (sym->group == GRP_BSS) {
            if (sym->section_index >= obj->section_count) {
                have_undef = 1;
                undef_name = sym->name;
            } else {
                const LinkSection *bss_ls =
                    &obj->sections[sym->section_index];
                have_pin_section = 1;
                pin_obj = rel->obj_index;
                pin_sec = sym->section_index;
                def_delta = sym->value - bss_ls->orig_off;
            }
        } else if (sym->group >= 0) {
            if (sym->section_index >= obj->section_count) {
                have_undef = 1;
                undef_name = sym->name;
            } else {
                const LinkSection *def_ls =
                    &obj->sections[sym->section_index];
                have_def = 1;
                def_obj = rel->obj_index;
                def_sec = sym->section_index;
                def_delta = sym->value - def_ls->orig_off;
            }
        } else if (sym->is_abs) {
            have_abs = 1;
            abs_value = sym->value;
        } else {
            have_undef = 1;
            undef_name = sym->name;
        }
    } else {
        is_global_sym = 1;
        if (sym->global_index < 0) {
            have_undef = 1;
            undef_name = sym->name;
        } else {
            gidx = (size_t)sym->global_index;
            const GlobalSym *g = &ctx->globals.items[gidx];
            if (g->defined) {
                if (g->kind == 2) {
                    have_abs = 1;
                    abs_value = g->value;
                } else if (g->kind == 1 && g->group == GRP_BSS) {
                    have_pin_global = 1;
                    def_delta = g->value;
                } else if (g->kind == 1 && g->group >= 0 &&
                           g->def_obj < ctx->obj_count &&
                           (size_t)g->def_section <
                               ctx->objs[g->def_obj].section_count) {
                    const LinkSection *def_ls =
                        &ctx->objs[g->def_obj].sections[g->def_section];
                    have_def = 1;
                    def_obj = g->def_obj;
                    def_sec = g->def_section;
                    def_delta = g->value >= def_ls->orig_off
                                    ? g->value - def_ls->orig_off
                                    : 0u;
                } else {
                    have_undef = 1;
                    undef_name = g->name != NULL ? g->name : sym->name;
                }
            } else if (g->bind == STB_WEAK) {
                have_zero = 1;
            } else {
                have_undef = 1;
                undef_name = g->name != NULL ? g->name : sym->name;
            }
        }
    }

    /* Under FORCE_PLT, PLT32/CALL26/JUMP26 calls to defined global text
     * symbols target a generated PLT stub keyed by the symbol (matching
     * link_executable). */
    if (dyn_is_plt_reloc(arch, rel->type) && p->force_plt && is_global_sym &&
        have_def && ctx->objs[def_obj].sections[def_sec].group == GRP_TEXT) {
        t->kind = ICF_TGT_PIN_PLT;
        t->value = (uint64_t)gidx;
        t->addend = rel->addend;
        return icf_bind_phantom(p, t);
    }

    int64_t delta = 0;
    if (have_def || have_pin_global || have_pin_section) {
        if (def_delta > (uint64_t)INT64_MAX) {
            /* Defensive: treat unrepresentable offsets as pinned names. */
            have_def = 0;
            have_pin_global = 0;
            have_pin_section = 0;
            have_abs = 0;
            have_zero = 0;
            have_undef = 1;
            undef_name = sym->name;
        } else {
            delta = (int64_t)def_delta;
        }
    }

    if (have_def) {
        const LinkSection *def_ls = &ctx->objs[def_obj].sections[def_sec];
        if (def_ls->group == GRP_BSS) {
            if (is_global_sym) {
                have_pin_global = 1;
            } else {
                have_pin_section = 1;
                pin_obj = def_obj;
                pin_sec = def_sec;
            }
            have_def = 0;
        } else {
            size_t flat = p->obj_base[def_obj] + (size_t)def_sec;
            uint32_t item = p->item_of[flat];
            if (item != SP_NO_INDEX) {
                int64_t total = 0;
                if (rel->addend > 0 && delta > INT64_MAX - rel->addend) {
                    total = INT64_MAX;
                } else if (rel->addend < 0 &&
                           delta < INT64_MIN - rel->addend) {
                    total = INT64_MIN;
                } else {
                    total = rel->addend + delta;
                }
                t->kind = ICF_TGT_ITEM;
                t->item = item;
                t->item_is_func = p->item_is_func[flat];
                t->addend = total;
                return ELF_EXEC_OK;
            }
            if (is_global_sym) {
                have_pin_global = 1;
            } else {
                have_pin_section = 1;
                pin_obj = def_obj;
                pin_sec = def_sec;
            }
            have_def = 0;
        }
    }

    if (have_pin_global) {
        t->kind = ICF_TGT_PIN_GLOBAL;
        t->value = (uint64_t)gidx;
        t->addend = rel->addend + delta;
        return icf_bind_phantom(p, t);
    }
    if (have_pin_section) {
        t->kind = ICF_TGT_PIN_SECTION;
        t->obj = pin_obj;
        t->sec = pin_sec;
        t->addend = rel->addend + delta;
        return icf_bind_phantom(p, t);
    }
    if (have_abs) {
        t->kind = ICF_TGT_PIN_ABS;
        t->value = abs_value;
        t->addend = rel->addend;
        return icf_bind_phantom(p, t);
    }
    if (have_zero) {
        t->kind = ICF_TGT_PIN_ZERO;
        t->addend = rel->addend;
        return icf_bind_phantom(p, t);
    }
    (void)have_undef;
    t->kind = ICF_TGT_PIN_UNDEF;
    t->name = undef_name;
    t->addend = rel->addend;
    return icf_bind_phantom(p, t);
}

static size_t icf_item_flat(const IcfPlan *p, uint32_t item, int is_func)
{
    if (is_func != 0) {
        if ((size_t)item >= p->nfunc) {
            return SIZE_MAX;
        }
        return p->func_flat[item];
    }
    if ((size_t)item >= p->nconst_real) {
        return SIZE_MAX;
    }
    return p->const_flat[item];
}

static int icf_u64_cmp(uint64_t a, uint64_t b)
{
    if (a != b) {
        return a < b ? -1 : 1;
    }
    return 0;
}

static int icf_target_cmp(const IcfPlan *p, const size_t *rep_of,
                          const IcfTarget *a, const IcfTarget *b)
{
    int ak = a->kind == ICF_TGT_ITEM ? 0 : 1;
    int bk = b->kind == ICF_TGT_ITEM ? 0 : 1;
    if (ak != bk) {
        return ak < bk ? -1 : 1;
    }
    if (ak == 0) {
        size_t fa = icf_item_flat(p, a->item, a->item_is_func);
        size_t fb = icf_item_flat(p, b->item, b->item_is_func);
        if (fa < p->total_sections) {
            fa = rep_of[fa];
        }
        if (fb < p->total_sections) {
            fb = rep_of[fb];
        }
        int c = icf_u64_cmp((uint64_t)fa, (uint64_t)fb);
        if (c != 0) {
            return c;
        }
        return icf_u64_cmp((uint64_t)a->addend, (uint64_t)b->addend);
    }
    if (a->kind != b->kind) {
        return (int)a->kind < (int)b->kind ? -1 : 1;
    }
    int c = icf_u64_cmp((uint64_t)a->obj, (uint64_t)b->obj);
    if (c != 0) {
        return c;
    }
    c = icf_u64_cmp((uint64_t)a->sec, (uint64_t)b->sec);
    if (c != 0) {
        return c;
    }
    c = icf_u64_cmp(a->value, b->value);
    if (c != 0) {
        return c;
    }
    c = icf_u64_cmp((uint64_t)a->sym_index, (uint64_t)b->sym_index);
    if (c != 0) {
        return c;
    }
    if (a->kind == ICF_TGT_PIN_UNDEF) {
        const char *na = a->name == NULL ? "" : a->name;
        const char *nb = b->name == NULL ? "" : b->name;
        int sc = strcmp(na, nb);
        if (sc != 0) {
            return sc < 0 ? -1 : 1;
        }
    }
    return icf_u64_cmp((uint64_t)a->addend, (uint64_t)b->addend);
}

static int icf_rec_cmp(const IcfPlan *p, const size_t *rep_of,
                       const IcfReloc *a, const IcfReloc *b)
{
    if (a->offset != b->offset) {
        return a->offset < b->offset ? -1 : 1;
    }
    if (a->type != b->type) {
        return a->type < b->type ? -1 : 1;
    }
    return icf_target_cmp(p, rep_of, &a->tgt, &b->tgt);
}

static void icf_merge_sort_recs(const IcfPlan *p, const size_t *rep_of,
                                IcfReloc *arr, IcfReloc *tmp, size_t lo,
                                size_t hi)
{
    if (hi - lo < 2u) {
        return;
    }
    size_t mid = lo + (hi - lo) / 2u;
    icf_merge_sort_recs(p, rep_of, arr, tmp, lo, mid);
    icf_merge_sort_recs(p, rep_of, arr, tmp, mid, hi);
    size_t i = lo;
    size_t j = mid;
    size_t k = lo;
    while (i < mid && j < hi) {
        if (icf_rec_cmp(p, rep_of, &arr[i], &arr[j]) <= 0) {
            tmp[k] = arr[i];
            i++;
        } else {
            tmp[k] = arr[j];
            j++;
        }
        k++;
    }
    while (i < mid) {
        tmp[k] = arr[i];
        i++;
        k++;
    }
    while (j < hi) {
        tmp[k] = arr[j];
        j++;
        k++;
    }
    for (size_t t = lo; t < hi; t++) {
        arr[t] = tmp[t];
    }
}

static int icf_scratch_reserve(IcfPlan *p, size_t n)
{
    if (n <= p->scratch_cap) {
        return ELF_EXEC_OK;
    }
    if (n > SIZE_MAX / sizeof(IcfReloc)) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    IcfReloc *q = (IcfReloc *)realloc(p->scratch, n * sizeof(IcfReloc));
    if (q == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }
    p->scratch = q;
    p->scratch_cap = n;
    return ELF_EXEC_OK;
}

/* Full ELF-accurate equivalence check between two live sections under the
 * current fold mapping: same group/size, identical sorted relocation records
 * (offset, ELF type, canonical target) and identical bytes outside the
 * relocation fields (relocations always overwrite their whole field). */
static int icf_sections_equiv(IcfPlan *p, size_t flat_a, size_t flat_b)
{
    const LinkSection *a = icf_section_at(p, flat_a);
    const LinkSection *b = icf_section_at(p, flat_b);
    if (a->group != b->group) {
        return 0;
    }
    if (a->group != GRP_TEXT && a->group != GRP_RODATA) {
        return 0;
    }
    if (!a->alive || !b->alive) {
        return 0;
    }
    if (a->size != b->size || a->size > (uint64_t)SIZE_MAX) {
        return 0;
    }
    size_t size = (size_t)a->size;
    size_t na = p->reloc_count[flat_a];
    size_t nb = p->reloc_count[flat_b];
    if (na != nb) {
        return 0;
    }
    size_t sa = p->reloc_start[flat_a];
    size_t sb = p->reloc_start[flat_b];
    if (na > 0u) {
        int rc = icf_scratch_reserve(p, na);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        icf_merge_sort_recs(p, p->rep_of, p->irelocs + sa, p->scratch, 0u,
                            na);
        icf_merge_sort_recs(p, p->rep_of, p->irelocs + sb, p->scratch, 0u,
                            nb);
        for (size_t i = 0; i < na; i++) {
            if (icf_rec_cmp(p, p->rep_of, &p->irelocs[sa + i],
                            &p->irelocs[sb + i]) != 0) {
                return 0;
            }
        }
    }
    size_t pos = 0u;
    for (size_t i = 0; i < na; i++) {
        size_t off = p->irelocs[sa + i].offset;
        size_t width =
            (p->ctx->arch == (int)EM_AARCH64 ||
             p->ctx->arch == (int)EM_RISCV)
                ? 0u
                : (size_t)reloc_width(p->irelocs[sa + i].type);
        if (off > size || width > size - off) {
            return 0;
        }
        if (off > pos) {
            if (a->data == NULL || b->data == NULL) {
                return 0;
            }
            if (memcmp(a->data + pos, b->data + pos, off - pos) != 0) {
                return 0;
            }
        }
        if (off + width > pos) {
            pos = off + width;
        }
    }
    if (pos < size) {
        if (a->data == NULL || b->data == NULL) {
            return 0;
        }
        if (memcmp(a->data + pos, b->data + pos, size - pos) != 0) {
            return 0;
        }
    }
    return 1;
}

static int icf_add_fold(IcfPlan *p, size_t member, size_t rep)
{
    if (member == rep) {
        return ELF_EXEC_OK;
    }
    if (p->nfolds == p->fold_cap) {
        size_t ncap = p->fold_cap == 0u ? 8u : p->fold_cap * 2u;
        if (ncap < p->fold_cap || ncap > SIZE_MAX / sizeof(IcfFold)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        IcfFold *q = (IcfFold *)realloc(p->folds, ncap * sizeof(IcfFold));
        if (q == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        p->folds = q;
        p->fold_cap = ncap;
    }
    p->folds[p->nfolds].member = member;
    p->folds[p->nfolds].rep = rep;
    p->nfolds++;
    p->folded[member] = 1u;
    p->rep_of[member] = rep;
    return ELF_EXEC_OK;
}

static int icf_build_input(IcfPlan *p, SpInput *input, SpSection sections[3])
{
    sections[0].name = "text";
    sections[0].kind = SP_SECTION_CODE;
    sections[0].alignment = 1u;
    sections[0].flags = SP_SECTION_F_RETAIN;
    sections[1].name = "rodata";
    sections[1].kind = SP_SECTION_RODATA;
    sections[1].alignment = 1u;
    sections[1].flags = SP_SECTION_F_RETAIN;
    sections[2].name = "data";
    sections[2].kind = SP_SECTION_DATA;
    sections[2].alignment = 1u;
    sections[2].flags = SP_SECTION_F_RETAIN;

    p->funcs = p->nfunc == 0u
                   ? NULL
                   : (SpFunction *)calloc(p->nfunc, sizeof(SpFunction));
    if (p->nfunc > 0u && p->funcs == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }
    p->consts = p->nconst == 0u
                    ? NULL
                    : (SpConstant *)calloc(p->nconst, sizeof(SpConstant));
    if (p->nconst > 0u && p->consts == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }
    for (size_t k = 0; k < p->nfunc; k++) {
        size_t flat = p->func_flat[k];
        const LinkSection *ls = icf_section_at(p, flat);
        SpFunction *f = &p->funcs[k];
        f->name = ls->name != NULL ? ls->name : "";
        f->section = 0u;
        f->code = ls->data;
        f->code_len = (size_t)ls->size;
        f->alignment = (uint32_t)ls->align;
        if (p->reloc_count[flat] > 0u) {
            f->relocs = &p->sp_relocs[p->reloc_start[flat]];
            f->reloc_count = p->reloc_count[flat];
        }
    }
    for (size_t k = 0; k < p->nconst_real; k++) {
        size_t flat = p->const_flat[k];
        const LinkSection *ls = icf_section_at(p, flat);
        SpConstant *c = &p->consts[k];
        c->name = ls->name != NULL ? ls->name : "";
        c->section = ls->group == GRP_RODATA ? 1u : 2u;
        c->kind = SP_CONST_BLOB;
        c->data = ls->data;
        c->len = (size_t)ls->size;
        c->alignment = (uint32_t)ls->align;
        if (p->reloc_count[flat] > 0u) {
            c->relocs = &p->sp_relocs[p->reloc_start[flat]];
            c->reloc_count = p->reloc_count[flat];
        }
    }
    if (p->nphantoms > 0u) {
        if (p->nphantoms > SIZE_MAX / 16u) {
            return ELF_EXEC_ERR_TOO_LARGE;
        }
        p->phantom_data = (uint8_t *)calloc(p->nphantoms * 16u, 1u);
        if (p->phantom_data == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        static const uint8_t k_magic[8] = { 'L', 'A', 'N', 'G', 'I', 'C',
                                            'F', 0x01 };
        for (size_t i = 0; i < p->nphantoms; i++) {
            uint8_t *pd = p->phantom_data + i * 16u;
            memcpy(pd, k_magic, sizeof k_magic);
            uint64_t ord = (uint64_t)i;
            for (unsigned b = 0; b < 8u; b++) {
                pd[8u + b] = (uint8_t)((ord >> (b * 8u)) & 0xffu);
            }
            SpConstant *c = &p->consts[p->nconst_real + i];
            c->name = "icf.phantom";
            c->section = 1u;
            c->kind = SP_CONST_BLOB;
            c->data = pd;
            c->len = 16u;
            c->alignment = 1u;
        }
    }
    memset(input, 0, sizeof *input);
    input->sections = sections;
    input->section_count = 3u;
    input->functions = p->funcs;
    input->function_count = p->nfunc;
    input->constants = p->consts;
    input->constant_count = p->nconst;
    input->entry_function = SP_NO_INDEX;
    return ELF_EXEC_OK;
}

/* Run the size_pass-backed ICF stage over live input sections and mark
 * folded sections on the linker model.  Folds are re-verified against full
 * ELF relocation semantics until a fixed point; verification failures
 * simply un-fold the affected member (deterministic, conservative).
 * Validation errors from size_pass (for example overlapping relocations)
 * make ICF a no-op; allocation failures propagate. */
static int icf_apply(LinkCtx *ctx, const ElfLinkOptions *opts)
{
    IcfPlan p;
    memset(&p, 0, sizeof p);
    p.ctx = ctx;
    p.force_plt = (opts->link_flags & ELF_LINK_FLAG_FORCE_PLT) != 0u;
    SpResult res;
    size_pass_result_init(&res);
    int rc = ELF_EXEC_OK;
    size_t total = 0u;
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        if (ctx->objs[oi].section_count > SIZE_MAX - total) {
            return ELF_EXEC_ERR_TOO_LARGE;
        }
        total += ctx->objs[oi].section_count;
    }
    if (total == 0u) {
        return ELF_EXEC_OK;
    }
    p.total_sections = total;
    p.obj_base = (size_t *)calloc(ctx->obj_count + 1u, sizeof(size_t));
    p.flat_obj = (size_t *)calloc(total, sizeof(size_t));
    p.flat_sec = (uint32_t *)calloc(total, sizeof(uint32_t));
    p.rel_first = (size_t *)calloc(total, sizeof(size_t));
    p.rel_num = (size_t *)calloc(total, sizeof(size_t));
    p.eligible = (uint8_t *)calloc(total, 1u);
    p.item_of = (uint32_t *)calloc(total, sizeof(uint32_t));
    p.item_is_func = (uint8_t *)calloc(total, 1u);
    p.reloc_start = (size_t *)calloc(total, sizeof(size_t));
    p.reloc_count = (size_t *)calloc(total, sizeof(size_t));
    p.rep_of = (size_t *)calloc(total, sizeof(size_t));
    p.folded = (uint8_t *)calloc(total, 1u);
    if (p.obj_base == NULL || p.flat_obj == NULL || p.flat_sec == NULL ||
        p.rel_first == NULL || p.rel_num == NULL || p.eligible == NULL ||
        p.item_of == NULL || p.item_is_func == NULL ||
        p.reloc_start == NULL || p.reloc_count == NULL ||
        p.rep_of == NULL || p.folded == NULL) {
        rc = ELF_EXEC_ERR_NOMEM;
        goto done;
    }
    for (size_t flat = 0; flat < total; flat++) {
        p.item_of[flat] = SP_NO_INDEX;
        p.rep_of[flat] = flat;
    }
    p.obj_base[0] = 0u;
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        p.obj_base[oi + 1u] =
            p.obj_base[oi] + ctx->objs[oi].section_count;
        for (size_t si = 0; si < ctx->objs[oi].section_count; si++) {
            size_t flat = p.obj_base[oi] + si;
            p.flat_obj[flat] = oi;
            p.flat_sec[flat] = (uint32_t)si;
        }
    }
    /* Relocation sections are parsed in ascending (object, section) order,
     * so each section's relocations are contiguous in its group vector. */
    for (int g = 0; g < GRP_BSS; g++) {
        const RelocVec *rv = &ctx->relocs[g];
        for (size_t ri = 0; ri < rv->count; ri++) {
            const LinkReloc *rel = &rv->items[ri];
            if (rel->obj_index >= ctx->obj_count) {
                continue;
            }
            const LinkObj *obj = &ctx->objs[rel->obj_index];
            if ((size_t)rel->src_section >= obj->section_count) {
                continue;
            }
            size_t flat =
                p.obj_base[rel->obj_index] + (size_t)rel->src_section;
            if (p.rel_num[flat] == 0u) {
                p.rel_first[flat] = ri;
            }
            p.rel_num[flat]++;
        }
    }
    /* ICF eligibility depends only on the relocation types of a section. */
    for (size_t flat = 0; flat < total; flat++) {
        const LinkSection *ls = icf_section_at(&p, flat);
        if (!ls->alive) {
            continue;
        }
        if (ls->group != GRP_TEXT && ls->group != GRP_RODATA &&
            ls->group != GRP_DATA) {
            continue;
        }
        const RelocVec *rv = &ctx->relocs[ls->group];
        if (p.rel_first[flat] > rv->count ||
            p.rel_num[flat] > rv->count - p.rel_first[flat]) {
            continue;
        }
        int ok = 1;
        for (size_t k = 0; k < p.rel_num[flat]; k++) {
            if (!icf_reloc_supported(
                    ctx->arch,
                    rv->items[p.rel_first[flat] + k].type)) {
                ok = 0;
                break;
            }
        }
        p.eligible[flat] = ok != 0 ? 1u : 0u;
    }
    size_t nfunc = 0u;
    size_t nconst_real = 0u;
    for (size_t flat = 0; flat < total; flat++) {
        if (!p.eligible[flat]) {
            continue;
        }
        if (icf_section_at(&p, flat)->group == GRP_TEXT) {
            nfunc++;
        } else {
            nconst_real++;
        }
    }
    if (nfunc > (size_t)SP_NO_INDEX - 1u ||
        nconst_real > (size_t)SP_NO_INDEX - 1u) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto done;
    }
    p.nfunc = nfunc;
    p.nconst_real = nconst_real;
    p.nconst = nconst_real;
    p.func_flat =
        nfunc == 0u ? NULL
                    : (size_t *)calloc(nfunc, sizeof(size_t));
    p.const_flat =
        nconst_real == 0u ? NULL
                          : (size_t *)calloc(nconst_real, sizeof(size_t));
    if ((nfunc > 0u && p.func_flat == NULL) ||
        (nconst_real > 0u && p.const_flat == NULL)) {
        rc = ELF_EXEC_ERR_NOMEM;
        goto done;
    }
    {
        size_t fi = 0u;
        size_t ci = 0u;
        for (size_t flat = 0; flat < total; flat++) {
            if (!p.eligible[flat]) {
                continue;
            }
            if (icf_section_at(&p, flat)->group == GRP_TEXT) {
                p.item_of[flat] = (uint32_t)fi;
                p.item_is_func[flat] = 1u;
                p.func_flat[fi] = flat;
                fi++;
            } else {
                p.item_of[flat] = (uint32_t)ci;
                p.item_is_func[flat] = 0u;
                p.const_flat[ci] = flat;
                ci++;
            }
        }
    }
    /* Count non-NONE relocations per eligible section. */
    size_t nrel = 0u;
    for (size_t flat = 0; flat < total; flat++) {
        if (!p.eligible[flat]) {
            continue;
        }
        const LinkSection *ls = icf_section_at(&p, flat);
        const RelocVec *rv = &ctx->relocs[ls->group];
        size_t count = 0u;
        for (size_t k = 0; k < p.rel_num[flat]; k++) {
            if (rv->items[p.rel_first[flat] + k].type != R_X86_64_NONE) {
                count++;
            }
        }
        p.reloc_start[flat] = nrel;
        p.reloc_count[flat] = count;
        if (count > SIZE_MAX - nrel) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
            goto done;
        }
        nrel += count;
    }
    if (nrel > SIZE_MAX / sizeof(IcfReloc) ||
        nrel > SIZE_MAX / sizeof(SpReloc)) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto done;
    }
    p.nreloc = nrel;
    if (nrel > 0u) {
        p.sp_relocs = (SpReloc *)calloc(nrel, sizeof(SpReloc));
        p.irelocs = (IcfReloc *)calloc(nrel, sizeof(IcfReloc));
        if (p.sp_relocs == NULL || p.irelocs == NULL) {
            rc = ELF_EXEC_ERR_NOMEM;
            goto done;
        }
    }
    for (size_t flat = 0; flat < total; flat++) {
        if (!p.eligible[flat]) {
            continue;
        }
        const LinkSection *ls = icf_section_at(&p, flat);
        const RelocVec *rv = &ctx->relocs[ls->group];
        size_t dst = p.reloc_start[flat];
        for (size_t k = 0; k < p.rel_num[flat]; k++) {
            const LinkReloc *rel = &rv->items[p.rel_first[flat] + k];
            if (rel->type == R_X86_64_NONE) {
                continue;
            }
            IcfTarget tgt;
            rc = icf_map_target(&p, rel, &tgt);
            if (rc != ELF_EXEC_OK) {
                goto done;
            }
            SpRelocKind sk = SP_RELOC_ABS64;
            if (!icf_sp_kind(ctx->arch, rel->type, &sk)) {
                rc = ELF_EXEC_ERR_UNSUPPORTED;
                goto done;
            }
            if (rel->input_offset > (uint64_t)SIZE_MAX) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                goto done;
            }
            IcfReloc *ir = &p.irelocs[dst];
            ir->offset = (size_t)rel->input_offset;
            ir->sp_kind = sk;
            ir->type = rel->type;
            ir->tgt = tgt;
            SpReloc *sr = &p.sp_relocs[dst];
            sr->offset = (size_t)rel->input_offset;
            sr->kind = sk;
            sr->addend = tgt.addend;
            if (tgt.kind == ICF_TGT_ITEM) {
                sr->target_kind = tgt.item_is_func != 0u
                                      ? SP_TARGET_FUNCTION
                                      : SP_TARGET_CONSTANT;
                sr->target_index = tgt.item;
            } else {
                sr->target_kind = SP_TARGET_CONSTANT;
                sr->target_index = tgt.phantom;
            }
            dst++;
        }
        if (dst != p.reloc_start[flat] + p.reloc_count[flat]) {
            rc = ELF_EXEC_ERR_INVALID;
            goto done;
        }
    }
    if (nconst_real > (size_t)SP_NO_INDEX - 1u ||
        p.nphantoms > (size_t)SP_NO_INDEX - 1u -
                          nconst_real) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto done;
    }
    p.nconst = nconst_real + p.nphantoms;
    SpSection sections[3];
    SpInput input;
    rc = icf_build_input(&p, &input, sections);
    if (rc != ELF_EXEC_OK) {
        goto done;
    }
    int sp_rc = size_pass_run(&input, &res);
    if (sp_rc == SP_ERR_NOMEM) {
        rc = ELF_EXEC_ERR_NOMEM;
        goto done;
    }
    if (sp_rc != SP_OK) {
        /* Conservative: unsupported/overlapping input shapes simply do not
         * fold; the linker itself still validates and applies relocations. */
        rc = ELF_EXEC_OK;
        goto done;
    }
    for (size_t i = 0; i < p.nfunc; i++) {
        const SpFunctionAlias *a = &res.function_aliases[i];
        if (a->alive == 0u || a->output_index == SP_NO_INDEX) {
            continue;
        }
        if (a->representative_input == a->input_index ||
            (size_t)a->representative_input >= p.nfunc) {
            continue;
        }
        rc = icf_add_fold(&p, p.func_flat[i],
                          p.func_flat[a->representative_input]);
        if (rc != ELF_EXEC_OK) {
            goto done;
        }
    }
    if (p.nphantoms > 0u && res.constant_alias_count > 0u) {
        size_t nout = res.constant_count;
        p.out_has_phantom =
            (uint8_t *)calloc(nout == 0u ? 1u : nout, 1u);
        if (p.out_has_phantom == NULL) {
            rc = ELF_EXEC_ERR_NOMEM;
            goto done;
        }
        for (size_t i = 0; i < p.nphantoms; i++) {
            const SpConstantAlias *a =
                &res.constant_aliases[nconst_real + i];
            if (a->alive != 0u && a->output_index < nout) {
                p.out_has_phantom[a->output_index] = 1u;
            }
        }
    }
    for (size_t i = 0; i < nconst_real; i++) {
        size_t flat = p.const_flat[i];
        if (icf_section_at(&p, flat)->group != GRP_RODATA) {
            continue;
        }
        const SpConstantAlias *a = &res.constant_aliases[i];
        if (a->alive == 0u || a->output_index == SP_NO_INDEX) {
            continue;
        }
        if (p.out_has_phantom != NULL &&
            a->output_index < res.constant_count &&
            p.out_has_phantom[a->output_index] != 0u) {
            continue;
        }
        if (a->representative_input == a->input_index ||
            (size_t)a->representative_input >= nconst_real) {
            continue;
        }
        size_t rep_flat = p.const_flat[a->representative_input];
        if (icf_section_at(&p, rep_flat)->group != GRP_RODATA) {
            continue;
        }
        rc = icf_add_fold(&p, flat, rep_flat);
        if (rc != ELF_EXEC_OK) {
            goto done;
        }
    }
    /* Fixed point: drop any fold whose ELF-accurate verification fails under
     * the current mapping (un-folding can invalidate dependent folds). */
    int changed = 1;
    while (changed != 0) {
        changed = 0;
        for (size_t f = 0; f < p.nfolds; f++) {
            size_t member = p.folds[f].member;
            size_t rep = p.folds[f].rep;
            if (p.folded[member] == 0u || p.rep_of[member] != rep ||
                p.rep_of[rep] != rep) {
                continue;
            }
            int eq = icf_sections_equiv(&p, member, rep);
            if (eq < 0) {
                rc = eq;
                goto done;
            }
            if (eq == 0) {
                p.rep_of[member] = member;
                p.folded[member] = 0u;
                changed = 1;
            }
        }
    }
    for (size_t f = 0; f < p.nfolds; f++) {
        size_t member = p.folds[f].member;
        size_t rep = p.folds[f].rep;
        if (p.folded[member] == 0u || p.rep_of[member] != rep ||
            p.rep_of[rep] != rep || member == rep) {
            continue;
        }
        LinkSection *mls = icf_section_mut(&p, member);
        LinkSection *rls = icf_section_mut(&p, rep);
        if (mls->group != rls->group || mls->size != rls->size) {
            continue;
        }
        mls->icf_folded = 1u;
        mls->icf_rep = rls;
        if (mls->align > rls->align) {
            rls->align = mls->align;
        }
    }

done:
    size_pass_result_free(&res);
    icf_plan_free(&p);
    return rc;
}

/* Section layout pass: optional mark-and-sweep GC, optional size_pass-
 * backed ICF, then deterministic compaction, symbol remapping and relocation
 * remapping.  Only data-bearing allocated groups (text, rodata, data) are
 * collected; `.bss` sections are retained so common/local-common offsets
 * remain stable.  Folded ICF sections share their representative's offset,
 * have zero footprint in the compacted layout, keep their symbols (remapped
 * to the representative address) and drop their duplicate relocations. */
static int sections_pass(LinkCtx *ctx, const ElfLinkOptions *opts,
                         GlobalSym *entry_g, int root_rt_init,
                         int root_hidden, int do_gc, int do_icf)
{
    if (do_gc) {
        size_t total_sections = 0u;
        for (size_t oi = 0; oi < ctx->obj_count; oi++) {
            total_sections += ctx->objs[oi].section_count;
        }
        GcWorkItem *queue = NULL;
        if (total_sections > 0u) {
            if (total_sections > SIZE_MAX / sizeof *queue) {
                return ELF_EXEC_ERR_TOO_LARGE;
            }
            queue = (GcWorkItem *)calloc(total_sections, sizeof *queue);
            if (queue == NULL) {
                return ELF_EXEC_ERR_NOMEM;
            }
        }
        for (size_t oi = 0; oi < ctx->obj_count; oi++) {
            LinkObj *obj = &ctx->objs[oi];
            for (size_t si = 0; si < obj->section_count; si++) {
                LinkSection *ls = &obj->sections[si];
                if (ls->group >= 0 && ls->group != GRP_BSS &&
                    ls->group != GRP_TDATA && ls->group != GRP_TBSS) {
                    ls->alive = 0u;
                } else {
                    ls->alive = 1u;
                }
            }
        }
        size_t head = 0u;
        size_t tail = 0u;
        /* Constructor/destructor arrays are always GC roots. */
        for (size_t oi = 0; oi < ctx->obj_count; oi++) {
            LinkObj *obj = &ctx->objs[oi];
            for (size_t si = 0; si < obj->section_count; si++) {
                LinkSection *ls = &obj->sections[si];
                if (ls->group == GRP_INIT_ARRAY ||
                    ls->group == GRP_FINI_ARRAY) {
                    gc_mark_section(ctx, oi, (uint32_t)si, queue, &tail);
                }
            }
        }
        if (entry_g != NULL && entry_g->defined && entry_g->kind == 1 &&
            entry_g->group >= 0 && entry_g->group != GRP_BSS) {
            if (entry_g->def_obj < ctx->obj_count &&
                entry_g->def_section != UINT32_MAX) {
                gc_mark_section(ctx, entry_g->def_obj, entry_g->def_section,
                                queue, &tail);
            }
            gc_mark_section_by_value(ctx, entry_g->group, entry_g->value,
                                     queue, &tail);
        }
        if (entry_g == NULL) {
            /* Relocatable or shared output has no entry symbol: every
             * exported (or all, when root_hidden) defined global symbol is a
             * GC root. */
            for (size_t gi = 0; gi < ctx->globals.count; gi++) {
                const GlobalSym *g = &ctx->globals.items[gi];
                if (!g->defined || g->kind != 1 || g->group < 0 ||
                    g->group == GRP_BSS || g->group == GRP_TDATA ||
                    g->group == GRP_TBSS) {
                    continue;
                }
                uint8_t vis = (uint8_t)(g->other & 3u);
                if (!root_hidden && (vis == 1u || vis == 2u)) {
                    continue;
                }
                if (g->def_obj < ctx->obj_count &&
                    g->def_section != UINT32_MAX) {
                    gc_mark_section(ctx, g->def_obj, g->def_section,
                                    queue, &tail);
                }
                gc_mark_section_by_value(ctx, g->group, g->value, queue,
                                         &tail);
            }
        }
        if (root_rt_init) {
            /* The generated AArch64 startup calls `__lang_rt_init` without a
             * relocation, so GC must treat its defining section as a root.
             * Mark by section rather than by symbol value: local symbols are
             * section-relative until the compaction/remap pass below. */
            for (size_t oi = 0; oi < ctx->obj_count; oi++) {
                LinkObj *obj = &ctx->objs[oi];
                for (size_t si = 0; si < obj->sym_count; si++) {
                    const LinkSym *ls = &obj->syms[si];
                    if (ls->name == NULL ||
                        strcmp(ls->name, "__lang_rt_init") != 0 ||
                        ls->is_undef || ls->group != GRP_TEXT ||
                        ls->section_index == UINT32_MAX) {
                        continue;
                    }
                    gc_mark_section(ctx, oi, ls->section_index, queue,
                                    &tail);
                }
            }
        }
        while (head < tail) {
            GcWorkItem item = queue[head++];
            LinkSection *src = &ctx->objs[item.obj].sections[item.sec];
            int group = src->group;
            const RelocVec *rv = &ctx->relocs[group];
            for (size_t ri = 0; ri < rv->count; ri++) {
                const LinkReloc *rel = &rv->items[ri];
                if (rel->obj_index != item.obj ||
                    rel->src_section != item.sec) {
                    continue;
                }
                const LinkObj *robj = &ctx->objs[rel->obj_index];
                if ((size_t)rel->sym_index >= robj->sym_count) {
                    continue;
                }
                const LinkSym *s = &robj->syms[rel->sym_index];
                if (s->bind == STB_LOCAL) {
                    if (s->group >= 0 && s->section_index != UINT32_MAX) {
                        gc_mark_section(ctx, rel->obj_index,
                                        s->section_index, queue, &tail);
                    }
                    continue;
                }
                if (s->global_index < 0 ||
                    (size_t)s->global_index >= ctx->globals.count) {
                    continue;
                }
                const GlobalSym *g =
                    &ctx->globals.items[s->global_index];
                if (!g->defined || g->kind != 1 || g->group < 0) {
                    continue;
                }
                if (g->def_obj < ctx->obj_count &&
                    g->def_section != UINT32_MAX) {
                    gc_mark_section(ctx, g->def_obj, g->def_section, queue,
                                    &tail);
                }
                gc_mark_section_by_value(ctx, g->group, g->value, queue,
                                         &tail);
            }
        }
        free(queue);
    }
    if (do_icf) {
        int irc = icf_apply(ctx, opts);
        if (irc != ELF_EXEC_OK) {
            return irc;
        }
    }
    /* Compact each collected group in deterministic input order. */
    for (int g = 0; g < GRP_COUNT; g++) {
        if (g == GRP_BSS || g == GRP_TDATA || g == GRP_TBSS) {
            continue;
        }
        uint64_t new_size = 0u;
        uint64_t new_align = 0u;
        for (size_t oi = 0; oi < ctx->obj_count; oi++) {
            LinkObj *obj = &ctx->objs[oi];
            for (size_t si = 0; si < obj->section_count; si++) {
                LinkSection *ls = &obj->sections[si];
                if (ls->group != g || !ls->alive) {
                    continue;
                }
                if (ls->icf_folded != 0u) {
                    if (ls->icf_rep == NULL ||
                        ls->icf_rep->group != g) {
                        return ELF_EXEC_ERR_INVALID;
                    }
                    ls->out_off = ls->icf_rep->out_off;
                    continue;
                }
                uint64_t off = 0u;
                int rc = align_up_u64(new_size, ls->align, &off);
                if (rc != ELF_EXEC_OK) {
                    return rc;
                }
                if (ls->size > UINT64_MAX - off) {
                    return ELF_EXEC_ERR_TOO_LARGE;
                }
                ls->out_off = off;
                new_size = off + ls->size;
                if (ls->align > new_align) {
                    new_align = ls->align;
                }
            }
        }
        ctx->group_size[g] = new_size;
        ctx->group_align[g] = new_align;
    }

    /* Relocate symbols to the compacted offsets and mark dead ones. */
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->sym_count; si++) {
            LinkSym *s = &obj->syms[si];
            s->alive = 1u;
            if (s->group >= 0 && s->group != GRP_BSS &&
                s->group != GRP_TDATA && s->group != GRP_TBSS) {
                if ((size_t)s->section_index >= obj->section_count) {
                    s->alive = 0u;
                    continue;
                }
                const LinkSection *ls = &obj->sections[s->section_index];
                if (!ls->alive) {
                    s->alive = 0u;
                    continue;
                }
                uint64_t delta = s->value - ls->orig_off;
                s->value = ls->out_off + delta;
            }
        }
    }
    for (size_t gi = 0; gi < ctx->globals.count; gi++) {
        GlobalSym *g = &ctx->globals.items[gi];
        g->alive = 1u;
        if (!g->defined || g->kind != 1 || g->group < 0 ||
            g->group == GRP_BSS || g->group == GRP_TDATA ||
            g->group == GRP_TBSS) {
            continue;
        }
        if (g->def_obj >= ctx->obj_count ||
            g->def_section == UINT32_MAX) {
            g->alive = 0u;
            continue;
        }
        const LinkSection *ls =
            &ctx->objs[g->def_obj].sections[g->def_section];
        if (!ls->alive) {
            g->alive = 0u;
            continue;
        }
        uint64_t delta = g->value - ls->orig_off;
        g->value = ls->out_off + delta;
    }

    /* Drop relocations from dead sections and remap live offsets. */
    for (int g = 0; g < GRP_COUNT; g++) {
        RelocVec *rv = &ctx->relocs[g];
        size_t keep = 0u;
        for (size_t ri = 0; ri < rv->count; ri++) {
            LinkReloc rel = rv->items[ri];
            if (rel.obj_index >= ctx->obj_count) {
                continue;
            }
            LinkObj *obj = &ctx->objs[rel.obj_index];
            if ((size_t)rel.src_section >= obj->section_count) {
                continue;
            }
            LinkSection *src = &obj->sections[rel.src_section];
            if (!src->alive || src->icf_folded != 0u) {
                continue;
            }
            rel.offset = src->out_off + rel.input_offset;
            rv->items[keep] = rel;
            keep++;
        }
        rv->count = keep;
    }
    return ELF_EXEC_OK;
}

typedef struct {
    ElfExecRela *items;
    size_t count;
    size_t cap;
} PieRelaVec;

static int pie_rela_push(PieRelaVec *v, uint64_t offset, uint64_t addend)
{
    if (v->count == v->cap) {
        size_t ncap = v->cap == 0u ? 16u : v->cap * 2u;
        if (ncap < v->cap || ncap > SIZE_MAX / sizeof(ElfExecRela)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        ElfExecRela *p =
            (ElfExecRela *)realloc(v->items, ncap * sizeof(ElfExecRela));
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        v->items = p;
        v->cap = ncap;
    }
    v->items[v->count].offset = offset;
    v->items[v->count].addend = addend;
    v->count++;
    return ELF_EXEC_OK;
}

static int is_x86_got_reloc(uint32_t type)
{
    return type == R_X86_64_GOTPCREL || type == R_X86_64_GOTPCRELX ||
           type == R_X86_64_REX_GOTPCRELX;
}

static int is_arm_got_reloc(uint32_t type)
{
    switch (type) {
    case R_AARCH64_ADR_GOT_PAGE:
    case R_AARCH64_LD64_GOT_LO12_NC:
    case R_AARCH64_LD64_GOTPAGE_LO15:
    case R_AARCH64_GOT_LD_PREL19:
    case R_AARCH64_GOTREL64:
    case R_AARCH64_GOTREL32:
        return 1;
    default:
        return 0;
    }
}

/* ---- Dynamic/shared relocation classification helpers ----------------- */

static int is_riscv_got_reloc(uint32_t type)
{
    return type == R_RISCV_GOT_HI20;
}

/* RISC-V TLS descriptor (TLSDESC) sequences require instruction relaxation
 * or a dynamic TLS descriptor resolver; neither is implemented, so these
 * relocation types fail closed instead of being mis-patched. */
static int riscv_is_unsupported_tls_reloc(uint32_t type)
{
    switch (type) {
    case R_RISCV_TLSDESC_HI20:
    case R_RISCV_TLSDESC_LOAD_LO12:
    case R_RISCV_TLSDESC_ADD_LO12:
    case R_RISCV_TLSDESC_CALL:
    case R_RISCV_TLSDESC:
        return 1;
    default:
        return 0;
    }
}

static int dyn_is_got_reloc(int arch, uint32_t type)
{
    if (arch == (int)EM_AARCH64) {
        return is_arm_got_reloc(type);
    }
    if (arch == (int)EM_RISCV) {
        return is_riscv_got_reloc(type);
    }
    return is_x86_got_reloc(type);
}

static int dyn_is_plt_reloc(int arch, uint32_t type)
{
    if (arch == (int)EM_AARCH64) {
        return type == R_AARCH64_CALL26 || type == R_AARCH64_JUMP26;
    }
    if (arch == (int)EM_RISCV) {
        return type == R_RISCV_CALL_PLT || type == R_RISCV_PLT32;
    }
    return type == R_X86_64_PLT32;
}

static uint32_t dyn_rel_relative(int arch)
{
    if (arch == (int)EM_AARCH64) {
        return R_AARCH64_RELATIVE;
    }
    if (arch == (int)EM_RISCV) {
        return R_RISCV_RELATIVE;
    }
    return R_X86_64_RELATIVE;
}

static uint32_t dyn_rel_glob_dat(int arch)
{
    if (arch == (int)EM_AARCH64) {
        return R_AARCH64_GLOB_DAT;
    }
    if (arch == (int)EM_RISCV) {
        return R_RISCV_64;
    }
    return R_X86_64_GLOB_DAT;
}

static uint32_t dyn_rel_jump_slot(int arch)
{
    if (arch == (int)EM_AARCH64) {
        return R_AARCH64_JUMP_SLOT;
    }
    if (arch == (int)EM_RISCV) {
        return R_RISCV_JUMP_SLOT;
    }
    return R_X86_64_JUMP_SLOT;
}

static uint32_t dyn_rel_abs64(int arch)
{
    if (arch == (int)EM_AARCH64) {
        return R_AARCH64_ABS64;
    }
    if (arch == (int)EM_RISCV) {
        return R_RISCV_64;
    }
    return R_X86_64_64;
}

static uint32_t dyn_rel_dtpmod(int arch)
{
    if (arch == (int)EM_AARCH64) {
        return R_AARCH64_TLS_DTPMOD;
    }
    if (arch == (int)EM_RISCV) {
        return R_RISCV_TLS_DTPMOD64;
    }
    return R_X86_64_DTPMOD64;
}

static uint32_t dyn_rel_dtpoff(int arch)
{
    if (arch == (int)EM_AARCH64) {
        return R_AARCH64_TLS_DTPREL;
    }
    if (arch == (int)EM_RISCV) {
        return R_RISCV_TLS_DTPREL64;
    }
    return R_X86_64_DTPOFF64;
}

static uint32_t dyn_rel_tpoff(int arch)
{
    if (arch == (int)EM_AARCH64) {
        return R_AARCH64_TLS_TPREL;
    }
    if (arch == (int)EM_RISCV) {
        return R_RISCV_TLS_TPREL64;
    }
    return R_X86_64_TPOFF64;
}

static uint32_t dyn_rel_tlsdesc(int arch)
{
    if (arch == (int)EM_AARCH64) {
        return R_AARCH64_TLSDESC;
    }
    if (arch == (int)EM_RISCV) {
        return R_RISCV_TLSDESC;
    }
    return R_X86_64_TLSDESC;
}

static int tls_got_kind_for_reloc(int arch, uint32_t type)
{
    if (arch == (int)EM_RISCV) {
        switch (type) {
        case R_RISCV_TLS_GOT_HI20:
            return GOT_KIND_TPOFF;
        case R_RISCV_TLS_GD_HI20:
            return GOT_KIND_TLSGD;
        default:
            return -1;
        }
    }
    if (arch == (int)EM_AARCH64) {
        switch (type) {
        case R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21:
        case R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC:
        case R_AARCH64_TLSIE_LD_GOTTPREL_PREL19:
            return GOT_KIND_TPOFF;
        case R_AARCH64_TLSGD_ADR_PREL21:
        case R_AARCH64_TLSGD_ADR_PAGE21:
        case R_AARCH64_TLSGD_ADD_LO12_NC:
            return GOT_KIND_TLSGD;
        case R_AARCH64_TLSLD_ADR_PREL21:
        case R_AARCH64_TLSLD_ADR_PAGE21:
        case R_AARCH64_TLSLD_ADD_LO12_NC:
        case R_AARCH64_TLSLD_LD_PREL19:
            return GOT_KIND_TLSLD;
        case R_AARCH64_TLSDESC_LD_PREL19:
        case R_AARCH64_TLSDESC_ADR_PREL21:
        case R_AARCH64_TLSDESC_ADR_PAGE21:
        case R_AARCH64_TLSDESC_LD64_LO12:
        case R_AARCH64_TLSDESC_ADD_LO12:
            return GOT_KIND_TLSDESC;
        default:
            return -1;
        }
    }
    switch (type) {
    case R_X86_64_GOTTPOFF:
        return GOT_KIND_TPOFF;
    case R_X86_64_TLSGD:
        return GOT_KIND_TLSGD;
    case R_X86_64_TLSLD:
        return GOT_KIND_TLSLD;
    case R_X86_64_GOTPC32_TLSDESC:
        return GOT_KIND_TLSDESC;
    default:
        return -1;
    }
}

static int is_tls_noop_reloc(int arch, uint32_t type)
{
    if (arch == (int)EM_RISCV) {
        return 0;
    }
    if (arch == (int)EM_AARCH64) {
        return type == R_AARCH64_TLSDESC_LDR ||
               type == R_AARCH64_TLSDESC_ADD ||
               type == R_AARCH64_TLSDESC_CALL;
    }
    return type == R_X86_64_TLSDESC_CALL;
}

static int is_tls_le_reloc(int arch, uint32_t type)
{
    if (arch == (int)EM_RISCV) {
        switch (type) {
        case R_RISCV_TPREL_HI20:
        case R_RISCV_TPREL_LO12_I:
        case R_RISCV_TPREL_LO12_S:
        case R_RISCV_TPREL_ADD:
        case R_RISCV_TPREL_I:
        case R_RISCV_TPREL_S:
            return 1;
        default:
            return 0;
        }
    }
    if (arch == (int)EM_AARCH64) {
        switch (type) {
        case R_AARCH64_TLSLE_MOVW_TPREL_G2:
        case R_AARCH64_TLSLE_MOVW_TPREL_G1:
        case R_AARCH64_TLSLE_MOVW_TPREL_G1_NC:
        case R_AARCH64_TLSLE_MOVW_TPREL_G0:
        case R_AARCH64_TLSLE_MOVW_TPREL_G0_NC:
        case R_AARCH64_TLSLE_ADD_TPREL_HI12:
        case R_AARCH64_TLSLE_ADD_TPREL_LO12:
        case R_AARCH64_TLSLE_ADD_TPREL_LO12_NC:
        case R_AARCH64_TLSLE_LDST8_TPREL_LO12:
        case R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC:
        case R_AARCH64_TLSLE_LDST16_TPREL_LO12:
        case R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC:
        case R_AARCH64_TLSLE_LDST32_TPREL_LO12:
        case R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC:
        case R_AARCH64_TLSLE_LDST64_TPREL_LO12:
        case R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC:
        case R_AARCH64_TLSLE_LDST128_TPREL_LO12:
        case R_AARCH64_TLSLE_LDST128_TPREL_LO12_NC:
            return 1;
        default:
            return 0;
        }
    }
    return type == R_X86_64_TPOFF64 || type == R_X86_64_TPOFF32;
}

static int is_tls_dtpoff_reloc(int arch, uint32_t type)
{
    if (arch == (int)EM_RISCV) {
        return 0;
    }
    if (arch == (int)EM_AARCH64) {
        switch (type) {
        case R_AARCH64_TLSLD_ADD_DTPREL_HI12:
        case R_AARCH64_TLSLD_ADD_DTPREL_LO12:
        case R_AARCH64_TLSLD_ADD_DTPREL_LO12_NC:
        case R_AARCH64_TLSLD_LDST8_DTPREL_LO12:
        case R_AARCH64_TLSLD_LDST8_DTPREL_LO12_NC:
        case R_AARCH64_TLSLD_LDST16_DTPREL_LO12:
        case R_AARCH64_TLSLD_LDST16_DTPREL_LO12_NC:
        case R_AARCH64_TLSLD_LDST32_DTPREL_LO12:
        case R_AARCH64_TLSLD_LDST32_DTPREL_LO12_NC:
        case R_AARCH64_TLSLD_LDST64_DTPREL_LO12:
        case R_AARCH64_TLSLD_LDST64_DTPREL_LO12_NC:
        case R_AARCH64_TLSLD_LDST128_DTPREL_LO12:
        case R_AARCH64_TLSLD_LDST128_DTPREL_LO12_NC:
            return 1;
        default:
            return 0;
        }
    }
    return type == R_X86_64_DTPOFF64 || type == R_X86_64_DTPOFF32;
}

static int calc_static_tpoff(const LinkCtx *ctx, int arch,
                             const ResolvedSym *res, uint64_t *out)
{
    if (res->defined && res->kind == 1 &&
        (res->group == GRP_TDATA || res->group == GRP_TBSS)) {
        uint64_t val = res->value;
        if (arch == (int)EM_X86_64) {
            uint64_t round = 0u;
            int rc = align_up_u64(
                ctx->tls_memsz,
                ctx->tls_align == 0u ? 1u : ctx->tls_align, &round);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            val = (uint64_t)((int64_t)val - (int64_t)round);
        }
        *out = val;
        return ELF_EXEC_OK;
    }
    if (res->defined && res->kind == 2) {
        *out = res->value;
        return ELF_EXEC_OK;
    }
    return ELF_EXEC_ERR_RELOC;
}

static int arm64_is_pc_reloc(uint32_t type)
{
    switch (type) {
    case R_AARCH64_PREL64:
    case R_AARCH64_PREL32:
    case R_AARCH64_PREL16:
    case R_AARCH64_LD_PREL_LO19:
    case R_AARCH64_ADR_PREL_LO21:
    case R_AARCH64_ADR_PREL_PG_HI21:
    case R_AARCH64_ADR_PREL_PG_HI21_NC:
    case R_AARCH64_TSTBR14:
    case R_AARCH64_CONDBR19:
    case R_AARCH64_MOVW_PREL_G0:
    case R_AARCH64_MOVW_PREL_G0_NC:
    case R_AARCH64_MOVW_PREL_G1:
    case R_AARCH64_MOVW_PREL_G1_NC:
    case R_AARCH64_MOVW_PREL_G2:
    case R_AARCH64_MOVW_PREL_G2_NC:
    case R_AARCH64_MOVW_PREL_G3:
        return 1;
    default:
        return 0;
    }
}

static int arm64_is_abs_insn_reloc(uint32_t type)
{
    switch (type) {
    case R_AARCH64_ADD_ABS_LO12_NC:
    case R_AARCH64_LDST8_ABS_LO12_NC:
    case R_AARCH64_LDST16_ABS_LO12_NC:
    case R_AARCH64_LDST32_ABS_LO12_NC:
    case R_AARCH64_LDST64_ABS_LO12_NC:
    case R_AARCH64_LDST128_ABS_LO12_NC:
        return 1;
    default:
        return 0;
    }
}

static int arm64_is_movw_abs_reloc(uint32_t type)
{
    switch (type) {
    case R_AARCH64_MOVW_UABS_G0:
    case R_AARCH64_MOVW_UABS_G0_NC:
    case R_AARCH64_MOVW_UABS_G1:
    case R_AARCH64_MOVW_UABS_G1_NC:
    case R_AARCH64_MOVW_UABS_G2:
    case R_AARCH64_MOVW_UABS_G2_NC:
    case R_AARCH64_MOVW_UABS_G3:
    case R_AARCH64_MOVW_SABS_G0:
    case R_AARCH64_MOVW_SABS_G1:
    case R_AARCH64_MOVW_SABS_G2:
        return 1;
    default:
        return 0;
    }
}

static void free_merged_debug_sections(uint8_t *bufs[DBG_COUNT])
{
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        free(bufs[dg]);
        bufs[dg] = NULL;
    }
}

static int link_debug_pcrel_add(LinkCtx *ctx, int dg, uint8_t width,
                                 uint64_t offset)
{
    if (ctx->dbg_pcrel_count == ctx->dbg_pcrel_cap) {
        size_t ncap = ctx->dbg_pcrel_cap == 0u ? 16u : ctx->dbg_pcrel_cap * 2u;
        if (ncap < ctx->dbg_pcrel_cap ||
            ncap > SIZE_MAX / sizeof(ElfExecDbgPcrel)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        ElfExecDbgPcrel *p = (ElfExecDbgPcrel *)realloc(
            ctx->dbg_pcrels, ncap * sizeof(ElfExecDbgPcrel));
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        ctx->dbg_pcrels = p;
        ctx->dbg_pcrel_cap = ncap;
    }
    ctx->dbg_pcrels[ctx->dbg_pcrel_count].section = (uint8_t)dg;
    ctx->dbg_pcrels[ctx->dbg_pcrel_count].width = width;
    ctx->dbg_pcrels[ctx->dbg_pcrel_count].offset = offset;
    ctx->dbg_pcrel_count++;
    return ELF_EXEC_OK;
}

static int apply_dbg_pcrel(uint8_t *buf, size_t len,
                           const ElfExecDbgPcrel *fix, size_t count,
                           int dg, uint64_t section_vaddr,
                           const ElfLinkOptions *opts)
{
    for (size_t i = 0u; i < count; i++) {
        if ((int)fix[i].section != dg) {
            continue;
        }
        if (fix[i].width != 4u && fix[i].width != 8u) {
            return ELF_EXEC_ERR_INVALID;
        }
        if (fix[i].offset > (uint64_t)len ||
            (uint64_t)fix[i].width > (uint64_t)len - fix[i].offset) {
            if (opts != NULL && opts->error_info != NULL) {
                opts->error_info->code = ELF_EXEC_ERR_RANGE;
                opts->error_info->detail =
                    "debug/unwind relocation offset out of range";
            }
            return ELF_EXEC_ERR_RANGE;
        }
        uint8_t *p = buf + (size_t)fix[i].offset;
        int64_t placeholder = fix[i].width == 4u
            ? (int64_t)(int32_t)rd_u32(p)
            : (int64_t)rd_u64(p);
        int64_t delta = placeholder - (int64_t)section_vaddr;
        if (fix[i].width == 4u) {
            if (delta < INT32_MIN || delta > INT32_MAX) {
                if (opts != NULL && opts->error_info != NULL) {
                    opts->error_info->code = ELF_EXEC_ERR_RELOC;
                    opts->error_info->detail =
                        "PC-relative debug/unwind relocation overflow";
                }
                return ELF_EXEC_ERR_RELOC;
            }
            wr_u32(p, (uint32_t)(int32_t)delta);
        } else {
            wr_u64(p, (uint64_t)delta);
        }
    }
    return ELF_EXEC_OK;
}

static int build_merged_debug_sections(LinkCtx *ctx,
                                       const ElfLinkOptions *opts,
                                       const uint64_t grp_vaddr[GRP_COUNT],
                                       int arch,
                                       uint8_t *out_bufs[DBG_COUNT],
                                       size_t out_lens[DBG_COUNT])
{
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        out_bufs[dg] = NULL;
        out_lens[dg] = 0u;
    }
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        if (ctx->dbg_size[dg] == 0u) {
            continue;
        }
        if (ctx->dbg_size[dg] > (uint64_t)SIZE_MAX) {
            free_merged_debug_sections(out_bufs);
            return ELF_EXEC_ERR_TOO_LARGE;
        }
        size_t sz = (size_t)ctx->dbg_size[dg];
        uint8_t *buf = (uint8_t *)calloc(sz, 1u);
        if (buf == NULL) {
            free_merged_debug_sections(out_bufs);
            return ELF_EXEC_ERR_NOMEM;
        }
        out_bufs[dg] = buf;
        out_lens[dg] = sz;
        for (size_t oi = 0; oi < ctx->obj_count; oi++) {
            const LinkObj *obj = &ctx->objs[oi];
            for (size_t si = 0; si < obj->section_count; si++) {
                const LinkSection *ls = &obj->sections[si];
                if (ls->dbg_group != dg || ls->data == NULL ||
                    ls->size == 0u) {
                    continue;
                }
                if (ls->dbg_out_off > (uint64_t)sz ||
                    ls->size > (uint64_t)sz - ls->dbg_out_off) {
                    free_merged_debug_sections(out_bufs);
                    return ELF_EXEC_ERR_TOO_LARGE;
                }
                memcpy(buf + (size_t)ls->dbg_out_off, ls->data,
                       (size_t)ls->size);
            }
        }
        const RelocVec *rv = &ctx->dbg_relocs[dg];
        for (size_t ri = 0; ri < rv->count; ri++) {
            const LinkReloc *rel = &rv->items[ri];
            if (rel->type == 0u ||
                (arch == (int)EM_RISCV &&
                 (rel->type == R_RISCV_RELAX ||
                  rel->type == R_RISCV_ALIGN))) {
                continue;
            }
            const LinkObj *obj = &ctx->objs[rel->obj_index];
            if ((size_t)rel->sym_index >= obj->sym_count) {
                if (opts != NULL && opts->error_info != NULL) {
                    opts->error_info->code = ELF_EXEC_ERR_BAD_ELF;
                    opts->error_info->detail =
                        "malformed debug/unwind relocation symbol index";
                }
                free_merged_debug_sections(out_bufs);
                return ELF_EXEC_ERR_BAD_ELF;
            }
            const LinkSym *sym = &obj->syms[rel->sym_index];
            int64_t S = 0;
            if (sym->dbg_group >= 0) {
                S = (int64_t)sym->value;
            } else {
                ResolvedSym res;
                int rrc = resolve_reloc_sym(ctx, rel->obj_index,
                                            rel->sym_index, 0, &res);
                if (rrc != ELF_EXEC_OK || !res.defined) {
                    record_reloc_error(
                        ctx, opts, ELF_EXEC_ERR_UNDEFINED, rel,
                        "unresolved symbol in debug/unwind section");
                    free_merged_debug_sections(out_bufs);
                    return ELF_EXEC_ERR_UNDEFINED;
                }
                int alive = 1;
                if (sym->bind == STB_LOCAL &&
                    sym->section_index < obj->section_count &&
                    !obj->sections[sym->section_index].alive) {
                    alive = 0;
                }
                if (!alive) {
                    /* GC/ICF removed the local code/data section referenced
                     * by this metadata relocation; retain the zeroed field
                     * rather than inventing an address for discarded code. */
                    continue;
                }
                uint64_t addr = 0u;
                if (sym_address(grp_vaddr, &res, &addr) != ELF_EXEC_OK) {
                    record_reloc_error(
                        ctx, opts, ELF_EXEC_ERR_UNDEFINED, rel,
                        "debug/unwind relocation targets an unlinked "
                        "section");
                    free_merged_debug_sections(out_bufs);
                    return ELF_EXEC_ERR_UNDEFINED;
                }
                S = (int64_t)addr;
            }
            int64_t addend = rel->addend;
            if ((arch == (int)EM_X86_64 && rel->type == R_X86_64_64) ||
                (arch == (int)EM_AARCH64 && rel->type == R_AARCH64_ABS64) ||
                (arch == (int)EM_RISCV && rel->type == R_RISCV_64)) {
                if (rel->offset > (uint64_t)sz ||
                    (uint64_t)sz - rel->offset < 8u) {
                    record_reloc_error(
                        ctx, opts, ELF_EXEC_ERR_RANGE, rel,
                        "debug/unwind relocation offset out of range");
                    free_merged_debug_sections(out_bufs);
                    return ELF_EXEC_ERR_RANGE;
                }
                wr_u64(buf + (size_t)rel->offset,
                       (uint64_t)S + (uint64_t)addend);
            } else if ((arch == (int)EM_X86_64 &&
                        (rel->type == R_X86_64_32 ||
                         rel->type == R_X86_64_32S)) ||
                       (arch == (int)EM_AARCH64 &&
                        rel->type == R_AARCH64_ABS32) ||
                       (arch == (int)EM_RISCV &&
                        rel->type == R_RISCV_32)) {
                if (rel->offset > (uint64_t)sz ||
                    (uint64_t)sz - rel->offset < 4u) {
                    record_reloc_error(
                        ctx, opts, ELF_EXEC_ERR_RANGE, rel,
                        "debug/unwind relocation offset out of range");
                    free_merged_debug_sections(out_bufs);
                    return ELF_EXEC_ERR_RANGE;
                }
                int64_t val = S + addend;
                if (val < 0 ||
                    ((arch == (int)EM_X86_64 &&
                      rel->type == R_X86_64_32S)
                         ? val > INT32_MAX
                         : (uint64_t)val > UINT32_MAX)) {
                    record_reloc_error(
                        ctx, opts, ELF_EXEC_ERR_RELOC, rel,
                        "debug/unwind relocation value out of range");
                    free_merged_debug_sections(out_bufs);
                    return ELF_EXEC_ERR_RELOC;
                }
                wr_u32(buf + (size_t)rel->offset, (uint32_t)val);
            } else if ((arch == (int)EM_X86_64 &&
                        (rel->type == R_X86_64_PC32 ||
                         rel->type == R_X86_64_PC64)) ||
                       (arch == (int)EM_AARCH64 &&
                        (rel->type == R_AARCH64_PREL32 ||
                         rel->type == R_AARCH64_PREL64)) ||
                       (arch == (int)EM_RISCV &&
                        rel->type == R_RISCV_32_PCREL)) {
                int width = ((arch == (int)EM_X86_64 &&
                              rel->type == R_X86_64_PC32) ||
                             (arch == (int)EM_AARCH64 &&
                              rel->type == R_AARCH64_PREL32) ||
                             (arch == (int)EM_RISCV &&
                              rel->type == R_RISCV_32_PCREL))
                                ? 4 : 8;
                if (rel->offset > (uint64_t)sz ||
                    (uint64_t)sz - rel->offset < (uint64_t)width) {
                    record_reloc_error(
                        ctx, opts, ELF_EXEC_ERR_RANGE, rel,
                        "debug/unwind relocation offset out of range");
                    free_merged_debug_sections(out_bufs);
                    return ELF_EXEC_ERR_RANGE;
                }
                int64_t placeholder = S + addend - (int64_t)rel->offset;
                if (width == 4) {
                    if (placeholder < INT32_MIN ||
                        placeholder > INT32_MAX) {
                        record_reloc_error(
                            ctx, opts, ELF_EXEC_ERR_RELOC, rel,
                            "PC-relative debug/unwind relocation overflow");
                        free_merged_debug_sections(out_bufs);
                        return ELF_EXEC_ERR_RELOC;
                    }
                    wr_u32(buf + (size_t)rel->offset,
                           (uint32_t)(int32_t)placeholder);
                } else {
                    wr_u64(buf + (size_t)rel->offset,
                           (uint64_t)placeholder);
                }
                int prc = link_debug_pcrel_add(ctx, dg, (uint8_t)width,
                                               rel->offset);
                if (prc != ELF_EXEC_OK) {
                    free_merged_debug_sections(out_bufs);
                    return prc;
                }
            } else {
                record_reloc_error(
                    ctx, opts, ELF_EXEC_ERR_UNSUPPORTED, rel,
                    "unsupported relocation type in debug/unwind section");
                free_merged_debug_sections(out_bufs);
                return ELF_EXEC_ERR_UNSUPPORTED;
            }
        }
    }
    return ELF_EXEC_OK;
}

static int link_executable(LinkCtx *ctx, const ElfLinkOptions *opts,
                           uint8_t **out_buf, size_t *out_len)
{
    int rc = ELF_EXEC_OK;
    int pie = opts->output_kind == ELF_LINK_OUTPUT_PIE;
    int arch = ctx->arch;
    int arm = arch == (int)EM_AARCH64;
    int is_rv = arch == (int)EM_RISCV;

    /* Determine entry symbol / startup generation. */
    int use_startup = 0;
    const char *entry_name = "_start";
    int mode = opts->entry_mode;
    const char *want_entry = opts->entry_symbol;
    if (pie) {
        if (opts->base_vaddr != 0u) {
            return ELF_EXEC_ERR_INVALID;
        }
        if (mode == ELF_LINK_ENTRY_SYMBOL) {
            entry_name = want_entry == NULL ? "_start" : want_entry;
        } else if (mode == ELF_LINK_ENTRY_STARTUP_MAIN) {
            entry_name = want_entry == NULL ? "main" : want_entry;
        } else if (mode == ELF_LINK_ENTRY_AUTO) {
            size_t idx = 0;
            if (find_global_named(ctx, "main", &idx) &&
                ctx->globals.items[idx].defined) {
                entry_name = "main";
            } else if (find_global_named(ctx, "_start", &idx) &&
                       ctx->globals.items[idx].defined) {
                entry_name = "_start";
            } else {
                return ELF_EXEC_ERR_UNDEFINED;
            }
        } else {
            return ELF_EXEC_ERR_INVALID;
        }
        /* Static PIE always prepends the self-relocating startup, which
         * calls the chosen entry function like a C `main`. */
        use_startup = 1;
    } else if (mode == ELF_LINK_ENTRY_AUTO) {
        size_t idx = 0;
        if (find_global_named(ctx, "_start", &idx) &&
            ctx->globals.items[idx].defined) {
            entry_name = "_start";
            use_startup = 0;
        } else if (find_global_named(ctx, "main", &idx) &&
                   ctx->globals.items[idx].defined) {
            entry_name = "main";
            use_startup = 1;
        } else {
            return ELF_EXEC_ERR_UNDEFINED;
        }
    } else if (mode == ELF_LINK_ENTRY_SYMBOL) {
        entry_name = want_entry == NULL ? "_start" : want_entry;
        use_startup = 0;
    } else if (mode == ELF_LINK_ENTRY_STARTUP_MAIN) {
        entry_name = want_entry == NULL ? "main" : want_entry;
        use_startup = 1;
    } else {
        return ELF_EXEC_ERR_INVALID;
    }
    size_t entry_gi = 0;
    if (!find_global_named(ctx, entry_name, &entry_gi)) {
        return ELF_EXEC_ERR_UNDEFINED;
    }
    GlobalSym *entry_g = &ctx->globals.items[entry_gi];
    if (!entry_g->defined || entry_g->kind != 1 ||
        entry_g->group != GRP_TEXT) {
        return ELF_EXEC_ERR_UNDEFINED;
    }
    {
        int do_gc = (opts->link_flags & ELF_LINK_FLAG_GC_SECTIONS) != 0u;
        int do_icf = (opts->link_flags & ELF_LINK_FLAG_ICF_SECTIONS) != 0u;
        if (do_gc || do_icf) {
            rc = sections_pass(ctx, opts, entry_g, use_startup && (arm || is_rv),
                               1, do_gc, do_icf);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
        }
    }
    uint64_t orig_text_size = ctx->group_size[GRP_TEXT];
    uint64_t text_size = ctx->group_size[GRP_TEXT];
    uint64_t rodata_size = ctx->group_size[GRP_RODATA];
    uint64_t user_data_size = ctx->group_size[GRP_DATA];
    uint64_t init_array_size = ctx->group_size[GRP_INIT_ARRAY];
    uint64_t fini_array_size = ctx->group_size[GRP_FINI_ARRAY];
    uint64_t init_array_off = user_data_size;
    uint64_t data_size = user_data_size;
    if (init_array_size > 0u) {
        rc = align_up_u64(data_size, 8u, &init_array_off);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        rc = add_u64(init_array_off, init_array_size, &data_size);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
    }
    uint64_t fini_array_off = data_size;
    if (fini_array_size > 0u) {
        rc = align_up_u64(data_size, 8u, &fini_array_off);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        rc = add_u64(fini_array_off, fini_array_size, &data_size);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
    }
    uint64_t bss_size = ctx->group_size[GRP_BSS];
    uint64_t tdata_size = ctx->group_size[GRP_TDATA];
    uint64_t tls_align = ctx->tls_align;
    uint64_t tls_tbss_size = ctx->tls_tbss_size;
    if (!entry_g->alive) {
        return ELF_EXEC_ERR_UNDEFINED;
    }
    uint64_t entry_off = entry_g->value;
    if (entry_off >= orig_text_size) {
        return ELF_EXEC_ERR_RANGE;
    }

    /* Discover GOT slots and PLT stubs needed by relocations.  For PIE the
     * GOT lives in the writable data segment (the startup must patch its
     * absolute slots); for ET_EXEC it remains in read-only .rodata. */
    GotVec gots;
    PltVec plts;
    PieRelaVec pie_relas;
    memset(&gots, 0, sizeof gots);
    memset(&plts, 0, sizeof plts);
    memset(&pie_relas, 0, sizeof pie_relas);
    uint64_t got_area_size = 0;
    uint64_t got_base = 0;
    for (int g = 0; g < GRP_COUNT && rc == ELF_EXEC_OK; g++) {
        const RelocVec *rv = &ctx->relocs[g];
        for (size_t ri = 0; ri < rv->count; ri++) {
            const LinkReloc *rel = &rv->items[ri];
            if (is_rv && riscv_is_unsupported_tls_reloc(rel->type)) {
                rc = ELF_EXEC_ERR_UNSUPPORTED;
                record_reloc_error(
                    ctx, opts, rc, rel,
                    "RISC-V TLSDESC TLS model is not supported");
                break;
            }
            int tls_gkind = tls_got_kind_for_reloc(arch, rel->type);
            int want_got = arm ? is_arm_got_reloc(rel->type)
                               : (is_rv ? is_riscv_got_reloc(rel->type)
                                     : is_x86_got_reloc(rel->type));
            int want_plt = 0;
            if (arm) {
                want_plt = (rel->type == R_AARCH64_CALL26 ||
                            rel->type == R_AARCH64_JUMP26) &&
                           (opts->link_flags & ELF_LINK_FLAG_FORCE_PLT) != 0u;
            } else if (is_rv) {
                want_plt = (rel->type == R_RISCV_CALL_PLT ||
                            rel->type == R_RISCV_PLT32) &&
                           (opts->link_flags & ELF_LINK_FLAG_FORCE_PLT) != 0u;
            } else {
                want_plt = rel->type == R_X86_64_PLT32 &&
                           (opts->link_flags & ELF_LINK_FLAG_FORCE_PLT) != 0u;
            }
            if (tls_gkind == GOT_KIND_TLSDESC ||
                is_tls_noop_reloc(arch, rel->type)) {
                /* Static executables relax TLSDESC sequences directly to
                 * local-exec (TLSLE) without requiring a dynamic loader. */
                ResolvedSym res;
                rc = resolve_reloc_sym(ctx, rel->obj_index,
                                       rel->sym_index, 1, &res);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "TLS descriptor relaxation requires a defined "
                        "thread-local symbol");
                    break;
                }
                if (!(res.defined && res.kind == 1 &&
                      (res.group == GRP_TDATA || res.group == GRP_TBSS))) {
                    rc = ELF_EXEC_ERR_UNSUPPORTED;
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "TLS descriptor relaxation requires a defined "
                        "thread-local symbol");
                    break;
                }
                continue;
            }
            if (tls_gkind >= 0) {
                ResolvedSym res;
                int require_def = (tls_gkind != GOT_KIND_TLSLD) ? 1 : 0;
                rc = resolve_reloc_sym(ctx, rel->obj_index,
                                       rel->sym_index, require_def, &res);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(ctx, opts, rc, rel,
                                       "cannot resolve relocation symbol");
                    break;
                }
                size_t gi = 0;
                rc = got_get_or_add_kind(
                    &gots, &res, (uint8_t)tls_gkind,
                    pie ? &got_area_size : &rodata_size, &gi);
                if (rc != ELF_EXEC_OK) {
                    break;
                }
            } else if (want_got) {
                ResolvedSym res;
                rc = resolve_reloc_sym(ctx, rel->obj_index,
                                       rel->sym_index, 1, &res);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(ctx, opts, rc, rel,
                                       "cannot resolve relocation symbol");
                    break;
                }
                size_t gi = 0;
                rc = got_get_or_add(&gots, &res,
                                    pie ? &got_area_size : &rodata_size,
                                    &gi);
                if (rc != ELF_EXEC_OK) {
                    break;
                }
            } else if (want_plt) {
                ResolvedSym res;
                rc = resolve_reloc_sym(ctx, rel->obj_index,
                                       rel->sym_index, 1, &res);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(ctx, opts, rc, rel,
                                       "cannot resolve relocation symbol");
                    break;
                }
                if (!res.defined || !res.is_global || res.kind != 1 ||
                    res.group != GRP_TEXT) {
                    continue;
                }
                size_t gi = 0;
                rc = got_get_or_add(&gots, &res,
                                    pie ? &got_area_size : &rodata_size,
                                    &gi);
                if (rc != ELF_EXEC_OK) {
                    break;
                }
                SymKey key = resolved_key(&res);
                uint64_t poff = 0;
                size_t pi = 0;
                rc = plt_get_or_add(&plts, &key, gi, &text_size, &poff,
                                    &pi);
                if (rc != ELF_EXEC_OK) {
                    break;
                }
            }
        }
    }
    if (rc == ELF_EXEC_OK && pie) {
        rc = align_up_u64(data_size, 8u, &got_base);
        if (rc == ELF_EXEC_OK &&
            got_area_size > UINT64_MAX - got_base) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
        }
        if (rc == ELF_EXEC_OK) {
            data_size = got_base + got_area_size;
        }
    }
    if (rc != ELF_EXEC_OK) {
        free(gots.items);
        free(plts.items);
        free(pie_relas.items);
        return rc;
    }
    if (text_size > (uint64_t)SIZE_MAX ||
        rodata_size > (uint64_t)SIZE_MAX ||
        data_size > (uint64_t)SIZE_MAX) {
        free(gots.items);
        free(plts.items);
        free(pie_relas.items);
        return ELF_EXEC_ERR_TOO_LARGE;
    }

    /* PIE pre-pass: reject non-PIC absolute/PC-relative relocations that
     * cannot be fixed up by R_X86_64_RELATIVE and count the dynamic
     * relocations so the layout (and .rela.dyn size) is fixed before we
     * compute any link-time addresses. */
    size_t pie_rela_count = 0u;
    if (pie && arch == (int)EM_X86_64) {
        for (int g = 0; g < GRP_COUNT && rc == ELF_EXEC_OK; g++) {
            const RelocVec *rv = &ctx->relocs[g];
            for (size_t ri = 0; ri < rv->count; ri++) {
                const LinkReloc *rel = &rv->items[ri];
                if (rel->type == R_X86_64_NONE ||
                    reloc_width(rel->type) == 0u) {
                    continue;
                }
                ResolvedSym res;
                rc = resolve_reloc_sym(ctx, rel->obj_index,
                                       rel->sym_index, 1, &res);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(ctx, opts, rc, rel,
                                       "cannot resolve relocation symbol");
                    break;
                }
                int is_section = res.defined && res.kind == 1;
                if (rel->type == R_X86_64_64) {
                    if (is_section) {
                        if (!is_writable_data_group(g)) {
                            rc = ELF_EXEC_ERR_UNSUPPORTED;
                            record_reloc_error(
                                ctx, opts, rc, rel,
                                "PIE absolute relocation must target "
                                "writable data");
                            break;
                        }
                        pie_rela_count++;
                    }
                } else if (rel->type == R_X86_64_32 ||
                           rel->type == R_X86_64_32S) {
                    if (is_section) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "32-bit absolute relocation is not "
                            "PIE-compatible");
                        break;
                    }
                } else if (rel->type == R_X86_64_PC32 ||
                           rel->type == R_X86_64_PLT32 ||
                           rel->type == R_X86_64_PC64) {
                    if (!is_section) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "PC-relative relocation against absolute or "
                            "undefined symbol is not PIE-compatible");
                        break;
                    }
                }
            }
        }
    } else if (pie && arm) {
        for (int g = 0; g < GRP_COUNT && rc == ELF_EXEC_OK; g++) {
            const RelocVec *rv = &ctx->relocs[g];
            for (size_t ri = 0; ri < rv->count; ri++) {
                const LinkReloc *rel = &rv->items[ri];
                if (rel->type == R_AARCH64_NONE) {
                    continue;
                }
                if (arm64_reloc_width(rel->type) == 0u) {
                    rc = ELF_EXEC_ERR_UNSUPPORTED;
                    record_reloc_error(ctx, opts, rc, rel,
                                       "unsupported relocation type");
                    break;
                }
                ResolvedSym res;
                rc = resolve_reloc_sym(ctx, rel->obj_index,
                                       rel->sym_index, 1, &res);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(ctx, opts, rc, rel,
                                       "cannot resolve relocation symbol");
                    break;
                }
                int is_section = res.defined && res.kind == 1;
                uint32_t t = rel->type;
                if (t == R_AARCH64_ABS64) {
                    if (is_section) {
                        if (!is_writable_data_group(g)) {
                            rc = ELF_EXEC_ERR_UNSUPPORTED;
                            record_reloc_error(
                                ctx, opts, rc, rel,
                                "PIE absolute relocation must target "
                                "writable data");
                            break;
                        }
                        pie_rela_count++;
                    }
                } else if (t == R_AARCH64_ABS32 ||
                           t == R_AARCH64_ABS16) {
                    if (is_section) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "absolute relocation is not PIE-compatible");
                        break;
                    }
                } else if (t == R_AARCH64_MOVW_UABS_G0 ||
                           t == R_AARCH64_MOVW_UABS_G0_NC ||
                           t == R_AARCH64_MOVW_UABS_G1 ||
                           t == R_AARCH64_MOVW_UABS_G1_NC ||
                           t == R_AARCH64_MOVW_UABS_G2 ||
                           t == R_AARCH64_MOVW_UABS_G2_NC ||
                           t == R_AARCH64_MOVW_UABS_G3 ||
                           t == R_AARCH64_MOVW_SABS_G0 ||
                           t == R_AARCH64_MOVW_SABS_G1 ||
                           t == R_AARCH64_MOVW_SABS_G2) {
                    if (is_section) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "absolute MOVW relocation is not "
                            "PIE-compatible");
                        break;
                    }
                } else if (t != R_AARCH64_ADR_GOT_PAGE &&
                           t != R_AARCH64_LD64_GOT_LO12_NC &&
                           t != R_AARCH64_LD64_GOTPAGE_LO15 &&
                           t != R_AARCH64_GOT_LD_PREL19 &&
                           t != R_AARCH64_GOTREL64 &&
                           t != R_AARCH64_GOTREL32 &&
                           tls_got_kind_for_reloc((int)EM_AARCH64, t) < 0 &&
                           !is_tls_le_reloc((int)EM_AARCH64, t) &&
                           !is_tls_dtpoff_reloc((int)EM_AARCH64, t) &&
                           !is_tls_noop_reloc((int)EM_AARCH64, t)) {
                    if (!is_section) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "PC-relative relocation against absolute or "
                            "undefined symbol is not PIE-compatible");
                        break;
                    }
                }
            }
        }
    } else if (pie && is_rv) {
        for (int g = 0; g < GRP_COUNT && rc == ELF_EXEC_OK; g++) {
            const RelocVec *rvv = &ctx->relocs[g];
            for (size_t ri = 0; ri < rvv->count; ri++) {
                const LinkReloc *rel = &rvv->items[ri];
                if (rel->type == R_RISCV_NONE ||
                    rel->type == R_RISCV_RELAX ||
                    rel->type == R_RISCV_ALIGN) {
                    continue;
                }
                if (riscv_is_unsupported_tls_reloc(rel->type)) {
                    rc = ELF_EXEC_ERR_UNSUPPORTED;
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "RISC-V TLSDESC TLS model is not supported");
                    break;
                }
                if (riscv_reloc_width(rel->type) == 0u) {
                    rc = ELF_EXEC_ERR_UNSUPPORTED;
                    record_reloc_error(ctx, opts, rc, rel,
                                       "unsupported relocation type");
                    break;
                }
                ResolvedSym res;
                rc = resolve_reloc_sym(ctx, rel->obj_index, rel->sym_index,
                                       1, &res);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(ctx, opts, rc, rel,
                                       "cannot resolve relocation symbol");
                    break;
                }
                int is_section = res.defined && res.kind == 1;
                uint32_t t = rel->type;
                if (t == R_RISCV_64) {
                    if (is_section) {
                        if (!is_writable_data_group(g)) {
                            rc = ELF_EXEC_ERR_UNSUPPORTED;
                            record_reloc_error(
                                ctx, opts, rc, rel,
                                "PIE absolute relocation must target "
                                "writable data");
                            break;
                        }
                        pie_rela_count++;
                    }
                } else if (t == R_RISCV_32) {
                    if (is_section) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "32-bit absolute relocation is not "
                            "PIE-compatible");
                        break;
                    }
                } else if (t == R_RISCV_HI20 || t == R_RISCV_LO12_I ||
                           t == R_RISCV_LO12_S) {
                    if (is_section) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "absolute instruction relocation is not "
                            "PIE-compatible");
                        break;
                    }
                } else if (t == R_RISCV_GOT_HI20 ||
                           t == R_RISCV_TLS_GOT_HI20 ||
                           t == R_RISCV_TLS_GD_HI20 ||
                           t == R_RISCV_PCREL_HI20 ||
                           t == R_RISCV_PCREL_LO12_I ||
                           t == R_RISCV_PCREL_LO12_S ||
                           t == R_RISCV_BRANCH || t == R_RISCV_JAL ||
                           t == R_RISCV_CALL || t == R_RISCV_CALL_PLT ||
                           t == R_RISCV_32_PCREL || t == R_RISCV_PLT32) {
                    if (!is_section) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "PC-relative relocation against absolute or "
                            "undefined symbol is not PIE-compatible");
                        break;
                    }
                } else if (t == R_RISCV_TPREL_HI20 ||
                           t == R_RISCV_TPREL_LO12_I ||
                           t == R_RISCV_TPREL_LO12_S ||
                           t == R_RISCV_TPREL_ADD ||
                           t == R_RISCV_TPREL_I ||
                           t == R_RISCV_TPREL_S) {
                    if (!(res.defined && res.kind == 1 &&
                          (res.group == GRP_TDATA ||
                           res.group == GRP_TBSS))) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "local-exec TLS relocation requires a defined "
                            "thread-local symbol");
                        break;
                    }
                } else if (t == R_RISCV_ADD8 || t == R_RISCV_ADD16 ||
                           t == R_RISCV_ADD32 || t == R_RISCV_ADD64 ||
                           t == R_RISCV_SUB8 || t == R_RISCV_SUB16 ||
                           t == R_RISCV_SUB32 || t == R_RISCV_SUB64) {
                    if (!res.defined) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(ctx, opts, rc, rel,
                                           "relocation requires a defined "
                                           "symbol");
                        break;
                    }
                } else {
                    rc = ELF_EXEC_ERR_UNSUPPORTED;
                    record_reloc_error(ctx, opts, rc, rel,
                                       "unsupported relocation type");
                    break;
                }
            }
        }
    }
    if (pie) {
        for (size_t i = 0; rc == ELF_EXEC_OK && i < gots.count; i++) {
            const ResolvedSym *gr = &gots.items[i].res;
            if (gots.items[i].kind == GOT_KIND_NORMAL &&
                gr->defined && gr->kind == 1) {
                pie_rela_count++;
            }
        }
        if (rc == ELF_EXEC_OK &&
            pie_rela_count > SIZE_MAX / (size_t)ELF_RELA_SIZE) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
        }
    }
    if (rc != ELF_EXEC_OK) {
        free(gots.items);
        free(plts.items);
        free(pie_relas.items);
        return rc;
    }
    size_t pie_rela_size =
        pie ? pie_rela_count * (size_t)ELF_RELA_SIZE : 0u;

    uint64_t bss_align = ctx->group_align[GRP_BSS];
    if (bss_align == 0u) {
        bss_align = 16u;
    }
    size_t startup_len =
        use_startup
            ? exec_startup_length(pie, arm ? (int)ELF_EXEC_MACHINE_AARCH64
                                           : (is_rv ? (int)
                                                       ELF_EXEC_MACHINE_RISCV64
                                                 : (int)
                                                       ELF_EXEC_MACHINE_X86_64))
            : 0u;
    ExecLayout lay;
    rc = compute_layout(pie ? 0u : opts->base_vaddr, pie, startup_len,
                        (size_t)text_size, (size_t)rodata_size,
                        (size_t)data_size, (size_t)bss_size,
                        (size_t)bss_align, pie_rela_size,
                        opts->script_text_vaddr, opts->script_text_align,
                        (size_t)tdata_size, (size_t)tls_tbss_size,
                        (size_t)tls_align, &lay);
    if (rc != ELF_EXEC_OK) {
        free(gots.items);
        free(plts.items);
        free(pie_relas.items);
        return rc;
    }

    size_t tsz = (size_t)text_size;
    size_t rsz = (size_t)rodata_size;
    size_t dsz = (size_t)data_size;
    uint8_t *text_buf =
        (uint8_t *)calloc(tsz == 0u ? 1u : tsz, 1u);
    uint8_t *ro_buf =
        (uint8_t *)calloc(rsz == 0u ? 1u : rsz, 1u);
    uint8_t *da_buf =
        (uint8_t *)calloc(dsz == 0u ? 1u : dsz, 1u);
    size_t tdsz = (size_t)tdata_size;
    uint8_t *td_buf = (uint8_t *)calloc(tdsz == 0u ? 1u : tdsz, 1u);
    if (text_buf == NULL || ro_buf == NULL || da_buf == NULL ||
        td_buf == NULL) {
        free(text_buf);
        free(ro_buf);
        free(da_buf);
        free(td_buf);
        free(gots.items);
        free(plts.items);
        free(pie_relas.items);
        return ELF_EXEC_ERR_NOMEM;
    }
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        const LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->section_count; si++) {
            const LinkSection *ls = &obj->sections[si];
            if (ls->group < 0 || !ls->alive || ls->data == NULL ||
                ls->size == 0u || ls->icf_folded != 0u) {
                continue;
            }
            uint8_t *dst = NULL;
            uint64_t dstsz = 0u;
            if (ls->group == GRP_TEXT) {
                dst = text_buf;
                dstsz = (uint64_t)tsz;
            } else if (ls->group == GRP_RODATA) {
                dst = ro_buf;
                dstsz = (uint64_t)rsz;
            } else if (ls->group == GRP_DATA) {
                dst = da_buf;
                dstsz = user_data_size;
            } else if (ls->group == GRP_INIT_ARRAY) {
                dst = da_buf + (size_t)init_array_off;
                dstsz = init_array_size;
            } else if (ls->group == GRP_FINI_ARRAY) {
                dst = da_buf + (size_t)fini_array_off;
                dstsz = fini_array_size;
            } else if (ls->group == GRP_TDATA) {
                dst = td_buf;
                dstsz = (uint64_t)tdsz;
            } else {
                continue;
            }
            if (ls->out_off > dstsz ||
                ls->size > dstsz - ls->out_off) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                break;
            }
            memcpy(dst + (size_t)ls->out_off, ls->data, (size_t)ls->size);
        }
        if (rc != ELF_EXEC_OK) {
            break;
        }
    }

    uint64_t grp_vaddr[GRP_COUNT];
    grp_vaddr[GRP_TEXT] = lay.text_vaddr;
    grp_vaddr[GRP_RODATA] = lay.rodata_vaddr;
    grp_vaddr[GRP_DATA] = lay.data_vaddr;
    grp_vaddr[GRP_BSS] = lay.bss_vaddr;
    grp_vaddr[GRP_TDATA] = lay.tls_vaddr;
    grp_vaddr[GRP_TBSS] = lay.tls_vaddr;
    grp_vaddr[GRP_INIT_ARRAY] = lay.data_vaddr + (uint64_t)init_array_off;
    grp_vaddr[GRP_FINI_ARRAY] = lay.data_vaddr + (uint64_t)fini_array_off;
    grp_vaddr[GRP_INIT_ARRAY] = lay.data_vaddr + init_array_off;
    grp_vaddr[GRP_FINI_ARRAY] = lay.data_vaddr + fini_array_off;

    /* Fill GOT slots. */
    for (size_t i = 0; rc == ELF_EXEC_OK && i < gots.count; i++) {
        uint64_t off = gots.items[i].off;
        uint64_t ssz = gots.items[i].slot_size;
        uint8_t *slot_ptr = NULL;
        if (pie) {
            if (off > (uint64_t)dsz - got_base ||
                ssz > (uint64_t)dsz - got_base - off) {
                rc = ELF_EXEC_ERR_RELOC;
                break;
            }
            slot_ptr = da_buf + (size_t)(got_base + off);
        } else {
            if (off > (uint64_t)rsz || ssz > (uint64_t)rsz - off) {
                rc = ELF_EXEC_ERR_RELOC;
                break;
            }
            slot_ptr = ro_buf + (size_t)off;
        }
        if (gots.items[i].kind == GOT_KIND_TPOFF) {
            uint64_t tpoff = 0u;
            rc = calc_static_tpoff(ctx, arch, &gots.items[i].res, &tpoff);
            if (rc != ELF_EXEC_OK) {
                break;
            }
            wr_u64(slot_ptr, tpoff);
        } else if (gots.items[i].kind == GOT_KIND_TLSGD) {
            if (!gots.items[i].res.defined ||
                (gots.items[i].res.kind == 1 &&
                 gots.items[i].res.group != GRP_TDATA &&
                 gots.items[i].res.group != GRP_TBSS)) {
                rc = ELF_EXEC_ERR_RELOC;
                break;
            }
            wr_u64(slot_ptr, 1u);
            wr_u64(slot_ptr + 8u, gots.items[i].res.value);
        } else if (gots.items[i].kind == GOT_KIND_TLSLD) {
            wr_u64(slot_ptr, 1u);
            wr_u64(slot_ptr + 8u, 0u);
        } else {
            uint64_t S = 0;
            rc = sym_address(grp_vaddr, &gots.items[i].res, &S);
            if (rc != ELF_EXEC_OK) {
                break;
            }
            wr_u64(slot_ptr, S);
            if (pie && gots.items[i].res.defined &&
                gots.items[i].res.kind == 1) {
                uint64_t slot_vaddr = 0;
                rc = add_u64(lay.data_vaddr, got_base, &slot_vaddr);
                if (rc == ELF_EXEC_OK) {
                    rc = add_u64(slot_vaddr, off, &slot_vaddr);
                }
                if (rc == ELF_EXEC_OK) {
                    rc = pie_rela_push(&pie_relas, slot_vaddr, S);
                }
                if (rc != ELF_EXEC_OK) {
                    break;
                }
            }
        }
    }
    /* Fill PLT stubs. */
    for (size_t i = 0; rc == ELF_EXEC_OK && i < plts.count; i++) {
        size_t gi = plts.items[i].got_index;
        uint64_t slot_addr = 0;
        uint64_t stub_addr = 0;
        rc = add_u64(pie ? lay.data_vaddr : lay.rodata_vaddr,
                     pie ? got_base : 0u, &slot_addr);
        if (rc == ELF_EXEC_OK) {
            rc = add_u64(slot_addr, gots.items[gi].off, &slot_addr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = add_u64(lay.text_vaddr, plts.items[i].off, &stub_addr);
        }
        if (rc != ELF_EXEC_OK) {
            break;
        }
        if (plts.items[i].off > (uint64_t)tsz - 16u) {
            rc = ELF_EXEC_ERR_RELOC;
            break;
        }
        uint8_t *p = text_buf + (size_t)plts.items[i].off;
        if (arm) {
            rc = arm64_build_plt_stub(p, stub_addr, slot_addr);
        } else if (is_rv) {
            rc = riscv_build_plt_stub(p, stub_addr, slot_addr);
        } else {
            uint32_t disp = 0;
            rc = calc_s32(slot_addr, 0, stub_addr + 6u, &disp);
            if (rc == ELF_EXEC_OK) {
                p[0] = 0xffu;
                p[1] = 0x25u;
                wr_u32(p + 2u, disp);
                memset(p + 6u, 0x90, 10u);
            }
        }
    }

    /* Apply relocations into the merged section images. */
    for (int g = 0; g < GRP_COUNT && rc == ELF_EXEC_OK; g++) {
        uint8_t *buf = NULL;
        uint64_t bufsz = 0;
        if (g == GRP_TEXT) {
            buf = text_buf;
            bufsz = text_size;
        } else if (g == GRP_RODATA) {
            buf = ro_buf;
            bufsz = rodata_size;
        } else if (g == GRP_DATA) {
            buf = da_buf;
            bufsz = user_data_size;
        } else if (g == GRP_INIT_ARRAY) {
            buf = da_buf + (size_t)init_array_off;
            bufsz = init_array_size;
        } else if (g == GRP_FINI_ARRAY) {
            buf = da_buf + (size_t)fini_array_off;
            bufsz = fini_array_size;
        } else if (g == GRP_TDATA) {
            buf = td_buf;
            bufsz = tdata_size;
        } else if (ctx->relocs[g].count > 0u) {
            if (g == GRP_BSS) {
                record_link_error_site(ctx, opts, ELF_EXEC_ERR_RELOC,
                                       ctx->relocs[g].items[0].obj_index,
                                       ".bss",
                                       ctx->relocs[g].items[0].input_offset,
                                       ctx->relocs[g].items[0].type, NULL,
                                       ctx->relocs[g].items[0].addend,
                                       ".bss has no file backing");
            } else {
                record_link_error_site(ctx, opts, ELF_EXEC_ERR_RELOC,
                                       ctx->relocs[g].items[0].obj_index,
                                       ".tbss",
                                       ctx->relocs[g].items[0].input_offset,
                                       ctx->relocs[g].items[0].type, NULL,
                                       ctx->relocs[g].items[0].addend,
                                       ".tbss has no file backing");
            }
            rc = ELF_EXEC_ERR_RELOC;
            break;
        } else {
            continue;
        }
        const RelocVec *rv = &ctx->relocs[g];
        for (size_t ri = 0; ri < rv->count; ri++) {
            const LinkReloc *rel = &rv->items[ri];
            if (rel->type == R_X86_64_NONE ||
                rel->type == R_AARCH64_NONE ||
                (is_rv && (rel->type == R_RISCV_RELAX ||
                        rel->type == R_RISCV_ALIGN))) {
                continue;
            }
            if (reloc_width_for_arch(ctx->arch, rel->type) == 0u) {
                rc = ELF_EXEC_ERR_UNSUPPORTED;
                record_reloc_error(ctx, opts, rc, rel,
                                   "unsupported relocation type");
                break;
            }
            ResolvedSym res;
            int tls_gkind = tls_got_kind_for_reloc(arch, rel->type);
            rc = resolve_reloc_sym(ctx, rel->obj_index, rel->sym_index,
                                   tls_gkind == GOT_KIND_TLSLD ? 0 : 1, &res);
            if (rc != ELF_EXEC_OK) {
                record_reloc_error(ctx, opts, rc, rel,
                                   "cannot resolve relocation symbol");
                break;
            }
            if (tls_gkind == GOT_KIND_TLSDESC ||
                is_tls_noop_reloc(arch, rel->type)) {
                uint64_t tpoff = 0u;
                rc = calc_static_tpoff(ctx, arch, &res, &tpoff);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "TLS descriptor relaxation requires a defined "
                        "thread-local symbol");
                    break;
                }
                if (arch == (int)EM_X86_64) {
                    if (rel->type == R_X86_64_GOTPC32_TLSDESC) {
                        int64_t stp = (int64_t)tpoff;
                        if (rel->offset < 3u ||
                            rel->offset > bufsz - 4u ||
                            (buf[rel->offset - 3u] & 0xfbu) != 0x48u ||
                            buf[rel->offset - 2u] != 0x8du ||
                            (buf[rel->offset - 1u] & 0xc7u) != 0x05u ||
                            stp < INT32_MIN || stp > INT32_MAX) {
                            rc = ELF_EXEC_ERR_UNSUPPORTED;
                            record_reloc_error(
                                ctx, opts, rc, rel,
                                "cannot relax x86-64 TLSDESC instruction to "
                                "TLSLE");
                            break;
                        }
                        uint8_t rex = buf[rel->offset - 3u];
                        uint8_t modrm = buf[rel->offset - 1u];
                        uint8_t reg = (uint8_t)((modrm >> 3) & 7u);
                        uint8_t rex_b = (uint8_t)((rex & 4u) >> 2);
                        buf[rel->offset - 3u] = (uint8_t)(0x48u | rex_b);
                        buf[rel->offset - 2u] = 0xc7u;
                        buf[rel->offset - 1u] = (uint8_t)(0xc0u | reg);
                        wr_u32(buf + (size_t)rel->offset,
                               (uint32_t)(int32_t)stp);
                    } else if (rel->type == R_X86_64_TLSDESC_CALL) {
                        if (rel->offset > bufsz ||
                            bufsz - rel->offset < 2u) {
                            rc = ELF_EXEC_ERR_RELOC;
                            record_reloc_error(
                                ctx, opts, rc, rel,
                                "TLSDESC call relocation out of bounds");
                            break;
                        }
                        buf[rel->offset] = 0x66u;
                        buf[rel->offset + 1u] = 0x90u;
                    }
                } else {
                    if (rel->offset > bufsz || bufsz - rel->offset < 4u) {
                        rc = ELF_EXEC_ERR_RELOC;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "AArch64 TLSDESC relocation out of bounds");
                        break;
                    }
                    if (rel->type == R_AARCH64_TLSDESC_ADD_LO12) {
                        if (tpoff > UINT32_MAX) {
                            rc = ELF_EXEC_ERR_RELOC;
                            record_reloc_error(
                                ctx, opts, rc, rel,
                                "AArch64 TLSDESC offset overflow");
                            break;
                        }
                        uint32_t hi = (uint32_t)((tpoff >> 16) & 0xffffu);
                        wr_u32(buf + (size_t)rel->offset,
                               0xd2a00000u | (hi << 5));
                    } else if (rel->type == R_AARCH64_TLSDESC_CALL) {
                        if (tpoff > UINT32_MAX) {
                            rc = ELF_EXEC_ERR_RELOC;
                            record_reloc_error(
                                ctx, opts, rc, rel,
                                "AArch64 TLSDESC offset overflow");
                            break;
                        }
                        uint32_t lo = (uint32_t)(tpoff & 0xffffu);
                        wr_u32(buf + (size_t)rel->offset,
                               0xf2800000u | (lo << 5));
                    } else {
                        /* ADRP / LDR / ADR / LDR-mark / ADD-mark -> NOP */
                        wr_u32(buf + (size_t)rel->offset, 0xd503201fu);
                    }
                }
                continue;
            }
            uint64_t S = 0;
            if (is_tls_le_reloc(arch, rel->type)) {
                rc = calc_static_tpoff(ctx, arch, &res, &S);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "TLS relocation requires a defined thread-local "
                        "symbol");
                    break;
                }
            } else if (is_tls_dtpoff_reloc(arch, rel->type)) {
                if (res.defined && res.kind == 1 &&
                    (res.group == GRP_TDATA || res.group == GRP_TBSS)) {
                    S = res.value;
                } else if (res.defined && res.kind == 2) {
                    S = res.value;
                } else {
                    rc = ELF_EXEC_ERR_RELOC;
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "TLS relocation requires a defined thread-local "
                        "symbol");
                    break;
                }
            } else if (arch == (int)EM_X86_64 && rel->type == R_X86_64_DTPMOD64) {
                S = 1u;
            } else if (tls_gkind >= 0) {
                S = 0u;
            } else {
                rc = sym_address(grp_vaddr, &res, &S);
            }
            if (rc != ELF_EXEC_OK) {
                record_reloc_error(ctx, opts, rc, rel,
                                   "invalid relocation target address");
                break;
            }
            if (is_rv && (rel->type == R_RISCV_PCREL_LO12_I ||
                       rel->type == R_RISCV_PCREL_LO12_S)) {
                uint64_t lo_val = 0u;
                uint64_t got_va = pie ? lay.data_vaddr + got_base
                                      : lay.rodata_vaddr;
                rc = riscv_pcrel_lo_target(ctx, grp_vaddr, &gots, got_va, 1,
                                           &res, &lo_val);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "PCREL_LO12 relocation has no matching HI20");
                    break;
                }
                S = lo_val;
            }
            uint64_t P = 0;
            rc = add_u64(grp_vaddr[g], rel->offset, &P);
            if (rc != ELF_EXEC_OK) {
                record_reloc_error(ctx, opts, rc, rel,
                                   "relocation address arithmetic overflow");
                break;
            }
            int use_got = 0;
            uint64_t G = 0;
            int got_rel = (tls_gkind >= 0) ||
                          (arm ? is_arm_got_reloc(rel->type)
                               : (is_rv ? is_riscv_got_reloc(rel->type)
                                     : is_x86_got_reloc(rel->type)));
            if (got_rel) {
                uint8_t gk = tls_gkind >= 0 ? (uint8_t)tls_gkind
                                            : (uint8_t)GOT_KIND_NORMAL;
                SymKey key = resolved_key_kind(&res, gk);
                size_t gi = 0;
                if (!got_find(&gots, &key, &gi)) {
                    rc = ELF_EXEC_ERR_RELOC;
                    record_reloc_error(ctx, opts, rc, rel,
                                       "GOT slot missing for relocation");
                    break;
                }
                use_got = 1;
                rc = add_u64(pie ? lay.data_vaddr : lay.rodata_vaddr,
                             pie ? got_base : 0u, &G);
                if (rc == ELF_EXEC_OK) {
                    rc = add_u64(G, gots.items[gi].off, &G);
                }
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(ctx, opts, rc, rel,
                                       "GOT address arithmetic overflow");
                    break;
                }
            }
            int use_plt = 0;
            uint64_t L = 0;
            int plt_rel =
                arm ? (rel->type == R_AARCH64_CALL26 ||
                       rel->type == R_AARCH64_JUMP26)
                    : (is_rv ? (rel->type == R_RISCV_CALL_PLT)
                          : (rel->type == R_X86_64_PLT32));
            if (plt_rel) {
                SymKey key = resolved_key(&res);
                size_t pi = 0;
                if (plt_find(&plts, &key, &pi)) {
                    use_plt = 1;
                    rc = add_u64(lay.text_vaddr, plts.items[pi].off, &L);
                    if (rc != ELF_EXEC_OK) {
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "PLT address arithmetic overflow");
                        break;
                    }
                }
            }
            if (arm) {
                uint64_t gb = pie ? lay.data_vaddr + got_base
                                  : lay.rodata_vaddr;
                rc = apply_reloc_arm64(buf, bufsz, rel->offset, rel->type,
                                       S, rel->addend, P, use_plt, L,
                                       use_got, G, gb);
            } else if (is_rv) {
                rc = apply_reloc_riscv(buf, bufsz, rel->offset, rel->type,
                                       S, rel->addend, P, use_plt, L,
                                       use_got, G);
            } else {
                rc = apply_reloc(buf, bufsz, rel->offset, rel->type, S,
                                 rel->addend, P, use_plt, L, use_got, G);
            }
            if (rc != ELF_EXEC_OK) {
                const char *detail = "relocation value out of range";
                if (rc == ELF_EXEC_ERR_UNSUPPORTED) {
                    detail = "unsupported relocation type";
                } else if (arm) {
                    if (rel->type == R_AARCH64_JUMP26 ||
                        rel->type == R_AARCH64_CALL26) {
                        detail = "26-bit branch displacement overflow";
                    } else if (rel->type == R_AARCH64_ADR_PREL_PG_HI21 ||
                               rel->type == R_AARCH64_ADR_PREL_PG_HI21_NC ||
                               rel->type == R_AARCH64_ADR_GOT_PAGE) {
                        detail = "AArch64 page-relative displacement "
                                 "overflow";
                    } else if (rel->type == R_AARCH64_ABS32) {
                        detail = "32-bit unsigned absolute value overflow";
                    }
                } else if (is_rv) {
                    if (rel->type == R_RISCV_BRANCH) {
                        detail = "RISC-V branch displacement overflow";
                    } else if (rel->type == R_RISCV_JAL ||
                               rel->type == R_RISCV_CALL ||
                               rel->type == R_RISCV_CALL_PLT ||
                               rel->type == R_RISCV_PCREL_HI20 ||
                               rel->type == R_RISCV_GOT_HI20 ||
                               rel->type == R_RISCV_32_PCREL ||
                               rel->type == R_RISCV_PLT32) {
                        detail = "RISC-V 32-bit PC-relative displacement "
                                 "overflow";
                    } else if (rel->type == R_RISCV_32) {
                        detail = "32-bit unsigned absolute value overflow";
                    } else if (rel->type == R_RISCV_HI20) {
                        detail = "RISC-V HI20 absolute address overflow";
                    } else if (rel->type == R_RISCV_PCREL_LO12_I ||
                               rel->type == R_RISCV_PCREL_LO12_S) {
                        detail = "PCREL_LO12 relocation has no matching "
                                 "HI20";
                    }
                } else if (rel->type == R_X86_64_PC32 ||
                           rel->type == R_X86_64_PLT32) {
                    detail = "32-bit PC-relative displacement overflow";
                } else if (rel->type == R_X86_64_GOTPCREL ||
                           rel->type == R_X86_64_GOTPCRELX ||
                           rel->type == R_X86_64_REX_GOTPCRELX) {
                    detail = "32-bit GOT-relative displacement overflow";
                } else if (rel->type == R_X86_64_32) {
                    detail = "32-bit unsigned absolute value overflow";
                } else if (rel->type == R_X86_64_32S) {
                    detail = "32-bit signed absolute value overflow";
                }
                record_reloc_error(ctx, opts, rc, rel, detail);
                break;
            }
            if (pie && res.defined && res.kind == 1 &&
                ((arm && rel->type == R_AARCH64_ABS64) ||
                 (is_rv && rel->type == R_RISCV_64) ||
                 (arch == (int)EM_X86_64 && rel->type == R_X86_64_64))) {
                uint64_t val = S + (uint64_t)rel->addend;
                rc = pie_rela_push(&pie_relas, P, val);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "cannot record PIE relative relocation");
                    break;
                }
            }
        }
    }
    if (rc == ELF_EXEC_OK && pie &&
        pie_relas.count != pie_rela_count) {
        rc = ELF_EXEC_ERR_INVALID;
    }
    if (rc != ELF_EXEC_OK) {
        free(text_buf);
        free(ro_buf);
        free(da_buf);
        free(td_buf);
        free(gots.items);
        free(plts.items);
        free(pie_relas.items);
        return rc;
    }

    uint8_t *dbg_bufs[DBG_COUNT];
    size_t dbg_lens[DBG_COUNT];
    memset(dbg_bufs, 0, sizeof dbg_bufs);
    memset(dbg_lens, 0, sizeof dbg_lens);
    rc = build_merged_debug_sections(ctx, opts, grp_vaddr, arch, dbg_bufs,
                                     dbg_lens);
    ElfExecSymbol *exec_syms = NULL;
    size_t exec_sym_count = 0u;
    if (rc == ELF_EXEC_OK) {
        rc = build_exec_symbols(ctx, grp_vaddr, &exec_syms, &exec_sym_count);
    }
    if (rc == ELF_EXEC_OK) {
        ElfExecImage img;
        memset(&img, 0, sizeof img);
        img.text = text_buf;
        img.text_size = tsz;
        img.rodata = ro_buf;
        img.rodata_size = rsz;
        img.data = da_buf;
        img.data_size = dsz;
        img.tls_data = td_buf;
        img.tls_size = tdsz;
        img.tls_tbss_size = (size_t)tls_tbss_size;
        img.tls_align = (size_t)tls_align;
        img.bss_size = (size_t)bss_size;
        img.bss_align = (size_t)bss_align;
        img.base_vaddr = lay.base;
        img.entry_mode = use_startup ? ELF_EXEC_ENTRY_STARTUP_MAIN
                                     : ELF_EXEC_ENTRY_EXPLICIT;
        img.main_offset = use_startup ? (size_t)entry_off : 0u;
        if (use_startup && (arm || is_rv)) {
            uint64_t init_off = 0;
            if (find_defined_text_sym_offset(ctx, "__lang_rt_init",
                                             &init_off)) {
                img.init_defined = 1;
                img.init_offset = (size_t)init_off;
            }
        }
        img.entry_offset = use_startup ? 0u : (size_t)entry_off;
        img.symbols = exec_syms;
        img.symbol_count = exec_sym_count;
        img.debug_file = opts->debug_file;
        img.lines = opts->lines;
        img.line_count = opts->line_count;
        img.options = opts->options;
        img.pie = pie;
        img.machine = arm
                          ? ELF_EXEC_MACHINE_AARCH64
                          : (is_rv ? ELF_EXEC_MACHINE_RISCV64
                                : ELF_EXEC_MACHINE_X86_64);
        img.relas = pie_relas.items;
        img.rela_count = pie_relas.count;
        img.script_text_vaddr = opts->script_text_vaddr;
        img.script_text_align = opts->script_text_align;
        img.raw_debug_line = dbg_bufs[DBG_LINE];
        img.raw_debug_line_len = dbg_lens[DBG_LINE];
        img.debug_info = dbg_bufs[DBG_INFO];
        img.debug_info_len = dbg_lens[DBG_INFO];
        img.debug_abbrev = dbg_bufs[DBG_ABBREV];
        img.debug_abbrev_len = dbg_lens[DBG_ABBREV];
        img.debug_str = dbg_bufs[DBG_STR];
        img.debug_str_len = dbg_lens[DBG_STR];
        img.debug_loc = dbg_bufs[DBG_LOC];
        img.debug_loc_len = dbg_lens[DBG_LOC];
        img.eh_frame = dbg_bufs[DBG_EH_FRAME];
        img.eh_frame_len = dbg_lens[DBG_EH_FRAME];
        img.debug_pcrels = ctx->dbg_pcrels;
        img.debug_pcrel_count = ctx->dbg_pcrel_count;
        rc = elf_exec_emit(&img, out_buf, out_len);
    }
    free_merged_debug_sections(dbg_bufs);
    free(exec_syms);
    free(text_buf);
    free(ro_buf);
    free(da_buf);
    free(td_buf);
    free(gots.items);
    free(plts.items);
    free(pie_relas.items);
    return rc;
}

/* --------------------------------------------------------------------- */
/* Shared-object output (ET_DYN with dynamic tables)                      */
/* --------------------------------------------------------------------- */

typedef struct {
    uint64_t offset;
    uint64_t info;
    int64_t addend;
} SharedRela;

typedef struct {
    SharedRela *items;
    size_t count;
    size_t cap;
} SharedRelaVec;

static void shared_rela_free(SharedRelaVec *v)
{
    free(v->items);
    v->items = NULL;
    v->count = 0u;
    v->cap = 0u;
}

static int shared_rela_push(SharedRelaVec *v, uint64_t offset,
                            uint64_t info, int64_t addend)
{
    if (v->count == v->cap) {
        size_t ncap = v->cap == 0u ? 16u : v->cap * 2u;
        if (ncap < v->cap || ncap > SIZE_MAX / sizeof(SharedRela)) {
            return ELF_EXEC_ERR_NOMEM;
        }
        SharedRela *p =
            (SharedRela *)realloc(v->items, ncap * sizeof(SharedRela));
        if (p == NULL) {
            return ELF_EXEC_ERR_NOMEM;
        }
        v->items = p;
        v->cap = ncap;
    }
    v->items[v->count].offset = offset;
    v->items[v->count].info = info;
    v->items[v->count].addend = addend;
    v->count++;
    return ELF_EXEC_OK;
}

static uint32_t shared_elf_hash_n(const char *name, size_t len)
{
    uint32_t h = 0u;
    const unsigned char *p = (const unsigned char *)name;
    for (size_t i = 0; i < len; i++) {
        h = (h << 4) + (uint32_t)p[i];
        uint32_t g = h & 0xf0000000u;
        if (g != 0u) {
            h ^= g >> 24;
        }
        h &= ~g;
    }
    return h;
}

static uint32_t shared_elf_hash(const char *name)
{
    return shared_elf_hash_n(name, strlen(name));
}

static int dynstr_add_unique(Buf *dynstr, const char *s, uint32_t *out_off)
{
    size_t n = strlen(s);
    size_t pos = 1u;
    while (pos < dynstr->len) {
        const char *cur = (const char *)(dynstr->data + pos);
        size_t clen = strlen(cur);
        if (clen == n && memcmp(cur, s, n) == 0) {
            *out_off = (uint32_t)pos;
            return ELF_EXEC_OK;
        }
        pos += clen + 1u;
    }
    if (dynstr->len > (size_t)UINT32_MAX) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    *out_off = (uint32_t)dynstr->len;
    return buf_put(dynstr, s, n + 1u);
}

static int shared_global_exported(const GlobalSym *g)
{
    if (g == NULL || !g->defined || g->name == NULL ||
        g->name[0] == '\0' || !g->alive) {
        return 0;
    }
    uint8_t vis = (uint8_t)(g->other & 3u);
    if (vis == 1u || vis == 2u) {
        return 0;
    }
    if (g->kind == 2) {
        return 1;
    }
    return g->kind == 1 && g->group >= 0 && g->group < GRP_COUNT;
}

typedef struct {
    uint64_t header_size;
    uint64_t text_off;
    uint64_t text_vaddr;
    uint64_t plt_off;
    uint64_t plt_vaddr;
    uint64_t rodata_off;
    uint64_t rodata_vaddr;
    uint64_t dynsym_off;
    uint64_t dynsym_vaddr;
    uint64_t dynstr_off;
    uint64_t dynstr_vaddr;
    uint64_t hash_off;
    uint64_t hash_vaddr;
    uint64_t gnu_hash_off;
    uint64_t gnu_hash_vaddr;
    uint64_t versym_off;
    uint64_t versym_vaddr;
    uint64_t verdef_off;
    uint64_t verdef_vaddr;
    uint64_t verneed_off;
    uint64_t verneed_vaddr;
    uint64_t rela_dyn_off;
    uint64_t rela_dyn_vaddr;
    uint64_t rela_plt_off;
    uint64_t rela_plt_vaddr;
    uint64_t data_off;
    uint64_t data_vaddr;
    uint64_t got_off;
    uint64_t got_vaddr;
    uint64_t got_plt_off;
    uint64_t got_plt_vaddr;
    uint64_t dynamic_off;
    uint64_t dynamic_vaddr;
    uint64_t dynamic_size;
    uint64_t tls_off;
    uint64_t tls_vaddr;
    uint64_t tls_size;
    uint64_t tls_memsz;
    uint64_t tls_align;
    uint64_t tls_tbss_off;
    uint64_t tls_tbss_size;
    uint64_t rx_end;
    uint64_t load_file_end;
    uint64_t bss_off;
    uint64_t bss_vaddr;
    uint64_t bss_size;
    uint64_t bss_align;
    uint64_t rw_filesz;
    uint64_t rw_memsz;
} SharedLayout;

static int shared_layout_compute(SharedLayout *lay, unsigned phnum,
                                 size_t text_size, size_t plt_size,
                                 size_t rodata_size, size_t dynsym_size,
                                 size_t dynstr_size, size_t hash_size,
                                 size_t gnu_hash_size,
                                 size_t versym_size, size_t verdef_size,
                                 size_t verneed_size,
                                 size_t rela_dyn_size, size_t rela_plt_size,
                                 size_t data_size, size_t got_size,
                                 size_t got_plt_size, size_t dynamic_size,
                                 size_t tls_size, size_t tls_tbss_size,
                                 size_t tls_align,
                                 size_t bss_size, size_t bss_align)
{
    memset(lay, 0, sizeof *lay);
    lay->header_size = (uint64_t)ELF_HDR_SIZE +
                       (uint64_t)phnum * (uint64_t)ELF_PHDR_SIZE;
    uint64_t cur = lay->header_size;
    int rc = ELF_EXEC_OK;

    rc = align_up_u64(cur, 16u, &lay->text_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->text_vaddr = lay->text_off;
    cur = lay->text_off + (uint64_t)text_size;

    rc = align_up_u64(cur, 16u, &lay->plt_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->plt_vaddr = lay->plt_off;
    cur = lay->plt_off + (uint64_t)plt_size;

    rc = align_up_u64(cur, 8u, &lay->rodata_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->rodata_vaddr = lay->rodata_off;
    cur = lay->rodata_off + (uint64_t)rodata_size;

    rc = align_up_u64(cur, 8u, &lay->dynsym_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->dynsym_vaddr = lay->dynsym_off;
    cur = lay->dynsym_off + (uint64_t)dynsym_size;

    rc = align_up_u64(cur, 1u, &lay->dynstr_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->dynstr_vaddr = lay->dynstr_off;
    cur = lay->dynstr_off + (uint64_t)dynstr_size;

    rc = align_up_u64(cur, 4u, &lay->hash_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->hash_vaddr = lay->hash_off;
    cur = lay->hash_off + (uint64_t)hash_size;

    rc = align_up_u64(cur, 8u, &lay->gnu_hash_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->gnu_hash_vaddr = lay->gnu_hash_off;
    cur = lay->gnu_hash_off + (uint64_t)gnu_hash_size;

    rc = align_up_u64(cur, 2u, &lay->versym_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->versym_vaddr = lay->versym_off;
    cur = lay->versym_off + (uint64_t)versym_size;

    rc = align_up_u64(cur, 4u, &lay->verdef_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->verdef_vaddr = lay->verdef_off;
    cur = lay->verdef_off + (uint64_t)verdef_size;

    rc = align_up_u64(cur, 4u, &lay->verneed_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->verneed_vaddr = lay->verneed_off;
    cur = lay->verneed_off + (uint64_t)verneed_size;

    rc = align_up_u64(cur, 8u, &lay->rela_dyn_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->rela_dyn_vaddr = lay->rela_dyn_off;
    cur = lay->rela_dyn_off + (uint64_t)rela_dyn_size;

    rc = align_up_u64(cur, 8u, &lay->rela_plt_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->rela_plt_vaddr = lay->rela_plt_off;
    cur = lay->rela_plt_off + (uint64_t)rela_plt_size;
    lay->rx_end = cur;

    rc = align_up_u64(lay->rx_end, (uint64_t)ELF_PAGE_SIZE,
                      &lay->data_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->data_vaddr = lay->data_off;
    cur = lay->data_off + (uint64_t)data_size;

    rc = align_up_u64(cur, 8u, &lay->got_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->got_vaddr = lay->got_off;
    cur = lay->got_off + (uint64_t)got_size;

    rc = align_up_u64(cur, 8u, &lay->got_plt_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->got_plt_vaddr = lay->got_plt_off;
    cur = lay->got_plt_off + (uint64_t)got_plt_size;

    rc = align_up_u64(cur, 8u, &lay->dynamic_off);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->dynamic_vaddr = lay->dynamic_off;
    lay->dynamic_size = (uint64_t)dynamic_size;
    cur = lay->dynamic_off + lay->dynamic_size;

    uint64_t tls_align_eff = tls_align == 0u ? 1u : (uint64_t)tls_align;
    if (!is_power_of_two(tls_align_eff) || tls_align_eff > (1u << 24)) {
        return ELF_EXEC_ERR_INVALID;
    }
    lay->tls_align = tls_align_eff;
    lay->tls_size = (uint64_t)tls_size;
    lay->tls_tbss_size = (uint64_t)tls_tbss_size;
    uint64_t bss_start_mem = cur;
    if (tls_size > 0u || tls_tbss_size > 0u) {
        rc = align_up_u64(cur, tls_align_eff, &lay->tls_off);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        lay->tls_vaddr = lay->tls_off;
        if (lay->tls_size > UINT64_MAX - lay->tls_off) {
            return ELF_EXEC_ERR_TOO_LARGE;
        }
        cur = lay->tls_off + lay->tls_size;
        uint64_t tbss_off = 0u;
        rc = align_up_u64(lay->tls_size, tls_align_eff, &tbss_off);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
        lay->tls_tbss_off = tbss_off;
        if (tls_tbss_size > 0u) {
            if ((uint64_t)tls_tbss_size > UINT64_MAX - tbss_off) {
                return ELF_EXEC_ERR_TOO_LARGE;
            }
            rc = align_up_u64(tbss_off + (uint64_t)tls_tbss_size,
                              tls_align_eff, &lay->tls_memsz);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
        } else {
            lay->tls_memsz = lay->tls_size;
        }
        rc = add_u64(lay->tls_vaddr, lay->tls_memsz, &bss_start_mem);
        if (rc != ELF_EXEC_OK) {
            return rc;
        }
    }
    lay->load_file_end = cur;

    uint64_t bss_align_eff = bss_align == 0u ? 16u : (uint64_t)bss_align;
    if (!is_power_of_two(bss_align_eff)) {
        return ELF_EXEC_ERR_INVALID;
    }
    lay->bss_align = bss_align_eff;
    rc = align_up_u64(bss_start_mem, bss_align_eff, &lay->bss_vaddr);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    lay->bss_off = lay->load_file_end;
    lay->bss_size = (uint64_t)bss_size;
    lay->rw_filesz = lay->load_file_end - lay->data_off;
    lay->rw_memsz =
        (lay->bss_vaddr - lay->data_vaddr) + lay->bss_size;
    if (lay->load_file_end > 0x00007fffffffffffULL) {
        return ELF_EXEC_ERR_TOO_LARGE;
    }
    return ELF_EXEC_OK;
}

static int shared_build_symtab(LinkCtx *ctx,
                               const uint32_t grp_sec[GRP_COUNT],
                               const uint64_t grp_vaddr[GRP_COUNT],
                               Buf *symtab, Buf *strtab,
                               uint32_t *first_global)
{
    OutSymVec vec;
    memset(&vec, 0, sizeof vec);
    OutSym null_sym;
    memset(&null_sym, 0, sizeof null_sym);
    int rc = outsym_push(&vec, null_sym);
    if (rc != ELF_EXEC_OK) {
        return rc;
    }
    size_t local_count = 0u;
    for (size_t oi = 0; oi < ctx->obj_count && rc == ELF_EXEC_OK; oi++) {
        const LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->sym_count && rc == ELF_EXEC_OK; si++) {
            const LinkSym *s = &obj->syms[si];
            if (s->bind != STB_LOCAL || s->type == STT_SECTION ||
                s->name[0] == '\0' || !s->alive) {
                continue;
            }
            OutSym o;
            memset(&o, 0, sizeof o);
            o.name = s->name;
            o.bind = STB_LOCAL;
            o.type = (s->type <= STT_SECTION || s->type == STT_TLS)
                         ? (uint8_t)s->type
                         : (uint8_t)STT_NOTYPE;
            o.size = s->size;
            if (s->group >= 0 && s->group < GRP_COUNT) {
                o.shndx = (uint16_t)grp_sec[s->group];
                o.value = (s->group == GRP_TDATA || s->group == GRP_TBSS)
                              ? s->value
                              : (grp_vaddr[s->group] + s->value);
            } else if (s->is_abs) {
                o.shndx = SHN_ABS;
                o.value = s->value;
            } else {
                continue;
            }
            rc = outsym_push(&vec, o);
            if (rc == ELF_EXEC_OK) {
                local_count++;
            }
        }
    }
    for (size_t gi = 0; gi < ctx->globals.count && rc == ELF_EXEC_OK; gi++) {
        const GlobalSym *g = &ctx->globals.items[gi];
        if (!g->defined || g->name == NULL || g->name[0] == '\0' ||
            !g->alive) {
            continue;
        }
        OutSym o;
        memset(&o, 0, sizeof o);
        o.name = g->name;
        o.bind = g->def_bind == STB_WEAK ? STB_WEAK : STB_GLOBAL;
        o.type = (g->type <= STT_SECTION || g->type == STT_TLS)
                     ? (uint8_t)g->type
                     : (uint8_t)STT_NOTYPE;
        o.other = g->other;
        o.size = g->size;
        if (g->kind == 2) {
            o.shndx = SHN_ABS;
            o.value = g->value;
        } else if (g->kind == 1 && g->group >= 0 &&
                   g->group < GRP_COUNT) {
            o.shndx = (uint16_t)grp_sec[g->group];
            o.value = (g->group == GRP_TDATA || g->group == GRP_TBSS)
                          ? g->value
                          : (grp_vaddr[g->group] + g->value);
        } else {
            continue;
        }
        rc = outsym_push(&vec, o);
    }
    if (rc != ELF_EXEC_OK) {
        outsym_free(&vec);
        return rc;
    }
    *first_global = (uint32_t)(1u + local_count);
    rc = serialize_symtab(&vec, 1u + local_count, symtab, strtab);
    outsym_free(&vec);
    return rc;
}

static void wr_dyn_startup(uint8_t *p, uint64_t start_va,
                           uint64_t main_va, uint64_t exit_va,
                           int *out_fits)
{
    static const uint8_t head[] = {
        0x31u, 0xedu,                         /* xor ebp, ebp */
        0x48u, 0x8bu, 0x3cu, 0x24u,           /* mov rdi, [rsp] */
        0x48u, 0x8du, 0x74u, 0x24u, 0x08u,    /* lea rsi, [rsp+8] */
        0x48u, 0x8du, 0x54u, 0xfcu, 0x10u,    /* lea rdx, [rsp+rdi*8+16] */
        0x48u, 0x83u, 0xe4u, 0xf0u,           /* and rsp, -16 */
        0xe8u                                 /* call rel32 (main) */
    };
    memcpy(p, head, sizeof head);
    int64_t d1 = (int64_t)(main_va - (start_va + 0x19u));
    int64_t d2 = (int64_t)(exit_va - (start_va + 0x20u));
    int fits = d1 >= INT32_MIN && d1 <= INT32_MAX &&
               d2 >= INT32_MIN && d2 <= INT32_MAX;
    wr_u32(p + 0x15u, (uint32_t)(int32_t)d1);
    p[0x19u] = 0x89u; /* mov edi, eax */
    p[0x1au] = 0xc7u;
    p[0x1bu] = 0xe8u; /* call rel32 (exit) */
    wr_u32(p + 0x1cu, (uint32_t)(int32_t)d2);
    p[0x20u] = 0xf4u; /* hlt */
    if (!fits) {
        *out_fits = 0;
    }
}

/* AArch64 dynamic-executable startup: set up argc/argv/envp in x0/x1/x2,
 * call main, then call libc `exit` via its PLT stub.  32 bytes. */
static void wr_arm64_dyn_startup(uint8_t *p, uint64_t start_va,
                                 uint64_t main_va, uint64_t exit_va,
                                 int *out_fits)
{
    wr_u32(p + 0u, 0xf94003e0u);        /* ldr x0, [sp] (argc) */
    wr_u32(p + 4u, a64_insn_add_imm(1u, 31u, 8u)); /* add x1, sp, #8 */
    wr_u32(p + 8u, a64_insn_add_imm(2u, 0u, 2u));  /* add x2, x0, #2 */
    wr_u32(p + 12u, 0x8b020fe2u); /* add x2, sp, x2, lsl #3 (envp) */
    int fits = 1;
    int64_t dm = (int64_t)main_va - (int64_t)(start_va + 16u);
    int64_t de = (int64_t)exit_va - (int64_t)(start_va + 20u);
    if ((dm % 4) != 0 || (de % 4) != 0 ||
        dm < -134217728 || dm > 134217724 ||
        de < -134217728 || de > 134217724) {
        fits = 0;
        wr_u32(p + 16u, a64_insn_bl(0));
        wr_u32(p + 20u, a64_insn_bl(0));
    } else {
        wr_u32(p + 16u, a64_insn_bl((int32_t)(dm / 4)));
        wr_u32(p + 20u, a64_insn_bl((int32_t)(de / 4)));
    }
    wr_u32(p + 24u, 0x14000000u); /* b . */
    wr_u32(p + 28u, 0xd503201fu); /* nop */
    if (!fits) {
        *out_fits = 0;
    }
}

/* RISC-V 64 dynamic-executable startup: load argc/argv/envp from the
 * initial stack, call main, then call libc exit through its PLT stub. */
static void wr_riscv_dyn_startup(uint8_t *p, uint64_t start_va,
                                 uint64_t main_va, uint64_t exit_va,
                                 int *out_fits)
{
    wr_u32(p + 0u, rv_insn_ld(10u, 2u, 0));       /* ld a0, 0(sp) */
    wr_u32(p + 4u, rv_insn_addi(11u, 2u, 8));     /* addi a1, sp, 8 */
    wr_u32(p + 8u, rv_insn_slli(5u, 10u, 3));     /* slli t0, a0, 3 */
    wr_u32(p + 12u, rv_insn_addi(5u, 5u, 16));    /* addi t0, t0, 16 */
    wr_u32(p + 16u, rv_insn_add(12u, 2u, 5u));    /* add a2, sp, t0 */
    int fits = 1;
    int64_t dm = (int64_t)main_va - (int64_t)(start_va + 20u);
    int64_t de = (int64_t)exit_va - (int64_t)(start_va + 28u);
    if (!rv_delta_fits_s32(dm) || !rv_delta_fits_s32(de) ||
        (dm & 3) != 0 || (de & 3) != 0) {
        fits = 0;
        wr_u32(p + 20u, rv_insn_nop());
        wr_u32(p + 24u, rv_insn_nop());
        wr_u32(p + 28u, rv_insn_nop());
        wr_u32(p + 32u, rv_insn_nop());
    } else {
        wr_u32(p + 20u, rv_insn_auipc(1u, rv_hi20_from_delta(dm)));
        wr_u32(p + 24u, rv_insn_jalr(1u, 1u, (int32_t)((uint32_t)dm & 0xfffu)));
        wr_u32(p + 28u, rv_insn_auipc(1u, rv_hi20_from_delta(de)));
        wr_u32(p + 32u, rv_insn_jalr(1u, 1u, (int32_t)((uint32_t)de & 0xfffu)));
    }
    wr_u32(p + 36u, rv_insn_jal(0u, 0));
    wr_u32(p + 40u, rv_insn_nop());
    wr_u32(p + 44u, rv_insn_nop());
    if (!fits) {
        *out_fits = 0;
    }
}

static int link_dynamic_impl(LinkCtx *ctx, const ElfLinkOptions *opts,
                             int is_dyn, int pie, uint8_t **out_buf,
                             size_t *out_len)
{
    int rc = ELF_EXEC_OK;
    int arch = ctx->arch;
    int arm = arch == (int)EM_AARCH64;
    int is_rv = arch == (int)EM_RISCV;
    int lazy = (opts->link_flags & ELF_LINK_FLAG_LAZY_BIND) != 0u;
    int interpose = (opts->link_flags & 16u) != 0u;
    if (is_rv && lazy) {
        if (opts->error_info != NULL) {
            opts->error_info->code = ELF_EXEC_ERR_UNSUPPORTED;
            opts->error_info->detail =
                "lazy PLT binding is not supported for RISC-V";
        }
        return ELF_EXEC_ERR_UNSUPPORTED;
    }
    if (opts->soname != NULL && opts->soname[0] == '\0') {
        if (opts->error_info != NULL) {
            opts->error_info->detail = "DT_SONAME value must not be empty";
        }
        return ELF_EXEC_ERR_INVALID;
    }
    if (opts->rpath != NULL && opts->rpath[0] == '\0') {
        if (opts->error_info != NULL) {
            opts->error_info->detail = "DT_RPATH value must not be empty";
        }
        return ELF_EXEC_ERR_INVALID;
    }
    if (opts->runpath != NULL && opts->runpath[0] == '\0') {
        if (opts->error_info != NULL) {
            opts->error_info->detail = "DT_RUNPATH value must not be empty";
        }
        return ELF_EXEC_ERR_INVALID;
    }
    if (opts->rpath != NULL && opts->runpath != NULL) {
        if (opts->error_info != NULL) {
            opts->error_info->detail =
                "DT_RPATH and DT_RUNPATH are mutually exclusive";
        }
        return ELF_EXEC_ERR_INVALID;
    }
    uint64_t base = 0u;
    if (is_dyn && pie) {
        /* Dynamic PIE: ET_DYN image linked at 0 and relocated by the
         * dynamic loader. */
        if (opts->base_vaddr != 0u) {
            if (opts->error_info != NULL) {
                opts->error_info->detail =
                    "dynamic PIE output requires base virtual address 0";
            }
            return ELF_EXEC_ERR_INVALID;
        }
        base = 0u;
    } else if (is_dyn) {
        if (opts->base_vaddr != 0u &&
            (opts->base_vaddr % (uint64_t)ELF_PAGE_SIZE) != 0u) {
            return ELF_EXEC_ERR_INVALID;
        }
        base = opts->base_vaddr == 0u ? (uint64_t)ELF_EXEC_DEFAULT_BASE
                                      : opts->base_vaddr;
    } else if (opts->base_vaddr != 0u) {
        return ELF_EXEC_ERR_INVALID;
    }
    int use_startup = 0;
    size_t entry_gi = SIZE_MAX;
    size_t exit_gi = SIZE_MAX;
    const char *interp = NULL;
    if (is_dyn) {
        int mode = opts->entry_mode;
        const char *entry_name = NULL;
        if (mode == ELF_LINK_ENTRY_AUTO) {
            size_t idx = 0u;
            if (find_global_named(ctx, "_start", &idx) &&
                ctx->globals.items[idx].defined) {
                entry_name = "_start";
            } else if (find_global_named(ctx, "main", &idx) &&
                       ctx->globals.items[idx].defined) {
                entry_name = "main";
                use_startup = 1;
            } else {
                return ELF_EXEC_ERR_UNDEFINED;
            }
        } else if (mode == ELF_LINK_ENTRY_SYMBOL) {
            entry_name = opts->entry_symbol == NULL ? "_start"
                                                    : opts->entry_symbol;
        } else if (mode == ELF_LINK_ENTRY_STARTUP_MAIN) {
            entry_name = opts->entry_symbol == NULL ? "main"
                                                    : opts->entry_symbol;
            use_startup = 1;
        } else {
            return ELF_EXEC_ERR_INVALID;
        }
        if (!find_global_named(ctx, entry_name, &entry_gi)) {
            return ELF_EXEC_ERR_UNDEFINED;
        }
        GlobalSym *eg = &ctx->globals.items[entry_gi];
        if (!eg->defined || eg->kind != 1 || eg->group != GRP_TEXT) {
            return ELF_EXEC_ERR_UNDEFINED;
        }
        if (use_startup) {
            rc = global_get_or_add(ctx, "exit", STB_GLOBAL, STT_FUNC, 0u,
                                   &exit_gi);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
        }
        interp = opts->dynamic_linker == NULL
                     ? (arm ? ELF_DEFAULT_DYNAMIC_LINKER_AARCH64
                            : (is_rv ? ELF_DEFAULT_DYNAMIC_LINKER_RISCV64
                                  : ELF_DEFAULT_DYNAMIC_LINKER))
                     : opts->dynamic_linker;
        if (interp[0] == '\0') {
            return ELF_EXEC_ERR_INVALID;
        }
    }
    {
        int do_gc = (opts->link_flags & ELF_LINK_FLAG_GC_SECTIONS) != 0u;
        int do_icf = (opts->link_flags & ELF_LINK_FLAG_ICF_SECTIONS) != 0u;
        if (do_gc || do_icf) {
            GlobalSym *root_g = is_dyn ? &ctx->globals.items[entry_gi] : NULL;
            rc = sections_pass(ctx, opts, root_g, is_dyn && use_startup && arm,
                               0, do_gc, do_icf);
            if (rc != ELF_EXEC_OK) {
                return rc;
            }
            if (is_dyn && !ctx->globals.items[entry_gi].alive) {
                return ELF_EXEC_ERR_UNDEFINED;
            }
        }
    }
    size_t global_count = ctx->globals.count;
    uint8_t *referenced_undef =
        (uint8_t *)calloc(global_count == 0u ? 1u : global_count,
                          sizeof(uint8_t));
    if (referenced_undef == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }

    GotVec gots;
    GotVec plt_gots;
    PltVec plts;
    memset(&gots, 0, sizeof gots);
    memset(&plt_gots, 0, sizeof plt_gots);
    memset(&plts, 0, sizeof plts);
    uint64_t got_area_size = 0u;
    uint64_t plt_got_area = 0u;
    uint64_t plt_stub_size = lazy ? (arm ? 32u : 16u) : 0u;
    size_t rel_dyn_rel = 0u;
    size_t rel_dyn_sym = 0u;
    size_t rel_plt_jump = 0u;
    int uses_static_tls = 0;

    /* Prepass: validate PIC/shared relocation semantics, mark referenced
     * undefined globals, and discover GOT/PLT entries. */
    for (int g = 0; g < GRP_COUNT && rc == ELF_EXEC_OK; g++) {
        const RelocVec *rv = &ctx->relocs[g];
        for (size_t ri = 0; ri < rv->count && rc == ELF_EXEC_OK; ri++) {
            const LinkReloc *rel = &rv->items[ri];
            if (rel->type == 0u ||
                is_tls_noop_reloc(arch, rel->type) ||
                (is_rv && (rel->type == R_RISCV_RELAX ||
                        rel->type == R_RISCV_ALIGN))) {
                continue;
            }
            if (is_rv && riscv_is_unsupported_tls_reloc(rel->type)) {
                rc = ELF_EXEC_ERR_UNSUPPORTED;
                record_reloc_error(
                    ctx, opts, rc, rel,
                    "RISC-V TLSDESC TLS model is not supported");
                break;
            }
            if (reloc_width_for_arch(ctx->arch, rel->type) == 0u) {
                rc = ELF_EXEC_ERR_UNSUPPORTED;
                record_reloc_error(ctx, opts, rc, rel,
                                   "unsupported relocation type");
                break;
            }
            ResolvedSym res;
            rc = resolve_reloc_sym(ctx, rel->obj_index, rel->sym_index, 0,
                                   &res);
            if (rc != ELF_EXEC_OK) {
                record_reloc_error(ctx, opts, rc, rel,
                                   "cannot resolve relocation symbol");
                break;
            }
            int is_sec = res.defined && res.kind == 1;
            int is_abs = res.defined && res.kind == 2;
            int tls_gkind = tls_got_kind_for_reloc(arch, rel->type);
            if (!res.defined && tls_gkind != GOT_KIND_TLSLD) {
                if (!res.is_global ||
                    res.global_index >= global_count) {
                    rc = ELF_EXEC_ERR_UNDEFINED;
                    record_reloc_error(ctx, opts, rc, rel,
                                       "cannot resolve undefined local symbol");
                    break;
                }
                referenced_undef[res.global_index] = 1u;
            }
            if (tls_gkind >= 0) {
                if (tls_gkind == GOT_KIND_TPOFF && !is_dyn) {
                    uses_static_tls = 1;
                }
                size_t gi = 0u;
                rc = got_get_or_add_kind(&gots, &res, (uint8_t)tls_gkind,
                                         &got_area_size, &gi);
                if (rc != ELF_EXEC_OK) {
                    break;
                }
            } else if (is_tls_dtpoff_reloc(arch, rel->type)) {
                if (arch == (int)EM_X86_64 && rel->type == R_X86_64_DTPOFF64 && !res.defined) {
                    if (!is_writable_data_group(g)) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "dynamic TLS relocation must target writable "
                            "data");
                        break;
                    }
                    rel_dyn_sym++;
                } else if (!(res.defined && res.kind == 1 &&
                             (res.group == GRP_TDATA ||
                              res.group == GRP_TBSS)) &&
                           !is_abs) {
                    rc = ELF_EXEC_ERR_RELOC;
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "local-dynamic TLS relocation requires a defined "
                        "thread-local symbol");
                    break;
                }
            } else if (arch == (int)EM_X86_64 && rel->type == R_X86_64_DTPMOD64) {
                if (!is_writable_data_group(g)) {
                    rc = ELF_EXEC_ERR_UNSUPPORTED;
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "dynamic TLS relocation must target writable data");
                    break;
                }
                rel_dyn_sym++;
            } else if (is_tls_le_reloc(arch, rel->type)) {
                if (!is_dyn) {
                    if (arch == (int)EM_X86_64 && rel->type == R_X86_64_TPOFF64 &&
                        is_writable_data_group(g)) {
                        uses_static_tls = 1;
                        rel_dyn_sym++;
                    } else {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "local-exec TLS relocation is not valid in a "
                            "shared library");
                        break;
                    }
                } else if (res.defined && res.kind == 1 &&
                           (res.group == GRP_TDATA ||
                            res.group == GRP_TBSS)) {
                    /* Resolved statically to TP-relative offset. */
                } else if (arch == (int)EM_X86_64 && rel->type == R_X86_64_TPOFF64 &&
                           is_writable_data_group(g) && !res.defined) {
                    rel_dyn_sym++;
                } else {
                    rc = ELF_EXEC_ERR_RELOC;
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "local-exec TLS relocation requires a defined "
                        "thread-local symbol");
                    break;
                }
            } else if (dyn_is_got_reloc(arch, rel->type)) {
                if (arm &&
                    (rel->type == R_AARCH64_GOTREL64 ||
                     rel->type == R_AARCH64_GOTREL32) &&
                    (!is_dyn || pie)) {
                    rc = ELF_EXEC_ERR_UNSUPPORTED;
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        pie ? "absolute GOT relocation is not "
                              "PIE-compatible"
                            : "absolute GOT relocation is not "
                              "shared-compatible");
                    break;
                }
                size_t gi = 0u;
                rc = got_get_or_add(&gots, &res, &got_area_size, &gi);
                if (rc != ELF_EXEC_OK) {
                    break;
                }
            } else if (dyn_is_plt_reloc(arch, rel->type)) {
                int need_plt = 0;
                if (!res.defined) {
                    need_plt = 1;
                } else if (res.defined && res.kind == 1 &&
                           res.is_global && res.group == GRP_TEXT &&
                           ((opts->link_flags & ELF_LINK_FLAG_FORCE_PLT) !=
                                0u ||
                            (interpose &&
                             ((ctx->globals.items[res.global_index].other &
                               3u) == 0u)))) {
                    need_plt = 1;
                }
                if (is_abs) {
                    rc = ELF_EXEC_ERR_UNSUPPORTED;
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "PC-relative relocation against absolute symbol is "
                        "not shared-compatible");
                    break;
                }
                if (need_plt) {
                    if (plt_got_area == 0u) {
                        plt_got_area = 24u;
                    }
                    size_t gi = 0u;
                    rc = got_get_or_add(&plt_gots, &res, &plt_got_area,
                                        &gi);
                    if (rc != ELF_EXEC_OK) {
                        break;
                    }
                    SymKey key = resolved_key(&res);
                    uint64_t poff = 0u;
                    size_t pi = 0u;
                    rc = plt_get_or_add(&plts, &key, gi, &plt_stub_size,
                                        &poff, &pi);
                    if (rc != ELF_EXEC_OK) {
                        break;
                    }
                }
            } else if (is_rv) {
                if (rel->type == R_RISCV_64) {
                    if (is_sec) {
                        if (!is_dyn || pie) {
                            if (!is_writable_data_group(g)) {
                                rc = ELF_EXEC_ERR_UNSUPPORTED;
                                record_reloc_error(
                                    ctx, opts, rc, rel,
                                    pie
                                        ? "PIE absolute relocation must "
                                          "target writable data"
                                        : "shared absolute relocation must "
                                          "target writable data");
                                break;
                            }
                            rel_dyn_rel++;
                        }
                    } else if (!is_abs) {
                        if (!is_writable_data_group(g)) {
                            rc = ELF_EXEC_ERR_UNSUPPORTED;
                            record_reloc_error(
                                ctx, opts, rc, rel,
                                "shared absolute external relocation must "
                                "target writable data");
                            break;
                        }
                        rel_dyn_sym++;
                    }
                } else if (rel->type == R_RISCV_32) {
                    if (!is_abs && !(is_dyn && !pie && is_sec)) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            pie ? "RISC-V 32-bit absolute relocation is "
                                  "not PIE-compatible"
                                : "RISC-V absolute relocation is not "
                                  "shared-compatible");
                        break;
                    }
                } else if (rel->type == R_RISCV_PCREL_HI20 ||
                           rel->type == R_RISCV_PCREL_LO12_I ||
                           rel->type == R_RISCV_PCREL_LO12_S ||
                           rel->type == R_RISCV_BRANCH ||
                           rel->type == R_RISCV_JAL ||
                           rel->type == R_RISCV_CALL ||
                           rel->type == R_RISCV_32_PCREL ||
                           rel->type == R_RISCV_PLT32) {
                    if (!is_sec) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "RISC-V PC-relative relocation against "
                            "absolute or undefined symbol is not "
                            "shared-compatible");
                        break;
                    }
                } else if (rel->type == R_RISCV_HI20 ||
                           rel->type == R_RISCV_LO12_I ||
                           rel->type == R_RISCV_LO12_S) {
                    if (!is_abs && !(is_dyn && !pie && is_sec)) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            pie ? "RISC-V absolute instruction relocation "
                                  "is not PIE-compatible"
                                : "RISC-V absolute instruction relocation "
                                  "is not shared-compatible");
                        break;
                    }
                } else if (rel->type == R_RISCV_ADD8 ||
                           rel->type == R_RISCV_ADD16 ||
                           rel->type == R_RISCV_ADD32 ||
                           rel->type == R_RISCV_ADD64 ||
                           rel->type == R_RISCV_SUB8 ||
                           rel->type == R_RISCV_SUB16 ||
                           rel->type == R_RISCV_SUB32 ||
                           rel->type == R_RISCV_SUB64) {
                    if (!res.defined) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(ctx, opts, rc, rel,
                                           "relocation requires a defined "
                                           "symbol");
                        break;
                    }
                } else {
                    rc = ELF_EXEC_ERR_UNSUPPORTED;
                    record_reloc_error(ctx, opts, rc, rel,
                                       "unsupported relocation type");
                    break;
                }
            } else if (arm) {
                if (rel->type == R_AARCH64_ABS64) {
                    if (is_sec) {
                        if (!is_dyn || pie) {
                            if (!is_writable_data_group(g)) {
                                rc = ELF_EXEC_ERR_UNSUPPORTED;
                                record_reloc_error(
                                    ctx, opts, rc, rel,
                                    pie
                                        ? "PIE absolute relocation must "
                                          "target writable data"
                                        : "shared absolute relocation must "
                                          "target writable data");
                                break;
                            }
                            rel_dyn_rel++;
                        }
                    } else if (!is_abs) {
                        if (!is_writable_data_group(g)) {
                            rc = ELF_EXEC_ERR_UNSUPPORTED;
                            record_reloc_error(
                                ctx, opts, rc, rel,
                                "shared absolute external relocation must "
                                "target writable data");
                            break;
                        }
                        rel_dyn_sym++;
                    }
                } else if (rel->type == R_AARCH64_ABS32 ||
                           rel->type == R_AARCH64_ABS16) {
                    if (!is_abs && !(is_dyn && !pie && is_sec)) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            pie ? "AArch64 32/16-bit absolute relocation "
                                  "is not PIE-compatible"
                                : "AArch64 absolute relocation is not "
                                  "shared-compatible");
                        break;
                    }
                } else if (arm64_is_pc_reloc(rel->type)) {
                    if (!is_sec) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "AArch64 PC-relative relocation against "
                            "absolute or undefined symbol is not "
                            "shared-compatible");
                        break;
                    }
                } else if (rel->type == R_AARCH64_ADR_PREL_PG_HI21 ||
                           rel->type == R_AARCH64_ADR_PREL_PG_HI21_NC) {
                    if (!is_sec && !(is_dyn && !pie && is_abs)) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            pie ? "AArch64 page-relative relocation "
                                  "against non-section symbol is not "
                                  "PIE-compatible"
                                : "AArch64 page-relative relocation "
                                  "against non-section symbol is not "
                                  "shared-compatible");
                        break;
                    }
                } else if (arm64_is_abs_insn_reloc(rel->type)) {
                    if (!is_sec && !(is_dyn && !pie && is_abs)) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            pie ? "AArch64 absolute instruction relocation "
                                  "is not PIE-compatible"
                                : "AArch64 absolute instruction relocation "
                                  "against non-section symbol is not "
                                  "shared-compatible");
                        break;
                    }
                } else if (arm64_is_movw_abs_reloc(rel->type)) {
                    if (!is_abs && !(is_dyn && !pie && is_sec)) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            pie ? "AArch64 MOVW absolute relocation is "
                                  "not PIE-compatible"
                                : "AArch64 MOVW absolute relocation is "
                                  "not shared-compatible");
                        break;
                    }
                } else {
                    rc = ELF_EXEC_ERR_UNSUPPORTED;
                    record_reloc_error(ctx, opts, rc, rel,
                                       "unsupported relocation type");
                    break;
                }
            } else if (rel->type == R_X86_64_64) {
                if (is_sec) {
                    if (!is_dyn || pie) {
                        if (!is_writable_data_group(g)) {
                            rc = ELF_EXEC_ERR_UNSUPPORTED;
                            record_reloc_error(
                                ctx, opts, rc, rel,
                                pie
                                    ? "PIE absolute relocation must "
                                      "target writable data"
                                    : "shared absolute relocation must "
                                      "target writable data");
                            break;
                        }
                        rel_dyn_rel++;
                    }
                } else if (!is_abs) {
                    if (!is_writable_data_group(g)) {
                        rc = ELF_EXEC_ERR_UNSUPPORTED;
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "shared absolute external relocation must "
                            "target writable data");
                        break;
                    }
                    rel_dyn_sym++;
                }
            } else if (rel->type == R_X86_64_32 ||
                       rel->type == R_X86_64_32S) {
                if (!is_abs && !(is_dyn && !pie && is_sec)) {
                    rc = ELF_EXEC_ERR_UNSUPPORTED;
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        pie ? "32-bit absolute relocation is not "
                              "PIE-compatible"
                            : "32-bit absolute relocation is not "
                              "shared-compatible");
                    break;
                }
            } else if (rel->type == R_X86_64_PC32 ||
                       rel->type == R_X86_64_PC64) {
                if (!is_sec) {
                    rc = ELF_EXEC_ERR_UNSUPPORTED;
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "PC-relative relocation against absolute or "
                        "undefined symbol is not shared-compatible");
                    break;
                }
            } else {
                rc = ELF_EXEC_ERR_UNSUPPORTED;
                record_reloc_error(ctx, opts, rc, rel,
                                   "unsupported relocation type");
                break;
            }
        }
    }

    /* Ensure the generated startup has a PLT entry for libc `exit`. */
    size_t exit_plt_index = 0u;
    if (is_dyn && use_startup && rc == ELF_EXEC_OK) {
        if (exit_gi == SIZE_MAX || exit_gi >= global_count) {
            rc = ELF_EXEC_ERR_BAD_ELF;
        } else {
            const GlobalSym *eg = &ctx->globals.items[exit_gi];
            ResolvedSym ers;
            memset(&ers, 0, sizeof ers);
            ers.is_global = 1;
            ers.obj_index = SIZE_MAX;
            ers.sym_index = UINT32_MAX;
            ers.global_index = exit_gi;
            if (eg->defined) {
                ers.defined = 1;
                ers.kind = eg->kind;
                ers.group = eg->group;
                ers.value = eg->value;
            }
            if (plt_got_area == 0u) {
                plt_got_area = 24u;
            }
            size_t egi = 0u;
            rc = got_get_or_add(&plt_gots, &ers, &plt_got_area, &egi);
            if (rc == ELF_EXEC_OK) {
                SymKey ekey = resolved_key(&ers);
                uint64_t poff = 0u;
                rc = plt_get_or_add(&plts, &ekey, egi, &plt_stub_size,
                                    &poff, &exit_plt_index);
            }
        }
    }

    if (lazy && rc == ELF_EXEC_OK && plts.count == 0u) {
        plt_stub_size = 0u;
    }

    /* Count dynamic relocations implied by discovered GOT/PLT entries. */
    for (size_t i = 0; rc == ELF_EXEC_OK && i < gots.count; i++) {
        const GotEntry *ge = &gots.items[i];
        const ResolvedSym *gr = &ge->res;
        if (ge->kind == GOT_KIND_TPOFF || ge->kind == GOT_KIND_TLSLD ||
            ge->kind == GOT_KIND_TLSDESC) {
            rel_dyn_sym++;
        } else if (ge->kind == GOT_KIND_TLSGD) {
            rel_dyn_sym += 2u;
        } else if (gr->defined) {
            if (gr->kind == 1) {
                rel_dyn_rel++;
            } else if (gr->kind != 2) {
                rc = ELF_EXEC_ERR_BAD_ELF;
            }
        } else {
            rel_dyn_sym++;
        }
    }
    for (size_t i = 0; rc == ELF_EXEC_OK && i < plts.count; i++) {
        const SymKey *pk = &plts.items[i].key;
        if (!pk->is_global || pk->global_index >= global_count) {
            rc = ELF_EXEC_ERR_BAD_ELF;
            break;
        }
        const GlobalSym *pg = &ctx->globals.items[pk->global_index];
        int interp_sym = interpose && pg->defined &&
                         ((pg->other & 3u) == 0u);
        if (pg->defined && !interp_sym) {
            if (pg->kind == 1) {
                rel_dyn_rel++;
            } else if (pg->kind != 2) {
                rc = ELF_EXEC_ERR_BAD_ELF;
            }
        } else {
            if (!pg->defined) {
                referenced_undef[pk->global_index] = 1u;
            }
            rel_plt_jump++;
        }
    }

    if (rc == ELF_EXEC_OK) {
        if (ctx->group_size[GRP_TEXT] > (uint64_t)SIZE_MAX ||
            ctx->group_size[GRP_RODATA] > (uint64_t)SIZE_MAX ||
            ctx->group_size[GRP_DATA] > (uint64_t)SIZE_MAX ||
            ctx->group_size[GRP_BSS] > (uint64_t)SIZE_MAX ||
            got_area_size > (uint64_t)SIZE_MAX ||
            plt_got_area > (uint64_t)SIZE_MAX ||
            plt_stub_size > (uint64_t)SIZE_MAX) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
        }
    }

    /* Build the dynamic symbol list: exported defined globals first, then
     * referenced undefined globals.  Only names and ordering are needed for
     * sizes before layout; values are filled after layout. */
    size_t ndyn = 0u;
    for (size_t gi = 0; rc == ELF_EXEC_OK && gi < global_count; gi++) {
        if (shared_global_exported(&ctx->globals.items[gi])) {
            ndyn++;
        }
    }
    for (size_t gi = 0; rc == ELF_EXEC_OK && gi < global_count; gi++) {
        const GlobalSym *g = &ctx->globals.items[gi];
        if (!g->defined && g->alias_target == SIZE_MAX &&
            referenced_undef[gi]) {
            ndyn++;
        }
    }
    if (rc == ELF_EXEC_OK && ndyn > SIZE_MAX - 1u) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
    }
    size_t dynsym_count = rc == ELF_EXEC_OK ? 1u + ndyn : 0u;
    if (rc == ELF_EXEC_OK && dynsym_count > (size_t)UINT32_MAX) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
    }

    size_t *dyn_global = NULL;
    uint32_t *dyn_name_off = NULL;
    uint32_t *global_dynsym = NULL;
    uint32_t *needed_off = NULL;
    Buf dynstr = { NULL, 0u, 0u };
    uint32_t soname_off = 0u;
    uint32_t rpath_off = 0u;
    uint32_t runpath_off = 0u;
    uint32_t verdef_name_off = 0u;
    int have_soname = opts->soname != NULL ? 1 : 0;
    int have_rpath = opts->rpath != NULL ? 1 : 0;
    int have_runpath = opts->runpath != NULL ? 1 : 0;
    Buf dynsym = { NULL, 0u, 0u };
    Buf hash = { NULL, 0u, 0u };
    Buf gnu_hash = { NULL, 0u, 0u };
    Buf versym = { NULL, 0u, 0u };
    Buf verdef = { NULL, 0u, 0u };
    Buf verneed = { NULL, 0u, 0u };
    Buf rela_dyn = { NULL, 0u, 0u };
    Buf rela_plt = { NULL, 0u, 0u };
    Buf dynbuf = { NULL, 0u, 0u };
    Buf symtab = { NULL, 0u, 0u };
    Buf strtab = { NULL, 0u, 0u };
    Buf debug = { NULL, 0u, 0u };
    Buf shstr = { NULL, 0u, 0u };
    uint8_t *text_buf = NULL;
    uint8_t *plt_buf = NULL;
    uint8_t *ro_buf = NULL;
    uint8_t *da_buf = NULL;
    uint8_t *td_buf = NULL;
    uint8_t *got_buf = NULL;
    uint8_t *got_plt_buf = NULL;
    uint8_t *dyn_dbg_bufs[DBG_COUNT];
    size_t dyn_dbg_lens[DBG_COUNT];
    memset(dyn_dbg_bufs, 0, sizeof dyn_dbg_bufs);
    memset(dyn_dbg_lens, 0, sizeof dyn_dbg_lens);
    VerNeedList dyn_verneeds;
    memset(&dyn_verneeds, 0, sizeof dyn_verneeds);
    SharedRelaVec rel_relas;
    SharedRelaVec sym_relas;
    SharedRelaVec plt_relas;
    memset(&rel_relas, 0, sizeof rel_relas);
    memset(&sym_relas, 0, sizeof sym_relas);
    memset(&plt_relas, 0, sizeof plt_relas);
    uint32_t *dyn_bucket = NULL;
    uint32_t *dyn_chain = NULL;

    if (rc == ELF_EXEC_OK) {
        size_t alloc_globals = global_count == 0u ? 1u : global_count;
        size_t alloc_dyn = dynsym_count == 0u ? 1u : dynsym_count;
        dyn_global = (size_t *)calloc(alloc_dyn, sizeof *dyn_global);
        dyn_name_off = (uint32_t *)calloc(alloc_dyn, sizeof *dyn_name_off);
        global_dynsym =
            (uint32_t *)calloc(alloc_globals, sizeof *global_dynsym);
        size_t alloc_needed = opts->needed_library_count == 0u
                                  ? 1u
                                  : opts->needed_library_count;
        needed_off =
            (uint32_t *)calloc(alloc_needed, sizeof *needed_off);
        if (dyn_global == NULL || dyn_name_off == NULL ||
            global_dynsym == NULL || needed_off == NULL) {
            rc = ELF_EXEC_ERR_NOMEM;
        } else if (opts->needed_library_count > 0u &&
                   opts->needed_libraries == NULL) {
            rc = ELF_EXEC_ERR_INVALID;
        } else {
            for (size_t i = 0; i < alloc_globals; i++) {
                global_dynsym[i] = UINT32_MAX;
            }
        }
    }

    if (rc == ELF_EXEC_OK) {
        rc = buf_u8(&dynstr, 0u);
    }
    size_t dk = 0u;
    if (rc == ELF_EXEC_OK) {
        for (size_t gi = 0; gi < global_count && rc == ELF_EXEC_OK; gi++) {
            if (!shared_global_exported(&ctx->globals.items[gi])) {
                continue;
            }
            const char *nm = ctx->globals.items[gi].name;
            size_t blen = 0u;
            const char *vtmp = NULL;
            int idtmp = 0;
            rc = split_sym_version(nm, &blen, &vtmp, &idtmp);
            if (rc != ELF_EXEC_OK) {
                break;
            }
            if (dynstr.len > (size_t)UINT32_MAX) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                break;
            }
            uint32_t noff = (uint32_t)dynstr.len;
            rc = buf_put(&dynstr, nm, blen);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u8(&dynstr, 0u);
            }
            if (rc != ELF_EXEC_OK) {
                break;
            }
            size_t symidx = 1u + dk;
            dyn_global[symidx] = gi;
            dyn_name_off[symidx] = noff;
            if (symidx > (size_t)UINT32_MAX) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                break;
            }
            global_dynsym[gi] = (uint32_t)symidx;
            dk++;
        }
    }
    if (rc == ELF_EXEC_OK) {
        for (size_t gi = 0; gi < global_count && rc == ELF_EXEC_OK; gi++) {
            const GlobalSym *g = &ctx->globals.items[gi];
            if (g->defined || g->alias_target != SIZE_MAX ||
                !referenced_undef[gi]) {
                continue;
            }
            const char *nm = g->name;
            size_t blen = 0u;
            const char *vtmp = NULL;
            int idtmp = 0;
            rc = split_sym_version(nm, &blen, &vtmp, &idtmp);
            if (rc != ELF_EXEC_OK) {
                break;
            }
            if (dynstr.len > (size_t)UINT32_MAX) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                break;
            }
            uint32_t noff = (uint32_t)dynstr.len;
            rc = buf_put(&dynstr, nm, blen);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u8(&dynstr, 0u);
            }
            if (rc != ELF_EXEC_OK) {
                break;
            }
            size_t symidx = 1u + dk;
            dyn_global[symidx] = gi;
            dyn_name_off[symidx] = noff;
            if (symidx > (size_t)UINT32_MAX) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                break;
            }
            global_dynsym[gi] = (uint32_t)symidx;
            dk++;
        }
    }
    if (rc == ELF_EXEC_OK && dk != ndyn) {
        rc = ELF_EXEC_ERR_INVALID;
    }
    /* Append DT_NEEDED library names to .dynstr. */
    for (size_t i = 0; rc == ELF_EXEC_OK &&
                       i < opts->needed_library_count; i++) {
        const char *nm = opts->needed_libraries[i];
        if (nm == NULL || nm[0] == '\0') {
            rc = ELF_EXEC_ERR_INVALID;
            break;
        }
        if (dynstr.len > (size_t)UINT32_MAX) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
            break;
        }
        needed_off[i] = (uint32_t)dynstr.len;
        rc = buf_put(&dynstr, nm, strlen(nm) + 1u);
    }
    /* Append DT_SONAME / DT_RPATH / DT_RUNPATH strings to .dynstr. */
    if (rc == ELF_EXEC_OK && have_soname) {
        if (dynstr.len > (size_t)UINT32_MAX) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
        } else {
            soname_off = (uint32_t)dynstr.len;
            rc = buf_put(&dynstr, opts->soname, strlen(opts->soname) + 1u);
        }
    }
    if (rc == ELF_EXEC_OK && have_rpath) {
        if (dynstr.len > (size_t)UINT32_MAX) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
        } else {
            rpath_off = (uint32_t)dynstr.len;
            rc = buf_put(&dynstr, opts->rpath, strlen(opts->rpath) + 1u);
        }
    }
    if (rc == ELF_EXEC_OK && have_runpath) {
        if (dynstr.len > (size_t)UINT32_MAX) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
        } else {
            runpath_off = (uint32_t)dynstr.len;
            rc = buf_put(&dynstr, opts->runpath,
                         strlen(opts->runpath) + 1u);
        }
    }
    const char *verdef_base =
        have_soname ? opts->soname
                    : (ctx->verdefs.base_name != NULL
                           ? ctx->verdefs.base_name
                           : "lang.base");
    if (rc == ELF_EXEC_OK) {
        rc = dynstr_add_unique(&dynstr, verdef_base, &verdef_name_off);
    }
    /* Merge input .gnu.version_r records, undefined versioned symbol needs
     * (resolved against .so DT_VERDEF exports or DT_NEEDED), and default weak
     * entries for unversioned DT_NEEDED libraries. */
    for (size_t i = 0; rc == ELF_EXEC_OK && i < ctx->verneeds.count; i++) {
        const VerNeedFileRec *fr = &ctx->verneeds.items[i];
        for (size_t j = 0; rc == ELF_EXEC_OK && j < fr->aux_count; j++) {
            rc = verneed_list_add(&dyn_verneeds, fr->file, fr->aux[j].name,
                                  fr->aux[j].flags, NULL, NULL);
        }
    }
    for (size_t i = 1u; rc == ELF_EXEC_OK && i <= ndyn; i++) {
        const GlobalSym *g = &ctx->globals.items[dyn_global[i]];
        if (g->defined || !g->has_ver_name || g->ver_name == NULL) {
            continue;
        }
        const char *lib = g->ver_file;
        if (lib == NULL && opts->shared_versions != NULL) {
            for (size_t sv = 0; sv < opts->shared_version_count; sv++) {
                if (opts->shared_versions[sv].version != NULL &&
                    opts->shared_versions[sv].library != NULL &&
                    strcmp(opts->shared_versions[sv].version, g->ver_name) ==
                        0) {
                    lib = opts->shared_versions[sv].library;
                    break;
                }
            }
        }
        if (lib == NULL) {
            for (size_t fi = 0; fi < dyn_verneeds.count && lib == NULL; fi++) {
                for (size_t ai = 0; ai < dyn_verneeds.items[fi].aux_count;
                     ai++) {
                    if (strcmp(dyn_verneeds.items[fi].aux[ai].name,
                               g->ver_name) == 0) {
                        lib = dyn_verneeds.items[fi].file;
                        break;
                    }
                }
            }
        }
        if (lib == NULL && opts->needed_library_count > 0u) {
            lib = opts->needed_libraries[0];
        }
        if (lib == NULL) {
            if (opts->error_info != NULL) {
                memset(opts->error_info, 0, sizeof *opts->error_info);
                opts->error_info->code = ELF_EXEC_ERR_UNSUPPORTED;
                opts->error_info->object_index = SIZE_MAX;
                opts->error_info->symbol_name = g->name;
                opts->error_info->detail =
                    "undefined versioned symbol requires a DT_NEEDED library";
            }
            rc = ELF_EXEC_ERR_UNSUPPORTED;
            break;
        }
        rc = verneed_list_add(&dyn_verneeds, lib, g->ver_name, 0u, NULL, NULL);
    }
    for (size_t i = 0; rc == ELF_EXEC_OK && i < opts->needed_library_count;
         i++) {
        int found_file = 0;
        for (size_t fi = 0; fi < dyn_verneeds.count; fi++) {
            if (strcmp(dyn_verneeds.items[fi].file,
                       opts->needed_libraries[i]) == 0) {
                found_file = 1;
                break;
            }
        }
        if (!found_file) {
            rc = verneed_list_add(&dyn_verneeds, opts->needed_libraries[i],
                                  opts->needed_libraries[i], VER_FLG_WEAK,
                                  NULL, NULL);
        }
    }
    /* Assign deterministic version indices and intern version strings in
     * .dynstr before layout. */
    uint16_t next_ver_ndx = 2u;
    for (size_t i = 0; rc == ELF_EXEC_OK && i < ctx->verdefs.count; i++) {
        if (next_ver_ndx >= 0x7fffu) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
            break;
        }
        ctx->verdefs.items[i].ndx = next_ver_ndx++;
        uint32_t tmp_off = 0u;
        rc = dynstr_add_unique(&dynstr, ctx->verdefs.items[i].name, &tmp_off);
        for (size_t pi = 0;
             rc == ELF_EXEC_OK && pi < ctx->verdefs.items[i].parent_count;
             pi++) {
            rc = dynstr_add_unique(&dynstr, ctx->verdefs.items[i].parents[pi],
                                   &tmp_off);
        }
    }
    for (size_t i = 0; rc == ELF_EXEC_OK && i < dyn_verneeds.count; i++) {
        uint32_t tmp_off = 0u;
        rc = dynstr_add_unique(&dynstr, dyn_verneeds.items[i].file, &tmp_off);
        for (size_t j = 0;
             rc == ELF_EXEC_OK && j < dyn_verneeds.items[i].aux_count; j++) {
            if (next_ver_ndx >= 0x7fffu) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                break;
            }
            dyn_verneeds.items[i].aux[j].ndx = next_ver_ndx++;
            rc = dynstr_add_unique(&dynstr, dyn_verneeds.items[i].aux[j].name,
                                   &tmp_off);
        }
    }
    size_t verdef_count = 1u + ctx->verdefs.count;
    size_t verneed_count = dyn_verneeds.count;

    size_t user_text_size =
        rc == ELF_EXEC_OK ? (size_t)ctx->group_size[GRP_TEXT] : 0u;
    size_t startup_off = 0u;
    size_t startup_len =
        arm ? (size_t)ELF_AARCH64_DYN_STARTUP_LEN
            : (is_rv ? (size_t)ELF_RISCV_DYN_STARTUP_LEN : 48u);
    size_t text_size = user_text_size;
    if (rc == ELF_EXEC_OK && is_dyn && use_startup) {
        uint64_t aligned = 0u;
        rc = align_up_u64((uint64_t)user_text_size, 16u, &aligned);
        if (rc == ELF_EXEC_OK) {
            if (aligned > (uint64_t)SIZE_MAX - startup_len) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
            } else {
                startup_off = (size_t)aligned;
                text_size = startup_off + startup_len;
            }
        }
    }
    size_t user_rodata_size =
        rc == ELF_EXEC_OK ? (size_t)ctx->group_size[GRP_RODATA] : 0u;
    size_t interp_off_in_ro = 0u;
    size_t interp_len = 0u;
    size_t rodata_size = user_rodata_size;
    if (rc == ELF_EXEC_OK && is_dyn) {
        interp_len = strlen(interp) + 1u;
        interp_off_in_ro = user_rodata_size;
        if (interp_off_in_ro > SIZE_MAX - interp_len) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
        } else {
            rodata_size = interp_off_in_ro + interp_len;
        }
    }
    size_t user_data_size =
        rc == ELF_EXEC_OK ? (size_t)ctx->group_size[GRP_DATA] : 0u;
    size_t init_array_size =
        rc == ELF_EXEC_OK ? (size_t)ctx->group_size[GRP_INIT_ARRAY] : 0u;
    size_t fini_array_size =
        rc == ELF_EXEC_OK ? (size_t)ctx->group_size[GRP_FINI_ARRAY] : 0u;
    size_t init_array_off = user_data_size;
    size_t data_size = user_data_size;
    if (rc == ELF_EXEC_OK && init_array_size > 0u) {
        uint64_t a = 0u;
        rc = align_up_u64((uint64_t)data_size, 8u, &a);
        if (rc == ELF_EXEC_OK) {
            if (a > (uint64_t)SIZE_MAX - (uint64_t)init_array_size) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
            } else {
                init_array_off = (size_t)a;
                data_size = init_array_off + init_array_size;
            }
        }
    }
    size_t fini_array_off = data_size;
    if (rc == ELF_EXEC_OK && fini_array_size > 0u) {
        uint64_t a = 0u;
        rc = align_up_u64((uint64_t)data_size, 8u, &a);
        if (rc == ELF_EXEC_OK) {
            if (a > (uint64_t)SIZE_MAX - (uint64_t)fini_array_size) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
            } else {
                fini_array_off = (size_t)a;
                data_size = fini_array_off + fini_array_size;
            }
        }
    }
    size_t tdata_size =
        rc == ELF_EXEC_OK ? (size_t)ctx->group_size[GRP_TDATA] : 0u;
    size_t tls_tbss_size =
        rc == ELF_EXEC_OK ? (size_t)ctx->tls_tbss_size : 0u;
    size_t tls_align =
        (size_t)(ctx->tls_align == 0u ? 1u : ctx->tls_align);
    int has_tls = (tdata_size > 0u || tls_tbss_size > 0u) ? 1 : 0;
    size_t bss_size =
        rc == ELF_EXEC_OK ? (size_t)ctx->group_size[GRP_BSS] : 0u;
    size_t bss_align = (size_t)(ctx->group_align[GRP_BSS] == 0u
                                    ? 16u
                                    : ctx->group_align[GRP_BSS]);
    size_t plt_size = rc == ELF_EXEC_OK ? (size_t)plt_stub_size : 0u;
    size_t got_size = rc == ELF_EXEC_OK ? (size_t)got_area_size : 0u;
    size_t got_plt_size = rc == ELF_EXEC_OK ? (size_t)plt_got_area : 0u;
    size_t dynamic_entries =
        (lazy ? (7u + (pie ? 1u : 0u) + (uses_static_tls ? 1u : 0u)) : 10u) +
        opts->needed_library_count + (have_soname ? 1u : 0u) +
        (have_rpath ? 1u : 0u) + (have_runpath ? 1u : 0u) + 3u +
        (verneed_count > 0u ? 2u : 0u) +
        (init_array_size > 0u ? 2u : 0u) +
        (fini_array_size > 0u ? 2u : 0u);
    if (dynamic_entries < 6u ||
        dynamic_entries > SIZE_MAX - 8u) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
    }
    if (rc == ELF_EXEC_OK &&
        (rel_dyn_rel > 0u || rel_dyn_sym > 0u)) {
        dynamic_entries += 3u;
        if (rel_dyn_rel > 0u) {
            dynamic_entries += 1u;
        }
    }
    if (rel_plt_jump > 0u) {
        dynamic_entries += 4u;
    }
    size_t dynsym_size = 0u;
    size_t rela_dyn_size = 0u;
    size_t rela_plt_size = 0u;
    size_t dynamic_size = 0u;
    size_t hash_size = 0u;
    size_t gnu_hash_size = 0u;
    size_t versym_size = 0u;
    size_t verdef_size = 0u;
    size_t verneed_size = 0u;
    size_t nbucket = 0u;
    if (rc == ELF_EXEC_OK) {
        if (dynsym_count > SIZE_MAX / (size_t)ELF_SYM_SIZE ||
            rel_dyn_rel > SIZE_MAX - rel_dyn_sym ||
            (rel_dyn_rel + rel_dyn_sym) >
                SIZE_MAX / (size_t)ELF_RELA_SIZE ||
            rel_plt_jump > SIZE_MAX / (size_t)ELF_RELA_SIZE ||
            dynsym_count > SIZE_MAX / 2u ||
            dynamic_entries > SIZE_MAX / 16u) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
        } else {
            dynsym_size = dynsym_count * (size_t)ELF_SYM_SIZE;
            rela_dyn_size =
                (rel_dyn_rel + rel_dyn_sym) * (size_t)ELF_RELA_SIZE;
            rela_plt_size = rel_plt_jump * (size_t)ELF_RELA_SIZE;
            versym_size = dynsym_count * 2u;
            verdef_size = 28u;
            for (size_t i = 0; i < ctx->verdefs.count; i++) {
                verdef_size +=
                    20u + (1u + ctx->verdefs.items[i].parent_count) * 8u;
            }
            verneed_size = 0u;
            for (size_t i = 0; i < dyn_verneeds.count; i++) {
                verneed_size += 16u + dyn_verneeds.items[i].aux_count * 16u;
            }
            dynamic_size = dynamic_entries * 16u;
            nbucket = 1u;
            while (nbucket < dynsym_count && nbucket < (1u << 30)) {
                nbucket <<= 1;
            }
            if (dynsym_count > (size_t)UINT32_MAX ||
                nbucket > SIZE_MAX - (size_t)UINT32_MAX - 2u) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
            } else {
                hash_size = (2u + nbucket + dynsym_count) * 4u;
                if (dynsym_count <= SIZE_MAX / 4u) {
                    /* 16-byte header, one 64-bit bloom word, one bucket,
                     * and one chain word per symbol from index 1. */
                    gnu_hash_size = 28u + (dynsym_count - 1u) * 4u;
                }
            }
        }
    }

    unsigned dyn_phnum =
        (is_dyn ? (pie ? 6u : 5u) : 4u) + (has_tls ? 1u : 0u);
    SharedLayout lay;
    memset(&lay, 0, sizeof lay);
    if (rc == ELF_EXEC_OK) {
        rc = shared_layout_compute(&lay, dyn_phnum,
                                   text_size,
                                   plt_size, rodata_size, dynsym_size,
                                   dynstr.len, hash_size, gnu_hash_size,
                                   versym_size, verdef_size, verneed_size,
                                   rela_dyn_size, rela_plt_size, data_size, got_size,
                                   got_plt_size, dynamic_size,
                                   tdata_size, tls_tbss_size, tls_align,
                                   bss_size, bss_align);
    }
    if (rc != ELF_EXEC_OK) {
        goto done;
    }
    if (is_dyn && base != 0u) {
        lay.text_vaddr += base;
        lay.plt_vaddr += base;
        lay.rodata_vaddr += base;
        lay.dynsym_vaddr += base;
        lay.dynstr_vaddr += base;
        lay.hash_vaddr += base;
        lay.gnu_hash_vaddr += base;
        lay.versym_vaddr += base;
        lay.verdef_vaddr += base;
        lay.verneed_vaddr += base;
        lay.rela_dyn_vaddr += base;
        lay.rela_plt_vaddr += base;
        lay.data_vaddr += base;
        lay.got_vaddr += base;
        lay.got_plt_vaddr += base;
        lay.dynamic_vaddr += base;
        if (has_tls) {
            lay.tls_vaddr += base;
        }
        lay.bss_vaddr += base;
    }

    uint64_t grp_vaddr[GRP_COUNT];
    grp_vaddr[GRP_TEXT] = lay.text_vaddr;
    grp_vaddr[GRP_RODATA] = lay.rodata_vaddr;
    grp_vaddr[GRP_DATA] = lay.data_vaddr;
    grp_vaddr[GRP_BSS] = lay.bss_vaddr;
    grp_vaddr[GRP_TDATA] = lay.tls_vaddr;
    grp_vaddr[GRP_TBSS] = lay.tls_vaddr;
    grp_vaddr[GRP_INIT_ARRAY] = lay.data_vaddr + (uint64_t)init_array_off;
    grp_vaddr[GRP_FINI_ARRAY] = lay.data_vaddr + (uint64_t)fini_array_off;

    uint64_t entry_vaddr = 0u;
    if (is_dyn) {
        if (entry_gi == SIZE_MAX || entry_gi >= ctx->globals.count) {
            rc = ELF_EXEC_ERR_UNDEFINED;
            goto done;
        }
        if (use_startup) {
            entry_vaddr = lay.text_vaddr + (uint64_t)startup_off;
        } else {
            const GlobalSym *eg = &ctx->globals.items[entry_gi];
            rc = add_u64(grp_vaddr[GRP_TEXT], eg->value, &entry_vaddr);
            if (rc != ELF_EXEC_OK) {
                goto done;
            }
        }
    }

    text_buf = (uint8_t *)calloc(text_size == 0u ? 1u : text_size, 1u);
    plt_buf = (uint8_t *)calloc(plt_size == 0u ? 1u : plt_size, 1u);
    ro_buf = (uint8_t *)calloc(rodata_size == 0u ? 1u : rodata_size, 1u);
    da_buf = (uint8_t *)calloc(data_size == 0u ? 1u : data_size, 1u);
    td_buf = (uint8_t *)calloc(tdata_size == 0u ? 1u : tdata_size, 1u);
    got_buf = (uint8_t *)calloc(got_size == 0u ? 1u : got_size, 1u);
    got_plt_buf = (uint8_t *)calloc(got_plt_size == 0u ? 1u : got_plt_size,
                                    1u);
    if (text_buf == NULL || plt_buf == NULL || ro_buf == NULL ||
        da_buf == NULL || td_buf == NULL || got_buf == NULL ||
        got_plt_buf == NULL) {
        rc = ELF_EXEC_ERR_NOMEM;
        goto done;
    }

    /* Copy merged section contents. */
    for (size_t oi = 0; rc == ELF_EXEC_OK && oi < ctx->obj_count; oi++) {
        const LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->section_count; si++) {
            const LinkSection *ls = &obj->sections[si];
            if (ls->group < 0 || !ls->alive || ls->data == NULL ||
                ls->size == 0u || ls->icf_folded != 0u) {
                continue;
            }
            uint8_t *dst = NULL;
            size_t dst_size = 0u;
            if (ls->group == GRP_TEXT) {
                dst = text_buf;
                dst_size = text_size;
            } else if (ls->group == GRP_RODATA) {
                dst = ro_buf;
                dst_size = rodata_size;
            } else if (ls->group == GRP_DATA) {
                dst = da_buf;
                dst_size = user_data_size;
            } else if (ls->group == GRP_INIT_ARRAY) {
                dst = da_buf + init_array_off;
                dst_size = init_array_size;
            } else if (ls->group == GRP_FINI_ARRAY) {
                dst = da_buf + fini_array_off;
                dst_size = fini_array_size;
            } else if (ls->group == GRP_TDATA) {
                dst = td_buf;
                dst_size = tdata_size;
            } else {
                continue;
            }
            if (ls->out_off > (uint64_t)dst_size ||
                ls->size > (uint64_t)dst_size - ls->out_off) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                break;
            }
            memcpy(dst + (size_t)ls->out_off, ls->data, (size_t)ls->size);
        }
    }

    if (rc == ELF_EXEC_OK && is_dyn) {
        if (interp_len > 0u) {
            if (interp_off_in_ro > rodata_size ||
                interp_len > rodata_size - interp_off_in_ro) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
            } else {
                memcpy(ro_buf + interp_off_in_ro, interp, interp_len);
            }
        }
        if (rc == ELF_EXEC_OK && use_startup) {
            if (startup_off > text_size ||
                startup_len > text_size - startup_off ||
                exit_plt_index >= plts.count ||
                entry_gi >= ctx->globals.count) {
                rc = ELF_EXEC_ERR_INVALID;
            } else {
                const GlobalSym *eg = &ctx->globals.items[entry_gi];
                uint64_t main_va = 0u;
                uint64_t exit_va = 0u;
                rc = add_u64(grp_vaddr[GRP_TEXT], eg->value, &main_va);
                if (rc == ELF_EXEC_OK) {
                    rc = add_u64(lay.plt_vaddr,
                                 plts.items[exit_plt_index].off,
                                 &exit_va);
                }
                if (rc == ELF_EXEC_OK) {
                    int fits = 1;
                    if (arm) {
                        wr_arm64_dyn_startup(
                            text_buf + startup_off,
                            grp_vaddr[GRP_TEXT] + startup_off, main_va,
                            exit_va, &fits);
                    } else if (is_rv) {
                        wr_riscv_dyn_startup(
                            text_buf + startup_off,
                            grp_vaddr[GRP_TEXT] + startup_off, main_va,
                            exit_va, &fits);
                    } else {
                        wr_dyn_startup(text_buf + startup_off,
                                       grp_vaddr[GRP_TEXT] + startup_off,
                                       main_va, exit_va, &fits);
                    }
                    if (!fits) {
                        rc = ELF_EXEC_ERR_RELOC;
                    }
                }
            }
        }
    }

    /* Fill GOT slots for GOTPCREL-family and TLS GOT references. */
    for (size_t i = 0; rc == ELF_EXEC_OK && i < gots.count; i++) {
        const GotEntry *ge = &gots.items[i];
        if (ge->off + ge->slot_size > (uint64_t)got_size) {
            rc = ELF_EXEC_ERR_RELOC;
            break;
        }
        uint8_t *slot = got_buf + (size_t)ge->off;
        uint64_t off = 0u;
        rc = add_u64(lay.got_vaddr, ge->off, &off);
        if (rc != ELF_EXEC_OK) {
            break;
        }
        if (ge->kind == GOT_KIND_TPOFF || ge->kind == GOT_KIND_TLSGD ||
            ge->kind == GOT_KIND_TLSLD || ge->kind == GOT_KIND_TLSDESC) {
            memset(slot, 0, (size_t)ge->slot_size);
            uint32_t di = 0u;
            int64_t local_addend = 0;
            if (ge->kind != GOT_KIND_TLSLD) {
                if (ge->res.is_global &&
                    ge->res.global_index < global_count &&
                    global_dynsym[ge->res.global_index] != UINT32_MAX) {
                    di = global_dynsym[ge->res.global_index];
                    local_addend = 0;
                } else if (ge->res.defined) {
                    di = 0u;
                    local_addend = (int64_t)ge->res.value;
                } else {
                    rc = ELF_EXEC_ERR_BAD_ELF;
                    break;
                }
            }
            if (ge->kind == GOT_KIND_TPOFF) {
                uint64_t info =
                    ((uint64_t)di << 32) | (uint64_t)dyn_rel_tpoff(arch);
                rc = shared_rela_push(&sym_relas, off, info, local_addend);
            } else if (ge->kind == GOT_KIND_TLSGD) {
                uint64_t info_mod =
                    ((uint64_t)di << 32) | (uint64_t)dyn_rel_dtpmod(arch);
                uint64_t info_off =
                    ((uint64_t)di << 32) | (uint64_t)dyn_rel_dtpoff(arch);
                rc = shared_rela_push(&sym_relas, off, info_mod, 0);
                if (rc == ELF_EXEC_OK) {
                    rc = shared_rela_push(&sym_relas, off + 8u, info_off,
                                          local_addend);
                }
            } else if (ge->kind == GOT_KIND_TLSLD) {
                uint64_t info_mod = (uint64_t)dyn_rel_dtpmod(arch);
                rc = shared_rela_push(&sym_relas, off, info_mod, 0);
            } else {
                uint64_t info =
                    ((uint64_t)di << 32) | (uint64_t)dyn_rel_tlsdesc(arch);
                rc = shared_rela_push(&sym_relas, off, info, local_addend);
            }
            continue;
        }
        uint64_t S = 0u;
        rc = sym_address(grp_vaddr, &ge->res, &S);
        if (rc != ELF_EXEC_OK) {
            break;
        }
        if (ge->res.defined && ge->res.kind == 1) {
            wr_u64(slot, S);
            rc = shared_rela_push(&rel_relas, off,
                                  (uint64_t)dyn_rel_relative(arch),
                                  (int64_t)S);
        } else if (ge->res.defined && ge->res.kind == 2) {
            wr_u64(slot, S);
        } else {
            wr_u64(slot, 0u);
            if (!ge->res.is_global ||
                ge->res.global_index >= global_count) {
                rc = ELF_EXEC_ERR_BAD_ELF;
                break;
            }
            uint32_t di = global_dynsym[ge->res.global_index];
            if (di == UINT32_MAX) {
                rc = ELF_EXEC_ERR_BAD_ELF;
                break;
            }
            uint64_t info =
                ((uint64_t)di << 32) |
                (uint64_t)dyn_rel_glob_dat(arch);
            rc = shared_rela_push(&sym_relas, off, info, 0);
        }
    }

    /* Lazy binding reserves GOT.PLT[0..2] for the dynamic loader:
     * [0] = .dynamic, [1] = link_map, [2] = resolver.  The loader fills
     * [1]/[2] at startup when DT_BIND_NOW is absent. */
    if (lazy && got_plt_size >= 24u) {
        wr_u64(got_plt_buf, lay.dynamic_vaddr);
        wr_u64(got_plt_buf + 8u, 0u);
        wr_u64(got_plt_buf + 16u, 0u);
    }
    /* AArch64 lazy PLT0: save slot address/x30, load link_map/resolver. */
    if (lazy && arm && plt_size >= 32u) {
        uint64_t plt0 = lay.plt_vaddr;
        if ((lay.got_plt_vaddr & 0xfffu) + 24u > 0x1000u) {
            rc = ELF_EXEC_ERR_RELOC;
        } else {
            uint64_t page = lay.got_plt_vaddr & ~UINT64_C(0xfff);
            int64_t delta = (int64_t)page - (int64_t)((plt0 + 4u) &
                                                       ~UINT64_C(0xfff));
            int64_t pages = delta / 4096;
            if (pages < -1048576 || pages > 1048575) {
                rc = ELF_EXEC_ERR_RELOC;
            } else {
                uint32_t u = (uint32_t)((uint64_t)pages & 0x1fffffu);
                uint32_t adrp = 0x90000000u | ((u & 3u) << 29) |
                                (((u >> 2) & 0x7ffffu) << 5) | 16u;
                uint32_t lo1 = (uint32_t)((lay.got_plt_vaddr + 8u) & 0xfffu);
                uint32_t lo2 = (uint32_t)((lay.got_plt_vaddr + 16u) & 0xfffu);
                uint8_t *p = plt_buf;
                wr_u32(p + 0u, 0xa9bf7bf0u); /* stp x16,x30,[sp,#-16]! */
                wr_u32(p + 4u, adrp);
                wr_u32(p + 8u, 0xf9400000u | ((lo1 >> 3) << 10) |
                               (16u << 5) | 17u);
                wr_u32(p + 12u, 0xf9400000u | ((lo2 >> 3) << 10) |
                                (16u << 5) | 16u);
                wr_u32(p + 16u, 0xd61f0220u); /* br x17 */
                wr_u32(p + 20u, 0xd503201fu);
                wr_u32(p + 24u, 0xd503201fu);
                wr_u32(p + 28u, 0xd503201fu);
            }
        }
    }
    /* Lazy PLT0: pushq GOT.PLT[1]; jmpq *GOT.PLT[2]. */
    if (lazy && arch == (int)EM_X86_64 && plt_size >= 16u) {
        uint64_t got1 = lay.got_plt_vaddr + 8u;
        uint64_t got2 = lay.got_plt_vaddr + 16u;
        uint64_t plt0 = lay.plt_vaddr;
        if (got1 < plt0 + 6u || got2 < plt0 + 12u ||
            got1 - (plt0 + 6u) > (uint64_t)INT32_MAX ||
            got2 - (plt0 + 12u) > (uint64_t)INT32_MAX) {
            rc = ELF_EXEC_ERR_RELOC;
        } else {
            uint8_t *p = plt_buf;
            p[0] = 0xffu;
            p[1] = 0x35u;
            wr_u32(p + 2u, (uint32_t)(got1 - (plt0 + 6u)));
            p[6] = 0xffu;
            p[7] = 0x25u;
            wr_u32(p + 8u, (uint32_t)(got2 - (plt0 + 12u)));
            memset(p + 12u, 0x90, 4u);
        }
    }
    size_t plt_reloc_idx = 0u;
    /* Fill PLT GOT slots, .rela.plt JUMP_SLOT entries and PLT stubs. */
    for (size_t i = 0; rc == ELF_EXEC_OK && i < plts.count; i++) {
        const PltEntry *pe = &plts.items[i];
        if (!pe->key.is_global ||
            pe->key.global_index >= global_count ||
            pe->got_index >= plt_gots.count) {
            rc = ELF_EXEC_ERR_BAD_ELF;
            break;
        }
        const GlobalSym *pg = &ctx->globals.items[pe->key.global_index];
        uint64_t slot_off = plt_gots.items[pe->got_index].off;
        if (slot_off + 8u > (uint64_t)got_plt_size) {
            rc = ELF_EXEC_ERR_RELOC;
            break;
        }
        uint64_t slot_vaddr = 0u;
        rc = add_u64(lay.got_plt_vaddr, slot_off, &slot_vaddr);
        if (rc != ELF_EXEC_OK) {
            break;
        }
        uint64_t stub_vaddr = 0u;
        rc = add_u64(lay.plt_vaddr, pe->off, &stub_vaddr);
        if (rc != ELF_EXEC_OK) {
            break;
        }
        uint8_t *slot = got_plt_buf + (size_t)slot_off;
        int interp_sym = interpose && pg->defined &&
                         ((pg->other & 3u) == 0u);
        if (pg->defined && !interp_sym) {
            uint64_t S = 0u;
            if (pg->kind == 2) {
                S = pg->value;
            } else if (pg->kind == 1 && pg->group >= 0 &&
                       pg->group < GRP_COUNT) {
                rc = add_u64(grp_vaddr[pg->group], pg->value, &S);
                if (rc != ELF_EXEC_OK) {
                    break;
                }
            } else {
                rc = ELF_EXEC_ERR_BAD_ELF;
                break;
            }
            wr_u64(slot, S);
            if (pg->kind == 1) {
                rc = shared_rela_push(&rel_relas, slot_vaddr,
                                      (uint64_t)dyn_rel_relative(arch),
                                      (int64_t)S);
                if (rc != ELF_EXEC_OK) {
                    break;
                }
            }
        } else {
            /* In lazy mode the initial GOT.PLT slot points back at the
             * entry's push instruction (stub+6) until the resolver runs. */
            wr_u64(slot, lazy ? (arm ? lay.plt_vaddr : stub_vaddr + 6u)
                              : 0u);
            uint32_t di = global_dynsym[pe->key.global_index];
            if (di == UINT32_MAX) {
                rc = ELF_EXEC_ERR_BAD_ELF;
                break;
            }
            uint64_t info =
                ((uint64_t)di << 32) |
                (uint64_t)dyn_rel_jump_slot(arch);
            rc = shared_rela_push(&plt_relas, slot_vaddr, info, 0);
            if (rc != ELF_EXEC_OK) {
                break;
            }
        }
        if (pe->off + 16u > (uint64_t)plt_size) {
            rc = ELF_EXEC_ERR_RELOC;
            break;
        }
        if (lazy && arch == (int)EM_X86_64 && (!pg->defined || interp_sym)) {
            /* pushq reloc_index; jmp PLT0 */
            uint64_t next = stub_vaddr + 16u;
            if (lay.plt_vaddr > next) {
                rc = ELF_EXEC_ERR_RELOC;
                break;
            }
            uint64_t back = next - lay.plt_vaddr;
            if (back > (uint64_t)INT32_MAX || plt_reloc_idx > UINT32_MAX) {
                rc = ELF_EXEC_ERR_RELOC;
                break;
            }
            uint32_t disp = 0u;
            rc = calc_s32(slot_vaddr, 0u, stub_vaddr + 6u, &disp);
            if (rc != ELF_EXEC_OK) {
                break;
            }
            uint8_t *p = plt_buf + (size_t)pe->off;
            p[0] = 0xffu;
            p[1] = 0x25u;
            wr_u32(p + 2u, disp);
            p[6] = 0x68u;
            wr_u32(p + 7u, (uint32_t)plt_reloc_idx);
            p[11] = 0xe9u;
            wr_u32(p + 12u, (uint32_t)(int32_t)(-(int64_t)back));
            plt_reloc_idx++;
        } else if (lazy && arch == (int)EM_X86_64 && pg->defined && !interp_sym) {
            /* Defined symbol: slot is resolved eagerly via R_RELATIVE. */
            uint32_t disp = 0u;
            rc = calc_s32(slot_vaddr, 0u, stub_vaddr + 6u, &disp);
            if (rc != ELF_EXEC_OK) {
                break;
            }
            uint8_t *p = plt_buf + (size_t)pe->off;
            p[0] = 0xffu;
            p[1] = 0x25u;
            wr_u32(p + 2u, disp);
            memset(p + 6u, 0x90, 10u);
        } else if (rc == ELF_EXEC_OK && arm) {
            if (lazy) {
                rc = arm64_build_plt_stub_lazy(plt_buf + (size_t)pe->off,
                                               stub_vaddr, slot_vaddr);
            } else {
                rc = arm64_build_plt_stub(plt_buf + (size_t)pe->off,
                                          stub_vaddr, slot_vaddr);
            }
        } else if (rc == ELF_EXEC_OK && is_rv) {
            rc = riscv_build_plt_stub(plt_buf + (size_t)pe->off,
                                      stub_vaddr, slot_vaddr);
        } else if (rc == ELF_EXEC_OK && slot_vaddr > stub_vaddr + 6u) {
            uint64_t delta = slot_vaddr - (stub_vaddr + 6u);
            if (delta > (uint64_t)INT32_MAX) {
                rc = ELF_EXEC_ERR_RELOC;
            } else {
                uint8_t *p = plt_buf + (size_t)pe->off;
                p[0] = 0xffu;
                p[1] = 0x25u;
                wr_u32(p + 2u, (uint32_t)delta);
                memset(p + 6u, 0x90, 10u);
            }
        } else if (rc == ELF_EXEC_OK) {
            uint64_t delta = (stub_vaddr + 6u) - slot_vaddr;
            if (delta > (uint64_t)INT32_MAX) {
                rc = ELF_EXEC_ERR_RELOC;
            } else {
                uint8_t *p = plt_buf + (size_t)pe->off;
                p[0] = 0xffu;
                p[1] = 0x25u;
                wr_u32(p + 2u, (uint32_t)(int32_t)(-(int64_t)delta));
                memset(p + 6u, 0x90, 10u);
            }
        }
    }

    /* Apply relocations to code/rodata/data and record dynamic relocs. */
    for (int g = 0; rc == ELF_EXEC_OK && g < GRP_COUNT; g++) {
        uint8_t *buf = NULL;
        uint64_t bufsz = 0u;
        if (g == GRP_TEXT) {
            buf = text_buf;
            bufsz = (uint64_t)text_size;
        } else if (g == GRP_RODATA) {
            buf = ro_buf;
            bufsz = (uint64_t)rodata_size;
        } else if (g == GRP_DATA) {
            buf = da_buf;
            bufsz = (uint64_t)user_data_size;
        } else if (g == GRP_INIT_ARRAY) {
            buf = da_buf + init_array_off;
            bufsz = (uint64_t)init_array_size;
        } else if (g == GRP_FINI_ARRAY) {
            buf = da_buf + fini_array_off;
            bufsz = (uint64_t)fini_array_size;
        } else {
            continue;
        }
        const RelocVec *rv = &ctx->relocs[g];
        for (size_t ri = 0; ri < rv->count && rc == ELF_EXEC_OK; ri++) {
            const LinkReloc *rel = &rv->items[ri];
            if (rel->type == 0u ||
                is_tls_noop_reloc(arch, rel->type) ||
                (is_rv && (rel->type == R_RISCV_RELAX ||
                        rel->type == R_RISCV_ALIGN))) {
                continue;
            }
            ResolvedSym res;
            rc = resolve_reloc_sym(ctx, rel->obj_index, rel->sym_index, 0,
                                   &res);
            if (rc != ELF_EXEC_OK) {
                record_reloc_error(ctx, opts, rc, rel,
                                   "cannot resolve relocation symbol");
                break;
            }
            int tls_gkind = tls_got_kind_for_reloc(arch, rel->type);
            uint64_t S = 0u;
            if (tls_gkind >= 0) {
                S = 0u;
            } else if (is_tls_le_reloc(arch, rel->type)) {
                if (!is_dyn && arch == (int)EM_X86_64 && rel->type == R_X86_64_TPOFF64) {
                    S = 0u;
                } else if (is_dyn && !res.defined &&
                           arch == (int)EM_X86_64 &&
                           rel->type == R_X86_64_TPOFF64) {
                    S = 0u;
                } else {
                    rc = calc_static_tpoff(ctx, arch, &res, &S);
                }
            } else if (is_tls_dtpoff_reloc(arch, rel->type)) {
                S = res.defined ? res.value : 0u;
            } else if (arch == (int)EM_X86_64 && rel->type == R_X86_64_DTPMOD64) {
                S = 0u;
            } else {
                rc = sym_address(grp_vaddr, &res, &S);
            }
            if (rc != ELF_EXEC_OK) {
                record_reloc_error(ctx, opts, rc, rel,
                                   "invalid relocation target address");
                break;
            }
            if (is_rv && (rel->type == R_RISCV_PCREL_LO12_I ||
                       rel->type == R_RISCV_PCREL_LO12_S)) {
                uint64_t lo_val = 0u;
                rc = riscv_pcrel_lo_target(ctx, grp_vaddr, &gots,
                                           lay.got_vaddr, 0, &res, &lo_val);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "PCREL_LO12 relocation has no matching HI20");
                    break;
                }
                S = lo_val;
            }
            uint64_t P = 0u;
            rc = add_u64(grp_vaddr[g], rel->offset, &P);
            if (rc != ELF_EXEC_OK) {
                record_reloc_error(ctx, opts, rc, rel,
                                   "relocation address arithmetic overflow");
                break;
            }
            int use_got = 0;
            uint64_t G = 0u;
            if (tls_gkind >= 0 || dyn_is_got_reloc(arch, rel->type)) {
                uint8_t gk = tls_gkind >= 0 ? (uint8_t)tls_gkind
                                            : (uint8_t)GOT_KIND_NORMAL;
                SymKey key = resolved_key_kind(&res, gk);
                size_t gi = 0u;
                if (!got_find(&gots, &key, &gi)) {
                    rc = ELF_EXEC_ERR_RELOC;
                    record_reloc_error(ctx, opts, rc, rel,
                                       "GOT slot missing for relocation");
                    break;
                }
                use_got = 1;
                rc = add_u64(lay.got_vaddr, gots.items[gi].off, &G);
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(ctx, opts, rc, rel,
                                       "GOT address arithmetic overflow");
                    break;
                }
            }
            int use_plt = 0;
            uint64_t L = 0u;
            if (dyn_is_plt_reloc(arch, rel->type)) {
                SymKey key = resolved_key(&res);
                size_t pi = 0u;
                if (plt_find(&plts, &key, &pi)) {
                    use_plt = 1;
                    rc = add_u64(lay.plt_vaddr, plts.items[pi].off, &L);
                    if (rc != ELF_EXEC_OK) {
                        record_reloc_error(
                            ctx, opts, rc, rel,
                            "PLT address arithmetic overflow");
                        break;
                    }
                }
            }
            if (arm) {
                rc = apply_reloc_arm64(buf, bufsz, rel->offset, rel->type,
                                       S, rel->addend, P, use_plt, L,
                                       use_got, G, lay.got_vaddr);
            } else if (is_rv) {
                rc = apply_reloc_riscv(buf, bufsz, rel->offset, rel->type,
                                       S, rel->addend, P, use_plt, L,
                                       use_got, G);
            } else {
                rc = apply_reloc(buf, bufsz, rel->offset, rel->type, S,
                                 rel->addend, P, use_plt, L, use_got, G);
            }
            if (rc != ELF_EXEC_OK) {
                const char *detail = "relocation value out of range";
                if (rc == ELF_EXEC_ERR_UNSUPPORTED) {
                    detail = "unsupported relocation type";
                } else if (arm) {
                    if (rel->type == R_AARCH64_JUMP26 ||
                        rel->type == R_AARCH64_CALL26) {
                        detail = "26-bit branch displacement overflow";
                    } else if (rel->type == R_AARCH64_ADR_PREL_PG_HI21 ||
                               rel->type == R_AARCH64_ADR_PREL_PG_HI21_NC ||
                               rel->type == R_AARCH64_ADR_GOT_PAGE) {
                        detail = "AArch64 page-relative displacement "
                                 "overflow";
                    }
                } else if (is_rv) {
                    if (rel->type == R_RISCV_BRANCH) {
                        detail = "RISC-V branch displacement overflow";
                    } else if (rel->type == R_RISCV_JAL ||
                               rel->type == R_RISCV_CALL ||
                               rel->type == R_RISCV_CALL_PLT ||
                               rel->type == R_RISCV_PCREL_HI20 ||
                               rel->type == R_RISCV_GOT_HI20 ||
                               rel->type == R_RISCV_32_PCREL ||
                               rel->type == R_RISCV_PLT32) {
                        detail = "RISC-V 32-bit PC-relative displacement "
                                 "overflow";
                    } else if (rel->type == R_RISCV_32) {
                        detail = "32-bit unsigned absolute value overflow";
                    } else if (rel->type == R_RISCV_HI20) {
                        detail = "RISC-V HI20 absolute address overflow";
                    } else if (rel->type == R_RISCV_PCREL_LO12_I ||
                               rel->type == R_RISCV_PCREL_LO12_S) {
                        detail = "PCREL_LO12 relocation has no matching "
                                 "HI20";
                    }
                } else if (rel->type == R_X86_64_PC32 ||
                           rel->type == R_X86_64_PLT32) {
                    detail = "32-bit PC-relative displacement overflow";
                } else if (rel->type == R_X86_64_GOTPCREL ||
                           rel->type == R_X86_64_GOTPCRELX ||
                           rel->type == R_X86_64_REX_GOTPCRELX) {
                    detail = "32-bit GOT-relative displacement overflow";
                } else if (rel->type == R_X86_64_32) {
                    detail = "32-bit unsigned absolute value overflow";
                } else if (rel->type == R_X86_64_32S) {
                    detail = "32-bit signed absolute value overflow";
                }
                record_reloc_error(ctx, opts, rc, rel, detail);
                break;
            }
            if ((arm && rel->type == R_AARCH64_ABS64) ||
                (is_rv && rel->type == R_RISCV_64) ||
                (arch == (int)EM_X86_64 && rel->type == R_X86_64_64)) {
                if (res.defined && res.kind == 1) {
                    if (!is_dyn || pie) {
                        uint64_t addend = S + (uint64_t)rel->addend;
                        rc = shared_rela_push(&rel_relas, P,
                                              (uint64_t)dyn_rel_relative(arch),
                                              (int64_t)addend);
                    }
                } else if (!res.defined) {
                    if (!res.is_global ||
                        res.global_index >= global_count) {
                        rc = ELF_EXEC_ERR_BAD_ELF;
                        break;
                    }
                    uint32_t di = global_dynsym[res.global_index];
                    if (di == UINT32_MAX) {
                        rc = ELF_EXEC_ERR_BAD_ELF;
                        break;
                    }
                    uint64_t info =
                        ((uint64_t)di << 32) |
                        (uint64_t)dyn_rel_abs64(arch);
                    rc = shared_rela_push(&sym_relas, P, info,
                                          rel->addend);
                }
                if (rc != ELF_EXEC_OK) {
                    record_reloc_error(
                        ctx, opts, rc, rel,
                        "cannot record shared runtime relocation");
                    break;
                }
            } else if (arch == (int)EM_X86_64 && rel->type == R_X86_64_DTPMOD64) {
                uint32_t di = 0u;
                if (res.is_global && res.global_index < global_count &&
                    global_dynsym[res.global_index] != UINT32_MAX) {
                    di = global_dynsym[res.global_index];
                }
                uint64_t info =
                    ((uint64_t)di << 32) | (uint64_t)R_X86_64_DTPMOD64;
                rc = shared_rela_push(&sym_relas, P, info, 0);
            } else if (arch == (int)EM_X86_64 && rel->type == R_X86_64_DTPOFF64 &&
                       !res.defined) {
                if (!res.is_global || res.global_index >= global_count ||
                    global_dynsym[res.global_index] == UINT32_MAX) {
                    rc = ELF_EXEC_ERR_BAD_ELF;
                    break;
                }
                uint32_t di = global_dynsym[res.global_index];
                uint64_t info =
                    ((uint64_t)di << 32) | (uint64_t)R_X86_64_DTPOFF64;
                rc = shared_rela_push(&sym_relas, P, info, rel->addend);
            } else if (arch == (int)EM_X86_64 && rel->type == R_X86_64_TPOFF64 &&
                       (!is_dyn || !res.defined)) {
                uint32_t di = 0u;
                int64_t add = rel->addend;
                if (res.is_global && res.global_index < global_count &&
                    global_dynsym[res.global_index] != UINT32_MAX) {
                    di = global_dynsym[res.global_index];
                } else if (res.defined) {
                    add += (int64_t)res.value;
                }
                uint64_t info =
                    ((uint64_t)di << 32) | (uint64_t)R_X86_64_TPOFF64;
                rc = shared_rela_push(&sym_relas, P, info, add);
            }
        }
    }

    if (rc == ELF_EXEC_OK &&
        (rel_relas.count != rel_dyn_rel ||
         sym_relas.count != rel_dyn_sym ||
         plt_relas.count != rel_plt_jump)) {
        rc = ELF_EXEC_ERR_INVALID;
    }
    if (rc != ELF_EXEC_OK) {
        goto done;
    }

    /* Build .rela.dyn (RELATIVE entries first for DT_RELACOUNT) and
     * .rela.plt. */
    for (size_t i = 0; rc == ELF_EXEC_OK && i < rel_relas.count; i++) {
        rc = buf_u64(&rela_dyn, rel_relas.items[i].offset);
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&rela_dyn, rel_relas.items[i].info);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&rela_dyn,
                         (uint64_t)rel_relas.items[i].addend);
        }
    }
    for (size_t i = 0; rc == ELF_EXEC_OK && i < sym_relas.count; i++) {
        rc = buf_u64(&rela_dyn, sym_relas.items[i].offset);
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&rela_dyn, sym_relas.items[i].info);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&rela_dyn,
                         (uint64_t)sym_relas.items[i].addend);
        }
    }
    for (size_t i = 0; rc == ELF_EXEC_OK && i < plt_relas.count; i++) {
        rc = buf_u64(&rela_plt, plt_relas.items[i].offset);
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&rela_plt, plt_relas.items[i].info);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&rela_plt,
                         (uint64_t)plt_relas.items[i].addend);
        }
    }
    if (rc == ELF_EXEC_OK &&
        (rela_dyn.len != rela_dyn_size ||
         rela_plt.len != rela_plt_size)) {
        rc = ELF_EXEC_ERR_INVALID;
    }

    /* Section indices (fixed allocated layout plus optional sections). */
    uint32_t sh_text = 1u;
    uint32_t sh_plt = 2u;
    uint32_t sh_rodata = 3u;
    uint32_t sh_dynsym = 4u;
    uint32_t sh_dynstr = 5u;
    uint32_t sh_hash = 6u;
    uint32_t sh_gnu_hash = 7u;
    uint32_t sh_rela_dyn = 8u;
    uint32_t sh_rela_plt = 9u;
    uint32_t sh_data = 10u;
    uint32_t sh_got = 11u;
    uint32_t sh_got_plt = 12u;
    uint32_t sh_dynamic = 13u;
    uint32_t sh_bss = 14u;
    uint32_t sh_versym = 15u;
    uint32_t sh_verdef = 16u;
    uint32_t sh_verneed = 17u;
    uint32_t sh_tdata = 0u;
    uint32_t sh_tbss = 0u;
    uint32_t sh_init_array = 0u;
    uint32_t sh_fini_array = 0u;
    uint32_t sh_interp = 0u;
    uint32_t sh_symtab = 0u, sh_strtab = 0u, sh_debug = 0u;
    uint32_t sh_dbg[DBG_COUNT];
    uint64_t dyn_dbg_off[DBG_COUNT];
    memset(sh_dbg, 0, sizeof sh_dbg);
    memset(dyn_dbg_off, 0, sizeof dyn_dbg_off);
    uint32_t nsh = 18u;
    if (tdata_size > 0u) {
        sh_tdata = nsh++;
    }
    if (tls_tbss_size > 0u) {
        sh_tbss = nsh++;
    }
    if (init_array_size > 0u) {
        sh_init_array = nsh++;
    }
    if (fini_array_size > 0u) {
        sh_fini_array = nsh++;
    }
    if (is_dyn) {
        sh_interp = nsh++;
    }
    int want_symbols = (opts->options & ELF_EXEC_OPT_SYMBOL_TABLE) != 0u;
    int want_debug = (opts->options & ELF_EXEC_OPT_DEBUG_LINE) != 0u;
    if (rc == ELF_EXEC_OK) {
        rc = build_merged_debug_sections(ctx, opts, grp_vaddr, arch,
                                         dyn_dbg_bufs, dyn_dbg_lens);
    }
    if (rc == ELF_EXEC_OK && dyn_dbg_bufs[DBG_EH_FRAME] != NULL &&
        dyn_dbg_lens[DBG_EH_FRAME] > 0u) {
        uint8_t *hdr_buf = NULL;
        size_t hdr_len = 0u;
        if (dwarf_eh_frame_hdr_build == NULL ||
            dwarf_eh_frame_hdr_build(dyn_dbg_bufs[DBG_EH_FRAME],
                                     dyn_dbg_lens[DBG_EH_FRAME],
                                     0u, 0u, &hdr_buf, &hdr_len) != 0 ||
            hdr_buf == NULL || hdr_len == 0u) {
            free(hdr_buf);
            if (opts->error_info != NULL) {
                opts->error_info->code = ELF_EXEC_ERR_INVALID;
                opts->error_info->detail =
                    "failed to build .eh_frame_hdr for linked output";
            }
            rc = ELF_EXEC_ERR_INVALID;
        } else {
            dyn_dbg_bufs[DBG_EH_FRAME_HDR] = hdr_buf;
            dyn_dbg_lens[DBG_EH_FRAME_HDR] = hdr_len;
        }
    }
    if (want_symbols) {
        sh_symtab = nsh++;
        sh_strtab = nsh++;
    }
    if (want_debug) {
        sh_debug = nsh++;
    }
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        if (dg == DBG_LINE && want_debug) {
            continue;
        }
        if (dyn_dbg_bufs[dg] != NULL && dyn_dbg_lens[dg] > 0u) {
            sh_dbg[dg] = nsh++;
        }
    }
    uint32_t sh_shstr = nsh++;

    uint32_t grp_sec[GRP_COUNT];
    grp_sec[GRP_TEXT] = sh_text;
    grp_sec[GRP_RODATA] = sh_rodata;
    grp_sec[GRP_DATA] = sh_data;
    grp_sec[GRP_BSS] = sh_bss;
    grp_sec[GRP_TDATA] = sh_tdata != 0u ? sh_tdata : sh_data;
    grp_sec[GRP_TBSS] = sh_tbss != 0u ? sh_tbss : (sh_tdata != 0u ? sh_tdata : sh_bss);
    grp_sec[GRP_INIT_ARRAY] = sh_init_array != 0u ? sh_init_array : sh_data;
    grp_sec[GRP_FINI_ARRAY] = sh_fini_array != 0u ? sh_fini_array : sh_data;

    /* Fix up defined dynsym values now that section indices and vaddrs are
     * known: rebuild .dynsym in place using the same order/layout. */
    if (rc == ELF_EXEC_OK) {
        dynsym.len = 0u;
        rc = buf_zeros(&dynsym, (size_t)ELF_SYM_SIZE);
    }
    for (size_t i = 1u; rc == ELF_EXEC_OK && i <= ndyn; i++) {
        size_t gi = dyn_global[i];
        const GlobalSym *g = &ctx->globals.items[gi];
        uint8_t bind = STB_GLOBAL;
        uint8_t type = STT_NOTYPE;
        uint8_t other = g->other;
        uint16_t shndx = SHN_UNDEF;
        uint64_t value = 0u;
        uint64_t size = 0u;
        if (g->defined) {
            bind = g->def_bind == STB_WEAK ? STB_WEAK : STB_GLOBAL;
            type = (g->type <= STT_SECTION || g->type == STT_TLS) ? g->type
                                                                  : STT_NOTYPE;
            size = g->size;
            if (g->kind == 2) {
                shndx = SHN_ABS;
                value = g->value;
            } else {
                if (g->group < 0 || g->group >= GRP_COUNT) {
                    rc = ELF_EXEC_ERR_BAD_ELF;
                    break;
                }
                shndx = (uint16_t)grp_sec[g->group];
                if (g->group == GRP_TDATA || g->group == GRP_TBSS) {
                    value = g->value;
                } else {
                    uint64_t addr = 0u;
                    rc = add_u64(grp_vaddr[g->group], g->value, &addr);
                    if (rc != ELF_EXEC_OK) {
                        break;
                    }
                    value = addr;
                }
            }
        } else {
            bind = g->bind == STB_WEAK ? STB_WEAK : STB_GLOBAL;
            type = (g->type <= STT_SECTION || g->type == STT_TLS) ? g->type
                                                                  : STT_NOTYPE;
        }
        uint8_t info = (uint8_t)(((unsigned)bind << 4) | ((unsigned)type & 0x0fu));
        rc = buf_u32(&dynsym, dyn_name_off[i]);
        if (rc == ELF_EXEC_OK) {
            rc = buf_u8(&dynsym, info);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u8(&dynsym, other);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u16(&dynsym, shndx);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynsym, value);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynsym, size);
        }
    }
    if (rc == ELF_EXEC_OK && dynsym.len != dynsym_size) {
        rc = ELF_EXEC_ERR_INVALID;
    }

    /* Build SysV .hash table. */
    if (rc == ELF_EXEC_OK) {
        dyn_bucket = (uint32_t *)calloc(nbucket == 0u ? 1u : nbucket,
                                        sizeof *dyn_bucket);
        dyn_chain = (uint32_t *)calloc(dynsym_count == 0u ? 1u
                                                          : dynsym_count,
                                       sizeof *dyn_chain);
        if (dyn_bucket == NULL || dyn_chain == NULL) {
            rc = ELF_EXEC_ERR_NOMEM;
        } else {
            for (size_t i = 1u; i < dynsym_count; i++) {
                const char *nm =
                    ctx->globals.items[dyn_global[i]].name;
                size_t blen = 0u;
                const char *vtmp = NULL;
                int idtmp = 0;
                (void)split_sym_version(nm, &blen, &vtmp, &idtmp);
                uint32_t h = shared_elf_hash_n(nm, blen);
                size_t b = (size_t)(h % (uint32_t)nbucket);
                dyn_chain[i] = dyn_bucket[b];
                dyn_bucket[b] = (uint32_t)i;
            }
            rc = buf_u32(&hash, (uint32_t)nbucket);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u32(&hash, (uint32_t)dynsym_count);
            }
            for (size_t i = 0; rc == ELF_EXEC_OK && i < nbucket; i++) {
                rc = buf_u32(&hash, dyn_bucket[i]);
            }
            for (size_t i = 0; rc == ELF_EXEC_OK && i < dynsym_count;
                 i++) {
                rc = buf_u32(&hash, dyn_chain[i]);
            }
        }
    }
    if (rc == ELF_EXEC_OK && hash.len != hash_size) {
        rc = ELF_EXEC_ERR_INVALID;
    }

    /* Build GNU .gnu.hash table (single bucket preserves the existing dynsym
     * order while giving loaders a valid DT_GNU_HASH lookup structure). */
    if (rc == ELF_EXEC_OK) {
        uint32_t *gh_hashes = (uint32_t *)calloc(
            dynsym_count == 0u ? 1u : dynsym_count, sizeof *gh_hashes);
        if (gh_hashes == NULL) {
            rc = ELF_EXEC_ERR_NOMEM;
        } else {
            uint64_t bloom = 0u;
            for (size_t i = 1u; i < dynsym_count; i++) {
                const char *nm = ctx->globals.items[dyn_global[i]].name;
                size_t blen = 0u;
                const char *vtmp = NULL;
                int idtmp = 0;
                (void)split_sym_version(nm, &blen, &vtmp, &idtmp);
                uint32_t h = 5381u;
                const unsigned char *np = (const unsigned char *)nm;
                for (size_t ci = 0; ci < blen; ci++) {
                    h = h * 33u + (uint32_t)np[ci];
                }
                gh_hashes[i] = h;
                bloom |= (uint64_t)1u << (h % 64u);
                bloom |= (uint64_t)1u << ((h >> 6u) % 64u);
            }
            rc = buf_u32(&gnu_hash, 1u);          /* nbuckets */
            if (rc == ELF_EXEC_OK) {
                rc = buf_u32(&gnu_hash, dynsym_count > 1u ? 1u : 0u);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u32(&gnu_hash, 1u);      /* bloom_size */
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u32(&gnu_hash, 6u);      /* bloom_shift */
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&gnu_hash, bloom);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u32(&gnu_hash, dynsym_count > 1u ? 1u : 0u);
            }
            for (size_t i = 1u; rc == ELF_EXEC_OK && i < dynsym_count;
                 i++) {
                uint32_t v = gh_hashes[i];
                if (i + 1u < dynsym_count) {
                    v &= ~1u; /* more entries follow in this bucket */
                } else {
                    v |= 1u;  /* last entry in bucket */
                }
                rc = buf_u32(&gnu_hash, v);
            }
            free(gh_hashes);
        }
    }
    if (rc == ELF_EXEC_OK && gnu_hash.len != gnu_hash_size) {
        rc = ELF_EXEC_ERR_INVALID;
    }

    /* Build symbol-version tables: emit merged .gnu.version_d (base + all
     * defined named versions + parents), merged .gnu.version_r (named version
     * bindings + weak entries for unversioned DT_NEEDED), and per-symbol
     * .gnu.version indices (including VERSYM_HIDDEN for non-default @VER). */
    if (rc == ELF_EXEC_OK) {
        for (size_t i = 0u; i < dynsym_count && rc == ELF_EXEC_OK; i++) {
            uint16_t v = 0u;
            if (i > 0u) {
                const GlobalSym *g = &ctx->globals.items[dyn_global[i]];
                v = 1u;
                if (g->has_ver_name && g->ver_name != NULL) {
                    if (g->defined) {
                        uint16_t ndx =
                            verdef_find_ndx(&ctx->verdefs, g->ver_name);
                        if (ndx >= 2u) {
                            v = (uint16_t)(ndx |
                                           (g->ver_hidden ? VERSYM_HIDDEN : 0u));
                        }
                    } else {
                        uint16_t ndx = verneed_find_ndx(
                            &dyn_verneeds, g->ver_file, g->ver_name);
                        if (ndx == 0u) {
                            ndx = verneed_find_ndx(&dyn_verneeds, NULL,
                                                   g->ver_name);
                        }
                        if (ndx >= 2u) {
                            v = ndx;
                        }
                    }
                }
            }
            rc = buf_u16(&versym, v);
        }
        if (rc == ELF_EXEC_OK && versym.len != versym_size) {
            rc = ELF_EXEC_ERR_INVALID;
        }
    }
    if (rc == ELF_EXEC_OK) {
        /* Base version definition (ndx 1, VER_FLG_BASE). */
        rc = buf_u16(&verdef, 1u); /* vd_version */
        if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef, VER_FLG_BASE);
        if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef, 1u); /* vd_ndx */
        if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef, 1u); /* vd_cnt */
        if (rc == ELF_EXEC_OK)
            rc = buf_u32(&verdef, shared_elf_hash(verdef_base));
        if (rc == ELF_EXEC_OK) rc = buf_u32(&verdef, 20u); /* vd_aux */
        if (rc == ELF_EXEC_OK)
            rc = buf_u32(&verdef, ctx->verdefs.count > 0u ? 28u : 0u);
        if (rc == ELF_EXEC_OK) rc = buf_u32(&verdef, verdef_name_off);
        if (rc == ELF_EXEC_OK) rc = buf_u32(&verdef, 0u); /* vda_next */
        for (size_t i = 0; i < ctx->verdefs.count && rc == ELF_EXEC_OK; i++) {
            const VerDefRec *vr = &ctx->verdefs.items[i];
            uint16_t cnt = (uint16_t)(1u + vr->parent_count);
            uint32_t entry_bytes = 20u + (uint32_t)cnt * 8u;
            uint32_t vnoff = 0u;
            rc = dynstr_add_unique(&dynstr, vr->name, &vnoff);
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef, 1u);
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef, vr->flags);
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef, vr->ndx);
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef, cnt);
            if (rc == ELF_EXEC_OK)
                rc = buf_u32(&verdef, shared_elf_hash(vr->name));
            if (rc == ELF_EXEC_OK) rc = buf_u32(&verdef, 20u);
            if (rc == ELF_EXEC_OK)
                rc = buf_u32(&verdef, i + 1u < ctx->verdefs.count
                                          ? entry_bytes
                                          : 0u);
            if (rc == ELF_EXEC_OK) rc = buf_u32(&verdef, vnoff);
            if (rc == ELF_EXEC_OK)
                rc = buf_u32(&verdef, vr->parent_count > 0u ? 8u : 0u);
            for (size_t pi = 0;
                 rc == ELF_EXEC_OK && pi < vr->parent_count; pi++) {
                uint32_t poff = 0u;
                rc = dynstr_add_unique(&dynstr, vr->parents[pi], &poff);
                if (rc == ELF_EXEC_OK) rc = buf_u32(&verdef, poff);
                if (rc == ELF_EXEC_OK)
                    rc = buf_u32(&verdef,
                                 pi + 1u < vr->parent_count ? 8u : 0u);
            }
        }
        if (rc == ELF_EXEC_OK && verdef.len != verdef_size) {
            rc = ELF_EXEC_ERR_INVALID;
        }
    }
    if (rc == ELF_EXEC_OK && verneed_count > 0u) {
        for (size_t i = 0; i < verneed_count && rc == ELF_EXEC_OK; i++) {
            const VerNeedFileRec *fr = &dyn_verneeds.items[i];
            uint32_t foff = 0u;
            rc = dynstr_add_unique(&dynstr, fr->file, &foff);
            uint32_t entry_bytes = 16u + (uint32_t)fr->aux_count * 16u;
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verneed, 1u);
            if (rc == ELF_EXEC_OK)
                rc = buf_u16(&verneed, (uint16_t)fr->aux_count);
            if (rc == ELF_EXEC_OK) rc = buf_u32(&verneed, foff);
            if (rc == ELF_EXEC_OK) rc = buf_u32(&verneed, 16u);
            if (rc == ELF_EXEC_OK)
                rc = buf_u32(&verneed,
                             i + 1u < verneed_count ? entry_bytes : 0u);
            for (size_t j = 0; rc == ELF_EXEC_OK && j < fr->aux_count; j++) {
                uint32_t aoff = 0u;
                rc = dynstr_add_unique(&dynstr, fr->aux[j].name, &aoff);
                if (rc == ELF_EXEC_OK)
                    rc = buf_u32(&verneed, shared_elf_hash(fr->aux[j].name));
                if (rc == ELF_EXEC_OK)
                    rc = buf_u16(&verneed, fr->aux[j].flags);
                if (rc == ELF_EXEC_OK)
                    rc = buf_u16(&verneed, fr->aux[j].ndx);
                if (rc == ELF_EXEC_OK) rc = buf_u32(&verneed, aoff);
                if (rc == ELF_EXEC_OK)
                    rc = buf_u32(&verneed,
                                 j + 1u < fr->aux_count ? 16u : 0u);
            }
        }
        if (rc == ELF_EXEC_OK && verneed.len != verneed_size) {
            rc = ELF_EXEC_ERR_INVALID;
        }
    }

    /* Build .dynamic. */
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&dynbuf, DT_HASH);
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, lay.hash_vaddr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, DT_GNU_HASH);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, lay.gnu_hash_vaddr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, DT_STRTAB);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, lay.dynstr_vaddr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, DT_SYMTAB);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, lay.dynsym_vaddr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, DT_STRSZ);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, (uint64_t)dynstr.len);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, DT_SYMENT);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, (uint64_t)ELF_SYM_SIZE);
        }
        for (size_t i = 0; rc == ELF_EXEC_OK &&
                           i < opts->needed_library_count; i++) {
            rc = buf_u64(&dynbuf, DT_NEEDED);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, (uint64_t)needed_off[i]);
            }
        }
        if (rc == ELF_EXEC_OK && have_soname) {
            rc = buf_u64(&dynbuf, DT_SONAME);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, (uint64_t)soname_off);
            }
        }
        if (rc == ELF_EXEC_OK && have_rpath) {
            rc = buf_u64(&dynbuf, DT_RPATH);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, (uint64_t)rpath_off);
            }
        }
        if (rc == ELF_EXEC_OK && have_runpath) {
            rc = buf_u64(&dynbuf, DT_RUNPATH);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, (uint64_t)runpath_off);
            }
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, DT_VERSYM);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, lay.versym_vaddr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, DT_VERDEF);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, lay.verdef_vaddr);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, DT_VERDEFNUM);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, (uint64_t)verdef_count);
        }
        if (rc == ELF_EXEC_OK && verneed_count > 0u) {
            rc = buf_u64(&dynbuf, DT_VERNEED);
            if (rc == ELF_EXEC_OK) rc = buf_u64(&dynbuf, lay.verneed_vaddr);
            if (rc == ELF_EXEC_OK) rc = buf_u64(&dynbuf, DT_VERNEEDNUM);
            if (rc == ELF_EXEC_OK)
                rc = buf_u64(&dynbuf, (uint64_t)verneed_count);
        }
        if (rc == ELF_EXEC_OK && (rel_dyn_rel > 0u || rel_dyn_sym > 0u)) {
            rc = buf_u64(&dynbuf, DT_RELA);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, lay.rela_dyn_vaddr);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, DT_RELASZ);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, (uint64_t)rela_dyn_size);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, DT_RELAENT);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, (uint64_t)ELF_RELA_SIZE);
            }
            if (rc == ELF_EXEC_OK && rel_dyn_rel > 0u) {
                rc = buf_u64(&dynbuf, DT_RELACOUNT);
                if (rc == ELF_EXEC_OK) {
                    rc = buf_u64(&dynbuf, (uint64_t)rel_dyn_rel);
                }
            }
        }
        if (rc == ELF_EXEC_OK && rel_plt_jump > 0u) {
            rc = buf_u64(&dynbuf, DT_PLTGOT);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, lay.got_plt_vaddr);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, DT_PLTRELSZ);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, (uint64_t)rela_plt_size);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, DT_PLTREL);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, 7u); /* DT_RELA */
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, DT_JMPREL);
            }
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, lay.rela_plt_vaddr);
            }
        }
        if (rc == ELF_EXEC_OK && init_array_size > 0u) {
            rc = buf_u64(&dynbuf, DT_INIT_ARRAY);
            if (rc == ELF_EXEC_OK)
                rc = buf_u64(&dynbuf, lay.data_vaddr + (uint64_t)init_array_off);
            if (rc == ELF_EXEC_OK) rc = buf_u64(&dynbuf, DT_INIT_ARRAYSZ);
            if (rc == ELF_EXEC_OK)
                rc = buf_u64(&dynbuf, (uint64_t)init_array_size);
        }
        if (rc == ELF_EXEC_OK && fini_array_size > 0u) {
            rc = buf_u64(&dynbuf, DT_FINI_ARRAY);
            if (rc == ELF_EXEC_OK)
                rc = buf_u64(&dynbuf, lay.data_vaddr + (uint64_t)fini_array_off);
            if (rc == ELF_EXEC_OK) rc = buf_u64(&dynbuf, DT_FINI_ARRAYSZ);
            if (rc == ELF_EXEC_OK)
                rc = buf_u64(&dynbuf, (uint64_t)fini_array_size);
        }
        if (rc == ELF_EXEC_OK && !lazy) {
            rc = buf_u64(&dynbuf, DT_BIND_NOW);
        }
        if (rc == ELF_EXEC_OK && !lazy) {
            rc = buf_u64(&dynbuf, 0u);
        }
        if (rc == ELF_EXEC_OK && !lazy) {
            rc = buf_u64(&dynbuf, DT_FLAGS);
        }
        if (rc == ELF_EXEC_OK && !lazy) {
            rc = buf_u64(&dynbuf,
                         uses_static_tls ? (DF_BIND_NOW | DF_STATIC_TLS)
                                         : DF_BIND_NOW);
        }
        if (rc == ELF_EXEC_OK && !lazy) {
            rc = buf_u64(&dynbuf, DT_FLAGS_1);
        }
        if (rc == ELF_EXEC_OK && !lazy) {
            rc = buf_u64(&dynbuf, pie ? (DF_1_NOW | DF_1_PIE) : DF_1_NOW);
        }
        if (rc == ELF_EXEC_OK && lazy && uses_static_tls) {
            rc = buf_u64(&dynbuf, DT_FLAGS);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, DF_STATIC_TLS);
            }
        }
        if (rc == ELF_EXEC_OK && lazy && pie) {
            /* Lazy dynamic PIE: still mark the image as a PIE. */
            rc = buf_u64(&dynbuf, DT_FLAGS_1);
            if (rc == ELF_EXEC_OK) {
                rc = buf_u64(&dynbuf, DF_1_PIE);
            }
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, DT_NULL);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&dynbuf, 0u);
        }
        if (rc == ELF_EXEC_OK && dynbuf.len != dynamic_size) {
            rc = ELF_EXEC_ERR_INVALID;
        }
    }

    /* Optional .symtab/.strtab and .debug_line. */
    uint32_t first_global = 1u;
    if (rc == ELF_EXEC_OK && want_symbols) {
        rc = shared_build_symtab(ctx, grp_sec, grp_vaddr, &symtab,
                                 &strtab, &first_global);
    }
    if (rc == ELF_EXEC_OK && want_debug) {
        ElfExecImage dimg;
        memset(&dimg, 0, sizeof dimg);
        dimg.debug_file = opts->debug_file;
        dimg.lines = opts->lines;
        dimg.line_count = opts->line_count;
        ExecLayout dlay;
        memset(&dlay, 0, sizeof dlay);
        dlay.text_vaddr = lay.text_vaddr;
        rc = build_debug_line(&dimg, &dlay, &debug);
    }
    if (rc != ELF_EXEC_OK) {
        goto done;
    }

    /* Section headers and names. */
    Shdr sh[40];
    memset(sh, 0, sizeof sh);
    if (nsh > sizeof sh / sizeof sh[0]) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto done;
    }
    rc = buf_u8(&shstr, 0u);
    for (uint32_t idx = 1u; rc == ELF_EXEC_OK && idx < nsh; idx++) {
        const char *nm = "";
        if (idx == sh_text) {
            nm = ".text";
        } else if (idx == sh_plt) {
            nm = ".plt";
        } else if (idx == sh_rodata) {
            nm = ".rodata";
        } else if (idx == sh_dynsym) {
            nm = ".dynsym";
        } else if (idx == sh_dynstr) {
            nm = ".dynstr";
        } else if (idx == sh_hash) {
            nm = ".hash";
        } else if (idx == sh_gnu_hash) {
            nm = ".gnu.hash";
        } else if (idx == sh_rela_dyn) {
            nm = ".rela.dyn";
        } else if (idx == sh_rela_plt) {
            nm = ".rela.plt";
        } else if (idx == sh_data) {
            nm = ".data";
        } else if (idx == sh_got) {
            nm = ".got";
        } else if (idx == sh_got_plt) {
            nm = ".got.plt";
        } else if (idx == sh_dynamic) {
            nm = ".dynamic";
        } else if (idx == sh_bss) {
            nm = ".bss";
        } else if (idx == sh_versym) {
            nm = ".gnu.version";
        } else if (idx == sh_verdef) {
            nm = ".gnu.version_d";
        } else if (sh_verneed != 0u && idx == sh_verneed) {
            nm = ".gnu.version_r";
        } else if (sh_tdata != 0u && idx == sh_tdata) {
            nm = ".tdata";
        } else if (sh_tbss != 0u && idx == sh_tbss) {
            nm = ".tbss";
        } else if (sh_init_array != 0u && idx == sh_init_array) {
            nm = ".init_array";
        } else if (sh_fini_array != 0u && idx == sh_fini_array) {
            nm = ".fini_array";
        } else if (idx == sh_interp) {
            nm = ".interp";
        } else if (idx == sh_symtab) {
            nm = ".symtab";
        } else if (idx == sh_strtab) {
            nm = ".strtab";
        } else if (idx == sh_debug) {
            nm = ".debug_line";
        } else if (idx == sh_shstr) {
            nm = ".shstrtab";
        } else {
            for (int dg = 0; dg < DBG_COUNT; dg++) {
                if (sh_dbg[dg] != 0u && idx == sh_dbg[dg]) {
                    nm = dbg_section_name(dg);
                    break;
                }
            }
        }
        rc = shstr_add(&shstr, nm, &sh[idx].name);
    }
    if (rc != ELF_EXEC_OK) {
        goto done;
    }

    sh[sh_text].type = SHT_PROGBITS;
    sh[sh_text].flags = SHF_ALLOC | SHF_EXECINSTR;
    sh[sh_text].addr = lay.text_vaddr;
    sh[sh_text].offset = lay.text_off;
    sh[sh_text].size = (uint64_t)text_size;
    sh[sh_text].addralign = 16u;

    sh[sh_plt].type = SHT_PROGBITS;
    sh[sh_plt].flags = SHF_ALLOC | SHF_EXECINSTR;
    sh[sh_plt].addr = lay.plt_vaddr;
    sh[sh_plt].offset = lay.plt_off;
    sh[sh_plt].size = (uint64_t)plt_size;
    sh[sh_plt].addralign = 16u;

    sh[sh_rodata].type = SHT_PROGBITS;
    sh[sh_rodata].flags = SHF_ALLOC;
    sh[sh_rodata].addr = lay.rodata_vaddr;
    sh[sh_rodata].offset = lay.rodata_off;
    sh[sh_rodata].size = (uint64_t)rodata_size;
    sh[sh_rodata].addralign = 8u;

    sh[sh_dynsym].type = SHT_DYNSYM;
    sh[sh_dynsym].flags = SHF_ALLOC;
    sh[sh_dynsym].addr = lay.dynsym_vaddr;
    sh[sh_dynsym].offset = lay.dynsym_off;
    sh[sh_dynsym].size = (uint64_t)dynsym_size;
    sh[sh_dynsym].link = sh_dynstr;
    sh[sh_dynsym].info = 1u;
    sh[sh_dynsym].addralign = 8u;
    sh[sh_dynsym].entsize = ELF_SYM_SIZE;

    sh[sh_dynstr].type = SHT_STRTAB;
    sh[sh_dynstr].flags = SHF_ALLOC;
    sh[sh_dynstr].addr = lay.dynstr_vaddr;
    sh[sh_dynstr].offset = lay.dynstr_off;
    sh[sh_dynstr].size = (uint64_t)dynstr.len;
    sh[sh_dynstr].addralign = 1u;

    sh[sh_hash].type = SHT_HASH;
    sh[sh_hash].flags = SHF_ALLOC;
    sh[sh_hash].addr = lay.hash_vaddr;
    sh[sh_hash].offset = lay.hash_off;
    sh[sh_hash].size = (uint64_t)hash_size;
    sh[sh_hash].link = sh_dynsym;
    sh[sh_hash].info = 0u;
    sh[sh_hash].addralign = 4u;
    sh[sh_hash].entsize = 4u;

    sh[sh_gnu_hash].type = SHT_GNU_HASH;
    sh[sh_gnu_hash].flags = SHF_ALLOC;
    sh[sh_gnu_hash].addr = lay.gnu_hash_vaddr;
    sh[sh_gnu_hash].offset = lay.gnu_hash_off;
    sh[sh_gnu_hash].size = (uint64_t)gnu_hash_size;
    sh[sh_gnu_hash].link = sh_dynsym;
    sh[sh_gnu_hash].info = 0u;
    sh[sh_gnu_hash].addralign = 8u;
    sh[sh_gnu_hash].entsize = 0u;

    sh[sh_rela_dyn].type = SHT_RELA;
    sh[sh_rela_dyn].flags = SHF_ALLOC;
    sh[sh_rela_dyn].addr = lay.rela_dyn_vaddr;
    sh[sh_rela_dyn].offset = lay.rela_dyn_off;
    sh[sh_rela_dyn].size = (uint64_t)rela_dyn_size;
    sh[sh_rela_dyn].link = sh_dynsym;
    sh[sh_rela_dyn].info = 0u;
    sh[sh_rela_dyn].addralign = 8u;
    sh[sh_rela_dyn].entsize = ELF_RELA_SIZE;

    sh[sh_rela_plt].type = SHT_RELA;
    sh[sh_rela_plt].flags = SHF_ALLOC;
    sh[sh_rela_plt].addr = lay.rela_plt_vaddr;
    sh[sh_rela_plt].offset = lay.rela_plt_off;
    sh[sh_rela_plt].size = (uint64_t)rela_plt_size;
    sh[sh_rela_plt].link = sh_dynsym;
    sh[sh_rela_plt].info = sh_got_plt;
    sh[sh_rela_plt].addralign = 8u;
    sh[sh_rela_plt].entsize = ELF_RELA_SIZE;

    sh[sh_data].type = SHT_PROGBITS;
    sh[sh_data].flags = SHF_ALLOC | SHF_WRITE;
    sh[sh_data].addr = lay.data_vaddr;
    sh[sh_data].offset = lay.data_off;
    sh[sh_data].size = (uint64_t)user_data_size;
    sh[sh_data].addralign = 8u;

    sh[sh_got].type = SHT_PROGBITS;
    sh[sh_got].flags = SHF_ALLOC | SHF_WRITE;
    sh[sh_got].addr = lay.got_vaddr;
    sh[sh_got].offset = lay.got_off;
    sh[sh_got].size = (uint64_t)got_size;
    sh[sh_got].addralign = 8u;

    sh[sh_got_plt].type = SHT_PROGBITS;
    sh[sh_got_plt].flags = SHF_ALLOC | SHF_WRITE;
    sh[sh_got_plt].addr = lay.got_plt_vaddr;
    sh[sh_got_plt].offset = lay.got_plt_off;
    sh[sh_got_plt].size = (uint64_t)got_plt_size;
    sh[sh_got_plt].addralign = 8u;

    sh[sh_dynamic].type = SHT_DYNAMIC;
    sh[sh_dynamic].flags = SHF_ALLOC | SHF_WRITE;
    sh[sh_dynamic].addr = lay.dynamic_vaddr;
    sh[sh_dynamic].offset = lay.dynamic_off;
    sh[sh_dynamic].size = (uint64_t)dynamic_size;
    sh[sh_dynamic].link = sh_dynstr;
    sh[sh_dynamic].info = 0u;
    sh[sh_dynamic].addralign = 8u;
    sh[sh_dynamic].entsize = 16u;

    sh[sh_bss].type = SHT_NOBITS;
    sh[sh_bss].flags = SHF_ALLOC | SHF_WRITE;
    sh[sh_bss].addr = lay.bss_vaddr;
    sh[sh_bss].offset = lay.bss_off;
    sh[sh_bss].size = (uint64_t)bss_size;
    sh[sh_bss].addralign = lay.bss_align;

    sh[sh_versym].type = SHT_GNU_VERSYM;
    sh[sh_versym].flags = SHF_ALLOC;
    sh[sh_versym].addr = lay.versym_vaddr;
    sh[sh_versym].offset = lay.versym_off;
    sh[sh_versym].size = (uint64_t)versym_size;
    sh[sh_versym].link = sh_dynsym;
    sh[sh_versym].addralign = 2u;
    sh[sh_versym].entsize = 2u;

    sh[sh_verdef].type = SHT_GNU_VERDEF;
    sh[sh_verdef].flags = SHF_ALLOC;
    sh[sh_verdef].addr = lay.verdef_vaddr;
    sh[sh_verdef].offset = lay.verdef_off;
    sh[sh_verdef].size = (uint64_t)verdef_size;
    sh[sh_verdef].link = sh_dynstr;
    sh[sh_verdef].info = (uint32_t)verdef_count;
    sh[sh_verdef].addralign = 4u;

    sh[sh_verneed].type = SHT_GNU_VERNEED;
    sh[sh_verneed].flags = SHF_ALLOC;
    sh[sh_verneed].addr = lay.verneed_vaddr;
    sh[sh_verneed].offset = lay.verneed_off;
    sh[sh_verneed].size = (uint64_t)verneed_size;
    sh[sh_verneed].link = sh_dynstr;
    sh[sh_verneed].info = (uint32_t)verneed_count;
    sh[sh_verneed].addralign = 4u;

    if (sh_tdata != 0u) {
        sh[sh_tdata].type = SHT_PROGBITS;
        sh[sh_tdata].flags = SHF_ALLOC | SHF_WRITE | SHF_TLS;
        sh[sh_tdata].addr = lay.tls_vaddr;
        sh[sh_tdata].offset = lay.tls_off;
        sh[sh_tdata].size = lay.tls_size;
        sh[sh_tdata].addralign = lay.tls_align;
    }
    if (sh_tbss != 0u) {
        sh[sh_tbss].type = SHT_NOBITS;
        sh[sh_tbss].flags = SHF_ALLOC | SHF_WRITE | SHF_TLS;
        sh[sh_tbss].addr = lay.tls_vaddr + lay.tls_tbss_off;
        sh[sh_tbss].offset = lay.tls_off + lay.tls_tbss_off;
        sh[sh_tbss].size = lay.tls_tbss_size;
        sh[sh_tbss].addralign = lay.tls_align;
    }
    if (sh_init_array != 0u) {
        sh[sh_init_array].type = SHT_INIT_ARRAY;
        sh[sh_init_array].flags = SHF_ALLOC | SHF_WRITE;
        sh[sh_init_array].addr = lay.data_vaddr + (uint64_t)init_array_off;
        sh[sh_init_array].offset = lay.data_off + (uint64_t)init_array_off;
        sh[sh_init_array].size = (uint64_t)init_array_size;
        sh[sh_init_array].addralign = 8u;
        sh[sh_init_array].entsize = 8u;
    }
    if (sh_fini_array != 0u) {
        sh[sh_fini_array].type = SHT_FINI_ARRAY;
        sh[sh_fini_array].flags = SHF_ALLOC | SHF_WRITE;
        sh[sh_fini_array].addr = lay.data_vaddr + (uint64_t)fini_array_off;
        sh[sh_fini_array].offset = lay.data_off + (uint64_t)fini_array_off;
        sh[sh_fini_array].size = (uint64_t)fini_array_size;
        sh[sh_fini_array].addralign = 8u;
        sh[sh_fini_array].entsize = 8u;
    }

    if (is_dyn) {
        sh[sh_interp].type = SHT_PROGBITS;
        sh[sh_interp].flags = SHF_ALLOC;
        sh[sh_interp].addr = lay.rodata_vaddr + (uint64_t)interp_off_in_ro;
        sh[sh_interp].offset = lay.rodata_off + (uint64_t)interp_off_in_ro;
        sh[sh_interp].size = (uint64_t)interp_len;
        sh[sh_interp].addralign = 1u;
    }

    if (want_symbols) {
        sh[sh_symtab].type = SHT_SYMTAB;
        sh[sh_symtab].link = sh_strtab;
        sh[sh_symtab].info = first_global;
        sh[sh_symtab].addralign = 8u;
        sh[sh_symtab].entsize = ELF_SYM_SIZE;
        sh[sh_strtab].type = SHT_STRTAB;
        sh[sh_strtab].addralign = 1u;
    }
    if (want_debug) {
        sh[sh_debug].type = SHT_PROGBITS;
        sh[sh_debug].addralign = 1u;
    }
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        if (sh_dbg[dg] != 0u) {
            sh[sh_dbg[dg]].type = SHT_PROGBITS;
            sh[sh_dbg[dg]].size = (uint64_t)dyn_dbg_lens[dg];
            sh[sh_dbg[dg]].addralign = dbg_section_align(dg);
        }
    }
    sh[sh_shstr].type = SHT_STRTAB;
    sh[sh_shstr].addralign = 1u;
    sh[sh_shstr].offset = 0u;
    sh[sh_shstr].size = (uint64_t)shstr.len;

    uint64_t cursor = lay.load_file_end;
    uint64_t symtab_off = 0u, strtab_off = 0u, debug_off = 0u;
    uint64_t shstr_off = 0u, shoff = 0u, total_len = 0u;
    if (want_symbols) {
        rc = align_up_u64(cursor, 8u, &symtab_off);
        if (rc != ELF_EXEC_OK) {
            goto done;
        }
        sh[sh_symtab].offset = symtab_off;
        sh[sh_symtab].size = (uint64_t)symtab.len;
        rc = add_u64(symtab_off, (uint64_t)symtab.len, &cursor);
        if (rc != ELF_EXEC_OK) {
            goto done;
        }
        strtab_off = cursor;
        sh[sh_strtab].offset = strtab_off;
        sh[sh_strtab].size = (uint64_t)strtab.len;
        rc = add_u64(strtab_off, (uint64_t)strtab.len, &cursor);
        if (rc != ELF_EXEC_OK) {
            goto done;
        }
    }
    if (want_debug) {
        debug_off = cursor;
        sh[sh_debug].offset = debug_off;
        sh[sh_debug].size = (uint64_t)debug.len;
        rc = add_u64(debug_off, (uint64_t)debug.len, &cursor);
        if (rc != ELF_EXEC_OK) {
            goto done;
        }
    }
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        if (sh_dbg[dg] != 0u) {
            rc = align_up_u64(cursor, dbg_section_align(dg), &cursor);
            if (rc != ELF_EXEC_OK) {
                goto done;
            }
            dyn_dbg_off[dg] = cursor;
            sh[sh_dbg[dg]].offset = cursor;
            rc = add_u64(cursor, (uint64_t)dyn_dbg_lens[dg], &cursor);
            if (rc != ELF_EXEC_OK) {
                goto done;
            }
        }
    }
    if (rc == ELF_EXEC_OK && ctx->dbg_pcrel_count > 0u) {
        for (int dg = 0; dg < DBG_COUNT; dg++) {
            if (sh_dbg[dg] == 0u || dyn_dbg_bufs[dg] == NULL ||
                dyn_dbg_lens[dg] == 0u) {
                continue;
            }
            rc = apply_dbg_pcrel(dyn_dbg_bufs[dg], dyn_dbg_lens[dg],
                                 ctx->dbg_pcrels, ctx->dbg_pcrel_count,
                                 dg, base + dyn_dbg_off[dg], opts);
            if (rc != ELF_EXEC_OK) {
                goto done;
            }
        }
    }
    if (rc == ELF_EXEC_OK && sh_dbg[DBG_EH_FRAME] != 0u &&
        sh_dbg[DBG_EH_FRAME_HDR] != 0u) {
        uint64_t eh_vaddr = base + dyn_dbg_off[DBG_EH_FRAME];
        uint64_t hdr_vaddr = base + dyn_dbg_off[DBG_EH_FRAME_HDR];
        uint8_t *rebuilt = NULL;
        size_t rebuilt_len = 0u;
        if (dwarf_eh_frame_hdr_build == NULL ||
            dwarf_eh_frame_hdr_build(dyn_dbg_bufs[DBG_EH_FRAME],
                                     dyn_dbg_lens[DBG_EH_FRAME],
                                     eh_vaddr, hdr_vaddr, &rebuilt,
                                     &rebuilt_len) != 0 ||
            rebuilt == NULL ||
            rebuilt_len != dyn_dbg_lens[DBG_EH_FRAME_HDR]) {
            free(rebuilt);
            if (opts->error_info != NULL) {
                opts->error_info->code = ELF_EXEC_ERR_INVALID;
                opts->error_info->detail =
                    "failed to finalize .eh_frame_hdr addresses";
            }
            rc = ELF_EXEC_ERR_INVALID;
            goto done;
        }
        free(dyn_dbg_bufs[DBG_EH_FRAME_HDR]);
        dyn_dbg_bufs[DBG_EH_FRAME_HDR] = rebuilt;
        sh[sh_dbg[DBG_EH_FRAME]].addr = eh_vaddr;
        sh[sh_dbg[DBG_EH_FRAME_HDR]].addr = hdr_vaddr;
    }
    shstr_off = cursor;
    sh[sh_shstr].offset = shstr_off;
    rc = add_u64(shstr_off, (uint64_t)shstr.len, &cursor);
    if (rc != ELF_EXEC_OK) {
        goto done;
    }
    rc = align_up_u64(cursor, 8u, &shoff);
    if (rc != ELF_EXEC_OK) {
        goto done;
    }
    rc = add_u64(shoff, (uint64_t)nsh * (uint64_t)ELF_SHDR_SIZE,
                 &total_len);
    if (rc != ELF_EXEC_OK) {
        goto done;
    }
    if (total_len > (uint64_t)SIZE_MAX) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto done;
    }

    Buf out = { NULL, 0u, 0u };
    static const uint8_t ident[16] = {
        0x7fu, 'E', 'L', 'F', 2u, 1u, 1u, 0u,
        0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
    };
    rc = buf_put(&out, ident, sizeof ident);
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)((is_dyn && !pie) ? ET_EXEC : ET_DYN));
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)(arm ? EM_AARCH64
                                       : (is_rv ? EM_RISCV : EM_X86_64)));
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, 1u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, entry_vaddr); /* e_entry */
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, (uint64_t)ELF_HDR_SIZE);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, shoff);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)ELF_HDR_SIZE);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)ELF_PHDR_SIZE);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)dyn_phnum);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)ELF_SHDR_SIZE);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)nsh);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, (uint16_t)sh_shstr);
    }
    if (pie) {
        if (rc == ELF_EXEC_OK) {
            rc = buf_u32(&out, PT_PHDR);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u32(&out, PF_R);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, (uint64_t)ELF_HDR_SIZE);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, base + (uint64_t)ELF_HDR_SIZE);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, base + (uint64_t)ELF_HDR_SIZE);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, (uint64_t)dyn_phnum * (uint64_t)ELF_PHDR_SIZE);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, (uint64_t)dyn_phnum * (uint64_t)ELF_PHDR_SIZE);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, 8u);
        }
    }
    /* Program header: R+X load (offset 0, vaddr base). */
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, PT_LOAD);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, PF_R | PF_X);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, base);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, base);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.rx_end);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.rx_end);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, (uint64_t)ELF_PAGE_SIZE);
    }
    /* Program header 1: R+W load (data/got/got.plt/dynamic/bss). */
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, PT_LOAD);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, PF_R | PF_W);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.data_off);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.data_vaddr);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.data_vaddr);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.rw_filesz);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.rw_memsz);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, (uint64_t)ELF_PAGE_SIZE);
    }
    /* Program header 2: PT_DYNAMIC. */
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, PT_DYNAMIC);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, PF_R | PF_W);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.dynamic_off);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.dynamic_vaddr);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.dynamic_vaddr);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.dynamic_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, lay.dynamic_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, 8u);
    }
    /* Program header 3: PT_INTERP (dynamic executable only). */
    if (is_dyn) {
        if (rc == ELF_EXEC_OK) {
            rc = buf_u32(&out, PT_INTERP);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u32(&out, PF_R);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, lay.rodata_off + (uint64_t)interp_off_in_ro);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out,
                         lay.rodata_vaddr + (uint64_t)interp_off_in_ro);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out,
                         lay.rodata_vaddr + (uint64_t)interp_off_in_ro);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, (uint64_t)interp_len);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, (uint64_t)interp_len);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_u64(&out, 1u);
        }
    }
    /* Program header: PT_GNU_STACK (non-executable stack). */
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, PT_GNU_STACK);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u32(&out, PF_R | PF_W);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, 0u);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_u64(&out, 16u);
    }
    if (has_tls) {
        if (rc == ELF_EXEC_OK) rc = buf_u32(&out, PT_TLS);
        if (rc == ELF_EXEC_OK) rc = buf_u32(&out, PF_R);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&out, lay.tls_off);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&out, lay.tls_vaddr);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&out, lay.tls_vaddr);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&out, lay.tls_size);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&out, lay.tls_memsz);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&out, lay.tls_align);
    }

    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.text_off);
    }
    if (rc == ELF_EXEC_OK && text_size > 0u) {
        rc = buf_put(&out, text_buf, text_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.plt_off);
    }
    if (rc == ELF_EXEC_OK && plt_size > 0u) {
        rc = buf_put(&out, plt_buf, plt_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.rodata_off);
    }
    if (rc == ELF_EXEC_OK && rodata_size > 0u) {
        rc = buf_put(&out, ro_buf, rodata_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.dynsym_off);
    }
    if (rc == ELF_EXEC_OK && dynsym_size > 0u) {
        rc = buf_put(&out, dynsym.data, dynsym_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.dynstr_off);
    }
    if (rc == ELF_EXEC_OK && dynstr.len > 0u) {
        rc = buf_put(&out, dynstr.data, dynstr.len);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.hash_off);
    }
    if (rc == ELF_EXEC_OK && hash_size > 0u) {
        rc = buf_put(&out, hash.data, hash_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.gnu_hash_off);
    }
    if (rc == ELF_EXEC_OK && gnu_hash_size > 0u) {
        rc = buf_put(&out, gnu_hash.data, gnu_hash_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.versym_off);
    }
    if (rc == ELF_EXEC_OK && versym_size > 0u) {
        rc = buf_put(&out, versym.data, versym_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.verdef_off);
    }
    if (rc == ELF_EXEC_OK && verdef_size > 0u) {
        rc = buf_put(&out, verdef.data, verdef_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.verneed_off);
    }
    if (rc == ELF_EXEC_OK && verneed_size > 0u) {
        rc = buf_put(&out, verneed.data, verneed_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.rela_dyn_off);
    }
    if (rc == ELF_EXEC_OK && rela_dyn_size > 0u) {
        rc = buf_put(&out, rela_dyn.data, rela_dyn_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.rela_plt_off);
    }
    if (rc == ELF_EXEC_OK && rela_plt_size > 0u) {
        rc = buf_put(&out, rela_plt.data, rela_plt_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.data_off);
    }
    if (rc == ELF_EXEC_OK && data_size > 0u) {
        rc = buf_put(&out, da_buf, data_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.got_off);
    }
    if (rc == ELF_EXEC_OK && got_size > 0u) {
        rc = buf_put(&out, got_buf, got_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.got_plt_off);
    }
    if (rc == ELF_EXEC_OK && got_plt_size > 0u) {
        rc = buf_put(&out, got_plt_buf, got_plt_size);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, lay.dynamic_off);
    }
    if (rc == ELF_EXEC_OK && dynamic_size > 0u) {
        rc = buf_put(&out, dynbuf.data, dynamic_size);
    }
    if (rc == ELF_EXEC_OK && has_tls && tdata_size > 0u) {
        rc = buf_pad_to(&out, lay.tls_off);
        if (rc == ELF_EXEC_OK) {
            rc = buf_put(&out, td_buf, tdata_size);
        }
    }
    if (rc == ELF_EXEC_OK && want_symbols) {
        rc = buf_pad_to(&out, symtab_off);
        if (rc == ELF_EXEC_OK) {
            rc = buf_put(&out, symtab.data, symtab.len);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_pad_to(&out, strtab_off);
        }
        if (rc == ELF_EXEC_OK) {
            rc = buf_put(&out, strtab.data, strtab.len);
        }
    }
    if (rc == ELF_EXEC_OK && want_debug) {
        rc = buf_pad_to(&out, debug_off);
        if (rc == ELF_EXEC_OK) {
            rc = buf_put(&out, debug.data, debug.len);
        }
    }
    for (int dg = 0; rc == ELF_EXEC_OK && dg < DBG_COUNT; dg++) {
        if (sh_dbg[dg] != 0u) {
            rc = buf_pad_to(&out, dyn_dbg_off[dg]);
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, dyn_dbg_bufs[dg], dyn_dbg_lens[dg]);
            }
        }
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, shstr_off);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_put(&out, shstr.data, shstr.len);
    }
    if (rc == ELF_EXEC_OK) {
        rc = buf_pad_to(&out, shoff);
    }
    for (uint32_t i = 0; rc == ELF_EXEC_OK && i < nsh; i++) {
        rc = buf_shdr(&out, &sh[i]);
    }
    if (rc == ELF_EXEC_OK && (uint64_t)out.len != total_len) {
        rc = ELF_EXEC_ERR_INVALID;
    }
    if (rc == ELF_EXEC_OK) {
        *out_buf = out.data;
        *out_len = out.len;
    } else {
        buf_free(&out);
    }

done:
    free_merged_debug_sections(dyn_dbg_bufs);
    free(referenced_undef);
    free(dyn_global);
    free(dyn_name_off);
    free(global_dynsym);
    free(needed_off);
    free(dyn_bucket);
    free(dyn_chain);
    buf_free(&dynstr);
    buf_free(&dynsym);
    buf_free(&hash);
    buf_free(&gnu_hash);
    buf_free(&versym);
    buf_free(&verdef);
    buf_free(&verneed);
    buf_free(&rela_dyn);
    buf_free(&rela_plt);
    buf_free(&dynbuf);
    buf_free(&symtab);
    buf_free(&strtab);
    buf_free(&debug);
    buf_free(&shstr);
    free(text_buf);
    free(plt_buf);
    free(ro_buf);
    free(da_buf);
    free(td_buf);
    free(got_buf);
    free(got_plt_buf);
    verneed_list_free(&dyn_verneeds);
    free(gots.items);
    free(plt_gots.items);
    free(plts.items);
    shared_rela_free(&rel_relas);
    shared_rela_free(&sym_relas);
    shared_rela_free(&plt_relas);
    return rc;
}

static int link_shared(LinkCtx *ctx, const ElfLinkOptions *opts,
                       uint8_t **out_buf, size_t *out_len)
{
    return link_dynamic_impl(ctx, opts, 0, 0, out_buf, out_len);
}

static int link_dynamic(LinkCtx *ctx, const ElfLinkOptions *opts,
                        uint8_t **out_buf, size_t *out_len)
{
    return link_dynamic_impl(ctx, opts, 1, 0, out_buf, out_len);
}

static int link_dynamic_pie(LinkCtx *ctx, const ElfLinkOptions *opts,
                            uint8_t **out_buf, size_t *out_len)
{
    return link_dynamic_impl(ctx, opts, 1, 1, out_buf, out_len);
}

/* --------------------------------------------------------------------- */
/* Relocatable output                                                     */
/* --------------------------------------------------------------------- */

static int obj_sym_to_out(const LinkObj *obj, uint32_t sym_index,
                          uint32_t *out)
{
    if (obj->sym_to_out == NULL || (size_t)sym_index >= obj->sym_count) {
        return ELF_EXEC_ERR_BAD_ELF;
    }
    uint32_t v = obj->sym_to_out[sym_index];
    if (v == UINT32_MAX) {
        return ELF_EXEC_ERR_UNSUPPORTED;
    }
    *out = v;
    return ELF_EXEC_OK;
}

static int link_relocatable(LinkCtx *ctx, uint8_t **out_buf, size_t *out_len)
{
    int rc = ELF_EXEC_OK;
    OutSymVec syms;
    memset(&syms, 0, sizeof syms);
    Buf symtab = { NULL, 0u, 0u };
    Buf strtab = { NULL, 0u, 0u };
    Buf rela[GRP_COUNT];
    memset(rela, 0, sizeof rela);
    int has_rela[GRP_COUNT];
    memset(has_rela, 0, sizeof has_rela);
    Buf dbg_buf[DBG_COUNT];
    memset(dbg_buf, 0, sizeof dbg_buf);
    int emit_dbg[DBG_COUNT];
    memset(emit_dbg, 0, sizeof emit_dbg);
    Buf dbg_rela[DBG_COUNT];
    memset(dbg_rela, 0, sizeof dbg_rela);
    int has_dbg_rela[DBG_COUNT];
    memset(has_dbg_rela, 0, sizeof has_dbg_rela);
    Buf shstr = { NULL, 0u, 0u };
    Buf versym_buf = { NULL, 0u, 0u };
    Buf verdef_buf = { NULL, 0u, 0u };
    Buf verdef_str_buf = { NULL, 0u, 0u };
    Buf verneed_buf = { NULL, 0u, 0u };
    Buf verneed_str_buf = { NULL, 0u, 0u };
    int emit_versym = 0;
    uint32_t verdef_cnt = 0u;
    uint32_t verneed_cnt = 0u;
    const char *verdef_name = ".gnu.version_d";
    const char *verneed_name = ".gnu.version_r";
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        const LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->section_count; si++) {
            const LinkSection *ls = &obj->sections[si];
            if (ls->sh_type == SHT_GNU_VERSYM) {
                emit_versym = 1;
            }
        }
    }
    uint16_t rel_next_vndx = 2u;
    if (ctx->verdefs.saw_verdef_section) {
        for (size_t i = 0; i < ctx->verdefs.count; i++) {
            if (rel_next_vndx >= 0x7fffu) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                goto fail;
            }
            ctx->verdefs.items[i].ndx = rel_next_vndx++;
        }
        rc = buf_u8(&verdef_str_buf, 0u);
        if (rc != ELF_EXEC_OK) {
            goto fail;
        }
        int have_base = ctx->verdefs.base_name != NULL &&
                        ctx->verdefs.base_name[0] != '\0';
        if (have_base) {
            uint32_t boff = 0u;
            rc = dynstr_add_unique(&verdef_str_buf, ctx->verdefs.base_name,
                                   &boff);
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef_buf, 1u);
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef_buf, VER_FLG_BASE);
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef_buf, 1u);
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef_buf, 1u);
            if (rc == ELF_EXEC_OK)
                rc = buf_u32(&verdef_buf,
                             shared_elf_hash(ctx->verdefs.base_name));
            if (rc == ELF_EXEC_OK) rc = buf_u32(&verdef_buf, 20u);
            if (rc == ELF_EXEC_OK)
                rc = buf_u32(&verdef_buf,
                             ctx->verdefs.count > 0u ? 28u : 0u);
            if (rc == ELF_EXEC_OK) rc = buf_u32(&verdef_buf, boff);
            if (rc == ELF_EXEC_OK) rc = buf_u32(&verdef_buf, 0u);
            if (rc != ELF_EXEC_OK) {
                goto fail;
            }
            verdef_cnt++;
        }
        for (size_t i = 0; i < ctx->verdefs.count; i++) {
            const VerDefRec *vr = &ctx->verdefs.items[i];
            uint16_t cnt = (uint16_t)(1u + vr->parent_count);
            uint32_t entry_bytes = 20u + (uint32_t)cnt * 8u;
            uint32_t vnoff = 0u;
            rc = dynstr_add_unique(&verdef_str_buf, vr->name, &vnoff);
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef_buf, 1u);
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef_buf, vr->flags);
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef_buf, vr->ndx);
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verdef_buf, cnt);
            if (rc == ELF_EXEC_OK)
                rc = buf_u32(&verdef_buf, shared_elf_hash(vr->name));
            if (rc == ELF_EXEC_OK) rc = buf_u32(&verdef_buf, 20u);
            if (rc == ELF_EXEC_OK)
                rc = buf_u32(&verdef_buf,
                             i + 1u < ctx->verdefs.count ? entry_bytes : 0u);
            if (rc == ELF_EXEC_OK) rc = buf_u32(&verdef_buf, vnoff);
            if (rc == ELF_EXEC_OK)
                rc = buf_u32(&verdef_buf, vr->parent_count > 0u ? 8u : 0u);
            for (size_t pi = 0;
                 rc == ELF_EXEC_OK && pi < vr->parent_count; pi++) {
                uint32_t poff = 0u;
                rc = dynstr_add_unique(&verdef_str_buf, vr->parents[pi],
                                       &poff);
                if (rc == ELF_EXEC_OK) rc = buf_u32(&verdef_buf, poff);
                if (rc == ELF_EXEC_OK)
                    rc = buf_u32(&verdef_buf,
                                 pi + 1u < vr->parent_count ? 8u : 0u);
            }
            if (rc != ELF_EXEC_OK) {
                goto fail;
            }
            verdef_cnt++;
        }
    }
    if (ctx->verneeds.saw_verneed_section && ctx->verneeds.count > 0u) {
        rc = buf_u8(&verneed_str_buf, 0u);
        if (rc != ELF_EXEC_OK) {
            goto fail;
        }
        for (size_t i = 0; i < ctx->verneeds.count; i++) {
            VerNeedFileRec *fr = &ctx->verneeds.items[i];
            for (size_t j = 0; j < fr->aux_count; j++) {
                if (rel_next_vndx >= 0x7fffu) {
                    rc = ELF_EXEC_ERR_TOO_LARGE;
                    goto fail;
                }
                fr->aux[j].ndx = rel_next_vndx++;
            }
        }
        for (size_t i = 0; i < ctx->verneeds.count; i++) {
            const VerNeedFileRec *fr = &ctx->verneeds.items[i];
            uint32_t foff = 0u;
            rc = dynstr_add_unique(&verneed_str_buf, fr->file, &foff);
            uint32_t entry_bytes = 16u + (uint32_t)fr->aux_count * 16u;
            if (rc == ELF_EXEC_OK) rc = buf_u16(&verneed_buf, 1u);
            if (rc == ELF_EXEC_OK)
                rc = buf_u16(&verneed_buf, (uint16_t)fr->aux_count);
            if (rc == ELF_EXEC_OK) rc = buf_u32(&verneed_buf, foff);
            if (rc == ELF_EXEC_OK) rc = buf_u32(&verneed_buf, 16u);
            if (rc == ELF_EXEC_OK)
                rc = buf_u32(&verneed_buf,
                             i + 1u < ctx->verneeds.count ? entry_bytes : 0u);
            for (size_t j = 0; rc == ELF_EXEC_OK && j < fr->aux_count; j++) {
                uint32_t aoff = 0u;
                rc = dynstr_add_unique(&verneed_str_buf, fr->aux[j].name,
                                       &aoff);
                if (rc == ELF_EXEC_OK)
                    rc = buf_u32(&verneed_buf,
                                 shared_elf_hash(fr->aux[j].name));
                if (rc == ELF_EXEC_OK)
                    rc = buf_u16(&verneed_buf, fr->aux[j].flags);
                if (rc == ELF_EXEC_OK)
                    rc = buf_u16(&verneed_buf, fr->aux[j].ndx);
                if (rc == ELF_EXEC_OK) rc = buf_u32(&verneed_buf, aoff);
                if (rc == ELF_EXEC_OK)
                    rc = buf_u32(&verneed_buf,
                                 j + 1u < fr->aux_count ? 16u : 0u);
            }
            if (rc != ELF_EXEC_OK) {
                goto fail;
            }
            verneed_cnt++;
        }
    }
    uint64_t tbss_base = ctx->tls_tbss_off;
    uint64_t tdata_size64 = ctx->group_size[GRP_TDATA];
    uint64_t tbss_size64 = ctx->tls_tbss_size;
    uint64_t init_arr_size64 = ctx->group_size[GRP_INIT_ARRAY];
    uint64_t fini_arr_size64 = ctx->group_size[GRP_FINI_ARRAY];
    int have_tdata = tdata_size64 > 0u;
    int have_tbss = tbss_size64 > 0u;
    int have_init_arr = init_arr_size64 > 0u;
    int have_fini_arr = fini_arr_size64 > 0u;
    uint64_t gsz[GRP_COUNT];
    for (int g = 0; g < GRP_COUNT; g++) {
        uint64_t v = ctx->group_size[g];
        if (g == GRP_TBSS) {
            v = tbss_size64;
        }
        if (v > (uint64_t)SIZE_MAX) {
            return ELF_EXEC_ERR_TOO_LARGE;
        }
        gsz[g] = v;
    }
    uint8_t *gbuf[GRP_COUNT];
    memset(gbuf, 0, sizeof gbuf);
    for (int g = 0; g < GRP_COUNT; g++) {
        if (g == GRP_BSS || g == GRP_TBSS || gsz[g] == 0u) {
            continue;
        }
        gbuf[g] = (uint8_t *)calloc((size_t)gsz[g], 1u);
        if (gbuf[g] == NULL) {
            rc = ELF_EXEC_ERR_NOMEM;
            goto fail;
        }
    }
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        const LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->section_count; si++) {
            const LinkSection *ls = &obj->sections[si];
            if (ls->group < 0 || ls->group >= GRP_COUNT ||
                ls->data == NULL || ls->size == 0u || !ls->alive ||
                ls->icf_folded != 0u) {
                continue;
            }
            if (ls->group == GRP_BSS || ls->group == GRP_TBSS) {
                continue;
            }
            uint64_t base = ls->group == GRP_TBSS ? tbss_base : 0u;
            if (ls->out_off < base ||
                ls->out_off - base > gsz[ls->group] ||
                ls->size > gsz[ls->group] - (ls->out_off - base)) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                goto fail;
            }
            memcpy(gbuf[ls->group] + (size_t)(ls->out_off - base),
                   ls->data, (size_t)ls->size);
        }
    }
    /* Preserve merged non-alloc debug/unwind sections in relocatable output.
     * Their relocations are kept (not applied) in matching .rela.<debug_*>
     * sections so the object can be linked again later. */
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        if (dg == DBG_EH_FRAME_HDR || ctx->dbg_size[dg] == 0u) {
            continue;
        }
        if (ctx->dbg_size[dg] > (uint64_t)SIZE_MAX) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
            goto fail;
        }
        size_t sz = (size_t)ctx->dbg_size[dg];
        dbg_buf[dg].data = (uint8_t *)calloc(sz, 1u);
        if (dbg_buf[dg].data == NULL) {
            rc = ELF_EXEC_ERR_NOMEM;
            goto fail;
        }
        dbg_buf[dg].len = sz;
        dbg_buf[dg].cap = sz;
        emit_dbg[dg] = 1;
        for (size_t oi = 0; oi < ctx->obj_count; oi++) {
            const LinkObj *obj = &ctx->objs[oi];
            for (size_t si = 0; si < obj->section_count; si++) {
                const LinkSection *ls = &obj->sections[si];
                if (ls->dbg_group != dg || ls->data == NULL ||
                    ls->size == 0u) {
                    continue;
                }
                if (ls->dbg_out_off > (uint64_t)sz ||
                    ls->size > (uint64_t)sz - ls->dbg_out_off) {
                    rc = ELF_EXEC_ERR_TOO_LARGE;
                    goto fail;
                }
                memcpy(dbg_buf[dg].data + (size_t)ls->dbg_out_off,
                       ls->data, (size_t)ls->size);
            }
        }
    }

    /* Output section indexes: 1 .text, 2 .rodata, 3 .data, 4 .bss, then
     * optional .tdata/.tbss, debug/unwind sections, symtab, strtab,
     * shstrtab, then .rela.*. */
    uint32_t sh_idx[GRP_COUNT];
    for (int g = 0; g < GRP_COUNT; g++) {
        sh_idx[g] = 0u;
    }
    uint32_t next_sec = 1u;
    sh_idx[GRP_TEXT] = next_sec++;
    sh_idx[GRP_RODATA] = next_sec++;
    sh_idx[GRP_DATA] = next_sec++;
    sh_idx[GRP_BSS] = next_sec++;
    if (have_tdata) {
        sh_idx[GRP_TDATA] = next_sec++;
    }
    if (have_tbss) {
        sh_idx[GRP_TBSS] = next_sec++;
    }
    if (have_init_arr) {
        sh_idx[GRP_INIT_ARRAY] = next_sec++;
    }
    if (have_fini_arr) {
        sh_idx[GRP_FINI_ARRAY] = next_sec++;
    }
    uint32_t dbg_sec[DBG_COUNT];
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        dbg_sec[dg] = 0u;
        if (emit_dbg[dg]) {
            dbg_sec[dg] = next_sec++;
        }
    }
    uint32_t symtab_sec = next_sec++;
    uint32_t strtab_sec = next_sec++;
    uint32_t shstr_sec = next_sec++;
    uint32_t versym_sec = 0u;
    uint32_t verdef_sec = 0u;
    uint32_t verneed_sec = 0u;
    uint32_t verdef_str_sec = 0u;
    uint32_t verneed_str_sec = 0u;
    if (emit_versym) {
        versym_sec = next_sec++;
    }
    if (verdef_buf.len > 0u) {
        verdef_sec = next_sec++;
        if (verdef_str_buf.len > 0u) {
            verdef_str_sec = next_sec++;
        }
    }
    if (verneed_buf.len > 0u) {
        verneed_sec = next_sec++;
        if (verneed_str_buf.len > 0u) {
            verneed_str_sec = next_sec++;
        }
    }
    uint32_t rela_sec_idx[GRP_COUNT];
    for (int g = 0; g < GRP_COUNT; g++) {
        rela_sec_idx[g] = 0u;
    }
    for (int g = 0; g < GRP_COUNT; g++) {
        if (ctx->relocs[g].count != 0u) {
            has_rela[g] = 1;
            rela_sec_idx[g] = next_sec++;
        }
    }
    uint32_t dbg_rela_sec[DBG_COUNT];
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        dbg_rela_sec[dg] = 0u;
        if (emit_dbg[dg] && ctx->dbg_relocs[dg].count != 0u) {
            has_dbg_rela[dg] = 1;
            dbg_rela_sec[dg] = next_sec++;
        }
    }
    uint32_t shnum = next_sec;
    Shdr sh[48];
    memset(sh, 0, sizeof sh);
    if (shnum > sizeof sh / sizeof sh[0]) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto fail;
    }

    OutSym null_sym;
    memset(&null_sym, 0, sizeof null_sym);
    rc = outsym_push(&syms, null_sym);
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }
    uint32_t sec_sym_idx[GRP_COUNT];
    for (int g = 0; g < GRP_COUNT; g++) {
        if (sh_idx[g] == 0u) {
            sec_sym_idx[g] = UINT32_MAX;
            continue;
        }
        OutSym s;
        memset(&s, 0, sizeof s);
        s.name = "";
        s.bind = STB_LOCAL;
        s.type = STT_SECTION;
        s.shndx = (uint16_t)sh_idx[g];
        sec_sym_idx[g] = (uint32_t)syms.count;
        rc = outsym_push(&syms, s);
        if (rc != ELF_EXEC_OK) {
            goto fail;
        }
    }
    uint32_t dbg_sec_sym_idx[DBG_COUNT];
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        if (dbg_sec[dg] == 0u) {
            dbg_sec_sym_idx[dg] = UINT32_MAX;
            continue;
        }
        OutSym s;
        memset(&s, 0, sizeof s);
        s.name = "";
        s.bind = STB_LOCAL;
        s.type = STT_SECTION;
        s.shndx = (uint16_t)dbg_sec[dg];
        dbg_sec_sym_idx[dg] = (uint32_t)syms.count;
        rc = outsym_push(&syms, s);
        if (rc != ELF_EXEC_OK) {
            goto fail;
        }
    }
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        LinkObj *obj = &ctx->objs[oi];
        if (obj->sym_count > 0u) {
            obj->sym_to_out =
                (uint32_t *)malloc(obj->sym_count * sizeof(uint32_t));
            if (obj->sym_to_out == NULL) {
                rc = ELF_EXEC_ERR_NOMEM;
                goto fail;
            }
            for (size_t k = 0; k < obj->sym_count; k++) {
                obj->sym_to_out[k] = UINT32_MAX;
            }
        }
        for (size_t si = 0; si < obj->sym_count; si++) {
            const LinkSym *s = &obj->syms[si];
            if (s->bind != STB_LOCAL) {
                continue;
            }
            if (s->type == STT_SECTION) {
                if (s->group >= 0 && s->group < GRP_COUNT &&
                    sec_sym_idx[s->group] != UINT32_MAX) {
                    obj->sym_to_out[si] = sec_sym_idx[s->group];
                } else if (s->dbg_group >= 0 &&
                           s->dbg_group < DBG_COUNT &&
                           dbg_sec_sym_idx[s->dbg_group] != UINT32_MAX) {
                    obj->sym_to_out[si] = dbg_sec_sym_idx[s->dbg_group];
                }
                continue;
            }
            if (!s->alive) {
                continue;
            }
            OutSym o;
            memset(&o, 0, sizeof o);
            o.name = s->name;
            o.bind = STB_LOCAL;
            o.type = s->type;
            o.other = s->other;
            o.size = s->size;
            o.version = s->version;
            o.has_version = s->has_version;
            o.ver_name = s->ver_name;
            o.ver_file = s->ver_file;
            o.ver_is_need = s->ver_is_need;
            o.ver_hidden = s->ver_hidden;
            o.has_ver_name = s->has_ver_name;
            if (s->group >= 0) {
                if (sh_idx[s->group] == 0u) {
                    continue;
                }
                o.shndx = (uint16_t)sh_idx[s->group];
                o.value = s->value;
                if (s->group == GRP_TBSS) {
                    o.value -= tbss_base;
                }
            } else if (s->dbg_group >= 0 &&
                       s->dbg_group < DBG_COUNT &&
                       dbg_sec[s->dbg_group] != 0u) {
                o.shndx = (uint16_t)dbg_sec[s->dbg_group];
                o.value = s->value;
            } else if (s->is_abs) {
                o.shndx = (uint16_t)SHN_ABS;
                o.value = s->value;
            } else if (s->group == -2) {
                continue;
            } else {
                o.shndx = (uint16_t)SHN_UNDEF;
                o.value = 0u;
            }
            obj->sym_to_out[si] = (uint32_t)syms.count;
            rc = outsym_push(&syms, o);
            if (rc != ELF_EXEC_OK) {
                goto fail;
            }
        }
    }
    size_t local_count = syms.count;
    for (size_t gi = 0; gi < ctx->globals.count; gi++) {
        GlobalSym *g = &ctx->globals.items[gi];
        OutSym o;
        memset(&o, 0, sizeof o);
        o.name = g->name;
        o.type = g->type;
        o.other = g->other;
        o.size = g->size;
        o.version = g->version;
        o.has_version = g->has_version;
        o.ver_name = g->ver_name;
        o.ver_file = g->ver_file;
        o.ver_is_need = g->ver_is_need;
        o.ver_hidden = g->ver_hidden;
        o.has_ver_name = g->has_ver_name;
        if (g->defined) {
            if (!g->alive) {
                continue;
            }
            o.bind = g->def_bind == STB_WEAK ? STB_WEAK : STB_GLOBAL;
            if (g->kind == 2) {
                o.shndx = (uint16_t)SHN_ABS;
                o.value = g->value;
            } else if (g->kind == 1 && g->group >= 0 &&
                       g->group < GRP_COUNT && sh_idx[g->group] != 0u) {
                o.shndx = (uint16_t)sh_idx[g->group];
                o.value = g->value;
                if (g->group == GRP_TBSS) {
                    o.value -= tbss_base;
                }
            } else {
                o.shndx = (uint16_t)SHN_UNDEF;
                o.value = 0u;
            }
        } else {
            o.shndx = (uint16_t)SHN_UNDEF;
            o.value = 0u;
            o.bind = g->bind == STB_WEAK ? STB_WEAK : STB_GLOBAL;
        }
        g->out_index = (uint32_t)syms.count;
        rc = outsym_push(&syms, o);
        if (rc != ELF_EXEC_OK) {
            goto fail;
        }
    }
    for (size_t oi = 0; oi < ctx->obj_count; oi++) {
        LinkObj *obj = &ctx->objs[oi];
        for (size_t si = 0; si < obj->sym_count; si++) {
            const LinkSym *s = &obj->syms[si];
            if (s->bind == STB_LOCAL || s->global_index < 0) {
                continue;
            }
            size_t gi = (size_t)s->global_index;
            if (gi >= ctx->globals.count) {
                rc = ELF_EXEC_ERR_BAD_ELF;
                goto fail;
            }
            obj->sym_to_out[si] = ctx->globals.items[gi].out_index;
        }
    }

    rc = buf_u8(&strtab, 0u);
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }
    uint32_t *name_offs = NULL;
    if (syms.count > 0u) {
        name_offs = (uint32_t *)calloc(syms.count, sizeof *name_offs);
        if (name_offs == NULL) {
            rc = ELF_EXEC_ERR_NOMEM;
            goto fail;
        }
    }
    for (size_t i = 0; i < syms.count; i++) {
        const OutSym *s = &syms.syms[i];
        uint32_t noff = 0u;
        if (s->name != NULL && s->name[0] != '\0') {
            if (strtab.len > (size_t)UINT32_MAX) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                break;
            }
            noff = (uint32_t)strtab.len;
            rc = buf_put(&strtab, s->name, strlen(s->name) + 1u);
            if (rc != ELF_EXEC_OK) {
                break;
            }
        }
        name_offs[i] = noff;
    }
    for (size_t i = 0; rc == ELF_EXEC_OK && i < syms.count; i++) {
        const OutSym *s = &syms.syms[i];
        uint8_t info = (uint8_t)((s->bind << 4) | (s->type & 0x0fu));
        rc = buf_u32(&symtab, name_offs[i]);
        if (rc == ELF_EXEC_OK) rc = buf_u8(&symtab, info);
        if (rc == ELF_EXEC_OK) rc = buf_u8(&symtab, s->other);
        if (rc == ELF_EXEC_OK) rc = buf_u16(&symtab, s->shndx);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&symtab, s->value);
        if (rc == ELF_EXEC_OK) rc = buf_u64(&symtab, s->size);
    }
    free(name_offs);
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }

    if (emit_versym) {
        for (size_t i = 0; i < syms.count; i++) {
            const OutSym *os = &syms.syms[i];
            uint16_t ver = 0u;
            if (os->has_ver_name && os->ver_name != NULL &&
                (verdef_buf.len > 0u || verneed_buf.len > 0u)) {
                uint16_t mapped = 0u;
                if (os->ver_is_need) {
                    mapped = verneed_find_ndx(&ctx->verneeds, os->ver_file,
                                              os->ver_name);
                } else {
                    mapped = verdef_find_ndx(&ctx->verdefs, os->ver_name);
                }
                if (mapped >= 2u) {
                    ver = (uint16_t)(mapped |
                                     (os->ver_hidden ? VERSYM_HIDDEN : 0u));
                } else if (os->has_version) {
                    ver = os->version;
                } else {
                    ver = (uint16_t)(os->bind == STB_LOCAL ? 0u : 1u);
                }
            } else if (os->has_version) {
                ver = os->version;
            } else if (os->bind == STB_LOCAL) {
                ver = 0u;
            } else {
                ver = 1u;
            }
            rc = buf_u16(&versym_buf, ver);
            if (rc != ELF_EXEC_OK) {
                break;
            }
        }
    }
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }

    /* Build .rela.<group> payloads for sections with relocations. */
    for (int g = 0; g < GRP_COUNT; g++) {
        const RelocVec *rv = &ctx->relocs[g];
        if (rv->count == 0u) {
            continue;
        }
        for (size_t ri = 0; rc == ELF_EXEC_OK && ri < rv->count; ri++) {
            const LinkReloc *rel = &rv->items[ri];
            uint32_t new_sym = 0;
            rc = obj_sym_to_out(&ctx->objs[rel->obj_index],
                                rel->sym_index, &new_sym);
            if (rc != ELF_EXEC_OK) {
                break;
            }
            uint64_t info =
                ((uint64_t)new_sym << 32) | (uint64_t)rel->type;
            uint64_t addend_bits = (uint64_t)rel->addend;
            const LinkSym *rsym =
                &ctx->objs[rel->obj_index].syms[rel->sym_index];
            if (rsym->bind == STB_LOCAL && rsym->type == STT_SECTION &&
                (rsym->group >= 0 || rsym->dbg_group >= 0)) {
                uint64_t sv = rsym->value;
                if (rsym->group == GRP_TBSS) {
                    sv -= tbss_base;
                }
                addend_bits += sv;
            }
            uint64_t roff = rel->offset;
            if (g == GRP_TBSS) {
                if (roff < tbss_base) {
                    rc = ELF_EXEC_ERR_BAD_ELF;
                    break;
                }
                roff -= tbss_base;
            }
            rc = buf_u64(&rela[g], roff);
            if (rc == ELF_EXEC_OK) rc = buf_u64(&rela[g], info);
            if (rc == ELF_EXEC_OK) rc = buf_u64(&rela[g], addend_bits);
        }
    }
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }
    /* Build .rela.<debug_*> payloads without applying relocations. */
    for (int dg = 0; dg < DBG_COUNT && rc == ELF_EXEC_OK; dg++) {
        if (!has_dbg_rela[dg]) {
            continue;
        }
        const RelocVec *rv = &ctx->dbg_relocs[dg];
        for (size_t ri = 0; rc == ELF_EXEC_OK && ri < rv->count; ri++) {
            const LinkReloc *rel = &rv->items[ri];
            uint32_t new_sym = 0;
            rc = obj_sym_to_out(&ctx->objs[rel->obj_index],
                                rel->sym_index, &new_sym);
            if (rc != ELF_EXEC_OK) {
                break;
            }
            uint64_t info =
                ((uint64_t)new_sym << 32) | (uint64_t)rel->type;
            uint64_t addend_bits = (uint64_t)rel->addend;
            const LinkSym *rsym =
                &ctx->objs[rel->obj_index].syms[rel->sym_index];
            if (rsym->bind == STB_LOCAL && rsym->type == STT_SECTION &&
                (rsym->group >= 0 || rsym->dbg_group >= 0)) {
                uint64_t sv = rsym->value;
                if (rsym->group == GRP_TBSS) {
                    sv -= tbss_base;
                }
                addend_bits += sv;
            }
            rc = buf_u64(&dbg_rela[dg], rel->offset);
            if (rc == ELF_EXEC_OK) rc = buf_u64(&dbg_rela[dg], info);
            if (rc == ELF_EXEC_OK) rc = buf_u64(&dbg_rela[dg], addend_bits);
        }
    }
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }

    rc = buf_u8(&shstr, 0u);
    if (rc != ELF_EXEC_OK) {
        goto fail;
    }
    const char *names[GRP_COUNT] = {
        ".text", ".rodata", ".data", ".bss", ".tdata", ".tbss",
        ".init_array", ".fini_array"
    };
    const char *rela_names[GRP_COUNT] = {
        ".rela.text", ".rela.rodata", ".rela.data", ".rela.bss",
        ".rela.tdata", ".rela.tbss", ".rela.init_array", ".rela.fini_array"
    };
    for (int g = 0; g < GRP_COUNT; g++) {
        if (sh_idx[g] != 0u) {
            rc = shstr_add(&shstr, names[g], &sh[sh_idx[g]].name);
            if (rc != ELF_EXEC_OK) goto fail;
        }
    }
    if ((rc = shstr_add(&shstr, ".symtab", &sh[symtab_sec].name)) != 0) goto fail;
    if ((rc = shstr_add(&shstr, ".strtab", &sh[strtab_sec].name)) != 0) goto fail;
    if ((rc = shstr_add(&shstr, ".shstrtab", &sh[shstr_sec].name)) != 0) goto fail;
    for (int g = 0; g < GRP_COUNT; g++) {
        if (has_rela[g]) {
            rc = shstr_add(&shstr, rela_names[g],
                           &sh[rela_sec_idx[g]].name);
            if (rc != ELF_EXEC_OK) goto fail;
        }
    }
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        if (dbg_sec[dg] != 0u) {
            rc = shstr_add(&shstr, dbg_section_name(dg),
                           &sh[dbg_sec[dg]].name);
            if (rc != ELF_EXEC_OK) goto fail;
        }
        if (has_dbg_rela[dg]) {
            char dname[64];
            int dn = snprintf(dname, sizeof dname, ".rela%s",
                              dbg_section_name(dg));
            if (dn <= 0 || (size_t)dn >= sizeof dname) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                goto fail;
            }
            rc = shstr_add(&shstr, dname, &sh[dbg_rela_sec[dg]].name);
            if (rc != ELF_EXEC_OK) goto fail;
        }
    }
    if (versym_sec != 0u) {
        if ((rc = shstr_add(&shstr, ".gnu.version",
                            &sh[versym_sec].name)) != 0) goto fail;
    }
    if (verdef_sec != 0u) {
        if ((rc = shstr_add(&shstr, verdef_name,
                            &sh[verdef_sec].name)) != 0) goto fail;
        if (verdef_str_sec != 0u &&
            (rc = shstr_add(&shstr, ".gnu.version_d.str",
                            &sh[verdef_str_sec].name)) != 0) goto fail;
    }
    if (verneed_sec != 0u) {
        if ((rc = shstr_add(&shstr, verneed_name,
                            &sh[verneed_sec].name)) != 0) goto fail;
        if (verneed_str_sec != 0u &&
            (rc = shstr_add(&shstr, ".gnu.version_r.str",
                            &sh[verneed_str_sec].name)) != 0) goto fail;
    }

    uint64_t align64[GRP_COUNT];
    for (int g = 0; g < GRP_COUNT; g++) {
        align64[g] = ctx->group_align[g] == 0u ? 1u : ctx->group_align[g];
    }
    sh[sh_idx[GRP_TEXT]].type = SHT_PROGBITS;
    sh[sh_idx[GRP_TEXT]].flags = SHF_ALLOC | SHF_EXECINSTR;
    sh[sh_idx[GRP_TEXT]].size = ctx->group_size[GRP_TEXT];
    sh[sh_idx[GRP_TEXT]].addralign = align64[GRP_TEXT];
    sh[sh_idx[GRP_RODATA]].type = SHT_PROGBITS;
    sh[sh_idx[GRP_RODATA]].flags = SHF_ALLOC;
    sh[sh_idx[GRP_RODATA]].size = ctx->group_size[GRP_RODATA];
    sh[sh_idx[GRP_RODATA]].addralign = align64[GRP_RODATA];
    sh[sh_idx[GRP_DATA]].type = SHT_PROGBITS;
    sh[sh_idx[GRP_DATA]].flags = SHF_ALLOC | SHF_WRITE;
    sh[sh_idx[GRP_DATA]].size = ctx->group_size[GRP_DATA];
    sh[sh_idx[GRP_DATA]].addralign = align64[GRP_DATA];
    sh[sh_idx[GRP_BSS]].type = SHT_NOBITS;
    sh[sh_idx[GRP_BSS]].flags = SHF_ALLOC | SHF_WRITE;
    sh[sh_idx[GRP_BSS]].size = ctx->group_size[GRP_BSS];
    sh[sh_idx[GRP_BSS]].addralign = align64[GRP_BSS];
    if (have_tdata) {
        uint32_t i = sh_idx[GRP_TDATA];
        sh[i].type = SHT_PROGBITS;
        sh[i].flags = SHF_ALLOC | SHF_WRITE | SHF_TLS;
        sh[i].size = tdata_size64;
        sh[i].addralign = align64[GRP_TDATA];
    }
    if (have_tbss) {
        uint32_t i = sh_idx[GRP_TBSS];
        sh[i].type = SHT_NOBITS;
        sh[i].flags = SHF_ALLOC | SHF_WRITE | SHF_TLS;
        sh[i].size = tbss_size64;
        sh[i].addralign = align64[GRP_TBSS];
    }
    if (have_init_arr) {
        uint32_t i = sh_idx[GRP_INIT_ARRAY];
        sh[i].type = SHT_INIT_ARRAY;
        sh[i].flags = SHF_ALLOC | SHF_WRITE;
        sh[i].size = init_arr_size64;
        sh[i].addralign = align64[GRP_INIT_ARRAY] < 8u ? 8u
                                                       : align64[GRP_INIT_ARRAY];
        sh[i].entsize = 8u;
    }
    if (have_fini_arr) {
        uint32_t i = sh_idx[GRP_FINI_ARRAY];
        sh[i].type = SHT_FINI_ARRAY;
        sh[i].flags = SHF_ALLOC | SHF_WRITE;
        sh[i].size = fini_arr_size64;
        sh[i].addralign = align64[GRP_FINI_ARRAY] < 8u ? 8u
                                                       : align64[GRP_FINI_ARRAY];
        sh[i].entsize = 8u;
    }
    sh[symtab_sec].type = SHT_SYMTAB;
    sh[symtab_sec].size = (uint64_t)symtab.len;
    sh[symtab_sec].link = strtab_sec;
    sh[symtab_sec].info = (uint32_t)local_count;
    sh[symtab_sec].addralign = 8u;
    sh[symtab_sec].entsize = ELF_SYM_SIZE;
    sh[strtab_sec].type = SHT_STRTAB;
    sh[strtab_sec].size = (uint64_t)strtab.len;
    sh[strtab_sec].addralign = 1u;
    sh[shstr_sec].type = SHT_STRTAB;
    sh[shstr_sec].size = (uint64_t)shstr.len;
    sh[shstr_sec].addralign = 1u;
    if (versym_sec != 0u) {
        sh[versym_sec].type = SHT_GNU_VERSYM;
        sh[versym_sec].flags = SHF_ALLOC;
        sh[versym_sec].size = (uint64_t)versym_buf.len;
        sh[versym_sec].link = symtab_sec;
        sh[versym_sec].addralign = 2u;
        sh[versym_sec].entsize = 2u;
    }
    if (verdef_sec != 0u) {
        sh[verdef_sec].type = SHT_GNU_VERDEF;
        sh[verdef_sec].flags = SHF_ALLOC;
        sh[verdef_sec].size = (uint64_t)verdef_buf.len;
        sh[verdef_sec].link = verdef_str_sec != 0u ? verdef_str_sec
                                                     : strtab_sec;
        sh[verdef_sec].info = verdef_cnt;
        sh[verdef_sec].addralign = 4u;
        if (verdef_str_sec != 0u) {
            sh[verdef_str_sec].type = SHT_STRTAB;
            sh[verdef_str_sec].size = (uint64_t)verdef_str_buf.len;
            sh[verdef_str_sec].addralign = 1u;
        }
    }
    if (verneed_sec != 0u) {
        sh[verneed_sec].type = SHT_GNU_VERNEED;
        sh[verneed_sec].flags = SHF_ALLOC;
        sh[verneed_sec].size = (uint64_t)verneed_buf.len;
        sh[verneed_sec].link = verneed_str_sec != 0u ? verneed_str_sec
                                                      : strtab_sec;
        sh[verneed_sec].info = verneed_cnt;
        sh[verneed_sec].addralign = 4u;
        if (verneed_str_sec != 0u) {
            sh[verneed_str_sec].type = SHT_STRTAB;
            sh[verneed_str_sec].size = (uint64_t)verneed_str_buf.len;
            sh[verneed_str_sec].addralign = 1u;
        }
    }
    for (int g = 0; g < GRP_COUNT; g++) {
        if (!has_rela[g]) {
            continue;
        }
        uint32_t idx = rela_sec_idx[g];
        sh[idx].type = SHT_RELA;
        sh[idx].flags = SHF_INFO_LINK;
        sh[idx].size = (uint64_t)rela[g].len;
        sh[idx].link = symtab_sec;
        sh[idx].info = sh_idx[g];
        sh[idx].addralign = 8u;
        sh[idx].entsize = ELF_RELA_SIZE;
    }
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        if (dbg_sec[dg] != 0u) {
            uint32_t idx = dbg_sec[dg];
            sh[idx].type = SHT_PROGBITS;
            sh[idx].flags = 0u;
            sh[idx].size = (uint64_t)dbg_buf[dg].len;
            sh[idx].addralign = dbg_section_align(dg);
        }
        if (has_dbg_rela[dg]) {
            uint32_t idx = dbg_rela_sec[dg];
            sh[idx].type = SHT_RELA;
            sh[idx].flags = SHF_INFO_LINK;
            sh[idx].size = (uint64_t)dbg_rela[dg].len;
            sh[idx].link = symtab_sec;
            sh[idx].info = dbg_sec[dg];
            sh[idx].addralign = 8u;
            sh[idx].entsize = ELF_RELA_SIZE;
        }
    }

    uint64_t cursor = ELF_HDR_SIZE;
    const int data_groups[6] = {
        GRP_TEXT, GRP_RODATA, GRP_DATA, GRP_TDATA,
        GRP_INIT_ARRAY, GRP_FINI_ARRAY
    };
    for (int k = 0; k < 6; k++) {
        int g = data_groups[k];
        if (sh_idx[g] == 0u) {
            continue;
        }
        uint32_t si = sh_idx[g];
        rc = align_up_u64(cursor, sh[si].addralign, &cursor);
        if (rc != ELF_EXEC_OK) goto fail;
        sh[si].offset = cursor;
        if (sh[si].size > UINT64_MAX - cursor) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
            goto fail;
        }
        cursor += sh[si].size;
    }
    {
        uint32_t bi = sh_idx[GRP_BSS];
        rc = align_up_u64(cursor, sh[bi].addralign, &cursor);
        if (rc != ELF_EXEC_OK) goto fail;
        sh[bi].offset = cursor;
    }
    if (have_tbss) {
        uint32_t bi = sh_idx[GRP_TBSS];
        rc = align_up_u64(cursor, sh[bi].addralign, &cursor);
        if (rc != ELF_EXEC_OK) goto fail;
        sh[bi].offset = cursor;
    }
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        if (dbg_sec[dg] == 0u) {
            continue;
        }
        uint32_t si = dbg_sec[dg];
        rc = align_up_u64(cursor, sh[si].addralign, &cursor);
        if (rc != ELF_EXEC_OK) goto fail;
        sh[si].offset = cursor;
        if (sh[si].size > UINT64_MAX - cursor) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
            goto fail;
        }
        cursor += sh[si].size;
    }
    rc = align_up_u64(cursor, 8u, &cursor);
    if (rc != ELF_EXEC_OK) goto fail;
    sh[symtab_sec].offset = cursor;
    if (sh[symtab_sec].size > UINT64_MAX - cursor) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto fail;
    }
    cursor += sh[symtab_sec].size;
    sh[strtab_sec].offset = cursor;
    if (sh[strtab_sec].size > UINT64_MAX - cursor) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto fail;
    }
    cursor += sh[strtab_sec].size;
    sh[shstr_sec].offset = cursor;
    if (sh[shstr_sec].size > UINT64_MAX - cursor) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto fail;
    }
    cursor += sh[shstr_sec].size;
    {
        uint32_t vsecs[5] = { versym_sec, verdef_sec, verdef_str_sec,
                              verneed_sec, verneed_str_sec };
        for (int vi = 0; vi < 5; vi++) {
            uint32_t si = vsecs[vi];
            if (si == 0u) {
                continue;
            }
            rc = align_up_u64(cursor, sh[si].addralign, &cursor);
            if (rc != ELF_EXEC_OK) goto fail;
            sh[si].offset = cursor;
            if (sh[si].size > UINT64_MAX - cursor) {
                rc = ELF_EXEC_ERR_TOO_LARGE;
                goto fail;
            }
            cursor += sh[si].size;
        }
    }
    for (int g = 0; g < GRP_COUNT; g++) {
        if (!has_rela[g]) {
            continue;
        }
        uint32_t idx = rela_sec_idx[g];
        rc = align_up_u64(cursor, 8u, &cursor);
        if (rc != ELF_EXEC_OK) goto fail;
        sh[idx].offset = cursor;
        if (sh[idx].size > UINT64_MAX - cursor) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
            goto fail;
        }
        cursor += sh[idx].size;
    }
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        if (!has_dbg_rela[dg]) {
            continue;
        }
        uint32_t idx = dbg_rela_sec[dg];
        rc = align_up_u64(cursor, 8u, &cursor);
        if (rc != ELF_EXEC_OK) goto fail;
        sh[idx].offset = cursor;
        if (sh[idx].size > UINT64_MAX - cursor) {
            rc = ELF_EXEC_ERR_TOO_LARGE;
            goto fail;
        }
        cursor += sh[idx].size;
    }
    uint64_t shoff64 = 0;
    rc = align_up_u64(cursor, 8u, &shoff64);
    if (rc != ELF_EXEC_OK) goto fail;
    uint64_t total64 = 0;
    rc = add_u64(shoff64, (uint64_t)shnum * (uint64_t)ELF_SHDR_SIZE,
                 &total64);
    if (rc != ELF_EXEC_OK || total64 > (uint64_t)SIZE_MAX) {
        rc = ELF_EXEC_ERR_TOO_LARGE;
        goto fail;
    }

    Buf out = { NULL, 0u, 0u };
    uint8_t ident[16] = { 0x7fu, 'E', 'L', 'F', 2u, 1u, 1u, 0u };
    rc = buf_put(&out, ident, sizeof ident);
    if (rc == ELF_EXEC_OK) rc = buf_u16(&out, (uint16_t)ET_REL);
    if (rc == ELF_EXEC_OK) {
        rc = buf_u16(&out, ctx->arch == (int)EM_AARCH64
                              ? (uint16_t)EM_AARCH64
                              : (ctx->arch == (int)EM_RISCV
                                     ? (uint16_t)EM_RISCV
                                     : (uint16_t)EM_X86_64));
    }
    if (rc == ELF_EXEC_OK) rc = buf_u32(&out, 1u);
    if (rc == ELF_EXEC_OK) rc = buf_u64(&out, 0u);
    if (rc == ELF_EXEC_OK) rc = buf_u64(&out, 0u);
    if (rc == ELF_EXEC_OK) rc = buf_u64(&out, shoff64);
    if (rc == ELF_EXEC_OK) rc = buf_u32(&out, 0u);
    if (rc == ELF_EXEC_OK) rc = buf_u16(&out, (uint16_t)ELF_HDR_SIZE);
    if (rc == ELF_EXEC_OK) rc = buf_u16(&out, 0u);
    if (rc == ELF_EXEC_OK) rc = buf_u16(&out, 0u);
    if (rc == ELF_EXEC_OK) rc = buf_u16(&out, (uint16_t)ELF_SHDR_SIZE);
    if (rc == ELF_EXEC_OK) rc = buf_u16(&out, (uint16_t)shnum);
    if (rc == ELF_EXEC_OK) rc = buf_u16(&out, (uint16_t)shstr_sec);
    for (int k = 0; rc == ELF_EXEC_OK && k < 4; k++) {
        int g = data_groups[k];
        if (sh_idx[g] == 0u) {
            continue;
        }
        uint32_t si = sh_idx[g];
        rc = buf_pad_to(&out, sh[si].offset);
        if (rc == ELF_EXEC_OK && sh[si].size > 0u) {
            rc = buf_put(&out, gbuf[g], (size_t)sh[si].size);
        }
    }
    for (int dg = 0; rc == ELF_EXEC_OK && dg < DBG_COUNT; dg++) {
        if (dbg_sec[dg] == 0u) {
            continue;
        }
        uint32_t si = dbg_sec[dg];
        rc = buf_pad_to(&out, sh[si].offset);
        if (rc == ELF_EXEC_OK && sh[si].size > 0u) {
            rc = buf_put(&out, dbg_buf[dg].data, (size_t)sh[si].size);
        }
    }
    if (rc == ELF_EXEC_OK) rc = buf_pad_to(&out, sh[symtab_sec].offset);
    if (rc == ELF_EXEC_OK) rc = buf_put(&out, symtab.data, symtab.len);
    if (rc == ELF_EXEC_OK) rc = buf_pad_to(&out, sh[strtab_sec].offset);
    if (rc == ELF_EXEC_OK) rc = buf_put(&out, strtab.data, strtab.len);
    if (rc == ELF_EXEC_OK) rc = buf_pad_to(&out, sh[shstr_sec].offset);
    if (rc == ELF_EXEC_OK) rc = buf_put(&out, shstr.data, shstr.len);
    if (rc == ELF_EXEC_OK && versym_sec != 0u) {
        rc = buf_pad_to(&out, sh[versym_sec].offset);
        if (rc == ELF_EXEC_OK) {
            rc = buf_put(&out, versym_buf.data, versym_buf.len);
        }
    }
    if (rc == ELF_EXEC_OK && verdef_sec != 0u) {
        rc = buf_pad_to(&out, sh[verdef_sec].offset);
        if (rc == ELF_EXEC_OK) {
            rc = buf_put(&out, verdef_buf.data, verdef_buf.len);
        }
        if (rc == ELF_EXEC_OK && verdef_str_sec != 0u) {
            rc = buf_pad_to(&out, sh[verdef_str_sec].offset);
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, verdef_str_buf.data, verdef_str_buf.len);
            }
        }
    }
    if (rc == ELF_EXEC_OK && verneed_sec != 0u) {
        rc = buf_pad_to(&out, sh[verneed_sec].offset);
        if (rc == ELF_EXEC_OK) {
            rc = buf_put(&out, verneed_buf.data, verneed_buf.len);
        }
        if (rc == ELF_EXEC_OK && verneed_str_sec != 0u) {
            rc = buf_pad_to(&out, sh[verneed_str_sec].offset);
            if (rc == ELF_EXEC_OK) {
                rc = buf_put(&out, verneed_str_buf.data, verneed_str_buf.len);
            }
        }
    }
    for (int g = 0; rc == ELF_EXEC_OK && g < GRP_COUNT; g++) {
        if (!has_rela[g]) {
            continue;
        }
        uint32_t idx = rela_sec_idx[g];
        rc = buf_pad_to(&out, sh[idx].offset);
        if (rc == ELF_EXEC_OK) {
            rc = buf_put(&out, rela[g].data, rela[g].len);
        }
    }
    for (int dg = 0; rc == ELF_EXEC_OK && dg < DBG_COUNT; dg++) {
        if (!has_dbg_rela[dg]) {
            continue;
        }
        uint32_t idx = dbg_rela_sec[dg];
        rc = buf_pad_to(&out, sh[idx].offset);
        if (rc == ELF_EXEC_OK) {
            rc = buf_put(&out, dbg_rela[dg].data, dbg_rela[dg].len);
        }
    }
    if (rc == ELF_EXEC_OK) rc = buf_pad_to(&out, shoff64);
    for (uint32_t i = 0; rc == ELF_EXEC_OK && i < shnum; i++) {
        rc = buf_shdr(&out, &sh[i]);
    }
    if (rc == ELF_EXEC_OK && (uint64_t)out.len != total64) {
        rc = ELF_EXEC_ERR_INVALID;
    }
    if (rc != ELF_EXEC_OK) {
        buf_free(&out);
        goto fail;
    }
    *out_buf = out.data;
    *out_len = out.len;

fail:
    buf_free(&versym_buf);
    buf_free(&verdef_buf);
    buf_free(&verdef_str_buf);
    buf_free(&verneed_buf);
    buf_free(&verneed_str_buf);
    buf_free(&shstr);
    for (int g = 0; g < GRP_COUNT; g++) {
        buf_free(&rela[g]);
    }
    for (int dg = 0; dg < DBG_COUNT; dg++) {
        buf_free(&dbg_rela[dg]);
        buf_free(&dbg_buf[dg]);
    }
    buf_free(&symtab);
    buf_free(&strtab);
    outsym_free(&syms);
    for (int g = 0; g < GRP_COUNT; g++) {
        free(gbuf[g]);
    }
    return rc;
}

/* --------------------------------------------------------------------- */
/* Public linker entry points                                             */
/* --------------------------------------------------------------------- */

int elf_link(const ElfLinkObject *objects, size_t object_count,
             const ElfLinkOptions *options, uint8_t **out_buf,
             size_t *out_len)
{
    if (out_buf != NULL) {
        *out_buf = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0u;
    }
    if (out_buf == NULL || out_len == NULL || objects == NULL ||
        object_count == 0u) {
        return ELF_EXEC_ERR_INVALID;
    }
    ElfLinkOptions defaults;
    memset(&defaults, 0, sizeof defaults);
    const ElfLinkOptions *opts = options == NULL ? &defaults : options;
    if (opts->error_info != NULL) {
        memset(opts->error_info, 0, sizeof *opts->error_info);
    }
    if (opts->output_kind != ELF_LINK_OUTPUT_EXECUTABLE &&
        opts->output_kind != ELF_LINK_OUTPUT_RELOCATABLE &&
        opts->output_kind != ELF_LINK_OUTPUT_PIE &&
        opts->output_kind != ELF_LINK_OUTPUT_SHARED &&
        opts->output_kind != ELF_LINK_OUTPUT_DYNAMIC &&
        opts->output_kind != ELF_LINK_OUTPUT_DYNAMIC_PIE) {
        return ELF_EXEC_ERR_INVALID;
    }
    if ((opts->output_kind == ELF_LINK_OUTPUT_PIE ||
         opts->output_kind == ELF_LINK_OUTPUT_SHARED ||
         opts->output_kind == ELF_LINK_OUTPUT_DYNAMIC_PIE) &&
        opts->base_vaddr != 0u) {
        return ELF_EXEC_ERR_INVALID;
    }
    if (opts->script_symbol_count != 0u && opts->script_symbols == NULL) {
        return ELF_EXEC_ERR_INVALID;
    }
    if ((opts->soname != NULL || opts->rpath != NULL ||
         opts->runpath != NULL) &&
        opts->output_kind != ELF_LINK_OUTPUT_SHARED &&
        opts->output_kind != ELF_LINK_OUTPUT_DYNAMIC &&
        opts->output_kind != ELF_LINK_OUTPUT_DYNAMIC_PIE) {
        if (opts->error_info != NULL) {
            opts->error_info->detail =
                "DT_SONAME/DT_RPATH/DT_RUNPATH require shared or dynamic "
                "output";
        }
        return ELF_EXEC_ERR_INVALID;
    }
    ElfArchiveExpansion expansion;
    int exp_rc = elf_expand_archives(objects, object_count, opts, &expansion);
    if (exp_rc != ELF_EXEC_OK) {
        return exp_rc;
    }
    if (expansion.owned != NULL) {
        int rrc = elf_link(expansion.owned, expansion.count, opts, out_buf,
                           out_len);
        free(expansion.owned);
        return rrc;
    }
    LinkCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.obj_count = object_count;
    ctx.objs = (LinkObj *)calloc(object_count, sizeof(LinkObj));
    if (ctx.objs == NULL) {
        return ELF_EXEC_ERR_NOMEM;
    }
    int rc = ELF_EXEC_OK;
    for (size_t i = 0; i < object_count; i++) {
        rc = parse_object(&ctx, &objects[i], &ctx.objs[i], opts);
        if (rc != ELF_EXEC_OK) {
            ctx_free(&ctx);
            return rc;
        }
    }
    if (rc == ELF_EXEC_OK) {
        rc = finalize_tls_layout(&ctx);
    }
    if (rc == ELF_EXEC_OK) {
        for (size_t i = 0; i < opts->script_symbol_count; i++) {
            const ElfLinkScriptSymbol *ss = &opts->script_symbols[i];
            if (ss->name == NULL || ss->name[0] == '\0') {
                rc = ELF_EXEC_ERR_INVALID;
                break;
            }
            size_t gi = 0;
            rc = global_get_or_add(&ctx, ss->name, STB_GLOBAL, STT_NOTYPE,
                                   0u, &gi);
            if (rc != ELF_EXEC_OK) {
                break;
            }
            GlobalSym *g = &ctx.globals.items[gi];
            if (g->defined && ss->provide) {
                continue;
            }
            g->defined = 1;
            g->is_common = 0;
            g->kind = 2; /* absolute */
            g->group = -1;
            g->value = ss->value;
            g->size = 0u;
            g->def_bind = STB_GLOBAL;
            g->def_obj = SIZE_MAX;
            g->def_section = UINT32_MAX;
            g->alive = 1u;
        }
    }
    if (rc == ELF_EXEC_OK) {
        rc = allocate_commons(&ctx);
    }
    if (rc == ELF_EXEC_OK &&
        opts->output_kind != ELF_LINK_OUTPUT_RELOCATABLE) {
        resolve_versioned_globals(&ctx);
    }
    if (rc == ELF_EXEC_OK) {
        rc = parse_relocations(&ctx, opts);
    }
    if (rc == ELF_EXEC_OK) {
        if (opts->output_kind == ELF_LINK_OUTPUT_RELOCATABLE) {
            int do_gc = (opts->link_flags & ELF_LINK_FLAG_GC_SECTIONS) != 0u;
            int do_icf = (opts->link_flags & ELF_LINK_FLAG_ICF_SECTIONS) != 0u;
            if (do_gc || do_icf) {
                rc = sections_pass(&ctx, opts, NULL, 0, 1, do_gc, do_icf);
            }
            if (rc == ELF_EXEC_OK) {
                rc = link_relocatable(&ctx, out_buf, out_len);
            }
        } else if (opts->output_kind == ELF_LINK_OUTPUT_SHARED) {
            rc = link_shared(&ctx, opts, out_buf, out_len);
        } else if (opts->output_kind == ELF_LINK_OUTPUT_DYNAMIC) {
            rc = link_dynamic(&ctx, opts, out_buf, out_len);
        } else if (opts->output_kind == ELF_LINK_OUTPUT_DYNAMIC_PIE) {
            rc = link_dynamic_pie(&ctx, opts, out_buf, out_len);
        } else {
            rc = link_executable(&ctx, opts, out_buf, out_len);
        }
    }
    ctx_free(&ctx);
    return rc;
}

int elf_link_executable(const ElfLinkObject *objects, size_t object_count,
                        const ElfLinkOptions *options, uint8_t **out_buf,
                        size_t *out_len)
{
    ElfLinkOptions opts;
    if (options != NULL) {
        opts = *options;
    } else {
        memset(&opts, 0, sizeof opts);
    }
    opts.output_kind = ELF_LINK_OUTPUT_EXECUTABLE;
    return elf_link(objects, object_count, &opts, out_buf, out_len);
}

int elf_link_relocatable(const ElfLinkObject *objects, size_t object_count,
                         const ElfLinkOptions *options, uint8_t **out_buf,
                         size_t *out_len)
{
    ElfLinkOptions opts;
    if (options != NULL) {
        opts = *options;
    } else {
        memset(&opts, 0, sizeof opts);
    }
    opts.output_kind = ELF_LINK_OUTPUT_RELOCATABLE;
    return elf_link(objects, object_count, &opts, out_buf, out_len);
}

int elf_link_pie(const ElfLinkObject *objects, size_t object_count,
                 const ElfLinkOptions *options, uint8_t **out_buf,
                 size_t *out_len)
{
    ElfLinkOptions opts;
    if (options != NULL) {
        opts = *options;
    } else {
        memset(&opts, 0, sizeof opts);
    }
    opts.output_kind = ELF_LINK_OUTPUT_PIE;
    opts.base_vaddr = 0u;
    return elf_link(objects, object_count, &opts, out_buf, out_len);
}

int elf_link_shared(const ElfLinkObject *objects, size_t object_count,
                    const ElfLinkOptions *options, uint8_t **out_buf,
                    size_t *out_len)
{
    ElfLinkOptions opts;
    if (options != NULL) {
        opts = *options;
    } else {
        memset(&opts, 0, sizeof opts);
    }
    opts.output_kind = ELF_LINK_OUTPUT_SHARED;
    opts.base_vaddr = 0u;
    return elf_link(objects, object_count, &opts, out_buf, out_len);
}

int elf_link_dynamic(const ElfLinkObject *objects, size_t object_count,
                     const ElfLinkOptions *options, uint8_t **out_buf,
                     size_t *out_len)
{
    ElfLinkOptions opts;
    if (options != NULL) {
        opts = *options;
    } else {
        memset(&opts, 0, sizeof opts);
    }
    opts.output_kind = ELF_LINK_OUTPUT_DYNAMIC;
    return elf_link(objects, object_count, &opts, out_buf, out_len);
}

int elf_link_dynamic_pie(const ElfLinkObject *objects, size_t object_count,
                         const ElfLinkOptions *options, uint8_t **out_buf,
                         size_t *out_len)
{
    ElfLinkOptions opts;
    if (options != NULL) {
        opts = *options;
    } else {
        memset(&opts, 0, sizeof opts);
    }
    opts.output_kind = ELF_LINK_OUTPUT_DYNAMIC_PIE;
    opts.base_vaddr = 0u;
    return elf_link(objects, object_count, &opts, out_buf, out_len);
}
