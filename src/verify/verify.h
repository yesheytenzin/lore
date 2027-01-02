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
 *   - `unchecked "reason" [requires cond] { ... }` blocks and
 *     `unchecked "reason" [requires cond] impl ...` opt-ins. Unchecked
 *     blocks record their precondition (runtime-checked when undecided);
 *     unchecked impls have no runtime check point so undecided or missing
 *     preconditions remain unproved until waived via --waivers.
 *   - call-site obligations for callee `requires` clauses (arguments
 *     substituted for callee parameters). Callee `ensures` clauses are
 *     propagated into the caller environment for direct call bindings and
 *     direct call returns.
 *
 * The solver is bounded and deterministic: interval/constant evaluation,
 * exact linear Fourier-Motzkin refutation over a bounded integer constraint
 * set, and bounded boolean DNF splitting. Anything outside the supported
 * fragment remains runtime-checked/unproved (never proved), and syntactically
 * unsupported or malformed formulas fail closed with registered E0353 and an
 * unproved obligation.
 *
 * Statuses:
 *   proved           - the interval/linear/boolean analysis shows the clause
 *                      always holds under the assumptions and argument domain.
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
 * Exit/return codes: 0 when there are no failed/unproved obligations and no
 * E0353 formula diagnostics (all proved, runtime-checked or waived), 1 when
 * at least one obligation is failed/unproved or the source has a lex/parse/
 * sema/formula diagnostic, 2 on I/O or usage errors (unreadable file,
 * malformed waiver file, etc.).
 */

typedef struct LangVerifyObligation {
  char id[256];
  char kind[24];    /* requires | ensures | refinement | invariant | decreases |
                       unchecked */
  char status[24];  /* proved | runtime-checked | unproved | failed | waived */
  char subject[128]; /* function, type, or callee name */
  char file[512];
  uint32_t line;
  uint32_t column;
  char message[256];
  char formula[512];       /* normalized clause formula */
  char solver[32];         /* interval | linear-dnf | residual | waiver | ... */
  char receipt[160];       /* deterministic method/verdict receipt */
  char waiver_reason[256]; /* non-empty only when status == waived */
} LangVerifyObligation;

typedef struct LangVerifyDiagnostic {
  char code[8];
  char file[512];
  uint32_t line;
  uint32_t column;
  uint32_t end_line;
  uint32_t end_column;
  char message[256];
} LangVerifyDiagnostic;

typedef struct LangVerifyReport {
  LangVerifyObligation *obligations;
  size_t count;
  size_t proved;
  size_t runtime_checked;
  size_t unproved;
  size_t failed;
  size_t waived;
  LangVerifyDiagnostic *diagnostics;
  size_t diagnostic_count;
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
 * a zeroed report; on I/O/waiver errors returns 2. Formula diagnostics are
 * included in the report and force `ok == 0`. Free with
 * lang_verify_report_free. */
int lang_verify_collect(const char *path, const char *waivers_path,
                        LangVerifyReport *out_report);
int lang_verify_collect_source(const char *path, const char *src, size_t len,
                               const char *waivers_path,
                               LangVerifyReport *out_report);
void lang_verify_report_free(LangVerifyReport *report);

#endif /* LANG_VERIFY_VERIFY_H */
