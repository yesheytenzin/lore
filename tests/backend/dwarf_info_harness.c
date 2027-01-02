/*
 * dwarf_info_harness.c — unit checks for the public DWARF type-pool,
 * nested lexical-block and .eh_frame_hdr builder API.
 *
 * Build:
 *   cc -std=c11 -Isrc -Wall -Wextra -Werror=... \
 *      tests/backend/dwarf_info_harness.c src/backend/dwarf_info.c
 */
#include "backend/dwarf_info.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks;
static int g_failed;

#define CHECK(cond)                                                           \
    do {                                                                      \
        g_checks++;                                                           \
        if (!(cond)) {                                                        \
            g_failed++;                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
        }                                                                     \
    } while (0)

static int has_bytes(const uint8_t *buf, size_t len, const void *needle,
                     size_t nlen) {
    if (nlen == 0u || len < nlen) {
        return 0;
    }
    for (size_t i = 0u; i + nlen <= len; i++) {
        if (memcmp(buf + i, needle, nlen) == 0) {
            return 1;
        }
    }
    return 0;
}

static DwarfType type_ref(uint32_t idx) {
    DwarfType t;
    memset(&t, 0, sizeof(t));
    t.kind = DWARF_TYPE_STRUCT;
    t.type_index = idx;
    return t;
}

int main(void) {
    DwarfTypePool *pool = dwarf_type_pool_new();
    CHECK(pool != NULL);
    if (pool == NULL) {
        return 1;
    }
    /* Pool index validation and copy semantics. */
    CHECK(dwarf_type_pool_count(pool) == 0u);
    CHECK(dwarf_type_pool_alloc(NULL, DWARF_TYPE_I32, NULL) == 0u);
    uint32_t bad = dwarf_type_pool_alloc(pool, DWARF_TYPE_STRUCT, "Bad");
    CHECK(bad >= 1u);
    CHECK(dwarf_type_pool_set_fields(pool, 0u, NULL, 0u) != 0);
    CHECK(dwarf_type_pool_set_pointer(pool, bad, 9999u) != 0);
    CHECK(dwarf_type_pool_set_array(pool, bad, 9999u, 3) != 0);

    uint32_t t_i32 = dwarf_type_pool_alloc(pool, DWARF_TYPE_I32, "i32");
    uint32_t t_i64 = dwarf_type_pool_alloc(pool, DWARF_TYPE_I64, "i64");
    uint32_t t_char = dwarf_type_pool_alloc(pool, DWARF_TYPE_CHAR, "char");
    CHECK(t_i32 != 0u && t_i64 != 0u && t_char != 0u);

    /* struct Point { x: i32, y: i64 } and pointer-to-Point value type. */
    char fname_x[] = "x";
    char fname_y[] = "y";
    DwarfFieldInfo pfields[2];
    memset(pfields, 0, sizeof(pfields));
    pfields[0].name = fname_x;
    pfields[0].type = t_i32;
    pfields[0].byte_offset = 0u;
    pfields[1].name = fname_y;
    pfields[1].type = t_i64;
    pfields[1].byte_offset = 8u;
    uint32_t t_point = dwarf_type_pool_alloc(pool, DWARF_TYPE_STRUCT, "Point");
    CHECK(t_point != 0u);
    CHECK(dwarf_type_pool_set_fields(pool, t_point, pfields, 2u) == 0);
    fname_x[0] = 'Z'; /* pool must have copied the field name */
    fname_y[0] = 'Q';
    uint32_t t_point_ptr = dwarf_type_pool_add_pointer(pool, t_point);
    CHECK(t_point_ptr != 0u);

    /* array [i32; 3] and pointer value. */
    uint32_t t_arr = dwarf_type_pool_add_array(pool, t_i32, 3);
    uint32_t t_arr_ptr = t_arr != 0u ? dwarf_type_pool_add_pointer(pool, t_arr)
                                     : 0u;
    CHECK(t_arr != 0u && t_arr_ptr != 0u);

    /* enum Shape { Empty = 0, Circle = 1 } with i64 underlying type. */
    DwarfEnumValueInfo evals[2];
    evals[0].name = "Empty";
    evals[0].value = 0;
    evals[1].name = "Circle";
    evals[1].value = 1;
    uint32_t t_enum = dwarf_type_pool_add_enum(pool, "Shape", t_i64, evals, 2u);
    uint32_t t_enum_ptr = t_enum != 0u ? dwarf_type_pool_add_pointer(pool, t_enum)
                                       : 0u;
    CHECK(t_enum != 0u && t_enum_ptr != 0u);

    /* str { data: char*, len: u64 } and pointer value. */
    uint32_t t_data_ptr = dwarf_type_pool_add_pointer(pool, t_char);
    DwarfFieldInfo sfields[2];
    memset(sfields, 0, sizeof(sfields));
    sfields[0].name = "data";
    sfields[0].type = t_data_ptr;
    sfields[0].byte_offset = 0u;
    sfields[1].name = "len";
    sfields[1].type = t_i64;
    sfields[1].byte_offset = 8u;
    uint32_t t_str = dwarf_type_pool_alloc(pool, DWARF_TYPE_STRUCT, "str");
    CHECK(t_str != 0u &&
          dwarf_type_pool_set_fields(pool, t_str, sfields, 2u) == 0);
    uint32_t t_str_ptr = dwarf_type_pool_add_pointer(pool, t_str);
    CHECK(t_str_ptr != 0u);

    /* Function metadata with nested lexical blocks and saved registers. */
    DwarfVarInfo params[4];
    memset(params, 0, sizeof(params));
    params[0].name = "p";
    params[0].type = type_ref(t_point_ptr);
    params[0].decl_line = 2;
    params[0].loc.kind = DWARF_LOC_FBREG;
    params[0].loc.offset = -24;
    params[1].name = "a";
    params[1].type = type_ref(t_arr_ptr);
    params[1].decl_line = 2;
    params[1].loc.kind = DWARF_LOC_FBREG;
    params[1].loc.offset = -32;
    params[2].name = "s";
    params[2].type = type_ref(t_enum_ptr);
    params[2].decl_line = 2;
    params[2].loc.kind = DWARF_LOC_FBREG;
    params[2].loc.offset = -40;
    params[3].name = "name";
    params[3].type = type_ref(t_str_ptr);
    params[3].decl_line = 2;
    params[3].loc.kind = DWARF_LOC_FBREG;
    params[3].loc.offset = -48;

    DwarfVarInfo local0;
    memset(&local0, 0, sizeof(local0));
    local0.name = "t";
    local0.type = type_ref(t_i64);
    local0.decl_line = 3;
    local0.loc.kind = DWARF_LOC_FBREG;
    local0.loc.offset = -56;
    DwarfVarInfo local1;
    memset(&local1, 0, sizeof(local1));
    local1.name = "q";
    local1.type = type_ref(t_point_ptr);
    local1.decl_line = 4;
    local1.loc.kind = DWARF_LOC_FBREG;
    local1.loc.offset = -64;

    DwarfLexBlock inner;
    memset(&inner, 0, sizeof(inner));
    inner.low_pc = 0x1010u;
    inner.high_pc = 0x1020u;
    inner.vars = &local1;
    inner.n_vars = 1u;
    DwarfLexBlock outer;
    memset(&outer, 0, sizeof(outer));
    outer.low_pc = 0x1000u;
    outer.high_pc = 0x1030u;
    outer.vars = &local0;
    outer.n_vars = 1u;
    outer.children = &inner;
    outer.n_children = 1u;

    uint32_t saved[2] = {3u, 12u};
    DwarfFuncInfo fn;
    memset(&fn, 0, sizeof(fn));
    fn.name = "demo";
    fn.low_pc = 0x1000u;
    fn.high_pc = 0x1030u;
    fn.decl_file = 1u;
    fn.decl_line = 1u;
    fn.body_pc = 0x1004u;
    fn.frame_size = 0u;
    fn.ret_type = type_ref(t_point_ptr);
    fn.params = params;
    fn.n_params = 4u;
    fn.blocks = &outer;
    fn.n_blocks = 1u;
    fn.saved_regs = saved;
    fn.n_saved = 2u;

    DwarfInfoModule mod;
    memset(&mod, 0, sizeof(mod));
    mod.arch = DWARF_ARCH_X86_64;
    mod.source_name = "tests/dwarf_info.lore";
    mod.comp_dir = ".";
    mod.text_low = 0x1000u;
    mod.text_high = 0x1030u;
    mod.funcs = &fn;
    mod.n_funcs = 1u;
    mod.type_pool = pool;

    uint8_t *info = NULL, *info2 = NULL;
    size_t info_len = 0u, info2_len = 0u;
    uint8_t *abbrev = NULL, *abbrev2 = NULL;
    size_t abbrev_len = 0u, abbrev2_len = 0u;
    uint8_t *str = NULL, *str2 = NULL;
    size_t str_len = 0u, str2_len = 0u;
    uint8_t *eh = NULL, *eh2 = NULL;
    size_t eh_len = 0u, eh2_len = 0u;
    CHECK(dwarf_info_build(&mod, &info, &info_len, &abbrev, &abbrev_len,
                           &str, &str_len, &eh, &eh_len) == 0);
    CHECK(info != NULL && info_len > 0u);
    CHECK(abbrev != NULL && abbrev_len > 0u);
    CHECK(str != NULL && str_len > 0u);
    CHECK(eh != NULL && eh_len > 0u);
    CHECK(dwarf_info_build(&mod, &info2, &info2_len, &abbrev2, &abbrev2_len,
                           &str2, &str2_len, &eh2, &eh2_len) == 0);
    CHECK(info_len == info2_len &&
          memcmp(info, info2, info_len) == 0);
    CHECK(abbrev_len == abbrev2_len &&
          memcmp(abbrev, abbrev2, abbrev_len) == 0);
    CHECK(str_len == str2_len && memcmp(str, str2, str_len) == 0);
    CHECK(eh_len == eh2_len && memcmp(eh, eh2, eh_len) == 0);

    /* Strings from aggregate DIEs must be present in the sorted string table. */
    CHECK(has_bytes(str, str_len, "Point", 5u));
    CHECK(has_bytes(str, str_len, "Shape", 5u));
    CHECK(has_bytes(str, str_len, "Circle", 6u));
    CHECK(has_bytes(str, str_len, "data", 4u));
    CHECK(has_bytes(str, str_len, "len", 3u));
    CHECK(has_bytes(str, str_len, "char", 4u));
    /* Pool copied the original field names before the caller mutated them. */
    CHECK(has_bytes(str, str_len, "x", 1u));
    CHECK(!has_bytes(str, str_len, "Z", 1u));

    /* Legacy path (no pool) remains usable and deterministic. */
    DwarfFuncInfo legacy_fn = fn;
    memset(&legacy_fn.ret_type, 0, sizeof(legacy_fn.ret_type));
    legacy_fn.params = NULL;
    legacy_fn.n_params = 0u;
    legacy_fn.blocks = NULL;
    legacy_fn.n_blocks = 0u;
    legacy_fn.saved_regs = NULL;
    legacy_fn.n_saved = 0u;
    DwarfInfoModule legacy_mod = mod;
    legacy_mod.type_pool = NULL;
    legacy_mod.funcs = &legacy_fn;
    uint8_t *linfo = NULL, *labbrev = NULL, *lstr = NULL, *leh = NULL;
    size_t linfo_len = 0u, labbrev_len = 0u, lstr_len = 0u, leh_len = 0u;
    CHECK(dwarf_info_build(&legacy_mod, &linfo, &linfo_len, &labbrev,
                           &labbrev_len, &lstr, &lstr_len, &leh,
                           &leh_len) == 0);
    CHECK(linfo != NULL && linfo_len > 0u);

    /* .eh_frame_hdr: valid image, deterministic, and malformed rejection. */
    uint8_t *hdr = NULL, *hdr2 = NULL;
    size_t hdr_len = 0u, hdr2_len = 0u;
    CHECK(dwarf_eh_frame_hdr_build(eh, eh_len, 0x2000u, 0x4000u, &hdr,
                                   &hdr_len) == 0);
    CHECK(hdr != NULL && hdr_len == 12u + 8u);
    CHECK(hdr[0] == 1u && hdr[1] == 0x1bu && hdr[2] == 0x03u &&
          hdr[3] == 0x3bu);
    CHECK(dwarf_eh_frame_hdr_build(eh, eh_len, 0x2000u, 0x4000u, &hdr2,
                                   &hdr2_len) == 0);
    CHECK(hdr_len == hdr2_len && memcmp(hdr, hdr2, hdr_len) == 0);

    /* Multi-range .debug_loc lists (caller-saved pinned locals) and
     * fail-closed malformed metadata rejection. */
    DwarfLocRange var_ranges[2];
    memset(var_ranges, 0, sizeof(var_ranges));
    var_ranges[0].low_pc = 0x1008u;
    var_ranges[0].high_pc = 0x1014u;
    var_ranges[0].loc.kind = DWARF_LOC_REG;
    var_ranges[0].loc.reg = 10u;
    var_ranges[1].low_pc = 0x1018u;
    var_ranges[1].high_pc = 0x1024u;
    var_ranges[1].loc.kind = DWARF_LOC_FBREG;
    var_ranges[1].loc.offset = -24;
    DwarfVarInfo listed_local;
    memset(&listed_local, 0, sizeof(listed_local));
    listed_local.name = "pinned";
    listed_local.type = type_ref(t_i64);
    listed_local.decl_line = 5u;
    listed_local.loc = var_ranges[0].loc;
    listed_local.loc_ranges = var_ranges;
    listed_local.n_loc_ranges = 2u;
    DwarfLexBlock listed_block;
    memset(&listed_block, 0, sizeof(listed_block));
    listed_block.low_pc = 0x1000u;
    listed_block.high_pc = 0x1030u;
    listed_block.vars = &listed_local;
    listed_block.n_vars = 1u;
    DwarfFuncInfo listed_fn = fn;
    listed_fn.locals = &listed_local;
    listed_fn.n_locals = 1u;
    listed_fn.params = NULL;
    listed_fn.n_params = 0u;
    listed_fn.blocks = &listed_block;
    listed_fn.n_blocks = 1u;
    DwarfInfoModule listed_mod = mod;
    listed_mod.funcs = &listed_fn;
    listed_mod.n_funcs = 1u;
    DwarfInfoImages limgs;
    memset(&limgs, 0, sizeof(limgs));
    CHECK(dwarf_info_build_ex(&listed_mod,
                              DWARF_INFO_RELOCATABLE | DWARF_INFO_LOC_LISTS,
                              &limgs) == 0);
    CHECK(limgs.loc != NULL && limgs.loc_len > 0u);
    CHECK(limgs.loc_relocs.n == 1u);
    CHECK(limgs.loc_len > 4u && limgs.loc[0] == 0xffu &&
          limgs.loc[1] == 0xffu && limgs.loc[2] == 0xffu &&
          limgs.loc[3] == 0xffu && limgs.loc[4] == 0xffu &&
          limgs.loc[5] == 0xffu && limgs.loc[6] == 0xffu &&
          limgs.loc[7] == 0xffu);
    DwarfInfoImages limgs2;
    memset(&limgs2, 0, sizeof(limgs2));
    CHECK(dwarf_info_build_ex(&listed_mod,
                              DWARF_INFO_RELOCATABLE | DWARF_INFO_LOC_LISTS,
                              &limgs2) == 0);
    CHECK(limgs2.loc_len == limgs.loc_len &&
          memcmp(limgs.loc, limgs2.loc, limgs.loc_len) == 0);
    dwarf_info_images_free(&limgs2);
    dwarf_info_images_free(&limgs);
    DwarfLocRange bad_ranges[2];
    memset(bad_ranges, 0, sizeof(bad_ranges));
    bad_ranges[0].low_pc = 0x1010u;
    bad_ranges[0].high_pc = 0x1020u;
    bad_ranges[0].loc.kind = DWARF_LOC_REG;
    bad_ranges[0].loc.reg = 10u;
    bad_ranges[1].low_pc = 0x1018u;
    bad_ranges[1].high_pc = 0x1024u;
    bad_ranges[1].loc.kind = DWARF_LOC_REG;
    bad_ranges[1].loc.reg = 10u;
    listed_local.loc_ranges = bad_ranges;
    DwarfInfoImages bad_imgs;
    memset(&bad_imgs, 0, sizeof(bad_imgs));
    CHECK(dwarf_info_build_ex(&listed_mod,
                              DWARF_INFO_RELOCATABLE | DWARF_INFO_LOC_LISTS,
                              &bad_imgs) != 0);
    CHECK(bad_imgs.loc == NULL && bad_imgs.info == NULL);
    DwarfFuncInfo bad_cfi_fn = fn;
    bad_cfi_fn.body_pc = 0x2000u;
    DwarfInfoModule bad_cfi_mod = mod;
    bad_cfi_mod.funcs = &bad_cfi_fn;
    uint8_t *bi = NULL, *ba = NULL, *bs = NULL, *be = NULL;
    size_t bil = 0u, bal = 0u, bsl = 0u, bel = 0u;
    CHECK(dwarf_info_build(&bad_cfi_mod, &bi, &bil, &ba, &bal, &bs, &bsl,
                           &be, &bel) != 0);
    CHECK(bi == NULL && ba == NULL && bs == NULL && be == NULL);

    /* Truncated record length. */
    uint8_t bad_eh[64];
    memset(bad_eh, 0, sizeof(bad_eh));
    memcpy(bad_eh, eh, eh_len < sizeof(bad_eh) ? eh_len : sizeof(bad_eh));
    bad_eh[0] = 0xffu;
    bad_eh[1] = 0xffu;
    uint8_t *bh = NULL;
    size_t bh_len = 0u;
    CHECK(dwarf_eh_frame_hdr_build(bad_eh, sizeof(bad_eh), 0x2000u, 0x4000u,
                                   &bh, &bh_len) != 0);
    CHECK(bh == NULL && bh_len == 0u);

    /* FDE pointing at a non-CIE offset must be rejected. */
    uint8_t bad_cie[64];
    memset(bad_cie, 0, sizeof(bad_cie));
    if (eh_len <= sizeof(bad_cie) && eh_len >= 40u) {
        memcpy(bad_cie, eh, eh_len);
        /* First CIE length at 0; first FDE starts after CIE record. */
        uint32_t cie_len = (uint32_t)bad_cie[0] | ((uint32_t)bad_cie[1] << 8) |
                           ((uint32_t)bad_cie[2] << 16) |
                           ((uint32_t)bad_cie[3] << 24);
        size_t fde_off = 4u + (size_t)cie_len;
        if (fde_off + 8u < sizeof(bad_cie)) {
            bad_cie[fde_off + 4u] = 0xffu; /* corrupt CIE pointer */
            bad_cie[fde_off + 5u] = 0xffu;
            bad_cie[fde_off + 6u] = 0xffu;
            bad_cie[fde_off + 7u] = 0x7fu;
            CHECK(dwarf_eh_frame_hdr_build(bad_cie, eh_len, 0x2000u, 0x4000u,
                                           &bh, &bh_len) != 0);
        }
    }

    /* Bad CIE version must be rejected. */
    uint8_t bad_ver[64];
    memset(bad_ver, 0, sizeof(bad_ver));
    if (eh_len <= sizeof(bad_ver) && eh_len >= 12u) {
        memcpy(bad_ver, eh, eh_len);
        bad_ver[8] = 2u; /* CIE version */
        CHECK(dwarf_eh_frame_hdr_build(bad_ver, eh_len, 0x2000u, 0x4000u,
                                       &bh, &bh_len) != 0);
    }

    dwarf_info_free_buffer(hdr);
    dwarf_info_free_buffer(hdr2);
    dwarf_info_free_buffer(info);
    dwarf_info_free_buffer(info2);
    dwarf_info_free_buffer(abbrev);
    dwarf_info_free_buffer(abbrev2);
    dwarf_info_free_buffer(str);
    dwarf_info_free_buffer(str2);
    dwarf_info_free_buffer(eh);
    dwarf_info_free_buffer(eh2);
    dwarf_info_free_buffer(linfo);
    dwarf_info_free_buffer(labbrev);
    dwarf_info_free_buffer(lstr);
    dwarf_info_free_buffer(leh);
    dwarf_type_pool_free(pool);

    if (g_failed != 0) {
        fprintf(stderr, "dwarf_info self-check: %d/%d checks failed\n",
                g_failed, g_checks);
        return 1;
    }
    printf("dwarf_info self-check: %d checks passed\n", g_checks);
    return 0;
}
