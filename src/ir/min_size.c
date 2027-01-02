#include "min_size.h"

#include "verify.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------------- */
/* Small helpers                                                          */
/* ---------------------------------------------------------------------- */

static void *ms_calloc(size_t count, size_t size) {
  if (count == 0u || size == 0u) {
    return NULL;
  }
  if (count > SIZE_MAX / size) {
    return NULL;
  }
  return calloc(count, size);
}

static void *ms_malloc(size_t count, size_t size) {
  if (count == 0u || size == 0u) {
    return NULL;
  }
  if (count > SIZE_MAX / size) {
    return NULL;
  }
  return malloc(count * size);
}

static void ms_issue_oom(LangIrIssueList *issues) {
  (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                          "out of memory in min-size pass");
}

static void ms_issue_internal(LangIrIssueList *issues, const char *what) {
  (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                          "min-size pass internal error: %s", what);
}

/* Sum instructions across all functions with overflow checking. Returns 0
 * on success and 1 if the total cannot be represented in size_t. */
static int count_module_instrs(const LangIrModule *mod, size_t *out) {
  size_t total = 0u;
  for (size_t i = 0; i < mod->n_funcs; i++) {
    if (mod->funcs[i].n_instrs > SIZE_MAX - total) {
      return 1;
    }
    total += mod->funcs[i].n_instrs;
  }
  *out = total;
  return 0;
}

static void free_function_contents(LangIrFunction *fn) {
  free(fn->name);
  free(fn->param_types);
  for (size_t i = 0; i < fn->n_locals; i++) {
    free(fn->locals[i].name);
  }
  free(fn->locals);
  free(fn->instrs);
  memset(fn, 0, sizeof(*fn));
}

/* Release a non-primitive type entry's owned names/arrays. `t` itself is
 * not freed (the type table owns the storage). */
static void free_type_contents(LangIrType *t) {
  if (t == NULL) {
    return;
  }
  free(t->name);
  t->name = NULL;
  for (uint32_t f = 0; f < t->n_fields; f++) {
    free(t->fields[f].name);
  }
  free(t->fields);
  t->fields = NULL;
  free(t->field_offsets);
  t->field_offsets = NULL;
  free(t->native_fields);
  t->native_fields = NULL;
  t->native_valid = 0u;
  t->n_fields = 0u;
  for (uint32_t v = 0; v < t->n_variants; v++) {
    free(t->variants[v].name);
    free(t->variants[v].payload_types);
  }
  free(t->variants);
  t->variants = NULL;
  t->n_variants = 0u;
  free(t->fn_params);
  t->fn_params = NULL;
  t->n_fn_params = 0u;
}

static int count_module_locals(const LangIrModule *mod, size_t *out) {
  size_t total = 0u;
  for (size_t i = 0; i < mod->n_funcs; i++) {
    if (mod->funcs[i].n_locals > SIZE_MAX - total) {
      return 1;
    }
    total += mod->funcs[i].n_locals;
  }
  *out = total;
  return 0;
}

static int find_main_index(const LangIrModule *mod, uint32_t *out) {
  for (size_t i = 0; i < mod->n_funcs; i++) {
    const LangIrFunction *fn = &mod->funcs[i];
    if (!fn->is_extern && fn->name != NULL && strcmp(fn->name, "main") == 0) {
      *out = (uint32_t)i;
      return 1;
    }
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Reachability / function GC                                             */
/* ---------------------------------------------------------------------- */

static int mark_reachable(const LangIrModule *mod, uint8_t *live_func,
                          size_t *queue, uint32_t main_idx,
                          LangIrIssueList *issues) {
  size_t nf = mod->n_funcs;
  size_t qhead = 0u;
  size_t qtail = 0u;

  live_func[main_idx] = 1u;
  queue[qtail++] = (size_t)main_idx;
  if (mod->has_init) {
    if ((size_t)mod->init_func >= nf ||
        mod->funcs[mod->init_func].is_extern) {
      ms_issue_internal(issues, "invalid init function");
      return 1;
    }
    if (!live_func[mod->init_func]) {
      live_func[mod->init_func] = 1u;
      queue[qtail++] = (size_t)mod->init_func;
    }
  }

  while (qhead < qtail) {
    size_t fi = queue[qhead++];
    const LangIrFunction *fn = &mod->funcs[fi];
    for (size_t i = 0; i < fn->n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (in->op != LIR_CALL && in->op != LIR_FN_ADDR) {
        continue;
      }
      if ((size_t)in->a >= nf) {
        ms_issue_internal(issues, in->op == LIR_CALL
                                      ? "call target out of range"
                                      : "function address target out of range");
        return 1;
      }
      if (!live_func[in->a]) {
        live_func[in->a] = 1u;
        queue[qtail++] = (size_t)in->a;
      }
    }
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Dead globals                                                           */
/* ---------------------------------------------------------------------- */

/* ---------------------------------------------------------------------- */
/* Within-function unreachable blocks                                    */
/* ---------------------------------------------------------------------- */

/* Deterministically drop instructions not reachable from instruction 0 in a
 * function's CFG. Every jump target must be a LIR_LABEL instruction; keeping
 * the original relative order of reachable instructions and densely
 * renumbering surviving labels preserves verifier validity and semantics. */
static int phase_unreachable_blocks(LangIrModule *mod,
                                    LangIrIssueList *issues) {
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern || fn->n_instrs == 0u) {
      continue;
    }
    size_t n = fn->n_instrs;
    size_t nl = (size_t)fn->n_labels;
    size_t *label_pos = (size_t *)ms_malloc(nl == 0u ? 1u : nl,
                                            sizeof(size_t));
    uint8_t *reach = (uint8_t *)ms_calloc(n, sizeof(uint8_t));
    size_t *queue = (size_t *)ms_malloc(n, sizeof(size_t));
    if (label_pos == NULL || reach == NULL || queue == NULL) {
      free(label_pos);
      free(reach);
      free(queue);
      ms_issue_oom(issues);
      return 1;
    }
    for (size_t l = 0; l < nl; l++) {
      label_pos[l] = SIZE_MAX;
    }
    for (size_t i = 0; i < n; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (in->op == LIR_LABEL) {
        if ((size_t)in->a >= nl || label_pos[in->a] != SIZE_MAX) {
          free(label_pos);
          free(reach);
          free(queue);
          ms_issue_internal(issues, "invalid label definition");
          return 1;
        }
        label_pos[in->a] = i;
      }
    }

    size_t qhead = 0u;
    size_t qtail = 0u;
    reach[0] = 1u;
    queue[qtail++] = 0u;
    int failed = 0;
    while (qhead < qtail && !failed) {
      size_t pos = queue[qhead++];
      const LangIrInstr *in = &fn->instrs[pos];
      if (in->op == LIR_JMP || in->op == LIR_JZ || in->op == LIR_JNZ) {
        if ((size_t)in->a >= nl || label_pos[in->a] == SIZE_MAX) {
          failed = 1;
          break;
        }
        size_t target = label_pos[in->a];
        if (!reach[target]) {
          reach[target] = 1u;
          queue[qtail++] = target;
        }
      }
      if (in->op == LIR_JMP || in->op == LIR_RET) {
        continue;
      }
      if (in->op == LIR_JZ || in->op == LIR_JNZ) {
        if (pos + 1u >= n) {
          failed = 1;
          break;
        }
        if (!reach[pos + 1u]) {
          reach[pos + 1u] = 1u;
          queue[qtail++] = pos + 1u;
        }
        continue;
      }
      if (pos + 1u >= n) {
        failed = 1;
        break;
      }
      if (!reach[pos + 1u]) {
        reach[pos + 1u] = 1u;
        queue[qtail++] = pos + 1u;
      }
    }
    if (failed) {
      free(label_pos);
      free(reach);
      free(queue);
      ms_issue_internal(issues, "malformed control flow in function");
      return 1;
    }

    size_t kept_count = 0u;
    for (size_t i = 0; i < n; i++) {
      if (reach[i]) {
        kept_count++;
      }
    }
    if (kept_count == n) {
      free(label_pos);
      free(reach);
      free(queue);
      continue;
    }

    uint32_t *label_map = (uint32_t *)ms_malloc(nl == 0u ? 1u : nl,
                                                sizeof(uint32_t));
    if (label_map == NULL) {
      free(label_pos);
      free(reach);
      free(queue);
      ms_issue_oom(issues);
      return 1;
    }
    for (size_t l = 0; l < nl; l++) {
      label_map[l] = LANG_IR_NO_INDEX;
    }
    uint32_t new_nl = 0u;
    for (size_t i = 0; i < n; i++) {
      if (!reach[i] || fn->instrs[i].op != LIR_LABEL) {
        continue;
      }
      uint32_t old_id = fn->instrs[i].a;
      if ((size_t)old_id >= nl || label_map[old_id] != LANG_IR_NO_INDEX ||
          new_nl == UINT32_MAX) {
        free(label_pos);
        free(reach);
        free(queue);
        free(label_map);
        ms_issue_internal(issues, "label renumbering failed");
        return 1;
      }
      label_map[old_id] = new_nl;
      new_nl++;
    }

    LangIrInstr *new_instrs =
        (LangIrInstr *)ms_malloc(kept_count, sizeof(LangIrInstr));
    if (new_instrs == NULL) {
      free(label_pos);
      free(reach);
      free(queue);
      free(label_map);
      ms_issue_oom(issues);
      return 1;
    }
    size_t out = 0u;
    for (size_t i = 0; i < n; i++) {
      if (!reach[i]) {
        continue;
      }
      LangIrInstr cur = fn->instrs[i];
      if (cur.op == LIR_LABEL || cur.op == LIR_JMP || cur.op == LIR_JZ ||
          cur.op == LIR_JNZ) {
        if ((size_t)cur.a >= nl || label_map[cur.a] == LANG_IR_NO_INDEX) {
          free(new_instrs);
          free(label_pos);
          free(reach);
          free(queue);
          free(label_map);
          ms_issue_internal(issues, "jump target removed with dead block");
          return 1;
        }
        cur.a = label_map[cur.a];
      }
      new_instrs[out++] = cur;
    }
    free(fn->instrs);
    fn->instrs = new_instrs;
    fn->n_instrs = kept_count;
    fn->n_labels = new_nl;
    free(label_pos);
    free(reach);
    free(queue);
    free(label_map);
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Branch layout / jump cleanup for min-size                             */
/* ---------------------------------------------------------------------- */

/* Size-oriented control-flow cleanup that runs even when the optimizer is
 * not enabled (e.g. `--min-size` at -O0):
 *  - thread jumps through label-only trampoline blocks (JMP chains);
 *  - delete unconditional jumps whose target label is the fallthrough
 *    instruction (immediately following, modulo label-only chains);
 *  - lower conditional branches to the fallthrough into a stack-balancing
 *    POP (the condition is still evaluated, only the branch disappears).
 * All transformations preserve evaluation, trap order and stack shape.
 * The surrounding driver re-runs CFG reachability afterwards so trampoline
 * blocks made unreachable by threading are collected too. */
static int phase_branch_layout(LangIrModule *mod, LangIrMinSizeStats *st,
                               LangIrIssueList *issues, int *out_changed) {
  *out_changed = 0;
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern || fn->n_instrs == 0u || fn->n_labels == 0u) {
      continue;
    }
    size_t n = fn->n_instrs;
    size_t nl = (size_t)fn->n_labels;
    size_t *label_pos = (size_t *)ms_malloc(nl, sizeof(size_t));
    uint8_t *remove = (uint8_t *)ms_calloc(n, sizeof(uint8_t));
    if (label_pos == NULL || remove == NULL) {
      free(label_pos);
      free(remove);
      ms_issue_oom(issues);
      return 1;
    }
    for (size_t l = 0; l < nl; l++) {
      label_pos[l] = SIZE_MAX;
    }
    for (size_t i = 0; i < n; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (in->op == LIR_LABEL) {
        if ((size_t)in->a >= nl || label_pos[in->a] != SIZE_MAX) {
          free(label_pos);
          free(remove);
          ms_issue_internal(issues, "invalid label definition");
          return 1;
        }
        label_pos[in->a] = i;
      }
    }
    int changed = 0;
    /* NOT; JZ/JNZ only uses the inverted boolean in the branch; consume the
     * original boolean with the opposite branch and drop the NOT. */
    for (size_t i = 1; i < n; i++) {
      LangIrInstr *br = &fn->instrs[i];
      if ((br->op != LIR_JZ && br->op != LIR_JNZ) ||
          fn->instrs[i - 1u].op != LIR_NOT) {
        continue;
      }
      br->op = br->op == LIR_JZ ? LIR_JNZ : LIR_JZ;
      remove[i - 1u] = 1u;
      changed = 1;
      if (st != NULL) {
        st->branches_inverted++;
      }
    }
    /* Thread jumps whose target lands on a label-only trampoline. */
    for (size_t i = 0; i < n; i++) {
      LangIrInstr *in = &fn->instrs[i];
      if (in->op != LIR_JMP && in->op != LIR_JZ && in->op != LIR_JNZ) {
        continue;
      }
      if ((size_t)in->a >= nl || label_pos[in->a] == SIZE_MAX) {
        continue;
      }
      uint32_t orig = in->a;
      uint32_t cur = orig;
      for (size_t hop = 0; hop < nl; hop++) {
        size_t pos = label_pos[cur];
        if (pos == SIZE_MAX) {
          break;
        }
        size_t scan = pos;
        while (scan < n && fn->instrs[scan].op == LIR_LABEL) {
          scan++;
        }
        if (scan >= n || fn->instrs[scan].op != LIR_JMP) {
          break;
        }
        uint32_t next = fn->instrs[scan].a;
        if ((size_t)next >= nl || next == cur || next == orig) {
          break;
        }
        cur = next;
      }
      if (cur != orig) {
        in->a = cur;
        changed = 1;
        if (st != NULL) {
          st->jumps_threaded++;
        }
      }
    }
    /* Drop jumps (and simplify conditionals) to the fallthrough target. */
    for (size_t i = 0; i < n; i++) {
      LangIrInstr *in = &fn->instrs[i];
      if (in->op != LIR_JMP && in->op != LIR_JZ && in->op != LIR_JNZ) {
        continue;
      }
      if ((size_t)in->a >= nl) {
        continue;
      }
      size_t pos = label_pos[in->a];
      if (pos == SIZE_MAX || pos <= i) {
        continue;
      }
      size_t scan = i + 1u;
      while (scan < n && fn->instrs[scan].op == LIR_LABEL) {
        scan++;
      }
      if (pos >= scan) {
        continue;
      }
      if (in->op == LIR_JMP) {
        remove[i] = 1u;
        if (st != NULL) {
          st->jumps_removed++;
        }
      } else {
        uint32_t line = in->line;
        uint32_t col = in->col;
        memset(in, 0, sizeof(*in));
        in->op = LIR_POP;
        in->type = LANG_IR_NO_INDEX;
        in->a = LANG_IR_NO_INDEX;
        in->line = line;
        in->col = col;
        if (st != NULL) {
          st->conditionals_folded++;
        }
      }
      changed = 1;
    }
    int any_removed = 0;
    for (size_t i = 0; i < n; i++) {
      if (remove[i]) {
        any_removed = 1;
        break;
      }
    }
    if (any_removed) {
      size_t kept = 0;
      for (size_t i = 0; i < n; i++) {
        if (!remove[i]) {
          kept++;
        }
      }
      LangIrInstr *ni =
          (LangIrInstr *)ms_malloc(kept == 0u ? 1u : kept,
                                   sizeof(LangIrInstr));
      if (ni == NULL) {
        free(label_pos);
        free(remove);
        ms_issue_oom(issues);
        return 1;
      }
      size_t out = 0;
      for (size_t i = 0; i < n; i++) {
        if (!remove[i]) {
          ni[out++] = fn->instrs[i];
        }
      }
      free(fn->instrs);
      fn->instrs = ni;
      fn->n_instrs = kept;
    }
    free(label_pos);
    free(remove);
    if (changed) {
      *out_changed = 1;
    }
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Deterministic hot/cold block layout                                    */
/* ---------------------------------------------------------------------- */

typedef struct MsLayoutBlock {
  size_t start;
  size_t end;
  int starts_label;
  uint32_t label;
  int terminated;    /* ends in RET/JMP with no earlier control transfer */
  int cold;
  int cold_needs_label; /* cold fallthrough block after a conditional */
} MsLayoutBlock;

static int ms_op_is_terminator(LangIrOp op) {
  return op == LIR_RET || op == LIR_JMP || op == LIR_JZ || op == LIR_JNZ;
}

static int ms_fn_tail_terminated(const LangIrFunction *fn) {
  for (size_t i = fn->n_instrs; i > 0u; i--) {
    LangIrOp op = fn->instrs[i - 1u].op;
    if (op == LIR_NOP) {
      continue;
    }
    return op == LIR_RET || op == LIR_JMP;
  }
  return 0;
}

/* Split a function into maximal straight-line blocks delimited by LABEL
 * definitions. A movable cold block must contain no control transfer except
 * a single RET/JMP at its end (so reordering it cannot change branch
 * direction inside the block). */
static int ms_build_layout_blocks(const LangIrFunction *fn,
                                  MsLayoutBlock **out_blocks,
                                  size_t *out_n) {
  size_t n = fn->n_instrs;
  size_t cap = n + 1u;
  MsLayoutBlock *bs =
      (MsLayoutBlock *)ms_malloc(cap, sizeof(MsLayoutBlock));
  if (bs == NULL) {
    return 1;
  }
  size_t nb = 0u;
  size_t start = 0u;
  for (size_t i = 1u; i <= n; i++) {
    int boundary = (i == n);
    if (!boundary) {
      LangIrOp cur = fn->instrs[i].op;
      LangIrOp prev = fn->instrs[i - 1u].op;
      if (cur == LIR_LABEL || ms_op_is_terminator(prev)) {
        boundary = 1;
      }
    }
    if (!boundary) {
      continue;
    }
    MsLayoutBlock *b = &bs[nb++];
    b->start = start;
    b->end = i;
    b->starts_label = fn->instrs[start].op == LIR_LABEL;
    b->label = b->starts_label ? fn->instrs[start].a : LANG_IR_NO_INDEX;
    b->terminated = 0;
    b->cold = 0;
    b->cold_needs_label = 0;
    int ctl = 0;
    LangIrOp last_op = LIR_NOP;
    for (size_t k = start; k < i; k++) {
      LangIrOp op = fn->instrs[k].op;
      if (op == LIR_LABEL || op == LIR_NOP) {
        continue;
      }
      last_op = op;
      if (ms_op_is_terminator(op)) {
        ctl++;
        if (k + 1u < i) {
          ctl = 2; /* terminator before block end: never movably cold */
        }
      }
    }
    if (ctl == 1 && (last_op == LIR_RET || last_op == LIR_JMP)) {
      b->terminated = 1;
    }
    start = i;
  }
  *out_blocks = bs;
  *out_n = nb;
  return 0;
}

static int phase_cold_layout(LangIrModule *mod, LangIrMinSizeStats *st,
                             LangIrIssueList *issues, int *out_changed) {
  *out_changed = 0;
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern || fn->n_instrs < 2u ||
        !ms_fn_tail_terminated(fn)) {
      continue;
    }
    for (size_t round = 0; round < fn->n_instrs + 2u; round++) {
      MsLayoutBlock *bs = NULL;
      size_t nb = 0u;
      if (ms_build_layout_blocks(fn, &bs, &nb) != 0) {
        ms_issue_oom(issues);
        return 1;
      }
      size_t n = fn->n_instrs;
      size_t nl = (size_t)fn->n_labels;
      /* Classify cold terminated blocks: label-targeted RET/JMP blocks that
       * are forward targets of a conditional branch, plus unlabeled
       * fallthrough blocks after a conditional that end in RET/JMP right
       * before the branch target (the classic early-return cold arm). */
      for (size_t b = 0; b < nb; b++) {
        MsLayoutBlock *blk = &bs[b];
        if (!blk->terminated) {
          continue;
        }
        if (blk->starts_label) {
          uint32_t lab = blk->label;
          int fwd_cond = 0;
          for (size_t i = 0; i < blk->start && i < n; i++) {
            LangIrOp op = fn->instrs[i].op;
            if ((op == LIR_JZ || op == LIR_JNZ) &&
                fn->instrs[i].a == lab) {
              fwd_cond = 1;
              break;
            }
          }
          /* An else/exception arm sits after an unconditional jump that
           * skips it; a hot skip-target after an early return is preceded
           * by RET instead and stays hot. */
          int after_jmp = blk->start > 0u &&
                          fn->instrs[blk->start - 1u].op == LIR_JMP;
          blk->cold = fwd_cond && after_jmp;
        } else if (blk->start > 0u && blk->end < n &&
                   (fn->instrs[blk->start - 1u].op == LIR_JZ ||
                    fn->instrs[blk->start - 1u].op == LIR_JNZ) &&
                   fn->instrs[blk->end].op == LIR_LABEL &&
                   fn->instrs[blk->end].a ==
                       fn->instrs[blk->start - 1u].a) {
          blk->cold = 1;
          blk->cold_needs_label = 1;
        }
        (void)nl;
      }
      size_t pick = SIZE_MAX;
      for (size_t b = 0; b < nb; b++) {
        if (!bs[b].cold) {
          continue;
        }
        int hot_after = 0;
        for (size_t c = b + 1u; c < nb; c++) {
          if (!bs[c].cold) {
            hot_after = 1;
            break;
          }
        }
        if (hot_after) {
          pick = b;
          break;
        }
      }
      if (pick == SIZE_MAX) {
        free(bs);
        break;
      }
      MsLayoutBlock blk = bs[pick];
      size_t start = blk.start;
      size_t end = blk.end;
      size_t blen = end - start;
      size_t add = blk.cold_needs_label ? 1u : 0u;
      if (blk.cold_needs_label && fn->n_labels == UINT32_MAX) {
        free(bs);
        ms_issue_internal(issues, "label table overflow in cold layout");
        return 1;
      }
      if (n > SIZE_MAX - add) {
        free(bs);
        ms_issue_internal(issues, "instruction count overflow in cold layout");
        return 1;
      }
      size_t new_n = n + add;
      LangIrInstr *ni =
          (LangIrInstr *)ms_malloc(new_n, sizeof(LangIrInstr));
      if (ni == NULL) {
        free(bs);
        ms_issue_oom(issues);
        return 1;
      }
      size_t out = 0u;
      for (size_t i = 0; i < start; i++) {
        ni[out++] = fn->instrs[i];
      }
      for (size_t i = end; i < n; i++) {
        ni[out++] = fn->instrs[i];
      }
      if (blk.cold_needs_label) {
        uint32_t new_label = fn->n_labels;
        size_t branch_pos = start - 1u;
        const LangIrInstr *orig_br = &fn->instrs[branch_pos];
        LangIrInstr lab;
        memset(&lab, 0, sizeof(lab));
        lab.op = LIR_LABEL;
        lab.type = LANG_IR_NO_INDEX;
        lab.a = new_label;
        lab.b = LANG_IR_NO_INDEX;
        lab.line = orig_br->line;
        lab.col = orig_br->col;
        ni[out++] = lab;
        for (size_t i = start; i < end; i++) {
          ni[out++] = fn->instrs[i];
        }
        /* The branch moved in the output array to the same prefix index
         * (branch_pos) because only [start,end) was removed after it. */
        ni[branch_pos].op = orig_br->op == LIR_JZ ? LIR_JNZ : LIR_JZ;
        ni[branch_pos].a = new_label;
        fn->n_labels = new_label + 1u;
        if (st != NULL) {
          st->cold_branch_inversions++;
        }
      } else {
        for (size_t i = start; i < end; i++) {
          ni[out++] = fn->instrs[i];
        }
      }
      if (out != new_n) {
        free(ni);
        free(bs);
        ms_issue_internal(issues, "cold layout length mismatch");
        return 1;
      }
      free(fn->instrs);
      fn->instrs = ni;
      fn->n_instrs = new_n;
      free(bs);
      if (st != NULL) {
        st->cold_blocks_moved++;
        st->cold_instrs_moved += blen;
      }
      *out_changed = 1;
    }
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Size-oriented local peepholes (-Oz / --min-size)                       */
/* ---------------------------------------------------------------------- */

/* Conservative per-instruction code-size estimate (x86-64 bytes) used only
 * for deterministic size receipts, never for correctness decisions. */
static size_t ms_estimate_instr_bytes(const LangIrInstr *in) {
  switch (in->op) {
    case LIR_PUSH_I32:
    case LIR_PUSH_U32:
    case LIR_PUSH_BOOL:
      return 5u;
    case LIR_PUSH_I64:
    case LIR_PUSH_U64:
    case LIR_PUSH_F64:
      return 10u;
    case LIR_PUSH_STR:
      return 7u;
    case LIR_LOAD_LOCAL:
    case LIR_STORE_LOCAL:
    case LIR_DUP:
    case LIR_POP:
    case LIR_NOT:
      return 4u;
    case LIR_JMP:
      return 5u;
    case LIR_JZ:
    case LIR_JNZ:
      return 9u;
    default:
      return 4u;
  }
}

/* Local, semantics-preserving size peepholes that run even at -O0 --min-size
 * (where the optimizer is skipped):
 *  - DUP; STORE_LOCAL x; POP      -> STORE_LOCAL x (common compound-assign
 *                                    tail; stack result discarded);
 *  - LOAD_LOCAL x; STORE_LOCAL x  -> nothing (identity round trip);
 *  - DUP; POP                     -> nothing (duplicate immediately dropped);
 *  - NOT; NOT (bool)              -> nothing (double boolean negation);
 *  - PUSH_BOOL c; NOT             -> PUSH_BOOL !c;
 *  - PUSH_BOOL c; JZ/JNZ L        -> JMP L (taken) or removed (fallthrough).
 * Each rewrite preserves stack shape, local values, evaluation order and all
 * side effects; none can move or remove a trap. */
static int phase_peepholes(LangIrModule *mod, LangIrMinSizeStats *st,
                           LangIrIssueList *issues, int *out_changed) {
  *out_changed = 0;
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern || fn->n_instrs < 2u) {
      continue;
    }
    size_t n = fn->n_instrs;
    LangIrInstr *ni = (LangIrInstr *)ms_malloc(n, sizeof(LangIrInstr));
    if (ni == NULL) {
      ms_issue_oom(issues);
      return 1;
    }
    size_t out = 0u;
    int changed = 0;
    size_t applied = 0u;
    size_t saved = 0u;
    for (size_t i = 0; i < n;) {
      int matched = 0;
      if (i + 2u < n) {
        const LangIrInstr *a = &fn->instrs[i];
        const LangIrInstr *b = &fn->instrs[i + 1u];
        const LangIrInstr *c = &fn->instrs[i + 2u];
        if (a->op == LIR_DUP && b->op == LIR_STORE_LOCAL &&
            c->op == LIR_POP) {
          ni[out++] = *b;
          saved += ms_estimate_instr_bytes(a) +
                   ms_estimate_instr_bytes(c);
          applied++;
          changed = 1;
          i += 3u;
          matched = 1;
        }
      }
      if (!matched && i + 1u < n) {
        const LangIrInstr *a = &fn->instrs[i];
        const LangIrInstr *b = &fn->instrs[i + 1u];
        if (a->op == LIR_LOAD_LOCAL && b->op == LIR_STORE_LOCAL &&
            a->a == b->a && a->type == b->type) {
          saved += ms_estimate_instr_bytes(a) +
                   ms_estimate_instr_bytes(b);
          applied++;
          changed = 1;
          i += 2u;
          matched = 1;
        } else if (a->op == LIR_DUP && b->op == LIR_POP) {
          saved += ms_estimate_instr_bytes(a) +
                   ms_estimate_instr_bytes(b);
          applied++;
          changed = 1;
          i += 2u;
          matched = 1;
        } else if (a->op == LIR_NOT && b->op == LIR_NOT &&
                   a->type == LIR_T_BOOL && b->type == LIR_T_BOOL) {
          saved += ms_estimate_instr_bytes(a) +
                   ms_estimate_instr_bytes(b);
          applied++;
          changed = 1;
          i += 2u;
          matched = 1;
        } else if (a->op == LIR_PUSH_BOOL && b->op == LIR_NOT &&
                   b->type == LIR_T_BOOL) {
          LangIrInstr repl = *a;
          repl.u64 = a->u64 != 0u ? 0u : 1u;
          ni[out++] = repl;
          saved += ms_estimate_instr_bytes(b);
          applied++;
          changed = 1;
          i += 2u;
          matched = 1;
        } else if (a->op == LIR_PUSH_BOOL &&
                   (b->op == LIR_JZ || b->op == LIR_JNZ)) {
          int cond = a->u64 != 0;
          int taken = b->op == LIR_JNZ ? cond : !cond;
          saved += ms_estimate_instr_bytes(a) +
                   ms_estimate_instr_bytes(b);
          if (taken) {
            LangIrInstr jmp = *b;
            jmp.op = LIR_JMP;
            jmp.type = LANG_IR_NO_INDEX;
            jmp.b = LANG_IR_NO_INDEX;
            ni[out++] = jmp;
            saved -= ms_estimate_instr_bytes(&jmp);
          }
          applied++;
          changed = 1;
          i += 2u;
          matched = 1;
        }
      }
      if (!matched) {
        ni[out++] = fn->instrs[i];
        i++;
      }
    }
    if (changed) {
      free(fn->instrs);
      fn->instrs = ni;
      fn->n_instrs = out;
      *out_changed = 1;
      if (st != NULL) {
        st->peepholes_applied += applied;
        st->peephole_estimated_bytes_saved += saved;
      }
    } else {
      free(ni);
    }
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Dead pure stack-expression cleanup                                     */
/* ---------------------------------------------------------------------- */

static int is_literal_push(LangIrOp op) {
  return op == LIR_PUSH_I32 || op == LIR_PUSH_I64 || op == LIR_PUSH_U32 ||
         op == LIR_PUSH_U64 || op == LIR_PUSH_BOOL || op == LIR_PUSH_F64 ||
         op == LIR_PUSH_STR;
}

typedef struct MsVal {
  int known;
  uint32_t type;
  int64_t i64;
  uint64_t u64;
  double f64;
} MsVal;

static MsVal ms_val_unknown(uint32_t type) {
  MsVal v;
  memset(&v, 0, sizeof(v));
  v.type = type;
  return v;
}

static MsVal ms_val_from_push(const LangIrInstr *in) {
  MsVal v;
  memset(&v, 0, sizeof(v));
  v.type = in->type;
  switch (in->op) {
    case LIR_PUSH_I32:
      v.known = 1;
      v.i64 = (int64_t)(int32_t)in->i64;
      break;
    case LIR_PUSH_I64:
      v.known = 1;
      v.i64 = in->i64;
      break;
    case LIR_PUSH_U32:
      v.known = 1;
      v.u64 = (uint64_t)(uint32_t)in->u64;
      break;
    case LIR_PUSH_U64:
      v.known = 1;
      v.u64 = in->u64;
      break;
    case LIR_PUSH_BOOL:
      v.known = 1;
      v.u64 = in->u64 != 0u ? 1u : 0u;
      break;
    case LIR_PUSH_F64:
      v.known = 1;
      v.f64 = in->f64;
      break;
    default:
      break;
  }
  return v;
}

static int64_t ms_val_i64(const MsVal *v) {
  if (v->type == LIR_T_I32) {
    return (int64_t)(int32_t)v->i64;
  }
  return v->i64;
}

static uint64_t ms_val_u64(const MsVal *v) {
  if (v->type == LIR_T_I32) {
    return (uint64_t)(uint32_t)(int32_t)v->i64;
  }
  if (v->type == LIR_T_I64) {
    return (uint64_t)v->i64;
  }
  if (v->type == LIR_T_U32) {
    return (uint64_t)(uint32_t)v->u64;
  }
  return v->u64;
}

/* Stack effect of a pure op that may participate in a discarded expression.
 * DUP is modeled as pushing one copy (it peeks rather than popping its input). */
static int ms_pure_stack_effect(LangIrOp op, int *in_count, int *out_count) {
  switch (op) {
    case LIR_NOP:
      *in_count = 0;
      *out_count = 0;
      return 1;
    case LIR_PUSH_I32:
    case LIR_PUSH_I64:
    case LIR_PUSH_U32:
    case LIR_PUSH_U64:
    case LIR_PUSH_BOOL:
    case LIR_PUSH_F64:
    case LIR_PUSH_STR:
    case LIR_LOAD_LOCAL:
    case LIR_LOAD_GLOBAL:
    case LIR_DUP:
      *in_count = 0;
      *out_count = 1;
      return 1;
    case LIR_POP:
      *in_count = 1;
      *out_count = 0;
      return 1;
    case LIR_NEG:
    case LIR_NOT:
    case LIR_BITNOT:
      *in_count = 1;
      *out_count = 1;
      return 1;
    case LIR_ADD:
    case LIR_SUB:
    case LIR_MUL:
    case LIR_DIV:
    case LIR_MOD:
    case LIR_BITAND:
    case LIR_BITOR:
    case LIR_BITXOR:
    case LIR_SHL:
    case LIR_SHR:
    case LIR_EQ:
    case LIR_NE:
    case LIR_LT:
    case LIR_LE:
    case LIR_GT:
    case LIR_GE:
      *in_count = 2;
      *out_count = 1;
      return 1;
    default:
      return 0;
  }
}

static int ms_eval_neg(const LangIrInstr *in, const MsVal *a, MsVal *out) {
  if (!a->known || a->type != in->type) {
    return 0;
  }
  memset(out, 0, sizeof(*out));
  out->known = 1;
  out->type = in->type;
  if (in->type == LIR_T_F64) {
    out->f64 = -a->f64;
    return 1;
  }
  if (in->type == LIR_T_I32) {
    int32_t x = (int32_t)ms_val_i64(a);
    if (x == INT32_MIN) {
      return 0;
    }
    out->i64 = (int64_t)(-x);
    return 1;
  }
  if (in->type == LIR_T_I64) {
    int64_t x = a->i64;
    if (x == INT64_MIN) {
      return 0;
    }
    out->i64 = -x;
    return 1;
  }
  return 0;
}

static int ms_eval_binary_pure(const LangIrInstr *in, const MsVal *lhs,
                               const MsVal *rhs, MsVal *out) {
  if (!lhs->known || !rhs->known || lhs->type != in->type ||
      rhs->type != in->type) {
    return 0;
  }
  uint32_t t = in->type;
  memset(out, 0, sizeof(*out));
  out->known = 1;
  out->type = t;
  if (in->op == LIR_ADD && t == LIR_T_STR) {
    return 0;
  }
  if (t == LIR_T_F64) {
    if (in->op == LIR_ADD) {
      out->f64 = lhs->f64 + rhs->f64;
      return 1;
    }
    if (in->op == LIR_SUB) {
      out->f64 = lhs->f64 - rhs->f64;
      return 1;
    }
    if (in->op == LIR_MUL) {
      out->f64 = lhs->f64 * rhs->f64;
      return 1;
    }
    return 0;
  }
  if (in->op == LIR_DIV || in->op == LIR_MOD) {
    if (t == LIR_T_I32) {
      int32_t a = (int32_t)ms_val_i64(lhs);
      int32_t b = (int32_t)ms_val_i64(rhs);
      if (b == 0 || (a == INT32_MIN && b == -1)) {
        return 0;
      }
      out->i64 = (int64_t)(in->op == LIR_DIV ? a / b : a % b);
      return 1;
    }
    if (t == LIR_T_I64) {
      int64_t a = lhs->i64;
      int64_t b = rhs->i64;
      if (b == 0 || (a == INT64_MIN && b == -1)) {
        return 0;
      }
      out->i64 = in->op == LIR_DIV ? a / b : a % b;
      return 1;
    }
    if (t == LIR_T_U32) {
      uint32_t a = (uint32_t)lhs->u64;
      uint32_t b = (uint32_t)rhs->u64;
      if (b == 0u) {
        return 0;
      }
      uint32_t r = in->op == LIR_DIV ? a / b : a % b;
      out->u64 = (uint64_t)r;
      return 1;
    }
    if (t == LIR_T_U64) {
      uint64_t a = lhs->u64;
      uint64_t b = rhs->u64;
      if (b == 0u) {
        return 0;
      }
      out->u64 = in->op == LIR_DIV ? a / b : a % b;
      return 1;
    }
    return 0;
  }
  if (in->op == LIR_ADD || in->op == LIR_SUB || in->op == LIR_MUL) {
    if (t == LIR_T_I32) {
      int64_t a = (int64_t)(int32_t)ms_val_i64(lhs);
      int64_t b = (int64_t)(int32_t)ms_val_i64(rhs);
      int64_t r = 0;
      if (in->op == LIR_ADD) {
        r = a + b;
      } else if (in->op == LIR_SUB) {
        r = a - b;
      } else {
        r = a * b;
      }
      if (r < (int64_t)INT32_MIN || r > (int64_t)INT32_MAX) {
        return 0;
      }
      out->i64 = r;
      return 1;
    }
    if (t == LIR_T_I64) {
      int64_t r = 0;
      if (in->op == LIR_ADD) {
        if (__builtin_add_overflow(lhs->i64, rhs->i64, &r)) {
          return 0;
        }
      } else if (in->op == LIR_SUB) {
        if (__builtin_sub_overflow(lhs->i64, rhs->i64, &r)) {
          return 0;
        }
      } else if (__builtin_mul_overflow(lhs->i64, rhs->i64, &r)) {
        return 0;
      }
      out->i64 = r;
      return 1;
    }
    if (t == LIR_T_U32) {
      uint64_t a = (uint64_t)(uint32_t)lhs->u64;
      uint64_t b = (uint64_t)(uint32_t)rhs->u64;
      uint64_t r = 0;
      if (in->op == LIR_ADD) {
        r = a + b;
      } else if (in->op == LIR_SUB) {
        if (a < b) {
          return 0;
        }
        r = a - b;
      } else {
        r = a * b;
      }
      if (r > (uint64_t)UINT32_MAX) {
        return 0;
      }
      out->u64 = r;
      return 1;
    }
    if (t == LIR_T_U64) {
      uint64_t r = 0;
      if (in->op == LIR_ADD) {
        if (__builtin_add_overflow(lhs->u64, rhs->u64, &r)) {
          return 0;
        }
      } else if (in->op == LIR_SUB) {
        if (__builtin_sub_overflow(lhs->u64, rhs->u64, &r)) {
          return 0;
        }
      } else if (__builtin_mul_overflow(lhs->u64, rhs->u64, &r)) {
        return 0;
      }
      out->u64 = r;
      return 1;
    }
    return 0;
  }
  if (in->op == LIR_SHL || in->op == LIR_SHR) {
    if (t != LIR_T_I32 && t != LIR_T_I64 && t != LIR_T_U32 &&
        t != LIR_T_U64) {
      return 0;
    }
    int is_signed = t == LIR_T_I32 || t == LIR_T_I64;
    uint64_t bits = (t == LIR_T_I32 || t == LIR_T_U32) ? 32u : 64u;
    uint64_t sh = 0;
    if (is_signed) {
      int64_t sv = ms_val_i64(rhs);
      if (sv < 0 || (uint64_t)sv >= bits) {
        return 0;
      }
      sh = (uint64_t)sv;
    } else {
      sh = ms_val_u64(rhs);
      if (sh >= bits) {
        return 0;
      }
    }
    uint64_t a = ms_val_u64(lhs);
    uint64_t mask = bits == 32u ? 0xffffffffULL : UINT64_MAX;
    if (in->op == LIR_SHL) {
      uint64_t r = (a << (unsigned)sh) & mask;
      out->u64 = r;
      out->i64 = t == LIR_T_I32 ? (int64_t)(int32_t)r : (int64_t)r;
      return 1;
    }
    if (is_signed) {
      int64_t sa = ms_val_i64(lhs);
      int64_t r = t == LIR_T_I32
                      ? (int64_t)((int32_t)sa >> (unsigned)sh)
                      : (sa >> (unsigned)sh);
      out->i64 = r;
      out->u64 = (uint64_t)r & mask;
    } else {
      out->u64 = (a & mask) >> (unsigned)sh;
    }
    return 1;
  }
  return 0;
}

/* Forward-check a candidate segment: every instruction must be side-effect
 * free and non-trapping for the values actually fed to it. */
static int ms_segment_removable(const LangIrModule *m,
                                const LangIrInstr *seg, size_t n,
                                MsVal *vals) {
  size_t depth = 0u;
  for (size_t k = 0; k < n; k++) {
    const LangIrInstr *in = &seg[k];
    int in_count = 0;
    int out_count = 0;
    (void)out_count;
    if (!ms_pure_stack_effect(in->op, &in_count, &out_count)) {
      return 0;
    }
    if (in->op == LIR_NOP) {
      continue;
    }
    if (in->op == LIR_DUP) {
      MsVal copy = depth > 0u ? vals[depth - 1u]
                              : ms_val_unknown(LANG_IR_NO_INDEX);
      vals[depth++] = copy;
      continue;
    }
    if (in_count == 0) {
      if (is_literal_push(in->op)) {
        vals[depth++] = ms_val_from_push(in);
        continue;
      }
      if (in->op == LIR_LOAD_LOCAL || in->op == LIR_LOAD_GLOBAL) {
        vals[depth++] = ms_val_unknown(in->type);
        continue;
      }
      return 0;
    }
    if (in_count == 1) {
      if (depth < 1u) {
        return 0;
      }
      MsVal a = vals[--depth];
      if (in->op == LIR_POP) {
        continue;
      }
      if (in->op == LIR_NOT) {
        if (in->type != LIR_T_BOOL) {
          return 0;
        }
        MsVal res = a;
        if (a.known) {
          memset(&res, 0, sizeof(res));
          res.known = 1;
          res.type = LIR_T_BOOL;
          res.u64 = a.u64 == 0u ? 1u : 0u;
        }
        vals[depth++] = res;
        continue;
      }
      if (in->op == LIR_BITNOT) {
        if (!lang_ir_type_is_integer(m, in->type)) {
          return 0;
        }
        MsVal res = a;
        if (a.known) {
          res.type = in->type;
          if (in->type == LIR_T_I32 || in->type == LIR_T_U32) {
            res.u64 = (uint64_t)(~(uint32_t)ms_val_u64(&a));
          } else {
            res.u64 = ~ms_val_u64(&a);
            res.i64 = (int64_t)res.u64;
          }
        }
        vals[depth++] = res;
        continue;
      }
      if (in->op == LIR_NEG) {
        MsVal res;
        if (!ms_eval_neg(in, &a, &res)) {
          return 0;
        }
        vals[depth++] = res;
        continue;
      }
      return 0;
    }
    if (depth < 2u) {
      return 0;
    }
    MsVal rhs = vals[--depth];
    MsVal lhs = vals[--depth];
    if (in->op == LIR_BITAND || in->op == LIR_BITOR ||
        in->op == LIR_BITXOR) {
      if (!lang_ir_type_is_integer(m, in->type)) {
        return 0;
      }
      MsVal res = ms_val_unknown(in->type);
      if (lhs.known && rhs.known) {
        uint64_t a = ms_val_u64(&lhs);
        uint64_t b = ms_val_u64(&rhs);
        uint64_t r = in->op == LIR_BITAND
                         ? (a & b)
                         : (in->op == LIR_BITOR ? (a | b) : (a ^ b));
        if (in->type == LIR_T_I32 || in->type == LIR_T_U32) {
          r = (uint64_t)(uint32_t)r;
        }
        res.known = 1;
        res.u64 = r;
        res.i64 = (int64_t)r;
      }
      vals[depth++] = res;
      continue;
    }
    if (in->op == LIR_EQ || in->op == LIR_NE || in->op == LIR_LT ||
        in->op == LIR_LE || in->op == LIR_GT || in->op == LIR_GE) {
      if (in->type != LIR_T_STR &&
          !(lang_ir_type_is_numeric(m, in->type) ||
            in->type == LIR_T_BOOL)) {
        return 0;
      }
      if (in->type == LIR_T_STR) {
        return 0;
      }
      MsVal res = ms_val_unknown(LIR_T_BOOL);
      if (lhs.known && rhs.known) {
        /* Comparisons never trap; evaluate exactly for known operands. */
        int cmp = 0;
        if (in->type == LIR_T_F64) {
          double a = lhs.f64, b = rhs.f64;
          cmp = a < b ? -1 : (a > b ? 1 : (a == b ? 0 : 2));
        } else {
          int is_signed = lang_ir_type_is_signed(m, in->type);
          if (in->type == LIR_T_BOOL) {
            uint64_t a = lhs.u64 ? 1u : 0u, b = rhs.u64 ? 1u : 0u;
            cmp = a < b ? -1 : (a > b ? 1 : 0);
          } else if (is_signed) {
            int64_t a = ms_val_i64(&lhs), b = ms_val_i64(&rhs);
            cmp = a < b ? -1 : (a > b ? 1 : 0);
          } else {
            uint64_t a = ms_val_u64(&lhs), b = ms_val_u64(&rhs);
            cmp = a < b ? -1 : (a > b ? 1 : 0);
          }
        }
        int r = 0;
        if (cmp != 2) {
          switch (in->op) {
            case LIR_EQ: r = cmp == 0; break;
            case LIR_NE: r = cmp != 0; break;
            case LIR_LT: r = cmp < 0; break;
            case LIR_LE: r = cmp <= 0; break;
            case LIR_GT: r = cmp > 0; break;
            case LIR_GE: r = cmp >= 0; break;
            default: break;
          }
          res.known = 1;
          res.u64 = (uint64_t)r;
        }
      }
      vals[depth++] = res;
      continue;
    }
    /* Unknown-operand algebraic identities that are provably trap-free:
     * x+0, x-0, x*0, x*1, x/1, x%1 and shifts by an in-range literal count
     * (the signed R0002 count check cannot fire, and no overflow/div-by-zero
     * is possible). Evaluation of x is preserved on the value stack. */
    uint32_t t = in->type;
    if (!(lhs.known && rhs.known) && lhs.type == t && rhs.type == t &&
        lang_ir_type_is_integer(m, t) && rhs.known) {
      uint64_t rv = ms_val_u64(&rhs);
      int is_signed = lang_ir_type_is_signed(m, t);
      int is_zero = is_signed ? ms_val_i64(&rhs) == 0 : rv == 0u;
      int is_one = is_signed ? ms_val_i64(&rhs) == 1 : rv == 1u;
      int proven = 0;
      int known_zero = 0;
      if ((in->op == LIR_ADD || in->op == LIR_SUB) && is_zero) {
        proven = 1;
      } else if (in->op == LIR_MUL && is_zero) {
        proven = 1;
        known_zero = 1;
      } else if ((in->op == LIR_MUL || in->op == LIR_DIV) && is_one) {
        proven = 1;
      } else if (in->op == LIR_MOD && is_one) {
        proven = 1;
        known_zero = 1;
      } else if (in->op == LIR_SHL || in->op == LIR_SHR) {
        uint64_t bits =
            (t == LIR_T_I32 || t == LIR_T_U32) ? 32u : 64u;
        int valid = is_signed
                        ? (ms_val_i64(&rhs) >= 0 &&
                           (uint64_t)ms_val_i64(&rhs) < bits)
                        : rv < bits;
        if (valid) {
          proven = 1;
        }
      }
      if (proven) {
        MsVal res = ms_val_unknown(t);
        if (known_zero) {
          res.known = 1;
        }
        vals[depth++] = res;
        continue;
      }
    }
    MsVal res;
    if (!ms_eval_binary_pure(in, &lhs, &rhs, &res)) {
      return 0;
    }
    vals[depth++] = res;
  }
  return depth == 0u;
}

/* Cancel self-contained pure stack segments consumed by POP. Labels and all
 * non-pure/control-flow operations are barriers, so branch targets and side
 * effects/traps are never removed. `vals` is scratch storage of at least
 * fn->n_instrs + 1 entries. */
static int cancel_dead_stack_exprs(const LangIrModule *mod,
                                   LangIrFunction *fn, MsVal *vals,
                                   int *out_changed) {
  *out_changed = 0;
  if (fn->is_extern || fn->n_instrs == 0u) {
    return 0;
  }
  size_t out = 0u;
  for (size_t i = 0; i < fn->n_instrs; i++) {
    LangIrInstr cur = fn->instrs[i];
    fn->instrs[out] = cur;
    out++;
    if (cur.op != LIR_POP) {
      continue;
    }
    size_t start_pos = SIZE_MAX;
    size_t d = 0u;
    size_t j = out;
    while (j > 0u) {
      j--;
      int in_count = 0;
      int out_count = 0;
      if (!ms_pure_stack_effect(fn->instrs[j].op, &in_count, &out_count)) {
        break;
      }
      if ((size_t)out_count > d + (size_t)in_count) {
        break;
      }
      d = d + (size_t)in_count - (size_t)out_count;
      if (d == 0u) {
        start_pos = j;
        break;
      }
    }
    if (start_pos == SIZE_MAX) {
      continue;
    }
    if (ms_segment_removable(mod, &fn->instrs[start_pos], out - start_pos,
                             vals)) {
      out = start_pos;
      *out_changed = 1;
    }
  }
  fn->n_instrs = out;
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Unused local compaction                                                */
/* ---------------------------------------------------------------------- */

static int phase_locals(LangIrModule *mod, LangIrIssueList *issues) {
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern || fn->n_locals <= fn->n_params) {
      continue;
    }
    size_t n_local = fn->n_locals;
    uint8_t *used = (uint8_t *)ms_calloc(n_local, sizeof(uint8_t));
    uint32_t *map = (uint32_t *)ms_malloc(n_local, sizeof(uint32_t));
    if (used == NULL || map == NULL) {
      free(used);
      free(map);
      ms_issue_oom(issues);
      return 1;
    }
    for (size_t i = 0; i < n_local; i++) {
      map[i] = LANG_IR_NO_INDEX;
    }
    for (size_t i = 0; i < fn->n_params; i++) {
      used[i] = 1u;
    }
    for (size_t ii = 0; ii < fn->n_instrs; ii++) {
      const LangIrInstr *in = &fn->instrs[ii];
      if (in->op != LIR_LOAD_LOCAL && in->op != LIR_STORE_LOCAL &&
          in->op != LIR_LADDR_LOCAL) {
        continue;
      }
      if ((size_t)in->a >= n_local) {
        free(used);
        free(map);
        ms_issue_internal(issues, "local index out of range");
        return 1;
      }
      used[in->a] = 1u;
    }
    size_t new_n = fn->n_params;
    for (size_t i = 0; i < fn->n_params; i++) {
      map[i] = (uint32_t)i;
    }
    for (size_t i = fn->n_params; i < n_local; i++) {
      if (used[i]) {
        if (new_n >= (size_t)UINT32_MAX) {
          free(used);
          free(map);
          ms_issue_internal(issues, "local index overflow");
          return 1;
        }
        map[i] = (uint32_t)new_n;
        new_n++;
      }
    }
    if (new_n == n_local) {
      free(used);
      free(map);
      continue;
    }
    LangIrLocal *new_locals = NULL;
    if (new_n > 0u) {
      new_locals = (LangIrLocal *)ms_malloc(new_n, sizeof(LangIrLocal));
      if (new_locals == NULL) {
        free(used);
        free(map);
        ms_issue_oom(issues);
        return 1;
      }
    }
    for (size_t i = 0; i < n_local; i++) {
      if (map[i] != LANG_IR_NO_INDEX) {
        new_locals[map[i]] = fn->locals[i];
        fn->locals[i].name = NULL;
      } else {
        free(fn->locals[i].name);
      }
    }
    free(fn->locals);
    fn->locals = new_locals;
    fn->n_locals = new_n;
    for (size_t ii = 0; ii < fn->n_instrs; ii++) {
      LangIrInstr *in = &fn->instrs[ii];
      if (in->op != LIR_LOAD_LOCAL && in->op != LIR_STORE_LOCAL &&
          in->op != LIR_LADDR_LOCAL) {
        continue;
      }
      if ((size_t)in->a >= n_local || map[in->a] == LANG_IR_NO_INDEX) {
        free(used);
        free(map);
        ms_issue_internal(issues, "local renumbering failed");
        return 1;
      }
      in->a = map[in->a];
    }
    free(used);
    free(map);
  }
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Unused type-table compaction                                           */
/* ---------------------------------------------------------------------- */

static int mark_type_ref(uint32_t ref, size_t n_types, uint8_t *used,
                         LangIrIssueList *issues) {
  if ((size_t)ref >= n_types) {
    ms_issue_internal(issues, "type reference out of range");
    return 1;
  }
  used[ref] = 1u;
  return 0;
}

static int validate_type_map_ref(uint32_t ref, size_t n_types,
                                 const uint32_t *map,
                                 LangIrIssueList *issues) {
  if ((size_t)ref >= n_types || map[ref] == LANG_IR_NO_INDEX) {
    ms_issue_internal(issues, "type reference lost during compaction");
    return 1;
  }
  return 0;
}

static int phase_types(LangIrModule *mod, LangIrIssueList *issues) {
  size_t n_types = mod->n_types;
  if (n_types < LANG_IR_PRIM_COUNT) {
    ms_issue_internal(issues, "type table missing primitives");
    return 1;
  }
  if (n_types == LANG_IR_PRIM_COUNT) {
    return 0;
  }
  uint8_t *used = (uint8_t *)ms_calloc(n_types, sizeof(uint8_t));
  uint32_t *map = (uint32_t *)ms_malloc(n_types, sizeof(uint32_t));
  if (used == NULL || map == NULL) {
    free(used);
    free(map);
    ms_issue_oom(issues);
    return 1;
  }
  for (size_t i = 0; i < n_types; i++) {
    map[i] = LANG_IR_NO_INDEX;
  }
  for (size_t i = 0; i < LANG_IR_PRIM_COUNT; i++) {
    used[i] = 1u;
  }

  for (size_t g = 0; g < mod->n_globals; g++) {
    if (mark_type_ref(mod->globals[g].type, n_types, used, issues) != 0) {
      free(used);
      free(map);
      return 1;
    }
  }
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    const LangIrFunction *fn = &mod->funcs[fi];
    if (mark_type_ref(fn->ret_type, n_types, used, issues) != 0) {
      free(used);
      free(map);
      return 1;
    }
    for (size_t p = 0; p < fn->n_params; p++) {
      if (mark_type_ref(fn->param_types[p], n_types, used, issues) != 0) {
        free(used);
        free(map);
        return 1;
      }
    }
    for (size_t l = 0; l < fn->n_locals; l++) {
      if (mark_type_ref(fn->locals[l].type, n_types, used, issues) != 0) {
        free(used);
        free(map);
        return 1;
      }
    }
    for (size_t ii = 0; ii < fn->n_instrs; ii++) {
      const LangIrInstr *in = &fn->instrs[ii];
      if (in->op == LIR_CALL_INDIRECT &&
          mark_type_ref(in->a, n_types, used, issues) != 0) {
        free(used);
        free(map);
        return 1;
      }
      if (in->type == LANG_IR_NO_INDEX) {
        continue;
      }
      if (mark_type_ref(in->type, n_types, used, issues) != 0) {
        free(used);
        free(map);
        return 1;
      }
    }
  }

  /* Types only reference lower-indexed types, so a single descending pass
   * propagates reachability transitively. */
  for (size_t idx = n_types; idx > LANG_IR_PRIM_COUNT; idx--) {
    size_t ti = idx - 1u;
    if (!used[ti]) {
      continue;
    }
    const LangIrType *t = &mod->types[ti];
    if (t->kind == LIR_T_ARRAY) {
      if (mark_type_ref(t->elem, n_types, used, issues) != 0) {
        free(used);
        free(map);
        return 1;
      }
    } else if (t->kind == LIR_T_STRUCT) {
      for (uint32_t f = 0; f < t->n_fields; f++) {
        if (mark_type_ref(t->fields[f].type, n_types, used, issues) != 0) {
          free(used);
          free(map);
          return 1;
        }
      }
    } else if (t->kind == LIR_T_ENUM) {
      for (uint32_t v = 0; v < t->n_variants; v++) {
        const LangIrVariant *var = &t->variants[v];
        for (uint32_t p = 0; p < var->n_payload; p++) {
          if (mark_type_ref(var->payload_types[p], n_types, used,
                            issues) != 0) {
            free(used);
            free(map);
            return 1;
          }
        }
      }
    } else if (t->kind == LIR_T_FN) {
      for (uint32_t p = 0; p < t->n_fn_params; p++) {
        if (mark_type_ref(t->fn_params[p], n_types, used, issues) != 0) {
          free(used);
          free(map);
          return 1;
        }
      }
      if (t->fn_ret != LIR_T_VOID &&
          mark_type_ref(t->fn_ret, n_types, used, issues) != 0) {
        free(used);
        free(map);
        return 1;
      }
    } else {
      free(used);
      free(map);
      ms_issue_internal(issues, "unexpected non-primitive type kind");
      return 1;
    }
  }

  size_t new_n = LANG_IR_PRIM_COUNT;
  for (size_t i = 0; i < LANG_IR_PRIM_COUNT; i++) {
    map[i] = (uint32_t)i;
  }
  for (size_t i = LANG_IR_PRIM_COUNT; i < n_types; i++) {
    if (used[i]) {
      if (new_n >= (size_t)UINT32_MAX) {
        free(used);
        free(map);
        ms_issue_internal(issues, "type index overflow");
        return 1;
      }
      map[i] = (uint32_t)new_n;
      new_n++;
    }
  }
  if (new_n == n_types) {
    free(used);
    free(map);
    return 0;
  }

  /* Pre-validate every reference before mutating the module. */
  for (size_t g = 0; g < mod->n_globals; g++) {
    if (validate_type_map_ref(mod->globals[g].type, n_types, map,
                              issues) != 0) {
      free(used);
      free(map);
      return 1;
    }
  }
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    const LangIrFunction *fn = &mod->funcs[fi];
    if (validate_type_map_ref(fn->ret_type, n_types, map, issues) != 0) {
      free(used);
      free(map);
      return 1;
    }
    for (size_t p = 0; p < fn->n_params; p++) {
      if (validate_type_map_ref(fn->param_types[p], n_types, map,
                                issues) != 0) {
        free(used);
        free(map);
        return 1;
      }
    }
    for (size_t l = 0; l < fn->n_locals; l++) {
      if (validate_type_map_ref(fn->locals[l].type, n_types, map,
                                issues) != 0) {
        free(used);
        free(map);
        return 1;
      }
    }
    for (size_t ii = 0; ii < fn->n_instrs; ii++) {
      const LangIrInstr *in = &fn->instrs[ii];
      if (in->op == LIR_CALL_INDIRECT &&
          validate_type_map_ref(in->a, n_types, map, issues) != 0) {
        free(used);
        free(map);
        return 1;
      }
      if (in->type != LANG_IR_NO_INDEX &&
          validate_type_map_ref(in->type, n_types, map, issues) != 0) {
        free(used);
        free(map);
        return 1;
      }
    }
  }
  for (size_t i = LANG_IR_PRIM_COUNT; i < n_types; i++) {
    if (!used[i]) {
      continue;
    }
    const LangIrType *t = &mod->types[i];
    if (t->kind == LIR_T_ARRAY) {
      if (validate_type_map_ref(t->elem, n_types, map, issues) != 0) {
        free(used);
        free(map);
        return 1;
      }
    } else if (t->kind == LIR_T_STRUCT) {
      for (uint32_t f = 0; f < t->n_fields; f++) {
        if (validate_type_map_ref(t->fields[f].type, n_types, map,
                                  issues) != 0) {
          free(used);
          free(map);
          return 1;
        }
      }
    } else if (t->kind == LIR_T_ENUM) {
      for (uint32_t v = 0; v < t->n_variants; v++) {
        for (uint32_t p = 0; p < t->variants[v].n_payload; p++) {
          if (validate_type_map_ref(t->variants[v].payload_types[p], n_types,
                                    map, issues) != 0) {
            free(used);
            free(map);
            return 1;
          }
        }
      }
    } else if (t->kind == LIR_T_FN) {
      for (uint32_t p = 0; p < t->n_fn_params; p++) {
        if (validate_type_map_ref(t->fn_params[p], n_types, map, issues) !=
            0) {
          free(used);
          free(map);
          return 1;
        }
      }
      if (t->fn_ret != LIR_T_VOID &&
          validate_type_map_ref(t->fn_ret, n_types, map, issues) != 0) {
        free(used);
        free(map);
        return 1;
      }
    }
  }

  LangIrType *new_types =
      (LangIrType *)ms_calloc(new_n, sizeof(LangIrType));
  if (new_types == NULL) {
    free(used);
    free(map);
    ms_issue_oom(issues);
    return 1;
  }
  for (size_t i = 0; i < n_types; i++) {
    if (used[i]) {
      new_types[map[i]] = mod->types[i];
      memset(&mod->types[i], 0, sizeof(LangIrType));
    } else {
      free_type_contents(&mod->types[i]);
    }
  }
  free(mod->types);
  mod->types = new_types;
  mod->n_types = new_n;
  mod->cap_types = new_n;

  for (size_t i = LANG_IR_PRIM_COUNT; i < new_n; i++) {
    LangIrType *t = &mod->types[i];
    if (t->kind == LIR_T_ARRAY) {
      t->elem = map[t->elem];
    } else if (t->kind == LIR_T_STRUCT) {
      for (uint32_t f = 0; f < t->n_fields; f++) {
        t->fields[f].type = map[t->fields[f].type];
      }
    } else if (t->kind == LIR_T_ENUM) {
      for (uint32_t v = 0; v < t->n_variants; v++) {
        LangIrVariant *var = &t->variants[v];
        for (uint32_t p = 0; p < var->n_payload; p++) {
          var->payload_types[p] = map[var->payload_types[p]];
        }
      }
    } else if (t->kind == LIR_T_FN) {
      for (uint32_t p = 0; p < t->n_fn_params; p++) {
        t->fn_params[p] = map[t->fn_params[p]];
      }
      if (t->fn_ret != LIR_T_VOID) {
        t->fn_ret = map[t->fn_ret];
      }
    }
  }
  for (size_t g = 0; g < mod->n_globals; g++) {
    mod->globals[g].type = map[mod->globals[g].type];
  }
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    LangIrFunction *fn = &mod->funcs[fi];
    fn->ret_type = map[fn->ret_type];
    for (size_t p = 0; p < fn->n_params; p++) {
      fn->param_types[p] = map[fn->param_types[p]];
    }
    for (size_t l = 0; l < fn->n_locals; l++) {
      fn->locals[l].type = map[fn->locals[l].type];
    }
    for (size_t ii = 0; ii < fn->n_instrs; ii++) {
      LangIrInstr *in = &fn->instrs[ii];
      if (in->op == LIR_CALL_INDIRECT) {
        in->a = map[in->a];
      }
      if (in->type != LANG_IR_NO_INDEX) {
        in->type = map[in->type];
      }
    }
  }
  free(used);
  free(map);
  return 0;
}

/* Conservative external-visibility predicate for module globals.
 *
 * LangIr has no linkage/export attribute on LangIrGlobal, and there is no
 * IR operation that takes a global's address or otherwise exposes it to
 * code outside the module: only LIR_LOAD_GLOBAL/LIR_STORE_GLOBAL inside a
 * module function body can name a global, extern declarations are functions
 * with no body (verified to have zero instructions), and every backend
 * emits globals under internal/local names (LLVM `internal global`, direct
 * backends `lang_global_<index>`). A future IR export/linkage flag or
 * address-of-global op must make this predicate return 1 so the global is
 * kept as a GC root; until then no global is externally visible. */
static int global_externally_visible(const LangIrModule *mod, size_t g) {
  (void)mod;
  (void)g;
  return 0;
}

static int phase_globals(LangIrModule *mod, const uint8_t *live_func,
                         LangIrMinSizeStats *st, LangIrIssueList *issues,
                         int *out_changed) {
  size_t ng = mod->n_globals;
  *out_changed = 0;
  if (ng == 0u) {
    return 0;
  }

  uint8_t *loaded = (uint8_t *)ms_calloc(ng, sizeof(uint8_t));
  uint32_t *map = (uint32_t *)ms_malloc(ng, sizeof(uint32_t));
  if (loaded == NULL || map == NULL) {
    free(loaded);
    free(map);
    ms_issue_oom(issues);
    return 1;
  }

  /* Pre-validate indices and collect loads from reachable code. */
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    if (!live_func[fi]) {
      continue;
    }
    const LangIrFunction *fn = &mod->funcs[fi];
    for (size_t i = 0; i < fn->n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (in->op != LIR_LOAD_GLOBAL && in->op != LIR_STORE_GLOBAL) {
        continue;
      }
      if ((size_t)in->a >= ng) {
        free(loaded);
        free(map);
        ms_issue_internal(issues, "global index out of range");
        return 1;
      }
      if (in->op == LIR_LOAD_GLOBAL) {
        loaded[in->a] = 1u;
      }
    }
  }

  /* Externally visible globals (none representable in the current IR, see
   * the predicate above) are roots and must never be removed. */
  for (size_t g = 0; g < ng; g++) {
    if (global_externally_visible(mod, g)) {
      loaded[g] = 1u;
    }
  }

  size_t new_ng = 0u;
  for (size_t g = 0; g < ng; g++) {
    if (loaded[g]) {
      map[g] = (uint32_t)new_ng;
      new_ng++;
    } else {
      map[g] = LANG_IR_NO_INDEX;
    }
  }

  LangIrGlobal *new_globals = NULL;
  if (new_ng > 0u) {
    new_globals = (LangIrGlobal *)ms_malloc(new_ng, sizeof(LangIrGlobal));
    if (new_globals == NULL) {
      free(loaded);
      free(map);
      ms_issue_oom(issues);
      return 1;
    }
  }

  size_t dead_stores = 0u;
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    if (!live_func[fi]) {
      continue;
    }
    LangIrFunction *fn = &mod->funcs[fi];
    for (size_t i = 0; i < fn->n_instrs; i++) {
      LangIrInstr *in = &fn->instrs[i];
      if (in->op == LIR_LOAD_GLOBAL) {
        in->a = map[in->a];
      } else if (in->op == LIR_STORE_GLOBAL) {
        if (map[in->a] == LANG_IR_NO_INDEX) {
          /* The global is never read: evaluate the value, drop the store.
           * Keeping the producer preserves traps and side effects. */
          uint32_t line = in->line;
          uint32_t col = in->col;
          memset(in, 0, sizeof(*in));
          in->op = LIR_POP;
          in->type = LANG_IR_NO_INDEX;
          in->a = LANG_IR_NO_INDEX;
          in->line = line;
          in->col = col;
          dead_stores++;
        } else {
          in->a = map[in->a];
        }
      }
    }
  }

  size_t j = 0u;
  for (size_t g = 0; g < ng; g++) {
    if (loaded[g]) {
      new_globals[j] = mod->globals[g];
      mod->globals[g].name = NULL;
      mod->globals[g].type = 0;
      j++;
    }
  }
  for (size_t g = 0; g < ng; g++) {
    free(mod->globals[g].name);
  }
  free(mod->globals);
  mod->globals = new_globals;
  mod->n_globals = new_ng;
  mod->cap_globals = new_ng;

  st->dead_global_stores += dead_stores;
  if (new_ng != ng || dead_stores != 0u) {
    *out_changed = 1;
  }
  free(loaded);
  free(map);
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Strings: dead removal + exact duplicate merging                        */
/* ---------------------------------------------------------------------- */

static int string_data_equal(const LangIrString *a, const LangIrString *b) {
  if (a->len != b->len) {
    return 0;
  }
  if (a->len == 0u) {
    return 1;
  }
  if (a->data == NULL || b->data == NULL) {
    return a->data == b->data;
  }
  return memcmp(a->data, b->data, a->len) == 0;
}

static int phase_strings(LangIrModule *mod, const uint8_t *live_func,
                         LangIrMinSizeStats *st, LangIrIssueList *issues,
                         int *out_changed) {
  size_t ns = mod->n_strings;
  *out_changed = 0;
  if (ns == 0u) {
    return 0;
  }

  uint8_t *used = (uint8_t *)ms_calloc(ns, sizeof(uint8_t));
  uint32_t *map = (uint32_t *)ms_malloc(ns, sizeof(uint32_t));
  size_t *keep_old = (size_t *)ms_malloc(ns, sizeof(size_t));
  if (used == NULL || map == NULL || keep_old == NULL) {
    free(used);
    free(map);
    free(keep_old);
    ms_issue_oom(issues);
    return 1;
  }
  for (size_t i = 0; i < ns; i++) {
    map[i] = LANG_IR_NO_INDEX;
  }

  size_t used_count = 0u;
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    if (!live_func[fi]) {
      continue;
    }
    const LangIrFunction *fn = &mod->funcs[fi];
    for (size_t i = 0; i < fn->n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (in->op != LIR_PUSH_STR) {
        continue;
      }
      if ((size_t)in->a >= ns) {
        free(used);
        free(map);
        free(keep_old);
        ms_issue_internal(issues, "string index out of range");
        return 1;
      }
      if (!used[in->a]) {
        used[in->a] = 1u;
        used_count++;
      }
    }
  }

  size_t unique = 0u;
  size_t deduped = 0u;
  for (size_t i = 0; i < ns; i++) {
    if (!used[i]) {
      continue;
    }
    size_t found = SIZE_MAX;
    for (size_t j = 0; j < unique; j++) {
      if (string_data_equal(&mod->strings[keep_old[j]],
                            &mod->strings[i])) {
        found = j;
        break;
      }
    }
    if (found != SIZE_MAX) {
      map[i] = (uint32_t)found;
      deduped++;
    } else {
      map[i] = (uint32_t)unique;
      keep_old[unique] = i;
      unique++;
    }
  }

  LangIrString *new_strings = NULL;
  if (unique > 0u) {
    new_strings = (LangIrString *)ms_malloc(unique, sizeof(LangIrString));
    if (new_strings == NULL) {
      free(used);
      free(map);
      free(keep_old);
      ms_issue_oom(issues);
      return 1;
    }
  }

  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    if (!live_func[fi]) {
      continue;
    }
    LangIrFunction *fn = &mod->funcs[fi];
    for (size_t i = 0; i < fn->n_instrs; i++) {
      LangIrInstr *in = &fn->instrs[i];
      if (in->op == LIR_PUSH_STR) {
        in->a = map[in->a];
      }
    }
  }

  for (size_t j = 0; j < unique; j++) {
    size_t old = keep_old[j];
    new_strings[j] = mod->strings[old];
    mod->strings[old].data = NULL;
    mod->strings[old].len = 0u;
  }
  for (size_t i = 0; i < ns; i++) {
    free(mod->strings[i].data);
  }
  free(mod->strings);
  mod->strings = new_strings;
  mod->n_strings = unique;
  mod->cap_strings = unique;

  st->strings_dead += ns - used_count;
  st->strings_deduped += deduped;
  if (unique != ns) {
    *out_changed = 1;
  }
  free(used);
  free(map);
  free(keep_old);
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Identical function folding (ICF)                                       */
/* ---------------------------------------------------------------------- */

static uint64_t fnv_u32(uint64_t h, uint32_t v) {
  for (unsigned i = 0; i < 4u; i++) {
    unsigned char b = (unsigned char)((v >> (i * 8u)) & 0xffu);
    h ^= (uint64_t)b;
    h *= 1099511628211ULL;
  }
  return h;
}

static uint64_t fnv_u64(uint64_t h, uint64_t v) {
  for (unsigned i = 0; i < 8u; i++) {
    unsigned char b = (unsigned char)((v >> (i * 8u)) & 0xffu);
    h ^= (uint64_t)b;
    h *= 1099511628211ULL;
  }
  return h;
}

static uint64_t double_bits(double d) {
  uint64_t bits = 0u;
  memcpy(&bits, &d, sizeof(bits));
  return bits;
}

static uint64_t fn_hash(const LangIrModule *mod, size_t fi,
                        const uint32_t *cls) {
  const LangIrFunction *fn = &mod->funcs[fi];
  uint64_t h = 1469598103934665603ULL;
  h = fnv_u32(h, fn->ret_type);
  h = fnv_u64(h, (uint64_t)fn->n_params);
  for (size_t p = 0; p < fn->n_params; p++) {
    h = fnv_u32(h, fn->param_types[p]);
  }
  h = fnv_u64(h, (uint64_t)fn->n_locals);
  for (size_t l = 0; l < fn->n_locals; l++) {
    h = fnv_u32(h, fn->locals[l].type);
  }
  h = fnv_u32(h, fn->n_labels);
  h = fnv_u64(h, (uint64_t)fn->n_instrs);
  for (size_t i = 0; i < fn->n_instrs; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    h = fnv_u32(h, (uint32_t)in->op);
    h = fnv_u32(h, in->type);
    if (in->op == LIR_CALL && (size_t)in->a < mod->n_funcs &&
        !mod->funcs[in->a].is_extern) {
      h = fnv_u32(h, 0xE0u);
      h = fnv_u32(h, cls[in->a]);
    } else if (in->op == LIR_CALL) {
      h = fnv_u32(h, 0xE1u);
      h = fnv_u32(h, in->a);
    } else {
      h = fnv_u32(h, in->a);
    }
    h = fnv_u32(h, in->b);
    h = fnv_u64(h, (uint64_t)in->i64);
    h = fnv_u64(h, in->u64);
    h = fnv_u64(h, double_bits(in->f64));
  }
  return h;
}

static int instr_equiv(const LangIrModule *mod, const LangIrInstr *a,
                       const LangIrInstr *b, const uint32_t *cls) {
  if (a->op != b->op || a->type != b->type || a->b != b->b ||
      a->i64 != b->i64 || a->u64 != b->u64) {
    return 0;
  }
  if (double_bits(a->f64) != double_bits(b->f64)) {
    return 0;
  }
  if (a->op == LIR_CALL) {
    uint32_t ta = a->a;
    uint32_t tb = b->a;
    if ((size_t)ta >= mod->n_funcs || (size_t)tb >= mod->n_funcs) {
      return ta == tb;
    }
    int ea = mod->funcs[ta].is_extern;
    int eb = mod->funcs[tb].is_extern;
    if (ea != eb) {
      return 0;
    }
    if (ea) {
      return ta == tb;
    }
    return cls[ta] == cls[tb];
  }
  return a->a == b->a;
}

static int fn_equiv(const LangIrModule *mod, size_t fa_idx, size_t fb_idx,
                    const uint32_t *cls) {
  if (fa_idx == fb_idx) {
    return 1;
  }
  const LangIrFunction *fa = &mod->funcs[fa_idx];
  const LangIrFunction *fb = &mod->funcs[fb_idx];
  if (fa->is_extern || fb->is_extern) {
    return 0;
  }
  if (fa->ret_type != fb->ret_type || fa->n_params != fb->n_params ||
      fa->n_locals != fb->n_locals || fa->n_labels != fb->n_labels ||
      fa->n_instrs != fb->n_instrs) {
    return 0;
  }
  for (size_t i = 0; i < fa->n_params; i++) {
    if (fa->param_types[i] != fb->param_types[i]) {
      return 0;
    }
  }
  for (size_t i = 0; i < fa->n_locals; i++) {
    if (fa->locals[i].type != fb->locals[i].type) {
      return 0;
    }
  }
  for (size_t i = 0; i < fa->n_instrs; i++) {
    if (!instr_equiv(mod, &fa->instrs[i], &fb->instrs[i], cls)) {
      return 0;
    }
  }
  return 1;
}

static int phase_functions(LangIrModule *mod, const uint8_t *live_func,
                           uint32_t main_idx, LangIrMinSizeStats *st,
                           LangIrIssueList *issues) {
  size_t nf = mod->n_funcs;
  uint32_t *cls = (uint32_t *)ms_malloc(nf, sizeof(uint32_t));
  uint32_t *newcls = (uint32_t *)ms_malloc(nf, sizeof(uint32_t));
  uint32_t *rep = (uint32_t *)ms_malloc(nf, sizeof(uint32_t));
  uint64_t *class_hash = (uint64_t *)ms_malloc(nf, sizeof(uint64_t));
  uint32_t *fold_to = (uint32_t *)ms_malloc(nf, sizeof(uint32_t));
  uint32_t *func_new = (uint32_t *)ms_malloc(nf, sizeof(uint32_t));
  uint8_t *keep = (uint8_t *)ms_calloc(nf, sizeof(uint8_t));
  if (cls == NULL || newcls == NULL || rep == NULL || class_hash == NULL ||
      fold_to == NULL || func_new == NULL || keep == NULL) {
    free(cls);
    free(newcls);
    free(rep);
    free(class_hash);
    free(fold_to);
    free(func_new);
    free(keep);
    ms_issue_oom(issues);
    return 1;
  }

  for (size_t f = 0; f < nf; f++) {
    cls[f] = LANG_IR_NO_INDEX;
    newcls[f] = LANG_IR_NO_INDEX;
    fold_to[f] = LANG_IR_NO_INDEX;
    func_new[f] = LANG_IR_NO_INDEX;
  }
  for (size_t f = 0; f < nf; f++) {
    if (live_func[f] && !mod->funcs[f].is_extern) {
      cls[f] = 0u;
    }
  }

  /* Greatest-fixed-point partition refinement over canonical call targets. */
  size_t class_count = 1u;
  int converged = 0;
  for (size_t iter = 0; iter <= nf + 1u; iter++) {
    size_t nc = 0u;
    for (size_t f = 0; f < nf; f++) {
      if (!live_func[f] || mod->funcs[f].is_extern) {
        continue;
      }
      uint64_t h = fn_hash(mod, f, cls);
      size_t found = SIZE_MAX;
      for (size_t c = 0; c < nc; c++) {
        if (class_hash[c] == h && fn_equiv(mod, f, rep[c], cls)) {
          found = c;
          break;
        }
      }
      if (found == SIZE_MAX) {
        rep[nc] = (uint32_t)f;
        class_hash[nc] = h;
        newcls[f] = (uint32_t)nc;
        nc++;
      } else {
        newcls[f] = (uint32_t)found;
      }
    }
    for (size_t f = 0; f < nf; f++) {
      if (live_func[f] && !mod->funcs[f].is_extern) {
        cls[f] = newcls[f];
      }
    }
    if (nc == class_count) {
      class_count = nc;
      converged = 1;
      break;
    }
    class_count = nc;
  }
  if (!converged) {
    free(cls);
    free(newcls);
    free(rep);
    free(class_hash);
    free(fold_to);
    free(func_new);
    free(keep);
    ms_issue_internal(issues, "function partition did not converge");
    return 1;
  }

  /* Keep main as the representative of its class so native backends can
   * still locate the entry function by name. */
  if ((size_t)main_idx < nf && live_func[main_idx] &&
      !mod->funcs[main_idx].is_extern) {
    uint32_t mc = cls[main_idx];
    if ((size_t)mc < class_count) {
      rep[mc] = main_idx;
    }
  }

  for (size_t f = 0; f < nf; f++) {
    if (!live_func[f]) {
      fold_to[f] = LANG_IR_NO_INDEX;
    } else if (mod->funcs[f].is_extern) {
      fold_to[f] = (uint32_t)f;
    } else {
      uint32_t c = cls[f];
      fold_to[f] = rep[c];
    }
  }

  size_t kept = 0u;
  size_t folded = 0u;
  for (size_t f = 0; f < nf; f++) {
    if (live_func[f] && !mod->funcs[f].is_extern &&
        fold_to[f] != (uint32_t)f) {
      folded++;
    }
    if (live_func[f] && fold_to[f] == (uint32_t)f) {
      keep[f] = 1u;
      func_new[f] = (uint32_t)kept;
      kept++;
    }
  }

  LangIrFunction *new_funcs = NULL;
  if (kept > 0u) {
    new_funcs = (LangIrFunction *)ms_malloc(kept, sizeof(LangIrFunction));
    if (new_funcs == NULL) {
      free(cls);
      free(newcls);
      free(rep);
      free(class_hash);
      free(fold_to);
      free(func_new);
      free(keep);
      ms_issue_oom(issues);
      return 1;
    }
  }

  uint32_t init_new = LANG_IR_NO_INDEX;
  if (mod->has_init) {
    uint32_t old_init = mod->init_func;
    if ((size_t)old_init >= nf || fold_to[old_init] == LANG_IR_NO_INDEX ||
        func_new[fold_to[old_init]] == LANG_IR_NO_INDEX) {
      free(new_funcs);
      free(cls);
      free(newcls);
      free(rep);
      free(class_hash);
      free(fold_to);
      free(func_new);
      free(keep);
      ms_issue_internal(issues, "init function was folded away incorrectly");
      return 1;
    }
    init_new = func_new[fold_to[old_init]];
  }
  if ((size_t)main_idx >= nf || !keep[main_idx] ||
      func_new[main_idx] == LANG_IR_NO_INDEX) {
    free(new_funcs);
    free(cls);
    free(newcls);
    free(rep);
    free(class_hash);
    free(fold_to);
    free(func_new);
    free(keep);
    ms_issue_internal(issues, "main function was unexpectedly removed");
    return 1;
  }

  /* Pre-validate all call rewrites before mutating anything. */
  for (size_t f = 0; f < nf; f++) {
    if (!keep[f]) {
      continue;
    }
    const LangIrFunction *fn = &mod->funcs[f];
    for (size_t i = 0; i < fn->n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (in->op != LIR_CALL && in->op != LIR_FN_ADDR) {
        continue;
      }
      if ((size_t)in->a >= nf || fold_to[in->a] == LANG_IR_NO_INDEX ||
          func_new[fold_to[in->a]] == LANG_IR_NO_INDEX) {
        free(new_funcs);
        free(cls);
        free(newcls);
        free(rep);
        free(class_hash);
        free(fold_to);
        free(func_new);
        free(keep);
        ms_issue_internal(issues, "call target missing after folding");
        return 1;
      }
    }
  }

  for (size_t f = 0; f < nf; f++) {
    if (!keep[f]) {
      continue;
    }
    LangIrFunction *fn = &mod->funcs[f];
    for (size_t i = 0; i < fn->n_instrs; i++) {
      LangIrInstr *in = &fn->instrs[i];
      if (in->op == LIR_CALL || in->op == LIR_FN_ADDR) {
        uint32_t rep_old = fold_to[in->a];
        in->a = func_new[rep_old];
      }
    }
  }

  size_t j = 0u;
  for (size_t f = 0; f < nf; f++) {
    if (keep[f]) {
      new_funcs[j] = mod->funcs[f];
      memset(&mod->funcs[f], 0, sizeof(LangIrFunction));
      j++;
    } else {
      free_function_contents(&mod->funcs[f]);
    }
  }
  free(mod->funcs);
  mod->funcs = new_funcs;
  mod->n_funcs = kept;
  mod->cap_funcs = kept;
  if (mod->has_init) {
    mod->init_func = init_new;
  }

  st->functions_folded = folded;
  st->functions_after = kept;
  free(cls);
  free(newcls);
  free(rep);
  free(class_hash);
  free(fold_to);
  free(func_new);
  free(keep);
  return 0;
}

/* ---------------------------------------------------------------------- */
/* Public API                                                             */
/* ---------------------------------------------------------------------- */

void lang_ir_min_size_stats_init(LangIrMinSizeStats *stats) {
  if (stats == NULL) {
    return;
  }
  memset(stats, 0, sizeof(*stats));
}

int lang_ir_min_size_module(LangIrModule *mod, LangIrMinSizeStats *stats,
                            LangIrIssueList *issues) {
  lang_ir_min_size_stats_init(stats);
  if (issues == NULL) {
    return 1;
  }
  if (mod == NULL) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "no IR module for min-size pass");
    return 1;
  }
  if (lang_ir_verify_module(mod, issues) != 0) {
    return 1;
  }

  LangIrMinSizeStats st;
  lang_ir_min_size_stats_init(&st);
  st.functions_before = mod->n_funcs;
  st.globals_before = mod->n_globals;
  st.strings_before = mod->n_strings;
  st.types_before = mod->n_types;
  size_t locals_before = 0u;
  if (count_module_locals(mod, &locals_before) != 0) {
    ms_issue_internal(issues, "local count overflow");
    return 1;
  }
  st.locals_before = locals_before;
  size_t instrs_before = 0u;
  if (count_module_instrs(mod, &instrs_before) != 0) {
    ms_issue_internal(issues, "instruction count overflow");
    return 1;
  }
  st.instrs_before = instrs_before;

  uint32_t main_idx = 0u;
  if (!find_main_index(mod, &main_idx)) {
    (void)lang_ir_issue_add(issues, "E0000", NULL, SIZE_MAX,
                            "min-size pass requires a non-extern main "
                            "function");
    return 1;
  }

  if (phase_unreachable_blocks(mod, issues) != 0) {
    return 1;
  }
  for (int round = 0; round < 16; round++) {
    int peephole_changed = 0;
    int cold_changed = 0;
    int branch_changed = 0;
    if (phase_peepholes(mod, &st, issues, &peephole_changed) != 0) {
      return 1;
    }
    if (phase_cold_layout(mod, &st, issues, &cold_changed) != 0) {
      return 1;
    }
    if (phase_branch_layout(mod, &st, issues, &branch_changed) != 0) {
      return 1;
    }
    if (!peephole_changed && !cold_changed && !branch_changed) {
      break;
    }
    if (phase_unreachable_blocks(mod, issues) != 0) {
      return 1;
    }
  }

  size_t nf = mod->n_funcs;
  uint8_t *live_func = (uint8_t *)ms_calloc(nf, sizeof(uint8_t));
  size_t *queue = (size_t *)ms_malloc(nf, sizeof(size_t));
  if (live_func == NULL || queue == NULL) {
    free(live_func);
    free(queue);
    ms_issue_oom(issues);
    return 1;
  }
  if (mark_reachable(mod, live_func, queue, main_idx, issues) != 0) {
    free(live_func);
    free(queue);
    return 1;
  }

  size_t dead_funcs = 0u;
  for (size_t f = 0; f < nf; f++) {
    if (!live_func[f]) {
      dead_funcs++;
    }
  }
  st.functions_dead = dead_funcs;
  free(queue);

  /* Run dead-stack cleanup, dead-global and string compaction to a fixed
   * point: removing a dead store/expression can expose another unused global
   * or string, and a single fixed point keeps the pass idempotent. */
  size_t max_iters = 8u;
  if (st.globals_before > SIZE_MAX - max_iters) {
    max_iters = SIZE_MAX;
  } else {
    max_iters += st.globals_before;
  }
  if (st.strings_before > SIZE_MAX - max_iters) {
    max_iters = SIZE_MAX;
  } else {
    max_iters += st.strings_before;
  }
  size_t twice_instrs = st.instrs_before > SIZE_MAX / 2u
                            ? SIZE_MAX
                            : st.instrs_before * 2u;
  if (twice_instrs > SIZE_MAX - max_iters) {
    max_iters = SIZE_MAX;
  } else {
    max_iters += twice_instrs;
  }

  size_t iter = 0u;
  for (;;) {
    int cleanup_changed = 0;
    for (size_t fi = 0; fi < mod->n_funcs; fi++) {
      if (!live_func[fi]) {
        continue;
      }
      LangIrFunction *fn = &mod->funcs[fi];
      if (fn->is_extern || fn->n_instrs == 0u) {
        continue;
      }
      if (fn->n_instrs >= SIZE_MAX) {
        free(live_func);
        ms_issue_internal(issues, "instruction count overflow");
        return 1;
      }
      MsVal *vals =
          (MsVal *)ms_malloc(fn->n_instrs + 1u, sizeof(MsVal));
      if (vals == NULL) {
        free(live_func);
        ms_issue_oom(issues);
        return 1;
      }
      int fn_changed = 0;
      int crc = cancel_dead_stack_exprs(mod, fn, vals, &fn_changed);
      free(vals);
      if (crc != 0) {
        free(live_func);
        ms_issue_internal(issues, "stack cleanup failed");
        return 1;
      }
      if (fn_changed) {
        cleanup_changed = 1;
      }
    }
    int globals_changed = 0;
    int strings_changed = 0;
    if (phase_globals(mod, live_func, &st, issues, &globals_changed) != 0) {
      free(live_func);
      return 1;
    }
    if (phase_strings(mod, live_func, &st, issues, &strings_changed) != 0) {
      free(live_func);
      return 1;
    }
    if (!cleanup_changed && !globals_changed && !strings_changed) {
      break;
    }
    iter++;
    if (iter > max_iters) {
      free(live_func);
      ms_issue_internal(issues, "cleanup phases did not converge");
      return 1;
    }
  }

  if (phase_locals(mod, issues) != 0) {
    free(live_func);
    return 1;
  }
  if (phase_functions(mod, live_func, main_idx, &st, issues) != 0) {
    free(live_func);
    return 1;
  }
  free(live_func);

  if (phase_types(mod, issues) != 0) {
    return 1;
  }

  st.functions_after = mod->n_funcs;
  st.globals_after = mod->n_globals;
  st.strings_after = mod->n_strings;
  st.types_after = mod->n_types;
  size_t locals_after = 0u;
  if (count_module_locals(mod, &locals_after) != 0) {
    ms_issue_internal(issues, "local count overflow after pass");
    return 1;
  }
  st.locals_after = locals_after;

  if (lang_ir_verify_module(mod, issues) != 0) {
    return 1;
  }
  size_t instrs_after = 0u;
  if (count_module_instrs(mod, &instrs_after) != 0) {
    ms_issue_internal(issues, "instruction count overflow after pass");
    return 1;
  }
  /* Guard the subtraction-based report fields against inconsistent counts
   * so a bug can never publish wrapped statistics. */
  if (st.functions_after > st.functions_before ||
      st.globals_after > st.globals_before ||
      st.strings_after > st.strings_before ||
      st.types_after > st.types_before ||
      st.locals_after > st.locals_before) {
    ms_issue_internal(issues, "size report underflow");
    return 1;
  }
  st.functions_removed = st.functions_before - st.functions_after;
  st.globals_removed = st.globals_before - st.globals_after;
  st.strings_removed = st.strings_before - st.strings_after;
  st.types_removed = st.types_before - st.types_after;
  st.locals_removed = st.locals_before - st.locals_after;
  st.instrs_after = instrs_after;
  if (instrs_after > instrs_before) {
    st.instrs_added = instrs_after - instrs_before;
    st.instrs_removed = 0u;
  } else {
    st.instrs_added = 0u;
    st.instrs_removed = instrs_before - instrs_after;
  }
  if (stats != NULL) {
    *stats = st;
  }
  return 0;
}
