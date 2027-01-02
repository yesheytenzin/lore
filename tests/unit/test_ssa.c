// expect-error: E0000  (internal_error: SSA/CFG/liveness fail closed with
// E0000 on malformed stack IR; internal-only, not triggerable by source)
#include "../../src/frontend/frontend.h"
#include "../../src/ir/ir.h"
#include "../../src/ir/ssa.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_failures = 0;

static void check(int cond, const char *what) {
  g_checks++;
  if (!cond) {
    g_failures++;
    fprintf(stderr, "FAIL: %s\n", what);
  }
}

static char *dup_str(const char *s) {
  size_t n = strlen(s) + 1u;
  char *p = (char *)malloc(n);
  if (p != NULL) {
    memcpy(p, s, n);
  }
  return p;
}

static int parse_check_lower(const char *src, LangIrModule **out_ir,
                             LangIrIssueList *issues) {
  const char *path = "<test>";
  size_t len = strlen(src);
  LangDiag diag;
  lang_diag_init(&diag);
  LangModule *mod = NULL;
  if (lang_parse_source(path, src, len, &mod, &diag) != 0) {
    fprintf(stderr, "parse failed: %s [%s]\n", diag.message, diag.code);
    return 1;
  }
  if (lang_ir_inject_builtins(mod) != 0) {
    fprintf(stderr, "inject builtins failed\n");
    lang_module_free(mod);
    return 1;
  }
  if (lang_check_module(mod, &diag) != 0) {
    fprintf(stderr, "check failed: %s [%s]\n", diag.message, diag.code);
    lang_module_free(mod);
    return 1;
  }
  int rc = lang_ir_lower_module(mod, src, len, out_ir, issues);
  lang_module_free(mod);
  return rc;
}

/* ---------------------------------------------------------------------- */
/* Deterministic SSA summary dump used for determinism checks             */
/* ---------------------------------------------------------------------- */

typedef struct Buf {
  char *data;
  size_t len;
  size_t cap;
} Buf;

static void buf_append(Buf *b, const char *s) {
  size_t n = strlen(s);
  if (b->len + n + 1u > b->cap) {
    size_t nc = b->cap == 0u ? 1024u : b->cap;
    while (nc < b->len + n + 1u) {
      nc *= 2u;
    }
    char *grown = (char *)realloc(b->data, nc);
    if (grown == NULL) {
      return;
    }
    b->data = grown;
    b->cap = nc;
  }
  memcpy(b->data + b->len, s, n);
  b->len += n;
  b->data[b->len] = '\0';
}

static void buf_printf(Buf *b, const char *fmt, ...) {
  char tmp[512];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  if (n > 0) {
    buf_append(b, tmp);
  }
}

static void summarize_instrs(const LangSsaFunction *fn,
                             const LangSsaLiveness *lv,
                             const LangSsaRegAlloc *ra, Buf *b) {
  buf_printf(b, "fn %zu ret %u blocks %zu instrs %zu phis %zu vregs %zu\n",
             fn->func_index, (unsigned)fn->return_type, fn->n_blocks,
             fn->n_instrs, fn->n_phis, fn->n_vregs);
  for (size_t i = 0; i < fn->n_blocks; i++) {
    const LangSsaBlock *blk = &fn->blocks[i];
    buf_printf(b, "B%u cfg%u depth%u ni%zu nn%zu:", (unsigned)blk->id,
               (unsigned)blk->cfg_block, (unsigned)blk->entry_depth,
               blk->n_instrs, blk->n_phis);
    for (size_t k = 0; k < blk->n_phis; k++) {
      uint32_t pidx = blk->phis[k];
      const LangSsaPhi *phi = &fn->phis[pidx];
      buf_printf(b, " phi%u->v%u[%u](%zu)", (unsigned)pidx,
                 (unsigned)phi->dest, (unsigned)phi->type, phi->n_args);
      for (size_t a = 0; a < phi->n_args; a++) {
        buf_printf(b, " %u:v%u", (unsigned)phi->preds[a],
                   (unsigned)phi->operands[a]);
      }
    }
    buf_append(b, "\n");
  }
  for (size_t i = 0; i < fn->n_instrs; i++) {
    const LangSsaInstr *in = &fn->instrs[i];
    buf_printf(b, "I%zu B%u src%u op%u t%u a%u b%u d%u u%zu trap%u:",
               i, (unsigned)in->block, (unsigned)in->src_instr,
               (unsigned)in->op, (unsigned)in->type, (unsigned)in->a,
               (unsigned)in->b, (unsigned)in->dest, in->n_uses,
               (unsigned)in->trap_flags);
    for (size_t u = 0; u < in->n_uses; u++) {
      buf_printf(b, " %u", (unsigned)in->uses[u]);
    }
    buf_append(b, "\n");
  }
  for (size_t v = 0; v < fn->n_vregs; v++) {
    const LangSsaVReg *vr = &fn->vregs[v];
    buf_printf(b, "V%zu t%u kind%u local%u db%u di%u dp%u sz%u\n", v,
               (unsigned)vr->type, (unsigned)vr->kind, (unsigned)vr->local,
               (unsigned)vr->def_block, (unsigned)vr->def_instr,
               (unsigned)vr->def_phi, (unsigned)vr->size_bytes);
  }
  if (lv != NULL) {
    for (size_t i = 0; i < fn->n_blocks; i++) {
      buf_printf(b, "L%zu in%zu out%zu:", i, lv->live_in[i].count,
                 lv->live_out[i].count);
      for (size_t k = 0; k < lv->live_in[i].count; k++) {
        buf_printf(b, " i%u", (unsigned)lv->live_in[i].items[k]);
      }
      for (size_t k = 0; k < lv->live_out[i].count; k++) {
        buf_printf(b, " o%u", (unsigned)lv->live_out[i].items[k]);
      }
      buf_append(b, "\n");
    }
  }
  if (ra != NULL) {
    buf_printf(b, "RA spills%zu frame%zu\n", ra->n_spills,
               ra->spill_frame_bytes);
    for (size_t v = 0; v < ra->n_vregs; v++) {
      buf_printf(b, "A%zu reg%u spill%u\n", v, (unsigned)ra->vreg_reg[v],
                 (unsigned)ra->vreg_spill[v]);
    }
    for (size_t s = 0; s < ra->n_spills; s++) {
      buf_printf(b, "S%zu v%u slot%u off%zu sz%zu\n", s,
                 (unsigned)ra->spills[s].vreg,
                 (unsigned)ra->spills[s].slot, ra->spills[s].offset,
                 ra->spills[s].size);
    }
  }
}

/* ---------------------------------------------------------------------- */
/* Manual minimal module builder                                          */
/* ---------------------------------------------------------------------- */

static LangIrModule *new_min_module(void) {
  LangIrModule *m = (LangIrModule *)calloc(1u, sizeof(LangIrModule));
  if (m == NULL) {
    return NULL;
  }
  m->types = (LangIrType *)calloc(LANG_IR_PRIM_COUNT, sizeof(LangIrType));
  if (m->types == NULL) {
    free(m);
    return NULL;
  }
  m->n_types = LANG_IR_PRIM_COUNT;
  m->cap_types = LANG_IR_PRIM_COUNT;
  for (unsigned i = 0; i < LANG_IR_PRIM_COUNT; i++) {
    m->types[i].kind = (LangIrTypeKind)i;
  }
  return m;
}

static LangIrFunction *module_add_func(LangIrModule *m, const char *name,
                                       uint32_t ret_type,
                                       const uint32_t *params,
                                       size_t n_params, size_t n_locals,
                                       int is_extern) {
  if (m->n_funcs == m->cap_funcs) {
    size_t nc = m->cap_funcs == 0u ? 4u : m->cap_funcs * 2u;
    LangIrFunction *grown = (LangIrFunction *)realloc(
        m->funcs, nc * sizeof(LangIrFunction));
    if (grown == NULL) {
      return NULL;
    }
    m->funcs = grown;
    m->cap_funcs = nc;
  }
  LangIrFunction *fn = &m->funcs[m->n_funcs++];
  memset(fn, 0, sizeof(*fn));
  fn->name = dup_str(name);
  fn->is_extern = is_extern;
  fn->ret_type = ret_type;
  fn->n_params = n_params;
  if (n_params > 0u) {
    fn->param_types = (uint32_t *)malloc(n_params * sizeof(uint32_t));
    if (fn->param_types == NULL) {
      return NULL;
    }
    memcpy(fn->param_types, params, n_params * sizeof(uint32_t));
  }
  fn->n_locals = n_locals;
  if (n_locals > 0u) {
    fn->locals = (LangIrLocal *)calloc(n_locals, sizeof(LangIrLocal));
    if (fn->locals == NULL) {
      return NULL;
    }
    for (size_t i = 0; i < n_locals; i++) {
      char nm[32];
      snprintf(nm, sizeof(nm), "l%zu", i);
      fn->locals[i].name = dup_str(nm);
      fn->locals[i].type = i < n_params ? params[i] : (uint32_t)LIR_T_I32;
    }
  }
  return fn;
}

static size_t fn_add_instr(LangIrFunction *fn, LangIrOp op, uint32_t type,
                           uint32_t line, uint32_t col) {
  size_t n = fn->n_instrs;
  LangIrInstr *grown = (LangIrInstr *)realloc(
      fn->instrs, (n + 1u) * sizeof(LangIrInstr));
  if (grown == NULL) {
    return SIZE_MAX;
  }
  fn->instrs = grown;
  memset(&fn->instrs[n], 0, sizeof(LangIrInstr));
  fn->instrs[n].op = op;
  fn->instrs[n].type = type;
  fn->instrs[n].a = LANG_IR_NO_INDEX;
  fn->instrs[n].b = LANG_IR_NO_INDEX;
  fn->instrs[n].line = line;
  fn->instrs[n].col = col;
  fn->n_instrs = n + 1u;
  return n;
}

static uint32_t module_add_array_i32(LangIrModule *m, int64_t len) {
  size_t old_n = m->n_types;
  LangIrType *grown =
      (LangIrType *)realloc(m->types, (old_n + 1u) * sizeof(LangIrType));
  if (grown == NULL) {
    return LANG_IR_NO_INDEX;
  }
  m->types = grown;
  m->cap_types = old_n + 1u;
  LangIrType *t = &m->types[old_n];
  memset(t, 0, sizeof(*t));
  t->kind = LIR_T_ARRAY;
  t->elem = LIR_T_I32;
  t->len = len;
  m->n_types = old_n + 1u;
  return (uint32_t)old_n;
}

static uint32_t module_add_enum_e(LangIrModule *m) {
  size_t old_n = m->n_types;
  LangIrType *grown =
      (LangIrType *)realloc(m->types, (old_n + 1u) * sizeof(LangIrType));
  if (grown == NULL) {
    return LANG_IR_NO_INDEX;
  }
  m->types = grown;
  m->cap_types = old_n + 1u;
  LangIrType *t = &m->types[old_n];
  memset(t, 0, sizeof(*t));
  t->kind = LIR_T_ENUM;
  t->name = dup_str("E");
  t->n_variants = 2;
  t->variants =
      (LangIrVariant *)calloc(t->n_variants, sizeof(LangIrVariant));
  if (t->variants == NULL) {
    return LANG_IR_NO_INDEX;
  }
  t->variants[0].name = dup_str("Empty");
  t->variants[0].n_payload = 0;
  t->variants[1].name = dup_str("One");
  t->variants[1].n_payload = 1;
  t->variants[1].payload_types =
      (uint32_t *)malloc(sizeof(uint32_t));
  if (t->variants[1].payload_types == NULL) {
    return LANG_IR_NO_INDEX;
  }
  t->variants[1].payload_types[0] = LIR_T_I32;
  m->n_types = old_n + 1u;
  return (uint32_t)old_n;
}


/* ---------------------------------------------------------------------- */
/* Validation helpers                                                     */
/* ---------------------------------------------------------------------- */

static int regset_valid(const LangSsaRegSet *set, uint32_t n_vregs) {
  for (size_t i = 0; i < set->count; i++) {
    if (set->items[i] >= n_vregs) {
      return 0;
    }
    if (i > 0u && set->items[i - 1u] >= set->items[i]) {
      return 0;
    }
  }
  return 1;
}

static int validate_alloc(const LangSsaFunction *fn,
                          const LangSsaLiveness *lv,
                          const LangSsaRegAlloc *ra) {
  int ok = 1;
  if (ra->n_vregs != fn->n_vregs) {
    return 0;
  }
  if (ra->n_intervals != fn->n_vregs) {
    return 0;
  }
  for (uint32_t v = 0; v < (uint32_t)fn->n_vregs; v++) {
    uint32_t reg = ra->vreg_reg[v];
    uint32_t spill = ra->vreg_spill[v];
    if (reg == LANG_SSA_NONE) {
      if (spill == LANG_SSA_NONE || spill >= (uint32_t)ra->n_spills) {
        ok = 0;
      } else if (ra->spills[spill].vreg != v ||
                 ra->spills[spill].slot != spill) {
        ok = 0;
      }
    } else {
      if (reg >= (uint32_t)LANG_SSA_X64_REG_COUNT) {
        ok = 0;
      } else {
        if (!lang_ssa_x64_reg_is_allocatable(reg)) {
          ok = 0;
        }
        int want_cls =
            fn->vregs[v].type == LIR_T_F64 ? (int)LANG_SSA_REGCLASS_XMM
                                           : (int)LANG_SSA_REGCLASS_GPR;
        if (lang_ssa_x64_reg_class(reg) != want_cls) {
          ok = 0;
        }
      }
      if (spill != LANG_SSA_NONE) {
        ok = 0;
      }
    }
  }
  for (uint32_t a = 0; a < (uint32_t)fn->n_vregs; a++) {
    for (uint32_t b = a + 1u; b < (uint32_t)fn->n_vregs; b++) {
      if (lang_ssa_interferes(lv, a, b)) {
        uint32_t rra = ra->vreg_reg[a];
        uint32_t rrb = ra->vreg_reg[b];
        if (rra != LANG_SSA_NONE && rra == rrb) {
          ok = 0;
        }
      }
    }
  }
  for (size_t s = 0; s < ra->n_spills; s++) {
    if (ra->spills[s].slot != (uint32_t)s) {
      ok = 0;
    }
    if ((ra->spills[s].offset % 8u) != 0u) {
      ok = 0;
    }
    if ((ra->spills[s].size % 8u) != 0u || ra->spills[s].size < 8u) {
      ok = 0;
    }
    if (ra->spills[s].offset + ra->spills[s].size > ra->spill_frame_bytes) {
      ok = 0;
    }
  }
  for (size_t i = 0; i < ra->n_intervals; i++) {
    if (i > 0u) {
      const LangSsaLiveInterval *p = &ra->intervals[i - 1u];
      const LangSsaLiveInterval *cur = &ra->intervals[i];
      if (p->start > cur->start ||
          (p->start == cur->start && p->vreg > cur->vreg)) {
        ok = 0;
      }
    }
  }
  return ok;
}

/* ---------------------------------------------------------------------- */
/* Tests                                                                  */
/* ---------------------------------------------------------------------- */

static void test_manual_loop(void) {
  LangIrModule *m = new_min_module();
  check(m != NULL, "manual loop module allocated");
  if (m == NULL) {
    return;
  }
  uint32_t params[1] = {LIR_T_I32};
  LangIrFunction *fn = module_add_func(m, "loop", LIR_T_I32, params, 1u, 3u,
                                       0);
  check(fn != NULL, "manual loop function added");
  if (fn == NULL) {
    lang_ir_module_free(m);
    return;
  }
  fn->n_labels = 2;
  size_t i;
  i = fn_add_instr(fn, LIR_PUSH_I32, LIR_T_I32, 1u, 1u);
  fn->instrs[i].i64 = 0;
  i = fn_add_instr(fn, LIR_STORE_LOCAL, LIR_T_I32, 1u, 2u);
  fn->instrs[i].a = 1u; /* i = 0 */
  i = fn_add_instr(fn, LIR_PUSH_I32, LIR_T_I32, 1u, 3u);
  fn->instrs[i].i64 = 0;
  i = fn_add_instr(fn, LIR_STORE_LOCAL, LIR_T_I32, 1u, 4u);
  fn->instrs[i].a = 2u; /* s = 0 */
  i = fn_add_instr(fn, LIR_LABEL, LANG_IR_NO_INDEX, 1u, 5u);
  fn->instrs[i].a = 0u; /* L0 header */
  i = fn_add_instr(fn, LIR_LOAD_LOCAL, LIR_T_I32, 1u, 6u);
  fn->instrs[i].a = 1u;
  i = fn_add_instr(fn, LIR_LOAD_LOCAL, LIR_T_I32, 1u, 6u);
  fn->instrs[i].a = 0u;
  (void)fn_add_instr(fn, LIR_LT, LIR_T_I32, 1u, 6u);
  i = fn_add_instr(fn, LIR_JZ, LIR_T_BOOL, 1u, 6u);
  fn->instrs[i].a = 1u; /* exit L1 */
  i = fn_add_instr(fn, LIR_LOAD_LOCAL, LIR_T_I32, 1u, 7u);
  fn->instrs[i].a = 2u;
  i = fn_add_instr(fn, LIR_LOAD_LOCAL, LIR_T_I32, 1u, 7u);
  fn->instrs[i].a = 1u;
  (void)fn_add_instr(fn, LIR_ADD, LIR_T_I32, 1u, 7u);
  i = fn_add_instr(fn, LIR_STORE_LOCAL, LIR_T_I32, 1u, 7u);
  fn->instrs[i].a = 2u; /* s += i */
  i = fn_add_instr(fn, LIR_LOAD_LOCAL, LIR_T_I32, 1u, 8u);
  fn->instrs[i].a = 1u;
  i = fn_add_instr(fn, LIR_PUSH_I32, LIR_T_I32, 1u, 8u);
  fn->instrs[i].i64 = 1;
  (void)fn_add_instr(fn, LIR_ADD, LIR_T_I32, 1u, 8u);
  i = fn_add_instr(fn, LIR_STORE_LOCAL, LIR_T_I32, 1u, 8u);
  fn->instrs[i].a = 1u; /* i += 1 */
  i = fn_add_instr(fn, LIR_JMP, LANG_IR_NO_INDEX, 1u, 9u);
  fn->instrs[i].a = 0u;
  i = fn_add_instr(fn, LIR_LABEL, LANG_IR_NO_INDEX, 1u, 10u);
  fn->instrs[i].a = 1u;
  i = fn_add_instr(fn, LIR_LOAD_LOCAL, LIR_T_I32, 1u, 11u);
  fn->instrs[i].a = 2u;
  (void)fn_add_instr(fn, LIR_RET, LIR_T_I32, 1u, 11u);

  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangSsaCfg cfg;
  int rc = lang_ssa_build_cfg(m, 0u, &cfg, &issues);
  check(rc == 0, "manual loop builds CFG");
  check(issues.count == 0, "manual loop CFG has no issues");
  check(cfg.n_blocks >= 4u, "manual loop CFG has expected blocks");
  check(cfg.n_unreachable == 0u, "manual loop has no unreachable blocks");
  check(cfg.entry_block == 0u && cfg.n_rpo == cfg.n_blocks,
        "manual loop entry and RPO");
  uint32_t header = LANG_SSA_NONE;
  uint32_t latch = LANG_SSA_NONE;
  for (size_t b = 0; b < cfg.n_blocks; b++) {
    const LangSsaCfgBlock *blk = &cfg.blocks[b];
    if (blk->start < fn->n_instrs &&
        fn->instrs[blk->start].op == LIR_LABEL &&
        fn->instrs[blk->start].a == 0u) {
      header = (uint32_t)b;
    }
    if (blk->has_terminator && blk->terminator == LIR_JMP) {
      latch = (uint32_t)b;
    }
  }
  check(header != LANG_SSA_NONE, "loop header block found");
  check(latch != LANG_SSA_NONE, "loop latch block found");
  if (header != LANG_SSA_NONE) {
    check(cfg.blocks[header].n_preds >= 2u,
          "loop header has backedge predecessor");
    check(cfg.blocks[header].n_succs >= 2u,
          "conditional header has taken/fallthrough successors");
  }
  if (header != LANG_SSA_NONE && latch != LANG_SSA_NONE) {
    int edge_to_header = 0;
    for (size_t e = 0; e < cfg.blocks[latch].n_succs; e++) {
      if (cfg.blocks[latch].succs[e] == header) {
        edge_to_header = 1;
      }
    }
    check(edge_to_header, "loop latch jumps back to header");
  }
  rc = lang_ssa_validate_cfg(m, &cfg, &issues);
  check(rc == 0, "manual loop stack validation succeeds");
  check(issues.count == 0, "manual loop validation has no issues");
  check(cfg.max_stack_depth >= 2u, "manual loop tracks max stack depth");
  for (size_t b = 0; b < cfg.n_blocks; b++) {
    if (cfg.blocks[b].reachable) {
      check(cfg.blocks[b].entry_depth != LANG_SSA_DEPTH_UNKNOWN,
            "manual loop reachable block has validated entry depth");
    }
  }
  lang_ssa_cfg_free(&cfg);
  lang_ir_issues_free(&issues);

  lang_ir_issues_init(&issues);
  LangSsaFunction sf;
  rc = lang_ssa_convert_function(m, 0u, &sf, &issues);
  check(rc == 0, "manual loop converts to SSA");
  check(issues.count == 0, "manual loop conversion has no issues");
  if (rc == 0) {
    check(sf.n_blocks == sf.cfg.n_rpo,
          "manual loop SSA blocks match reachable CFG");
    check(sf.n_phis >= 1u, "manual loop creates loop phis");
    check(sf.n_vregs > sf.n_phis, "manual loop has temps and params");
    int saw_param = 0;
    int saw_lt = 0;
    int saw_add = 0;
    int saw_jz = 0;
    int saw_jmp = 0;
    int saw_ret = 0;
    for (size_t v = 0; v < sf.n_vregs; v++) {
      if (sf.vregs[v].kind == LANG_SSA_VALUE_PARAM &&
          sf.vregs[v].local == 0u && sf.vregs[v].type == LIR_T_I32) {
        saw_param = 1;
      }
      check(sf.vregs[v].type < m->n_types, "vreg type valid");
    }
    check(saw_param, "parameter vreg created for local 0");
    for (size_t k = 0; k < sf.n_instrs; k++) {
      const LangSsaInstr *in = &sf.instrs[k];
      if (in->op == LIR_LT) {
        saw_lt = 1;
      }
      if (in->op == LIR_ADD) {
        saw_add = 1;
      }
      if (in->op == LIR_JZ) {
        saw_jz = 1;
      }
      if (in->op == LIR_JMP) {
        saw_jmp = 1;
      }
      if (in->op == LIR_RET) {
        saw_ret = 1;
      }
      check(in->op != LIR_LOAD_LOCAL && in->op != LIR_STORE_LOCAL,
            "local stack ops folded into SSA");
      for (size_t u = 0; u < in->n_uses; u++) {
        check(in->uses[u] < sf.n_vregs, "loop use in range");
      }
      if (in->dest != LANG_SSA_NONE) {
        check(in->dest < sf.n_vregs, "loop dest in range");
        check(sf.vregs[in->dest].def_instr == k,
              "loop dest def_instr backlink");
      }
    }
    check(saw_lt && saw_add && saw_jz && saw_jmp && saw_ret,
          "loop register IR preserves arithmetic/branch ops");
    for (size_t p = 0; p < sf.n_phis; p++) {
      const LangSsaPhi *phi = &sf.phis[p];
      check(phi->dest < sf.n_vregs, "loop phi dest in range");
      check(phi->n_args == sf.blocks[phi->block].n_preds,
            "loop phi arity matches preds");
      for (size_t a = 0; a < phi->n_args; a++) {
        check(phi->operands[a] < sf.n_vregs, "loop phi operand in range");
      }
    }
    LangSsaLiveness lv;
    rc = lang_ssa_liveness_compute(&sf, &lv, &issues);
    check(rc == 0, "manual loop liveness succeeds");
    check(issues.count == 0, "manual loop liveness no issues");
    if (rc == 0) {
      int any_interference = 0;
      for (uint32_t v = 0; v < lv.n_vregs; v++) {
        if (lv.interference_degree[v] > 0u) {
          any_interference = 1;
        }
      }
      check(any_interference, "manual loop has interference edges");
      for (uint32_t b = 0; b < lv.n_blocks; b++) {
        check(regset_valid(&lv.block_use[b], lv.n_vregs),
              "loop block_use valid");
        check(regset_valid(&lv.block_def[b], lv.n_vregs),
              "loop block_def valid");
        check(regset_valid(&lv.live_in[b], lv.n_vregs),
              "loop live_in valid");
        check(regset_valid(&lv.live_out[b], lv.n_vregs),
              "loop live_out valid");
      }
      for (size_t p = 0; p < sf.n_phis; p++) {
        const LangSsaPhi *phi = &sf.phis[p];
        for (size_t a = 0; a < phi->n_args; a++) {
          check(lang_ssa_regset_contains(&lv.live_out[phi->preds[a]],
                                         phi->operands[a]),
                "loop phi operand live-out of pred");
        }
      }
      for (uint32_t i2 = 0; i2 < lv.n_instrs; i2++) {
        uint32_t d = sf.instrs[i2].dest;
        if (d < lv.n_vregs) {
          for (size_t k = 0; k < lv.instr_live_out[i2].count; k++) {
            uint32_t v = lv.instr_live_out[i2].items[k];
            if (v != d) {
              check(lang_ssa_interferes(&lv, d, v),
                    "loop def interferes with live-out");
            }
          }
        }
      }
      LangSsaRegAlloc ra;
      rc = lang_ssa_allocate_registers(&sf, &lv, NULL, &ra, &issues);
      check(rc == 0, "manual loop default allocation succeeds");
      if (rc == 0) {
        check(ra.n_spills == 0u, "manual loop default has no spills");
        check(validate_alloc(&sf, &lv, &ra),
              "manual loop allocation interference-safe");
        lang_ssa_regalloc_free(&ra);
      }
      LangSsaRegAllocOptions opts;
      memset(&opts, 0, sizeof(opts));
      opts.max_gpr = 2u;
      opts.max_xmm = 1u;
      rc = lang_ssa_allocate_registers(&sf, &lv, &opts, &ra, &issues);
      check(rc == 0, "manual loop limited allocation spills");
      if (rc == 0) {
        check(ra.n_spills > 0u, "manual loop spill pressure detected");
        check(ra.gpr_used <= 2u, "manual loop limited GPR count");
        check(validate_alloc(&sf, &lv, &ra),
              "manual loop spill allocation valid");
        lang_ssa_regalloc_free(&ra);
      }
      opts.forbid_spills = 1;
      lang_ir_issues_init(&issues);
      rc = lang_ssa_allocate_registers(&sf, &lv, &opts, &ra, &issues);
      check(rc != 0, "manual loop forbid_spills fails");
      check(issues.count > 0 &&
                strcmp(issues.items[0].code, "E0000") == 0,
            "manual loop no-spill failure reports E0000");
      lang_ir_issues_free(&issues);
      lang_ssa_liveness_free(&lv);
    }
    lang_ssa_function_free(&sf);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
}

static void test_lowered_programs(void) {
  const char *src =
      "struct Pair { a: i32, b: i32 }\n"
      "enum Shape { Empty, Circle(i32), Rect(i32, i32) }\n"
      "fn add(x: i32, y: i32) -> i32 { return x + y; }\n"
      "fn fact(n: i64) -> i64 {\n"
      "  if n <= 1 { return 1; }\n"
      "  return n * fact(n - 1);\n"
      "}\n"
      "fn make(k: i32) -> Shape {\n"
      "  if k == 0 { return Shape::Empty; }\n"
      "  if k == 1 { return Shape::Circle(3); }\n"
      "  return Shape::Rect(2, 4);\n"
      "}\n"
      "fn tag(s: Shape) -> i32 {\n"
      "  match s {\n"
      "    Shape::Empty => { return 0; }\n"
      "    Shape::Circle => { return 1; }\n"
      "    Shape::Rect => { return 2; }\n"
      "  }\n"
      "  return -1;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  i32[3] arr = [1, 2, 3];\n"
      "  arr[1] = 7;\n"
      "  Pair p = Pair(arr[0], arr[1]);\n"
      "  i32 sum = 0;\n"
      "  i32 i = 0;\n"
      "  while i < 3 { sum = sum + arr[i]; i = i + 1; }\n"
      "  if sum > 3 && p.a < p.b { sum = sum + add(1, 2); } else { sum = sum - 1; }\n"
      "  sum = sum / (i + 1);\n"
      "  i32 t = tag(make(2));\n"
      "  i64 f = fact(5);\n"
      "  f64 q = 1.5 + 2.25;\n"
      "  bool ok = f == 120 && q == 3.75 && t == 2;\n"
      "  assert(ok);\n"
      "  return sum;\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  int rc = parse_check_lower(src, &irm, &issues);
  check(rc == 0 && irm != NULL, "representative program lowers");
  check(issues.count == 0, "representative lowering has no issues");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  lang_ir_issues_init(&issues);
  LangSsaModule sm;
  rc = lang_ssa_build_module(irm, &sm, &issues);
  check(rc == 0, "representative module converts to SSA");
  check(issues.count == 0, "representative SSA conversion has no issues");
  if (rc != 0) {
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    return;
  }
  int saw_bounds = 0;
  int saw_divzero = 0;
  int saw_overflow = 0;
  int saw_assert = 0;
  int saw_array_get = 0;
  int saw_array_set = 0;
  int saw_struct_new = 0;
  int saw_struct_get = 0;
  int saw_enum_new = 0;
  int saw_enum_tag = 0;
  int saw_call = 0;
  int saw_jz = 0;
  int saw_jmp = 0;
  int saw_phi = 0;
  int saw_f64_vreg = 0;
  size_t non_extern_funcs = 0;
  for (size_t fi = 0; fi < sm.n_funcs; fi++) {
    LangSsaFunction *sf = &sm.funcs[fi];
    if (irm->funcs[fi].is_extern) {
      check(sf->n_blocks == 0 && sf->n_instrs == 0,
            "extern function has empty SSA");
      continue;
    }
    non_extern_funcs++;
    check(sf->cfg.n_blocks > 0, "non-extern function has CFG blocks");
    check(sf->n_blocks == sf->cfg.n_rpo,
          "SSA blocks match reachable CFG RPO");
    for (size_t b = 0; b < sf->cfg.n_blocks; b++) {
      if (sf->cfg.blocks[b].reachable) {
        check(sf->cfg.blocks[b].entry_depth != LANG_SSA_DEPTH_UNKNOWN,
              "validated reachable CFG block has known entry depth");
      } else {
        check(sf->cfg.blocks[b].entry_depth == LANG_SSA_DEPTH_UNKNOWN,
              "unreachable CFG block keeps unknown entry depth");
      }
    }
    check(sf->n_vregs > 0, "non-extern function has virtual registers");
    if (sf->n_phis > 0) {
      saw_phi = 1;
    }
    for (size_t v = 0; v < sf->n_vregs; v++) {
      if (sf->vregs[v].type == LIR_T_F64) {
        saw_f64_vreg = 1;
      }
    }
    for (size_t i = 0; i < sf->n_instrs; i++) {
      const LangSsaInstr *in = &sf->instrs[i];
      if (in->op == LIR_ARRAY_GET) {
        saw_array_get = 1;
      }
      if (in->op == LIR_ARRAY_SET) {
        saw_array_set = 1;
      }
      if (in->op == LIR_STRUCT_NEW) {
        saw_struct_new = 1;
      }
      if (in->op == LIR_STRUCT_GET) {
        saw_struct_get = 1;
      }
      if (in->op == LIR_ENUM_NEW) {
        saw_enum_new = 1;
      }
      if (in->op == LIR_ENUM_TAG) {
        saw_enum_tag = 1;
      }
      if (in->op == LIR_CALL) {
        saw_call = 1;
      }
      if (in->op == LIR_JZ) {
        saw_jz = 1;
      }
      if (in->op == LIR_JMP) {
        saw_jmp = 1;
      }
      if ((in->trap_flags & LANG_SSA_TRAP_BOUNDS) != 0u) {
        saw_bounds = 1;
      }
      if ((in->trap_flags & LANG_SSA_TRAP_DIVZERO) != 0u) {
        saw_divzero = 1;
      }
      if ((in->trap_flags & LANG_SSA_TRAP_OVERFLOW) != 0u) {
        saw_overflow = 1;
      }
      if ((in->trap_flags & LANG_SSA_TRAP_ASSERT) != 0u) {
        saw_assert = 1;
      }
      if (in->op == LIR_LOAD_LOCAL || in->op == LIR_STORE_LOCAL ||
          in->op == LIR_LABEL || in->op == LIR_NOP ||
          in->op == LIR_DUP || in->op == LIR_POP) {
        check(0, "SSA removes stack/local-management pseudo instructions");
      }
      for (size_t u = 0; u < in->n_uses; u++) {
        check(in->uses[u] < sf->n_vregs, "instruction use in range");
      }
      if (in->dest != LANG_SSA_NONE) {
        check(in->dest < sf->n_vregs, "instruction dest in range");
        check(sf->vregs[in->dest].def_instr == i,
              "instruction dest vreg points back to defining instr");
      }
    }
    for (size_t pi = 0; pi < sf->n_phis; pi++) {
      const LangSsaPhi *phi = &sf->phis[pi];
      check(phi->dest < sf->n_vregs, "phi dest in range");
      check(sf->vregs[phi->dest].def_phi == pi,
            "phi dest vreg points back to phi");
      check(phi->n_args == sf->blocks[phi->block].n_preds,
            "phi has one operand per predecessor");
      for (size_t a = 0; a < phi->n_args; a++) {
        check(phi->preds[a] < sf->n_blocks, "phi pred in range");
        check(phi->operands[a] < sf->n_vregs, "phi operand in range");
      }
    }
    LangSsaLiveness lv;
    lang_ir_issues_init(&issues);
    rc = lang_ssa_liveness_compute(sf, &lv, &issues);
    check(rc == 0, "liveness succeeds on lowered function");
    check(issues.count == 0, "liveness has no issues");
    if (rc != 0) {
      lang_ir_issues_free(&issues);
      continue;
    }
    for (uint32_t b = 0; b < lv.n_blocks; b++) {
      check(regset_valid(&lv.block_use[b], lv.n_vregs),
            "block_use sorted/valid");
      check(regset_valid(&lv.block_def[b], lv.n_vregs),
            "block_def sorted/valid");
      check(regset_valid(&lv.live_in[b], lv.n_vregs),
            "live_in sorted/valid");
      check(regset_valid(&lv.live_out[b], lv.n_vregs),
            "live_out sorted/valid");
      for (size_t k = 0; k < lv.live_in[b].count; k++) {
        uint32_t v = lv.live_in[b].items[k];
        check(lang_ssa_regset_contains(&lv.live_in[b], v),
              "live_in membership helper");
      }
    }
    for (uint32_t i = 0; i < lv.n_instrs; i++) {
      check(regset_valid(&lv.instr_live_in[i], lv.n_vregs),
            "instr_live_in sorted/valid");
      check(regset_valid(&lv.instr_live_out[i], lv.n_vregs),
            "instr_live_out sorted/valid");
      uint32_t d = sf->instrs[i].dest;
      if (d < lv.n_vregs) {
        for (size_t k = 0; k < lv.instr_live_out[i].count; k++) {
          uint32_t v = lv.instr_live_out[i].items[k];
          if (v != d) {
            check(lang_ssa_interferes(&lv, d, v),
                  "definition interferes with live-out values");
          }
        }
      }
    }
    for (size_t pi = 0; pi < sf->n_phis; pi++) {
      const LangSsaPhi *phi = &sf->phis[pi];
      for (size_t a = 0; a < phi->n_args; a++) {
        uint32_t pred = phi->preds[a];
        uint32_t operand = phi->operands[a];
        check(lang_ssa_regset_contains(&lv.live_out[pred], operand),
              "phi operand is live-out of predecessor");
      }
    }
    LangSsaRegAlloc ra;
    lang_ir_issues_init(&issues);
    rc = lang_ssa_allocate_registers(sf, &lv, NULL, &ra, &issues);
    check(rc == 0, "default register allocation succeeds");
    check(issues.count == 0, "default register allocation has no issues");
    if (rc == 0) {
      check(ra.n_spills == 0, "default allocation of lowered fixture spills 0");
      check(validate_alloc(sf, &lv, &ra),
            "default allocation respects interference and classes");
      check(ra.gpr_used <= 14u && ra.xmm_used <= 16u,
            "allocation uses bounded physical registers");
      if (saw_f64_vreg) {
        int saw_xmm_assign = 0;
        for (size_t v = 0; v < ra.n_vregs; v++) {
          if (sf->vregs[v].type == LIR_T_F64 &&
              ra.vreg_reg[v] != LANG_SSA_NONE &&
              lang_ssa_x64_reg_class(ra.vreg_reg[v]) ==
                  (int)LANG_SSA_REGCLASS_XMM) {
            saw_xmm_assign = 1;
          }
        }
        check(saw_xmm_assign, "f64 vregs are allocated to XMM registers");
      }
      lang_ssa_regalloc_free(&ra);
    }
    lang_ssa_liveness_free(&lv);
    lang_ir_issues_free(&issues);
  }
  check(non_extern_funcs >= 5u, "fixture has multiple non-extern functions");
  check(saw_phi, "lowered fixture has SSA phi nodes");
  check(saw_array_get && saw_array_set, "array ops preserved");
  check(saw_struct_new && saw_struct_get, "struct ops preserved");
  check(saw_enum_new && saw_enum_tag, "enum ops preserved");
  check(saw_call, "call op preserved");
  check(saw_jz && saw_jmp, "branches preserved");
  check(saw_bounds && saw_divzero && saw_overflow && saw_assert,
        "trap metadata preserved for bounds/divzero/overflow/assert");

  /* Determinism: converting the same module again yields identical text. */
  lang_ir_issues_init(&issues);
  LangSsaModule sm2;
  rc = lang_ssa_build_module(irm, &sm2, &issues);
  check(rc == 0, "second SSA module conversion succeeds");
  if (rc == 0) {
    check(sm.n_funcs == sm2.n_funcs, "deterministic function count");
    for (size_t fi = 0; fi < sm.n_funcs && fi < sm2.n_funcs; fi++) {
      Buf a;
      Buf b;
      memset(&a, 0, sizeof(a));
      memset(&b, 0, sizeof(b));
      LangSsaLiveness lva;
      LangSsaLiveness lvb;
      LangIrIssueList il;
      lang_ir_issues_init(&il);
      int rca = lang_ssa_liveness_compute(&sm.funcs[fi], &lva, &il);
      int rcb = lang_ssa_liveness_compute(&sm2.funcs[fi], &lvb, &il);
      check(rca == 0 && rcb == 0, "deterministic liveness succeeds");
      if (rca == 0 && rcb == 0) {
        LangSsaRegAlloc raa;
        LangSsaRegAlloc rab;
        int rra = lang_ssa_allocate_registers(&sm.funcs[fi], &lva, NULL,
                                              &raa, &il);
        int rrb = lang_ssa_allocate_registers(&sm2.funcs[fi], &lvb, NULL,
                                              &rab, &il);
        check(rra == 0 && rrb == 0,
              "deterministic register allocation succeeds");
        summarize_instrs(&sm.funcs[fi], &lva, rra == 0 ? &raa : NULL, &a);
        summarize_instrs(&sm2.funcs[fi], &lvb, rrb == 0 ? &rab : NULL, &b);
        check(a.len == b.len && memcmp(a.data, b.data, a.len) == 0,
              "SSA/liveness/regalloc summary is deterministic");
        if (rra == 0) {
          lang_ssa_regalloc_free(&raa);
        }
        if (rrb == 0) {
          lang_ssa_regalloc_free(&rab);
        }
        lang_ssa_liveness_free(&lva);
        lang_ssa_liveness_free(&lvb);
      }
      lang_ir_issues_free(&il);
      free(a.data);
      free(b.data);
    }
    lang_ssa_module_free(&sm2);
  }
  lang_ir_issues_free(&issues);

  /* Forced spilling and no-spill failure on the largest function (main). */
  size_t main_idx = SIZE_MAX;
  for (size_t fi = 0; fi < irm->n_funcs; fi++) {
    if (irm->funcs[fi].name != NULL &&
        strcmp(irm->funcs[fi].name, "main") == 0) {
      main_idx = fi;
    }
  }
  check(main_idx != SIZE_MAX, "fixture has main function");
  if (main_idx != SIZE_MAX) {
    LangSsaFunction *main_sf = &sm.funcs[main_idx];
    LangSsaLiveness lv;
    lang_ir_issues_init(&issues);
    rc = lang_ssa_liveness_compute(main_sf, &lv, &issues);
    check(rc == 0, "main liveness succeeds");
    if (rc == 0) {
      LangSsaRegAllocOptions opts;
      memset(&opts, 0, sizeof(opts));
      opts.max_gpr = 2u;
      opts.max_xmm = 1u;
      opts.forbid_spills = 0;
      LangSsaRegAlloc ra;
      rc = lang_ssa_allocate_registers(main_sf, &lv, &opts, &ra, &issues);
      check(rc == 0, "limited-register allocation succeeds with spills");
      if (rc == 0) {
        check(ra.n_spills > 0, "limited registers force spills");
        check(ra.spill_frame_bytes >= 8u, "spill frame has nonzero size");
        check(ra.gpr_used <= 2u && ra.xmm_used <= 1u,
              "limited allocation respects register limits");
        check(validate_alloc(main_sf, &lv, &ra),
              "spilling allocation remains interference-safe");
        lang_ssa_regalloc_free(&ra);
      }
      opts.forbid_spills = 1;
      lang_ir_issues_init(&issues);
      rc = lang_ssa_allocate_registers(main_sf, &lv, &opts, &ra, &issues);
      check(rc != 0, "forbid_spills fails when pressure exceeds limit");
      check(issues.count > 0 &&
                strcmp(issues.items[0].code, "E0000") == 0,
            "forbid_spills failure uses E0000");
      lang_ir_issues_free(&issues);
      lang_ssa_liveness_free(&lv);
    }
    lang_ir_issues_free(&issues);
  }
  lang_ssa_module_free(&sm);
  lang_ir_module_free(irm);
}

/* Minimal hand-built SSA function/liveness fixture with three GPR intervals:
 * v0 long-lived (start 1, end 8), v1 medium (2..6), v2 short (4..5).  With
 * max_gpr=2, allocating v2 finds no free register while active victims v0/v1
 * have later end points, which exercises victim eviction and forbid_spills. */
typedef struct PressureFixture {
  LangSsaFunction fn;
  LangSsaLiveness lv;
  LangSsaBlock block;
  LangSsaInstr instrs[8];
  LangSsaVReg vregs[3];
  LangSsaRegSet live_in;
  LangSsaRegSet live_out;
  uint32_t use_v2;
  uint32_t use_v1;
  uint32_t use_v0;
} PressureFixture;

static void init_pressure_fixture(PressureFixture *fx, uint32_t v0_type,
                                  uint32_t v0_size_bytes) {
  memset(fx, 0, sizeof *fx);
  fx->fn.func_index = 0u;
  fx->fn.n_blocks = 1u;
  fx->fn.n_instrs = 8u;
  fx->fn.n_vregs = 3u;
  fx->fn.blocks = &fx->block;
  fx->fn.instrs = fx->instrs;
  fx->fn.vregs = fx->vregs;
  fx->fn.entry_block = 0u;
  fx->fn.return_type = LIR_T_I32;
  fx->block.id = 0u;
  fx->block.cfg_block = 0u;
  fx->block.first_instr = 0u;
  fx->block.n_instrs = 8u;
  for (uint32_t i = 0; i < 8u; i++) {
    fx->instrs[i].op = LIR_NOP;
    fx->instrs[i].type = LIR_T_I32;
    fx->instrs[i].a = LANG_SSA_NONE;
    fx->instrs[i].b = LANG_SSA_NONE;
    fx->instrs[i].dest = LANG_SSA_NONE;
    fx->instrs[i].block = 0u;
    fx->instrs[i].src_instr = i;
  }
  fx->vregs[0].id = 0u;
  fx->vregs[0].type = v0_type;
  fx->vregs[0].kind = LANG_SSA_VALUE_TEMP;
  fx->vregs[0].local = LANG_SSA_NONE;
  fx->vregs[0].def_block = LANG_SSA_NONE;
  fx->vregs[0].def_instr = 0u;
  fx->vregs[0].def_phi = LANG_SSA_NONE;
  fx->vregs[0].size_bytes = v0_size_bytes;
  fx->vregs[1].id = 1u;
  fx->vregs[1].type = LIR_T_I32;
  fx->vregs[1].kind = LANG_SSA_VALUE_TEMP;
  fx->vregs[1].local = LANG_SSA_NONE;
  fx->vregs[1].def_block = LANG_SSA_NONE;
  fx->vregs[1].def_instr = 1u;
  fx->vregs[1].def_phi = LANG_SSA_NONE;
  fx->vregs[1].size_bytes = 4u;
  fx->vregs[2].id = 2u;
  fx->vregs[2].type = LIR_T_I32;
  fx->vregs[2].kind = LANG_SSA_VALUE_TEMP;
  fx->vregs[2].local = LANG_SSA_NONE;
  fx->vregs[2].def_block = LANG_SSA_NONE;
  fx->vregs[2].def_instr = 3u;
  fx->vregs[2].def_phi = LANG_SSA_NONE;
  fx->vregs[2].size_bytes = 4u;
  fx->instrs[0].dest = 0u;
  fx->instrs[1].dest = 1u;
  fx->instrs[3].dest = 2u;
  fx->use_v2 = 2u;
  fx->use_v1 = 1u;
  fx->use_v0 = 0u;
  fx->instrs[4].uses = &fx->use_v2;
  fx->instrs[4].n_uses = 1u;
  fx->instrs[5].uses = &fx->use_v1;
  fx->instrs[5].n_uses = 1u;
  fx->instrs[7].uses = &fx->use_v0;
  fx->instrs[7].n_uses = 1u;
  fx->live_in.items = NULL;
  fx->live_in.count = 0u;
  fx->live_out.items = NULL;
  fx->live_out.count = 0u;
  fx->lv.n_blocks = 1u;
  fx->lv.n_instrs = 8u;
  fx->lv.n_vregs = 3u;
  fx->lv.live_in = &fx->live_in;
  fx->lv.live_out = &fx->live_out;
}

static void test_spill_slot_size_and_forbid_spills(void) {
  LangIrModule *m = new_min_module();
  check(m != NULL, "spill fixture module allocated");
  if (m == NULL) {
    return;
  }
  uint32_t small_arr = module_add_array_i32(m, 16);
  uint32_t huge_arr = module_add_array_i32(m, INT64_C(1073741824));
  check(small_arr != LANG_IR_NO_INDEX && huge_arr != LANG_IR_NO_INDEX,
        "array types added");
  if (small_arr == LANG_IR_NO_INDEX || huge_arr == LANG_IR_NO_INDEX) {
    lang_ir_module_free(m);
    return;
  }
  /* Nominal aggregate size is metadata only; huge values saturate instead
   * of overflowing into the spill frame. */
  check(lang_ssa_type_size_bytes(m, small_arr) == 64u,
        "array nominal size metadata");
  check(lang_ssa_type_size_bytes(m, huge_arr) == UINT32_MAX,
        "huge array nominal size saturates");

  PressureFixture fx;
  init_pressure_fixture(&fx, huge_arr,
                        lang_ssa_type_size_bytes(m, huge_arr));
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangSsaRegAllocOptions opts;
  memset(&opts, 0, sizeof(opts));
  opts.max_gpr = 2u;
  opts.max_xmm = 1u;

  /* Victim eviction spills v0 even though its nominal type is > 4 GiB;
   * the slot and frame stay one 64-bit word. */
  LangSsaRegAlloc ra;
  int rc = lang_ssa_allocate_registers(&fx.fn, &fx.lv, &opts, &ra, &issues);
  check(rc == 0, "pressure allocation succeeds with spilling");
  check(issues.count == 0, "pressure allocation has no issues");
  if (rc == 0) {
    check(ra.n_spills == 1u, "victim eviction creates one spill slot");
    check(ra.spill_frame_bytes == 8u,
          "spill frame reserves 8 bytes per value");
    check(ra.spills[0].vreg == 0u, "victim v0 spilled first");
    check(ra.spills[0].offset == 0u && ra.spills[0].size == 8u,
          "spill slot offset/size are single 64-bit word");
    check(ra.spills[0].type == huge_arr,
          "spill slot keeps original type");
    check(ra.spills[0].type_size_bytes == UINT32_MAX,
          "nominal aggregate size kept as separate metadata");
    check(ra.vreg_spill[0] == 0u && ra.vreg_reg[0] == LANG_SSA_NONE,
          "victim mapped to spill slot");
    check(validate_alloc(&fx.fn, &fx.lv, &ra),
          "spilled aggregate allocation valid");
    check(ra.spill_frame_bytes == ra.n_spills * 8u,
          "frame equals 8 * n_spills for skewed nominal sizes");
    lang_ssa_regalloc_free(&ra);
  }

  /* With forbid_spills the eviction path must not bypass the option: there
   * is no free register, so allocation must fail even though a victim could
   * have been spilled. */
  opts.forbid_spills = 1;
  lang_ir_issues_init(&issues);
  rc = lang_ssa_allocate_registers(&fx.fn, &fx.lv, &opts, &ra, &issues);
  check(rc != 0, "forbid_spills rejects victim-eviction pressure");
  check(issues.count > 0 &&
            strcmp(issues.items[0].code, "E0000") == 0,
        "forbid_spills victim failure reports E0000");
  if (issues.count > 0) {
    check(strstr(issues.items[0].message, "spilling is forbidden") != NULL,
          "forbid_spills victim failure explains spilling");
  }
  check(ra.n_spills == 0u && ra.spill_frame_bytes == 0u,
        "failed forbid_spills leaves no spill state");
  lang_ir_issues_free(&issues);

  /* A third register avoids pressure and succeeds with forbid_spills. */
  opts.max_gpr = 3u;
  lang_ir_issues_init(&issues);
  rc = lang_ssa_allocate_registers(&fx.fn, &fx.lv, &opts, &ra, &issues);
  check(rc == 0 && issues.count == 0,
        "forbid_spills succeeds when a register is free");
  if (rc == 0) {
    check(ra.n_spills == 0u, "no spills with sufficient registers");
    check(validate_alloc(&fx.fn, &fx.lv, &ra),
          "unspilled allocation valid");
    lang_ssa_regalloc_free(&ra);
  }
  lang_ir_issues_free(&issues);

  /* Smaller aggregate metadata is likewise not allocated per slot. */
  init_pressure_fixture(&fx, small_arr,
                        lang_ssa_type_size_bytes(m, small_arr));
  opts.max_gpr = 2u;
  opts.forbid_spills = 0;
  lang_ir_issues_init(&issues);
  rc = lang_ssa_allocate_registers(&fx.fn, &fx.lv, &opts, &ra, &issues);
  check(rc == 0, "small-aggregate pressure allocation succeeds");
  if (rc == 0) {
    check(ra.n_spills == 1u && ra.spill_frame_bytes == 8u,
          "64-byte nominal aggregate still uses one 8-byte slot");
    check(ra.spills[0].size == 8u &&
              ra.spills[0].type_size_bytes == 64u,
          "small aggregate slot size vs metadata separated");
    lang_ssa_regalloc_free(&ra);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
}

static void test_cfg_revalidation(void) {
  LangIrModule *m = new_min_module();
  check(m != NULL, "revalidation module allocated");
  if (m == NULL) {
    return;
  }
  LangIrFunction *fn = module_add_func(m, "reval", LIR_T_I32, NULL, 0u, 0u,
                                       0);
  check(fn != NULL, "revalidation function added");
  if (fn == NULL) {
    lang_ir_module_free(m);
    return;
  }
  fn->n_labels = 2u;
  /* 0 push bool; 1 jz L0; 2 push 1; 3 jmp L1; 4 L0; 5 push 2; 6 L1; 7 ret */
  size_t i = fn_add_instr(fn, LIR_PUSH_BOOL, LIR_T_BOOL, 1u, 1u);
  fn->instrs[i].u64 = 1u;
  i = fn_add_instr(fn, LIR_JZ, LIR_T_BOOL, 1u, 1u);
  fn->instrs[i].a = 0u;
  i = fn_add_instr(fn, LIR_PUSH_I32, LIR_T_I32, 1u, 2u);
  fn->instrs[i].i64 = 1;
  i = fn_add_instr(fn, LIR_JMP, LANG_IR_NO_INDEX, 1u, 2u);
  fn->instrs[i].a = 1u;
  i = fn_add_instr(fn, LIR_LABEL, LANG_IR_NO_INDEX, 1u, 3u);
  fn->instrs[i].a = 0u;
  i = fn_add_instr(fn, LIR_PUSH_I32, LIR_T_I32, 1u, 3u);
  fn->instrs[i].i64 = 2;
  i = fn_add_instr(fn, LIR_LABEL, LANG_IR_NO_INDEX, 1u, 4u);
  fn->instrs[i].a = 1u;
  (void)fn_add_instr(fn, LIR_RET, LIR_T_I32, 1u, 4u);

  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangSsaCfg cfg;
  int rc = lang_ssa_build_cfg(m, 0u, &cfg, &issues);
  check(rc == 0 && issues.count == 0, "revalidation CFG built");
  if (rc != 0 || cfg.n_blocks < 4u) {
    lang_ir_issues_free(&issues);
    if (rc == 0) {
      lang_ssa_cfg_free(&cfg);
    }
    lang_ir_module_free(m);
    return;
  }
  rc = lang_ssa_validate_cfg(m, &cfg, &issues);
  check(rc == 0 && issues.count == 0, "first CFG validation succeeds");
  uint32_t saved_max = cfg.max_stack_depth;
  uint32_t ret_block = 0u;
  int found_ret = 0;
  for (size_t b = 0; b < cfg.n_blocks; b++) {
    if (cfg.blocks[b].entry_depth > 0u) {
      ret_block = (uint32_t)b;
      found_ret = 1;
    }
  }
  check(found_ret && cfg.blocks[ret_block].entry_depth == 1u &&
            cfg.blocks[ret_block].n_entry_types == 1u &&
            cfg.blocks[ret_block].entry_types != NULL &&
            cfg.blocks[ret_block].entry_types[0] == LIR_T_I32,
        "join block entry types populated");

  /* Repeated validation on the unchanged CFG is safe and reproduces the
   * same metadata (no leak under sanitizers, no depth drift). */
  rc = lang_ssa_validate_cfg(m, &cfg, &issues);
  check(rc == 0 && issues.count == 0, "repeat CFG validation succeeds");
  check(cfg.max_stack_depth == saved_max,
        "repeat validation max depth unchanged");
  check(cfg.blocks[ret_block].entry_depth == 1u &&
            cfg.blocks[ret_block].n_entry_types == 1u &&
            cfg.blocks[ret_block].entry_types != NULL &&
            cfg.blocks[ret_block].entry_types[0] == LIR_T_I32,
        "repeat validation recomputes entry types");

  /* Editing the CFG so blocks become unreachable must clear stale
   * validation metadata from the previous run. */
  size_t saved_succs = cfg.blocks[0].n_succs;
  check(saved_succs >= 1u, "entry block has successors");
  cfg.blocks[0].n_succs = 0u;
  rc = lang_ssa_validate_cfg(m, &cfg, &issues);
  cfg.blocks[0].n_succs = saved_succs;
  check(rc == 0 && issues.count == 0,
        "validation after CFG edit succeeds");
  check(cfg.blocks[ret_block].entry_depth == LANG_SSA_DEPTH_UNKNOWN,
        "stale entry depth cleared on revalidation");
  check(cfg.blocks[ret_block].entry_types == NULL &&
            cfg.blocks[ret_block].n_entry_types == 0u,
        "stale entry types cleared on revalidation");

  lang_ssa_cfg_free(&cfg);
  lang_ir_issues_free(&issues);
  lang_ir_module_free(m);
}

static void test_malformed_and_unreachable(void) {
  /* Unreachable dead block after return. */
  {
    LangIrModule *m = new_min_module();
    LangIrFunction *fn = module_add_func(m, "dead", LIR_T_I32, NULL, 0u, 0u,
                                         0);
    fn->n_labels = 1;
    size_t i = fn_add_instr(fn, LIR_PUSH_I32, LIR_T_I32, 1u, 1u);
    fn->instrs[i].i64 = 5;
    (void)fn_add_instr(fn, LIR_RET, LIR_T_I32, 1u, 2u);
    i = fn_add_instr(fn, LIR_LABEL, LANG_IR_NO_INDEX, 1u, 3u);
    fn->instrs[i].a = 0u;
    i = fn_add_instr(fn, LIR_PUSH_I32, LIR_T_I32, 1u, 4u);
    fn->instrs[i].i64 = 9;
    (void)fn_add_instr(fn, LIR_RET, LIR_T_I32, 1u, 5u);
    LangIrIssueList issues;
    lang_ir_issues_init(&issues);
    LangSsaFunction sf;
    int rc = lang_ssa_convert_function(m, 0u, &sf, &issues);
    check(rc == 0, "unreachable block conversion succeeds");
    check(issues.count == 0, "unreachable block has no error issues");
    if (rc == 0) {
      check(sf.cfg.n_blocks == 2u, "CFG retains unreachable block");
      check(sf.cfg.n_unreachable == 1u, "unreachable block counted");
      check(sf.cfg.blocks[0].reachable == 1 &&
                sf.cfg.blocks[1].reachable == 0,
            "reachability flags set");
      check(sf.cfg.blocks[1].entry_depth == LANG_SSA_DEPTH_UNKNOWN,
            "unreachable block has no validated entry depth");
      check(sf.n_blocks == 1u, "SSA omits unreachable block");
      check(sf.n_instrs == 2u, "SSA has only reachable instructions");
      lang_ssa_function_free(&sf);
    }
    lang_ir_issues_free(&issues);
    lang_ir_module_free(m);
  }
  /* Stack underflow validation. */
  {
    LangIrModule *m = new_min_module();
    LangIrFunction *fn = module_add_func(m, "under", LIR_T_I32, NULL, 0u, 0u,
                                         0);
    size_t i = fn_add_instr(fn, LIR_PUSH_I32, LIR_T_I32, 1u, 1u);
    fn->instrs[i].i64 = 1;
    (void)fn_add_instr(fn, LIR_ADD, LIR_T_I32, 1u, 2u);
    (void)fn_add_instr(fn, LIR_RET, LIR_T_I32, 1u, 3u);
    LangIrIssueList issues;
    lang_ir_issues_init(&issues);
    LangSsaFunction sf;
    int rc = lang_ssa_convert_function(m, 0u, &sf, &issues);
    check(rc != 0, "stack underflow conversion fails");
    check(issues.count > 0 &&
              strcmp(issues.items[0].code, "E0000") == 0,
          "stack underflow reports E0000");
    int found = 0;
    for (size_t k = 0; k < issues.count; k++) {
      if (strstr(issues.items[k].message, "underflow") != NULL ||
          strstr(issues.items[k].message, "type mismatch") != NULL) {
        found = 1;
      }
    }
    check(found, "stack underflow issue message mentions stack problem");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(m);
  }
  /* Operand type mismatch. */
  {
    LangIrModule *m = new_min_module();
    LangIrFunction *fn = module_add_func(m, "badtype", LIR_T_I32, NULL, 0u,
                                         0u, 0);
    size_t i = fn_add_instr(fn, LIR_PUSH_I32, LIR_T_I32, 1u, 1u);
    fn->instrs[i].i64 = 1;
    i = fn_add_instr(fn, LIR_PUSH_I64, LIR_T_I64, 1u, 1u);
    fn->instrs[i].i64 = 2;
    (void)fn_add_instr(fn, LIR_ADD, LIR_T_I32, 1u, 2u);
    (void)fn_add_instr(fn, LIR_RET, LIR_T_I32, 1u, 3u);
    LangIrIssueList issues;
    lang_ir_issues_init(&issues);
    LangSsaFunction sf;
    int rc = lang_ssa_convert_function(m, 0u, &sf, &issues);
    check(rc != 0, "operand type mismatch conversion fails");
    check(issues.count > 0 &&
              strcmp(issues.items[0].code, "E0000") == 0,
          "type mismatch reports E0000");
    int found = 0;
    for (size_t k = 0; k < issues.count; k++) {
      if (strstr(issues.items[k].message, "type mismatch") != NULL) {
        found = 1;
      }
    }
    check(found, "type mismatch message present");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(m);
  }
  /* Control-flow join stack depth mismatch. */
  {
    LangIrModule *m = new_min_module();
    LangIrFunction *fn = module_add_func(m, "join", LIR_T_I32, NULL, 0u, 0u,
                                         0);
    fn->n_labels = 2;
    size_t i = fn_add_instr(fn, LIR_PUSH_BOOL, LIR_T_BOOL, 1u, 1u);
    fn->instrs[i].u64 = 1;
    i = fn_add_instr(fn, LIR_JZ, LIR_T_BOOL, 1u, 1u);
    fn->instrs[i].a = 0u;
    i = fn_add_instr(fn, LIR_PUSH_I32, LIR_T_I32, 1u, 2u);
    fn->instrs[i].i64 = 7;
    i = fn_add_instr(fn, LIR_JMP, LANG_IR_NO_INDEX, 1u, 2u);
    fn->instrs[i].a = 1u;
    i = fn_add_instr(fn, LIR_LABEL, LANG_IR_NO_INDEX, 1u, 3u);
    fn->instrs[i].a = 0u;
    i = fn_add_instr(fn, LIR_LABEL, LANG_IR_NO_INDEX, 1u, 4u);
    fn->instrs[i].a = 1u;
    (void)fn_add_instr(fn, LIR_POP, LANG_IR_NO_INDEX, 1u, 4u);
    (void)fn_add_instr(fn, LIR_RET, LIR_T_I32, 1u, 4u);
    LangIrIssueList issues;
    lang_ir_issues_init(&issues);
    LangSsaFunction sf;
    int rc = lang_ssa_convert_function(m, 0u, &sf, &issues);
    check(rc != 0, "join depth mismatch conversion fails");
    check(issues.count > 0 &&
              strcmp(issues.items[0].code, "E0000") == 0,
          "join depth mismatch reports E0000");
    int found = 0;
    for (size_t k = 0; k < issues.count; k++) {
      if (strstr(issues.items[k].message, "stack depth mismatch") != NULL) {
        found = 1;
      }
    }
    check(found, "join depth mismatch message present");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(m);
  }
  /* Out-of-range jump target caught at CFG build. */
  {
    LangIrModule *m = new_min_module();
    LangIrFunction *fn = module_add_func(m, "badlabel", LIR_T_VOID, NULL, 0u,
                                         0u, 0);
    fn->n_labels = 1;
    size_t i = fn_add_instr(fn, LIR_JMP, LANG_IR_NO_INDEX, 1u, 1u);
    fn->instrs[i].a = 99u;
    (void)fn_add_instr(fn, LIR_RET, LIR_T_VOID, 1u, 2u);
    LangIrIssueList issues;
    lang_ir_issues_init(&issues);
    LangSsaCfg cfg;
    int rc = lang_ssa_build_cfg(m, 0u, &cfg, &issues);
    check(rc != 0, "out-of-range jump label fails CFG build");
    check(issues.count > 0 &&
              strcmp(issues.items[0].code, "E0000") == 0,
          "bad jump reports E0000");
    lang_ir_issues_free(&issues);
    lang_ssa_cfg_free(&cfg);
    lang_ir_module_free(m);
  }
  /* Local read before initialization. */
  {
    LangIrModule *m = new_min_module();
    uint32_t params[1] = {LIR_T_I32};
    LangIrFunction *fn = module_add_func(m, "uninit", LIR_T_I32, params, 1u,
                                         2u, 0);
    size_t i = fn_add_instr(fn, LIR_LOAD_LOCAL, LIR_T_I32, 1u, 1u);
    fn->instrs[i].a = 1u;
    (void)fn_add_instr(fn, LIR_RET, LIR_T_I32, 1u, 2u);
    LangIrIssueList issues;
    lang_ir_issues_init(&issues);
    LangSsaFunction sf;
    int rc = lang_ssa_convert_function(m, 0u, &sf, &issues);
    check(rc != 0, "read of uninitialized local fails");
    check(issues.count > 0 &&
              strcmp(issues.items[0].code, "E0000") == 0,
          "uninitialized local reports E0000");
    lang_ir_issues_free(&issues);
    lang_ir_module_free(m);
  }
}

static void test_register_metadata(void) {
  check(strcmp(lang_ssa_x64_reg_name(LANG_SSA_X64_RAX), "rax") == 0,
        "rax name");
  check(strcmp(lang_ssa_x64_reg_name(LANG_SSA_X64_XMM15), "xmm15") == 0,
        "xmm15 name");
  check(lang_ssa_x64_reg_name(999u) != NULL, "unknown reg name safe");
  check(lang_ssa_x64_reg_class(LANG_SSA_X64_RAX) ==
            (int)LANG_SSA_REGCLASS_GPR,
        "rax class GPR");
  check(lang_ssa_x64_reg_class(LANG_SSA_X64_XMM0) ==
            (int)LANG_SSA_REGCLASS_XMM,
        "xmm0 class XMM");
  check(lang_ssa_x64_reg_is_callee_saved(LANG_SSA_X64_RBX) &&
            lang_ssa_x64_reg_is_callee_saved(LANG_SSA_X64_R12) &&
            !lang_ssa_x64_reg_is_callee_saved(LANG_SSA_X64_RAX),
        "callee-saved metadata");
  check(!lang_ssa_x64_reg_is_allocatable(LANG_SSA_X64_RSP) &&
            !lang_ssa_x64_reg_is_allocatable(LANG_SSA_X64_RBP) &&
            lang_ssa_x64_reg_is_allocatable(LANG_SSA_X64_RAX) &&
            lang_ssa_x64_reg_is_allocatable(LANG_SSA_X64_XMM15),
        "allocatable metadata excludes rsp/rbp");
  check(lang_ssa_x64_arg_reg(LANG_SSA_REGCLASS_GPR, 0u) ==
            LANG_SSA_X64_RDI &&
            lang_ssa_x64_arg_reg(LANG_SSA_REGCLASS_GPR, 5u) ==
                LANG_SSA_X64_R9 &&
            lang_ssa_x64_arg_reg(LANG_SSA_REGCLASS_GPR, 6u) ==
                LANG_SSA_NONE,
        "SysV integer arg registers");
  check(lang_ssa_x64_arg_reg(LANG_SSA_REGCLASS_XMM, 0u) ==
            LANG_SSA_X64_XMM0 &&
            lang_ssa_x64_arg_reg(LANG_SSA_REGCLASS_XMM, 7u) ==
                LANG_SSA_X64_XMM7 &&
            lang_ssa_x64_arg_reg(LANG_SSA_REGCLASS_XMM, 8u) ==
                LANG_SSA_NONE,
        "SysV XMM arg registers");
  check(lang_ssa_x64_return_reg(LANG_SSA_REGCLASS_GPR) ==
            LANG_SSA_X64_RAX &&
            lang_ssa_x64_return_reg(LANG_SSA_REGCLASS_XMM) ==
                LANG_SSA_X64_XMM0,
        "SysV return registers");
}

static void test_manual_misc_ops(void) {
  /* Globals + DUP/POP + SSA local folding. */
  {
    LangIrModule *m = new_min_module();
    m->n_globals = 1u;
    m->cap_globals = 1u;
    m->globals = (LangIrGlobal *)calloc(1u, sizeof(LangIrGlobal));
    m->globals[0].name = dup_str("g");
    m->globals[0].type = LIR_T_I32;
    LangIrFunction *fn =
        module_add_func(m, "glob", LIR_T_I32, NULL, 0u, 1u, 0);
    size_t i = fn_add_instr(fn, LIR_PUSH_I32, LIR_T_I32, 1u, 1u);
    fn->instrs[i].i64 = 10;
    i = fn_add_instr(fn, LIR_STORE_GLOBAL, LIR_T_I32, 1u, 1u);
    fn->instrs[i].a = 0u;
    i = fn_add_instr(fn, LIR_LOAD_GLOBAL, LIR_T_I32, 1u, 2u);
    fn->instrs[i].a = 0u;
    (void)fn_add_instr(fn, LIR_DUP, LIR_T_I32, 1u, 2u);
    (void)fn_add_instr(fn, LIR_POP, LANG_IR_NO_INDEX, 1u, 2u);
    i = fn_add_instr(fn, LIR_PUSH_I32, LIR_T_I32, 1u, 2u);
    fn->instrs[i].i64 = 1;
    (void)fn_add_instr(fn, LIR_ADD, LIR_T_I32, 1u, 2u);
    i = fn_add_instr(fn, LIR_STORE_LOCAL, LIR_T_I32, 1u, 2u);
    fn->instrs[i].a = 0u;
    i = fn_add_instr(fn, LIR_LOAD_LOCAL, LIR_T_I32, 1u, 3u);
    fn->instrs[i].a = 0u;
    i = fn_add_instr(fn, LIR_LOAD_GLOBAL, LIR_T_I32, 1u, 3u);
    fn->instrs[i].a = 0u;
    (void)fn_add_instr(fn, LIR_ADD, LIR_T_I32, 1u, 3u);
    (void)fn_add_instr(fn, LIR_RET, LIR_T_I32, 1u, 4u);
    LangIrIssueList issues;
    lang_ir_issues_init(&issues);
    LangSsaFunction sf;
    int rc = lang_ssa_convert_function(m, 0u, &sf, &issues);
    check(rc == 0 && issues.count == 0, "globals/dup/pop function converts");
    if (rc == 0) {
      check(sf.n_instrs == 8u, "globals/dup/pop emits 8 register instrs");
      int saw_load_global = 0;
      int saw_store_global = 0;
      for (size_t k = 0; k < sf.n_instrs; k++) {
        const LangSsaInstr *in = &sf.instrs[k];
        if (in->op == LIR_LOAD_GLOBAL) {
          saw_load_global++;
          check(in->dest < sf.n_vregs, "load.global has dest");
        }
        if (in->op == LIR_STORE_GLOBAL) {
          saw_store_global++;
          check(in->n_uses == 1u && in->dest == LANG_SSA_NONE &&
                    sf.vregs[in->uses[0]].type == LIR_T_I32,
                "store.global consumes i32 value");
        }
        check(in->op != LIR_DUP && in->op != LIR_POP &&
                  in->op != LIR_LOAD_LOCAL && in->op != LIR_STORE_LOCAL,
              "stack/local pseudo ops folded in misc function");
      }
      check(saw_load_global == 2 && saw_store_global == 1,
            "global ops preserved with explicit operands");
      lang_ssa_function_free(&sf);
    }
    lang_ir_issues_free(&issues);
    lang_ir_module_free(m);
  }
  /* Enum payload construction/tag/payload extraction. */
  {
    LangIrModule *m = new_min_module();
    uint32_t etype = module_add_enum_e(m);
    check(etype == LANG_IR_PRIM_COUNT, "manual enum type added");
    if (etype != LANG_IR_NO_INDEX) {
      LangIrFunction *mk =
          module_add_func(m, "mk", etype, NULL, 0u, 0u, 0);
      size_t i = fn_add_instr(mk, LIR_PUSH_I32, LIR_T_I32, 2u, 1u);
      mk->instrs[i].i64 = 7;
      i = fn_add_instr(mk, LIR_ENUM_NEW, etype, 2u, 1u);
      mk->instrs[i].a = 1u;
      mk->instrs[i].b = 1u;
      (void)fn_add_instr(mk, LIR_RET, etype, 2u, 1u);
      uint32_t params[1] = {etype};
      LangIrFunction *en =
          module_add_func(m, "en", LIR_T_I32, params, 1u, 1u, 0);
      i = fn_add_instr(en, LIR_LOAD_LOCAL, etype, 2u, 2u);
      en->instrs[i].a = 0u;
      (void)fn_add_instr(en, LIR_ENUM_TAG, etype, 2u, 2u);
      i = fn_add_instr(en, LIR_LOAD_LOCAL, etype, 2u, 2u);
      en->instrs[i].a = 0u;
      i = fn_add_instr(en, LIR_ENUM_PAYLOAD, etype, 2u, 2u);
      en->instrs[i].a = 1u;
      en->instrs[i].b = 0u;
      (void)fn_add_instr(en, LIR_ADD, LIR_T_I32, 2u, 2u);
      (void)fn_add_instr(en, LIR_RET, LIR_T_I32, 2u, 2u);
      LangIrIssueList issues;
      lang_ir_issues_init(&issues);
      LangSsaModule sm;
      int rc = lang_ssa_build_module(m, &sm, &issues);
      check(rc == 0 && issues.count == 0, "enum manual module converts");
      if (rc == 0) {
        int saw_new = 0, saw_tag = 0, saw_payload = 0;
        for (size_t fi = 0; fi < sm.n_funcs; fi++) {
          for (size_t k = 0; k < sm.funcs[fi].n_instrs; k++) {
            const LangSsaInstr *in = &sm.funcs[fi].instrs[k];
            if (in->op == LIR_ENUM_NEW) {
              saw_new = 1;
              check(in->n_uses == 1u &&
                        sm.funcs[fi].vregs[in->uses[0]].type == LIR_T_I32 &&
                        sm.funcs[fi].vregs[in->dest].type == etype,
                    "enum.new uses payload and defines enum vreg");
            }
            if (in->op == LIR_ENUM_TAG) {
              saw_tag = 1;
              check(in->n_uses == 1u &&
                        sm.funcs[fi].vregs[in->dest].type == LIR_T_I32,
                    "enum.tag consumes enum and defines i32");
            }
            if (in->op == LIR_ENUM_PAYLOAD) {
              saw_payload = 1;
              check(in->n_uses == 1u &&
                        sm.funcs[fi].vregs[in->dest].type == LIR_T_I32,
                    "enum.payload defines payload vreg type");
            }
          }
        }
        check(saw_new && saw_tag && saw_payload,
              "enum new/tag/payload all preserved");
        lang_ssa_module_free(&sm);
      }
      lang_ir_issues_free(&issues);
    }
    lang_ir_module_free(m);
  }
  /* Short-circuit stack value merge creates a stack-slot phi. */
  {
    LangIrModule *m = new_min_module();
    uint32_t params[2] = {LIR_T_BOOL, LIR_T_BOOL};
    LangIrFunction *fn =
        module_add_func(m, "sc", LIR_T_BOOL, params, 2u, 2u, 0);
    fn->n_labels = 2;
    size_t i = fn_add_instr(fn, LIR_LOAD_LOCAL, LIR_T_BOOL, 3u, 1u);
    fn->instrs[i].a = 0u;
    i = fn_add_instr(fn, LIR_JZ, LIR_T_BOOL, 3u, 1u);
    fn->instrs[i].a = 0u;
    i = fn_add_instr(fn, LIR_LOAD_LOCAL, LIR_T_BOOL, 3u, 2u);
    fn->instrs[i].a = 1u;
    i = fn_add_instr(fn, LIR_JMP, LANG_IR_NO_INDEX, 3u, 2u);
    fn->instrs[i].a = 1u;
    i = fn_add_instr(fn, LIR_LABEL, LANG_IR_NO_INDEX, 3u, 3u);
    fn->instrs[i].a = 0u;
    i = fn_add_instr(fn, LIR_PUSH_BOOL, LIR_T_BOOL, 3u, 3u);
    fn->instrs[i].u64 = 0u;
    i = fn_add_instr(fn, LIR_LABEL, LANG_IR_NO_INDEX, 3u, 4u);
    fn->instrs[i].a = 1u;
    (void)fn_add_instr(fn, LIR_RET, LIR_T_BOOL, 3u, 4u);
    LangIrIssueList issues;
    lang_ir_issues_init(&issues);
    LangSsaFunction sf;
    int rc = lang_ssa_convert_function(m, 0u, &sf, &issues);
    check(rc == 0 && issues.count == 0, "short-circuit stack merge converts");
    if (rc == 0) {
      check(sf.n_phis == 1u, "short-circuit merge creates one stack phi");
      int found_ret_phi_use = 0;
      uint32_t phi_dest = LANG_SSA_NONE;
      for (size_t p = 0; p < sf.n_phis; p++) {
        phi_dest = sf.phis[p].dest;
        check(sf.phis[p].n_args == 2u,
              "stack phi has two incoming stack-producing paths");
      }
      for (size_t k = 0; k < sf.n_instrs; k++) {
        if (sf.instrs[k].op == LIR_RET) {
          if (sf.instrs[k].n_uses == 1u &&
              sf.instrs[k].uses[0] == phi_dest) {
            found_ret_phi_use = 1;
          }
        }
      }
      check(found_ret_phi_use, "ret consumes stack-merge phi result");
      LangSsaLiveness lv;
      rc = lang_ssa_liveness_compute(&sf, &lv, &issues);
      check(rc == 0, "stack-merge liveness succeeds");
      if (rc == 0) {
        LangSsaRegAlloc ra;
        rc = lang_ssa_allocate_registers(&sf, &lv, NULL, &ra, &issues);
        check(rc == 0 && validate_alloc(&sf, &lv, &ra),
              "stack-merge registers allocate cleanly");
        if (rc == 0) {
          lang_ssa_regalloc_free(&ra);
        }
        lang_ssa_liveness_free(&lv);
      }
      lang_ssa_function_free(&sf);
    }
    lang_ir_issues_free(&issues);
    lang_ir_module_free(m);
  }
}


static void test_range_proof_cfg_facts(void) {
  const char *src =
      "fn f(cond: bool) -> i32 {\n"
      "  i32[4] a = [1, 2, 3, 4];\n"
      "  i32 i = 2;\n"
      "  if cond {\n"
      "    assert(i == 2);\n"
      "    assert(i < 4);\n"
      "    return a[i];\n"
      "  }\n"
      "  return 0;\n"
      "}\n"
      "fn loop_invariant(n: i32) -> i32 {\n"
      "  i32[4] a = [1, 2, 3, 4];\n"
      "  i32 i = 1;\n"
      "  i32 k = 0;\n"
      "  while k < n {\n"
      "    assert(i == 1);\n"
      "    k = k + 1;\n"
      "  }\n"
      "  assert(i == 1);\n"
      "  return a[i];\n"
      "}\n"
      "fn dyn(v: i32) -> i32 {\n"
      "  i32[3] a = [1, 2, 3];\n"
      "  assert(v == 2);\n"
      "  return a[v & 7];\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  return f(true) + loop_invariant(3) + dyn(2);\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "range-proof CFG fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  int f_assert = 0, f_bounds = 0, l_assert = 0, l_bounds = 0;
  int d_assert = 0, d_bounds = 0;
  for (size_t fi = 0; fi < irm->n_funcs; fi++) {
    const LangIrFunction *fn = &irm->funcs[fi];
    LangIrRangeProof proof;
    check(lang_ir_range_proof_compute(irm, fn, &proof) == 0,
          "range-proof CFG computation succeeds");
    for (size_t i = 0; i < proof.n_instrs; i++) {
      uint8_t fl = proof.flags[i];
      int is_assert = fn->instrs[i].op == LIR_CALL_BUILTIN &&
                      fn->instrs[i].a == (uint32_t)LIR_B_ASSERT;
      int is_index = fn->instrs[i].op == LIR_ARRAY_GET;
      if (fn->name != NULL && strcmp(fn->name, "f") == 0) {
        if (is_assert && (fl & LANG_IR_PROOF_ASSERT_TRUE) != 0u) f_assert++;
        if (is_index && (fl & LANG_IR_PROOF_INDEX_BOUNDS) != 0u) f_bounds++;
      } else if (fn->name != NULL &&
                 strcmp(fn->name, "loop_invariant") == 0) {
        if (is_assert && (fl & LANG_IR_PROOF_ASSERT_TRUE) != 0u) l_assert++;
        if (is_index && (fl & LANG_IR_PROOF_INDEX_BOUNDS) != 0u) l_bounds++;
      } else if (fn->name != NULL && strcmp(fn->name, "dyn") == 0) {
        if (is_assert && (fl & LANG_IR_PROOF_ASSERT_TRUE) != 0u) d_assert++;
        if (is_index && (fl & LANG_IR_PROOF_INDEX_BOUNDS) != 0u) d_bounds++;
      }
    }
    lang_ir_range_proof_free(&proof);
  }
  check(f_assert >= 2, "cross-block asserts proven from constant local");
  check(f_bounds >= 1, "cross-block array bounds proven from constant local");
  check(l_assert >= 2, "loop-invariant cross-block/loop assert proven");
  check(l_bounds >= 1, "post-loop array bounds proven from invariant local");
  check(d_assert == 0 && d_bounds == 0,
        "unknown dynamic assert/index stay unproven");
  lang_ir_module_free(irm);
}

static void test_range_proof_branch_refinement(void) {
  const char *src =
      "fn counted() -> i32 {\n"
      "  i32[4] a = [1, 2, 3, 4];\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < 4 {\n"
      "    s = s + a[i];\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn nested() -> i32 {\n"
      "  i32[4] a = [1, 2, 3, 4];\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < 4 {\n"
      "    i32 j = 0;\n"
      "    while j < 2 {\n"
      "      s = s + a[i] + a[j];\n"
      "      j = j + 1;\n"
      "    }\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn guarded(v: i32) -> i32 {\n"
      "  i32[8] a = [0, 0, 0, 0, 0, 0, 0, 0];\n"
      "  if v >= 0 {\n"
      "    if v < 8 {\n"
      "      return a[v];\n"
      "    }\n"
      "  }\n"
      "  return 0;\n"
      "}\n"
      "fn unbounded(v: i32) -> i32 {\n"
      "  i32[4] a = [1, 2, 3, 4];\n"
      "  if v < 4 {\n"
      "    return a[v];\n"
      "  }\n"
      "  return 0;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  return counted() + nested() + guarded(1) + unbounded(-1);\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "branch-refinement fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  int c_bounds = 0, n_bounds = 0, g_bounds = 0, u_bounds = 0;
  size_t c_ref = 0, n_ref = 0, g_ref = 0;
  for (size_t fi = 0; fi < irm->n_funcs; fi++) {
    const LangIrFunction *fn = &irm->funcs[fi];
    LangIrRangeProof proof;
    check(lang_ir_range_proof_compute(irm, fn, &proof) == 0,
          "branch-refinement proof computation succeeds");
    for (size_t i = 0; i < proof.n_instrs; i++) {
      if (fn->instrs[i].op != LIR_ARRAY_GET ||
          (proof.flags[i] & LANG_IR_PROOF_INDEX_BOUNDS) == 0u) {
        continue;
      }
      if (fn->name == NULL) continue;
      if (strcmp(fn->name, "counted") == 0) c_bounds++;
      if (strcmp(fn->name, "nested") == 0) n_bounds++;
      if (strcmp(fn->name, "guarded") == 0) g_bounds++;
      if (strcmp(fn->name, "unbounded") == 0) u_bounds++;
    }
    if (fn->name != NULL && strcmp(fn->name, "counted") == 0) {
      c_ref = proof.branch_refined_blocks;
    } else if (fn->name != NULL && strcmp(fn->name, "nested") == 0) {
      n_ref = proof.branch_refined_blocks;
    } else if (fn->name != NULL && strcmp(fn->name, "guarded") == 0) {
      g_ref = proof.branch_refined_blocks;
    }
    lang_ir_range_proof_free(&proof);
  }
  check(c_bounds >= 1,
        "counted loop induction variable bounds proven from branch guard");
  check(n_bounds >= 2,
        "nested counted loops prove both induction variables' index bounds");
  check(g_bounds >= 1,
        "guarded branch refinement proves a dynamic index in [0,len)");
  check(u_bounds == 0,
        "single-sided guard leaves the index proof unproven (fail-closed)");
  check(c_ref >= 1 && n_ref >= 2 && g_ref >= 2,
        "branch-refined conditional blocks are counted");
  lang_ir_module_free(irm);
}

/* Counts instructions of `op` in function `name` (all of them, or only those
 * carrying `flag` when it is nonzero). For LIR_CALL_BUILTIN only assert()
 * calls are counted. */
static int count_proofs(const LangIrModule *irm, const char *name, LangIrOp op,
                        unsigned flag) {
  int n = 0;
  for (size_t fi = 0; fi < irm->n_funcs; fi++) {
    const LangIrFunction *fn = &irm->funcs[fi];
    if (fn->name == NULL || strcmp(fn->name, name) != 0) {
      continue;
    }
    LangIrRangeProof proof;
    if (lang_ir_range_proof_compute(irm, fn, &proof) != 0) {
      check(0, "range proof computation succeeds");
      return -1;
    }
    for (size_t i = 0; i < proof.n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (in->op != op ||
          (op == LIR_CALL_BUILTIN && in->a != (uint32_t)LIR_B_ASSERT)) {
        continue;
      }
      if (flag == 0u || ((unsigned)proof.flags[i] & flag) != 0u) {
        n++;
      }
    }
    lang_ir_range_proof_free(&proof);
  }
  return n;
}

static void test_range_proof_joins_and_local_guards(void) {
  const char *src =
      /* Regression: the loop runs past the array, so the check must stay. */
      "fn overrun() -> i32 {\n"
      "  i32[4] a = [1, 2, 3, 4];\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < 10 {\n"
      "    s = s + a[i];\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      /* Regression: only one path into the join is in bounds. */
      "fn diamond(c: bool) -> i32 {\n"
      "  i32[4] a = [1, 2, 3, 4];\n"
      "  i32 i = 1;\n"
      "  if c { i = 9; }\n"
      "  return a[i];\n"
      "}\n"
      "fn diamond_ok(c: bool) -> i32 {\n"
      "  i32[4] a = [1, 2, 3, 4];\n"
      "  i32 i = 1;\n"
      "  if c { i = 3; }\n"
      "  return a[i];\n"
      "}\n"
      /* Local-vs-local guard whose bound equals the array length. */
      "fn local_guard() -> i32 {\n"
      "  i32[4] a = [1, 2, 3, 4];\n"
      "  i32 n = 4;\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < n {\n"
      "    s = s + a[i];\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      /* An unknown bound proves the increment, never the index. */
      "fn dyn_bound(n: i32) -> i32 {\n"
      "  i32[4] a = [1, 2, 3, 4];\n"
      "  i32 i = 0;\n"
      "  i32 last = 0;\n"
      "  while i < n {\n"
      "    last = a[i];\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return last;\n"
      "}\n"
      /* More trips than exact rounds: relies on threshold widening. */
      "fn widened() -> i32 {\n"
      "  i32[4] a = [1, 2, 3, 4];\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < 1000 {\n"
      "    s = a[i % 4];\n"
      "    i = i + 1;\n"
      "  }\n"
      "  assert(i == 1000);\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  return overrun() + diamond(true) + diamond_ok(true) +\n"
      "         local_guard() + dyn_bound(3) + widened();\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "join/local-guard fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  const unsigned bounds = LANG_IR_PROOF_INDEX_BOUNDS;
  const unsigned no_ovf = LANG_IR_PROOF_NO_SIGNED_OVERFLOW;
  check(count_proofs(irm, "overrun", LIR_ARRAY_GET, 0u) == 1 &&
            count_proofs(irm, "overrun", LIR_ARRAY_GET, bounds) == 0,
        "loop running past the array keeps its bounds check");
  check(count_proofs(irm, "diamond", LIR_ARRAY_GET, 0u) == 1 &&
            count_proofs(irm, "diamond", LIR_ARRAY_GET, bounds) == 0,
        "join with one out-of-bounds path keeps its bounds check");
  check(count_proofs(irm, "diamond_ok", LIR_ARRAY_GET, bounds) == 1,
        "join of two in-bounds constants proves the index");
  check(count_proofs(irm, "local_guard", LIR_ARRAY_GET, bounds) == 1,
        "local-vs-local guard proves the index");
  check(count_proofs(irm, "dyn_bound", LIR_ARRAY_GET, 0u) == 1 &&
            count_proofs(irm, "dyn_bound", LIR_ARRAY_GET, bounds) == 0,
        "unknown loop bound keeps the bounds check");
  check(count_proofs(irm, "dyn_bound", LIR_ADD, no_ovf) == 1,
        "i < n proves i + 1 cannot overflow");
  check(count_proofs(irm, "widened", LIR_ARRAY_GET, bounds) == 1,
        "signed remainder of a nonnegative counter proves the index");
  check(count_proofs(irm, "widened", LIR_ADD, no_ovf) == 1,
        "threshold-widened counter increment cannot overflow");
  check(count_proofs(irm, "widened", LIR_CALL_BUILTIN,
                     LANG_IR_PROOF_ASSERT_TRUE) == 1,
        "threshold widening keeps the exact loop exit value");
  lang_ir_module_free(irm);
}

static void test_range_proof_derived_nested_and_larray(void) {
  const char *src =
      "fn pick_loop(a: i32[8]) -> i32 {\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < 8 {\n"
      "    view i32 v = &a[i];\n"
      "    s = s + *v;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn pick_over(a: i32[8]) -> i32 {\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < 9 {\n"
      "    view i32 v = &a[i];\n"
      "    s = s + *v;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn nested_chain() -> i32 {\n"
      "  i32[16] a = [0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15];\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < 4 {\n"
      "    i32 j = 0;\n"
      "    while j < 4 {\n"
      "      i32 idx = i * 4 + j;\n"
      "      i32 scaled = idx * 2 + j * 4;\n"
      "      s = s + a[idx] + scaled;\n"
      "      j = j + 1;\n"
      "    }\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn nested_chain_bad() -> i32 {\n"
      "  i32[16] a = [0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0];\n"
      "  i32 s = 0;\n"
      "  i32 i = 0;\n"
      "  while i < 5 {\n"
      "    i32 j = 0;\n"
      "    while j < 4 {\n"
      "      i32 idx = i * 4 + j;\n"
      "      s = s + a[idx];\n"
      "      j = j + 1;\n"
      "    }\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "fn main() -> i32 {\n"
      "  i32[8] a = [1,2,3,4,5,6,7,8];\n"
      "  return pick_loop(a) + pick_over(a) + nested_chain() +\n"
      "         nested_chain_bad();\n"
      "}\n";
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  check(parse_check_lower(src, &irm, &issues) == 0 && irm != NULL,
        "derived/nested/larray range-proof fixture lowers");
  lang_ir_issues_free(&issues);
  if (irm == NULL) {
    return;
  }
  const unsigned bounds = LANG_IR_PROOF_INDEX_BOUNDS;
  const unsigned no_ovf = LANG_IR_PROOF_NO_SIGNED_OVERFLOW;
  int total_larray = 0;
  for (size_t fi = 0; fi < irm->n_funcs; fi++) {
    const LangIrFunction *fn = &irm->funcs[fi];
    LangIrRangeProof proof;
    check(lang_ir_range_proof_compute(irm, fn, &proof) == 0,
          "derived/nested/larray range proof computes");
    size_t larray = 0, larray_bounds = 0, gets = 0, get_bounds = 0;
    size_t mul_no_ovf = 0;
    for (size_t i = 0; i < proof.n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      uint8_t fl = proof.flags[i];
      if (in->op == LIR_LARRAY_ADDR) {
        larray++;
        if ((fl & bounds) != 0u) larray_bounds++;
      }
      if (in->op == LIR_ARRAY_GET) {
        gets++;
        if ((fl & bounds) != 0u) get_bounds++;
      }
      if (in->op == LIR_MUL && (fl & no_ovf) != 0u) {
        mul_no_ovf++;
      }
    }
    if (fn->name != NULL && strcmp(fn->name, "pick_loop") == 0) {
      check(larray == 1u && larray_bounds == 1u,
            "address-taken array element in a counted loop proves bounds");
      total_larray += (int)larray_bounds;
    } else if (fn->name != NULL && strcmp(fn->name, "pick_over") == 0) {
      check(larray == 1u && larray_bounds == 0u,
            "out-of-range address-taken array element keeps its bounds check");
    } else if (fn->name != NULL &&
               strcmp(fn->name, "nested_chain") == 0) {
      check(gets == 1u && get_bounds == 1u,
            "nested multiply-derived address scaling proves array bounds");
      check(mul_no_ovf >= 2u,
            "nested multiply-derived address scaling proves multiply safety");
    } else if (fn->name != NULL &&
               strcmp(fn->name, "nested_chain_bad") == 0) {
      check(gets == 1u && get_bounds == 0u,
            "out-of-range nested multiply-derived index keeps bounds check");
    }
    lang_ir_range_proof_free(&proof);
  }
  check(total_larray == 1, "LARRAY_ADDR range proof exercised");
  lang_ir_module_free(irm);
}

int main(void) {
  test_register_metadata();
  test_range_proof_joins_and_local_guards();
  test_manual_loop();
  test_spill_slot_size_and_forbid_spills();
  test_cfg_revalidation();
  test_lowered_programs();
  test_manual_misc_ops();
  test_range_proof_cfg_facts();
  test_range_proof_branch_refinement();
  test_range_proof_derived_nested_and_larray();
  test_malformed_and_unreachable();
  printf("test_ssa: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
