#include "build/llvm_pipeline.h"
#include "build/build.h"

#include "codegen/emit_llvm.h"
#include "frontend/diag.h"
#include "frontend/loader.h"
#include "frontend/sema.h"
#include "ir/ir.h"
#include "ir/optimize.h"
#include "ir/verify.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Harness {
  LangLlvmPipelineOptions opts;
  const char *train_args[32];
  int train_argc;
  int json;
} Harness;

static void usage(void) {
  fprintf(stderr,
          "usage: test_llvm_pipeline build <in> <out> [options]\n"
          "       test_llvm_pipeline module <src.lore> <out> [options]\n"
          "       test_llvm_pipeline emit-ir <src.lore> <out.ll> [opt]\n"
          "       test_llvm_pipeline link <out> <input>... [options]\n"
          "options:\n"
          "  --opt=N --input=auto|source|ir --output=exe|obj|asm|ir\n"
          "  --lto --pgo=none|generate|use\n"
          "  --pgo-profile=P --pgo-raw=P --pgo-train --pgo-runs=N\n"
          "  --train-arg=A\n"
          "  --autofdo=P --bolt --bolt-profile=P --clang=P --profdata=P\n"
          "  --bolt-tool=P --runtime=P --lld=P --sysroot=P\n"
          "  --target=x86_64|aarch64\n"
          "  --seed=S --keep-temps --verbose --json\n");
}

static const char *match_prefix(const char *arg, const char *prefix) {
  size_t n = strlen(prefix);
  if (strncmp(arg, prefix, n) == 0) {
    return arg + n;
  }
  return NULL;
}

static int parse_input_kind(const char *text, LangLlvmInputKind *out) {
  if (strcmp(text, "auto") == 0) {
    *out = LANG_LLVM_INPUT_AUTO;
    return 0;
  }
  if (strcmp(text, "source") == 0) {
    *out = LANG_LLVM_INPUT_SOURCE;
    return 0;
  }
  if (strcmp(text, "ir") == 0) {
    *out = LANG_LLVM_INPUT_IR;
    return 0;
  }
  return -1;
}

static int parse_target(const char *text, LangLlvmTarget *out) {
  if (strcmp(text, "x86_64") == 0) {
    *out = LANG_LLVM_TARGET_X86_64;
    return 0;
  }
  if (strcmp(text, "aarch64") == 0) {
    *out = LANG_LLVM_TARGET_AARCH64;
    return 0;
  }
  return -1;
}

static int parse_pgo_mode(const char *text, LangLlvmPgoMode *out) {
  if (strcmp(text, "none") == 0) {
    *out = LANG_LLVM_PGO_NONE;
    return 0;
  }
  if (strcmp(text, "generate") == 0) {
    *out = LANG_LLVM_PGO_GENERATE;
    return 0;
  }
  if (strcmp(text, "use") == 0) {
    *out = LANG_LLVM_PGO_USE;
    return 0;
  }
  return -1;
}

static int parse_harness_options(int argc, char **argv, int start,
                                 Harness *h) {
  lang_llvm_pipeline_options_init(&h->opts);
  h->train_argc = 0;
  h->json = 0;
  for (int i = start; i < argc; i++) {
    const char *arg = argv[i];
    const char *val = NULL;
    if (strcmp(arg, "--lto") == 0) {
      h->opts.lto = 1;
    } else if (strcmp(arg, "--bolt") == 0) {
      h->opts.bolt = 1;
    } else if (strcmp(arg, "--pgo-train") == 0) {
      h->opts.pgo_train = 1;
    } else if (strcmp(arg, "--keep-temps") == 0) {
      h->opts.keep_temps = 1;
    } else if (strcmp(arg, "--verbose") == 0) {
      h->opts.verbose = 1;
    } else if (strcmp(arg, "--json") == 0) {
      h->json = 1;
    } else if ((val = match_prefix(arg, "--opt=")) != NULL) {
      h->opts.opt_level = atoi(val);
    } else if ((val = match_prefix(arg, "--target=")) != NULL) {
      if (parse_target(val, &h->opts.target) != 0) {
        fprintf(stderr, "invalid --target=%s (expected x86_64|aarch64)\n",
                val);
        return 2;
      }
    } else if ((val = match_prefix(arg, "--input=")) != NULL) {
      if (parse_input_kind(val, &h->opts.input_kind) != 0) {
        fprintf(stderr, "invalid --input=%s\n", val);
        return 2;
      }
    } else if ((val = match_prefix(arg, "--output=")) != NULL) {
      if (strcmp(val, "exe") == 0) {
        h->opts.output_kind = LANG_LLVM_OUTPUT_EXECUTABLE;
      } else if (strcmp(val, "obj") == 0) {
        h->opts.output_kind = LANG_LLVM_OUTPUT_OBJECT;
      } else if (strcmp(val, "asm") == 0) {
        h->opts.output_kind = LANG_LLVM_OUTPUT_ASSEMBLY;
      } else if (strcmp(val, "ir") == 0) {
        h->opts.output_kind = LANG_LLVM_OUTPUT_IR;
      } else {
        fprintf(stderr, "invalid --output=%s (expected exe|obj|asm|ir)\n",
                val);
        return 2;
      }
    } else if ((val = match_prefix(arg, "--pgo=")) != NULL) {
      if (parse_pgo_mode(val, &h->opts.pgo_mode) != 0) {
        fprintf(stderr, "invalid --pgo=%s\n", val);
        return 2;
      }
    } else if ((val = match_prefix(arg, "--pgo-profile=")) != NULL) {
      h->opts.pgo_profile_path = val;
    } else if ((val = match_prefix(arg, "--pgo-raw=")) != NULL) {
      h->opts.pgo_raw_profile_path = val;
    } else if ((val = match_prefix(arg, "--pgo-runs=")) != NULL) {
      h->opts.pgo_runs = atoi(val);
    } else if ((val = match_prefix(arg, "--train-arg=")) != NULL) {
      if (h->train_argc >= 32) {
        fprintf(stderr, "too many --train-arg options\n");
        return 2;
      }
      h->train_args[h->train_argc++] = val;
    } else if ((val = match_prefix(arg, "--autofdo=")) != NULL) {
      h->opts.autofdo_profile_path = val;
    } else if ((val = match_prefix(arg, "--bolt-profile=")) != NULL) {
      h->opts.bolt_profile_path = val;
    } else if ((val = match_prefix(arg, "--clang=")) != NULL) {
      h->opts.clang_path = val;
    } else if ((val = match_prefix(arg, "--profdata=")) != NULL) {
      h->opts.llvm_profdata_path = val;
    } else if ((val = match_prefix(arg, "--bolt-tool=")) != NULL) {
      h->opts.llvm_bolt_path = val;
    } else if ((val = match_prefix(arg, "--runtime=")) != NULL) {
      h->opts.runtime_path = val;
    } else if ((val = match_prefix(arg, "--lld=")) != NULL) {
      h->opts.lld_path = val;
    } else if ((val = match_prefix(arg, "--sysroot=")) != NULL) {
      h->opts.sysroot = val;
    } else if ((val = match_prefix(arg, "--seed=")) != NULL) {
      h->opts.random_seed = val;
    } else {
      fprintf(stderr, "unknown option '%s'\n", arg);
      return 2;
    }
  }
  if (h->train_argc > 0) {
    h->opts.train_argv = h->train_args;
    h->opts.train_argc = h->train_argc;
  }
  return 0;
}

static char *read_file(const char *path, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return NULL;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return NULL;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return NULL;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return NULL;
  }
  char *buf = (char *)malloc((size_t)sz + 1u);
  if (buf == NULL) {
    fclose(f);
    return NULL;
  }
  size_t got = 0;
  if (sz > 0) {
    got = fread(buf, 1, (size_t)sz, f);
  }
  if (got != (size_t)sz || ferror(f)) {
    free(buf);
    fclose(f);
    return NULL;
  }
  fclose(f);
  buf[got] = '\0';
  *out_len = got;
  return buf;
}

static int load_module(const char *path, int opt_level, LangIrModule **out) {
  *out = NULL;
  size_t src_len = 0;
  char *src = read_file(path, &src_len);
  if (src == NULL) {
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(errno));
    return 2;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  LangProgram *prog = NULL;
  if (lang_program_load_source(path, src, src_len, &prog, &diag) != 0) {
    if (diag.has_error) {
      lang_diag_render_human(stderr, &diag, src, src_len);
    } else {
      fprintf(stderr, "lang: error: failed to load '%s'\n", path);
    }
    free(src);
    return 1;
  }
  LangModule *mod = lang_program_module(prog);
  if (lang_ir_inject_builtins(mod) != 0) {
    lang_program_free(prog);
    free(src);
    return 1;
  }
  if (lang_check_module(mod, &diag) != 0) {
    if (diag.has_error) {
      lang_diag_render_human(stderr, &diag, src, src_len);
    }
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
  if (opt_level >= 1) {
    if (lang_ir_optimize_module(irm, opt_level, &issues) != 0) {
      lang_ir_issues_print(stderr, &issues, path, 0);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return 1;
    }
  }
  lang_ir_issues_free(&issues);
  *out = irm;
  return 0;
}

static int emit_ir_mode(const char *in_path, const char *out_path,
                        int opt_level) {
  LangIrModule *irm = NULL;
  int rc = load_module(in_path, opt_level, &irm);
  if (rc != 0) {
    return rc;
  }
  FILE *out = fopen(out_path, "wb");
  if (out == NULL) {
    fprintf(stderr, "lang: error: cannot create '%s': %s\n", out_path,
            strerror(errno));
    lang_ir_module_free(irm);
    return 2;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int erc = lang_emit_llvm(irm, out, opt_level, &issues);
  if (erc != 0) {
    lang_ir_issues_print(stderr, &issues, in_path, 0);
  }
  lang_ir_issues_free(&issues);
  if (fclose(out) != 0 && erc == 0) {
    erc = 1;
  }
  lang_ir_module_free(irm);
  return erc != 0 ? 1 : 0;
}

int main(int argc, char **argv) {
  lang_build_set_cache_enabled(0);
  if (argc < 2) {
    usage();
    return 2;
  }
  const char *mode = argv[1];
  if (strcmp(mode, "emit-ir") == 0) {
    if (argc < 4) {
      usage();
      return 2;
    }
    int opt = argc >= 5 ? atoi(argv[4]) : 2;
    return emit_ir_mode(argv[2], argv[3], opt);
  }
  if (strcmp(mode, "link") == 0) {
    if (argc < 4) {
      usage();
      return 2;
    }
    int opt_start = 3;
    while (opt_start < argc && strncmp(argv[opt_start], "--", 2) != 0) {
      opt_start++;
    }
    int n_inputs = opt_start - 3;
    if (n_inputs < 1) {
      fprintf(stderr, "link mode requires at least one input\n");
      return 2;
    }
    Harness lh;
    int prc = parse_harness_options(argc, argv, opt_start, &lh);
    if (prc != 0) {
      return prc;
    }
    const char **inputs = (const char **)calloc((size_t)n_inputs,
                                                sizeof(const char *));
    if (inputs == NULL) {
      fprintf(stderr, "out of memory\n");
      return 2;
    }
    for (int i = 0; i < n_inputs; i++) {
      inputs[i] = argv[3 + i];
    }
    LangLlvmPipelineReport report;
    lang_llvm_pipeline_report_init(&report);
    int rc = lang_llvm_pipeline_link(inputs, (size_t)n_inputs, argv[2],
                                     &lh.opts, &report);
    free(inputs);
    if (rc == 0 || lh.json) {
      lang_llvm_pipeline_report_print(stdout, &report, lh.json);
    }
    return rc;
  }
  if (strcmp(mode, "build") != 0 && strcmp(mode, "module") != 0) {
    usage();
    return 2;
  }
  if (argc < 4) {
    usage();
    return 2;
  }
  Harness h;
  int prc = parse_harness_options(argc, argv, 4, &h);
  if (prc != 0) {
    return prc;
  }
  const char *in_path = argv[2];
  const char *out_path = argv[3];
  LangLlvmPipelineReport report;
  lang_llvm_pipeline_report_init(&report);
  int rc;
  if (strcmp(mode, "module") == 0) {
    LangIrModule *irm = NULL;
    rc = load_module(in_path, h.opts.opt_level, &irm);
    if (rc == 0) {
      rc = lang_llvm_pipeline_build_module(irm, out_path, &h.opts, &report);
      lang_ir_module_free(irm);
    }
  } else {
    rc = lang_llvm_pipeline_build_path(in_path, out_path, &h.opts, &report);
  }
  if (rc == 0 || h.json) {
    lang_llvm_pipeline_report_print(stdout, &report, h.json);
  }
  return rc;
}
