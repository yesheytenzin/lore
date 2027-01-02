/* tailcall.h - shared, target-aware native tail-call eligibility.
 *
 * The optimizer rewrites self and direct/mutual tail calls at -O2 with
 * target-independent loop/trampoline lowering.  Native tail-jump lowering is
 * a backend decision for direct tail-position calls that reach codegen
 * (notably -O0/-O1, external C calls the optimizer leaves alone, and call
 * sites outside the trampoline's scalar/self signatures).  Eligibility is a
 * conservative, deterministic predicate over the verified stack IR:
 *
 *   - `CALL callee(...)` must be followed only by NOPs and its matching
 *     `RET`, with the call's result type, callee return type and caller
 *     return type all identical;
 *   - the callee and caller return/parameter types must be scalar words
 *     (aggregate array/struct/enum signatures are deliberately excluded);
 *   - the target ABI must be able to pass every argument in registers
 *     without a hidden return buffer or stack-argument rewrite;
 *   - the caller must not have taken the address of a local stack slot
 *     (LADDR_LOCAL) before the call, because tearing down the caller frame
 *     before the jump would leave a pointer argument dangling.
 *
 * Unsupported extern/variadic/aggregate/stack-argument sites return 0 and
 * stay ordinary calls; codegen never guesses or fails closed mid-emission.
 */
#ifndef LANG_IR_TAILCALL_H
#define LANG_IR_TAILCALL_H

#include "ir.h"

typedef enum LangIrTailTarget {
  LANG_IR_TAIL_X64 = 0,
  LANG_IR_TAIL_ARM64 = 1,
  LANG_IR_TAIL_RISCV64 = 2,
  LANG_IR_TAIL_LLVM = 3
} LangIrTailTarget;

static inline int lang_ir_tail_scalar_type(uint32_t t) {
  switch (t) {
    case LIR_T_VOID:
    case LIR_T_BOOL:
    case LIR_T_I32:
    case LIR_T_I64:
    case LIR_T_U32:
    case LIR_T_U64:
    case LIR_T_F64:
    case LIR_T_STR:
    case LIR_T_FN:
      return 1;
    default:
      return 0;
  }
}

static inline int lang_ir_tail_call_eligible(const LangIrModule *mod,
                                             const LangIrFunction *fn,
                                             size_t pos,
                                             LangIrTailTarget target) {
  if (mod == NULL || fn == NULL || pos >= fn->n_instrs) {
    return 0;
  }
  const LangIrInstr *call = &fn->instrs[pos];
  if (call->op != LIR_CALL || (size_t)call->a >= mod->n_funcs) {
    return 0;
  }
  const LangIrFunction *callee = &mod->funcs[call->a];
  if (callee->is_extern && target == LANG_IR_TAIL_RISCV64) {
    return 0; /* direct RISC-V backend rejects external calls */
  }
  if (call->type != callee->ret_type || fn->ret_type != callee->ret_type) {
    return 0;
  }
  /* A pointer to one of our locals cannot outlive the frame teardown that a
   * tail jump performs.  Stay conservative over the whole prefix rather than
   * trying to prove the address never reaches an argument slot. */
  for (size_t k = 0u; k < pos; k++) {
    if (fn->instrs[k].op == LIR_LADDR_LOCAL) {
      return 0;
    }
  }
  if (!lang_ir_tail_scalar_type(callee->ret_type)) {
    return 0;
  }
  if (callee->n_params != 0u && callee->param_types == NULL) {
    return 0;
  }
  if ((size_t)call->b != callee->n_params) {
    return 0;
  }
  size_t i = pos + 1u;
  while (i < fn->n_instrs && fn->instrs[i].op == LIR_NOP) {
    i++;
  }
  if (i >= fn->n_instrs || fn->instrs[i].op != LIR_RET ||
      fn->instrs[i].type != callee->ret_type) {
    return 0;
  }
  size_t gpr = 0u;
  size_t fpr = 0u;
  for (size_t k = 0u; k < callee->n_params; k++) {
    uint32_t pt = callee->param_types[k];
    if (!lang_ir_tail_scalar_type(pt) || pt == LIR_T_VOID) {
      return 0;
    }
    if (pt == LIR_T_F64) {
      if (target == LANG_IR_TAIL_RISCV64) {
        return 0; /* RISC-V backend rejects f64 values */
      }
      fpr++;
    } else {
      gpr++;
    }
  }
  /* Native tail jumps tear down the caller frame before jumping, so any
   * argument that aliases a local frame address (laddr.local or a field/array
   * address derived from one) would dangle in the callee.  LLVM `musttail`
   * keeps its own frame semantics and is checked separately by the emitter. */
  if (target != LANG_IR_TAIL_LLVM) {
    for (size_t k = 0u; k < pos; k++) {
      LangIrOp op = fn->instrs[k].op;
      if (op == LIR_LADDR_LOCAL || op == LIR_LFIELD_ADDR ||
          op == LIR_LARRAY_ADDR) {
        return 0;
      }
    }
  }
  switch (target) {
    case LANG_IR_TAIL_X64:
      return gpr <= 6u && fpr <= 8u;
    case LANG_IR_TAIL_ARM64:
      return gpr <= 8u && fpr <= 8u;
    case LANG_IR_TAIL_RISCV64:
      return fpr == 0u && gpr <= 8u && callee->ret_type != LIR_T_F64;
    case LANG_IR_TAIL_LLVM: {
      /* LLVM `musttail` is emitted only when caller and callee have the
       * exact same lowered LLVM signature (checked in emit_llvm.c).  Aggregate
       * types and f64/str are scalar words here; stack arguments are legal
       * for musttail because LLVM moves them into the callee's frame. */
      return 1;
    }
    default:
      return 0;
  }
}

#endif /* LANG_IR_TAILCALL_H */
