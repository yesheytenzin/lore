#include "layout.h"

#include <stdlib.h>
#include <string.h>

static LangIrLayoutMode g_layout_mode = LANG_IR_LAYOUT_DECL;
static unsigned g_small_string_max = 0u;

int lang_ir_layout_mode_parse(const char *name, LangIrLayoutMode *out) {
  if (name == NULL || out == NULL) {
    return -1;
  }
  if (strcmp(name, "decl") == 0 || strcmp(name, "declaration") == 0) {
    *out = LANG_IR_LAYOUT_DECL;
    return 0;
  }
  if (strcmp(name, "compact") == 0) {
    *out = LANG_IR_LAYOUT_COMPACT;
    return 0;
  }
  return -1;
}

const char *lang_ir_layout_mode_name(LangIrLayoutMode mode) {
  switch (mode) {
    case LANG_IR_LAYOUT_DECL:
      return "decl";
    case LANG_IR_LAYOUT_COMPACT:
      return "compact";
    default:
      return "?";
  }
}

void lang_ir_set_layout_mode(LangIrLayoutMode mode) {
  g_layout_mode = mode;
}

LangIrLayoutMode lang_ir_get_layout_mode(void) {
  return g_layout_mode;
}

unsigned lang_ir_layout_small_string_max(void) { return g_small_string_max; }
void lang_ir_layout_set_small_string_max(unsigned max_inline) {
  g_small_string_max = max_inline;
}

void lang_ir_layout_stats_init(LangIrLayoutStats *stats) {
  if (stats != NULL) {
    memset(stats, 0, sizeof(*stats));
  }
}

static uint64_t layout_align_up(uint64_t v, uint64_t align) {
  if (align <= 1u) {
    return v;
  }
  uint64_t rem = v % align;
  return rem == 0u ? v : v + (align - rem);
}

#define LAYOUT_MAX_DEPTH 64u

static int measure_rec(const LangIrModule *mod, uint32_t type,
                       unsigned depth, uint64_t *out_size,
                       uint64_t *out_align) {
  if (mod == NULL || out_size == NULL || out_align == NULL ||
      type >= mod->n_types || depth > LAYOUT_MAX_DEPTH) {
    *out_size = 8u;
    *out_align = 8u;
    return 0;
  }
  const LangIrType *t = &mod->types[type];
  switch (t->kind) {
    case LIR_T_VOID:
      *out_size = 0u;
      *out_align = 1u;
      return 0;
    case LIR_T_BOOL:
      *out_size = 1u;
      *out_align = 1u;
      return 0;
    case LIR_T_I32:
    case LIR_T_U32:
      *out_size = 4u;
      *out_align = 4u;
      return 0;
    case LIR_T_I64:
    case LIR_T_U64:
    case LIR_T_F64:
    case LIR_T_FN:
      *out_size = 8u;
      *out_align = 8u;
      return 0;
    case LIR_T_STR:
      /* %lang.str = type { ptr, i64 } */
      *out_size = 16u;
      *out_align = 8u;
      return 0;
    case LIR_T_ARRAY: {
      uint64_t es = 0u;
      uint64_t ea = 1u;
      if (t->compact_elem_width != 0u) {
        es = (uint64_t)t->compact_elem_width;
        ea = es;
      } else {
        (void)measure_rec(mod, t->elem, depth + 1u, &es, &ea);
      }
      uint64_t len = t->len > 0 ? (uint64_t)t->len : 0u;
      *out_align = ea;
      *out_size = len * es;
      return 0;
    }
    case LIR_T_STRUCT: {
      uint64_t size = 0u;
      uint64_t align = 1u;
      if (t->fields == NULL || t->n_fields == 0u) {
        *out_size = 1u;
        *out_align = 1u;
        return 0;
      }
      for (uint32_t f = 0; f < t->n_fields; f++) {
        uint64_t fs = 0u;
        uint64_t fa = 1u;
        if (t->fields[f].compact_width != 0u) {
          fs = (uint64_t)t->fields[f].compact_width;
          fa = fs;
        } else {
          (void)measure_rec(mod, t->fields[f].type, depth + 1u, &fs, &fa);
        }
        if (fa > align) {
          align = fa;
        }
        size = layout_align_up(size, fa);
        size += fs;
      }
      *out_align = align;
      *out_size = layout_align_up(size, align);
      return 0;
    }
    case LIR_T_ENUM: {
      if (t->enum_packing != LANG_IR_ENUM_PACK_NONE) {
        /* Compact scalar encoding: one 64-bit word carries tag + payload. */
        *out_size = 8u;
        *out_align = 8u;
        return 0;
      }
      /* Mirrors the LLVM representation: { i32 tag, payload-union }. */
      uint64_t align = 4u;
      uint64_t payload_size = 0u;
      if (t->variants != NULL) {
        for (uint32_t v = 0; v < t->n_variants; v++) {
          const LangIrVariant *var = &t->variants[v];
          uint64_t vsize = 0u;
          uint64_t valign = 1u;
          for (uint32_t p = 0; p < var->n_payload; p++) {
            uint64_t ps = 0u;
            uint64_t pa = 1u;
            (void)measure_rec(mod, var->payload_types[p], depth + 1u, &ps,
                              &pa);
            if (pa > valign) {
              valign = pa;
            }
            vsize = layout_align_up(vsize, pa);
            vsize += ps;
          }
          if (valign > align) {
            align = valign;
          }
          vsize = layout_align_up(vsize, valign);
          if (vsize > payload_size) {
            payload_size = vsize;
          }
        }
      }
      uint64_t off = layout_align_up(4u, align);
      *out_align = align;
      *out_size = layout_align_up(off + payload_size, align);
      return 0;
    }
    default:
      *out_size = 8u;
      *out_align = 8u;
      return 0;
  }
}

int lang_ir_layout_type_measure(const LangIrModule *mod, uint32_t type,
                                uint64_t *out_size, uint64_t *out_align) {
  if (mod == NULL || out_size == NULL || out_align == NULL) {
    return -1;
  }
  return measure_rec(mod, type, 0u, out_size, out_align);
}

/* Natural LLVM/IR storage width of a scalar type in bytes; 0 for aggregates
 * whose layout is computed recursively. */
static uint8_t ir_storage_width(const LangIrModule *mod, uint32_t type) {
  if (mod == NULL || type >= mod->n_types) {
    return 0u;
  }
  switch (mod->types[type].kind) {
    case LIR_T_BOOL:
      return 1u;
    case LIR_T_I32:
    case LIR_T_U32:
      return 4u;
    case LIR_T_I64:
    case LIR_T_U64:
    case LIR_T_F64:
    case LIR_T_FN:
    case LIR_T_ENUM:
      return 8u;
    default:
      return 0u;
  }
}

/* Source-type-directed compact width: NULL means keep the natural IR width.
 * Source narrow integers are distinct source types even though lowering maps
 * them onto i32/u32; packed enums have their own scalar storage width. */
static uint8_t compact_scalar_width(const LangIrModule *mod, uint32_t type,
                                    uint8_t src_kind) {
  if (mod == NULL || type >= mod->n_types) {
    return 0u;
  }
  const LangIrType *t = &mod->types[type];
  if (t->kind == LIR_T_ENUM) {
    if (t->enum_packing != LANG_IR_ENUM_PACK_NONE) {
      unsigned w = lang_ir_enum_storage_width(mod, type);
      return w < 8u ? (uint8_t)w : 0u;
    }
    return 0u;
  }
  switch (src_kind & LANG_IR_SRC_KIND_MASK) {
    case LANG_TYPE_I8:
    case LANG_TYPE_U8:
      return t->kind == LIR_T_I32 || t->kind == LIR_T_U32 ? 1u : 0u;
    case LANG_TYPE_I16:
    case LANG_TYPE_U16:
      return t->kind == LIR_T_I32 || t->kind == LIR_T_U32 ? 2u : 0u;
    default:
      break;
  }
  uint8_t natural = ir_storage_width(mod, type);
  if ((t->kind == LIR_T_I32 || t->kind == LIR_T_U32) && natural > 4u) {
    return 4u;
  }
  return 0u;
}

static uint8_t compact_field_width(const LangIrModule *mod,
                                   const LangIrField *f) {
  if (f == NULL) {
    return 0u;
  }
  uint8_t w = compact_scalar_width(mod, f->type, f->src_kind);
  if (w == 0u) {
    return 0u;
  }
  uint8_t natural = ir_storage_width(mod, f->type);
  return natural != 0u && w < natural ? w : 0u;
}

static uint8_t compact_array_elem_width(const LangIrModule *mod,
                                        const LangIrType *t) {
  if (t == NULL || t->kind != LIR_T_ARRAY || t->elem >= mod->n_types) {
    return 0u;
  }
  uint8_t w = compact_scalar_width(mod, t->elem, t->elem_src_kind);
  if (w == 0u) {
    return 0u;
  }
  uint8_t natural = ir_storage_width(mod, t->elem);
  return natural != 0u && w < natural ? w : 0u;
}

typedef struct LayoutFieldKey {
  uint64_t align;
  uint64_t size;
  uint32_t old_index;
  uint32_t new_index;
} LayoutFieldKey;

typedef struct LayoutTypeMap {
  uint32_t n;
  uint32_t *map;  /* old -> new */
  uint32_t *perm; /* new -> old */
  int changed;
} LayoutTypeMap;

static int cmp_field_key(const void *pa, const void *pb) {
  const LayoutFieldKey *a = (const LayoutFieldKey *)pa;
  const LayoutFieldKey *b = (const LayoutFieldKey *)pb;
  if (a->align != b->align) {
    return a->align > b->align ? -1 : 1;
  }
  if (a->size != b->size) {
    return a->size > b->size ? -1 : 1;
  }
  if (a->old_index != b->old_index) {
    return a->old_index < b->old_index ? -1 : 1;
  }
  return 0;
}

static char *layout_strdup(const char *s) {
  if (s == NULL) {
    return NULL;
  }
  size_t n = strlen(s);
  char *p = (char *)malloc(n + 1u);
  if (p != NULL) {
    memcpy(p, s, n + 1u);
  }
  return p;
}

static int type_map_alloc(LayoutTypeMap *tm, uint32_t n) {
  memset(tm, 0, sizeof(*tm));
  tm->n = n;
  if (n == 0u) {
    return 0;
  }
  tm->map = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
  tm->perm = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
  if (tm->map == NULL || tm->perm == NULL) {
    free(tm->map);
    free(tm->perm);
    memset(tm, 0, sizeof(*tm));
    return -1;
  }
  return 0;
}

static int fn_add_locals(LangIrFunction *fn, size_t count, uint32_t *out_base) {
  if (count == 0u) {
    return 0;
  }
  if (fn->n_locals > SIZE_MAX - count ||
      fn->n_locals + count > UINT32_MAX) {
    return -1;
  }
  LangIrLocal *grown = (LangIrLocal *)realloc(
      fn->locals, (fn->n_locals + count) * sizeof(LangIrLocal));
  if (grown == NULL) {
    return -1;
  }
  fn->locals = grown;
  size_t base = fn->n_locals;
  memset(fn->locals + base, 0, count * sizeof(LangIrLocal));
  fn->n_locals += count;
  *out_base = (uint32_t)base;
  return 0;
}


/* Decide whether an enum can be packed into one 64-bit scalar. Returns
 * LANG_IR_ENUM_PACK_NONE to fall back to the declaration/heap layout. Safe
 * fallback is the default: any i64/u64/f64/str/aggregate payload or malformed
 * variant table declines packing. Multi-payload variants are bit-packed by
 * FIELDS when all payload bits plus the tag fit in 64 bits. */

static unsigned enum_payload_bits(const LangIrVariant *var,
                                  uint32_t payload) {
  if (var->payload_types == NULL || payload >= var->n_payload) {
    return 0u;
  }
  uint32_t pt = var->payload_types[payload];
  uint8_t sk = 0u;
  if (var->payload_kinds != NULL) {
    sk = var->payload_kinds[payload];
  }
  switch (sk & LANG_IR_SRC_KIND_MASK) {
    case LANG_TYPE_BOOL:
      return pt == (uint32_t)LIR_T_BOOL ? 1u : 0u;
    case LANG_TYPE_I8:
    case LANG_TYPE_U8:
      return pt == (uint32_t)LIR_T_I32 || pt == (uint32_t)LIR_T_U32 ? 8u
                                                                   : 0u;
    case LANG_TYPE_I16:
    case LANG_TYPE_U16:
      return pt == (uint32_t)LIR_T_I32 || pt == (uint32_t)LIR_T_U32 ? 16u
                                                                   : 0u;
    case LANG_TYPE_I32:
    case LANG_TYPE_U32:
      return pt == (uint32_t)LIR_T_I32 || pt == (uint32_t)LIR_T_U32 ? 32u
                                                                   : 0u;
    case LANG_TYPE_I64:
    case LANG_TYPE_U64:
    case LANG_TYPE_ISIZE:
    case LANG_TYPE_USIZE:
      return pt == (uint32_t)LIR_T_I64 || pt == (uint32_t)LIR_T_U64 ? 64u
                                                                   : 0u;
    default:
      break;
  }
  if (pt == (uint32_t)LIR_T_BOOL) {
    return 1u;
  }
  if (pt == (uint32_t)LIR_T_I32 || pt == (uint32_t)LIR_T_U32) {
    return 32u;
  }
  if (pt == (uint32_t)LIR_T_I64 || pt == (uint32_t)LIR_T_U64) {
    return 64u;
  }
  return 0u;
}

static uint8_t enum_tag_bits(uint32_t n_variants) {
  uint64_t nv = (uint64_t)n_variants;
  uint8_t bits = 0u;
  while (bits < 64u && (UINT64_C(1) << bits) < nv) {
    bits++;
  }
  return bits;
}

static uint8_t plan_enum_packing(const LangIrType *t, int *malformed,
                                 uint8_t *out_payload_bits) {
  *malformed = 0;
  *out_payload_bits = 0u;
  if (t->n_variants == 0u) {
    return LANG_IR_ENUM_PACK_NONE;
  }
  if (t->variants == NULL) {
    *malformed = 1;
    return LANG_IR_ENUM_PACK_NONE;
  }
  int all_bool = 1;
  int multi_payload = 0;
  uint32_t max_bits = 0u;
  for (uint32_t v = 0; v < t->n_variants; v++) {
    const LangIrVariant *var = &t->variants[v];
    if (var->n_payload > 1u) {
      multi_payload = 1;
      all_bool = 0;
    }
    if (var->n_payload == 0u) {
      continue;
    }
    if (var->payload_types == NULL) {
      *malformed = 1;
      return LANG_IR_ENUM_PACK_NONE;
    }
    uint32_t bits = 0u;
    for (uint32_t p = 0; p < var->n_payload; p++) {
      unsigned w = enum_payload_bits(var, p);
      if (w == 0u) {
        return LANG_IR_ENUM_PACK_NONE;
      }
      if (w != 1u) {
        all_bool = 0;
      }
      bits += w;
    }
    if (bits > max_bits) {
      max_bits = bits;
    }
  }
  if (all_bool && !multi_payload) {
    if (t->n_variants > 0x7fffffffu) {
      return LANG_IR_ENUM_PACK_NONE;
    }
    *out_payload_bits = 1u;
    return LANG_IR_ENUM_PACK_BOOL;
  }
  if (!multi_payload && max_bits == 32u) {
    if (t->n_variants > 0x7fffffffu) {
      return LANG_IR_ENUM_PACK_NONE;
    }
    *out_payload_bits = 32u;
    return LANG_IR_ENUM_PACK_WORD32;
  }
  uint8_t tag_bits = enum_tag_bits(t->n_variants);
  if (t->n_variants > 1u && tag_bits >= 64u) {
    return LANG_IR_ENUM_PACK_NONE;
  }
  if (max_bits == 0u || max_bits > 64u ||
      (uint64_t)max_bits + (t->n_variants > 1u ? tag_bits : 0u) > 64u) {
    return LANG_IR_ENUM_PACK_NONE;
  }
  *out_payload_bits = (uint8_t)max_bits;
  return LANG_IR_ENUM_PACK_FIELDS;
}

/* A two-variant option-like enum with one nullary variant and one non-null
 * 64-bit handle payload needs no tag: 0 encodes the nullary variant and a
 * non-zero handle encodes the payload variant. */
static int plan_enum_niche64(const LangIrType *t, uint32_t *out_nullary,
                             uint32_t *out_payload) {
  if (t->n_variants != 2u || t->variants == NULL) {
    return 0;
  }
  int nullary = -1;
  int payload = -1;
  for (uint32_t v = 0; v < t->n_variants; v++) {
    const LangIrVariant *var = &t->variants[v];
    if (var->n_payload == 0u) {
      if (nullary >= 0) {
        return 0;
      }
      nullary = (int)v;
      continue;
    }
    if (var->n_payload != 1u || var->payload_types == NULL ||
        var->payload_types[0] != (uint32_t)LIR_T_I64) {
      return 0;
    }
    uint8_t sk = var->payload_kinds != NULL ? var->payload_kinds[0] : 0u;
    if ((sk & LANG_IR_SRC_NONNULL_HANDLE) == 0u) {
      return 0;
    }
    if (payload >= 0) {
      return 0;
    }
    payload = (int)v;
  }
  if (nullary < 0 || payload < 0) {
    return 0;
  }
  *out_nullary = (uint32_t)nullary;
  *out_payload = (uint32_t)payload;
  return 1;
}

static int rewrite_function(LangIrFunction *fn, const LangIrModule *mod,
                            const LayoutTypeMap *maps,
                            LangIrLayoutStats *st,
                            LangIrIssueList *issues) {
  if (fn->is_extern) {
    return 0;
  }
  size_t new_count = fn->n_instrs;
  size_t add_locals = 0;
  int need_rewrite = 0;
  for (size_t i = 0; i < fn->n_instrs; i++) {
    const LangIrInstr *in = &fn->instrs[i];
    if (in->op == LIR_STRUCT_NEW) {
      if (in->type >= mod->n_types ||
          mod->types[in->type].kind != LIR_T_STRUCT ||
          in->a != mod->types[in->type].n_fields) {
        (void)lang_ir_issue_add(issues, "E0000",
                                fn->name != NULL ? fn->name : "?", i,
                                "layout pass requires a well-formed struct.new");
        return 1;
      }
      const LayoutTypeMap *tm = &maps[in->type];
      if (!tm->changed || in->a <= 1u) {
        continue;
      }
      uint32_t n = in->a;
      new_count += (size_t)(2u * n);
      add_locals += n;
      need_rewrite = 1;
    } else if ((in->op == LIR_STRUCT_GET || in->op == LIR_STRUCT_SET ||
                in->op == LIR_LFIELD_ADDR) &&
               in->type < mod->n_types &&
               mod->types[in->type].kind == LIR_T_STRUCT &&
               maps[in->type].changed) {
      need_rewrite = 1;
    }
  }
  if (!need_rewrite) {
    return 0;
  }
  uint32_t local_base = 0;
  if (add_locals > 0u) {
    if (fn_add_locals(fn, add_locals, &local_base) != 0) {
      (void)lang_ir_issue_add(issues, "E0000",
                              fn->name != NULL ? fn->name : "?", SIZE_MAX,
                              "out of memory adding layout temporaries");
      return 1;
    }
    if (st != NULL) {
      st->locals_added += add_locals;
    }
  }
  LangIrInstr *out =
      (LangIrInstr *)malloc(new_count * sizeof(LangIrInstr));
  if (out == NULL) {
    (void)lang_ir_issue_add(issues, "E0000",
                            fn->name != NULL ? fn->name : "?", SIZE_MAX,
                            "out of memory rewriting layout");
    return 1;
  }
  size_t w = 0;
  uint32_t next_local = local_base;
  for (size_t i = 0; i < fn->n_instrs; i++) {
    LangIrInstr in = fn->instrs[i];
    if (in.op == LIR_STRUCT_NEW && in.type < mod->n_types &&
        mod->types[in.type].kind == LIR_T_STRUCT) {
      const LayoutTypeMap *tm = &maps[in.type];
      if (tm->changed && in.a > 1u) {
        uint32_t n = in.a;
        uint32_t base = next_local;
        next_local += n;
        const LangIrType *ty = &mod->types[in.type];
        /* New index k holds field whose old declaration index is
         * tm->perm[k]; local slot base+old receives that value. */
        for (uint32_t old = 0; old < n; old++) {
          uint32_t new_idx = tm->map[old];
          uint32_t ftype = ty->fields[new_idx].type;
          char nm[48];
          snprintf(nm, sizeof(nm), "__layout_tmp_%u", (unsigned)(base + old));
          fn->locals[(size_t)(base + old)].type = ftype;
          fn->locals[(size_t)(base + old)].name = layout_strdup(nm);
          if (fn->locals[(size_t)(base + old)].name == NULL) {
            free(out);
            (void)lang_ir_issue_add(
                issues, "E0000", fn->name != NULL ? fn->name : "?", SIZE_MAX,
                "out of memory naming layout temporary");
            return 1;
          }
        }
        /* Stack currently holds v_old[0] .. v_old[n-1] (top is n-1). */
        for (uint32_t k = n; k > 0u; k--) {
          uint32_t old = k - 1u;
          LangIrInstr s;
          memset(&s, 0, sizeof(s));
          s.op = LIR_STORE_LOCAL;
          s.type = fn->locals[(size_t)(base + old)].type;
          s.a = base + old;
          s.b = LANG_IR_NO_INDEX;
          s.line = in.line;
          s.col = in.col;
          out[w++] = s;
        }
        for (uint32_t new_idx = 0; new_idx < n; new_idx++) {
          uint32_t old = tm->perm[new_idx];
          LangIrInstr l;
          memset(&l, 0, sizeof(l));
          l.op = LIR_LOAD_LOCAL;
          l.type = fn->locals[(size_t)(base + old)].type;
          l.a = base + old;
          l.b = LANG_IR_NO_INDEX;
          l.line = in.line;
          l.col = in.col;
          out[w++] = l;
        }
        out[w++] = in;
        if (st != NULL) {
          st->struct_new_rewritten++;
        }
        continue;
      }
    }
    if ((in.op == LIR_STRUCT_GET || in.op == LIR_STRUCT_SET ||
         in.op == LIR_LFIELD_ADDR) &&
        in.type < mod->n_types &&
        mod->types[in.type].kind == LIR_T_STRUCT) {
      const LayoutTypeMap *tm = &maps[in.type];
      if (tm->changed) {
        if (in.a >= tm->n) {
          free(out);
          (void)lang_ir_issue_add(
              issues, "E0000", fn->name != NULL ? fn->name : "?", i,
              "struct field index out of range in layout pass");
          return 1;
        }
        in.a = tm->map[in.a];
        if (st != NULL) {
          st->field_refs_remapped++;
        }
      }
    }
    out[w++] = in;
  }
  free(fn->instrs);
  fn->instrs = out;
  fn->n_instrs = w;
  return 0;
}

static int plan_type_metadata(LangIrModule *mod, LangIrLayoutStats *st) {
  size_t n_types = mod->n_types;
  for (size_t ti = 0; ti < n_types; ti++) {
    LangIrType *t = &mod->types[ti];
    uint64_t sz = 0u, al = 0u;
    if (measure_rec(mod, (uint32_t)ti, 0u, &sz, &al) != 0) {
      return 1;
    }
    if (t->kind == LIR_T_STRUCT) {
      free(t->field_offsets);
      t->field_offsets = NULL;
      if (t->n_fields > 0u) {
        t->field_offsets =
            (uint64_t *)calloc((size_t)t->n_fields, sizeof(uint64_t));
        if (t->field_offsets == NULL) {
          return 1;
        }
        uint64_t off = 0u;
        uint64_t max_align = 1u;
        for (uint32_t f = 0; f < t->n_fields; f++) {
          uint64_t fs = 0u, fa = 1u;
          if (t->fields[f].compact_width != 0u) {
            fs = (uint64_t)t->fields[f].compact_width;
            fa = fs;
          } else {
            (void)measure_rec(mod, t->fields[f].type, 0u, &fs, &fa);
          }
          if (fa > max_align) {
            max_align = fa;
          }
          off = layout_align_up(off, fa);
          t->field_offsets[f] = off;
          off += fs;
        }
        al = max_align;
        sz = layout_align_up(off, max_align);
      }
      t->layout_stride = 0u;
      if (st != NULL) {
        st->struct_types_measured++;
        st->struct_compact_bytes += (size_t)sz;
        st->struct_slot_bytes += (size_t)(8u * (uint64_t)t->n_fields);
      }
    } else if (t->kind == LIR_T_ARRAY) {
      uint64_t es = 0u, ea = 1u;
      if (t->compact_elem_width != 0u) {
        es = (uint64_t)t->compact_elem_width;
        ea = es;
      } else {
        (void)measure_rec(mod, t->elem, 0u, &es, &ea);
      }
      t->layout_stride = es;
      if (st != NULL) {
        st->array_types_measured++;
      }
    } else if (t->kind == LIR_T_ENUM && t->enum_packing != LANG_IR_ENUM_PACK_NONE) {
      t->layout_stride = 0u;
    } else {
      t->layout_stride = 0u;
    }
    t->layout_size = sz;
    t->layout_align = al;
    t->layout_valid = 1u;
  }
  return 0;
}

/* Natural width of a value inside a native heap cell. Narrow source integer
 * kinds map onto i32/u32 in IR but keep their byte/halfword storage width. */
static uint8_t native_width(const LangIrModule *mod, uint32_t type,
                            uint8_t src_kind) {
  if (mod == NULL || type >= mod->n_types) {
    return 8u;
  }
  const LangIrType *t = &mod->types[type];
  if (t->kind == LIR_T_ENUM && t->enum_packing != LANG_IR_ENUM_PACK_NONE) {
    return (uint8_t)lang_ir_enum_storage_width(mod, type);
  }
  if (t->kind == LIR_T_BOOL) {
    return 1u;
  }
  if (t->kind != LIR_T_I32 && t->kind != LIR_T_U32) {
    return 8u;
  }
  switch (src_kind & LANG_IR_SRC_KIND_MASK) {
    case LANG_TYPE_I8:
    case LANG_TYPE_U8:
      return 1u;
    case LANG_TYPE_I16:
    case LANG_TYPE_U16:
      return 2u;
    default:
      return 4u;
  }
}

static void native_mark(const LangIrModule *mod, uint8_t *mark,
                        uint32_t type) {
  if (type < mod->n_types) {
    mark[type] = 1u;
  }
}

/* Extend `mark` to every type reachable from an already marked type. */
static void native_mark_reachable(const LangIrModule *mod, uint8_t *mark) {
  int grew = 1;
  while (grew) {
    grew = 0;
    for (size_t ti = mod->n_types; ti > 0u; ti--) {
      const LangIrType *t = &mod->types[ti - 1u];
      /* 1 = marked, 2 = marked and children visited. */
      if (mark[ti - 1u] != 1u) {
        continue;
      }
      mark[ti - 1u] = 2u;
      grew = 1;
      if (t->kind == LIR_T_ARRAY) {
        if (t->elem < mod->n_types && mark[t->elem] == 0u) {
          mark[t->elem] = 1u;
        }
      } else if (t->kind == LIR_T_STRUCT && t->fields != NULL) {
        for (uint32_t f = 0; f < t->n_fields; f++) {
          uint32_t ft = t->fields[f].type;
          if (ft < mod->n_types && mark[ft] == 0u) {
            mark[ft] = 1u;
          }
        }
      } else if (t->kind == LIR_T_FN && t->fn_params != NULL) {
        for (uint32_t p = 0; p < t->n_fn_params; p++) {
          uint32_t pt = t->fn_params[p];
          if (pt < mod->n_types && mark[pt] == 0u) {
            mark[pt] = 1u;
          }
        }
        if (t->fn_ret < mod->n_types && mark[t->fn_ret] == 0u) {
          mark[t->fn_ret] = 1u;
        }
      } else if (t->kind == LIR_T_ENUM && t->variants != NULL) {
        for (uint32_t v = 0; v < t->n_variants; v++) {
          const LangIrVariant *var = &t->variants[v];
          for (uint32_t p = 0; p < var->n_payload; p++) {
            uint32_t pt = var->payload_types[p];
            if (pt < mod->n_types && mark[pt] == 0u) {
              mark[pt] = 1u;
            }
          }
        }
      }
    }
  }
}

static void native_mark_signature(const LangIrModule *mod, uint8_t *mark,
                                  const LangIrFunction *fn) {
  native_mark(mod, mark, fn->ret_type);
  for (size_t p = 0; p < fn->n_params; p++) {
    native_mark(mod, mark, fn->param_types[p]);
  }
}

static int native_is_word(uint32_t type) {
  return type == (uint32_t)LIR_T_I64 || type == (uint32_t)LIR_T_U64;
}

/* Mark types whose cells external code may read or write: everything in an
 * extern signature or in the signature of a function whose address is taken.
 * View and Box handles are plain 64-bit integers in the IR, so once any called
 * extern exchanges such an integer, every viewed or boxed type is assumed to
 * escape as well. */
static void native_mark_external(const LangIrModule *mod, uint8_t *mark) {
  int handles_escape = 0;
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    const LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern) {
      native_mark_signature(mod, mark, fn);
    }
    for (size_t i = 0; i < fn->n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if ((in->op != LIR_CALL && in->op != LIR_FN_ADDR) ||
          in->a >= mod->n_funcs) {
        continue;
      }
      const LangIrFunction *callee = &mod->funcs[in->a];
      if (in->op == LIR_FN_ADDR) {
        native_mark_signature(mod, mark, callee);
      } else if (callee->is_extern) {
        handles_escape |= native_is_word(callee->ret_type);
        for (size_t p = 0; p < callee->n_params; p++) {
          handles_escape |= native_is_word(callee->param_types[p]);
        }
      }
    }
  }
  if (handles_escape) {
    for (size_t fi = 0; fi < mod->n_funcs; fi++) {
      const LangIrFunction *fn = &mod->funcs[fi];
      for (size_t i = 0; i < fn->n_instrs; i++) {
        const LangIrInstr *in = &fn->instrs[i];
        if (in->op == LIR_VIEW_NEW || in->op == LIR_BOX_NEW) {
          native_mark(mod, mark, in->type);
        }
      }
    }
  }
  native_mark_reachable(mod, mark);
}

/* Widen slots whose address is taken inside the module. PTR_*, VIEW_* and
 * local/global storage always access 64 bits, so an aliased slot must too. */
static void native_pin_addressed(LangIrModule *mod) {
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    const LangIrFunction *fn = &mod->funcs[fi];
    for (size_t i = 0; i < fn->n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (in->type >= mod->n_types) {
        continue;
      }
      LangIrType *t = &mod->types[in->type];
      switch (in->op) {
        case LIR_LFIELD_ADDR:
          if (t->kind == LIR_T_STRUCT && t->native_fields != NULL &&
              in->a < t->n_fields) {
            t->native_fields[in->a].width = 8u;
          }
          break;
        case LIR_LARRAY_ADDR:
        case LIR_VIEW_NEW:
          if (t->kind == LIR_T_ARRAY) {
            t->native_elem_width = 8u;
          }
          break;
        case LIR_VIEW_INDEX_ADDR:
        case LIR_VIEW_INDEX_GET:
        case LIR_VIEW_INDEX_SET:
          /* Slice accesses only carry the element type. */
          for (size_t ti = 0; ti < mod->n_types; ti++) {
            if (mod->types[ti].kind == LIR_T_ARRAY &&
                mod->types[ti].elem == in->type) {
              mod->types[ti].native_elem_width = 8u;
            }
          }
          break;
        default:
          break;
      }
    }
  }
}

/* Assign struct offsets by descending slot width. Widths are powers of two,
 * so every slot is naturally aligned and no interior padding is needed. */
static void native_assign_offsets(LangIrType *t) {
  static const uint8_t k_widths[4] = {8u, 4u, 2u, 1u};
  static const uint8_t k_shifts[4] = {3u, 2u, 1u, 0u};
  uint64_t off = 0u;
  for (size_t w = 0; w < 4u; w++) {
    for (uint32_t f = 0; f < t->n_fields; f++) {
      LangIrNativeSlot *slot = &t->native_fields[f];
      if (slot->width != k_widths[w]) {
        continue;
      }
      slot->offset = off;
      slot->shift = k_shifts[w];
      slot->is_signed = slot->width < 8u &&
                                t->fields[f].type == (uint32_t)LIR_T_I32
                            ? 1u
                            : 0u;
      off += (uint64_t)slot->width;
    }
  }
  t->native_words = layout_align_up(off, 8u) / 8u;
}

/* Plan compact storage widths for inline/LLVM aggregates. Fields/array
 * elements narrower than their IR type get a compact_width/compact_elem_width
 * live byte slot. @repr(c), extern-reachable aggregates, and address-taken
 * fields/arrays stay at their natural IR width because external ABI, pointers,
 * and views access whole IR values. */
static int plan_compact_storage(LangIrModule *mod, LangIrLayoutStats *st) {
  size_t n_types = mod->n_types;
  for (size_t ti = 0; ti < n_types; ti++) {
    LangIrType *t = &mod->types[ti];
    if (t->kind == LIR_T_STRUCT && t->fields != NULL) {
      for (uint32_t f = 0; f < t->n_fields; f++) {
        t->fields[f].compact_width = 0u;
      }
    }
    if (t->kind == LIR_T_ARRAY) {
      t->compact_elem_width = 0u;
    }
  }
  uint8_t *external = (uint8_t *)calloc(n_types == 0u ? 1u : n_types, 1u);
  if (external == NULL) {
    return 1;
  }
  native_mark_external(mod, external);
  for (size_t ti = 0; ti < n_types; ti++) {
    LangIrType *t = &mod->types[ti];
    if (external[ti] != 0u) {
      continue;
    }
    if (t->kind == LIR_T_STRUCT && t->repr_c == 0u && t->fields != NULL) {
      for (uint32_t f = 0; f < t->n_fields; f++) {
        t->fields[f].compact_width = compact_field_width(mod, &t->fields[f]);
      }
    } else if (t->kind == LIR_T_ARRAY) {
      t->compact_elem_width = compact_array_elem_width(mod, t);
    }
  }
  free(external);
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    const LangIrFunction *fn = &mod->funcs[fi];
    for (size_t i = 0; i < fn->n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (in->type >= mod->n_types) {
        continue;
      }
      LangIrType *t = &mod->types[in->type];
      switch (in->op) {
        case LIR_LFIELD_ADDR:
          if (t->kind == LIR_T_STRUCT && t->fields != NULL &&
              in->a < t->n_fields) {
            t->fields[in->a].compact_width = 0u;
          }
          break;
        case LIR_LARRAY_ADDR:
        case LIR_VIEW_NEW:
          if (t->kind == LIR_T_ARRAY) {
            t->compact_elem_width = 0u;
          }
          break;
        case LIR_VIEW_INDEX_ADDR:
        case LIR_VIEW_INDEX_GET:
        case LIR_VIEW_INDEX_SET:
          for (size_t ti = 0; ti < mod->n_types; ti++) {
            if (mod->types[ti].kind == LIR_T_ARRAY &&
                mod->types[ti].elem == in->type) {
              mod->types[ti].compact_elem_width = 0u;
            }
          }
          break;
        default:
          break;
      }
    }
  }
  if (st != NULL) {
    for (size_t ti = 0; ti < n_types; ti++) {
      LangIrType *t = &mod->types[ti];
      if (t->kind == LIR_T_STRUCT && t->fields != NULL) {
        for (uint32_t f = 0; f < t->n_fields; f++) {
          if (t->fields[f].compact_width != 0u) {
            st->compact_fields_narrowed++;
          }
        }
      } else if (t->kind == LIR_T_ARRAY && t->compact_elem_width != 0u) {
        st->compact_arrays_narrowed++;
      }
    }
  }
  return 0;
}

/* Plan native heap cells. native_valid is set only after every type has been
 * planned, so a failure leaves all types on the 8-byte-slot layout. */
static int plan_native_cells(LangIrModule *mod, LangIrLayoutStats *st) {
  size_t n_types = mod->n_types;
  for (size_t ti = 0; ti < n_types; ti++) {
    LangIrType *t = &mod->types[ti];
    t->native_valid = 0u;
    t->native_elem_width = 0u;
    t->native_words = 0u;
    free(t->native_fields);
    t->native_fields = NULL;
  }
  uint8_t *external = (uint8_t *)calloc(n_types == 0u ? 1u : n_types, 1u);
  if (external == NULL) {
    return 1;
  }
  native_mark_external(mod, external);
  for (size_t ti = 0; ti < n_types; ti++) {
    LangIrType *t = &mod->types[ti];
    if (t->kind == LIR_T_ARRAY) {
      t->native_elem_width =
          external[ti] != 0u
              ? (uint8_t)8u
              : native_width(mod, t->elem, t->elem_src_kind);
    } else if (t->kind == LIR_T_STRUCT && t->n_fields > 0u) {
      t->native_fields = (LangIrNativeSlot *)calloc((size_t)t->n_fields,
                                                    sizeof(LangIrNativeSlot));
      if (t->native_fields == NULL) {
        free(external);
        return 1;
      }
      for (uint32_t f = 0; f < t->n_fields; f++) {
        t->native_fields[f].width =
            external[ti] != 0u
                ? (uint8_t)8u
                : native_width(mod, t->fields[f].type,
                               t->fields[f].src_kind);
      }
    }
  }
  free(external);
  native_pin_addressed(mod);
  for (size_t ti = 0; ti < n_types; ti++) {
    LangIrType *t = &mod->types[ti];
    if (t->kind == LIR_T_STRUCT) {
      if (t->n_fields > 0u) {
        native_assign_offsets(t);
      }
      t->native_valid = 1u;
      if (st != NULL) {
        st->native_struct_bytes += (size_t)(8u * t->native_words);
        for (uint32_t f = 0; f < t->n_fields; f++) {
          uint8_t w = t->native_fields[f].width;
          if (w != 8u) {
            st->native_fields_narrowed++;
            if (w == 1u) {
              st->native_fields_byte++;
            } else if (w == 2u) {
              st->native_fields_half++;
            } else if (w == 4u) {
              st->native_fields_word++;
            }
          } else if (native_width(mod, t->fields[f].type,
                                  t->fields[f].src_kind) != 8u) {
            st->native_slots_pinned++;
          }
        }
      }
    } else if (t->kind == LIR_T_ARRAY) {
      t->native_valid = 1u;
      if (st != NULL) {
        if (t->native_elem_width != 8u) {
          st->native_arrays_narrowed++;
        } else if (native_width(mod, t->elem, t->elem_src_kind) != 8u) {
          st->native_slots_pinned++;
        }
      }
    }
  }
  return 0;
}

static int scalar_field_kind(const LangIrModule *mod, uint32_t type) {
  if (type == LIR_T_BOOL || type == LIR_T_I32 || type == LIR_T_U32 ||
      type == LIR_T_I64 || type == LIR_T_U64 || type == LIR_T_F64) {
    return 1;
  }
  if (type < mod->n_types && mod->types[type].kind == LIR_T_ENUM &&
      mod->types[type].enum_packing != LANG_IR_ENUM_PACK_NONE) {
    return 1;
  }
  return 0;
}

int lang_ir_layout_field_span(const LangIrModule *mod, uint32_t struct_type,
                                uint32_t field, uint64_t *out_offset,
                                uint64_t *out_size, uint64_t *out_align) {
  if (mod == NULL || struct_type >= mod->n_types) {
    return -1;
  }
  const LangIrType *st = &mod->types[struct_type];
  if (st->kind != LIR_T_STRUCT || !st->layout_valid || st->field_offsets == NULL ||
      field >= st->n_fields) {
    return -1;
  }
  uint64_t fs = 8u, fa = 8u;
  if (st->fields[field].compact_width != 0u) {
    fs = (uint64_t)st->fields[field].compact_width;
    fa = fs;
  } else {
    (void)measure_rec(mod, st->fields[field].type, 0u, &fs, &fa);
  }
  if (out_offset != NULL) {
    *out_offset = st->field_offsets[field];
  }
  if (out_size != NULL) {
    *out_size = fs;
  }
  if (out_align != NULL) {
    *out_align = fa;
  }
  return 0;
}

int lang_ir_layout_soa_candidate(const LangIrModule *mod, uint32_t array_type) {
  if (mod == NULL || array_type >= mod->n_types) {
    return 0;
  }
  const LangIrType *at = &mod->types[array_type];
  if (at->kind != LIR_T_ARRAY || at->len <= 0) {
    return 0;
  }
  uint32_t elem = at->elem;
  if (elem >= mod->n_types || mod->types[elem].kind != LIR_T_STRUCT) {
    return 0;
  }
  const LangIrType *st = &mod->types[elem];
  if (st->n_fields == 0u || st->fields == NULL) {
    return 0;
  }
  for (uint32_t f = 0; f < st->n_fields; f++) {
    if (!scalar_field_kind(mod, st->fields[f].type)) {
      return 0;
    }
  }
  return 1;
}

static void analyze_soa(const LangIrModule *mod, LangIrLayoutStats *st) {
  if (mod == NULL || st == NULL) {
    return;
  }
  for (size_t ti = LANG_IR_PRIM_COUNT; ti < mod->n_types; ti++) {
    if (lang_ir_layout_soa_candidate(mod, (uint32_t)ti)) {
      st->soa_candidate_arrays++;
    }
  }
  for (size_t fi = 0; fi < mod->n_funcs; fi++) {
    const LangIrFunction *fn = &mod->funcs[fi];
    if (fn->is_extern || fn->n_instrs == 0u || fn->n_labels == 0u) {
      continue;
    }
    size_t *label_pos =
        (size_t *)malloc((size_t)fn->n_labels * sizeof(size_t));
    if (label_pos == NULL) {
      continue;
    }
    for (uint32_t l = 0; l < fn->n_labels; l++) {
      label_pos[l] = SIZE_MAX;
    }
    for (size_t i = 0; i < fn->n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (in->op == LIR_LABEL && in->a < fn->n_labels &&
          label_pos[in->a] == SIZE_MAX) {
        label_pos[in->a] = i;
      }
    }
    for (size_t i = 0; i < fn->n_instrs; i++) {
      const LangIrInstr *in = &fn->instrs[i];
      if (in->op != LIR_ARRAY_GET && in->op != LIR_ARRAY_SET) {
        continue;
      }
      if (!lang_ir_layout_soa_candidate(mod, in->type)) {
        continue;
      }
      int in_loop = 0;
      for (size_t j = i; j < fn->n_instrs && !in_loop; j++) {
        const LangIrInstr *br = &fn->instrs[j];
        if (br->op != LIR_JMP && br->op != LIR_JZ && br->op != LIR_JNZ) {
          continue;
        }
        if (br->a < fn->n_labels && label_pos[br->a] != SIZE_MAX &&
            label_pos[br->a] <= i && i <= j) {
          in_loop = 1;
        }
      }
      if (in_loop) {
        st->soa_loop_sites++;
      }
    }
    free(label_pos);
  }
}

int lang_ir_layout_module(LangIrModule *mod, LangIrLayoutMode mode,
                          LangIrIssueList *issues, LangIrLayoutStats *stats) {
  lang_ir_layout_stats_init(stats);
  if (mod == NULL) {
    return 1;
  }
  if (issues == NULL) {
    return 1;
  }
  if (mode == LANG_IR_LAYOUT_DECL) {
    return 0;
  }
  if (mode != LANG_IR_LAYOUT_COMPACT) {
    (void)lang_ir_issue_add(issues, "E0000", "?", SIZE_MAX,
                            "unknown layout mode");
    return 1;
  }

  size_t n_types = mod->n_types;
  LayoutTypeMap *maps =
      (LayoutTypeMap *)calloc(n_types == 0u ? 1u : n_types,
                              sizeof(LayoutTypeMap));
  if (maps == NULL) {
    (void)lang_ir_issue_add(issues, "E0000", "?", SIZE_MAX,
                            "out of memory planning layouts");
    return 1;
  }

  /* Plan enum scalar packing first: struct layout measurement below sees the
   * packed 8-byte scalar model. Original flags are restored if planning or
   * rewriting fails so a failed pass leaves the IR untouched. */
  uint8_t *enum_old = (uint8_t *)calloc(n_types == 0u ? 1u : n_types, 1u);
  uint8_t *enum_bits_old =
      (uint8_t *)calloc(n_types == 0u ? 1u : n_types, 1u);
  if (enum_old == NULL || enum_bits_old == NULL) {
    free(enum_old);
    free(enum_bits_old);
    free(maps);
    (void)lang_ir_issue_add(issues, "E0000", "?", SIZE_MAX,
                            "out of memory planning enum layouts");
    return 1;
  }
  int failed = 0;
  for (size_t ti = LANG_IR_PRIM_COUNT; ti < n_types && !failed; ti++) {
    LangIrType *t = &mod->types[ti];
    if (t->kind != LIR_T_ENUM) {
      continue;
    }
    enum_old[ti] = t->enum_packing;
    enum_bits_old[ti] = t->enum_payload_bits;
    if (stats != NULL) {
      stats->enum_types_total++;
    }
    if (t->repr_c != 0u ||
        t->enum_packing != LANG_IR_ENUM_PACK_NONE) {
      continue;
    }
    int malformed = 0;
    uint8_t pbits = 0u;
    uint8_t pack = plan_enum_packing(t, &malformed, &pbits);
    if (malformed) {
      (void)lang_ir_issue_add(issues, "E0000", "?", SIZE_MAX,
                              "enum type has malformed variant table");
      failed = 1;
      break;
    }
    uint32_t niche_nullary = 0u;
    uint32_t niche_payload = 0u;
    if (pack == LANG_IR_ENUM_PACK_NONE &&
        plan_enum_niche64(t, &niche_nullary, &niche_payload)) {
      pack = LANG_IR_ENUM_PACK_NICHE64;
      pbits = 64u;
    }
    if (pack == LANG_IR_ENUM_PACK_NONE) {
      continue;
    }
    t->enum_packing = pack;
    t->enum_payload_bits = pbits;
    if (pack == LANG_IR_ENUM_PACK_NICHE64) {
      t->niche_nullary_variant = niche_nullary;
      t->niche_payload_variant = niche_payload;
    }
    if (stats != NULL) {
      stats->enum_types_packed++;
      if (pack == LANG_IR_ENUM_PACK_BOOL) {
        stats->enum_bool_niche_packed++;
      } else if (pack == LANG_IR_ENUM_PACK_WORD32) {
        stats->enum_word32_packed++;
      } else if (pack == LANG_IR_ENUM_PACK_FIELDS) {
        stats->enum_fields_packed++;
      } else if (pack == LANG_IR_ENUM_PACK_NICHE64) {
        stats->enum_niche64_packed++;
      }
      if (pack == LANG_IR_ENUM_PACK_FIELDS && pbits > 32u) {
        stats->enum_wide_payload_packed++;
      }
      if (lang_ir_enum_storage_width(mod, (uint32_t)ti) < 8u) {
        stats->enum_narrow_storage++;
      }
    }
  }

  /* Compute narrow field/array storage before struct ordering so the
   * deterministic order uses compact byte widths where available. */
  if (!failed && plan_compact_storage(mod, stats) != 0) {
    (void)lang_ir_issue_add(issues, "E0000", "?", SIZE_MAX,
                            "out of memory planning compact field widths");
    failed = 1;
  }

  /* Build all plans before mutating types so type measurements see the
   * original declaration layouts and are mutually independent. */
  for (size_t ti = LANG_IR_PRIM_COUNT; ti < n_types && !failed; ti++) {
    LangIrType *t = &mod->types[ti];
    if (t->kind != LIR_T_STRUCT) {
      continue;
    }
    if (stats != NULL) {
      stats->struct_types_total++;
    }
    uint32_t n = t->n_fields;
    if (t->repr_c != 0u || n <= 1u) {
      continue;
    }
    if (t->fields == NULL) {
      (void)lang_ir_issue_add(issues, "E0000", "?", SIZE_MAX,
                              "struct type has field count without fields");
      failed = 1;
      break;
    }
    if (type_map_alloc(&maps[ti], n) != 0) {
      (void)lang_ir_issue_add(issues, "E0000", "?", SIZE_MAX,
                              "out of memory planning struct layout");
      failed = 1;
      break;
    }
    LayoutFieldKey *keys =
        (LayoutFieldKey *)malloc((size_t)n * sizeof(LayoutFieldKey));
    if (keys == NULL) {
      (void)lang_ir_issue_add(issues, "E0000", "?", SIZE_MAX,
                              "out of memory planning struct layout");
      failed = 1;
      break;
    }
    for (uint32_t f = 0; f < n; f++) {
      uint64_t fs = 0u;
      uint64_t fa = 1u;
      if (t->fields[f].compact_width != 0u) {
        fs = (uint64_t)t->fields[f].compact_width;
        fa = fs;
      } else {
        (void)lang_ir_layout_type_measure(mod, t->fields[f].type, &fs, &fa);
      }
      keys[f].align = fa;
      keys[f].size = fs;
      keys[f].old_index = f;
      keys[f].new_index = f;
    }
    qsort(keys, n, sizeof(LayoutFieldKey), cmp_field_key);
    int changed = 0;
    for (uint32_t k = 0; k < n; k++) {
      uint32_t old = keys[k].old_index;
      maps[ti].perm[k] = old;
      maps[ti].map[old] = k;
      if (old != k) {
        changed = 1;
      }
    }
    maps[ti].changed = changed;
    free(keys);
    if (!changed) {
      continue;
    }
    LangIrField *reordered =
        (LangIrField *)malloc((size_t)n * sizeof(LangIrField));
    if (reordered == NULL) {
      (void)lang_ir_issue_add(issues, "E0000", "?", SIZE_MAX,
                              "out of memory reordering struct fields");
      failed = 1;
      break;
    }
    for (uint32_t k = 0; k < n; k++) {
      reordered[k] = t->fields[maps[ti].perm[k]];
    }
    memcpy(t->fields, reordered, (size_t)n * sizeof(LangIrField));
    free(reordered);
    if (stats != NULL) {
      stats->struct_types_reordered++;
      for (uint32_t k = 0; k < n; k++) {
        if (maps[ti].perm[k] != k) {
          stats->fields_reordered++;
        }
      }
    }
  }
  if (!failed) {
    for (size_t fi = 0; fi < mod->n_funcs && !failed; fi++) {
      if (rewrite_function(&mod->funcs[fi], mod, maps, stats, issues) != 0) {
        failed = 1;
      }
    }
  }
  if (!failed) {
    if (plan_type_metadata(mod, stats) != 0 ||
        plan_native_cells(mod, stats) != 0) {
      (void)lang_ir_issue_add(issues, "E0000", "?", SIZE_MAX,
                              "out of memory planning layout metadata");
      failed = 1;
    } else {
      analyze_soa(mod, stats);
    }
  }

  for (size_t ti = 0; ti < n_types; ti++) {
    free(maps[ti].map);
    free(maps[ti].perm);
  }
  free(maps);
  if (failed) {
    for (size_t ti = LANG_IR_PRIM_COUNT; ti < n_types; ti++) {
      if (mod->types[ti].kind == LIR_T_ENUM) {
        mod->types[ti].enum_packing = enum_old[ti];
        mod->types[ti].enum_payload_bits = enum_bits_old[ti];
        if (enum_old[ti] != LANG_IR_ENUM_PACK_NICHE64) {
          mod->types[ti].niche_nullary_variant = 0u;
          mod->types[ti].niche_payload_variant = 0u;
        }
      }
      if (mod->types[ti].kind == LIR_T_ARRAY) {
        mod->types[ti].compact_elem_width = 0u;
      }
      if (mod->types[ti].fields != NULL) {
        for (uint32_t f = 0; f < mod->types[ti].n_fields; f++) {
          mod->types[ti].fields[f].compact_width = 0u;
        }
      }
    }
    free(enum_old);
    free(enum_bits_old);
    lang_ir_layout_stats_init(stats);
    return 1;
  }
  free(enum_old);
  free(enum_bits_old);
  return 0;
}
