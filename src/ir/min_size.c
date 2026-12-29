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
      if (in->op != LIR_CALL) {
        continue;
      }
      if ((size_t)in->a >= nf) {
        ms_issue_internal(issues, "call target out of range");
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

static int is_literal_push(LangIrOp op) {
  return op == LIR_PUSH_I32 || op == LIR_PUSH_I64 || op == LIR_PUSH_U32 ||
         op == LIR_PUSH_U64 || op == LIR_PUSH_BOOL || op == LIR_PUSH_F64 ||
         op == LIR_PUSH_STR;
}

/* Cancel adjacent pure literal pushes consumed by POP. A push/pop pair is
 * stack neutral and the push cannot trap or have side effects. Labels are
 * kept as instructions, so a jump target between the pair prevents the
 * cancellation. This makes left-over dead global initialisers disappear. */
static void compact_push_pop(LangIrFunction *fn) {
  size_t out = 0u;
  for (size_t i = 0; i < fn->n_instrs; i++) {
    LangIrInstr cur = fn->instrs[i];
    if (cur.op == LIR_POP && out > 0u &&
        is_literal_push(fn->instrs[out - 1u].op)) {
      out--;
      continue;
    }
    if (out != i) {
      fn->instrs[out] = cur;
    }
    out++;
  }
  fn->n_instrs = out;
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
                         LangIrMinSizeStats *st, LangIrIssueList *issues) {
  size_t ng = mod->n_globals;
  st->globals_before = ng;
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
    compact_push_pop(fn);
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

  st->globals_after = new_ng;
  st->globals_removed = ng - new_ng;
  st->dead_global_stores = dead_stores;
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
                         LangIrMinSizeStats *st, LangIrIssueList *issues) {
  size_t ns = mod->n_strings;
  st->strings_before = ns;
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

  st->strings_after = unique;
  st->strings_removed = ns - unique;
  st->strings_dead = ns - used_count;
  st->strings_deduped = deduped;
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
      if (in->op != LIR_CALL) {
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
      if (in->op == LIR_CALL) {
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

  if (phase_globals(mod, live_func, &st, issues) != 0) {
    free(live_func);
    return 1;
  }
  if (phase_strings(mod, live_func, &st, issues) != 0) {
    free(live_func);
    return 1;
  }
  if (phase_functions(mod, live_func, main_idx, &st, issues) != 0) {
    free(live_func);
    return 1;
  }
  free(live_func);

  st.functions_after = mod->n_funcs;
  st.globals_after = mod->n_globals;
  st.strings_after = mod->n_strings;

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
      instrs_after > instrs_before) {
    ms_issue_internal(issues, "size report underflow");
    return 1;
  }
  st.functions_removed = st.functions_before - st.functions_after;
  st.globals_removed = st.globals_before - st.globals_after;
  st.strings_removed = st.strings_before - st.strings_after;
  st.instrs_after = instrs_after;
  st.instrs_removed = instrs_before - instrs_after;
  if (stats != NULL) {
    *stats = st;
  }
  return 0;
}
