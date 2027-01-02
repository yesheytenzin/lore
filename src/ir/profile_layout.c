#include "profile.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct PgRawBlock {
  size_t start;
  size_t end;
  size_t logical;
  int has_label;
  uint32_t label;
  int transparent;
  uint32_t transparent_target;
  int transparent_ok;
} PgRawBlock;

typedef struct PgBlock {
  size_t start;
  size_t end;
  int has_label;
  uint32_t label;
  uint32_t key;
  LangIrOp term;
  int has_term;
  uint32_t target_label;
  uint32_t target_block;
  uint32_t fall_block;
  uint32_t succs[2];
  size_t n_succs;
  uint64_t weight;
  int known;
  uint64_t edge_w[2];
  int edge_explicit[2];
} PgBlock;

static int pg_instr_equal(const LangIrInstr *a, const LangIrInstr *b) {
  return a->op == b->op && a->type == b->type && a->a == b->a &&
         a->b == b->b && a->i64 == b->i64 && a->u64 == b->u64 &&
         a->f64 == b->f64 && a->line == b->line && a->col == b->col;
}

static uint64_t pg_sat_add(uint64_t a, uint64_t b) {
  if (a > UINT64_MAX - b) {
    return UINT64_MAX;
  }
  return a + b;
}

__extension__ typedef unsigned __int128 pg_u128;

/* Compute floor(a * b / d) without overflow for a,b,d > 0. */
static uint64_t pg_muldiv(uint64_t a, uint64_t b, uint64_t d) {
  if (d == 0u) {
    return 0u;
  }
  pg_u128 v = (pg_u128)a * (pg_u128)b / (pg_u128)d;
  if (v > (pg_u128)UINT64_MAX) {
    return UINT64_MAX;
  }
  return (uint64_t)v;
}

static void pg_issue(LangIrIssueList *issues, const char *code,
                     const char *fn, const char *fmt, ...) {
  if (issues == NULL) {
    return;
  }
  char msg[240];
  va_list ap;
  va_start(ap, fmt);
  (void)vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  (void)lang_ir_issue_add(issues, code, fn, SIZE_MAX, "%s", msg);
}

static uint32_t pg_find_label_block(const PgBlock *blocks, size_t n,
                                    uint32_t label) {
  for (size_t i = 0; i < n; i++) {
    if (blocks[i].has_label && blocks[i].label == label) {
      return (uint32_t)i;
    }
  }
  return LANG_IR_NO_INDEX;
}

static uint32_t pg_find_block_label(const PgBlock *blocks, size_t n,
                                    uint32_t label) {
  for (size_t i = 0; i < n; i++) {
    if (blocks[i].label == label) {
      return (uint32_t)i;
    }
  }
  return LANG_IR_NO_INDEX;
}

static int pg_build_blocks(LangIrFunction *fn, const LangIrProfileFunction *pf,
                           PgBlock **out_blocks, size_t *out_n,
                           uint32_t *out_next_label, LangIrIssueList *issues) {
  *out_blocks = NULL;
  *out_n = 0;
  if (out_next_label != NULL) {
    *out_next_label = fn->n_labels;
  }
  const char *fname = fn->name != NULL ? fn->name : "?";
  size_t n = fn->n_instrs;
  if (n == 0u) {
    pg_issue(issues, "E0372", fname,
             "IR profile has block counts for function with no instructions");
    return 1;
  }
  /* Raw starts: same basic-block split as the verifier/CFG builder. */
  size_t *starts = (size_t *)malloc((n + 1u) * sizeof(size_t));
  if (starts == NULL) {
    pg_issue(issues, "E0000", fname, "out of memory building layout blocks");
    return 1;
  }
  size_t ns = 0u;
  starts[ns++] = 0u;
  for (size_t i = 0u; i < n; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (in->op == LIR_LABEL && i > 0u && starts[ns - 1u] != i) {
      starts[ns++] = i;
    }
    int term = in->op == LIR_JMP || in->op == LIR_JZ ||
               in->op == LIR_JNZ || in->op == LIR_RET;
    if (term && i + 1u < n && starts[ns - 1u] != i + 1u) {
      starts[ns++] = i + 1u;
    }
  }
  PgRawBlock *raw = (PgRawBlock *)calloc(ns, sizeof(PgRawBlock));
  if (raw == NULL) {
    free(starts);
    pg_issue(issues, "E0000", fname, "out of memory building layout blocks");
    return 1;
  }
  for (size_t r = 0u; r < ns; r++) {
    raw[r].start = starts[r];
    raw[r].end = r + 1u < ns ? starts[r + 1u] : n;
    raw[r].logical = LANG_IR_NO_INDEX;
    raw[r].transparent_target = LANG_IR_NO_INDEX;
    if (raw[r].start < raw[r].end &&
        fn->instrs[raw[r].start].op == LIR_LABEL) {
      raw[r].has_label = 1;
      raw[r].label = fn->instrs[raw[r].start].a;
    }
  }
  free(starts);
  /* Fold compiler-inserted transparent fallthrough trampolines: an unlabeled
   * block consisting of one JMP immediately after a conditional branch. The
   * emitter re-creates them only when layout needs an out-of-line fallthrough
   * jump, making layout idempotent. */
  for (size_t r = 1u; r < ns; r++) {
    PgRawBlock *pr = &raw[r - 1u];
    PgRawBlock *br = &raw[r];
    if (pr->transparent || br->has_label || br->end != br->start + 1u ||
        fn->instrs[br->start].op != LIR_JMP) {
      continue;
    }
    LangIrInstr *last = &fn->instrs[pr->end - 1u];
    if (last->op != LIR_JZ && last->op != LIR_JNZ) {
      continue;
    }
    br->transparent = 1;
    br->transparent_target = fn->instrs[br->start].a;
  }
  size_t nb = 0u;
  for (size_t r = 0u; r < ns; r++) {
    if (!raw[r].transparent) {
      raw[r].logical = nb++;
    }
  }
  PgBlock *blocks = (PgBlock *)calloc(nb == 0u ? 1u : nb, sizeof(PgBlock));
  if (blocks == NULL) {
    free(raw);
    pg_issue(issues, "E0000", fname, "out of memory building layout blocks");
    return 1;
  }
  size_t li = 0u;
  for (size_t r = 0u; r < ns; r++) {
    if (raw[r].transparent) {
      continue;
    }
    PgBlock *b = &blocks[li];
    b->start = raw[r].start;
    b->end = raw[r].end;
    b->has_label = (int)raw[r].has_label;
    b->label = raw[r].has_label ? raw[r].label : LANG_IR_NO_INDEX;
    b->term = LIR_NOP;
    b->target_label = LANG_IR_NO_INDEX;
    b->target_block = LANG_IR_NO_INDEX;
    b->fall_block = LANG_IR_NO_INDEX;
    b->n_succs = 0u;
    if (b->end > b->start) {
      const LangIrInstr *last = &fn->instrs[b->end - 1u];
      if (last->op == LIR_JMP || last->op == LIR_JZ ||
          last->op == LIR_JNZ || last->op == LIR_RET) {
        b->has_term = 1;
        b->term = last->op;
        if (last->op != LIR_RET) {
          b->target_label = last->a;
        }
      }
    }
    raw[r].logical = li;
    li++;
  }
  /* Assign fresh deterministic labels to every unlabeled logical block
   * (including the entry block). Instrumentation uses the same algorithm so
   * edge-profile keys match the pre-layout IR. */
  uint32_t next_label = fn->n_labels;
  for (size_t i = 0u; i < nb; i++) {
    if (!blocks[i].has_label) {
      blocks[i].label = next_label++;
    }
    blocks[i].key = blocks[i].label;
  }
  if (out_next_label != NULL) {
    *out_next_label = next_label;
  }
  /* Resolve labels/targets/fallthroughs. */
  for (size_t r = 0u; r < ns; r++) {
    if (raw[r].transparent) {
      continue;
    }
    PgBlock *b = &blocks[raw[r].logical];
    if (b->has_term && b->term != LIR_RET) {
      uint32_t tb = pg_find_label_block(blocks, nb, b->target_label);
      if (tb == LANG_IR_NO_INDEX) {
        uint32_t bad = b->target_label;
        free(blocks);
        free(raw);
        pg_issue(issues, "E0000", fname,
                 "layout found undefined jump target L%u", (unsigned)bad);
        return 1;
      }
      b->target_block = tb;
    }
    int cond = b->has_term && (b->term == LIR_JZ || b->term == LIR_JNZ);
    int jmp = b->has_term && b->term == LIR_JMP;
    int ret = b->has_term && b->term == LIR_RET;
    if (cond) {
      size_t nr = r + 1u;
      if (nr < ns && raw[nr].transparent) {
        uint32_t fb =
            pg_find_label_block(blocks, nb, raw[nr].transparent_target);
        if (fb == LANG_IR_NO_INDEX) {
          uint32_t bad = raw[nr].transparent_target;
          free(blocks);
          free(raw);
          pg_issue(issues, "E0000", fname,
                   "layout found undefined fallthrough target L%u",
                   (unsigned)bad);
          return 1;
        }
        b->fall_block = fb;
      } else if (nr < ns) {
        b->fall_block = (uint32_t)raw[nr].logical;
      }
    } else if (!jmp && !ret) {
      if (r + 1u < ns) {
        b->fall_block = (uint32_t)raw[r + 1u].logical;
      }
    }
    if (jmp) {
      b->succs[0] = b->target_block;
      b->n_succs = 1u;
    } else if (cond) {
      b->succs[0] = b->target_block;
      b->n_succs = 1u;
      if (b->fall_block != LANG_IR_NO_INDEX &&
          b->fall_block != b->target_block) {
        b->succs[1] = b->fall_block;
        b->n_succs = 2u;
      }
    } else if (!ret) {
      if (b->fall_block != LANG_IR_NO_INDEX) {
        b->succs[0] = b->fall_block;
        b->n_succs = 1u;
      }
    }
  }
  free(raw);
  /* Validate profile counts against logical blocks. */
  if (pf->has_entry) {
    blocks[0].weight = pf->entry_count;
    blocks[0].known = 1;
  }
  for (size_t pi = 0u; pi < pf->n_blocks; pi++) {
    uint32_t bid =
        pg_find_block_label(blocks, nb, pf->blocks[pi].label);
    if (bid == LANG_IR_NO_INDEX) {
      free(blocks);
      pg_issue(issues, "E0372", fname,
               "IR profile references unknown block L%u",
               (unsigned)pf->blocks[pi].label);
      return 1;
    }
    if (blocks[bid].known) {
      free(blocks);
      pg_issue(issues, "E0372", fname,
               "IR profile specifies duplicate count for block L%u",
               (unsigned)pf->blocks[pi].label);
      return 1;
    }
    blocks[bid].weight = pf->blocks[pi].count;
    blocks[bid].known = 1;
  }
  for (size_t ei = 0u; ei < pf->n_edges; ei++) {
    uint32_t from = pf->edges[ei].from;
    uint32_t to = pf->edges[ei].to;
    uint32_t fb = pg_find_block_label(blocks, nb, from);
    if (fb == LANG_IR_NO_INDEX) {
      free(blocks);
      pg_issue(issues, "E0372", fname,
               "IR profile references unknown edge source block L%u",
               (unsigned)from);
      return 1;
    }
    uint32_t tb = pg_find_block_label(blocks, nb, to);
    if (tb == LANG_IR_NO_INDEX) {
      free(blocks);
      pg_issue(issues, "E0372", fname,
               "IR profile references unknown edge target block L%u",
               (unsigned)to);
      return 1;
    }
    int found = 0;
    for (size_t e = 0u; e < blocks[fb].n_succs; e++) {
      if (blocks[fb].succs[e] == tb) {
        if (blocks[fb].edge_explicit[e]) {
          free(blocks);
          pg_issue(issues, "E0372", fname,
                   "IR profile specifies duplicate edge L%u -> L%u",
                   (unsigned)from, (unsigned)to);
          return 1;
        }
        blocks[fb].edge_explicit[e] = 1;
        blocks[fb].edge_w[e] = pf->edges[ei].count;
        found = 1;
        break;
      }
    }
    if (!found) {
      free(blocks);
      pg_issue(issues, "E0372", fname,
               "IR profile edge L%u -> L%u is not a control-flow edge",
               (unsigned)from, (unsigned)to);
      return 1;
    }
  }
  *out_blocks = blocks;
  *out_n = nb;
  return 0;
}

static void pg_distribute_edges(PgBlock *blocks, size_t nb,
                                int *out_changed) {
  for (size_t i = 0u; i < nb; i++) {
    PgBlock *b = &blocks[i];
    uint64_t old0 = b->edge_w[0];
    uint64_t old1 = b->edge_w[1];
    if (b->n_succs == 0u) {
      b->edge_w[0] = 0u;
      b->edge_w[1] = 0u;
    } else if (!b->known) {
      for (size_t e = 0u; e < 2u; e++) {
        if (!b->edge_explicit[e]) {
          b->edge_w[e] = 0u;
        }
      }
    } else if (b->n_succs == 1u) {
      if (!b->edge_explicit[0]) {
        b->edge_w[0] = b->weight;
      }
      b->edge_w[1] = 0u;
    } else if (b->edge_explicit[0] && b->edge_explicit[1]) {
      /* Both branch edges are profile-specified; keep exact counts. */
    } else if (b->edge_explicit[0]) {
      uint64_t e0 = b->edge_w[0];
      b->edge_w[1] = b->weight >= e0 ? b->weight - e0 : 0u;
    } else if (b->edge_explicit[1]) {
      uint64_t e1 = b->edge_w[1];
      b->edge_w[0] = b->weight >= e1 ? b->weight - e1 : 0u;
    } else {
      uint64_t wa =
          blocks[b->succs[0]].known ? blocks[b->succs[0]].weight : 0u;
      uint64_t wb =
          blocks[b->succs[1]].known ? blocks[b->succs[1]].weight : 0u;
      uint64_t sum = pg_sat_add(wa, wb);
      if (sum > 0u) {
        uint64_t e0 = pg_muldiv(b->weight, wa, sum);
        b->edge_w[0] = e0;
        b->edge_w[1] = b->weight >= e0 ? b->weight - e0 : 0u;
      } else {
        uint64_t e0 = b->weight / 2u;
        b->edge_w[0] = e0;
        b->edge_w[1] = b->weight - e0;
      }
    }
    if (out_changed != NULL &&
        (b->edge_w[0] != old0 || b->edge_w[1] != old1)) {
      *out_changed = 1;
    }
  }
}

static void pg_propagate_weights(PgBlock *blocks, size_t nb,
                                 size_t *out_weighted_edges) {
  for (int iter = 0; iter < 16; iter++) {
    int changed = 0;
    pg_distribute_edges(blocks, nb, &changed);
    /* Flow-conservation propagation into unknown blocks from known or
     * explicitly profiled edge sources. */
    for (size_t j = 0u; j < nb; j++) {
      if (blocks[j].known) {
        continue;
      }
      uint64_t incoming = 0u;
      for (size_t i = 0u; i < nb; i++) {
        if (i == j) {
          continue;
        }
        const PgBlock *pi = &blocks[i];
        int has_flow = pi->known || pi->edge_explicit[0] ||
                       pi->edge_explicit[1];
        if (!has_flow) {
          continue;
        }
        for (size_t e = 0u; e < pi->n_succs; e++) {
          if (pi->succs[e] == (uint32_t)j) {
            incoming = pg_sat_add(incoming, pi->edge_w[e]);
          }
        }
      }
      if (incoming > 0u) {
        blocks[j].weight = incoming;
        blocks[j].known = 1;
        changed = 1;
      }
    }
    if (!changed) {
      break;
    }
  }
  pg_distribute_edges(blocks, nb, NULL);
  size_t weighted = 0u;
  for (size_t i = 0u; i < nb; i++) {
    for (size_t e = 0u; e < blocks[i].n_succs; e++) {
      if (blocks[i].edge_w[e] > 0u) {
        weighted++;
      }
    }
  }
  if (out_weighted_edges != NULL) {
    *out_weighted_edges = weighted;
  }
}

static int pg_pick_next(const PgBlock *blocks,
                        const unsigned char *placed, uint32_t cur) {
  int best = -1;
  uint64_t bestw = 0u;
  const PgBlock *b = &blocks[cur];
  for (size_t e = 0u; e < b->n_succs; e++) {
    uint32_t s = b->succs[e];
    if (placed[s]) {
      continue;
    }
    uint64_t w = b->edge_w[e];
    if (best < 0 || w > bestw ||
        (w == bestw && blocks[s].key < blocks[best].key)) {
      best = (int)s;
      bestw = w;
    }
  }
  return best;
}

static int pg_best_seed(const PgBlock *blocks, size_t nb,
                        const unsigned char *placed) {
  int best = -1;
  for (size_t i = 0u; i < nb; i++) {
    if (placed[i]) {
      continue;
    }
    if (best < 0 || blocks[i].weight > blocks[best].weight ||
        (blocks[i].weight == blocks[best].weight &&
         blocks[i].key < blocks[best].key)) {
      best = (int)i;
    }
  }
  return best;
}

typedef struct PgOut {
  LangIrInstr *items;
  size_t count;
  size_t cap;
} PgOut;

static int pg_out_push(PgOut *o, const LangIrInstr *in) {
  if (o->count == o->cap) {
    size_t nc = o->cap == 0u ? 64u : o->cap * 2u;
    if (nc > SIZE_MAX / sizeof(LangIrInstr)) {
      return -1;
    }
    LangIrInstr *grown =
        (LangIrInstr *)realloc(o->items, nc * sizeof(LangIrInstr));
    if (grown == NULL) {
      return -1;
    }
    o->items = grown;
    o->cap = nc;
  }
  o->items[o->count++] = *in;
  return 0;
}

static void pg_make_jmp(uint32_t label, const LangIrInstr *tmpl,
                        LangIrInstr *out) {
  memset(out, 0, sizeof(*out));
  out->op = LIR_JMP;
  out->type = LANG_IR_NO_INDEX;
  out->a = label;
  out->b = LANG_IR_NO_INDEX;
  out->line = tmpl != NULL ? tmpl->line : 0u;
  out->col = tmpl != NULL ? tmpl->col : 0u;
}

static int pg_layout_function(LangIrFunction *fn, const LangIrProfileFunction *pf,
                              LangIrIssueList *issues,
                              LangIrOptimizeStats *st) {
  const char *fname = fn->name != NULL ? fn->name : "?";
  PgBlock *blocks = NULL;
  size_t nb = 0u;
  uint32_t next_label = fn->n_labels;
  if (pg_build_blocks(fn, pf, &blocks, &nb, &next_label, issues) != 0) {
    return 1;
  }
  if (nb == 0u) {
    free(blocks);
    return 0;
  }
  size_t weighted_edges = 0u;
  pg_propagate_weights(blocks, nb, &weighted_edges);

  uint32_t *order = (uint32_t *)malloc(nb * sizeof(uint32_t));
  unsigned char *placed = (unsigned char *)calloc(nb, 1u);
  if (order == NULL || placed == NULL) {
    free(order);
    free(placed);
    free(blocks);
    pg_issue(issues, "E0000", fname, "out of memory in profile layout");
    return 1;
  }
  size_t len = 0u;
  order[len++] = 0u;
  placed[0] = 1u;
  while (len < nb) {
    int next = pg_pick_next(blocks, placed, order[len - 1u]);
    if (next < 0) {
      next = pg_best_seed(blocks, nb, placed);
      if (next < 0) {
        break;
      }
    }
    order[len++] = (uint32_t)next;
    placed[next] = 1u;
  }
  if (len != nb) {
    free(order);
    free(placed);
    free(blocks);
    pg_issue(issues, "E0000", fname, "profile layout failed to order blocks");
    return 1;
  }
  size_t blocks_reordered = 0u;
  for (size_t i = 0u; i < nb; i++) {
    if (order[i] != (uint32_t)i) {
      blocks_reordered++;
    }
  }
  size_t jumps_added = 0u;
  size_t branches_inverted = 0u;
  size_t fallthroughs_selected = 0u;
  size_t hot_blocks = 0u;
  size_t cold_blocks = 0u;
  for (size_t i = 0u; i < nb; i++) {
    if (blocks[i].weight > 0u) {
      hot_blocks++;
    } else {
      cold_blocks++;
    }
  }
  PgOut out;
  memset(&out, 0, sizeof(out));
  int oom = 0;
  for (size_t oi = 0u; oi < nb && !oom; oi++) {
    uint32_t bi = order[oi];
    PgBlock *b = &blocks[bi];
    uint32_t next_b = oi + 1u < nb ? order[oi + 1u] : LANG_IR_NO_INDEX;
    if (!b->has_label) {
      LangIrInstr lab;
      memset(&lab, 0, sizeof(lab));
      lab.op = LIR_LABEL;
      lab.type = LANG_IR_NO_INDEX;
      lab.a = b->label;
      lab.b = LANG_IR_NO_INDEX;
      if (b->end > b->start) {
        lab.line = fn->instrs[b->start].line;
        lab.col = fn->instrs[b->start].col;
      }
      oom = pg_out_push(&out, &lab) != 0;
    }
    /* Copy the block body. */
    for (size_t ii = b->start; ii < b->end && !oom; ii++) {
      oom = pg_out_push(&out, &fn->instrs[ii]) != 0;
    }
    if (oom) {
      break;
    }
    int cond = b->has_term && (b->term == LIR_JZ || b->term == LIR_JNZ);
    int ret = b->has_term && b->term == LIR_RET;
    int jmp = b->has_term && b->term == LIR_JMP;
    int fallthrough_successor = 0;
    if (cond) {
      LangIrInstr *term = &out.items[out.count - 1u];
      uint32_t fb = b->fall_block;
      uint32_t tb = b->target_block;
      if (fb != LANG_IR_NO_INDEX && next_b == fb) {
        /* Branch target remains explicit; the fallthrough edge is selected. */
        fallthrough_successor = 1;
      } else if (fb != LANG_IR_NO_INDEX && tb != LANG_IR_NO_INDEX &&
                 next_b == tb && fb != tb) {
        LangIrOp old_op = term->op;
        uint32_t old_target = term->a;
        term->op = old_op == LIR_JZ ? LIR_JNZ : LIR_JZ;
        term->a = blocks[fb].label;
        if (old_op != term->op || old_target != term->a) {
          branches_inverted++;
        }
        fallthrough_successor = 1;
      } else if (fb != LANG_IR_NO_INDEX && fb != next_b) {
        LangIrInstr j;
        pg_make_jmp(blocks[fb].label, term, &j);
        oom = pg_out_push(&out, &j) != 0;
        jumps_added++;
      }
    } else if (!b->has_term && !ret && !jmp) {
      uint32_t fb = b->fall_block;
      if (fb != LANG_IR_NO_INDEX) {
        if (next_b != fb) {
          LangIrInstr tmpl = out.items[out.count - 1u];
          LangIrInstr j;
          pg_make_jmp(blocks[fb].label, &tmpl, &j);
          oom = pg_out_push(&out, &j) != 0;
          jumps_added++;
        } else {
          fallthrough_successor = 1;
        }
      }
    }
    if (fallthrough_successor) {
      fallthroughs_selected++;
    }
  }
  free(order);
  free(placed);
  if (oom) {
    free(out.items);
    free(blocks);
    pg_issue(issues, "E0000", fname, "out of memory in profile layout");
    return 1;
  }
  int changed = out.count != fn->n_instrs;
  if (!changed) {
    for (size_t i = 0u; i < fn->n_instrs; i++) {
      if (!pg_instr_equal(&out.items[i], &fn->instrs[i])) {
        changed = 1;
        break;
      }
    }
  }
  if (changed) {
    free(fn->instrs);
    fn->instrs = out.items;
    fn->n_instrs = out.count;
    fn->n_labels = next_label;
    if (st != NULL) {
      st->pg_layout_functions++;
      st->pg_layout_blocks_reordered += blocks_reordered;
      st->pg_layout_jumps_added += jumps_added;
      st->pg_layout_branches_inverted += branches_inverted;
      st->pg_layout_fallthroughs_selected += fallthroughs_selected;
      st->pg_layout_hot_blocks += hot_blocks;
      st->pg_layout_cold_blocks += cold_blocks;
      st->pg_layout_branch_weights += weighted_edges;
      st->pg_layout_profile_blocks +=
          (pf->has_entry ? 1u : 0u) + pf->n_blocks;
      st->pg_layout_profile_edges += pf->n_edges;
      st->pg_layout_profile_calls += pf->n_calls;
    }
  } else {
    free(out.items);
  }
  free(blocks);
  return 0;
}

static const LangIrProfileFunction *pg_find_profile_func(
    const LangIrProfile *profile, const char *name) {
  if (profile == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0u; i < profile->n_funcs; i++) {
    const LangIrProfileFunction *pf = &profile->funcs[i];
    if (pf->name != NULL && strcmp(pf->name, name) == 0) {
      return pf;
    }
  }
  return NULL;
}

static uint64_t pg_function_call_weight(const LangIrProfile *profile,
                                        const char *name) {
  uint64_t total = 0u;
  for (size_t fi = 0u; fi < profile->n_funcs; fi++) {
    const LangIrProfileFunction *pf = &profile->funcs[fi];
    for (size_t ci = 0u; ci < pf->n_calls; ci++) {
      if (pf->calls[ci].callee != NULL && name != NULL &&
          strcmp(pf->calls[ci].callee, name) == 0) {
        total = pg_sat_add(total, pf->calls[ci].count);
      }
    }
  }
  return total;
}

static int pg_reorder_functions(LangIrModule *mod,
                                const LangIrProfile *profile,
                                LangIrIssueList *issues,
                                LangIrOptimizeStats *stats) {
  size_t nf = mod->n_funcs;
  if (nf <= 1u) {
    return 0;
  }
  uint64_t *weights = (uint64_t *)calloc(nf, sizeof(uint64_t));
  size_t *perm = (size_t *)malloc(nf * sizeof(size_t));
  size_t *map = (size_t *)malloc(nf * sizeof(size_t));
  if (weights == NULL || perm == NULL || map == NULL) {
    free(weights);
    free(perm);
    free(map);
    pg_issue(issues, "E0000", NULL,
             "out of memory reordering functions from profile");
    return 1;
  }
  for (size_t i = 0u; i < nf; i++) {
    const LangIrFunction *fn = &mod->funcs[i];
    const LangIrProfileFunction *pf =
        pg_find_profile_func(profile, fn->name);
    uint64_t weight = 0u;
    if (pf != NULL && pf->has_entry) {
      weight = pf->entry_count;
    } else {
      uint64_t calls = pg_function_call_weight(profile, fn->name);
      if (calls > 0u) {
        weight = calls;
      } else if (pf != NULL) {
        for (size_t bi = 0u; bi < pf->n_blocks; bi++) {
          weight = pg_sat_add(weight, pf->blocks[bi].count);
        }
        for (size_t ei = 0u; ei < pf->n_edges; ei++) {
          weight = pg_sat_add(weight, pf->edges[ei].count);
        }
      }
    }
    weights[i] = weight;
    perm[i] = i;
  }
  /* Stable descending-weight order (ties keep current module order). */
  for (size_t i = 1u; i < nf; i++) {
    size_t key = perm[i];
    size_t j = i;
    while (j > 0u && weights[perm[j - 1u]] < weights[key]) {
      perm[j] = perm[j - 1u];
      j--;
    }
    perm[j] = key;
  }
  int changed = 0;
  for (size_t i = 0u; i < nf; i++) {
    map[perm[i]] = i;
    if (perm[i] != i) {
      changed = 1;
    }
  }
  if (!changed) {
    free(weights);
    free(perm);
    free(map);
    return 0;
  }
  LangIrFunction *nfns =
      (LangIrFunction *)calloc(nf, sizeof(LangIrFunction));
  if (nfns == NULL) {
    free(weights);
    free(perm);
    free(map);
    pg_issue(issues, "E0000", NULL,
             "out of memory reordering functions from profile");
    return 1;
  }
  for (size_t newi = 0u; newi < nf; newi++) {
    nfns[newi] = mod->funcs[perm[newi]];
  }
  free(mod->funcs);
  mod->funcs = nfns;
  mod->n_funcs = nf;
  mod->cap_funcs = nf;
  if (mod->has_init && (size_t)mod->init_func < nf) {
    mod->init_func = (uint32_t)map[mod->init_func];
  }
  for (size_t fi = 0u; fi < nf; fi++) {
    LangIrFunction *fn = &mod->funcs[fi];
    for (size_t ii = 0u; ii < fn->n_instrs; ii++) {
      LangIrInstr *in = &fn->instrs[ii];
      if (in->op == LIR_CALL || in->op == LIR_FN_ADDR) {
        if ((size_t)in->a >= nf) {
          free(weights);
          free(perm);
          free(map);
          pg_issue(issues, "E0000", fn->name,
                   "function reorder found out-of-range function index %u",
                   (unsigned)in->a);
          return 1;
        }
        in->a = (uint32_t)map[in->a];
      }
    }
  }
  size_t moved = 0u;
  for (size_t i = 0u; i < nf; i++) {
    if (map[i] != i) {
      moved++;
    }
  }
  if (stats != NULL) {
    stats->pg_layout_function_reorders += moved;
  }
  free(weights);
  free(perm);
  free(map);
  return 0;
}

int lang_ir_profile_layout_module(LangIrModule *mod,
                                  const LangIrProfile *profile,
                                  LangIrIssueList *issues,
                                  LangIrOptimizeStats *stats) {
  if (mod == NULL || profile == NULL) {
    return 0;
  }
  /* Validate every target function/label/edge/call before mutating anything. */
  for (size_t fi = 0u; fi < profile->n_funcs; fi++) {
    const LangIrProfileFunction *pf = &profile->funcs[fi];
    size_t matches = 0u;
    size_t match_idx = 0u;
    for (size_t mi = 0u; mi < mod->n_funcs; mi++) {
      const LangIrFunction *fn = &mod->funcs[mi];
      if (fn->name != NULL && pf->name != NULL &&
          strcmp(fn->name, pf->name) == 0) {
        matches++;
        match_idx = mi;
      }
    }
    if (matches == 0u) {
      pg_issue(issues, "E0372", pf->name,
               "IR profile references unknown function '%s'", pf->name);
      return 1;
    }
    if (matches > 1u) {
      pg_issue(issues, "E0372", pf->name,
               "IR profile function '%s' is ambiguous", pf->name);
      return 1;
    }
    const LangIrFunction *fn = &mod->funcs[match_idx];
    if (fn->is_extern) {
      pg_issue(issues, "E0372", pf->name,
               "IR profile references extern function '%s'", pf->name);
      return 1;
    }
    if (pf->has_entry && fn->n_instrs == 0u) {
      pg_issue(issues, "E0372", pf->name,
               "IR profile references empty function '%s'", pf->name);
      return 1;
    }
    for (size_t ci = 0u; ci < pf->n_calls; ci++) {
      const char *callee = pf->calls[ci].callee;
      int found = 0;
      for (size_t mi = 0u; mi < mod->n_funcs; mi++) {
        if (mod->funcs[mi].name != NULL && callee != NULL &&
            strcmp(mod->funcs[mi].name, callee) == 0) {
          found = 1;
          break;
        }
      }
      if (!found) {
        pg_issue(issues, "E0372", pf->name,
                 "IR profile calls unknown function '%s' in '%s'",
                 callee != NULL ? callee : "", pf->name);
        return 1;
      }
      int called = 0;
      for (size_t ii = 0u; ii < fn->n_instrs; ii++) {
        const LangIrInstr *in = &fn->instrs[ii];
        if (in->op == LIR_CALL && (size_t)in->a < mod->n_funcs &&
            mod->funcs[in->a].name != NULL && callee != NULL &&
            strcmp(mod->funcs[in->a].name, callee) == 0) {
          called = 1;
          break;
        }
      }
      if (!called) {
        pg_issue(issues, "E0372", pf->name,
                 "IR profile references call to '%s' not present in "
                 "function '%s'",
                 callee != NULL ? callee : "", pf->name);
        return 1;
      }
    }
    PgBlock *tmp = NULL;
    size_t ntmp = 0u;
    uint32_t next_tmp = fn->n_labels;
    if (pg_build_blocks(&mod->funcs[match_idx], pf, &tmp, &ntmp, &next_tmp,
                        issues) != 0) {
      free(tmp);
      return 1;
    }
    free(tmp);
  }
  for (size_t fi = 0u; fi < profile->n_funcs; fi++) {
    const LangIrProfileFunction *pf = &profile->funcs[fi];
    size_t match_idx = SIZE_MAX;
    for (size_t mi = 0u; mi < mod->n_funcs; mi++) {
      LangIrFunction *fn = &mod->funcs[mi];
      if (fn->name != NULL && pf->name != NULL &&
          strcmp(fn->name, pf->name) == 0) {
        match_idx = mi;
        break;
      }
    }
    if (match_idx == SIZE_MAX) {
      continue;
    }
    if (pg_layout_function(&mod->funcs[match_idx], pf, issues, stats) != 0) {
      return 1;
    }
  }
  if (pg_reorder_functions(mod, profile, issues, stats) != 0) {
    return 1;
  }
  return 0;
}
