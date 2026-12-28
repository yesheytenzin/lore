#ifndef LANG_FRONTEND_DIAG_H
#define LANG_FRONTEND_DIAG_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Source span shared by all frontend phases.
 *
 * line/column are 1-based; column counts Unicode scalar values (the lexer
 * validates UTF-8 first). end_line/end_column are exclusive. offset/length
 * are byte offsets into the original source buffer. */
typedef struct LangSpan {
  uint32_t line;
  uint32_t column;
  uint32_t end_line;
  uint32_t end_column;
  uint32_t offset;
  uint32_t length;
} LangSpan;

#define LANG_DIAG_MAX_MESSAGE 256
#define LANG_DIAG_MAX_FILE 512

/* A single diagnostic. The frontend reports at most one error per run
 * (first error wins, deterministically). */
typedef struct LangDiag {
  int has_error;
  char code[8];
  char message[LANG_DIAG_MAX_MESSAGE];
  char file[LANG_DIAG_MAX_FILE];
  LangSpan span;
} LangDiag;

void lang_diag_init(LangDiag *d);
/* Set d to the given diagnostic if it does not already hold an error.
 * Returns 1 when stored, 0 when d already had an error (first wins). */
int lang_diag_set(LangDiag *d, const char *code, const char *path,
                  LangSpan span, const char *fmt, ...);
/* Human rendering:
 *   path:line:col: error: message [E####]
 *     <source line>
 *     <caret>
 * If src is NULL/empty only the first line is printed. */
void lang_diag_render_human(FILE *out, const LangDiag *d, const char *src,
                            size_t src_len);
/* Render the complete JSON document (schema_version 1) to out:
 *   {"schema_version":1,"diagnostics":[...]} */
void lang_diag_render_json(FILE *out, const LangDiag *d);

#endif /* LANG_FRONTEND_DIAG_H */
