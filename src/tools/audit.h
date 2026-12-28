#ifndef LANG_TOOLS_AUDIT_H
#define LANG_TOOLS_AUDIT_H

/* Static, lexical audit scan for safety-relevant constructs.
 *
 * Scanned sites:
 *   - `unchecked` blocks (keyword token), with optional reason string;
 *   - `extern "C" fn ...;` declarations;
 *   - raw pointer type syntax `*T` / `*mut T`;
 *   - source waiver comments `// waiver: <id> <reason>`;
 *   - suppression directives `@allow(...)` / `@suppress(...)` inside comments
 *     (reported as `waiver` sites and counted in summary.waivers).
 *
 * An `unchecked` block is justified by a non-empty reason string after the
 * `unchecked` keyword, or by an adjacent/inside comment carrying a valid
 * `waiver: <id> <reason>`, `invariant: <text>`, or `reason: <text>`.
 * Undocumented/unjustified `unchecked` blocks and malformed waiver directives
 * (missing id or missing reason) make the scan fail with exit 1.
 *
 * The scan is purely token/comment based using the frontend lexer, so
 * keywords inside string literals or comments are not miscounted.  Exit 0
 * when the scan completes (even with justified sites), 1 on source errors,
 * unjustified `unchecked`, or malformed waivers, and 2 on I/O/usage errors.
 */

/* Scan one file or a directory recursively (regular `*.lore` files, sorted
 * lexicographically).  With json != 0 a schema_version 1 report is written to
 * stdout:
 *   {"schema_version":1,"command":"audit","ok":bool,
 *    "sites":[{"kind":"unchecked|extern|raw_ptr|waiver",
 *              "file":"...","line":N,"column":N,"detail":"..."}],
 *    "summary":{"unchecked":N,"extern":N,"raw_ptr":N,"waivers":N}}
 * Human listing is written to stderr. */
int lang_audit_file(const char *path, int json);

#endif /* LANG_TOOLS_AUDIT_H */
