#ifndef LANG_IR_SSA_H
#define LANG_IR_SSA_H

#include "ir.h"

#include <stddef.h>
#include <stdint.h>

/* ---------------------------------------------------------------------- */
/* SSA / register IR extraction from the typed stack IR                   */
/* ---------------------------------------------------------------------- */

#define LANG_SSA_NONE UINT32_MAX
#define LANG_SSA_DEPTH_UNKNOWN UINT32_MAX

/* Trap metadata flags attached to register-IR instructions. Values match
 * the runtime trap registry: R0001 bounds, R0002 overflow, R0003 divide by
 * zero, plus the assert() builtin failure path. */
#define LANG_SSA_TRAP_BOUNDS 0x01u
#define LANG_SSA_TRAP_OVERFLOW 0x02u
#define LANG_SSA_TRAP_DIVZERO 0x04u
#define LANG_SSA_TRAP_ASSERT 0x08u
#define LANG_SSA_TRAP_CONTRACT 0x10u

/* ---------------------------------------------------------------------- */
/* Per-function CFG                                                       */
/* ---------------------------------------------------------------------- */

typedef struct LangSsaCfgBlock {
  uint32_t id;
  size_t start; /* first instruction index (inclusive) in LangIrFunction */
  size_t end;   /* one past last instruction index */
  uint32_t *succs;
  size_t n_succs;
  uint32_t *preds;
  size_t n_preds;
  int reachable;
  uint32_t entry_depth; /* set by lang_ssa_validate_cfg */
  uint32_t *entry_types;
  size_t n_entry_types;
  int has_terminator;
  LangIrOp terminator;
} LangSsaCfgBlock;

typedef struct LangSsaCfg {
  size_t func_index;
  LangSsaCfgBlock *blocks;
  size_t n_blocks;
  uint32_t *rpo; /* reachable blocks in reverse postorder */
  size_t n_rpo;
  uint32_t entry_block;
  uint32_t max_stack_depth;
  size_t n_unreachable;
} LangSsaCfg;

/* Build the per-function CFG from stack instructions. Basic blocks start at
 * the function entry, at every LIR_LABEL, and after every terminator
 * (JMP/JZ/JNZ/RET). Structural/index/label corruption is reported with
 * E0000 issues and the function returns 1. Extern functions produce an
 * empty CFG (0 blocks) and succeed. */
int lang_ssa_build_cfg(const LangIrModule *mod, size_t func_index,
                       LangSsaCfg *out, LangIrIssueList *issues);

/* Validate stack depth/type flow and local initialization over the CFG,
 * filling each reachable block's entry_depth/entry_types and
 * cfg->max_stack_depth. Unreachable blocks are marked reachable == 0 during
 * cfg construction and are not traversed here. Malformed stack shapes or
 * type/depth join mismatches report E0000 issues and return 1. Safe to call
 * repeatedly: validation metadata from any previous call (including the
 * owned entry_types arrays and max_stack_depth) is released and recomputed
 * from scratch on each call. */
int lang_ssa_validate_cfg(const LangIrModule *mod, LangSsaCfg *cfg,
                          LangIrIssueList *issues);

void lang_ssa_cfg_free(LangSsaCfg *cfg);

/* ---------------------------------------------------------------------- */
/* Register IR / SSA values                                               */
/* ---------------------------------------------------------------------- */

typedef enum LangSsaValueKind {
  LANG_SSA_VALUE_TEMP = 0, /* result of a register instruction */
  LANG_SSA_VALUE_PARAM = 1, /* function parameter (local index in `local`) */
  LANG_SSA_VALUE_PHI = 2   /* phi result */
} LangSsaValueKind;

typedef struct LangSsaVReg {
  uint32_t id;
  uint32_t type;
  LangSsaValueKind kind;
  uint32_t local; /* PARAM: parameter/local index, otherwise LANG_SSA_NONE */
  uint32_t def_block; /* SSA block index or LANG_SSA_NONE */
  uint32_t def_instr; /* index into LangSsaFunction.instrs or NONE */
  uint32_t def_phi;   /* index into LangSsaFunction.phis or NONE */
  uint32_t line;
  uint32_t col;
  uint32_t size_bytes; /* conservative nominal value size for spill metadata */
} LangSsaVReg;

/* One explicit register instruction. `op` preserves the original LangIrOp
 * semantics; `uses` lists operands in source operand order (left-to-right,
 * call arguments in declaration order, etc.), and `dest` is the result
 * virtual register or LANG_SSA_NONE. LIR_LABEL/LIR_NOP/LIR_DUP/LIR_POP and
 * the stack-machine local load/store pairs are folded away (locals become
 * SSA values with phis; DUP aliases its source value and POP is a no-op). */
typedef struct LangSsaInstr {
  LangIrOp op;
  uint32_t type;
  uint32_t a;
  uint32_t b;
  int64_t i64;
  uint64_t u64;
  double f64;
  uint32_t line;
  uint32_t col;
  uint32_t dest; /* vreg or LANG_SSA_NONE */
  uint32_t *uses;
  size_t n_uses;
  uint32_t block;     /* SSA block index */
  uint32_t src_instr; /* original instruction index in LangIrFunction */
  uint32_t trap_flags; /* LANG_SSA_TRAP_* bitmask */
} LangSsaInstr;

typedef struct LangSsaPhi {
  uint32_t dest; /* vreg or LANG_SSA_NONE for dead/uninitialized edge */
  uint32_t type;
  uint32_t block; /* SSA block index */
  uint32_t *preds;    /* SSA block indices, matching operands */
  uint32_t *operands; /* vregs, one per predecessor */
  size_t n_args;
  uint32_t line;
  uint32_t col;
} LangSsaPhi;

typedef struct LangSsaBlock {
  uint32_t id;
  uint32_t cfg_block; /* original CFG block id */
  uint32_t *phis;     /* indices into ssa->phis */
  size_t n_phis;
  uint32_t first_instr; /* first index into ssa->instrs */
  size_t n_instrs;
  uint32_t *succs; /* SSA block indices */
  size_t n_succs;
  uint32_t *preds; /* SSA block indices */
  size_t n_preds;
  uint32_t entry_depth;
} LangSsaBlock;

typedef struct LangSsaFunction {
  size_t func_index;
  LangSsaCfg cfg;
  LangSsaBlock *blocks;
  size_t n_blocks;
  LangSsaInstr *instrs;
  size_t n_instrs;
  LangSsaPhi *phis;
  size_t n_phis;
  LangSsaVReg *vregs;
  size_t n_vregs;
  uint32_t entry_block;
  uint32_t return_type;
} LangSsaFunction;

typedef struct LangSsaModule {
  LangSsaFunction *funcs;
  size_t n_funcs;
} LangSsaModule;

/* Build CFG, validate stack shapes, and extract register/SSA IR for one
 * function. Unreachable CFG blocks are retained in out->cfg (reachable == 0)
 * but omitted from the SSA block list, liveness, and register allocation.
 * Failure returns 1 with deterministic E0000 issues. */
int lang_ssa_convert_function(const LangIrModule *mod, size_t func_index,
                              LangSsaFunction *out, LangIrIssueList *issues);

/* Convert every function in a module. On failure out is left zeroed. */
int lang_ssa_build_module(const LangIrModule *mod, LangSsaModule *out,
                          LangIrIssueList *issues);

void lang_ssa_function_free(LangSsaFunction *fn);
void lang_ssa_module_free(LangSsaModule *mod);

/* Nominal value size in bytes for a type. This is metadata only (diagnostics
 * and `LangSsaVReg.size_bytes`); spilled runtime values are a single 64-bit
 * word and spill slots always reserve LANG_SSA_SPILL_SLOT_BYTES bytes.
 * Invalid or cyclic type references conservatively return 8. */
uint32_t lang_ssa_type_size_bytes(const LangIrModule *mod, uint32_t type);

/* ---------------------------------------------------------------------- */
/* Liveness and interference                                              */
/* ---------------------------------------------------------------------- */

typedef struct LangSsaRegSet {
  uint32_t *items; /* sorted ascending, unique vreg ids */
  size_t count;
} LangSsaRegSet;

typedef struct LangSsaLiveness {
  uint32_t n_blocks;
  uint32_t n_instrs;
  uint32_t n_vregs;
  LangSsaRegSet *block_use; /* upward-exposed non-phi uses before defs */
  LangSsaRegSet *block_def; /* phi dests, instr dests, entry params */
  LangSsaRegSet *live_in;   /* block entries (phi dests removed) */
  LangSsaRegSet *live_out;  /* block exits (incl. successor phi operands) */
  LangSsaRegSet *instr_live_in;  /* per-instruction live sets */
  LangSsaRegSet *instr_live_out;
  uint32_t interference_words;
  uint64_t *interference; /* n_vregs rows of interference_words bits */
  uint32_t *interference_degree;
} LangSsaLiveness;

int lang_ssa_liveness_compute(const LangSsaFunction *fn, LangSsaLiveness *out,
                              LangIrIssueList *issues);
void lang_ssa_liveness_free(LangSsaLiveness *lv);
int lang_ssa_regset_contains(const LangSsaRegSet *set, uint32_t vreg);
int lang_ssa_interferes(const LangSsaLiveness *lv, uint32_t a, uint32_t b);

/* ---------------------------------------------------------------------- */
/* x86-64 SysV register metadata and linear-scan allocation               */
/* ---------------------------------------------------------------------- */

typedef enum LangSsaX64Reg {
  /* General purpose registers in architectural encoding order. */
  LANG_SSA_X64_RAX = 0,
  LANG_SSA_X64_RCX = 1,
  LANG_SSA_X64_RDX = 2,
  LANG_SSA_X64_RBX = 3,
  LANG_SSA_X64_RSP = 4,
  LANG_SSA_X64_RBP = 5,
  LANG_SSA_X64_RSI = 6,
  LANG_SSA_X64_RDI = 7,
  LANG_SSA_X64_R8 = 8,
  LANG_SSA_X64_R9 = 9,
  LANG_SSA_X64_R10 = 10,
  LANG_SSA_X64_R11 = 11,
  LANG_SSA_X64_R12 = 12,
  LANG_SSA_X64_R13 = 13,
  LANG_SSA_X64_R14 = 14,
  LANG_SSA_X64_R15 = 15,
  /* SSE registers for f64 values. */
  LANG_SSA_X64_XMM0 = 16,
  LANG_SSA_X64_XMM1 = 17,
  LANG_SSA_X64_XMM2 = 18,
  LANG_SSA_X64_XMM3 = 19,
  LANG_SSA_X64_XMM4 = 20,
  LANG_SSA_X64_XMM5 = 21,
  LANG_SSA_X64_XMM6 = 22,
  LANG_SSA_X64_XMM7 = 23,
  LANG_SSA_X64_XMM8 = 24,
  LANG_SSA_X64_XMM9 = 25,
  LANG_SSA_X64_XMM10 = 26,
  LANG_SSA_X64_XMM11 = 27,
  LANG_SSA_X64_XMM12 = 28,
  LANG_SSA_X64_XMM13 = 29,
  LANG_SSA_X64_XMM14 = 30,
  LANG_SSA_X64_XMM15 = 31,
  LANG_SSA_X64_REG_COUNT = 32
} LangSsaX64Reg;

typedef enum LangSsaRegClass {
  LANG_SSA_REGCLASS_GPR = 0,
  LANG_SSA_REGCLASS_XMM = 1,
  LANG_SSA_REGCLASS_COUNT = 2
} LangSsaRegClass;

const char *lang_ssa_x64_reg_name(uint32_t reg);
int lang_ssa_x64_reg_class(uint32_t reg);
int lang_ssa_x64_reg_is_callee_saved(uint32_t reg);
int lang_ssa_x64_reg_is_allocatable(uint32_t reg);
/* SysV x86-64 argument/return registers. Returns LANG_SSA_NONE when an
 * argument index exceeds the register argument budget (integer: 6 regs,
 * floating: 8 XMM regs). */
uint32_t lang_ssa_x64_arg_reg(LangSsaRegClass cls, size_t arg_index);
uint32_t lang_ssa_x64_return_reg(LangSsaRegClass cls);

typedef struct LangSsaRegAllocOptions {
  /* 0 selects all allocatable registers (14 GPRs, 16 XMMs). */
  uint32_t max_gpr;
  uint32_t max_xmm;
  /* Nonzero makes allocation fail with E0000 instead of spilling. */
  int forbid_spills;
} LangSsaRegAllocOptions;

/* Runtime values occupy one 64-bit slot regardless of their nominal IR type;
 * aggregate type sizes are metadata and never inflate the spill frame. */
#define LANG_SSA_SPILL_SLOT_BYTES 8u

typedef struct LangSsaSpillSlot {
  uint32_t vreg;
  uint32_t slot; /* slot ordinal, equal to index in spills[] */
  size_t offset; /* byte offset into the function's spill area */
  size_t size;   /* allocated spill slot size (always 8, 8-byte aligned) */
  uint32_t type;
  uint32_t type_size_bytes; /* nominal type size metadata, not allocated */
} LangSsaSpillSlot;

typedef struct LangSsaLiveInterval {
  uint32_t vreg;
  uint32_t start; /* inclusive linearized position */
  uint32_t end;   /* inclusive linearized position */
  uint32_t def_pos;
  LangSsaRegClass reg_class;
  uint32_t reg; /* assigned physical reg or LANG_SSA_NONE */
} LangSsaLiveInterval;

typedef struct LangSsaRegAlloc {
  uint32_t n_vregs;
  uint32_t *vreg_reg;   /* physical LangSsaX64Reg or LANG_SSA_NONE */
  uint32_t *vreg_spill; /* spill slot ordinal or LANG_SSA_NONE */
  LangSsaSpillSlot *spills;
  size_t n_spills;
  size_t spill_frame_bytes;
  uint32_t *callee_saved; /* physical callee-saved regs actually used */
  size_t n_callee_saved;
  uint32_t gpr_used; /* distinct allocated GPR counts */
  uint32_t xmm_used;
  LangSsaLiveInterval *intervals; /* sorted by start, then vreg */
  size_t n_intervals;
} LangSsaRegAlloc;

/* Linear-scan allocation over x86-64 SysV registers. `lv` must be liveness
 * computed for `fn`. Spilling is supported via per-value spill slots; pass
 * opts = NULL for all registers and spilling allowed. */
int lang_ssa_allocate_registers(const LangSsaFunction *fn,
                                const LangSsaLiveness *lv,
                                const LangSsaRegAllocOptions *opts,
                                LangSsaRegAlloc *out,
                                LangIrIssueList *issues);
void lang_ssa_regalloc_free(LangSsaRegAlloc *ra);


/* ---------------------------------------------------------------------- */
/* Shared range-proof check elision analysis (all backends)                */
/* ---------------------------------------------------------------------- */

/* Per-instruction proof flags computed from conservative stack-IR ranges.
 * A bit is set only when the corresponding trapping runtime check is proven
 * redundant; unproven/unknown values leave flags clear (fail-closed). */
#define LANG_IR_PROOF_INDEX_BOUNDS 0x01u /* array index in [0,len) */
#define LANG_IR_PROOF_STR_BOUNDS 0x02u   /* string index in [0,len) */
#define LANG_IR_PROOF_DIV_NONZERO 0x04u  /* divisor provably nonzero */
#define LANG_IR_PROOF_DIV_NO_OVERFLOW 0x08u /* signed div min/-1 excluded */
#define LANG_IR_PROOF_NO_SIGNED_OVERFLOW 0x10u /* add/sub/mul/neg safe */
#define LANG_IR_PROOF_STR_LEN 0x20u      /* str_len[i] populated */
#define LANG_IR_PROOF_ASSERT_TRUE 0x40u   /* assert() condition proven true */
#define LANG_IR_PROOF_CONTRACT_TRUE 0x80u /* contract check proven true */

typedef struct LangIrRangeProof {
  size_t n_instrs;
  uint8_t *flags;    /* one entry per LangIrFunction instruction */
  uint64_t *str_len; /* known literal byte length for STR_GET proofs */
  /* Conditional blocks whose terminator comparison fed a branch-refined
   * interval fact for a local (diagnostics / tests only). */
  size_t branch_refined_blocks;
} LangIrRangeProof;

/* Compute proof flags for one function. Returns 0 on success (including
 * empty functions) and nonzero on allocation failure, leaving out empty. */
int lang_ir_range_proof_compute(const LangIrModule *mod,
                                const LangIrFunction *fn,
                                LangIrRangeProof *out);
void lang_ir_range_proof_free(LangIrRangeProof *proof);

#endif /* LANG_IR_SSA_H */

