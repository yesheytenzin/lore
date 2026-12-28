#ifndef LANG_VERIFY_VERIFY_H
#define LANG_VERIFY_VERIFY_H

#include <stddef.h>
#include <stdint.h>

/* Contract / refinement verifier (`lang verify`) for the Lang scaffold.
 *
 * Obligations are collected from:
 *   - function `requires`, `ensures`, `invariant`, `decreases` clauses
 *     (structured LangContractClause nodes in the AST);
 *   - `type T = Base where pred;` refinement predicates. The frontend parser
 *     parses and then discards the predicate expression, so the predicate
 *     source text is recovered from the item span using the lexer and parsed
 *     by a small dedicated expression parser inside the verifier.
 *
 * Statuses:
 *   proved           - the interval/abstract analysis shows the clause always
 *                      holds (requires: holds for every input; ensures: holds
 *                      on every return path; refinement: tautology over Base).
 *   runtime-checked  - well-formed, undecided; a runtime check is available
 *                      in debug/test builds and kept.
 *   unproved         - the clause could not be analysed (unsupported/malformed
 *                      predicate, unsupported contract form) or policy could
 *                      not discharge it. Counted as a failure.
 *   failed           - the analysis definitely shows a violation (for example
 *                      `requires 1 == 2`, or an `ensures` known false on a
 *                      return path). Counted as a failure.
 *   waived           - a matching obligation ID was listed in the JSON waiver
 *                      file passed as waivers_path (map id -> reason string).
 *                      Waived obligations are not counted as failures.
 *
 * Exit/return codes: 0 when there are no failed/unproved obligations (all
 * proved, runtime-checked or waived), 1 when at least one obligation is
 * failed/unproved or the source has a lex/parse/sema diagnostic, 2 on
 * I/O or usage errors (unreadable file, malformed waiver file, etc.).
 */

typedef struct LangVerifyObligation {
  char id[256];
  char kind[24];    /* requires | ensures | refinement | invariant | decreases */
  char status[24];  /* proved | runtime-checked | unproved | failed | waived */
  char subject[128]; /* function or type name */
  char file[512];
  uint32_t line;
  uint32_t column;
  char message[256];
} LangVerifyObligation;

typedef struct LangVerifyReport {
  LangVerifyObligation *obligations;
  size_t count;
  size_t proved;
  size_t runtime_checked;
  size_t unproved;
  size_t failed;
  size_t waived;
  int ok;
} LangVerifyReport;

/* Verify a source file. `json` prints the schema_version 1 JSON report to
 * stdout; otherwise a human report goes to stderr. `list` requests the full
 * obligation table (without it only non-proved entries and the summary are
 * shown, though JSON always includes every obligation). waivers_path may be
 * NULL; when set it names a JSON object mapping obligation id to a reason
 * string. Returns 0/1/2 as documented above. */
int lang_verify_file(const char *path, int json, int list);
int lang_verify_file_ex(const char *path, int json, int list,
                        const char *waivers_path);
int lang_verify_source(const char *path, const char *src, size_t len, int json,
                       int list, const char *waivers_path);

/* Collect only, without rendering. On source diagnostics returns 1 and leaves
 * a zeroed report; on I/O/waiver errors returns 2. Free with
 * lang_verify_report_free. */
int lang_verify_collect(const char *path, const char *waivers_path,
                        LangVerifyReport *out_report);
int lang_verify_collect_source(const char *path, const char *src, size_t len,
                               const char *waivers_path,
                               LangVerifyReport *out_report);
void lang_verify_report_free(LangVerifyReport *report);

#endif /* LANG_VERIFY_VERIFY_H */
