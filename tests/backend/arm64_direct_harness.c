/* Test harness for the direct AArch64 backend.
 *
 * Usage:
 *   arm64_direct_harness emit-ir  <in.lore> [opt]
 *   arm64_direct_harness emit-asm <in.lore> [opt]
 *   arm64_direct_harness emit-obj <in.lore> <out.o> [opt]
 *   arm64_direct_harness emit-exe <in.lore> <out> [opt]
 */
#include "backend/arm64_direct.h"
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
  lang_ir_module_set_source_path(irm, path);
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

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr,
            "usage: arm64_direct_harness emit-ir|emit-asm <in> [opt] | "
            "emit-obj|emit-exe <in> <out> [opt]\n");
    return 2;
  }
  const char *cmd = argv[1];
  const char *in = argv[2];
  int opt = 0;
  const char *out_path = NULL;
  if (strcmp(cmd, "emit-ir") == 0 || strcmp(cmd, "emit-asm") == 0) {
    if (argc >= 4) {
      opt = atoi(argv[3]);
    }
  } else if (strcmp(cmd, "emit-obj") == 0 || strcmp(cmd, "emit-exe") == 0) {
    if (argc < 4) {
      return 2;
    }
    out_path = argv[3];
    if (argc >= 5) {
      opt = atoi(argv[4]);
    }
  } else {
    fprintf(stderr, "harness: unknown command '%s'\n", cmd);
    return 2;
  }
  LangIrModule *irm = NULL;
  int rc = compile_ir(in, opt, &irm);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int erc = 0;
  if (strcmp(cmd, "emit-ir") == 0) {
    erc = lang_ir_emit_text(irm, stdout) != 0 ? 1 : 0;
  } else if (strcmp(cmd, "emit-asm") == 0) {
    erc = direct_arm64_emit_asm(irm, stdout, &issues);
  } else if (strcmp(cmd, "emit-obj") == 0) {
    uint8_t *buf = NULL;
    size_t len = 0;
    erc = direct_arm64_emit_object(irm, &buf, &len, &issues);
    if (erc == 0) {
      erc = write_file(out_path, buf, len);
    }
    direct_arm64_free(buf);
  } else {
    uint8_t *buf = NULL;
    size_t len = 0;
    erc = direct_arm64_emit_executable(irm, &buf, &len, &issues);
    if (erc == 0) {
      erc = write_file(out_path, buf, len);
    }
    direct_arm64_free(buf);
  }
  if (erc != 0) {
    lang_ir_issues_print(stderr, &issues, in, 0);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc != 0 ? 1 : 0;
}
