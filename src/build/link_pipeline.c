/*
 * link_pipeline.c — CLI-ready linker pipeline around the built-in static
 * ELF64 x86-64 linker (src/backend/elf_exec.{h,c}).
 *
 * In addition to mapping LangLinkOptions onto ElfLinkOptions, this module:
 *   - preflights input objects so structural errors are tied to a specific
 *     input and carry a useful message;
 *   - enriches linker failures with symbol-level diagnostics (undefined
 *     symbols, duplicate strong definitions, missing entry points,
 *     unsupported relocation types);
 *   - reads object files and installs outputs atomically (temp file in the
 *     destination directory, fsync, rename).
 *
 * The references to elf_link/elf_exec_free are weak on GCC/Clang so that
 * build targets which compile the src/build sources without
 * src/backend/elf_exec.c (for example the IR unit-test binary) still link;
 * in that configuration
 * link calls fail cleanly with LANG_LINK_ERR_UNAVAILABLE.  The main `lang`
 * binary and the dedicated linker tests link elf_exec.c and get the real
 * implementation.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "link_pipeline.h"

#include "../backend/elf_exec.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif

#if defined(__GNUC__) || defined(__clang__)
#pragma weak elf_link
#pragma weak elf_exec_free
#define LANG_LINK_WEAK_LINKER 1
#endif

#if defined(__GNUC__) || defined(__clang__)
#define LANG_LINK_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define LANG_LINK_PRINTF(a, b)
#endif

#define LP_MAX_DIAG_PER_KIND 32u
#define LP_MAX_INPUT_SIZE (256u * 1024u * 1024u)
#define LP_ELF_HDR_SIZE 64u
#define LP_ELF_SHDR_SIZE 64u
#define LP_ELF_SYM_SIZE 24u
#define LP_ELF_RELA_SIZE 24u
#define LP_ELF_REL_SIZE 16u
#define LP_ET_REL 1u
#define LP_ET_DYN 3u
#define LP_EM_X86_64 62u
#define LP_EM_AARCH64 183u
#define LP_EM_RISCV 243u
#define LP_PT_LOAD 1u
#define LP_PT_DYNAMIC 2u
#define LP_DT_NULL 0u
#define LP_DT_NEEDED 1u
#define LP_DT_STRTAB 5u
#define LP_DT_STRSZ 10u
#define LP_DT_SONAME 14u
#define LP_DT_VERDEF 0x6ffffffcu
#define LP_DT_VERDEFNUM 0x6ffffffdu
#define LP_VER_FLG_BASE 1u
#define LP_DYN_SIZE 16u
#define LP_PHDR_SIZE 56u
#define LP_SHT_PROGBITS 1u
#define LP_SHT_SYMTAB 2u
#define LP_SHT_STRTAB 3u
#define LP_SHT_RELA 4u
#define LP_SHT_NOBITS 8u
#define LP_SHT_REL 9u
#define LP_SHT_INIT_ARRAY 14u
#define LP_SHT_FINI_ARRAY 15u
#define LP_SHT_GNU_VERDEF 0x6ffffffdu
#define LP_SHT_GNU_VERNEED 0x6ffffffeu
#define LP_SHT_GNU_VERSYM 0x6fffffffu
#define LP_SHN_UNDEF 0u
#define LP_SHN_ABS 0xfff1u
#define LP_SHN_COMMON 0xfff2u
#define LP_SHN_XINDEX 0xffffu
#define LP_STB_LOCAL 0u
#define LP_STB_GLOBAL 1u
#define LP_STB_WEAK 2u
#define LP_STB_GNU_UNIQUE 10u
#define LP_STT_SECTION 3u
#define LP_STT_GNU_IFUNC 10u
#define LP_R_X86_64_NONE 0u
#define LP_R_X86_64_64 1u
#define LP_R_X86_64_PC32 2u
#define LP_R_X86_64_PLT32 4u
#define LP_R_X86_64_GOTPCREL 9u
#define LP_R_X86_64_DTPMOD64 16u
#define LP_R_X86_64_DTPOFF64 17u
#define LP_R_X86_64_TPOFF64 18u
#define LP_R_X86_64_TLSGD 19u
#define LP_R_X86_64_TLSLD 20u
#define LP_R_X86_64_DTPOFF32 21u
#define LP_R_X86_64_GOTTPOFF 22u
#define LP_R_X86_64_TPOFF32 23u
#define LP_R_X86_64_GOTPC32_TLSDESC 34u
#define LP_R_X86_64_TLSDESC_CALL 35u
#define LP_R_X86_64_32 10u
#define LP_R_X86_64_32S 11u
#define LP_R_X86_64_PC64 24u
#define LP_R_X86_64_GOTPCRELX 41u
#define LP_R_X86_64_REX_GOTPCRELX 42u
#define LP_R_AARCH64_NONE 0u
#define LP_R_AARCH64_ABS64 257u
#define LP_R_AARCH64_ABS32 258u
#define LP_R_AARCH64_ABS16 259u
#define LP_R_AARCH64_PREL64 260u
#define LP_R_AARCH64_PREL32 261u
#define LP_R_AARCH64_PREL16 262u
#define LP_R_AARCH64_MOVW_UABS_G0 263u
#define LP_R_AARCH64_MOVW_UABS_G0_NC 264u
#define LP_R_AARCH64_MOVW_UABS_G1 265u
#define LP_R_AARCH64_MOVW_UABS_G1_NC 266u
#define LP_R_AARCH64_MOVW_UABS_G2 267u
#define LP_R_AARCH64_MOVW_UABS_G2_NC 268u
#define LP_R_AARCH64_MOVW_UABS_G3 269u
#define LP_R_AARCH64_MOVW_SABS_G0 270u
#define LP_R_AARCH64_MOVW_SABS_G1 271u
#define LP_R_AARCH64_MOVW_SABS_G2 272u
#define LP_R_AARCH64_LD_PREL_LO19 273u
#define LP_R_AARCH64_ADR_PREL_LO21 274u
#define LP_R_AARCH64_ADR_PREL_PG_HI21 275u
#define LP_R_AARCH64_ADR_PREL_PG_HI21_NC 276u
#define LP_R_AARCH64_ADD_ABS_LO12_NC 277u
#define LP_R_AARCH64_LDST8_ABS_LO12_NC 278u
#define LP_R_AARCH64_TSTBR14 279u
#define LP_R_AARCH64_CONDBR19 280u
#define LP_R_AARCH64_JUMP26 282u
#define LP_R_AARCH64_CALL26 283u
#define LP_R_AARCH64_LDST16_ABS_LO12_NC 284u
#define LP_R_AARCH64_LDST32_ABS_LO12_NC 285u
#define LP_R_AARCH64_LDST64_ABS_LO12_NC 286u
#define LP_R_AARCH64_LDST128_ABS_LO12_NC 299u
#define LP_R_AARCH64_TLSGD_ADR_PREL21 512u
#define LP_R_AARCH64_TLSGD_ADR_PAGE21 513u
#define LP_R_AARCH64_TLSGD_ADD_LO12_NC 514u
#define LP_R_AARCH64_TLSLD_ADR_PREL21 517u
#define LP_R_AARCH64_TLSLD_ADR_PAGE21 518u
#define LP_R_AARCH64_TLSLD_ADD_LO12_NC 519u
#define LP_R_AARCH64_TLSLD_LD_PREL19 522u
#define LP_R_AARCH64_TLSLD_ADD_DTPREL_HI12 528u
#define LP_R_AARCH64_TLSLD_ADD_DTPREL_LO12 529u
#define LP_R_AARCH64_TLSLD_ADD_DTPREL_LO12_NC 530u
#define LP_R_AARCH64_TLSLD_LDST8_DTPREL_LO12 531u
#define LP_R_AARCH64_TLSLD_LDST8_DTPREL_LO12_NC 532u
#define LP_R_AARCH64_TLSLD_LDST16_DTPREL_LO12 533u
#define LP_R_AARCH64_TLSLD_LDST16_DTPREL_LO12_NC 534u
#define LP_R_AARCH64_TLSLD_LDST32_DTPREL_LO12 535u
#define LP_R_AARCH64_TLSLD_LDST32_DTPREL_LO12_NC 536u
#define LP_R_AARCH64_TLSLD_LDST64_DTPREL_LO12 537u
#define LP_R_AARCH64_TLSLD_LDST64_DTPREL_LO12_NC 538u
#define LP_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21 541u
#define LP_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC 542u
#define LP_R_AARCH64_TLSIE_LD_GOTTPREL_PREL19 543u
#define LP_R_AARCH64_TLSLE_MOVW_TPREL_G2 544u
#define LP_R_AARCH64_TLSLE_MOVW_TPREL_G1 545u
#define LP_R_AARCH64_TLSLE_MOVW_TPREL_G1_NC 546u
#define LP_R_AARCH64_TLSLE_MOVW_TPREL_G0 547u
#define LP_R_AARCH64_TLSLE_MOVW_TPREL_G0_NC 548u
#define LP_R_AARCH64_TLSLE_ADD_TPREL_HI12 549u
#define LP_R_AARCH64_TLSLE_ADD_TPREL_LO12 550u
#define LP_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC 551u
#define LP_R_AARCH64_TLSLE_LDST8_TPREL_LO12 552u
#define LP_R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC 553u
#define LP_R_AARCH64_TLSLE_LDST16_TPREL_LO12 554u
#define LP_R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC 555u
#define LP_R_AARCH64_TLSLE_LDST32_TPREL_LO12 556u
#define LP_R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC 557u
#define LP_R_AARCH64_TLSLE_LDST64_TPREL_LO12 558u
#define LP_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC 559u
#define LP_R_AARCH64_TLSDESC_LD_PREL19 560u
#define LP_R_AARCH64_TLSDESC_ADR_PREL21 561u
#define LP_R_AARCH64_TLSDESC_ADR_PAGE21 562u
#define LP_R_AARCH64_TLSDESC_LD64_LO12 563u
#define LP_R_AARCH64_TLSDESC_ADD_LO12 564u
#define LP_R_AARCH64_TLSDESC_LDR 567u
#define LP_R_AARCH64_TLSDESC_ADD 568u
#define LP_R_AARCH64_TLSDESC_CALL 569u
#define LP_R_AARCH64_TLSLE_LDST128_TPREL_LO12 570u
#define LP_R_AARCH64_TLSLE_LDST128_TPREL_LO12_NC 571u
#define LP_R_AARCH64_TLSLD_LDST128_DTPREL_LO12 572u
#define LP_R_AARCH64_TLSLD_LDST128_DTPREL_LO12_NC 573u
#define LP_R_AARCH64_MOVW_PREL_G0 287u
#define LP_R_AARCH64_MOVW_PREL_G0_NC 288u
#define LP_R_AARCH64_MOVW_PREL_G1 289u
#define LP_R_AARCH64_MOVW_PREL_G1_NC 290u
#define LP_R_AARCH64_MOVW_PREL_G2 291u
#define LP_R_AARCH64_MOVW_PREL_G2_NC 292u
#define LP_R_AARCH64_MOVW_PREL_G3 293u
#define LP_R_AARCH64_GOTREL64 307u
#define LP_R_AARCH64_GOTREL32 308u
#define LP_R_AARCH64_GOT_LD_PREL19 309u
#define LP_R_AARCH64_ADR_GOT_PAGE 311u
#define LP_R_AARCH64_LD64_GOT_LO12_NC 312u
#define LP_R_AARCH64_LD64_GOTPAGE_LO15 313u
/* RISC-V relocation types used by preflight bounds checks. */
#define LP_R_RISCV_NONE 0u
#define LP_R_RISCV_32 1u
#define LP_R_RISCV_64 2u
#define LP_R_RISCV_RELATIVE 3u
#define LP_R_RISCV_COPY 4u
#define LP_R_RISCV_JUMP_SLOT 5u
#define LP_R_RISCV_TLS_DTPMOD32 6u
#define LP_R_RISCV_TLS_DTPMOD64 7u
#define LP_R_RISCV_TLS_DTPREL32 8u
#define LP_R_RISCV_TLS_DTPREL64 9u
#define LP_R_RISCV_TLS_TPREL32 10u
#define LP_R_RISCV_TLS_TPREL64 11u
#define LP_R_RISCV_TLSDESC 12u
#define LP_R_RISCV_BRANCH 16u
#define LP_R_RISCV_JAL 17u
#define LP_R_RISCV_CALL 18u
#define LP_R_RISCV_CALL_PLT 19u
#define LP_R_RISCV_GOT_HI20 20u
#define LP_R_RISCV_TLS_GOT_HI20 21u
#define LP_R_RISCV_TLS_GD_HI20 22u
#define LP_R_RISCV_PCREL_HI20 23u
#define LP_R_RISCV_PCREL_LO12_I 24u
#define LP_R_RISCV_PCREL_LO12_S 25u
#define LP_R_RISCV_HI20 26u
#define LP_R_RISCV_LO12_I 27u
#define LP_R_RISCV_LO12_S 28u
#define LP_R_RISCV_TPREL_HI20 29u
#define LP_R_RISCV_TPREL_LO12_I 30u
#define LP_R_RISCV_TPREL_LO12_S 31u
#define LP_R_RISCV_TPREL_ADD 32u
#define LP_R_RISCV_ADD8 33u
#define LP_R_RISCV_ADD16 34u
#define LP_R_RISCV_ADD32 35u
#define LP_R_RISCV_ADD64 36u
#define LP_R_RISCV_SUB8 37u
#define LP_R_RISCV_SUB16 38u
#define LP_R_RISCV_SUB32 39u
#define LP_R_RISCV_SUB64 40u
#define LP_R_RISCV_GOT32_PCREL 41u
#define LP_R_RISCV_ALIGN 43u
#define LP_R_RISCV_RVC_BRANCH 44u
#define LP_R_RISCV_RVC_JUMP 45u
#define LP_R_RISCV_RVC_LUI 46u
#define LP_R_RISCV_GPREL_I 47u
#define LP_R_RISCV_GPREL_S 48u
#define LP_R_RISCV_TPREL_I 49u
#define LP_R_RISCV_TPREL_S 50u
#define LP_R_RISCV_RELAX 51u
#define LP_R_RISCV_SUB6 52u
#define LP_R_RISCV_SET6 53u
#define LP_R_RISCV_SET8 54u
#define LP_R_RISCV_SET16 55u
#define LP_R_RISCV_SET32 56u
#define LP_R_RISCV_32_PCREL 57u
#define LP_R_RISCV_IRELATIVE 58u
#define LP_R_RISCV_PLT32 59u
#define LP_R_RISCV_SET_ULEB128 60u
#define LP_R_RISCV_SUB_ULEB128 61u
#define LP_R_RISCV_TLSDESC_HI20 62u
#define LP_R_RISCV_TLSDESC_LOAD_LO12 63u
#define LP_R_RISCV_TLSDESC_ADD_LO12 64u
#define LP_R_RISCV_TLSDESC_CALL 65u
#define LP_KNOWN_OPTIONS \
    ((unsigned)(LANG_LINK_OPT_SECTION_TABLE | \
                LANG_LINK_OPT_SYMBOL_TABLE | LANG_LINK_OPT_DEBUG_LINE))
#define LP_KNOWN_LINK_FLAGS                                             \
    ((unsigned)(LANG_LINK_FLAG_FORCE_PLT | LANG_LINK_FLAG_GC_SECTIONS | \
                LANG_LINK_FLAG_ICF | LANG_LINK_FLAG_LAZY_BIND | \
                LANG_LINK_FLAG_INTERPOSE))

enum {
    LP_GRP_NONE = -1,
    LP_GRP_TEXT = 0,
    LP_GRP_RODATA = 1,
    LP_GRP_DATA = 2,
    LP_GRP_BSS = 3,
    LP_GRP_TDATA = 4,
    LP_GRP_TBSS = 5
};

/* ---------------------------------------------------------------------- */
/* Public helpers                                                          */
/* ---------------------------------------------------------------------- */

void lang_link_options_init(LangLinkOptions *options) {
    if (options != NULL) {
        memset(options, 0, sizeof *options);
    }
}

const char *lang_link_error_name(int code) {
    switch (code) {
    case LANG_LINK_OK:
        return "ok";
    case LANG_LINK_ERR_INVALID:
        return "invalid";
    case LANG_LINK_ERR_NOMEM:
        return "nomem";
    case LANG_LINK_ERR_TOO_LARGE:
        return "too_large";
    case LANG_LINK_ERR_BAD_ELF:
        return "bad_elf";
    case LANG_LINK_ERR_UNSUPPORTED:
        return "unsupported";
    case LANG_LINK_ERR_UNDEFINED:
        return "undefined";
    case LANG_LINK_ERR_DUPLICATE:
        return "duplicate";
    case LANG_LINK_ERR_RELOC:
        return "reloc";
    case LANG_LINK_ERR_RANGE:
        return "range";
    case LANG_LINK_ERR_IO:
        return "io";
    case LANG_LINK_ERR_UNAVAILABLE:
        return "unavailable";
    default:
        return "unknown";
    }
}

const char *lang_link_error_message(int code) {
    switch (code) {
    case LANG_LINK_OK:
        return "success";
    case LANG_LINK_ERR_INVALID:
        return "invalid linker arguments or options";
    case LANG_LINK_ERR_NOMEM:
        return "out of memory";
    case LANG_LINK_ERR_TOO_LARGE:
        return "output image or input exceeds size limits";
    case LANG_LINK_ERR_BAD_ELF:
        return "malformed ELF64 relocatable object";
    case LANG_LINK_ERR_UNSUPPORTED:
        return "unsupported ELF or relocation construct";
    case LANG_LINK_ERR_UNDEFINED:
        return "unresolved strong symbol or missing entry point";
    case LANG_LINK_ERR_DUPLICATE:
        return "duplicate strong symbol definition";
    case LANG_LINK_ERR_RELOC:
        return "relocation overflow or invalid relocation target";
    case LANG_LINK_ERR_RANGE:
        return "symbol, section, or entry offset is out of range";
    case LANG_LINK_ERR_IO:
        return "input/output error";
    case LANG_LINK_ERR_UNAVAILABLE:
        return "built-in ELF static linker is not linked into this binary";
    default:
        return "unknown linker error";
    }
}

unsigned lang_link_default_file_mode(int output_kind) {
    return output_kind == LANG_LINK_OUTPUT_RELOCATABLE ? 0644u : 0755u;
}

/* ---------------------------------------------------------------------- */
/* Diagnostics                                                             */
/* ---------------------------------------------------------------------- */

static const char *lp_severity_name(int severity) {
    switch (severity) {
    case LANG_LINK_DIAG_NOTE:
        return "note";
    case LANG_LINK_DIAG_WARNING:
        return "warning";
    default:
        return "error";
    }
}

static void lp_json_string(FILE *out, const char *s) {
    (void)fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)s; *p != 0u; p++) {
        unsigned c = (unsigned)*p;
        switch (c) {
        case '"':
            (void)fputs("\\\"", out);
            break;
        case '\\':
            (void)fputs("\\\\", out);
            break;
        case '\b':
            (void)fputs("\\b", out);
            break;
        case '\f':
            (void)fputs("\\f", out);
            break;
        case '\n':
            (void)fputs("\\n", out);
            break;
        case '\r':
            (void)fputs("\\r", out);
            break;
        case '\t':
            (void)fputs("\\t", out);
            break;
        default:
            if (c < 0x20u) {
                (void)fprintf(out, "\\u%04x", c);
            } else {
                (void)fputc((int)c, out);
            }
            break;
        }
    }
    (void)fputc('"', out);
}

void lang_link_render_diagnostic(FILE *out, const LangLinkDiagnostic *diag,
                                 int json) {
    if (out == NULL || diag == NULL) {
        return;
    }
    const char *sev = lp_severity_name(diag->severity);
    const char *msg =
        diag->message != NULL ? diag->message : "(no diagnostic message)";
    if (json) {
        (void)fputs("{\"schema_version\":1,\"severity\":", out);
        lp_json_string(out, sev);
        (void)fprintf(out, ",\"code\":%d,\"code_name\":", diag->code);
        lp_json_string(out, lang_link_error_name(diag->code));
        (void)fputs(",\"object_index\":", out);
        if (diag->object_index == SIZE_MAX) {
            (void)fputs("null", out);
        } else {
            (void)fprintf(out, "%zu", diag->object_index);
        }
        (void)fputs(",\"object\":", out);
        if (diag->object_name != NULL) {
            lp_json_string(out, diag->object_name);
        } else {
            (void)fputs("null", out);
        }
        (void)fputs(",\"message\":", out);
        lp_json_string(out, msg);
        (void)fputs("}\n", out);
        return;
    }
    if (diag->object_name != NULL) {
        (void)fprintf(out, "lang: link: %s: %s: %s\n", diag->object_name, sev,
                      msg);
    } else if (diag->object_index != SIZE_MAX) {
        (void)fprintf(out, "lang: link: <input #%zu>: %s: %s\n",
                      diag->object_index, sev, msg);
    } else {
        (void)fprintf(out, "lang: link: %s: %s\n", sev, msg);
    }
}

static void lp_diag_emit(const LangLinkOptions *opts, int severity, int code,
                         size_t obj_index, const char *obj_name,
                         const char *fmt, ...) LANG_LINK_PRINTF(6, 7);

static void lp_diag_emit(const LangLinkOptions *opts, int severity, int code,
                         size_t obj_index, const char *obj_name,
                         const char *fmt, ...) {
    char stack_buf[512];
    char *heap_buf = NULL;
    const char *msg = stack_buf;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(stack_buf, sizeof stack_buf, fmt, ap);
    va_end(ap);
    if (n < 0) {
        msg = "internal diagnostic formatting error";
    } else if ((size_t)n >= sizeof stack_buf) {
        heap_buf = (char *)malloc((size_t)n + 1u);
        if (heap_buf != NULL) {
            va_start(ap, fmt);
            int m = vsnprintf(heap_buf, (size_t)n + 1u, fmt, ap);
            va_end(ap);
            if (m >= 0) {
                msg = heap_buf;
            }
        }
    }
    LangLinkDiagnostic diag;
    memset(&diag, 0, sizeof diag);
    diag.severity = severity;
    diag.code = code;
    diag.object_index = obj_index;
    diag.object_name = obj_name;
    diag.message = msg;
    if (opts != NULL && opts->on_diagnostic != NULL) {
        opts->on_diagnostic(opts->diag_user_data, &diag);
    } else {
        lang_link_render_diagnostic(stderr, &diag, 0);
    }
    free(heap_buf);
}

/* ---------------------------------------------------------------------- */
/* Option validation                                                       */
/* ---------------------------------------------------------------------- */

static int lp_validate_options(const LangLinkOptions *opts) {
    if (opts->output_kind != LANG_LINK_OUTPUT_EXECUTABLE &&
        opts->output_kind != LANG_LINK_OUTPUT_RELOCATABLE &&
        opts->output_kind != LANG_LINK_OUTPUT_PIE &&
        opts->output_kind != LANG_LINK_OUTPUT_SHARED &&
        opts->output_kind != LANG_LINK_OUTPUT_DYNAMIC &&
        opts->output_kind != LANG_LINK_OUTPUT_DYNAMIC_PIE) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL,
                     "invalid output kind %d (expected executable, "
                     "relocatable, pie, shared, dynamic or dynamic-pie)",
                     opts->output_kind);
        return LANG_LINK_ERR_INVALID;
    }
    if (opts->target_machine != LANG_LINK_MACHINE_ANY &&
        opts->target_machine != LANG_LINK_MACHINE_X86_64 &&
        opts->target_machine != LANG_LINK_MACHINE_AARCH64 &&
        opts->target_machine != LANG_LINK_MACHINE_RISCV64) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL,
                     "invalid target machine %d (expected 0, 62 x86-64, "
                     "183 AArch64, or 243 RISC-V)",
                     opts->target_machine);
        return LANG_LINK_ERR_INVALID;
    }
    if ((opts->output_kind == LANG_LINK_OUTPUT_PIE ||
         opts->output_kind == LANG_LINK_OUTPUT_SHARED ||
         opts->output_kind == LANG_LINK_OUTPUT_DYNAMIC_PIE) &&
        opts->base_vaddr != 0u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL,
                     "%s output requires base virtual address 0 (got 0x%llx)",
                     opts->output_kind == LANG_LINK_OUTPUT_PIE
                         ? "PIE"
                         : (opts->output_kind == LANG_LINK_OUTPUT_SHARED
                                ? "shared"
                                : "dynamic PIE"),
                     (unsigned long long)opts->base_vaddr);
        return LANG_LINK_ERR_INVALID;
    }
    if (opts->entry_mode != LANG_LINK_ENTRY_AUTO &&
        opts->entry_mode != LANG_LINK_ENTRY_SYMBOL &&
        opts->entry_mode != LANG_LINK_ENTRY_STARTUP_MAIN) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL, "invalid entry mode %d",
                     opts->entry_mode);
        return LANG_LINK_ERR_INVALID;
    }
    if ((opts->options & ~LP_KNOWN_OPTIONS) != 0u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL, "unknown linker option bits 0x%x",
                     opts->options & ~LP_KNOWN_OPTIONS);
        return LANG_LINK_ERR_INVALID;
    }
    if ((opts->link_flags & ~LP_KNOWN_LINK_FLAGS) != 0u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL, "unknown linker flag bits 0x%x",
                     opts->link_flags & ~LP_KNOWN_LINK_FLAGS);
        return LANG_LINK_ERR_INVALID;
    }
    if (opts->base_vaddr != 0u &&
        (opts->base_vaddr % (uint64_t)ELF_EXEC_PAGE_SIZE) != 0u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL,
                     "base virtual address 0x%llx is not page-aligned",
                     (unsigned long long)opts->base_vaddr);
        return LANG_LINK_ERR_INVALID;
    }
    if (opts->dynamic_linker != NULL && opts->dynamic_linker[0] == '\0') {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL, "dynamic linker path must not be empty");
        return LANG_LINK_ERR_INVALID;
    }
    if (opts->needed_library_count > 0u &&
        opts->needed_libraries == NULL) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL,
                     "needed library list is null but count is %zu",
                     opts->needed_library_count);
        return LANG_LINK_ERR_INVALID;
    }
    for (size_t i = 0u; i < opts->needed_library_count; i++) {
        if (opts->needed_libraries[i] == NULL ||
            opts->needed_libraries[i][0] == '\0') {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                         LANG_LINK_ERR_INVALID, SIZE_MAX, NULL,
                         "needed library #%zu is empty", i);
            return LANG_LINK_ERR_INVALID;
        }
    }
    if (opts->line_count > 0u && opts->lines == NULL) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL,
                     "line table is null but line count is %zu",
                     opts->line_count);
        return LANG_LINK_ERR_INVALID;
    }
    if (opts->soname != NULL || opts->rpath != NULL ||
        opts->runpath != NULL) {
        if (opts->output_kind != LANG_LINK_OUTPUT_SHARED &&
            opts->output_kind != LANG_LINK_OUTPUT_DYNAMIC &&
            opts->output_kind != LANG_LINK_OUTPUT_DYNAMIC_PIE) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                         LANG_LINK_ERR_INVALID, SIZE_MAX, NULL,
                         "--soname/--rpath/--runpath require shared or "
                         "dynamic output");
            return LANG_LINK_ERR_INVALID;
        }
        if (opts->soname != NULL && opts->soname[0] == '\0') {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                         LANG_LINK_ERR_INVALID, SIZE_MAX, NULL,
                         "--soname value must not be empty");
            return LANG_LINK_ERR_INVALID;
        }
        if (opts->rpath != NULL && opts->rpath[0] == '\0') {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                         LANG_LINK_ERR_INVALID, SIZE_MAX, NULL,
                         "--rpath value must not be empty");
            return LANG_LINK_ERR_INVALID;
        }
        if (opts->runpath != NULL && opts->runpath[0] == '\0') {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                         LANG_LINK_ERR_INVALID, SIZE_MAX, NULL,
                         "--runpath value must not be empty");
            return LANG_LINK_ERR_INVALID;
        }
        if (opts->rpath != NULL && opts->runpath != NULL) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                         LANG_LINK_ERR_INVALID, SIZE_MAX, NULL,
                         "--rpath and --runpath are mutually exclusive");
            return LANG_LINK_ERR_INVALID;
        }
    }
    if (opts->file_mode != 0u && (opts->file_mode & ~0777u) != 0u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL, "invalid output file mode 0%o",
                     opts->file_mode);
        return LANG_LINK_ERR_INVALID;
    }
    return LANG_LINK_OK;
}

static int lp_linker_available(void) {
#if defined(LANG_LINK_WEAK_LINKER)
    return elf_link != NULL;
#else
    return 1;
#endif
}

static int lp_map_elf_error(int rc) {
    switch (rc) {
    case ELF_EXEC_OK:
        return LANG_LINK_OK;
    case ELF_EXEC_ERR_INVALID:
        return LANG_LINK_ERR_INVALID;
    case ELF_EXEC_ERR_NOMEM:
        return LANG_LINK_ERR_NOMEM;
    case ELF_EXEC_ERR_TOO_LARGE:
        return LANG_LINK_ERR_TOO_LARGE;
    case ELF_EXEC_ERR_BAD_ELF:
        return LANG_LINK_ERR_BAD_ELF;
    case ELF_EXEC_ERR_UNSUPPORTED:
        return LANG_LINK_ERR_UNSUPPORTED;
    case ELF_EXEC_ERR_UNDEFINED:
        return LANG_LINK_ERR_UNDEFINED;
    case ELF_EXEC_ERR_DUPLICATE:
        return LANG_LINK_ERR_DUPLICATE;
    case ELF_EXEC_ERR_RELOC:
        return LANG_LINK_ERR_RELOC;
    case ELF_EXEC_ERR_RANGE:
        return LANG_LINK_ERR_RANGE;
    default:
        return LANG_LINK_ERR_INVALID;
    }
}

/* ---------------------------------------------------------------------- */
/* Small ELF64 preflight reader                                            */
/* ---------------------------------------------------------------------- */

typedef struct {
    uint32_t name;
    uint32_t type;
    uint64_t flags;
    uint64_t offset;
    uint64_t size;
    uint32_t link;
    uint32_t info;
    uint64_t align;
    uint64_t entsize;
} LpShdr;

typedef struct {
    const uint8_t *data;
    size_t size;
    const char *name;
    size_t index;
    uint64_t shoff;
    uint32_t shnum;
    uint32_t shstrndx;
    const uint8_t *shstr;
    size_t shstr_len;
    uint16_t machine;
} LpObject;

static uint16_t lp_rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}

static uint32_t lp_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t lp_rd64(const uint8_t *p) {
    return (uint64_t)lp_rd32(p) | ((uint64_t)lp_rd32(p + 4) << 32);
}

static int lp_is_power_of_two(uint64_t v) {
    return v != 0u && (v & (v - 1u)) == 0u;
}

static int lp_name_matches(const char *name, const char *base) {
    size_t n = strlen(base);
    if (strcmp(name, base) == 0) {
        return 1;
    }
    return strncmp(name, base, n) == 0 && name[n] == '.';
}

static int lp_section_group(const char *name, uint32_t type) {
    if ((type == LP_SHT_NOBITS || type == LP_SHT_PROGBITS) &&
        lp_name_matches(name, ".bss")) {
        return LP_GRP_BSS;
    }
    if (type == LP_SHT_PROGBITS && lp_name_matches(name, ".tdata")) {
        return LP_GRP_TDATA;
    }
    if (type == LP_SHT_NOBITS && lp_name_matches(name, ".tbss")) {
        return LP_GRP_TBSS;
    }
    if (type == LP_SHT_INIT_ARRAY || type == LP_SHT_FINI_ARRAY) {
        return LP_GRP_DATA;
    }
    if (type == LP_SHT_PROGBITS) {
        if (lp_name_matches(name, ".text")) {
            return LP_GRP_TEXT;
        }
        if (lp_name_matches(name, ".rodata")) {
            return LP_GRP_RODATA;
        }
        if (lp_name_matches(name, ".data") ||
            lp_name_matches(name, ".init_array") ||
            lp_name_matches(name, ".fini_array") ||
            lp_name_matches(name, ".ctors") ||
            lp_name_matches(name, ".dtors")) {
            return LP_GRP_DATA;
        }
    }
    return LP_GRP_NONE;
}

static uint64_t lp_reloc_width_x86(uint32_t type) {
    switch (type) {
    case LP_R_X86_64_64:
    case LP_R_X86_64_PC64:
    case LP_R_X86_64_DTPMOD64:
    case LP_R_X86_64_DTPOFF64:
    case LP_R_X86_64_TPOFF64:
        return 8u;
    case LP_R_X86_64_PC32:
    case LP_R_X86_64_PLT32:
    case LP_R_X86_64_GOTPCREL:
    case LP_R_X86_64_32:
    case LP_R_X86_64_32S:
    case LP_R_X86_64_GOTPCRELX:
    case LP_R_X86_64_REX_GOTPCRELX:
    case LP_R_X86_64_TLSGD:
    case LP_R_X86_64_TLSLD:
    case LP_R_X86_64_DTPOFF32:
    case LP_R_X86_64_GOTTPOFF:
    case LP_R_X86_64_TPOFF32:
    case LP_R_X86_64_GOTPC32_TLSDESC:
        return 4u;
    case LP_R_X86_64_TLSDESC_CALL:
        return 1u;
    default:
        return 0u;
    }
}

static uint64_t lp_reloc_width_arm64(uint32_t type) {
    switch (type) {
    case LP_R_AARCH64_NONE:
        return 0u;
    case LP_R_AARCH64_ABS64:
    case LP_R_AARCH64_PREL64:
    case LP_R_AARCH64_GOTREL64:
        return 8u;
    case LP_R_AARCH64_ABS16:
    case LP_R_AARCH64_PREL16:
        return 2u;
    case LP_R_AARCH64_ABS32:
    case LP_R_AARCH64_PREL32:
    case LP_R_AARCH64_GOTREL32:
    case LP_R_AARCH64_MOVW_UABS_G0:
    case LP_R_AARCH64_MOVW_UABS_G0_NC:
    case LP_R_AARCH64_MOVW_UABS_G1:
    case LP_R_AARCH64_MOVW_UABS_G1_NC:
    case LP_R_AARCH64_MOVW_UABS_G2:
    case LP_R_AARCH64_MOVW_UABS_G2_NC:
    case LP_R_AARCH64_MOVW_UABS_G3:
    case LP_R_AARCH64_MOVW_SABS_G0:
    case LP_R_AARCH64_MOVW_SABS_G1:
    case LP_R_AARCH64_MOVW_SABS_G2:
    case LP_R_AARCH64_LD_PREL_LO19:
    case LP_R_AARCH64_ADR_PREL_LO21:
    case LP_R_AARCH64_ADR_PREL_PG_HI21:
    case LP_R_AARCH64_ADR_PREL_PG_HI21_NC:
    case LP_R_AARCH64_ADD_ABS_LO12_NC:
    case LP_R_AARCH64_LDST8_ABS_LO12_NC:
    case LP_R_AARCH64_LDST16_ABS_LO12_NC:
    case LP_R_AARCH64_LDST32_ABS_LO12_NC:
    case LP_R_AARCH64_LDST64_ABS_LO12_NC:
    case LP_R_AARCH64_LDST128_ABS_LO12_NC:
    case LP_R_AARCH64_TSTBR14:
    case LP_R_AARCH64_CONDBR19:
    case LP_R_AARCH64_JUMP26:
    case LP_R_AARCH64_CALL26:
    case LP_R_AARCH64_MOVW_PREL_G0:
    case LP_R_AARCH64_MOVW_PREL_G0_NC:
    case LP_R_AARCH64_MOVW_PREL_G1:
    case LP_R_AARCH64_MOVW_PREL_G1_NC:
    case LP_R_AARCH64_MOVW_PREL_G2:
    case LP_R_AARCH64_MOVW_PREL_G2_NC:
    case LP_R_AARCH64_MOVW_PREL_G3:
    case LP_R_AARCH64_GOT_LD_PREL19:
    case LP_R_AARCH64_ADR_GOT_PAGE:
    case LP_R_AARCH64_LD64_GOT_LO12_NC:
    case LP_R_AARCH64_LD64_GOTPAGE_LO15:
    case LP_R_AARCH64_TLSGD_ADR_PREL21:
    case LP_R_AARCH64_TLSGD_ADR_PAGE21:
    case LP_R_AARCH64_TLSGD_ADD_LO12_NC:
    case LP_R_AARCH64_TLSLD_ADR_PREL21:
    case LP_R_AARCH64_TLSLD_ADR_PAGE21:
    case LP_R_AARCH64_TLSLD_ADD_LO12_NC:
    case LP_R_AARCH64_TLSLD_LD_PREL19:
    case LP_R_AARCH64_TLSLD_ADD_DTPREL_HI12:
    case LP_R_AARCH64_TLSLD_ADD_DTPREL_LO12:
    case LP_R_AARCH64_TLSLD_ADD_DTPREL_LO12_NC:
    case LP_R_AARCH64_TLSLD_LDST8_DTPREL_LO12:
    case LP_R_AARCH64_TLSLD_LDST8_DTPREL_LO12_NC:
    case LP_R_AARCH64_TLSLD_LDST16_DTPREL_LO12:
    case LP_R_AARCH64_TLSLD_LDST16_DTPREL_LO12_NC:
    case LP_R_AARCH64_TLSLD_LDST32_DTPREL_LO12:
    case LP_R_AARCH64_TLSLD_LDST32_DTPREL_LO12_NC:
    case LP_R_AARCH64_TLSLD_LDST64_DTPREL_LO12:
    case LP_R_AARCH64_TLSLD_LDST64_DTPREL_LO12_NC:
    case LP_R_AARCH64_TLSLD_LDST128_DTPREL_LO12:
    case LP_R_AARCH64_TLSLD_LDST128_DTPREL_LO12_NC:
    case LP_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21:
    case LP_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC:
    case LP_R_AARCH64_TLSIE_LD_GOTTPREL_PREL19:
    case LP_R_AARCH64_TLSLE_MOVW_TPREL_G2:
    case LP_R_AARCH64_TLSLE_MOVW_TPREL_G1:
    case LP_R_AARCH64_TLSLE_MOVW_TPREL_G1_NC:
    case LP_R_AARCH64_TLSLE_MOVW_TPREL_G0:
    case LP_R_AARCH64_TLSLE_MOVW_TPREL_G0_NC:
    case LP_R_AARCH64_TLSLE_ADD_TPREL_HI12:
    case LP_R_AARCH64_TLSLE_ADD_TPREL_LO12:
    case LP_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC:
    case LP_R_AARCH64_TLSLE_LDST8_TPREL_LO12:
    case LP_R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC:
    case LP_R_AARCH64_TLSLE_LDST16_TPREL_LO12:
    case LP_R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC:
    case LP_R_AARCH64_TLSLE_LDST32_TPREL_LO12:
    case LP_R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC:
    case LP_R_AARCH64_TLSLE_LDST64_TPREL_LO12:
    case LP_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC:
    case LP_R_AARCH64_TLSLE_LDST128_TPREL_LO12:
    case LP_R_AARCH64_TLSLE_LDST128_TPREL_LO12_NC:
    case LP_R_AARCH64_TLSDESC_LD_PREL19:
    case LP_R_AARCH64_TLSDESC_ADR_PREL21:
    case LP_R_AARCH64_TLSDESC_ADR_PAGE21:
    case LP_R_AARCH64_TLSDESC_LD64_LO12:
    case LP_R_AARCH64_TLSDESC_ADD_LO12:
    case LP_R_AARCH64_TLSDESC_LDR:
    case LP_R_AARCH64_TLSDESC_ADD:
    case LP_R_AARCH64_TLSDESC_CALL:
        return 4u;
    default:
        return 0u;
    }
}

static uint64_t lp_reloc_width_riscv(uint32_t type) {
    switch (type) {
    case LP_R_RISCV_NONE:
    case LP_R_RISCV_RELAX:
    case LP_R_RISCV_ALIGN:
    case LP_R_RISCV_TPREL_ADD:
    case LP_R_RISCV_SET_ULEB128:
    case LP_R_RISCV_SUB_ULEB128:
        return 0u;
    case LP_R_RISCV_ADD8:
    case LP_R_RISCV_SUB8:
    case LP_R_RISCV_SET8:
    case LP_R_RISCV_SUB6:
    case LP_R_RISCV_SET6:
        return 1u;
    case LP_R_RISCV_ADD16:
    case LP_R_RISCV_SUB16:
    case LP_R_RISCV_SET16:
    case LP_R_RISCV_RVC_BRANCH:
    case LP_R_RISCV_RVC_JUMP:
    case LP_R_RISCV_RVC_LUI:
        return 2u;
    case LP_R_RISCV_32:
    case LP_R_RISCV_BRANCH:
    case LP_R_RISCV_JAL:
    case LP_R_RISCV_GOT_HI20:
    case LP_R_RISCV_TLS_GOT_HI20:
    case LP_R_RISCV_TLS_GD_HI20:
    case LP_R_RISCV_PCREL_HI20:
    case LP_R_RISCV_PCREL_LO12_I:
    case LP_R_RISCV_PCREL_LO12_S:
    case LP_R_RISCV_HI20:
    case LP_R_RISCV_LO12_I:
    case LP_R_RISCV_LO12_S:
    case LP_R_RISCV_TPREL_HI20:
    case LP_R_RISCV_TPREL_LO12_I:
    case LP_R_RISCV_TPREL_LO12_S:
    case LP_R_RISCV_ADD32:
    case LP_R_RISCV_SUB32:
    case LP_R_RISCV_GOT32_PCREL:
    case LP_R_RISCV_GPREL_I:
    case LP_R_RISCV_GPREL_S:
    case LP_R_RISCV_TPREL_I:
    case LP_R_RISCV_TPREL_S:
    case LP_R_RISCV_SET32:
    case LP_R_RISCV_32_PCREL:
    case LP_R_RISCV_PLT32:
    case LP_R_RISCV_TLSDESC_HI20:
    case LP_R_RISCV_TLSDESC_LOAD_LO12:
    case LP_R_RISCV_TLSDESC_ADD_LO12:
    case LP_R_RISCV_TLSDESC_CALL:
        return 4u;
    case LP_R_RISCV_64:
    case LP_R_RISCV_RELATIVE:
    case LP_R_RISCV_JUMP_SLOT:
    case LP_R_RISCV_TLS_DTPMOD32:
    case LP_R_RISCV_TLS_DTPMOD64:
    case LP_R_RISCV_TLS_DTPREL32:
    case LP_R_RISCV_TLS_DTPREL64:
    case LP_R_RISCV_TLS_TPREL32:
    case LP_R_RISCV_TLS_TPREL64:
    case LP_R_RISCV_TLSDESC:
    case LP_R_RISCV_ADD64:
    case LP_R_RISCV_SUB64:
    case LP_R_RISCV_IRELATIVE:
    case LP_R_RISCV_CALL:
    case LP_R_RISCV_CALL_PLT:
    case LP_R_RISCV_COPY:
        return 8u;
    default:
        return 0u;
    }
}

static uint64_t lp_reloc_width(uint16_t machine, uint32_t type) {
    if (machine == (uint16_t)LP_EM_AARCH64) {
        return lp_reloc_width_arm64(type);
    }
    if (machine == (uint16_t)LP_EM_RISCV) {
        return lp_reloc_width_riscv(type);
    }
    return lp_reloc_width_x86(type);
}

static int lp_get_cstr(const uint8_t *tab, size_t len, uint32_t off,
                       const char **out) {
    if (tab == NULL || (size_t)off >= len) {
        return LANG_LINK_ERR_BAD_ELF;
    }
    const uint8_t *start = tab + (size_t)off;
    const uint8_t *nul = (const uint8_t *)memchr(start, 0, len - (size_t)off);
    if (nul == NULL) {
        return LANG_LINK_ERR_BAD_ELF;
    }
    *out = (const char *)start;
    return LANG_LINK_OK;
}

static int lp_shdr_at(const LpObject *obj, uint32_t idx, LpShdr *out) {
    if (idx >= obj->shnum) {
        return LANG_LINK_ERR_BAD_ELF;
    }
    uint64_t off = obj->shoff + (uint64_t)idx * (uint64_t)LP_ELF_SHDR_SIZE;
    if (off > (uint64_t)obj->size ||
        (uint64_t)LP_ELF_SHDR_SIZE > (uint64_t)obj->size - off) {
        return LANG_LINK_ERR_BAD_ELF;
    }
    const uint8_t *p = obj->data + (size_t)off;
    out->name = lp_rd32(p);
    out->type = lp_rd32(p + 4);
    out->flags = lp_rd64(p + 8);
    out->offset = lp_rd64(p + 24);
    out->size = lp_rd64(p + 32);
    out->link = lp_rd32(p + 40);
    out->info = lp_rd32(p + 44);
    out->align = lp_rd64(p + 48);
    out->entsize = lp_rd64(p + 56);
    return LANG_LINK_OK;
}

static int lp_section_name(const LpObject *obj, const LpShdr *sh,
                           const char **out) {
    return lp_get_cstr(obj->shstr, obj->shstr_len, sh->name, out);
}

static int lp_find_symtab(const LpObject *obj, uint32_t *symtab_idx,
                          uint32_t *strtab_idx, size_t *sym_count,
                          LpShdr *symtab_sh) {
    uint32_t found = 0u;
    LpShdr found_sh;
    memset(&found_sh, 0, sizeof found_sh);
    for (uint32_t i = 1u; i < obj->shnum; i++) {
        LpShdr sh;
        if (lp_shdr_at(obj, i, &sh) != LANG_LINK_OK) {
            return LANG_LINK_ERR_BAD_ELF;
        }
        if (sh.type == LP_SHT_SYMTAB) {
            if (found != 0u) {
                return LANG_LINK_ERR_UNSUPPORTED;
            }
            found = i;
            found_sh = sh;
        }
    }
    if (found == 0u) {
        return 0;
    }
    if (found_sh.link == 0u || found_sh.link >= obj->shnum) {
        return LANG_LINK_ERR_BAD_ELF;
    }
    if (found_sh.offset > (uint64_t)obj->size ||
        found_sh.size > (uint64_t)obj->size - found_sh.offset ||
        (found_sh.size % (uint64_t)LP_ELF_SYM_SIZE) != 0u) {
        return LANG_LINK_ERR_BAD_ELF;
    }
    if (symtab_idx != NULL) {
        *symtab_idx = found;
    }
    if (strtab_idx != NULL) {
        *strtab_idx = found_sh.link;
    }
    if (sym_count != NULL) {
        *sym_count = (size_t)(found_sh.size / (uint64_t)LP_ELF_SYM_SIZE);
    }
    if (symtab_sh != NULL) {
        *symtab_sh = found_sh;
    }
    return 1;
}

/* ---------------------------------------------------------------------- */
/* Preflight: mirrors parse_object() structural checks                     */
/* ---------------------------------------------------------------------- */

static int lp_preflight_parse(const LangLinkInput *in, size_t index,
                              const LangLinkOptions *opts, LpObject *out) {
    memset(out, 0, sizeof *out);
    const char *name = in != NULL ? in->name : NULL;
    if (in == NULL || in->data == NULL) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF, index,
                     name, "object data is null");
        return LANG_LINK_ERR_BAD_ELF;
    }
    const uint8_t *data = in->data;
    size_t size = in->size;
    if (size < (size_t)LP_ELF_HDR_SIZE) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF, index,
                     name, "truncated ELF header (%zu bytes, need at least %u)",
                     size, LP_ELF_HDR_SIZE);
        return LANG_LINK_ERR_BAD_ELF;
    }
    if (memcmp(data, "\x7f" "ELF", 4) != 0) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF, index,
                     name, "not an ELF file (bad magic)");
        return LANG_LINK_ERR_BAD_ELF;
    }
    if (data[4] != 2u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF, index,
                     name, "not an ELF64 object (EI_CLASS != ELFCLASS64)");
        return LANG_LINK_ERR_BAD_ELF;
    }
    if (data[5] != 1u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF, index,
                     name, "not a little-endian ELF object");
        return LANG_LINK_ERR_BAD_ELF;
    }
    if (data[6] != 1u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF, index,
                     name, "unsupported ELF identification version %u",
                     (unsigned)data[6]);
        return LANG_LINK_ERR_BAD_ELF;
    }
    uint16_t e_type = lp_rd16(data + 16);
    if (e_type != (uint16_t)LP_ET_REL) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_UNSUPPORTED,
                     index, name,
                     "expected an ET_REL relocatable object, got e_type %u",
                     (unsigned)e_type);
        return LANG_LINK_ERR_UNSUPPORTED;
    }
    uint16_t e_machine = lp_rd16(data + 18);
    if (e_machine != (uint16_t)LP_EM_X86_64 &&
        e_machine != (uint16_t)LP_EM_AARCH64 &&
        e_machine != (uint16_t)LP_EM_RISCV) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_UNSUPPORTED,
                     index, name,
                     "expected an x86-64 object or AArch64 object or "
                     "RISC-V 64 object (e_machine %u)",
                     (unsigned)e_machine);
        return LANG_LINK_ERR_UNSUPPORTED;
    }
    out->machine = e_machine;
    uint32_t e_version = lp_rd32(data + 20);
    if (e_version != 1u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_UNSUPPORTED,
                     index, name, "unsupported ELF version %u", e_version);
        return LANG_LINK_ERR_UNSUPPORTED;
    }
    uint16_t e_ehsize = lp_rd16(data + 52);
    if (e_ehsize != (uint16_t)LP_ELF_HDR_SIZE) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF, index,
                     name, "invalid ELF header size %u (expected %u)",
                     (unsigned)e_ehsize, LP_ELF_HDR_SIZE);
        return LANG_LINK_ERR_BAD_ELF;
    }
    uint64_t shoff = lp_rd64(data + 40);
    uint16_t shentsize = lp_rd16(data + 58);
    uint32_t shnum = (uint32_t)lp_rd16(data + 60);
    uint32_t shstrndx = (uint32_t)lp_rd16(data + 62);
    if (shoff == 0u || shentsize != (uint16_t)LP_ELF_SHDR_SIZE) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF, index,
                     name, "missing or malformed section header table");
        return LANG_LINK_ERR_BAD_ELF;
    }
    if (shoff > (uint64_t)size ||
        (uint64_t)LP_ELF_SHDR_SIZE > (uint64_t)size - shoff) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF, index,
                     name, "section header table is outside the file");
        return LANG_LINK_ERR_BAD_ELF;
    }
    const uint8_t *sh0p = data + (size_t)shoff;
    uint32_t sh0_size_lo = lp_rd32(sh0p + 32);
    uint32_t sh0_size_hi = lp_rd32(sh0p + 36);
    uint64_t sh0_size =
        (uint64_t)sh0_size_lo | ((uint64_t)sh0_size_hi << 32);
    uint32_t sh0_link = lp_rd32(sh0p + 40);
    if (shnum == 0u) {
        if (sh0_size == 0u || sh0_size > (uint64_t)UINT32_MAX) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         index, name, "invalid extended section count");
            return LANG_LINK_ERR_BAD_ELF;
        }
        shnum = (uint32_t)sh0_size;
    }
    if (shstrndx == (uint32_t)LP_SHN_XINDEX) {
        shstrndx = sh0_link;
    }
    if (shnum == 0u ||
        (uint64_t)shnum > (uint64_t)size / (uint64_t)LP_ELF_SHDR_SIZE) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF, index,
                     name, "invalid section header count %u", shnum);
        return LANG_LINK_ERR_BAD_ELF;
    }
    if ((uint64_t)shnum * (uint64_t)LP_ELF_SHDR_SIZE >
        (uint64_t)size - shoff) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF, index,
                     name, "section header table extends past end of file");
        return LANG_LINK_ERR_BAD_ELF;
    }
    if (shstrndx >= shnum) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF, index,
                     name, "section string table index %u out of range",
                     shstrndx);
        return LANG_LINK_ERR_BAD_ELF;
    }
    out->data = data;
    out->size = size;
    out->name = name;
    out->index = index;
    out->machine = e_machine;
    out->shoff = shoff;
    out->shnum = shnum;
    out->shstrndx = shstrndx;

    LpShdr shstr_sh;
    if (lp_shdr_at(out, shstrndx, &shstr_sh) != LANG_LINK_OK ||
        shstr_sh.offset > (uint64_t)size ||
        shstr_sh.size > (uint64_t)size - shstr_sh.offset) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF, index,
                     name, "section string table is outside the file");
        return LANG_LINK_ERR_BAD_ELF;
    }
    out->shstr = data + (size_t)shstr_sh.offset;
    out->shstr_len = (size_t)shstr_sh.size;

    for (uint32_t i = 1u; i < shnum; i++) {
        LpShdr sh;
        if (lp_shdr_at(out, i, &sh) != LANG_LINK_OK) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         index, name, "section header #%u is truncated", i);
            return LANG_LINK_ERR_BAD_ELF;
        }
        const char *sec_name = "";
        if (lp_section_name(out, &sh, &sec_name) != LANG_LINK_OK) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         index, name,
                         "section header #%u has an invalid name offset %u",
                         i, sh.name);
            return LANG_LINK_ERR_BAD_ELF;
        }
        int group = lp_section_group(sec_name, sh.type);
        if (group < 0) {
            continue;
        }
        uint64_t align = sh.align == 0u ? 1u : sh.align;
        if (!lp_is_power_of_two(align) || align > (1ULL << 24)) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                         LANG_LINK_ERR_UNSUPPORTED, index, name,
                         "section '%s' has unsupported alignment %llu",
                         sec_name, (unsigned long long)align);
            return LANG_LINK_ERR_UNSUPPORTED;
        }
        if (sh.type == (uint32_t)LP_SHT_PROGBITS &&
            (sh.offset > (uint64_t)size ||
             sh.size > (uint64_t)size - sh.offset)) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         index, name,
                         "section '%s' data extends past end of file",
                         sec_name);
            return LANG_LINK_ERR_BAD_ELF;
        }
    }

    uint32_t symtab_idx = 0u;
    uint32_t strtab_idx = 0u;
    size_t sym_count = 0u;
    LpShdr symtab_sh;
    memset(&symtab_sh, 0, sizeof symtab_sh);
    int have_symtab = lp_find_symtab(out, &symtab_idx, &strtab_idx, &sym_count,
                                     &symtab_sh);
    if (have_symtab < 0) {
        if (have_symtab == LANG_LINK_ERR_UNSUPPORTED) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                         LANG_LINK_ERR_UNSUPPORTED, index, name,
                         "multiple symbol tables are not supported");
        } else {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         index, name, "malformed symbol table section");
        }
        return have_symtab;
    }
    if (have_symtab > 0) {
        (void)symtab_idx;
        LpShdr str_sh;
        if (lp_shdr_at(out, strtab_idx, &str_sh) != LANG_LINK_OK ||
            str_sh.offset > (uint64_t)size ||
            str_sh.size > (uint64_t)size - str_sh.offset) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         index, name,
                         "symbol string table extends past end of file");
            return LANG_LINK_ERR_BAD_ELF;
        }
        if (symtab_sh.entsize != (uint64_t)LP_ELF_SYM_SIZE) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         index, name,
                         "symbol table entry size is %llu (expected %u)",
                         (unsigned long long)symtab_sh.entsize,
                         LP_ELF_SYM_SIZE);
            return LANG_LINK_ERR_BAD_ELF;
        }
        const uint8_t *strdata = data + (size_t)str_sh.offset;
        size_t strlen_ = (size_t)str_sh.size;
        for (size_t s = 0u; s < sym_count; s++) {
            const uint8_t *p = data + (size_t)symtab_sh.offset +
                             s * (size_t)LP_ELF_SYM_SIZE;
            uint32_t name_off = lp_rd32(p);
            uint8_t info = p[4];
            uint16_t shndx = lp_rd16(p + 6);
            uint64_t value = lp_rd64(p + 8);
            const char *sym_name = "";
            if (name_off != 0u) {
                if (lp_get_cstr(strdata, strlen_, name_off, &sym_name) !=
                    LANG_LINK_OK) {
                    lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                                 LANG_LINK_ERR_BAD_ELF, index, name,
                                 "symbol #%zu has an invalid name offset %u",
                                 s, name_off);
                    return LANG_LINK_ERR_BAD_ELF;
                }
            }
            uint8_t bind = (uint8_t)(info >> 4);
            if (bind != (uint8_t)LP_STB_LOCAL &&
                bind != (uint8_t)LP_STB_GLOBAL &&
                bind != (uint8_t)LP_STB_WEAK &&
                bind != (uint8_t)LP_STB_GNU_UNIQUE) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_UNSUPPORTED, index, name,
                             "symbol #%zu ('%s') has unsupported binding %u",
                             s, sym_name, (unsigned)bind);
                return LANG_LINK_ERR_UNSUPPORTED;
            }
            uint8_t stype = (uint8_t)(info & 0x0fu);
            if (stype == (uint8_t)LP_STT_GNU_IFUNC) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_UNSUPPORTED, index, name,
                             "symbol #%zu ('%s') has unsupported type "
                             "STT_GNU_IFUNC (%u); indirect functions are "
                             "not supported",
                             s, sym_name, (unsigned)stype);
                return LANG_LINK_ERR_UNSUPPORTED;
            }
            if (shndx == (uint16_t)LP_SHN_COMMON) {
                int skipped_unnamed =
                    bind != (uint8_t)LP_STB_LOCAL && sym_name[0] == '\0';
                uint64_t align = value == 0u ? 1u : value;
                if (!skipped_unnamed &&
                    (!lp_is_power_of_two(align) || align > (1ULL << 24))) {
                    lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                                 LANG_LINK_ERR_UNSUPPORTED, index, name,
                                 "common symbol '%s' has unsupported "
                                 "alignment %llu",
                                 sym_name, (unsigned long long)align);
                    return LANG_LINK_ERR_UNSUPPORTED;
                }
            } else if (shndx != (uint16_t)LP_SHN_UNDEF &&
                       shndx != (uint16_t)LP_SHN_ABS) {
                if (shndx >= shnum) {
                    lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                                 LANG_LINK_ERR_BAD_ELF, index, name,
                                 "symbol '%s' has invalid section index %u",
                                 sym_name, (unsigned)shndx);
                    return LANG_LINK_ERR_BAD_ELF;
                }
                LpShdr target_sh;
                const char *target_name = "";
                if (lp_shdr_at(out, shndx, &target_sh) != LANG_LINK_OK ||
                    lp_section_name(out, &target_sh, &target_name) !=
                        LANG_LINK_OK) {
                    lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                                 LANG_LINK_ERR_BAD_ELF, index, name,
                                 "symbol '%s' references an invalid section",
                                 sym_name);
                    return LANG_LINK_ERR_BAD_ELF;
                }
                int group = lp_section_group(target_name, target_sh.type);
                if (group >= 0 && value > target_sh.size) {
                    lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                                 LANG_LINK_ERR_BAD_ELF, index, name,
                                 "symbol '%s' value 0x%llx exceeds section "
                                 "'%s' size 0x%llx",
                                 sym_name, (unsigned long long)value,
                                 target_name,
                                 (unsigned long long)target_sh.size);
                    return LANG_LINK_ERR_BAD_ELF;
                }
            }
        }
    }
    return LANG_LINK_OK;
}

/* ---------------------------------------------------------------------- */
/* Preflight: mirrors parse_relocations() checks                           */
/* ---------------------------------------------------------------------- */

static int lp_preflight_relocations(const LpObject *obj,
                                    const LangLinkOptions *opts) {
    uint32_t symtab_idx = 0u;
    uint32_t strtab_idx = 0u;
    size_t sym_count = 0u;
    int have_symtab = lp_find_symtab(obj, &symtab_idx, &strtab_idx,
                                     &sym_count, NULL);
    (void)symtab_idx;
    (void)strtab_idx;
    if (have_symtab < 0) {
        have_symtab = 0;
    }
    for (uint32_t i = 1u; i < obj->shnum; i++) {
        LpShdr sh;
        const char *sec_name = "";
        if (lp_shdr_at(obj, i, &sh) != LANG_LINK_OK ||
            lp_section_name(obj, &sh, &sec_name) != LANG_LINK_OK) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         obj->index, obj->name,
                         "malformed section header #%u", i);
            return LANG_LINK_ERR_BAD_ELF;
        }
        int is_rel = sh.type == (uint32_t)LP_SHT_REL;
        if (!is_rel && sh.type != (uint32_t)LP_SHT_RELA) {
            continue;
        }
        if (is_rel && obj->machine == (uint16_t)LP_EM_RISCV) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                         LANG_LINK_ERR_UNSUPPORTED, obj->index, obj->name,
                         "RISC-V relocation section '%s' uses SHT_REL; "
                         "RISC-V requires SHT_RELA",
                         sec_name);
            return LANG_LINK_ERR_UNSUPPORTED;
        }
        if (sh.info == 0u || sh.info >= obj->shnum) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         obj->index, obj->name,
                         "relocation section '%s' has invalid target section "
                         "index %u",
                         sec_name, sh.info);
            return LANG_LINK_ERR_BAD_ELF;
        }
        LpShdr target_sh;
        const char *target_name = "";
        if (lp_shdr_at(obj, sh.info, &target_sh) != LANG_LINK_OK ||
            lp_section_name(obj, &target_sh, &target_name) != LANG_LINK_OK) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         obj->index, obj->name,
                         "relocation section '%s' target is malformed",
                         sec_name);
            return LANG_LINK_ERR_BAD_ELF;
        }
        int target_group = lp_section_group(target_name, target_sh.type);
        if (target_group < 0) {
            continue;
        }
        if (target_group == LP_GRP_BSS &&
            opts->output_kind != LANG_LINK_OUTPUT_RELOCATABLE) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_RELOC,
                         obj->index, obj->name,
                         "relocation section '%s' targets .bss; .bss has no "
                         "file backing",
                         sec_name);
            return LANG_LINK_ERR_RELOC;
        }
        if (have_symtab == 0) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         obj->index, obj->name,
                         "relocation section '%s' requires a symbol table",
                         sec_name);
            return LANG_LINK_ERR_BAD_ELF;
        }
        uint64_t rel_ent = is_rel ? (uint64_t)LP_ELF_REL_SIZE
                                  : (uint64_t)LP_ELF_RELA_SIZE;
        if (sh.entsize != rel_ent) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         obj->index, obj->name,
                         "relocation section '%s' entry size %llu is not %llu",
                         sec_name, (unsigned long long)sh.entsize,
                         (unsigned long long)rel_ent);
            return LANG_LINK_ERR_BAD_ELF;
        }
        if (sh.offset > (uint64_t)obj->size ||
            sh.size > (uint64_t)obj->size - sh.offset ||
            (sh.size % rel_ent) != 0u) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         obj->index, obj->name,
                         "relocation section '%s' is outside the file or "
                         "misaligned",
                         sec_name);
            return LANG_LINK_ERR_BAD_ELF;
        }
        size_t count = (size_t)(sh.size / rel_ent);
        for (size_t r = 0u; r < count; r++) {
            const uint8_t *p = obj->data + (size_t)sh.offset +
                               r * (size_t)rel_ent;
            uint64_t r_offset = lp_rd64(p);
            uint64_t r_info = lp_rd64(p + 8);
            uint32_t sym_idx = (uint32_t)(r_info >> 32);
            uint32_t type = (uint32_t)(r_info & 0xffffffffu);
            if ((size_t)sym_idx >= sym_count) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_BAD_ELF, obj->index, obj->name,
                             "relocation #%zu in '%s' references invalid "
                             "symbol index %u",
                             r, sec_name, sym_idx);
                return LANG_LINK_ERR_BAD_ELF;
            }
            uint64_t width = lp_reloc_width(obj->machine, type);
            if (r_offset > target_sh.size ||
                width > target_sh.size - r_offset) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_BAD_ELF, obj->index, obj->name,
                             "relocation #%zu in '%s' at offset 0x%llx is out "
                             "of bounds for section '%s'",
                             r, sec_name, (unsigned long long)r_offset,
                             target_name);
                return LANG_LINK_ERR_BAD_ELF;
            }
        }
    }
    return LANG_LINK_OK;
}

/* ---------------------------------------------------------------------- */
/* Symbol-level failure diagnostics                                        */
/* ---------------------------------------------------------------------- */

typedef struct {
    const char *name;
    size_t strong_defs;
    size_t weak_defs;
    int has_def;
    int has_text_def;
    int strong_undef;
    size_t ref_obj;
    size_t def_obj;
    size_t second_def_obj;
} LpSymInfo;

typedef struct {
    LpSymInfo *items;
    size_t count;
    size_t cap;
    size_t *slots;
    size_t slot_cap;
} LpSymTable;

static uint64_t lp_hash_str(const char *s) {
    uint64_t h = 1469598103934665603ULL;
    const unsigned char *p = (const unsigned char *)s;
    while (*p != 0u) {
        h ^= (uint64_t)(*p);
        h *= 1099511628211ULL;
        p++;
    }
    return h;
}

static void lp_symtab_free(LpSymTable *tab) {
    free(tab->items);
    free(tab->slots);
    memset(tab, 0, sizeof *tab);
}

static int lp_symtab_rehash(LpSymTable *tab, size_t new_cap) {
    size_t *slots = (size_t *)calloc(new_cap, sizeof *slots);
    if (slots == NULL) {
        return -1;
    }
    size_t mask = new_cap - 1u;
    for (size_t i = 0u; i < tab->count; i++) {
        size_t pos = (size_t)(lp_hash_str(tab->items[i].name) &
                              (uint64_t)mask);
        while (slots[pos] != 0u) {
            pos = (pos + 1u) & mask;
        }
        slots[pos] = i + 1u;
    }
    free(tab->slots);
    tab->slots = slots;
    tab->slot_cap = new_cap;
    return 0;
}

/* Returns 1 if found/created, 0 if not found (create==0), -1 on OOM. */
static int lp_symtab_get(LpSymTable *tab, const char *name, int create,
                         size_t *out_idx) {
    if (tab->slot_cap == 0u) {
        if (!create) {
            return 0;
        }
        if (lp_symtab_rehash(tab, 64u) != 0) {
            return -1;
        }
    }
    if (create && (tab->count + 1u) > (tab->slot_cap / 10u) * 7u) {
        if (tab->slot_cap > SIZE_MAX / 2u ||
            lp_symtab_rehash(tab, tab->slot_cap * 2u) != 0) {
            return -1;
        }
    }
    size_t mask = tab->slot_cap - 1u;
    size_t pos =
        (size_t)(lp_hash_str(name) & (uint64_t)mask);
    while (tab->slots[pos] != 0u) {
        size_t idx = tab->slots[pos] - 1u;
        if (strcmp(tab->items[idx].name, name) == 0) {
            *out_idx = idx;
            return 1;
        }
        pos = (pos + 1u) & mask;
    }
    if (!create) {
        return 0;
    }
    if (tab->count == tab->cap) {
        size_t new_cap = tab->cap == 0u ? 32u : tab->cap * 2u;
        if (new_cap < tab->cap ||
            new_cap > SIZE_MAX / sizeof(LpSymInfo)) {
            return -1;
        }
        LpSymInfo *items =
            (LpSymInfo *)realloc(tab->items, new_cap * sizeof(LpSymInfo));
        if (items == NULL) {
            return -1;
        }
        tab->items = items;
        tab->cap = new_cap;
    }
    size_t idx = tab->count;
    tab->count++;
    memset(&tab->items[idx], 0, sizeof tab->items[idx]);
    tab->items[idx].name = name;
    tab->slots[pos] = idx + 1u;
    *out_idx = idx;
    return 1;
}

static const LpSymInfo *lp_symtab_find(const LpSymTable *tab,
                                       const char *name) {
    if (tab->slot_cap == 0u) {
        return NULL;
    }
    size_t mask = tab->slot_cap - 1u;
    size_t pos = (size_t)(lp_hash_str(name) & (uint64_t)mask);
    while (tab->slots[pos] != 0u) {
        size_t idx = tab->slots[pos] - 1u;
        if (strcmp(tab->items[idx].name, name) == 0) {
            return &tab->items[idx];
        }
        pos = (pos + 1u) & mask;
    }
    return NULL;
}

static int lp_collect_symbols(const LangLinkInput *inputs,
                              const LpObject *views, size_t count,
                              LpSymTable *tab) {
    for (size_t oi = 0u; oi < count; oi++) {
        uint32_t symtab_idx = 0u;
        uint32_t strtab_idx = 0u;
        size_t sym_count = 0u;
        LpShdr symtab_sh;
        memset(&symtab_sh, 0, sizeof symtab_sh);
        int have = lp_find_symtab(&views[oi], &symtab_idx, &strtab_idx,
                                  &sym_count, &symtab_sh);
        (void)symtab_idx;
        if (have <= 0) {
            continue;
        }
        LpShdr str_sh;
        if (lp_shdr_at(&views[oi], strtab_idx, &str_sh) != LANG_LINK_OK) {
            return -1;
        }
        const uint8_t *strdata = views[oi].data + (size_t)str_sh.offset;
        size_t strlen_ = (size_t)str_sh.size;
        for (size_t s = 0u; s < sym_count; s++) {
            const uint8_t *p = views[oi].data + (size_t)symtab_sh.offset +
                               s * (size_t)LP_ELF_SYM_SIZE;
            uint32_t name_off = lp_rd32(p);
            uint8_t info = p[4];
            uint16_t shndx = lp_rd16(p + 6);
            uint8_t bind = (uint8_t)(info >> 4);
            if (bind != (uint8_t)LP_STB_GLOBAL &&
                bind != (uint8_t)LP_STB_WEAK &&
                bind != (uint8_t)LP_STB_GNU_UNIQUE) {
                continue;
            }
            const char *name = "";
            if (name_off != 0u) {
                if (lp_get_cstr(strdata, strlen_, name_off, &name) !=
                    LANG_LINK_OK) {
                    continue;
                }
            }
            if (name[0] == '\0') {
                continue;
            }
            /* GNU as emits an undefined strong `_GLOBAL_OFFSET_TABLE_`
             * pseudo-symbol whenever a GOT relocation is present.  The
             * relocation itself names its target symbol (and the static
             * linker materializes GOT slots directly), so the pseudo-symbol
             * is not a real unresolved reference. */
            if (strcmp(name, "_GLOBAL_OFFSET_TABLE_") == 0) {
                continue;
            }
            size_t idx = 0u;
            int got = lp_symtab_get(tab, name, 1, &idx);
            if (got < 0) {
                return -1;
            }
            LpSymInfo *si = &tab->items[idx];
            int is_weak = bind == (uint8_t)LP_STB_WEAK;
            if (shndx == (uint16_t)LP_SHN_UNDEF) {
                if (!is_weak && !si->strong_undef) {
                    si->strong_undef = 1;
                    si->ref_obj = oi;
                }
                continue;
            }
            int is_def = 0;
            int in_text = 0;
            if (shndx == (uint16_t)LP_SHN_COMMON ||
                shndx == (uint16_t)LP_SHN_ABS) {
                is_def = 1;
            } else if (shndx < views[oi].shnum) {
                LpShdr tsh;
                const char *tname = "";
                if (lp_shdr_at(&views[oi], shndx, &tsh) == LANG_LINK_OK &&
                    lp_section_name(&views[oi], &tsh, &tname) ==
                        LANG_LINK_OK) {
                    int group = lp_section_group(tname, tsh.type);
                    if (group >= 0) {
                        is_def = 1;
                        if (group == LP_GRP_TEXT) {
                            in_text = 1;
                        }
                    }
                }
            }
            if (is_def) {
                si->has_def = 1;
                if (in_text) {
                    si->has_text_def = 1;
                }
                if (!is_weak) {
                    if (si->strong_defs == 0u) {
                        si->def_obj = oi;
                    } else if (si->strong_defs == 1u) {
                        si->second_def_obj = oi;
                    }
                    si->strong_defs++;
                } else {
                    si->weak_defs++;
                }
            }
        }
    }
    (void)inputs;
    return 0;
}

static const char *lp_obj_label(const LangLinkInput *inputs, size_t idx,
                                char *buf, size_t cap) {
    if (inputs != NULL && idx < SIZE_MAX && inputs[idx].name != NULL &&
        inputs[idx].name[0] != '\0') {
        return inputs[idx].name;
    }
    (void)snprintf(buf, cap, "<input #%zu>", idx);
    return buf;
}

static const char *lp_obj_name(const LangLinkInput *inputs, size_t idx) {
    if (inputs == NULL || idx == SIZE_MAX) {
        return NULL;
    }
    return inputs[idx].name;
}

static void lp_diag_duplicates(const LangLinkOptions *opts,
                               const LangLinkInput *inputs,
                               const LpSymTable *tab, int *emitted) {
    size_t total = 0u;
    size_t shown = 0u;
    for (size_t i = 0u; i < tab->count; i++) {
        const LpSymInfo *si = &tab->items[i];
        if (si->strong_defs <= 1u) {
            continue;
        }
        total++;
        if (shown >= LP_MAX_DIAG_PER_KIND) {
            continue;
        }
        char first_buf[64];
        char second_buf[64];
        const char *first =
            lp_obj_label(inputs, si->def_obj, first_buf, sizeof first_buf);
        const char *second = lp_obj_label(inputs, si->second_def_obj,
                                          second_buf, sizeof second_buf);
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_DUPLICATE,
                     si->second_def_obj,
                     lp_obj_name(inputs, si->second_def_obj),
                     "duplicate strong definition of '%s' (in %s and %s)",
                     si->name, first, second);
        shown++;
    }
    if (total > shown) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_DUPLICATE,
                     SIZE_MAX, NULL,
                     "%zu additional duplicate symbol definition(s) not shown",
                     total - shown);
    }
    if (total > 0u) {
        *emitted = 1;
    }
}

static void lp_diag_entry(const LangLinkOptions *opts, const LpSymTable *tab,
                          int *emitted) {
    if (opts->output_kind == LANG_LINK_OUTPUT_RELOCATABLE ||
        opts->output_kind == LANG_LINK_OUTPUT_SHARED) {
        return;
    }
    const char *entry_name = NULL;
    if (opts->entry_mode == LANG_LINK_ENTRY_AUTO) {
        const LpSymInfo *start = lp_symtab_find(tab, "_start");
        if (start != NULL && start->has_def) {
            entry_name = "_start";
        } else {
            const LpSymInfo *main_sym = lp_symtab_find(tab, "main");
            if (main_sym != NULL && main_sym->has_def) {
                entry_name = "main";
            }
        }
        if (entry_name == NULL) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_UNDEFINED,
                         SIZE_MAX, NULL,
                         "no entry point: expected '_start' or 'main' in "
                         ".text");
            *emitted = 1;
            return;
        }
    } else if (opts->entry_mode == LANG_LINK_ENTRY_SYMBOL) {
        entry_name =
            opts->entry_symbol != NULL ? opts->entry_symbol : "_start";
    } else {
        entry_name =
            opts->entry_symbol != NULL ? opts->entry_symbol : "main";
    }
    const LpSymInfo *entry = lp_symtab_find(tab, entry_name);
    if (entry == NULL || !entry->has_def) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_UNDEFINED,
                     SIZE_MAX, NULL, "entry symbol '%s' is not defined",
                     entry_name);
        *emitted = 1;
    } else if (!entry->has_text_def) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_UNDEFINED,
                     SIZE_MAX, NULL,
                     "entry symbol '%s' is not defined in .text", entry_name);
        *emitted = 1;
    }
}

static void lp_diag_unresolved(const LangLinkOptions *opts,
                               const LangLinkInput *inputs,
                               const LpSymTable *tab, int *emitted) {
    size_t total = 0u;
    size_t shown = 0u;
    for (size_t i = 0u; i < tab->count; i++) {
        const LpSymInfo *si = &tab->items[i];
        if (!si->strong_undef || si->has_def) {
            continue;
        }
        total++;
        if (shown >= LP_MAX_DIAG_PER_KIND) {
            continue;
        }
        char ref_buf[64];
        const char *ref =
            lp_obj_label(inputs, si->ref_obj, ref_buf, sizeof ref_buf);
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_UNDEFINED,
                     si->ref_obj, lp_obj_name(inputs, si->ref_obj),
                     "undefined symbol '%s' referenced by %s", si->name, ref);
        shown++;
    }
    if (total > shown) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_UNDEFINED,
                     SIZE_MAX, NULL,
                     "%zu additional undefined symbol(s) not shown",
                     total - shown);
    }
    if (total > 0u) {
        *emitted = 1;
    }
}

static void lp_diag_unsupported_relocs(const LangLinkOptions *opts,
                                       const LpObject *views, size_t count,
                                       int *emitted) {
    if (opts->output_kind == LANG_LINK_OUTPUT_RELOCATABLE) {
        return;
    }
    size_t total = 0u;
    size_t shown = 0u;
    for (size_t oi = 0u; oi < count; oi++) {
        const LpObject *obj = &views[oi];
        for (uint32_t i = 1u; i < obj->shnum; i++) {
            LpShdr sh;
            int is_rel = 0;
            if (lp_shdr_at(obj, i, &sh) != LANG_LINK_OK) {
                continue;
            }
            if (sh.type == (uint32_t)LP_SHT_REL) {
                is_rel = 1;
            } else if (sh.type != (uint32_t)LP_SHT_RELA) {
                continue;
            }
            if (sh.offset > (uint64_t)obj->size ||
                sh.size > (uint64_t)obj->size - sh.offset ||
                sh.info == 0u || sh.info >= obj->shnum) {
                continue;
            }
            LpShdr target_sh;
            const char *target_name = "";
            if (lp_shdr_at(obj, sh.info, &target_sh) != LANG_LINK_OK ||
                lp_section_name(obj, &target_sh, &target_name) !=
                    LANG_LINK_OK) {
                continue;
            }
            int group = lp_section_group(target_name, target_sh.type);
            if (group < 0 || group == LP_GRP_BSS) {
                continue;
            }
            const char *sec_name = "";
            if (lp_section_name(obj, &sh, &sec_name) != LANG_LINK_OK) {
                continue;
            }
            uint64_t rel_ent = is_rel ? (uint64_t)LP_ELF_REL_SIZE
                                      : (uint64_t)LP_ELF_RELA_SIZE;
            size_t entries = (size_t)(sh.size / rel_ent);
            for (size_t r = 0u; r < entries; r++) {
                const uint8_t *p = obj->data + (size_t)sh.offset +
                                   r * (size_t)rel_ent;
                uint64_t r_offset = lp_rd64(p);
                uint64_t r_info = lp_rd64(p + 8);
                uint32_t type = (uint32_t)(r_info & 0xffffffffu);
                if (type == (uint32_t)LP_R_X86_64_NONE ||
                    lp_reloc_width(obj->machine, type) != 0u) {
                    continue;
                }
                int is_tls = 0;
                if (obj->machine == (uint16_t)LP_EM_AARCH64) {
                    is_tls = (type >= 541u && type <= 573u);
                } else {
                    is_tls = ((type >= 16u && type <= 23u) ||
                              (type >= 34u && type <= 36u));
                }
                total++;
                if (shown >= LP_MAX_DIAG_PER_KIND) {
                    continue;
                }
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_UNSUPPORTED, oi, obj->name,
                             is_tls
                                 ? "unsupported TLS relocation type %u in "
                                   "section '%s' at offset 0x%llx"
                                 : "unsupported relocation type %u in "
                                   "section '%s' at offset 0x%llx",
                             type, sec_name, (unsigned long long)r_offset);
                shown++;
            }
        }
    }
    if (total > shown) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_UNSUPPORTED,
                     SIZE_MAX, NULL,
                     "%zu additional unsupported relocation(s) not shown",
                     total - shown);
    }
    if (total > 0u) {
        *emitted = 1;
    }
}

/* ---------------------------------------------------------------------- */
/* Archive (.a) input expansion and on-demand member selection            */
/* ---------------------------------------------------------------------- */

typedef struct {
    const char **items;
    size_t count;
    size_t cap;
} LpNameVec;

typedef struct {
    char **items;
    size_t count;
    size_t cap;
} LpLabels;

typedef struct {
    const uint8_t *data;
    size_t size;
    const char *label;
    int selected;
    LpNameVec defs;
    LpNameVec undefs;
} LpArMember;

typedef struct {
    LpArMember *members;
    size_t count;
    uint8_t **owned;
    size_t owned_count;
    size_t owned_cap;
} LpArchive;

typedef struct {
    const LangLinkInput *view;
    LangLinkInput *owned_items;
    uint8_t **owned_bufs;
    size_t owned_buf_count;
    size_t count;
    LpLabels labels;
} LpResolvedInputs;

static void lp_namevec_free(LpNameVec *v) {
    free(v->items);
    memset(v, 0, sizeof *v);
}

static int lp_namevec_push(LpNameVec *v, const char *name) {
    if (v->count == v->cap) {
        size_t ncap = v->cap == 0u ? 16u : v->cap * 2u;
        if (ncap < v->cap || ncap > SIZE_MAX / sizeof *v->items) {
            return LANG_LINK_ERR_NOMEM;
        }
        const char **p =
            (const char **)realloc(v->items, ncap * sizeof *v->items);
        if (p == NULL) {
            return LANG_LINK_ERR_NOMEM;
        }
        v->items = p;
        v->cap = ncap;
    }
    v->items[v->count++] = name;
    return LANG_LINK_OK;
}

static void lp_labels_free(LpLabels *labels) {
    for (size_t i = 0u; i < labels->count; i++) {
        free(labels->items[i]);
    }
    free(labels->items);
    memset(labels, 0, sizeof *labels);
}

static int lp_labels_add(LpLabels *labels, char *s) {
    if (labels->count == labels->cap) {
        size_t ncap = labels->cap == 0u ? 8u : labels->cap * 2u;
        if (ncap < labels->cap || ncap > SIZE_MAX / sizeof *labels->items) {
            free(s);
            return LANG_LINK_ERR_NOMEM;
        }
        char **p = (char **)realloc(labels->items, ncap * sizeof *labels->items);
        if (p == NULL) {
            free(s);
            return LANG_LINK_ERR_NOMEM;
        }
        labels->items = p;
        labels->cap = ncap;
    }
    labels->items[labels->count++] = s;
    return LANG_LINK_OK;
}

static char *lp_member_label(const char *base, const uint8_t *name,
                             size_t len) {
    size_t blen = strlen(base);
    if (len > SIZE_MAX - blen - 3u) {
        return NULL;
    }
    char *s = (char *)malloc(blen + len + 3u);
    if (s == NULL) {
        return NULL;
    }
    memcpy(s, base, blen);
    s[blen] = '(';
    memcpy(s + blen + 1u, name, len);
    s[blen + 1u + len] = ')';
    s[blen + len + 2u] = '\0';
    return s;
}

static void lp_archive_free(LpArchive *ar) {
    if (ar == NULL) {
        return;
    }
    for (size_t i = 0u; i < ar->count; i++) {
        lp_namevec_free(&ar->members[i].defs);
        lp_namevec_free(&ar->members[i].undefs);
    }
    for (size_t i = 0u; i < ar->owned_count; i++) {
        free(ar->owned[i]);
    }
    free(ar->owned);
    free(ar->members);
    memset(ar, 0, sizeof *ar);
}

static int lp_archive_own(LpArchive *ar, uint8_t *buf) {
    if (ar->owned_count == ar->owned_cap) {
        size_t ncap = ar->owned_cap == 0u ? 8u : ar->owned_cap * 2u;
        if (ncap < ar->owned_cap || ncap > SIZE_MAX / sizeof *ar->owned) {
            return LANG_LINK_ERR_NOMEM;
        }
        uint8_t **p = (uint8_t **)realloc(ar->owned,
                                           ncap * sizeof *ar->owned);
        if (p == NULL) {
            return LANG_LINK_ERR_NOMEM;
        }
        ar->owned = p;
        ar->owned_cap = ncap;
    }
    ar->owned[ar->owned_count++] = buf;
    return LANG_LINK_OK;
}

static int lp_read_file(const char *path, uint8_t **out_buf, size_t *out_len);

static void lp_resolved_free(LpResolvedInputs *r) {
    if (r == NULL) {
        return;
    }
    for (size_t i = 0u; i < r->owned_buf_count; i++) {
        free(r->owned_bufs[i]);
    }
    free(r->owned_bufs);
    free(r->owned_items);
    lp_labels_free(&r->labels);
    memset(r, 0, sizeof *r);
}

static int lp_parse_ar_decimal(const uint8_t *p, size_t n, uint64_t *out) {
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
    if (i != n) {
        return 0;
    }
    *out = v;
    return 1;
}

static int lp_view_init_quiet(const uint8_t *data, size_t size,
                              const char *name, LpObject *out) {
    memset(out, 0, sizeof *out);
    if (data == NULL || size < (size_t)LP_ELF_HDR_SIZE) {
        return -1;
    }
    if (memcmp(data, "\x7f" "ELF", 4) != 0 || data[4] != 2u ||
        data[5] != 1u || data[6] != 1u) {
        return -1;
    }
    uint16_t machine = lp_rd16(data + 18);
    if (lp_rd16(data + 16) != (uint16_t)LP_ET_REL ||
        (machine != (uint16_t)LP_EM_X86_64 &&
         machine != (uint16_t)LP_EM_AARCH64 &&
         machine != (uint16_t)LP_EM_RISCV) ||
        lp_rd32(data + 20) != 1u ||
        lp_rd16(data + 52) != (uint16_t)LP_ELF_HDR_SIZE) {
        return -1;
    }
    uint64_t shoff = lp_rd64(data + 40);
    uint16_t shentsize = lp_rd16(data + 58);
    uint32_t shnum = (uint32_t)lp_rd16(data + 60);
    uint32_t shstrndx = (uint32_t)lp_rd16(data + 62);
    if (shoff == 0u || shentsize != (uint16_t)LP_ELF_SHDR_SIZE ||
        shoff > (uint64_t)size ||
        (uint64_t)LP_ELF_SHDR_SIZE > (uint64_t)size - shoff) {
        return -1;
    }
    const uint8_t *sh0p = data + (size_t)shoff;
    uint64_t sh0_size = (uint64_t)lp_rd32(sh0p + 32) |
                        ((uint64_t)lp_rd32(sh0p + 36) << 32);
    uint32_t sh0_link = lp_rd32(sh0p + 40);
    if (shnum == 0u) {
        if (sh0_size == 0u || sh0_size > (uint64_t)UINT32_MAX) {
            return -1;
        }
        shnum = (uint32_t)sh0_size;
    }
    if (shstrndx == (uint32_t)LP_SHN_XINDEX) {
        shstrndx = sh0_link;
    }
    if (shnum == 0u ||
        (uint64_t)shnum > (uint64_t)size / (uint64_t)LP_ELF_SHDR_SIZE ||
        (uint64_t)shnum * (uint64_t)LP_ELF_SHDR_SIZE >
            (uint64_t)size - shoff ||
        shstrndx >= shnum) {
        return -1;
    }
    out->data = data;
    out->size = size;
    out->name = name;
    out->machine = machine;
    out->shoff = shoff;
    out->shnum = shnum;
    out->shstrndx = shstrndx;
    LpShdr shstr_sh;
    if (lp_shdr_at(out, shstrndx, &shstr_sh) != LANG_LINK_OK ||
        shstr_sh.offset > (uint64_t)size ||
        shstr_sh.size > (uint64_t)size - shstr_sh.offset) {
        return -1;
    }
    out->shstr = data + (size_t)shstr_sh.offset;
    out->shstr_len = (size_t)shstr_sh.size;
    return 0;
}

static int lp_scan_symbol_names(const uint8_t *data, size_t size,
                                LpNameVec *defs, LpNameVec *undefs) {
    LpObject view;
    if (lp_view_init_quiet(data, size, "", &view) != 0) {
        return LANG_LINK_OK;
    }
    uint32_t symtab_idx = 0u;
    uint32_t strtab_idx = 0u;
    size_t sym_count = 0u;
    LpShdr symtab_sh;
    memset(&symtab_sh, 0, sizeof symtab_sh);
    int have = lp_find_symtab(&view, &symtab_idx, &strtab_idx, &sym_count,
                              &symtab_sh);
    (void)symtab_idx;
    if (have <= 0 || symtab_sh.entsize != (uint64_t)LP_ELF_SYM_SIZE) {
        return LANG_LINK_OK;
    }
    LpShdr str_sh;
    if (lp_shdr_at(&view, strtab_idx, &str_sh) != LANG_LINK_OK ||
        str_sh.offset > (uint64_t)size ||
        str_sh.size > (uint64_t)size - str_sh.offset) {
        return LANG_LINK_OK;
    }
    const uint8_t *strdata = data + (size_t)str_sh.offset;
    size_t str_len = (size_t)str_sh.size;
    for (size_t s = 0u; s < sym_count; s++) {
        const uint8_t *p = data + (size_t)symtab_sh.offset +
                           s * (size_t)LP_ELF_SYM_SIZE;
        uint32_t name_off = lp_rd32(p);
        uint8_t info = p[4];
        uint16_t shndx = lp_rd16(p + 6);
        uint8_t bind = (uint8_t)(info >> 4);
        if (bind == (uint8_t)LP_STB_LOCAL) {
            continue;
        }
        if (bind != (uint8_t)LP_STB_GLOBAL &&
            bind != (uint8_t)LP_STB_WEAK &&
            bind != (uint8_t)LP_STB_GNU_UNIQUE) {
            continue;
        }
        const char *sym_name = "";
        if (name_off != 0u) {
            if (lp_get_cstr(strdata, str_len, name_off, &sym_name) !=
                LANG_LINK_OK) {
                continue;
            }
        }
        if (sym_name[0] == '\0') {
            continue;
        }
        int is_def = 0;
        if (shndx == (uint16_t)LP_SHN_UNDEF) {
            if (bind == (uint8_t)LP_STB_GLOBAL ||
                bind == (uint8_t)LP_STB_GNU_UNIQUE) {
                int rc = lp_namevec_push(undefs, sym_name);
                if (rc != LANG_LINK_OK) {
                    return rc;
                }
            }
            continue;
        }
        if (shndx == (uint16_t)LP_SHN_ABS ||
            shndx == (uint16_t)LP_SHN_COMMON) {
            is_def = 1;
        } else if (shndx < view.shnum) {
            LpShdr tsh;
            const char *tname = "";
            if (lp_shdr_at(&view, shndx, &tsh) == LANG_LINK_OK &&
                lp_section_name(&view, &tsh, &tname) == LANG_LINK_OK &&
                lp_section_group(tname, tsh.type) >= 0) {
                is_def = 1;
            }
        }
        if (is_def) {
            int rc = lp_namevec_push(defs, sym_name);
            if (rc != LANG_LINK_OK) {
                return rc;
            }
        }
    }
    return LANG_LINK_OK;
}


/* GNU thin archive (`!<thin>\n`) parsing.  Special members such as the
 * symbol table `/` and long-name table `//` are stored inline; ordinary
 * member headers carry only metadata (including the external file size), and
 * member data is read from the referenced file.  Relative member names are
 * resolved against the directory containing the archive, matching GNU ld. */
static char *lp_strdup_len(const char *s, size_t n) {
    char *copy = (char *)malloc(n + 1u);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, s, n);
    copy[n] = '\0';
    return copy;
}

static char *lp_thin_member_path(const char *archive_name,
                                 const uint8_t *name, size_t len) {
    if (len > 0u && name[0] == '/') {
        return lp_strdup_len((const char *)name, len);
    }
    const char *base = archive_name == NULL ? "" : archive_name;
    const char *slash = strrchr(base, '/');
    if (slash == NULL) {
        return lp_strdup_len((const char *)name, len);
    }
    size_t dlen = (size_t)(slash - base) + 1u;
    if (dlen > SIZE_MAX - len - 1u) {
        return NULL;
    }
    char *path = (char *)malloc(dlen + len + 1u);
    if (path == NULL) {
        return NULL;
    }
    memcpy(path, base, dlen);
    memcpy(path + dlen, name, len);
    path[dlen + len] = '\0';
    return path;
}

static int lp_thin_archive_parse(const LangLinkInput *in, size_t input_index,
                                 const LangLinkOptions *opts, LpLabels *labels,
                                 LpArchive *out) {
    memset(out, 0, sizeof *out);
    const char *base = (in->name != NULL && in->name[0] != '\0')
                           ? in->name
                           : "archive";
    const uint8_t *data = in->data;
    size_t size = in->size;
    uint64_t off = 8u;
    const uint8_t *long_data = NULL;
    size_t long_len = 0u;
    int have_long = 0;
    int fail_rc = LANG_LINK_ERR_BAD_ELF;
    while (off < (uint64_t)size) {
        uint64_t hdr_off = off;
        if ((uint64_t)size - off < 60u) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         input_index, in->name,
                         "malformed thin archive: truncated member header "
                         "at offset %llu",
                         (unsigned long long)hdr_off);
            goto fail;
        }
        const uint8_t *hdr = data + (size_t)off;
        uint64_t msize = 0u;
        if (!lp_parse_ar_decimal(hdr + 48, 10u, &msize)) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         input_index, in->name,
                         "malformed thin archive: invalid member size at "
                         "offset %llu",
                         (unsigned long long)hdr_off);
            goto fail;
        }
        if (hdr[58] != '`' || hdr[59] != '\n') {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         input_index, in->name,
                         "malformed thin archive: bad member terminator at "
                         "offset %llu",
                         (unsigned long long)hdr_off);
            goto fail;
        }
        char namebuf[17];
        size_t field_len = 16u;
        while (field_len > 0u && hdr[field_len - 1u] == ' ') {
            field_len--;
        }
        memcpy(namebuf, hdr, field_len);
        namebuf[field_len] = '\0';
        int inline_member = 0;
        int skip = 0;
        if (field_len == 1u && namebuf[0] == '/') {
            inline_member = 1;
            skip = 1;
        } else if (field_len == 2u && namebuf[0] == '/' &&
                   namebuf[1] == '/') {
            inline_member = 1;
            skip = 1;
        } else if (field_len >= 7u &&
                   memcmp(namebuf, "/SYM64/", 7u) == 0) {
            inline_member = 1;
            skip = 1;
        }
        const uint8_t *payload = NULL;
        size_t payload_len = 0u;
        if (inline_member) {
            if (msize > (uint64_t)size - off - 60u) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_BAD_ELF, input_index, in->name,
                             "malformed thin archive: inline member at "
                             "offset %llu extends past end of file",
                             (unsigned long long)hdr_off);
                goto fail;
            }
            payload = data + (size_t)(off + 60u);
            payload_len = (size_t)msize;
            if (field_len == 2u && namebuf[0] == '/' &&
                namebuf[1] == '/') {
                long_data = payload;
                long_len = payload_len;
                have_long = 1;
            }
        }
        const uint8_t *member_name = NULL;
        size_t member_name_len = 0u;
        size_t bsd_name_len = 0u;
        if (!skip) {
            if (field_len > 3u && namebuf[0] == '#' &&
                namebuf[1] == '1' && namebuf[2] == '/') {
                uint64_t ext_len = 0u;
            if (!lp_parse_ar_decimal((const uint8_t *)namebuf + 3u,
                                     field_len - 3u, &ext_len) ||
                ext_len == 0u ||
                ext_len > (uint64_t)size - off - 60u) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_BAD_ELF, input_index, in->name,
                             "malformed thin archive: bad BSD extended name "
                             "at offset %llu",
                             (unsigned long long)hdr_off);
                goto fail;
            }
            member_name = data + (size_t)(off + 60u);
            member_name_len = (size_t)ext_len;
            while (member_name_len > 0u &&
                   member_name[member_name_len - 1u] == '\0') {
                member_name_len--;
            }
                bsd_name_len = (size_t)ext_len;
            } else if (field_len > 1u && namebuf[0] == '/') {
                uint64_t long_off = 0u;
                if (!lp_parse_ar_decimal((const uint8_t *)namebuf + 1u,
                                         field_len - 1u, &long_off)) {
                    lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                                 LANG_LINK_ERR_BAD_ELF, input_index,
                                 in->name,
                                 "malformed thin archive: invalid long-name "
                                 "reference at offset %llu",
                                 (unsigned long long)hdr_off);
                    goto fail;
                }
                if (!have_long || long_off >= (uint64_t)long_len) {
                    lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                                 LANG_LINK_ERR_BAD_ELF, input_index,
                                 in->name,
                                 "malformed thin archive: long-name offset "
                                 "out of range at offset %llu",
                                 (unsigned long long)hdr_off);
                    goto fail;
                }
                const uint8_t *start = long_data + (size_t)long_off;
                size_t avail = long_len - (size_t)long_off;
                size_t nlen = 0u;
                while (nlen < avail && start[nlen] != '\n' &&
                       start[nlen] != '\0') {
                    nlen++;
                }
                while (nlen > 0u && start[nlen - 1u] == '/') {
                    nlen--;
                }
                member_name = start;
                member_name_len = nlen;
            } else {
                member_name = hdr;
                member_name_len = field_len;
                if (member_name_len > 0u &&
                    member_name[member_name_len - 1u] == '/') {
                    member_name_len--;
                }
            }
            if (member_name_len == 0u) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_BAD_ELF, input_index, in->name,
                             "malformed thin archive: empty member name at "
                             "offset %llu",
                             (unsigned long long)hdr_off);
                goto fail;
            }
            char *path = lp_thin_member_path(in->name, member_name,
                                             member_name_len);
            if (path == NULL) {
                fail_rc = LANG_LINK_ERR_NOMEM;
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, fail_rc,
                             input_index, in->name, "%s",
                             lang_link_error_message(fail_rc));
                goto fail;
            }
            uint8_t *mbuf = NULL;
            size_t mlen = 0u;
            int rr = lp_read_file(path, &mbuf, &mlen);
            if (rr != 0) {
                int saved = errno;
                if (strchr(path, '/') != NULL ||
                    strcmp(path, (const char *)member_name) != 0) {
                    free(path);
                    path = lp_strdup_len((const char *)member_name,
                                         member_name_len);
                    if (path != NULL) {
                        rr = lp_read_file(path, &mbuf, &mlen);
                    }
                }
                if (rr != 0) {
                    if (path == NULL) {
                        fail_rc = LANG_LINK_ERR_NOMEM;
                        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, fail_rc,
                                     input_index, in->name, "%s",
                                     lang_link_error_message(fail_rc));
                        goto fail;
                    }
                    fail_rc = rr == -2 ? LANG_LINK_ERR_TOO_LARGE
                                       : LANG_LINK_ERR_IO;
                    lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, fail_rc,
                                 input_index, in->name,
                                 "cannot read thin archive member '%.*s' "
                                 "from '%s': %s",
                                 (int)member_name_len,
                                 (const char *)member_name, path,
                                 strerror(saved));
                    free(path);
                    goto fail;
                }
            }
            free(path);
            int orc = lp_archive_own(out, mbuf);
            if (orc != LANG_LINK_OK) {
                free(mbuf);
                fail_rc = orc;
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, fail_rc,
                             input_index, in->name, "%s",
                             lang_link_error_message(fail_rc));
                goto fail;
            }
            LpArMember *nm = (LpArMember *)realloc(
                out->members, (out->count + 1u) * sizeof *out->members);
            if (nm == NULL) {
                fail_rc = LANG_LINK_ERR_NOMEM;
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, fail_rc,
                             input_index, in->name, "%s",
                             lang_link_error_message(fail_rc));
                goto fail;
            }
            out->members = nm;
            LpArMember *m = &out->members[out->count];
            memset(m, 0, sizeof *m);
            m->data = mbuf;
            m->size = mlen;
            char *label = lp_member_label(base, member_name,
                                          member_name_len);
            if (label == NULL) {
                fail_rc = LANG_LINK_ERR_NOMEM;
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, fail_rc,
                             input_index, in->name, "%s",
                             lang_link_error_message(fail_rc));
                goto fail;
            }
            int lrc = lp_labels_add(labels, label);
            if (lrc != LANG_LINK_OK) {
                fail_rc = lrc;
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, lrc, input_index,
                             in->name, "%s", lang_link_error_message(lrc));
                goto fail;
            }
            m->label = labels->items[labels->count - 1u];
            int src = lp_scan_symbol_names(m->data, m->size, &m->defs,
                                           &m->undefs);
            if (src != LANG_LINK_OK) {
                fail_rc = src;
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, src, input_index,
                             in->name, "%s", lang_link_error_message(src));
                out->count++;
                goto fail;
            }
            out->count++;
        }
        if (inline_member) {
            off += 60u + msize;
            if ((off & 1u) != 0u && off < (uint64_t)size) {
                off++;
            }
        } else {
            off += 60u + bsd_name_len;
            if ((off & 1u) != 0u && off < (uint64_t)size) {
                off++;
            }
        }
    }
    return LANG_LINK_OK;

fail:
    lp_archive_free(out);
    return fail_rc;
}

static int lp_archive_parse(const LangLinkInput *in, size_t input_index,
                            const LangLinkOptions *opts, LpLabels *labels,
                            LpArchive *out) {
    if (in->data != NULL && in->size >= 8u &&
        memcmp(in->data, "!<thin>\n", 8) == 0) {
        return lp_thin_archive_parse(in, input_index, opts, labels, out);
    }
    memset(out, 0, sizeof *out);
    const char *base = (in->name != NULL && in->name[0] != '\0')
                           ? in->name
                           : "archive";
    const uint8_t *data = in->data;
    size_t size = in->size;
    uint64_t off = 8u;
    const uint8_t *long_data = NULL;
    size_t long_len = 0u;
    int have_long = 0;
    int fail_rc = LANG_LINK_ERR_BAD_ELF;
    while (off < (uint64_t)size) {
        uint64_t hdr_off = off;
        if ((uint64_t)size - off < 60u) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         input_index, in->name,
                         "malformed ar archive: truncated member header at "
                         "offset %llu",
                         (unsigned long long)hdr_off);
            goto fail;
        }
        const uint8_t *hdr = data + (size_t)off;
        uint64_t msize = 0u;
        if (!lp_parse_ar_decimal(hdr + 48, 10u, &msize)) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         input_index, in->name,
                         "malformed ar archive: invalid member size at "
                         "offset %llu",
                         (unsigned long long)hdr_off);
            goto fail;
        }
        if (hdr[58] != '`' || hdr[59] != '\n') {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         input_index, in->name,
                         "malformed ar archive: bad member terminator at "
                         "offset %llu",
                         (unsigned long long)hdr_off);
            goto fail;
        }
        if (msize > (uint64_t)size - off - 60u) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         input_index, in->name,
                         "malformed ar archive: member at offset %llu "
                         "extends past end of file",
                         (unsigned long long)hdr_off);
            goto fail;
        }
        const uint8_t *payload = data + (size_t)(off + 60u);
        size_t payload_len = (size_t)msize;
        char namebuf[17];
        size_t field_len = 16u;
        while (field_len > 0u && hdr[field_len - 1u] == ' ') {
            field_len--;
        }
        memcpy(namebuf, hdr, field_len);
        namebuf[field_len] = '\0';
        const uint8_t *member_name = (const uint8_t *)namebuf;
        size_t member_name_len = field_len;
        int skip = 0;
        if (field_len == 1u && namebuf[0] == '/') {
            skip = 1; /* GNU/SysV symbol table */
        } else if (field_len == 2u && namebuf[0] == '/' &&
                   namebuf[1] == '/') {
            long_data = payload;
            long_len = payload_len;
            have_long = 1;
            skip = 1;
        } else if (field_len >= 7u &&
                   memcmp(namebuf, "/SYM64/", 7u) == 0) {
            skip = 1; /* 64-bit symbol table */
        } else if (field_len >= 3u && namebuf[0] == '#' &&
                   namebuf[1] == '1' && namebuf[2] == '/') {
            uint64_t ext_len = 0u;
            if (!lp_parse_ar_decimal((const uint8_t *)namebuf + 3u,
                                     field_len - 3u, &ext_len) ||
                ext_len > (uint64_t)payload_len) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_BAD_ELF, input_index, in->name,
                             "malformed ar archive: bad BSD extended name "
                             "at offset %llu",
                             (unsigned long long)hdr_off);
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
            if (!lp_parse_ar_decimal((const uint8_t *)namebuf + 1u,
                                     field_len - 1u, &long_off)) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_BAD_ELF, input_index, in->name,
                             "malformed ar archive: invalid long-name "
                             "reference at offset %llu",
                             (unsigned long long)hdr_off);
                goto fail;
            }
            if (!have_long || long_off >= (uint64_t)long_len) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_BAD_ELF, input_index, in->name,
                             "malformed ar archive: long-name offset is "
                             "out of range at offset %llu",
                             (unsigned long long)hdr_off);
                goto fail;
            }
            const uint8_t *start = long_data + (size_t)long_off;
            size_t avail = long_len - (size_t)long_off;
            size_t nlen = 0u;
            while (nlen < avail && start[nlen] != '\n' &&
                   start[nlen] != '\0') {
                nlen++;
            }
            while (nlen > 0u && start[nlen - 1u] == '/') {
                nlen--;
            }
            member_name = start;
            member_name_len = nlen;
        } else {
            if (member_name_len > 0u &&
                member_name[member_name_len - 1u] == '/') {
                member_name_len--;
            }
        }
        if (!skip) {
            if (member_name_len == 0u) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_BAD_ELF, input_index, in->name,
                             "malformed ar archive: empty member name at "
                             "offset %llu",
                             (unsigned long long)hdr_off);
                goto fail;
            }
            LpArMember *nm = (LpArMember *)realloc(
                out->members, (out->count + 1u) * sizeof *out->members);
            if (nm == NULL) {
                fail_rc = LANG_LINK_ERR_NOMEM;
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, fail_rc,
                             input_index, in->name, "%s",
                             lang_link_error_message(fail_rc));
                goto fail;
            }
            out->members = nm;
            LpArMember *m = &out->members[out->count];
            memset(m, 0, sizeof *m);
            m->data = payload;
            m->size = payload_len;
            char *label = lp_member_label(base, member_name,
                                          member_name_len);
            if (label == NULL) {
                fail_rc = LANG_LINK_ERR_NOMEM;
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, fail_rc,
                             input_index, in->name, "%s",
                             lang_link_error_message(fail_rc));
                goto fail;
            }
            int lrc = lp_labels_add(labels, label);
            if (lrc != LANG_LINK_OK) {
                fail_rc = lrc;
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, lrc, input_index,
                             in->name, "%s", lang_link_error_message(lrc));
                goto fail;
            }
            m->label = labels->items[labels->count - 1u];
            int src = lp_scan_symbol_names(m->data, m->size, &m->defs,
                                           &m->undefs);
            if (src != LANG_LINK_OK) {
                fail_rc = src;
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, src, input_index,
                             in->name, "%s", lang_link_error_message(src));
                out->count++;
                goto fail;
            }
            out->count++;
        }
        off += 60u + msize;
        if ((off & 1u) != 0u && off < (uint64_t)size) {
            off++;
        }
    }
    return LANG_LINK_OK;

fail:
    lp_archive_free(out);
    return fail_rc;
}

static int lp_expand_inputs(const LangLinkInput *objects, size_t count,
                            const LangLinkOptions *opts,
                            LpResolvedInputs *out) {
    memset(out, 0, sizeof *out);
    size_t archive_count = 0u;
    for (size_t i = 0u; i < count; i++) {
        if (objects[i].data == NULL || objects[i].size < 8u) {
            continue;
        }
        if (memcmp(objects[i].data, "!<thin>\n", 8) == 0 ||
            memcmp(objects[i].data, "!<arch>\n", 8) == 0) {
            archive_count++;
        }
    }
    if (archive_count == 0u) {
        out->view = objects;
        out->count = count;
        return LANG_LINK_OK;
    }
    size_t *slot_by_input = (size_t *)malloc(count * sizeof *slot_by_input);
    LpArchive *archives =
        (LpArchive *)calloc(archive_count, sizeof *archives);
    LpSymTable defined;
    LpSymTable unresolved;
    memset(&defined, 0, sizeof defined);
    memset(&unresolved, 0, sizeof unresolved);
    if (slot_by_input == NULL || archives == NULL) {
        free(slot_by_input);
        free(archives);
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_NOMEM,
                     SIZE_MAX, NULL, "%s",
                     lang_link_error_message(LANG_LINK_ERR_NOMEM));
        lp_labels_free(&out->labels);
        return LANG_LINK_ERR_NOMEM;
    }
    for (size_t i = 0u; i < count; i++) {
        slot_by_input[i] = SIZE_MAX;
    }
    size_t aslot = 0u;
    int rc = LANG_LINK_OK;
    for (size_t i = 0u; i < count; i++) {
        if (objects[i].data == NULL || objects[i].size < 8u ||
            (memcmp(objects[i].data, "!<arch>\n", 8) != 0 &&
             memcmp(objects[i].data, "!<thin>\n", 8) != 0)) {
            continue;
        }
        slot_by_input[i] = aslot;
        rc = lp_archive_parse(&objects[i], i, opts, &out->labels,
                              &archives[aslot]);
        if (rc != LANG_LINK_OK) {
            goto fail;
        }
        aslot++;
    }

    for (size_t i = 0u; i < count && rc == LANG_LINK_OK; i++) {
        if (slot_by_input[i] != SIZE_MAX) {
            continue;
        }
        LpNameVec defs;
        LpNameVec undefs;
        memset(&defs, 0, sizeof defs);
        memset(&undefs, 0, sizeof undefs);
        rc = lp_scan_symbol_names(objects[i].data, objects[i].size, &defs,
                                  &undefs);
        for (size_t k = 0u; k < defs.count && rc == LANG_LINK_OK; k++) {
            size_t idx = 0u;
            if (lp_symtab_get(&defined, defs.items[k], 1, &idx) < 0) {
                rc = LANG_LINK_ERR_NOMEM;
            }
        }
        for (size_t k = 0u; k < undefs.count && rc == LANG_LINK_OK; k++) {
            size_t idx = 0u;
            if (lp_symtab_get(&unresolved, undefs.items[k], 1, &idx) < 0) {
                rc = LANG_LINK_ERR_NOMEM;
            }
        }
        lp_namevec_free(&defs);
        lp_namevec_free(&undefs);
    }
    if (rc == LANG_LINK_OK &&
        opts->output_kind != LANG_LINK_OUTPUT_RELOCATABLE &&
        opts->output_kind != LANG_LINK_OUTPUT_SHARED) {
        const char *roots[2];
        size_t nroots = 0u;
        if (opts->entry_mode == LANG_LINK_ENTRY_SYMBOL) {
            roots[nroots++] = opts->entry_symbol != NULL
                                  ? opts->entry_symbol
                                  : "_start";
        } else if (opts->entry_mode == LANG_LINK_ENTRY_STARTUP_MAIN) {
            roots[nroots++] = opts->entry_symbol != NULL ? opts->entry_symbol
                                                         : "main";
        } else {
            roots[nroots++] = "_start";
            roots[nroots++] = "main";
        }
        for (size_t k = 0u; k < nroots && rc == LANG_LINK_OK; k++) {
            size_t idx = 0u;
            if (lp_symtab_get(&unresolved, roots[k], 1, &idx) < 0) {
                rc = LANG_LINK_ERR_NOMEM;
            }
        }
    }
    int changed = 1;
    while (changed && rc == LANG_LINK_OK) {
        changed = 0;
        for (size_t a = 0u; a < archive_count && rc == LANG_LINK_OK; a++) {
            for (size_t m = 0u; m < archives[a].count; m++) {
                LpArMember *mem = &archives[a].members[m];
                if (mem->selected) {
                    continue;
                }
                int need = 0;
                for (size_t k = 0u; k < mem->defs.count; k++) {
                    const char *name = mem->defs.items[k];
                    if (lp_symtab_find(&unresolved, name) != NULL &&
                        lp_symtab_find(&defined, name) == NULL) {
                        need = 1;
                        break;
                    }
                }
                if (!need) {
                    continue;
                }
                mem->selected = 1;
                changed = 1;
                for (size_t k = 0u; k < mem->defs.count; k++) {
                    size_t idx = 0u;
                    if (lp_symtab_get(&defined, mem->defs.items[k], 1,
                                      &idx) < 0) {
                        rc = LANG_LINK_ERR_NOMEM;
                        break;
                    }
                }
                for (size_t k = 0u; k < mem->undefs.count &&
                                   rc == LANG_LINK_OK;
                     k++) {
                    size_t idx = 0u;
                    if (lp_symtab_get(&unresolved, mem->undefs.items[k], 1,
                                      &idx) < 0) {
                        rc = LANG_LINK_ERR_NOMEM;
                    }
                }
            }
        }
    }
    lp_symtab_free(&defined);
    lp_symtab_free(&unresolved);
    if (rc != LANG_LINK_OK) {
        goto fail;
    }
    size_t out_count = 0u;
    for (size_t i = 0u; i < count; i++) {
        if (slot_by_input[i] == SIZE_MAX) {
            out_count++;
        } else {
            LpArchive *ar = &archives[slot_by_input[i]];
            for (size_t m = 0u; m < ar->count; m++) {
                if (ar->members[m].selected) {
                    out_count++;
                }
            }
        }
    }
    if (out_count == 0u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL,
                     "no input objects (archives contained no selected "
                     "members)");
        rc = LANG_LINK_ERR_INVALID;
        goto fail;
    }
    LangLinkInput *items =
        (LangLinkInput *)calloc(out_count, sizeof *items);
    if (items == NULL) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_NOMEM,
                     SIZE_MAX, NULL, "%s",
                     lang_link_error_message(LANG_LINK_ERR_NOMEM));
        rc = LANG_LINK_ERR_NOMEM;
        goto fail;
    }
    size_t pos = 0u;
    for (size_t i = 0u; i < count; i++) {
        if (slot_by_input[i] == SIZE_MAX) {
            items[pos++] = objects[i];
            continue;
        }
        LpArchive *ar = &archives[slot_by_input[i]];
        for (size_t m = 0u; m < ar->count; m++) {
            LpArMember *mem = &ar->members[m];
            if (!mem->selected) {
                continue;
            }
            items[pos].data = mem->data;
            items[pos].size = mem->size;
            items[pos].name = mem->label;
            pos++;
        }
    }
    size_t total_owned = 0u;
    for (size_t a = 0u; a < archive_count; a++) {
        total_owned += archives[a].owned_count;
    }
    if (total_owned > 0u) {
        out->owned_bufs = (uint8_t **)calloc(total_owned,
                                             sizeof *out->owned_bufs);
        if (out->owned_bufs == NULL) {
            free(items);
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_NOMEM,
                         SIZE_MAX, NULL, "%s",
                         lang_link_error_message(LANG_LINK_ERR_NOMEM));
            rc = LANG_LINK_ERR_NOMEM;
            goto fail_noitems;
        }
        for (size_t a = 0u; a < archive_count; a++) {
            for (size_t k = 0u; k < archives[a].owned_count; k++) {
                out->owned_bufs[out->owned_buf_count++] =
                    archives[a].owned[k];
            }
            archives[a].owned_count = 0u;
        }
    }
    out->owned_items = items;
    out->view = items;
    out->count = out_count;
    for (size_t a = 0u; a < archive_count; a++) {
        lp_archive_free(&archives[a]);
    }
    free(archives);
    free(slot_by_input);
    return LANG_LINK_OK;

fail_noitems:
    free(out->owned_bufs);
    out->owned_bufs = NULL;
    out->owned_buf_count = 0u;
fail:
    lp_symtab_free(&defined);
    lp_symtab_free(&unresolved);
    for (size_t a = 0u; a < archive_count; a++) {
        lp_archive_free(&archives[a]);
    }
    free(archives);
    free(slot_by_input);
    lp_labels_free(&out->labels);
    memset(out, 0, sizeof *out);
    return rc;
}

static const char *lp_reloc_name(const LpObject *views, size_t count,
                                  size_t oi, uint32_t type) {
    int machine = ELF_EXEC_MACHINE_X86_64;
    if (oi < count && views != NULL &&
        views[oi].machine == (uint16_t)LP_EM_AARCH64) {
        machine = ELF_EXEC_MACHINE_AARCH64;
    } else if (oi < count && views != NULL &&
               views[oi].machine == (uint16_t)LP_EM_RISCV) {
        machine = ELF_EXEC_MACHINE_RISCV64;
    }
    return elf_reloc_type_name_for_machine(machine, type);
}

static void lp_diag_relocation_failure(const LangLinkOptions *opts,
                                       const LangLinkInput *inputs,
                                       const LpObject *views, size_t count,
                                       const ElfLinkErrorInfo *info,
                                       int *emitted) {
    if (info == NULL || info->code != LANG_LINK_ERR_RELOC) {
        return;
    }
    size_t oi = info->object_index;
    const char *oname = lp_obj_name(inputs, oi);
    const char *sym = (info->symbol_name != NULL && info->symbol_name[0] != '\0')
                          ? info->symbol_name
                          : "<unknown>";
    const char *sec =
        (info->section_name != NULL && info->section_name[0] != '\0')
            ? info->section_name
            : "<unknown>";
    const char *detail = info->detail != NULL
                             ? info->detail
                             : lang_link_error_message(LANG_LINK_ERR_RELOC);
    if (oi >= count) {
        oi = SIZE_MAX;
        oname = NULL;
    }
    lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_RELOC, oi, oname,
                 "relocation %s (type %u) failed in section '%s' at offset "
                 "0x%llx for symbol '%s' (addend %lld): %s",
                 lp_reloc_name(views, count, oi, info->reloc_type),
                 info->reloc_type, sec,
                 (unsigned long long)info->section_offset, sym,
                 (long long)info->addend, detail);
    *emitted = 1;
}

static void lp_diag_unsupported_info(const LangLinkOptions *opts,
                                     const LangLinkInput *inputs,
                                     const LpObject *views, size_t count,
                                     const ElfLinkErrorInfo *info,
                                     int *emitted) {
    if (info == NULL || info->code != LANG_LINK_ERR_UNSUPPORTED ||
        info->detail == NULL) {
        return;
    }
    size_t oi = info->object_index;
    const char *oname = lp_obj_name(inputs, oi);
    const char *sym =
        (info->symbol_name != NULL && info->symbol_name[0] != '\0')
            ? info->symbol_name
            : "<unknown>";
    const char *sec =
        (info->section_name != NULL && info->section_name[0] != '\0')
            ? info->section_name
            : "<unknown>";
    if (oi >= count) {
        oi = SIZE_MAX;
        oname = NULL;
    }
    int is_tls = 0;
    if (oi < count) {
        uint32_t t = info->reloc_type;
        if (views[oi].machine == (uint16_t)LP_EM_AARCH64) {
            is_tls = (t >= 541u && t <= 573u);
        } else if (views[oi].machine == (uint16_t)LP_EM_RISCV) {
            is_tls = ((t >= 6u && t <= 12u) || t == 21u || t == 22u ||
                      (t >= 29u && t <= 32u) ||
                      (t >= 62u && t <= 65u));
        } else {
            is_tls = ((t >= 16u && t <= 23u) ||
                      (t >= 34u && t <= 36u));
        }
    }
    if (is_tls) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                     LANG_LINK_ERR_UNSUPPORTED, oi, oname,
                     "TLS relocation %s (type %u) in section '%s' at offset "
                     "0x%llx for symbol '%s': %s",
                     lp_reloc_name(views, count, oi, info->reloc_type),
                     info->reloc_type, sec,
                     (unsigned long long)info->section_offset, sym,
                     info->detail);
    } else {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                     LANG_LINK_ERR_UNSUPPORTED, oi, oname,
                     "unsupported relocation %s (type %u) in section '%s' at "
                     "offset 0x%llx for symbol '%s': %s",
                     lp_reloc_name(views, count, oi, info->reloc_type),
                     info->reloc_type, sec,
                     (unsigned long long)info->section_offset, sym,
                     info->detail);
    }
    *emitted = 1;
}

static void lp_diagnose_failure(int code, const LangLinkOptions *opts,
                                const LangLinkInput *inputs,
                                const LpObject *views, size_t count,
                                const ElfLinkErrorInfo *einfo) {
    int emitted = 0;
    if (code == LANG_LINK_ERR_RELOC) {
        lp_diag_relocation_failure(opts, inputs, views, count, einfo,
                                   &emitted);
    }
    if (code == LANG_LINK_ERR_DUPLICATE || code == LANG_LINK_ERR_UNDEFINED) {
        LpSymTable tab;
        memset(&tab, 0, sizeof tab);
        if (lp_collect_symbols(inputs, views, count, &tab) == 0) {
            if (code == LANG_LINK_ERR_DUPLICATE) {
                lp_diag_duplicates(opts, inputs, &tab, &emitted);
            } else {
                lp_diag_entry(opts, &tab, &emitted);
                lp_diag_unresolved(opts, inputs, &tab, &emitted);
            }
        }
        lp_symtab_free(&tab);
    } else if (code == LANG_LINK_ERR_UNSUPPORTED) {
        lp_diag_unsupported_info(opts, inputs, views, count, einfo,
                                 &emitted);
        if (!emitted) {
            lp_diag_unsupported_relocs(opts, views, count, &emitted);
        }
    }
    if (!emitted) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, code, SIZE_MAX, NULL, "%s",
                     lang_link_error_message(code));
    }
}


/* ---------------------------------------------------------------------- */
/* Shared-object inputs (`.so`)                                            */
/* ---------------------------------------------------------------------- */

typedef struct {
    LangLinkInput *filtered; /* NULL when there are no shared inputs */
    size_t filtered_count;
    char **needed;
    size_t needed_count;
    ElfLinkSharedVer *shared_vers;
    size_t shared_ver_count;
    size_t shared_ver_cap;
    char **shared_ver_owned;
    size_t shared_ver_owned_count;
    size_t shared_ver_owned_cap;
} LpSharedInputs;

static void lp_shared_inputs_free(LpSharedInputs *si) {
    if (si == NULL) {
        return;
    }
    if (si->needed != NULL) {
        for (size_t i = 0u; i < si->needed_count; i++) {
            free(si->needed[i]);
        }
        free(si->needed);
    }
    if (si->shared_ver_owned != NULL) {
        for (size_t i = 0u; i < si->shared_ver_owned_count; i++) {
            free(si->shared_ver_owned[i]);
        }
        free(si->shared_ver_owned);
    }
    free(si->shared_vers);
    free(si->filtered);
    memset(si, 0, sizeof *si);
}

static int lp_shared_inputs_add_ver(LpSharedInputs *si, const char *library,
                                    const char *version) {
    if (si == NULL || library == NULL || version == NULL ||
        version[0] == '\0') {
        return LANG_LINK_OK;
    }
    for (size_t i = 0u; i < si->shared_ver_count; i++) {
        if (strcmp(si->shared_vers[i].library, library) == 0 &&
            strcmp(si->shared_vers[i].version, version) == 0) {
            return LANG_LINK_OK;
        }
    }
    if (si->shared_ver_owned_count == si->shared_ver_owned_cap) {
        size_t ncap =
            si->shared_ver_owned_cap == 0u ? 8u : si->shared_ver_owned_cap * 2u;
        char **p = (char **)realloc(si->shared_ver_owned, ncap * sizeof *p);
        if (p == NULL) {
            return LANG_LINK_ERR_NOMEM;
        }
        si->shared_ver_owned = p;
        si->shared_ver_owned_cap = ncap;
    }
    if (si->shared_ver_count == si->shared_ver_cap) {
        size_t ncap = si->shared_ver_cap == 0u ? 8u : si->shared_ver_cap * 2u;
        ElfLinkSharedVer *vp = (ElfLinkSharedVer *)realloc(
            si->shared_vers, ncap * sizeof *vp);
        if (vp == NULL) {
            return LANG_LINK_ERR_NOMEM;
        }
        si->shared_vers = vp;
        si->shared_ver_cap = ncap;
    }
    size_t vlen = strlen(version);
    char *vcopy = (char *)malloc(vlen + 1u);
    if (vcopy == NULL) {
        return LANG_LINK_ERR_NOMEM;
    }
    memcpy(vcopy, version, vlen + 1u);
    si->shared_ver_owned[si->shared_ver_owned_count++] = vcopy;
    si->shared_vers[si->shared_ver_count].library = library;
    si->shared_vers[si->shared_ver_count].version = vcopy;
    si->shared_ver_count++;
    return LANG_LINK_OK;
}

static int lp_shared_vaddr_to_off(const uint8_t *data, size_t size,
                                  uint64_t phoff, uint16_t phentsize,
                                  uint16_t phnum, uint64_t vaddr,
                                  uint64_t need_len, uint64_t *out_off) {
    for (uint16_t i = 0u; i < phnum; i++) {
        const uint8_t *p =
            data + (size_t)phoff + (size_t)i * (size_t)phentsize;
        if (lp_rd32(p) != (uint32_t)LP_PT_LOAD) {
            continue;
        }
        uint64_t off = lp_rd64(p + 8);
        uint64_t seg_va = lp_rd64(p + 16);
        uint64_t filesz = lp_rd64(p + 32);
        if (vaddr >= seg_va && vaddr - seg_va <= filesz &&
            need_len <= filesz - (vaddr - seg_va)) {
            uint64_t diff = vaddr - seg_va;
            if (diff <= UINT64_MAX - off) {
                uint64_t foff = off + diff;
                if (foff <= (uint64_t)size &&
                    need_len <= (uint64_t)size - foff) {
                    *out_off = foff;
                    return 1;
                }
            }
        }
    }
    return 0;
}

static void lp_shared_parse_verdefs(const uint8_t *data, size_t size,
                                    uint64_t phoff, uint16_t phentsize,
                                    uint16_t phnum, uint64_t str_off,
                                    uint64_t strsz, uint64_t verdef_va,
                                    uint64_t verdef_num, const char *lib_name,
                                    LpSharedInputs *si) {
    uint64_t vd_off = 0u;
    if (verdef_num == 0u ||
        !lp_shared_vaddr_to_off(data, size, phoff, phentsize, phnum,
                                verdef_va, 20u, &vd_off)) {
        return;
    }
    uint64_t pos = vd_off;
    for (uint64_t n = 0u; n < verdef_num && n < 4096u; n++) {
        if (pos > (uint64_t)size || (uint64_t)size - pos < 20u) {
            break;
        }
        const uint8_t *p = data + (size_t)pos;
        uint16_t vd_ver = lp_rd16(p);
        uint16_t vd_flags = lp_rd16(p + 2u);
        uint16_t vd_cnt = lp_rd16(p + 6u);
        uint32_t vd_aux = lp_rd32(p + 12u);
        uint32_t vd_next = lp_rd32(p + 16u);
        if (vd_ver != 1u || vd_cnt == 0u) {
            break;
        }
        if ((vd_flags & LP_VER_FLG_BASE) == 0u &&
            (uint64_t)vd_aux <= (uint64_t)size - pos &&
            (uint64_t)size - (pos + (uint64_t)vd_aux) >= 8u) {
            uint32_t vda_name = lp_rd32(data + (size_t)(pos + vd_aux));
            if ((uint64_t)vda_name < strsz) {
                const uint8_t *s =
                    data + (size_t)str_off + (size_t)vda_name;
                size_t avail = (size_t)(strsz - (uint64_t)vda_name);
                const uint8_t *nul = (const uint8_t *)memchr(s, 0, avail);
                if (nul != NULL && nul != s) {
                    (void)lp_shared_inputs_add_ver(si, lib_name,
                                                   (const char *)s);
                }
            }
        }
        if (vd_next == 0u || (uint64_t)vd_next > (uint64_t)size - pos) {
            break;
        }
        pos += (uint64_t)vd_next;
    }
}

static int lp_input_is_shared_elf(const uint8_t *data, size_t size) {
    if (data == NULL || size < (size_t)LP_ELF_HDR_SIZE) {
        return 0;
    }
    if (memcmp(data, "\x7f" "ELF", 4u) != 0) {
        return 0;
    }
    if (data[4] != 2u || data[5] != 1u || data[6] != 1u) {
        return 0;
    }
    return lp_rd16(data + 16) == (uint16_t)LP_ET_DYN;
}

static int lp_shared_basename_copy(const LangLinkInput *in, size_t index,
                                   const LangLinkOptions *opts,
                                   char **out_name) {
    const char *name = in->name == NULL ? "" : in->name;
    const char *slash = strrchr(name, '/');
    const char *base = slash == NULL ? name : slash + 1;
    if (base[0] == '\0') {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     index, in->name,
                     "shared object input has no DT_SONAME and no usable "
                     "input filename");
        return LANG_LINK_ERR_INVALID;
    }
    size_t n = strlen(base);
    char *copy = (char *)malloc(n + 1u);
    if (copy == NULL) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_NOMEM,
                     index, in->name, "%s",
                     lang_link_error_message(LANG_LINK_ERR_NOMEM));
        return LANG_LINK_ERR_NOMEM;
    }
    memcpy(copy, base, n + 1u);
    *out_name = copy;
    return LANG_LINK_OK;
}

static int lp_shared_need_name(const LangLinkInput *in, size_t index,
                               const LangLinkOptions *opts, char **out_name,
                               LpSharedInputs *ver_sink) {
    *out_name = NULL;
    const uint8_t *data = in->data;
    size_t size = in->size;
    if (data == NULL || size < (size_t)LP_ELF_HDR_SIZE) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                     index, in->name, "truncated ELF header");
        return LANG_LINK_ERR_BAD_ELF;
    }
    if (memcmp(data, "\x7f" "ELF", 4u) != 0 || data[4] != 2u ||
        data[5] != 1u || data[6] != 1u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                     index, in->name, "malformed shared object ELF header");
        return LANG_LINK_ERR_BAD_ELF;
    }
    uint16_t shared_machine = lp_rd16(data + 18);
    if (shared_machine != (uint16_t)LP_EM_X86_64 &&
        shared_machine != (uint16_t)LP_EM_AARCH64) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_UNSUPPORTED,
                     index, in->name,
                     "shared object input must be x86-64 or AArch64 "
                     "(e_machine %u)",
                     (unsigned)shared_machine);
        return LANG_LINK_ERR_UNSUPPORTED;
    }
    if (lp_rd32(data + 20) != 1u ||
        lp_rd16(data + 52) != (uint16_t)LP_ELF_HDR_SIZE) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                     index, in->name, "malformed shared object ELF header");
        return LANG_LINK_ERR_BAD_ELF;
    }
    uint64_t phoff = lp_rd64(data + 32);
    uint16_t phentsize = lp_rd16(data + 54);
    uint16_t phnum = lp_rd16(data + 56);
    if (phnum == 0u || phnum == 0xffffu ||
        phentsize < (uint16_t)LP_PHDR_SIZE) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                     index, in->name,
                     "shared object has no usable program header table");
        return LANG_LINK_ERR_BAD_ELF;
    }
    if (phoff > (uint64_t)size ||
        (uint64_t)phentsize * (uint64_t)phnum >
            (uint64_t)size - phoff) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                     index, in->name,
                     "shared object program headers are outside the file");
        return LANG_LINK_ERR_BAD_ELF;
    }
    uint64_t dyn_off = 0u;
    uint64_t dyn_size = 0u;
    int have_dyn = 0;
    for (uint16_t i = 0u; i < phnum; i++) {
        const uint8_t *p =
            data + (size_t)phoff + (size_t)i * (size_t)phentsize;
        uint32_t p_type = lp_rd32(p);
        if (p_type == (uint32_t)LP_PT_DYNAMIC) {
            uint64_t off = lp_rd64(p + 8);
            uint64_t filesz = lp_rd64(p + 32);
            if (off > (uint64_t)size ||
                filesz > (uint64_t)size - off ||
                filesz % (uint64_t)LP_DYN_SIZE != 0u) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_BAD_ELF, index, in->name,
                             "shared object PT_DYNAMIC is outside the file");
                return LANG_LINK_ERR_BAD_ELF;
            }
            dyn_off = off;
            dyn_size = filesz;
            have_dyn = 1;
            break;
        }
    }
    if (!have_dyn) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_UNSUPPORTED,
                     index, in->name,
                     "shared object input has no PT_DYNAMIC segment");
        return LANG_LINK_ERR_UNSUPPORTED;
    }
    uint64_t strtab_vaddr = 0u;
    uint64_t strsz = 0u;
    uint64_t soname_off = 0u;
    uint64_t verdef_vaddr = 0u;
    uint64_t verdef_num = 0u;
    int have_strtab = 0;
    int have_strsz = 0;
    int have_soname = 0;
    int have_verdef = 0;
    size_t dn = (size_t)(dyn_size / (uint64_t)LP_DYN_SIZE);
    for (size_t i = 0u; i < dn; i++) {
        const uint8_t *p = data + (size_t)dyn_off + i * (size_t)LP_DYN_SIZE;
        uint64_t tag = lp_rd64(p);
        uint64_t val = lp_rd64(p + 8);
        if (tag == (uint64_t)LP_DT_NULL) {
            break;
        }
        if (tag == (uint64_t)LP_DT_STRTAB) {
            strtab_vaddr = val;
            have_strtab = 1;
        } else if (tag == (uint64_t)LP_DT_STRSZ) {
            strsz = val;
            have_strsz = 1;
        } else if (tag == (uint64_t)LP_DT_SONAME) {
            soname_off = val;
            have_soname = 1;
        } else if (tag == (uint64_t)LP_DT_VERDEF) {
            verdef_vaddr = val;
            have_verdef = 1;
        } else if (tag == (uint64_t)LP_DT_VERDEFNUM) {
            verdef_num = val;
        }
    }
    uint64_t mapped_str_off = 0u;
    int str_mapped = 0;
    if (have_strtab && have_strsz && strsz > 0u) {
        str_mapped = lp_shared_vaddr_to_off(data, size, phoff, phentsize,
                                            phnum, strtab_vaddr, strsz,
                                            &mapped_str_off);
    }
    if (have_soname && have_strtab && have_strsz && strsz > 0u &&
        soname_off < strsz) {
        if (!str_mapped) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_BAD_ELF,
                         index, in->name,
                         "shared object DT_STRTAB is not mapped by a "
                         "PT_LOAD segment");
            return LANG_LINK_ERR_BAD_ELF;
        }
        const uint8_t *str =
            data + (size_t)mapped_str_off + (size_t)soname_off;
        size_t avail = (size_t)(strsz - soname_off);
        const uint8_t *nul = (const uint8_t *)memchr(str, 0, avail);
        if (nul == NULL || nul == str) {
            int brc = lp_shared_basename_copy(in, index, opts, out_name);
            if (brc == LANG_LINK_OK && ver_sink != NULL && have_verdef &&
                verdef_num > 0u && str_mapped) {
                lp_shared_parse_verdefs(data, size, phoff, phentsize, phnum,
                                        mapped_str_off, strsz, verdef_vaddr,
                                        verdef_num, *out_name, ver_sink);
            }
            return brc;
        }
        size_t n = (size_t)(nul - str);
        char *copy = (char *)malloc(n + 1u);
        if (copy == NULL) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_NOMEM,
                         index, in->name, "%s",
                         lang_link_error_message(LANG_LINK_ERR_NOMEM));
            return LANG_LINK_ERR_NOMEM;
        }
        memcpy(copy, str, n);
        copy[n] = '\0';
        *out_name = copy;
        if (ver_sink != NULL && have_verdef && verdef_num > 0u &&
            str_mapped) {
            lp_shared_parse_verdefs(data, size, phoff, phentsize, phnum,
                                    mapped_str_off, strsz, verdef_vaddr,
                                    verdef_num, *out_name, ver_sink);
        }
        return LANG_LINK_OK;
    }
    int brc = lp_shared_basename_copy(in, index, opts, out_name);
    if (brc == LANG_LINK_OK && ver_sink != NULL && have_verdef &&
        verdef_num > 0u && str_mapped) {
        lp_shared_parse_verdefs(data, size, phoff, phentsize, phnum,
                                mapped_str_off, strsz, verdef_vaddr,
                                verdef_num, *out_name, ver_sink);
    }
    return brc;
}

static int lp_collect_shared_inputs(const LangLinkInput *objects, size_t count,
                                    const LangLinkOptions *opts,
                                    LpSharedInputs *out) {
    memset(out, 0, sizeof *out);
    size_t shared_count = 0u;
    for (size_t i = 0u; i < count; i++) {
        if (lp_input_is_shared_elf(objects[i].data, objects[i].size)) {
            shared_count++;
        }
    }
    size_t explicit_needed = opts->needed_library_count;
    if (shared_count == 0u && explicit_needed == 0u) {
        return LANG_LINK_OK;
    }
    int allow_shared = opts->output_kind == LANG_LINK_OUTPUT_SHARED ||
                       opts->output_kind == LANG_LINK_OUTPUT_DYNAMIC ||
                       opts->output_kind == LANG_LINK_OUTPUT_DYNAMIC_PIE;
    if (shared_count > 0u && !allow_shared) {
        for (size_t i = 0u; i < count; i++) {
            if (lp_input_is_shared_elf(objects[i].data, objects[i].size)) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_UNSUPPORTED, i, objects[i].name,
                             "shared object input is only supported with "
                             "--shared or --dynamic output");
                break;
            }
        }
        return LANG_LINK_ERR_UNSUPPORTED;
    }
    if (!allow_shared) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL,
                     "needed libraries are only supported with --shared or "
                     "--dynamic output");
        return LANG_LINK_ERR_INVALID;
    }
    size_t total_needed = explicit_needed + shared_count;
    if (total_needed < explicit_needed ||
        total_needed > SIZE_MAX / sizeof(char *)) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_TOO_LARGE,
                     SIZE_MAX, NULL, "too many needed libraries");
        return LANG_LINK_ERR_TOO_LARGE;
    }
    LangLinkInput *filtered = NULL;
    if (shared_count > 0u) {
        filtered = (LangLinkInput *)calloc(count == 0u ? 1u : count,
                                           sizeof *filtered);
        if (filtered == NULL) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_NOMEM,
                         SIZE_MAX, NULL, "%s",
                         lang_link_error_message(LANG_LINK_ERR_NOMEM));
            return LANG_LINK_ERR_NOMEM;
        }
    }
    char **needed = (char **)calloc(total_needed == 0u ? 1u : total_needed,
                                    sizeof *needed);
    if (needed == NULL) {
        free(filtered);
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_NOMEM,
                     SIZE_MAX, NULL, "%s",
                     lang_link_error_message(LANG_LINK_ERR_NOMEM));
        return LANG_LINK_ERR_NOMEM;
    }
    size_t ncount = 0u;
    int rc = LANG_LINK_OK;
    for (size_t i = 0u; i < explicit_needed; i++) {
        const char *nm = opts->needed_libraries[i];
        int dup = 0;
        for (size_t k = 0u; k < ncount; k++) {
            if (strcmp(needed[k], nm) == 0) {
                dup = 1;
                break;
            }
        }
        if (dup) {
            continue;
        }
        size_t len = strlen(nm);
        char *copy = (char *)malloc(len + 1u);
        if (copy == NULL) {
            rc = LANG_LINK_ERR_NOMEM;
            break;
        }
        memcpy(copy, nm, len + 1u);
        needed[ncount++] = copy;
    }
    size_t fcount = 0u;
    uint16_t shared_machine = 0u;
    size_t shared_machine_index = 0u;
    for (size_t i = 0u; i < count && rc == LANG_LINK_OK; i++) {
        if (!lp_input_is_shared_elf(objects[i].data, objects[i].size)) {
            if (filtered != NULL) {
                filtered[fcount++] = objects[i];
            }
            continue;
        }
        if (shared_machine == 0u && objects[i].size >= (size_t)LP_ELF_HDR_SIZE) {
            shared_machine = lp_rd16(objects[i].data + 18);
            shared_machine_index = i;
        }
        char *name = NULL;
        rc = lp_shared_need_name(&objects[i], i, opts, &name, out);
        if (rc != LANG_LINK_OK) {
            break;
        }
        int dup = 0;
        const char *canon = name;
        for (size_t k = 0u; k < ncount; k++) {
            if (strcmp(needed[k], name) == 0) {
                dup = 1;
                canon = needed[k];
                break;
            }
        }
        if (dup) {
            for (size_t sv = 0u; sv < out->shared_ver_count; sv++) {
                if (out->shared_vers[sv].library == name) {
                    out->shared_vers[sv].library = canon;
                }
            }
            free(name);
            continue;
        }
        needed[ncount++] = name;
    }
    if (rc == LANG_LINK_OK && shared_machine != 0u && fcount > 0u) {
        uint16_t obj_machine = 0u;
        for (size_t i = 0u; i < fcount; i++) {
            if (filtered[i].size >= (size_t)LP_ELF_HDR_SIZE) {
                obj_machine = lp_rd16(filtered[i].data + 18);
                break;
            }
        }
        if (obj_machine != 0u && obj_machine != shared_machine) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_UNSUPPORTED,
                         shared_machine_index,
                         objects[shared_machine_index].name,
                         "cannot mix x86-64 and AArch64 input objects in one "
                         "link");
            rc = LANG_LINK_ERR_UNSUPPORTED;
        }
    }
    if (rc == LANG_LINK_OK && shared_count > 0u && fcount == 0u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL,
                     "at least one relocatable object is required when "
                     "linking shared object inputs");
        rc = LANG_LINK_ERR_INVALID;
    }
    if (rc != LANG_LINK_OK) {
        for (size_t i = 0u; i < ncount; i++) {
            free(needed[i]);
        }
        free(needed);
        free(filtered);
        return rc;
    }
    out->filtered = filtered;
    out->filtered_count = fcount;
    out->needed = needed;
    out->needed_count = ncount;
    return LANG_LINK_OK;
}

/* ---------------------------------------------------------------------- */
/* GNU ld linker script subset                                            */
/* ---------------------------------------------------------------------- */

typedef struct {
    char *name;
    uint64_t value;
    int provide;
} LpScriptSymbol;

typedef struct {
    char *entry;
    uint64_t base;
    int has_base;
    uint64_t mem_origin;
    int has_mem_origin;
    uint64_t text_vaddr;
    uint64_t text_align;
    LpScriptSymbol *syms;
    size_t sym_count;
    size_t sym_cap;
} LpScript;

static void lp_script_free(LpScript *s) {
    if (s == NULL) {
        return;
    }
    free(s->entry);
    for (size_t i = 0u; i < s->sym_count; i++) {
        free(s->syms[i].name);
    }
    free(s->syms);
    memset(s, 0, sizeof *s);
}

static int lp_script_add_sym(LpScript *s, const char *name, uint64_t value,
                             int provide) {
    if (s->sym_count == s->sym_cap) {
        size_t ncap = s->sym_cap == 0u ? 8u : s->sym_cap * 2u;
        if (ncap < s->sym_cap || ncap > SIZE_MAX / sizeof *s->syms) {
            return LANG_LINK_ERR_NOMEM;
        }
        LpScriptSymbol *p =
            (LpScriptSymbol *)realloc(s->syms, ncap * sizeof *s->syms);
        if (p == NULL) {
            return LANG_LINK_ERR_NOMEM;
        }
        s->syms = p;
        s->sym_cap = ncap;
    }
    char *copy = lp_strdup_len(name, strlen(name));
    if (copy == NULL) {
        return LANG_LINK_ERR_NOMEM;
    }
    LpScriptSymbol *e = &s->syms[s->sym_count++];
    e->name = copy;
    e->value = value;
    e->provide = provide;
    return LANG_LINK_OK;
}

typedef struct {
    const uint8_t *src;
    size_t len;
    size_t pos;
    int line;
    const char *path;
    const LangLinkOptions *opts;
} LpScriptParser;

static void lp_sp_diag(LpScriptParser *p, int code, const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (p->opts != NULL && p->opts->on_diagnostic != NULL) {
        char full[640];
        (void)snprintf(full, sizeof full, "linker script %s:%d: %s",
                       p->path, p->line, msg);
        LangLinkDiagnostic d;
        memset(&d, 0, sizeof d);
        d.severity = LANG_LINK_DIAG_ERROR;
        d.code = code;
        d.object_index = SIZE_MAX;
        d.object_name = p->path;
        d.message = full;
        p->opts->on_diagnostic(p->opts->diag_user_data, &d);
    } else {
        fprintf(stderr, "linker script %s:%d: error: %s\n", p->path,
                p->line, msg);
    }
}

static void lp_sp_skip_ws(LpScriptParser *p) {
    for (;;) {
        while (p->pos < p->len) {
            uint8_t c = p->src[p->pos];
            if (c == '\n') {
                p->line++;
                p->pos++;
            } else if (c == ' ' || c == '\t' || c == '\r' ||
                       c == '\f' || c == '\v') {
                p->pos++;
            } else {
                break;
            }
        }
        if (p->pos + 1u < p->len && p->src[p->pos] == '/' &&
            p->src[p->pos + 1u] == '*') {
            p->pos += 2u;
            while (p->pos + 1u < p->len &&
                   !(p->src[p->pos] == '*' &&
                     p->src[p->pos + 1u] == '/')) {
                if (p->src[p->pos] == '\n') {
                    p->line++;
                }
                p->pos++;
            }
            if (p->pos + 1u < p->len) {
                p->pos += 2u;
            } else {
                p->pos = p->len;
            }
            continue;
        }
        if (p->pos + 1u < p->len && p->src[p->pos] == '/' &&
            p->src[p->pos + 1u] == '/') {
            while (p->pos < p->len && p->src[p->pos] != '\n') {
                p->pos++;
            }
            continue;
        }
        if (p->pos < p->len && p->src[p->pos] == '#') {
            while (p->pos < p->len && p->src[p->pos] != '\n') {
                p->pos++;
            }
            continue;
        }
        break;
    }
}

static int lp_sp_word(LpScriptParser *p, char *buf, size_t cap) {
    lp_sp_skip_ws(p);
    size_t n = 0u;
    while (p->pos < p->len) {
        uint8_t c = p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
            c == '(' || c == ')' || c == '{' || c == '}' || c == ';' ||
            c == ':' || c == '=' || c == ',') {
            break;
        }
        if (n + 1u >= cap) {
            return -1;
        }
        buf[n++] = (char)c;
        p->pos++;
    }
    buf[n] = '\0';
    return n == 0u ? -1 : 0;
}

static int lp_sp_peek_char(LpScriptParser *p, char c) {
    lp_sp_skip_ws(p);
    return p->pos < p->len && (char)p->src[p->pos] == c;
}

static int lp_sp_expect_char(LpScriptParser *p, char c) {
    lp_sp_skip_ws(p);
    if (p->pos < p->len && (char)p->src[p->pos] == c) {
        p->pos++;
        return 1;
    }
    return 0;
}

static int lp_sp_u64(LpScriptParser *p, uint64_t *out) {
    lp_sp_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == '+') {
        p->pos++;
    }
    uint64_t v = 0u;
    int digits = 0;
    if (p->pos + 1u < p->len && p->src[p->pos] == '0' &&
        (p->src[p->pos + 1u] == 'x' || p->src[p->pos + 1u] == 'X')) {
        p->pos += 2u;
        while (p->pos < p->len) {
            uint8_t c = p->src[p->pos];
            uint64_t d = 0u;
            if (c >= '0' && c <= '9') {
                d = (uint64_t)(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                d = (uint64_t)(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                d = (uint64_t)(c - 'A' + 10);
            } else {
                break;
            }
            if (v > (UINT64_MAX - d) / 16u) {
                return -1;
            }
            v = v * 16u + d;
            digits++;
            p->pos++;
        }
    } else {
        while (p->pos < p->len && p->src[p->pos] >= '0' &&
               p->src[p->pos] <= '9') {
            uint64_t d = (uint64_t)(p->src[p->pos] - '0');
            if (v > (UINT64_MAX - d) / 10u) {
                return -1;
            }
            v = v * 10u + d;
            digits++;
            p->pos++;
        }
    }
    if (digits == 0) {
        return -1;
    }
    *out = v;
    return 0;
}

/* Integer expression arithmetic for linker-script assignments:
 *   expr    := and ('|' and)*
 *   and     := add ('&' add)*
 *   add     := term (('+'|'-') term)*
 *   term    := unary (('*'|'/'|'%'|'<<'|'>>') unary)*
 *   unary   := ('-'|'~'|'+') unary | '(' expr ')' | integer
 * Integer/hex constants only; bare symbol names, AT> and section-address
 * functions are still rejected. */
static int lp_sp_expr(LpScriptParser *p, uint64_t *out, int depth);

static int lp_sp_expr_unary(LpScriptParser *p, uint64_t *out, int depth) {
    if (depth > 32) {
        return -1;
    }
    lp_sp_skip_ws(p);
    if (p->pos >= p->len) {
        return -1;
    }
    uint8_t c = p->src[p->pos];
    if (c == '(') {
        p->pos++;
        uint64_t v = 0u;
        if (lp_sp_expr(p, &v, depth + 1) != 0) {
            return -1;
        }
        if (!lp_sp_expect_char(p, ')')) {
            return -1;
        }
        *out = v;
        return 0;
    }
    if (c == '-' || c == '~' || c == '+') {
        p->pos++;
        uint64_t v = 0u;
        if (lp_sp_expr_unary(p, &v, depth + 1) != 0) {
            return -1;
        }
        if (c == '-') {
            *out = (uint64_t)0u - v;
        } else if (c == '~') {
            *out = ~v;
        } else {
            *out = v;
        }
        return 0;
    }
    return lp_sp_u64(p, out);
}

static int lp_sp_expr_term(LpScriptParser *p, uint64_t *out, int depth) {
    uint64_t v = 0u;
    if (lp_sp_expr_unary(p, &v, depth) != 0) {
        return -1;
    }
    for (;;) {
        lp_sp_skip_ws(p);
        if (p->pos >= p->len) {
            break;
        }
        char c = (char)p->src[p->pos];
        char n = p->pos + 1u < p->len ? (char)p->src[p->pos + 1u] : '\0';
        char op = 0;
        size_t adv = 1u;
        if (c == '*' || c == '/' || c == '%') {
            op = c;
        } else if (c == '<' && n == '<') {
            op = 'l';
            adv = 2u;
        } else if (c == '>' && n == '>') {
            op = 'r';
            adv = 2u;
        } else {
            break;
        }
        p->pos += adv;
        uint64_t rhs = 0u;
        if (lp_sp_expr_unary(p, &rhs, depth) != 0) {
            return -1;
        }
        switch (op) {
        case '*':
            v = v * rhs;
            break;
        case '/':
        case '%':
            if (rhs == 0u) {
                return -1;
            }
            v = op == '/' ? v / rhs : v % rhs;
            break;
        case 'l':
            v = rhs >= 64u ? 0u : (v << rhs);
            break;
        default:
            v = rhs >= 64u ? 0u : (v >> rhs);
            break;
        }
    }
    *out = v;
    return 0;
}

static int lp_sp_expr_add(LpScriptParser *p, uint64_t *out, int depth) {
    uint64_t v = 0u;
    if (lp_sp_expr_term(p, &v, depth) != 0) {
        return -1;
    }
    for (;;) {
        lp_sp_skip_ws(p);
        if (p->pos >= p->len) {
            break;
        }
        char c = (char)p->src[p->pos];
        if (c != '+' && c != '-') {
            break;
        }
        p->pos++;
        uint64_t rhs = 0u;
        if (lp_sp_expr_term(p, &rhs, depth) != 0) {
            return -1;
        }
        v = c == '+' ? v + rhs : v - rhs;
    }
    *out = v;
    return 0;
}

static int lp_sp_expr_and(LpScriptParser *p, uint64_t *out, int depth) {
    uint64_t v = 0u;
    if (lp_sp_expr_add(p, &v, depth) != 0) {
        return -1;
    }
    for (;;) {
        lp_sp_skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != '&') {
            break;
        }
        p->pos++;
        uint64_t rhs = 0u;
        if (lp_sp_expr_add(p, &rhs, depth) != 0) {
            return -1;
        }
        v &= rhs;
    }
    *out = v;
    return 0;
}

static int lp_sp_expr(LpScriptParser *p, uint64_t *out, int depth) {
    uint64_t v = 0u;
    if (lp_sp_expr_and(p, &v, depth) != 0) {
        return -1;
    }
    for (;;) {
        lp_sp_skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != '|') {
            break;
        }
        p->pos++;
        uint64_t rhs = 0u;
        if (lp_sp_expr_and(p, &rhs, depth) != 0) {
            return -1;
        }
        v |= rhs;
    }
    *out = v;
    return 0;
}

static void lp_sp_skip_braces(LpScriptParser *p) {
    int depth = 0;
    while (p->pos < p->len) {
        uint8_t c = p->src[p->pos];
        if (c == '\n') {
            p->line++;
        }
        if (c == '{') {
            depth++;
        } else if (c == '}') {
            depth--;
            if (depth == 0) {
                p->pos++;
                return;
            }
        } else if (c == '/' && p->pos + 1u < p->len &&
                   p->src[p->pos + 1u] == '*') {
            p->pos += 2u;
            while (p->pos + 1u < p->len &&
                   !(p->src[p->pos] == '*' &&
                     p->src[p->pos + 1u] == '/')) {
                if (p->src[p->pos] == '\n') {
                    p->line++;
                }
                p->pos++;
            }
            if (p->pos + 1u < p->len) {
                p->pos += 2u;
            } else {
                p->pos = p->len;
            }
            continue;
        }
        p->pos++;
    }
}

static int lp_sp_parse_sections(LpScriptParser *p, LpScript *out) {
    if (!lp_sp_expect_char(p, '{')) {
        lp_sp_diag(p, LANG_LINK_ERR_INVALID,
                   "expected '{' after SECTIONS");
        return LANG_LINK_ERR_INVALID;
    }
    for (;;) {
        lp_sp_skip_ws(p);
        if (p->pos >= p->len) {
            lp_sp_diag(p, LANG_LINK_ERR_INVALID,
                       "unterminated SECTIONS block");
            return LANG_LINK_ERR_INVALID;
        }
        if (p->src[p->pos] == '}') {
            p->pos++;
            return LANG_LINK_OK;
        }
        char word[128];
        if (lp_sp_word(p, word, sizeof word) != 0) {
            lp_sp_diag(p, LANG_LINK_ERR_INVALID,
                       "unexpected character in SECTIONS block");
            return LANG_LINK_ERR_INVALID;
        }
        if (lp_sp_peek_char(p, '=')) {
            p->pos++; /* '=' */
            uint64_t val = 0u;
            if (lp_sp_expr(p, &val, 0) != 0) {
                lp_sp_diag(p, LANG_LINK_ERR_UNSUPPORTED,
                           "unsupported expression for '%s' (integer "
                           "arithmetic on constants only)", word);
                return LANG_LINK_ERR_UNSUPPORTED;
            }
            if (strcmp(word, ".") == 0) {
                out->base = val;
                out->has_base = 1;
            } else {
                int rc = lp_script_add_sym(out, word, val, 0);
                if (rc != LANG_LINK_OK) {
                    return rc;
                }
            }
            (void)lp_sp_expect_char(p, ';');
            continue;
        }
        /* Output section entry: capture optional address/ALIGN spec until
         * the ':' at parenthesis depth 0. */
        size_t spec_start = p->pos;
        int depth = 0;
        while (p->pos < p->len) {
            uint8_t c = p->src[p->pos];
            if (c == '\n') {
                p->line++;
            }
            if (c == '(') {
                depth++;
            } else if (c == ')' && depth > 0) {
                depth--;
            } else if (c == ':' && depth == 0) {
                break;
            } else if (c == '}') {
                lp_sp_diag(p, LANG_LINK_ERR_INVALID,
                           "missing ':' after section '%s'", word);
                return LANG_LINK_ERR_INVALID;
            }
            p->pos++;
        }
        if (p->pos >= p->len) {
            lp_sp_diag(p, LANG_LINK_ERR_INVALID,
                       "missing ':' after section '%s'", word);
            return LANG_LINK_ERR_INVALID;
        }
        size_t spec_len = p->pos - spec_start;
        while (spec_len > 0u &&
               (p->src[spec_start] == ' ' ||
                p->src[spec_start] == '\t')) {
            spec_start++;
            spec_len--;
        }
        while (spec_len > 0u &&
               (p->src[spec_start + spec_len - 1u] == ' ' ||
                p->src[spec_start + spec_len - 1u] == '\t')) {
            spec_len--;
        }
        p->pos++; /* ':' */
        lp_sp_skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != '{') {
            lp_sp_diag(p, LANG_LINK_ERR_INVALID,
                       "expected '{...}' body after section '%s :'", word);
            return LANG_LINK_ERR_INVALID;
        }
        lp_sp_skip_braces(p);
        if (spec_len == 0u) {
            continue;
        }
        char spec[128];
        if (spec_len >= sizeof spec) {
            lp_sp_diag(p, LANG_LINK_ERR_UNSUPPORTED,
                       "unsupported section spec for '%s'", word);
            return LANG_LINK_ERR_UNSUPPORTED;
        }
        memcpy(spec, p->src + spec_start, spec_len);
        spec[spec_len] = '\0';
        uint64_t addr = 0u;
        uint64_t align = 0u;
        int have_addr = 0;
        int have_align = 0;
        if (strncmp(spec, "ALIGN", 5u) == 0) {
            const char *q = spec + 5;
            while (*q == ' ' || *q == '\t') {
                q++;
            }
            if (*q != '(') {
                lp_sp_diag(p, LANG_LINK_ERR_UNSUPPORTED,
                           "unsupported section spec '%s' for '%s'", spec,
                           word);
                return LANG_LINK_ERR_UNSUPPORTED;
            }
            q++;
            char *end = NULL;
            errno = 0;
            unsigned long long v = strtoull(q, &end, 0);
            while (end != NULL && (*end == ' ' || *end == '\t')) {
                end++;
            }
            if (errno != 0 || end == q || end == NULL || *end != ')') {
                lp_sp_diag(p, LANG_LINK_ERR_UNSUPPORTED,
                           "unsupported section spec '%s' for '%s'", spec,
                           word);
                return LANG_LINK_ERR_UNSUPPORTED;
            }
            align = (uint64_t)v;
            have_align = 1;
        } else {
            char *end = NULL;
            errno = 0;
            unsigned long long v = strtoull(spec, &end, 0);
            if (errno != 0 || end == spec || end == NULL || *end != '\0') {
                lp_sp_diag(p, LANG_LINK_ERR_UNSUPPORTED,
                           "unsupported section spec '%s' for '%s'", spec,
                           word);
                return LANG_LINK_ERR_UNSUPPORTED;
            }
            addr = (uint64_t)v;
            have_addr = 1;
        }
        if (strcmp(word, ".text") == 0) {
            if (have_addr) {
                if (out->text_vaddr != 0u && out->text_vaddr != addr) {
                    lp_sp_diag(p, LANG_LINK_ERR_INVALID,
                               "conflicting .text addresses in script");
                    return LANG_LINK_ERR_INVALID;
                }
                out->text_vaddr = addr;
            }
            if (have_align) {
                if (align == 0u || (align & (align - 1u)) != 0u ||
                    align > 4096u) {
                    lp_sp_diag(p, LANG_LINK_ERR_UNSUPPORTED,
                               "unsupported .text alignment %llu",
                               (unsigned long long)align);
                    return LANG_LINK_ERR_UNSUPPORTED;
                }
                out->text_align = align;
            }
        } else if (have_addr || have_align) {
            lp_sp_diag(p, LANG_LINK_ERR_UNSUPPORTED,
                       "explicit address/alignment for section '%s' is not "
                       "supported (only .text placement and '. = ADDR' base "
                       "are supported)", word);
            return LANG_LINK_ERR_UNSUPPORTED;
        }
    }
}

static int lp_script_parse_buffer(const uint8_t *data, size_t len,
                                  const char *path,
                                  const LangLinkOptions *opts,
                                  LpScript *out) {
    memset(out, 0, sizeof *out);
    LpScriptParser p;
    memset(&p, 0, sizeof p);
    p.src = data;
    p.len = len;
    p.pos = 0u;
    p.line = 1;
    p.path = path;
    p.opts = opts;
    for (;;) {
        lp_sp_skip_ws(&p);
        if (p.pos >= p.len) {
            return LANG_LINK_OK;
        }
        char word[128];
        if (lp_sp_word(&p, word, sizeof word) != 0) {
            lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                       "unexpected character in linker script");
            lp_script_free(out);
            return LANG_LINK_ERR_INVALID;
        }
        if (strcmp(word, "ENTRY") == 0) {
            if (!lp_sp_expect_char(&p, '(')) {
                lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                           "expected '(' after ENTRY");
                lp_script_free(out);
                return LANG_LINK_ERR_INVALID;
            }
            char sym[128];
            if (lp_sp_word(&p, sym, sizeof sym) != 0 ||
                !lp_sp_expect_char(&p, ')')) {
                lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                           "malformed ENTRY(...) directive");
                lp_script_free(out);
                return LANG_LINK_ERR_INVALID;
            }
            (void)lp_sp_expect_char(&p, ';');
            if (out->entry == NULL) {
                out->entry = lp_strdup_len(sym, strlen(sym));
                if (out->entry == NULL) {
                    lp_script_free(out);
                    return LANG_LINK_ERR_NOMEM;
                }
            }
        } else if (strcmp(word, "ASSERT") == 0) {
            /* ASSERT(expr, "message"): fails the link when expr is 0. */
            if (!lp_sp_expect_char(&p, '(')) {
                lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                           "expected '(' after ASSERT");
                lp_script_free(out);
                return LANG_LINK_ERR_INVALID;
            }
            uint64_t val = 0u;
            if (lp_sp_expr(&p, &val, 0) != 0) {
                lp_sp_diag(&p, LANG_LINK_ERR_UNSUPPORTED,
                           "unsupported ASSERT expression (integer "
                           "arithmetic on constants only)");
                lp_script_free(out);
                return LANG_LINK_ERR_UNSUPPORTED;
            }
            char msg[160];
            msg[0] = '\0';
            if (lp_sp_peek_char(&p, ',')) {
                p.pos++;
                lp_sp_skip_ws(&p);
                if (p.pos < p.len && p.src[p.pos] == '"') {
                    p.pos++;
                    size_t n = 0u;
                    while (p.pos < p.len && p.src[p.pos] != '"') {
                        if (p.src[p.pos] == '\n') {
                            p.line++;
                        }
                        if (n + 1u < sizeof msg) {
                            msg[n++] = (char)p.src[p.pos];
                        }
                        p.pos++;
                    }
                    msg[n] = '\0';
                    if (p.pos < p.len) {
                        p.pos++;
                    }
                }
            }
            if (!lp_sp_expect_char(&p, ')')) {
                lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                           "malformed ASSERT(...) directive");
                lp_script_free(out);
                return LANG_LINK_ERR_INVALID;
            }
            (void)lp_sp_expect_char(&p, ';');
            if (val == 0u) {
                lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                           "ASSERT failed: %s",
                           msg[0] != '\0' ? msg : "assertion is false");
                lp_script_free(out);
                return LANG_LINK_ERR_INVALID;
            }
        } else if (strcmp(word, "INCLUDE") == 0) {
            int paren = lp_sp_expect_char(&p, '(');
            lp_sp_skip_ws(&p);
            char inc[512];
            size_t n = 0u;
            int quoted = 0;
            if (p.pos < p.len && (p.src[p.pos] == '"' ||
                                  p.src[p.pos] == '\'')) {
                uint8_t q = p.src[p.pos++];
                quoted = 1;
                while (p.pos < p.len && p.src[p.pos] != q) {
                    if (n + 1u < sizeof inc) {
                        inc[n++] = (char)p.src[p.pos];
                    }
                    p.pos++;
                }
                if (p.pos < p.len) {
                    p.pos++;
                }
            } else if (lp_sp_word(&p, inc, sizeof inc) != 0) {
                lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                           "malformed INCLUDE directive");
                lp_script_free(out);
                return LANG_LINK_ERR_INVALID;
            } else {
                n = strlen(inc);
            }
            inc[n] = '\0';
            (void)quoted;
            if (paren) {
                (void)lp_sp_expect_char(&p, ')');
            }
            (void)lp_sp_expect_char(&p, ';');
            char pathbuf[1024];
            if (inc[0] != '/' && p.path != NULL) {
                const char *sl = strrchr(p.path, '/');
                if (sl != NULL) {
                    size_t dl = (size_t)(sl - p.path) + 1u;
                    if (dl + n + 1u < sizeof pathbuf) {
                        memcpy(pathbuf, p.path, dl);
                        memcpy(pathbuf + dl, inc, n + 1u);
                    } else {
                        (void)snprintf(pathbuf, sizeof pathbuf, "%s", inc);
                    }
                } else {
                    (void)snprintf(pathbuf, sizeof pathbuf, "%s", inc);
                }
            } else {
                (void)snprintf(pathbuf, sizeof pathbuf, "%s", inc);
            }
            uint8_t *ibuf = NULL;
            size_t ilen = 0u;
            if (lp_read_file(pathbuf, &ibuf, &ilen) != 0) {
                int saved = errno;
                lp_sp_diag(&p, LANG_LINK_ERR_IO,
                           "cannot read INCLUDE file '%s': %s", pathbuf,
                           strerror(saved));
                lp_script_free(out);
                return LANG_LINK_ERR_IO;
            }
            LpScript incs;
            int irc = lp_script_parse_buffer(ibuf, ilen, pathbuf, p.opts,
                                             &incs);
            free(ibuf);
            if (irc != LANG_LINK_OK) {
                lp_script_free(out);
                return irc;
            }
            if (out->entry == NULL && incs.entry != NULL) {
                out->entry = incs.entry;
                incs.entry = NULL;
            }
            if (incs.has_base && !out->has_base) {
                out->base = incs.base;
                out->has_base = 1;
            }
            if (incs.has_mem_origin && !out->has_mem_origin) {
                out->mem_origin = incs.mem_origin;
                out->has_mem_origin = 1;
            }
            if (incs.text_vaddr != 0u && out->text_vaddr == 0u) {
                out->text_vaddr = incs.text_vaddr;
            }
            if (incs.text_align > out->text_align) {
                out->text_align = incs.text_align;
            }
            for (size_t si = 0u; si < incs.sym_count; si++) {
                int src = lp_script_add_sym(out, incs.syms[si].name,
                                            incs.syms[si].value,
                                            incs.syms[si].provide);
                if (src != LANG_LINK_OK) {
                    lp_script_free(&incs);
                    lp_script_free(out);
                    return src;
                }
            }
            lp_script_free(&incs);
        } else if (strcmp(word, "MEMORY") == 0) {
            if (!lp_sp_expect_char(&p, '{')) {
                lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                           "expected '{' after MEMORY");
                lp_script_free(out);
                return LANG_LINK_ERR_INVALID;
            }
            for (;;) {
                lp_sp_skip_ws(&p);
                if (p.pos >= p.len) {
                    lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                               "unterminated MEMORY block");
                    lp_script_free(out);
                    return LANG_LINK_ERR_INVALID;
                }
                if (p.src[p.pos] == '}') {
                    p.pos++;
                    break;
                }
                char rname[96];
                if (lp_sp_word(&p, rname, sizeof rname) != 0) {
                    lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                               "malformed MEMORY region");
                    lp_script_free(out);
                    return LANG_LINK_ERR_INVALID;
                }
                if (lp_sp_expect_char(&p, '(')) {
                    while (p.pos < p.len && p.src[p.pos] != ')') {
                        p.pos++;
                    }
                    (void)lp_sp_expect_char(&p, ')');
                }
                if (!lp_sp_expect_char(&p, ':')) {
                    lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                               "expected ':' in MEMORY region '%s'",
                               rname);
                    lp_script_free(out);
                    return LANG_LINK_ERR_INVALID;
                }
                for (int field = 0; field < 2; field++) {
                    char key[48];
                    if (lp_sp_word(&p, key, sizeof key) != 0 ||
                        !lp_sp_expect_char(&p, '=')) {
                        lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                                   "malformed MEMORY region '%s'", rname);
                        lp_script_free(out);
                        return LANG_LINK_ERR_INVALID;
                    }
                    uint64_t val = 0u;
                    if (lp_sp_expr(&p, &val, 0) != 0) {
                        lp_sp_diag(&p, LANG_LINK_ERR_UNSUPPORTED,
                                   "unsupported MEMORY expression for "
                                   "'%s'", rname);
                        lp_script_free(out);
                        return LANG_LINK_ERR_UNSUPPORTED;
                    }
                    if ((strcmp(key, "ORIGIN") == 0 ||
                         strcmp(key, "org") == 0 ||
                         strcmp(key, "o") == 0) &&
                        !out->has_mem_origin) {
                        out->mem_origin = val;
                        out->has_mem_origin = 1;
                    }
                    if (field == 0) {
                        (void)lp_sp_expect_char(&p, ',');
                    }
                }
                (void)lp_sp_expect_char(&p, ';');
            }
            (void)lp_sp_expect_char(&p, ';');
        } else if (strcmp(word, "SECTIONS") == 0) {
            int rc = lp_sp_parse_sections(&p, out);
            if (rc != LANG_LINK_OK) {
                lp_script_free(out);
                return rc;
            }
        } else if (strcmp(word, "PROVIDE") == 0 ||
                   strcmp(word, "PROVIDE_HIDDEN") == 0) {
            if (!lp_sp_expect_char(&p, '(')) {
                lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                           "expected '(' after %s", word);
                lp_script_free(out);
                return LANG_LINK_ERR_INVALID;
            }
            char sym[128];
            if (lp_sp_word(&p, sym, sizeof sym) != 0 ||
                !lp_sp_expect_char(&p, '=')) {
                lp_sp_diag(&p, LANG_LINK_ERR_INVALID,
                           "malformed %s(...) directive", word);
                lp_script_free(out);
                return LANG_LINK_ERR_INVALID;
            }
            uint64_t val = 0u;
            if (lp_sp_expr(&p, &val, 0) != 0 ||
                !lp_sp_expect_char(&p, ')')) {
                lp_sp_diag(&p, LANG_LINK_ERR_UNSUPPORTED,
                           "unsupported %s value expression (integer "
                           "arithmetic on constants only)", word);
                lp_script_free(out);
                return LANG_LINK_ERR_UNSUPPORTED;
            }
            (void)lp_sp_expect_char(&p, ';');
            int rc = lp_script_add_sym(out, sym, val, 1);
            if (rc != LANG_LINK_OK) {
                lp_script_free(out);
                return rc;
            }
        } else if (strcmp(word, "OUTPUT_FORMAT") == 0 ||
                   strcmp(word, "OUTPUT_ARCH") == 0 ||
                   strcmp(word, "OUTPUT") == 0 ||
                   strcmp(word, "SEARCH_DIR") == 0 ||
                   strcmp(word, "INPUT") == 0 ||
                   strcmp(word, "GROUP") == 0) {
            lp_sp_skip_ws(&p);
            if (p.pos < p.len && p.src[p.pos] == '(') {
                int depth = 0;
                while (p.pos < p.len) {
                    uint8_t c = p.src[p.pos++];
                    if (c == '\n') {
                        p.line++;
                    }
                    if (c == '(') {
                        depth++;
                    } else if (c == ')') {
                        depth--;
                        if (depth == 0) {
                            break;
                        }
                    }
                }
            }
            (void)lp_sp_expect_char(&p, ';');
        } else if (lp_sp_peek_char(&p, '=')) {
            p.pos++;
            uint64_t val = 0u;
            if (lp_sp_expr(&p, &val, 0) != 0) {
                lp_sp_diag(&p, LANG_LINK_ERR_UNSUPPORTED,
                           "unsupported assignment expression for '%s' "
                           "(integer arithmetic on constants only)", word);
                lp_script_free(out);
                return LANG_LINK_ERR_UNSUPPORTED;
            }
            if (strcmp(word, ".") == 0) {
                out->base = val;
                out->has_base = 1;
            } else {
                int rc = lp_script_add_sym(out, word, val, 0);
                if (rc != LANG_LINK_OK) {
                    lp_script_free(out);
                    return rc;
                }
            }
            (void)lp_sp_expect_char(&p, ';');
        } else {
            lp_sp_diag(&p, LANG_LINK_ERR_UNSUPPORTED,
                       "unsupported linker script directive '%s'", word);
            lp_script_free(out);
            return LANG_LINK_ERR_UNSUPPORTED;
        }
    }
}

static int lp_script_load(const char *path, const LangLinkOptions *opts,
                          LpScript *out) {
    uint8_t *buf = NULL;
    size_t len = 0u;
    int rr = lp_read_file(path, &buf, &len);
    if (rr != 0) {
        int saved = errno;
        int code = rr == -2 ? LANG_LINK_ERR_TOO_LARGE : LANG_LINK_ERR_IO;
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, code, SIZE_MAX, path,
                     "cannot read linker script '%s': %s", path,
                     strerror(saved));
        return code;
    }
    int rc = lp_script_parse_buffer(buf, len, path, opts, out);
    free(buf);
    return rc;
}

/* ---------------------------------------------------------------------- */
/* Symbol versioning diagnostics                                          */
/* ---------------------------------------------------------------------- */

/* Validate ELF symbol versioning syntax in relocatable inputs.  Both
 * `.gnu.version*` sections and `name@VER` / `name@@VER` symbol bindings are
 * supported across relocatable, static, shared and dynamic links; only
 * malformed `@` suffixes (such as `foo@`, `@VER`, or `foo@@@V1`) are
 * rejected here. */
static int lp_check_symbol_versioning(const LpObject *obj, size_t index,
                                      const LangLinkOptions *opts) {
    uint32_t symtab_idx = 0u, strtab_idx = 0u;
    size_t sym_count = 0u;
    LpShdr symtab_sh;
    memset(&symtab_sh, 0, sizeof symtab_sh);
    int found = lp_find_symtab(obj, &symtab_idx, &strtab_idx, &sym_count,
                               &symtab_sh);
    if (found <= 0) {
        return found < 0 ? LANG_LINK_ERR_BAD_ELF : LANG_LINK_OK;
    }
    LpShdr str_sh;
    if (lp_shdr_at(obj, strtab_idx, &str_sh) != LANG_LINK_OK ||
        str_sh.offset > (uint64_t)obj->size ||
        str_sh.size > (uint64_t)obj->size - str_sh.offset) {
        return LANG_LINK_OK;
    }
    const uint8_t *strdata = obj->data + (size_t)str_sh.offset;
    size_t str_len = (size_t)str_sh.size;
    for (size_t s = 0u; s < sym_count; s++) {
        const uint8_t *p = obj->data + (size_t)symtab_sh.offset +
                           s * (size_t)LP_ELF_SYM_SIZE;
        uint32_t name_off = lp_rd32(p);
        if (name_off == 0u) {
            continue;
        }
        const char *sym_name = "";
        if (lp_get_cstr(strdata, str_len, name_off, &sym_name) !=
            LANG_LINK_OK) {
            continue;
        }
        const char *at = strchr(sym_name, '@');
        if (at != NULL) {
            const char *v = at + 1;
            if (*v == '@') {
                v++;
            }
            if (at == sym_name || *v == '\0' || strchr(v, '@') != NULL) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_BAD_ELF, index, obj->name,
                             "malformed versioned symbol name '%s'",
                             sym_name);
                return LANG_LINK_ERR_BAD_ELF;
            }
        }
    }
    return LANG_LINK_OK;
}

/* ---------------------------------------------------------------------- */
/* Linking                                                                 */
/* ---------------------------------------------------------------------- */

static int lp_link_objects_core(const LangLinkInput *objects,
                                size_t object_count,
                                const LangLinkOptions *opts,
                                const char *const *needed,
                                size_t needed_count,
                                const ElfLinkSharedVer *shared_vers,
                                size_t shared_ver_count,
                                uint64_t script_text_vaddr,
                                uint64_t script_text_align,
                                const ElfLinkScriptSymbol *script_syms,
                                size_t script_sym_count,
                                uint8_t **out_buf, size_t *out_len) {
    int rc = LANG_LINK_OK;
    (void)object_count;
    LpResolvedInputs resolved;
    rc = lp_expand_inputs(objects, object_count, opts, &resolved);
    if (rc != LANG_LINK_OK) {
        return rc;
    }
    const LangLinkInput *inputs = resolved.view;
    size_t input_count = resolved.count;
    LpObject *views = (LpObject *)calloc(input_count, sizeof *views);
    if (views == NULL) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_NOMEM,
                     SIZE_MAX, NULL, "%s",
                     lang_link_error_message(LANG_LINK_ERR_NOMEM));
        lp_resolved_free(&resolved);
        return LANG_LINK_ERR_NOMEM;
    }
    for (size_t i = 0u; i < input_count; i++) {
        rc = lp_preflight_parse(&inputs[i], i, opts, &views[i]);
        if (rc != LANG_LINK_OK) {
            free(views);
            lp_resolved_free(&resolved);
            return rc;
        }
        if (opts->target_machine != LANG_LINK_MACHINE_ANY &&
            views[i].machine != (uint16_t)opts->target_machine) {
            const char *want = opts->target_machine ==
                                       LANG_LINK_MACHINE_AARCH64
                                   ? "AArch64"
                                   : (opts->target_machine ==
                                              LANG_LINK_MACHINE_RISCV64
                                          ? "RISC-V 64"
                                          : "x86-64");
            const char *got = views[i].machine ==
                                      LANG_LINK_MACHINE_AARCH64
                                  ? "AArch64"
                                  : (views[i].machine ==
                                             LANG_LINK_MACHINE_RISCV64
                                         ? "RISC-V 64"
                                         : "x86-64");
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                         LANG_LINK_ERR_UNSUPPORTED, i, inputs[i].name,
                         "input object is %s but --target requires %s", got,
                         want);
            free(views);
            lp_resolved_free(&resolved);
            return LANG_LINK_ERR_UNSUPPORTED;
        }
    }
    for (size_t i = 0u; i < input_count; i++) {
        rc = lp_check_symbol_versioning(&views[i], i, opts);
        if (rc != LANG_LINK_OK) {
            free(views);
            lp_resolved_free(&resolved);
            return rc;
        }
    }
    if (input_count > 1u) {
        uint16_t first_machine = views[0].machine;
        for (size_t i = 1u; i < input_count; i++) {
            if (views[i].machine != first_machine) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_UNSUPPORTED, i, inputs[i].name,
                             "cannot mix x86-64 and AArch64 or RISC-V 64 "
                             "input objects in one link");
                free(views);
                lp_resolved_free(&resolved);
                return LANG_LINK_ERR_UNSUPPORTED;
            }
        }
    }
    for (size_t i = 0u; i < input_count; i++) {
        rc = lp_preflight_relocations(&views[i], opts);
        if (rc != LANG_LINK_OK) {
            free(views);
            lp_resolved_free(&resolved);
            return rc;
        }
    }

    ElfLinkObject *elf_objects =
        (ElfLinkObject *)calloc(input_count, sizeof *elf_objects);
    if (elf_objects == NULL) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_NOMEM,
                     SIZE_MAX, NULL, "%s",
                     lang_link_error_message(LANG_LINK_ERR_NOMEM));
        free(views);
        lp_resolved_free(&resolved);
        return LANG_LINK_ERR_NOMEM;
    }
    for (size_t i = 0u; i < input_count; i++) {
        elf_objects[i].data = inputs[i].data;
        elf_objects[i].size = inputs[i].size;
        elf_objects[i].name = inputs[i].name;
    }

    ElfExecLineEntry *elf_lines = NULL;
    if (opts->line_count > 0u) {
        if (opts->line_count > SIZE_MAX / sizeof *elf_lines) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                         LANG_LINK_ERR_TOO_LARGE, SIZE_MAX, NULL,
                         "line table is too large");
            free(elf_objects);
            free(views);
            lp_resolved_free(&resolved);
            return LANG_LINK_ERR_TOO_LARGE;
        }
        elf_lines = (ElfExecLineEntry *)calloc(opts->line_count,
                                               sizeof *elf_lines);
        if (elf_lines == NULL) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_NOMEM,
                         SIZE_MAX, NULL, "%s",
                         lang_link_error_message(LANG_LINK_ERR_NOMEM));
            free(elf_objects);
            free(views);
            lp_resolved_free(&resolved);
            return LANG_LINK_ERR_NOMEM;
        }
        for (size_t i = 0u; i < opts->line_count; i++) {
            elf_lines[i].offset = opts->lines[i].offset;
            elf_lines[i].line = opts->lines[i].line;
            elf_lines[i].column = opts->lines[i].column;
        }
    }

    ElfLinkErrorInfo einfo;
    memset(&einfo, 0, sizeof einfo);
    ElfLinkOptions eopts;
    memset(&eopts, 0, sizeof eopts);
    eopts.base_vaddr = opts->base_vaddr;
    if (opts->output_kind == LANG_LINK_OUTPUT_RELOCATABLE) {
        eopts.output_kind = ELF_LINK_OUTPUT_RELOCATABLE;
    } else if (opts->output_kind == LANG_LINK_OUTPUT_PIE) {
        eopts.output_kind = ELF_LINK_OUTPUT_PIE;
    } else if (opts->output_kind == LANG_LINK_OUTPUT_SHARED) {
        eopts.output_kind = ELF_LINK_OUTPUT_SHARED;
    } else if (opts->output_kind == LANG_LINK_OUTPUT_DYNAMIC) {
        eopts.output_kind = ELF_LINK_OUTPUT_DYNAMIC;
    } else if (opts->output_kind == LANG_LINK_OUTPUT_DYNAMIC_PIE) {
        eopts.output_kind = ELF_LINK_OUTPUT_DYNAMIC_PIE;
    } else {
        eopts.output_kind = ELF_LINK_OUTPUT_EXECUTABLE;
    }
    switch (opts->entry_mode) {
    case LANG_LINK_ENTRY_SYMBOL:
        eopts.entry_mode = ELF_LINK_ENTRY_SYMBOL;
        break;
    case LANG_LINK_ENTRY_STARTUP_MAIN:
        eopts.entry_mode = ELF_LINK_ENTRY_STARTUP_MAIN;
        break;
    default:
        eopts.entry_mode = ELF_LINK_ENTRY_AUTO;
        break;
    }
    eopts.entry_symbol = opts->entry_symbol;
    eopts.options = opts->options;
    eopts.link_flags = opts->link_flags;
    eopts.lines = elf_lines;
    eopts.line_count = opts->line_count;
    eopts.debug_file = opts->debug_file;
    eopts.needed_libraries = needed;
    eopts.needed_library_count = needed_count;
    eopts.shared_versions = shared_vers;
    eopts.shared_version_count = shared_ver_count;
    eopts.dynamic_linker = opts->dynamic_linker;
    eopts.soname = opts->soname;
    eopts.rpath = opts->rpath;
    eopts.runpath = opts->runpath;
    eopts.script_text_vaddr = script_text_vaddr;
    eopts.script_text_align = script_text_align;
    eopts.script_symbols = script_syms;
    eopts.script_symbol_count = script_sym_count;
    eopts.error_info = &einfo;

    int erc = elf_link(elf_objects, input_count, &eopts, out_buf, out_len);
    rc = lp_map_elf_error(erc);
    if (rc != LANG_LINK_OK) {
        *out_buf = NULL;
        *out_len = 0u;
        lp_diagnose_failure(rc, opts, inputs, views, input_count, &einfo);
    }
    free(elf_lines);
    free(elf_objects);
    free(views);
    lp_resolved_free(&resolved);
    return rc;
}

int lang_link_objects(const LangLinkInput *objects, size_t object_count,
                      const LangLinkOptions *options, uint8_t **out_buf,
                      size_t *out_len) {
    if (out_buf != NULL) {
        *out_buf = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0u;
    }
    LangLinkOptions defaults;
    lang_link_options_init(&defaults);
    const LangLinkOptions *opts = options != NULL ? options : &defaults;
    if (out_buf == NULL || out_len == NULL) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL, "output buffer pointers must not be null");
        return LANG_LINK_ERR_INVALID;
    }
    int rc = lp_validate_options(opts);
    if (rc != LANG_LINK_OK) {
        return rc;
    }
    if (objects == NULL || object_count == 0u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL, "no input objects");
        return LANG_LINK_ERR_INVALID;
    }
    if (!lp_linker_available()) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_UNAVAILABLE,
                     SIZE_MAX, NULL, "%s",
                     lang_link_error_message(LANG_LINK_ERR_UNAVAILABLE));
        return LANG_LINK_ERR_UNAVAILABLE;
    }
    LangLinkOptions eff = *opts;
    LpScript script;
    memset(&script, 0, sizeof script);
    ElfLinkScriptSymbol *script_syms = NULL;
    if (opts->linker_script_path != NULL &&
        opts->linker_script_path[0] != '\0') {
        rc = lp_script_load(opts->linker_script_path, opts, &script);
        if (rc != LANG_LINK_OK) {
            return rc;
        }
        if (!script.has_base && script.has_mem_origin) {
            script.base = script.mem_origin;
            script.has_base = 1;
        }
        if (script.has_base) {
            if (opts->base_vaddr != 0u && opts->base_vaddr != script.base) {
                lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                             LANG_LINK_ERR_INVALID, SIZE_MAX,
                             opts->linker_script_path,
                             "linker script base address 0x%llx conflicts "
                             "with configured base address 0x%llx",
                             (unsigned long long)script.base,
                             (unsigned long long)opts->base_vaddr);
                lp_script_free(&script);
                return LANG_LINK_ERR_INVALID;
            }
            eff.base_vaddr = script.base;
        }
        if (script.entry != NULL) {
            if (eff.entry_mode == LANG_LINK_ENTRY_AUTO) {
                eff.entry_mode = LANG_LINK_ENTRY_SYMBOL;
                eff.entry_symbol = script.entry;
            }
        }
        if ((script.text_vaddr != 0u || script.text_align > 1u) &&
            eff.output_kind != LANG_LINK_OUTPUT_EXECUTABLE) {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR,
                         LANG_LINK_ERR_UNSUPPORTED, SIZE_MAX,
                         opts->linker_script_path,
                         "linker script .text placement is only supported "
                         "for executable output");
            lp_script_free(&script);
            return LANG_LINK_ERR_UNSUPPORTED;
        }
        if (script.sym_count > 0u) {
            if (script.sym_count > SIZE_MAX / sizeof *script_syms) {
                lp_script_free(&script);
                return LANG_LINK_ERR_TOO_LARGE;
            }
            script_syms = (ElfLinkScriptSymbol *)calloc(
                script.sym_count, sizeof *script_syms);
            if (script_syms == NULL) {
                lp_script_free(&script);
                return LANG_LINK_ERR_NOMEM;
            }
            for (size_t i = 0u; i < script.sym_count; i++) {
                script_syms[i].name = script.syms[i].name;
                script_syms[i].value = script.syms[i].value;
                script_syms[i].provide = script.syms[i].provide;
            }
        }
    }
    LpSharedInputs shared_inputs;
    rc = lp_collect_shared_inputs(objects, object_count, &eff,
                                  &shared_inputs);
    if (rc == LANG_LINK_OK) {
        const LangLinkInput *use_objects =
            shared_inputs.filtered != NULL ? shared_inputs.filtered
                                           : objects;
        size_t use_count = shared_inputs.filtered != NULL
                               ? shared_inputs.filtered_count
                               : object_count;
        rc = lp_link_objects_core(
            use_objects, use_count, &eff,
            (const char *const *)shared_inputs.needed,
            shared_inputs.needed_count, shared_inputs.shared_vers,
            shared_inputs.shared_ver_count, script.text_vaddr,
            script.text_align, script_syms, script.sym_count, out_buf,
            out_len);
    }
    lp_shared_inputs_free(&shared_inputs);
    free(script_syms);
    lp_script_free(&script);
    return rc;
}

/* ---------------------------------------------------------------------- */
/* File input/output                                                       */
/* ---------------------------------------------------------------------- */

static int lp_read_file(const char *path, uint8_t **out_buf, size_t *out_len) {
    *out_buf = NULL;
    *out_len = 0u;
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        int saved = errno;
        (void)close(fd);
        errno = saved;
        return -1;
    }
    if (st.st_size < (off_t)0 ||
        (unsigned long long)st.st_size >
            (unsigned long long)LP_MAX_INPUT_SIZE) {
        (void)close(fd);
        errno = EFBIG;
        return -2;
    }
    size_t len = (size_t)st.st_size;
    uint8_t *buf = (uint8_t *)malloc(len == 0u ? 1u : len);
    if (buf == NULL) {
        (void)close(fd);
        errno = ENOMEM;
        return -1;
    }
    size_t off = 0u;
    while (off < len) {
        size_t want = len - off;
        if (want > 0x40000000u) {
            want = 0x40000000u;
        }
        ssize_t n = read(fd, buf + off, want);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            int saved = errno;
            free(buf);
            (void)close(fd);
            errno = saved;
            return -1;
        }
        if (n == 0) {
            free(buf);
            (void)close(fd);
            errno = EIO;
            return -1;
        }
        off += (size_t)n;
    }
    if (close(fd) != 0) {
        int saved = errno;
        free(buf);
        errno = saved;
        return -1;
    }
    *out_buf = buf;
    *out_len = len;
    return 0;
}

int lang_link_object_files(const char *const *paths, size_t path_count,
                           const LangLinkOptions *options, uint8_t **out_buf,
                           size_t *out_len) {
    if (out_buf != NULL) {
        *out_buf = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0u;
    }
    LangLinkOptions defaults;
    lang_link_options_init(&defaults);
    const LangLinkOptions *opts = options != NULL ? options : &defaults;
    if (out_buf == NULL || out_len == NULL) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL, "output buffer pointers must not be null");
        return LANG_LINK_ERR_INVALID;
    }
    int rc = lp_validate_options(opts);
    if (rc != LANG_LINK_OK) {
        return rc;
    }
    if (paths == NULL || path_count == 0u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL, "no input object files");
        return LANG_LINK_ERR_INVALID;
    }
    LangLinkInput *inputs =
        (LangLinkInput *)calloc(path_count, sizeof *inputs);
    uint8_t **bufs = (uint8_t **)calloc(path_count, sizeof *bufs);
    if (inputs == NULL || bufs == NULL) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_NOMEM,
                     SIZE_MAX, NULL, "%s",
                     lang_link_error_message(LANG_LINK_ERR_NOMEM));
        free(inputs);
        free(bufs);
        return LANG_LINK_ERR_NOMEM;
    }
    rc = LANG_LINK_OK;
    for (size_t i = 0u; i < path_count; i++) {
        if (paths[i] == NULL || paths[i][0] == '\0') {
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID, i,
                         paths[i], "input object path is empty");
            rc = LANG_LINK_ERR_INVALID;
            break;
        }
        uint8_t *buf = NULL;
        size_t len = 0u;
        int rr = lp_read_file(paths[i], &buf, &len);
        if (rr != 0) {
            int saved = errno;
            int code = rr == -2 ? LANG_LINK_ERR_TOO_LARGE : LANG_LINK_ERR_IO;
            lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, code, i, paths[i],
                         "cannot read input object: %s",
                         strerror(saved));
            rc = code;
            break;
        }
        bufs[i] = buf;
        inputs[i].data = buf;
        inputs[i].size = len;
        inputs[i].name = paths[i];
    }
    if (rc == LANG_LINK_OK) {
        rc = lang_link_objects(inputs, path_count, opts, out_buf, out_len);
    }
    for (size_t i = 0u; i < path_count; i++) {
        free(bufs[i]);
    }
    free(bufs);
    free(inputs);
    return rc;
}

/* ---------------------------------------------------------------------- */
/* Atomic output                                                           */
/* ---------------------------------------------------------------------- */

static int lp_parent_dir_dup(const char *path, char **out_dir) {
    const char *slash = strrchr(path, '/');
    if (slash == NULL) {
        *out_dir = (char *)malloc(2u);
        if (*out_dir != NULL) {
            (*out_dir)[0] = '.';
            (*out_dir)[1] = '\0';
        }
    } else if (slash == path) {
        *out_dir = (char *)malloc(2u);
        if (*out_dir != NULL) {
            (*out_dir)[0] = '/';
            (*out_dir)[1] = '\0';
        }
    } else {
        size_t n = (size_t)(slash - path);
        *out_dir = (char *)malloc(n + 1u);
        if (*out_dir != NULL) {
            memcpy(*out_dir, path, n);
            (*out_dir)[n] = '\0';
        }
    }
    return *out_dir == NULL ? -1 : 0;
}

/* fsync the directory containing `path` so the rename is durable. Unsupported
 * fsync errors on special filesystems are ignored; real I/O errors fail. */
static int lp_fsync_parent_dir(const char *path) {
    char *dir = NULL;
    if (lp_parent_dir_dup(path, &dir) != 0) {
        errno = ENOMEM;
        return -1;
    }
    int dfd = open(dir, O_RDONLY | O_DIRECTORY);
    if (dfd < 0) {
        int saved = errno;
        free(dir);
        errno = saved;
        return -1;
    }
    int rc = 0;
    int saved_errno = 0;
    if (fsync(dfd) != 0) {
        if (errno != EINVAL && errno != EROFS && errno != ENOTSUP) {
            saved_errno = errno;
            rc = -1;
        }
    }
    if (close(dfd) != 0 && rc == 0) {
        saved_errno = errno;
        rc = -1;
    }
    free(dir);
    if (rc != 0) {
        errno = saved_errno != 0 ? saved_errno : EIO;
    }
    return rc;
}

int lang_link_write_file_atomic(const char *path, const uint8_t *data,
                                size_t size, unsigned mode) {
    if (path == NULL || path[0] == '\0' ||
        (size > 0u && data == NULL)) {
        errno = EINVAL;
        return -1;
    }
    if (mode == 0u) {
        mode = 0644u;
    }
    const char *slash = strrchr(path, '/');
    const char *dir = ".";
    size_t dir_len = 1u;
    if (slash != NULL) {
        if (slash == path) {
            dir = "/";
            dir_len = 1u;
        } else {
            dir = path;
            dir_len = (size_t)(slash - path);
        }
    }
    static const char suffix[] = ".lang-link-XXXXXX";
    size_t suffix_len = sizeof suffix - 1u;
    int need_slash = !(dir_len > 0u && dir[dir_len - 1u] == '/');
    if (dir_len > SIZE_MAX - suffix_len - 2u) {
        errno = ENAMETOOLONG;
        return -1;
    }
    size_t total = dir_len + (size_t)need_slash + suffix_len + 1u;
    char *tmpl = (char *)malloc(total);
    if (tmpl == NULL) {
        errno = ENOMEM;
        return -1;
    }
    memcpy(tmpl, dir, dir_len);
    size_t pos = dir_len;
    if (need_slash) {
        tmpl[pos++] = '/';
    }
    memcpy(tmpl + pos, suffix, suffix_len);
    pos += suffix_len;
    tmpl[pos] = '\0';

    int fd = mkstemp(tmpl);
    if (fd < 0) {
        int saved = errno;
        free(tmpl);
        errno = saved;
        return -1;
    }
    int failed = 0;
    int saved_errno = 0;
    size_t off = 0u;
    while (off < size) {
        size_t want = size - off;
        if (want > 0x40000000u) {
            want = 0x40000000u;
        }
        ssize_t n = write(fd, data + off, want);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            saved_errno = errno;
            failed = 1;
            break;
        }
        if (n == 0) {
            saved_errno = EIO;
            failed = 1;
            break;
        }
        off += (size_t)n;
    }
    if (!failed && fchmod(fd, (mode_t)mode) != 0) {
        saved_errno = errno;
        failed = 1;
    }
    if (!failed && fsync(fd) != 0) {
        if (errno != EINVAL && errno != EROFS && errno != ENOTSUP) {
            saved_errno = errno;
            failed = 1;
        }
    }
    if (close(fd) != 0 && !failed) {
        saved_errno = errno;
        failed = 1;
    }
    if (!failed && rename(tmpl, path) != 0) {
        saved_errno = errno;
        failed = 1;
    }
    if (!failed && lp_fsync_parent_dir(path) != 0) {
        saved_errno = errno;
        failed = 1;
    }
    if (failed) {
        (void)unlink(tmpl);
        free(tmpl);
        errno = saved_errno != 0 ? saved_errno : EIO;
        return -1;
    }
    free(tmpl);
    return 0;
}

int lang_link_files(const char *const *paths, size_t path_count,
                    const LangLinkOptions *options,
                    const char *output_path) {
    LangLinkOptions defaults;
    lang_link_options_init(&defaults);
    const LangLinkOptions *opts = options != NULL ? options : &defaults;
    if (output_path == NULL || output_path[0] == '\0') {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL, "missing output path");
        return LANG_LINK_ERR_INVALID;
    }
    int rc = lp_validate_options(opts);
    if (rc != LANG_LINK_OK) {
        return rc;
    }
    if (paths == NULL || path_count == 0u) {
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_INVALID,
                     SIZE_MAX, NULL, "no input object files");
        return LANG_LINK_ERR_INVALID;
    }
    uint8_t *buf = NULL;
    size_t len = 0u;
    rc = lang_link_object_files(paths, path_count, opts, &buf, &len);
    if (rc != LANG_LINK_OK) {
        return rc;
    }
    unsigned mode = opts->file_mode != 0u
                        ? opts->file_mode
                        : lang_link_default_file_mode(opts->output_kind);
    if (lang_link_write_file_atomic(output_path, buf, len, mode) != 0) {
        int saved = errno;
        lp_diag_emit(opts, LANG_LINK_DIAG_ERROR, LANG_LINK_ERR_IO, SIZE_MAX,
                     NULL, "cannot install output '%s': %s", output_path,
                     strerror(saved));
        lang_link_free(buf);
        return LANG_LINK_ERR_IO;
    }
    lang_link_free(buf);
    return LANG_LINK_OK;
}

void lang_link_free(uint8_t *buf) {
    if (buf == NULL) {
        return;
    }
#if defined(LANG_LINK_WEAK_LINKER)
    if (elf_exec_free != NULL) {
        elf_exec_free(buf);
        return;
    }
#endif
    free(buf);
}
