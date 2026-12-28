#include "diag.h"

#include <stdarg.h>
#include <string.h>

static void copy_str(char *dst, size_t cap, const char *src) {
  if (cap == 0) {
    return;
  }
  if (src == NULL) {
    src = "";
  }
  size_t n = strlen(src);
  if (n >= cap) {
    n = cap - 1;
  }
  memcpy(dst, src, n);
  dst[n] = '\0';
}

void lang_diag_init(LangDiag *d) {
  if (d == NULL) {
    return;
  }
  memset(d, 0, sizeof(*d));
}

int lang_diag_set(LangDiag *d, const char *code, const char *path,
                  LangSpan span, const char *fmt, ...) {
  if (d == NULL) {
    return 0;
  }
  if (d->has_error) {
    return 0;
  }
  d->has_error = 1;
  copy_str(d->code, sizeof(d->code), code);
  copy_str(d->file, sizeof(d->file), path != NULL ? path : "<input>");
  d->span = span;
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(d->message, sizeof(d->message), fmt, ap);
  va_end(ap);
  if (n < 0) {
    d->message[0] = '\0';
  } else if ((size_t)n >= sizeof(d->message)) {
    d->message[sizeof(d->message) - 1] = '\0';
  }
  return 1;
}

static void print_json_string(FILE *out, const char *s) {
  fputc('"', out);
  for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
    unsigned char c = *p;
    switch (c) {
      case '"':
        fputs("\\\"", out);
        break;
      case '\\':
        fputs("\\\\", out);
        break;
      case '\n':
        fputs("\\n", out);
        break;
      case '\r':
        fputs("\\r", out);
        break;
      case '\t':
        fputs("\\t", out);
        break;
      case '\b':
        fputs("\\b", out);
        break;
      case '\f':
        fputs("\\f", out);
        break;
      default:
        if (c < 0x20u) {
          fprintf(out, "\\u%04x", (unsigned)c);
        } else {
          fputc((int)c, out);
        }
        break;
    }
  }
  fputc('"', out);
}

void lang_diag_render_json(FILE *out, const LangDiag *d) {
  fputs("{\"schema_version\":1,\"diagnostics\":[", out);
  if (d != NULL && d->has_error) {
    fputs("{\"code\":", out);
    print_json_string(out, d->code);
    fputs(",\"message\":", out);
    print_json_string(out, d->message);
    fputs(",\"file\":", out);
    print_json_string(out, d->file);
    fprintf(out, ",\"line\":%lu,\"column\":%lu,\"end_line\":%lu,"
                 "\"end_column\":%lu,\"severity\":\"error\"}",
            (unsigned long)d->span.line, (unsigned long)d->span.column,
            (unsigned long)d->span.end_line,
            (unsigned long)d->span.end_column);
  }
  fputs("]}\n", out);
}

/* Return the byte range [start, end) of the 1-based source line, honoring
 * \n, \r\n and \r line endings. */
static void find_source_line(const char *src, size_t len, uint32_t line,
                             size_t *out_start, size_t *out_end) {
  size_t start = 0;
  size_t pos = 0;
  uint32_t cur = 1;
  while (cur < line && pos < len) {
    unsigned char c = (unsigned char)src[pos];
    pos++;
    if (c == '\r') {
      if (pos < len && src[pos] == '\n') {
        pos++;
      }
      cur++;
      start = pos;
    } else if (c == '\n') {
      cur++;
      start = pos;
    }
  }
  size_t end = start;
  while (end < len) {
    unsigned char c = (unsigned char)src[end];
    if (c == '\r' || c == '\n') {
      break;
    }
    end++;
  }
  *out_start = start;
  *out_end = end;
}

void lang_diag_render_human(FILE *out, const LangDiag *d, const char *src,
                            size_t src_len) {
  if (d == NULL || !d->has_error) {
    return;
  }
  const char *file = d->file[0] != '\0' ? d->file : "<input>";
  fprintf(out, "%s:%lu:%lu: error: %s [%s]\n", file,
          (unsigned long)d->span.line, (unsigned long)d->span.column,
          d->message, d->code);
  if (src == NULL || src_len == 0) {
    return;
  }
  size_t start = 0;
  size_t end = 0;
  find_source_line(src, src_len, d->span.line, &start, &end);
  if (start >= end || start >= src_len) {
    return;
  }
  size_t line_len = end - start;
  if (line_len > 1000) {
    line_len = 1000;
  }
  fputs("  ", out);
  fwrite(src + start, 1, line_len, out);
  fputc('\n', out);
  uint32_t col = d->span.column > 0 ? d->span.column - 1 : 0;
  if (col > 500) {
    col = 500;
  }
  fputs("  ", out);
  for (uint32_t i = 0; i < col; i++) {
    fputc(' ', out);
  }
  fputc('^', out);
  if (d->span.end_line == d->span.line && d->span.end_column > d->span.column) {
    uint32_t width = d->span.end_column - d->span.column;
    if (width > 200) {
      width = 200;
    }
    for (uint32_t i = 1; i < width; i++) {
      fputc('~', out);
    }
  }
  fputc('\n', out);
}
