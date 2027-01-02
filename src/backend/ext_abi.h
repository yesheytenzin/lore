/* C ABI classification for extern "C" fixed-size aggregate parameters and
 * returns across the native and LLVM backends (SysV AMD64 and AAPCS64).
 *
 * A fixed-size array T[N] is treated as a C struct wrapper `struct { T v[N]; }`,
 * structs use natural C layout, and `str` is the two-word C fat-pointer struct
 * `struct { const uint8_t *data; uint64_t len; }`.
 *
 * Supported leaf types: bool, i32, u32, i64, u64, f64, and str (including
 * arbitrarily nested arrays/structs up to EXT_ABI_MAX_DEPTH).
 *
 * Classification:
 *   - SysV AMD64 (x86-64):
 *       * size <= 16: 1 or 2 eightbytes, each classified INTEGER or SSE (f64)
 *         using SysV eightbyte merge rules; passed/returned in GPRs + XMMs,
 *         spilling the entire aggregate to the stack if registers are insufficient.
 *       * size > 16: MEMORY (passed on the stack / byval, returned via hidden
 *         sret pointer in RDI).
 *   - AAPCS64 (AArch64):
 *       * HFA of 1..4 f64 leaves (no padding): passed in d0..d7 / returned in
 *         d0..d[N-1] (even when size is 24 or 32 bytes).
 *       * non-HFA size <= 16: 1 or 2 GPRs (x0..x7 / x0..x1).
 *       * non-HFA size > 16: caller-allocated copy passed by pointer in a GPR
 *         (or stack if x0..x7 exhausted), returned via indirect pointer in X8.
 */
#ifndef LANG_BACKEND_EXT_ABI_H
#define LANG_BACKEND_EXT_ABI_H

#include "../ir/ir.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define EXT_ABI_MAX_DEPTH 64u

typedef enum ExtAbiEbClass {
  EXT_EB_NONE = 0,
  EXT_EB_SSE = 1,
  EXT_EB_INT = 2
} ExtAbiEbClass;

typedef enum ExtAbiX64Kind {
  EXT_X64_NONE = 0,
  EXT_X64_REG = 1,
  EXT_X64_MEM = 2
} ExtAbiX64Kind;

typedef enum ExtAbiArmKind {
  EXT_ARM_NONE = 0,
  EXT_ARM_REG = 1,
  EXT_ARM_HFA = 2,
  EXT_ARM_INDIRECT = 3
} ExtAbiArmKind;

typedef struct ExtAbiLeaf {
  uint64_t c_off;
  uint32_t ir_type;
  uint8_t width;     /* natural C size: 1, 4 or 8 */
  uint8_t sign_ext;  /* i32 needs sign extension when loading from C */
  uint8_t is_fp;     /* 1 for f64, 0 for integer/bool/str-word */
  uint8_t depth;     /* number of aggregate pointer dereferences */
  int32_t node;      /* owning aggregate node index */
  uint32_t guard_start;
  uint32_t guard_count;
  int64_t slot_off[EXT_ABI_MAX_DEPTH + 1u];
} ExtAbiLeaf;

typedef struct ExtAbiNode {
  uint8_t depth;
  int32_t parent;          /* index into nodes, -1 for root */
  int64_t parent_slot_off; /* offset in parent cell holding this pointer */
  uint64_t bytes;          /* bytes to allocate for this internal cell (>= 8) */
} ExtAbiNode;

typedef struct ExtAbiGuard {
  uint32_t enum_node; /* unpacked enum node whose tag guards this field */
  uint32_t variant;
  uint64_t c_tag_off;
} ExtAbiGuard;

typedef struct ExtAbiInfo {
  int is_agg;         /* top-level type is a marshalled aggregate */
  int supported;      /* backends can marshal this aggregate */
  int x64_kind;       /* ExtAbiX64Kind */
  int arm_kind;       /* ExtAbiArmKind */
  uint8_t eb_count;   /* SysV eightbytes for EXT_X64_REG: 1 or 2 */
  uint8_t eb[2];      /* ExtAbiEbClass for eightbyte 0 and 1 */
  uint8_t arm_gprs;   /* GPR count for EXT_ARM_REG: 1 or 2 */
  uint8_t hfa_count;  /* f64 count for EXT_ARM_HFA: 1..4 */
  uint64_t size;      /* natural C byte size */
  uint64_t align;     /* natural C alignment (1, 4, or 8) */
  uint64_t stack_size;/* align_up(size, 8) */
  uint32_t leaf_count;
  uint32_t node_count;
  uint32_t leaf_cap;
  uint32_t node_cap;
  uint32_t guard_count;
  uint32_t guard_cap;
  ExtAbiLeaf *leaves;
  ExtAbiNode *nodes;
  ExtAbiGuard *guards;
} ExtAbiInfo;

static inline void lang_ext_abi_info_free(ExtAbiInfo *info) {
  if (info == NULL) {
    return;
  }
  free(info->leaves);
  free(info->nodes);
  free(info->guards);
  info->leaves = NULL;
  info->nodes = NULL;
  info->guards = NULL;
  info->leaf_count = 0u;
  info->node_count = 0u;
  info->guard_count = 0u;
  info->leaf_cap = 0u;
  info->node_cap = 0u;
  info->guard_cap = 0u;
}

static inline int lang_ext_abi_allocation_size(uint32_t count,
                                               size_t item_size,
                                               size_t *out) {
  if (item_size != 0u && (size_t)count > SIZE_MAX / item_size) {
    return -1;
  }
  *out = (size_t)count * item_size;
  return 0;
}

static inline int lang_ext_abi_reserve_leaves(ExtAbiInfo *out, uint32_t need) {
  if (need <= out->leaf_cap) {
    return 0;
  }
  uint32_t cap = out->leaf_cap == 0u ? 16u : out->leaf_cap;
  while (cap < need) {
    if (cap > UINT32_MAX / 2u) {
      return -1;
    }
    cap *= 2u;
  }
  size_t bytes = 0u;
  if (lang_ext_abi_allocation_size(cap, sizeof(ExtAbiLeaf), &bytes) != 0) {
    return -1;
  }
  ExtAbiLeaf *p =
      (ExtAbiLeaf *)realloc(out->leaves, bytes);
  if (p == NULL) {
    return -1;
  }
  out->leaves = p;
  out->leaf_cap = cap;
  return 0;
}

static inline int lang_ext_abi_reserve_nodes(ExtAbiInfo *out, uint32_t need) {
  if (need <= out->node_cap) {
    return 0;
  }
  uint32_t cap = out->node_cap == 0u ? 8u : out->node_cap;
  while (cap < need) {
    if (cap > UINT32_MAX / 2u) {
      return -1;
    }
    cap *= 2u;
  }
  size_t bytes = 0u;
  if (lang_ext_abi_allocation_size(cap, sizeof(ExtAbiNode), &bytes) != 0) {
    return -1;
  }
  ExtAbiNode *p =
      (ExtAbiNode *)realloc(out->nodes, bytes);
  if (p == NULL) {
    return -1;
  }
  out->nodes = p;
  out->node_cap = cap;
  return 0;
}

static inline int lang_ext_abi_reserve_guards(ExtAbiInfo *out,
                                               uint32_t need) {
  if (need <= out->guard_cap) {
    return 0;
  }
  uint32_t cap = out->guard_cap == 0u ? 8u : out->guard_cap;
  while (cap < need) {
    if (cap > UINT32_MAX / 2u) {
      return -1;
    }
    cap *= 2u;
  }
  size_t bytes = 0u;
  if (lang_ext_abi_allocation_size(cap, sizeof(ExtAbiGuard), &bytes) != 0) {
    return -1;
  }
  ExtAbiGuard *p = (ExtAbiGuard *)realloc(out->guards, bytes);
  if (p == NULL) {
    return -1;
  }
  out->guards = p;
  out->guard_cap = cap;
  return 0;
}

static inline uint64_t lang_ext_abi_align_up(uint64_t v, uint64_t a) {
  if (a <= 1u) {
    return v;
  }
  uint64_t r = v % a;
  if (r == 0u) {
    return v;
  }
  uint64_t add = a - r;
  return v > UINT64_MAX - add ? UINT64_MAX : v + add;
}

static inline int lang_ext_abi_add_u64(uint64_t a, uint64_t b,
                                       uint64_t *out) {
  if (a > UINT64_MAX - b) {
    return -1;
  }
  *out = a + b;
  return 0;
}

static inline int lang_ext_abi_mul_u64(uint64_t a, uint64_t b,
                                       uint64_t *out) {
  if (b != 0u && a > UINT64_MAX / b) {
    return -1;
  }
  *out = a * b;
  return 0;
}

static inline int lang_ext_abi_align_u64(uint64_t value, uint64_t alignment,
                                         uint64_t *out) {
  if (alignment <= 1u) {
    *out = value;
    return 0;
  }
  uint64_t remainder = value % alignment;
  if (remainder == 0u) {
    *out = value;
    return 0;
  }
  return lang_ext_abi_add_u64(value, alignment - remainder, out);
}

static inline int lang_ext_abi_word_bytes(uint64_t words, uint64_t *out) {
  if (lang_ext_abi_mul_u64(words, 8u, out) != 0 ||
      *out > (uint64_t)INT64_MAX) {
    return -1;
  }
  return 0;
}

static inline int lang_ext_abi_measure(const LangIrModule *m, uint32_t t,
                                       unsigned depth, uint64_t *out_size,
                                       uint64_t *out_align) {
  if (m == NULL || t >= m->n_types || depth > EXT_ABI_MAX_DEPTH) {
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
    case LIR_T_F64:
      *out_size = 8u; *out_align = 8u; return 0;
    case LIR_T_STR:
      *out_size = 16u; *out_align = 8u; return 0;
    case LIR_T_ARRAY: {
      uint64_t es = 0u, ea = 1u;
      if (lang_ext_abi_measure(m, it->elem, depth + 1u, &es, &ea) != 0) {
        return -1;
      }
      uint64_t stride = 0u;
      if (lang_ext_abi_align_u64(es, ea, &stride) != 0) {
        return -1;
      }
      uint64_t len = it->len > 0 ? (uint64_t)it->len : 0u;
      if (lang_ext_abi_mul_u64(len, stride, out_size) != 0) {
        return -1;
      }
      *out_align = ea;
      return 0;
    }
    case LIR_T_STRUCT: {
      uint64_t size = 0u, align = 1u;
      if (it->n_fields > 0u && it->fields == NULL) {
        return -1;
      }
      for (uint32_t f = 0u; f < it->n_fields; f++) {
        uint64_t fs = 0u, fa = 1u;
        if (lang_ext_abi_measure(m, it->fields[f].type, depth + 1u, &fs,
                                 &fa) != 0) {
          return -1;
        }
        if (fa > align) {
          align = fa;
        }
        if (lang_ext_abi_align_u64(size, fa, &size) != 0 ||
            lang_ext_abi_add_u64(size, fs, &size) != 0) {
          return -1;
        }
      }
      if (lang_ext_abi_align_u64(size, align, out_size) != 0) {
        return -1;
      }
      if (*out_size == 0u) {
        *out_size = 1u;
      }
      *out_align = align;
      return 0;
    }
    case LIR_T_ENUM: {
      if (it->enum_packing != LANG_IR_ENUM_PACK_NONE) {
        *out_size = 8u;
        *out_align = 8u;
        return 0;
      }
      /* Match the LLVM declaration layout for unpacked enums:
       * { i32 tag, {variant0 payload...}, {variant1 payload...}, ... }. */
      if (it->n_variants > 0u && it->variants == NULL) {
        return -1;
      }
      uint64_t off = 4u;
      uint64_t align = 4u;
      if (it->n_variants == 0u) {
        if (lang_ext_abi_add_u64(off, 1u, &off) != 0) {
          return -1;
        }
      }
      for (uint32_t v = 0u; v < it->n_variants; v++) {
        const LangIrVariant *var = &it->variants[v];
        if (var->n_payload > 0u && var->payload_types == NULL) {
          return -1;
        }
        uint64_t vsize = 0u, valign = 1u;
        if (var->n_payload == 0u) {
          vsize = 1u; /* { i8 } payload placeholder */
        } else {
          for (uint32_t p = 0u; p < var->n_payload; p++) {
            uint64_t ps = 0u, pa = 1u;
            if (lang_ext_abi_measure(m, var->payload_types[p], depth + 1u,
                                     &ps, &pa) != 0) {
              return -1;
            }
            if (pa > valign) {
              valign = pa;
            }
            if (lang_ext_abi_align_u64(vsize, pa, &vsize) != 0 ||
                lang_ext_abi_add_u64(vsize, ps, &vsize) != 0) {
              return -1;
            }
          }
          if (lang_ext_abi_align_u64(vsize, valign, &vsize) != 0) {
            return -1;
          }
        }
        if (valign > align) {
          align = valign;
        }
        if (lang_ext_abi_align_u64(off, valign, &off) != 0 ||
            lang_ext_abi_add_u64(off, vsize, &off) != 0) {
          return -1;
        }
      }
      if (lang_ext_abi_align_u64(off, align, out_size) != 0) {
        return -1;
      }
      *out_align = align;
      return 0;
    }
    default:
      return -1;
  }
}

static inline int lang_ext_abi_supported_leaves(const LangIrModule *m,
                                                uint32_t t, unsigned depth) {
  if (m == NULL || t >= m->n_types || depth > EXT_ABI_MAX_DEPTH) {
    return 0;
  }
  const LangIrType *it = &m->types[t];
  switch (it->kind) {
    case LIR_T_BOOL:
    case LIR_T_I32:
    case LIR_T_U32:
    case LIR_T_I64:
    case LIR_T_U64:
    case LIR_T_F64:
    case LIR_T_STR:
      return 1;
    case LIR_T_ARRAY:
      if (it->len < 0) {
        return 0;
      }
      return lang_ext_abi_supported_leaves(m, it->elem, depth + 1u);
    case LIR_T_STRUCT:
      if (it->n_fields > 0u && it->fields == NULL) {
        return 0;
      }
      for (uint32_t f = 0u; f < it->n_fields; f++) {
        if (!lang_ext_abi_supported_leaves(m, it->fields[f].type,
                                           depth + 1u)) {
          return 0;
        }
      }
      return 1;
    case LIR_T_ENUM:
      /* Packed enums are one 64-bit scalar leaf. Unpacked enums are
       * marshalled as an aggregate node matching the returned declaration
       * layout; recursively verify their payload leaves. */
      if (it->enum_packing != LANG_IR_ENUM_PACK_NONE) {
        return 1;
      }
      if (it->n_variants > 0u && it->variants == NULL) {
        return 0;
      }
      for (uint32_t v = 0u; v < it->n_variants; v++) {
        const LangIrVariant *var = &it->variants[v];
        if (var->n_payload > 0u && var->payload_types == NULL) {
          return 0;
        }
        for (uint32_t p = 0u; p < var->n_payload; p++) {
          if (!lang_ext_abi_supported_leaves(m, var->payload_types[p],
                                             depth + 1u)) {
            return 0;
          }
        }
      }
      return 1;
    default:
      return 0;
  }
}

static inline int lang_ext_abi_is_node_type(const LangIrModule *m,
                                            uint32_t t) {
  if (m == NULL || t >= m->n_types) {
    return 0;
  }
  const LangIrType *it = &m->types[t];
  if (it->kind == LIR_T_ARRAY || it->kind == LIR_T_STRUCT ||
      it->kind == LIR_T_STR) {
    return 1;
  }
  return it->kind == LIR_T_ENUM &&
         it->enum_packing == LANG_IR_ENUM_PACK_NONE;
}

static inline int lang_ext_abi_is_agg(const LangIrModule *m, uint32_t t) {
  return lang_ext_abi_is_node_type(m, t);
}

static inline void lang_ext_abi_leaf_meta(const LangIrModule *m, uint32_t t,
                                          uint8_t *width, uint8_t *sign_ext,
                                          uint8_t *is_fp) {
  *width = 8u;
  *sign_ext = 0u;
  *is_fp = 0u;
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
    case LIR_T_F64:
      *width = 8u;
      *is_fp = 1u;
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
  ExtAbiGuard guard_path[EXT_ABI_MAX_DEPTH + 1u];
  unsigned guard_count;
} ExtAbiCollectCtx;

static inline int lang_ext_abi_capture_guards(ExtAbiCollectCtx *c,
                                               uint32_t *start,
                                               uint32_t *count) {
  if (c->guard_count > UINT32_MAX - c->out->guard_count ||
      lang_ext_abi_reserve_guards(c->out,
                                  c->out->guard_count + c->guard_count) != 0) {
    return -1;
  }
  *start = c->out->guard_count;
  *count = c->guard_count;
  if (c->guard_count > 0u) {
    memcpy(c->out->guards + c->out->guard_count, c->guard_path,
           c->guard_count * sizeof(ExtAbiGuard));
    c->out->guard_count += c->guard_count;
  }
  return 0;
}

static inline void lang_ext_abi_collect(ExtAbiCollectCtx *c, uint32_t type,
                                        uint64_t c_base, unsigned depth,
                                        int32_t parent, int64_t parent_slot) {
  if (c->failed) {
    return;
  }
  if (depth > EXT_ABI_MAX_DEPTH || c->out->node_count > (uint32_t)INT32_MAX ||
      lang_ext_abi_reserve_nodes(c->out, c->out->node_count + 1u) != 0) {
    c->failed = 1;
    return;
  }
  const LangIrType *t = &c->m->types[type];
  ExtAbiNode *node = &c->out->nodes[c->out->node_count];
  memset(node, 0, sizeof(*node));
  int32_t node_idx = (int32_t)c->out->node_count;
  node->depth = (uint8_t)depth;
  node->parent = parent;
  node->parent_slot_off = parent_slot;
  if (t->kind == LIR_T_STR) {
    node->bytes = 16u;
  } else if (t->kind == LIR_T_ARRAY) {
    uint64_t words = lang_ir_native_array_words(c->m, type,
                                                t->len > 0 ? (uint64_t)t->len : 0u);
    if (lang_ext_abi_word_bytes(words == 0u ? 1u : words, &node->bytes) != 0) {
      c->failed = 1;
      return;
    }
  } else if (t->kind == LIR_T_ENUM) {
    uint64_t words = 1u;
    if (t->n_variants > 0u && t->variants == NULL) {
      c->failed = 1;
      return;
    }
    for (uint32_t v = 0u; v < t->n_variants; v++) {
      if (lang_ext_abi_add_u64(
              words, (uint64_t)t->variants[v].n_payload, &words) != 0) {
        c->failed = 1;
        return;
      }
    }
    if (lang_ext_abi_word_bytes(words, &node->bytes) != 0) {
      c->failed = 1;
      return;
    }
  } else {
    uint64_t words = lang_ir_native_struct_words(c->m, type);
    if (lang_ext_abi_word_bytes(words == 0u ? 1u : words, &node->bytes) != 0) {
      c->failed = 1;
      return;
    }
  }
  c->out->node_count++;

  if (t->kind == LIR_T_STR) {
    if (lang_ext_abi_reserve_leaves(c->out, c->out->leaf_count + 2u) != 0) {
      c->failed = 1;
      return;
    }
    for (uint64_t w = 0u; w < 2u; w++) {
      c->path[depth] = (int64_t)(8u * w);
      ExtAbiLeaf *lf = &c->out->leaves[c->out->leaf_count++];
      memset(lf, 0, sizeof(*lf));
      if (lang_ext_abi_capture_guards(c, &lf->guard_start,
                                      &lf->guard_count) != 0) {
        c->failed = 1;
        return;
      }
      lf->c_off = c_base + 8u * w;
      lf->ir_type = LIR_T_U64;
      lf->width = 8u;
      lf->sign_ext = 0u;
      lf->is_fp = 0u;
      lf->depth = (uint8_t)depth;
      lf->node = node_idx;
      for (unsigned i = 0u; i <= depth; i++) {
        lf->slot_off[i] = c->path[i];
      }
    }
    return;
  }

  if (t->kind == LIR_T_ENUM) {
    if (lang_ext_abi_reserve_leaves(c->out, c->out->leaf_count + 1u) != 0) {
      c->failed = 1;
      return;
    }
    c->path[depth] = 0;
    ExtAbiLeaf *tag = &c->out->leaves[c->out->leaf_count++];
    memset(tag, 0, sizeof(*tag));
    if (lang_ext_abi_capture_guards(c, &tag->guard_start,
                                    &tag->guard_count) != 0) {
      c->failed = 1;
      return;
    }
    tag->c_off = c_base;
    tag->ir_type = LIR_T_I32;
    tag->width = 4u;
    tag->sign_ext = 1u;
    tag->is_fp = 0u;
    tag->depth = (uint8_t)depth;
    tag->node = node_idx;
    for (unsigned i = 0u; i <= depth; i++) {
      tag->slot_off[i] = c->path[i];
    }
    if (t->n_variants == 0u) {
      return;
    }
    uint64_t off = 4u;
    uint32_t prefix = 0u;
    for (uint32_t v = 0u; v < t->n_variants; v++) {
      const LangIrVariant *var = &t->variants[v];
      if (var->n_payload > 0u && var->payload_types == NULL) {
        c->failed = 1;
        return;
      }
      unsigned old_guard_count = c->guard_count;
      if (c->guard_count >= EXT_ABI_MAX_DEPTH + 1u) {
        c->failed = 1;
        return;
      }
      c->guard_path[c->guard_count].enum_node = (uint32_t)node_idx;
      c->guard_path[c->guard_count].variant = v;
      c->guard_path[c->guard_count].c_tag_off = c_base;
      c->guard_count++;
      uint64_t vsize = 0u, valign = 1u;
      if (var->n_payload == 0u) {
        vsize = 1u;
      } else {
        for (uint32_t p = 0u; p < var->n_payload; p++) {
          uint64_t ps = 0u, pa = 1u;
          if (lang_ext_abi_measure(c->m, var->payload_types[p], depth + 1u,
                                   &ps, &pa) != 0) {
            c->failed = 1;
            return;
          }
          if (pa > valign) {
            valign = pa;
          }
          vsize = lang_ext_abi_align_up(vsize, pa);
          vsize += ps;
        }
        vsize = lang_ext_abi_align_up(vsize, valign);
      }
      off = lang_ext_abi_align_up(off, valign);
      uint64_t vbase = c_base + off;
      off += vsize;
      uint64_t foff = 0u;
      for (uint32_t p = 0u; p < var->n_payload; p++) {
        uint32_t pt = var->payload_types[p];
        uint64_t ps = 0u, pa = 1u;
        if (lang_ext_abi_measure(c->m, pt, depth + 1u, &ps, &pa) != 0) {
          c->failed = 1;
          return;
        }
        foff = lang_ext_abi_align_up(foff, pa);
        int64_t slot = (int64_t)(8u * (uint64_t)(1u + prefix + p));
        uint64_t c_off = vbase + foff;
        c->path[depth] = slot;
        if (lang_ext_abi_is_node_type(c->m, pt)) {
          lang_ext_abi_collect(c, pt, c_off, depth + 1u, node_idx, slot);
        } else {
          if (lang_ext_abi_reserve_leaves(c->out,
                                          c->out->leaf_count + 1u) != 0) {
            c->failed = 1;
            return;
          }
          ExtAbiLeaf *lf = &c->out->leaves[c->out->leaf_count++];
          memset(lf, 0, sizeof(*lf));
          if (lang_ext_abi_capture_guards(c, &lf->guard_start,
                                          &lf->guard_count) != 0) {
            c->failed = 1;
            return;
          }
          lf->c_off = c_off;
          lf->ir_type = pt;
          lang_ext_abi_leaf_meta(c->m, pt, &lf->width, &lf->sign_ext,
                                 &lf->is_fp);
          lf->depth = (uint8_t)depth;
          lf->node = node_idx;
          for (unsigned i = 0u; i <= depth; i++) {
            lf->slot_off[i] = c->path[i];
          }
        }
        foff += ps;
      }
      c->guard_count = old_guard_count;
      prefix += var->n_payload;
    }
    return;
  }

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
      if (lang_ext_abi_is_node_type(c->m, t->elem)) {
        lang_ext_abi_collect(c, t->elem, c_off, depth + 1u, node_idx, slot);
      } else {
        if (lang_ext_abi_reserve_leaves(c->out, c->out->leaf_count + 1u) !=
            0) {
          c->failed = 1;
          return;
        }
        ExtAbiLeaf *lf = &c->out->leaves[c->out->leaf_count++];
        memset(lf, 0, sizeof(*lf));
        if (lang_ext_abi_capture_guards(c, &lf->guard_start,
                                        &lf->guard_count) != 0) {
          c->failed = 1;
          return;
        }
        lf->c_off = c_off;
        lf->ir_type = t->elem;
        lang_ext_abi_leaf_meta(c->m, t->elem, &lf->width, &lf->sign_ext,
                               &lf->is_fp);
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
  if (t->n_fields > 0u && t->fields == NULL) {
    c->failed = 1;
    return;
  }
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
    if (lang_ext_abi_is_node_type(c->m, ft)) {
      lang_ext_abi_collect(c, ft, c_base + off, depth + 1u, node_idx,
                           (int64_t)slot.offset);
    } else {
      if (lang_ext_abi_reserve_leaves(c->out, c->out->leaf_count + 1u) != 0) {
        c->failed = 1;
        return;
      }
      ExtAbiLeaf *lf = &c->out->leaves[c->out->leaf_count++];
      memset(lf, 0, sizeof(*lf));
      if (lang_ext_abi_capture_guards(c, &lf->guard_start,
                                      &lf->guard_count) != 0) {
        c->failed = 1;
        return;
      }
      lf->c_off = c_base + off;
      lf->ir_type = ft;
      lang_ext_abi_leaf_meta(c->m, ft, &lf->width, &lf->sign_ext, &lf->is_fp);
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
 * aggregate (array, struct, str, or unpacked enum) that the backends can
 * marshal, 0 otherwise. Sets info->is_agg and info->supported for aggregate
 * types even when unsupported (e.g. function-pointer leaves). */
static inline int lang_ext_abi_classify(const LangIrModule *m, uint32_t t,
                                        ExtAbiInfo *info) {
  memset(info, 0, sizeof(*info));
  if (!lang_ext_abi_is_agg(m, t)) {
    return 0;
  }
  info->is_agg = 1;
  if (!lang_ext_abi_supported_leaves(m, t, 0u)) {
    return 0;
  }
  uint64_t sz = 0u, al = 1u;
  if (lang_ext_abi_measure(m, t, 0u, &sz, &al) != 0) {
    return 0;
  }
  if (sz == 0u) {
    /* Standalone zero-length arrays have no C bytes; use the same one-byte
     * placeholder convention as empty structs so the ABI remains well
     * defined. Nested zero-length arrays still contribute zero bytes (their
     * natural alignment) to enclosing aggregates. */
    sz = 1u;
  }
  if (sz > (uint64_t)INT64_MAX ||
      lang_ext_abi_align_u64(sz, 8u, &info->stack_size) != 0) {
    return 0;
  }
  info->size = sz;
  info->align = al;

  ExtAbiCollectCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.m = m;
  ctx.out = info;
  lang_ext_abi_collect(&ctx, t, 0u, 0u, -1, 0);
  if (ctx.failed) {
    lang_ext_abi_info_free(info);
    return 0;
  }

  /* SysV AMD64 classification. */
  if (sz <= 16u) {
    info->x64_kind = EXT_X64_REG;
    info->eb_count = sz <= 8u ? 1u : 2u;
    info->eb[0] = EXT_EB_NONE;
    info->eb[1] = EXT_EB_NONE;
    for (uint32_t i = 0u; i < info->leaf_count; i++) {
      const ExtAbiLeaf *lf = &info->leaves[i];
      uint8_t cls = lf->is_fp ? (uint8_t)EXT_EB_SSE : (uint8_t)EXT_EB_INT;
      uint64_t eb0 = lf->c_off / 8u;
      uint64_t eb1 = (lf->c_off + (uint64_t)lf->width - 1u) / 8u;
      for (uint64_t e = eb0; e <= eb1 && e < 2u; e++) {
        if (info->eb[e] == (uint8_t)EXT_EB_NONE) {
          info->eb[e] = cls;
        } else if (info->eb[e] == (uint8_t)EXT_EB_INT ||
                   cls == (uint8_t)EXT_EB_INT) {
          info->eb[e] = (uint8_t)EXT_EB_INT;
        } else {
          info->eb[e] = (uint8_t)EXT_EB_SSE;
        }
      }
    }
    for (uint8_t e = 0u; e < info->eb_count; e++) {
      if (info->eb[e] == (uint8_t)EXT_EB_NONE) {
        info->eb[e] = (uint8_t)EXT_EB_INT;
      }
    }
  } else {
    info->x64_kind = EXT_X64_MEM;
  }

  /* AAPCS64 classification. */
  int is_hfa = (info->leaf_count >= 1u && info->leaf_count <= 4u &&
                sz == 8u * (uint64_t)info->leaf_count);
  if (is_hfa) {
    for (uint32_t i = 0u; i < info->leaf_count; i++) {
      if (info->leaves[i].is_fp == 0u) {
        is_hfa = 0;
        break;
      }
    }
  }
  if (is_hfa) {
    info->arm_kind = EXT_ARM_HFA;
    info->hfa_count = (uint8_t)info->leaf_count;
  } else if (sz <= 16u) {
    info->arm_kind = EXT_ARM_REG;
    info->arm_gprs = sz <= 8u ? 1u : 2u;
  } else {
    info->arm_kind = EXT_ARM_INDIRECT;
  }

  info->supported = 1;
  return 1;
}

#endif
