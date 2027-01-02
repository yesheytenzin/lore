/* Test harness: emit a relocatable shared-runtime object for one backend.
 *
 * Usage: shared_obj_harness <direct|fast|arm64> <src.lore> <out.o>
 *
 * Parses/checks/lowers the source through the normal frontend+IR pipeline,
 * then calls the backend's *_emit_object_runtime() entry point with
 * include_startup=1 and shared_runtime=1.  The Python test inspects the
 * resulting ET_REL symbol table to verify direct lang_rt_* references and
 * the absence of duplicate inline helper definitions.
 */
#include "backend/arm64_direct.h"
#include "backend/direct_x64.h"
#include "backend/fast_dev.h"
#include "backend/riscv64_direct.h"
#include "frontend/frontend.h"
#include "ir/ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_text(const char *path, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return NULL;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return NULL;
  }
  long n = ftell(f);
  if (n < 0 || fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return NULL;
  }
  char *buf = (char *)malloc((size_t)n + 1u);
  if (buf == NULL) {
    fclose(f);
    return NULL;
  }
  if (n > 0 && fread(buf, 1u, (size_t)n, f) != (size_t)n) {
    free(buf);
    fclose(f);
    return NULL;
  }
  fclose(f);
  buf[n] = '\0';
  *out_len = (size_t)n;
  return buf;
}

int main(int argc, char **argv) {
  if (argc != 4) {
    fprintf(stderr,
            "usage: %s <direct|fast|arm64|riscv64> <src.lore> <out.o>\n",
            argv[0]);
    return 2;
  }
  size_t src_len = 0;
  char *src = read_text(argv[2], &src_len);
  if (src == NULL) {
    fprintf(stderr, "cannot read %s\n", argv[2]);
    return 2;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  LangModule *mod = NULL;
  if (lang_parse_source("<harness>", src, src_len, &mod, &diag) != 0) {
    fprintf(stderr, "parse failed: %s\n", diag.message);
    free(src);
    return 1;
  }
  if (lang_ir_inject_builtins(mod) != 0) {
    fprintf(stderr, "builtin injection failed\n");
    lang_module_free(mod);
    free(src);
    return 1;
  }
  if (lang_check_module(mod, &diag) != 0) {
    fprintf(stderr, "check failed: %s\n", diag.message);
    lang_module_free(mod);
    free(src);
    return 1;
  }
  LangIrModule *irm = NULL;
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  if (lang_ir_lower_module(mod, src, src_len, &irm, &issues) != 0) {
    fprintf(stderr, "lowering failed\n");
    lang_ir_issues_free(&issues);
    lang_module_free(mod);
    free(src);
    return 1;
  }
  uint8_t *buf = NULL;
  size_t len = 0;
  int rc = 1;
  if (strcmp(argv[1], "direct") == 0) {
    rc = direct_x64_emit_object_runtime(irm, 1, 1, &buf, &len, &issues);
  } else if (strcmp(argv[1], "fast") == 0) {
    rc = fast_dev_emit_object_runtime(irm, 1, 1, &buf, &len, &issues);
  } else if (strcmp(argv[1], "arm64") == 0) {
    rc = direct_arm64_emit_object_runtime(irm, 1, 1, &buf, &len, &issues);
  } else if (strcmp(argv[1], "riscv64") == 0) {
    rc = direct_riscv64_emit_object_runtime(irm, 1, 1, &buf, &len, &issues);
  } else {
    fprintf(stderr, "unknown backend '%s'\n", argv[1]);
    rc = 2;
  }
  if (rc != 0) {
    fprintf(stderr, "object emission failed (rc=%d, issues=%zu)\n", rc,
            issues.count);
    for (size_t i = 0; i < issues.count; i++) {
      if (issues.items[i].message[0] != '\0') {
        fprintf(stderr, "  %s\n", issues.items[i].message);
      }
    }
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    lang_module_free(mod);
    free(src);
    return 1;
  }
  FILE *out = fopen(argv[3], "wb");
  if (out == NULL) {
    fprintf(stderr, "cannot create %s\n", argv[3]);
    if (strcmp(argv[1], "fast") == 0) {
      fast_dev_free(buf);
    } else if (strcmp(argv[1], "arm64") == 0) {
      direct_arm64_free(buf);
    } else if (strcmp(argv[1], "riscv64") == 0) {
      direct_riscv64_free(buf);
    } else {
      direct_x64_free(buf);
    }
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    lang_module_free(mod);
    free(src);
    return 2;
  }
  int wrc = 0;
  if (len > 0 && fwrite(buf, 1u, len, out) != len) {
    wrc = 2;
  }
  if (fclose(out) != 0) {
    wrc = 2;
  }
  if (strcmp(argv[1], "fast") == 0) {
    fast_dev_free(buf);
  } else if (strcmp(argv[1], "arm64") == 0) {
    direct_arm64_free(buf);
  } else if (strcmp(argv[1], "riscv64") == 0) {
    direct_riscv64_free(buf);
  } else {
    direct_x64_free(buf);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  lang_module_free(mod);
  free(src);
  return wrc;
}
