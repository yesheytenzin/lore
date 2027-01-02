/* Lang CLI scaffold.
 *
 * Implemented commands: version, help, check (driver), run (native; opt-in VM), build
 * (IR -> direct x86-64 / LLVM), verify (contracts/refinements), fmt, lint, fix, pkg,
 * lsp, test (in-language tests on VM/native; directories delegate to the
 * conformance runner), qe-demo (query-engine smoke).
 * Remaining planned commands return "not implemented in scaffold" errors;
 * see ../plan/08-roadmap.md. */
#include "build/build.h"
#include "build/link_pipeline.h"
#include "build/llvm_pipeline.h"
#include "check/ownership.h"
#include "driver/driver.h"
#include "frontend/frontend.h"
#include "frontend/loader.h"
#include "frontend/precompiled.h"
#include "ir/ir.h"
#include "ir/layout.h"
#include "ir/profile.h"
#include "lsp/lsp.h"
#include "pkg/pkg.h"
#include "query/qe.h"
#include "query/source_graph.h"
#include "store/sha256.h"
#include "tools/audit.h"
#include "tools/doc.h"
#include "tools/fix.h"
#include "tools/fmt.h"
#include "tools/lint.h"
#include "verify/verify.h"
#ifdef LANG_ENABLE_VM
#include "vm/vm.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef LANG_VERSION
#define LANG_VERSION "0.0.1-scaffold"
#endif

static const char *const kPlanned[] = {NULL};

static int flush_stdout_main(const char *what) {
  int saved = 0;
  if (fflush(stdout) != 0) {
    saved = errno != 0 ? errno : EIO;
  } else if (ferror(stdout)) {
    saved = errno != 0 ? errno : EIO;
  }
  if (saved != 0) {
    fprintf(stderr, "lang: error: failed to write %s to stdout: %s\n", what,
            strerror(saved));
    errno = saved;
    return 2;
  }
  return 0;
}

/* Enable the process source query graph for CLI commands that read sources
 * through the shared loader. Store location: LANG_STORE, else .lang/store. */
static void cli_source_graph_enable(int enabled) {
  if (!enabled) {
    return;
  }
  const char *store_dir = getenv("LANG_STORE");
  if (store_dir == NULL || store_dir[0] == '\0') {
    store_dir = ".lang/store";
  }
  LangSourceGraph *g = lang_sgraph_new(store_dir, "source-v1");
  if (g != NULL) {
    lang_sgraph_activate(g);
  }
}

/* Parse a strictly decimal positive integer flag value (for --pgo-runs). */
static int parse_positive_int_flag(const char *text, int *out) {
  if (text == NULL || text[0] == '\0') {
    return -1;
  }
  long value = 0;
  for (const char *p = text; *p != '\0'; p++) {
    if (*p < '0' || *p > '9') {
      return -1;
    }
    int digit = (int)(*p - '0');
    if (value > ((long)INT_MAX - digit) / 10) {
      return -1;
    }
    value = value * 10 + digit;
  }
  if (value < 1) {
    return -1;
  }
  *out = (int)value;
  return 0;
}

static int is_planned(const char *cmd) {
  for (size_t i = 0; kPlanned[i] != NULL; i++) {
    if (strcmp(kPlanned[i], cmd) == 0) {
      return 1;
    }
  }
  return 0;
}

/* Execution engine selection. The native direct backend is the default for
 * `lang run` and in-language `lang test`; the tree-walking VM is opt-in legacy
 * (`--vm`/`--engine=vm`/`LANG_ENGINE=vm`) and is only usable when the compiler
 * is built with `make WITH_VM=1`. */
static int engine_vm_available(void) {
#ifdef LANG_ENABLE_VM
  return 1;
#else
  return 0;
#endif
}

static int parse_engine_name(const char *value, int *out_native) {
  if (value == NULL) {
    return -1;
  }
  if (strcmp(value, "native") == 0 || strcmp(value, "direct") == 0) {
    *out_native = 1;
    return 0;
  }
  if (strcmp(value, "vm") == 0) {
    *out_native = 0;
    return 0;
  }
  return -1;
}

static int default_engine_native(int *out_native) {
  const char *env = getenv("LANG_ENGINE");
  if (env == NULL || env[0] == '\0') {
    *out_native = 1;
    return 0;
  }
  if (parse_engine_name(env, out_native) != 0) {
    fprintf(stderr,
            "lang: error: invalid LANG_ENGINE value '%s' (expected native "
            "or vm)\n",
            env);
    return -1;
  }
  return 0;
}

static int require_engine_available(int native) {
  if (!native && !engine_vm_available()) {
    fprintf(stderr,
            "lang: error: VM engine is not available in this build (native "
            "direct is the default; build with `make WITH_VM=1` to enable "
            "the legacy VM)\n");
    return -1;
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
          "  check [--json] [--jobs N] [--no-cache] <path>\n"
          "                                   lex/parse/typecheck file or package\n"
          "  own [--json] <file>              ownership/origin/linearity check\n"
          "  run [--json] [--vm|--native] <file> [args...]\n"
          "                                   execute natively (direct; traps exit 101;\n"
          "                                   --vm selects the opt-in legacy VM)\n"
          "  build [-O0..-O3] [--jobs N] [--no-cache] [--cache-dir DIR]\n"
          "        [--cache-report PATH] [--backend=direct|arm64|fast|llvm|riscv64|lean-x64] [--emit=ir|ir-json|asm|obj|elf|pie|shared|c-header]\n"
          "        (fast accepts --target=x86_64|aarch64; aarch64 selects the fast ARM64 slice)\n"
          "        [--min-size] [--layout=decl|compact] [--ir-profile=PATH]\n"
          "        [--profile-out=PATH]\n"
          "        (--min-size fast x86-64 executables omit sections/debug info)\n"
          "        [--runtime=inline|shared] [--link-runtime]\n"
          "        [--target=x86_64|aarch64|riscv64|TRIPLE] [--sysroot DIR] [--lto]\n"
          "                                   Linux ELF triples select the direct/ARM64\n"
          "                                   backend; macOS/Darwin/Windows triples are\n"
          "                                   rejected explicitly\n"
          "        [--pgo=generate|use] [--pgo-profile=PATH] [--pgo-train]\n"
          "        [--pgo-runs=N] [--autofdo=PATH] [--bolt] [--bolt-profile=PATH]\n"
          "        [--lld=PATH] [--llvm-report] [-o PATH] <file> [objects...]\n"
          "                                   --backend=llvm executables accept\n"
          "                                   multiple .o/.a/.so/.ll inputs and\n"
          "                                   --lld for AArch64 linking\n"
          "                                   --runtime=shared links src/runtime/\n"
          "                                   librt_x64.S / librt_arm64.S (ABI v6)\n"
          "                                   instead of inline helpers for direct/\n"
          "                                   arm64/fast executables; --link-runtime\n"
          "                                   is a synonym (default --runtime=inline)\n"
          "                                   --profile-out=PATH instruments\n"
          "                                   runtime block counters that write a\n"
          "                                   lore-ir-profile v1 file on normal main\n"
          "                                   return (not with --emit/--ir-profile/\n"
          "                                   riscv64)\n"
          "                                   lower, verify, emit/compile\n",
          LANG_VERSION);
  fprintf(out,
          "  profile merge [-o PATH] PROFILE...\n"
          "                                   deterministically merge block-count\n"
          "                                   profiles (count overflow/diagnostics\n"
          "                                   fail with E0372)\n"
          "  link [-o PATH] [--relocatable|--pie|--shared|--dynamic|\n"
          "       --dynamic-pie] [--target=x86_64|aarch64|riscv64|TRIPLE]\n"
          "       [--dynamic-linker PATH] [--needed LIB]... [--crt PATH]...\n"
          "       [--soname NAME] [--rpath DIRS|--runpath DIRS]\n"
          "       [--enable-new-dtags|--disable-new-dtags]\n"
          "       [--start-group | --end-group] [--lazy] [--interpose]\n"
          "       [-T SCRIPT|--script=SCRIPT] [--entry SYM]\n"
          "       [--force-plt] [--gc-sections] [--icf]\n"
          "       [--min-size] [--json] <object.o|lib.a|lib.so>...\n"
          "                                   link ELF64 x86-64/AArch64/RISC-V 64\n"
          "                                   objects/archives (built-in linker;\n"
          "                                   --pie emits\n"
          "                                   a static ET_DYN PIE with self-relocating\n"
          "                                   _start on x86-64/AArch64/RISC-V 64; --shared\n"
          "                                   emits a deterministic x86-64/AArch64/RISC-V\n"
          "                                   ET_DYN shared library with dynsym/dynstr/\n"
          "                                   hash, rela.dyn/rela.plt, PLT and GOT;\n"
          "                                   --dynamic emits an ET_EXEC dynamic\n"
          "                                   executable with PT_INTERP (default\n"
          "                                   /lib/ld-linux-aarch64.so.1 on AArch64),\n"
          "                                   DT_NEEDED (default libc.so.6), PLT/GOT;\n"
          "                                   --dynamic-pie emits an ET_DYN dynamic\n"
          "                                   executable (PT_INTERP + dynamic tables,\n"
          "                                   DF_1_PIE) linked at address 0;\n"
          "                                   --soname sets DT_SONAME, --rpath emits\n"
          "                                   DT_RUNPATH (DT_RPATH with\n"
          "                                   --disable-new-dtags);\n"
          "                                   --lazy uses lazy PLT binding instead of\n"
          "                                   the default eager BIND_NOW;\n"
          "                                   and libc-symbol resolution;\n"
          "                                   --crt adds a CRT ET_REL object; --icf\n"
          "                                   folds identical sections via size_pass,\n"
          "                                   --min-size enables GC + ICF)\n");
  fprintf(out,
          "  verify [--list] [--json] [--waivers FILE] <file>\n"
          "                                   contract/refinement obligations\n"
          "  fmt [--check] [--write] [--json] [--config FILE] [--width N]\n"
          "      [--indent N] [--organize-imports] <file>...\n"
          "                                   canonical formatter\n"
          "  lint [--json] <file>...          semantic-AST lint (W0101-W0106, W0200)\n"
          "  fix [--rule unused-value|unused-local|unreachable|unused-import|\n"
          "      redundant-cast|deprecated|lint|whitespace|format|all]\n"
          "      [--check] [--apply|--write] [--json]\n"
          "      <file>...                   deterministic codemods\n"
          "  pkg <tree|lock|vendor|fetch|audit|add|remove|update> [options] [dir]\n"
          "                                   package manager (path/git deps;\n"
          "                                   local registry, vendor, offline)\n"
          "  pkg publish <dir> [--registry NAME] [--key PEM] [--json]\n"
          "                                   publish to a local registry\n"
          "  lsp [--stdio]                    JSON-RPC language server\n"
          "  doc [--check] [--json] [--test] [--out DIR] <path>\n"
          "  audit [--json] [--config FILE] [--waivers FILE] [--inventory FILE]\n"
          "        [--waiver-budget N] [--waiver-id ID]\n"
          "        [--allow-unproved-unchecked] <path>\n"
          "                                   scan unchecked/extern/raw-ptr sites\n"
          "  report <proof-status|safety-status|compile-speed|performance>\n"
          "         [--json] [--from PATH] [--waivers PATH]\n"
          "                                   auditable artifact reports\n"
          "                                   (schema_version 1; --help lists kinds)\n"
          "  bench [options]                  compile-scale gate (delegates)\n"
          "  test [--json] [--vm|--native|--engine=vm|native] [--filter SUBSTR]\n"
          "       [--layout=decl|compact] [--seed N]\n"
          "       [--list] [--changed|--all] [--cache-dir DIR] <file.lore>...\n"
          "                                   run in-language tests (native direct\n"
          "                                   default; opt-in legacy VM); --list\n"
          "                                   prints selected tests, --changed skips\n"
          "                                   tests whose source/import receipt is\n"
          "                                   unchanged\n"
          "  test [--json] [dirs...]          conformance runner (delegates)\n"
          "  stdlib-cache <build|verify|list> [--json] [options]\n"
          "                                   precompiled stdlib interface cache\n"
          "  qe-demo [--json]                 query-engine smoke demo\n"
          "  help                             show this help\n");
}

/* ---- query-engine demo ----------------------------------------------- */
static const char *command_help_text(const char *cmd) {
  static const struct {
    const char *cmd;
    const char *text;
  } kHelp[] = {
    {"version",
        "lang version - print compiler version\n"
          "\n"
          "usage: lang version [--json] [--help]\n"
          "\n"
          "options:\n"
          "  --json       print schema_version 1 JSON on stdout\n"
          "  --help, -h   show this help\n"
          "\n"
          "exit codes: 0 success, 2 usage error\n"
          ""},
    {"check",
        "lang check - lex, parse, and typecheck a source file or package\n"
          "\n"
          "usage: lang check [--json] [--jobs N] [--no-cache] <path>\n"
          "\n"
          "options:\n"
          "  --json       print schema_version 1 JSON on stdout\n"
          "  --jobs N     set frontend module worker count (1..1024)\n"
          "  --no-cache   disable persistent store reads and writes\n"
          "  --help, -h   show this help\n"
          "\n"
          "exit codes: 0 success, 1 compile failure, 2 usage error\n"
          ""},
    {"own",
        "lang own - ownership, origin, and linearity check\n"
          "\n"
          "usage: lang own [--json] <file>\n"
          "\n"
          "options:\n"
          "  --json       print schema_version 1 JSON on stdout\n"
          "  --help, -h   show this help\n"
          "\n"
          "exit codes: 0 success, 1 ownership failure, 2 usage error\n"
          ""},
    {"run",
        "lang run - compile and execute a program with the native direct backend\n"
          "           (or the opt-in legacy VM with --vm / LANG_ENGINE=vm)\n"
          "\n"
          "usage: lang run [--json] [--native|--vm|--engine=vm|native]\n"
          "                [--layout=decl|compact] <file> [program args...]\n"
          "\n"
          "options:\n"
          "  --json       print schema_version 1 JSON diagnostics\n"
          "  --native     use the native direct backend (default)\n"
          "  --vm         use the legacy VM (requires make WITH_VM=1; fail-closed)\n"
          "  --engine E   select native or vm\n"
          "  --layout M   aggregate layout mode: decl or compact\n"
          "  --help, -h   show this help\n"
          "\n"
          "LANG_ENGINE=native|vm selects the default engine when no flag is given.\n"
          "\n"
          "exit codes: 0 success, 1 runtime failure, 2 usage error, 101 trap\n"
          ""},
    {"build",
        "lang build - lower, verify, and compile a program\n"
          "\n"
          "usage: lang build [options] <file> [objects...]\n"
          "\n"
          "options:\n"
          "  -O0..-O3                  set optimization level\n"
          "  -o PATH                   write output to PATH\n"
          "  --json                    print JSON diagnostics where supported\n"
          "  --jobs N                  set parallel worker count (1..1024)\n"
          "  --no-cache                disable build cache reads and writes\n"
          "  --cache-dir DIR           set build cache directory\n"
          "  --cache-report PATH       write deterministic cache report JSON\n"
          "  --backend=direct|arm64|fast|llvm|riscv64|lean-x64|auto\n"
          "          [--fallback=native|direct|fast|none]\n"
          "  --emit=ir|ir-json|asm|obj|elf|pie|shared|c-header\n"
          "  --min-size                enable size-focused passes\n"
          "  --layout=decl|compact     select aggregate layout mode\n"
          "  --ir-profile=PATH         apply deterministic IR profile layout\n"
          "  --runtime=inline|shared   select runtime linking mode\n"
          "  --link-runtime            synonym for --runtime=shared\n"
          "  --target=TARGET           x86_64, aarch64, riscv64, or Linux ELF triple\n"
          "  --sysroot DIR             sysroot directory\n"
          "  --lto                     enable LLVM LTO\n"
          "  --pgo=generate|use        LLVM PGO mode\n"
          "  --pgo-profile=PATH        LLVM PGO profile\n"
          "  --pgo-train               run LLVM PGO training\n"
          "  --pgo-runs=N              set LLVM PGO training runs\n"
          "  --autofdo=PATH            LLVM AutoFDO profile\n"
          "  --bolt                    enable LLVM BOLT\n"
          "  --bolt-profile=PATH       BOLT profile path\n"
          "  --lld PATH, --llvm-lld PATH\n"
          "  --llvm-report             write LLVM pipeline report\n"
          "  --keep-temps              keep temporary build files\n"
          "  --help, -h                show this help\n"
          "\n"
          "exit codes: 0 success, 1 compile/link failure, 2 usage error\n"
          ""},
    {"link",
        "lang link - link ELF64 objects, archives, and shared libraries\n"
          "\n"
          "usage: lang link [options] [-o PATH] <object.o|lib.a|lib.so>...\n"
          "\n"
          "options:\n"
          "  -o PATH                     output path (default a.out)\n"
          "  --relocatable, -r           emit ET_REL output\n"
          "  --pie                       emit static PIE executable\n"
          "  --shared                    emit ET_DYN shared library\n"
          "  --dynamic                   emit dynamic executable\n"
          "  --dynamic-pie               emit dynamic PIE executable\n"
          "  --target=TARGET             x86_64, aarch64, riscv64, or Linux ELF triple\n"
          "  --dynamic-linker PATH       set PT_INTERP loader\n"
          "  --needed LIB                add DT_NEEDED entry\n"
          "  --crt PATH                  add CRT object\n"
          "  --soname NAME               set DT_SONAME\n"
          "  --rpath DIRS, --runpath DIRS\n"
          "  --enable-new-dtags, --disable-new-dtags\n"
          "  --start-group, --end-group\n"
          "  --lazy                       use lazy PLT binding\n"
          "  --interpose                  allow symbol interposition\n"
          "  -T SCRIPT, --script SCRIPT  linker script path\n"
          "  --entry SYM                 set entry symbol\n"
          "  --force-plt                 force PLT entries\n"
          "  --gc-sections               garbage-collect sections\n"
          "  --icf                       fold identical sections\n"
          "  --min-size                  enable GC and ICF\n"
          "  --json                      print structured JSON diagnostics\n"
          "  --help, -h                  show this help\n"
          "\n"
          "exit codes: 0 success, 1 link failure, 2 usage error\n"
          ""},
    {"verify",
        "lang verify - check contracts and refinement obligations\n"
          "\n"
          "usage: lang verify [--list] [--json] [--waivers FILE] <file>\n"
          "\n"
          "options:\n"
          "  --list       list obligations\n"
          "  --json       print schema_version 1 JSON on stdout\n"
          "  --waivers F  load strict waiver registry JSON\n"
          "  --help, -h   show this help\n"
          "\n"
          "exit codes: 0 success, 1 obligation failure, 2 usage error\n"
          ""},
    {"fmt",
        "lang fmt - canonical formatter\n"
          "\n"
          "usage: lang fmt [options] <file>...\n"
          "\n"
          "options:\n"
          "  --check                  check formatting without writing\n"
          "  --write, -w              rewrite files in place\n"
          "  --json                   print schema_version 1 JSON\n"
          "  --config FILE            load formatter config (TOML)\n"
          "  --width N                set line width\n"
          "  --indent N               set indent width\n"
          "  --organize-imports       sort imports\n"
          "  --no-organize-imports    keep import order\n"
          "  --trailing-newline       ensure trailing newline\n"
          "  --no-trailing-newline    omit trailing newline\n"
          "  --help, -h               show this help\n"
          "\n"
          "exit codes: 0 success, 1 formatting difference or error, 2 usage error\n"
          ""},
    {"lint",
        "lang lint - semantic-AST lint checks (W0101-W0106, W0200)\n"
          "\n"
          "usage: lang lint [--json] <file>...\n"
          "\n"
          "options:\n"
          "  --json       print schema_version 1 JSON diagnostics\n"
          "  --help, -h   show this help\n"
          "\n"
          "exit codes: 0 clean, 1 lint findings, 2 usage error\n"
          ""},
    {"fix",
        "lang fix - deterministic codemods and formatting\n"
          "\n"
          "usage: lang fix [options] <file>...\n"
          "\n"
          "options:\n"
          "  --rule RULE       rule: unused-value, unused-local, unreachable,\n"
          "                    unused-import, redundant-cast, deprecated, lint,\n"
          "                    whitespace, format, or all\n"
          "  --check           report changes without writing\n"
          "  --apply, --write, -w\n"
          "  --json            print schema_version 1 JSON\n"
          "  --help, -h        show this help\n"
          "\n"
          "exit codes: 0 success, 1 findings/check difference, 2 usage error\n"
          ""},
    {"pkg",
        "lang pkg - package manager for path and git dependencies\n"
          "\n"
          "usage: lang pkg <tree|lock|vendor|fetch|audit|add|remove|update> [options] [dir]\n"
          "\n"
          "options:\n"
          "  --json                        print schema_version 1 JSON\n"
          "  --check                       check lockfile consistency\n"
          "  --out DIR                     vendor output directory\n"
          "  --offline                     disallow network access\n"
          "  --locked                      require lockfile agreement\n"
          "  --path REL, --git URL         dependency source for add\n"
          "  --rev REF, --tag REF, --branch REF\n"
          "  --symlink-policy reject|follow\n"
          "  --help, -h                    show this help\n"
          "\n"
          "exit codes: 0 success, 1 package error, 2 usage error\n"
          ""},
    {"lsp",
        "lang lsp - JSON-RPC language server\n"
          "\n"
          "usage: lang lsp [--stdio]\n"
          "\n"
          "options:\n"
          "  --stdio      run the language server over stdin/stdout\n"
          "  --help, -h   show this help\n"
          "\n"
          "exit codes: 0 clean shutdown, 2 usage error\n"
          ""},
    {"doc",
        "lang doc - documentation checks, doc-tests, and reference generation\n"
          "\n"
          "usage: lang doc [--check] [--json] [--test] [--out DIR] <path>\n"
          "\n"
          "options:\n"
          "  --check      check pub item docs on .lore files, or validate a docs tree\n"
          "               (index, links, diagnostics, opcodes, tools, flags, commands)\n"
          "  --test       run fenced lang-doc-test snippets from doc comments\n"
          "  --out DIR    generate deterministic Markdown reference tree\n"
          "  --json       print schema_version 1 JSON on stdout\n"
          "  --help, -h   show this help\n"
          "\n"
          "exit codes: 0 success, 1 check/test failure, 2 usage or I/O error\n"
          ""},
    {"audit",
        "lang audit - scan unchecked, extern, raw-pointer, and FFI sites\n"
          "\n"
          "usage: lang audit [options] <path>\n"
          "\n"
          "options:\n"
          "  --json                       print schema_version 1 JSON\n"
          "  --config FILE                load audit policy config\n"
          "  --no-config                  disable audit policy discovery\n"
          "  --waivers FILE               load strict waiver registry JSON\n"
          "  --inventory FILE             validate safety inventory JSON\n"
          "  --waiver-budget N            cap waiver count\n"
          "  --waiver-id ID               attach waiver id\n"
          "  --require-justifications     require justifications (default)\n"
          "  --no-require-justifications  disable justification requirement\n"
          "  --allow-unproved-unchecked   permit unproved unchecked sites\n"
          "  --no-allow-unproved-unchecked\n"
          "  --help, -h                   show this help\n"
          "\n"
          "exit codes: 0 success, 1 policy violations, 2 usage error\n"
          ""},
    {"bench",
        "lang bench - compile-scale gate helper (delegates to scale_gate.py)\n"
          "\n"
          "usage: lang bench [--quick|--standard|--full] [--loc N] [options]\n"
          "\n"
          "options:\n"
          "  --quick, --standard, --full   select corpus scale\n"
          "  --loc N                       generated lines of code\n"
          "  --help, -h                    show this help\n"
          "\n"
          "exit codes: 0 gate passed, 1 gate failed, 2 usage error\n"
          ""},
    {"test",
        "lang test - run in-language tests or conformance fixtures\n"
          "\n"
          "usage: lang test [options] <file.lore>...\n"
          "       lang test [--json] [dirs...]\n"
          "\n"
          "options:\n"
          "  --json                      print schema_version 1 JSON\n"
          "  --native, --vm              select native (default) or legacy VM\n"
          "                              engine (--vm requires make WITH_VM=1)\n"
          "  --engine=vm|native          set execution engine\n"
          "  --filter SUBSTR             select tests by name substring\n"
          "  --layout=decl|compact       select aggregate layout mode\n"
          "  --list                      list selected tests\n"
          "  --changed, --all            select incremental or all tests\n"
          "  --cache-dir DIR             set test cache directory\n"
          "  --help, -h                  show this help\n"
          "\n"
          "exit codes: 0 success, 1 test failure, 2 usage error\n"
          ""},
    {"stdlib-cache",
        "lang stdlib-cache - build/verify deterministic precompiled stdlib headers\n"
          "\n"
          "usage: lang stdlib-cache build [--stdlib DIR] [--out PATH] [--json]\n"
          "       lang stdlib-cache verify [--cache PATH] [--stdlib DIR] [--json]\n"
          "       lang stdlib-cache list [--cache PATH] [--json]\n"
          "\n"
          "options:\n"
          "  --json        print schema_version 1 JSON\n"
          "  --stdlib DIR  stdlib source directory (default: repo/stdlib)\n"
          "  --out PATH    artifact output path for build\n"
          "  --cache PATH  artifact input path for verify/list\n"
          "  --help, -h    show this help\n"
          "\n"
          "exit codes: 0 success, 1 validation failure, 2 usage/IO error\n"
          ""},
    {"qe-demo",
        "lang qe-demo - query-engine smoke demo\n"
          "\n"
          "usage: lang qe-demo [--json] [--help]\n"
          "\n"
          "options:\n"
          "  --json       print schema_version 1 JSON on stdout\n"
          "  --help, -h   show this help\n"
          "\n"
          "exit codes: 0 consistent, 1 inconsistent, 2 usage error\n"
          ""},
    {"report",
        "lang report — auditable status reports (schema_version 1)\n"
          "\n"
          "usage: lang report <kind> [--json] [--from PATH] [--waivers PATH]\n"
          "       lang report --help\n"
          "\n"
          "kinds:\n"
          "  proof-status     summarize build/proof-audit.json\n"
          "  safety-status    summarize build/safety-audit.json (lang audit --json)\n"
          "  compile-speed    summarize compile-bench receipt or status JSON\n"
          "  performance      summarize runtime-bench receipt or status JSON\n"
          "\n"
          "options:\n"
          "  --json           print stable schema_version 1 JSON (default: text)\n"
          "  --from PATH      read the source artifact from PATH instead of the default\n"
          "  --waivers PATH   attach waiver JSON (object of id -> reason) to safety-status\n"
          "  --help           show this help\n"
          "\n"
          "exit codes: 0 report ok, 1 source artifact reports failure, 2 usage/artifact error\n"},
    {"help",
        "lang help - show top-level or command help\n"
          "\n"
          "usage: lang help [command]\n"
          "\n"
          "options:\n"
          "  --help, -h   show top-level help when used as `lang --help`\n"
          ""},
  };
  for (size_t i = 0; i < sizeof(kHelp) / sizeof(kHelp[0]); i++) {
    if (strcmp(cmd, kHelp[i].cmd) == 0) {
      return kHelp[i].text;
    }
  }
  return NULL;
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
  if (flush_stdout_main("qe-demo output") != 0) {
    return 2;
  }
  return consistent ? 0 : 1;
}

/* ---- helpers --------------------------------------------------------- */

static int is_flag(const char *s, const char *name) {
  return strcmp(s, name) == 0;
}

/* Derive the default output path. A trailing ".lore" is stripped; every
 * other input (including extensionless files) gets ".out" appended so the
 * output can never equal the input. */
static char *default_out_path(const char *in) {
  size_t n = strlen(in);
  if (n > 5u && strcmp(in + n - 5u, ".lore") == 0) {
    size_t cut = n - 5u;
    if (cut > 0u && in[cut - 1u] != '/') {
      char *out = (char *)malloc(cut + 1u);
      if (out == NULL) {
        return NULL;
      }
      memcpy(out, in, cut);
      out[cut] = '\0';
      return out;
    }
  }
  char *out = (char *)malloc(n + 5u);
  if (out == NULL) {
    return NULL;
  }
  memcpy(out, in, n);
  memcpy(out + n, ".out", 5u);
  return out;
}

static int make_cloexec_pipe(int fds[2]) {
  if (pipe(fds) != 0) {
    return -1;
  }
  if (fcntl(fds[0], F_SETFD, FD_CLOEXEC) != 0 ||
      fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0) {
    int saved = errno;
    (void)close(fds[0]);
    (void)close(fds[1]);
    errno = saved;
    return -1;
  }
  return 0;
}

static int wait_child_retry(pid_t pid, int *status) {
  for (;;) {
    pid_t w = waitpid(pid, status, 0);
    if (w == pid) {
      return 0;
    }
    if (w < 0 && errno == EINTR) {
      continue;
    }
    return -1;
  }
}

/* Run an external argv (no shell). Returns the child's exit status, 128+signal
 * when signaled, or -1 on fork/wait/exec failure. On exec failure
 * *out_exec_errno receives the child's errno (0 for other failures). */
static int run_execvp(char *const argv[], int *out_exec_errno) {
  if (out_exec_errno != NULL) {
    *out_exec_errno = 0;
  }
  int pipefd[2];
  if (make_cloexec_pipe(pipefd) != 0) {
    if (out_exec_errno != NULL) {
      *out_exec_errno = errno;
    }
    return -1;
  }
  pid_t pid = fork();
  if (pid < 0) {
    int saved = errno;
    (void)close(pipefd[0]);
    (void)close(pipefd[1]);
    if (out_exec_errno != NULL) {
      *out_exec_errno = saved;
    }
    return -1;
  }
  if (pid == 0) {
    (void)close(pipefd[0]);
    execvp(argv[0], argv);
    int err = errno != 0 ? errno : EIO;
    const uint8_t *bytes = (const uint8_t *)&err;
    size_t off = 0;
    while (off < sizeof(err)) {
      ssize_t n = write(pipefd[1], bytes + off, sizeof(err) - off);
      if (n < 0) {
        if (errno == EINTR) {
          continue;
        }
        break;
      }
      off += (size_t)n;
    }
    _exit(127);
  }
  (void)close(pipefd[1]);
  uint8_t errbuf[sizeof(int)];
  size_t got = 0;
  while (got < sizeof(errbuf)) {
    ssize_t n = read(pipefd[0], errbuf + got, sizeof(errbuf) - got);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (n == 0) {
      break;
    }
    got += (size_t)n;
  }
  (void)close(pipefd[0]);
  int status = 0;
  if (wait_child_retry(pid, &status) != 0) {
    if (out_exec_errno != NULL) {
      *out_exec_errno = errno;
    }
    return -1;
  }
  if (got == sizeof(errbuf)) {
    int child_err = 0;
    memcpy(&child_err, errbuf, sizeof(child_err));
    if (out_exec_errno != NULL) {
      *out_exec_errno = child_err;
    }
    return -1;
  }
  if (WIFEXITED(status)) {
    return WEXITSTATUS(status);
  }
  if (WIFSIGNALED(status)) {
    return 128 + WTERMSIG(status);
  }
  return -1;
}

static void report_delegate_failure(const char *program, const char *script,
                                    int err) {
  if (err != 0) {
    const char *hint = "";
    if (err == ENOENT) {
      hint = " (delegate program or script is missing; run from the lang/ "
             "scaffold root)";
    } else if (err == EACCES || err == ENOEXEC) {
      hint = " (delegate is not executable or has a bad interpreter; check "
             "permissions/shebang)";
    }
    fprintf(stderr,
            "lang: error: cannot execute delegate program '%s' for '%s': "
            "%s%s\n",
            program, script, strerror(err), hint);
  } else {
    fprintf(stderr,
            "lang: error: delegate '%s' failed to run or was terminated by "
            "a signal\n",
            script);
  }
}

static int check_delegate_script(const char *script) {
  if (access(script, R_OK) == 0) {
    return 0;
  }
  int saved = errno != 0 ? errno : ENOENT;
  fprintf(stderr,
          "lang: error: delegate script '%s' is missing or unreadable: %s "
          "(run from the lang/ scaffold root)\n",
          script, strerror(saved));
  return 2;
}

static int check_distinct_io(const char *in, const char *out) {
  if (!lang_paths_refer_to_same_file(in, out)) {
    return 0;
  }
  fprintf(stderr,
          "lang: error: refusing to overwrite input '%s' with output '%s' "
          "(input and output must be distinct files)\n",
          in, out);
  return 2;
}

/* ---- command implementations ---------------------------------------- */

static int parse_check_jobs(const char *s, unsigned *out) {
  if (s == NULL || s[0] == '\0') {
    return 0;
  }
  unsigned long v = 0;
  for (const char *p = s; *p != '\0'; p++) {
    if (*p < '0' || *p > '9') {
      return 0;
    }
    v = v * 10u + (unsigned long)(*p - '0');
    if (v > 1024u) {
      return 0;
    }
  }
  if (v < 1u) {
    return 0;
  }
  *out = (unsigned)v;
  return 1;
}

static int cmd_check(int argc, char **argv) {
  int json = 0;
  unsigned jobs = 1;
  int no_cache = 0;
  const char *path = NULL;
  for (int i = 0; i < argc; i++) {
    if (is_flag(argv[i], "--json")) {
      json = 1;
    } else if (strcmp(argv[i], "--no-cache") == 0) {
      no_cache = 1;
    } else if (strncmp(argv[i], "--jobs=", 7) == 0) {
      if (!parse_check_jobs(argv[i] + 7, &jobs)) {
        fprintf(stderr, "lang: error: --jobs requires an integer >= 1 and <= 1024\n");
        return 2;
      }
    } else if (strcmp(argv[i], "--jobs") == 0) {
      if (i + 1 >= argc || !parse_check_jobs(argv[i + 1], &jobs)) {
        fprintf(stderr, "lang: error: --jobs requires an integer >= 1 and <= 1024\n");
        return 2;
      }
      i++;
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
  {
    char perr[512];
    perr[0] = '\0';
    if (!lang_pkg_preflight_path(path, perr, sizeof(perr))) {
      fprintf(stderr, "lang: error: %s\n", perr);
      return 1;
    }
  }
  lang_precompiled_set_enabled(!no_cache);
  return lang_check_path_jobs_opts(path, json, jobs, no_cache);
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

static int set_layout_flag(const char *value, const char *cmd) {
  LangIrLayoutMode mode;
  if (lang_ir_layout_mode_parse(value, &mode) != 0) {
    fprintf(stderr,
            "lang: error: unknown --layout mode '%s' for %s "
            "(expected decl|compact)\n",
            value, cmd);
    return 2;
  }
  lang_ir_set_layout_mode(mode);
  return 0;
}

static int cmd_run(int argc, char **argv) {
  int json = 0;
  int native = -1;
  const char *path = NULL;
  const char *prog_args[256];
  int nprog_args = 0;
  for (int i = 0; i < argc; i++) {
    if (is_flag(argv[i], "--json")) {
      json = 1;
    } else if (is_flag(argv[i], "--native")) {
      native = 1;
    } else if (is_flag(argv[i], "--vm")) {
      native = 0;
    } else if (strncmp(argv[i], "--engine=", 9) == 0) {
      if (parse_engine_name(argv[i] + 9, &native) != 0) {
        fprintf(stderr,
                "lang: error: invalid --engine value '%s' (expected vm or "
                "native)\n",
                argv[i] + 9);
        return 2;
      }
    } else if (strcmp(argv[i], "--engine") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: --engine requires vm or native\n");
        return 2;
      }
      if (parse_engine_name(argv[++i], &native) != 0) {
        fprintf(stderr,
                "lang: error: invalid --engine value '%s' (expected vm or "
                "native)\n",
                argv[i]);
        return 2;
      }
    } else if (strncmp(argv[i], "--layout=", 9) == 0) {
      int lrc = set_layout_flag(argv[i] + 9, "run");
      if (lrc != 0) {
        return lrc;
      }
    } else if (strcmp(argv[i], "--layout") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: --layout requires a value for run\n");
        return 2;
      }
      int lrc = set_layout_flag(argv[++i], "run");
      if (lrc != 0) {
        return lrc;
      }
    } else if (argv[i][0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for run\n", argv[i]);
      return 2;
    } else if (!path) {
      path = argv[i];
    } else if (nprog_args < 255) {
      prog_args[nprog_args++] = argv[i];
    } else {
      fprintf(stderr, "lang: error: too many program arguments\n");
      return 2;
    }
  }
  if (!path) {
    fprintf(stderr, "lang: error: missing input file for 'run'\n");
    return 2;
  }
  if (native < 0) {
    if (default_engine_native(&native) != 0) {
      return 2;
    }
  }
  if (require_engine_available(native) != 0) {
    return 2;
  }
  const char *all[257];
  all[0] = path;
  for (int i = 0; i < nprog_args; i++) {
    all[i + 1] = prog_args[i];
  }
  if (native) {
    return lang_run_native_file_args(path, json, nprog_args + 1, all);
  }
#ifdef LANG_ENABLE_VM
  return lang_vm_run_file_args(path, json, nprog_args + 1, all);
#else
  return 2;
#endif
}

/* `lang build --emit=pie`: emit a direct x86-64 relocatable object to a
 * temporary file, then link it into a deterministic static PIE executable
 * with the built-in linker. */
static int emit_pie_to(const char *path, int opt_level, int json,
                       int min_size, const char *out_path, int backend) {
  return lang_emit_pie_file_opts_path(path, opt_level, json, min_size,
                                      out_path, backend);
}

/* `lang build --backend=direct|fast|arm64 lore.c extra.o...`: emit the raw
 * backend's relocatable object to a temporary file and link it with the
 * additional object/archive inputs through the built-in linker. */
static int emit_raw_link_to(const char *path, const char *out_path,
                            int opt_level, int json, int min_size,
                            int backend, const char *const *extra,
                            int nextra) {
  if (nextra < 0 || nextra > 256) {
    fprintf(stderr, "lang: error: too many build inputs\n");
    return 2;
  }
  const char *inputs[257];
  inputs[0] = path;
  for (int i = 0; i < nextra; i++) {
    inputs[i + 1] = extra[i];
  }
  return lang_build_link_multi_files(inputs, (size_t)nextra + 1u, out_path,
                                     backend, opt_level, json, min_size);
}

static int target_has_unsupported_os(const char *value) {
  static const char *const bad[] = {
      "apple", "darwin", "macos", "windows", "mingw", "win32", "w64",
      "freebsd", "netbsd", "openbsd", "dragonfly", "android", "wasm",
      "none-elf", NULL};
  for (size_t i = 0; bad[i] != NULL; i++) {
    if (strstr(value, bad[i]) != NULL) {
      return 1;
    }
  }
  return 0;
}

/* Parse a build/link target selector. Plain architecture shorthands
 * (`x86_64`, `aarch64`, `riscv64`) and Linux ELF triples
 * (`x86_64-linux-gnu`, `aarch64-linux-gnu`, `riscv64-linux-gnu`,
 * `*-unknown-linux-musl`, ...) are accepted. macOS/Darwin and Windows
 * triples are rejected explicitly instead of guessing an ELF output;
 * unknown architectures remain unknown-target usage errors. */
static int parse_target_value(const char *flag, const char *value,
                              const char **out_arch, int *out_triple) {
  if (out_triple != NULL) {
    *out_triple = 0;
  }
  if (strcmp(value, "x86_64") == 0 || strcmp(value, "aarch64") == 0 ||
      strcmp(value, "riscv64") == 0) {
    *out_arch = value;
    return 0;
  }
  if (target_has_unsupported_os(value)) {
    fprintf(stderr,
            "lang: error: unsupported target '%s' for %s: only Linux ELF "
            "x86-64/AArch64/RISC-V 64 targets are supported; macOS/Darwin "
            "and Windows are explicitly outside the supported and verified "
            "target set (see docs/tcb.md)\n",
            value, flag);
    return 2;
  }
  const char *arch = NULL;
  const char *rest = NULL;
  if (strncmp(value, "x86_64-", 7) == 0) {
    arch = "x86_64";
    rest = value + 7;
  } else if (strncmp(value, "aarch64-", 8) == 0) {
    arch = "aarch64";
    rest = value + 8;
  } else if (strncmp(value, "arm64-", 6) == 0) {
    arch = "aarch64";
    rest = value + 6;
  } else if (strncmp(value, "riscv64-", 8) == 0) {
    arch = "riscv64";
    rest = value + 8;
  }
  if (arch == NULL) {
    /* Unsupported-OS architectures are still recognized for a clearer
     * diagnostic, e.g. arm64-apple-darwin. */
    if (strstr(value, "-") != NULL &&
        (strncmp(value, "arm64-", 6) == 0 ||
         strncmp(value, "aarch64-", 8) == 0 ||
         strncmp(value, "x86_64-", 7) == 0 ||
         strncmp(value, "riscv64-", 8) == 0)) {
      arch = strncmp(value, "x86_64-", 7) == 0
                 ? "x86_64"
                 : (strncmp(value, "riscv64-", 8) == 0 ? "riscv64"
                                                       : "aarch64");
      rest = strchr(value, '-') + 1;
    } else {
      fprintf(stderr,
              "lang: error: unknown target '%s' for %s "
              "(expected x86_64|aarch64|riscv64 or a Linux ELF triple such "
              "as x86_64-linux-gnu|aarch64-linux-gnu|"
              "riscv64-linux-gnu)\n",
              value, flag);
      return 2;
    }
  }
  if (target_has_unsupported_os(rest)) {
    fprintf(stderr,
            "lang: error: unsupported target '%s' for %s: only Linux ELF "
            "x86-64/AArch64/RISC-V 64 targets are supported; macOS/Darwin "
            "and Windows are explicitly outside the supported and verified "
            "target set (see docs/tcb.md)\n",
            value, flag);
    return 2;
  }
  static const char *const linux_suffixes[] = {
      "linux", "linux-gnu", "linux-musl", "linux-elf",
      "unknown-linux", "unknown-linux-gnu", "unknown-linux-musl",
      "pc-linux", "pc-linux-gnu", NULL};
  int ok = 0;
  for (size_t i = 0; linux_suffixes[i] != NULL; i++) {
    if (strcmp(rest, linux_suffixes[i]) == 0) {
      ok = 1;
      break;
    }
  }
  if (!ok) {
    fprintf(stderr,
            "lang: error: unknown target '%s' for %s "
            "(expected x86_64|aarch64|riscv64 or a Linux ELF triple such as "
            "x86_64-linux-gnu|aarch64-linux-gnu|riscv64-linux-gnu)\n",
            value, flag);
    return 2;
  }
  *out_arch = arch;
  if (out_triple != NULL) {
    *out_triple = 1;
  }
  return 0;
}

static int parse_build_llvm_target(const char *flag, const char *value,
                                   const char **out_target, int *seen,
                                   int *out_triple) {
  const char *arch = NULL;
  int triple = 0;
  if (parse_target_value(flag, value, &arch, &triple) != 0) {
    return 2;
  }
  *out_target = arch;
  *seen = 1;
  if (out_triple != NULL) {
    *out_triple = triple;
  }
  return 0;
}

static int cmd_build(int argc, char **argv) {
  const char *path = NULL;
  const char *out = NULL;
  const char *emit = NULL;
  const char *backend = NULL;
  const char *fallback = NULL;
  int opt = 0;
  int opt_seen = 0;
  int json = 0;
  int min_size = 0;
  int no_cache = 0;
  const char *cache_dir = NULL;
  const char *cache_report = NULL;
  int lto_seen = 0;
  int pgo_seen = 0;
  int llvm_pgo_mode = 0; /* 0 none, 1 generate, 2 use */
  const char *pgo_profile = NULL;
  int pgo_profile_seen = 0;
  const char *pgo_extra_profiles[64];
  int pgo_extra_profile_count = 0;
  const char *autofdo = NULL;
  int autofdo_seen = 0;
  int pgo_train_seen = 0;
  int pgo_runs = 1;
  int pgo_runs_seen = 0;
  int bolt_seen = 0;
  const char *bolt_profile = NULL;
  int bolt_profile_seen = 0;
  int llvm_report_seen = 0;
  const char *llvm_target = NULL;
  const char *llvm_target_flag = "--target";
  int llvm_target_seen = 0;
  int llvm_target_triple = 0;
  const char *sysroot = NULL;
  const char *llvm_lld = NULL;
  int llvm_lld_seen = 0;
  int keep_temps_seen = 0;
  const char *ir_profile = NULL;
  int ir_profile_seen = 0;
  const char *profile_out = NULL;
  int profile_out_seen = 0;
  const char *extra_paths[256];
  int extra_path_count = 0;
  int runtime_mode = LANG_RUNTIME_INLINE;
  int runtime_seen = 0;
  int runtime_inline_explicit = 0;
  unsigned jobs = 1u;
  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (is_flag(a, "--json")) {
      json = 1;
    } else if (strcmp(a, "--no-cache") == 0) {
      no_cache = 1;
    } else if (strncmp(a, "--cache-dir=", 12) == 0) {
      cache_dir = a + 12;
      if (cache_dir[0] == '\0') {
        fprintf(stderr, "lang: error: --cache-dir requires a non-empty path\n");
        return 2;
      }
    } else if (strcmp(a, "--cache-dir") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: --cache-dir requires a path for build\n");
        return 2;
      }
      cache_dir = argv[++i];
    } else if (strncmp(a, "--cache-report=", 15) == 0) {
      cache_report = a + 15;
      if (cache_report[0] == '\0') {
        fprintf(stderr,
                "lang: error: --cache-report requires a non-empty path\n");
        return 2;
      }
    } else if (strcmp(a, "--cache-report") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr,
                "lang: error: --cache-report requires a path for build\n");
        return 2;
      }
      cache_report = argv[++i];
    } else if (strncmp(a, "--jobs=", 7) == 0) {
      if (!parse_check_jobs(a + 7, &jobs)) {
        fprintf(stderr,
                "lang: error: --jobs requires an integer >= 1 and <= 1024\n");
        return 2;
      }
    } else if (strcmp(a, "--jobs") == 0) {
      if (i + 1 >= argc || !parse_check_jobs(argv[i + 1], &jobs)) {
        fprintf(stderr,
                "lang: error: --jobs requires an integer >= 1 and <= 1024\n");
        return 2;
      }
      i++;
    } else if (strcmp(a, "--min-size") == 0) {
      min_size = 1;
    } else if (strcmp(a, "--link-runtime") == 0) {
      runtime_mode = LANG_RUNTIME_SHARED;
      runtime_seen = 1;
    } else if (strncmp(a, "--runtime=", 10) == 0) {
      const char *val = a + 10;
      if (strcmp(val, "shared") == 0) {
        runtime_mode = LANG_RUNTIME_SHARED;
        runtime_inline_explicit = 0;
      } else if (strcmp(val, "inline") == 0) {
        runtime_mode = LANG_RUNTIME_INLINE;
        runtime_inline_explicit = 1;
      } else {
        fprintf(stderr,
                "lang: error: unknown --runtime mode '%s' "
                "(expected inline|shared)\n",
                val);
        return 2;
      }
      runtime_seen = 1;
    } else if (strcmp(a, "--runtime") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: --runtime requires a value for build\n");
        return 2;
      }
      const char *val = argv[++i];
      if (strcmp(val, "shared") == 0) {
        runtime_mode = LANG_RUNTIME_SHARED;
        runtime_inline_explicit = 0;
      } else if (strcmp(val, "inline") == 0) {
        runtime_mode = LANG_RUNTIME_INLINE;
        runtime_inline_explicit = 1;
      } else {
        fprintf(stderr,
                "lang: error: unknown --runtime mode '%s' "
                "(expected inline|shared)\n",
                val);
        return 2;
      }
      runtime_seen = 1;
    } else if (strcmp(a, "--lto") == 0) {
      lto_seen = 1;
    } else if (strncmp(a, "--pgo=", 6) == 0) {
      if (strcmp(a + 6, "generate") == 0) {
        llvm_pgo_mode = 1;
      } else if (strcmp(a + 6, "use") == 0) {
        llvm_pgo_mode = 2;
      } else {
        fprintf(stderr, "lang: error: unknown --pgo mode '%s' "
                        "(expected generate|use)\n", a + 6);
        return 2;
      }
      pgo_seen = 1;
    } else if (strncmp(a, "--pgo-profile=", 14) == 0) {
      const char *pp = a + 14;
      if (pp[0] == '\0') {
        fprintf(stderr,
                "lang: error: --pgo-profile requires a non-empty path\n");
        return 2;
      }
      if (pgo_profile_seen) {
        if (pgo_extra_profile_count >= 64) {
          fprintf(stderr,
                  "lang: error: at most 64 --pgo-profile inputs are allowed\n");
          return 2;
        }
        pgo_extra_profiles[pgo_extra_profile_count++] = pp;
      } else {
        pgo_profile = pp;
      }
      pgo_profile_seen = 1;
    } else if (strcmp(a, "--pgo-profile") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr,
                "lang: error: --pgo-profile requires a path for build\n");
        return 2;
      }
      const char *pp = argv[++i];
      if (pgo_profile_seen) {
        if (pgo_extra_profile_count >= 64) {
          fprintf(stderr,
                  "lang: error: at most 64 --pgo-profile inputs are allowed\n");
          return 2;
        }
        pgo_extra_profiles[pgo_extra_profile_count++] = pp;
      } else {
        pgo_profile = pp;
      }
      pgo_profile_seen = 1;
    } else if (strcmp(a, "--pgo-train") == 0) {
      pgo_train_seen = 1;
    } else if (strncmp(a, "--pgo-runs=", 11) == 0) {
      if (parse_positive_int_flag(a + 11, &pgo_runs) != 0) {
        fprintf(stderr,
                "lang: error: --pgo-runs must be an integer >= 1\n");
        return 2;
      }
      pgo_runs_seen = 1;
    } else if (strcmp(a, "--pgo-runs") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr,
                "lang: error: --pgo-runs requires a value for build\n");
        return 2;
      }
      if (parse_positive_int_flag(argv[++i], &pgo_runs) != 0) {
        fprintf(stderr,
                "lang: error: --pgo-runs must be an integer >= 1\n");
        return 2;
      }
      pgo_runs_seen = 1;
    } else if (strncmp(a, "--autofdo=", 10) == 0) {
      autofdo = a + 10;
      autofdo_seen = 1;
      if (autofdo[0] == '\0') {
        fprintf(stderr, "lang: error: --autofdo requires a non-empty path\n");
        return 2;
      }
    } else if (strcmp(a, "--autofdo") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: --autofdo requires a path for build\n");
        return 2;
      }
      autofdo = argv[++i];
      autofdo_seen = 1;
    } else if (strcmp(a, "--bolt") == 0) {
      bolt_seen = 1;
    } else if (strncmp(a, "--bolt-profile=", 15) == 0) {
      bolt_profile = a + 15;
      bolt_profile_seen = 1;
      if (bolt_profile[0] == '\0') {
        fprintf(stderr,
                "lang: error: --bolt-profile requires a non-empty path\n");
        return 2;
      }
    } else if (strcmp(a, "--bolt-profile") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr,
                "lang: error: --bolt-profile requires a path for build\n");
        return 2;
      }
      bolt_profile = argv[++i];
      bolt_profile_seen = 1;
    } else if (strcmp(a, "--llvm-report") == 0) {
      llvm_report_seen = 1;
    } else if (strncmp(a, "--target=", 9) == 0) {
      if (parse_build_llvm_target("--target", a + 9, &llvm_target,
                                  &llvm_target_seen,
                                  &llvm_target_triple) != 0) {
        return 2;
      }
      llvm_target_flag = "--target";
    } else if (strcmp(a, "--target") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr,
                "lang: error: --target requires a target "
                "(x86_64|aarch64) for build\n");
        return 2;
      }
      if (parse_build_llvm_target("--target", argv[++i], &llvm_target,
                                  &llvm_target_seen,
                                  &llvm_target_triple) != 0) {
        return 2;
      }
      llvm_target_flag = "--target";
    } else if (strncmp(a, "--llvm-target=", 14) == 0) {
      if (parse_build_llvm_target("--llvm-target", a + 14, &llvm_target,
                                  &llvm_target_seen,
                                  &llvm_target_triple) != 0) {
        return 2;
      }
      llvm_target_flag = "--llvm-target";
    } else if (strcmp(a, "--llvm-target") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr,
                "lang: error: --llvm-target requires a target "
                "(x86_64|aarch64) for build\n");
        return 2;
      }
      if (parse_build_llvm_target("--llvm-target", argv[++i], &llvm_target,
                                  &llvm_target_seen,
                                  &llvm_target_triple) != 0) {
        return 2;
      }
      llvm_target_flag = "--llvm-target";
    } else if (strncmp(a, "--sysroot=", 10) == 0) {
      sysroot = a + 10;
      if (sysroot[0] == '\0') {
        fprintf(stderr, "lang: error: --sysroot requires a non-empty path\n");
        return 2;
      }
    } else if (strcmp(a, "--sysroot") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: --sysroot requires a path for build\n");
        return 2;
      }
      sysroot = argv[++i];
    } else if (strncmp(a, "--lld=", 6) == 0) {
      llvm_lld = a + 6;
      llvm_lld_seen = 1;
      if (llvm_lld[0] == '\0') {
        fprintf(stderr, "lang: error: --lld requires a non-empty path\n");
        return 2;
      }
    } else if (strcmp(a, "--lld") == 0 || strcmp(a, "--llvm-lld") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr,
                "lang: error: %s requires a linker path for build\n", a);
        return 2;
      }
      llvm_lld = argv[++i];
      llvm_lld_seen = 1;
    } else if (strncmp(a, "--llvm-lld=", 11) == 0) {
      llvm_lld = a + 11;
      llvm_lld_seen = 1;
      if (llvm_lld[0] == '\0') {
        fprintf(stderr,
                "lang: error: --llvm-lld requires a non-empty path\n");
        return 2;
      }
    } else if (strcmp(a, "--keep-temps") == 0) {
      keep_temps_seen = 1;
    } else if (strncmp(a, "--ir-profile=", 13) == 0) {
      if (ir_profile_seen) {
        fprintf(stderr,
                "lang: error: --ir-profile may only be specified once\n");
        return 2;
      }
      ir_profile = a + 13;
      ir_profile_seen = 1;
      if (ir_profile[0] == '\0') {
        fprintf(stderr,
                "lang: error: --ir-profile requires a non-empty path\n");
        return 2;
      }
    } else if (strcmp(a, "--ir-profile") == 0) {
      if (ir_profile_seen) {
        fprintf(stderr,
                "lang: error: --ir-profile may only be specified once\n");
        return 2;
      }
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr,
                "lang: error: --ir-profile requires a profile path for build\n");
        return 2;
      }
      ir_profile = argv[++i];
      ir_profile_seen = 1;
    } else if (strncmp(a, "--profile-out=", 14) == 0) {
      if (profile_out_seen) {
        fprintf(stderr,
                "lang: error: --profile-out may only be specified once\n");
        return 2;
      }
      profile_out = a + 14;
      profile_out_seen = 1;
      if (profile_out[0] == '\0') {
        fprintf(stderr,
                "lang: error: --profile-out requires a non-empty path\n");
        return 2;
      }
    } else if (strcmp(a, "--profile-out") == 0) {
      if (profile_out_seen) {
        fprintf(stderr,
                "lang: error: --profile-out may only be specified once\n");
        return 2;
      }
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr,
                "lang: error: --profile-out requires a profile path for "
                "build\n");
        return 2;
      }
      profile_out = argv[++i];
      profile_out_seen = 1;
    } else if (strncmp(a, "--layout=", 9) == 0) {
      int lrc = set_layout_flag(a + 9, "build");
      if (lrc != 0) {
        return lrc;
      }
    } else if (strcmp(a, "--layout") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: --layout requires a value for build\n");
        return 2;
      }
      int lrc = set_layout_flag(argv[++i], "build");
      if (lrc != 0) {
        return lrc;
      }
    } else if (strncmp(a, "--backend=", 10) == 0) {
      backend = a + 10;
    } else if (strcmp(a, "--backend") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "lang: error: --backend requires a value for build\n");
        return 2;
      }
      backend = argv[++i];
    } else if (strncmp(a, "--fallback=", 11) == 0) {
      fallback = a + 11;
    } else if (strcmp(a, "--fallback") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "lang: error: --fallback requires a value for build\n");
        return 2;
      }
      fallback = argv[++i];
    } else if (strncmp(a, "--emit=", 7) == 0) {
      emit = a + 7;
      if (strcmp(emit, "ir") != 0 && strcmp(emit, "ir-json") != 0 &&
          strcmp(emit, "asm") != 0 &&
          strcmp(emit, "obj") != 0 && strcmp(emit, "elf") != 0 &&
          strcmp(emit, "pie") != 0 && strcmp(emit, "shared") != 0 &&
          strcmp(emit, "c-header") != 0) {
        fprintf(stderr, "lang: error: unknown --emit target '%s' "
                        "(expected ir|ir-json|asm|obj|elf|pie|shared|"
                        "c-header)\n", emit);
        return 2;
      }
    } else if (strcmp(a, "--emit") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "lang: error: --emit requires a target for build\n");
        return 2;
      }
      emit = argv[++i];
      if (strcmp(emit, "ir") != 0 && strcmp(emit, "ir-json") != 0 &&
          strcmp(emit, "asm") != 0 &&
          strcmp(emit, "obj") != 0 && strcmp(emit, "elf") != 0 &&
          strcmp(emit, "pie") != 0 && strcmp(emit, "shared") != 0 &&
          strcmp(emit, "c-header") != 0) {
        fprintf(stderr, "lang: error: unknown --emit target '%s' "
                        "(expected ir|ir-json|asm|obj|elf|pie|shared|"
                        "c-header)\n", emit);
        return 2;
      }
    } else if (strcmp(a, "-o") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: -o requires an output path for build\n");
        return 2;
      }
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
    } else if (extra_path_count < (int)(sizeof(extra_paths) /
                                         sizeof(extra_paths[0]))) {
      extra_paths[extra_path_count++] = a;
    } else {
      fprintf(stderr, "lang: error: too many build inputs\n");
      return 2;
    }
  }
  const char *be = backend != NULL ? backend : "direct";
  if (strcmp(be, "direct") != 0 && strcmp(be, "llvm") != 0 &&
      strcmp(be, "fast") != 0 && strcmp(be, "arm64") != 0 &&
      strcmp(be, "riscv64") != 0 && strcmp(be, "lean-x64") != 0 &&
      strcmp(be, "auto") != 0) {
    fprintf(stderr,
            "lang: error: unknown backend '%s' "
            "(expected direct|arm64|fast|llvm|riscv64|lean-x64|auto)\n",
            be);
    return 2;
  }
  int verified_backend = strcmp(be, "lean-x64") == 0 ||
                         strcmp(be, "auto") == 0;
  if (fallback != NULL) {
    if (strcmp(be, "auto") != 0) {
      fprintf(stderr,
              "lang: error: --fallback is only valid with --backend=auto\n");
      return 2;
    }
    if (strcmp(fallback, "none") != 0 && strcmp(fallback, "native") != 0 &&
        strcmp(fallback, "direct") != 0 && strcmp(fallback, "fast") != 0) {
      fprintf(stderr,
              "lang: error: unknown --fallback value '%s' "
              "(expected none|native|direct|fast)\n", fallback);
      return 2;
    }
    if (strcmp(fallback, "native") == 0) {
      fallback = "direct";
    }
  }
  if (!path) {
    fprintf(stderr, "lang: error: missing input file for 'build'\n");
    return 2;
  }
  if (sysroot != NULL) {
    struct stat sst;
    if (stat(sysroot, &sst) != 0 || !S_ISDIR(sst.st_mode)) {
      fprintf(stderr,
              "lang: error: --sysroot '%s' does not exist or is not a "
              "readable directory\n",
              sysroot);
      return 2;
    }
  }
  {
    char perr[512];
    perr[0] = '\0';
    if (!lang_pkg_preflight_path(path, perr, sizeof(perr))) {
      fprintf(stderr, "lang: error: %s\n", perr);
      return 1;
    }
  }
  lang_build_set_jobs(jobs);
  lang_driver_set_no_cache(no_cache);
  {
    const char *env_cache = getenv("LANG_BUILD_CACHE");
    int cache_enabled = 1;
    if (env_cache != NULL &&
        (strcmp(env_cache, "0") == 0 || strcmp(env_cache, "false") == 0 ||
         strcmp(env_cache, "off") == 0 || strcmp(env_cache, "no") == 0 ||
         strcmp(env_cache, "disabled") == 0 ||
         strcmp(env_cache, "none") == 0)) {
      cache_enabled = 0;
    }
    if (no_cache) {
      cache_enabled = 0;
    }
    if (cache_dir == NULL) {
      const char *env_dir = getenv("LANG_BUILD_CACHE_DIR");
      if (env_dir != NULL && env_dir[0] != '\0') {
        cache_dir = env_dir;
      }
    }
    if (cache_report == NULL) {
      const char *env_report = getenv("LANG_BUILD_CACHE_REPORT");
      if (env_report != NULL && env_report[0] != '\0') {
        cache_report = env_report;
      }
    }
    lang_build_set_cache_dir(cache_dir);
    lang_build_set_cache_enabled(cache_enabled);
    lang_precompiled_set_enabled(cache_enabled);
    lang_build_cache_reset_receipts();
    if (cache_enabled) {
      cli_source_graph_enable(1);
    }
  }
  int target_is_arm = llvm_target_seen && llvm_target != NULL &&
                      strcmp(llvm_target, "aarch64") == 0;
  int target_is_rv = llvm_target_seen && llvm_target != NULL &&
                     strcmp(llvm_target, "riscv64") == 0;
  if (strcmp(be, "llvm") != 0 && llvm_target_seen) {
    if (verified_backend) {
      fprintf(stderr,
              "lang: error: --target is not supported with "
              "--backend=lean-x64/auto (Linux x86-64 ELF64 only)\n");
      return 2;
    }
    if (strcmp(be, "riscv64") == 0 && !target_is_rv) {
      fprintf(stderr,
              "lang: error: --target=%s conflicts with --backend=riscv64 "
              "(RISC-V 64 only)\n",
              llvm_target);
      return 2;
    }
    if (strcmp(be, "fast") == 0 && target_is_rv) {
      fprintf(stderr,
              "lang: error: --target=%s conflicts with --backend=fast "
              "(x86-64/AArch64 only)\n",
              llvm_target);
      return 2;
    }
    if (strcmp(be, "arm64") == 0 && !target_is_arm) {
      fprintf(stderr,
              "lang: error: --target=%s conflicts with --backend=arm64 "
              "(AArch64 only)\n",
              llvm_target);
      return 2;
    }
    if (strcmp(be, "direct") == 0 && llvm_target_triple &&
        target_is_arm) {
      be = "arm64";
    }
    if (strcmp(be, "direct") == 0 && target_is_rv) {
      be = "riscv64";
    }
  } else if (strcmp(be, "llvm") != 0 && !llvm_target_seen) {
    /* default direct backend on the host */
  }
  int is_llvm = strcmp(be, "llvm") == 0;
  if (profile_out != NULL) {
    if (emit != NULL) {
      fprintf(stderr,
              "lang: error: --profile-out is only supported for executable "
              "builds (not --emit)\n");
      return 2;
    }
    if (extra_path_count > 0) {
      fprintf(stderr,
              "lang: error: --profile-out is not supported with multiple "
              "build inputs\n");
      return 2;
    }
    if (ir_profile != NULL) {
      fprintf(stderr,
              "lang: error: --profile-out cannot be combined with "
              "--ir-profile (collect an unguided profile first, merge it, "
              "then rebuild with --ir-profile)\n");
      return 2;
    }
    if (strcmp(be, "riscv64") == 0) {
      fprintf(stderr,
              "lang: error: --profile-out is not supported with "
              "--backend=riscv64 (runtime profile instrumentation requires "
              "shared string/OS builtins)\n");
      return 2;
    }
    if (verified_backend) {
      fprintf(stderr,
              "lang: error: --profile-out is not supported with "
              "--backend=lean-x64/auto (the verified Lean backend emits no "
              "instrumented runtime)\n");
      return 2;
    }
    if (lang_paths_refer_to_same_file(path, profile_out)) {
      fprintf(stderr,
              "lang: error: refusing to use input '%s' as --profile-out "
              "(profile output must be distinct from the source)\n",
              path);
      return 2;
    }
    if (out != NULL && lang_paths_refer_to_same_file(out, profile_out)) {
      fprintf(stderr,
              "lang: error: refusing to use executable output '%s' as "
              "--profile-out (profile output must be distinct from -o)\n",
              out);
      return 2;
    }
  }
  if (extra_path_count > 0 && emit != NULL) {
    fprintf(stderr,
            "lang: error: multiple build inputs are only supported for "
            "executable output (not --emit)\n");
    return 2;
  }
  if (emit != NULL && strcmp(emit, "c-header") == 0) {
    if (ir_profile != NULL) {
      fprintf(stderr,
              "lang: error: --ir-profile is not supported with "
              "--emit=c-header (header emission does not optimize IR)\n");
      return 2;
    }
    if (out != NULL) {
      int same = check_distinct_io(path, out);
      if (same != 0) {
        return same;
      }
    }
    int erc = lang_emit_c_header_file_opts_path(path, json, out);
    if (cache_report != NULL) {
      int rrc = lang_build_cache_write_report(cache_report, erc == 0, jobs);
      if (erc == 0 && rrc != 0) {
        erc = rrc;
      }
    }
    return erc;
  }
  if (verified_backend && ir_profile != NULL) {
    fprintf(stderr,
            "lang: error: --ir-profile is not supported with "
            "--backend=lean-x64/auto\n");
    return 2;
  }
  lang_build_set_ir_profile(ir_profile);
  lang_build_set_profile_out(profile_out);
  int fast_arm64 = strcmp(be, "fast") == 0 && llvm_target_seen &&
                   llvm_target != NULL &&
                   strcmp(llvm_target, "aarch64") == 0;
  if (bolt_profile_seen && !bolt_seen) {
    fprintf(stderr, "lang: error: --bolt-profile requires --bolt\n");
    return 2;
  }
  if (pgo_profile_seen && !pgo_seen) {
    fprintf(stderr, "lang: error: --pgo-profile requires --pgo=generate|use\n");
    return 2;
  }
  if (pgo_train_seen && llvm_pgo_mode != 1) {
    fprintf(stderr, "lang: error: --pgo-train requires --pgo=generate\n");
    return 2;
  }
  if (pgo_runs_seen && llvm_pgo_mode != 1) {
    fprintf(stderr, "lang: error: --pgo-runs requires --pgo=generate\n");
    return 2;
  }
  if (llvm_pgo_mode == 2 && !pgo_profile_seen) {
    fprintf(stderr, "lang: error: --pgo=use requires --pgo-profile=PATH\n");
    return 2;
  }
  if (!is_llvm) {
    const char *bad = NULL;
    if (lto_seen) {
      bad = "--lto";
    } else if (pgo_seen) {
      bad = "--pgo";
    } else if (pgo_profile_seen) {
      bad = "--pgo-profile";
    } else if (pgo_train_seen) {
      bad = "--pgo-train";
    } else if (pgo_runs_seen) {
      bad = "--pgo-runs";
    } else if (autofdo_seen) {
      bad = "--autofdo";
    } else if (bolt_seen) {
      bad = "--bolt";
    } else if (bolt_profile_seen) {
      bad = "--bolt-profile";
    } else if (llvm_lld_seen) {
      bad = "--lld";
    } else if (llvm_report_seen) {
      bad = "--llvm-report";
    } else if (llvm_target_seen && strcmp(be, "fast") != 0 &&
               strcmp(be, "llvm") != 0 && !llvm_target_triple &&
               !(strcmp(be, "arm64") == 0 && target_is_arm) &&
               !(strcmp(be, "riscv64") == 0 && target_is_rv)) {
      bad = llvm_target_flag;
    } else if (keep_temps_seen) {
      bad = "--keep-temps";
    }
    if (bad != NULL) {
      fprintf(stderr,
              "lang: error: %s is only supported with --backend=llvm\n",
              bad);
      return 2;
    }
  }
  if (!is_llvm && sysroot != NULL) {
    (void)setenv("LANG_SYSROOT", sysroot, 1);
  }
  if (is_llvm && runtime_seen && runtime_inline_explicit) {
    fprintf(stderr,
            "lang: error: --runtime=inline is not supported with "
            "--backend=llvm (LLVM always links the shared runtime)\n");
    return 2;
  }
  if (emit != NULL && runtime_mode == LANG_RUNTIME_SHARED) {
    fprintf(stderr,
            "lang: error: --runtime=shared is only supported for executable "
            "builds (not --emit)\n");
    return 2;
  }
  if (emit != NULL) {
    if (!is_llvm && strcmp(emit, "shared") == 0) {
      fprintf(stderr,
              "lang: error: --emit=shared is only supported with "
              "--backend=llvm\n");
      return 2;
    }
    if (strcmp(be, "llvm") == 0 && strcmp(emit, "obj") != 0 &&
        strcmp(emit, "asm") != 0 && strcmp(emit, "ir") != 0 &&
        strcmp(emit, "ir-json") != 0 &&
        strcmp(emit, "shared") != 0) {
      fprintf(stderr,
              "lang: error: --emit=%s is not supported with --backend=llvm "
              "(LLVM backend supports executables plus "
              "--emit=ir|ir-json|obj|asm|shared)\n",
              emit);
      return 2;
    }
    if (is_llvm && strcmp(emit, "ir") == 0 && lto_seen) {
      fprintf(stderr,
              "lang: error: --lto is not supported with "
              "--backend=llvm --emit=ir (textual LLVM IR is emitted without "
              "running LTO; use --emit=obj or an executable build)\n");
      return 2;
    }
    if (is_llvm && strcmp(emit, "ir") == 0 && autofdo_seen) {
      fprintf(stderr,
              "lang: error: --autofdo is not supported with "
              "--backend=llvm --emit=ir (no clang invocation; use --emit=obj "
              "or an executable build)\n");
      return 2;
    }
    if (is_llvm && strcmp(emit, "ir") == 0 && pgo_seen) {
      fprintf(stderr,
              "lang: error: --pgo is not supported with "
              "--backend=llvm --emit=ir (no clang invocation; use --emit=obj "
              "or an executable build)\n");
      return 2;
    }
    if (is_llvm && strcmp(emit, "ir") == 0 && bolt_seen) {
      fprintf(stderr,
              "lang: error: --bolt is not supported with "
              "--backend=llvm --emit=ir (BOLT needs a linked executable)\n");
      return 2;
    }
    if (verified_backend && strcmp(emit, "ir") != 0 &&
        strcmp(emit, "ir-json") != 0) {
      fprintf(stderr,
              "lang: error: --emit=%s is not supported with "
              "--backend=lean-x64/auto (supported: executable build, ir, "
              "ir-json)\n",
              emit);
      return 2;
    }
    if (out != NULL) {
      int same = check_distinct_io(path, out);
      if (same != 0) {
        return same;
      }
    }
    if (strcmp(emit, "ir-json") == 0) {
      int erc = lang_emit_ir_json_file_opts_path(path, opt_seen ? opt : 1,
                                                 json, min_size, out);
      if (cache_report != NULL) {
        int rrc = lang_build_cache_write_report(cache_report, erc == 0, jobs);
        if (erc == 0 && rrc != 0) {
          erc = rrc;
        }
      }
      return erc;
    }
    if (!is_llvm) {
      if (strcmp(emit, "ir") == 0) {
        int erc = lang_emit_ir_file_opts_path(path, opt_seen ? opt : 1, json,
                                              min_size, out);
        if (cache_report != NULL) {
          int rrc = lang_build_cache_write_report(cache_report, erc == 0,
                                                  jobs);
          if (erc == 0 && rrc != 0) {
            erc = rrc;
          }
        }
        return erc;
      }
      int erc;
      if (strcmp(be, "riscv64") == 0) {
        if (strcmp(emit, "asm") == 0) {
          erc = lang_emit_riscv64_asm_file_opts_path(path, opt, json,
                                                     min_size, out);
        } else if (strcmp(emit, "obj") == 0) {
          erc = lang_emit_riscv64_obj_file_opts_path(path, opt, json,
                                                     min_size, out);
        } else if (strcmp(emit, "elf") == 0) {
          erc = lang_emit_riscv64_elf_file_opts_path(path, opt, json,
                                                     min_size, out);
        } else if (strcmp(emit, "pie") == 0) {
          fprintf(stderr,
                  "lang: error: --emit=pie is not supported with "
                  "--backend=riscv64 (no RISC-V linker/PIE support)\n");
          return 2;
        } else {
          fprintf(stderr,
                  "lang: error: --emit=%s is not supported with "
                  "--backend=riscv64 (supported: asm|obj|elf)\n",
                  emit);
          return 2;
        }
      } else if (strcmp(be, "arm64") == 0) {
        if (strcmp(emit, "asm") == 0) {
          erc = lang_emit_arm64_asm_file_opts_path(path, opt, json, min_size,
                                                   out);
        } else if (strcmp(emit, "obj") == 0) {
          erc = lang_emit_arm64_obj_file_opts_path(path, opt, json, min_size,
                                                   out);
        } else if (strcmp(emit, "pie") == 0) {
          erc = emit_pie_to(path, opt, json, min_size, out, 2);
        } else {
          erc = lang_emit_arm64_elf_file_opts_path(path, opt, json, min_size,
                                                   out);
        }
      } else if (strcmp(be, "fast") == 0) {
        if (fast_arm64) {
          if (strcmp(emit, "asm") == 0) {
            erc = lang_emit_fast_arm64_asm_file_opts_path(path, opt, json,
                                                          min_size, out);
          } else if (strcmp(emit, "obj") == 0) {
            erc = lang_emit_fast_arm64_obj_file_opts_path(path, opt, json,
                                                          min_size, out);
          } else if (strcmp(emit, "pie") == 0) {
            erc = emit_pie_to(path, opt, json, min_size, out, 3);
          } else {
            erc = lang_emit_fast_arm64_elf_file_opts_path(path, opt, json,
                                                          min_size, out);
          }
        } else if (strcmp(emit, "asm") == 0) {
          erc = lang_emit_fast_asm_file_opts_path(path, opt, json, min_size,
                                                  out);
        } else if (strcmp(emit, "obj") == 0) {
          erc = lang_emit_fast_obj_file_opts_path(path, opt, json, min_size,
                                                  out);
        } else if (strcmp(emit, "pie") == 0) {
          erc = emit_pie_to(path, opt, json, min_size, out, 1);
        } else {
          erc = lang_emit_fast_elf_file_opts_path(path, opt, json, min_size,
                                                  out);
        }
      } else if (strcmp(emit, "asm") == 0) {
        erc = lang_emit_asm_file_opts_path(path, opt, json, min_size, out);
      } else if (strcmp(emit, "obj") == 0) {
        erc = lang_emit_obj_file_opts_path(path, opt, json, min_size, out);
      } else if (strcmp(emit, "pie") == 0) {
        erc = emit_pie_to(path, opt, json, min_size, out, 0);
      } else {
        erc = lang_emit_elf_file_opts_path(path, opt, json, min_size, out);
      }
      if (cache_report != NULL) {
        int rrc = lang_build_cache_write_report(cache_report, erc == 0, jobs);
        if (erc == 0 && rrc != 0) {
          erc = rrc;
        }
      }
      return erc;
    }
  }
  char *tmp = NULL;
  int llvm_emit_stdout = 0;
  if (out == NULL) {
    if (is_llvm && emit != NULL) {
      llvm_emit_stdout = 1;
    }
    tmp = default_out_path(path);
    if (tmp == NULL) {
      fprintf(stderr, "lang: error: out of memory\n");
      return 2;
    }
    out = tmp;
  }
  int same = check_distinct_io(path, out);
  if (same != 0) {
    free(tmp);
    return same;
  }
  int rc;
  char *owned_pgo_profile = NULL;
  if (verified_backend && extra_path_count > 0) {
    fprintf(stderr,
            "lang: error: linking extra inputs is not supported with "
            "--backend=lean-x64/auto\n");
    free(tmp);
    return 2;
  }
  if (!is_llvm && extra_path_count > 0) {
    int backend_id = 0;
    if (strcmp(be, "arm64") == 0) {
      backend_id = 2;
    } else if (strcmp(be, "fast") == 0) {
      backend_id = fast_arm64 ? 3 : 1;
    } else if (strcmp(be, "riscv64") == 0) {
      backend_id = 4;
    }
    rc = emit_raw_link_to(path, out, opt, json, min_size, backend_id,
                          extra_paths, extra_path_count);
    free(tmp);
    if (cache_report != NULL) {
      int rrc = lang_build_cache_write_report(cache_report, rc == 0, jobs);
      if (rc == 0 && rrc != 0) {
        rc = rrc;
      }
    }
    return rc;
  }
  if (is_llvm) {
    LangLlvmPipelineOptions lopts;
    LangLlvmPipelineReport lreport;
    lang_llvm_pipeline_options_init(&lopts);
    lang_llvm_pipeline_report_init(&lreport);
    lopts.opt_level = opt;
    lopts.min_size = min_size;
    lopts.jobs = jobs;
    lopts.sysroot = sysroot;
    if (emit != NULL) {
      if (strcmp(emit, "asm") == 0) {
        lopts.output_kind = LANG_LLVM_OUTPUT_ASSEMBLY;
      } else if (strcmp(emit, "ir") == 0) {
        lopts.output_kind = LANG_LLVM_OUTPUT_IR;
      } else if (strcmp(emit, "shared") == 0) {
        lopts.output_kind = LANG_LLVM_OUTPUT_SHARED;
      } else {
        lopts.output_kind = LANG_LLVM_OUTPUT_OBJECT;
      }
    }
    if (llvm_target != NULL) {
      lopts.target = strcmp(llvm_target, "aarch64") == 0
                         ? LANG_LLVM_TARGET_AARCH64
                         : (strcmp(llvm_target, "riscv64") == 0
                                ? LANG_LLVM_TARGET_RISCV64
                                : LANG_LLVM_TARGET_X86_64);
    }
    lopts.lto = lto_seen;
    lopts.ir_profile_path = ir_profile;
    lopts.profile_out_path = profile_out;
    lopts.lld_path = llvm_lld;
    lopts.bolt = bolt_seen;
    lopts.autofdo_profile_path = autofdo;
    lopts.bolt_profile_path = bolt_profile;
    lopts.pgo_train = pgo_train_seen;
    lopts.pgo_runs = pgo_runs;
    lopts.keep_temps = keep_temps_seen;
    if (llvm_pgo_mode == 1) {
      lopts.pgo_mode = LANG_LLVM_PGO_GENERATE;
      lopts.pgo_profile_path = pgo_profile;
      if (lopts.pgo_profile_path == NULL) {
        size_t n = strlen(out) + 9u;
        char *prof = (char *)malloc(n);
        if (prof == NULL) {
          free(tmp);
          fprintf(stderr, "lang: error: out of memory\n");
          return 2;
        }
        (void)snprintf(prof, n, "%s.profdata", out);
        lopts.pgo_profile_path = prof;
        owned_pgo_profile = prof;
      }
    } else if (llvm_pgo_mode == 2) {
      lopts.pgo_mode = LANG_LLVM_PGO_USE;
      lopts.pgo_profile_path = pgo_profile;
      if (pgo_extra_profile_count > 0) {
        lopts.pgo_extra_profiles = pgo_extra_profiles;
        lopts.pgo_extra_profile_count = pgo_extra_profile_count;
      }
    }
    size_t path_len = strlen(path);
    int path_is_link_input =
        (path_len >= 2u && strcmp(path + path_len - 2u, ".o") == 0) ||
        (path_len >= 2u && strcmp(path + path_len - 2u, ".a") == 0) ||
        (path_len >= 3u && strcmp(path + path_len - 3u, ".so") == 0);
    if (extra_path_count > 0 || path_is_link_input) {
      const char *multi_inputs[257];
      multi_inputs[0] = path;
      for (int mi = 0; mi < extra_path_count; mi++) {
        multi_inputs[mi + 1] = extra_paths[mi];
      }
      rc = lang_llvm_pipeline_link(multi_inputs,
                                   (size_t)extra_path_count + 1u, out, &lopts,
                                   &lreport);
    } else {
      rc = lang_llvm_pipeline_build_path(path, out, &lopts, &lreport);
    }
    if (llvm_report_seen) {
      lang_llvm_pipeline_report_print(json ? stdout : stderr, &lreport, json);
      if (json && (fflush(stdout) != 0 || ferror(stdout))) {
        int saved = errno != 0 ? errno : EIO;
        fprintf(stderr,
                "lang: error: failed to write LLVM report to stdout: %s\n",
                strerror(saved));
        rc = 2;
      }
    }
    free(owned_pgo_profile);
    if (rc == 0 && llvm_emit_stdout) {
      FILE *f = fopen(out, "rb");
      int wrc = 0;
      if (f == NULL) {
        fprintf(stderr, "lang: error: cannot read emitted output '%s': %s\n",
                out, strerror(errno));
        wrc = 2;
      } else {
        unsigned char buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
          if (fwrite(buf, 1, n, stdout) != n) {
            wrc = 2;
            break;
          }
        }
        if (ferror(f)) {
          wrc = 2;
        }
        (void)fclose(f);
        if (wrc == 0 && (fflush(stdout) != 0 || ferror(stdout))) {
          fprintf(stderr,
                  "lang: error: failed to write emitted output to stdout: %s\n",
                  strerror(errno != 0 ? errno : EIO));
          wrc = 2;
        }
      }
      (void)unlink(out);
      if (wrc != 0) {
        rc = wrc;
      }
    }
  } else if (strcmp(be, "fast") == 0 && fast_arm64) {
    rc = lang_build_fast_arm64_file_runtime(path, out, opt, json, min_size,
                                            runtime_mode);
  } else if (strcmp(be, "fast") == 0) {
    rc = lang_build_fast_file_runtime(path, out, opt, json, min_size,
                                      runtime_mode);
  } else if (strcmp(be, "arm64") == 0) {
    rc = lang_build_arm64_file_runtime(path, out, opt, json, min_size,
                                       runtime_mode);
  } else if (strcmp(be, "riscv64") == 0) {
    rc = lang_build_riscv64_file_runtime(path, out, opt, json, min_size,
                                         runtime_mode);
  } else if (strcmp(be, "lean-x64") == 0 || strcmp(be, "auto") == 0) {
    rc = lang_build_lean_x64_file_runtime(path, out, opt, json, min_size,
                                          runtime_mode);
    if (rc == 3) {
      if (strcmp(be, "auto") == 0 && fallback != NULL &&
          strcmp(fallback, "none") != 0) {
        if (strcmp(fallback, "fast") == 0) {
          rc = lang_build_fast_file_runtime(path, out, opt, json, min_size,
                                            runtime_mode);
        } else {
          rc = lang_build_direct_file_runtime(path, out, opt, json, min_size,
                                              runtime_mode);
        }
      } else {
        /* No fallback requested: fail closed like --backend=lean-x64. */
        rc = 1;
      }
    }
  } else {
    rc = lang_build_direct_file_runtime(path, out, opt, json, min_size,
                                        runtime_mode);
  }
  free(tmp);
  if (cache_report != NULL) {
    int rrc = lang_build_cache_write_report(cache_report, rc == 0, jobs);
    if (rc == 0 && rrc != 0) {
      rc = rrc;
    }
  }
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
    } else if (is_flag(a, "--write") || is_flag(a, "--apply") ||
               is_flag(a, "-w")) {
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
            "lang: error: usage: lang pkg "
            "<tree|lock|vendor|fetch|audit|add|remove|update|publish> "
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

static int parse_u64_flag(const char *text, uint64_t *out) {
  if (text == NULL || text[0] == '\0') {
    return -1;
  }
  uint64_t value = 0;
  for (const char *p = text; *p != '\0'; p++) {
    if (*p < '0' || *p > '9') {
      return -1;
    }
    uint64_t digit = (uint64_t)(*p - '0');
    if (value > (UINT64_MAX - digit) / 10u) {
      return -1;
    }
    value = value * 10u + digit;
  }
  *out = value;
  return 0;
}

typedef struct {
  char *file;
  char *name;
  const char *status; /* "pass", "fail", "trap", "skip", or "list" */
  int exit_code;
  char message[1024];
  char trap_code[8];
  char *stdout_text;
  char digest[65];
  int changed;
  int line;
  int column;
  int end_line;
  int end_column;
} TestCliResult;

typedef struct {
  TestCliResult *items;
  size_t n;
  size_t cap;
} TestCliResults;

typedef struct {
  int native;
  int json;
  const char *filter;
  int list;
  int changed;
  int all;
  const char *cache_dir;
  uint64_t seed;
} TestCliOptions;

typedef struct {
  size_t selected;
  size_t changed;
} TestRunCounts;

typedef struct {
  char *path;
  const char *rel_path;
  char *src;
  size_t len;
  int ok;
  uint8_t shared[32];
} TestModuleSource;

static char *test_strdup(const char *s) {
  if (s == NULL) {
    return NULL;
  }
  size_t n = strlen(s) + 1u;
  char *copy = (char *)malloc(n);
  if (copy != NULL) {
    memcpy(copy, s, n);
  }
  return copy;
}

static void test_results_free(TestCliResults *results) {
  for (size_t i = 0; i < results->n; i++) {
    free(results->items[i].file);
    free(results->items[i].name);
    free(results->items[i].stdout_text);
  }
  free(results->items);
  results->items = NULL;
  results->n = 0;
  results->cap = 0;
}

static TestCliResult *test_results_add(TestCliResults *results,
                                       const char *file, const char *name) {
  if (results->n == results->cap) {
    size_t nc = results->cap == 0 ? 8u : results->cap * 2u;
    TestCliResult *grown = (TestCliResult *)realloc(
        results->items, nc * sizeof(TestCliResult));
    if (grown == NULL) {
      return NULL;
    }
    results->items = grown;
    results->cap = nc;
  }
  TestCliResult *r = &results->items[results->n];
  memset(r, 0, sizeof(*r));
  r->file = test_strdup(file != NULL ? file : "<input>");
  r->name = test_strdup(name != NULL ? name : "<unnamed>");
  if (r->file == NULL || r->name == NULL) {
    free(r->file);
    free(r->name);
    return NULL;
  }
  r->status = "fail";
  results->n++;
  return r;
}

static void test_json_string(FILE *out, const char *s) {
  if (s == NULL) {
    s = "";
  }
  fputc('"', out);
  for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
    switch (*p) {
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
        if (*p < 0x20u) {
          fprintf(out, "\\u%04x", (unsigned)*p);
        } else {
          fputc((int)*p, out);
        }
        break;
    }
  }
  fputc('"', out);
}

static void test_hash_u64(Sha256 *ctx, uint64_t value) {
  uint8_t bytes[8];
  for (int i = 7; i >= 0; i--) {
    bytes[i] = (uint8_t)(value & 0xffu);
    value >>= 8;
  }
  sha256_update(ctx, bytes, sizeof(bytes));
}

static void test_hash_str(Sha256 *ctx, const char *s) {
  size_t n = s != NULL ? strlen(s) : 0;
  test_hash_u64(ctx, (uint64_t)n);
  if (n > 0) {
    sha256_update(ctx, s, n);
  }
}

static void test_hex_encode(const uint8_t digest[32], char out[65]) {
  static const char kHex[] = "0123456789abcdef";
  for (size_t i = 0; i < 32; i++) {
    out[i * 2] = kHex[(digest[i] >> 4) & 0x0fu];
    out[i * 2 + 1] = kHex[digest[i] & 0x0fu];
  }
  out[64] = '\0';
}

static int read_test_source(const char *path, char **out_buf,
                            size_t *out_len) {
  *out_buf = NULL;
  *out_len = 0;
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  int saved = 0;
  if (fseek(f, 0, SEEK_END) != 0) {
    saved = errno != 0 ? errno : EIO;
    (void)fclose(f);
    errno = saved;
    return -1;
  }
  long sz = ftell(f);
  if (sz < 0) {
    saved = errno != 0 ? errno : EIO;
    (void)fclose(f);
    errno = saved;
    return -1;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    saved = errno != 0 ? errno : EIO;
    (void)fclose(f);
    errno = saved;
    return -1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    saved = errno != 0 ? errno : ENOMEM;
    (void)fclose(f);
    errno = saved;
    return -1;
  }
  size_t got = len > 0 ? fread(buf, 1, len, f) : 0;
  if (got != len || ferror(f)) {
    saved = errno != 0 ? errno : EIO;
    free(buf);
    (void)fclose(f);
    errno = saved;
    return -1;
  }
  if (fclose(f) != 0) {
    saved = errno != 0 ? errno : EIO;
    free(buf);
    errno = saved;
    return -1;
  }
  buf[len] = '\0';
  *out_buf = buf;
  *out_len = len;
  return 0;
}

/* Hash a module's non-test source bytes so edits to one test declaration do
 * not invalidate sibling test receipts, while helper/import edits do. */
static void test_module_shared_digest(TestModuleSource *m,
                                      const LangModule *mod) {
  typedef struct {
    uint32_t off;
    uint32_t len;
  } SpanRec;
  SpanRec *spans = NULL;
  size_t n_spans = 0;
  size_t cap_spans = 0;
  if (mod != NULL) {
    for (size_t i = 0; i < mod->n_items; i++) {
      const LangItem *it = mod->items[i];
      if (it == NULL || it->kind != LANG_ITEM_TEST ||
          it->as.test_decl.body == NULL || it->src_path == NULL ||
          m->path == NULL || strcmp(it->src_path, m->path) != 0) {
        continue;
      }
      if (n_spans == cap_spans) {
        size_t nc = cap_spans == 0 ? 8u : cap_spans * 2u;
        SpanRec *grown =
            (SpanRec *)realloc(spans, nc * sizeof(SpanRec));
        if (grown == NULL) {
          break;
        }
        spans = grown;
        cap_spans = nc;
      }
      spans[n_spans].off = it->span.offset;
      spans[n_spans].len = it->span.length;
      n_spans++;
    }
  }
  for (size_t i = 1; i < n_spans; i++) {
    SpanRec cur = spans[i];
    size_t j = i;
    while (j > 0 && spans[j - 1].off > cur.off) {
      spans[j] = spans[j - 1];
      j--;
    }
    spans[j] = cur;
  }
  Sha256 ctx;
  sha256_init(&ctx);
  test_hash_str(&ctx, "lang-test-module-v1");
  test_hash_str(&ctx, m->rel_path != NULL ? m->rel_path : "");
  test_hash_u64(&ctx, m->ok ? 1u : 0u);
  size_t pos = 0;
  if (m->ok) {
    for (size_t i = 0; i < n_spans; i++) {
      size_t start = (size_t)spans[i].off;
      size_t end = start + (size_t)spans[i].len;
      if (start > m->len) {
        start = m->len;
      }
      if (end > m->len) {
        end = m->len;
      }
      if (start > pos) {
        sha256_update(&ctx, m->src + pos, start - pos);
      }
      if (end > pos) {
        pos = end;
      }
    }
    if (pos < m->len) {
      sha256_update(&ctx, m->src + pos, m->len - pos);
    }
  }
  sha256_final(&ctx, m->shared);
  free(spans);
}

static size_t test_module_closure(const LangProgram *prog, size_t start,
                                  size_t nmods, size_t *out) {
  if (nmods == 0) {
    return 0;
  }
  if (start >= nmods) {
    start = 0;
  }
  int *seen = (int *)calloc(nmods, sizeof(int));
  size_t *queue = (size_t *)calloc(nmods, sizeof(size_t));
  if (seen == NULL || queue == NULL) {
    free(seen);
    free(queue);
    out[0] = start;
    return 1;
  }
  size_t head = 0;
  size_t tail = 0;
  seen[start] = 1;
  queue[tail++] = start;
  size_t edges = lang_program_import_edge_count(prog);
  while (head < tail) {
    size_t u = queue[head++];
    for (size_t e = 0; e < edges; e++) {
      size_t from = 0;
      size_t to = 0;
      if (lang_program_import_edge(prog, e, &from, &to) != 0) {
        continue;
      }
      if (from == u && to < nmods && !seen[to]) {
        seen[to] = 1;
        queue[tail++] = to;
      }
    }
  }
  size_t count = 0;
  for (size_t i = 0; i < nmods; i++) {
    if (seen[i]) {
      out[count++] = i;
    }
  }
  /* Sort by canonical module path for order-independent digests. */
  for (size_t i = 1; i < count; i++) {
    size_t cur = out[i];
    const char *cur_path = lang_program_module_path(prog, cur);
    size_t j = i;
    while (j > 0) {
      const char *prev_path = lang_program_module_path(prog, out[j - 1]);
      const char *a = prev_path != NULL ? prev_path : "";
      const char *b = cur_path != NULL ? cur_path : "";
      if (strcmp(a, b) <= 0) {
        break;
      }
      out[j] = out[j - 1];
      j--;
    }
    out[j] = cur;
  }
  free(seen);
  free(queue);
  return count;
}

static void test_compute_digest(const TestCliOptions *opts,
                                const char *engine, const LangItem *it,
                                const char *file_path, size_t decl_index,
                                const TestModuleSource *modules,
                                const size_t *closure, size_t nclosure,
                                char out[65]) {
  Sha256 ctx;
  sha256_init(&ctx);
  test_hash_str(&ctx, "lang-test-digest-v1");
  test_hash_str(&ctx, engine);
  test_hash_str(&ctx, file_path);
  test_hash_u64(&ctx, opts->seed);
  test_hash_str(&ctx, it->name != NULL ? it->name : "");
  test_hash_u64(&ctx, it->attr_skip ? 1u : 0u);
  sha256_update(&ctx, modules[decl_index].shared, 32);
  if (modules[decl_index].ok) {
    size_t off = (size_t)it->span.offset;
    size_t len = (size_t)it->span.length;
    if (off > modules[decl_index].len) {
      off = modules[decl_index].len;
    }
    if (len > modules[decl_index].len - off) {
      len = modules[decl_index].len - off;
    }
    test_hash_u64(&ctx, (uint64_t)len);
    sha256_update(&ctx, modules[decl_index].src + off, len);
  } else {
    test_hash_u64(&ctx, 0);
  }
  test_hash_u64(&ctx, (uint64_t)nclosure);
  for (size_t i = 0; i < nclosure; i++) {
    size_t idx = closure[i];
    test_hash_str(&ctx,
                  modules[idx].rel_path != NULL ? modules[idx].rel_path : "");
    sha256_update(&ctx, modules[idx].shared, 32);
  }
  uint8_t digest[32];
  sha256_final(&ctx, digest);
  test_hex_encode(digest, out);
  (void)opts;
}

static void test_receipt_key(const char *engine, const char *file,
                             const char *name, char out[65]) {
  Sha256 ctx;
  sha256_init(&ctx);
  test_hash_str(&ctx, "lang-test-key-v1");
  test_hash_str(&ctx, engine);
  test_hash_str(&ctx, file);
  test_hash_str(&ctx, name);
  uint8_t digest[32];
  sha256_final(&ctx, digest);
  test_hex_encode(digest, out);
}

static int test_mkdir_p(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return -1;
  }
  char tmp[PATH_MAX];
  size_t len = strlen(path);
  if (len >= sizeof(tmp)) {
    return -1;
  }
  memcpy(tmp, path, len + 1u);
  while (len > 1u && tmp[len - 1u] == '/') {
    tmp[--len] = '\0';
  }
  for (char *p = tmp + 1; *p != '\0'; p++) {
    if (*p == '/') {
      *p = '\0';
      if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
        return -1;
      }
      *p = '/';
    }
  }
  if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
    return -1;
  }
  return 0;
}

static int test_cache_lookup(const char *dir, const char *key,
                             const char *digest) {
  if (dir == NULL || dir[0] == '\0') {
    return 0;
  }
  char path[PATH_MAX];
  int n = snprintf(path, sizeof(path), "%s/%s.receipt", dir, key);
  if (n < 0 || (size_t)n >= sizeof(path)) {
    return 0;
  }
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    return 0;
  }
  char buf[256];
  size_t got = fread(buf, 1, sizeof(buf) - 1u, f);
  (void)fclose(f);
  buf[got] = '\0';
  char got_digest[96];
  char got_status[32];
  if (sscanf(buf, "v1 %95s %31s", got_digest, got_status) != 2) {
    return 0;
  }
  return strcmp(got_digest, digest) == 0 && strcmp(got_status, "pass") == 0;
}

static void test_cache_store(const char *dir, const char *key,
                             const char *digest) {
  if (dir == NULL || dir[0] == '\0') {
    return;
  }
  if (test_mkdir_p(dir) != 0) {
    return;
  }
  char path[PATH_MAX];
  char tmp[PATH_MAX];
  int n = snprintf(path, sizeof(path), "%s/%s.receipt", dir, key);
  if (n < 0 || (size_t)n >= sizeof(path)) {
    return;
  }
  n = snprintf(tmp, sizeof(tmp), "%s/%s.tmp.%ld", dir, key, (long)getpid());
  if (n < 0 || (size_t)n >= sizeof(tmp)) {
    return;
  }
  FILE *f = fopen(tmp, "wb");
  if (f == NULL) {
    return;
  }
  if (fprintf(f, "v1 %s pass\n", digest) < 0) {
    (void)fclose(f);
    (void)remove(tmp);
    return;
  }
  if (fclose(f) != 0) {
    (void)remove(tmp);
    return;
  }
  (void)rename(tmp, path);
}

static int test_ensure_checked(const char *path, LangModule *mod,
                               const char *src, size_t len, int json,
                               int *checked) {
  if (*checked) {
    return 0;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  if (lang_check_module(mod, &diag) != 0) {
    if (json) {
      lang_diag_render_json(stdout, &diag);
    } else {
      lang_diag_print(stderr, &diag, src, len, 0);
    }
    return 1;
  }
  *checked = 1;
  (void)path;
  return 0;
}

static int run_test_file_direct(const char *path, const TestCliOptions *opts,
                                TestCliResults *results, size_t *cached_out,
                                TestRunCounts *counts) {
  char *src = NULL;
  size_t len = 0;
  if (read_test_source(path, &src, &len) != 0) {
    int saved = errno != 0 ? errno : EIO;
    fprintf(stderr, "lang: error: cannot read '%s': %s\n", path,
            strerror(saved));
    return 2;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  LangProgram *prog = NULL;
  int pr = lang_program_load_source(path, src, len, &prog, &diag);
  if (pr != 0) {
    if (diag.has_error) {
      if (opts->json) {
        lang_diag_render_json(stdout, &diag);
      } else {
        lang_diag_print(stderr, &diag, src, len, 0);
      }
    } else {
      fprintf(stderr, "lang: error: cannot load '%s'\n", path);
    }
    free(src);
    return pr == 2 ? 2 : 1;
  }
  LangModule *mod = lang_program_module(prog);
  if (lang_ir_inject_builtins(mod) != 0) {
    LangSpan sp;
    memset(&sp, 0, sizeof(sp));
    sp.line = 1;
    sp.column = 1;
    sp.end_line = 1;
    sp.end_column = 2;
    lang_diag_init(&diag);
    (void)lang_diag_set(&diag, "E0000", path, sp,
                        "out of memory preparing builtins");
    if (opts->json) {
      lang_diag_render_json(stdout, &diag);
    } else {
      lang_diag_print(stderr, &diag, src, len, 0);
    }
    lang_program_free(prog);
    free(src);
    return 1;
  }
  int rc = 0;
  int checked = 0;
  if (!opts->changed && !opts->list) {
    if (test_ensure_checked(path, mod, src, len, opts->json, &checked) != 0) {
      lang_program_free(prog);
      free(src);
      return 1;
    }
  }
  size_t nmods = lang_program_module_count(prog);
  TestModuleSource *modules =
      (TestModuleSource *)calloc(nmods == 0 ? 1u : nmods,
                                 sizeof(TestModuleSource));
  size_t *closure = (size_t *)calloc(nmods == 0 ? 1u : nmods,
                                     sizeof(size_t));
  if (modules == NULL || closure == NULL) {
    fprintf(stderr, "lang: error: out of memory\n");
    free(modules);
    free(closure);
    lang_program_free(prog);
    free(src);
    return 2;
  }
  for (size_t i = 0; i < nmods; i++) {
    const char *mpath = lang_program_module_path(prog, i);
    modules[i].path = test_strdup(mpath != NULL ? mpath : "");
    if (mpath != NULL &&
        read_test_source(mpath, &modules[i].src, &modules[i].len) == 0) {
      modules[i].ok = 1;
    }
  }
  {
    /* Normalize module paths relative to the root module directory so test
     * digests and cache keys are independent of checkout/cwd absolute paths. */
    const char *root_path = nmods > 0 && modules[0].path != NULL
                                ? modules[0].path
                                : "";
    size_t root_dir_len = 0;
    for (size_t i = 0; root_path[i] != '\0'; i++) {
      if (root_path[i] == '/') {
        root_dir_len = i + 1u;
      }
    }
    for (size_t i = 0; i < nmods; i++) {
      const char *p = modules[i].path != NULL ? modules[i].path : "";
      modules[i].rel_path =
          strncmp(p, root_path, root_dir_len) == 0 ? p + root_dir_len : p;
    }
  }
  for (size_t i = 0; i < nmods; i++) {
    test_module_shared_digest(&modules[i], mod);
  }
  const char *engine = opts->native ? "native" : "vm";
  for (size_t i = 0; i < mod->n_items; i++) {
    LangItem *it = mod->items[i];
    if (it == NULL || it->kind != LANG_ITEM_TEST ||
        it->as.test_decl.body == NULL) {
      continue;
    }
    const char *tname = it->as.test_decl.test_name;
    if (tname == NULL) {
      tname = it->name != NULL ? it->name : "<test>";
    }
    if (opts->filter != NULL && strstr(tname, opts->filter) == NULL) {
      continue;
    }
    counts->selected++;
    size_t decl_index = 0;
    int found_decl = 0;
    for (size_t m = 0; m < nmods; m++) {
      if (it->src_path != NULL && modules[m].path != NULL &&
          strcmp(it->src_path, modules[m].path) == 0) {
        decl_index = m;
        found_decl = 1;
        break;
      }
    }
    if (!found_decl) {
      decl_index = 0;
    }
    size_t nclosure = test_module_closure(prog, decl_index, nmods, closure);
    char digest[65];
    char key[65];
    const char *decl_path = modules[decl_index].rel_path != NULL
                                ? modules[decl_index].rel_path
                                : path;
    test_compute_digest(opts, engine, it, decl_path, decl_index, modules,
                        closure, nclosure, digest);
    test_receipt_key(engine, decl_path, tname, key);
    int cached = test_cache_lookup(opts->cache_dir, key, digest);
    int changed = cached ? 0 : 1;
    if (changed) {
      counts->changed++;
    }
    if (opts->list) {
      TestCliResult *r = test_results_add(results, path, tname);
      if (r == NULL) {
        rc = 2;
        break;
      }
      r->status = "list";
      (void)snprintf(r->digest, sizeof(r->digest), "%s", digest);
      r->changed = changed;
      r->line = (int)it->span.line;
      r->column = (int)it->span.column;
      r->end_line = (int)it->span.end_line;
      r->end_column = (int)it->span.end_column;
      continue;
    }
    if (it->attr_skip) {
      TestCliResult *r = test_results_add(results, path, tname);
      if (r == NULL) {
        rc = 2;
        break;
      }
      r->status = "skip";
      r->changed = changed;
      (void)snprintf(r->digest, sizeof(r->digest), "%s", digest);
      r->line = (int)it->span.line;
      r->column = (int)it->span.column;
      r->end_line = (int)it->span.end_line;
      r->end_column = (int)it->span.end_column;
      continue;
    }
    if (opts->changed && !opts->all && cached) {
      (*cached_out)++;
      continue;
    }
    if (test_ensure_checked(path, mod, src, len, opts->json, &checked) != 0) {
      rc = 1;
      break;
    }
    TestCliResult *r = test_results_add(results, path, tname);
    if (r == NULL) {
      rc = 2;
      break;
    }
    (void)snprintf(r->digest, sizeof(r->digest), "%s", digest);
    r->changed = changed;
    r->line = (int)it->span.line;
    r->column = (int)it->span.column;
    r->end_line = (int)it->span.end_line;
    r->end_column = (int)it->span.end_column;
    if (opts->native) {
      int exit_code = 1;
      char trap_code[8] = {0};
      int nrc = lang_run_native_test_item(
          mod, path, src, len, i, 0, &exit_code, trap_code,
          sizeof(trap_code), r->message, sizeof(r->message));
      if (nrc != 0) {
        rc = nrc == 2 ? 2 : 1;
        break;
      }
      r->exit_code = exit_code;
      if (exit_code == 0) {
        r->status = "pass";
      } else if (exit_code == 101) {
        r->status = "trap";
        (void)snprintf(r->trap_code, sizeof(r->trap_code), "%s",
                       trap_code[0] != '\0' ? trap_code : "R0001");
        if (r->message[0] == '\0') {
          (void)snprintf(r->message, sizeof(r->message), "runtime trap");
        }
      } else {
        r->status = "fail";
        if (r->message[0] == '\0') {
          (void)snprintf(r->message, sizeof(r->message),
                         "test exited with status %d", exit_code);
        }
      }
    } else {
#ifdef LANG_ENABLE_VM
      LangVmTestOutcome out;
      int vrc = lang_vm_run_test_item(mod, path, src, len, i, &out);
      r->exit_code = out.exit_code;
      r->stdout_text = out.stdout_text;
      out.stdout_text = NULL;
      if (out.line > 0) {
        r->line = out.line;
        r->column = out.column;
        r->end_line = out.end_line;
        r->end_column = out.end_column;
      }
      if (vrc == 0) {
        r->status = "pass";
      } else if (vrc == 101) {
        r->status = "trap";
        (void)snprintf(r->trap_code, sizeof(r->trap_code), "%s",
                       out.trap_code[0] != '\0' ? out.trap_code : "R0001");
        (void)snprintf(r->message, sizeof(r->message), "%s",
                       out.message[0] != '\0' ? out.message : "runtime trap");
      } else if (vrc == 1) {
        r->status = "fail";
        (void)snprintf(r->message, sizeof(r->message), "%s",
                       out.message[0] != '\0' ? out.message : "test failed");
      } else {
        r->status = "fail";
        (void)snprintf(r->message, sizeof(r->message), "%s",
                       out.message[0] != '\0' ? out.message
                                              : "unsupported test");
      }
      free(out.stdout_text);
#else
      r->status = "fail";
      (void)snprintf(r->message, sizeof(r->message),
                     "VM engine is not available in this build");
      rc = 2;
      break;
#endif
    }
    if (r->status[0] == 'p') {
      test_cache_store(opts->cache_dir, key, digest);
    }
  }
  for (size_t i = 0; i < nmods; i++) {
    free(modules[i].path);
    free(modules[i].src);
  }
  free(modules);
  free(closure);
  lang_program_free(prog);
  free(src);
  return rc;
}

static int test_seed_env_set(const TestCliOptions *opts, char **saved_out,
                             int *had_out) {
  const char *old = getenv("LANG_TEST_SEED");
  *saved_out = NULL;
  *had_out = old != NULL ? 1 : 0;
  if (old != NULL) {
    *saved_out = test_strdup(old);
    if (*saved_out == NULL) {
      return -1;
    }
  }
  char buf[32];
  int n = snprintf(buf, sizeof(buf), "%" PRIu64, opts->seed);
  if (n < 0 || (size_t)n >= sizeof(buf) ||
      setenv("LANG_TEST_SEED", buf, 1) != 0) {
    free(*saved_out);
    *saved_out = NULL;
    return -1;
  }
  return 0;
}

static void test_seed_env_restore(char *saved, int had) {
  if (had && saved != NULL) {
    (void)setenv("LANG_TEST_SEED", saved, 1);
  } else {
    (void)unsetenv("LANG_TEST_SEED");
  }
  free(saved);
}

static int run_test_files_direct(char **paths, size_t npaths,
                                 const TestCliOptions *opts) {
  TestCliResults results;
  memset(&results, 0, sizeof(results));
  size_t cached = 0;
  TestRunCounts counts;
  memset(&counts, 0, sizeof(counts));
  char *saved_seed = NULL;
  int had_seed = 0;
  if (test_seed_env_set(opts, &saved_seed, &had_seed) != 0) {
    fprintf(stderr, "lang: error: cannot set LANG_TEST_SEED\n");
    return 2;
  }
  int rc = 0;
  for (size_t i = 0; i < npaths; i++) {
    int frc = run_test_file_direct(paths[i], opts, &results, &cached,
                                   &counts);
    if (frc != 0) {
      rc = frc;
      break;
    }
  }
  if (rc != 0) {
    test_seed_env_restore(saved_seed, had_seed);
    test_results_free(&results);
    return rc;
  }
  const char *engine = opts->native ? "native" : "vm";
  if (opts->list) {
    if (opts->json) {
      printf("{\"schema_version\":1,\"command\":\"test\",\"mode\":\"%s\","
             "\"seed\":%" PRIu64 ",\"selected\":%zu,\"changed\":%zu,"
             "\"list\":true,\"tests\":[",
             engine, opts->seed, counts.selected, counts.changed);
      for (size_t i = 0; i < results.n; i++) {
        const TestCliResult *r = &results.items[i];
        if (i > 0) {
          fputc(',', stdout);
        }
        fputs("{\"file\":", stdout);
        test_json_string(stdout, r->file);
        fputs(",\"name\":", stdout);
        test_json_string(stdout, r->name);
        fputs(",\"digest\":", stdout);
        test_json_string(stdout, r->digest);
        fprintf(stdout,
                ",\"line\":%d,\"column\":%d,\"end_line\":%d,"
                "\"end_column\":%d,\"changed\":%s}",
                r->line, r->column, r->end_line, r->end_column,
                r->changed ? "true" : "false");
      }
      fputs("]}\n", stdout);
    } else {
      for (size_t i = 0; i < results.n; i++) {
        const TestCliResult *r = &results.items[i];
        printf("%s::%s\n", r->file, r->name);
      }
    }
    test_seed_env_restore(saved_seed, had_seed);
    test_results_free(&results);
    if (flush_stdout_main("test output") != 0) {
      return 2;
    }
    return 0;
  }
  size_t passed = 0;
  size_t failed = 0;
  size_t skipped = 0;
  int any_trap = 0;
  for (size_t i = 0; i < results.n; i++) {
    const TestCliResult *r = &results.items[i];
    if (r->status[0] == 'p') {
      passed++;
    } else if (r->status[0] == 's') {
      skipped++;
    } else {
      failed++;
      if (r->status[0] == 't') {
        any_trap = 1;
      }
    }
  }
  if (opts->json) {
    printf("{\"schema_version\":1,\"command\":\"test\",\"mode\":\"%s\","
           "\"seed\":%" PRIu64 ",\"selected\":%zu,\"changed\":%zu,"
           "\"passed\":%zu,\"failed\":%zu,\"skipped\":%zu,\"cached\":%zu,"
           "\"results\":[",
           engine, opts->seed, counts.selected, counts.changed, passed, failed,
           skipped, cached);
    for (size_t i = 0; i < results.n; i++) {
      const TestCliResult *r = &results.items[i];
      if (i > 0) {
        fputc(',', stdout);
      }
      fputs("{\"file\":", stdout);
      test_json_string(stdout, r->file);
      fputs(",\"name\":", stdout);
      test_json_string(stdout, r->name);
      fputs(",\"status\":", stdout);
      test_json_string(stdout, r->status);
      fprintf(stdout, ",\"exit\":%d,\"line\":%d,\"column\":%d,"
                      "\"end_line\":%d,\"end_column\":%d",
              r->exit_code, r->line, r->column, r->end_line, r->end_column);
      fputs(",\"message\":", stdout);
      test_json_string(stdout, r->message);
      fputs(",\"trap\":", stdout);
      test_json_string(stdout, r->trap_code);
      fputs(",\"stdout\":", stdout);
      test_json_string(stdout, r->stdout_text != NULL ? r->stdout_text : "");
      fputs(",\"digest\":", stdout);
      test_json_string(stdout, r->digest);
      fprintf(stdout, ",\"changed\":%s}", r->changed ? "true" : "false");
    }
    fputs("],\"failures\":[", stdout);
    int first_failure = 1;
    for (size_t i = 0; i < results.n; i++) {
      const TestCliResult *r = &results.items[i];
      if (r->status[0] == 'p' || r->status[0] == 's') {
        continue;
      }
      if (!first_failure) {
        fputc(',', stdout);
      }
      first_failure = 0;
      fputs("{\"file\":", stdout);
      test_json_string(stdout, r->file);
      fputs(",\"name\":", stdout);
      test_json_string(stdout, r->name);
      fputs(",\"status\":", stdout);
      test_json_string(stdout, r->status);
      fprintf(stdout, ",\"exit\":%d,\"line\":%d,\"column\":%d,"
                      "\"end_line\":%d,\"end_column\":%d",
              r->exit_code, r->line, r->column, r->end_line, r->end_column);
      fputs(",\"message\":", stdout);
      test_json_string(stdout, r->message);
      fputs(",\"trap\":", stdout);
      test_json_string(stdout, r->trap_code);
      fputc('}', stdout);
    }
    fputs("]}\n", stdout);
  } else {
    for (size_t i = 0; i < results.n; i++) {
      const TestCliResult *r = &results.items[i];
      if (r->status[0] == 'p') {
        printf("ok %s::%s\n", r->file, r->name);
      } else if (r->status[0] == 's') {
        printf("skip %s::%s\n", r->file, r->name);
      } else if (r->status[0] == 't') {
        printf("TRAP %s::%s: %s %s [%s:%d:%d]\n", r->file, r->name,
               r->trap_code, r->message, r->file, r->line, r->column);
      } else {
        printf("FAIL %s::%s: %s [%s:%d:%d]\n", r->file, r->name, r->message,
               r->file, r->line, r->column);
      }
    }
    printf("test: %zu passed, %zu failed, %zu skipped", passed, failed,
           skipped);
    if (cached > 0) {
      printf(", %zu cached", cached);
    }
    printf(" (seed=%" PRIu64 ")\n", opts->seed);
  }
  int out_rc = any_trap ? 101 : (failed > 0 ? 1 : 0);
  test_seed_env_restore(saved_seed, had_seed);
  test_results_free(&results);
  if (flush_stdout_main("test output") != 0) {
    return 2;
  }
  return out_rc;
}

static int cmd_test(int argc, char **argv) {
  TestCliOptions opts;
  memset(&opts, 0, sizeof(opts));
  opts.seed = 1u;
  int env_native = 1;
  if (default_engine_native(&env_native) != 0) {
    return 2;
  }
  opts.native = env_native;
  int force_direct = 0;
  char *paths[64];
  size_t npaths = 0;
  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (is_flag(a, "--json")) {
      opts.json = 1;
    } else if (is_flag(a, "--native")) {
      opts.native = 1;
      force_direct = 1;
    } else if (is_flag(a, "--vm")) {
      opts.native = 0;
      force_direct = 1;
    } else if (strncmp(a, "--engine=", 9) == 0) {
      const char *value = a + 9;
      if (strcmp(value, "vm") == 0) {
        opts.native = 0;
      } else if (strcmp(value, "native") == 0) {
        opts.native = 1;
      } else {
        fprintf(stderr,
                "lang: error: invalid --engine value '%s' (expected vm or "
                "native)\n",
                value);
        return 2;
      }
      force_direct = 1;
    } else if (strcmp(a, "--engine") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: --engine requires vm or native\n");
        return 2;
      }
      const char *value = argv[++i];
      if (strcmp(value, "vm") == 0) {
        opts.native = 0;
      } else if (strcmp(value, "native") == 0) {
        opts.native = 1;
      } else {
        fprintf(stderr,
                "lang: error: invalid --engine value '%s' (expected vm or "
                "native)\n",
                value);
        return 2;
      }
      force_direct = 1;
    } else if (strncmp(a, "--seed=", 7) == 0) {
      if (parse_u64_flag(a + 7, &opts.seed) != 0) {
        fprintf(stderr,
                "lang: error: invalid --seed value '%s' (expected unsigned "
                "decimal u64)\n",
                a + 7);
        return 2;
      }
      force_direct = 1;
    } else if (strcmp(a, "--seed") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: --seed requires a value\n");
        return 2;
      }
      if (parse_u64_flag(argv[++i], &opts.seed) != 0) {
        fprintf(stderr,
                "lang: error: invalid --seed value '%s' (expected unsigned "
                "decimal u64)\n",
                argv[i]);
        return 2;
      }
      force_direct = 1;
    } else if (strncmp(a, "--layout=", 9) == 0) {
      int lrc = set_layout_flag(a + 9, "test");
      if (lrc != 0) {
        return lrc;
      }
    } else if (strcmp(a, "--layout") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: --layout requires a value for test\n");
        return 2;
      }
      int lrc = set_layout_flag(argv[++i], "test");
      if (lrc != 0) {
        return lrc;
      }
    } else if (strcmp(a, "--filter") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: --filter requires a value for test\n");
        return 2;
      }
      opts.filter = argv[++i];
      force_direct = 1;
    } else if (strncmp(a, "--filter=", 9) == 0) {
      opts.filter = a + 9;
      if (opts.filter[0] == '\0') {
        fprintf(stderr, "lang: error: --filter requires a non-empty value\n");
        return 2;
      }
      force_direct = 1;
    } else if (is_flag(a, "--list")) {
      opts.list = 1;
      force_direct = 1;
    } else if (is_flag(a, "--changed")) {
      opts.changed = 1;
      force_direct = 1;
    } else if (is_flag(a, "--all")) {
      opts.all = 1;
      force_direct = 1;
    } else if (strncmp(a, "--cache-dir=", 12) == 0) {
      opts.cache_dir = a + 12;
      if (opts.cache_dir[0] == '\0') {
        fprintf(stderr, "lang: error: --cache-dir requires a non-empty value\n");
        return 2;
      }
      force_direct = 1;
    } else if (strcmp(a, "--cache-dir") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: --cache-dir requires a value\n");
        return 2;
      }
      opts.cache_dir = argv[++i];
      force_direct = 1;
    } else if (a[0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for test\n", a);
      return 2;
    } else if (npaths < 64) {
      paths[npaths++] = argv[i];
    } else {
      fprintf(stderr, "lang: error: too many paths\n");
      return 2;
    }
  }
  if (opts.changed && opts.all) {
    fprintf(stderr, "lang: error: --changed cannot be combined with --all\n");
    return 2;
  }
  if (require_engine_available(opts.native) != 0) {
    return 2;
  }
  if (opts.cache_dir == NULL) {
    const char *env_cache = getenv("LANG_TEST_CACHE");
    if (env_cache != NULL && env_cache[0] != '\0') {
      opts.cache_dir = env_cache;
    } else {
      opts.cache_dir = ".lang-cache/test";
    }
  }
  int has_file = 0;
  int has_dir = 0;
  for (size_t i = 0; i < npaths; i++) {
    struct stat st;
    if (stat(paths[i], &st) == 0 && S_ISDIR(st.st_mode)) {
      has_dir = 1;
    } else {
      has_file = 1;
    }
  }
  if (force_direct || has_file) {
    if (has_dir) {
      fprintf(stderr,
              "lang: error: in-language test execution accepts .lore files, "
              "not directories\n");
      return 2;
    }
    if (npaths == 0) {
      fprintf(stderr, "lang: error: missing .lore file for 'test'\n");
      return 2;
    }
    for (size_t i = 0; i < npaths; i++) {
      char perr[512];
      perr[0] = '\0';
      if (!lang_pkg_preflight_path(paths[i], perr, sizeof(perr))) {
        fprintf(stderr, "lang: error: %s\n", perr);
        return 1;
      }
    }
    cli_source_graph_enable(1);
    return run_test_files_direct(paths, npaths, &opts);
  }
  /* Delegate to the scaffold conformance runner (Python stdlib). */
  char *args[80];
  size_t n = 0;
  args[n++] = (char *)"python3";
  args[n++] = (char *)"scripts/run_conformance.py";
  args[n++] = (char *)"--bin";
  args[n++] = (char *)"build/lang";
  if (opts.json) {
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
  int scr = check_delegate_script(args[1]);
  if (scr != 0) {
    return scr;
  }
  int exec_err = 0;
  int rc = run_execvp(args, &exec_err);
  if (rc < 0) {
    report_delegate_failure(args[0], args[1], exec_err);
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
               strcmp(a, "--waiver-id") == 0 ||
               strcmp(a, "--waivers") == 0 ||
               strcmp(a, "--inventory") == 0) {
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
    } else if (strcmp(a, "--waivers") == 0) {
      if (lang_audit_policy_set_waivers_file(&policy, argv[++i]) != 0) {
        fprintf(stderr, "lang: error: invalid --waivers for audit\n");
        lang_audit_policy_free(&policy);
        return 2;
      }
    } else if (strcmp(a, "--inventory") == 0) {
      if (lang_audit_policy_set_inventory_file(&policy, argv[++i]) != 0) {
        fprintf(stderr, "lang: error: invalid --inventory for audit\n");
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

static int cmd_report(int argc, char **argv) {
  /* Delegate to the deterministic report reader (Python stdlib). */
  char *args[80];
  size_t n = 0;
  args[n++] = (char *)"python3";
  args[n++] = (char *)"scripts/report.py";
  for (int i = 0; i < argc; i++) {
    if (n + 2 >= sizeof(args) / sizeof(args[0])) {
      fprintf(stderr, "lang: error: too many arguments for report\n");
      return 2;
    }
    args[n++] = argv[i];
  }
  args[n] = NULL;
  int scr = check_delegate_script(args[1]);
  if (scr != 0) {
    return scr;
  }
  int exec_err = 0;
  int rc = run_execvp(args, &exec_err);
  if (rc < 0) {
    report_delegate_failure(args[0], args[1], exec_err);
    return 2;
  }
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
  int scr = check_delegate_script(args[1]);
  if (scr != 0) {
    return scr;
  }
  int exec_err = 0;
  int rc = run_execvp(args, &exec_err);
  if (rc < 0) {
    report_delegate_failure(args[0], args[1], exec_err);
    return 2;
  }
  return rc;
}

/* ---- link command ---------------------------------------------------- */

typedef struct {
  int json;
  int write_failed;
} LinkDiagState;

static void link_diag_cb(void *user_data, const LangLinkDiagnostic *diag) {
  LinkDiagState *st = (LinkDiagState *)user_data;
  lang_link_render_diagnostic(st->json ? stdout : stderr, diag, st->json);
  if (st->json && !st->write_failed) {
    if (fflush(stdout) != 0 || ferror(stdout)) {
      st->write_failed = 1;
    }
  }
}

static int cmd_link(int argc, char **argv) {
  const char *out = NULL;
  const char *entry = NULL;
  int relocatable = 0;
  int pie = 0;
  int shared = 0;
  int force_plt = 0;
  int gc_sections = 0;
  int icf = 0;
  int min_size = 0;
  int json = 0;
  int dynamic = 0;
  int dynamic_pie = 0;
  int want_dyn_linker = 0;
  int lazy = 0;
  int interpose = 0;
  const char *linker_script = NULL;
  const char *dynamic_linker = NULL;
  const char *soname = NULL;
  const char *rpath = NULL;
  const char *runpath = NULL;
  const char *link_target = NULL;
  int old_dtags = 0;
  int group_depth = 0;
  int explicit_needed = 0;
  const char **objs = (const char **)malloc((size_t)(argc + 1) * sizeof(char *));
  const char **crts = (const char **)malloc((size_t)(argc + 1) * sizeof(char *));
  const char **needed = (const char **)malloc((size_t)(argc + 1) * sizeof(char *));
  const char **allobjs = NULL;
  if (objs == NULL || crts == NULL || needed == NULL) {
    free(objs);
    free(crts);
    free(needed);
    fprintf(stderr, "lang: error: out of memory\n");
    return 2;
  }
  int nobjs = 0;
  int ncrts = 0;
  int nneeded = 0;
  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (strcmp(a, "-o") == 0 && i + 1 < argc) {
      out = argv[++i];
    } else if (strncmp(a, "-o", 2) == 0 && a[2] != '\0') {
      out = a + 2;
    } else if (strcmp(a, "--relocatable") == 0 || strcmp(a, "-r") == 0) {
      relocatable = 1;
    } else if (strcmp(a, "--pie") == 0) {
      pie = 1;
    } else if (strcmp(a, "--shared") == 0) {
      shared = 1;
    } else if (strcmp(a, "--dynamic") == 0) {
      dynamic = 1;
    } else if (strcmp(a, "--dynamic-pie") == 0) {
      dynamic_pie = 1;
    } else if (strcmp(a, "--lazy") == 0) {
      lazy = 1;
    } else if (strcmp(a, "--interpose") == 0) {
      interpose = 1;
    } else if (strcmp(a, "-T") == 0 && i + 1 < argc) {
      linker_script = argv[++i];
    } else if (strncmp(a, "-T", 2) == 0 && a[2] != '\0') {
      linker_script = a + 2;
    } else if (strcmp(a, "--script") == 0 && i + 1 < argc) {
      linker_script = argv[++i];
    } else if (strncmp(a, "--script=", 9) == 0) {
      linker_script = a + 9;
    } else if (strcmp(a, "--dynamic-linker") == 0 && i + 1 < argc) {
      want_dyn_linker = 1;
      dynamic_linker = argv[++i];
    } else if (strncmp(a, "--dynamic-linker=", 17) == 0) {
      want_dyn_linker = 1;
      dynamic_linker = a + 17;
    } else if (strcmp(a, "--needed") == 0 && i + 1 < argc) {
      explicit_needed = 1;
      needed[nneeded++] = argv[++i];
    } else if (strncmp(a, "--needed=", 9) == 0) {
      explicit_needed = 1;
      needed[nneeded++] = a + 9;
    } else if (strcmp(a, "--soname") == 0 && i + 1 < argc) {
      soname = argv[++i];
    } else if (strncmp(a, "--soname=", 9) == 0) {
      soname = a + 9;
    } else if (strcmp(a, "--rpath") == 0 && i + 1 < argc) {
      rpath = argv[++i];
    } else if (strncmp(a, "--rpath=", 8) == 0) {
      rpath = a + 8;
    } else if (strcmp(a, "--runpath") == 0 && i + 1 < argc) {
      runpath = argv[++i];
    } else if (strncmp(a, "--runpath=", 10) == 0) {
      runpath = a + 10;
    } else if (strcmp(a, "--disable-new-dtags") == 0) {
      old_dtags = 1;
    } else if (strcmp(a, "--enable-new-dtags") == 0) {
      old_dtags = 0;
    } else if (strcmp(a, "--crt") == 0 && i + 1 < argc) {
      crts[ncrts++] = argv[++i];
    } else if (strncmp(a, "--crt=", 6) == 0) {
      crts[ncrts++] = a + 6;
    } else if (strcmp(a, "--entry") == 0 && i + 1 < argc) {
      entry = argv[++i];
    } else if (strncmp(a, "--entry=", 8) == 0) {
      entry = a + 8;
    } else if (strcmp(a, "--force-plt") == 0) {
      force_plt = 1;
    } else if (strcmp(a, "--gc-sections") == 0) {
      gc_sections = 1;
    } else if (strcmp(a, "--icf") == 0) {
      icf = 1;
    } else if (strcmp(a, "--min-size") == 0) {
      min_size = 1;
    } else if (strcmp(a, "--json") == 0) {
      json = 1;
    } else if (strncmp(a, "--target=", 9) == 0) {
      if (parse_target_value("--target", a + 9, &link_target, NULL) != 0) {
        free(objs);
        free(crts);
        free(needed);
        return 2;
      }
    } else if (strcmp(a, "--target") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr,
                "lang: error: --target requires a target "
                "(x86_64|aarch64 or a Linux ELF triple) for link\n");
        free(objs);
        free(crts);
        free(needed);
        return 2;
      }
      if (parse_target_value("--target", argv[++i], &link_target, NULL) !=
          0) {
        free(objs);
        free(crts);
        free(needed);
        return 2;
      }
    } else if (strcmp(a, "--sysroot") == 0 ||
               strncmp(a, "--sysroot=", 10) == 0) {
      fprintf(stderr,
              "lang: error: --sysroot is not supported by 'lang link' "
              "(the built-in linker links explicit object/archive/CRT "
              "paths; pass --crt/--needed paths or use --emit=obj with a "
              "target toolchain)\n");
      free(objs);
      free(crts);
      free(needed);
      return 2;
    } else if (strcmp(a, "--start-group") == 0 ||
               strcmp(a, "-(") == 0) {
      /* Archive rescanning in the built-in linker is unconditional, so a
       * group only needs balanced-delimiter validation here. */
      group_depth++;
    } else if (strcmp(a, "--end-group") == 0 ||
               strcmp(a, "-)") == 0) {
      if (group_depth == 0) {
        fprintf(stderr,
                "lang: error: --end-group without --start-group\n");
        free(objs);
        free(crts);
        free(needed);
        return 2;
      }
      group_depth--;
    } else if (a[0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for link\n", a);
      free(objs);
      free(crts);
      free(needed);
      return 2;
    } else {
      objs[nobjs++] = a;
    }
  }
  if (linker_script != NULL && linker_script[0] == '\0') {
    fprintf(stderr, "lang: error: -T/--script requires a script path\n");
    free(objs);
    free(crts);
    free(needed);
    return 2;
  }
  if (group_depth != 0) {
    fprintf(stderr, "lang: error: --start-group without --end-group\n");
    free(objs);
    free(crts);
    free(needed);
    return 2;
  }
  if (want_dyn_linker && !pie && !relocatable && !shared && !dynamic_pie) {
    dynamic = 1;
  }
  if (lazy && !shared && !dynamic && !dynamic_pie) {
    fprintf(stderr,
            "lang: error: --lazy requires --shared or --dynamic output\n");
    free(objs);
    free(crts);
    free(needed);
    return 2;
  }
  if (dynamic_linker != NULL && dynamic_linker[0] == '\0') {
    fprintf(stderr, "lang: error: --dynamic-linker requires a path\n");
    free(objs);
    free(crts);
    free(needed);
    return 2;
  }
  if ((soname != NULL || rpath != NULL || runpath != NULL) &&
      !shared && !dynamic && !dynamic_pie) {
    fprintf(stderr,
            "lang: error: --soname/--rpath/--runpath require --shared or "
            "--dynamic output\n");
    free(objs);
    free(crts);
    free(needed);
    return 2;
  }
  if (soname != NULL && soname[0] == '\0') {
    fprintf(stderr, "lang: error: --soname requires a non-empty name\n");
    free(objs);
    free(crts);
    free(needed);
    return 2;
  }
  if (rpath != NULL && rpath[0] == '\0') {
    fprintf(stderr, "lang: error: --rpath requires a non-empty path list\n");
    free(objs);
    free(crts);
    free(needed);
    return 2;
  }
  if (runpath != NULL && runpath[0] == '\0') {
    fprintf(stderr, "lang: error: --runpath requires a non-empty path list\n");
    free(objs);
    free(crts);
    free(needed);
    return 2;
  }
  if (rpath != NULL && runpath != NULL) {
    fprintf(stderr, "lang: error: --rpath and --runpath cannot be combined\n");
    free(objs);
    free(crts);
    free(needed);
    return 2;
  }
  if (rpath != NULL) {
    if (old_dtags) {
      runpath = NULL;
    } else {
      runpath = rpath;
      rpath = NULL;
    }
  }
  for (int i = 0; i < nneeded; i++) {
    if (needed[i][0] == '\0') {
      fprintf(stderr, "lang: error: --needed requires a library name\n");
      free(objs);
      free(crts);
      free(needed);
      return 2;
    }
  }
  if (nobjs + ncrts == 0) {
    fprintf(stderr, "lang: error: link requires at least one input object\n");
    free(objs);
    free(crts);
    free(needed);
    return 2;
  }
  if ((pie ? 1 : 0) + (relocatable ? 1 : 0) + (shared ? 1 : 0) +
          (dynamic ? 1 : 0) + (dynamic_pie ? 1 : 0) > 1) {
    fprintf(stderr,
            "lang: error: --pie, --relocatable, --shared, --dynamic and "
            "--dynamic-pie cannot be combined\n");
    free(objs);
    free(crts);
    free(needed);
    return 2;
  }
  if (out == NULL) {
    out = "a.out";
  }
  allobjs = (const char **)malloc((size_t)(nobjs + ncrts) * sizeof(char *));
  if (allobjs == NULL) {
    fprintf(stderr, "lang: error: out of memory\n");
    free(objs);
    free(crts);
    free(needed);
    return 2;
  }
  int nall = 0;
  for (int i = 0; i < ncrts; i++) {
    allobjs[nall++] = crts[i];
  }
  for (int i = 0; i < nobjs; i++) {
    allobjs[nall++] = objs[i];
  }
  for (int i = 0; i < nall; i++) {
    int same = check_distinct_io(allobjs[i], out);
    if (same != 0) {
      free(objs);
      free(crts);
      free(needed);
      free(allobjs);
      return same;
    }
  }
  if ((dynamic || dynamic_pie) && !explicit_needed) {
    int has_so_input = 0;
    for (int i = 0; i < nobjs; i++) {
      size_t len = strlen(objs[i]);
      if (len >= 3 && strcmp(objs[i] + len - 3, ".so") == 0) {
        has_so_input = 1;
        break;
      }
    }
    if (!has_so_input) {
      needed[nneeded++] = "libc.so.6";
    }
  }
  LangLinkOptions opts;
  lang_link_options_init(&opts);
  if (link_target != NULL) {
    opts.target_machine = strcmp(link_target, "aarch64") == 0
                              ? LANG_LINK_MACHINE_AARCH64
                              : (strcmp(link_target, "riscv64") == 0
                                     ? LANG_LINK_MACHINE_RISCV64
                                     : LANG_LINK_MACHINE_X86_64);
  }
  if (relocatable) {
    opts.output_kind = LANG_LINK_OUTPUT_RELOCATABLE;
  } else if (pie) {
    opts.output_kind = LANG_LINK_OUTPUT_PIE;
  } else if (shared) {
    opts.output_kind = LANG_LINK_OUTPUT_SHARED;
  } else if (dynamic) {
    opts.output_kind = LANG_LINK_OUTPUT_DYNAMIC;
  } else if (dynamic_pie) {
    opts.output_kind = LANG_LINK_OUTPUT_DYNAMIC_PIE;
  } else {
    opts.output_kind = LANG_LINK_OUTPUT_EXECUTABLE;
  }
  opts.dynamic_linker = dynamic_linker;
  opts.soname = soname;
  opts.rpath = rpath;
  opts.runpath = runpath;
  opts.linker_script_path = linker_script;
  opts.needed_libraries = nneeded > 0 ? needed : NULL;
  opts.needed_library_count = (size_t)nneeded;
  if (entry != NULL) {
    opts.entry_mode = LANG_LINK_ENTRY_SYMBOL;
    opts.entry_symbol = entry;
  }
  if (force_plt) {
    opts.link_flags |= LANG_LINK_FLAG_FORCE_PLT;
  }
  if (gc_sections || min_size) {
    opts.link_flags |= LANG_LINK_FLAG_GC_SECTIONS;
  }
  if (icf || min_size) {
    opts.link_flags |= LANG_LINK_FLAG_ICF;
  }
  if (lazy) {
    opts.link_flags |= LANG_LINK_FLAG_LAZY_BIND;
  }
  if (interpose) {
    opts.link_flags |= LANG_LINK_FLAG_INTERPOSE;
  }
  LinkDiagState dstate;
  dstate.json = json;
  dstate.write_failed = 0;
  opts.on_diagnostic = link_diag_cb;
  opts.diag_user_data = &dstate;
  int rc = lang_link_files(allobjs, (size_t)nall, &opts, out);
  free(objs);
  free(crts);
  free(needed);
  free(allobjs);
  if (dstate.write_failed) {
    fprintf(stderr, "lang: error: failed to write link diagnostics to stdout\n");
    return 2;
  }
  if (rc == 0) {
    return 0;
  }
  if (rc == LANG_LINK_ERR_IO || rc == LANG_LINK_ERR_INVALID) {
    return 2;
  }
  return 1;
}

/* ---- deterministic profile merge command ---------------------------- */

static int cmd_profile(int argc, char **argv) {
  if (argc < 1) {
    fprintf(stderr,
            "lang: error: profile requires a subcommand (merge)\n");
    return 2;
  }
  if (strcmp(argv[0], "merge") != 0) {
    fprintf(stderr,
            "lang: error: unknown profile subcommand '%s' (expected merge)\n",
            argv[0]);
    return 2;
  }
  const char *out_path = NULL;
  const char *inputs[256];
  size_t n_inputs = 0u;
  for (int i = 1; i < argc; i++) {
    const char *a = argv[i];
    if (strcmp(a, "-o") == 0 || strcmp(a, "--out") == 0) {
      if (i + 1 >= argc || argv[i + 1][0] == '\0') {
        fprintf(stderr, "lang: error: %s requires a path\n", a);
        return 2;
      }
      if (out_path != NULL) {
        fprintf(stderr,
                "lang: error: profile merge output may only be specified "
                "once\n");
        return 2;
      }
      out_path = argv[++i];
    } else if (strncmp(a, "--out=", 6) == 0) {
      if (out_path != NULL) {
        fprintf(stderr,
                "lang: error: profile merge output may only be specified "
                "once\n");
        return 2;
      }
      out_path = a + 6;
      if (out_path[0] == '\0') {
        fprintf(stderr,
                "lang: error: --out requires a non-empty path\n");
        return 2;
      }
    } else if (a[0] == '-') {
      fprintf(stderr, "lang: error: unknown option '%s' for profile merge\n",
              a);
      return 2;
    } else if (n_inputs < sizeof(inputs) / sizeof(inputs[0])) {
      inputs[n_inputs++] = a;
    } else {
      fprintf(stderr, "lang: error: too many profile merge inputs\n");
      return 2;
    }
  }
  if (n_inputs == 0u) {
    fprintf(stderr,
            "lang: error: profile merge requires at least one input profile\n");
    return 2;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrProfile *merged = NULL;
  if (lang_ir_profile_merge_files(inputs, n_inputs, &merged, &issues) != 0) {
    lang_ir_issues_print(stderr, &issues, inputs[0], 0);
    if (issues.count == 0u) {
      fprintf(stderr,
              "lang: error: E0372: profile merge failed\n");
    }
    lang_ir_issues_free(&issues);
    return 1;
  }
  lang_ir_issues_free(&issues);
  int rc = 0;
  if (out_path != NULL) {
    FILE *f = fopen(out_path, "wb");
    if (f == NULL) {
      fprintf(stderr, "lang: error: cannot write profile '%s': %s\n",
              out_path, strerror(errno));
      rc = 2;
    } else {
      if (lang_ir_profile_emit_text(merged, f) != 0) {
        fprintf(stderr, "lang: error: failed writing profile '%s'\n",
                out_path);
        rc = 2;
      }
      if (fflush(f) != 0 || ferror(f)) {
        fprintf(stderr, "lang: error: failed writing profile '%s': %s\n",
                out_path, strerror(errno != 0 ? errno : EIO));
        rc = 2;
      }
      if (fclose(f) != 0 && rc == 0) {
        fprintf(stderr, "lang: error: failed closing profile '%s': %s\n",
                out_path, strerror(errno != 0 ? errno : EIO));
        rc = 2;
      }
    }
  } else {
    if (lang_ir_profile_emit_text(merged, stdout) != 0 ||
        flush_stdout_main("profile") != 0) {
      fprintf(stderr, "lang: error: failed writing profile to stdout\n");
      rc = 2;
    }
  }
  lang_ir_profile_free(merged);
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

  if (strcmp(cmd, "help") == 0 && argi < argc && argv[argi][0] != '-') {
    const char *text = command_help_text(argv[argi]);
    if (text != NULL) {
      fputs(text, stdout);
      return flush_stdout_main("help") == 0 ? 0 : 2;
    }
    fprintf(stderr, "lang: error: unknown command '%s' (try 'lang help')\n",
            argv[argi]);
    return 2;
  }
  if ((strcmp(cmd, "help") == 0 && argi == argc) ||
      strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0) {
    print_help(stdout);
    return flush_stdout_main("help") == 0 ? 0 : 2;
  }
  if (strcmp(cmd, "report") != 0 && argi < argc &&
      (strcmp(argv[argi], "--help") == 0 || strcmp(argv[argi], "-h") == 0)) {
    const char *text = command_help_text(cmd);
    if (text != NULL) {
      fputs(text, stdout);
      return flush_stdout_main("help") == 0 ? 0 : 2;
    }
  }
  if (strcmp(cmd, "version") == 0 || strcmp(cmd, "--version") == 0) {
    if (argi != argc) {
      fprintf(stderr, "lang: error: unexpected argument '%s'\n", argv[argi]);
      return 2;
    }
    if (g_json) {
      printf("{\"schema_version\":1,\"name\":\"lang\",\"version\":\"%s\","
             "\"stage\":\"scaffold\",\"default_engine\":\"native\","
             "\"vm_available\":%s}\n",
             LANG_VERSION, engine_vm_available() ? "true" : "false");
    } else {
      printf("lang %s\n", LANG_VERSION);
    }
    return flush_stdout_main("version") == 0 ? 0 : 2;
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
  if (strcmp(cmd, "profile") == 0) {
    return cmd_profile(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "link") == 0) {
    return cmd_link(sub_argc, sub_argv);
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
  if (strcmp(cmd, "report") == 0) {
    return cmd_report(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "bench") == 0) {
    return cmd_bench(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "stdlib-cache") == 0) {
    return lang_precompiled_cli(sub_argc + 1, sub_argv - 1);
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
