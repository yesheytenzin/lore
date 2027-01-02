/* vector_loop.h - shared safe packed-loop matcher for direct backends. */
#ifndef LANG_BACKEND_VECTOR_LOOP_H
#define LANG_BACKEND_VECTOR_LOOP_H

#include "../ir/ir.h"

#include <stddef.h>
#include <stdint.h>

#define VEC_MAX_SOURCES 4u
#define VEC_MAX_NODES 32u
/* x86-64 uses xmm8..xmm15 to hold pending operands; arm64 uses v16..v23. */
#define VEC_MAX_XMM 8
#define VEC_SAVE_XMM 8
#define VEC_SAVE_SLOTS 8

typedef struct VecExprNode {
  int is_const;
  uint32_t type;          /* result type (BOOL for comparison nodes) */
  uint32_t operand_type;  /* operand type (equals type except comparisons) */
  uint32_t arr_local;
  uint64_t bits;
  LangIrOp op;
  int left;
  int right;
} VecExprNode;

typedef struct VecLoopMatch {
  size_t header_pos;
  size_t jmp_pos;
  size_t block_count;
  uint32_t iv;
  uint32_t loop_label;
  uint32_t exit_label;
  int64_t count;
  uint32_t out_local;
  uint32_t arr_type;
  uint32_t elem_type;
  LangIrOp scalar_op;
  int is_copy;
  int is_const_store;
  VecExprNode nodes[VEC_MAX_NODES];
  size_t n_nodes;
  int root;
  uint32_t src_locals[VEC_MAX_SOURCES];
  size_t n_src;
  int64_t pairs;
  int64_t tail;
  /* Packed integer min/max reduction loop (no array output). */
  int is_reduction;
  int reduction_is_max;
  int reduction_unsigned;
  uint32_t accumulator;
  uint32_t array_local;
} VecLoopMatch;

size_t vec_next_non_nop(const LangIrFunction *fn, size_t pos);
int vec_local_is_array(const LangIrModule *mod, const LangIrFunction *fn,
                       uint32_t local);
int vec_parse_block(const LangIrModule *mod, const LangIrFunction *fn,
                    size_t start, size_t end, uint32_t iv,
                    VecExprNode *nodes, size_t *n_nodes, int *out_root,
                    uint32_t *out_local, uint32_t *out_arr_type,
                    uint32_t *out_elem_type);
int vec_expr_equal(const VecExprNode *a, const VecExprNode *b, int ia, int ib);
int vec_expr_regs(const VecExprNode *nodes, int idx);
int vec_expr_collect_sources(const VecExprNode *nodes, int idx, uint32_t *src,
                             size_t *n_src);
int vec_int_op_supported(uint32_t t, LangIrOp op);
int vec_int_tree_slots(const VecExprNode *nodes, int idx);
int vec_tree_admissible(const VecExprNode *nodes, size_t n_nodes, int root);
int vec_match_inc(const LangIrFunction *fn, size_t pos, uint32_t iv);
int vec_match_loop(const LangIrModule *mod, const LangIrFunction *fn,
                   size_t header_pos, VecLoopMatch *m);
int vec_match_loop_ex(const LangIrModule *mod, const LangIrFunction *fn,
                      size_t header_pos, VecLoopMatch *m, int allow_compare);
int vec_match_loop_full(const LangIrModule *mod, const LangIrFunction *fn,
                        size_t header_pos, VecLoopMatch *m, int allow_compare,
                        int allow_reduction, size_t min_reduction_count);
int vec_match_reduction(const LangIrModule *mod, const LangIrFunction *fn,
                        size_t header_pos, VecLoopMatch *m);
int vec_function_has_loop(const LangIrModule *mod, const LangIrFunction *fn);
int vec_function_has_loop_ex(const LangIrModule *mod, const LangIrFunction *fn,
                             int allow_compare);
int vec_function_has_loop_full(const LangIrModule *mod,
                               const LangIrFunction *fn, int allow_compare,
                               int allow_reduction, size_t min_reduction_count);
int vec_src_reg_index(const VecLoopMatch *m, uint32_t local);

#endif
