/* Lang CLI scaffold.
 *
 * Implemented commands: version, help, check (driver), run (VM), build
 * (IR -> direct x86-64 / LLVM), verify (contracts/refinements), fmt, lint, fix, pkg,
 * lsp, test (conformance runner delegate), qe-demo (query-engine smoke).
 * Remaining planned commands return "not implemented in scaffold" errors;
 * see ../plan/08-roadmap.md. */
#include "build/build.h"
#include "check/ownership.h"
#include "driver/driver.h"
#include "frontend/frontend.h"
#include "lsp/lsp.h"
#include "pkg/pkg.h"
#include "query/qe.h"
#include "tools/audit.h"
#include "tools/doc.h"
#include "tools/fix.h"
#include "tools/fmt.h"
#include "tools/lint.h"
#include "verify/verify.h"
#include "vm/vm.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef LANG_VERSION
#define LANG_VERSION "0.0.1-scaffold"
#endif

static const char *const kPlanned[] = {NULL};

static int is_planned(const char *cmd) {
  for (size_t i = 0; kPlanned[i] != NULL; i++) {
    if (strcmp(kPlanned[i], cmd) == 0) {
      return 1;
    }
  }
  return 0;
}

static void print_help(FILE *out) {
  fprintf(out,
          "lang %s — systems language scaffold\n"
          "\n"
          "usage: lang <command> [options]\n"
          "\n"
          "commands:\n"
          "  version [--json]                 print version (schema_version 1)\n"
          "  check [--json] <path>            lex/parse/typecheck file or package\n"
          "  own [--json] <file>              ownership/origin/linearity check\n"
          "  run [--json] <file>              execute on the VM (traps exit 101)\n"
          "  build [-O0..-O3] [--backend=direct|llvm] [--emit=ir|asm|obj|elf]\n"
          "        [-o PATH] <file>            lower, verify, emit/compile\n"
          "  verify [--list] [--json] [--waivers FILE] <file>\n"
          "                                   contract/refinement obligations\n"
          "  fmt [--check] [--write] [--json] [--config FILE] [--width N]\n"
          "      [--indent N] [--organize-imports] <file>...\n"
          "                                   canonical formatter\n"
          "  lint [--json] <file>...          typed-AST lint (W0101)\n"
          "  fix [--rule NAME] [--check] [--write] [--json] <file>...\n"
          "                                   deterministic codemods\n"
          "  pkg <tree|lock|vendor|fetch|audit> [options] [dir]\n"
          "                                   package manager (path deps)\n"
          "  lsp [--stdio]                    JSON-RPC language server\n"
          "  doc [--check] [--json] [--test] [--out DIR] <path>\n"
          "  audit [--json] [--config FILE] [--waiver-budget N] [--waiver-id ID]\n"
          "        [--allow-unproved-unchecked] <path>\n"
          "                                   scan unchecked/extern/raw-ptr sites\n"
          "  bench [options]                  compile-scale gate (delegates)\n"
          "  test [--json] [paths...]         conformance runner (delegates)\n"
          "  qe-demo [--json]                 query-engine smoke demo\n"
          "  help                             show this help\n",
          LANG_VERSION);
}

/* ---- query-engine demo ----------------------------------------------- */

typedef struct {
  uint32_t tag;
  uint64_t salt;
} DemoLeaf;

typedef struct {
  QeKey dep_key;
  QeQueryFn dep_fn;
  void *dep_ud;
  uint64_t salt;
} DemoChain;

static uint64_t demo_leaf(Qe *q, void *ud) {
  DemoLeaf *a = (DemoLeaf *)ud;
  return qe_mix((qe_input(q, a->tag) % 2) ^ a->salt);
}

static uint64_t demo_chain(Qe *q, void *ud) {
  DemoChain *a = (DemoChain *)ud;
  uint64_t h = qe_dep(q, a->dep_key, a->dep_fn, a->dep_ud);
  return qe_mix(h ^ a->salt);
}

static void print_stats_text(const char *label, QeStats s) {
  printf("%s: recomputed=%" PRIu64 " hits=%" PRIu64 " early_cutoffs=%" PRIu64
         " cycle_errors=%" PRIu64 " max_depth=%" PRIu64 "\n",
         label, s.recomputed, s.hits, s.early_cutoffs, s.cycle_errors,
         s.max_depth);
}

static void print_stats_json(QeStats s) {
  printf("{\"recomputed\":%" PRIu64 ",\"hits\":%" PRIu64
         ",\"early_cutoffs\":%" PRIu64 ",\"cycle_errors\":%" PRIu64
         ",\"max_depth\":%" PRIu64 "}",
         s.recomputed, s.hits, s.early_cutoffs, s.cycle_errors, s.max_depth);
}

static int cmd_qe_demo(int json) {
  Qe *q = qe_new();
  qe_set_input(q, 1, 2);
  qe_set_input(q, 2, 0);
  DemoLeaf leaf = {.tag = 2, .salt = 1};
  DemoChain mid = {.dep_key = 10, .dep_fn = demo_leaf, .dep_ud = &leaf,
                   .salt = 7};
  DemoChain top = {.dep_key = 11, .dep_fn = demo_chain, .dep_ud = &mid,
                   .salt = 9};

  uint64_t h1 = qe_get(q, 12, demo_chain, &top);
  QeStats s_cold = qe_stats(q);
  qe_stats_reset(q);
  uint64_t h2 = qe_get(q, 12, demo_chain, &top);
  QeStats s_warm = qe_stats(q);
  qe_stats_reset(q);
  qe_set_input(q, 2, 4);
  uint64_t h3 = qe_get(q, 12, demo_chain, &top);
  QeStats s_cutoff = qe_stats(q);

  int consistent = (h1 == h2) && (h2 == h3) && (h1 != 0);
  if (json) {
    printf("{\"schema_version\":1,\"command\":\"qe-demo\",\"consistent\":%s,"
           "\"hash\":%" PRIu64 ",\"cold\":",
           consistent ? "true" : "false", h1);
    print_stats_json(s_cold);
    printf(",\"warm\":");
    print_stats_json(s_warm);
    printf(",\"cutoff\":");
    print_stats_json(s_cutoff);
    printf("}\n");
  } else {
    printf("qe-demo hash=%" PRIu64 " consistent=%s\n", h1,
           consistent ? "true" : "false");
    print_stats_text("cold", s_cold);
    print_stats_text("warm", s_warm);
    print_stats_text("cutoff", s_cutoff);
  }
  qe_free(q);
  return consistent ? 0 : 1;
}

/* ---- helpers --------------------------------------------------------- */

static int is_flag(const char *s, const char *name) {
  return strcmp(s, name) == 0;
}

/* Strip a trailing ".lore" from path and return malloc'd string (or copy). */
static char *default_out_path(const char *in) {
  size_t n = strlen(in);
  size_t cut = n;
  if (n >= 5 && strcmp(in + n - 5, ".lore") == 0) {
    cut = n - 5;
  }
  char *out = (char *)malloc(cut + 1);
  if (!out) {
    return NULL;
  }
  memcpy(out, in, cut);
  out[cut] = '\0';
  /* If the result has no slash component or path is just "x", fine. */
  return out;
}

/* Run an external argv (no shell) and return its exit status (-1 on error). */
static int run_execvp(char *const argv[]) {
  pid_t pid = fork();
  if (pid < 0) {
    return -1;
  }
  if (pid == 0) {
    execvp(argv[0], argv);
    _exit(127);
  }
  int status = 0;
  if (waitpid(pid, &status, 0) < 0) {
    return -1;
  }
  if (WIFEXITED(status)) {
    return WEXITSTATUS(status);
  }
  return -1;
}

/* ---- command implementations ---------------------------------------- */

static int cmd_check(int argc, char **argv) {
  int json = 0;
  const char *path = NULL;
  for (int i = 0; i < argc; i++) {
    if (is_flag(argv[i], "--json")) {
      json = 1;
    } else if (argv[i][0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for check\n", argv[i]);
      return 2;
    } else if (!path) {
      path = argv[i];
    } else {
      fprintf(stderr, "lang: error: check accepts one path\n");
      return 2;
    }
  }
  if (!path) {
    fprintf(stderr, "lang: error: missing input path for 'check'\n");
    return 2;
  }
  return lang_check_path(path, json);
}

static int cmd_own(int argc, char **argv) {
  int json = 0;
  const char *path = NULL;
  for (int i = 0; i < argc; i++) {
    if (is_flag(argv[i], "--json")) {
      json = 1;
    } else if (argv[i][0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for own\n", argv[i]);
      return 2;
    } else if (!path) {
      path = argv[i];
    } else {
      fprintf(stderr, "lang: error: own accepts one file\n");
      return 2;
    }
  }
  if (!path) {
    fprintf(stderr, "lang: error: missing input file for 'own'\n");
    return 2;
  }
  return lang_own_check_file(path, json);
}

static int cmd_run(int argc, char **argv) {
  int json = 0;
  const char *path = NULL;
  for (int i = 0; i < argc; i++) {
    if (is_flag(argv[i], "--json")) {
      json = 1;
    } else if (argv[i][0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for run\n", argv[i]);
      return 2;
    } else if (!path) {
      path = argv[i];
    } else {
      fprintf(stderr, "lang: error: run accepts one file\n");
      return 2;
    }
  }
  if (!path) {
    fprintf(stderr, "lang: error: missing input file for 'run'\n");
    return 2;
  }
  return lang_vm_run_file(path, json);
}

static int cmd_build(int argc, char **argv) {
  const char *path = NULL;
  const char *out = NULL;
  const char *emit = NULL;
  const char *backend = NULL;
  int opt = 0;
  int opt_seen = 0;
  int json = 0;
  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (is_flag(a, "--json")) {
      json = 1;
    } else if (strncmp(a, "--backend=", 10) == 0) {
      backend = a + 10;
    } else if (strcmp(a, "--backend") == 0 && i + 1 < argc) {
      backend = argv[++i];
    } else if (strncmp(a, "--emit=", 7) == 0) {
      emit = a + 7;
      if (strcmp(emit, "ir") != 0 && strcmp(emit, "asm") != 0 &&
          strcmp(emit, "obj") != 0 && strcmp(emit, "elf") != 0) {
        fprintf(stderr, "lang: error: unknown --emit target '%s' "
                        "(expected ir|asm|obj|elf)\n", emit);
        return 2;
      }
    } else if (strcmp(a, "--emit") == 0 && i + 1 < argc) {
      emit = argv[++i];
      if (strcmp(emit, "ir") != 0 && strcmp(emit, "asm") != 0 &&
          strcmp(emit, "obj") != 0 && strcmp(emit, "elf") != 0) {
        fprintf(stderr, "lang: error: unknown --emit target '%s' "
                        "(expected ir|asm|obj|elf)\n", emit);
        return 2;
      }
    } else if (strcmp(a, "-o") == 0 && i + 1 < argc) {
      out = argv[++i];
    } else if (strncmp(a, "-O", 2) == 0 && a[2] >= '0' && a[2] <= '3' &&
               a[3] == '\0') {
      opt = a[2] - '0';
      opt_seen = 1;
    } else if (a[0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for build\n", a);
      return 2;
    } else if (!path) {
      path = a;
    } else {
      fprintf(stderr, "lang: error: build accepts one file\n");
      return 2;
    }
  }
  if (backend != NULL && strcmp(backend, "direct") != 0 &&
      strcmp(backend, "llvm") != 0) {
    fprintf(stderr, "lang: error: unknown backend '%s' (expected direct|llvm)\n",
            backend);
    return 2;
  }
  if (!path) {
    fprintf(stderr, "lang: error: missing input file for 'build'\n");
    return 2;
  }
  if (emit != NULL) {
    int erc = 0;
    if (strcmp(emit, "ir") == 0) {
      return lang_emit_ir_file_opt(path, opt_seen ? opt : 1, json);
    } else if (strcmp(emit, "asm") == 0) {
      erc = lang_emit_asm_file_opt(path, opt, json);
    } else if (strcmp(emit, "obj") == 0) {
      erc = lang_emit_obj_file_opt(path, opt, json);
    } else {
      erc = lang_emit_elf_file_opt(path, opt, json);
    }
    return erc;
  }
  char *tmp = NULL;
  if (!out) {
    tmp = default_out_path(path);
    if (!tmp) {
      fprintf(stderr, "lang: error: out of memory\n");
      return 2;
    }
    out = tmp;
  }
  int rc;
  if (backend != NULL && strcmp(backend, "llvm") == 0) {
    rc = lang_build_llvm_file(path, out, opt, json);
  } else {
    rc = lang_build_direct_file(path, out, opt, json);
  }
  free(tmp);
  return rc;
}

static int cmd_verify(int argc, char **argv) {
  int json = 0;
  int list = 0;
  const char *waivers = NULL;
  const char *path = NULL;
  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (is_flag(a, "--json")) {
      json = 1;
    } else if (is_flag(a, "--list")) {
      list = 1;
    } else if (strcmp(a, "--waivers") == 0 && i + 1 < argc) {
      waivers = argv[++i];
    } else if (a[0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for verify\n", a);
      return 2;
    } else if (!path) {
      path = a;
    } else {
      fprintf(stderr, "lang: error: verify accepts one file\n");
      return 2;
    }
  }
  if (!path) {
    fprintf(stderr, "lang: error: missing input file for 'verify'\n");
    return 2;
  }
  return lang_verify_file_ex(path, json, list, waivers);
}

static int fmt_parse_int_arg(const char *s, int maxv, int *out) {
  if (s == NULL || *s == '\0') {
    return 0;
  }
  long v = 0;
  for (const char *p = s; *p != '\0'; p++) {
    if (*p < '0' || *p > '9') {
      return 0;
    }
    v = v * 10 + (long)(*p - '0');
    if (v > (long)maxv) {
      return 0;
    }
  }
  *out = (int)v;
  return 1;
}

static int cmd_fmt(int argc, char **argv) {
  int json = 0;
  int check = 0;
  int write = 0;
  int rc = 0;
  const char *files[64];
  size_t nfiles = 0;
  const char *config_path = NULL;
  int width_set = 0;
  int width = 0;
  int indent_set = 0;
  int indent = 0;
  int organize_set = 0;
  int organize = 0;
  int trailing_set = 0;
  int trailing = 1;
  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (is_flag(a, "--json")) {
      json = 1;
    } else if (is_flag(a, "--check")) {
      check = 1;
    } else if (is_flag(a, "--write") || is_flag(a, "-w")) {
      write = 1;
    } else if (strcmp(a, "--config") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "lang: error: '--config' requires a value\n");
        return 2;
      }
      config_path = argv[++i];
    } else if (strncmp(a, "--config=", 9) == 0) {
      config_path = a + 9;
      if (*config_path == '\0') {
        fprintf(stderr, "lang: error: '--config' requires a value\n");
        return 2;
      }
    } else if (strcmp(a, "--width") == 0 ||
               strncmp(a, "--width=", 8) == 0) {
      const char *val = NULL;
      if (a[7] == '=') {
        val = a + 8;
      } else {
        if (i + 1 >= argc) {
          fprintf(stderr, "lang: error: '--width' requires a value\n");
          return 2;
        }
        val = argv[++i];
      }
      if (!fmt_parse_int_arg(val, 10000, &width)) {
        fprintf(stderr, "lang: error: invalid --width '%s'\n", val);
        return 2;
      }
      width_set = 1;
    } else if (strcmp(a, "--indent") == 0 ||
               strncmp(a, "--indent=", 9) == 0) {
      const char *val = NULL;
      if (a[8] == '=') {
        val = a + 9;
      } else {
        if (i + 1 >= argc) {
          fprintf(stderr, "lang: error: '--indent' requires a value\n");
          return 2;
        }
        val = argv[++i];
      }
      if (!fmt_parse_int_arg(val, 16, &indent)) {
        fprintf(stderr, "lang: error: invalid --indent '%s'\n", val);
        return 2;
      }
      indent_set = 1;
    } else if (is_flag(a, "--organize-imports")) {
      organize_set = 1;
      organize = 1;
    } else if (is_flag(a, "--no-organize-imports")) {
      organize_set = 1;
      organize = 0;
    } else if (is_flag(a, "--trailing-newline")) {
      trailing_set = 1;
      trailing = 1;
    } else if (is_flag(a, "--no-trailing-newline")) {
      trailing_set = 1;
      trailing = 0;
    } else if (a[0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for fmt\n", a);
      return 2;
    } else if (nfiles < 64) {
      files[nfiles++] = a;
    } else {
      fprintf(stderr, "lang: error: too many files\n");
      return 2;
    }
  }
  if (nfiles == 0) {
    fprintf(stderr, "lang: error: missing file for 'fmt'\n");
    return 2;
  }

  LangFmtOptions opts;
  lang_fmt_options_init(&opts);
  if (config_path == NULL) {
    static const char *const kCandidates[2] = {".langfmt.toml",
                                               "langfmt.toml"};
    for (size_t ci = 0; ci < 2u; ci++) {
      if (access(kCandidates[ci], R_OK) == 0) {
        config_path = kCandidates[ci];
        break;
      }
    }
  }
  if (config_path != NULL) {
    char cfg_err[512];
    cfg_err[0] = '\0';
    int cr = lang_fmt_load_config(config_path, &opts, cfg_err,
                                  sizeof(cfg_err));
    if (cr != 0) {
      fprintf(stderr, "lang: error: %s\n",
              cfg_err[0] != '\0' ? cfg_err : "cannot load config");
      return 2;
    }
  }
  if (width_set) {
    opts.line_width = width;
  }
  if (indent_set) {
    opts.indent_width = indent;
  }
  if (organize_set) {
    opts.organize_imports = organize;
  }
  if (trailing_set) {
    opts.trailing_newline = trailing;
  }
  for (size_t i = 0; i < nfiles; i++) {
    int r = lang_fmt_file_with_options(files[i], check, write && !check, json,
                                       &opts);
    if (r == 2) {
      rc = 2;
    } else if (r == 1 && rc == 0) {
      rc = 1;
    }
  }
  return rc;
}

static int cmd_lint(int argc, char **argv) {
  int json = 0;
  int rc = 0;
  const char *files[64];
  size_t nfiles = 0;
  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (is_flag(a, "--json")) {
      json = 1;
    } else if (a[0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for lint\n", a);
      return 2;
    } else if (nfiles < 64) {
      files[nfiles++] = a;
    } else {
      fprintf(stderr, "lang: error: too many files\n");
      return 2;
    }
  }
  if (nfiles == 0) {
    fprintf(stderr, "lang: error: missing file for 'lint'\n");
    return 2;
  }
  for (size_t i = 0; i < nfiles; i++) {
    int r = lang_lint_file(files[i], json);
    if (r == 2) {
      rc = 2;
    } else if (r == 1 && rc == 0) {
      rc = 1;
    }
  }
  return rc;
}

static int cmd_fix(int argc, char **argv) {
  int json = 0;
  int check = 0;
  int write = 0;
  const char *rule = NULL;
  int rc = 0;
  const char *files[64];
  size_t nfiles = 0;
  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (is_flag(a, "--json")) {
      json = 1;
    } else if (is_flag(a, "--check")) {
      check = 1;
    } else if (is_flag(a, "--write") || is_flag(a, "-w")) {
      write = 1;
    } else if (strncmp(a, "--rule=", 7) == 0) {
      rule = a + 7;
    } else if (strcmp(a, "--rule") == 0 && i + 1 < argc) {
      rule = argv[++i];
    } else if (a[0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for fix\n", a);
      return 2;
    } else if (nfiles < 64) {
      files[nfiles++] = a;
    } else {
      fprintf(stderr, "lang: error: too many files\n");
      return 2;
    }
  }
  if (nfiles == 0) {
    fprintf(stderr, "lang: error: missing file for 'fix'\n");
    return 2;
  }
  for (size_t i = 0; i < nfiles; i++) {
    int r = lang_fix_file(files[i], rule, check, write && !check, json);
    if (r == 2) {
      rc = 2;
    } else if (r == 1 && rc == 0) {
      rc = 1;
    }
  }
  return rc;
}

static int cmd_pkg(int argc, char **argv) {
  if (argc < 1) {
    fprintf(stderr,
            "lang: error: usage: lang pkg <tree|lock|vendor|fetch|audit> "
            "[options] [dir]\n");
    return 2;
  }
  return lang_pkg_cli(argc, argv);
}

static int cmd_lsp(int argc, char **argv) {
  for (int i = 0; i < argc; i++) {
    if (!is_flag(argv[i], "--stdio")) {
      fprintf(stderr, "lang: error: unknown option '%s' for lsp\n", argv[i]);
      return 2;
    }
  }
  return lang_lsp_run(0, 1);
}

static int cmd_test(int argc, char **argv) {
  /* Delegate to the scaffold conformance runner (Python stdlib). */
  int json = 0;
  char *paths[64];
  size_t npaths = 0;
  for (int i = 0; i < argc; i++) {
    if (is_flag(argv[i], "--json")) {
      json = 1;
    } else if (argv[i][0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for test\n", argv[i]);
      return 2;
    } else if (npaths < 64) {
      paths[npaths++] = argv[i];
    } else {
      fprintf(stderr, "lang: error: too many paths\n");
      return 2;
    }
  }
  /* Locate scripts/run_conformance.py relative to cwd; scaffold-only. */
  char *args[80];
  size_t n = 0;
  args[n++] = (char *)"python3";
  args[n++] = (char *)"scripts/run_conformance.py";
  args[n++] = (char *)"--bin";
  args[n++] = (char *)"build/lang";
  if (json) {
    args[n++] = (char *)"--json";
  }
  if (npaths == 0) {
    args[n++] = (char *)"tests/conformance";
  } else {
    for (size_t i = 0; i < npaths; i++) {
      args[n++] = paths[i];
    }
  }
  args[n] = NULL;
  int rc = run_execvp(args);
  if (rc < 0) {
    fprintf(stderr,
            "lang: error: cannot run scripts/run_conformance.py from the "
            "current directory (run from the lang/ scaffold root)\n");
    return 2;
  }
  return rc;
}

static int cmd_doc(int argc, char **argv) {
  int json = 0;
  int check = 0;
  int test = 0;
  const char *out = NULL;
  const char *path = NULL;
  for (int i = 0; i < argc; i++) {
    if (is_flag(argv[i], "--json")) {
      json = 1;
    } else if (is_flag(argv[i], "--check")) {
      check = 1;
    } else if (is_flag(argv[i], "--test")) {
      test = 1;
    } else if (strcmp(argv[i], "--out") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "lang: error: --out requires a directory\n");
        return 2;
      }
      out = argv[++i];
    } else if (strncmp(argv[i], "--out=", 6) == 0) {
      out = argv[i] + 6;
    } else if (argv[i][0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for doc\n", argv[i]);
      return 2;
    } else if (!path) {
      path = argv[i];
    } else {
      fprintf(stderr, "lang: error: doc accepts one file\n");
      return 2;
    }
  }
  if (!path) {
    fprintf(stderr, "lang: error: missing input file for 'doc'\n");
    return 2;
  }
  if (check && (out != NULL || test)) {
    fprintf(stderr,
            "lang: error: --check cannot be combined with --out or --test\n");
    return 2;
  }
  if (out != NULL && test) {
    fprintf(stderr, "lang: error: --out cannot be combined with --test\n");
    return 2;
  }
  if (out != NULL) {
    return lang_doc_reference_tree(path, out);
  }
  if (test) {
    return lang_doc_test_path(path, json);
  }
  if (check) {
    return lang_doc_check_file(path, json);
  }
  return lang_doc_file(path, json);
}

static int parse_audit_budget(const char *value, long *out) {
  if (value == NULL || value[0] == '\0') {
    return -1;
  }
  errno = 0;
  char *end = NULL;
  long v = strtol(value, &end, 10);
  if (errno != 0 || end == value || *end != '\0' || v < -1) {
    return -1;
  }
  *out = v;
  return 0;
}

static int cmd_audit(int argc, char **argv) {
  int json = 0;
  int no_config = 0;
  const char *config_path = NULL;
  const char *path = NULL;
  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (is_flag(a, "--json")) {
      json = 1;
      continue;
    } else if (strcmp(a, "--no-config") == 0) {
      no_config = 1;
    } else if (strcmp(a, "--config") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "lang: error: --config requires a file for audit\n");
        return 2;
      }
      config_path = argv[++i];
    } else if (strcmp(a, "--require-justifications") == 0 ||
               strcmp(a, "--no-require-justifications") == 0 ||
               strcmp(a, "--allow-unproved-unchecked") == 0 ||
               strcmp(a, "--no-allow-unproved-unchecked") == 0) {
      continue;
    } else if (strcmp(a, "--waiver-budget") == 0 ||
               strcmp(a, "--waiver-id") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "lang: error: %s requires a value for audit\n", a);
        return 2;
      }
      i++;
    } else if (a[0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for audit\n", a);
      return 2;
    } else if (!path) {
      path = a;
    } else {
      fprintf(stderr, "lang: error: audit accepts one path\n");
      return 2;
    }
  }
  if (!path) {
    fprintf(stderr, "lang: error: missing input path for 'audit'\n");
    return 2;
  }
  if (config_path != NULL && no_config) {
    fprintf(stderr,
            "lang: error: --config and --no-config cannot be combined\n");
    return 2;
  }
  LangAuditPolicy policy;
  lang_audit_policy_init(&policy);
  char errbuf[256];
  errbuf[0] = '\0';
  if (config_path != NULL) {
    if (lang_audit_policy_load_file(&policy, config_path, errbuf,
                                    sizeof(errbuf)) != 0) {
      fprintf(stderr, "lang: error: audit config '%s': %s\n", config_path,
              errbuf);
      lang_audit_policy_free(&policy);
      return 2;
    }
  } else if (!no_config) {
    if (lang_audit_policy_load_default(&policy, errbuf, sizeof(errbuf)) != 0) {
      fprintf(stderr, "lang: error: audit config: %s\n", errbuf);
      lang_audit_policy_free(&policy);
      return 2;
    }
  }
  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (strcmp(a, "--config") == 0) {
      i++;
    } else if (strcmp(a, "--waiver-budget") == 0) {
      long v = -1;
      if (parse_audit_budget(argv[++i], &v) != 0) {
        fprintf(stderr,
                "lang: error: invalid --waiver-budget value '%s' for audit\n",
                argv[i]);
        lang_audit_policy_free(&policy);
        return 2;
      }
      policy.waiver_budget = v;
    } else if (strcmp(a, "--waiver-id") == 0) {
      if (lang_audit_policy_add_waiver_id(&policy, argv[++i]) != 0) {
        fprintf(stderr, "lang: error: invalid --waiver-id for audit\n");
        lang_audit_policy_free(&policy);
        return 2;
      }
    } else if (strcmp(a, "--require-justifications") == 0) {
      policy.require_justifications = 1;
    } else if (strcmp(a, "--no-require-justifications") == 0) {
      policy.require_justifications = 0;
    } else if (strcmp(a, "--allow-unproved-unchecked") == 0) {
      policy.allow_unproved_unchecked = 1;
    } else if (strcmp(a, "--no-allow-unproved-unchecked") == 0) {
      policy.allow_unproved_unchecked = 0;
    }
  }
  int rc = lang_audit_file_with_policy(path, json, &policy);
  lang_audit_policy_free(&policy);
  return rc;
}

static int cmd_bench(int argc, char **argv) {
  /* Delegate to the scaffold scale gate (Python stdlib). */
  char *args[80];
  size_t n = 0;
  args[n++] = (char *)"python3";
  args[n++] = (char *)"benchmarks/scale/scale_gate.py";
  args[n++] = (char *)"--bin";
  args[n++] = (char *)"build/lang";
  int has_mode = 0;
  for (int i = 0; i < argc; i++) {
    if (strncmp(argv[i], "--loc", 5) == 0 ||
        strcmp(argv[i], "--quick") == 0 ||
        strcmp(argv[i], "--standard") == 0 ||
        strcmp(argv[i], "--full") == 0) {
      has_mode = 1;
    }
    if (n + 2 >= sizeof(args) / sizeof(args[0])) {
      fprintf(stderr, "lang: error: too many arguments for bench\n");
      return 2;
    }
    args[n++] = argv[i];
  }
  if (!has_mode) {
    args[n++] = (char *)"--quick";
  }
  args[n] = NULL;
  int rc = run_execvp(args);
  if (rc < 0) {
    fprintf(stderr,
            "lang: error: cannot run benchmarks/scale/scale_gate.py from the "
            "current directory (run from the lang/ scaffold root)\n");
    return 2;
  }
  return rc;
}

/* ---- top-level dispatch --------------------------------------------- */

int main(int argc, char **argv) {
  if (argc < 2) {
    print_help(stderr);
    return 2;
  }
  const char *cmd = argv[1];
  int argi = 2;

  /* Global flags allowed anywhere before the command-specific args. */
  while (argi < argc && strcmp(argv[argi], "--json") == 0 &&
         (strcmp(cmd, "version") == 0 || strcmp(cmd, "qe-demo") == 0)) {
    argi++;
  }
  int g_json = 0;
  if (argi > 2) {
    g_json = 1;
  }

  if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0 ||
      strcmp(cmd, "-h") == 0) {
    print_help(stdout);
    return 0;
  }
  if (strcmp(cmd, "version") == 0 || strcmp(cmd, "--version") == 0) {
    if (argi != argc) {
      fprintf(stderr, "lang: error: unexpected argument '%s'\n", argv[argi]);
      return 2;
    }
    if (g_json) {
      printf("{\"schema_version\":1,\"name\":\"lang\",\"version\":\"%s\","
             "\"stage\":\"scaffold\"}\n",
             LANG_VERSION);
    } else {
      printf("lang %s\n", LANG_VERSION);
    }
    return 0;
  }
  int sub_argc = argc - argi;
  char **sub_argv = argv + argi;
  if (strcmp(cmd, "qe-demo") == 0) {
    if (sub_argc != 0) {
      fprintf(stderr, "lang: error: unexpected argument '%s'\n", sub_argv[0]);
      return 2;
    }
    return cmd_qe_demo(g_json);
  }
  if (strcmp(cmd, "check") == 0) {
    return cmd_check(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "own") == 0) {
    return cmd_own(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "run") == 0) {
    return cmd_run(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "build") == 0) {
    return cmd_build(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "verify") == 0) {
    return cmd_verify(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "fmt") == 0) {
    return cmd_fmt(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "lint") == 0) {
    return cmd_lint(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "fix") == 0) {
    return cmd_fix(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "pkg") == 0) {
    return cmd_pkg(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "lsp") == 0) {
    return cmd_lsp(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "doc") == 0) {
    return cmd_doc(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "audit") == 0) {
    return cmd_audit(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "bench") == 0) {
    return cmd_bench(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "test") == 0) {
    return cmd_test(sub_argc, sub_argv);
  }
  if (is_planned(cmd)) {
    fprintf(stderr,
            "lang: error: command '%s' is not implemented in the scaffold yet "
            "(see plan/08-roadmap.md)\n",
            cmd);
    return 1;
  }
  fprintf(stderr, "lang: error: unknown command '%s' (try 'lang help')\n",
          cmd);
  return 2;
}
