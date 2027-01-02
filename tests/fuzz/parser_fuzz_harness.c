/* Deterministic parser fuzz harness for internal C parsers.
 *
 * Each invocation parses one bounded input file through one target and
 * reports a stable single line:
 *   status=accept code=none
 *   status=reject code=E0001
 * APIs without a diagnostic channel report code=none; the Python runner
 * verifies that any reported E/R/W code is registered and that malformed
 * regression cases are rejected.
 *
 * Build with ASan/UBSan by the Python driver (tests/fuzz/run_parser_fuzz.py).
 */
#include "build/link_pipeline.h"
#include "backend/dwarf_info.h"
#include "backend/dwarf_line.h"
#include "check/ownership.h"
#include "frontend/frontend.h"
#include "ir/profile.h"
#include "lsp/json.h"
#include "pkg/pkg.h"
#include "pkg/pkg_internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FUZZ_MAX_INPUT (1024u * 1024u)

static int read_file(const char *path, uint8_t **out, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0 || (unsigned long)sz > FUZZ_MAX_INPUT) {
    fclose(f);
    errno = EFBIG;
    return -1;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return -1;
  }
  size_t n = (size_t)sz;
  uint8_t *buf = (uint8_t *)malloc(n + 1u);
  if (buf == NULL) {
    fclose(f);
    return -1;
  }
  if (n > 0u && fread(buf, 1u, n, f) != n) {
    free(buf);
    fclose(f);
    return -1;
  }
  buf[n] = 0u;
  if (fclose(f) != 0) {
    free(buf);
    return -1;
  }
  *out = buf;
  *out_len = n;
  return 0;
}

static int write_file(const char *path, const uint8_t *buf, size_t len) {
  FILE *f = fopen(path, "wb");
  if (f == NULL) {
    return -1;
  }
  size_t n = len > 0u ? fwrite(buf, 1u, len, f) : 0u;
  if (n != len || fclose(f) != 0) {
    return -1;
  }
  return 0;
}

static void report(const char *status, const char *code) {
  printf("status=%s code=%s\n", status, code != NULL ? code : "none");
}

static void ignore_diagnostic(void *user_data, const LangLinkDiagnostic *diag) {
  (void)user_data;
  (void)diag;
}

static void report_diag(int rc, const LangDiag *diag) {
  if (rc == 0) {
    report("accept", "none");
    return;
  }
  if (diag != NULL && diag->has_error) {
    report("reject", diag->code);
  } else {
    report("reject", "none");
  }
}

static int target_lexer(const uint8_t *buf, size_t len) {
  LangDiag diag;
  lang_diag_init(&diag);
  LangToken *tokens = NULL;
  size_t n = 0;
  int rc = lang_lex_all((const char *)buf, len, "fuzz.lore", &tokens, &n,
                        &diag);
  if (tokens != NULL) {
    lang_tokens_free(tokens);
  }
  if (rc != 0 && rc != 1) {
    return 2;
  }
  report_diag(rc, &diag);
  return 0;
}

static int target_parser(const uint8_t *buf, size_t len) {
  LangDiag diag;
  lang_diag_init(&diag);
  LangModule *mod = NULL;
  int rc = lang_parse_source("fuzz.lore", (const char *)buf, len, &mod, &diag);
  if (mod != NULL) {
    lang_module_free(mod);
  }
  if (rc != 0 && rc != 1) {
    return 2;
  }
  report_diag(rc, &diag);
  return 0;
}

static int target_frontend(const uint8_t *buf, size_t len) {
  LangDiag diag;
  lang_diag_init(&diag);
  int rc = lang_check_source("fuzz.lore", (const char *)buf, len, &diag);
  if (rc != 0 && rc != 1) {
    return 2;
  }
  report_diag(rc, &diag);
  return 0;
}

static int target_ownership(const uint8_t *buf, size_t len) {
  LangOwnResult res;
  int rc = lang_own_check_source("fuzz.lore", (const char *)buf, len, &res);
  if (rc == 0) {
    report("accept", "none");
  } else if (rc == 1 && res.count > 0u) {
    report("reject", res.diags[0].code);
  } else {
    return 2;
  }
  return 0;
}

static int target_ir_profile(const char *input_path) {
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrProfile *prof = NULL;
  int rc = lang_ir_profile_parse_file(input_path, &prof, &issues);
  if (rc == 0 && prof != NULL) {
    report("accept", "none");
  } else {
    const char *code = issues.count > 0u ? issues.items[0].code : "none";
    report("reject", code);
  }
  lang_ir_profile_free(prof);
  lang_ir_issues_free(&issues);
  return 0;
}

static int target_json(const uint8_t *buf, size_t len) {
  JsonValue *v = NULL;
  if (json_parse((const char *)buf, len, &v) != 0 || v == NULL) {
    json_free(v);
    report("reject", "none");
    return 0;
  }
  StrBuf sb;
  sb_init(&sb);
  (void)json_write_value(&sb, v);
  sb_free(&sb);
  json_free(v);
  report("accept", "none");
  return 0;
}

static int target_link_elf(const uint8_t *buf, size_t len) {
  LangLinkOptions opts;
  lang_link_options_init(&opts);
  opts.output_kind = LANG_LINK_OUTPUT_RELOCATABLE;
  opts.on_diagnostic = ignore_diagnostic;
  LangLinkInput in;
  in.data = buf;
  in.size = len;
  in.name = "fuzz.o";
  uint8_t *out = NULL;
  size_t out_len = 0u;
  int rc = lang_link_objects(&in, 1u, &opts, &out, &out_len);
  lang_link_free(out);
  if (rc == LANG_LINK_OK) {
    report("accept", "none");
  } else {
    report("reject", lang_link_error_name(rc));
  }
  return 0;
}

static int target_link_script(const uint8_t *buf, size_t len,
                              const char *tmpdir, const uint8_t *aux,
                              size_t aux_len) {
  if (tmpdir == NULL || aux == NULL) {
    fprintf(stderr, "parser_fuzz_harness: link-script requires --tmpdir and "
                    "--aux\n");
    return 2;
  }
  char path[1024];
  int n = snprintf(path, sizeof(path), "%s/fuzz.ld", tmpdir);
  if (n <= 0 || (size_t)n >= sizeof(path)) {
    return 2;
  }
  if (write_file(path, buf, len) != 0) {
    fprintf(stderr, "parser_fuzz_harness: cannot write script: %s\n",
            strerror(errno));
    return 2;
  }
  LangLinkOptions opts;
  lang_link_options_init(&opts);
  opts.linker_script_path = path;
  opts.on_diagnostic = ignore_diagnostic;
  LangLinkInput in;
  in.data = aux;
  in.size = aux_len;
  in.name = "aux.o";
  uint8_t *out = NULL;
  size_t out_len = 0u;
  int rc = lang_link_objects(&in, 1u, &opts, &out, &out_len);
  lang_link_free(out);
  if (rc == LANG_LINK_OK) {
    report("accept", "none");
  } else {
    report("reject", lang_link_error_name(rc));
  }
  return 0;
}

static int target_dwarf_eh(const uint8_t *buf, size_t len) {
  uint8_t *out = NULL;
  size_t out_len = 0u;
  int rc = dwarf_eh_frame_hdr_build(buf, len, 0x4000u, 0x2000u, &out,
                                    &out_len);
  dwarf_info_free_buffer(out);
  report(rc == 0 ? "accept" : "reject", "none");
  return 0;
}

static int target_dwarf_line(const uint8_t *buf, size_t len) {
  DwarfRelocList list;
  memset(&list, 0, sizeof(list));
  int rc = dwarf_line_collect_relocs(buf, len, &list);
  free(list.v);
  report(rc == 0 ? "accept" : "reject", "none");
  return 0;
}

static int target_dwarf_path(const uint8_t *buf, size_t len) {
  char *path = (char *)malloc(len + 1u);
  char *norm = (char *)malloc(len + 1u);
  if (path == NULL || norm == NULL) {
    free(path);
    free(norm);
    return 2;
  }
  memcpy(path, buf, len);
  path[len] = '\0';
  int rc = dwarf_line_normalize_path(path, norm, len + 1u);
  if (rc == 0) {
    DwarfLineBuilder *b = NULL;
    if (dwarf_line_builder_new(NULL, &b) != 0 || b == NULL) {
      free(path);
      free(norm);
      return 2;
    }
    uint32_t handle = 0u;
    rc = dwarf_line_add_file(b, path, &handle);
    dwarf_line_builder_free(b);
  }
  free(path);
  free(norm);
  report(rc == 0 ? "accept" : "reject", "none");
  return 0;
}

static int target_pkg_manifest(const uint8_t *buf, size_t len,
                               const char *tmpdir) {
  if (tmpdir == NULL) {
    fprintf(stderr, "parser_fuzz_harness: pkg-manifest requires --tmpdir\n");
    return 2;
  }
  char path[1024];
  int n = snprintf(path, sizeof(path), "%s/lang.toml", tmpdir);
  if (n <= 0 || (size_t)n >= sizeof(path)) {
    return 2;
  }
  if (write_file(path, buf, len) != 0) {
    fprintf(stderr, "parser_fuzz_harness: cannot write manifest: %s\n",
            strerror(errno));
    return 2;
  }
  LangManifest m;
  char err[PKG_ERR_MAX];
  err[0] = '\0';
  int rc = lang_manifest_load(tmpdir, &m, err, sizeof(err));
  if (rc == 0) {
    lang_manifest_free(&m);
    report("accept", "none");
  } else {
    report("reject", strncmp(err, "E0345:", 6) == 0 ? "E0345" : "none");
  }
  return 0;
}

static int target_pkg_lock(const uint8_t *buf, size_t len,
                           const char *tmpdir) {
  if (tmpdir == NULL) {
    fprintf(stderr, "parser_fuzz_harness: pkg-lock requires --tmpdir\n");
    return 2;
  }
  char path[1024];
  int n = snprintf(path, sizeof(path), "%s/lang.lock", tmpdir);
  if (n <= 0 || (size_t)n >= sizeof(path)) {
    return 2;
  }
  if (write_file(path, buf, len) != 0) {
    fprintf(stderr, "parser_fuzz_harness: cannot write lockfile: %s\n",
            strerror(errno));
    return 2;
  }
  char commit[128], tree[128], version[128], err[PKG_ERR_MAX];
  commit[0] = tree[0] = version[0] = err[0] = '\0';
  int git_found = pkg_lock_lookup_git(tmpdir, "dep", "file:///repo",
                                      "branch", "main", "", commit, tree, err,
                                      sizeof(err));
  int reg_found = pkg_lock_lookup_registry(tmpdir, "dep", "default", version,
                                           sizeof(version), tree, err,
                                           sizeof(err));
  report((git_found || reg_found) ? "accept" : "reject", "none");
  return 0;
}

static int target_pkg_path(const uint8_t *buf, size_t len) {
  char *path = (char *)malloc(len + 1u);
  char *out = (char *)malloc(len + 1u);
  char *member = (char *)malloc(len + 1u);
  if (path == NULL || out == NULL || member == NULL) {
    free(path);
    free(out);
    free(member);
    return 2;
  }
  memcpy(path, buf, len);
  path[len] = '\0';
  int rc1 = pkg_normalize_rel(path, out, len + 1u, 1);
  int rc2 = pkg_normalize_member_pattern(path, member, len + 1u);
  free(path);
  free(out);
  free(member);
  report((rc1 != 0 || rc2 != 0) ? "accept" : "reject", "none");
  return 0;
}

int main(int argc, char **argv) {
  const char *target = NULL;
  const char *input = NULL;
  const char *aux = NULL;
  const char *tmpdir = NULL;
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
      target = argv[++i];
    } else if (strcmp(argv[i], "--input") == 0 && i + 1 < argc) {
      input = argv[++i];
    } else if (strcmp(argv[i], "--aux") == 0 && i + 1 < argc) {
      aux = argv[++i];
    } else if (strcmp(argv[i], "--tmpdir") == 0 && i + 1 < argc) {
      tmpdir = argv[++i];
    } else {
      fprintf(stderr, "parser_fuzz_harness: unknown argument '%s'\n",
              argv[i]);
      return 2;
    }
  }
  if (target == NULL || input == NULL) {
    fprintf(stderr, "usage: parser_fuzz_harness --target T --input FILE "
                    "[--aux FILE] [--tmpdir DIR]\n");
    return 2;
  }
  uint8_t *buf = NULL;
  size_t len = 0u;
  if (read_file(input, &buf, &len) != 0) {
    fprintf(stderr, "parser_fuzz_harness: cannot read %s: %s\n", input,
            strerror(errno));
    return 2;
  }
  int rc = 1;
  if (strcmp(target, "lexer") == 0) {
    rc = target_lexer(buf, len);
  } else if (strcmp(target, "parser") == 0) {
    rc = target_parser(buf, len);
  } else if (strcmp(target, "frontend") == 0) {
    rc = target_frontend(buf, len);
  } else if (strcmp(target, "ownership") == 0) {
    rc = target_ownership(buf, len);
  } else if (strcmp(target, "ir-profile") == 0) {
    rc = target_ir_profile(input);
  } else if (strcmp(target, "json") == 0) {
    rc = target_json(buf, len);
  } else if (strcmp(target, "link-elf") == 0) {
    rc = target_link_elf(buf, len);
  } else if (strcmp(target, "link-script") == 0) {
    uint8_t *aux_buf = NULL;
    size_t aux_len = 0u;
    if (aux != NULL && read_file(aux, &aux_buf, &aux_len) == 0) {
      rc = target_link_script(buf, len, tmpdir, aux_buf, aux_len);
      free(aux_buf);
    } else if (aux != NULL) {
      fprintf(stderr, "parser_fuzz_harness: cannot read aux %s: %s\n", aux,
              strerror(errno));
      rc = 2;
    } else {
      rc = target_link_script(buf, len, tmpdir, NULL, 0u);
    }
  } else if (strcmp(target, "dwarf-eh") == 0) {
    rc = target_dwarf_eh(buf, len);
  } else if (strcmp(target, "dwarf-line") == 0) {
    rc = target_dwarf_line(buf, len);
  } else if (strcmp(target, "dwarf-path") == 0) {
    rc = target_dwarf_path(buf, len);
  } else if (strcmp(target, "pkg-manifest") == 0) {
    rc = target_pkg_manifest(buf, len, tmpdir);
  } else if (strcmp(target, "pkg-lock") == 0) {
    rc = target_pkg_lock(buf, len, tmpdir);
  } else if (strcmp(target, "pkg-path") == 0) {
    rc = target_pkg_path(buf, len);
  } else {
    fprintf(stderr, "parser_fuzz_harness: unknown target '%s'\n", target);
    rc = 2;
  }
  free(buf);
  return rc;
}
