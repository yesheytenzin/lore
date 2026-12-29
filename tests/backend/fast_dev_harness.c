/* Test harness for the copy-and-patch fast development x86-64 backend.
 *
 * Usage:
 *   fast_dev_harness emit-fast   <in.lore> <out> [opt]
 *   fast_dev_harness emit-direct <in.lore> <out> [opt]
 *   fast_dev_harness emit-both   <in.lore> <fast-out> <direct-out> [opt]
 *   fast_dev_harness stats       <in.lore> [opt]
 *   fast_dev_harness templates
 */
#include "backend/direct_x64.h"
#include "backend/fast_dev.h"
#include "frontend/diag.h"
#include "frontend/frontend.h"
#include "frontend/loader.h"
#include "ir/ir.h"
#include "ir/optimize.h"
#include "ir/verify.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int read_file(const char *path, char **out, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    fprintf(stderr, "harness: cannot open '%s'\n", path);
    return 1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return 1;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return 1;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return 1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return 1;
  }
  if (len > 0 && fread(buf, 1, len, f) != len) {
    free(buf);
    fclose(f);
    return 1;
  }
  fclose(f);
  buf[len] = '\0';
  *out = buf;
  *out_len = len;
  return 0;
}

static int write_file(const char *path, const uint8_t *data, size_t len) {
  FILE *f = fopen(path, "wb");
  if (f == NULL) {
    fprintf(stderr, "harness: cannot create '%s'\n", path);
    return 1;
  }
  if (len > 0 && fwrite(data, 1, len, f) != len) {
    fclose(f);
    return 1;
  }
  return fclose(f) == 0 ? 0 : 1;
}

static int compile_ir(const char *path, int opt, LangIrModule **out_ir) {
  *out_ir = NULL;
  char *src = NULL;
  size_t src_len = 0;
  if (read_file(path, &src, &src_len) != 0) {
    return 2;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  LangProgram *prog = NULL;
  if (lang_program_load_source(path, src, src_len, &prog, &diag) != 0) {
    lang_diag_render_human(stderr, &diag, src, src_len);
    free(src);
    return 1;
  }
  LangModule *mod = lang_program_module(prog);
  if (lang_ir_inject_builtins(mod) != 0) {
    fprintf(stderr, "harness: failed to inject builtins\n");
    lang_program_free(prog);
    free(src);
    return 1;
  }
  if (lang_check_module(mod, &diag) != 0) {
    lang_diag_render_human(stderr, &diag, src, src_len);
    lang_program_free(prog);
    free(src);
    return 1;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  if (lang_ir_lower_module(mod, src, src_len, &irm, &issues) != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
    lang_ir_issues_free(&issues);
    lang_program_free(prog);
    free(src);
    return 1;
  }
  lang_program_free(prog);
  free(src);
  lang_ir_issues_init(&issues);
  if (lang_ir_verify_module(irm, &issues) != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    return 1;
  }
  if (opt >= 1) {
    if (lang_ir_optimize_module(irm, opt, &issues) != 0) {
      lang_ir_issues_print(stderr, &issues, path, 0);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return 1;
    }
  }
  lang_ir_issues_free(&issues);
  *out_ir = irm;
  return 0;
}

static int emit_fast(LangIrModule *irm, const char *path) {
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  FastDevResult res;
  int rc = fast_dev_emit_result(irm, &res, &issues);
  if (rc == 0) {
    rc = write_file(path, res.image, res.len);
    fast_dev_free(res.image);
  }
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
  }
  lang_ir_issues_free(&issues);
  return rc;
}

static int emit_direct(LangIrModule *irm, const char *path) {
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  uint8_t *buf = NULL;
  size_t len = 0;
  int rc = direct_x64_emit_executable(irm, &buf, &len, &issues);
  if (rc == 0) {
    rc = write_file(path, buf, len);
  }
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
  }
  direct_x64_free(buf);
  lang_ir_issues_free(&issues);
  return rc;
}

static int print_stats(LangIrModule *irm, const char *path) {
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  FastDevResult res;
  int rc = fast_dev_emit_result(irm, &res, &issues);
  if (rc != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
    lang_ir_issues_free(&issues);
    return rc;
  }
  printf("templates=%zu\n", fast_dev_template_count());
  printf("template_copies=%zu\n", res.stats.template_copies);
  printf("patched_sites=%zu\n", res.stats.patched_sites);
  printf("code_bytes=%zu\n", res.stats.code_bytes);
  printf("data_bytes=%zu\n", res.stats.data_bytes);
  printf("image_bytes=%zu\n", res.stats.image_bytes);
  printf("functions=%zu\n", res.stats.functions);
  printf("labels=%zu\n", res.stats.labels);
  printf("call_sites=%zu\n", res.stats.call_sites);
  printf("trap_sites=%zu\n", res.stats.trap_sites);
  printf("entry_vaddr=%zu\n", res.entry_vaddr);
  printf("code_offset=%zu\n", res.code_offset);
  printf("data_offset=%zu\n", res.data_offset);
  fast_dev_free(res.image);
  lang_ir_issues_free(&issues);
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: fast_dev_harness templates | "
                    "stats <in.lore> [opt] | emit-fast <in.lore> <out> [opt] | "
                    "emit-direct <in.lore> <out> [opt] | "
                    "emit-both <in.lore> <fast-out> <direct-out> [opt]\n");
    return 2;
  }
  const char *cmd = argv[1];
  if (strcmp(cmd, "templates") == 0) {
    size_t n = fast_dev_template_count();
    for (size_t i = 0; i < n; i++) {
      const char *name = NULL;
      const uint8_t *bytes = NULL;
      size_t len = 0;
      if (fast_dev_template_info(i, &name, &bytes, &len) != 0 || name == NULL ||
          bytes == NULL) {
        fprintf(stderr, "harness: bad template %zu\n", i);
        return 1;
      }
      printf("%zu %s %zu", i, name, len);
      for (size_t k = 0; k < len; k++) {
        printf(" %02x", (unsigned)bytes[k]);
      }
      printf("\n");
    }
    return 0;
  }
  if (argc < 3) {
    fprintf(stderr, "harness: missing input path\n");
    return 2;
  }
  const char *in = argv[2];
  int opt = 0;
  if (strcmp(cmd, "stats") == 0) {
    if (argc >= 4) {
      opt = atoi(argv[3]);
    }
    LangIrModule *irm = NULL;
    int rc = compile_ir(in, opt, &irm);
    if (rc != 0) {
      return rc;
    }
    rc = print_stats(irm, in);
    lang_ir_module_free(irm);
    return rc;
  }
  if (strcmp(cmd, "emit-both") == 0) {
    if (argc < 5) {
      return 2;
    }
    if (argc >= 6) {
      opt = atoi(argv[5]);
    }
    LangIrModule *irm = NULL;
    int rc = compile_ir(in, opt, &irm);
    if (rc != 0) {
      return rc;
    }
    rc = emit_fast(irm, argv[3]);
    if (rc == 0) {
      rc = emit_direct(irm, argv[4]);
    }
    lang_ir_module_free(irm);
    return rc;
  }
  if (strcmp(cmd, "emit-fast") == 0 || strcmp(cmd, "emit-direct") == 0) {
    if (argc < 4) {
      return 2;
    }
    if (argc >= 5) {
      opt = atoi(argv[4]);
    }
    LangIrModule *irm = NULL;
    int rc = compile_ir(in, opt, &irm);
    if (rc != 0) {
      return rc;
    }
    rc = strcmp(cmd, "emit-fast") == 0 ? emit_fast(irm, argv[3])
                                       : emit_direct(irm, argv[3]);
    lang_ir_module_free(irm);
    return rc;
  }
  fprintf(stderr, "harness: unknown command '%s'\n", cmd);
  return 2;
}
