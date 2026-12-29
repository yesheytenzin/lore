#include "build/build.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr,
            "usage: test_build build <in> <out> [opt] | emit-ir <in> | "
            "emit-asm <in> | run <in>\n");
    return 2;
  }
  const char *cmd = argv[1];
  const char *in = argv[2];
  if (strcmp(cmd, "build") == 0) {
    if (argc < 4) {
      return 2;
    }
    int opt = 0;
    if (argc >= 5) {
      opt = atoi(argv[4]);
    }
    return lang_build_file(in, argv[3], opt, 0);
  }
  if (strcmp(cmd, "emit-ir") == 0) {
    int opt = argc >= 4 ? atoi(argv[3]) : 0;
    return lang_emit_ir_file_opt(in, opt, 0);
  }
  if (strcmp(cmd, "emit-asm") == 0) {
    int opt = argc >= 4 ? atoi(argv[3]) : 0;
    return lang_emit_asm_file_opt(in, opt, 0);
  }
  if (strcmp(cmd, "run") == 0) {
    return lang_run_native_file(in, 0);
  }
  fprintf(stderr, "unknown command '%s'\n", cmd);
  return 2;
}
