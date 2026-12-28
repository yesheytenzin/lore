#include "frontend.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

void lang_diag_print(FILE *out, const LangDiag *d, const char *src,
                     size_t src_len, int json) {
  if (json) {
    lang_diag_render_json(out, d);
  } else {
    lang_diag_render_human(out, d, src, src_len);
  }
}

int lang_lex_all(const char *src, size_t len, const char *path,
                 LangToken **out_tokens, size_t *out_count,
                 LangDiag *out_diag) {
  return lang_lex_buffer(src, len, path, out_tokens, out_count, out_diag);
}

/* Returns 0 on success, -1 on I/O error, -2 when larger than the hard file
 * size limit. */
static int read_whole_file(const char *path, char **out_buf,
                           size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return -1;
  }
  if ((unsigned long long)sz > (unsigned long long)LANG_MAX_FILE_SIZE) {
    fclose(f);
    return -2;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  size_t got = 0;
  if (len > 0) {
    got = fread(buf, 1, len, f);
  }
  if (got != len || ferror(f)) {
    free(buf);
    fclose(f);
    return -1;
  }
  fclose(f);
  buf[len] = '\0';
  *out_buf = buf;
  *out_len = len;
  return 0;
}

static void set_io_diag_size(LangDiag *diag, const char *path) {
  LangDiag local;
  LangDiag *d = diag != NULL ? diag : &local;
  lang_diag_init(d);
  LangSpan sp;
  memset(&sp, 0, sizeof(sp));
  sp.line = 1;
  sp.column = 1;
  sp.end_line = 1;
  sp.end_column = 2;
  (void)lang_diag_set(d, "E0001", path, sp,
                      "file exceeds maximum size (256 MiB)");
}

int lang_check_source(const char *path, const char *src, size_t len,
                      LangDiag *out_diag) {
  LangDiag local_diag;
  LangDiag *diag = out_diag != NULL ? out_diag : &local_diag;
  lang_diag_init(diag);
  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  if (lang_lex_buffer(src, len, path, &tokens, &n_tokens, diag) != 0) {
    return 1;
  }
  LangModule *mod = NULL;
  if (lang_parse_tokens(path, src, tokens, n_tokens, &mod, diag) != 0) {
    lang_tokens_free(tokens);
    return 1;
  }
  lang_tokens_free(tokens);
  int rc = lang_check_module(mod, diag);
  lang_module_free(mod);
  return rc;
}

int lang_parse_file(const char *path, LangModule **out_module,
                    LangDiag *out_diag) {
  LangDiag local_diag;
  LangDiag *diag = out_diag != NULL ? out_diag : &local_diag;
  lang_diag_init(diag);
  if (out_module != NULL) {
    *out_module = NULL;
  }
  if (path == NULL) {
    return 2;
  }
  char *buf = NULL;
  size_t len = 0;
  int rr = read_whole_file(path, &buf, &len);
  if (rr == -2) {
    set_io_diag_size(diag, path);
    return 1;
  }
  if (rr != 0) {
    return 2;
  }
  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  if (lang_lex_buffer(buf, len, path, &tokens, &n_tokens, diag) != 0) {
    free(buf);
    return 1;
  }
  int rc = lang_parse_tokens(path, buf, tokens, n_tokens, out_module, diag);
  lang_tokens_free(tokens);
  free(buf);
  return rc;
}

static int check_buffer_to_diag(const char *path, const char *buf, size_t len,
                                LangDiag *diag) {
  LangToken *tokens = NULL;
  size_t n_tokens = 0;
  if (lang_lex_buffer(buf, len, path, &tokens, &n_tokens, diag) != 0) {
    return 1;
  }
  LangModule *mod = NULL;
  if (lang_parse_tokens(path, buf, tokens, n_tokens, &mod, diag) != 0) {
    lang_tokens_free(tokens);
    return 1;
  }
  lang_tokens_free(tokens);
  int rc = lang_check_module(mod, diag);
  lang_module_free(mod);
  return rc;
}

int lang_check_file(const char *path, int json) {
  if (path == NULL) {
    fprintf(stderr, "lang: error: missing input file\n");
    return 2;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  char *buf = NULL;
  size_t len = 0;
  int rr = read_whole_file(path, &buf, &len);
  if (rr == -2) {
    set_io_diag_size(&diag, path);
    if (json) {
      lang_diag_render_json(stdout, &diag);
    } else {
      lang_diag_render_human(stderr, &diag, NULL, 0);
    }
    return 1;
  }
  if (rr != 0) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(errno));
    return 2;
  }
  int rc = check_buffer_to_diag(path, buf, len, &diag);
  if (rc == 0) {
    if (json) {
      lang_diag_render_json(stdout, &diag);
    }
  } else if (json) {
    lang_diag_render_json(stdout, &diag);
  } else {
    lang_diag_render_human(stderr, &diag, buf, len);
  }
  free(buf);
  return rc;
}
