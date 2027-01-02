/* Unit tests for the deterministic --min-size pass (src/backend/size_pass.c).
 *
 * Covers dead stripping (functions/constants/sections), ICF with
 * relocations (including duplicate constants and recursive clones),
 * string/blob deduplication with alignment/permission-class safety,
 * deterministic layout and result equality, size report accounting,
 * packed image consistency, and input validation errors.
 */
#include "backend/size_pass.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                           \
    do {                                                                      \
        g_checks++;                                                           \
        if (!(cond)) {                                                        \
            g_failures++;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
        }                                                                     \
    } while (0)

static const uint8_t k_start16[16] = {
    0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10,
    0xe8, 0x00, 0x00, 0x00, 0x00, 0x31, 0xc0, 0x5d
};
static const uint8_t k_start32[32] = {
    0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x20,
    0x48, 0x8d, 0x3d, 0x00, 0x00, 0x00, 0x00, 0xe8,
    0x00, 0x00, 0x00, 0x00, 0x48, 0x8d, 0x3d, 0x00,
    0x00, 0x00, 0x00, 0xe8, 0x00, 0x00, 0x00, 0x00
};
static const uint8_t k_start4[4] = { 0xc3, 0x90, 0x90, 0x90 };
static const uint8_t k_helper8[8] = {
    0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0x90, 0x90
};
static const uint8_t k_other8[8] = {
    0x31, 0xc0, 0x48, 0x89, 0xc7, 0xc3, 0x90, 0x90
};
static const uint8_t k_icf8[8] = {
    0xaa, 0xbb, 0x00, 0x00, 0x00, 0x00, 0xcc, 0xdd
};
static const uint8_t k_rec8[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };

static const uint8_t k_hello[] = "hello";
static const uint8_t k_world[] = "world";
static const uint8_t k_dead_str[] = "dead!";
static const uint8_t k_key[] = "KEY";
static const uint8_t k_abc[] = "abc";
static const uint8_t k_xyz[] = "xyz";
static const uint8_t k_dup[] = "dup";
static const uint8_t k_keep[] = "keep";
static const uint8_t k_blob4[4] = { 1, 2, 3, 4 };
static const uint8_t k_ptr8[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };

static const char *safe_name(const char *s)
{
    return s != NULL ? s : "";
}

static uint32_t normalized_alignment_compat(uint32_t alignment)
{
    return alignment == 0u ? 1u : alignment;
}

static int item_order_cmp(size_t size_a, const char *name_a, uint32_t in_a,
                          size_t size_b, const char *name_b, uint32_t in_b)
{
    if (size_a != size_b) {
        return size_a < size_b ? -1 : 1;
    }
    int nc = strcmp(safe_name(name_a), safe_name(name_b));
    if (nc != 0) {
        return nc;
    }
    if (in_a != in_b) {
        return in_a < in_b ? -1 : 1;
    }
    return 0;
}

static size_t test_reloc_width(SpRelocKind kind)
{
    return kind == SP_RELOC_ABS64 ? 8u : 4u;
}

static void check_reloc_list(const SpReloc *rels, size_t count,
                             size_t owner_size, const SpResult *res)
{
    size_t prev_end = 0u;
    for (size_t ri = 0; ri < count; ri++) {
        const SpReloc *r = &rels[ri];
        CHECK(r->kind == SP_RELOC_ABS64 || r->kind == SP_RELOC_ABS32 ||
              r->kind == SP_RELOC_PC32);
        size_t width = test_reloc_width(r->kind);
        if (r->kind != SP_RELOC_ABS64 && r->kind != SP_RELOC_ABS32 &&
            r->kind != SP_RELOC_PC32) {
            continue;
        }
        CHECK(r->offset <= owner_size);
        CHECK(width <= owner_size - r->offset);
        if (ri > 0u) {
            CHECK(r->offset >= prev_end);
        }
        prev_end = r->offset + width;
        if (r->target_kind == SP_TARGET_FUNCTION) {
            CHECK(r->target_index < res->function_count);
        } else if (r->target_kind == SP_TARGET_CONSTANT) {
            CHECK(r->target_index < res->constant_count);
        } else {
            CHECK(0 && "bad relocation target kind");
        }
    }
}

/* Verify internal consistency, report accounting, aliases/symbols and the
 * packed image bytes. */
static void check_result(const SpInput *in, const SpResult *res)
{
    const SpSizeReport *rep = &res->report;

    CHECK(rep->input_section_count == in->section_count);
    CHECK(rep->output_section_count == res->section_count);
    CHECK(rep->dead_section_count == in->section_count - res->section_count);
    CHECK(rep->input_function_count == in->function_count);
    CHECK(rep->output_function_count == res->function_count);
    CHECK(rep->folded_function_count ==
          rep->live_function_count - rep->output_function_count);
    CHECK(rep->dead_function_count ==
          in->function_count - rep->live_function_count);
    CHECK(rep->input_constant_count == in->constant_count);
    CHECK(rep->output_constant_count == res->constant_count);
    CHECK(rep->merged_constant_count ==
          rep->live_constant_count - rep->output_constant_count);
    CHECK(rep->dead_constant_count ==
          in->constant_count - rep->live_constant_count);
    CHECK(rep->input_item_bytes ==
          rep->input_code_bytes + rep->input_data_bytes);
    CHECK(rep->live_item_bytes ==
          rep->live_code_bytes + rep->live_data_bytes);
    CHECK(rep->dead_bytes ==
          (rep->input_code_bytes - rep->live_code_bytes) +
          (rep->input_data_bytes - rep->live_data_bytes));
    CHECK(rep->gross_saved_bytes == rep->dead_bytes +
          rep->icf_saved_bytes + rep->merged_saved_bytes);
    CHECK(rep->output_payload_bytes == rep->output_code_bytes +
          rep->output_rodata_bytes + rep->output_data_bytes);
    CHECK(rep->layout_padding_bytes ==
          rep->output_image_bytes - rep->output_payload_bytes);
    CHECK(rep->output_image_bytes == res->image_size);
    CHECK(res->image_alignment >= 1u);

    if (res->section_count > 0u) {
        CHECK(res->sections != NULL);
    }
    if (res->function_count > 0u) {
        CHECK(res->functions != NULL);
    }
    if (res->constant_count > 0u) {
        CHECK(res->constants != NULL);
    }

    uint8_t *image = NULL;
    if (res->image_size > 0u) {
        image = (uint8_t *)calloc(res->image_size, 1u);
        CHECK(image != NULL);
    }

    /* Output sections are ordered by (permission rank, input index). */
    size_t section_payload_sum = 0u;
    for (size_t si = 0; si < res->section_count; si++) {
        const SpOutputSection *os = &res->sections[si];
        CHECK(os->input_index < in->section_count);
        CHECK(os->kind == in->sections[os->input_index].kind);
        CHECK(os->alignment >= 1u);
        CHECK(os->alignment % normalized_alignment_compat(
                  in->sections[os->input_index].alignment) == 0u);
        if (os->alignment > 0u) {
            CHECK(os->offset % (size_t)os->alignment == 0u);
        }
        CHECK(os->offset <= res->image_size);
        CHECK(os->size <= res->image_size - os->offset);
        CHECK(os->padding_bytes <= os->size);
        CHECK(os->payload_bytes + os->padding_bytes == os->size);
        section_payload_sum += os->payload_bytes;
        if (si + 1u < res->section_count) {
            const SpOutputSection *next = &res->sections[si + 1u];
            CHECK(os->offset <= next->offset);
            if (os->kind == next->kind) {
                CHECK(os->input_index < next->input_index);
            } else {
                CHECK((int)os->kind < (int)next->kind);
            }
        }
    }
    CHECK(section_payload_sum == rep->output_payload_bytes);

    /* Functions: layout order, ranges, alignment, bytes and relocations. */
    uint32_t prev_sec = SP_NO_INDEX;
    size_t prev_size = 0u;
    const char *prev_name = NULL;
    uint32_t prev_input = 0u;
    size_t fn_sizes = 0u;
    for (size_t fi = 0; fi < res->function_count; fi++) {
        const SpOutputFunction *of = &res->functions[fi];
        CHECK(of->output_section < res->section_count);
        CHECK(of->input_index < in->function_count);
        CHECK(of->alias_count >= 1u);
        CHECK(of->alignment >= 1u);
        const SpFunction *inf = &in->functions[of->input_index];
        CHECK(of->size == inf->code_len);
        CHECK(strcmp(safe_name(of->name), safe_name(inf->name)) == 0);
        CHECK(of->input_section == inf->section);
        const SpOutputSection *os = &res->sections[of->output_section];
        CHECK(os->kind == SP_SECTION_CODE);
        CHECK(of->offset <= os->size);
        CHECK(of->size <= os->size - of->offset);
        CHECK(of->image_offset == os->offset + of->offset);
        if (of->alignment > 0u) {
            CHECK(of->image_offset % (size_t)of->alignment == 0u);
        }
        CHECK(os->alignment % of->alignment == 0u);
        if (prev_sec != SP_NO_INDEX) {
            CHECK(prev_sec <= of->output_section);
            if (prev_sec == of->output_section) {
                CHECK(item_order_cmp(prev_size, prev_name, prev_input,
                                     of->size, of->name, of->input_index) <= 0);
            }
        }
        prev_sec = of->output_section;
        prev_size = of->size;
        prev_name = of->name;
        prev_input = of->input_index;
        if (image != NULL && of->size > 0u) {
            memcpy(image + of->image_offset, inf->code, of->size);
        }
        CHECK(of->reloc_count == inf->reloc_count);
        if (of->reloc_count > 0u) {
            CHECK(of->relocs != NULL);
            check_reloc_list(of->relocs, of->reloc_count, of->size, res);
        }
        fn_sizes += of->size;
    }
    CHECK(fn_sizes == rep->output_code_bytes);

    /* Constants: same, plus rodata/data split. */
    prev_sec = SP_NO_INDEX;
    prev_size = 0u;
    prev_name = NULL;
    prev_input = 0u;
    size_t const_sizes = 0u;
    size_t rodata_sizes = 0u;
    size_t data_sizes = 0u;
    for (size_t ci = 0; ci < res->constant_count; ci++) {
        const SpOutputConstant *oc = &res->constants[ci];
        CHECK(oc->output_section < res->section_count);
        CHECK(oc->input_index < in->constant_count);
        CHECK(oc->alias_count >= 1u);
        CHECK(oc->alignment >= 1u);
        const SpConstant *inc = &in->constants[oc->input_index];
        CHECK(oc->size == inc->len);
        CHECK(oc->kind == inc->kind);
        CHECK(strcmp(safe_name(oc->name), safe_name(inc->name)) == 0);
        CHECK(oc->input_section == inc->section);
        const SpOutputSection *os = &res->sections[oc->output_section];
        CHECK(os->kind == SP_SECTION_RODATA || os->kind == SP_SECTION_DATA);
        CHECK(oc->offset <= os->size);
        CHECK(oc->size <= os->size - oc->offset);
        CHECK(oc->image_offset == os->offset + oc->offset);
        if (oc->alignment > 0u) {
            CHECK(oc->image_offset % (size_t)oc->alignment == 0u);
        }
        CHECK(os->alignment % oc->alignment == 0u);
        if (prev_sec != SP_NO_INDEX) {
            CHECK(prev_sec <= oc->output_section);
            if (prev_sec == oc->output_section) {
                CHECK(item_order_cmp(prev_size, prev_name, prev_input,
                                     oc->size, oc->name, oc->input_index) <= 0);
            }
        }
        prev_sec = oc->output_section;
        prev_size = oc->size;
        prev_name = oc->name;
        prev_input = oc->input_index;
        if (image != NULL && oc->size > 0u) {
            memcpy(image + oc->image_offset, inc->data, oc->size);
        }
        CHECK(oc->reloc_count == inc->reloc_count);
        if (oc->reloc_count > 0u) {
            CHECK(oc->relocs != NULL);
            check_reloc_list(oc->relocs, oc->reloc_count, oc->size, res);
        }
        const_sizes += oc->size;
        if (os->kind == SP_SECTION_RODATA) {
            rodata_sizes += oc->size;
        } else {
            data_sizes += oc->size;
        }
    }
    CHECK(const_sizes == rodata_sizes + data_sizes);
    CHECK(rodata_sizes == rep->output_rodata_bytes);
    CHECK(data_sizes == rep->output_data_bytes);

    /* Per-section counts and payloads match the items. */
    for (size_t si = 0; si < res->section_count; si++) {
        const SpOutputSection *os = &res->sections[si];
        size_t fn_count = 0u;
        size_t cn_count = 0u;
        size_t bytes = 0u;
        for (size_t fi = 0; fi < res->function_count; fi++) {
            if (res->functions[fi].output_section == si) {
                fn_count++;
                bytes += res->functions[fi].size;
            }
        }
        for (size_t ci = 0; ci < res->constant_count; ci++) {
            if (res->constants[ci].output_section == si) {
                cn_count++;
                bytes += res->constants[ci].size;
            }
        }
        CHECK(os->function_count == fn_count);
        CHECK(os->constant_count == cn_count);
        CHECK(os->payload_bytes == bytes);
    }

    /* Function aliases. */
    CHECK(res->function_alias_count == in->function_count);
    for (size_t ai = 0; ai < in->function_count; ai++) {
        const SpFunctionAlias *a = &res->function_aliases[ai];
        CHECK(a->input_index == (uint32_t)ai);
        if (a->alive == 0u) {
            CHECK(a->output_index == SP_NO_INDEX);
            CHECK(a->representative_input == SP_NO_INDEX);
            CHECK(a->folded == 0u);
        } else {
            CHECK(a->output_index < res->function_count);
            CHECK(a->representative_input < in->function_count);
            CHECK(a->representative_input <= (uint32_t)ai);
            CHECK(a->folded ==
                  (a->representative_input != (uint32_t)ai ? 1u : 0u));
            const SpOutputFunction *of = &res->functions[a->output_index];
            CHECK(of->input_index == a->representative_input);
            const SpFunctionAlias *ra =
                &res->function_aliases[a->representative_input];
            CHECK(ra->alive != 0u);
            CHECK(ra->folded == 0u);
            CHECK(ra->output_index == a->output_index);
        }
    }

    /* Constant aliases. */
    CHECK(res->constant_alias_count == in->constant_count);
    for (size_t ai = 0; ai < in->constant_count; ai++) {
        const SpConstantAlias *a = &res->constant_aliases[ai];
        CHECK(a->input_index == (uint32_t)ai);
        if (a->alive == 0u) {
            CHECK(a->output_index == SP_NO_INDEX);
            CHECK(a->representative_input == SP_NO_INDEX);
            CHECK(a->merged == 0u);
        } else {
            CHECK(a->output_index < res->constant_count);
            CHECK(a->representative_input < in->constant_count);
            CHECK(a->representative_input <= (uint32_t)ai);
            CHECK(a->merged ==
                  (a->representative_input != (uint32_t)ai ? 1u : 0u));
            const SpOutputConstant *oc = &res->constants[a->output_index];
            CHECK(oc->input_index == a->representative_input);
            const SpConstantAlias *ra =
                &res->constant_aliases[a->representative_input];
            CHECK(ra->alive != 0u);
            CHECK(ra->merged == 0u);
            CHECK(ra->output_index == a->output_index);
        }
    }

    /* Symbols are rewritten consistently with aliases. */
    CHECK(res->symbol_count == in->symbol_count);
    for (size_t syi = 0; syi < in->symbol_count; syi++) {
        const SpSymbol *isym = &in->symbols[syi];
        const SpOutputSymbol *osym = &res->symbols[syi];
        CHECK(strcmp(osym->name, isym->name) == 0);
        CHECK(osym->target_kind == isym->target_kind);
        CHECK(osym->input_target == isym->target_index);
        CHECK(osym->is_root ==
              ((isym->flags & SP_SYMBOL_F_ROOT) != 0u ? 1u : 0u));
        if (osym->is_root != 0u) {
            CHECK(osym->alive != 0u);
        }
        if (osym->alive == 0u) {
            CHECK(osym->output_index == SP_NO_INDEX);
            CHECK(osym->representative_input == SP_NO_INDEX);
            CHECK(osym->folded == 0u);
        } else {
            CHECK(osym->representative_input <= isym->target_index);
            CHECK(osym->folded ==
                  (osym->representative_input != isym->target_index ? 1u : 0u));
            if (isym->target_kind == SP_TARGET_FUNCTION) {
                CHECK(osym->output_index < res->function_count);
                CHECK(res->functions[osym->output_index].input_index ==
                      osym->representative_input);
                CHECK(res->function_aliases[isym->target_index].output_index ==
                      osym->output_index);
            } else {
                CHECK(osym->output_index < res->constant_count);
                CHECK(res->constants[osym->output_index].input_index ==
                      osym->representative_input);
                CHECK(res->constant_aliases[isym->target_index].output_index ==
                      osym->output_index);
            }
        }
    }

    /* Entry mapping. */
    if (in->entry_function == SP_NO_INDEX) {
        CHECK(res->entry_output_function == SP_NO_INDEX);
    } else {
        CHECK(res->entry_output_function < res->function_count);
        CHECK(res->function_aliases[in->entry_function].alive != 0u);
        CHECK(res->function_aliases[in->entry_function].output_index ==
              res->entry_output_function);
    }

    free(image);
}

static int results_equal(const SpResult *a, const SpResult *b)
{
    if (a->section_count != b->section_count ||
        a->function_count != b->function_count ||
        a->constant_count != b->constant_count ||
        a->function_alias_count != b->function_alias_count ||
        a->constant_alias_count != b->constant_alias_count ||
        a->symbol_count != b->symbol_count ||
        a->image_size != b->image_size ||
        a->image_alignment != b->image_alignment ||
        a->entry_output_function != b->entry_output_function) {
        return 0;
    }
    const SpSizeReport *ra = &a->report;
    const SpSizeReport *rb = &b->report;
    if (memcmp(ra, rb, sizeof *ra) != 0) {
        return 0;
    }
    for (size_t si = 0; si < a->section_count; si++) {
        const SpOutputSection *sa = &a->sections[si];
        const SpOutputSection *sb = &b->sections[si];
        if (sa->input_index != sb->input_index ||
            strcmp(sa->name, sb->name) != 0 || sa->kind != sb->kind ||
            sa->alignment != sb->alignment || sa->flags != sb->flags ||
            sa->offset != sb->offset || sa->size != sb->size ||
            sa->payload_bytes != sb->payload_bytes ||
            sa->padding_bytes != sb->padding_bytes ||
            sa->function_count != sb->function_count ||
            sa->constant_count != sb->constant_count) {
            return 0;
        }
    }
    for (size_t fi = 0; fi < a->function_count; fi++) {
        const SpOutputFunction *fa = &a->functions[fi];
        const SpOutputFunction *fb = &b->functions[fi];
        if (fa->input_index != fb->input_index ||
            strcmp(safe_name(fa->name), safe_name(fb->name)) != 0 ||
            fa->input_section != fb->input_section ||
            fa->output_section != fb->output_section ||
            fa->offset != fb->offset || fa->image_offset != fb->image_offset ||
            fa->size != fb->size || fa->alignment != fb->alignment ||
            fa->reloc_count != fb->reloc_count || fa->digest != fb->digest ||
            fa->alias_count != fb->alias_count) {
            return 0;
        }
        for (size_t ri = 0; ri < fa->reloc_count; ri++) {
            if (memcmp(&fa->relocs[ri], &fb->relocs[ri],
                       sizeof(SpReloc)) != 0) {
                return 0;
            }
        }
    }
    for (size_t ci = 0; ci < a->constant_count; ci++) {
        const SpOutputConstant *ca = &a->constants[ci];
        const SpOutputConstant *cb = &b->constants[ci];
        if (ca->input_index != cb->input_index ||
            strcmp(safe_name(ca->name), safe_name(cb->name)) != 0 ||
            ca->input_section != cb->input_section ||
            ca->output_section != cb->output_section ||
            ca->offset != cb->offset || ca->image_offset != cb->image_offset ||
            ca->size != cb->size || ca->alignment != cb->alignment ||
            ca->kind != cb->kind || ca->reloc_count != cb->reloc_count ||
            ca->digest != cb->digest || ca->alias_count != cb->alias_count) {
            return 0;
        }
        for (size_t ri = 0; ri < ca->reloc_count; ri++) {
            if (memcmp(&ca->relocs[ri], &cb->relocs[ri],
                       sizeof(SpReloc)) != 0) {
                return 0;
            }
        }
    }
    for (size_t ai = 0; ai < a->function_alias_count; ai++) {
        if (memcmp(&a->function_aliases[ai], &b->function_aliases[ai],
                   sizeof(SpFunctionAlias)) != 0) {
            return 0;
        }
    }
    for (size_t ai = 0; ai < a->constant_alias_count; ai++) {
        if (memcmp(&a->constant_aliases[ai], &b->constant_aliases[ai],
                   sizeof(SpConstantAlias)) != 0) {
            return 0;
        }
    }
    for (size_t syi = 0; syi < a->symbol_count; syi++) {
        const SpOutputSymbol *sa = &a->symbols[syi];
        const SpOutputSymbol *sb = &b->symbols[syi];
        if (strcmp(sa->name, sb->name) != 0 ||
            sa->target_kind != sb->target_kind ||
            sa->input_target != sb->input_target ||
            sa->output_index != sb->output_index ||
            sa->representative_input != sb->representative_input ||
            sa->alive != sb->alive || sa->folded != sb->folded ||
            sa->is_root != sb->is_root) {
            return 0;
        }
    }
    return 1;
}

/* ---------------------------------------------------------------------- */
/* Test 1: dead stripping, roots, report, compact layout                  */
/* ---------------------------------------------------------------------- */

static void test_dead_strip_and_size_reduction(void)
{
    SpSection sections[4] = {
        { .name = ".text", .kind = SP_SECTION_CODE, .alignment = 16u,
          .flags = 0u },
        { .name = ".rodata.str", .kind = SP_SECTION_RODATA, .alignment = 1u,
          .flags = 0u },
        { .name = ".data", .kind = SP_SECTION_DATA, .alignment = 8u,
          .flags = 0u },
        { .name = ".text.dead", .kind = SP_SECTION_CODE, .alignment = 16u,
          .flags = 0u },
    };
    SpReloc start_relocs[2] = {
        { .offset = 8u, .kind = SP_RELOC_PC32,
          .target_kind = SP_TARGET_CONSTANT, .target_index = 0u,
          .addend = 0 },
        { .offset = 0u, .kind = SP_RELOC_ABS64,
          .target_kind = SP_TARGET_FUNCTION, .target_index = 1u,
          .addend = 0 },
    };
    SpReloc helper_relocs[1] = {
        { .offset = 1u, .kind = SP_RELOC_ABS32,
          .target_kind = SP_TARGET_CONSTANT, .target_index = 1u,
          .addend = 0 },
    };
    SpFunction functions[4] = {
        { .name = "_start", .section = 0u, .code = k_start16,
          .code_len = sizeof k_start16, .alignment = 16u,
          .relocs = start_relocs, .reloc_count = 2u },
        { .name = "helper", .section = 0u, .code = k_helper8,
          .code_len = sizeof k_helper8, .alignment = 1u,
          .relocs = helper_relocs, .reloc_count = 1u },
        { .name = "dead_fn", .section = 3u, .code = k_other8,
          .code_len = sizeof k_other8, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
        { .name = "local_unused", .section = 0u, .code = k_other8,
          .code_len = sizeof k_other8, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
    };
    SpConstant constants[5] = {
        { .name = "s_hello", .section = 1u, .kind = SP_CONST_STRING,
          .data = k_hello, .len = sizeof k_hello - 1u, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
        { .name = "s_world", .section = 1u, .kind = SP_CONST_STRING,
          .data = k_world, .len = sizeof k_world - 1u, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
        { .name = "s_dead", .section = 1u, .kind = SP_CONST_STRING,
          .data = k_dead_str, .len = sizeof k_dead_str - 1u, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
        { .name = "d_blob", .section = 2u, .kind = SP_CONST_BLOB,
          .data = k_blob4, .len = sizeof k_blob4, .alignment = 4u,
          .relocs = NULL, .reloc_count = 0u },
        { .name = "s_key", .section = 1u, .kind = SP_CONST_STRING,
          .data = k_key, .len = sizeof k_key - 1u, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
    };
    SpSymbol symbols[5] = {
        { .name = "_start", .target_kind = SP_TARGET_FUNCTION,
          .target_index = 0u, .flags = SP_SYMBOL_F_ROOT },
        { .name = "helper", .target_kind = SP_TARGET_FUNCTION,
          .target_index = 1u, .flags = SP_SYMBOL_F_ROOT },
        { .name = "local_unused", .target_kind = SP_TARGET_FUNCTION,
          .target_index = 3u, .flags = 0u },
        { .name = "keep_const", .target_kind = SP_TARGET_CONSTANT,
          .target_index = 4u, .flags = SP_SYMBOL_F_ROOT },
        { .name = "dead_blob", .target_kind = SP_TARGET_CONSTANT,
          .target_index = 3u, .flags = 0u },
    };
    SpInput input = {
        .sections = sections,
        .section_count = 4u,
        .functions = functions,
        .function_count = 4u,
        .constants = constants,
        .constant_count = 5u,
        .symbols = symbols,
        .symbol_count = 5u,
        .entry_function = 0u,
    };

    SpResult res;
    int rc = size_pass_run(&input, &res);
    CHECK(rc == SP_OK);
    check_result(&input, &res);

    CHECK(res.function_count == 2u);
    CHECK(res.constant_count == 3u);
    CHECK(res.section_count == 2u);
    CHECK(strcmp(res.sections[0].name, ".text") == 0);
    CHECK(strcmp(res.sections[1].name, ".rodata.str") == 0);
    CHECK(res.report.dead_function_count == 2u);
    CHECK(res.report.dead_constant_count == 2u);
    CHECK(res.report.dead_section_count == 2u);
    CHECK(res.report.input_code_bytes == 40u);
    CHECK(res.report.input_data_bytes == 22u);
    CHECK(res.report.input_item_bytes == 62u);
    CHECK(res.report.live_code_bytes == 24u);
    CHECK(res.report.live_data_bytes == 13u);
    CHECK(res.report.live_item_bytes == 37u);
    CHECK(res.report.dead_bytes == 25u);
    CHECK(res.report.icf_saved_bytes == 0u);
    CHECK(res.report.merged_saved_bytes == 0u);
    CHECK(res.report.gross_saved_bytes == 25u);
    CHECK(res.report.output_code_bytes == 24u);
    CHECK(res.report.output_rodata_bytes == 13u);
    CHECK(res.report.output_data_bytes == 0u);
    CHECK(res.report.output_payload_bytes == 37u);
    CHECK(res.report.layout_padding_bytes == 8u);
    CHECK(res.report.output_image_bytes == 45u);
    CHECK(res.image_size == 45u);
    CHECK(res.image_size < res.report.input_item_bytes);

    CHECK(res.function_aliases[2].alive == 0u);
    CHECK(res.function_aliases[3].alive == 0u);
    CHECK(res.constant_aliases[2].alive == 0u);
    CHECK(res.constant_aliases[3].alive == 0u);
    CHECK(res.constant_aliases[4].alive == 1u);
    CHECK(res.symbols[2].alive == 0u);
    CHECK(res.symbols[4].alive == 0u);
    CHECK(res.symbols[3].alive == 1u);
    CHECK(res.symbols[3].output_index ==
          res.constant_aliases[4].output_index);

    /* Layout order inside .text: helper (8B) before _start (16B, align 16),
     * so _start is at section offset 16 with 8 bytes of padding. */
    CHECK(res.functions[0].input_index == 1u);
    CHECK(res.functions[0].offset == 0u);
    CHECK(res.functions[1].input_index == 0u);
    CHECK(res.functions[1].offset == 16u);
    CHECK(res.entry_output_function == 1u);
    /* .rodata.str order by (size, name): KEY(3), hello(5), world(5). */
    CHECK(res.constants[0].input_index == 4u);
    CHECK(res.constants[1].input_index == 0u);
    CHECK(res.constants[2].input_index == 1u);

    /* Output relocations are normalized/sorted and remapped. */
    const SpOutputFunction *start_out = &res.functions[1];
    CHECK(start_out->reloc_count == 2u);
    CHECK(start_out->relocs[0].offset == 0u);
    CHECK(start_out->relocs[0].target_kind == SP_TARGET_FUNCTION);
    CHECK(start_out->relocs[0].target_index ==
          res.function_aliases[1].output_index);
    CHECK(start_out->relocs[1].offset == 8u);
    CHECK(start_out->relocs[1].target_kind == SP_TARGET_CONSTANT);
    CHECK(start_out->relocs[1].target_index ==
          res.constant_aliases[0].output_index);
    const SpOutputFunction *helper_out = &res.functions[0];
    CHECK(helper_out->reloc_count == 1u);
    CHECK(helper_out->relocs[0].offset == 1u);
    CHECK(helper_out->relocs[0].target_kind == SP_TARGET_CONSTANT);
    CHECK(helper_out->relocs[0].target_index ==
          res.constant_aliases[1].output_index);

    size_pass_result_free(&res);
    CHECK(res.functions == NULL && res.sections == NULL &&
          res.function_alias_count == 0u);
}

/* ---------------------------------------------------------------------- */
/* Shared ICF fixture: duplicate functions with relocations to duplicate  */
/* constants; two distinct groups separated by constant content.          */
/* ---------------------------------------------------------------------- */

typedef struct {
    SpSection sections[2];
    SpReloc start_relocs[4];
    SpReloc rel_f1[1];
    SpReloc rel_f2[1];
    SpReloc rel_g1[1];
    SpReloc rel_g2[1];
    SpFunction functions[5];
    SpConstant constants[4];
    SpSymbol symbols[5];
    SpInput input;
} IcfFixture;

static void icf_fixture_init(IcfFixture *fx)
{
    memset(fx, 0, sizeof *fx);
    fx->sections[0].name = ".text";
    fx->sections[0].kind = SP_SECTION_CODE;
    fx->sections[0].alignment = 8u;
    fx->sections[1].name = ".rodata";
    fx->sections[1].kind = SP_SECTION_RODATA;
    fx->sections[1].alignment = 4u;

    for (size_t i = 0; i < 4u; i++) {
        fx->start_relocs[i].offset = i * 8u;
        fx->start_relocs[i].kind = SP_RELOC_ABS64;
        fx->start_relocs[i].target_kind = SP_TARGET_FUNCTION;
        fx->start_relocs[i].target_index = (uint32_t)(i + 1u);
        fx->start_relocs[i].addend = 0;
    }
    fx->rel_f1[0].offset = 2u;
    fx->rel_f1[0].kind = SP_RELOC_ABS32;
    fx->rel_f1[0].target_kind = SP_TARGET_CONSTANT;
    fx->rel_f1[0].target_index = 0u;
    fx->rel_f1[0].addend = 0;
    fx->rel_f2[0] = fx->rel_f1[0];
    fx->rel_f2[0].target_index = 1u;
    fx->rel_g1[0] = fx->rel_f1[0];
    fx->rel_g1[0].target_index = 2u;
    fx->rel_g2[0] = fx->rel_f1[0];
    fx->rel_g2[0].target_index = 3u;

    fx->functions[0].name = "_start";
    fx->functions[0].section = 0u;
    fx->functions[0].code = k_start32;
    fx->functions[0].code_len = sizeof k_start32;
    fx->functions[0].alignment = 1u;
    fx->functions[0].relocs = fx->start_relocs;
    fx->functions[0].reloc_count = 4u;

    fx->functions[1].name = "f1";
    fx->functions[1].section = 0u;
    fx->functions[1].code = k_icf8;
    fx->functions[1].code_len = sizeof k_icf8;
    fx->functions[1].alignment = 1u;
    fx->functions[1].relocs = fx->rel_f1;
    fx->functions[1].reloc_count = 1u;

    fx->functions[2].name = "f2";
    fx->functions[2].section = 0u;
    fx->functions[2].code = k_icf8;
    fx->functions[2].code_len = sizeof k_icf8;
    fx->functions[2].alignment = 4u;
    fx->functions[2].relocs = fx->rel_f2;
    fx->functions[2].reloc_count = 1u;

    fx->functions[3].name = "g1";
    fx->functions[3].section = 0u;
    fx->functions[3].code = k_icf8;
    fx->functions[3].code_len = sizeof k_icf8;
    fx->functions[3].alignment = 4u;
    fx->functions[3].relocs = fx->rel_g1;
    fx->functions[3].reloc_count = 1u;

    fx->functions[4].name = "g2";
    fx->functions[4].section = 0u;
    fx->functions[4].code = k_icf8;
    fx->functions[4].code_len = sizeof k_icf8;
    fx->functions[4].alignment = 1u;
    fx->functions[4].relocs = fx->rel_g2;
    fx->functions[4].reloc_count = 1u;

    fx->constants[0].name = "s_abc_a";
    fx->constants[0].section = 1u;
    fx->constants[0].kind = SP_CONST_STRING;
    fx->constants[0].data = k_abc;
    fx->constants[0].len = sizeof k_abc - 1u;
    fx->constants[0].alignment = 1u;
    fx->constants[1].name = "s_abc_b";
    fx->constants[1].section = 1u;
    fx->constants[1].kind = SP_CONST_STRING;
    fx->constants[1].data = k_abc;
    fx->constants[1].len = sizeof k_abc - 1u;
    fx->constants[1].alignment = 4u;
    fx->constants[2].name = "s_xyz_a";
    fx->constants[2].section = 1u;
    fx->constants[2].kind = SP_CONST_STRING;
    fx->constants[2].data = k_xyz;
    fx->constants[2].len = sizeof k_xyz - 1u;
    fx->constants[2].alignment = 1u;
    fx->constants[3].name = "s_xyz_b";
    fx->constants[3].section = 1u;
    fx->constants[3].kind = SP_CONST_STRING;
    fx->constants[3].data = k_xyz;
    fx->constants[3].len = sizeof k_xyz - 1u;
    fx->constants[3].alignment = 1u;

    fx->symbols[0].name = "_start";
    fx->symbols[0].target_kind = SP_TARGET_FUNCTION;
    fx->symbols[0].target_index = 0u;
    fx->symbols[0].flags = SP_SYMBOL_F_ROOT;
    fx->symbols[1].name = "f1";
    fx->symbols[1].target_kind = SP_TARGET_FUNCTION;
    fx->symbols[1].target_index = 1u;
    fx->symbols[1].flags = SP_SYMBOL_F_ROOT;
    fx->symbols[2].name = "f2";
    fx->symbols[2].target_kind = SP_TARGET_FUNCTION;
    fx->symbols[2].target_index = 2u;
    fx->symbols[2].flags = SP_SYMBOL_F_ROOT;
    fx->symbols[3].name = "g1";
    fx->symbols[3].target_kind = SP_TARGET_FUNCTION;
    fx->symbols[3].target_index = 3u;
    fx->symbols[3].flags = SP_SYMBOL_F_ROOT;
    fx->symbols[4].name = "g2";
    fx->symbols[4].target_kind = SP_TARGET_FUNCTION;
    fx->symbols[4].target_index = 4u;
    fx->symbols[4].flags = SP_SYMBOL_F_ROOT;

    fx->input.sections = fx->sections;
    fx->input.section_count = 2u;
    fx->input.functions = fx->functions;
    fx->input.function_count = 5u;
    fx->input.constants = fx->constants;
    fx->input.constant_count = 4u;
    fx->input.symbols = fx->symbols;
    fx->input.symbol_count = 5u;
    fx->input.entry_function = 0u;
}

/* ---------------------------------------------------------------------- */
/* Test 2: ICF with relocations + constant merging + symbol alias table   */
/* ---------------------------------------------------------------------- */

static void test_icf_with_relocations(void)
{
    IcfFixture fx;
    icf_fixture_init(&fx);
    SpResult res;
    int rc = size_pass_run(&fx.input, &res);
    CHECK(rc == SP_OK);
    check_result(&fx.input, &res);

    CHECK(res.function_count == 3u);
    CHECK(res.constant_count == 2u);
    CHECK(res.section_count == 2u);
    CHECK(res.report.folded_function_count == 2u);
    CHECK(res.report.merged_constant_count == 2u);
    CHECK(res.report.icf_saved_bytes == 16u);
    CHECK(res.report.merged_saved_bytes == 6u);
    CHECK(res.report.dead_bytes == 0u);
    CHECK(res.report.gross_saved_bytes == 22u);
    CHECK(res.report.output_code_bytes == 48u);
    CHECK(res.report.output_rodata_bytes == 6u);
    CHECK(res.report.output_payload_bytes == 54u);
    CHECK(res.report.layout_padding_bytes == 0u);
    CHECK(res.report.input_item_bytes == 76u);
    CHECK(res.image_size == 54u);
    CHECK(res.image_size < res.report.input_item_bytes);

    CHECK(res.function_aliases[0].alive == 1u);
    CHECK(res.function_aliases[0].folded == 0u);
    CHECK(res.function_aliases[1].alive == 1u);
    CHECK(res.function_aliases[1].folded == 0u);
    CHECK(res.function_aliases[2].alive == 1u);
    CHECK(res.function_aliases[2].folded == 1u);
    CHECK(res.function_aliases[1].output_index ==
          res.function_aliases[2].output_index);
    CHECK(res.function_aliases[3].alive == 1u);
    CHECK(res.function_aliases[3].folded == 0u);
    CHECK(res.function_aliases[4].alive == 1u);
    CHECK(res.function_aliases[4].folded == 1u);
    CHECK(res.function_aliases[3].output_index ==
          res.function_aliases[4].output_index);
    CHECK(res.function_aliases[1].output_index !=
          res.function_aliases[3].output_index);

    /* Layout: f1(8), g1(8), _start(32); constants abc(3), xyz(3). */
    CHECK(res.functions[0].input_index == 1u);
    CHECK(res.functions[0].alignment == 4u);
    CHECK(res.functions[0].alias_count == 2u);
    CHECK(res.functions[1].input_index == 3u);
    CHECK(res.functions[1].alignment == 4u);
    CHECK(res.functions[1].alias_count == 2u);
    CHECK(res.functions[2].input_index == 0u);
    CHECK(res.entry_output_function == 2u);
    CHECK(res.functions[0].digest != res.functions[1].digest);

    CHECK(res.constant_aliases[0].output_index == 0u);
    CHECK(res.constant_aliases[0].merged == 0u);
    CHECK(res.constant_aliases[1].output_index == 0u);
    CHECK(res.constant_aliases[1].merged == 1u);
    CHECK(res.constant_aliases[2].output_index == 1u);
    CHECK(res.constant_aliases[2].merged == 0u);
    CHECK(res.constant_aliases[3].output_index == 1u);
    CHECK(res.constant_aliases[3].merged == 1u);
    CHECK(res.constants[0].input_index == 0u);
    CHECK(res.constants[0].alignment == 4u);
    CHECK(res.constants[0].alias_count == 2u);
    CHECK(res.constants[1].input_index == 2u);
    CHECK(res.constants[1].alias_count == 2u);

    /* Relocations remap through both ICF classes and merged constants. */
    CHECK(res.functions[0].reloc_count == 1u);
    CHECK(res.functions[0].relocs[0].offset == 2u);
    CHECK(res.functions[0].relocs[0].kind == SP_RELOC_ABS32);
    CHECK(res.functions[0].relocs[0].target_kind == SP_TARGET_CONSTANT);
    CHECK(res.functions[0].relocs[0].target_index == 0u);
    CHECK(res.functions[0].relocs[0].addend == 0);
    CHECK(res.functions[1].reloc_count == 1u);
    CHECK(res.functions[1].relocs[0].target_kind == SP_TARGET_CONSTANT);
    CHECK(res.functions[1].relocs[0].target_index == 1u);
    CHECK(res.functions[2].reloc_count == 4u);
    for (size_t ri = 0; ri < 4u; ri++) {
        CHECK(res.functions[2].relocs[ri].offset == ri * 8u);
        CHECK(res.functions[2].relocs[ri].target_kind == SP_TARGET_FUNCTION);
        CHECK(res.functions[2].relocs[ri].target_index < res.function_count);
    }

    /* Symbol alias table: f2/g2 point at the folded representative. */
    CHECK(res.symbols[1].output_index == res.function_aliases[1].output_index);
    CHECK(res.symbols[1].folded == 0u);
    CHECK(res.symbols[2].output_index == res.function_aliases[1].output_index);
    CHECK(res.symbols[2].folded == 1u);
    CHECK(res.symbols[3].output_index == res.function_aliases[3].output_index);
    CHECK(res.symbols[3].folded == 0u);
    CHECK(res.symbols[4].output_index == res.function_aliases[3].output_index);
    CHECK(res.symbols[4].folded == 1u);

    size_pass_result_free(&res);
}

/* ---------------------------------------------------------------------- */
/* Test 3: ICF of recursive/self-referential clones                       */
/* ---------------------------------------------------------------------- */

static void test_icf_self_recursive(void)
{
    SpSection sections[1] = {
        { .name = ".text", .kind = SP_SECTION_CODE, .alignment = 1u,
          .flags = 0u },
    };
    SpReloc rel_rec1[1] = {
        { .offset = 0u, .kind = SP_RELOC_ABS64,
          .target_kind = SP_TARGET_FUNCTION, .target_index = 1u,
          .addend = 0 },
    };
    SpReloc rel_rec2[1] = {
        { .offset = 0u, .kind = SP_RELOC_ABS64,
          .target_kind = SP_TARGET_FUNCTION, .target_index = 2u,
          .addend = 0 },
    };
    SpFunction functions[3] = {
        { .name = "_start", .section = 0u, .code = k_start4,
          .code_len = sizeof k_start4, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
        { .name = "rec1", .section = 0u, .code = k_rec8,
          .code_len = sizeof k_rec8, .alignment = 1u,
          .relocs = rel_rec1, .reloc_count = 1u },
        { .name = "rec2", .section = 0u, .code = k_rec8,
          .code_len = sizeof k_rec8, .alignment = 1u,
          .relocs = rel_rec2, .reloc_count = 1u },
    };
    SpSymbol symbols[2] = {
        { .name = "rec1", .target_kind = SP_TARGET_FUNCTION,
          .target_index = 1u, .flags = SP_SYMBOL_F_ROOT },
        { .name = "rec2", .target_kind = SP_TARGET_FUNCTION,
          .target_index = 2u, .flags = SP_SYMBOL_F_ROOT },
    };
    SpInput input = {
        .sections = sections,
        .section_count = 1u,
        .functions = functions,
        .function_count = 3u,
        .constants = NULL,
        .constant_count = 0u,
        .symbols = symbols,
        .symbol_count = 2u,
        .entry_function = 0u,
    };

    SpResult res;
    int rc = size_pass_run(&input, &res);
    CHECK(rc == SP_OK);
    check_result(&input, &res);

    CHECK(res.function_count == 2u);
    CHECK(res.constant_count == 0u);
    CHECK(res.section_count == 1u);
    CHECK(res.report.folded_function_count == 1u);
    CHECK(res.report.icf_saved_bytes == 8u);
    CHECK(res.report.dead_bytes == 0u);
    CHECK(res.report.input_item_bytes == 20u);
    CHECK(res.report.output_payload_bytes == 12u);
    CHECK(res.report.layout_padding_bytes == 0u);
    CHECK(res.image_size == 12u);
    CHECK(res.image_size < res.report.input_item_bytes);

    CHECK(res.function_aliases[1].output_index ==
          res.function_aliases[2].output_index);
    CHECK(res.function_aliases[1].folded == 0u);
    CHECK(res.function_aliases[2].folded == 1u);
    CHECK(res.functions[0].input_index == 0u);
    CHECK(res.functions[1].input_index == 1u);
    CHECK(res.functions[1].reloc_count == 1u);
    CHECK(res.functions[1].relocs[0].target_kind == SP_TARGET_FUNCTION);
    CHECK(res.functions[1].relocs[0].target_index == 1u); /* folded self */
    CHECK(res.entry_output_function == 0u);
    CHECK(res.symbols[0].output_index == 1u && res.symbols[0].folded == 0u);
    CHECK(res.symbols[1].output_index == 1u && res.symbols[1].folded == 1u);

    size_pass_result_free(&res);
}

/* ---------------------------------------------------------------------- */
/* Test 4: string/blob merging, permission classes, cross-section dedup   */
/* ---------------------------------------------------------------------- */

static void test_constant_merging_and_permissions(void)
{
    SpSection sections[4] = {
        { .name = ".text", .kind = SP_SECTION_CODE, .alignment = 1u,
          .flags = 0u },
        { .name = ".rodata.a", .kind = SP_SECTION_RODATA, .alignment = 1u,
          .flags = 0u },
        { .name = ".rodata.b", .kind = SP_SECTION_RODATA, .alignment = 1u,
          .flags = 0u },
        { .name = ".data", .kind = SP_SECTION_DATA, .alignment = 1u,
          .flags = 0u },
    };
    SpReloc start_relocs[4] = {
        { .offset = 0u, .kind = SP_RELOC_ABS64,
          .target_kind = SP_TARGET_CONSTANT, .target_index = 0u,
          .addend = 0 },
        { .offset = 8u, .kind = SP_RELOC_ABS64,
          .target_kind = SP_TARGET_CONSTANT, .target_index = 1u,
          .addend = 0 },
        { .offset = 16u, .kind = SP_RELOC_ABS64,
          .target_kind = SP_TARGET_CONSTANT, .target_index = 2u,
          .addend = 0 },
        { .offset = 24u, .kind = SP_RELOC_ABS64,
          .target_kind = SP_TARGET_CONSTANT, .target_index = 5u,
          .addend = 0 },
    };
    SpFunction functions[1] = {
        { .name = "_start", .section = 0u, .code = k_start32,
          .code_len = sizeof k_start32, .alignment = 1u,
          .relocs = start_relocs, .reloc_count = 4u },
    };
    SpConstant constants[6] = {
        { .name = "a", .section = 1u, .kind = SP_CONST_STRING,
          .data = k_dup, .len = sizeof k_dup - 1u, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
        { .name = "b", .section = 2u, .kind = SP_CONST_STRING,
          .data = k_dup, .len = sizeof k_dup - 1u, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
        { .name = "blob_data_a", .section = 3u, .kind = SP_CONST_BLOB,
          .data = k_blob4, .len = sizeof k_blob4, .alignment = 4u,
          .relocs = NULL, .reloc_count = 0u },
        { .name = "blob_data_b", .section = 3u, .kind = SP_CONST_BLOB,
          .data = k_blob4, .len = sizeof k_blob4, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
        { .name = "keep", .section = 2u, .kind = SP_CONST_STRING,
          .data = k_keep, .len = sizeof k_keep - 1u, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
        { .name = "blob_ro", .section = 1u, .kind = SP_CONST_BLOB,
          .data = k_blob4, .len = sizeof k_blob4, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
    };
    SpSymbol symbols[2] = {
        { .name = "blob_b", .target_kind = SP_TARGET_CONSTANT,
          .target_index = 3u, .flags = SP_SYMBOL_F_ROOT },
        { .name = "keep", .target_kind = SP_TARGET_CONSTANT,
          .target_index = 4u, .flags = SP_SYMBOL_F_ROOT },
    };
    SpInput input = {
        .sections = sections,
        .section_count = 4u,
        .functions = functions,
        .function_count = 1u,
        .constants = constants,
        .constant_count = 6u,
        .symbols = symbols,
        .symbol_count = 2u,
        .entry_function = 0u,
    };

    SpResult res;
    int rc = size_pass_run(&input, &res);
    CHECK(rc == SP_OK);
    check_result(&input, &res);

    CHECK(res.function_count == 1u);
    CHECK(res.constant_count == 4u);
    CHECK(res.section_count == 4u);
    CHECK(strcmp(res.sections[1].name, ".rodata.a") == 0);
    CHECK(strcmp(res.sections[2].name, ".rodata.b") == 0);
    CHECK(strcmp(res.sections[3].name, ".data") == 0);

    /* c0/c1 merge (dup string across sections); c2/c3 merge (writable
     * blobs); c5 is a read-only blob with the same bytes and MUST stay
     * distinct from the writable class due to the section permission class. */
    CHECK(res.constant_aliases[0].output_index == 0u);
    CHECK(res.constant_aliases[1].output_index == 0u);
    CHECK(res.constant_aliases[1].merged == 1u);
    CHECK(res.constant_aliases[2].output_index == 3u);
    CHECK(res.constant_aliases[3].output_index == 3u);
    CHECK(res.constant_aliases[3].merged == 1u);
    CHECK(res.constant_aliases[4].output_index == 2u);
    CHECK(res.constant_aliases[5].output_index == 1u);
    CHECK(res.constant_aliases[5].merged == 0u);
    CHECK(res.constant_aliases[5].output_index !=
          res.constant_aliases[2].output_index);

    CHECK(res.constants[0].input_index == 0u);
    CHECK(res.constants[0].alias_count == 2u);
    CHECK(res.constants[1].input_index == 5u);
    CHECK(res.constants[1].alias_count == 1u);
    CHECK(res.constants[2].input_index == 4u);
    CHECK(res.constants[3].input_index == 2u);
    CHECK(res.constants[3].alias_count == 2u);
    CHECK(res.constants[3].alignment == 4u);
    /* .data section alignment is raised to 4 for c2; section offset pads
     * 43 -> 44 and c2 sits at section offset 0. */
    CHECK(res.sections[3].offset == 44u);
    CHECK(res.constants[3].offset == 0u);
    CHECK(res.constants[3].image_offset == 44u);

    CHECK(res.report.dead_bytes == 0u);
    CHECK(res.report.merged_saved_bytes == 7u);
    CHECK(res.report.icf_saved_bytes == 0u);
    CHECK(res.report.output_payload_bytes == 47u);
    CHECK(res.report.layout_padding_bytes == 1u);
    CHECK(res.report.input_item_bytes == 54u);
    CHECK(res.image_size == 48u);
    CHECK(res.image_size < res.report.input_item_bytes);

    size_pass_result_free(&res);
}

/* Test 4a: read-only data item alignment and compact padding accounting  */
/* ---------------------------------------------------------------------- */

static void test_rodata_alignment_layout(void)
{
    static const uint8_t k_desc16[16] = {0};
    SpSection sections[2] = {
        { .name = ".text", .kind = SP_SECTION_CODE, .alignment = 1u,
          .flags = 0u },
        { .name = ".rodata", .kind = SP_SECTION_RODATA, .alignment = 1u,
          .flags = 0u },
    };
    SpReloc start_relocs[2] = {
        { .offset = 0u, .kind = SP_RELOC_ABS64,
          .target_kind = SP_TARGET_CONSTANT, .target_index = 0u,
          .addend = 0 },
        { .offset = 8u, .kind = SP_RELOC_ABS64,
          .target_kind = SP_TARGET_CONSTANT, .target_index = 1u,
          .addend = 0 },
    };
    SpFunction functions[1] = {
        { .name = "_start", .section = 0u, .code = k_start16,
          .code_len = sizeof k_start16, .alignment = 1u,
          .relocs = start_relocs, .reloc_count = 2u },
    };
    SpConstant constants[2] = {
        { .name = "str", .section = 1u, .kind = SP_CONST_STRING,
          .data = k_dup, .len = sizeof k_dup - 1u, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
        { .name = "desc", .section = 1u, .kind = SP_CONST_BLOB,
          .data = k_desc16, .len = sizeof k_desc16, .alignment = 8u,
          .relocs = NULL, .reloc_count = 0u },
    };
    SpInput input = {
        .sections = sections,
        .section_count = 2u,
        .functions = functions,
        .function_count = 1u,
        .constants = constants,
        .constant_count = 2u,
        .symbols = NULL,
        .symbol_count = 0u,
        .entry_function = 0u,
    };

    SpResult res;
    int rc = size_pass_run(&input, &res);
    CHECK(rc == SP_OK);
    check_result(&input, &res);

    CHECK(res.section_count == 2u);
    CHECK(res.sections[0].alignment == 1u);
    CHECK(res.sections[1].alignment == 8u);
    CHECK(res.sections[1].offset == 16u);
    CHECK(res.sections[1].size == 24u);
    CHECK(res.sections[1].payload_bytes == 19u);
    CHECK(res.sections[1].padding_bytes == 5u);
    CHECK(res.constants[0].input_index == 0u);
    CHECK(res.constants[0].offset == 0u);
    CHECK(res.constants[1].input_index == 1u);
    CHECK(res.constants[1].offset == 8u);
    CHECK(res.constants[1].image_offset == 24u);
    CHECK(res.constants[1].image_offset % 8u == 0u);
    CHECK(res.report.output_payload_bytes == 35u);
    CHECK(res.report.layout_padding_bytes == 5u);
    CHECK(res.image_size == 40u);

    size_pass_result_free(&res);
}

/* ---------------------------------------------------------------------- */
/* Test 4b: relocations inside constants, retained empty section          */
/* ---------------------------------------------------------------------- */

static void test_constant_relocations_and_retained_section(void)
{
    SpSection sections[4] = {
        { .name = ".text", .kind = SP_SECTION_CODE, .alignment = 1u,
          .flags = 0u },
        { .name = ".rodata", .kind = SP_SECTION_RODATA, .alignment = 1u,
          .flags = 0u },
        { .name = ".data", .kind = SP_SECTION_DATA, .alignment = 1u,
          .flags = 0u },
        { .name = ".rodata.keep", .kind = SP_SECTION_RODATA,
          .alignment = 1u, .flags = SP_SECTION_F_RETAIN },
    };
    SpReloc table_reloc[1] = {
        { .offset = 0u, .kind = SP_RELOC_ABS64,
          .target_kind = SP_TARGET_CONSTANT, .target_index = 1u,
          .addend = 0 },
    };
    SpFunction functions[1] = {
        { .name = "main", .section = 0u, .code = k_start4,
          .code_len = sizeof k_start4, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
    };
    SpConstant constants[2] = {
        { .name = "table", .section = 2u, .kind = SP_CONST_BLOB,
          .data = k_ptr8, .len = sizeof k_ptr8, .alignment = 4u,
          .relocs = table_reloc, .reloc_count = 1u },
        { .name = "msg", .section = 1u, .kind = SP_CONST_STRING,
          .data = k_dup, .len = sizeof k_dup - 1u, .alignment = 1u,
          .relocs = NULL, .reloc_count = 0u },
    };
    SpSymbol symbols[1] = {
        { .name = "table", .target_kind = SP_TARGET_CONSTANT,
          .target_index = 0u, .flags = SP_SYMBOL_F_ROOT },
    };
    SpInput input = {
        .sections = sections,
        .section_count = 4u,
        .functions = functions,
        .function_count = 1u,
        .constants = constants,
        .constant_count = 2u,
        .symbols = symbols,
        .symbol_count = 1u,
        .entry_function = 0u,
    };

    SpResult res;
    int rc = size_pass_run(&input, &res);
    CHECK(rc == SP_OK);
    check_result(&input, &res);

    CHECK(res.function_count == 1u);
    CHECK(res.constant_count == 2u);
    CHECK(res.section_count == 4u);
    CHECK(res.report.dead_section_count == 0u);
    CHECK(res.report.dead_bytes == 0u);
    CHECK(res.report.folded_function_count == 0u);
    CHECK(res.report.merged_constant_count == 0u);
    CHECK(strcmp(res.sections[0].name, ".text") == 0);
    CHECK(strcmp(res.sections[1].name, ".rodata") == 0);
    CHECK(strcmp(res.sections[2].name, ".rodata.keep") == 0);
    CHECK(strcmp(res.sections[3].name, ".data") == 0);
    CHECK(res.sections[2].size == 0u);
    CHECK(res.sections[2].payload_bytes == 0u);
    CHECK(res.sections[2].alignment == 1u);

    /* Constants are emitted in section order: msg (rodata), then table. */
    CHECK(res.constants[0].input_index == 1u);
    CHECK(res.constants[1].input_index == 0u);
    CHECK(res.constant_aliases[0].output_index == 1u);
    CHECK(res.constant_aliases[1].output_index == 0u);
    CHECK(res.constants[1].reloc_count == 1u);
    CHECK(res.constants[1].relocs[0].offset == 0u);
    CHECK(res.constants[1].relocs[0].kind == SP_RELOC_ABS64);
    CHECK(res.constants[1].relocs[0].target_kind == SP_TARGET_CONSTANT);
    CHECK(res.constants[1].relocs[0].target_index == 0u);
    CHECK(res.constants[1].offset == 0u);
    CHECK(res.constants[1].image_offset == 8u);
    CHECK(res.sections[3].offset == 8u);
    CHECK(res.report.input_item_bytes == 15u);
    CHECK(res.report.output_payload_bytes == 15u);
    CHECK(res.report.layout_padding_bytes == 1u);
    CHECK(res.image_size == 16u);
    CHECK(res.report.gross_saved_bytes == 0u);

    size_pass_result_free(&res);
}

/* ---------------------------------------------------------------------- */
/* Test 5: determinism across repeated runs and input reloc ordering      */
/* ---------------------------------------------------------------------- */

static void test_determinism(void)
{
    IcfFixture fx_a;
    icf_fixture_init(&fx_a);
    SpResult res_a;
    int rc_a = size_pass_run(&fx_a.input, &res_a);
    CHECK(rc_a == SP_OK);
    check_result(&fx_a.input, &res_a);

    IcfFixture fx_b;
    icf_fixture_init(&fx_b);
    /* Reverse relocation order in the input: normalization must make the
     * result independent of input relocation ordering. */
    SpReloc tmp = fx_b.start_relocs[0];
    fx_b.start_relocs[0] = fx_b.start_relocs[3];
    fx_b.start_relocs[3] = tmp;
    tmp = fx_b.start_relocs[1];
    fx_b.start_relocs[1] = fx_b.start_relocs[2];
    fx_b.start_relocs[2] = tmp;
    SpResult res_b;
    int rc_b = size_pass_run(&fx_b.input, &res_b);
    CHECK(rc_b == SP_OK);
    check_result(&fx_b.input, &res_b);

    CHECK(results_equal(&res_a, &res_b));

    /* Same input a second time must produce an identical result too. */
    SpResult res_c;
    int rc_c = size_pass_run(&fx_a.input, &res_c);
    CHECK(rc_c == SP_OK);
    check_result(&fx_a.input, &res_c);
    CHECK(results_equal(&res_a, &res_c));

    size_pass_result_free(&res_a);
    size_pass_result_free(&res_b);
    size_pass_result_free(&res_c);
}

/* ---------------------------------------------------------------------- */
/* Test 6: validation errors fail closed                                  */
/* ---------------------------------------------------------------------- */

static void test_empty_and_zero_live_results(void)
{
    SpResult res;

    /* Completely empty input: no sections, no items, no entry. */
    SpInput empty;
    memset(&empty, 0, sizeof empty);
    empty.entry_function = SP_NO_INDEX;
    CHECK(size_pass_run(&empty, &res) == SP_OK);
    check_result(&empty, &res);
    CHECK(res.section_count == 0u && res.sections == NULL);
    CHECK(res.function_count == 0u && res.functions == NULL);
    CHECK(res.constant_count == 0u && res.constants == NULL);
    CHECK(res.function_alias_count == 0u && res.function_aliases == NULL);
    CHECK(res.constant_alias_count == 0u && res.constant_aliases == NULL);
    CHECK(res.symbol_count == 0u && res.symbols == NULL);
    CHECK(res.image_size == 0u && res.image_alignment == 1u);
    CHECK(res.entry_output_function == SP_NO_INDEX);
    CHECK(res.report.input_section_count == 0u);
    CHECK(res.report.output_section_count == 0u);
    CHECK(res.report.dead_section_count == 0u);
    CHECK(res.report.output_image_bytes == 0u);
    size_pass_result_free(&res);

    /* A section plus an unreachable function: everything GCs out, leaving
     * zero output sections/items. This must succeed (not NOMEM or a NULL
     * sec_offsets dereference) with empty output tables. */
    SpSection code_sec = {
        .name = ".text", .kind = SP_SECTION_CODE,
        .alignment = 16u, .flags = 0u,
    };
    static const uint8_t dead_code[4] = { 0xc3, 0x90, 0x90, 0x90 };
    SpFunction dead_fn = {
        .name = "dead_fn", .section = 0u, .code = dead_code,
        .code_len = sizeof dead_code, .alignment = 1u,
        .relocs = NULL, .reloc_count = 0u,
    };
    SpInput dead_only = {
        .sections = &code_sec, .section_count = 1u,
        .functions = &dead_fn, .function_count = 1u,
        .entry_function = SP_NO_INDEX,
    };
    CHECK(size_pass_run(&dead_only, &res) == SP_OK);
    check_result(&dead_only, &res);
    CHECK(res.section_count == 0u && res.sections == NULL);
    CHECK(res.function_count == 0u && res.functions == NULL);
    CHECK(res.function_alias_count == 1u);
    CHECK(res.function_aliases != NULL);
    if (res.function_aliases != NULL) {
        CHECK(res.function_aliases[0].alive == 0u);
        CHECK(res.function_aliases[0].output_index == SP_NO_INDEX);
        CHECK(res.function_aliases[0].representative_input == SP_NO_INDEX);
    }
    CHECK(res.image_size == 0u);
    CHECK(res.report.output_section_count == 0u);
    CHECK(res.report.dead_section_count == 1u);
    CHECK(res.report.live_function_count == 0u);
    CHECK(res.report.dead_function_count == 1u);
    CHECK(res.report.dead_bytes == sizeof dead_code);
    CHECK(res.report.gross_saved_bytes == sizeof dead_code);
    size_pass_result_free(&res);

    /* Sections only, none retained: all sections are dead with zero items. */
    SpInput sections_only = {
        .sections = &code_sec, .section_count = 1u,
        .entry_function = SP_NO_INDEX,
    };
    CHECK(size_pass_run(&sections_only, &res) == SP_OK);
    check_result(&sections_only, &res);
    CHECK(res.section_count == 0u && res.sections == NULL);
    CHECK(res.report.dead_section_count == 1u);
    CHECK(res.report.output_image_bytes == 0u);
    size_pass_result_free(&res);

    /* Retained section with no items survives as an empty zero-size section
     * (allocation of sec_* tables must work and image_size stays 0). */
    SpSection kept_sec = code_sec;
    kept_sec.flags = SP_SECTION_F_RETAIN;
    kept_sec.alignment = 16u;
    SpInput retained_only = {
        .sections = &kept_sec, .section_count = 1u,
        .entry_function = SP_NO_INDEX,
    };
    CHECK(size_pass_run(&retained_only, &res) == SP_OK);
    check_result(&retained_only, &res);
    CHECK(res.section_count == 1u && res.sections != NULL);
    if (res.sections != NULL) {
        CHECK(res.sections[0].input_index == 0u);
        CHECK(res.sections[0].size == 0u);
        CHECK(res.sections[0].offset == 0u);
        CHECK(res.sections[0].payload_bytes == 0u);
        CHECK(res.sections[0].padding_bytes == 0u);
        CHECK(res.sections[0].function_count == 0u);
        CHECK(res.sections[0].constant_count == 0u);
        CHECK(res.sections[0].alignment == 16u);
    }
    CHECK(res.function_count == 0u && res.functions == NULL);
    CHECK(res.constant_count == 0u && res.constants == NULL);
    CHECK(res.image_size == 0u);
    CHECK(res.image_alignment == 16u);
    CHECK(res.report.output_section_count == 1u);
    CHECK(res.report.dead_section_count == 0u);
    CHECK(res.report.output_image_bytes == 0u);
    size_pass_result_free(&res);

    /* Retained empty section plus a dead function in a different,
     * non-retained section: one empty output section survives while the
     * function is dead, leaving zero live items and one dead alias. */
    SpSection two_secs[2];
    two_secs[0] = kept_sec;
    two_secs[1] = code_sec;
    SpFunction dead_fn2 = dead_fn;
    dead_fn2.section = 1u;
    SpInput retained_dead = {
        .sections = two_secs, .section_count = 2u,
        .functions = &dead_fn2, .function_count = 1u,
        .entry_function = SP_NO_INDEX,
    };
    CHECK(size_pass_run(&retained_dead, &res) == SP_OK);
    check_result(&retained_dead, &res);
    CHECK(res.section_count == 1u && res.sections != NULL);
    if (res.sections != NULL) {
        CHECK(res.sections[0].input_index == 0u);
        CHECK(res.sections[0].size == 0u);
        CHECK(res.sections[0].function_count == 0u);
    }
    CHECK(res.function_count == 0u && res.functions == NULL);
    CHECK(res.function_alias_count == 1u &&
          res.function_aliases != NULL &&
          res.function_aliases[0].alive == 0u);
    CHECK(res.image_size == 0u);
    CHECK(res.report.dead_function_count == 1u);
    CHECK(res.report.dead_section_count == 1u);
    size_pass_result_free(&res);

    /* Zero-entry result is still deterministic across repeated runs. */
    SpResult res2;
    CHECK(size_pass_run(&retained_only, &res) == SP_OK);
    CHECK(size_pass_run(&retained_only, &res2) == SP_OK);
    CHECK(results_equal(&res, &res2));
    size_pass_result_free(&res);
    size_pass_result_free(&res2);
}

static void test_validation_errors(void)
{
    SpSection sections_ok[2] = {
        { .name = ".text", .kind = SP_SECTION_CODE, .alignment = 1u,
          .flags = 0u },
        { .name = ".rodata", .kind = SP_SECTION_RODATA, .alignment = 1u,
          .flags = 0u },
    };
    SpFunction fn_ok = {
        .name = "main", .section = 0u, .code = k_start4,
        .code_len = sizeof k_start4, .alignment = 1u,
        .relocs = NULL, .reloc_count = 0u,
    };
    SpInput input = {
        .sections = sections_ok,
        .section_count = 2u,
        .functions = &fn_ok,
        .function_count = 1u,
        .constants = NULL,
        .constant_count = 0u,
        .symbols = NULL,
        .symbol_count = 0u,
        .entry_function = 0u,
    };

    SpResult res;
    CHECK(size_pass_run(NULL, &res) == SP_ERR_INVALID);
    CHECK(res.function_count == 0u);
    size_pass_result_free(&res);

    CHECK(size_pass_run(&input, NULL) == SP_ERR_INVALID);

    /* Out-of-range relocation. */
    SpReloc bad_range[1] = {
        { .offset = 2u, .kind = SP_RELOC_ABS64,
          .target_kind = SP_TARGET_FUNCTION, .target_index = 0u,
          .addend = 0 },
    };
    SpFunction fn_range = fn_ok;
    fn_range.relocs = bad_range;
    fn_range.reloc_count = 1u;
    SpInput in_range = input;
    in_range.functions = &fn_range;
    CHECK(size_pass_run(&in_range, &res) == SP_ERR_RANGE);
    CHECK(res.function_count == 0u && res.sections == NULL);
    size_pass_result_free(&res);

    /* Overlapping relocations. */
    SpReloc overlap[2] = {
        { .offset = 0u, .kind = SP_RELOC_ABS64,
          .target_kind = SP_TARGET_FUNCTION, .target_index = 0u,
          .addend = 0 },
        { .offset = 4u, .kind = SP_RELOC_ABS64,
          .target_kind = SP_TARGET_FUNCTION, .target_index = 0u,
          .addend = 0 },
    };
    SpFunction fn_overlap = fn_ok;
    fn_overlap.code = k_start16;
    fn_overlap.code_len = sizeof k_start16;
    fn_overlap.relocs = overlap;
    fn_overlap.reloc_count = 2u;
    SpInput in_overlap = input;
    in_overlap.functions = &fn_overlap;
    CHECK(size_pass_run(&in_overlap, &res) == SP_ERR_OVERLAP);
    CHECK(res.function_count == 0u);
    size_pass_result_free(&res);

    /* Invalid alignment. */
    SpSection sections_bad = sections_ok[0];
    sections_bad.alignment = 3u;
    SpInput in_bad_align = input;
    in_bad_align.sections = &sections_bad;
    in_bad_align.section_count = 1u;
    CHECK(size_pass_run(&in_bad_align, &res) == SP_ERR_INVALID);
    CHECK(res.function_count == 0u);
    size_pass_result_free(&res);

    /* Function in a non-code section. */
    SpFunction fn_bad_sec = fn_ok;
    fn_bad_sec.section = 1u;
    SpInput in_bad_sec = input;
    in_bad_sec.functions = &fn_bad_sec;
    CHECK(size_pass_run(&in_bad_sec, &res) == SP_ERR_INVALID);
    size_pass_result_free(&res);

    /* Unknown symbol root bit / bad target. */
    SpSymbol bad_sym = {
        .name = "bad", .target_kind = SP_TARGET_FUNCTION,
        .target_index = 1u, .flags = SP_SYMBOL_F_ROOT,
    };
    SpInput in_bad_sym = input;
    in_bad_sym.symbols = &bad_sym;
    in_bad_sym.symbol_count = 1u;
    CHECK(size_pass_run(&in_bad_sym, &res) == SP_ERR_RANGE);
    size_pass_result_free(&res);

    /* NULL name rejected. */
    SpSection null_name = sections_ok[0];
    null_name.name = NULL;
    SpInput in_null_name = input;
    in_null_name.sections = &null_name;
    in_null_name.section_count = 1u;
    CHECK(size_pass_run(&in_null_name, &res) == SP_ERR_INVALID);
    size_pass_result_free(&res);
}

int main(void)
{
    test_dead_strip_and_size_reduction();
    test_icf_with_relocations();
    test_icf_self_recursive();
    test_constant_merging_and_permissions();
    test_rodata_alignment_layout();
    test_constant_relocations_and_retained_section();
    test_determinism();
    test_empty_and_zero_live_results();
    test_validation_errors();

    if (g_failures != 0) {
        fprintf(stderr, "size_pass tests: %d/%d checks failed\n", g_failures,
                g_checks);
        return 1;
    }
    printf("size_pass tests: %d checks passed\n", g_checks);
    return 0;
}
