#ifndef LANG_CHECK_OWNERSHIP_H
#define LANG_CHECK_OWNERSHIP_H

/* Lang ownership / origin / linearity checker (Phase 2 scaffold).
 *
 * Checked syntax (the frontend lexer already emits LANG_TOK_KW_LINEAR and
 * LANG_TOK_KW_COPY, but the frozen parser does not accept them yet):
 *
 *   - `linear` type prefix: `linear T` is accepted wherever a type is
 *     accepted (locals, params, return types, fields, enum payloads, type
 *     aliases).  The ownership checker filters the `linear` keyword token
 *     out of the token stream before calling the frontend parser, preserving
 *     all source offsets/spans, and records the following type token.  An
 *     item may also be declared linear with `linear struct Fd { ... }`,
 *     `linear enum E { ... }` or `linear type F = ...`.
 *   - `copy` type prefix: `copy struct S { ... }`, `copy enum E { ... }`
 *     (aggregate opt-in Copy); `copy` before a type alias is accepted.
 *   - Comment directives (fallback / explicit):
 *         // @linear TypeName
 *         // @copy TypeName
 *     at the start of a line comment (`//` then optional spaces).
 *
 * Ownership rules:
 *   - Copy: primitives, bool, void and fn pointers are Copy; fixed arrays are
 *     Copy iff their element is Copy.  `str`, views, containers and linear
 *     resources are not Copy.  Structs/enums are non-Copy by default and are
 *     Copy only when marked `copy` and every field/payload is Copy.  Type
 *     aliases inherit Copy from their target.
 *   - Linear: a binding whose declared type is linear (explicit `linear`
 *     marker, a linear named type, or an array of a linear element) must be
 *     consumed exactly once on every exit path.  Consumption is `move x`,
 *     passing `x`/`move x` to a `move` parameter, or returning `x` (or
 *     `move x`).  Unconsumed at a return/break/continue/scope-end path is
 *     E0303; a second consume is E0304.
 *   - Moves: non-Copy values move on `move x`, `move` parameters, local
 *     initialization from a non-Copy place, assignment from a non-Copy
 *     place, and return.  Use after a move is E0301.  Conditional moves join
 *     to "possibly moved"; reads then report E0301, moves report E0304 for
 *     linear values.  Reassignment reinitializes.
 *   - Views: `view T` / `view mut T` locals and parameters.  A view created
 *     from `&x` / `&mut x` records its origin.  The loan is live from the
 *     borrow expression until the view's last syntactic read/write.  Writing
 *     or exclusively borrowing an origin while any live view exists, or
 *     reading/mutably borrowing an origin while an exclusive view is live,
 *     is E0302.  Mutating through a read-only view is E0302.
 *   - Escape: returning or storing a view whose origin is a local (or a
 *     temporary) outside the origin's scope is E0305.  Returning a view of a
 *     parameter/global/external origin is allowed.
 *   - Initialization: a local declared without an initializer is
 *     uninitialized; reading it on any path / on all paths is E0306 (reserved
 *     in the spec registry; implemented here for direct AST/source checking;
 *     the frontend sema currently rejects no-initializer locals first).
 *
 * Diagnostic codes emitted by this checker (registered by the integrator):
 *   E0301 use-after-move
 *   E0302 borrow conflict (mutation while borrowed / conflicting borrow)
 *   E0303 linear value not consumed on some exit path
 *   E0304 double consume of linear value
 *   E0305 view escapes / outlives origin
 *   E0306 use of possibly-uninitialized value
 *
 * Lex/parse failures of the underlying frontend are passed through as its
 * E00xx diagnostic (this is a prerequisite error, not an ownership code).
 */

#include "frontend/ast.h"
#include "frontend/diag.h"

#include <stddef.h>
#include <stdio.h>

#define LANG_OWN_MAX_DIAGS 128

typedef struct LangOwnResult {
  size_t count;
  LangDiag diags[LANG_OWN_MAX_DIAGS];
} LangOwnResult;

void lang_own_result_init(LangOwnResult *r);

/* Check source text.  Returns 0 (clean), 1 (diagnostics), 2 (usage/OOM/IO).
 * `out` is always initialized (and may be NULL, in which case diagnostics are
 * discarded but 0/1 is still returned). */
int lang_own_check_source(const char *path, const char *src, size_t len,
                          LangOwnResult *out);

/* Check an already-parsed module.  `src`/`len` should be the original source
 * buffer so that `linear`/`copy` markers and comment directives can be
 * recovered; if NULL, only AST-visible information is used. */
int lang_own_check_module(const LangModule *mod, const char *path,
                          const char *src, size_t len, LangOwnResult *out);

/* File CLI / integrator entry point.  Returns 0 ok, 1 diagnostics, 2 IO/usage
 * error.  With json != 0 writes a schema_version 1 JSON document (including
 * an empty diagnostics array on success) to stdout; otherwise human
 * diagnostics go to stderr with source line + caret. */
int lang_own_check_file(const char *path, int json);

void lang_own_render_json(FILE *out, const LangOwnResult *r);
void lang_own_render_human(FILE *out, const LangOwnResult *r, const char *src,
                           size_t src_len);

#endif /* LANG_CHECK_OWNERSHIP_H */
