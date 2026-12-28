/* Regression tests for core review fixes. Compiled into the unit-test binary;
 * a constructor runs them without modifying the existing test entry points. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codegen/emit_c.h"
#include "common/diag.h"
#include "driver/frontend.h"
#include "ir/analyze.h"
#include "ir/bytecode.h"
#include "ir/lower.h"
#include "ir/optimize.h"

static int fix_failures = 0;
static int fix_checks = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        fix_checks++;                                                        \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            fix_failures++;                                                  \
        }                                                                    \
    } while (0)

static uint64_t bits(int64_t v) {
    uint64_t u;
    memcpy(&u, &v, sizeof(u));
    return u;
}

static void set_ins(BcInstr *ins, BcOp op, uint32_t operand, uint64_t imm) {
    memset(ins, 0, sizeof(*ins));
    ins->op = (uint8_t)op;
    ins->operand = operand;
    ins->imm = imm;
}

static void init_builtin_types(BcModule *m) {
    uint32_t i;
    m->ntypes = LORE_BUILTIN_TYPE_COUNT;
    m->types = (BcTypeDef *)calloc(LORE_BUILTIN_TYPE_COUNT,
                                   sizeof(BcTypeDef));
    CHECK(m->types != NULL);
    for (i = 0; i < LORE_BUILTIN_TYPE_COUNT; i++) {
        m->types[i].kind = i;
    }
}

static BcModule make_empty_library_module(void) {
    BcModule m;
    bc_module_init(&m);
    init_builtin_types(&m);
    m.main_index = UINT32_MAX;
    return m;
}

static BcModule make_minimal_main_module(void) {
    BcModule m;
    BcFunction *fn;
    bc_module_init(&m);
    init_builtin_types(&m);
    m.main_index = 0;
    m.nfuncs = 1;
    m.funcs = (BcFunction *)calloc(1, sizeof(BcFunction));
    CHECK(m.funcs != NULL);
    fn = &m.funcs[0];
    fn->name = (uint8_t *)malloc(5);
    CHECK(fn->name != NULL);
    memcpy(fn->name, "main", 4);
    fn->name[4] = '\0';
    fn->name_len = 4;
    fn->ret_type = TID_I32;
    fn->code_len = 2;
    fn->code = (BcInstr *)calloc(2, sizeof(BcInstr));
    CHECK(fn->code != NULL);
    set_ins(&fn->code[0], BC_PUSH_I32, 0, bits(0));
    set_ins(&fn->code[1], BC_RETURN_VALUE, 0, 0);
    return m;
}

static BcModule *compile_text_module(const char *text, const char *name) {
    LoreCompile c;
    Diag diag;
    int err_no = 0;
    const char *err = NULL;
    BcModule *mod = NULL;
    lore_compile_init(&c);
    diag_clear(&diag);
    if (lore_compile_load_text(name, (const uint8_t *)text, strlen(text),
                               &c, &diag, &err_no, true) != 0) {
        lore_compile_destroy(&c);
        return NULL;
    }
    if (lore_compile_check(&c, &diag) != 0) {
        lore_compile_destroy(&c);
        return NULL;
    }
    if (!ir_lower_program(c.prog, c.vsrc != NULL ? c.vsrc : &c.src, &mod,
                          &err)) {
        lore_compile_destroy(&c);
        return NULL;
    }
    lore_compile_destroy(&c);
    return mod;
}

static DiagCode check_text_diag(const char *text, const char *name) {
    LoreCompile c;
    Diag diag;
    int err_no = 0;
    DiagCode code;
    lore_compile_init(&c);
    diag_clear(&diag);
    if (lore_compile_load_text(name, (const uint8_t *)text, strlen(text),
                               &c, &diag, &err_no, true) != 0) {
        code = diag.code;
        lore_compile_destroy(&c);
        return code;
    }
    code = lore_compile_check(&c, &diag) == 0 ? DIAG_NONE : diag.code;
    lore_compile_destroy(&c);
    return code;
}

static void destroy_text_module(BcModule *mod) {
    if (mod != NULL) {
        bc_module_destroy(mod);
        free(mod);
    }
}

static void test_bytecode_version_ten(void) {
    BcModule m = make_minimal_main_module();
    BcBuffer buf;
    BcModule decoded;
    const char *err = NULL;
    uint8_t *bad;
    CHECK(BC_VERSION == 10u);
    CHECK(bc_verify(&m, &err));
    CHECK(bc_encode(&m, &buf, &err));
    CHECK(buf.len >= BC_HEADER_SIZE);
    CHECK(buf.data[4] == 10u && buf.data[5] == 0u && buf.data[6] == 0u &&
          buf.data[7] == 0u);
    CHECK(bc_decode(buf.data, buf.len, &decoded, &err));
    bc_module_destroy(&decoded);
    bad = (uint8_t *)malloc(buf.len);
    CHECK(bad != NULL);
    if (bad != NULL) {
        memcpy(bad, buf.data, buf.len);
        bad[4] = 9u;
        err = NULL;
        CHECK(!bc_decode(bad, buf.len, &decoded, &err));
        CHECK(err != NULL && strstr(err, "version") != NULL);
        free(bad);
    }
    bc_buffer_free(&buf);
    bc_module_destroy(&m);
}

static void test_empty_library_module_validation(void) {
    const char *err = NULL;
    BcModule m = make_empty_library_module();
    CHECK(bc_verify_library(&m, &err));
    err = NULL;
    CHECK(!bc_verify(&m, &err));
    CHECK(err != NULL && strcmp(err, "module has no functions") == 0);
    bc_module_destroy(&m);

    /* Invalid strings, types, and globals must be rejected even with no
     * functions. */
    m = make_empty_library_module();
    m.nstrings = 1;
    m.strings = (BcString *)calloc(1, sizeof(BcString));
    CHECK(m.strings != NULL);
    m.strings[0].len = BC_MAX_STRING_LEN + 1u;
    m.strings[0].data = NULL;
    err = NULL;
    CHECK(!bc_verify_library(&m, &err));
    CHECK(err != NULL && strstr(err, "string") != NULL);
    bc_module_destroy(&m);

    m = make_empty_library_module();
    m.ntypes = LORE_BUILTIN_TYPE_COUNT + 1u;
    m.types = (BcTypeDef *)realloc(
        m.types, (size_t)m.ntypes * sizeof(BcTypeDef));
    CHECK(m.types != NULL);
    memset(&m.types[LORE_BUILTIN_TYPE_COUNT], 0, sizeof(BcTypeDef));
    m.types[LORE_BUILTIN_TYPE_COUNT].kind = 999u;
    err = NULL;
    CHECK(!bc_verify_library(&m, &err));
    CHECK(err != NULL && strstr(err, "type") != NULL);
    bc_module_destroy(&m);

    m = make_empty_library_module();
    m.nglobals = 1;
    m.globals = (BcGlobal *)calloc(1, sizeof(BcGlobal));
    CHECK(m.globals != NULL);
    m.globals[0].type = TID_VOID;
    err = NULL;
    CHECK(!bc_verify_library(&m, &err));
    CHECK(err != NULL && strstr(err, "global") != NULL);
    bc_module_destroy(&m);
}

static void test_proof_cache_module_fingerprint(void) {
    BcModule m = make_minimal_main_module();
    BcFunction *fn = &m.funcs[0];
    const char *err = NULL;
    uint8_t *flags = NULL;
    uint64_t old_module_fp;
    uint64_t fp;

    free(fn->code);
    fn->code_len = 4;
    fn->code = (BcInstr *)calloc(4, sizeof(BcInstr));
    CHECK(fn->code != NULL);
    set_ins(&fn->code[0], BC_PUSH_I32, 0, bits(1));
    set_ins(&fn->code[1], BC_PUSH_I32, 0, bits(2));
    set_ins(&fn->code[2], BC_ADD_I32, BC_OPF_NOCHECK, 0);
    set_ins(&fn->code[3], BC_RETURN_VALUE, 0, 0);
    CHECK(bc_analyze_checks(&m, fn, &flags, &err));
    CHECK(flags != NULL && (flags[2] & BC_PROOF_OVERFLOW) != 0u);
    if (flags == NULL) {
        bc_module_destroy(&m);
        return;
    }
    fn->check_flags = flags;
    fn->check_flags_len = fn->code_len;
    fn->check_flags_hash = bc_function_fingerprint(fn);
    old_module_fp = bc_module_analysis_fingerprint(&m);
    fn->check_flags_module_hash = old_module_fp;
    CHECK(bc_verify(&m, &err));

    /* A cached flag set is trusted only while both fingerprints match. */
    memset(fn->check_flags, 0, fn->code_len);
    err = NULL;
    CHECK(!bc_verify(&m, &err));
    CHECK(err != NULL && strstr(err, "unproven check elision") != NULL);

    /* Changing the type table invalidates the cached flags via the module
     * fingerprint; verification re-runs the analysis instead of trusting the
     * stale zeroed flags. */
    m.ntypes = LORE_BUILTIN_TYPE_COUNT + 1u;
    m.types = (BcTypeDef *)realloc(
        m.types, (size_t)m.ntypes * sizeof(BcTypeDef));
    CHECK(m.types != NULL);
    memset(&m.types[LORE_BUILTIN_TYPE_COUNT], 0, sizeof(BcTypeDef));
    m.types[LORE_BUILTIN_TYPE_COUNT].kind = (uint32_t)TY_ARRAY;
    m.types[LORE_BUILTIN_TYPE_COUNT].base = TID_I32;
    m.types[LORE_BUILTIN_TYPE_COUNT].array_len = 2u;
    CHECK(bc_module_analysis_fingerprint(&m) != old_module_fp);
    err = NULL;
    CHECK(bc_verify(&m, &err));

    /* Fingerprints cover global and function-signature module inputs too. */
    fp = bc_module_analysis_fingerprint(&m);
    m.nglobals = 1;
    m.globals = (BcGlobal *)calloc(1, sizeof(BcGlobal));
    CHECK(m.globals != NULL);
    m.globals[0].type = TID_I32;
    CHECK(bc_module_analysis_fingerprint(&m) != fp);
    fp = bc_module_analysis_fingerprint(&m);
    fn->ret_type = TID_I64;
    CHECK(bc_module_analysis_fingerprint(&m) != fp);
    fn->ret_type = TID_I32;
    bc_module_destroy(&m);
}

static void test_optimizer_skips_8bit_helpers(void) {
    BcModule m = make_minimal_main_module();
    BcFunction *fn = &m.funcs[0];
    const char *err = NULL;
    OptStats stats;

    free(fn->code);
    fn->code_len = 6;
    fn->code = (BcInstr *)calloc(6, sizeof(BcInstr));
    CHECK(fn->code != NULL);
    set_ins(&fn->code[0], BC_PUSH_I8, 0, 1);
    set_ins(&fn->code[1], BC_POP, 0, 0);
    set_ins(&fn->code[2], BC_PUSH_I32, 0, bits(1));
    set_ins(&fn->code[3], BC_PUSH_I32, 0, bits(2));
    set_ins(&fn->code[4], BC_ADD_I32, 0, 0);
    set_ins(&fn->code[5], BC_RETURN_VALUE, 0, 0);
    CHECK(bc_verify(&m, &err));
    CHECK(optimize_module(&m, 2, true, &stats, &err));
    CHECK(stats.folded == 0u && stats.elided == 0u && stats.removed == 0u);
    CHECK(fn->code_len == 6u && fn->code[0].op == (uint8_t)BC_PUSH_I8);
    CHECK(bc_verify(&m, &err));
    bc_module_destroy(&m);
}

static void test_frame_tracking_call_graph(void) {
    const char *method_src =
        "void fail() { throw Error::Code(1); }\n"
        "void relay() { fail(); }\n"
        "struct S { i32 x; }\n"
        "impl S { void boom(Self s) { throw Error::Code(2); } }\n"
        "void via_method(S s) { s.boom(); }\n"
        "void plain(i64 x) { print_i64(x); print_nl(); }\n"
        "i32 main() { plain(0); return 0; }\n";
    const char *indirect_src =
        "i32 inc() { return 1; }\n"
        "i32 call_ptr(fn() -> i32 f) { return f(); }\n"
        "i32 main() { return call_ptr(inc); }\n";
    BcModule *m = compile_text_module(method_src, "unit_frames_method.lore");
    char *text = NULL;
    size_t n = 0;
    const char *err = NULL;
    EmitCOptions eo;
    memset(&eo, 0, sizeof(eo));
    CHECK(m != NULL);
    if (m != NULL) {
        CHECK(emit_c_module(m, &eo, &text, &n, &err));
        CHECK(text != NULL);
        if (text != NULL) {
            CHECK(strstr(text, "rt_frame_enter(\"main\"") == NULL);
            CHECK(strstr(text, "rt_frame_enter(\"plain\"") == NULL);
            CHECK(strstr(text, "rt_frame_enter(\"fail\"") != NULL);
            CHECK(strstr(text, "rt_frame_enter(\"relay\"") != NULL);
            CHECK(strstr(text, "rt_frame_enter(\"via_method\"") != NULL);
            free(text);
            text = NULL;
        }
        destroy_text_module(m);
    }
    m = compile_text_module(indirect_src, "unit_frames_indirect.lore");
    CHECK(m != NULL);
    if (m != NULL) {
        CHECK(emit_c_module(m, &eo, &text, &n, &err));
        CHECK(text != NULL);
        if (text != NULL) {
            CHECK(strstr(text, "rt_frame_enter(\"main\"") != NULL);
            CHECK(strstr(text, "rt_frame_enter(\"call_ptr\"") != NULL);
            free(text);
            text = NULL;
        }
        destroy_text_module(m);
    }
}

static char *make_deep_path_source(int depth) {
    size_t cap = (size_t)depth * 96u + 1024u;
    char *buf = (char *)malloc(cap);
    size_t len = 0;
    int i;
    if (buf == NULL) {
        return NULL;
    }
    len += (size_t)snprintf(buf + len, cap - len,
                            "struct Leaf { i32 x; }\n"
                            "struct L0 { Leaf a; Leaf b; }\n");
    for (i = 1; i <= depth; i++) {
        len += (size_t)snprintf(buf + len, cap - len,
                                "struct L%d { L%d f; }\n", i, i - 1);
    }
    len += (size_t)snprintf(buf + len, cap - len, "i32 deep(L%d s) {\n",
                            depth);
    len += (size_t)snprintf(buf + len, cap - len, "    Leaf x = s");
    for (i = 0; i < depth; i++) {
        len += (size_t)snprintf(buf + len, cap - len, ".f");
    }
    len += (size_t)snprintf(buf + len, cap - len, ".a;\n");
    len += (size_t)snprintf(buf + len, cap - len, "    Leaf y = s");
    for (i = 0; i < depth; i++) {
        len += (size_t)snprintf(buf + len, cap - len, ".f");
    }
    len += (size_t)snprintf(buf + len, cap - len, ".b;\n");
    len += (size_t)snprintf(buf + len, cap - len,
                            "    return x.x + y.x;\n}\n"
                            "i32 main() { return 0; }\n");
    return buf;
}

static void test_deep_move_paths(void) {
    char *src = make_deep_path_source(34);
    CHECK(src != NULL);
    if (src != NULL) {
        CHECK(check_text_diag(src, "unit_move_deep_ok.lore") == DIAG_NONE);
        free(src);
    }
    src = make_deep_path_source(64);
    CHECK(src != NULL);
    if (src != NULL) {
        CHECK(check_text_diag(src, "unit_move_deep_too_deep.lore") == E0407);
        free(src);
    }
}

static void run_core_fix_tests(void) __attribute__((constructor));

static void run_core_fix_tests(void) {
    test_bytecode_version_ten();
    test_empty_library_module_validation();
    test_proof_cache_module_fingerprint();
    test_optimizer_skips_8bit_helpers();
    test_frame_tracking_call_graph();
    test_deep_move_paths();
    if (fix_failures != 0) {
        fprintf(stderr, "%d core-fix unit check(s) failed\n", fix_failures);
        exit(1);
    }
    fprintf(stderr, "%d core-fix unit checks passed\n", fix_checks);
}
