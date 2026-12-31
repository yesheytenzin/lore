/* Runtime raw-frame backtrace helper (reference source for the statically
 * generated assembly appended to librt_x64.S / librt_arm64.S).
 *
 * Implements symbolization and DWARF CFI (.eh_frame rule stream) unwinding
 * for lang_rt_backtrace_print when no shadow frames are active.  Compiled
 * freestanding with clang -O2 -fPIC -ffreestanding -fno-builtin
 * -fno-stack-protector; no libc or runtime helper calls are emitted.
 */
#include <stdint.h>
#include <stddef.h>

#if defined(__x86_64__)
static void bt_write(uint64_t fd, const char *buf, uint64_t len)
{
    register uint64_t rax __asm__("rax") = 1u;
    register uint64_t rdi __asm__("rdi") = fd;
    register const char *rsi __asm__("rsi") = buf;
    register uint64_t rdx __asm__("rdx") = len;
    __asm__ volatile("syscall"
                     : "+a"(rax)
                     : "D"(rdi), "S"(rsi), "d"(rdx)
                     : "rcx", "r11", "memory");
}
#else
static void bt_write(uint64_t fd, const char *buf, uint64_t len)
{
    register uint64_t x8 __asm__("x8") = 64u;
    register uint64_t x0 __asm__("x0") = fd;
    register const char *x1 __asm__("x1") = buf;
    register uint64_t x2 __asm__("x2") = len;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x1), "r"(x2), "r"(x8)
                     : "memory");
}
#endif

static void bt_cstr(uint64_t fd, const char *s)
{
    uint64_t n = 0u;
    if (s == NULL) {
        return;
    }
    while (s[n] != '\0') {
        n++;
    }
    if (n != 0u) {
        bt_write(fd, s, n);
    }
}

static void bt_hex64(uint64_t fd, uint64_t v)
{
    static const char hex[] = "0123456789abcdef";
    char buf[16];
    for (int i = 15; i >= 0; i--) {
        buf[i] = hex[v & 0xfu];
        v >>= 4;
    }
    bt_write(fd, buf, 16u);
}

static void bt_u32_dec(uint64_t fd, uint32_t v)
{
    char buf[10];
    int n = 0;
    if (v == 0u) {
        bt_write(fd, "0", 1u);
        return;
    }
    while (v != 0u) {
        uint32_t q = 0u;
        uint32_t r = v;
        while (r >= 10u) {
            r -= 10u;
            q++;
        }
        buf[n++] = (char)('0' + r);
        v = q;
    }
    while (n > 0) {
        bt_write(fd, &buf[--n], 1u);
    }
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static int bt_safe_ptr(uint64_t addr, uint64_t lo, uint64_t hi, int align8)
{
    if (align8 && (addr & 7u) != 0u) {
        return 0;
    }
    if (addr < lo || addr >= hi || hi - addr < 8u) {
        return 0;
    }
    return 1;
}

static uint64_t bt_safe_rd64(uint64_t addr, uint64_t lo, uint64_t hi,
                             int *ok)
{
    if (!bt_safe_ptr(addr, lo, hi, 0)) {
        *ok = 0;
        return 0u;
    }
    const uint8_t *p = (const uint8_t *)(uintptr_t)addr;
    *ok = 1;
    return rd64(p);
}

static int bt_meta_valid(const uint8_t *meta)
{
    if (meta == NULL) {
        return 0;
    }
    return rd32(meta) == 0x3154424cu && (rd32(meta + 4) & 0xffffu) == 1u;
}

/* Print one metadata entry as a source frame line. */
static void bt_print_entry(uint64_t fd, const uint8_t *meta, size_t off,
                           uint64_t total)
{
    uint32_t name_off = rd32(meta + off + 16u);
    uint32_t file_off = rd32(meta + off + 20u);
    uint32_t line = rd32(meta + off + 24u);
    uint32_t col = rd32(meta + off + 28u);
    const char *name = (const char *)(meta + name_off);
    const char *file = (const char *)(meta + file_off);
    if (name_off >= total) name = "?";
    if (file_off >= total) file = "?";
    bt_cstr(fd, "  at ");
    bt_cstr(fd, name[0] != '\0' ? name : "?");
    bt_cstr(fd, " (");
    bt_cstr(fd, file[0] != '\0' ? file : "?");
    bt_cstr(fd, ":");
    bt_u32_dec(fd, line);
    bt_cstr(fd, ":");
    bt_u32_dec(fd, col);
    bt_cstr(fd, ")\n");
}

/* Print one symbolized frame line and return its metadata entry offset, or
 * (size_t)-1 when `pc` is not described by the table.  Entries with size 0
 * (LLVM symbol-only tables) use nearest-preceding-start lookup. */
static size_t bt_print_symbolized(uint64_t fd, uint64_t pc,
                                  const uint8_t *meta)
{
    uint32_t count = rd32(meta + 8u);
    uint64_t total = rd64(meta + 24u);
    size_t best_off = (size_t)-1;
    uint64_t best_start = 0u;
    for (uint32_t i = 0u; i < count; i++) {
        size_t off = 32u + (size_t)i * 48u;
        if (off + 48u > total) {
            break;
        }
        uint64_t start = rd64(meta + off);
        uint64_t size = rd64(meta + off + 8u);
        if (size != 0u) {
            if (pc >= start && pc - start < size) {
                bt_print_entry(fd, meta, off, total);
                return off;
            }
        } else if (start != 0u && pc >= start) {
            if (best_off == (size_t)-1 || start > best_start) {
                best_off = off;
                best_start = start;
            }
        }
    }
    if (best_off != (size_t)-1) {
        bt_print_entry(fd, meta, best_off, total);
        return best_off;
    }
    return (size_t)-1;
}

static void bt_print_raw(uint64_t fd, uint64_t pc)
{
    bt_cstr(fd, "  at 0x");
    bt_hex64(fd, pc);
    bt_cstr(fd, "\n");
}

/* DWARF CFI interpreter state. */
typedef struct {
    uint32_t cfa_reg;
    int64_t cfa_off;
    uint8_t rule[64];      /* 0 same/unset, 1 offset */
    int64_t fac[64];       /* factored offset (data_align = -8) */
} BtCfi;

static void cfi_init(BtCfi *st)
{
    st->cfa_reg = 31u;
    st->cfa_off = 0;
    for (size_t i = 0u; i < 64u; i++) {
        st->rule[i] = 0u;
        st->fac[i] = 0;
    }
}

static int bt_uleb(const uint8_t **pp, const uint8_t *end, uint64_t *out)
{
    const uint8_t *p = *pp;
    uint64_t v = 0u;
    unsigned shift = 0u;
    while (p < end && shift < 64u) {
        uint8_t b = *p++;
        v |= (uint64_t)(b & 0x7fu) << shift;
        if ((b & 0x80u) == 0u) {
            *pp = p;
            *out = v;
            return 1;
        }
        shift += 7u;
    }
    return 0;
}

static int bt_sleb(const uint8_t **pp, const uint8_t *end, int64_t *out)
{
    const uint8_t *p = *pp;
    uint64_t v = 0u;
    unsigned shift = 0u;
    uint8_t b = 0u;
    while (p < end && shift < 64u) {
        b = *p++;
        v |= (uint64_t)(b & 0x7fu) << shift;
        shift += 7u;
        if ((b & 0x80u) == 0u) {
            if (shift < 64u && (b & 0x40u) != 0u) {
                v |= (~0ull) << shift;
            }
            *pp = p;
            *out = (int64_t)v;
            return 1;
        }
    }
    return 0;
}

/* Execute a CFI instruction stream.  For FDE streams, `target` limits
 * execution to operations at or before the target code offset. */
static int bt_cfi_run(BtCfi *st, const uint8_t *ops, size_t len,
                      uint64_t target, int limit)
{
    const uint8_t *p = ops;
    const uint8_t *end = ops + len;
    uint64_t loc = 0u;
    BtCfi saved;
    int have_saved = 0;
    while (p < end) {
        uint8_t op = *p++;
        if ((op & 0xc0u) == 0x40u) {
            uint64_t delta = (uint64_t)(op & 0x3fu);
            if (limit && delta > 0u) {
                if (loc > target || delta > target - loc) {
                    return 1; /* target lies before this advance */
                }
                loc += delta;
            } else {
                loc += delta;
            }
            continue;
        }
        if ((op & 0xc0u) == 0x80u) {
            uint64_t fac = 0u;
            if (!bt_uleb(&p, end, &fac)) return 0;
            st->rule[op & 0x3fu] = 1u;
            st->fac[op & 0x3fu] = (int64_t)fac;
            continue;
        }
        if ((op & 0xc0u) == 0xc0u) {
            uint32_t reg = op & 0x3fu;
            st->rule[reg] = 0u;
            st->fac[reg] = 0;
            continue;
        }
        switch (op) {
        case 0x00u: /* nop */
            break;
        case 0x01u: /* set_loc (address-sized) */
            if ((size_t)(end - p) < 8u) return 0;
            p += 8u;
            break;
        case 0x02u: /* advance_loc1 */
        case 0x03u: /* advance_loc2 */
        case 0x04u: { /* advance_loc4 */
            uint64_t delta = 0u;
            uint32_t n = op == 0x02u ? 1u : (op == 0x03u ? 2u : 4u);
            if ((size_t)(end - p) < n) return 0;
            for (uint32_t i = 0u; i < n; i++) {
                delta |= (uint64_t)*p++ << (8u * i);
            }
            if (limit && delta > 0u) {
                if (loc > target || delta > target - loc) return 1;
            }
            loc += delta;
            break;
        }
        case 0x05u: /* offset_extended */
        case 0x11u: { /* offset_extended_sf */
            uint64_t reg = 0u;
            if (!bt_uleb(&p, end, &reg) || reg >= 64u) return 0;
            if (op == 0x05u) {
                uint64_t fac = 0u;
                if (!bt_uleb(&p, end, &fac)) return 0;
                st->rule[reg] = 1u;
                st->fac[reg] = (int64_t)fac;
            } else {
                int64_t fac = 0;
                if (!bt_sleb(&p, end, &fac)) return 0;
                st->rule[reg] = 1u;
                st->fac[reg] = fac;
            }
            break;
        }
        case 0x06u: { /* restore_extended */
            uint64_t reg = 0u;
            if (!bt_uleb(&p, end, &reg) || reg >= 64u) return 0;
            st->rule[reg] = 0u;
            st->fac[reg] = 0;
            break;
        }
        case 0x07u: /* undefined */
        case 0x08u: /* same_value */
        case 0x09u: { /* register */
            uint64_t reg = 0u;
            if (!bt_uleb(&p, end, &reg) || reg >= 64u) return 0;
            if (op == 0x09u) {
                uint64_t reg2 = 0u;
                if (!bt_uleb(&p, end, &reg2)) return 0;
            }
            st->rule[reg] = 0u;
            st->fac[reg] = 0;
            break;
        }
        case 0x0au: /* remember_state */
            saved.cfa_reg = st->cfa_reg;
            saved.cfa_off = st->cfa_off;
            for (size_t i = 0u; i < 64u; i++) {
                saved.rule[i] = st->rule[i];
                saved.fac[i] = st->fac[i];
            }
            have_saved = 1;
            break;
        case 0x0bu: /* restore_state */
            if (!have_saved) return 0;
            st->cfa_reg = saved.cfa_reg;
            st->cfa_off = saved.cfa_off;
            for (size_t i = 0u; i < 64u; i++) {
                st->rule[i] = saved.rule[i];
                st->fac[i] = saved.fac[i];
            }
            break;
        case 0x0cu: { /* def_cfa */
            uint64_t reg = 0u, off = 0u;
            if (!bt_uleb(&p, end, &reg) || !bt_uleb(&p, end, &off) ||
                reg >= 64u) {
                return 0;
            }
            st->cfa_reg = (uint32_t)reg;
            st->cfa_off = (int64_t)off;
            break;
        }
        case 0x0du: { /* def_cfa_register */
            uint64_t reg = 0u;
            if (!bt_uleb(&p, end, &reg) || reg >= 64u) return 0;
            st->cfa_reg = (uint32_t)reg;
            break;
        }
        case 0x0eu: { /* def_cfa_offset */
            uint64_t off = 0u;
            if (!bt_uleb(&p, end, &off)) return 0;
            st->cfa_off = (int64_t)off;
            break;
        }
        case 0x12u: { /* def_cfa_sf */
            uint64_t reg = 0u;
            int64_t fac = 0;
            if (!bt_uleb(&p, end, &reg) || !bt_sleb(&p, end, &fac) ||
                reg >= 64u) {
                return 0;
            }
            st->cfa_reg = (uint32_t)reg;
            st->cfa_off = fac * -8;
            break;
        }
        case 0x13u: { /* def_cfa_offset_sf */
            int64_t fac = 0;
            if (!bt_sleb(&p, end, &fac)) return 0;
            st->cfa_off = fac * -8;
            break;
        }
        case 0x14u: { /* val_offset */
            uint64_t reg = 0u, fac = 0u;
            if (!bt_uleb(&p, end, &reg) || !bt_uleb(&p, end, &fac) ||
                reg >= 64u) {
                return 0;
            }
            st->rule[reg] = 0u;
            st->fac[reg] = 0;
            break;
        }
        case 0x15u: { /* val_offset_sf */
            uint64_t reg = 0u;
            int64_t fac = 0;
            if (!bt_uleb(&p, end, &reg) || !bt_sleb(&p, end, &fac) ||
                reg >= 64u) {
                return 0;
            }
            st->rule[reg] = 0u;
            st->fac[reg] = 0;
            break;
        }
        case 0x2eu: { /* GNU_args_size */
            uint64_t n = 0u;
            if (!bt_uleb(&p, end, &n)) return 0;
            break;
        }
        default:
            return 0;
        }
    }
    return 1;
}

static int bt_find_entry(const uint8_t *meta, uint64_t pc, size_t *out_off)
{
    uint32_t count = rd32(meta + 8u);
    uint64_t total = rd64(meta + 24u);
    for (uint32_t i = 0u; i < count; i++) {
        size_t off = 32u + (size_t)i * 48u;
        if (off + 48u > total) break;
        uint64_t start = rd64(meta + off);
        uint64_t size = rd64(meta + off + 8u);
        if (pc >= start && pc - start < size) {
            *out_off = off;
            return 1;
        }
    }
    return 0;
}

#if defined(__x86_64__)
#define BT_RA_REG 16u
#define BT_RBP_REG 6u
#define BT_FP_REG 6u
#define BT_SP_REG 7u
#else
#define BT_RA_REG 30u
#define BT_X29_REG 29u
#define BT_FP_REG 29u
#define BT_SP_REG 31u
#endif

static void bt_cfi_walk(uint64_t fd, uint64_t pc, uint64_t sp, uint64_t fp,
                        const uint8_t *meta)
{
    uint64_t regs[32];
    for (size_t i = 0u; i < 32u; i++) regs[i] = 0u;
    regs[BT_SP_REG] = sp;
    regs[BT_FP_REG] = fp;
    uint64_t stack_floor = sp;
    uint64_t stack_max = sp + (64ull << 20);
    if (stack_max < sp) stack_max = ~0ull;
    uint64_t prev_cfa = sp;
    uint64_t cur_pc = pc;
    uint32_t cie_off = rd32(meta + 16u);
    uint32_t cie_len = rd32(meta + 20u);
    uint64_t total = rd64(meta + 24u);
    if ((uint64_t)cie_off + cie_len > total) return;
    for (unsigned depth = 0u; depth < 64u; depth++) {
        size_t ent = 0u;
        if (!bt_find_entry(meta, cur_pc, &ent)) {
            return;
        }
        (void)bt_print_symbolized(fd, cur_pc, meta);
        uint64_t start = rd64(meta + ent);
        uint64_t size = rd64(meta + ent + 8u);
        uint32_t cfi_off = rd32(meta + ent + 32u);
        uint32_t cfi_len = rd32(meta + ent + 36u);
        if ((uint64_t)cfi_off + cfi_len > total) return;
        BtCfi st;
        cfi_init(&st);
        if (!bt_cfi_run(&st, meta + cie_off, cie_len, 0u, 0)) return;
        if (!bt_cfi_run(&st, meta + cfi_off, cfi_len,
                        cur_pc - start, 1)) {
            return;
        }
        if (st.cfa_reg >= 32u) return;
        uint64_t base = regs[st.cfa_reg];
        uint64_t cfa = 0u;
        if (st.cfa_off >= 0) {
            if ((uint64_t)st.cfa_off > ~0ull - base) return;
            cfa = base + (uint64_t)st.cfa_off;
        } else {
            uint64_t mag = (uint64_t)(-(st.cfa_off + 1)) + 1u;
            if (base < mag) return;
            cfa = base - mag;
        }
        if ((cfa & 7u) != 0u) return;
        if (cfa <= prev_cfa || cfa - prev_cfa > (1ull << 20)) return;
        if (cfa < stack_floor || cfa >= stack_max) return;
        if (st.rule[BT_RA_REG] != 1u) return;
        int64_t ra_fac = st.fac[BT_RA_REG];
        if (ra_fac < 0 || ra_fac > 0x1fffffff) return;
        uint64_t ra_delta = (uint64_t)ra_fac * 8u;
        if (cfa < ra_delta) return;
        uint64_t ra_addr = cfa - ra_delta;
        int ok = 0;
        uint64_t next_pc = bt_safe_rd64(ra_addr, stack_floor,
                                        stack_max, &ok);
        if (!ok || next_pc == 0u) return;
        uint64_t next_fp = regs[BT_FP_REG];
        if (st.rule[BT_FP_REG] == 1u) {
            int64_t ff = st.fac[BT_FP_REG];
            if (ff < 0 || ff > 0x1fffffff) return;
            uint64_t fdlt = (uint64_t)ff * 8u;
            if (cfa < fdlt) return;
            uint64_t faddr = cfa - fdlt;
            int fok = 0;
            next_fp = bt_safe_rd64(faddr, stack_floor, stack_max, &fok);
            if (!fok) return;
        }
        regs[BT_SP_REG] = cfa;
        regs[BT_FP_REG] = next_fp;
        if (size == 0u) return;
        prev_cfa = cfa;
        cur_pc = next_pc;
    }
}

static void bt_fp_walk(uint64_t fd, uint64_t pc, uint64_t sp, uint64_t fp,
                       const uint8_t *meta)
{
    uint64_t stack_floor = sp;
    uint64_t stack_max = sp + (64ull << 20);
    if (stack_max < sp) stack_max = ~0ull;
    uint64_t cur_pc = pc;
    uint64_t cur_fp = fp;
    for (unsigned depth = 0u; depth < 64u; depth++) {
        if (cur_pc == 0u) return;
        if (meta != NULL && bt_meta_valid(meta)) {
            if (bt_print_symbolized(fd, cur_pc, meta) == (size_t)-1) {
                bt_print_raw(fd, cur_pc);
            }
        } else {
            bt_print_raw(fd, cur_pc);
        }
        if (cur_fp == 0u || (cur_fp & 7u) != 0u) return;
        int ok = 0;
        uint64_t next_fp = bt_safe_rd64(cur_fp, stack_floor, stack_max, &ok);
        if (!ok) return;
        uint64_t next_pc = bt_safe_rd64(cur_fp + 8u, stack_floor, stack_max,
                                        &ok);
        if (!ok || next_pc == 0u) return;
        if (next_fp != 0u &&
            (next_fp <= cur_fp || next_fp - cur_fp > (1ull << 20))) {
            return;
        }
        cur_fp = next_fp;
        cur_pc = next_pc;
    }
}

void __lang_bt_raw_impl(uint64_t fd, uint64_t pc, uint64_t sp, uint64_t fp,
                        const uint8_t *meta)
{
    if (bt_meta_valid(meta)) {
        uint16_t flags = (uint16_t)(rd32(meta + 4) >> 16);
        if ((flags & 2u) != 0u) {
            /* Symbol-only table (e.g. LLVM backend): use frame-pointer walk
             * with source symbolization instead of compiler CFI streams. */
            bt_fp_walk(fd, pc, sp, fp, meta);
        } else {
            bt_cfi_walk(fd, pc, sp, fp, meta);
        }
    } else {
        bt_fp_walk(fd, pc, sp, fp, NULL);
    }
}
