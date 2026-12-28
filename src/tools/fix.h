#ifndef LANG_TOOLS_FIX_H
#define LANG_TOOLS_FIX_H

/* Apply deterministic fixes to one file.
 *
 * rule: "unused-value" removes statements flagged by W0101 (pure expression
 *       statements whose value is discarded), preserving comments and
 *       surrounding layout as much as possible;
 *       "whitespace" or "format" applies the canonical formatter;
 *       "all" (or NULL) applies unused-value then formatting.
 *
 * check: if non-zero, do not write; return 1 when a fix would change the file
 *        and 0 when nothing would change.
 * write: if non-zero (and check is zero), atomically replace the file
 *        (temp file + rename); return 0.
 * json: emit a schema_version 1 object to stdout:
 *         {"schema_version":1,"command":"fix","ok":bool,"changed":bool,
 *          "rule":"...","files":[{"path":"...","changed":bool}]}
 *
 * Returns 0 on success/unchanged, 1 when a checked file would change or a
 * source diagnostic was produced, and 2 on I/O or usage errors (including an
 * unknown rule). */
int lang_fix_file(const char *path, const char *rule, int check, int write,
                  int json);

#endif /* LANG_TOOLS_FIX_H */
