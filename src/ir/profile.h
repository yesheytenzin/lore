#ifndef LANG_IR_PROFILE_H
#define LANG_IR_PROFILE_H

#include "ir.h"
#include "optimize.h"

/* Deterministic textual IR execution profile (schema v1).
 *
 * Format (UTF-8/ASCII, one directive per line, blank lines and lines starting
 * with '#' ignored):
 *
 *   lore-ir-profile v1
 *   function <name>
 *   entry <count>
 *   block <label-id> <count>
 *   edge <from-label-id> <to-label-id> <count>
 *   call <callee-name> <count>
 *   end
 *
 * `<count>` is an unsigned decimal 64-bit execution count, `label-id` is the
 * decimal LangIR label id printed as `L<n>` by the textual IR dump.
 * `entry` records the function entry/call count; `block` records a labeled
 * basic-block count; `edge` records the executed transitions along one CFG
 * edge (conditional branch target or fallthrough); `call` records direct call
 * executions from the section function to `<callee-name>`. Every record lists
 * its key once; counts may be zero. All four directives are optional per
 * function, but a section must contain at least one count record. Legacy v1
 * profiles with only `entry`/`block` records remain fully accepted; edge and
 * call weights are derived deterministically from block counts and CFG flow
 * conservation when absent.
 *
 * Malformed files, unknown directives/functions/labels/call targets, duplicate
 * records and unsupported versions fail closed with the registered `E0372`
 * diagnostic. */

typedef struct LangIrProfileBlock {
  uint32_t label;
  uint64_t count;
} LangIrProfileBlock;

typedef struct LangIrProfileEdge {
  uint32_t from;
  uint32_t to;
  uint64_t count;
} LangIrProfileEdge;

typedef struct LangIrProfileCall {
  char *callee;
  uint64_t count;
} LangIrProfileCall;

typedef struct LangIrProfileFunction {
  char *name;
  int has_entry;
  uint64_t entry_count;
  LangIrProfileBlock *blocks;
  size_t n_blocks;
  size_t cap_blocks;
  LangIrProfileEdge *edges;
  size_t n_edges;
  size_t cap_edges;
  LangIrProfileCall *calls;
  size_t n_calls;
  size_t cap_calls;
} LangIrProfileFunction;

typedef struct LangIrProfile {
  LangIrProfileFunction *funcs;
  size_t n_funcs;
  size_t cap_funcs;
} LangIrProfile;

/* Parse a profile from memory (`name` is used only in diagnostics). On
 * success writes *out and returns 0. On failure writes a deterministic
 * message into err (when non-NULL/err_cap > 0) and returns 1. */
int lang_ir_profile_parse_text(const char *text, size_t len, const char *name,
                               LangIrProfile **out, char *err,
                               size_t err_cap);

/* Parse a profile file. On failure appends one `E0372` issue to `issues` (when
 * non-NULL) and returns 1; *out is left NULL. */
int lang_ir_profile_parse_file(const char *path, LangIrProfile **out,
                               LangIrIssueList *issues);

void lang_ir_profile_free(LangIrProfile *profile);

/* Deterministically merge parsed profiles by summing entry, block, edge and
 * call counts. Missing records in another input contribute zero; output
 * functions are sorted by name, blocks by label id, edges by (from,to) and
 * calls by callee name. Duplicate records in one input are rejected by the
 * parser; counter overflow, null inputs and allocation failure fail closed
 * with a deterministic message. */
int lang_ir_profile_merge(const LangIrProfile *const *inputs, size_t n_inputs,
                          LangIrProfile **out, char *err, size_t err_cap);

/* Parse and merge profile files. Any unreadable/malformed input or merge
 * counter overflow appends an `E0372` issue and returns 1. */
int lang_ir_profile_merge_files(const char *const *paths, size_t n_paths,
                                LangIrProfile **out, LangIrIssueList *issues);

/* Emit the canonical `lore-ir-profile v1` text for `profile`. Returns 0 on
 * success, -1 on invalid arguments or write error. */
int lang_ir_profile_emit_text(const LangIrProfile *profile, FILE *out);

/* Instrument a verified IR module for deterministic entry/block/edge/call
 * execution profiling. Adds zero-initialized U64 counter globals, increments
 * each entry and explicitly labeled basic block, each conditional branch
 * target/fallthrough edge and each direct call site (overflow traps via
 * registered R0004), adds a decimal u64-to-str IR helper, renames the original
 * main and appends an instrumented `main` wrapper that writes the canonical
 * `lore-ir-profile v1` text for `out_path` after the original main returns
 * normally. Original program output/exit/trap/defer behavior is unchanged;
 * traps/early exits do not write the profile file. Fails closed with
 * `E0372`/`E0000` before mutating on bad inputs or allocation failure. */
int lang_ir_instrument_profile(LangIrModule *mod, const char *out_path,
                               LangIrIssueList *issues);

/* Apply the profile-guided hot/cold basic-block layout and deterministic
 * function-order pass to a verified module. Validates every profile function,
 * label, edge and call target before mutating any function, fails closed with
 * `E0372` on mismatch and `E0000` on allocation failure. Function reordering
 * uses entry/call/block weights, is stable by original index on ties, and
 * remaps direct call, function-address and init-function indices. Reordering
 * preserves all instruction source line/column metadata and inserts explicit
 * jumps/branch inversions only where fallthrough changes. */
int lang_ir_profile_layout_module(LangIrModule *mod,
                                  const LangIrProfile *profile,
                                  LangIrIssueList *issues,
                                  LangIrOptimizeStats *stats);

#endif /* LANG_IR_PROFILE_H */
