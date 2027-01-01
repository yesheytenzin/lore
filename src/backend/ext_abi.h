/* C ABI classification for extern "C" fixed-size aggregate parameters and
 * returns on the raw native backends (direct/fast x86-64 and AArch64).
 *
 * Matches the LLVM emitter's model: a fixed array/struct is treated as a
 * C struct wrapper containing only bool/i32/u32/i64/u64 leaves. Aggregates
 * up to 16 bytes use one GPR/eightbyte for size <= 8 and two GPR/eightbytes
 * for size 9..16 (SysV AMD64 and AAPCS64). Larger or non-integer aggregates
 * are reported unsupported by the raw backends rather than mis-marshalled. */
#ifndef LANG_BACKEND_EXT_ABI_H
#define LANG_BACKEND_EXT_ABI_H

#include "../ir/ir.h"

#include <stdint.h>
#include <string.h>

#define EXT_ABI_MAX_DEPTH 16u
#define EXT_ABI_MAX_LEAVES 32u
#define EXT_ABI_MAX_NODES 32u

typedef struct ExtAbiLeaf {
  uint64_t c_off;
  uint32_t ir_type;
  uint8_t width;     /* natural C size: 1, 4 or 8 */
  uint8_t sign_ext;  /* i32 needs sign extension when loading from C */
  uint8_t depth;     /* number of aggregate pointer dereferences */
  int16_t node;      /* owning aggregate node index */
  int64_t slot_off[EXT_ABI_MAX_DEPTH + 1u];
} ExtAbiLeaf;

typedef struct ExtAbiNode {
  uint8_t depth;
  int16_t parent;    /* index into nodes, -1 for root */
  int64_t parent_slot_off; /* offset in parent cell holding this pointer */
  uint64_t bytes;    /* bytes to allocate for this internal cell (>= 8) */
  int64_t path_off[EXT_ABI_MAX_DEPTH]; /* offsets along path from root */
} ExtAbiNode;

typedef struct ExtAbiInfo {
  int is_agg;       /* top-level type is array/struct */
  int supported;    /* raw backends can marshal this aggregate */
  int kind;         /* 1: one GPR/eightbyte, 2: two GPRs/eightbytes */
  uint64_t size;
  uint64_t align;
  uint32_t leaf_count;
  uint32_t node_count;
  ExtAbiLeaf leaves[EXT_ABI_MAX_LEAVES];
  ExtAbiNode nodes[EXT_ABI_MAX_NODES];
} ExtAbiInfo;

static inline uint64_t lang_ext_abi_align_up(uint64_t v, uint64_t a) {
  if (a <= 1u) {
    return v;
  }
  uint64_t r = v % a;
  return r == 0u ? v : v + (a - r);
}

static inline int lang_ext_abi_measure(const LangIrModule *m, uint32_t t,
                                       unsigned depth, uint64_t *out_size,
                                       uint64_t *out_align) {
  if (m == NULL || t >= m->n_types || depth > 32u) {
    return -1;
  }
  const LangIrType *it = &m->types[t];
  switch (it->kind) {
    case LIR_T_VOID:
      *out_size = 0u; *out_align = 1u; return 0;
    case LIR_T_BOOL:
      *out_size = 1u; *out_align = 1u; return 0;
    case LIR_T_I32:
    case LIR_T_U32:
      *out_size = 4u; *out_align = 4u; return 0;
    case LIR_T_I64:
    case LIR_T_U64:
      *out_size = 8u; *out_align = 8u; return 0;
    case LIR_T_ARRAY: {
      uint64_t es = 0u, ea = 1u;
      if (lang_ext_abi_measure(m, it->elem, depth + 1u, &es, &ea) != 0) {
        return -1;
      }
      uint64_t stride = lang_ext_abi_align_up(es, ea);
      uint64_t len = it->len > 0 ? (uint64_t)it->len : 0u;
      *out_size = len * stride;
      *out_align = ea;
      return 0;
    }
    case LIR_T_STRUCT: {
      uint64_t size = 0u, align = 1u;
      for (uint32_t f = 0u; f < it->n_fields; f++) {
        uint64_t fs = 0u, fa = 1u;
        if (lang_ext_abi_measure(m, it->fields[f].type, depth + 1u, &fs,
                                 &fa) != 0) {
          return -1;
        }
        if (fa > align) {
          align = fa;
        }
        size = lang_ext_abi_align_up(size, fa);
        size += fs;
      }
      *out_size = lang_ext_abi_align_up(size, align);
      if (*out_size == 0u) {
        *out_size = 1u;
      }
      *out_align = align;
      return 0;
    }
    default:
      return -1;
  }
}

static inline int lang_ext_abi_int_leaves(const LangIrModule *m, uint32_t t,
                                          unsigned depth) {
  if (m == NULL || t >= m->n_types || depth > 32u) {
    return 0;
  }
  const LangIrType *it = &m->types[t];
  switch (it->kind) {
    case LIR_T_BOOL:
    case LIR_T_I32:
    case LIR_T_U32:
    case LIR_T_I64:
    case LIR_T_U64:
      return 1;
    case LIR_T_ARRAY:
      return lang_ext_abi_int_leaves(m, it->elem, depth + 1u);
    case LIR_T_STRUCT:
      if (it->n_fields == 0u) {
        return 0;
      }
      for (uint32_t f = 0u; f < it->n_fields; f++) {
        if (!lang_ext_abi_int_leaves(m, it->fields[f].type, depth + 1u)) {
          return 0;
        }
      }
      return 1;
    default:
      return 0;
  }
}

static inline int lang_ext_abi_is_agg(const LangIrModule *m, uint32_t t) {
  if (m == NULL || t >= m->n_types) {
    return 0;
  }
  return m->types[t].kind == LIR_T_ARRAY || m->types[t].kind == LIR_T_STRUCT;
}

static inline void lang_ext_abi_leaf_meta(const LangIrModule *m, uint32_t t,
                                          uint8_t *width, uint8_t *sign_ext) {
  *width = 8u;
  *sign_ext = 0u;
  if (m == NULL || t >= m->n_types) {
    return;
  }
  switch (m->types[t].kind) {
    case LIR_T_BOOL:
      *width = 1u;
      break;
    case LIR_T_I32:
      *width = 4u;
      *sign_ext = 1u;
      break;
    case LIR_T_U32:
      *width = 4u;
      break;
    default:
      *width = 8u;
      break;
  }
}

typedef struct ExtAbiCollectCtx {
  const LangIrModule *m;
  ExtAbiInfo *out;
  int failed;
  int64_t path[EXT_ABI_MAX_DEPTH + 1u];
} ExtAbiCollectCtx;

static inline void lang_ext_abi_collect(ExtAbiCollectCtx *c, uint32_t type,
                                        uint64_t c_base, unsigned depth,
                                        int16_t parent, int64_t parent_slot) {
  if (c->failed) {
    return;
  }
  if (c->out->node_count >= EXT_ABI_MAX_NODES ||
      depth > EXT_ABI_MAX_DEPTH) {
    c->failed = 1;
    return;
  }
  const LangIrType *t = &c->m->types[type];
  ExtAbiNode *node = &c->out->nodes[c->out->node_count];
  memset(node, 0, sizeof(*node));
  int16_t node_idx = (int16_t)c->out->node_count;
  node->depth = (uint8_t)depth;
  node->parent = parent;
  node->parent_slot_off = parent_slot;
  for (unsigned i = 0u; i < depth; i++) {
    node->path_off[i] = c->path[i];
  }
  if (t->kind == LIR_T_ARRAY) {
    uint64_t words = lang_ir_native_array_words(c->m, type,
                                                t->len > 0 ? (uint64_t)t->len : 0u);
    node->bytes = 8u * (words == 0u ? 1u : words);
  } else {
    uint64_t words = lang_ir_native_struct_words(c->m, type);
    node->bytes = 8u * (words == 0u ? 1u : words);
  }
  c->out->node_count++;

  if (t->kind == LIR_T_ARRAY) {
    uint64_t es = 0u, ea = 1u;
    if (lang_ext_abi_measure(c->m, t->elem, 0u, &es, &ea) != 0) {
      c->failed = 1;
      return;
    }
    uint64_t stride = lang_ext_abi_align_up(es, ea);
    uint64_t elem_w = (uint64_t)lang_ir_native_elem(c->m, type).width;
    if (elem_w == 0u) {
      elem_w = 8u;
    }
    uint64_t len = t->len > 0 ? (uint64_t)t->len : 0u;
    for (uint64_t j = 0u; j < len; j++) {
      int64_t slot = (int64_t)(j * elem_w);
      uint64_t c_off = c_base + j * stride;
      c->path[depth] = slot;
      if (lang_ext_abi_is_agg(c->m, t->elem)) {
        lang_ext_abi_collect(c, t->elem, c_off, depth + 1u, node_idx, slot);
      } else {
        if (c->out->leaf_count >= EXT_ABI_MAX_LEAVES) {
          c->failed = 1;
          return;
        }
        ExtAbiLeaf *lf = &c->out->leaves[c->out->leaf_count++];
        memset(lf, 0, sizeof(*lf));
        lf->c_off = c_off;
        lf->ir_type = t->elem;
        lang_ext_abi_leaf_meta(c->m, t->elem, &lf->width, &lf->sign_ext);
        lf->depth = (uint8_t)depth;
        lf->node = node_idx;
        for (unsigned i = 0u; i <= depth; i++) {
          lf->slot_off[i] = c->path[i];
        }
      }
    }
    return;
  }

  uint64_t off = 0u;
  for (uint32_t f = 0u; f < t->n_fields; f++) {
    uint32_t ft = t->fields[f].type;
    uint64_t fs = 0u, fa = 1u;
    if (lang_ext_abi_measure(c->m, ft, 0u, &fs, &fa) != 0) {
      c->failed = 1;
      return;
    }
    off = lang_ext_abi_align_up(off, fa);
    LangIrNativeSlot slot = lang_ir_native_field(c->m, type, f);
    c->path[depth] = (int64_t)slot.offset;
    if (lang_ext_abi_is_agg(c->m, ft)) {
      lang_ext_abi_collect(c, ft, c_base + off, depth + 1u, node_idx,
                           (int64_t)slot.offset);
    } else {
      if (c->out->leaf_count >= EXT_ABI_MAX_LEAVES) {
        c->failed = 1;
        return;
      }
      ExtAbiLeaf *lf = &c->out->leaves[c->out->leaf_count++];
      memset(lf, 0, sizeof(*lf));
      lf->c_off = c_base + off;
      lf->ir_type = ft;
      lang_ext_abi_leaf_meta(c->m, ft, &lf->width, &lf->sign_ext);
      lf->depth = (uint8_t)depth;
      lf->node = node_idx;
      for (unsigned i = 0u; i <= depth; i++) {
        lf->slot_off[i] = c->path[i];
      }
    }
    off += fs;
  }
}

/* Classify `t` for an extern "C" signature. Returns 1 when the type is an
 * aggregate the raw backend can marshal, 0 otherwise. Sets info->is_agg and
 * info->supported for aggregate types even when unsupported. */
static inline int lang_ext_abi_classify(const LangIrModule *m, uint32_t t,
                                        ExtAbiInfo *info) {
  memset(info, 0, sizeof(*info));
  if (!lang_ext_abi_is_agg(m, t)) {
    return 0;
  }
  info->is_agg = 1;
  if (!lang_ext_abi_int_leaves(m, t, 0u)) {
    return 0;
  }
  uint64_t sz = 0u, al = 1u;
  if (lang_ext_abi_measure(m, t, 0u, &sz, &al) != 0) {
    return 0;
  }
  info->size = sz;
  info->align = al;
  if (sz == 0u || sz > 16u) {
    return 0;
  }
  info->kind = sz <= 8u ? 1 : 2;
  ExtAbiCollectCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.m = m;
  ctx.out = info;
  lang_ext_abi_collect(&ctx, t, 0u, 0u, -1, 0);
  if (ctx.failed) {
    info->leaf_count = 0u;
    info->node_count = 0u;
    info->kind = 0;
    return 0;
  }
  info->supported = 1;
  return 1;
}

#endif
