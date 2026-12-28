#ifndef LANG_TOOLS_AUDIT_H
#define LANG_TOOLS_AUDIT_H

#include <stddef.h>

/* Static, lexical audit scan for safety-relevant constructs.
 *
 * Scanned sites:
 *   - `unchecked` blocks (keyword token), with optional reason string;
 *   - `extern "C" fn ...;` declarations;
 *   - raw pointer type syntax `*T` / `*mut T` (including `**T` chains and
 *     pointers inside function-pointer signatures and casts);
 *   - source waiver comments `// waiver: <id> <reason>`;
 *   - suppression directives `@allow(...)` / `@suppress(...)` inside comments
 *     (reported as `waiver` sites and counted in summary.waivers).
 *
 * An `unchecked` block is justified by a non-empty reason string after the
 * `unchecked` keyword, or by an adjacent/inside comment carrying a valid
 * `waiver: <id> <reason>`, `invariant: <text>`, or `reason: <text>`.
 * Undocumented/unjustified `unchecked` blocks and malformed waiver directives
 * (missing id or missing reason) make the scan fail with exit 1 by default.
 *
 * Audit policy is deterministic and can be supplied by `.langaudit.toml` in
 * the current directory (or an explicit config file) and/or CLI overrides:
 *   require_justifications = true|false     (default true)
 *   allow_unproved_unchecked = true|false   (default false; non-default)
 *   waiver_budget = <non-negative int>      (default -1 = unlimited)
 *   waiver_ids = ["ID", ...]                (default empty = unrestricted)
 * When `require_justifications` is false or `allow_unproved_unchecked` is
 * true, unjustified `unchecked` blocks are still reported but do not fail the
 * scan.  Waiver budget violations and source waiver IDs outside `waiver_ids`
 * fail policy validation with exit 1.
 *
 * The scan is purely token/comment based using the frontend lexer, so
 * keywords inside string literals or comments are not miscounted.  Exit 0
 * when the scan completes (even with justified sites), 1 on source errors,
 * unjustified `unchecked`, malformed waivers, or policy violations, and 2 on
 * I/O/usage/config errors.
 */

typedef struct LangAuditPolicy {
  int require_justifications;   /* default 1 */
  int allow_unproved_unchecked; /* default 0 */
  long waiver_budget;           /* < 0 means unlimited (default -1) */
  char **waiver_ids;            /* optional allowlist of `// waiver:` IDs */
  size_t waiver_id_count;
  size_t waiver_id_cap;
} LangAuditPolicy;

void lang_audit_policy_init(LangAuditPolicy *policy);
void lang_audit_policy_free(LangAuditPolicy *policy);

/* Append a source waiver ID to the policy allowlist.  Returns 0 on success,
 * -1 on allocation failure or empty id. */
int lang_audit_policy_add_waiver_id(LangAuditPolicy *policy, const char *id);

/* Parse a deterministic TOML-subset policy file.  Supports top-level keys or
 * an `[audit]` section: require_justifications, allow_unproved_unchecked,
 * waiver_budget, waiver_ids.  Returns 0 on success, -1 on I/O/allocation
 * error, -2 on syntax/unknown-key error (error text written to errbuf). */
int lang_audit_policy_load_file(LangAuditPolicy *policy, const char *path,
                                char *errbuf, size_t errcap);

/* Load `.langaudit.toml` from the current working directory if it exists.
 * Missing file leaves defaults intact and returns 0. */
int lang_audit_policy_load_default(LangAuditPolicy *policy, char *errbuf,
                                   size_t errcap);

/* Scan one file or a directory recursively (regular `*.lore` files, sorted
 * lexicographically).  With json != 0 a schema_version 1 report is written to
 * stdout:
 *   {"schema_version":1,"command":"audit","ok":bool,
 *    "policy":{"require_justifications":bool,
 *              "allow_unproved_unchecked":bool,
 *              "waiver_budget":N,"waiver_ids":["..."],
 *              "non_default":bool},
 *    "sites":[{"kind":"unchecked|extern|raw_ptr|waiver",
 *              "file":"...","line":N,"column":N,"detail":"..."}],
 *    "summary":{"unchecked":N,"extern":N,"raw_ptr":N,"waivers":N}}
 * plus optional "policy_violations":[{"rule":"...","message":"..."}] and
 * "diagnostics":[{...}] when present.  Human listing is written to stderr.
 * `lang_audit_file` uses the default policy loaded from `.langaudit.toml`
 * when present; `lang_audit_file_with_policy` uses the supplied policy. */
int lang_audit_file(const char *path, int json);
int lang_audit_file_with_policy(const char *path, int json,
                                const LangAuditPolicy *policy);

#endif /* LANG_TOOLS_AUDIT_H */
